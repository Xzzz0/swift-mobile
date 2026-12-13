#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>

namespace swift::testing {

/// a jellyfin server as far as the client goes, over real http on a port of
/// this machine: one user, songs with albums and artists, favourites,
/// playlists made of entries, quick connect, lyrics, audio and what it was
/// told about playback. it remembers every request, to be asked afterwards.
class FakeJellyfin : public QTcpServer {
public:
    struct Track {
        QString id;
        QString name;
        QString album;
        QString albumId;
        QString artist;
        QString artistId;
        QString genre;
        int seconds = 30;
        int playCount = 0;
        int playedAt = 0;
        int createdAt = 0;
        bool favorite = false;
        QByteArray audio = "ID3-not-really-audio";
        QByteArray contentType = "audio/mpeg";
        /// empty: the server has none for it
        QJsonArray lyrics;
    };
    struct PlaylistEntry {
        QString entryId;
        QString trackId;
    };
    struct StoredPlaylist {
        QString id;
        QString name;
        QList<PlaylistEntry> entries;
    };
    struct Request {
        QByteArray method;
        QString path;
        QUrlQuery query;
        QByteArray authorization;
        QByteArray body;

        QString value(const QString &key) const
        {
            for (const auto &[name, value] : query.queryItems(QUrl::FullyDecoded)) {
                if (name.compare(key, Qt::CaseInsensitive) == 0) {
                    return value;
                }
            }
            return {};
        }
        QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
    };
    struct Response {
        int status = 200;
        QByteArray body;
        QByteArray type = "application/json";
    };

    /// served under this, as behind a reverse proxy: "/jellyfin"
    QString basePath;
    QString userName = QStringLiteral("quentin");
    QString password = QStringLiteral("correct horse");
    QString userId = QStringLiteral("user0001");
    /// the token a sign-in hands out; a request with another is refused
    QString token = QStringLiteral("secret-token-1");
    bool quickConnectEnabled = true;
    bool quickConnectApproved = false;
    QString quickConnectSecret;
    /// only an administrator may set an item's image
    bool administrator = false;

    QList<Track> tracks;
    QList<StoredPlaylist> playlists;
    /// "METHOD /path?query", every one
    QStringList log;
    /// what was reported of playback: "Started <id> <ticks>"
    QStringList reports;
    int nextId = 100;

    FakeJellyfin()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { read(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        const bool listening = listen(QHostAddress::LocalHost, 0);
        Q_ASSERT(listening);
    }

    QString address() const { return QStringLiteral("http://127.0.0.1:%1%2").arg(serverPort()).arg(basePath); }

    Track &addTrack(const QString &name, const QString &album, const QString &artist)
    {
        Track track;
        track.id = QStringLiteral("track%1").arg(++nextId);
        track.name = name;
        track.album = album;
        track.albumId = QStringLiteral("album-") + QString::fromLatin1(album.toUtf8().toHex());
        track.artist = artist;
        track.artistId = QStringLiteral("artist-") + QString::fromLatin1(artist.toUtf8().toHex());
        track.createdAt = nextId;
        tracks.append(track);
        return tracks.last();
    }
    Track *track(const QString &id)
    {
        const auto found = std::find_if(tracks.begin(), tracks.end(), [&](const Track &track) { return track.id == id; });
        return found == tracks.end() ? nullptr : &*found;
    }
    StoredPlaylist *playlist(const QString &id)
    {
        const auto found = std::find_if(playlists.begin(), playlists.end(),
                                        [&](const StoredPlaylist &playlist) { return playlist.id == id; });
        return found == playlists.end() ? nullptr : &*found;
    }
    StoredPlaylist &addPlaylist(const QString &name, const QStringList &trackIds = {})
    {
        StoredPlaylist stored {QStringLiteral("playlist%1").arg(++nextId), name, {}};
        for (const QString &trackId : trackIds) {
            stored.entries.append({QStringLiteral("entry%1").arg(++nextId), trackId});
        }
        playlists.append(stored);
        return playlists.last();
    }
    QStringList playlistTracks(const QString &id)
    {
        QStringList ids;
        for (const PlaylistEntry &entry : playlist(id)->entries) {
            ids.append(entry.trackId);
        }
        return ids;
    }
    int requestsTo(const QString &pathPart) const
    {
        return int(std::count_if(log.begin(), log.end(), [&](const QString &line) { return line.contains(pathPart); }));
    }

private:
    void read(QTcpSocket *socket)
    {
        QByteArray buffer = socket->property("buffer").toByteArray() + socket->readAll();
        for (;;) {
            const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                break;
            }
            const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
            const QList<QByteArray> start = lines.first().trimmed().split(' ');
            Request request;
            request.method = start.value(0);
            qsizetype length = 0;
            for (const QByteArray &line : lines.mid(1)) {
                const qsizetype colon = line.indexOf(':');
                const QByteArray name = line.left(colon).trimmed().toLower();
                const QByteArray value = line.mid(colon + 1).trimmed();
                if (name == "content-length") {
                    length = value.toLongLong();
                } else if (name == "authorization") {
                    request.authorization = value;
                }
            }
            if (buffer.size() < headerEnd + 4 + length) {
                break;
            }
            request.body = buffer.mid(headerEnd + 4, length);
            buffer.remove(0, headerEnd + 4 + length);
            const QUrl url = QUrl::fromEncoded(start.value(1));
            request.path = url.path();
            request.query = QUrlQuery(url);
            log << QString::fromLatin1(request.method) + u' ' + QString::fromLatin1(start.value(1));

            const Response response = answer(request);
            socket->write("HTTP/1.1 " + QByteArray::number(response.status) + " X\r\nContent-Type: " + response.type
                          + "\r\nContent-Length: " + QByteArray::number(response.body.size()) + "\r\n\r\n" + response.body);
        }
        socket->setProperty("buffer", buffer);
    }

    static Response json(const QJsonObject &object) { return {200, QJsonDocument(object).toJson(QJsonDocument::Compact)}; }
    static Response status(int code) { return {code, {}}; }

    QJsonObject trackJson(const Track &track) const
    {
        return {{QStringLiteral("Id"), track.id},
                {QStringLiteral("Name"), track.name},
                {QStringLiteral("Type"), QStringLiteral("Audio")},
                {QStringLiteral("RunTimeTicks"), qint64(track.seconds) * 10'000'000},
                {QStringLiteral("Album"), track.album},
                {QStringLiteral("AlbumId"), track.albumId},
                {QStringLiteral("AlbumPrimaryImageTag"), QStringLiteral("tag-") + track.albumId},
                {QStringLiteral("AlbumArtist"), track.artist},
                {QStringLiteral("ArtistItems"),
                 QJsonArray {QJsonObject {{QStringLiteral("Id"), track.artistId}, {QStringLiteral("Name"), track.artist}}}},
                {QStringLiteral("UserData"),
                 QJsonObject {{QStringLiteral("IsFavorite"), track.favorite}, {QStringLiteral("PlayCount"), track.playCount}}}};
    }

    Response page(const Request &request, QJsonArray all) const
    {
        const int total = int(all.size());
        const int start = request.value(QStringLiteral("startIndex")).toInt();
        const QString limit = request.value(QStringLiteral("limit"));
        QJsonArray items;
        for (int index = start; index < total && (limit.isEmpty() || items.size() < limit.toInt()); ++index) {
            items.append(all.at(index));
        }
        return json({{QStringLiteral("Items"), items}, {QStringLiteral("TotalRecordCount"), total}});
    }

    Response items(const Request &request)
    {
        const QString types = request.value(QStringLiteral("includeItemTypes"));
        const QString term = request.value(QStringLiteral("searchTerm"));
        const auto matches = [&](const QString &name) { return term.isEmpty() || name.contains(term, Qt::CaseInsensitive); };
        QJsonArray found;
        if (types == QLatin1StringView("Playlist")) {
            for (const StoredPlaylist &stored : std::as_const(playlists)) {
                if (matches(stored.name)) {
                    found.append(QJsonObject {{QStringLiteral("Id"), stored.id},
                                              {QStringLiteral("Name"), stored.name},
                                              {QStringLiteral("Type"), QStringLiteral("Playlist")},
                                              {QStringLiteral("MediaType"), QStringLiteral("Audio")},
                                              {QStringLiteral("ChildCount"), stored.entries.size()}});
                }
            }
            return page(request, found);
        }
        if (types == QLatin1StringView("MusicAlbum")) {
            QSet<QString> seen;
            const QString artist = request.value(QStringLiteral("albumArtistIds"));
            for (const Track &track : std::as_const(tracks)) {
                if (seen.contains(track.albumId) || !matches(track.album) || (!artist.isEmpty() && artist != track.artistId)) {
                    continue;
                }
                seen.insert(track.albumId);
                found.append(QJsonObject {{QStringLiteral("Id"), track.albumId},
                                          {QStringLiteral("Name"), track.album},
                                          {QStringLiteral("AlbumArtist"), track.artist},
                                          {QStringLiteral("ProductionYear"), 2021},
                                          {QStringLiteral("ImageTags"),
                                           QJsonObject {{QStringLiteral("Primary"), QStringLiteral("tag-") + track.albumId}}}});
            }
            return page(request, found);
        }
        QList<Track> chosen;
        const QStringList ids = request.value(QStringLiteral("ids")).split(u',', Qt::SkipEmptyParts);
        const QString filters = request.value(QStringLiteral("filters"));
        const QString parent = request.value(QStringLiteral("parentId"));
        const QString artist = request.value(QStringLiteral("artistIds"));
        const QString genre = request.value(QStringLiteral("genres"));
        for (const Track &track : std::as_const(tracks)) {
            if ((ids.isEmpty() || ids.contains(track.id)) && matches(track.name)
                && (filters != QLatin1StringView("IsFavorite") || track.favorite)
                && (filters != QLatin1StringView("IsPlayed") || track.playCount > 0)
                && (parent.isEmpty() || parent == track.albumId) && (artist.isEmpty() || artist == track.artistId)
                && (genre.isEmpty() || genre.compare(track.genre, Qt::CaseInsensitive) == 0)) {
                chosen.append(track);
            }
        }
        const QString sort = request.value(QStringLiteral("sortBy")).section(u',', 0, 0);
        const auto key = [&](const Track &track) {
            return sort == QLatin1StringView("DatePlayed") ? track.playedAt
                : sort == QLatin1StringView("DateCreated") ? track.createdAt
                : sort == QLatin1StringView("PlayCount") ? track.playCount : 0;
        };
        if (request.value(QStringLiteral("sortOrder")).startsWith(QLatin1StringView("Descending"))) {
            std::stable_sort(chosen.begin(), chosen.end(), [&](const Track &a, const Track &b) { return key(a) > key(b); });
        }
        for (const Track &track : std::as_const(chosen)) {
            found.append(trackJson(track));
        }
        return page(request, found);
    }

    Response answer(const Request &request)
    {
        if (!request.path.startsWith(basePath + u'/')) {
            return {404, "<html>not here</html>", "text/html"};
        }
        const QString path = request.path.mid(basePath.size());
        const QStringList parts = path.split(u'/', Qt::SkipEmptyParts);
        const bool get = request.method == "GET";
        const bool post = request.method == "POST";
        const QJsonObject login {{QStringLiteral("AccessToken"), token},
                                 {QStringLiteral("User"),
                                  QJsonObject {{QStringLiteral("Id"), userId}, {QStringLiteral("Name"), userName}}}};

        if (path == QLatin1StringView("/System/Info/Public")) {
            return json({{QStringLiteral("Id"), QStringLiteral("server1")}, {QStringLiteral("Version"), QStringLiteral("10.11.11")}});
        }
        if (path == QLatin1StringView("/Users/AuthenticateByName")) {
            const QJsonObject body = request.json();
            return body.value(QStringLiteral("Username")).toString() == userName
                    && body.value(QStringLiteral("Pw")).toString() == password
                ? json(login) : status(401);
        }
        if (path == QLatin1StringView("/QuickConnect/Enabled")) {
            return {200, quickConnectEnabled ? "true" : "false"};
        }
        if (path == QLatin1StringView("/QuickConnect/Initiate")) {
            if (!quickConnectEnabled) {
                return status(401);
            }
            quickConnectSecret = QStringLiteral("qc-secret-%1").arg(++nextId);
            quickConnectApproved = false;
            return json({{QStringLiteral("Secret"), quickConnectSecret}, {QStringLiteral("Code"), QStringLiteral("482913")}});
        }
        if (path == QLatin1StringView("/QuickConnect/Connect")) {
            return !quickConnectSecret.isEmpty() && request.value(QStringLiteral("secret")) == quickConnectSecret
                ? json({{QStringLiteral("Authenticated"), quickConnectApproved}}) : status(404);
        }
        if (path == QLatin1StringView("/Users/AuthenticateWithQuickConnect")) {
            return quickConnectApproved && request.json().value(QStringLiteral("Secret")).toString() == quickConnectSecret
                ? json(login) : status(401);
        }

        // everything else is the signed-in user's
        if (!request.authorization.contains("Token=\"" + token.toUtf8() + "\"")) {
            return status(401);
        }
        if (path == QLatin1StringView("/Users/Me")) {
            return json({{QStringLiteral("Id"), userId}, {QStringLiteral("Name"), userName}});
        }
        if (path == QLatin1StringView("/Sessions/Logout")) {
            token = QStringLiteral("revoked");
            return status(204);
        }
        if (path.startsWith(QLatin1StringView("/Sessions/Playing"))) {
            const QJsonObject body = request.json();
            const QString kind = parts.size() == 2 ? QStringLiteral("Started") : parts.at(2);
            reports << QStringLiteral("%1 %2 %3").arg(kind, body.value(QStringLiteral("ItemId")).toString())
                           .arg(body.value(QStringLiteral("PositionTicks")).toInteger());
            if (Track *played = parts.size() == 2 ? track(body.value(QStringLiteral("ItemId")).toString()) : nullptr) {
                ++played->playCount;
                played->playedAt = ++nextId;
            }
            return status(204);
        }
        if (path == QLatin1StringView("/Items") && get) {
            return items(request);
        }
        if (path == QLatin1StringView("/Artists")) {
            QJsonArray found;
            QSet<QString> seen;
            for (const Track &item : std::as_const(tracks)) {
                if (!seen.contains(item.artistId)
                    && item.artist.contains(request.value(QStringLiteral("searchTerm")), Qt::CaseInsensitive)) {
                    seen.insert(item.artistId);
                    found.append(QJsonObject {{QStringLiteral("Id"), item.artistId}, {QStringLiteral("Name"), item.artist}});
                }
            }
            return page(request, found);
        }
        if (parts.value(0) == QLatin1StringView("UserFavoriteItems") && parts.size() == 2) {
            Track *item = track(parts.at(1));
            if (!item) {
                return status(404);
            }
            item->favorite = post;
            return json({{QStringLiteral("IsFavorite"), item->favorite}});
        }
        if (parts.value(0) == QLatin1StringView("Audio") && parts.size() == 3) {
            const Track *item = track(parts.at(1));
            if (!item) {
                return status(404);
            }
            if (parts.at(2) == QLatin1StringView("Lyrics")) {
                return item->lyrics.isEmpty() ? status(404) : json({{QStringLiteral("Lyrics"), item->lyrics}});
            }
            return {200, item->audio, item->contentType};
        }
        if (parts.value(0) == QLatin1StringView("Items") && parts.size() == 4 && post) {
            return status(administrator ? 204 : 403);
        }
        if (parts.value(0) == QLatin1StringView("Items") && parts.size() == 2) {
            if (request.method == "DELETE") {
                return playlists.removeIf([&](const StoredPlaylist &stored) { return stored.id == parts.at(1); }) > 0
                    ? status(204) : status(404);
            }
            const Track *item = track(parts.at(1));
            return item ? json(trackJson(*item)) : status(404);
        }
        if (path == QLatin1StringView("/Playlists") && post) {
            const StoredPlaylist &created = addPlaylist(request.json().value(QStringLiteral("Name")).toString());
            return json({{QStringLiteral("Id"), created.id}});
        }
        if (parts.value(0) == QLatin1StringView("Playlists") && parts.size() >= 2) {
            StoredPlaylist *stored = playlist(parts.at(1));
            if (!stored) {
                return status(404);
            }
            if (parts.size() == 2 && post) {
                stored->name = request.json().value(QStringLiteral("Name")).toString();
                return status(204);
            }
            if (parts.size() == 3 && get) {
                QJsonArray found;
                for (const PlaylistEntry &entry : std::as_const(stored->entries)) {
                    QJsonObject item = trackJson(*track(entry.trackId));
                    item.insert(QStringLiteral("PlaylistItemId"), entry.entryId);
                    found.append(item);
                }
                return page(request, found);
            }
            if (parts.size() == 3 && post) {
                for (const QString &id : request.value(QStringLiteral("ids")).split(u',', Qt::SkipEmptyParts)) {
                    stored->entries.append({QStringLiteral("entry%1").arg(++nextId), id});
                }
                return status(204);
            }
            if (parts.size() == 3) {
                const QStringList gone = request.value(QStringLiteral("entryIds")).split(u',');
                stored->entries.removeIf([&](const PlaylistEntry &entry) { return gone.contains(entry.entryId); });
                return status(204);
            }
            if (parts.size() == 6 && parts.at(4) == QLatin1StringView("Move")) {
                // as jellyfin does it: taken out, then put in at the index
                const auto found = std::find_if(stored->entries.begin(), stored->entries.end(),
                                                [&](const PlaylistEntry &entry) { return entry.entryId == parts.at(3); });
                if (found == stored->entries.end()) {
                    return status(404);
                }
                const PlaylistEntry moved = *found;
                stored->entries.erase(found);
                stored->entries.insert(std::min<qsizetype>(parts.at(5).toInt(), stored->entries.size()), moved);
                return status(204);
            }
        }
        return status(404);
    }
};

} // namespace swift::testing

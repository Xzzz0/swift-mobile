#include "jellyfin/JellyfinApi.h"

#include "spotify/SpotifyError.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>
#include <QCoroNetworkReply>

#include <memory>

namespace swift {

namespace {

constexpr int kPageSize = 500;

QString encoded(const QString &value)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

QString text(const QJsonObject &object, QLatin1StringView key)
{
    return object.value(key).toString();
}

SpotifyError notJellyfin(const QUrl &server)
{
    return {SpotifyError::Kind::InvalidData,
            QStringLiteral("No Jellyfin server answers at %1. Check the address.")
                .arg(server.toString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment))};
}

/// an item's id, or another's it names
QString idIn(const QJsonObject &object, QLatin1StringView key)
{
    return JellyfinApi::checkedId(text(object, key));
}

} // namespace

QString JellyfinApi::checkedId(const QString &id)
{
    static const QRegularExpression made(QStringLiteral("\\A[A-Za-z0-9-]{1,64}\\z"));
    return made.match(id).hasMatch() ? id : QString();
}

JellyfinApi::JellyfinApi(QNetworkAccessManager *network)
    : WebApi(network)
{
}

/// a host that is only there in a network of one's own (or a vpn's)
static bool isHomeHost(const QString &host)
{
    const QHostAddress ip(host);
    if (!ip.isNull()) {
        // 100.64/10 is what tailscale hands out
        return ip.isLoopback() || ip.isPrivateUse() || ip.isInSubnet(QHostAddress(QStringLiteral("100.64.0.0")), 10);
    }
    static const QStringList endings {".local", ".lan", ".home", ".internal", ".home.arpa", ".fritz.box", ".localhost"};
    return !host.contains(u'.') || std::any_of(endings.begin(), endings.end(), [&](const QString &ending) {
        return host.endsWith(ending, Qt::CaseInsensitive);
    });
}

QUrl JellyfinApi::serverAddress(const QString &typed)
{
    QString address = typed.trimmed();
    if (address.isEmpty()) {
        return {};
    }
    static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*://"));
    if (!scheme.match(address).hasMatch()) {
        // jellyfin's own port speaks plain http, which is fine at home. a
        // password for a server out on the internet goes there only over
        // https, unless http:// was typed
        address.prepend(isHomeHost(QUrl(QStringLiteral("http://") + address).host()) ? QStringLiteral("http://")
                                                                                     : QStringLiteral("https://"));
    }
    QUrl url(address, QUrl::TolerantMode);
    if (!url.isValid() || url.host().isEmpty()
        || (url.scheme() != QLatin1StringView("http") && url.scheme() != QLatin1StringView("https"))) {
        return {};
    }
    url.setFragment({});
    url.setQuery(QString());
    url.setUserInfo({});
    // an address copied from the browser ends in the web client's own path
    QString path = url.path();
    qsizetype web = path.indexOf(QLatin1StringView("/web/"), 0, Qt::CaseInsensitive);
    if (web < 0 && path.endsWith(QLatin1StringView("/web"), Qt::CaseInsensitive)) {
        web = path.size() - 4;
    }
    if (web >= 0) {
        path.truncate(web);
    }
    while (path.endsWith(u'/')) {
        path.chop(1);
    }
    url.setPath(path);
    return url;
}

void JellyfinApi::setDevice(const QString &id, const QString &name)
{
    m_deviceId = id;
    m_deviceName = name;
}

void JellyfinApi::setAccount(const QUrl &server, const QString &userId, const QString &userName)
{
    m_server = server;
    m_userId = userId;
    m_userName = userName;
}

// --- requests ------------------------------------------------------------------------

QUrl JellyfinApi::url(const QUrl &server, const QString &path, const QUrlQuery &query) const
{
    QUrl url = server;
    url.setPath(server.path() + path);
    if (!query.isEmpty()) {
        url.setQuery(query);
    }
    return url;
}

QUrl JellyfinApi::imageUrl(const QString &itemId, const QString &tag) const
{
    if (itemId.isEmpty() || tag.isEmpty()) {
        return {};
    }
    // covers are served without a login, so the address carries no token
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("maxWidth"), QStringLiteral("640"));
    query.addQueryItem(QStringLiteral("quality"), QStringLiteral("90"));
    query.addQueryItem(QStringLiteral("tag"), tag);
    return url(QStringLiteral("/Items/%1/Images/Primary").arg(itemId), query);
}

QByteArray JellyfinApi::authorization(const QString &accessToken) const
{
    QString version = QCoreApplication::applicationVersion();
    if (version.isEmpty()) {
        version = QStringLiteral("1");
    }
    QString value = QStringLiteral("MediaBrowser Client=\"Swift\", Device=\"%1\", DeviceId=\"%2\", Version=\"%3\"")
                        .arg(encoded(m_deviceName), encoded(m_deviceId), encoded(version));
    if (!accessToken.isEmpty()) {
        value += QStringLiteral(", Token=\"%1\"").arg(accessToken);
    }
    return value.toUtf8();
}

QNetworkRequest JellyfinApi::request(const QUrl &url, const QString &accessToken) const
{
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", authorization(accessToken));
    request.setRawHeader("Accept", "application/json");
    request.setTransferTimeout(30'000);
    return request;
}

QCoro::Task<QByteArray> JellyfinApi::send(QUrl url, QByteArray method, QString accessToken, QByteArray body,
                                          QByteArray contentType, QUrl *finalUrl)
{
    if (!url.isValid() || url.host().isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::Session, QStringLiteral("Sign in to Jellyfin in Settings to continue."));
    }
    QNetworkRequest request = this->request(url, accessToken);
    if (method == "POST") {
        request.setHeader(QNetworkRequest::ContentTypeHeader,
                          contentType.isEmpty() ? QByteArray("application/json") : contentType);
    }
    std::unique_ptr<QNetworkReply> reply(network()->sendCustomRequest(request, method, body));
    const QPointer<QNetworkReply> alive(reply.get());
    co_await qCoro(reply.get()).waitForFinished();
    if (!alive) {
        // the network went first, as the app closed: nobody is left to answer
        static_cast<void>(reply.release());
        throw Cancelled();
    }

    const QByteArray data = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (finalUrl) {
        *finalUrl = reply->url();
    }
    if (status == 0) {
        // the network's own words: refused, not found, a certificate it does not trust
        throw SpotifyError(SpotifyError::Kind::RequestFailed,
                           QStringLiteral("Could not reach the Jellyfin server: %1").arg(reply->errorString()));
    }
    if (status >= 200 && status < 300) {
        co_return data;
    }
    switch (status) {
    case 401:
        throw SpotifyError(SpotifyError::Kind::Unauthorized,
                           QStringLiteral("Jellyfin no longer accepts this login. Sign in again in Settings."));
    case 403:
        throw SpotifyError(SpotifyError::Kind::Forbidden,
                           QStringLiteral("Jellyfin does not allow your user to do this."));
    case 404:
        throw SpotifyError(SpotifyError::Kind::InvalidResponse, QStringLiteral("Jellyfin could not find this."));
    default:
        throw SpotifyError(SpotifyError::Kind::InvalidResponse,
                           QStringLiteral("The Jellyfin server answered with an error (HTTP %1).").arg(status));
    }
}

QCoro::Task<QJsonObject> JellyfinApi::sendJson(QUrl url, QByteArray method, QString accessToken, QJsonObject body)
{
    const QByteArray data = co_await send(url, method, accessToken,
                                          body.isEmpty() ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact));
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData, QStringLiteral("Could not read the Jellyfin server's answer."));
    }
    co_return document.object();
}

QUrlQuery JellyfinApi::userQuery(std::initializer_list<std::pair<QString, QString>> items) const
{
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("userId"), m_userId);
    for (const auto &[key, value] : items) {
        query.addQueryItem(key, value);
    }
    return query;
}

QCoro::Task<QList<QJsonObject>> JellyfinApi::items(QString path, QUrlQuery query, QString accessToken, int limit)
{
    QList<QJsonObject> result;
    int received = 0;
    for (;;) {
        QUrlQuery page = query;
        const int wanted = limit > 0 ? std::min(kPageSize, limit - received) : kPageSize;
        page.addQueryItem(QStringLiteral("startIndex"), QString::number(received));
        page.addQueryItem(QStringLiteral("limit"), QString::number(wanted));
        const QJsonObject answer = co_await sendJson(url(path, page), "GET", accessToken);
        const QJsonArray array = answer.value(QLatin1StringView("Items")).toArray();
        received += int(array.size());
        for (const QJsonValue &value : array) {
            // nothing can be done with an item that has no proper id
            if (const QJsonObject item = value.toObject(); !idIn(item, QLatin1StringView("Id")).isEmpty()) {
                result.append(item);
            }
        }
        const int total = answer.value(QLatin1StringView("TotalRecordCount")).toInt();
        if (array.isEmpty() || received >= total || (limit > 0 && received >= limit)) {
            break;
        }
    }
    co_return result;
}

QCoro::Task<QList<Song>> JellyfinApi::songs(QUrlQuery query, QString accessToken, int limit)
{
    query.addQueryItem(QStringLiteral("includeItemTypes"), QStringLiteral("Audio"));
    query.addQueryItem(QStringLiteral("recursive"), QStringLiteral("true"));
    QList<Song> result;
    for (const QJsonObject &item : co_await items(QStringLiteral("/Items"), query, accessToken, limit)) {
        result.append(songFrom(item));
    }
    co_return result;
}

// --- items ---------------------------------------------------------------------------

Artist JellyfinApi::artistFrom(const QJsonObject &item) const
{
    Artist artist;
    artist.id = idIn(item, QLatin1StringView("Id"));
    artist.name = text(item, QLatin1StringView("Name"));
    artist.artworkUrl = imageUrl(artist.id, text(item.value(QLatin1StringView("ImageTags")).toObject(),
                                                 QLatin1StringView("Primary")));
    artist.uri = QStringLiteral("jellyfin:artist:") + artist.id;
    return artist;
}

Song JellyfinApi::songFrom(const QJsonObject &item) const
{
    Song song;
    const QString id = idIn(item, QLatin1StringView("Id"));
    song.name = text(item, QLatin1StringView("Name"));
    song.uri = QStringLiteral("jellyfin:track:") + id;
    song.durationMs = int(item.value(QLatin1StringView("RunTimeTicks")).toInteger() / 10'000);
    song.albumName = text(item, QLatin1StringView("Album"));
    song.albumId = idIn(item, QLatin1StringView("AlbumId"));
    if (!song.albumId.isEmpty()) {
        song.albumUri = QStringLiteral("jellyfin:album:") + song.albumId;
    }
    QStringList names;
    for (const QJsonValue &value : item.value(QLatin1StringView("ArtistItems")).toArray()) {
        const Artist artist = artistFrom(value.toObject());
        if (artist.isValid()) {
            song.artistItems.append(artist);
            names.append(artist.name);
        }
    }
    song.artists = names.isEmpty() ? text(item, QLatin1StringView("AlbumArtist")) : names.join(QStringLiteral(", "));
    // the album's cover, or the file's own when it is in no album
    song.artworkUrl = imageUrl(song.albumId, text(item, QLatin1StringView("AlbumPrimaryImageTag")));
    if (song.artworkUrl.isEmpty()) {
        song.artworkUrl = imageUrl(id, text(item.value(QLatin1StringView("ImageTags")).toObject(),
                                            QLatin1StringView("Primary")));
    }
    return song;
}

Album JellyfinApi::albumFrom(const QJsonObject &item) const
{
    Album album;
    album.id = idIn(item, QLatin1StringView("Id"));
    album.name = text(item, QLatin1StringView("Name"));
    album.artists = text(item, QLatin1StringView("AlbumArtist"));
    album.artworkUrl = imageUrl(album.id, text(item.value(QLatin1StringView("ImageTags")).toObject(),
                                               QLatin1StringView("Primary")));
    if (const int year = item.value(QLatin1StringView("ProductionYear")).toInt(); year > 0) {
        album.releaseDate = QString::number(year);
    }
    album.songCount = item.value(QLatin1StringView("ChildCount")).toInt();
    album.uri = QStringLiteral("jellyfin:album:") + album.id;
    return album;
}

Playlist JellyfinApi::playlistFrom(const QJsonObject &item) const
{
    Playlist playlist;
    playlist.id = idIn(item, QLatin1StringView("Id"));
    playlist.name = text(item, QLatin1StringView("Name"));
    playlist.songCount = item.value(QLatin1StringView("ChildCount")).toInt();
    playlist.artworkUrl = imageUrl(playlist.id, text(item.value(QLatin1StringView("ImageTags")).toObject(),
                                                     QLatin1StringView("Primary")));
    // what the server lists for this user is this user's to edit; one it
    // would not change is refused by the server, and said so
    playlist.ownerId = m_userId;
    playlist.ownerName = m_userName;
    playlist.uri = QStringLiteral("jellyfin:playlist:") + playlist.id;
    return playlist;
}

// --- signing in ------------------------------------------------------------------------

QCoro::Task<QUrl> JellyfinApi::findServer(QUrl server)
{
    if (!server.isValid() || server.host().isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::InvalidUrl, QStringLiteral("Enter your Jellyfin server's address."));
    }
    const QString infoPath = QStringLiteral("/System/Info/Public");
    QUrl answeredAt;
    QByteArray data;
    QString unreachable;
    try {
        data = co_await send(url(server, infoPath), "GET", {}, {}, {}, &answeredAt);
    } catch (const SpotifyError &error) {
        if (error.kind() == SpotifyError::Kind::RequestFailed) {
            throw;
        }
        unreachable = error.message();
    }
    const QJsonObject info = QJsonDocument::fromJson(data).object();
    if (!unreachable.isNull() || !info.value(QLatin1StringView("Id")).isString()
        || !info.value(QLatin1StringView("Version")).isString()) {
        throw notJellyfin(server);
    }
    // where a redirect led is where the server is: http to https, mostly
    if (answeredAt.isValid() && answeredAt.path().endsWith(infoPath)) {
        QString path = answeredAt.path();
        path.chop(infoPath.size());
        answeredAt.setPath(path);
        answeredAt.setQuery(QString());
        co_return answeredAt;
    }
    co_return server;
}

JellyfinApi::Login JellyfinApi::loginFrom(const QUrl &server, const QJsonObject &answer) const
{
    const QJsonObject user = answer.value(QLatin1StringView("User")).toObject();
    Login login {server, text(answer, QLatin1StringView("AccessToken")), idIn(user, QLatin1StringView("Id")),
                 text(user, QLatin1StringView("Name"))};
    if (login.accessToken.isEmpty() || login.userId.isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData, QStringLiteral("The Jellyfin server did not sign you in."));
    }
    return login;
}

QCoro::Task<JellyfinApi::Login> JellyfinApi::signIn(QUrl server, QString userName, QString password)
{
    server = co_await findServer(server);
    QJsonObject answer;
    bool refused = false;
    try {
        answer = co_await sendJson(url(server, QStringLiteral("/Users/AuthenticateByName")), "POST", {},
                                   {{QStringLiteral("Username"), userName}, {QStringLiteral("Pw"), password}});
    } catch (const SpotifyError &error) {
        if (error.kind() != SpotifyError::Kind::Unauthorized) {
            throw;
        }
        refused = true;
    }
    if (refused) {
        throw SpotifyError(SpotifyError::Kind::Unauthorized, QStringLiteral("Wrong username or password."));
    }
    co_return loginFrom(server, answer);
}

QCoro::Task<bool> JellyfinApi::quickConnectEnabled(QUrl server)
{
    const QByteArray answer = co_await send(url(server, QStringLiteral("/QuickConnect/Enabled")), "GET", {});
    co_return answer.trimmed() == "true";
}

QCoro::Task<JellyfinApi::QuickConnect> JellyfinApi::beginQuickConnect(QUrl server)
{
    const QJsonObject answer = co_await sendJson(url(server, QStringLiteral("/QuickConnect/Initiate")), "POST", {});
    const QuickConnect started {text(answer, QLatin1StringView("Secret")), text(answer, QLatin1StringView("Code"))};
    if (started.secret.isEmpty() || started.code.isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData, QStringLiteral("The Jellyfin server gave no Quick Connect code."));
    }
    co_return started;
}

QCoro::Task<bool> JellyfinApi::quickConnectApproved(QUrl server, QString secret)
{
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("secret"), secret);
    const QJsonObject answer = co_await sendJson(url(server, QStringLiteral("/QuickConnect/Connect"), query), "GET", {});
    co_return answer.value(QLatin1StringView("Authenticated")).toBool();
}

QCoro::Task<JellyfinApi::Login> JellyfinApi::finishQuickConnect(QUrl server, QString secret)
{
    co_return loginFrom(server, co_await sendJson(url(server, QStringLiteral("/Users/AuthenticateWithQuickConnect")),
                                                  "POST", {}, {{QStringLiteral("Secret"), secret}}));
}

QCoro::Task<> JellyfinApi::signOut(QString accessToken)
{
    co_await send(url(QStringLiteral("/Sessions/Logout")), "POST", accessToken);
}

// --- the library -------------------------------------------------------------------------

QCoro::Task<Profile> JellyfinApi::profile(QString accessToken)
{
    const QJsonObject user = co_await sendJson(url(QStringLiteral("/Users/Me")), "GET", accessToken);
    Profile profile;
    profile.id = idIn(user, QLatin1StringView("Id"));
    profile.displayName = text(user, QLatin1StringView("Name"));
    if (const QString tag = text(user, QLatin1StringView("PrimaryImageTag")); !tag.isEmpty()) {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("tag"), tag);
        profile.artworkUrl = url(QStringLiteral("/Users/%1/Images/Primary").arg(profile.id), query);
    }
    co_return profile;
}

QCoro::Task<QList<Playlist>> JellyfinApi::playlists(QString accessToken)
{
    const QUrlQuery query = userQuery({{QStringLiteral("includeItemTypes"), QStringLiteral("Playlist")},
                                       {QStringLiteral("recursive"), QStringLiteral("true")},
                                       {QStringLiteral("fields"), QStringLiteral("ChildCount")},
                                       {QStringLiteral("sortBy"), QStringLiteral("SortName")}});
    QList<Playlist> result;
    for (const QJsonObject &item : co_await items(QStringLiteral("/Items"), query, accessToken)) {
        // a playlist of films is not one to listen to
        const QString media = text(item, QLatin1StringView("MediaType"));
        if (media.isEmpty() || media == QLatin1StringView("Audio") || media == QLatin1StringView("Unknown")) {
            result.append(playlistFrom(item));
        }
    }
    co_return result;
}

QCoro::Task<QList<QJsonObject>> JellyfinApi::playlistEntries(QString playlistId, QString accessToken)
{
    co_return co_await items(QStringLiteral("/Playlists/%1/Items").arg(playlistId), userQuery(), accessToken);
}

QCoro::Task<QList<Song>> JellyfinApi::playlistSongs(QString playlistId, QString accessToken)
{
    QList<Song> result;
    for (const QJsonObject &item : co_await playlistEntries(playlistId, accessToken)) {
        if (text(item, QLatin1StringView("Type")) == QLatin1StringView("Audio")) {
            result.append(songFrom(item));
        }
    }
    co_return result;
}

QCoro::Task<QList<Song>> JellyfinApi::savedSongs(QString accessToken)
{
    co_return co_await songs(userQuery({{QStringLiteral("filters"), QStringLiteral("IsFavorite")},
                                        {QStringLiteral("sortBy"), QStringLiteral("SortName")}}),
                             accessToken);
}

QCoro::Task<int> JellyfinApi::savedSongTotal(QString accessToken)
{
    const QUrlQuery query = userQuery({{QStringLiteral("filters"), QStringLiteral("IsFavorite")},
                                       {QStringLiteral("includeItemTypes"), QStringLiteral("Audio")},
                                       {QStringLiteral("recursive"), QStringLiteral("true")},
                                       {QStringLiteral("limit"), QStringLiteral("1")}});
    const QJsonObject answer = co_await sendJson(url(QStringLiteral("/Items"), query), "GET", accessToken);
    co_return answer.value(QLatin1StringView("TotalRecordCount")).toInt();
}

QCoro::Task<QList<Song>> JellyfinApi::recentlyPlayed(QString accessToken)
{
    constexpr int kEnough = 30;
    QList<Song> result = co_await songs(userQuery({{QStringLiteral("filters"), QStringLiteral("IsPlayed")},
                                                   {QStringLiteral("sortBy"), QStringLiteral("DatePlayed")},
                                                   {QStringLiteral("sortOrder"), QStringLiteral("Descending")}}),
                                        accessToken, 50);
    if (result.size() < kEnough) {
        QSet<QString> seen;
        for (const Song &song : std::as_const(result)) {
            seen.insert(song.uri);
        }
        const QList<Song> added = co_await songs(userQuery({{QStringLiteral("sortBy"), QStringLiteral("DateCreated,SortName")},
                                                            {QStringLiteral("sortOrder"), QStringLiteral("Descending")}}),
                                                 accessToken, kEnough);
        for (const Song &song : added) {
            if (result.size() < kEnough && !seen.contains(song.uri)) {
                result.append(song);
            }
        }
    }
    co_return result;
}

QCoro::Task<SearchResults> JellyfinApi::search(QString query, QString accessToken)
{
    const QString term = encoded(query);
    const auto found = [&](const QString &types, int limit) {
        return items(QStringLiteral("/Items"),
                     userQuery({{QStringLiteral("searchTerm"), term},
                                {QStringLiteral("includeItemTypes"), types},
                                {QStringLiteral("recursive"), QStringLiteral("true")},
                                {QStringLiteral("fields"), QStringLiteral("ChildCount")}}),
                     accessToken, limit);
    };
    SearchResults results;
    QSet<QString> seen;
    for (const QJsonObject &item : co_await found(QStringLiteral("Audio"), 30)) {
        results.songs.append(songFrom(item));
        seen.insert(results.songs.last().uri);
    }
    // a genre by that name: the home page's genre cards search for theirs
    for (const Song &song : co_await songs(userQuery({{QStringLiteral("genres"), term}}), accessToken, 30)) {
        if (!seen.contains(song.uri)) {
            seen.insert(song.uri);
            results.songs.append(song);
        }
    }
    for (const QJsonObject &item : co_await found(QStringLiteral("MusicAlbum"), 20)) {
        results.albums.append(albumFrom(item));
    }
    for (const QJsonObject &item : co_await items(QStringLiteral("/Artists"),
                                                  userQuery({{QStringLiteral("searchTerm"), term}}), accessToken, 20)) {
        results.artists.append(artistFrom(item));
    }
    // jellyfin matches titles only; an artist's name should find their songs too
    if (results.songs.size() < 30 && !results.artists.isEmpty()) {
        for (const QJsonObject &item : co_await items(QStringLiteral("/Items"),
                                                      userQuery({{QStringLiteral("artistIds"), results.artists.first().id},
                                                                 {QStringLiteral("includeItemTypes"), QStringLiteral("Audio")},
                                                                 {QStringLiteral("recursive"), QStringLiteral("true")},
                                                                 {QStringLiteral("sortBy"), QStringLiteral("PlayCount,SortName")},
                                                                 {QStringLiteral("sortOrder"), QStringLiteral("Descending,Ascending")}}),
                                                      accessToken, 30)) {
            const Song song = songFrom(item);
            if (results.songs.size() < 30 && !seen.contains(song.uri)) {
                seen.insert(song.uri);
                results.songs.append(song);
            }
        }
    }
    for (const QJsonObject &item : co_await found(QStringLiteral("Playlist"), 10)) {
        results.playlists.append(playlistFrom(item));
    }
    co_return results;
}

QCoro::Task<Song> JellyfinApi::song(QString trackId, QString accessToken)
{
    co_return songFrom(co_await sendJson(url(QStringLiteral("/Items/%1").arg(trackId), userQuery()), "GET", accessToken));
}

QCoro::Task<QList<Song>> JellyfinApi::albumSongs(Album album, QString accessToken)
{
    co_return co_await songs(userQuery({{QStringLiteral("parentId"), album.id},
                                        {QStringLiteral("sortBy"), QStringLiteral("ParentIndexNumber,IndexNumber,SortName")}}),
                             accessToken);
}

QCoro::Task<QList<Album>> JellyfinApi::artistAlbums(Artist artist, QString accessToken)
{
    const QUrlQuery query = userQuery({{QStringLiteral("albumArtistIds"), artist.id},
                                       {QStringLiteral("includeItemTypes"), QStringLiteral("MusicAlbum")},
                                       {QStringLiteral("recursive"), QStringLiteral("true")},
                                       {QStringLiteral("fields"), QStringLiteral("ChildCount")},
                                       {QStringLiteral("sortBy"), QStringLiteral("ProductionYear,SortName")},
                                       {QStringLiteral("sortOrder"), QStringLiteral("Descending")}});
    QList<Album> result;
    for (const QJsonObject &item : co_await items(QStringLiteral("/Items"), query, accessToken)) {
        result.append(albumFrom(item));
    }
    co_return result;
}

QCoro::Task<QList<Song>> JellyfinApi::artistTopSongs(Artist artist, QString accessToken)
{
    co_return co_await songs(userQuery({{QStringLiteral("artistIds"), artist.id},
                                        {QStringLiteral("sortBy"), QStringLiteral("PlayCount,SortName")},
                                        {QStringLiteral("sortOrder"), QStringLiteral("Descending,Ascending")}}),
                             accessToken, 10);
}

// --- editing -------------------------------------------------------------------------------

QCoro::Task<Playlist> JellyfinApi::createPlaylist(QString name, QString, bool isPublic, QString accessToken)
{
    const QJsonObject answer = co_await sendJson(url(QStringLiteral("/Playlists")), "POST", accessToken,
                                                 {{QStringLiteral("Name"), name},
                                                  {QStringLiteral("UserId"), m_userId},
                                                  {QStringLiteral("MediaType"), QStringLiteral("Audio")},
                                                  {QStringLiteral("IsPublic"), isPublic}});
    Playlist playlist = playlistFrom(answer);
    if (!playlist.isValid()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData, QStringLiteral("The Jellyfin server did not create the playlist."));
    }
    playlist.name = name;
    playlist.isPublic = isPublic;
    co_return playlist;
}

QCoro::Task<> JellyfinApi::updatePlaylist(QString id, QString name, QString, bool isPublic, QString accessToken)
{
    const QJsonObject body {{QStringLiteral("Name"), name}, {QStringLiteral("IsPublic"), isPublic}};
    co_await send(url(QStringLiteral("/Playlists/%1").arg(id)), "POST", accessToken,
                  QJsonDocument(body).toJson(QJsonDocument::Compact));
}

QCoro::Task<> JellyfinApi::addToPlaylist(QString songUri, QString playlistId, QString accessToken)
{
    co_await send(url(QStringLiteral("/Playlists/%1/Items").arg(playlistId),
                      userQuery({{QStringLiteral("ids"), itemId(songUri)}})),
                  "POST", accessToken);
}

QCoro::Task<> JellyfinApi::removeFromPlaylist(QString songUri, QString playlistId, QString accessToken)
{
    // a playlist holds entries, and the same song may be in it twice
    QStringList entries;
    for (const QJsonObject &item : co_await playlistEntries(playlistId, accessToken)) {
        if (idIn(item, QLatin1StringView("Id")) == itemId(songUri)) {
            entries.append(idIn(item, QLatin1StringView("PlaylistItemId")));
        }
    }
    if (entries.isEmpty()) {
        co_return;
    }
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("entryIds"), entries.join(u','));
    co_await send(url(QStringLiteral("/Playlists/%1/Items").arg(playlistId), query), "DELETE", accessToken);
}

QCoro::Task<> JellyfinApi::reorderPlaylist(QString playlistId, int rangeStart, int insertBefore, int length,
                                           QString accessToken)
{
    const QList<QJsonObject> entries = co_await playlistEntries(playlistId, accessToken);
    if (rangeStart < 0 || length <= 0 || rangeStart + length > entries.size()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData,
                           QStringLiteral("The playlist changed on the Jellyfin server. Open it again."));
    }
    // jellyfin moves one entry at a time, to where it stands once taken out
    const bool down = insertBefore > rangeStart;
    for (int offset = 0; offset < length; ++offset) {
        const QString entry = idIn(entries.at(rangeStart + offset), QLatin1StringView("PlaylistItemId"));
        const int target = down ? insertBefore - 1 : insertBefore + offset;
        co_await send(url(QStringLiteral("/Playlists/%1/Items/%2/Move/%3").arg(playlistId, entry).arg(target)), "POST",
                      accessToken);
    }
}

QCoro::Task<> JellyfinApi::setPlaylistImage(QString playlistId, QByteArray jpeg, QString accessToken)
{
    co_await send(url(QStringLiteral("/Items/%1/Images/Primary").arg(playlistId)), "POST", accessToken, jpeg.toBase64(),
                  "image/jpeg");
}

QCoro::Task<> JellyfinApi::deletePlaylist(QString id, QString accessToken)
{
    co_await send(url(QStringLiteral("/Items/%1").arg(id)), "DELETE", accessToken);
}

QCoro::Task<> JellyfinApi::setSaved(bool saved, QString uri, QString accessToken)
{
    co_await send(url(QStringLiteral("/UserFavoriteItems/%1").arg(itemId(uri)), userQuery()), saved ? "POST" : "DELETE",
                  accessToken);
}

QCoro::Task<QHash<QString, bool>> JellyfinApi::savedStatuses(QStringList uris, QString accessToken)
{
    QStringList ids;
    for (const QString &uri : uris.mid(0, 40)) {
        if (uri.startsWith(QLatin1StringView("jellyfin:track:"))) {
            ids.append(itemId(uri));
        }
    }
    QHash<QString, bool> result;
    if (ids.isEmpty()) {
        co_return result;
    }
    for (const QJsonObject &item : co_await items(QStringLiteral("/Items"),
                                                  userQuery({{QStringLiteral("ids"), ids.join(u',')}}), accessToken)) {
        result.insert(QStringLiteral("jellyfin:track:") + idIn(item, QLatin1StringView("Id")),
                      item.value(QLatin1StringView("UserData")).toObject().value(QLatin1StringView("IsFavorite")).toBool());
    }
    co_return result;
}

// --- playing -------------------------------------------------------------------------------

QCoro::Task<std::optional<Lyrics>> JellyfinApi::lyrics(QString trackId, QString accessToken)
{
    const QJsonObject answer = co_await sendJson(url(QStringLiteral("/Audio/%1/Lyrics").arg(trackId)), "GET", accessToken);
    // as an .lrc, which is what the server read them from more often than not
    QString lrc;
    for (const QJsonValue &value : answer.value(QLatin1StringView("Lyrics")).toArray()) {
        const QJsonObject line = value.toObject();
        if (line.value(QLatin1StringView("Start")).isDouble()) {
            const qint64 ms = line.value(QLatin1StringView("Start")).toInteger() / 10'000;
            lrc += QStringLiteral("[%1:%2.%3]")
                       .arg(ms / 60'000, 2, 10, QLatin1Char('0'))
                       .arg(ms / 1000 % 60, 2, 10, QLatin1Char('0'))
                       .arg(ms % 1000 / 10, 2, 10, QLatin1Char('0'));
        }
        lrc += text(line, QLatin1StringView("Text")) + u'\n';
    }
    std::optional<Lyrics> lyrics = Lyrics::fromLrc(lrc);
    if (lyrics) {
        lyrics->provider = QStringLiteral("Jellyfin");
    }
    co_return lyrics;
}

QCoro::Task<> JellyfinApi::reportPlayback(Report report, QString trackId, qint64 positionMs, bool paused,
                                          QString accessToken)
{
    const QString path = report == Report::Started ? QStringLiteral("/Sessions/Playing")
        : report == Report::Progress ? QStringLiteral("/Sessions/Playing/Progress")
                                     : QStringLiteral("/Sessions/Playing/Stopped");
    const QJsonObject body {{QStringLiteral("ItemId"), trackId},
                            {QStringLiteral("PositionTicks"), positionMs * 10'000},
                            {QStringLiteral("IsPaused"), paused},
                            {QStringLiteral("CanSeek"), true},
                            {QStringLiteral("PlayMethod"), QStringLiteral("DirectPlay")}};
    co_await send(url(path), "POST", accessToken, QJsonDocument(body).toJson(QJsonDocument::Compact));
}

QNetworkRequest JellyfinApi::streamRequest(const QString &trackId, const QString &accessToken) const
{
    // the file itself in every format the core decodes; anything else (opus,
    // wma...) the server turns into an mp3
    QUrlQuery query = userQuery({{QStringLiteral("deviceId"), encoded(m_deviceId)},
                                 {QStringLiteral("container"),
                                  QStringLiteral("mp3,flac,wav,aiff,m4a|aac,m4a|alac,m4b|aac,ogg|vorbis,oga|vorbis")},
                                 {QStringLiteral("transcodingContainer"), QStringLiteral("mp3")},
                                 {QStringLiteral("transcodingProtocol"), QStringLiteral("http")},
                                 {QStringLiteral("audioCodec"), QStringLiteral("mp3")},
                                 {QStringLiteral("maxStreamingBitrate"), QStringLiteral("140000000")},
                                 {QStringLiteral("audioBitRate"), QStringLiteral("320000")}});
    QNetworkRequest request = this->request(url(QStringLiteral("/Audio/%1/universal").arg(trackId), query), accessToken);
    request.setRawHeader("Accept", "*/*");
    return request;
}

} // namespace swift

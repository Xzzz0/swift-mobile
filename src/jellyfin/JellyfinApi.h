#pragma once

#include "playback/Lyrics.h"
#include "spotify/WebApi.h"

#include <QJsonObject>
#include <QNetworkRequest>
#include <QUrl>

#include <optional>

namespace swift {

/// a jellyfin server's library, answering the calls the spotify web api
/// answers (WebApi), so the library and every view read it the same way.
/// songs, albums, artists and playlists carry jellyfin's item ids, and a
/// song's uri is jellyfin:track: and its id. the access token goes in the
/// Authorization header only, never in an address.
class JellyfinApi : public WebApi {
public:
    struct Login {
        QUrl server;
        QString accessToken;
        QString userId;
        QString userName;
    };
    struct QuickConnect {
        QString secret;
        /// what the person types into a device already signed in
        QString code;
    };
    enum class Report { Started, Progress, Stopped };

    explicit JellyfinApi(QNetworkAccessManager *network);

    /// the server's base address out of whatever was typed or pasted:
    /// "host:8096", "http://host:8096/web/#/home",
    /// "https://host/jellyfin/web/index.html#/home" (-> https://host/jellyfin).
    /// invalid when it names no host
    static QUrl serverAddress(const QString &typed);

    /// how this app names itself to the server; the id stays the same so the
    /// server lists one device, not one for every launch
    void setDevice(const QString &id, const QString &name);
    /// the server and the user every library call is about
    void setAccount(const QUrl &server, const QString &userId, const QString &userName);
    QUrl server() const { return m_server; }
    QString userId() const { return m_userId; }
    QString userName() const { return m_userName; }

    // --- signing in, against any server ------------------------------------

    /// the address the server really answers at (a redirect to https is
    /// followed), once it has said it is a jellyfin server
    QCoro::Task<QUrl> findServer(QUrl server);
    QCoro::Task<Login> signIn(QUrl server, QString userName, QString password);
    QCoro::Task<bool> quickConnectEnabled(QUrl server);
    QCoro::Task<QuickConnect> beginQuickConnect(QUrl server);
    /// whether the code has been approved yet. throws once the server has
    /// forgotten it (it expired)
    QCoro::Task<bool> quickConnectApproved(QUrl server, QString secret);
    QCoro::Task<Login> finishQuickConnect(QUrl server, QString secret);
    QCoro::Task<> signOut(QString accessToken);

    // --- the library (WebApi) -------------------------------------------------

    QCoro::Task<Profile> profile(QString accessToken) override;
    QCoro::Task<QList<Playlist>> playlists(QString accessToken) override;
    QCoro::Task<QList<Song>> playlistSongs(QString playlistId, QString accessToken) override;
    QCoro::Task<QList<Song>> savedSongs(QString accessToken) override;
    QCoro::Task<int> savedSongTotal(QString accessToken) override;
    /// what was played last, and after it what was added last: a library
    /// nothing was played from yet still has a home
    QCoro::Task<QList<Song>> recentlyPlayed(QString accessToken) override;
    QCoro::Task<SearchResults> search(QString query, QString accessToken) override;
    QCoro::Task<Song> song(QString trackId, QString accessToken) override;
    QCoro::Task<QList<Song>> albumSongs(Album album, QString accessToken) override;
    QCoro::Task<QList<Album>> artistAlbums(Artist artist, QString accessToken) override;

    /// jellyfin playlists have no description
    QCoro::Task<Playlist> createPlaylist(QString name, QString description, bool isPublic, QString accessToken) override;
    QCoro::Task<> updatePlaylist(QString id, QString name, QString description, bool isPublic, QString accessToken) override;
    QCoro::Task<> addToPlaylist(QString songUri, QString playlistId, QString accessToken) override;
    QCoro::Task<> removeFromPlaylist(QString songUri, QString playlistId, QString accessToken) override;
    QCoro::Task<> reorderPlaylist(QString playlistId, int rangeStart, int insertBefore, int length,
                                  QString accessToken) override;
    /// only an administrator may set an image, the server refuses anyone else
    QCoro::Task<> setPlaylistImage(QString playlistId, QByteArray jpeg, QString accessToken) override;
    QCoro::Task<> deletePlaylist(QString id, QString accessToken) override;
    QCoro::Task<> setSaved(bool saved, QString uri, QString accessToken) override;
    QCoro::Task<QHash<QString, bool>> savedStatuses(QStringList uris, QString accessToken) override;

    // --- what spotify's session answers for spotify ------------------------------

    /// the artist's most played songs
    QCoro::Task<QList<Song>> artistTopSongs(Artist artist, QString accessToken);
    /// the server's own lyrics for a song, nullopt when it has none
    QCoro::Task<std::optional<Lyrics>> lyrics(QString trackId, QString accessToken);
    /// tells the server what plays, so it counts plays and knows what was
    /// played last
    QCoro::Task<> reportPlayback(Report report, QString trackId, qint64 positionMs, bool paused, QString accessToken);
    /// the song's audio: the file as it is when the core can decode it, an
    /// mp3 made by the server otherwise
    QNetworkRequest streamRequest(const QString &trackId, const QString &accessToken) const;

    /// `id` when it is one jellyfin would make, empty otherwise: ids become
    /// parts of addresses and names of cached files, and a server could send
    /// "../.." in one
    static QString checkedId(const QString &id);
    /// the item id at the end of a jellyfin: uri
    static QString itemId(const QString &uri) { return checkedId(uri.section(u':', -1)); }

    Song songFrom(const QJsonObject &item) const;
    Album albumFrom(const QJsonObject &item) const;
    Artist artistFrom(const QJsonObject &item) const;
    Playlist playlistFrom(const QJsonObject &item) const;

private:
    QUrl url(const QUrl &server, const QString &path, const QUrlQuery &query = {}) const;
    QUrl url(const QString &path, const QUrlQuery &query = {}) const { return url(m_server, path, query); }
    QUrl imageUrl(const QString &itemId, const QString &tag) const;
    QByteArray authorization(const QString &accessToken) const;
    QNetworkRequest request(const QUrl &url, const QString &accessToken) const;
    /// the answer's body. `finalUrl`, when given, is where it came from
    QCoro::Task<QByteArray> send(QUrl url, QByteArray method, QString accessToken, QByteArray body = {},
                                 QByteArray contentType = {}, QUrl *finalUrl = nullptr);
    QCoro::Task<QJsonObject> sendJson(QUrl url, QByteArray method, QString accessToken, QJsonObject body = {});
    /// every item of a list, a page at a time; `limit` stops early
    QCoro::Task<QList<QJsonObject>> items(QString path, QUrlQuery query, QString accessToken, int limit = -1);
    QCoro::Task<QList<Song>> songs(QUrlQuery query, QString accessToken, int limit = -1);
    /// a playlist's entries in order: each item with its PlaylistItemId
    QCoro::Task<QList<QJsonObject>> playlistEntries(QString playlistId, QString accessToken);
    QUrlQuery userQuery(std::initializer_list<std::pair<QString, QString>> items = {}) const;
    Login loginFrom(const QUrl &server, const QJsonObject &answer) const;

    QUrl m_server;
    QString m_userId;
    QString m_userName;
    QString m_deviceId = QStringLiteral("swift");
    QString m_deviceName = QStringLiteral("Swift");
};

} // namespace swift

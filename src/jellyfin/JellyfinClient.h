#pragma once

#include "core/Async.h"
#include "jellyfin/JellyfinApi.h"
#include "spotify/CredentialStore.h"

#include <QFile>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <memory>

class QNetworkReply;
class QQmlEngine;
class QJSEngine;

namespace swift {

class ErrorCenter;
class PlaybackController;
class Settings;

/// a song on its way from the server into the cache; whoever wants it waits
/// on the one download
class JellyfinDownload : public QObject {
    Q_OBJECT

public:
    static constexpr int kDone = -1;
    static constexpr int kWithdrawn = -2;

    QString id;
    QFile file;
    QPointer<QNetworkReply> reply;
    bool writeFailed = false;
    /// given up on purpose (another song was wanted), not by the network
    bool withdrawn = false;

    void withdraw();

signals:
    /// `outcome` is kDone with the file's path, kWithdrawn, or a
    /// SpotifyError::Kind with what to tell the person
    void finished(const QString &path, int outcome, const QString &message);
};

/// the person's jellyfin server as a second place music comes from, beside
/// spotify: the login (a token in the credential store, never the password),
/// whether it is the source in use, the songs it plays (fetched whole into a
/// cache and played as files, so seeking, the equalizer and the visualizers
/// work as they do for any file) and what it tells the server about them.
/// while it is the source, SpotifySession answers for it, so the library and
/// every view work as they do with spotify.
class JellyfinClient : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Jellyfin)
    QML_SINGLETON

    /// the library, search and songs come from jellyfin rather than spotify
    Q_PROPERTY(bool active READ isActive WRITE setActive NOTIFY activeChanged FINAL)
    Q_PROPERTY(bool connected READ isConnected NOTIFY connectedChanged FINAL)
    /// a sign-in is under way
    Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged FINAL)
    Q_PROPERTY(QString server READ server NOTIFY accountChanged FINAL)
    Q_PROPERTY(QString userName READ userName NOTIFY accountChanged FINAL)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged FINAL)
    /// why the last sign-in failed, for beside the form
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    /// the server last checked offers quick connect
    Q_PROPERTY(bool quickConnectAvailable READ quickConnectAvailable NOTIFY quickConnectChanged FINAL)
    /// the code to approve on a device already signed in, while one is waited on
    Q_PROPERTY(QString quickConnectCode READ quickConnectCode NOTIFY quickConnectChanged FINAL)

public:
    JellyfinClient(CredentialStore *credentials, QNetworkAccessManager *network, Settings *settings,
                   ErrorCenter *errors, QObject *parent = nullptr);
    ~JellyfinClient() override;

    static JellyfinClient *instance();
    static JellyfinClient *create(QQmlEngine *, QJSEngine *);

    bool isActive() const { return m_active; }
    void setActive(bool active);
    bool isConnected() const { return m_connected; }
    bool isBusy() const { return m_busy; }
    QString server() const { return m_api.server().toString(); }
    QString userName() const { return m_api.userName(); }
    QString status() const { return m_status; }
    QString error() const { return m_error; }
    bool quickConnectAvailable() const { return m_quickConnectAvailable; }
    QString quickConnectCode() const { return m_quickConnectCode; }

    /// signs in, keeps the token and makes jellyfin the source. the password
    /// is sent once and not kept
    Q_INVOKABLE void signIn(const QString &server, const QString &userName, const QString &password);
    /// finds out, a moment after the last call, whether `server` offers
    /// quick connect
    Q_INVOKABLE void checkQuickConnect(const QString &server);
    /// asks the server for a code and waits for it to be approved
    Q_INVOKABLE void beginQuickConnect(const QString &server);
    Q_INVOKABLE void cancelQuickConnect();
    /// forgets the login and what was cached of the server's songs
    Q_INVOKABLE void signOut();

    /// reads the saved login. the server is not asked: it answers, or
    /// refuses, when the library loads
    QCoro::Task<> restore();

    JellyfinApi &api() { return m_api; }
    QString accessToken() const { return m_accessToken; }
    /// what a request to the server came to: nullptr when it answered. a
    /// token the server refuses ends the login; an unreachable server only
    /// shows in the status
    void noteAnswer(const SpotifyError *error);

    /// the song as a file the core can play, downloading it first if it is
    /// not in the cache. throws Cancelled when another song was asked for
    /// meanwhile
    QCoro::Task<QString> fileFor(Song song);
    /// fetches the song that plays next while this one plays
    void prefetch(const Song &song);
    QCoro::Task<std::optional<Lyrics>> lyrics(Song song);
    /// reports what plays to the server: started, progress, stopped
    void attachPlayer(PlaybackController *player);

    QString cacheDirectory() const { return m_cacheDirectory; }
    void setCacheDirectory(const QString &directory) { m_cacheDirectory = directory; }
    /// in place of the song cache setting, for tests
    void setCacheLimitBytes(qint64 bytes) { m_cacheLimitBytes = bytes; }
    /// how often the server is asked whether a quick connect code was approved
    void setQuickConnectIntervalMs(int ms) { m_quickConnectIntervalMs = ms; }

signals:
    void activeChanged();
    void connectedChanged();
    void busyChanged();
    void accountChanged();
    void statusChanged();
    void errorChanged();
    void quickConnectChanged();
    /// a sign-in succeeded while jellyfin already was the source
    void signedIn();

private:
    QCoro::Task<> runSignIn(QString server, QString userName, QString password);
    QCoro::Task<> runCheckQuickConnect(QString server, quint64 serial);
    QCoro::Task<> runQuickConnect(QString server, quint64 serial);
    QCoro::Task<> runSignOut(QString accessToken);
    QCoro::Task<> keep();
    void adopt(const JellyfinApi::Login &login);
    void setConnected(bool connected);
    void setBusy(bool busy);
    void setStatus(const QString &status);
    void setError(const QString &error);
    void setQuickConnectCode(const QString &code);

    QString cachedFile(const QString &id) const;
    std::shared_ptr<JellyfinDownload> startDownload(const QString &id);
    void finishDownload(const std::shared_ptr<JellyfinDownload> &download);
    void pruneCache(const QString &keep);
    void clearCache();

    void syncReport();
    void sendReport(JellyfinApi::Report report, const QString &id, qint64 positionMs, bool paused);

    CredentialStore *m_credentials;
    QNetworkAccessManager *m_network;
    Settings *m_settings;
    ErrorCenter *m_errors;
    JellyfinApi m_api;

    bool m_active = false;
    bool m_connected = false;
    bool m_busy = false;
    QString m_accessToken;
    QString m_status = QStringLiteral("Not connected");
    QString m_error;
    bool m_quickConnectAvailable = false;
    QString m_quickConnectCode;
    quint64 m_quickConnectCheck = 0;
    quint64 m_quickConnectSerial = 0;
    int m_quickConnectIntervalMs = 3000;
    /// bumped by a sign-in or sign-out, so an older one changes nothing
    quint64 m_generation = 0;

    QString m_cacheDirectory;
    qint64 m_cacheLimitBytes = -1;
    QHash<QString, std::shared_ptr<JellyfinDownload>> m_downloads;
    QString m_lastServed;

    QPointer<PlaybackController> m_player;
    QTimer m_progressTimer;
    /// the song the server was told is playing, and which occurrence of it
    QString m_reportedId;
    quint64 m_reportedInstance = 0;
    qint64 m_reportedPositionMs = 0;
};

} // namespace swift

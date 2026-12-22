#pragma once

#include "core/PlaybackCore.h"

#include <QElapsedTimer>
#include <QStringList>

#include <functional>
#include <QQmlEngine>

#include <memory>
#include <optional>

namespace swift {

/// the official spotify app on the phone, steered through spotify's app
/// remote sdk (SpotifyApp.java on android, a fake in tests)
class SpotifyAppRemote {
public:
    virtual ~SpotifyAppRemote() = default;
    /// asks the person first where spotify wants their yes; answered by
    /// SpotifyAppCore::connectionChanged
    virtual void connect(const QString &clientId, const QString &redirectUri) = 0;
    virtual void disconnect() = 0;
    virtual void play(const QString &uri) = 0;
    virtual void pause() = 0;
    virtual void resume() = 0;
    virtual void seek(qint64 positionMs) = 0;
    virtual void skip(bool forward) = 0;
    virtual bool installed() const = 0;
    /// what the person's spotify developer app needs to know swift by
    virtual QString packageName() const = 0;
    virtual QString fingerprint() const = 0;
};

/// what the spotify app says it plays
struct SpotifyAppState {
    QString uri;
    QString name;
    QStringList artists;
    QStringList artistUris;
    QString album;
    QString albumUri;
    /// "spotify:image:<id>"
    QString image;
    qint64 durationMs = 0;
    qint64 positionMs = 0;
    bool paused = true;
};

/// plays spotify's songs through the spotify app, for accounts spotify gives
/// librespot no keys for ("error audio key 0 1"). the app plays them with its
/// own sound, so the equalizer, the visualizers, tempo and pitch, the tv and
/// the wi-fi jam's sound do not reach them.
///
/// switched off, or for anything but a spotify song, every call goes on to
/// `fallback`, the core that plays otherwise. swift keeps its own queue: the
/// app is handed one song at a time, and paused at its end before its
/// autoplay goes on.
class SpotifyAppCore : public PlaybackCore {
    Q_OBJECT
    QML_NAMED_ELEMENT(SpotifyApp)
    QML_SINGLETON

    /// there is a spotify app to play through here (android)
    Q_PROPERTY(bool available READ isAvailable CONSTANT FINAL)
    /// spotify's songs play through the app; kept in the settings
    Q_PROPERTY(bool enabled READ isEnabled WRITE setEnabled NOTIFY changed FINAL)
    Q_PROPERTY(bool installed READ isInstalled NOTIFY changed FINAL)
    Q_PROPERTY(bool connected READ isConnected NOTIFY changed FINAL)
    /// why the app could not be reached, the last time; empty once it was
    Q_PROPERTY(QString problem READ problem NOTIFY changed FINAL)
    Q_PROPERTY(QString packageName READ packageName CONSTANT FINAL)
    Q_PROPERTY(QString fingerprint READ fingerprint CONSTANT FINAL)

public:
    /// `remote` is null where there is no spotify app; `clientId` is the
    /// person's own spotify developer app's
    SpotifyAppCore(PlaybackCore *fallback, std::unique_ptr<SpotifyAppRemote> remote,
                   std::function<QString()> clientId, QObject *parent = nullptr);
    ~SpotifyAppCore() override;

    static SpotifyAppCore *create(QQmlEngine *, QJSEngine *);

    bool isAvailable() const { return bool(m_remote); }
    bool isEnabled() const { return m_enabled; }
    void setEnabled(bool enabled);
    bool isInstalled() const { return m_remote && m_remote->installed(); }
    bool isConnected() const { return m_connected; }
    QString problem() const { return m_problem; }
    QString packageName() const { return m_remote ? m_remote->packageName() : QString(); }
    QString fingerprint() const { return m_remote ? m_remote->fingerprint() : QString(); }

    /// whether the app plays this song. the phone's sound is the app's then:
    /// android gives it to one app at a time, and swift asking for it as well
    /// pauses the spotify app
    bool playsInApp(const QString &uri) const;

    /// from the remote, on any thread. `refused` is a no from the person or
    /// from spotify, which another try would only bring again
    void connectionChanged(bool connected, const QString &problem, bool refused);
    void stateChanged(const SpotifyAppState &state);

    QCoro::Task<QString> connectSession(QString accessToken, QString clientId) override;
    QCoro::Task<QString> connectStoredSession(QString login, QString clientId) override;
    void disconnectSession() override;
    void reset() override;
    quint64 generation() const override;

    QCoro::Task<> playTrack(QString spotifyUri) override;
    void preloadTrack(const QString &spotifyUri, bool preloadStandby) override;
    QCoro::Task<> crossfadeTrack(QString spotifyUri, quint32 durationMs) override;
    QCoro::Task<> playFile(QString path) override;
    QCoro::Task<> restartAudioOutput() override;
    QCoro::Task<QString> lyricsJson(QString spotifyUri) override;
    QCoro::Task<QString> playlistJson(QString playlistUri) override;
    QCoro::Task<QString> artistTopTracksJson(QString artistUri) override;
    QCoro::Task<QString> tracksJson(QString uris) override;
    QCoro::Task<QString> socialConnectJson(QString request) override;

    void play() override;
    void pause() override;
    void seek(quint32 positionMs) override;
    void setVolume(float volume) override;
    float volume() const override;
    void setStreamQuality(int kbps) override;
    void setAudioCache(const QString &path, qint64 limitBytes) override;
    void setPlaybackShaping(float tempo, float pitchSemitones, bool preservesPitch) override;
    void setEqualizer(const QList<float> &gainsDb) override;

    bool sessionIsValid() const override;
    bool audioOutputStalled() const override;
    quint32 playbackPositionMs() const override;
    quint32 playbackDurationMs() const override;
    bool takeEndOfTrack() override;

    bool playLiveBuffer(SwiftLiveBuffer *buffer) override;
    void stopLiveBuffer() override;
    quint32 liveOutputRate() const override;
    bool skipRemote(bool forward) override;
    bool playOnRemote(const QStringList &uris, int index, bool shuffle, bool repeat, bool repeatTrack) override;
    bool playOnOwnDevice(const QString &uri, int positionMs, bool playing) override;

    void setSpectrumEnabled(bool enabled) override;
    int spectrumLevels(float *out, int capacity) const override;

    /// what the redirect is that the app's login ends on
    static QString redirectUri();

signals:
    void changed();
    /// a state or a connection came in; what waiting calls wake on
    void heard();

private:
    /// the app plays this song, and not a file or a jellyfin song
    bool appInCharge() const { return m_enabled && m_appActive; }
    QCoro::Task<> ensureConnected(quint64 resets);
    void applyState(const SpotifyAppState &state);
    void songEnded();
    /// leaves the app paused, as nobody pressed pause there
    void quietApp();
    void throwIfStale(quint64 resets, quint64 request) const;
    qint64 positionNow() const;
    Song songFromState() const;

    PlaybackCore *m_fallback;
    std::unique_ptr<SpotifyAppRemote> m_remote;
    std::function<QString()> m_clientId;
    bool m_enabled = false;
    bool m_connected = false;
    bool m_connecting = false;
    bool m_refused = false;
    QString m_problem;

    /// spotify's songs go to the app now, not to the fallback
    bool m_appActive = false;
    SpotifyAppState m_state;
    QElapsedTimer m_stateAge;
    bool m_hasState = false;
    /// the song swift asked for, what the app calls it, and whether it started
    QString m_askedUri;
    QString m_expectedUri;
    bool m_expectedStarted = false;
    bool m_endOfTrack = false;
    /// since swift's last song ended; invalid once the next is asked for
    QElapsedTimer m_endedAt;
    /// something was picked in the spotify app, which goes on by itself
    bool m_remoteInCharge = false;
    int m_playsInFlight = 0;
    /// swift paused the app itself: its pause is nobody's press
    bool m_quieted = false;
    std::optional<bool> m_reportedPlaying;
    /// counts the states heard, so a wait can tell new ones from old
    quint64 m_states = 0;
    quint64 m_requests = 0;
    quint64 m_resets = 0;
};

} // namespace swift

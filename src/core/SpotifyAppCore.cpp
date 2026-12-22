#include "core/SpotifyAppCore.h"

#include "app/Settings.h"
#include "spotify/OAuthFlow.h"
#include "spotify/SpotifyError.h"

#include <QCoroSignal>
#include <QLoggingCategory>
#include <QScopeGuard>

#include <algorithm>

Q_LOGGING_CATEGORY(lcSpotifyApp, "swift.spotifyapp")

namespace swift {

namespace {

SpotifyAppCore *s_instance = nullptr;
const QString kSetting = QStringLiteral("playThroughSpotifyApp");

/// how long the app may take to start a song, and to say yes to swift
constexpr int kAskAgainAfterMs = 6'000;
constexpr int kLoadTimeoutMs = 20'000;
constexpr int kConnectTimeoutMs = 60'000;
/// a song that gives way this close to its end has ended
constexpr qint64 kEndSlackMs = 4'000;
/// what the app starts by itself this soon after a song's end is its autoplay
constexpr qint64 kAutoplayMs = 5'000;

} // namespace

SpotifyAppCore::SpotifyAppCore(PlaybackCore *fallback, std::unique_ptr<SpotifyAppRemote> remote,
                               std::function<QString()> clientId, QObject *parent)
    : PlaybackCore(parent)
    , m_fallback(fallback)
    , m_remote(std::move(remote))
    , m_clientId(std::move(clientId))
{
    if (!s_instance) {
        s_instance = this;
    }
    if (Settings *settings = Settings::instance(); settings && m_remote) {
        m_enabled = settings->value(kSetting).toBool();
    }
    connect(m_fallback, &PlaybackCore::remoteTrackStarted, this, &PlaybackCore::remoteTrackStarted);
    connect(m_fallback, &PlaybackCore::remotePlayingChanged, this, &PlaybackCore::remotePlayingChanged);
    connect(m_fallback, &PlaybackCore::remoteVolumeChanged, this, &PlaybackCore::remoteVolumeChanged);
    connect(m_fallback, &PlaybackCore::remoteEnded, this, &PlaybackCore::remoteEnded);
}

SpotifyAppCore::~SpotifyAppCore()
{
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

SpotifyAppCore *SpotifyAppCore::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

QString SpotifyAppCore::redirectUri()
{
    // the one the person's developer app has already, for the library's login
    return OAuthFlow::redirectUri().toString();
}

void SpotifyAppCore::setEnabled(bool enabled)
{
    enabled = enabled && m_remote;
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    qCInfo(lcSpotifyApp) << "playing through the spotify app:" << enabled;
    if (Settings *settings = Settings::instance()) {
        settings->setValue(kSetting, enabled);
    }
    if (!enabled && m_appActive) {
        quietApp();
        m_appActive = false;
        m_expectedStarted = false;
    }
    emit changed();
}

bool SpotifyAppCore::playsInApp(const QString &uri) const
{
    return m_enabled && uri.startsWith(QLatin1StringView("spotify:"));
}

// --- what the app says ----------------------------------------------------------------

void SpotifyAppCore::connectionChanged(bool connected, const QString &problem, bool refused)
{
    QMetaObject::invokeMethod(this, [this, connected, problem, refused] {
        qCInfo(lcSpotifyApp) << (connected ? "connected to the spotify app" : "no spotify app:") << problem;
        m_connected = connected;
        m_connecting = false;
        m_refused = refused;
        m_problem = connected ? QString() : problem;
        if (!connected && m_hasState) {
            // its song waits where it had got to
            SpotifyAppState still = m_state;
            still.positionMs = positionNow();
            still.paused = true;
            applyState(still);
        }
        emit changed();
        emit heard();
    }, Qt::QueuedConnection);
}

void SpotifyAppCore::stateChanged(const SpotifyAppState &state)
{
    QMetaObject::invokeMethod(this, [this, state] { applyState(state); }, Qt::QueuedConnection);
}

void SpotifyAppCore::applyState(const SpotifyAppState &state)
{
    const SpotifyAppState before = m_state;
    // how far the song before had got, just now
    const qint64 reached = positionNow();
    m_state = state;
    m_stateAge.restart();
    m_hasState = true;
    ++m_states;
    emit heard();
    if (!m_appActive || m_playsInFlight > 0) {
        return;
    }
    if (!m_remoteInCharge && state.uri == m_askedUri) {
        // something else, such as the autoplay, may have started before it
        m_expectedUri = m_askedUri;
    }
    const bool otherSong = !state.uri.isEmpty() && state.uri != m_expectedUri;
    if (m_expectedStarted && !m_remoteInCharge) {
        const bool atEnd = before.uri == m_expectedUri && before.durationMs > 0
            && reached >= before.durationMs - kEndSlackMs;
        // on to another song, or paused: back at the start, or still at the end
        if ((atEnd && (otherSong || (state.paused && state.positionMs < 1'000)))
            || (!otherSong && state.paused && state.durationMs > 0 && state.positionMs >= state.durationMs - 1'500)) {
            songEnded();
            return;
        }
    }
    if (otherSong && !state.paused && m_endedAt.isValid() && m_endedAt.elapsed() < kAutoplayMs) {
        // swift's queue says what follows, not the app's autoplay
        quietApp();
        return;
    }
    if (otherSong && !state.paused) {
        // picked in the spotify app: it goes on by its own queue
        qCInfo(lcSpotifyApp) << "playing" << state.uri << "as picked in the spotify app";
        m_remoteInCharge = true;
        m_expectedUri = state.uri;
        m_expectedStarted = true;
        m_quieted = false;
        m_reportedPlaying = true;
        emit remoteTrackStarted(songFromState());
        return;
    }
    if (m_quieted && state.paused) {
        return;
    }
    if (!state.paused) {
        m_quieted = false;
    }
    const bool playing = !state.paused;
    if (m_reportedPlaying != playing) {
        m_reportedPlaying = playing;
        emit remotePlayingChanged(playing);
    }
}

void SpotifyAppCore::songEnded()
{
    qCInfo(lcSpotifyApp) << "end of" << m_expectedUri;
    m_endOfTrack = true;
    m_endedAt.start();
    quietApp();
}

Song SpotifyAppCore::songFromState() const
{
    Song song;
    song.uri = m_state.uri;
    song.name = m_state.name;
    song.durationMs = int(m_state.durationMs);
    song.artists = m_state.artists.join(QStringLiteral(", "));
    for (qsizetype i = 0; i < m_state.artists.size(); ++i) {
        Artist artist;
        artist.name = m_state.artists.at(i);
        artist.uri = m_state.artistUris.value(i);
        artist.id = artist.uri.section(u':', 2);
        song.artistItems << artist;
    }
    song.albumName = m_state.album;
    song.albumUri = m_state.albumUri;
    song.albumId = song.albumUri.section(u':', 2);
    if (m_state.image.startsWith(QLatin1StringView("spotify:image:"))) {
        song.artworkUrl = QUrl(QStringLiteral("https://i.scdn.co/image/") + m_state.image.section(u':', 2));
    }
    return song;
}

qint64 SpotifyAppCore::positionNow() const
{
    if (!m_hasState) {
        return 0;
    }
    const qint64 position = m_state.positionMs + (m_state.paused ? 0 : m_stateAge.elapsed());
    return m_state.durationMs > 0 ? std::min(position, m_state.durationMs) : position;
}

void SpotifyAppCore::quietApp()
{
    if (m_remote && m_connected && m_hasState && !m_state.paused) {
        m_quieted = true;
        m_remote->pause();
    }
}

void SpotifyAppCore::throwIfStale(quint64 resets, quint64 request) const
{
    if (resets != m_resets) {
        throw Cancelled();
    }
    if (request != m_requests) {
        throw SpotifyError(SpotifyError::Kind::Superseded, QStringLiteral("superseded"));
    }
}

QCoro::Task<> SpotifyAppCore::ensureConnected(quint64 resets)
{
    if (m_connected) {
        co_return;
    }
    if (!isInstalled()) {
        m_problem = tr("The Spotify app is not installed.");
        emit changed();
        throw SpotifyError(SpotifyError::Kind::Core, m_problem);
    }
    const QString clientId = m_clientId ? m_clientId() : QString();
    if (clientId.isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::Core,
                           tr("Connect your Spotify library first: the Spotify app needs its Client ID."));
    }
    if (!m_connecting) {
        m_connecting = true;
        // enough of the id to tell which app on spotify's dashboard it is
        qCInfo(lcSpotifyApp) << "connecting to the spotify app, client id" << clientId.left(8);
        m_remote->connect(clientId, redirectUri());
    }
    QElapsedTimer waited;
    waited.start();
    while (!m_connected) {
        if (resets != m_resets) {
            throw Cancelled();
        }
        if (!m_connecting) {
            throw SpotifyError(m_refused ? SpotifyError::Kind::Forbidden : SpotifyError::Kind::Core,
                               tr("The Spotify app said no (%1). In your app on developer.spotify.com, tick Android and "
                                  "add Swift's package name and fingerprint exactly as Settings, Debugging shows them, "
                                  "capital letters included. If the Spotify app uses another account, add that one "
                                  "under User Management.")
                                   .arg(m_problem));
        }
        const qint64 remaining = kConnectTimeoutMs - waited.elapsed();
        if (remaining <= 0) {
            m_connecting = false;
            throw SpotifyError(SpotifyError::Kind::Core, tr("The Spotify app did not answer."));
        }
        co_await qCoro(this, &SpotifyAppCore::heard, std::chrono::milliseconds(remaining));
    }
}

// --- playing ---------------------------------------------------------------------------

QCoro::Task<> SpotifyAppCore::playTrack(QString spotifyUri)
{
    if (!playsInApp(spotifyUri)) {
        if (m_appActive) {
            quietApp();
            m_appActive = false;
        }
        co_await m_fallback->playTrack(spotifyUri);
        co_return;
    }
    const quint64 resets = m_resets;
    const quint64 request = ++m_requests;
    // the app's state is the old song's until this one starts
    ++m_playsInFlight;
    const auto settled = qScopeGuard([this] { --m_playsInFlight; });
    co_await ensureConnected(resets);
    throwIfStale(resets, request);

    if (!m_appActive) {
        try {
            m_fallback->pause();
        } catch (const SpotifyError &) {
        }
        m_appActive = true;
    }
    const QString before = m_hasState ? m_state.uri : QString();
    m_remoteInCharge = false;
    m_endOfTrack = false;
    m_endedAt.invalidate();
    m_expectedStarted = false;
    m_askedUri = spotifyUri;
    m_expectedUri = spotifyUri;
    m_quieted = false;
    m_remote->play(spotifyUri);
    const quint64 sentAt = m_states;
    bool askedAgain = false;
    QElapsedTimer waited;
    waited.start();
    for (;;) {
        throwIfStale(resets, request);
        if (!m_connected) {
            throw SpotifyError(SpotifyError::Kind::Core,
                               m_problem.isEmpty() ? tr("The Spotify app went away.") : m_problem);
        }
        // the app may play the song under another uri (relinked for the
        // country), so any new song that starts counts
        if (m_states > sentAt && !m_state.paused && m_state.positionMs < 10'000
            && (m_state.uri == spotifyUri || m_state.uri != before)) {
            break;
        }
        if (!askedAgain && waited.elapsed() >= kAskAgainAfterMs) {
            askedAgain = true;
            qCInfo(lcSpotifyApp) << "asking the spotify app again for" << spotifyUri;
            m_remote->play(spotifyUri);
        }
        const qint64 remaining = (askedAgain ? kLoadTimeoutMs : kAskAgainAfterMs) - waited.elapsed();
        if (remaining <= 0) {
            throw SpotifyError(SpotifyError::Kind::Core, tr("The Spotify app did not start the song."));
        }
        co_await qCoro(this, &SpotifyAppCore::heard, std::chrono::milliseconds(remaining));
    }
    m_expectedUri = m_state.uri;
    m_expectedStarted = true;
    m_reportedPlaying = true;
}

void SpotifyAppCore::preloadTrack(const QString &spotifyUri, bool preloadStandby)
{
    if (!playsInApp(spotifyUri)) {
        m_fallback->preloadTrack(spotifyUri, preloadStandby);
    }
}

QCoro::Task<> SpotifyAppCore::crossfadeTrack(QString spotifyUri, quint32 durationMs)
{
    if (!appInCharge()) {
        if (playsInApp(spotifyUri)) {
            co_await playTrack(spotifyUri);
        } else {
            co_await m_fallback->crossfadeTrack(spotifyUri, durationMs);
        }
        co_return;
    }
    // one song at a time: the next waits for this one to finish
    const quint64 resets = m_resets;
    const quint64 request = ++m_requests;
    while (appInCharge() && m_expectedStarted && !m_endOfTrack && m_connected && m_state.uri == m_expectedUri) {
        co_await qCoro(this, &SpotifyAppCore::heard, std::chrono::milliseconds(250));
        throwIfStale(resets, request);
    }
    co_await playTrack(spotifyUri);
}

QCoro::Task<> SpotifyAppCore::playFile(QString path)
{
    ++m_requests;
    if (m_appActive) {
        quietApp();
        m_appActive = false;
    }
    co_await m_fallback->playFile(path);
}

QCoro::Task<> SpotifyAppCore::restartAudioOutput()
{
    if (!appInCharge()) {
        co_await m_fallback->restartAudioOutput();
    }
}

void SpotifyAppCore::play()
{
    if (!appInCharge()) {
        m_fallback->play();
        return;
    }
    if (!m_connected) {
        throw SpotifyError(SpotifyError::Kind::Core, m_problem.isEmpty() ? tr("The Spotify app went away.") : m_problem);
    }
    m_quieted = false;
    m_reportedPlaying = true;
    m_remote->resume();
}

void SpotifyAppCore::pause()
{
    if (!appInCharge()) {
        m_fallback->pause();
        return;
    }
    m_reportedPlaying = false;
    if (m_connected) {
        m_remote->pause();
    }
}

void SpotifyAppCore::seek(quint32 positionMs)
{
    if (!appInCharge()) {
        m_fallback->seek(positionMs);
        return;
    }
    m_remote->seek(positionMs);
    // shown at once; the app's next state confirms it
    m_state.positionMs = positionMs;
    m_stateAge.restart();
    m_endOfTrack = false;
}

quint32 SpotifyAppCore::playbackPositionMs() const
{
    if (!appInCharge()) {
        return m_fallback->playbackPositionMs();
    }
    return quint32(m_endOfTrack ? m_state.durationMs : positionNow());
}

quint32 SpotifyAppCore::playbackDurationMs() const
{
    return appInCharge() ? quint32(m_state.durationMs) : m_fallback->playbackDurationMs();
}

bool SpotifyAppCore::takeEndOfTrack()
{
    if (!appInCharge()) {
        return m_fallback->takeEndOfTrack();
    }
    if (!m_endOfTrack) {
        return false;
    }
    m_endOfTrack = false;
    // once per song: whatever plays next sets it up again
    m_expectedStarted = false;
    return true;
}

bool SpotifyAppCore::audioOutputStalled() const
{
    return !appInCharge() && m_fallback->audioOutputStalled();
}

bool SpotifyAppCore::skipRemote(bool forward)
{
    if (appInCharge() && m_remoteInCharge && m_connected) {
        m_remote->skip(forward);
        return true;
    }
    return m_fallback->skipRemote(forward);
}

bool SpotifyAppCore::playLiveBuffer(SwiftLiveBuffer *buffer)
{
    if (m_appActive) {
        quietApp();
        m_appActive = false;
    }
    return m_fallback->playLiveBuffer(buffer);
}

int SpotifyAppCore::spectrumLevels(float *out, int capacity) const
{
    // the app's sound never passes through swift
    return appInCharge() ? 0 : m_fallback->spectrumLevels(out, capacity);
}

void SpotifyAppCore::reset()
{
    ++m_resets;
    if (m_remote && (m_connected || m_connecting)) {
        m_remote->disconnect();
    }
    m_connected = false;
    m_connecting = false;
    m_appActive = false;
    m_hasState = false;
    m_askedUri.clear();
    m_expectedUri.clear();
    m_expectedStarted = false;
    m_endOfTrack = false;
    m_endedAt.invalidate();
    m_remoteInCharge = false;
    m_reportedPlaying.reset();
    emit heard();
    emit changed();
    m_fallback->reset();
}

// --- left to the core that plays otherwise ------------------------------------------------

QCoro::Task<QString> SpotifyAppCore::connectSession(QString accessToken, QString clientId)
{
    co_return co_await m_fallback->connectSession(accessToken, clientId);
}

QCoro::Task<QString> SpotifyAppCore::connectStoredSession(QString login, QString clientId)
{
    co_return co_await m_fallback->connectStoredSession(login, clientId);
}

void SpotifyAppCore::disconnectSession()
{
    m_fallback->disconnectSession();
}

quint64 SpotifyAppCore::generation() const
{
    return m_fallback->generation();
}

QCoro::Task<QString> SpotifyAppCore::lyricsJson(QString spotifyUri)
{
    co_return co_await m_fallback->lyricsJson(spotifyUri);
}

QCoro::Task<QString> SpotifyAppCore::playlistJson(QString playlistUri)
{
    co_return co_await m_fallback->playlistJson(playlistUri);
}

QCoro::Task<QString> SpotifyAppCore::artistTopTracksJson(QString artistUri)
{
    co_return co_await m_fallback->artistTopTracksJson(artistUri);
}

QCoro::Task<QString> SpotifyAppCore::tracksJson(QString uris)
{
    co_return co_await m_fallback->tracksJson(uris);
}

QCoro::Task<QString> SpotifyAppCore::socialConnectJson(QString request)
{
    co_return co_await m_fallback->socialConnectJson(request);
}

void SpotifyAppCore::setVolume(float volume)
{
    // the app follows the phone's own volume
    m_fallback->setVolume(volume);
}

float SpotifyAppCore::volume() const
{
    return m_fallback->volume();
}

void SpotifyAppCore::setStreamQuality(int kbps)
{
    m_fallback->setStreamQuality(kbps);
}

void SpotifyAppCore::setAudioCache(const QString &path, qint64 limitBytes)
{
    m_fallback->setAudioCache(path, limitBytes);
}

void SpotifyAppCore::setPlaybackShaping(float tempo, float pitchSemitones, bool preservesPitch)
{
    m_fallback->setPlaybackShaping(tempo, pitchSemitones, preservesPitch);
}

void SpotifyAppCore::setEqualizer(const QList<float> &gainsDb)
{
    m_fallback->setEqualizer(gainsDb);
}

bool SpotifyAppCore::sessionIsValid() const
{
    return m_fallback->sessionIsValid();
}

void SpotifyAppCore::stopLiveBuffer()
{
    m_fallback->stopLiveBuffer();
}

quint32 SpotifyAppCore::liveOutputRate() const
{
    return m_fallback->liveOutputRate();
}

bool SpotifyAppCore::playOnRemote(const QStringList &uris, int index, bool shuffle, bool repeat, bool repeatTrack)
{
    return m_fallback->playOnRemote(uris, index, shuffle, repeat, repeatTrack);
}

bool SpotifyAppCore::playOnOwnDevice(const QString &uri, int positionMs, bool playing)
{
    return m_fallback->playOnOwnDevice(uri, positionMs, playing);
}

void SpotifyAppCore::setSpectrumEnabled(bool enabled)
{
    m_fallback->setSpectrumEnabled(enabled);
}

} // namespace swift

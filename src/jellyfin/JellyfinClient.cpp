#include "jellyfin/JellyfinClient.h"

#include "app/ErrorCenter.h"
#include "app/Paths.h"
#include "app/Settings.h"
#include "playback/PlaybackController.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QQmlEngine>
#include <QSysInfo>
#include <QUuid>
#include <QCoroSignal>
#include <QCoroTimer>

#include <algorithm>
#include <chrono>

namespace swift {

// nothing logged here carries the access token: only the server's own words
Q_LOGGING_CATEGORY(lcJellyfin, "swift.jellyfin")

namespace {

JellyfinClient *s_instance = nullptr;

const QString kSourceKey = QStringLiteral("musicSource");
const QString kDeviceKey = QStringLiteral("jellyfinDeviceId");
const QString kJellyfin = QStringLiteral("jellyfin");
const QString kPartSuffix = QStringLiteral(".part");

/// what the core should take the downloaded file for
QString extensionFor(const QString &contentType)
{
    static const QHash<QString, QString> known {
        {QStringLiteral("audio/mpeg"), QStringLiteral("mp3")},   {QStringLiteral("audio/mp3"), QStringLiteral("mp3")},
        {QStringLiteral("audio/flac"), QStringLiteral("flac")},  {QStringLiteral("audio/x-flac"), QStringLiteral("flac")},
        {QStringLiteral("audio/ogg"), QStringLiteral("ogg")},    {QStringLiteral("audio/vorbis"), QStringLiteral("ogg")},
        {QStringLiteral("audio/mp4"), QStringLiteral("m4a")},    {QStringLiteral("audio/x-m4a"), QStringLiteral("m4a")},
        {QStringLiteral("audio/aac"), QStringLiteral("m4a")},    {QStringLiteral("audio/wav"), QStringLiteral("wav")},
        {QStringLiteral("audio/x-wav"), QStringLiteral("wav")},  {QStringLiteral("audio/wave"), QStringLiteral("wav")},
        {QStringLiteral("audio/aiff"), QStringLiteral("aiff")},  {QStringLiteral("audio/x-aiff"), QStringLiteral("aiff")},
    };
    return known.value(contentType.section(u';', 0, 0).trimmed().toLower(), QStringLiteral("audio"));
}

QCoro::Task<> report(QPointer<JellyfinClient> client, JellyfinApi::Report kind, QString id, qint64 positionMs, bool paused)
{
    try {
        co_await client->api().reportPlayback(kind, id, positionMs, paused, client->accessToken());
    } catch (const SpotifyError &error) {
        // play counts are not worth an error on screen
        qCDebug(lcJellyfin).noquote() << "reporting playback:" << error.message();
    }
}

} // namespace

void JellyfinDownload::withdraw()
{
    withdrawn = true;
    if (reply) {
        reply->abort();
    }
}

JellyfinClient::JellyfinClient(CredentialStore *credentials, QNetworkAccessManager *network, Settings *settings,
                               ErrorCenter *errors, QObject *parent)
    : QObject(parent)
    , m_credentials(credentials)
    , m_network(network)
    , m_settings(settings)
    , m_errors(errors)
    , m_api(network)
    , m_active(settings->value(kSourceKey).toString() == kJellyfin)
    , m_cacheDirectory(paths::cacheDirectory() + QStringLiteral("/jellyfin"))
{
    if (!s_instance) {
        s_instance = this;
    }
    QString device = m_settings->value(kDeviceKey).toString();
    if (device.isEmpty()) {
        device = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_settings->setValue(kDeviceKey, device);
    }
    QString name = QSysInfo::machineHostName();
    if (name.isEmpty() || name == QLatin1StringView("localhost")) {
        name = QSysInfo::prettyProductName();
    }
    m_api.setDevice(device, name);

    m_progressTimer.setInterval(10'000);
    connect(&m_progressTimer, &QTimer::timeout, this, &JellyfinClient::syncReport);
}

JellyfinClient::~JellyfinClient()
{
    for (const auto &download : std::as_const(m_downloads)) {
        if (download->reply) {
            download->reply->disconnect(this);
            download->reply->abort();
        }
        download->file.remove();
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

JellyfinClient *JellyfinClient::instance()
{
    return s_instance;
}

JellyfinClient *JellyfinClient::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

// --- state ---------------------------------------------------------------------------

void JellyfinClient::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    m_settings->setValue(kSourceKey, active ? kJellyfin : QStringLiteral("spotify"));
    emit activeChanged();
}

void JellyfinClient::setConnected(bool connected)
{
    if (m_connected != connected) {
        m_connected = connected;
        emit connectedChanged();
    }
}

void JellyfinClient::setBusy(bool busy)
{
    if (m_busy != busy) {
        m_busy = busy;
        emit busyChanged();
    }
}

void JellyfinClient::setStatus(const QString &status)
{
    if (m_status != status) {
        m_status = status;
        emit statusChanged();
    }
}

void JellyfinClient::setError(const QString &error)
{
    if (m_error != error) {
        m_error = error;
        emit errorChanged();
    }
}

void JellyfinClient::setQuickConnectCode(const QString &code)
{
    if (m_quickConnectCode != code) {
        m_quickConnectCode = code;
        emit quickConnectChanged();
    }
}

void JellyfinClient::noteAnswer(const SpotifyError *error)
{
    if (!m_connected) {
        return;
    }
    if (!error) {
        setStatus(QStringLiteral("Connected"));
    } else if (error->kind() == SpotifyError::Kind::Unauthorized) {
        // revoked on the server, or its device entry deleted. the address
        // and the name stay, for signing in again
        qCWarning(lcJellyfin) << "the server refused the saved login";
        ++m_generation;
        m_accessToken.clear();
        detach(keep());
        setStatus(QStringLiteral("Signed out by the server"));
        setConnected(false);
        m_errors->show(QStringLiteral("Jellyfin signed Swift out. Sign in again to continue."));
    } else if (error->kind() == SpotifyError::Kind::RequestFailed) {
        setStatus(QStringLiteral("Server unreachable"));
    }
}

// --- signing in ------------------------------------------------------------------------

QCoro::Task<> JellyfinClient::restore()
{
    std::optional<StoredCredentials> saved;
    try {
        saved = co_await m_credentials->load(CredentialStore::Account::Jellyfin);
    } catch (const SpotifyError &error) {
        qCWarning(lcJellyfin).noquote() << "reading the saved login:" << error.message();
        m_errors->show(error.message());
        co_return;
    }
    if (!saved || saved->server.isEmpty()) {
        co_return;
    }
    m_api.setAccount(QUrl(saved->server), saved->userId, saved->userName);
    emit accountChanged();
    if (!saved->accessToken.isEmpty()) {
        m_accessToken = saved->accessToken;
        setStatus(QStringLiteral("Connected"));
        setConnected(true);
    }
}

QCoro::Task<> JellyfinClient::keep()
{
    StoredCredentials credentials;
    credentials.server = m_api.server().toString();
    credentials.userId = m_api.userId();
    credentials.userName = m_api.userName();
    credentials.accessToken = m_accessToken;
    try {
        co_await m_credentials->save(CredentialStore::Account::Jellyfin, credentials);
    } catch (const SpotifyError &error) {
        qCWarning(lcJellyfin).noquote() << "keeping the login:" << error.message();
        m_errors->show(error.message());
    }
}

void JellyfinClient::adopt(const JellyfinApi::Login &login)
{
    // songs cached from another server or for another user are not this one's
    if (login.server != m_api.server() || login.userId != m_api.userId()) {
        clearCache();
    }
    m_api.setAccount(login.server, login.userId, login.userName);
    m_accessToken = login.accessToken;
    emit accountChanged();
    setError({});
    setStatus(QStringLiteral("Connected"));
    detach(keep());
    const bool wasActive = m_active;
    setConnected(true);
    // signing in is choosing it
    if (wasActive) {
        emit signedIn();
    } else {
        setActive(true);
    }
}

void JellyfinClient::signIn(const QString &server, const QString &userName, const QString &password)
{
    if (!m_busy) {
        detach(runSignIn(server, userName, password));
    }
}

QCoro::Task<> JellyfinClient::runSignIn(QString server, QString userName, QString password)
{
    const QPointer<JellyfinClient> self(this);
    const quint64 generation = ++m_generation;
    setBusy(true);
    setError({});
    QString failure;
    try {
        if (userName.trimmed().isEmpty()) {
            throw SpotifyError(SpotifyError::Kind::Session, QStringLiteral("Enter your Jellyfin username."));
        }
        const JellyfinApi::Login login = co_await m_api.signIn(JellyfinApi::serverAddress(server), userName.trimmed(), password);
        if (!self || generation != m_generation) {
            co_return;
        }
        adopt(login);
    } catch (const SpotifyError &error) {
        failure = error.message();
    }
    if (!self || generation != m_generation) {
        co_return;
    }
    if (!failure.isNull()) {
        qCWarning(lcJellyfin).noquote() << "signing in:" << failure;
        setError(failure);
    }
    setBusy(false);
}

void JellyfinClient::checkQuickConnect(const QString &server)
{
    detach(runCheckQuickConnect(server, ++m_quickConnectCheck));
}

QCoro::Task<> JellyfinClient::runCheckQuickConnect(QString server, quint64 serial)
{
    const QPointer<JellyfinClient> self(this);
    // not for every letter typed
    co_await QCoro::sleepFor(std::chrono::milliseconds(std::min(500, m_quickConnectIntervalMs)));
    if (!self || serial != m_quickConnectCheck) {
        co_return;
    }
    bool available = false;
    try {
        const QUrl address = JellyfinApi::serverAddress(server);
        if (address.isValid()) {
            available = co_await m_api.quickConnectEnabled(co_await m_api.findServer(address));
        }
    } catch (const SpotifyError &) {
        // no server there, or not yet: nothing to offer
    }
    if (self && serial == m_quickConnectCheck && m_quickConnectAvailable != available) {
        m_quickConnectAvailable = available;
        emit quickConnectChanged();
    }
}

void JellyfinClient::beginQuickConnect(const QString &server)
{
    if (!m_busy) {
        detach(runQuickConnect(server, ++m_quickConnectSerial));
    }
}

QCoro::Task<> JellyfinClient::runQuickConnect(QString server, quint64 serial)
{
    const QPointer<JellyfinClient> self(this);
    const quint64 generation = ++m_generation;
    const auto current = [&] { return self && serial == m_quickConnectSerial && generation == m_generation; };
    setBusy(true);
    setError({});
    QString failure;
    try {
        const QUrl address = co_await m_api.findServer(JellyfinApi::serverAddress(server));
        if (!current()) {
            co_return;
        }
        const JellyfinApi::QuickConnect started = co_await m_api.beginQuickConnect(address);
        if (!current()) {
            co_return;
        }
        setQuickConnectCode(started.code);
        // the server forgets a code after ten minutes, and says so; this is
        // for one that never does
        QElapsedTimer waited;
        waited.start();
        for (;;) {
            co_await QCoro::sleepFor(std::chrono::milliseconds(m_quickConnectIntervalMs));
            if (!current()) {
                co_return;
            }
            bool approved = false;
            bool expired = waited.elapsed() > 15 * 60 * 1000;
            try {
                approved = co_await m_api.quickConnectApproved(address, started.secret);
            } catch (const SpotifyError &error) {
                // a server that could not be reached this once is asked again
                if (error.kind() != SpotifyError::Kind::RequestFailed) {
                    expired = true;
                }
            }
            if (!current()) {
                co_return;
            }
            if (expired) {
                throw SpotifyError(SpotifyError::Kind::Session, QStringLiteral("The Quick Connect code expired. Try again."));
            }
            if (approved) {
                const JellyfinApi::Login login = co_await m_api.finishQuickConnect(address, started.secret);
                if (!current()) {
                    co_return;
                }
                adopt(login);
                break;
            }
        }
    } catch (const SpotifyError &error) {
        failure = error.message();
    }
    if (!current()) {
        co_return;
    }
    if (!failure.isNull()) {
        qCWarning(lcJellyfin).noquote() << "quick connect:" << failure;
        setError(failure);
    }
    setQuickConnectCode({});
    setBusy(false);
}

void JellyfinClient::cancelQuickConnect()
{
    if (m_quickConnectCode.isEmpty()) {
        return;
    }
    ++m_quickConnectSerial;
    setQuickConnectCode({});
    setBusy(false);
}

void JellyfinClient::signOut()
{
    const QString accessToken = std::exchange(m_accessToken, {});
    ++m_generation;
    ++m_quickConnectSerial;
    setQuickConnectCode({});
    setBusy(false);
    if (!m_reportedId.isEmpty()) {
        m_reportedId.clear();
        m_progressTimer.stop();
    }
    clearCache();
    setStatus(QStringLiteral("Not connected"));
    setConnected(false);
    // back to spotify, which shows its own setup if it is not signed in either
    setActive(false);
    detach(runSignOut(accessToken));
}

QCoro::Task<> JellyfinClient::runSignOut(QString accessToken)
{
    const QPointer<JellyfinClient> self(this);
    try {
        co_await m_credentials->remove(CredentialStore::Account::Jellyfin);
    } catch (const SpotifyError &error) {
        qCWarning(lcJellyfin).noquote() << "forgetting the login:" << error.message();
        if (self) {
            m_errors->show(error.message());
        }
    }
    if (!self || accessToken.isEmpty()) {
        co_return;
    }
    try {
        // the server forgets the token too; if it cannot be reached, the
        // token is gone from here all the same
        co_await m_api.signOut(accessToken);
    } catch (const SpotifyError &error) {
        qCInfo(lcJellyfin).noquote() << "telling the server:" << error.message();
    }
}

// --- songs -----------------------------------------------------------------------------

QString JellyfinClient::cachedFile(const QString &id) const
{
    const QDir directory(m_cacheDirectory);
    for (const QString &name : directory.entryList({id + QStringLiteral(".*")}, QDir::Files)) {
        if (!name.endsWith(kPartSuffix)) {
            return directory.filePath(name);
        }
    }
    return {};
}

QCoro::Task<QString> JellyfinClient::fileFor(Song song)
{
    const QString id = JellyfinApi::itemId(song.uri);
    if (id.isEmpty()) {
        throw SpotifyError(SpotifyError::Kind::InvalidData, QStringLiteral("Jellyfin could not find this."));
    }
    if (const QString cached = cachedFile(id); !cached.isEmpty()) {
        // played again: the last to go when the cache is full
        QFile file(cached);
        if (file.open(QIODevice::ReadWrite)) {
            file.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        }
        m_lastServed = cached;
        co_return cached;
    }
    if (!m_connected) {
        throw SpotifyError(SpotifyError::Kind::Session, QStringLiteral("Sign in to Jellyfin in Settings to play this song."));
    }
    // only what is wanted now loads: a song skipped past would only take its share of the line
    const auto others = m_downloads.values();
    for (const auto &download : others) {
        if (download->id != id) {
            download->withdraw();
        }
    }
    std::shared_ptr<JellyfinDownload> download = m_downloads.value(id);
    if (!download) {
        download = startDownload(id);
    }
    const auto [path, outcome, message] = co_await qCoro(download.get(), &JellyfinDownload::finished);
    if (outcome == JellyfinDownload::kWithdrawn) {
        throw Cancelled();
    }
    if (outcome != JellyfinDownload::kDone) {
        throw SpotifyError(SpotifyError::Kind(outcome), message);
    }
    m_lastServed = path;
    co_return path;
}

void JellyfinClient::prefetch(const Song &song)
{
    const QString id = JellyfinApi::itemId(song.uri);
    if (!id.isEmpty() && m_connected && m_downloads.isEmpty() && cachedFile(id).isEmpty()) {
        startDownload(id);
    }
}

std::shared_ptr<JellyfinDownload> JellyfinClient::startDownload(const QString &id)
{
    const auto download = std::make_shared<JellyfinDownload>();
    download->id = id;
    QDir().mkpath(m_cacheDirectory);
    download->file.setFileName(m_cacheDirectory + u'/' + id + kPartSuffix);
    download->writeFailed = !download->file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    QNetworkReply *reply = m_network->get(m_api.streamRequest(id, m_accessToken));
    download->reply = reply;
    // written as it arrives: a lossless song is not held in memory whole
    connect(reply, &QNetworkReply::readyRead, download.get(), [raw = download.get()] {
        const QByteArray chunk = raw->reply->readAll();
        if (!raw->writeFailed && raw->file.write(chunk) != chunk.size()) {
            raw->writeFailed = true;
            raw->reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, download] { finishDownload(download); });
    m_downloads.insert(id, download);
    return download;
}

void JellyfinClient::finishDownload(const std::shared_ptr<JellyfinDownload> &download)
{
    m_downloads.remove(download->id);
    QNetworkReply *reply = download->reply;
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool complete = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
    if (complete && !download->writeFailed) {
        const QByteArray rest = reply->readAll();
        download->writeFailed = download->file.write(rest) != rest.size() || !download->file.flush();
    }
    download->file.close();

    if (complete && !download->writeFailed) {
        const QString path = m_cacheDirectory + u'/' + download->id + u'.'
            + extensionFor(reply->header(QNetworkRequest::ContentTypeHeader).toString());
        QFile::remove(path);
        if (download->file.rename(path)) {
            noteAnswer(nullptr);
            pruneCache(path);
            emit download->finished(path, JellyfinDownload::kDone, {});
            return;
        }
        download->writeFailed = true;
    }
    download->file.remove();
    if (download->writeFailed) {
        emit download->finished({}, int(SpotifyError::Kind::RequestFailed),
                                QStringLiteral("Could not keep the song from Jellyfin: no room left on this device?"));
    } else if (download->withdrawn) {
        emit download->finished({}, JellyfinDownload::kWithdrawn, {});
    } else if (status == 401) {
        const SpotifyError refused(SpotifyError::Kind::Unauthorized,
                                   QStringLiteral("Jellyfin no longer accepts this login. Sign in again in Settings."));
        noteAnswer(&refused);
        emit download->finished({}, int(refused.kind()), refused.message());
    } else if (status == 0) {
        const SpotifyError unreachable(SpotifyError::Kind::RequestFailed,
                                       QStringLiteral("Could not reach the Jellyfin server: %1").arg(reply->errorString()));
        noteAnswer(&unreachable);
        emit download->finished({}, int(unreachable.kind()), unreachable.message());
    } else {
        emit download->finished({}, int(SpotifyError::Kind::InvalidResponse),
                                QStringLiteral("Jellyfin could not send this song (HTTP %1).").arg(status));
    }
}

void JellyfinClient::pruneCache(const QString &keep)
{
    // as much as spotify's songs may take, by the same setting
    const qint64 limit = m_cacheLimitBytes >= 0 ? m_cacheLimitBytes
                                                : qint64(m_settings->songCacheMegabytes()) * 1000 * 1000;
    QFileInfoList files = QDir(m_cacheDirectory).entryInfoList(QDir::Files, QDir::Time | QDir::Reversed);
    qint64 total = 0;
    for (const QFileInfo &file : std::as_const(files)) {
        total += file.size();
    }
    for (const QFileInfo &file : std::as_const(files)) {
        if (total <= limit) {
            break;
        }
        const QString path = file.absoluteFilePath();
        if (path == keep || path == m_lastServed || path.endsWith(kPartSuffix)) {
            continue;
        }
        if (QFile::remove(path)) {
            total -= file.size();
        }
    }
}

void JellyfinClient::clearCache()
{
    const auto downloads = m_downloads.values();
    for (const auto &download : downloads) {
        download->withdraw();
    }
    QDir directory(m_cacheDirectory);
    for (const QString &name : directory.entryList(QDir::Files)) {
        directory.remove(name);
    }
    m_lastServed.clear();
}

QCoro::Task<std::optional<Lyrics>> JellyfinClient::lyrics(Song song)
{
    if (!m_connected) {
        co_return std::nullopt;
    }
    try {
        co_return co_await m_api.lyrics(JellyfinApi::itemId(song.uri), m_accessToken);
    } catch (const SpotifyError &error) {
        // none for this song is the usual answer
        qCDebug(lcJellyfin).noquote() << "lyrics:" << error.message();
    }
    co_return std::nullopt;
}

// --- telling the server what plays ---------------------------------------------------------

void JellyfinClient::attachPlayer(PlaybackController *player)
{
    m_player = player;
    connect(player, &PlaybackController::currentSongChanged, this, &JellyfinClient::syncReport);
    connect(player, &PlaybackController::playingChanged, this, &JellyfinClient::syncReport);
    // where the song had got to, kept for when it is replaced: by then the
    // player is already at the start of the next
    connect(player, &PlaybackController::positionChanged, this, [this] {
        if (!m_reportedId.isEmpty() && m_player->currentSong().instanceId == m_reportedInstance) {
            m_reportedPositionMs = m_player->positionMs();
        }
    });
}

void JellyfinClient::syncReport()
{
    if (!m_player) {
        return;
    }
    const Song song = m_player->currentSong();
    const bool playing = m_player->isPlaying();
    const QString id = song.isJellyfin() && m_connected ? JellyfinApi::itemId(song.uri) : QString();
    if (!m_reportedId.isEmpty() && (id != m_reportedId || song.instanceId != m_reportedInstance)) {
        sendReport(JellyfinApi::Report::Stopped, m_reportedId, m_reportedPositionMs, false);
        m_reportedId.clear();
        m_progressTimer.stop();
    }
    if (id.isEmpty()) {
        return;
    }
    if (m_reportedId.isEmpty()) {
        // a song only loading, or restored and waiting for play, was not played
        if (!playing) {
            return;
        }
        m_reportedId = id;
        m_reportedInstance = song.instanceId;
        m_reportedPositionMs = m_player->positionMs();
        sendReport(JellyfinApi::Report::Started, id, m_reportedPositionMs, false);
    } else {
        m_reportedPositionMs = m_player->positionMs();
        sendReport(JellyfinApi::Report::Progress, id, m_reportedPositionMs, !playing);
    }
    if (playing) {
        m_progressTimer.start();
    } else {
        m_progressTimer.stop();
    }
}

void JellyfinClient::sendReport(JellyfinApi::Report kind, const QString &id, qint64 positionMs, bool paused)
{
    if (!m_accessToken.isEmpty()) {
        detach(report(this, kind, id, positionMs, paused));
    }
}

} // namespace swift

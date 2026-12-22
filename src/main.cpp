#include "app/AppController.h"
#include "app/ErrorCenter.h"
#include "app/Fonts.h"
#include "app/Paths.h"
#include "app/Settings.h"
#include "system/DiscordPresence.h"
#include "app/Translations.h"
#include "artwork/ArtworkCache.h"
#include "audio/AudioShaping.h"
#include "core/RustCore.h"
#include "core/SpotifyAppCore.h"
#include "library/LibraryStore.h"
#include "library/LocalLibrary.h"
#include "playback/Lyrics.h"
#include "playback/PlaybackController.h"
#include "render/SpectrumSource.h"
#include "spotify/CredentialStore.h"
#include "spotify/SpotifySession.h"
#include "system/SingleInstance.h"
#include "theme/PlayerStyle.h"
#include "jam/JamSession.h"
#include "app/LogRecorder.h"
#include "jam/WifiJam.h"
#include "jellyfin/JellyfinClient.h"
#include "theme/Theme.h"

#ifdef SWIFT_HAS_SOLOIST
#include "soloist/SoloistCore.h"
#endif
#if defined(SWIFT_HAS_DBUS) && defined(Q_OS_LINUX)
#include "system/dbus/Mpris.h"
#include "system/dbus/SleepMonitor.h"
#endif
#if defined(SWIFT_DESKTOP_INTEGRATION) && defined(SWIFT_HAS_DBUS) && defined(Q_OS_LINUX)
#include "system/linux/AudioDeviceMonitor.h"
#endif
#ifdef Q_OS_MACOS
#include "system/macos/MacWindow.h"
#include "system/macos/NowPlaying.h"
#endif
#ifdef Q_OS_WIN
#include "system/windows/WindowsIntegration.h"
#endif
#ifdef Q_OS_ANDROID
#include "system/android/AndroidMedia.h"
#include "system/android/SpotifyAppBridge.h"
#endif
#include "update/Updater.h"
#include "cast/TvCast.h"

#include <QDateTime>

// qt counts android as linux, too
#if (defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)) || defined(Q_OS_WIN)
#include <QApplication>
#else
#include <QGuiApplication>
#endif
#include <QEvent>
#include <QIcon>
#include <QPlatformSurfaceEvent>
#include <QSet>
#include <QWindow>
#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QSocketNotifier>
#include <QStyleHints>
#include <QWheelEvent>
#include <QtQml/qqmlextensionplugin.h>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef Q_OS_MACOS
#include <mach-o/dyld.h>
#include <unistd.h>

#include <climits>
#include <cstdint>
#include <cstdlib>
#endif

Q_IMPORT_QML_PLUGIN(SwiftPlugin)

using namespace swift;

namespace {

#ifdef Q_OS_UNIX
int s_quitSignals[2] = {-1, -1};

void forwardQuitSignal(int)
{
    const char byte = 1;
    [[maybe_unused]] const ssize_t written = ::write(s_quitSignals[1], &byte, 1);
}

/// a terminate (a kill, the session ending) quits as the menu does, rather
/// than stopping dead: what is still being kept gets written first, a spotify
/// login just rotated above all. a second one stops it at once
void quitGracefullyOnSignals(QCoreApplication &application)
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, s_quitSignals) != 0) {
        return;
    }
    auto *notifier = new QSocketNotifier(s_quitSignals[0], QSocketNotifier::Read, &application);
    QObject::connect(notifier, &QSocketNotifier::activated, &application, [notifier] {
        notifier->setEnabled(false);
        char byte = 0;
        [[maybe_unused]] const ssize_t read = ::read(s_quitSignals[0], &byte, 1);
        for (const int signal : {SIGTERM, SIGHUP, SIGINT}) {
            std::signal(signal, SIG_DFL);
        }
        QCoreApplication::quit();
    });
    struct sigaction action {};
    action.sa_handler = forwardQuitSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    for (const int signal : {SIGTERM, SIGHUP, SIGINT}) {
        sigaction(signal, &action, nullptr);
    }
}
#endif

/// how the scene graph keeps what it draws, set before anything is drawn.
/// a variable already in the environment wins, for measuring
void tuneSceneGraph()
{
    const auto fallback = [](const char *name, const char *value) {
        if (!qEnvironmentVariableIsSet(name)) {
            qputenv(name, value);
        }
    };
    // the shared texture small images are packed into is sized from the
    // window, rounded up to a power of two: 4096 by 2048, 32 MB of video
    // memory, for a retina window the main one's size. the only images the
    // app shows in any number are covers, drawn through a shader that cannot
    // read from it, so qt copied each small one back out into a texture of
    // its own and kept the shared one (4 MB at 1024 square) besides: nothing
    // goes in it, and it is kept small should anything ever do
    fallback("QSG_ATLAS_WIDTH", "64");
    fallback("QSG_ATLAS_HEIGHT", "64");
    fallback("QSG_ATLAS_SIZE_LIMIT", "1");
    // a decoded image is let go of once it is on the gpu, rather than kept
    // in memory beside its texture for as long as it shows: every cover on
    // screen was held twice. a window that draws an image another window
    // already drew loads its own (ArtworkImage.cache)
    fallback("QSG_TRANSIENT_IMAGES", "1");
    // icons are drawn into their atlas by a painter (MaterialSymbol), which
    // draws a glyph over 64 pixels by filling its outline rather than by the
    // platform's rasteriser, as qt's own text does at any size: a big
    // outlined icon came out a tenth lighter than it did as text
    fallback("QT_MAX_CACHED_GLYPH_SIZE", "512");
}

#ifdef Q_OS_MACOS
/// macos's allocator keeps what a process frees for its next allocations,
/// spread over fronts for each thread and cluster of cores: a third of the
/// heap's pages held nothing live, and counted against the app all the same.
/// asked as the process starts to favour space (MallocSpaceEfficient), it
/// holds a fraction of that, and the window draws no slower. it reads the
/// variable only then: the bundle sets it for a launch from the finder or
/// the dock (LSEnvironment), and a launch without it starts over with it
void startCompact(char *argv[])
{
    if (std::getenv("MallocSpaceEfficient") != nullptr) {
        return;
    }
    setenv("MallocSpaceEfficient", "1", 1);
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) == 0) {
        execv(path, argv);
    }
    // it could not start over; it carries on as it is
}

/// every window's metal layer keeps two drawables, and its view reports a
/// colour space that keeps its profile at hand (MacWindow.h). set as its
/// surface is made, and again when it is first shown, as the layer and the
/// frame may come only then
class WindowTuner : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *object, QEvent *event) override
    {
        const bool created = event->type() == QEvent::PlatformSurface
            && static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated;
        if (created || event->type() == QEvent::Expose) {
            if (auto *window = qobject_cast<QWindow *>(object)) {
                tune(window, m_drawables, macos::limitDrawables);
                tune(window, m_colorSpaces, macos::holdColorSpace);
            }
        }
        return false;
    }

private:
    void tune(QWindow *window, QSet<QWindow *> &done, bool (*step)(QWindow *))
    {
        if (done.contains(window) || !step(window)) {
            return;
        }
        done.insert(window);
        connect(window, &QObject::destroyed, this, [&done, window] { done.remove(window); });
    }

    QSet<QWindow *> m_drawables;
    QSet<QWindow *> m_colorSpaces;
};
#endif

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
/// alsa audio streams routing through pipewire or pulseaudio default to generic
/// labels like "PipeWire ALSA [swift]" or "PulseAudio ALSA [swift]".
/// these variables tell their alsa plugins to present the stream as Swift
/// with its application icon and music media role in pavucontrol and mixers
void setupAudioEnvironment()
{
    if (!qEnvironmentVariableIsSet("PIPEWIRE_ALSA")) {
        qputenv("PIPEWIRE_ALSA",
                "{ application.name=\"Swift\" application.icon-name=\"swift\" node.name=\"Swift\" "
                "node.description=\"Swift\" media.name=\"Playback\" media.role=\"music\" }");
    }
    if (!qEnvironmentVariableIsSet("PULSE_PROP")) {
        qputenv("PULSE_PROP", "application.name=Swift application.icon_name=swift media.role=music");
    }
}
#endif

/// a high resolution wheel (logitech's, among others) reports each notch as
/// several small events, eight of 15 on a g502. flickable starts its scroll
/// afresh with each, from wherever the last one has got to, so a notch moved
/// a third of the distance a plain wheel's does. the small ones are held back
/// here and passed on as whole notches; a touchpad's, which come in phases,
/// go straight through
class WheelNotches : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() != QEvent::Wheel || m_forwarding || !object->isWindowType()) {
            return false;
        }
        const auto *wheel = static_cast<const QWheelEvent *>(event);
        if (wheel->phase() != Qt::NoScrollPhase || wheel->source() != Qt::MouseEventNotSynthesized) {
            return false;
        }
        const QPoint delta = wheel->angleDelta();
        // what is left of a notch is dropped once the wheel turns back, or
        // rests long enough that it was never going to be finished
        if (wheel->timestamp() - m_last > kRestMs) {
            m_pending = {};
        }
        m_last = wheel->timestamp();
        m_pending.rx() = sameWay(m_pending.x(), delta.x()) ? m_pending.x() + delta.x() : delta.x();
        m_pending.ry() = sameWay(m_pending.y(), delta.y()) ? m_pending.y() + delta.y() : delta.y();
        const QPoint notches(m_pending.x() / kNotch * kNotch, m_pending.y() / kNotch * kNotch);
        if (notches.isNull()) {
            return true;
        }
        m_pending -= notches;
        QWheelEvent whole(wheel->position(), wheel->globalPosition(), QPoint(), notches, wheel->buttons(),
                          wheel->modifiers(), wheel->phase(), wheel->inverted(), wheel->source(),
                          wheel->pointingDevice());
        whole.setTimestamp(wheel->timestamp());
        m_forwarding = true;
        QCoreApplication::sendEvent(object, &whole);
        m_forwarding = false;
        return true;
    }

private:
    static bool sameWay(int a, int b) { return (a >= 0) == (b >= 0) || a == 0 || b == 0; }

    static constexpr int kNotch = 120;
    static constexpr quint64 kRestMs = 300;
    QPoint m_pending;
    quint64 m_last = 0;
    bool m_forwarding = false;
};

} // namespace

int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    WindowsIntegration::initializeProcess();
#endif
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    setupAudioEnvironment();
#endif
#ifdef Q_OS_MACOS
    startCompact(argv);
#endif
    tuneSceneGraph();
    QGuiApplication::setApplicationName(QStringLiteral("Swift"));
    QGuiApplication::setApplicationVersion(QStringLiteral(SWIFT_VERSION));
    // the wayland app id, which hyprland window rules and the .desktop file match.
    QGuiApplication::setDesktopFileName(QStringLiteral("swift"));
#ifndef Q_OS_ANDROID
    paths::migrateFromSwiftify();
#endif
    // the tray menu can fall back to widgets on linux
#if (defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)) || defined(Q_OS_WIN)
    QApplication application(argc, argv);
#else
    QGuiApplication application(argc, argv);
#endif
#ifdef Q_OS_WIN
    application.setQuitOnLastWindowClosed(false);
#endif
    // a wheel notch moves a flickable wheelScrollLines * 24 px, a short step
    // against the long lists here. read once per flickable as it is made,
    // so this goes before any qml loads
    QGuiApplication::styleHints()->setWheelScrollLines(QGuiApplication::styleHints()->wheelScrollLines() * 2);
#ifdef Q_OS_UNIX
    quitGracefullyOnSignals(application);
#endif
#ifndef Q_OS_MACOS
    // x11 shows this; wayland goes by the desktop entry, macos by the bundle
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/qt/qml/Swift/resources/swift-icon.png")));
#endif

#ifdef Q_OS_ANDROID
    AndroidMedia::prepareProcess();
#endif
    // first, so a recording still on from the last run catches the start
    LogRecorder logRecorder(paths::cacheDirectory() + QStringLiteral("/logs"));

    // android runs an app once as it is, and has no socket to share
    SingleInstance instance;
#ifndef Q_OS_ANDROID
    if (instance.forwardToRunningInstance(QCoreApplication::arguments())) {
        return EXIT_SUCCESS;
    }
#endif
#ifdef Q_OS_MACOS
    WindowTuner windowTuner;
    application.installEventFilter(&windowTuner);
#endif
    WheelNotches wheelNotches;
    application.installEventFilter(&wheelNotches);

    // the plain style: every control swift shows is drawn by its own components.
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    fonts::loadIconFont();
    fonts::loadInterfaceFont();

    Settings settings(nullptr);
    Translations translations(&settings);
    Theme theme(&settings);
    ErrorCenter errors(nullptr);
    QNetworkAccessManager network;
    RustCore rustCore;
#ifdef SWIFT_HAS_SOLOIST
    // spotify's songs through soloist when it is installed and has a key, with
    // the rust core keeping the login, lyrics and local files
    std::unique_ptr<SoloistCore> soloistCore;
    if (auto soloist = SoloistCore::detect()) {
        soloistCore = std::make_unique<SoloistCore>(&rustCore, std::move(*soloist));
    }
    PlaybackCore &baseCore = soloistCore ? static_cast<PlaybackCore &>(*soloistCore) : rustCore;
    // soloist is a connect device already; two would both be called Swift
    rustCore.setConnectDeviceEnabled(!soloistCore);
#else
    rustCore.setConnectDeviceEnabled(true);
    PlaybackCore &baseCore = rustCore;
#endif
    // spotify's songs through the spotify app, for accounts spotify gives
    // librespot no keys for; a switch in the debugging settings
    SpotifySession *sessionForApp = nullptr;
#ifdef Q_OS_ANDROID
    std::unique_ptr<SpotifyAppRemote> appRemote = std::make_unique<AndroidSpotifyAppRemote>();
#else
    std::unique_ptr<SpotifyAppRemote> appRemote;
#endif
    SpotifyAppCore appCore(&baseCore, std::move(appRemote),
                           [&sessionForApp] { return sessionForApp ? sessionForApp->libraryClientId() : QString(); });
#ifdef Q_OS_ANDROID
    AndroidSpotifyAppRemote::listenWith(&appCore);
#endif
    PlaybackCore &core = appCore;
    // what playback connects with: the streaming quality, and how much of
    // what it streams is kept so a song played again needs no download
    const auto applyStreaming = [&] {
        core.setStreamQuality(settings.streamingQuality());
        core.setAudioCache(paths::cacheDirectory() + QStringLiteral("/songs"),
                           qint64(settings.songCacheMegabytes()) * 1000 * 1000);
    };
    applyStreaming();
    QObject::connect(&settings, &Settings::streamingQualityChanged, &core, applyStreaming);
    QObject::connect(&settings, &Settings::songCacheMegabytesChanged, &core, applyStreaming);
#ifdef Q_OS_ANDROID
    FileCredentialStore credentials(paths::dataDirectory() + QStringLiteral("/logins"));
#else
    KeychainCredentialStore credentials;
#endif
    SpotifySession session(&core, &credentials, &network, &errors);
    sessionForApp = &session;
    // the person's jellyfin server, in spotify's place while it is the source
    JellyfinClient jellyfin(&credentials, &network, &settings, &errors);
    session.attachJellyfin(&jellyfin);
    PlaybackController player(&core, &session, &settings, &errors);
    jellyfin.attachPlayer(&player);
    DiscordPresence discord(&player, &settings);
    LibraryStore library(&session, &settings, &errors);
    library.attachPlayer(&player);
    AudioShaping sound(&core, &settings, &session);
    LocalLibrary localFiles(&settings);
    library.attachLocalFiles(&localFiles);
    // a song whose tags were edited shows as it is now wherever it is queued
    QObject::connect(&localFiles, &LocalLibrary::scanned, &player,
                     [&] { player.refreshSongDetails(localFiles.allSongs()); });
    AppController app(nullptr);
    ArtworkCache artwork(&network);
    PlayerStyle playerStyle(&player, &theme, &artwork);
    JamSession jam(&session);
    // a jam of swift's own on the wi-fi, across spotify and jellyfin
    WifiJam wifiJam(&session, &player, nullptr);
    SpectrumSource spectrum(&core, &player);
    Updater updater(&network, app.version(), paths::cacheDirectory());
    updater.setBeta(settings.value(QStringLiteral("betaUpdates"), false).toBool());
    QObject::connect(&updater, &Updater::betaChanged, &settings,
                     [&] { settings.setValue(QStringLiteral("betaUpdates"), updater.beta()); });
#ifdef Q_OS_ANDROID
    updater.start();
#endif

    // the tv stream mode: what plays, for the television's page, and its
    // remote's keys back to the player
    TvCast tvCast(nullptr);
    const auto publishSong = [&] {
        const Song song = player.currentSong();
        QVariantList lines;
        LyricsModel *lyrics = player.lyrics();
        for (int row = 0; row < lyrics->count(); ++row) {
            const QModelIndex index = lyrics->index(row);
            lines.append(QVariantMap {{QStringLiteral("t"), lyrics->data(index, LyricsModel::StartTimeMsRole)},
                                      {QStringLiteral("text"), lyrics->data(index, LyricsModel::WordsRole)}});
        }
        const QColor primary = playerStyle.primary();
        tvCast.publishSong({{QStringLiteral("title"), song.name},
                            {QStringLiteral("artists"), song.artists},
                            {QStringLiteral("album"), song.albumName},
                            {QStringLiteral("art"), song.artworkUrl.toString()},
                            {QStringLiteral("synced"), player.lyricsSynchronized()},
                            {QStringLiteral("lyrics"), lines},
                            {QStringLiteral("colors"), QVariantMap {{QStringLiteral("primary"), primary.lighter(130).name()},
                                                                    {QStringLiteral("base"), primary.darker(320).name()}}}});
    };
    const auto publishState = [&] { tvCast.publishState(player.isPlaying(), player.positionMs(), player.durationMs()); };
    QObject::connect(&player, &PlaybackController::currentSongChanged, &tvCast, publishSong);
    QObject::connect(&player, &PlaybackController::lyricsChanged, &tvCast, publishSong);
    QObject::connect(&playerStyle, &PlayerStyle::paletteChanged, &tvCast, publishSong);
    QObject::connect(&player, &PlaybackController::playingChanged, &tvCast, publishState);
    QObject::connect(&player, &PlaybackController::durationChanged, &tvCast, publishState);
    // the page runs its own clock; once in a while it is set right, and at once after a seek
    QObject::connect(&player, &PlaybackController::positionChanged, &tvCast,
                     [&, last = qint64(0), lastPosition = 0]() mutable {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 expected = lastPosition + (player.isPlaying() ? now - last : 0);
        if (tvCast.listeners() > 0 && (now - last > 3000 || std::abs(player.positionMs() - expected) > 1500)) {
            last = now;
            lastPosition = player.positionMs();
            publishState();
        }
    });
    QObject::connect(&tvCast, &TvCast::listenersChanged, &tvCast, [&] {
        publishSong();
        publishState();
    });
    QObject::connect(&tvCast, &TvCast::commandReceived, &player, [&](const QString &command) {
        if (command == QLatin1StringView("toggle")) {
            player.togglePlayback();
        } else if (command == QLatin1StringView("next")) {
            player.skipForward();
        } else {
            player.skipBackward();
        }
    });

    QObject::connect(&instance, &SingleInstance::commandReceived, &app, &AppController::handleCommand);
#ifndef Q_OS_ANDROID
    instance.listen();
#endif

// qt finds d-bus on macos too, but mpris and logind only exist on linux
#if defined(SWIFT_HAS_DBUS) && defined(Q_OS_LINUX)
    Mpris mpris(&player);
    QObject::connect(&mpris, &Mpris::raiseRequested, &app, &AppController::raiseRequested);
    QObject::connect(&mpris, &Mpris::quitRequested, &app, &AppController::quit);
    SleepMonitor sleepMonitor(&player);
#endif
#ifdef Q_OS_ANDROID
    AndroidMedia media(&player, &appCore, &session, &artwork);
#endif
#ifdef Q_OS_MACOS
    // the media keys, headphone buttons and control centre's now playing
    NowPlaying nowPlaying(&player, &artwork);
#endif
#if defined(SWIFT_DESKTOP_INTEGRATION) && defined(SWIFT_HAS_DBUS) && defined(Q_OS_LINUX)
    AudioDeviceMonitor devices;
    QObject::connect(&devices, &AudioDeviceMonitor::outputLost, &player, &PlaybackController::invalidateAudioOutput);
    QObject::connect(&devices, &AudioDeviceMonitor::outputArrived, &mpris, &Mpris::noteOutputArrived);
#endif

    QQmlApplicationEngine engine;
    QObject::connect(&translations, &Translations::languageChanged, &engine, &QQmlEngine::retranslate);
#ifdef Q_OS_WIN
    WindowsIntegration windowsIntegration(&player, &theme);
    engine.setInitialProperties({{QStringLiteral("visible"), false}});
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &windowsIntegration,
                     [&windowsIntegration](QObject *object, const QUrl &) {
        if (auto *window = qobject_cast<QWindow *>(object)) {
            windowsIntegration.setWindow(window);
            window->show();
        }
    });
#endif
    engine.addImageProvider(QStringLiteral("art"), new ArtworkImageProvider);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &application,
                     [] { QCoreApplication::exit(EXIT_FAILURE); }, Qt::QueuedConnection);
    engine.loadFromModule("Swift", "Main");
    // the first launch carries out its own command too, once the window exists
    if (const QString command = SingleInstance::commandFrom(QCoreApplication::arguments()); command != QLatin1StringView("raise")) {
        app.handleCommand(command);
    }

    session.restoreSavedSessions();
    return application.exec();
}

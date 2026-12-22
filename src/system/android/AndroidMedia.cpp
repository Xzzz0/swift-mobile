#include "system/android/AndroidMedia.h"

#include "artwork/ArtworkCache.h"
#include "core/SpotifyAppCore.h"
#include "playback/PlaybackController.h"
#include "spotify/SpotifySession.h"
#include "swift_core.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QJniEnvironment>
#include <QJniObject>
#include <QPointer>

namespace swift {

namespace {

constexpr auto kService = "dev/quentino/swift/PlaybackService";
/// how far a position may stray from the clock before it counts as a seek
constexpr qint64 kJumpToleranceMs = 1500;
constexpr int kArtworkPixels = 512;
/// losing one output and gaining another this close together is one move
constexpr qint64 kMoveMs = 4000;

QPointer<AndroidMedia> s_media;

void onCommand(JNIEnv *, jclass, jint command, jlong value)
{
    // android's main thread; the player lives on qt's
    QMetaObject::invokeMethod(qApp, [command, value] {
        if (s_media) {
            s_media->handle(command, value);
        }
    }, Qt::QueuedConnection);
}

} // namespace

void AndroidMedia::prepareProcess()
{
    // librespot streams through temporary files, and android has no /tmp
    if (!qEnvironmentVariableIsSet("TMPDIR")) {
        qputenv("TMPDIR", QDir::tempPath().toUtf8());
    }
    // a reference of its own, kept for good
    static const QJniObject context(QNativeInterface::QAndroidApplication::context());
    swift_core_init_android(QJniEnvironment::javaVM(), context.object());
}

AndroidMedia::AndroidMedia(PlaybackController *player, SpotifyAppCore *spotifyApp, SpotifySession *session,
                           ArtworkCache *artwork, QObject *parent)
    : QObject(parent)
    , m_player(player)
    , m_spotifyApp(spotifyApp)
    , m_artwork(artwork)
{
    s_media = this;
    QJniEnvironment env;
    const JNINativeMethod methods[] {{"command", "(IJ)V", reinterpret_cast<void *>(onCommand)}};
    env.registerNativeMethods(kService, methods, 1);
    QJniObject::callStaticMethod<void>(kService, "init", "(Landroid/content/Context;)V",
                                       QNativeInterface::QAndroidApplication::context().object());

    connect(m_player, &PlaybackController::mediaStateChanged, this, &AndroidMedia::update);
    connect(m_player, &PlaybackController::loadingChanged, this, &AndroidMedia::update);
    connect(m_player, &PlaybackController::playingChanged, this, &AndroidMedia::update);
    connect(m_player, &PlaybackController::durationChanged, this, &AndroidMedia::update);
    connect(m_player, &PlaybackController::positionChanged, this, &AndroidMedia::checkForJump);
    connect(m_player, &PlaybackController::audioOutputLost, this, [this] {
        m_outputLostAt.start();
        resumeIfMoved();
    });
    connect(session, &SpotifySession::loginChanged, this, [session] {
        QJniObject::callStaticMethod<void>(kService, "setLoginUnderway", "(Z)V", jboolean(session->isLoginInProgress()));
    });
    update();
}

AndroidMedia::~AndroidMedia()
{
    QJniObject::callStaticMethod<void>(kService, "clear", "()V");
}

void AndroidMedia::handle(int command, qint64 value)
{
    switch (command) {
    case Noisy:
        // headphones pulled: whatever arrives next is the speaker
        m_outputAddedAt.invalidate();
        m_outputLostAt.invalidate();
        m_player->pause();
        return;
    case OutputAdded:
        m_outputAddedAt.start();
        resumeIfMoved();
        return;
    default:
        break;
    }
    if (!m_player->hasSong()) {
        return;
    }
    switch (command) {
    case Play:
        if (!m_player->isPlaying()) {
            m_player->resume();
        }
        break;
    case Pause: m_player->pause(); break;
    case Toggle: m_player->togglePlayback(); break;
    case Next: m_player->skipForward(); break;
    case Previous: m_player->skipBackward(); break;
    case Seek: m_player->seek(int(value)); break;
    default: break;
    }
}

void AndroidMedia::resumeIfMoved()
{
    if (m_player->isPlaying() || !m_outputLostAt.isValid() || !m_outputAddedAt.isValid()
        || m_outputLostAt.elapsed() > kMoveMs || m_outputAddedAt.elapsed() > kMoveMs) {
        return;
    }
    m_outputLostAt.invalidate();
    m_outputAddedAt.invalidate();
    // once the player has finished stopping
    QMetaObject::invokeMethod(m_player, &PlaybackController::resume, Qt::QueuedConnection);
}

void AndroidMedia::checkForJump()
{
    if (!m_player->hasSong() || !m_publishedAt.isValid()) {
        return;
    }
    const qint64 expected = m_publishedPositionMs + (m_publishedPlaying ? m_publishedAt.elapsed() : 0);
    if (std::abs(qint64(m_player->livePositionMs()) - expected) > kJumpToleranceMs) {
        update();
    }
}

void AndroidMedia::update()
{
    if (!m_player->hasSong()) {
        m_publishedAt.invalidate();
        QJniObject::callStaticMethod<void>(kService, "clear", "()V");
        return;
    }
    const Song song = m_player->currentSong();
    if (song.artworkUrl != m_artworkUrl) {
        loadArtwork(song.artworkUrl);
    }
    m_publishedPositionMs = m_player->livePositionMs();
    m_publishedPlaying = m_player->isPlaying();
    m_publishedAt.start();
    QJniObject::callStaticMethod<void>(
        kService, "update", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;JJZZZZ)V",
        QJniObject::fromString(song.name).object<jstring>(), QJniObject::fromString(song.artists).object<jstring>(),
        QJniObject::fromString(song.albumName).object<jstring>(),
        jlong(std::max<qint64>(m_player->durationMs(), song.durationMs)), jlong(m_publishedPositionMs),
        jboolean(m_publishedPlaying), jboolean(m_player->isLoading()), jboolean(m_player->canSkipForward()),
        jboolean(m_spotifyApp->playsInApp(song.uri)));
}

void AndroidMedia::loadArtwork(const QUrl &url)
{
    const auto publish = [](const QByteArray &encoded) {
        QJniEnvironment env;
        jbyteArray bytes = nullptr;
        if (!encoded.isEmpty()) {
            bytes = env->NewByteArray(jsize(encoded.size()));
            env->SetByteArrayRegion(bytes, 0, jsize(encoded.size()), reinterpret_cast<const jbyte *>(encoded.constData()));
        }
        QJniObject::callStaticMethod<void>(kService, "setCover", "([B)V", bytes);
        if (bytes) {
            env->DeleteLocalRef(bytes);
        }
    };
    m_artworkUrl = url;
    if (!url.isValid()) {
        publish({});
        return;
    }
    QPointer<AndroidMedia> self(this);
    m_artwork->image(url, kArtworkPixels, [self, url, publish](const QImage &image) {
        if (!self || self->m_artworkUrl != url) {
            return;
        }
        QByteArray encoded;
        QBuffer buffer(&encoded);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "JPG", 90);
        publish(encoded);
    });
}

} // namespace swift

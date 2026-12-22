#include "system/android/SpotifyAppBridge.h"

#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QPointer>

namespace swift {

namespace {

constexpr auto kClass = "dev/quentino/swift/SpotifyApp";
QPointer<SpotifyAppCore> s_core;

QString text(jstring value)
{
    return value ? QJniObject(value).toString() : QString();
}

QStringList texts(JNIEnv *env, jobjectArray values)
{
    QStringList list;
    const jsize count = values ? env->GetArrayLength(values) : 0;
    for (jsize i = 0; i < count; ++i) {
        auto value = static_cast<jstring>(env->GetObjectArrayElement(values, i));
        list << text(value);
        env->DeleteLocalRef(value);
    }
    return list;
}

void onConnection(JNIEnv *env, jclass, jboolean connected, jstring problem, jboolean refused)
{
    if (s_core) {
        s_core->connectionChanged(connected, text(problem), refused);
    }
}

void onState(JNIEnv *env, jclass, jstring uri, jstring name, jobjectArray artists, jobjectArray artistUris, jstring album,
             jstring albumUri, jstring image, jlong durationMs, jlong positionMs, jboolean paused)
{
    if (!s_core) {
        return;
    }
    SpotifyAppState state;
    state.uri = text(uri);
    state.name = text(name);
    state.artists = texts(env, artists);
    state.artistUris = texts(env, artistUris);
    state.album = text(album);
    state.albumUri = text(albumUri);
    state.image = text(image);
    state.durationMs = durationMs;
    state.positionMs = positionMs;
    state.paused = paused;
    s_core->stateChanged(state);
}

QJniObject context()
{
    return QNativeInterface::QAndroidApplication::context();
}

} // namespace

void AndroidSpotifyAppRemote::listenWith(SpotifyAppCore *core)
{
    s_core = core;
    QJniEnvironment env;
    const JNINativeMethod methods[] {
        {"connectionChanged", "(ZLjava/lang/String;Z)V", reinterpret_cast<void *>(onConnection)},
        {"stateChanged",
         "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;"
         "Ljava/lang/String;Ljava/lang/String;JJZ)V",
         reinterpret_cast<void *>(onState)},
    };
    env.registerNativeMethods(kClass, methods, 2);
}

void AndroidSpotifyAppRemote::connect(const QString &clientId, const QString &redirectUri)
{
    QJniObject::callStaticMethod<void>(kClass, "connect", "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)V",
                                       context().object(), QJniObject::fromString(clientId).object<jstring>(),
                                       QJniObject::fromString(redirectUri).object<jstring>());
}

void AndroidSpotifyAppRemote::disconnect()
{
    QJniObject::callStaticMethod<void>(kClass, "disconnect", "()V");
}

void AndroidSpotifyAppRemote::play(const QString &uri)
{
    QJniObject::callStaticMethod<void>(kClass, "play", "(Ljava/lang/String;)V", QJniObject::fromString(uri).object<jstring>());
}

void AndroidSpotifyAppRemote::pause()
{
    QJniObject::callStaticMethod<void>(kClass, "pause", "()V");
}

void AndroidSpotifyAppRemote::resume()
{
    QJniObject::callStaticMethod<void>(kClass, "resume", "()V");
}

void AndroidSpotifyAppRemote::seek(qint64 positionMs)
{
    QJniObject::callStaticMethod<void>(kClass, "seek", "(J)V", jlong(positionMs));
}

void AndroidSpotifyAppRemote::skip(bool forward)
{
    QJniObject::callStaticMethod<void>(kClass, "skip", "(Z)V", jboolean(forward));
}

bool AndroidSpotifyAppRemote::installed() const
{
    return QJniObject::callStaticMethod<jboolean>(kClass, "installed", "(Landroid/content/Context;)Z", context().object());
}

QString AndroidSpotifyAppRemote::packageName() const
{
    return context().callObjectMethod("getPackageName", "()Ljava/lang/String;").toString();
}

QString AndroidSpotifyAppRemote::fingerprint() const
{
    return QJniObject::callStaticObjectMethod(kClass, "fingerprint", "(Landroid/content/Context;)Ljava/lang/String;",
                                              context().object())
        .toString();
}

} // namespace swift

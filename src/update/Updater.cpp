#include "update/Updater.h"

#include <QDir>
#include <QGuiApplication>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QVersionNumber>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#endif

Q_LOGGING_CATEGORY(lcUpdate, "swift.update")

namespace swift {

namespace {

Updater *s_instance = nullptr;

/// a timer stands still while the phone sleeps, so a short one compares clocks
constexpr int kTickMs = 5 * 60 * 1000;
constexpr int kTimeoutMs = 30'000;

#ifdef Q_PROCESSOR_X86_64
constexpr auto kApkSuffix = "-x86_64.apk";
#else
constexpr auto kApkSuffix = "-arm64-v8a.apk";
#endif

QNetworkRequest request(const QUrl &url)
{
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("swift-mobile"));
    request.setTransferTimeout(kTimeoutMs);
    return request;
}

#ifdef Q_OS_ANDROID
constexpr auto kInstaller = "dev/quentino/swift/UpdateInstaller";

void onInstallEnded(JNIEnv *, jclass, jboolean declined)
{
    // from one of android's threads
    QMetaObject::invokeMethod(qApp, [declined] {
        if (s_instance) {
            s_instance->installEnded(declined);
        }
    }, Qt::QueuedConnection);
}
#endif

} // namespace

Updater::Updater(QNetworkAccessManager *network, const QString &installedVersion, const QString &directory,
                 const QUrl &feed, QObject *parent)
    : QObject(parent)
    , m_network(network)
    , m_installed(installedVersion)
    , m_directory(directory)
    , m_feed(feed)
{
    s_instance = this;
    m_timer.setInterval(kTickMs);
    connect(&m_timer, &QTimer::timeout, this, [this] { checkIfDue(QDateTime::currentDateTimeUtc()); });
#ifdef Q_OS_ANDROID
    QJniEnvironment env;
    const JNINativeMethod methods[] {{"ended", "(Z)V", reinterpret_cast<void *>(onInstallEnded)}};
    env.registerNativeMethods(kInstaller, methods, 1);
    connect(this, &Updater::downloaded, this, [](const QString &path) {
        QJniObject::callStaticMethod<void>(kInstaller, "install", "(Landroid/content/Context;Ljava/lang/String;)V",
                                           QNativeInterface::QAndroidApplication::context().object(),
                                           QJniObject::fromString(path).object<jstring>());
    });
#endif
}

Updater::~Updater()
{
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

Updater *Updater::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

QString Updater::apkPath() const
{
    return m_directory + QStringLiteral("/update.apk");
}

void Updater::start()
{
    // what the last update was installed from
    QFile::remove(apkPath());
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) {
            checkIfDue(QDateTime::currentDateTimeUtc());
        }
    });
    m_timer.start();
    check();
}

void Updater::checkIfDue(const QDateTime &now)
{
    // a clock set back must not put the next check off for good
    if (!m_checkedAt.isValid() || std::abs(m_checkedAt.secsTo(now)) >= kCheckEverySeconds) {
        check();
    }
}

void Updater::enter(State state, Failure failure)
{
    m_state = state;
    m_failure = failure;
    emit changed();
}

void Updater::check()
{
    if (m_state != Idle && m_state != Available) {
        return;
    }
    enter(Checking);
    QNetworkRequest ask = request(m_feed);
    ask.setRawHeader("Accept", "application/vnd.github+json");
    QNetworkReply *reply = m_network->get(ask);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qCWarning(lcUpdate) << "no answer about updates:" << reply->errorString();
            enter(m_version.isEmpty() ? Idle : Available, CheckFailed);
            return;
        }
        readRelease(reply->readAll());
    });
}

void Updater::readRelease(const QByteArray &body)
{
    const QJsonObject release = QJsonDocument::fromJson(body).object();
    QString tag = release.value(QLatin1StringView("tag_name")).toString();
    if (tag.startsWith(QLatin1Char('v'))) {
        tag.remove(0, 1);
    }
    const auto offered = QVersionNumber::fromString(tag);
    if (offered.isNull()) {
        qCWarning(lcUpdate) << "the latest release has no version";
        enter(m_version.isEmpty() ? Idle : Available, CheckFailed);
        return;
    }
    m_checkedAt = QDateTime::currentDateTimeUtc();
    m_version.clear();
    if (offered > QVersionNumber::fromString(m_installed)) {
        const QJsonArray assets = release.value(QLatin1StringView("assets")).toArray();
        for (const QJsonValue &value : assets) {
            const QJsonObject asset = value.toObject();
            if (!asset.value(QLatin1StringView("name")).toString().endsWith(QLatin1StringView(kApkSuffix))) {
                continue;
            }
            m_apkUrl = QUrl(asset.value(QLatin1StringView("browser_download_url")).toString());
            m_apkSize = asset.value(QLatin1StringView("size")).toInteger();
            const QString digest = asset.value(QLatin1StringView("digest")).toString();
            m_apkSha256 = digest.startsWith(QLatin1StringView("sha256:")) ? digest.mid(7).toLatin1().toLower() : QByteArray();
            // never anything that could not be checked
            if (m_apkUrl.isValid() && m_apkSize > 0 && !m_apkSha256.isEmpty()) {
                m_version = offered.toString();
            }
            break;
        }
    }
    qCInfo(lcUpdate) << "installed" << m_installed << "latest" << tag << "offered" << !m_version.isEmpty();
    enter(m_version.isEmpty() ? Idle : Available);
}

void Updater::install()
{
    if (m_state != Available) {
        return;
    }
    if (m_downloadedVersion == m_version && QFile::exists(apkPath())) {
        enter(Installing);
        emit downloaded(apkPath());
        return;
    }
    m_downloadedVersion.clear();
    m_progress = 0;
    m_hash.reset();
    QDir().mkpath(m_directory);
    m_file.setFileName(apkPath());
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        enter(Available, DownloadFailed);
        return;
    }
    emit progressChanged();
    enter(Downloading);
    QNetworkReply *reply = m_network->get(request(m_apkUrl));
    m_reply = reply;
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        const QByteArray part = reply->readAll();
        if (m_file.write(part) != part.size() || m_file.size() > m_apkSize) {
            reply->abort(); // no room left, or not what was announced
            return;
        }
        m_hash.addData(part);
        m_progress = qreal(m_file.size()) / qreal(m_apkSize);
        emit progressChanged();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { finishDownload(reply); });
}

void Updater::finishDownload(QNetworkReply *reply)
{
    reply->deleteLater();
    const bool written = m_file.flush();
    const bool whole = written && m_file.size() == m_apkSize && m_hash.result().toHex() == m_apkSha256;
    m_file.close();
    if (reply->error() != QNetworkReply::NoError || !whole) {
        qCWarning(lcUpdate) << "the update did not arrive whole:" << reply->errorString();
        QFile::remove(apkPath());
        enter(Available, DownloadFailed);
        return;
    }
    m_downloadedVersion = m_version;
    enter(Installing);
    emit downloaded(apkPath());
}

void Updater::installEnded(bool declined)
{
    if (m_state == Installing) {
        enter(Available, declined ? None : InstallFailed);
    }
}

} // namespace swift

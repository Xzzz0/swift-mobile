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

#include <limits>
#include <utility>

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

void Updater::setBeta(bool beta)
{
    if (m_beta == beta) {
        return;
    }
    m_beta = beta;
    emit betaChanged();
    // set from the settings before it starts, it waits for the start
    if (!m_timer.isActive()) {
        return;
    }
    if (m_state == Checking) {
        m_recheck = true;
    } else {
        check();
    }
}

int Updater::compareVersions(const QString &a, const QString &b)
{
    // "1.1.0-beta.2": the numbers, then the test's own; a version with no
    // test number is the finished one, after all its tests
    const auto parts = [](QString text) {
        if (text.startsWith(QLatin1Char('v'))) {
            text.remove(0, 1);
        }
        qsizetype suffix = 0;
        const QVersionNumber number = QVersionNumber::fromString(text, &suffix);
        const QString rest = text.mid(suffix);
        int test = std::numeric_limits<int>::max();
        if (!rest.isEmpty()) {
            const qsizetype dot = rest.lastIndexOf(QLatin1Char('.'));
            bool ok = false;
            const int parsed = rest.mid(dot + 1).toInt(&ok);
            test = ok ? parsed : 0;
        }
        return std::pair {number, test};
    };
    const auto [numberA, testA] = parts(a);
    const auto [numberB, testB] = parts(b);
    if (const int numbers = QVersionNumber::compare(numberA, numberB); numbers != 0) {
        return numbers;
    }
    return testA < testB ? -1 : testA > testB ? 1 : 0;
}

void Updater::check()
{
    if (m_state != Idle && m_state != Available) {
        return;
    }
    enter(Checking);
    QNetworkRequest ask = request(m_beta ? m_allFeed : m_feed);
    ask.setRawHeader("Accept", "application/vnd.github+json");
    QNetworkReply *reply = m_network->get(ask);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (std::exchange(m_recheck, false)) {
            enter(m_version.isEmpty() ? Idle : Available);
            check();
            return;
        }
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
    // the latest release alone, or with test versions every release
    const QJsonDocument document = QJsonDocument::fromJson(body);
    QJsonArray releases;
    if (document.isArray()) {
        releases = document.array();
    } else {
        releases.append(document.object());
    }
    QString best;
    QUrl bestUrl;
    qint64 bestSize = 0;
    QByteArray bestSha256;
    bool anyVersion = false;
    for (const QJsonValue &entry : std::as_const(releases)) {
        const QJsonObject release = entry.toObject();
        if (release.value(QLatin1StringView("draft")).toBool()
            || (!m_beta && release.value(QLatin1StringView("prerelease")).toBool())) {
            continue;
        }
        QString tag = release.value(QLatin1StringView("tag_name")).toString();
        if (tag.startsWith(QLatin1Char('v'))) {
            tag.remove(0, 1);
        }
        if (QVersionNumber::fromString(tag).isNull()) {
            continue;
        }
        anyVersion = true;
        if (compareVersions(tag, m_installed) <= 0 || (!best.isEmpty() && compareVersions(tag, best) <= 0)) {
            continue;
        }
        const QJsonArray assets = release.value(QLatin1StringView("assets")).toArray();
        for (const QJsonValue &value : assets) {
            const QJsonObject asset = value.toObject();
            if (!asset.value(QLatin1StringView("name")).toString().endsWith(QLatin1StringView(kApkSuffix))) {
                continue;
            }
            const QUrl url(asset.value(QLatin1StringView("browser_download_url")).toString());
            const qint64 size = asset.value(QLatin1StringView("size")).toInteger();
            const QString digest = asset.value(QLatin1StringView("digest")).toString();
            const QByteArray sha256 = digest.startsWith(QLatin1StringView("sha256:")) ? digest.mid(7).toLatin1().toLower() : QByteArray();
            // never anything that could not be checked
            if (url.isValid() && size > 0 && !sha256.isEmpty()) {
                best = tag;
                bestUrl = url;
                bestSize = size;
                bestSha256 = sha256;
            }
            break;
        }
    }
    if (!anyVersion) {
        qCWarning(lcUpdate) << "the latest release has no version";
        enter(m_version.isEmpty() ? Idle : Available, CheckFailed);
        return;
    }
    m_checkedAt = QDateTime::currentDateTimeUtc();
    m_version = best;
    m_apkUrl = bestUrl;
    m_apkSize = bestSize;
    m_apkSha256 = bestSha256;
    qCInfo(lcUpdate) << "installed" << m_installed << "beta" << m_beta << "offered" << (best.isEmpty() ? QStringLiteral("nothing") : best);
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

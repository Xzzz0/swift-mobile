#include "app/LogRecorder.h"

#include "swift_core.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QLoggingCategory>
#include <QNetworkInterface>
#include <QProcess>
#include <QRegularExpression>
#include <QSysInfo>
#include <QUrl>

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QJniObject>
#endif

namespace swift {

namespace {

LogRecorder *s_instance = nullptr;
QtMessageHandler s_previous = nullptr;

/// a log this big starts over, the last one kept beside it
constexpr qint64 kMostBytes = 4 * 1024 * 1024;

QString logPath(const QString &directory) { return directory + QStringLiteral("/swift-log.txt"); }
QString oldPath(const QString &directory) { return directory + QStringLiteral("/swift-log.old.txt"); }
QString flagPath(const QString &directory) { return directory + QStringLiteral("/recording"); }

char levelLetter(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg: return 'D';
    case QtInfoMsg: return 'I';
    case QtWarningMsg: return 'W';
    case QtCriticalMsg: return 'E';
    case QtFatalMsg: return 'F';
    }
    return '?';
}

} // namespace

LogRecorder::LogRecorder(const QString &directory, QObject *parent)
    : QObject(parent)
    , m_directory(directory)
{
    if (!s_instance) {
        s_instance = this;
        s_previous = qInstallMessageHandler(&LogRecorder::handle);
    }
    QDir().mkpath(m_directory);
    m_grown.setInterval(3'000);
    connect(&m_grown, &QTimer::timeout, this, &LogRecorder::changed);
    // still on from the last run: what went wrong may be in its start
    if (QFile::exists(flagPath(m_directory))) {
        setRecording(true);
    }
}

LogRecorder::~LogRecorder()
{
    if (s_instance == this) {
        qInstallMessageHandler(s_previous);
        s_instance = nullptr;
    }
    QMutexLocker lock(&m_mutex);
    m_file.close();
}

LogRecorder *LogRecorder::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

void LogRecorder::setRecording(bool recording)
{
    if (recording == m_recording) {
        return;
    }
    {
        QMutexLocker lock(&m_mutex);
        m_recording = recording;
        if (recording) {
            m_file.setFileName(logPath(m_directory));
            m_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
            QFile flag(flagPath(m_directory));
            flag.open(QIODevice::WriteOnly);
        } else {
            m_file.close();
            QFile::remove(flagPath(m_directory));
        }
    }
    applyRules();
    swift_core_set_verbose_logs(recording);
    if (recording) {
        m_grown.start();
    } else {
        m_grown.stop();
    }
    if (recording) {
        qInfo().noquote() << "--- recording starts:" << QCoreApplication::applicationName()
                          << QCoreApplication::applicationVersion() << "on" << QSysInfo::prettyProductName()
                          << QSysInfo::currentCpuArchitecture();
    }
    emit changed();
}

void LogRecorder::applyRules()
{
    // everything of swift's own while recording; qt's own stays quiet
    QLoggingCategory::setFilterRules(m_recording ? QStringLiteral("swift.*.debug=true\nswift.*.info=true")
                                                 : QString());
}

qint64 LogRecorder::size() const
{
    return QFileInfo(logPath(m_directory)).size() + QFileInfo(oldPath(m_directory)).size();
}

void LogRecorder::handle(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (s_instance && s_instance->m_recording) {
        s_instance->write(type, context.category, message);
    }
    if (s_previous) {
        s_previous(type, context, message);
    }
}

void LogRecorder::write(QtMsgType type, const char *category, const QString &message)
{
    const QString line = QStringLiteral("%1 %2 %3: %4\n")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("MM-dd HH:mm:ss.zzz")))
                             .arg(QLatin1Char(levelLetter(type)))
                             .arg(QString::fromLatin1(category ? category : "default"), redacted(message));
    QMutexLocker lock(&m_mutex);
    if (!m_file.isOpen()) {
        return;
    }
    m_file.write(line.toUtf8());
    m_file.flush();
    if (m_file.size() > kMostBytes) {
        m_file.close();
        QFile::remove(oldPath(m_directory));
        QFile::rename(logPath(m_directory), oldPath(m_directory));
        m_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    }
}

QString LogRecorder::redacted(QString line)
{
    static const QRegularExpression bearer(QStringLiteral(R"((Bearer|Basic)\s+[A-Za-z0-9._~+/=-]+)"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression named(
        QStringLiteral(R"(((?:access_?token|refresh_?token|token|api_?key|password|passwd|pw|secret|client_secret|code_verifier|authorization|x-emby-token|x-mediabrowser-token|auth_?data|credentials?)["']?\s*[:=]\s*["']?)[^"'&\s,;}]+)"),
        QRegularExpression::CaseInsensitiveOption);
    line.replace(bearer, QStringLiteral("\\1 ***"));
    line.replace(named, QStringLiteral("\\1***"));
    return line;
}

QString LogRecorder::writeReport()
{
    const QString path = m_directory + QStringLiteral("/swift-report.txt");
    QFile report(path);
    if (!report.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return {};
    }
    QString head;
    head += QStringLiteral("Swift %1\n").arg(QCoreApplication::applicationVersion());
    head += QStringLiteral("System: %1, %2, %3\n")
                .arg(QSysInfo::prettyProductName(), QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture());
#ifdef Q_OS_ANDROID
    const auto field = [](const char *name) {
        return QJniObject::getStaticObjectField("android/os/Build", name, "Ljava/lang/String;").toString();
    };
    head += QStringLiteral("Phone: %1 %2\n").arg(field("MANUFACTURER"), field("MODEL"));
#endif
    // which network it is on, for the television and jams
    for (const QNetworkInterface &face : QNetworkInterface::allInterfaces()) {
        if (!(face.flags() & QNetworkInterface::IsUp) || (face.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : face.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol) {
                head += QStringLiteral("Network: %1 %2/%3\n")
                            .arg(face.humanReadableName(), entry.ip().toString())
                            .arg(entry.prefixLength());
            }
        }
    }
    head += QStringLiteral("Written: %1\n\n").arg(QDateTime::currentDateTime().toString(Qt::ISODate));
    report.write(head.toUtf8());
    {
        QMutexLocker lock(&m_mutex);
        for (const QString &part : {oldPath(m_directory), logPath(m_directory)}) {
            QFile file(part);
            if (file.open(QIODevice::ReadOnly)) {
                report.write(file.readAll());
            }
        }
    }
#ifdef Q_OS_ANDROID
    // the system's log of this app: the core's lines, android's own
    QProcess logcat;
    logcat.start(QStringLiteral("logcat"),
                 {QStringLiteral("-d"), QStringLiteral("-v"), QStringLiteral("time"), QStringLiteral("--pid"),
                  QString::number(QCoreApplication::applicationPid())});
    if (logcat.waitForFinished(5'000)) {
        report.write("\n--- android's log of the app ---\n");
        const QStringList lines = QString::fromUtf8(logcat.readAllStandardOutput()).split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            report.write((redacted(line) + QLatin1Char('\n')).toUtf8());
        }
    }
#endif
    return path;
}

void LogRecorder::share()
{
    const QString path = writeReport();
    if (path.isEmpty()) {
        return;
    }
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>("dev/quentino/swift/PlaybackService", "shareFile",
                                       "(Landroid/app/Activity;Ljava/lang/String;)V",
                                       QNativeInterface::QAndroidApplication::context().object(),
                                       QJniObject::fromString(path).object<jstring>());
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_directory));
#endif
}

void LogRecorder::clear()
{
    QMutexLocker lock(&m_mutex);
    const bool open = m_file.isOpen();
    m_file.close();
    QFile::remove(logPath(m_directory));
    QFile::remove(oldPath(m_directory));
    if (open) {
        m_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    }
    lock.unlock();
    emit changed();
}

} // namespace swift

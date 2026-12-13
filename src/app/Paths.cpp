#include "app/Paths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

namespace swift::paths {

namespace {

#ifdef Q_OS_ANDROID
// the generic ones are the shared storage there, which an app may not write to
constexpr auto kData = QStandardPaths::AppDataLocation;
constexpr auto kCache = QStandardPaths::CacheLocation;
#else
constexpr auto kData = QStandardPaths::GenericDataLocation;
constexpr auto kCache = QStandardPaths::GenericCacheLocation;
#endif

QString ensured(const QString &path)
{
    QDir().mkpath(path);
    return path;
}

/// renames old to new when old exists and new does not. a folder that is
/// already there takes over whatever of the old one it lacks, so something
/// made under the new name first never strands the rest.
void moveIfFresh(const QString &oldPath, const QString &newPath)
{
    const QFileInfo oldInfo(oldPath);
    if (!oldInfo.exists()) {
        return;
    }
    if (!QFileInfo::exists(newPath)) {
        QDir().mkpath(QFileInfo(newPath).absolutePath());
        QDir().rename(oldPath, newPath);
        return;
    }
    if (!oldInfo.isDir() || !QFileInfo(newPath).isDir()) {
        return;
    }
    const QDir oldDir(oldPath);
    for (const QString &entry : oldDir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
        moveIfFresh(oldPath + u'/' + entry, newPath + u'/' + entry);
    }
    QDir().rmdir(oldPath);
}

} // namespace

QString dataDirectory()
{
    return ensured(QStandardPaths::writableLocation(kData) + QStringLiteral("/Swift"));
}

QString cacheDirectory()
{
    return ensured(QStandardPaths::writableLocation(kCache) + QStringLiteral("/Swift"));
}

QString pickedFile(const QUrl &picked, [[maybe_unused]] const QString &keepIn)
{
#ifdef Q_OS_ANDROID
    if (picked.scheme() == QLatin1StringView("content")) {
        static const QRegularExpression document(QStringLiteral("^/(?:tree|document)/([^:/]+):(.*)$"));
        if (picked.host() == QLatin1StringView("com.android.externalstorage.documents")) {
            if (const auto match = document.match(picked.path()); match.hasMatch()) {
                const QString volume = match.captured(1) == QLatin1StringView("primary") ? QStringLiteral("emulated/0")
                                                                                         : match.captured(1);
                const QFileInfo shared(QStringLiteral("/storage/") + volume + u'/' + match.captured(2));
                if (shared.isReadable()) {
                    return shared.absoluteFilePath();
                }
            }
        }
        // the document's own name, without anything that could lead elsewhere
        const QString name = QFileInfo(QFileInfo(picked.toString(QUrl::FullyEncoded)).fileName()).fileName();
        if (name.isEmpty() || name == QLatin1StringView("..")) {
            return {};
        }
        const QString copy = ensured(keepIn.isEmpty() ? cacheDirectory() + QStringLiteral("/Picked") : keepIn) + u'/' + name;
        // shortcut: copied on the gui thread, move it off when picking dozens of files at once stutters
        QFile::remove(copy);
        return QFile::copy(picked.toString(QUrl::FullyEncoded), copy) ? copy : QString();
    }
#endif
    return picked.toLocalFile();
}

void migrateFromSwiftify()
{
    const QString oldName = QStringLiteral("Swiftify");
    const QString newName = QStringLiteral("Swift");
    const QString oldSettings = QSettings(QSettings::IniFormat, QSettings::UserScope, oldName, oldName).fileName();
    const QString newSettings = QSettings(QSettings::IniFormat, QSettings::UserScope, newName, newName).fileName();
    moveIfFresh(oldSettings, newSettings);
    // the folder the old ini sat in, now empty
    QDir().rmdir(QFileInfo(oldSettings).absolutePath());
    for (const auto location : {QStandardPaths::GenericDataLocation, QStandardPaths::GenericCacheLocation}) {
        const QString base = QStandardPaths::writableLocation(location);
        moveIfFresh(base + u'/' + oldName, base + u'/' + newName);
    }
}

} // namespace swift::paths

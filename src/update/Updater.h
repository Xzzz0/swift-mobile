#pragma once

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QNetworkAccessManager;
class QNetworkReply;
class QQmlEngine;

namespace swift {

/// newer versions of the phone app, from the releases of its repository. it
/// looks by itself every two hours; downloading and installing wait for the
/// person, as the install closes the app. android takes an update only if it
/// is signed with the installed app's key, whatever a release may hold.
class Updater : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(State state READ state NOTIFY changed FINAL)
    /// the version on offer, "" while there is none newer than this one
    Q_PROPERTY(QString version READ version NOTIFY changed FINAL)
    /// of the download, 0 to 1
    Q_PROPERTY(qreal progress READ progress NOTIFY progressChanged FINAL)
    /// why the last check, download or install failed
    Q_PROPERTY(Failure failure READ failure NOTIFY changed FINAL)
    /// when the repository last answered
    Q_PROPERTY(QDateTime checkedAt READ checkedAt NOTIFY changed FINAL)
    /// test versions are offered too (Settings → About → Updates). switched,
    /// it looks again at once
    Q_PROPERTY(bool beta READ beta WRITE setBeta NOTIFY betaChanged FINAL)

public:
    enum State { Idle, Checking, Available, Downloading, Installing };
    Q_ENUM(State)
    enum Failure { None, CheckFailed, DownloadFailed, InstallFailed };
    Q_ENUM(Failure)

    static constexpr auto kFeed = "https://api.github.com/repos/Xzzz0/swift-mobile/releases/latest";
    /// every release, test versions among them, newest first
    static constexpr auto kAllFeed = "https://api.github.com/repos/Xzzz0/swift-mobile/releases?per_page=20";
    static constexpr qint64 kCheckEverySeconds = 2 * 60 * 60;

    Updater(QNetworkAccessManager *network, const QString &installedVersion, const QString &directory,
            const QUrl &feed = QUrl(QString::fromLatin1(kFeed)), QObject *parent = nullptr);
    ~Updater() override;

    static Updater *create(QQmlEngine *, QJSEngine *);

    State state() const { return m_state; }
    QString version() const { return m_version; }
    qreal progress() const { return m_progress; }
    Failure failure() const { return m_failure; }
    QDateTime checkedAt() const { return m_checkedAt; }

    void setFeed(const QUrl &feed) { m_feed = feed; }
    void setAllFeed(const QUrl &feed) { m_allFeed = feed; }

    bool beta() const { return m_beta; }
    void setBeta(bool beta);

    /// below 0 if a is older than b, 0 if the same, above 0 if newer. a test
    /// version, "1.1.0-beta.2", comes before the version it leads up to
    static int compareVersions(const QString &a, const QString &b);

    /// checks now and from here on by itself
    void start();
    /// checks if the last answer is two hours old at `now`
    void checkIfDue(const QDateTime &now);

    Q_INVOKABLE void check();
    /// downloads the version on offer and hands it to android's installer
    Q_INVOKABLE void install();
    /// the installer's answer when it did not install: the person said no, or
    /// it could not
    void installEnded(bool declined);

signals:
    void changed();
    void progressChanged();
    void betaChanged();
    /// the downloaded, checked apk
    void downloaded(const QString &path);

private:
    void readRelease(const QByteArray &body);
    void finishDownload(QNetworkReply *reply);
    void enter(State state, Failure failure = None);
    QString apkPath() const;

    QNetworkAccessManager *m_network;
    QString m_installed;
    QString m_directory;
    QUrl m_feed;
    QUrl m_allFeed {QString::fromLatin1(kAllFeed)};
    bool m_beta = false;
    /// switched while a check was out: its answer is for the other channel
    bool m_recheck = false;
    QTimer m_timer;
    State m_state = Idle;
    Failure m_failure = None;
    QString m_version;
    QUrl m_apkUrl;
    qint64 m_apkSize = 0;
    QByteArray m_apkSha256;
    /// the version the apk on disk is of, once it has been checked
    QString m_downloadedVersion;
    QDateTime m_checkedAt;
    qreal m_progress = 0;
    QFile m_file;
    QCryptographicHash m_hash {QCryptographicHash::Sha256};
    QPointer<QNetworkReply> m_reply;
};

} // namespace swift

#include "update/Updater.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

using namespace swift;

/// the releases of a repository, and one apk
class FakeReleases : public QTcpServer {
public:
    QString tag = QStringLiteral("v1.2.0");
    QByteArray apk = QByteArray(300'000, 'a');
    QString digest = QStringLiteral("sha256:") + QString::fromLatin1(QCryptographicHash::hash(apk, QCryptographicHash::Sha256).toHex());
    QStringList names {QStringLiteral("Swift-arm64-v8a.apk"), QStringLiteral("Swift-x86_64.apk")};
    int status = 200;
    /// every release, as the list of them answers: tag, and whether a test
    /// version; empty answers with the latest alone
    QList<std::pair<QString, bool>> all;
    QStringList asked;
    int checks = 0;
    int downloads = 0;

    FakeReleases()
    {
        if (!listen(QHostAddress::LocalHost)) {
            qFatal("no port");
        }
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
                const QByteArray request = socket->readAll();
                const bool download = request.startsWith("GET /apk");
                ++(download ? downloads : checks);
                asked << QString::fromLatin1(request.split(' ').value(1));
                const QByteArray body = download ? apk : request.contains("/all") ? list() : release();
                socket->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }
    QUrl url(const QString &path = {}) const { return QUrl(QStringLiteral("http://127.0.0.1:%1/%2").arg(serverPort()).arg(path)); }

private:
    QJsonObject releaseObject(const QString &tagName, bool prerelease) const
    {
        QJsonArray assets;
        for (const QString &name : names) {
            assets.append(QJsonObject {{"name", name}, {"size", 300'000}, {"digest", digest},
                                       {"browser_download_url", url(QStringLiteral("apk")).toString()}});
        }
        return QJsonObject {{"tag_name", tagName}, {"prerelease", prerelease}, {"assets", assets}};
    }
    QByteArray release() const { return QJsonDocument(releaseObject(tag, false)).toJson(); }
    QByteArray list() const
    {
        QJsonArray releases;
        for (const auto &[name, prerelease] : all) {
            releases.append(releaseObject(name, prerelease));
        }
        return QJsonDocument(releases).toJson();
    }
};

class UpdaterTest : public QObject {
    Q_OBJECT

    QNetworkAccessManager m_network;

private slots:
    void versionsCompareWithTheirTests_data()
    {
        QTest::addColumn<QString>("a");
        QTest::addColumn<QString>("b");
        QTest::addColumn<int>("order");
        QTest::newRow("numbers") << "1.0.3" << "1.0.2" << 1;
        QTest::newRow("same") << "1.0.3" << "v1.0.3" << 0;
        QTest::newRow("a test before its version") << "1.1.0-beta.1" << "1.1.0" << -1;
        QTest::newRow("a test after the one before") << "1.1.0-beta.1" << "1.0.3" << 1;
        QTest::newRow("tests in order") << "1.1.0-beta.2" << "1.1.0-beta.10" << -1;
        QTest::newRow("the same test") << "1.1.0-beta.2" << "1.1.0-beta.2" << 0;
    }
    void versionsCompareWithTheirTests()
    {
        QFETCH(QString, a);
        QFETCH(QString, b);
        QFETCH(int, order);
        const int found = Updater::compareVersions(a, b);
        QCOMPARE(found < 0 ? -1 : found > 0 ? 1 : 0, order);
        const int back = Updater::compareVersions(b, a);
        QCOMPARE(back < 0 ? -1 : back > 0 ? 1 : 0, -order);
    }

    /// switched to test versions, it looks again at once, through every
    /// release, and offers the newest test; switched back, only finished ones
    void betaVersionsAreOfferedOnlyWhenSwitchedOn()
    {
        FakeReleases releases;
        releases.tag = QStringLiteral("v1.0.3");
        releases.all = {{QStringLiteral("v1.1.0-beta.2"), true}, {QStringLiteral("v1.1.0-beta.1"), true},
                        {QStringLiteral("v1.0.3"), false}, {QStringLiteral("v1.0.2"), false}};
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.0.3"), directory.path(), releases.url());
        updater.setAllFeed(releases.url(QStringLiteral("all")));
        updater.start();
        QTRY_COMPARE(releases.checks, 1);
        QTRY_COMPARE(updater.state(), Updater::Idle);
        QCOMPARE(updater.version(), QString());

        updater.setBeta(true);
        QTRY_COMPARE(releases.checks, 2);
        QTRY_COMPARE(updater.state(), Updater::Available);
        QCOMPARE(updater.version(), QStringLiteral("1.1.0-beta.2"));
        QCOMPARE(releases.asked.last(), QStringLiteral("/all"));

        updater.setBeta(false);
        QTRY_COMPARE(releases.checks, 3);
        QTRY_COMPARE(updater.state(), Updater::Idle);
        QCOMPARE(updater.version(), QString());
    }

    /// on a test version, a newer test is offered, and the finished version
    /// it led up to; an older finished one is not
    void aTestVersionMovesOnToNewerOnes()
    {
        FakeReleases releases;
        releases.all = {{QStringLiteral("v1.1.0-beta.1"), true}, {QStringLiteral("v1.0.3"), false}};
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.1.0-beta.1"), directory.path(), releases.url());
        updater.setAllFeed(releases.url(QStringLiteral("all")));
        updater.setBeta(true);
        releases.tag = QStringLiteral("v1.0.3");
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Idle);
        QCOMPARE(updater.version(), QString());
        releases.all.prepend({QStringLiteral("v1.1.0"), false});
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Available);
        QCOMPARE(updater.version(), QStringLiteral("1.1.0"));
        updater.setBeta(false);
        releases.tag = QStringLiteral("v1.1.0");
        updater.check();
        QTRY_VERIFY(updater.state() != Updater::Checking);
        QCOMPARE(updater.version(), QStringLiteral("1.1.0"));
    }

    void onlyANewerVersionIsOffered_data()
    {
        QTest::addColumn<QString>("tag");
        QTest::addColumn<QString>("offered");
        QTest::newRow("newer") << "v1.10.0" << "1.10.0";
        QTest::newRow("the same") << "v1.9.0" << "";
        QTest::newRow("the same, shorter") << "v1.9" << "";
        QTest::newRow("older") << "v1.8.5" << "";
        QTest::newRow("not a version") << "nightly" << "";
    }
    void onlyANewerVersionIsOffered()
    {
        QFETCH(QString, tag);
        QFETCH(QString, offered);
        FakeReleases releases;
        releases.tag = tag;
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.9.0"), directory.path(), releases.url());
        updater.check();
        QTRY_VERIFY(updater.state() != Updater::Checking);
        QCOMPARE(updater.version(), offered);
        QCOMPARE(updater.failure(), tag == "nightly" ? Updater::CheckFailed : Updater::None);
    }

    void aReleaseWithoutACheckableApkIsNotOffered()
    {
        FakeReleases releases;
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.0.0"), directory.path(), releases.url());
        releases.names = {QStringLiteral("swift.zip")};
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Idle);
        releases.names = {QStringLiteral("Swift-arm64-v8a.apk"), QStringLiteral("Swift-x86_64.apk")};
        releases.digest.clear();
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Idle);
        QCOMPARE(releases.checks, 2);
    }

    void itChecksEveryTwoHours()
    {
        FakeReleases releases;
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.0.0"), directory.path(), releases.url());
        releases.status = 500;
        updater.checkIfDue(QDateTime::currentDateTimeUtc());
        QTRY_COMPARE(updater.failure(), Updater::CheckFailed);
        // no answer: asked again without waiting two hours
        releases.status = 200;
        updater.checkIfDue(QDateTime::currentDateTimeUtc());
        QTRY_COMPARE(updater.state(), Updater::Available);
        QCOMPARE(releases.checks, 2);
        updater.checkIfDue(updater.checkedAt().addSecs(2 * 60 * 60 - 1));
        QCOMPARE(updater.state(), Updater::Available);
        updater.checkIfDue(updater.checkedAt().addSecs(2 * 60 * 60));
        QCOMPARE(updater.state(), Updater::Checking);
        QTRY_COMPARE(updater.state(), Updater::Available);
        QCOMPARE(releases.checks, 3);
    }

    void theApkIsDownloadedCheckedAndKeptForAnotherTry()
    {
        FakeReleases releases;
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.0.0"), directory.path(), releases.url());
        QSignalSpy downloaded(&updater, &Updater::downloaded);
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Available);
        updater.install();
        QTRY_COMPARE(downloaded.count(), 1);
        QCOMPARE(updater.state(), Updater::Installing);
        QCOMPARE(updater.progress(), 1.0);
        QFile apk(downloaded.first().first().toString());
        QVERIFY(apk.open(QIODevice::ReadOnly));
        QCOMPARE(apk.readAll(), releases.apk);

        updater.installEnded(true);
        QCOMPARE(updater.state(), Updater::Available);
        QCOMPARE(updater.failure(), Updater::None);
        updater.install();
        QCOMPARE(downloaded.count(), 2);
        QCOMPARE(releases.downloads, 1);
        updater.installEnded(false);
        QCOMPARE(updater.failure(), Updater::InstallFailed);
    }

    void whatIsNotTheAnnouncedApkIsThrownAway_data()
    {
        QTest::addColumn<QByteArray>("apk");
        QTest::newRow("other bytes") << QByteArray(300'000, 'b');
        QTest::newRow("cut short") << QByteArray(1'000, 'a');
        QTest::newRow("too long") << QByteArray(900'000, 'a');
    }
    void whatIsNotTheAnnouncedApkIsThrownAway()
    {
        QFETCH(QByteArray, apk);
        FakeReleases releases;
        releases.apk = apk;
        QTemporaryDir directory;
        Updater updater(&m_network, QStringLiteral("1.0.0"), directory.path(), releases.url());
        QSignalSpy downloaded(&updater, &Updater::downloaded);
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::Available);
        updater.install();
        QTRY_COMPARE(updater.failure(), Updater::DownloadFailed);
        QCOMPARE(updater.state(), Updater::Available);
        QCOMPARE(downloaded.count(), 0);
        QVERIFY(!QFile::exists(directory.filePath(QStringLiteral("update.apk"))));
    }
};

QTEST_GUILESS_MAIN(UpdaterTest)
#include "tst_updater.moc"

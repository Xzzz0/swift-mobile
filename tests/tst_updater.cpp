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
                const bool download = socket->readAll().startsWith("GET /apk");
                ++(download ? downloads : checks);
                const QByteArray body = download ? apk : release();
                socket->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }
    QUrl url(const QString &path = {}) const { return QUrl(QStringLiteral("http://127.0.0.1:%1/%2").arg(serverPort()).arg(path)); }

private:
    QByteArray release() const
    {
        QJsonArray assets;
        for (const QString &name : names) {
            assets.append(QJsonObject {{"name", name}, {"size", 300'000}, {"digest", digest},
                                       {"browser_download_url", url(QStringLiteral("apk")).toString()}});
        }
        return QJsonDocument(QJsonObject {{"tag_name", tag}, {"assets", assets}}).toJson();
    }
};

class UpdaterTest : public QObject {
    Q_OBJECT

    QNetworkAccessManager m_network;

private slots:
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

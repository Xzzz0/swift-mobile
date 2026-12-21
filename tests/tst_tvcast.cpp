#include "app/Settings.h"
#include "cast/TvCast.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>

#include <QtQml/qqmlextensionplugin.h>

#include <cmath>

Q_IMPORT_QML_PLUGIN(SwiftPlugin)

using namespace swift;

namespace {

/// a samsung television as far as swift sees it: its device api over http
/// and its remote-control channel over a websocket
class FakeTelevision : public QObject {
    Q_OBJECT
public:
    QTcpServer api;
    QWebSocketServer remote {QStringLiteral("tv"), QWebSocketServer::NonSecureMode};
    QString power = QStringLiteral("on");
    bool allow = true;
    QString givenToken = QStringLiteral("token-1");
    QStringList received;
    QList<QByteArray> requests;
    QUrl remoteUrl;
    QWebSocket *socket = nullptr;

    FakeTelevision()
    {
        api.listen(QHostAddress::LocalHost);
        remote.listen(QHostAddress::LocalHost);
        connect(&api, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = api.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                if (!socket->peek(4096).contains("\r\n\r\n")) {
                    return;
                }
                requests.append(socket->readAll().split('\r').first());
                const QByteArray body = QJsonDocument(QJsonObject {
                    {"device", QJsonObject {{"name", "Living Room TV"}, {"PowerState", power}, {"wifiMac", "80:47:86:00:00:01"}}},
                }).toJson();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        connect(&remote, &QWebSocketServer::newConnection, this, [this] {
            QWebSocket *socket = remote.nextPendingConnection();
            this->socket = socket;
            remoteUrl = socket->requestUrl();
            connect(socket, &QWebSocket::textMessageReceived, this, [this](const QString &text) { received.append(text); });
            if (allow) {
                socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject {
                    {"event", "ms.channel.connect"}, {"data", QJsonObject {{"token", givenToken}}},
                }).toJson(QJsonDocument::Compact)));
            } else {
                socket->sendTextMessage(QStringLiteral(R"({"event":"ms.channel.unauthorized"})"));
            }
        });
    }
};

} // namespace

class TvCastTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_home;
    Settings *m_settings = nullptr;

    void useFakeSound(TvCast &cast, QList<float> *pending, bool *enabled)
    {
        cast.setSoundSource(
            [pending](float *out, qsizetype capacity) {
                const qsizetype count = std::min(capacity, pending->size()) & ~qsizetype(1);
                std::copy_n(pending->cbegin(), count, out);
                pending->remove(0, count);
                return count;
            },
            [] { return 44'100; }, [enabled](bool on) { *enabled = on; });
    }

private slots:
    void initTestCase()
    {
        m_settings = new Settings(m_home.filePath(QStringLiteral("swift.conf")), this);
    }

    void qmlUsesTheAppsOwn()
    {
        TvCast app(nullptr);
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQml\nimport Swift\nQtObject { property QtObject cast: TvCast }", QUrl());
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QCOMPARE(object->property("cast").value<QObject *>(), &app);
    }

    void aTelevisionIsAskedToOpenThePageAndRemembersSwift()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);

        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_VERIFY(!television.received.isEmpty());
        QCOMPARE(cast.televisionName(), QStringLiteral("Living Room TV"));
        QCOMPARE(cast.state(), TvCast::Opening);
        const QJsonObject launch = QJsonDocument::fromJson(television.received.constLast().toUtf8()).object();
        QCOMPARE(launch.value("method").toString(), QStringLiteral("ms.channel.emit"));
        const QJsonObject data = launch.value("params").toObject().value("data").toObject();
        QCOMPARE(data.value("appId").toString(), QStringLiteral("org.tizen.browser"));
        QCOMPARE(data.value("metaTag").toString(), cast.pageUrl());
        QVERIFY(cast.pageUrl().startsWith(QStringLiteral("http://127.0.0.1:")));
        QCOMPARE(QUrlQuery(television.remoteUrl).queryItemValue("name"), QStringLiteral("U3dpZnQ="));
        QCOMPARE(cast.tokenFor(QStringLiteral("127.0.0.1")), QStringLiteral("token-1"));

        // the next time, it shows the token, so the television does not ask
        cast.stop();
        QCOMPARE(cast.state(), TvCast::Off);
        television.received.clear();
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_VERIFY(!television.received.isEmpty());
        QCOMPARE(QUrlQuery(television.remoteUrl).queryItemValue("token"), QStringLiteral("token-1"));
        cast.stop();
    }

    void aTelevisionIgnoringTheWaysGetsItsBrowserOpenedAndTheAddressShown()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);

        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE_WITH_TIMEOUT(television.received.size(), 3, 20'000);
        QCOMPARE(cast.problem(), TvCast::NoProblem);
        QTRY_COMPARE_WITH_TIMEOUT(cast.problem(), TvCast::NotOpened, 10'000);
        QCOMPARE(cast.state(), TvCast::Opening);
        QTRY_VERIFY(television.requests.contains("POST /api/v2/applications/org.tizen.browser HTTP/1.1"));
        cast.stop();

        // the next time, its browser is opened at once
        television.received.clear();
        television.requests.clear();
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_VERIFY_WITH_TIMEOUT(television.requests.contains("POST /api/v2/applications/org.tizen.browser HTTP/1.1"), 3'000);
        QCOMPARE(television.received.size(), 1);
        // the browser was in front already, and says nothing: swift clicks its address bar anyway
        QTRY_VERIFY_WITH_TIMEOUT(television.received.last().contains("LeftClick"), 15'000);
        cast.stop();
        m_settings->remove(QStringLiteral("tvPlainBrowser/127.0.0.1"));
    }
    void theBrowsersLastTabOfAnEarlierTimeLeadsIn()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);
        QTRY_VERIFY(!television.received.isEmpty());

        // a guess is no page: once the browser is up, swift still goes to its address bar
        QNetworkAccessManager network;
        const QString root = QStringLiteral("http://127.0.0.1:%1/").arg(cast.pagePort());
        QNetworkReply *guess = network.get(QNetworkRequest(QUrl(root)));
        QTRY_VERIFY(guess->isFinished());
        QCOMPARE(guess->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
        television.received.clear();
        television.socket->sendTextMessage(QStringLiteral(R"({"event":"ms.remote.touchEnable"})"));
        // samsung's browser has a pointer: it goes to the corner, onto the bar, and clicks
        QTRY_COMPARE_WITH_TIMEOUT(television.received.size(), 8, 5'000);
        QVERIFY(television.received.at(0).contains("ProcessMouseDevice"));
        QVERIFY(television.received.at(7).contains("LeftClick"));

        // the page comes; the next time, the television brings it back under this time's path
        const QString earlier = QUrl(cast.pageUrl()).path();
        QWebSocket first;
        first.open(QUrl(cast.pageUrl().replace("http", "ws") + "ws"));
        QTRY_COMPARE(cast.listeners(), 1);
        cast.stop();
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);
        QVERIFY(QUrl(cast.pageUrl()).path() != earlier);
        const QString port = QString::number(cast.pagePort());
        QNetworkReply *page = network.get(QNetworkRequest(QUrl("http://127.0.0.1:" + port + earlier)));
        QTRY_VERIFY(page->isFinished());
        QCOMPARE(page->error(), QNetworkReply::NoError);
        QVERIFY(page->readAll().contains("swiftTv"));
        // any other path of that shape still leads nowhere
        QNetworkReply *other = network.get(QNetworkRequest(QUrl("http://127.0.0.1:" + port + "/49jclwos/")));
        QTRY_VERIFY(other->isFinished());
        QCOMPARE(other->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
        QWebSocket socket;
        socket.open(QUrl("ws://127.0.0.1:" + port + earlier + "ws"));
        QTRY_COMPARE(cast.listeners(), 1);
        cast.stop();
        m_settings->remove(QStringLiteral("tvSecrets/127.0.0.1"));
    }

    void theAddressIsTypedWhenTheBrowsersKeyboardComesUp()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);

        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_VERIFY(!television.received.isEmpty());
        television.received.clear();
        // as a samsung from 2020 says it when its address bar is chosen
        television.socket->sendTextMessage(QStringLiteral(R"({"data":"url","entrylimit":2048,"event":"ms.remote.imeStart"})"));
        QTRY_COMPARE(television.received.size(), 2);
        const QJsonObject typed = QJsonDocument::fromJson(television.received.at(0).toUtf8()).object().value("params").toObject();
        QCOMPARE(typed.value("TypeOfRemote").toString(), QStringLiteral("SendInputString"));
        QCOMPARE(QByteArray::fromBase64(typed.value("Cmd").toString().toLatin1()), cast.pageUrl().toUtf8());
        QCOMPARE(QJsonDocument::fromJson(television.received.at(1).toUtf8()).object().value("params").toObject().value("TypeOfRemote").toString(),
                 QStringLiteral("SendInputEnd"));
        // no page came: enter is pressed once more
        QTRY_COMPARE(television.received.size(), 3);
        QVERIFY(television.received.at(2).contains("KEY_ENTER"));
        cast.stop();
    }

    void aCoverFromTheWebIsFetchedByThePhone()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);

        QWebSocket page;
        QStringList texts;
        connect(&page, &QWebSocket::textMessageReceived, this, [&](const QString &text) { texts.append(text); });
        page.open(QUrl(cast.pageUrl().replace(QStringLiteral("http"), QStringLiteral("ws")) + "ws"));
        QTRY_COMPARE(cast.listeners(), 1);
        // a server the television may not reach (here: the fake one's api)
        cast.publishSong({{"title", "Song"}, {"art", QStringLiteral("http://127.0.0.1:%1/Items/1/Images/Primary?api_key=k").arg(television.api.serverPort())}});
        QTRY_VERIFY(television.requests.contains("GET /Items/1/Images/Primary?api_key=k HTTP/1.1"));
        QString art;
        QTRY_VERIFY((art = QJsonDocument::fromJson(texts.constLast().toUtf8()).object().value("art").toString()).startsWith("art?"));
        QNetworkAccessManager network;
        QNetworkReply *reply = network.get(QNetworkRequest(QUrl(cast.pageUrl() + art)));
        QTRY_VERIFY(reply->isFinished());
        QCOMPARE(reply->error(), QNetworkReply::NoError);
        QVERIFY(reply->readAll().contains("Living Room TV"));
        cast.stop();
    }

    void aSleepingTelevisionIsWokenFirst()
    {
        FakeTelevision television;
        television.power = QStringLiteral("standby");
        TvCast cast(nullptr);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_VERIFY(!television.received.isEmpty());
        QVERIFY(television.received.first().contains("KEY_POWER"));
        QCOMPARE(cast.state(), TvCast::Opening);
        television.power = QStringLiteral("on");
        QTRY_VERIFY_WITH_TIMEOUT(television.received.size() == 2, 8000);
        QVERIFY(television.received.at(1).contains("org.tizen.browser"));
        cast.stop();
    }

    void aRefusingTelevisionSaysSo()
    {
        FakeTelevision television;
        television.allow = false;
        TvCast cast(nullptr);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Off);
        QCOMPARE(cast.problem(), TvCast::Refused);
    }

    void nothingThereIsUnreachable()
    {
        TvCast cast(nullptr);
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost);
        const quint16 port = closed.serverPort();
        closed.close();
        cast.setTelevisionPorts(port, port, false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Off);
        QCOMPARE(cast.problem(), TvCast::Unreachable);
        cast.start(QStringLiteral("not an address"));
        QCOMPARE(cast.problem(), TvCast::Unreachable);
    }

    void thePageGetsTheSongTheSoundAndSendsCommands()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        QTemporaryDir covers;
        QFile cover(covers.filePath(QStringLiteral("cover.png")));
        QVERIFY(cover.open(QIODevice::WriteOnly));
        cover.write("\x89PNG fake");
        cover.close();
        cast.publishSong({{"title", "Song"}, {"artists", "Someone"}, {"art", QUrl::fromLocalFile(cover.fileName()).toString()}});
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);

        // the page itself
        QNetworkAccessManager network;
        QNetworkReply *page = network.get(QNetworkRequest(QUrl(cast.pageUrl())));
        QTRY_VERIFY(page->isFinished());
        QCOMPARE(page->error(), QNetworkReply::NoError);
        QVERIFY(page->readAll().contains("swiftTv"));
        QCOMPARE(page->rawHeader("Referrer-Policy"), QByteArray("no-referrer"));
        // a samsung from 2018 asks without the last slash: it is sent to the page
        QNetworkRequest slashless(QUrl(cast.pageUrl().chopped(1)));
        slashless.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        QNetworkReply *redirect = network.get(slashless);
        QTRY_VERIFY(redirect->isFinished());
        QCOMPARE(redirect->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 302);
        QCOMPARE(redirect->rawHeader("Location"), QUrl(cast.pageUrl()).path().toUtf8());
        QNetworkReply *missing = network.get(QNetworkRequest(QUrl(cast.pageUrl() + "secret")));
        QTRY_VERIFY(missing->isFinished());
        QCOMPARE(missing->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
        // others on the wi-fi, without the page's own path, get nothing
        const QString root = QStringLiteral("http://127.0.0.1:%1/").arg(cast.pagePort());
        QCOMPARE(cast.pageUrl().size(), root.size() + 9);
        for (const QString &guess : {root, root + "index.html", root + "art"}) {
            QNetworkReply *reply = network.get(QNetworkRequest(QUrl(guess)));
            QTRY_VERIFY(reply->isFinished());
            QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
        }
        QWebSocket stranger;
        QSignalSpy strangerGone(&stranger, &QWebSocket::disconnected);
        stranger.open(QUrl(QStringLiteral("ws://127.0.0.1:%1/ws").arg(cast.pagePort())));
        QTRY_COMPARE(strangerGone.size(), 1);
        QCOMPARE(cast.listeners(), 0);

        // as a television's browser would: it connects, the phone goes quiet
        QWebSocket socket;
        QStringList texts;
        QList<QByteArray> sound;
        connect(&socket, &QWebSocket::textMessageReceived, this, [&](const QString &text) { texts.append(text); });
        connect(&socket, &QWebSocket::binaryMessageReceived, this, [&](const QByteArray &bytes) { sound.append(bytes); });
        QSignalSpy commands(&cast, &TvCast::commandReceived);
        socket.open(QUrl(cast.pageUrl().replace("http", "ws") + "ws"));
        QTRY_COMPARE(cast.state(), TvCast::Streaming);
        QVERIFY(enabled);
        QCOMPARE(cast.listeners(), 1);
        QTRY_COMPARE(texts.size(), 2);
        QCOMPARE(QJsonDocument::fromJson(texts.at(0).toUtf8()).object().value("rate").toInt(), 44'100);
        const QJsonObject song = QJsonDocument::fromJson(texts.at(1).toUtf8()).object();
        QCOMPARE(song.value("title").toString(), QStringLiteral("Song"));
        // the phone's own cover comes from the phone, and only that one file
        QCOMPARE(song.value("art").toString(), QStringLiteral("art?1"));
        QNetworkReply *art = network.get(QNetworkRequest(QUrl(cast.pageUrl() + "art?1")));
        QTRY_VERIFY(art->isFinished());
        QCOMPARE(art->readAll(), QByteArray("\x89PNG fake"));
        QCOMPARE(art->header(QNetworkRequest::ContentTypeHeader).toString(), QStringLiteral("image/png"));
        cast.publishSong({{"title", "Other"}, {"art", "image://made/in-the-app"}});
        QTRY_COMPARE(texts.size(), 3);
        QCOMPARE(QJsonDocument::fromJson(texts.at(2).toUtf8()).object().value("art").toString(), QString());
        texts.removeLast();

        pending = {0.5f, -0.5f, 1.5f, -2.0f};
        QTRY_COMPARE(sound.size(), 1);
        QCOMPARE(sound.first().size(), 8);
        const auto *samples = reinterpret_cast<const qint16 *>(sound.first().constData());
        QCOMPARE(samples[0], qint16(16384));
        QCOMPARE(samples[1], qint16(-16384));
        QCOMPARE(samples[2], qint16(32767));
        QCOMPARE(samples[3], qint16(-32767));

        cast.publishState(true, 1000, 2000);
        QTRY_COMPARE(texts.size(), 3);
        socket.sendTextMessage(QStringLiteral(R"({"type":"command","command":"next"})"));
        socket.sendTextMessage(QStringLiteral(R"({"type":"command","command":"rm -rf"})"));
        QTRY_COMPARE(commands.size(), 1);
        QCOMPARE(commands.first().first().toString(), QStringLiteral("next"));

        // the television closes it: the phone plays again
        socket.close();
        QTRY_COMPARE(cast.listeners(), 0);
        QVERIFY(!enabled);
        QCOMPARE(cast.problem(), TvCast::NotOpened);
        cast.stop();
    }

    void stoppingEndsThePage()
    {
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        QList<float> pending;
        useFakeSound(cast, &pending, &enabled);
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);
        QWebSocket socket;
        socket.open(QUrl(cast.pageUrl().replace("http", "ws") + "ws"));
        QTRY_VERIFY(enabled);
        QSignalSpy closed(&socket, &QWebSocket::disconnected);
        cast.stop();
        QVERIFY(!enabled);
        QTRY_COMPARE(closed.size(), 1);
        QCOMPARE(cast.pageUrl(), QString());
    }

    void neighboursAreTheOwnHomeNetwork()
    {
        QNetworkAddressEntry home;
        home.setIp(QHostAddress(QStringLiteral("192.168.178.30")));
        home.setPrefixLength(24);
        QNetworkAddressEntry mobileData;
        mobileData.setIp(QHostAddress(QStringLiteral("100.71.3.9")));
        mobileData.setPrefixLength(30);
        QNetworkAddressEntry linkLocal;
        linkLocal.setIp(QHostAddress(QStringLiteral("169.254.10.2")));
        linkLocal.setPrefixLength(16);
        const QStringList addresses = TvCast::neighbours({home, mobileData, linkLocal, home});
        QCOMPARE(addresses.size(), 253);
        QVERIFY(addresses.contains(QStringLiteral("192.168.178.22")));
        QVERIFY(addresses.contains(QStringLiteral("192.168.178.1")));
        QVERIFY(addresses.contains(QStringLiteral("192.168.178.254")));
        QVERIFY(!addresses.contains(QStringLiteral("192.168.178.30")));
        QVERIFY(!addresses.contains(QStringLiteral("192.168.178.0")));
        QVERIFY(!addresses.contains(QStringLiteral("192.168.178.255")));
    }

    /// SWIFT_TV_REAL=<seconds>: finds the real televisions on the network as
    /// the app does, and asks every one of them at once to open the page
    void realTelevisions()
    {
        const int seconds = qEnvironmentVariableIntValue("SWIFT_TV_REAL");
        if (seconds <= 0) {
            QSKIP("set SWIFT_TV_REAL to try the televisions on this network");
        }
        TvCast finder(nullptr);
        finder.search();
        QTRY_VERIFY_WITH_TIMEOUT(!finder.searching(), 10'000);
        qInfo() << "FOUND" << finder.televisions();
        QVERIFY(!finder.televisions().isEmpty());
        std::vector<std::unique_ptr<TvCast>> casts;
        bool enabled = false;
        double phase = 0;
        for (const QVariant &television : finder.televisions()) {
            const QString address = television.toMap().value(QStringLiteral("address")).toString();
            if (qEnvironmentVariableIsSet("SWIFT_TV_ONLY") && address != qEnvironmentVariable("SWIFT_TV_ONLY")) {
                continue;
            }
            auto cast = std::make_unique<TvCast>(nullptr);
            cast->setSoundSource(
                [&](float *out, qsizetype capacity) {
                    const qsizetype frames = std::min<qsizetype>(capacity / 2, 1'200);
                    for (qsizetype frame = 0; frame < frames; ++frame) {
                        const float sample = float(std::sin(phase) * 0.15);
                        phase += 2 * M_PI * 440 / 48'000;
                        out[2 * frame] = sample;
                        out[2 * frame + 1] = sample;
                    }
                    return enabled ? frames * 2 : 0;
                },
                [] { return 48'000; }, [&](bool on) { enabled = on; });
            cast->publishSong({{"title", "Swift Test"}, {"artists", "Claude"}, {"album", "TV-Test"},
                               {"colors", QVariantMap {{"primary", "#8fd0ff"}, {"base", "#1b2a36"}}}});
            cast->publishState(true, 0, 600'000);
            connect(cast.get(), &TvCast::changed, this, [c = cast.get(), address] {
                qInfo() << "TV" << address << c->televisionName() << c->state() << c->problem() << c->pageUrl();
            });
            connect(cast.get(), &TvCast::listenersChanged, this,
                    [c = cast.get(), address] { qInfo() << "TV" << address << "listeners" << c->listeners(); });
            connect(cast.get(), &TvCast::commandReceived, this,
                    [address](const QString &command) { qInfo() << "TV" << address << "COMMAND" << command; });
            cast->start(address);
            casts.push_back(std::move(cast));
        }
        QTest::qWait(seconds * 1000);
        for (const auto &cast : casts) {
            qInfo() << "END" << cast->televisionName() << cast->state() << cast->problem() << "listeners" << cast->listeners();
        }
    }

    /// SWIFT_TV_LOOK=<seconds>: serves the page with a tone and a song for a
    /// browser to look at, printing the address
    void servesForALook()
    {
        const int seconds = qEnvironmentVariableIntValue("SWIFT_TV_LOOK");
        if (seconds <= 0) {
            QSKIP("set SWIFT_TV_LOOK to look at the page in a browser");
        }
        FakeTelevision television;
        TvCast cast(nullptr);
        bool enabled = false;
        double phase = 0;
        cast.setSoundSource(
            [&](float *out, qsizetype capacity) {
                // as a device does: 25 ms of a 440 hz tone each time it is asked
                const qsizetype frames = std::min<qsizetype>(capacity / 2, 1'200);
                for (qsizetype frame = 0; frame < frames; ++frame) {
                    const float sample = float(std::sin(phase) * 0.2);
                    phase += 2 * M_PI * 440 / 48'000;
                    out[2 * frame] = sample;
                    out[2 * frame + 1] = sample;
                }
                return enabled ? frames * 2 : 0;
            },
            [] { return 48'000; }, [&](bool on) { enabled = on; });
        cast.setTelevisionPorts(television.api.serverPort(), television.remote.serverPort(), false);
        QVariantList lyrics;
        const QStringList words {"First line of the song", "Second line, a little longer than the first",
                                 "", "The third one", "And the last line"};
        for (int index = 0; index < words.size(); ++index) {
            lyrics.append(QVariantMap {{"t", index * 3000}, {"text", words.at(index)}});
        }
        cast.publishSong({{"title", "A Song With A Long Title"}, {"artists", "Someone, Someone Else"},
                          {"album", "The Album"}, {"art", qEnvironmentVariable("SWIFT_TV_ART")}, {"synced", true},
                          {"lyrics", lyrics}, {"colors", QVariantMap {{"primary", "#8fd0ff"}, {"base", "#1b2a36"}}}});
        cast.publishState(true, 1000, 180'000);
        connect(&cast, &TvCast::commandReceived, this, [](const QString &command) { qInfo() << "COMMAND" << command; });
        cast.start(QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cast.state(), TvCast::Opening);
        qInfo() << "LOOK" << cast.pageUrl();
        QTest::qWait(seconds * 1000);
    }
};

QTEST_GUILESS_MAIN(TvCastTest)
#include "tst_tvcast.moc"

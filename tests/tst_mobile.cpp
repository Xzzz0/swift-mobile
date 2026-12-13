#include "ViewRig.h"

#include "app/Fonts.h"

#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>

using namespace swift;
using Rig = swift::testing::ViewRig;

/// the phone's layout: its settings, the first setup and the tour
class MobileTest : public QObject {
    Q_OBJECT

    static QQuickItem *named(QQuickItem *root, const QString &name)
    {
        if (root->objectName() == name) {
            return root;
        }
        for (QQuickItem *child : root->childItems()) {
            if (QQuickItem *found = named(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    static void tap(QQuickItem *item)
    {
        QVERIFY(item);
        // what fades in is there a frame after it was told to
        QTRY_VERIFY(item->isVisible() && item->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(item, "clicked"));
        Rig::settle();
    }

private slots:
    void initTestCase()
    {
        swift::fonts::loadInterfaceFont();
        qputenv("SWIFT_MOBILE", "1");
        qputenv("QT_MAX_CACHED_GLYPH_SIZE", "512");
    }

    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^(?!(Populating font family aliases|.*QWaylandTextInputv3)).*")));
    }

    /// every row of the list opens its page, and back returns to the list
    void settingsOpenFromAListAndComeBack()
    {
        Rig rig;
        const auto settings = rig.show(QStringLiteral("MobileSettings"));
        QVERIFY(settings);
        settings->setProperty("titles", QStringList {"a", "b", "c", "d", "e", "f", "g", "h"});
        settings->setProperty("symbols", QStringList(8, QStringLiteral("info")));
        settings->setProperty("shapes", QStringList(8, QStringLiteral("gem")));
        settings->setSize({384, 832});
        QSignalSpy closed(settings.get(), SIGNAL(closeRequested()));
        for (int page = 0; page < 8; ++page) {
            tap(named(settings.get(), QStringLiteral("settingsEntry%1").arg(page)));
            QCOMPARE(settings->property("page").toInt(), page);
            QVERIFY(named(settings.get(), QStringLiteral("settingsPage"))->isVisible());
            QVERIFY(!named(settings.get(), QStringLiteral("settingsList"))->isVisible());
            QVERIFY(!rig.render().isNull());
            QVERIFY(named(settings.get(), QStringLiteral("settingsPage"))->property("contentHeight").toReal() > 100);
            tap(named(settings.get(), QStringLiteral("settingsBack")));
            QCOMPARE(settings->property("page").toInt(), -1);
            QCOMPARE(closed.count(), 0);
        }
        tap(named(settings.get(), QStringLiteral("settingsBack")));
        QCOMPARE(closed.count(), 1);
    }

    /// nothing connected: the setup asks which, shows the chosen one's steps
    /// alone, and goes back to the question
    void theSetupAsksWhichFirst()
    {
        Rig rig;
        const auto setup = rig.show(QStringLiteral("SetupView"));
        QVERIFY(setup);
        auto *spotify = named(setup.get(), QStringLiteral("setupSpotify"));
        auto *jellyfin = named(setup.get(), QStringLiteral("setupJellyfin"));
        auto *password = named(setup.get(), QStringLiteral("jellyfinPassword"));
        auto *back = named(setup.get(), QStringLiteral("setupBack"));
        QVERIFY(spotify && jellyfin && password && back);
        QVERIFY(spotify->isVisible() && jellyfin->isVisible());
        QVERIFY(!password->isVisible() && !back->isVisible());

        tap(jellyfin);
        QVERIFY(rig.jellyfin.isActive());
        QVERIFY(password->isVisible() && !jellyfin->isVisible());

        tap(back);
        QVERIFY(jellyfin->isVisible() && !password->isVisible());
        tap(spotify);
        QVERIFY(!rig.jellyfin.isActive());
        QVERIFY(!password->isVisible() && !spotify->isVisible());
    }

    /// a place is explained once, after a moment there, and not again
    void aPlaceIsExplainedOnce()
    {
        Rig rig;
        const auto tip = rig.show(QStringLiteral("TourTip"));
        QVERIFY(tip);
        QVERIFY(!tip->property("open").toBool());
        tip->setProperty("place", QStringLiteral("home"));
        QVERIFY(!tip->property("open").toBool());
        QTRY_VERIFY(tip->property("open").toBool());
        QVERIFY(rig.settings.seenTips().isEmpty());
        tap(named(tip.get(), QStringLiteral("tourDone")));
        QVERIFY(!tip->property("open").toBool());
        QCOMPARE(rig.settings.seenTips(), QStringList {QStringLiteral("home")});

        // leaving a place whose tip shows counts as read, and the next
        // place gets its own
        tip->setProperty("place", QStringLiteral("search"));
        QTRY_COMPARE(tip->property("shown").toString(), QStringLiteral("search"));
        tip->setProperty("place", QStringLiteral("home"));
        QVERIFY(!tip->property("open").toBool());
        QVERIFY(rig.settings.seenTips().contains(QStringLiteral("search")));
        QTest::qWait(1200);
        QVERIFY(!tip->property("open").toBool());

        // passing through says nothing, and is not counted
        tip->setProperty("place", QStringLiteral("songs"));
        tip->setProperty("place", QString());
        QTest::qWait(1200);
        QVERIFY(!tip->property("open").toBool());
        QVERIFY(!rig.settings.seenTips().contains(QStringLiteral("songs")));

        // turned off, it stays quiet; the settings bring it all back
        tip->setProperty("place", QStringLiteral("songs"));
        QTRY_VERIFY(tip->property("open").toBool());
        tap(named(tip.get(), QStringLiteral("tourOff")));
        QVERIFY(!rig.settings.tipsEnabled());
        QVERIFY(!tip->property("open").toBool());
        tip->setProperty("place", QStringLiteral("album"));
        QTest::qWait(1200);
        QVERIFY(!tip->property("open").toBool());
        rig.settings.setSeenTips({});
        rig.settings.setTipsEnabled(true);
        QTRY_VERIFY(tip->property("open").toBool());
    }

    /// a newer version shows its card until it is put off
    void aNewVersionIsOffered()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                const QByteArray asset = R"({"size":5,"digest":"sha256:00","browser_download_url":"http://127.0.0.1/a","name":)";
                const QByteArray body = R"({"tag_name":"v1.2.0","assets":[)" + asset + R"("a-x86_64.apk"},)" + asset
                    + R"("a-arm64-v8a.apk"}]})";
                socket->write("HTTP/1.1 200 X\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        Rig rig;
        const auto card = rig.show(QStringLiteral("UpdateCard"));
        QVERIFY(card);
        QVERIFY(!card->property("open").toBool());
        rig.updater.setFeed(QUrl(QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort())));
        rig.updater.check();
        QTRY_VERIFY(card->property("open").toBool());
        QVERIFY(card->property("title").toString().contains(QStringLiteral("1.2.0")));
        card->setWidth(368);
        QVERIFY(!rig.render().isNull());
        tap(named(card.get(), QStringLiteral("updateLater")));
        QVERIFY(!card->property("open").toBool());
    }

    /// an open panel covers the cover on a phone, which must not flash up
    /// before it as the player opens
    void thePlayerOpensOnItsPanelAlone()
    {
        Rig rig;
        rig.playSomething();
        rig.settings.setImmersivePlayerPanel(QStringLiteral("sleep"));
        QQmlComponent component(&rig.engine);
        component.setData("import QtQuick\nimport Swift\nItem { width: 384; height: 832\n"
                          "    ImmersivePlayer { anchors.fill: parent } }", QUrl());
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *item = qobject_cast<QQuickItem *>(object.get());
        item->setParentItem(rig.window->contentItem());
        auto *cover = named(item, QStringLiteral("immersiveNowPlaying"));
        QVERIFY(cover);
        QVERIFY(!cover->isVisible());
        QVERIFY(named(item, QStringLiteral("immersivePanel"))->isVisible());
    }

    /// built ahead and kept, so it opens at a tap; until then it takes no
    /// keys, tells nothing and does not follow a jam
    void thePlayerWaitsBuilt()
    {
        Rig rig;
        // the tray's menu is native, and the platform tests run on has none
        rig.settings.setTrayIcon(false);
        // the layout settles on its size as the loader gives it one
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Binding loop detected for property \"artworkSize\"")));
        rig.playSomething();
        rig.settings.setImmersivePlayerPanel(QStringLiteral("jam"));
        QQmlComponent component(&rig.engine, QUrl(QStringLiteral("qrc:/qt/qml/Swift/qml/Main.qml")));
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.get());
        QVERIFY(window);
        const auto find = [&](const char *name) { return named(window->contentItem(), QLatin1StringView(name)); };
        QTRY_VERIFY(find("immersivePanel"));
        auto *panel = find("immersivePanel");
        auto *player = panel->parentItem()->parentItem();
        QCOMPARE(window->property("immersiveReveal").toReal(), 0.0);
        QVERIFY(!player->isVisible());
        QVERIFY(!player->hasActiveFocus());
        QVERIFY(!panel->property("active").toBool());
        QTest::qWait(1200);
        QVERIFY(!find("playerTip")->property("open").toBool());

        rig.settings.setImmersivePlayerPanel(QStringLiteral("sleep"));
        for (int round = 0; round < 2; ++round) {
            rig.app.handleCommand(QStringLiteral("immersive"));
            // at once: there is nothing to wait for
            QVERIFY(window->property("immersiveReveal").toReal() > 0);
            QVERIFY(player->isVisible());
            QCOMPARE(player->property("shownPanel").toString(), QStringLiteral("sleep"));
            QTRY_COMPARE(window->property("immersiveReveal").toReal(), 1.0);
            QVERIFY(player->hasActiveFocus());
            rig.app.handleCommand(QStringLiteral("close-immersive"));
            QTRY_COMPARE(window->property("immersiveReveal").toReal(), 0.0);
            QCOMPARE(find("immersivePanel"), panel);
            QVERIFY(!player->hasActiveFocus());
        }
    }

    /// the visualizer draws behind the controls: the cover and everything
    /// under it stay where they are with it on
    void theVisualizerMovesNothing()
    {
        Rig rig;
        rig.settings.setTipsEnabled(false);
        rig.settings.setReduceMotion(true);
        rig.settings.setImmersivePlayerPanel(QStringLiteral("artwork"));
        rig.settings.setImmersiveVisualizer(false);
        rig.playSomething();
        const auto player = rig.show(QStringLiteral("ImmersivePlayer"));
        QVERIFY(player);
        for (const QSizeF size : {QSizeF(384, 823), QSizeF(384, 735), QSizeF(360, 640)}) {
            player->setSize(size);
            const auto place = [&](const char *name) {
                rig.render();
                Rig::settle();
                auto *item = named(player.get(), QLatin1StringView(name));
                return item->mapRectToItem(player.get(), QRectF(0, 0, item->width(), item->height()));
            };
            rig.settings.setImmersiveVisualizer(false);
            const QRectF cover = place("immersiveArtwork");
            const QRectF controls = place("immersiveTransport");
            rig.settings.setImmersiveVisualizer(true);
            QCOMPARE(place("immersiveArtwork"), cover);
            QCOMPARE(place("immersiveTransport"), controls);
            const QRectF spectrum = place("immersiveSpectrum");
            QVERIFY(spectrum.bottom() <= size.height() && spectrum.height() > 60);
        }
    }

    /// android types enter as a line break: a field of one line takes it as
    /// enter, and drops the one a paste ends in
    void aLineBreakIsEnterInAFieldOfOneLine()
    {
        Rig rig;
        const auto field = rig.show(QStringLiteral("OutlinedTextField"));
        QVERIFY(field);
        auto *input = field->property("inputItem").value<QQuickItem *>();
        QVERIFY(input);
        QSignalSpy accepted(field.get(), SIGNAL(accepted()));
        const auto insert = [&](int at, const QString &text) {
            QVERIFY(QMetaObject::invokeMethod(input, "insert", Q_ARG(int, at), Q_ARG(QString, text)));
        };
        insert(0, QStringLiteral("server"));
        insert(6, QStringLiteral("\n"));
        QCOMPARE(field->property("text").toString(), QStringLiteral("server"));
        QCOMPARE(accepted.count(), 1);
        insert(6, QStringLiteral(":8096\n"));
        QCOMPARE(field->property("text").toString(), QStringLiteral("server:8096"));
        QCOMPARE(accepted.count(), 1);

        field->setProperty("maximumLines", 4);
        insert(6, QStringLiteral("\n"));
        QCOMPARE(field->property("text").toString(), QStringLiteral("server\n:8096"));
    }

    void whatWasReadIsKept()
    {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("swift.conf"));
        {
            Settings settings(path);
            QVERIFY(settings.tipsEnabled());
            settings.setSeenTips({QStringLiteral("home")});
            settings.setTipsEnabled(false);
        }
        Settings again(path);
        // a list of one comes back from an ini file as plain text
        QCOMPARE(again.seenTips(), QStringList {QStringLiteral("home")});
        QVERIFY(!again.tipsEnabled());
    }
};

QTEST_MAIN(MobileTest)
#include "tst_mobile.moc"

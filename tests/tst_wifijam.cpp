#include "FakeCore.h"
#include "FakeJellyfin.h"

#include "app/ErrorCenter.h"
#include "app/Settings.h"
#include "jam/WifiJam.h"
#include "jellyfin/JellyfinClient.h"
#include "library/LibraryStore.h"
#include "playback/PlaybackController.h"
#include "spotify/CredentialStore.h"
#include "spotify/SpotifySession.h"

#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTcpServer>
#include <QWebSocket>
#include <QTemporaryDir>
#include <QTest>

using namespace swift;
using swift::testing::FakeCore;
using swift::testing::FakeJellyfin;

namespace {

Song song(const QString &name, const QString &artists, int durationMs = 0)
{
    Song song;
    song.name = name;
    song.artists = artists;
    song.uri = QStringLiteral("spotify:track:0123456789abcdefghijkl");
    song.durationMs = durationMs;
    return song;
}

/// one phone: swift on its own jellyfin server, with a core that plays nothing
struct Phone {
    QTemporaryDir directory;
    FakeJellyfin server;
    Settings settings {directory.filePath(QStringLiteral("swift.conf"))};
    ErrorCenter errors {nullptr};
    MemoryCredentialStore store;
    QNetworkAccessManager network;
    FakeCore core;
    SpotifySession session {&core, &store, &network, &errors};
    JellyfinClient jellyfin {&store, &network, &settings, &errors};
    PlaybackController player {&core, &session, &settings, &errors};
    WifiJam jam {&session, &player, nullptr};

    explicit Phone(const QStringList &songs)
    {
        session.attachJellyfin(&jellyfin);
        jellyfin.attachPlayer(&player);
        jellyfin.setCacheDirectory(directory.filePath(QStringLiteral("songs")));
        for (const QString &name : songs) {
            server.addTrack(name, QStringLiteral("Aurora Test"), QStringLiteral("Red Dawn"));
        }
        jellyfin.signIn(server.address(), server.userName, server.password);
    }
    ~Phone()
    {
        core.reset();
        QCoreApplication::processEvents();
    }
    Song track(const QString &name) const
    {
        for (const auto &track : server.tracks) {
            if (track.name == name) {
                Song song;
                song.name = track.name;
                song.artists = track.artist;
                song.uri = QStringLiteral("jellyfin:track:") + track.id;
                song.durationMs = 30'000;
                return song;
            }
        }
        return {};
    }
    QString playing() const { return player.currentSong().uri; }
};

} // namespace

class WifiJamTest : public QObject {
    Q_OBJECT

private slots:
    void songsAreMatchedAcrossSources()
    {
        const Song wanted = song(QStringLiteral("Blinding Lights"), QStringLiteral("The Weeknd"), 200'000);
        QVERIFY(WifiJam::matchScore(wanted, song(QStringLiteral("Blinding Lights"), QStringLiteral("The Weeknd"), 201'000)) > 100);
        // the same song with its decorations, as another source names it
        QVERIFY(WifiJam::matchScore(wanted, song(QStringLiteral("Blinding Lights - 2020 Remaster"), QStringLiteral("the weeknd"))) >= 100);
        QVERIFY(WifiJam::matchScore(song(QStringLiteral("Stay (with Justin Bieber)"), QStringLiteral("The Kid LAROI, Justin Bieber")),
                                    song(QStringLiteral("STAY"), QStringLiteral("Justin Bieber"))) >= 100);
        // another artist's song of that name is not it
        QVERIFY(WifiJam::matchScore(wanted, song(QStringLiteral("Blinding Lights"), QStringLiteral("Cover Band"))) < 0);
        QVERIFY(WifiJam::matchScore(wanted, song(QStringLiteral("Save Your Tears"), QStringLiteral("The Weeknd"))) < 0);
        // the closer length wins between two versions
        QVERIFY(WifiJam::matchScore(wanted, song(QStringLiteral("Blinding Lights"), QStringLiteral("The Weeknd"), 200'000))
                > WifiJam::matchScore(wanted, song(QStringLiteral("Blinding Lights"), QStringLiteral("The Weeknd"), 260'000)));
    }

    void twoPhonesWithTheirOwnServersJamTogether()
    {
        // the guest's server numbers its songs differently: it must look each one up
        Phone host({QStringLiteral("First Light"), QStringLiteral("Ember Road")});
        Phone guest({QStringLiteral("Something Else"), QStringLiteral("Ember Road"), QStringLiteral("First Light"),
                     QStringLiteral("Only Here")});
        QTRY_VERIFY(host.jellyfin.isConnected() && guest.jellyfin.isConnected());
        QVERIFY(host.session.usesJellyfin() && guest.session.usesJellyfin());

        host.player.playSong(host.track(QStringLiteral("First Light")));
        QTRY_COMPARE(host.playing(), host.track(QStringLiteral("First Light")).uri);
        host.jam.host(true);
        QCOMPARE(host.jam.state(), WifiJam::Hosting);
        QCOMPARE(host.jam.queue().size(), 1);

        // the guest finds it, as the search does on the wi-fi, and joins
        guest.jam.probe(QStringLiteral("127.0.0.1"), host.jam.port());
        QTRY_COMPARE(guest.jam.found().size(), 1);
        QCOMPARE(guest.jam.found().first().toMap().value(QStringLiteral("members")).toInt(), 1);
        guest.jam.joinAt(QStringLiteral("127.0.0.1"), host.jam.port());
        QTRY_COMPARE(guest.jam.state(), WifiJam::Joined);
        QTRY_COMPARE(host.jam.members().size(), 2);
        QTRY_COMPARE(guest.jam.members().size(), 2);
        QVERIFY(guest.jam.canAdd() && guest.jam.canControl());

        // everyone hears it: the guest plays the song from its own server
        QTRY_COMPARE(guest.playing(), guest.track(QStringLiteral("First Light")).uri);
        QVERIFY(guest.playing() != host.playing());

        // the guest adds one of its own; the host finds it on its server
        guest.jam.add(guest.track(QStringLiteral("Ember Road")));
        QTRY_COMPARE(host.jam.queue().size(), 2);
        QCOMPARE(host.jam.queue().at(1).toMap().value(QStringLiteral("by")).toString(), guest.jam.members().at(1).toMap().value(QStringLiteral("name")).toString());

        // the guest's own skip button moves the whole jam
        guest.player.skipForward();
        QTRY_COMPARE(host.playing(), host.track(QStringLiteral("Ember Road")).uri);
        QTRY_COMPARE(guest.playing(), guest.track(QStringLiteral("Ember Road")).uri);

        // a song the host does not have: the host is silent, the guest plays it
        guest.jam.add(guest.track(QStringLiteral("Only Here")));
        QTRY_COMPARE(host.jam.queue().size(), 2);
        guest.jam.next();
        QTRY_VERIFY(host.jam.isMissing());
        QTRY_COMPARE(guest.playing(), guest.track(QStringLiteral("Only Here")).uri);
        QVERIFY(!guest.jam.isMissing());

        // the host takes the guest's rights away: its songs no longer go in
        const QString guestId = host.jam.members().at(1).toMap().value(QStringLiteral("id")).toString();
        host.jam.setRights(guestId, false, false);
        QTRY_VERIFY(!guest.jam.canAdd() && !guest.jam.canControl());
        guest.jam.add(guest.track(QStringLiteral("First Light")));
        guest.player.skipForward();
        QTest::qWait(200);
        QCOMPARE(host.jam.queue().size(), 1);
        QTRY_COMPARE(guest.playing(), guest.track(QStringLiteral("Only Here")).uri);

        // the host ends it for everyone
        host.jam.leave();
        QTRY_COMPARE(guest.jam.state(), WifiJam::Off);
        QCOMPARE(guest.jam.problem(), WifiJam::Ended);
        // and the player is its own again
        guest.player.skipForward();
        QCOMPARE(host.jam.state(), WifiJam::Off);
    }

    void onlyTheHostPlaysWhenChosen()
    {
        Phone host({QStringLiteral("First Light")});
        Phone guest({QStringLiteral("First Light")});
        QTRY_VERIFY(host.jellyfin.isConnected() && guest.jellyfin.isConnected());
        host.player.playSong(host.track(QStringLiteral("First Light")));
        QTRY_VERIFY(host.player.hasSong());
        host.jam.host(false);
        guest.jam.joinAt(QStringLiteral("127.0.0.1"), host.jam.port());
        QTRY_COMPARE(guest.jam.state(), WifiJam::Joined);
        QVERIFY(!guest.jam.everyoneHears());
        QTest::qWait(300);
        QVERIFY(!guest.player.hasSong());
        // the guest's own player stays its own, the jam's buttons steer the host
        const bool before = host.jam.isPlaying();
        guest.jam.toggle();
        QTRY_COMPARE(host.jam.isPlaying(), !before);
    }

    /// SWIFT_JAM_LOOK=<seconds>: hosts a jam of jellyfin songs on the wi-fi
    /// for a phone or the emulator to find and join
    void hostsForALook()
    {
        const int seconds = qEnvironmentVariableIntValue("SWIFT_JAM_LOOK");
        if (seconds <= 0) {
            QSKIP("set SWIFT_JAM_LOOK to host a jam for a phone");
        }
        Phone host({});
        host.server.addTrack(QStringLiteral("needy"), QStringLiteral("thank u, next"), QStringLiteral("Ariana Grande"));
        host.server.addTrack(QStringLiteral("Blinding Lights"), QStringLiteral("After Hours"), QStringLiteral("The Weeknd"));
        QTRY_VERIFY(host.jellyfin.isConnected());
        host.player.playSong(host.track(QStringLiteral("needy")));
        QTRY_VERIFY(host.player.hasSong());
        host.jam.host(true);
        QCOMPARE(host.jam.port(), WifiJam::kPort);
        host.jam.add(host.track(QStringLiteral("Blinding Lights")));
        connect(&host.jam, &WifiJam::changed, this, [&] {
            qInfo() << "JAM members" << host.jam.members().size() << "queue" << host.jam.queue().size()
                    << "playing" << host.jam.isPlaying();
        });
        QTest::qWait(seconds * 1000);
    }

    void aWebPageCannotJoinAndSilentOnesAreDropped()
    {
        Phone host({});
        QTRY_VERIFY(host.jellyfin.isConnected());
        host.jam.host(true);
        const QUrl url(QStringLiteral("ws://127.0.0.1:%1/ws").arg(host.jam.port()));
        // as a browser does: with where the page comes from
        QWebSocket page(QStringLiteral("http://evil.example"));
        QSignalSpy pageGone(&page, &QWebSocket::disconnected);
        page.open(url);
        QTRY_VERIFY(pageGone.count() > 0 || page.state() == QAbstractSocket::UnconnectedState);
        QCOMPARE(host.jam.members().size(), 1);
        // one that never says hello is let go
        QWebSocket silent;
        QSignalSpy silentGone(&silent, &QWebSocket::disconnected);
        silent.open(url);
        QTRY_COMPARE(silent.state(), QAbstractSocket::ConnectedState);
        QTRY_VERIFY_WITH_TIMEOUT(silentGone.count() > 0, 8'000);
        QCOMPARE(host.jam.members().size(), 1);
    }

    void nothingThereIsUnreachable()
    {
        Phone guest({});
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const quint16 port = closed.serverPort();
        closed.close();
        guest.jam.joinAt(QStringLiteral("127.0.0.1"), port);
        QTRY_COMPARE(guest.jam.state(), WifiJam::Off);
        QCOMPARE(guest.jam.problem(), WifiJam::Unreachable);
    }
};

QTEST_GUILESS_MAIN(WifiJamTest)
#include "tst_wifijam.moc"

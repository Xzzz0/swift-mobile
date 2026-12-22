#include "FakeCore.h"
#include "app/ErrorCenter.h"
#include "app/Settings.h"
#include "core/SpotifyAppCore.h"
#include "playback/PlaybackController.h"
#include "spotify/CredentialStore.h"
#include "spotify/OAuthFlow.h"
#include "spotify/SpotifySession.h"

#include <QCoroTask>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace swift;
using namespace swift::testing;

namespace {

/// the spotify app, as far as the core steers it: it starts what it is asked
/// for at once, and the test says what else it does
class FakeApp final : public SpotifyAppRemote {
public:
    SpotifyAppCore *core = nullptr;
    QStringList said;
    bool answers = true;
    /// why it does not let swift in; empty while it does
    QString refusal;
    /// how many times the connection breaks before it holds
    int breaks = 0;

    void tell(const QString &uri, qint64 positionMs, bool paused, qint64 durationMs = 200'000)
    {
        SpotifyAppState state;
        state.uri = uri;
        state.name = uri.section(u':', 2);
        state.artists = {QStringLiteral("Someone")};
        state.artistUris = {QStringLiteral("spotify:artist:someone")};
        state.image = QStringLiteral("spotify:image:abc");
        state.durationMs = durationMs;
        state.positionMs = positionMs;
        state.paused = paused;
        core->stateChanged(state);
    }

    void connect(const QString &clientId, const QString &) override
    {
        said << QStringLiteral("connect ") + clientId;
        QTimer::singleShot(0, [this] {
            if (breaks > 0) {
                --breaks;
                core->connectionChanged(false, QStringLiteral("SpotifyConnectionTerminatedException"), false);
                return;
            }
            core->connectionChanged(refusal.isEmpty(), refusal, !refusal.isEmpty());
        });
    }
    void disconnect() override { said << QStringLiteral("disconnect"); }
    void play(const QString &uri) override
    {
        said << QStringLiteral("play ") + uri;
        if (answers) {
            QTimer::singleShot(0, [this, uri] { tell(uri, 0, false); });
        }
    }
    void pause() override { said << QStringLiteral("pause"); }
    void resume() override { said << QStringLiteral("resume"); }
    void seek(qint64 positionMs) override { said << QStringLiteral("seek %1").arg(positionMs); }
    void skip(bool forward) override { said << (forward ? QStringLiteral("next") : QStringLiteral("previous")); }
    bool installed() const override { return true; }
    QString packageName() const override { return QStringLiteral("dev.quentino.swift"); }
    QString fingerprint() const override { return QStringLiteral("AB:CD"); }
};

/// the player on top of the core, signed in
struct Player {
    QTemporaryDir directory;
    Settings settings {directory.filePath(QStringLiteral("swift.conf"))};
    ErrorCenter errors {nullptr};
    MemoryCredentialStore credentials;
    QNetworkAccessManager network;
    SpotifySession session;
    PlaybackController controller;

    Player(SpotifyAppCore *core, FakeCore *fallback)
        : session(core, &credentials, &network, &errors)
        , controller(core, &session, &settings, &errors)
    {
        credentials.items.insert(CredentialStore::Account::Playback,
                                 {QString::fromLatin1(OAuthFlow::kPlaybackClientId), QStringLiteral("refresh"),
                                  OAuthFlow::kPlaybackAuthorizationVersion, QStringLiteral("login"), {}, {}});
        session.restoreSavedSessions();
        signIn(fallback);
        QTRY_VERIFY(session.isConnected());
    }
    void signIn(FakeCore *fallback)
    {
        std::shared_ptr<PendingCall> call;
        // taken once: qtry asks again after it holds
        QTRY_VERIFY((call = call ? call : fallback->take(QStringLiteral("connectStored"))));
        call->succeed(QStringLiteral("login"));
    }
    void tap(const QStringList &uris)
    {
        QList<Song> queue;
        for (const QString &uri : uris) {
            queue.emplaceBack().uri = uri;
        }
        controller.play(queue.first(), queue);
    }
};

} // namespace

class SpotifyAppTest : public QObject {
    Q_OBJECT

private:
    FakeCore *m_fallback = nullptr;
    FakeApp *m_app = nullptr;
    std::unique_ptr<SpotifyAppCore> m_core;

private slots:
    void init()
    {
        m_fallback = new FakeCore(this);
        auto app = std::make_unique<FakeApp>();
        m_app = app.get();
        m_core = std::make_unique<SpotifyAppCore>(m_fallback, std::move(app), [] { return QStringLiteral("client"); });
        m_app->core = m_core.get();
    }
    void cleanup()
    {
        m_core.reset();
        delete m_fallback;
    }

    void switchedOffEverythingGoesOn()
    {
        QVERIFY(!m_core->isEnabled());
        auto task = m_core->playTrack(QStringLiteral("spotify:track:a"));
        QTRY_VERIFY(!m_fallback->pending.isEmpty());
        QCOMPARE(m_fallback->pending.first()->name, QStringLiteral("playTrack"));
        m_fallback->pending.takeFirst()->succeed();
        QCoro::waitFor(std::move(task));
        QVERIFY(m_app->said.isEmpty());
    }

    void theAppPlaysSpotifysSongsOnly()
    {
        const QString song = QStringLiteral("spotify:track:a");
        QVERIFY(!m_core->playsInApp(song));
        m_core->setEnabled(true);
        QVERIFY(m_core->playsInApp(song));
        QVERIFY(!m_core->playsInApp(QStringLiteral("file:///music/song.flac")));
    }

    void aSongPlaysThroughTheApp()
    {
        m_core->setEnabled(true);
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QCOMPARE(m_app->said, (QStringList {"connect client", "play spotify:track:a"}));
        QVERIFY(m_core->isConnected());
        QCOMPARE(m_core->playbackDurationMs(), 200'000u);
        QVERIFY(m_core->playbackPositionMs() < 1'000);
        // the fallback plays nothing meanwhile
        QVERIFY(m_fallback->pending.isEmpty());

        m_core->pause();
        m_core->seek(30'000);
        m_core->play();
        QCOMPARE(m_app->said.mid(2), (QStringList {"pause", "seek 30000", "resume"}));
        QVERIFY(m_core->playbackPositionMs() >= 30'000);
    }

    void atItsEndTheAppsAutoplayIsPaused()
    {
        m_core->setEnabled(true);
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_app->tell(QStringLiteral("spotify:track:a"), 198'500, false);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 198'000);
        QVERIFY(!m_core->takeEndOfTrack());
        // the app moves on to a song of its own choosing
        m_app->tell(QStringLiteral("spotify:track:autoplay"), 0, false);
        // taken once: qtry asks again after it holds
        bool ended = false;
        QTRY_VERIFY((ended = ended || m_core->takeEndOfTrack()));
        QCOMPARE(m_app->said.last(), QStringLiteral("pause"));
        QVERIFY(!m_core->takeEndOfTrack());

        // swift's next song
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:b")));
        QCOMPARE(m_app->said.last(), QStringLiteral("play spotify:track:b"));
    }

    void aSongTheAppRewindsAtItsEndIsOver()
    {
        // where nothing follows, the app goes back to the song's start and
        // pauses. its autoplay, if switched on, comes a moment later
        const QString first = QStringLiteral("spotify:track:a");
        const QString second = QStringLiteral("spotify:track:b");
        m_core->setEnabled(true);
        Player player(m_core.get(), m_fallback);
        player.tap({first, second});
        QTRY_VERIFY(player.controller.isPlaying());
        QSignalSpy picked(m_core.get(), &PlaybackCore::remoteTrackStarted);
        m_app->answers = false;
        m_app->tell(first, 199'000, false);
        m_app->tell(first, 0, true);
        QTRY_COMPARE(m_app->said.last(), QStringLiteral("play ") + second);
        // the autoplay gets in just before the song asked for
        m_app->tell(QStringLiteral("spotify:track:autoplay"), 0, false);
        QTRY_VERIFY(player.controller.isPlaying());
        m_app->tell(second, 1'000, false);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 1'000);
        QCOMPARE(player.controller.currentSong().uri, second);
        QVERIFY(player.controller.canSkipBackward());
        QVERIFY(picked.isEmpty());
    }

    void afterTheLastSongTheAutoplayIsPausedAndAPickIsNot()
    {
        m_core->setEnabled(true);
        Player player(m_core.get(), m_fallback);
        player.tap({QStringLiteral("spotify:track:a")});
        QTRY_VERIFY(player.controller.isPlaying());
        QSignalSpy picked(m_core.get(), &PlaybackCore::remoteTrackStarted);
        m_app->tell(QStringLiteral("spotify:track:a"), 199'000, false);
        m_app->tell(QStringLiteral("spotify:track:a"), 0, true);
        QTRY_VERIFY(!player.controller.isPlaying());
        m_app->said.clear();
        m_app->tell(QStringLiteral("spotify:track:autoplay"), 0, false);
        QTRY_COMPARE(m_app->said, QStringList {"pause"});
        m_app->tell(QStringLiteral("spotify:track:autoplay"), 0, true);
        QTest::qWait(5'100);
        QVERIFY(picked.isEmpty());
        QVERIFY(!player.controller.isPlaying());

        m_app->tell(QStringLiteral("spotify:track:picked"), 0, false);
        QTRY_COMPARE(picked.size(), 1);
        QCOMPARE(m_app->said, QStringList {"pause"});
        QVERIFY(player.controller.isPlaying());
    }

    void anAppThatHungUpIsAskedAgainAndGoesOnFromThere_data()
    {
        QTest::addColumn<bool>("paused");
        // half a minute without music, and the app lets go of swift
        QTest::newRow("while paused") << true;
        QTest::newRow("closed in the middle of a song") << false;
    }
    void anAppThatHungUpIsAskedAgainAndGoesOnFromThere()
    {
        QFETCH(bool, paused);
        const QString song = QStringLiteral("spotify:track:a");
        m_core->setEnabled(true);
        Player player(m_core.get(), m_fallback);
        player.tap({song});
        QTRY_VERIFY(player.controller.isPlaying());
        m_app->tell(song, 60'000, false);
        QTRY_VERIFY(player.controller.positionMs() >= 60'000);
        if (paused) {
            player.controller.pause();
            m_app->tell(song, 60'500, true);
        }
        m_core->connectionChanged(false, QStringLiteral("SpotifyConnectionTerminatedException"), false);
        QTRY_VERIFY(!m_core->isConnected());
        QTRY_VERIFY(!player.controller.isPlaying());
        QVERIFY(player.controller.positionMs() >= 60'000);

        m_app->said.clear();
        player.controller.resume();
        QTRY_VERIFY(player.controller.isPlaying());
        QCOMPARE(m_app->said.first(2), (QStringList {"connect client", "play " + song}));
        QVERIFY2(m_app->said.last().startsWith(QLatin1StringView("seek 60")), qPrintable(m_app->said.last()));
        QVERIFY2(player.errors.message().isEmpty(), qPrintable(player.errors.message()));
    }

    void aSongPickedInTheAppIsFollowed()
    {
        m_core->setEnabled(true);
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QSignalSpy started(m_core.get(), &PlaybackCore::remoteTrackStarted);
        QSignalSpy playing(m_core.get(), &PlaybackCore::remotePlayingChanged);
        m_app->tell(QStringLiteral("spotify:track:a"), 20'000, true);
        QTRY_COMPARE(playing.size(), 1);
        QCOMPARE(playing.first().first().toBool(), false);

        m_app->tell(QStringLiteral("spotify:track:other"), 0, false);
        QTRY_COMPARE(started.size(), 1);
        const auto song = started.first().first().value<Song>();
        QCOMPARE(song.uri, QStringLiteral("spotify:track:other"));
        QCOMPARE(song.artworkUrl, QUrl(QStringLiteral("https://i.scdn.co/image/abc")));
        QVERIFY(!m_core->takeEndOfTrack());
        QVERIFY(m_core->skipRemote(true));
        QCOMPARE(m_app->said.last(), QStringLiteral("next"));
    }

    void aFileOfOnesOwnPausesTheApp()
    {
        m_core->setEnabled(true);
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        auto task = m_core->playFile(QStringLiteral("/music/song.flac"));
        QCOMPARE(m_app->said.last(), QStringLiteral("pause"));
        QTRY_VERIFY(!m_fallback->pending.isEmpty());
        m_fallback->pending.takeFirst()->succeed();
        QCoro::waitFor(std::move(task));
    }

    void anAppThatNeverStartsTheSongSaysSo()
    {
        m_core->setEnabled(true);
        m_app->answers = false;
        bool failed = false;
        try {
            QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        } catch (const SpotifyError &) {
            failed = true;
        }
        QVERIFY(failed);
        // asked once more on the way
        QCOMPARE(m_app->said.count(QStringLiteral("play spotify:track:a")), 2);
    }

    void aNoIsNotAskedAboutAgain()
    {
        // the player tries a failed song a second time by itself, which would
        // put spotify's question on the screen again right after the answer
        m_core->setEnabled(true);
        m_app->refusal = QStringLiteral("INVALID_APP_ID");
        Player player(m_core.get(), m_fallback);
        player.tap({QStringLiteral("spotify:track:a")});
        QTRY_VERIFY(player.errors.message().contains(QStringLiteral("INVALID_APP_ID")));
        QCOMPARE(m_app->said, QStringList {"connect client"});
        QVERIFY(!player.controller.isLoading());
    }

    void aBrokenConnectionIsTriedAgain()
    {
        m_core->setEnabled(true);
        m_app->breaks = 1;
        Player player(m_core.get(), m_fallback);
        player.tap({QStringLiteral("spotify:track:a")});
        // the player reconnects librespot too before it tries again
        player.signIn(m_fallback);
        QTRY_VERIFY(player.controller.isPlaying());
        QCOMPARE(m_app->said, (QStringList {"connect client", "connect client", "play spotify:track:a"}));
    }
};

QTEST_GUILESS_MAIN(SpotifyAppTest)
#include "tst_spotifyapp.moc"

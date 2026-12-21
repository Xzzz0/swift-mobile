#include "FakeCore.h"
#include "core/SpotifyAppCore.h"

#include <QCoroTask>
#include <QSignalSpy>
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
        QTimer::singleShot(0, [this] { core->connectionChanged(true, {}); });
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
};

QTEST_GUILESS_MAIN(SpotifyAppTest)
#include "tst_spotifyapp.moc"

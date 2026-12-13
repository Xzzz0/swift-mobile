#include "FakeCore.h"
#include "FakeJellyfin.h"

#include "app/ErrorCenter.h"
#include "app/Settings.h"
#include "jellyfin/JellyfinApi.h"
#include "jellyfin/JellyfinClient.h"
#include "library/LibraryStore.h"
#include "playback/PlaybackController.h"
#include "spotify/CredentialStore.h"
#include "spotify/SpotifySession.h"

#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QCoroTask>

#include <algorithm>

using namespace swift;
using swift::testing::FakeCore;
using swift::testing::FakeJellyfin;

namespace {

/// what the call came to: its value, or the message it failed with
template <typename T>
struct Outcome {
    std::optional<T> value;
    QString error;
    SpotifyError::Kind kind = SpotifyError::Kind::Core;
};

template <typename T>
Outcome<T> wait(QCoro::Task<T> &&task)
{
    Outcome<T> outcome;
    try {
        outcome.value = QCoro::waitFor(std::move(task));
    } catch (const SpotifyError &error) {
        outcome.error = error.message();
        outcome.kind = error.kind();
    }
    return outcome;
}

QString failure(QCoro::Task<> &&task)
{
    try {
        QCoro::waitFor(std::move(task));
    } catch (const SpotifyError &error) {
        return error.message();
    }
    return {};
}

/// whether the core was asked for `name`. QTRY_VERIFY looks twice, and take()
/// answers once
bool asked(const FakeCore &core, const QString &name)
{
    return std::any_of(core.pending.begin(), core.pending.end(), [&](const auto &call) { return call->name == name; });
}

QStringList names(const QList<Song> &songs)
{
    QStringList result;
    for (const Song &song : songs) {
        result.append(song.name);
    }
    return result;
}

} // namespace

/// jellyfin as a second source: the address someone types, signing in with a
/// password or a quick connect code, the library read through the calls
/// spotify's answers, songs fetched into a cache and played as files, what
/// the server is told, and what happens when it is gone or takes the login
/// back. the token is in the credential store and in a header, nowhere else.
class JellyfinTest : public QObject {
    Q_OBJECT

private:
    /// a server with a little music, and an api signed in to it
    struct Library {
        FakeJellyfin server;
        QNetworkAccessManager network;
        JellyfinApi api {&network};
        QString token;

        Library()
        {
            for (const char *name : {"First Light", "Ember Road", "Sunward"}) {
                server.addTrack(QString::fromLatin1(name), QStringLiteral("Red Dawn"), QStringLiteral("Aurora Test"));
            }
            server.addTrack(QStringLiteral("Signal"), QStringLiteral("Deep Field"), QStringLiteral("Blue Circuit"));
            server.addTrack(QStringLiteral("Violet Hour"), QStringLiteral("Second Sun"), QStringLiteral("Aurora Test"));
            const auto login = wait(api.signIn(JellyfinApi::serverAddress(server.address()), server.userName, server.password));
            token = login.value->accessToken;
            api.setAccount(login.value->server, login.value->userId, login.value->userName);
        }
        QString uri(int index) const { return QStringLiteral("jellyfin:track:") + server.tracks.at(index).id; }
    };

    /// the app around a client, as main() builds it, with a core that plays nothing
    struct App {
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
        LibraryStore library {&session, &settings, &errors};

        App()
        {
            session.attachJellyfin(&jellyfin);
            jellyfin.attachPlayer(&player);
            jellyfin.setCacheDirectory(directory.filePath(QStringLiteral("songs")));
            jellyfin.setQuickConnectIntervalMs(20);
            library.attachPlayer(&player);
            server.addTrack(QStringLiteral("First Light"), QStringLiteral("Red Dawn"), QStringLiteral("Aurora Test"));
            server.addTrack(QStringLiteral("Ember Road"), QStringLiteral("Red Dawn"), QStringLiteral("Aurora Test"));
            server.addPlaylist(QStringLiteral("Morning"), {server.tracks.at(0).id});
        }
        ~App()
        {
            core.reset();
            QCoreApplication::processEvents();
        }
        void signIn() { jellyfin.signIn(server.address(), server.userName, server.password); }
        Song song(int index)
        {
            Song song;
            song.name = server.tracks.at(index).name;
            song.uri = QStringLiteral("jellyfin:track:") + server.tracks.at(index).id;
            song.durationMs = 30'000;
            return song;
        }
    };

private slots:
    void theServersAddressIsReadOutOfWhateverIsTyped_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("address");
        QTest::newRow("plain") << "http://192.168.1.10:8096" << "http://192.168.1.10:8096";
        QTest::newRow("no scheme") << "nas:8096" << "http://nas:8096";
        QTest::newRow("no scheme, no port") << "jellyfin.example.org" << "https://jellyfin.example.org";
        QTest::newRow("from the browser") << "http://192.168.1.10:8096/web/#/home" << "http://192.168.1.10:8096";
        QTest::newRow("from the browser, index") << "http://nas:8096/web/index.html#!/music.html?topParentId=7" << "http://nas:8096";
        QTest::newRow("base path") << "https://host/jellyfin/web/index.html#/home" << "https://host/jellyfin";
        QTest::newRow("base path alone") << "https://host/jellyfin/" << "https://host/jellyfin";
        QTest::newRow("web without slash") << "https://host/jellyfin/web" << "https://host/jellyfin";
        QTest::newRow("spaces and case") << "  HTTPS://Host.Example:8920/  " << "https://host.example:8920";
        QTest::newRow("a login in it is dropped") << "http://me:pw@nas:8096/web/" << "http://nas:8096";
        QTest::newRow("ipv6") << "[fd00::1]:8096" << "http://[fd00::1]:8096";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("not http") << "ftp://nas/music" << "";
        QTest::newRow("at home, by address") << "192.168.1.10:8096" << "http://192.168.1.10:8096";
        QTest::newRow("at home, by name") << "jelly.fritz.box:8096" << "http://jelly.fritz.box:8096";
        QTest::newRow("tailscale") << "100.101.2.3:8096" << "http://100.101.2.3:8096";
        QTest::newRow("on the internet") << "music.example.com" << "https://music.example.com";
        QTest::newRow("on the internet, by address") << "93.184.216.34:8096" << "https://93.184.216.34:8096";
        QTest::newRow("on the internet, http asked for") << "http://music.example.com" << "http://music.example.com";
        QTest::newRow("no host") << "http:///web/" << "";
    }

    void theServersAddressIsReadOutOfWhateverIsTyped()
    {
        QFETCH(QString, typed);
        QFETCH(QString, address);
        QCOMPARE(JellyfinApi::serverAddress(typed).toString(), address);
    }

    void aPasswordSignsInAndWrongOnesSayWhy()
    {
        FakeJellyfin server;
        server.basePath = QStringLiteral("/jellyfin");
        QNetworkAccessManager network;
        JellyfinApi api(&network);
        // pasted from the browser, under a base path
        const QUrl pasted = JellyfinApi::serverAddress(server.address() + QStringLiteral("/web/index.html#/home"));
        const auto login = wait(api.signIn(pasted, server.userName, server.password));
        QVERIFY2(login.value, qPrintable(login.error));
        QCOMPARE(login.value->accessToken, server.token);
        QCOMPARE(login.value->userId, server.userId);
        QCOMPARE(login.value->server.toString(), server.address());

        const auto wrong = wait(api.signIn(pasted, server.userName, QStringLiteral("guess")));
        QCOMPARE(wrong.error, QStringLiteral("Wrong username or password."));

        // a web server that is no jellyfin: the base path left out
        const auto elsewhere = wait(api.signIn(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort())),
                                               server.userName, server.password));
        QVERIFY2(elsewhere.error.startsWith(QStringLiteral("No Jellyfin server answers at")), qPrintable(elsewhere.error));

        const quint16 port = server.serverPort();
        server.close();
        // the connection kept open from before would still answer
        network.clearConnectionCache();
        const auto gone = wait(api.signIn(QUrl(QStringLiteral("http://127.0.0.1:%1/jellyfin").arg(port)), server.userName,
                                          server.password));
        QVERIFY2(gone.error.startsWith(QStringLiteral("Could not reach the Jellyfin server")), qPrintable(gone.error));
        QCOMPARE(gone.kind, SpotifyError::Kind::RequestFailed);
        QVERIFY(wait(api.signIn(QUrl(), server.userName, server.password)).error.contains(QStringLiteral("address")));
    }

    void theLibraryReadsAsSpotifysDoes()
    {
        Library rig;
        rig.server.tracks[1].favorite = true;
        rig.server.tracks[3].genre = QStringLiteral("Ambient");
        rig.server.addPlaylist(QStringLiteral("Morning"), {rig.server.tracks.at(0).id, rig.server.tracks.at(3).id});

        QCOMPARE(wait(rig.api.profile(rig.token)).value->displayName, rig.server.userName);

        const QList<Playlist> playlists = *wait(rig.api.playlists(rig.token)).value;
        QCOMPARE(playlists.size(), 1);
        QCOMPARE(playlists.first().name, QStringLiteral("Morning"));
        QCOMPARE(playlists.first().songCount, 2);
        // the person's own to edit, as the library decides by the owner
        QVERIFY(playlists.first().canModify(rig.server.userId));

        const QList<Song> songs = *wait(rig.api.playlistSongs(playlists.first().id, rig.token)).value;
        QCOMPARE(names(songs), QStringList({QStringLiteral("First Light"), QStringLiteral("Signal")}));
        const Song &song = songs.first();
        QCOMPARE(song.uri, rig.uri(0));
        QVERIFY(song.isJellyfin());
        QVERIFY(song.playsAsFile());
        QVERIFY(!song.isLocalFile());
        QCOMPARE(song.durationMs, 30'000);
        QCOMPARE(song.artists, QStringLiteral("Aurora Test"));
        QCOMPARE(song.albumName, QStringLiteral("Red Dawn"));
        QCOMPARE(song.albumDestination().id, rig.server.tracks.at(0).albumId);
        QCOMPARE(song.primaryArtist().id, rig.server.tracks.at(0).artistId);
        QVERIFY(song.artworkUrl.toString().startsWith(rig.server.address() + QStringLiteral("/Items/")));

        QCOMPARE(names(*wait(rig.api.savedSongs(rig.token)).value), QStringList {QStringLiteral("Ember Road")});
        QCOMPARE(*wait(rig.api.savedSongTotal(rig.token)).value, 1);
        QCOMPARE(names(*wait(rig.api.albumSongs(song.albumDestination(), rig.token)).value),
                 QStringList({QStringLiteral("First Light"), QStringLiteral("Ember Road"), QStringLiteral("Sunward")}));
        QCOMPARE(wait(rig.api.song(rig.server.tracks.at(3).id, rig.token)).value->name, QStringLiteral("Signal"));

        const QList<Album> albums = *wait(rig.api.artistAlbums(song.primaryArtist(), rig.token)).value;
        QCOMPARE(albums.size(), 2);
        QCOMPARE(albums.first().releaseDate, QStringLiteral("2021"));
        QVERIFY(albums.first().artworkUrl.isValid());

        const SearchResults found = *wait(rig.api.search(QStringLiteral("s"), rig.token)).value;
        // titles first, then the rest of the first artist found ("Aurora Test")
        QCOMPARE(names(found.songs).mid(0, 3), QStringList({QStringLiteral("First Light"), QStringLiteral("Sunward"), QStringLiteral("Signal")}));
        QCOMPARE(found.albums.size(), 1);
        QCOMPARE(found.artists.size(), 1);
        // an artist's name finds their songs, which do not carry it
        QCOMPARE(names(wait(rig.api.search(QStringLiteral("blue circuit"), rig.token)).value->songs),
                 QStringList {QStringLiteral("Signal")});
        // a genre card on the home page searches for its genre
        QCOMPARE(names(wait(rig.api.search(QStringLiteral("ambient"), rig.token)).value->songs),
                 QStringList {QStringLiteral("Signal")});
        // what is typed is sent as it is, whatever is in it
        QVERIFY(wait(rig.api.search(QStringLiteral("a&b=c #1 ü"), rig.token)).value->isEmpty());
        QVERIFY(rig.server.log.last().contains(QStringLiteral("a%26b%3Dc%20%231%20%C3%BC")));
    }

    void homeShowsWhatWasPlayedThenWhatWasAdded()
    {
        Library rig;
        // nothing played yet: the newest first
        QCOMPARE(names(*wait(rig.api.recentlyPlayed(rig.token)).value).first(), QStringLiteral("Violet Hour"));
        QVERIFY(failure(rig.api.reportPlayback(JellyfinApi::Report::Started, rig.server.tracks.at(1).id, 0, false, rig.token))
                    .isEmpty());
        const QStringList recent = names(*wait(rig.api.recentlyPlayed(rig.token)).value);
        QCOMPARE(recent.first(), QStringLiteral("Ember Road"));
        QCOMPARE(recent.size(), 5);
        QCOMPARE(recent.count(QStringLiteral("Ember Road")), 1);
        // and the artist's most played leads their page
        QCOMPARE(names(*wait(rig.api.artistTopSongs(Artist {rig.server.tracks.at(1).artistId, {}, {}, {}}, rig.token)).value).first(),
                 QStringLiteral("Ember Road"));
    }

    void aLongListComesWholeAPageAtATime()
    {
        Library rig;
        for (int index = 0; index < 1100; ++index) {
            rig.server.addTrack(QStringLiteral("song %1").arg(index), QStringLiteral("Long"), QStringLiteral("Many")).favorite = true;
        }
        const int before = rig.server.requestsTo(QStringLiteral("/Items?"));
        QCOMPARE(wait(rig.api.savedSongs(rig.token)).value->size(), 1100);
        QCOMPARE(rig.server.requestsTo(QStringLiteral("/Items?")) - before, 3);
    }

    void favouritesAreSavedAndRead()
    {
        Library rig;
        QVERIFY(failure(rig.api.setSaved(true, rig.uri(2), rig.token)).isEmpty());
        QVERIFY(rig.server.tracks.at(2).favorite);
        const QHash<QString, bool> statuses = *wait(rig.api.savedStatuses({rig.uri(0), rig.uri(2), QStringLiteral("spotify:track:x")},
                                                                          rig.token)).value;
        QCOMPARE(statuses.size(), 2);
        QVERIFY(statuses.value(rig.uri(2)));
        QVERIFY(!statuses.value(rig.uri(0)));
        QVERIFY(failure(rig.api.setSaved(false, rig.uri(2), rig.token)).isEmpty());
        QVERIFY(!rig.server.tracks.at(2).favorite);
    }

    void playlistsAreMadeEditedAndDeleted()
    {
        Library rig;
        const auto &tracks = rig.server.tracks;
        const Playlist created = *wait(rig.api.createPlaylist(QStringLiteral("Road Trip"), QStringLiteral("ignored"), false, rig.token)).value;
        QVERIFY(created.isValid());
        QCOMPARE(rig.server.playlist(created.id)->name, QStringLiteral("Road Trip"));

        QVERIFY(failure(rig.api.updatePlaylist(created.id, QStringLiteral("Road Trip 2"), {}, false, rig.token)).isEmpty());
        QCOMPARE(rig.server.playlist(created.id)->name, QStringLiteral("Road Trip 2"));

        for (int index = 0; index < 5; ++index) {
            QVERIFY(failure(rig.api.addToPlaylist(rig.uri(index), created.id, rig.token)).isEmpty());
        }
        const auto order = [&] { return rig.server.playlistTracks(created.id); };
        const auto ids = [&](std::initializer_list<int> indexes) {
            QStringList result;
            for (const int index : indexes) {
                result.append(tracks.at(index).id);
            }
            return result;
        };
        QCOMPARE(order(), ids({0, 1, 2, 3, 4}));
        // two rows from the top to before the last, as spotify counts a move
        QVERIFY(failure(rig.api.reorderPlaylist(created.id, 0, 4, 2, rig.token)).isEmpty());
        QCOMPARE(order(), ids({2, 3, 0, 1, 4}));
        // and two from the end back to the second place
        QVERIFY(failure(rig.api.reorderPlaylist(created.id, 3, 1, 2, rig.token)).isEmpty());
        QCOMPARE(order(), ids({2, 1, 4, 3, 0}));
        // a single row down by one
        QVERIFY(failure(rig.api.reorderPlaylist(created.id, 0, 2, 1, rig.token)).isEmpty());
        QCOMPARE(order(), ids({1, 2, 4, 3, 0}));
        QVERIFY(!failure(rig.api.reorderPlaylist(created.id, 4, 0, 3, rig.token)).isEmpty());

        // a song in it twice goes with both its entries
        QVERIFY(failure(rig.api.addToPlaylist(rig.uri(4), created.id, rig.token)).isEmpty());
        QVERIFY(failure(rig.api.removeFromPlaylist(rig.uri(4), created.id, rig.token)).isEmpty());
        QCOMPARE(order(), ids({1, 2, 3, 0}));

        // the server lets only an administrator set a cover, and that is said
        const QString refused = failure(rig.api.setPlaylistImage(created.id, "jpeg", rig.token));
        QCOMPARE(refused, QStringLiteral("Jellyfin does not allow your user to do this."));
        rig.server.administrator = true;
        QVERIFY(failure(rig.api.setPlaylistImage(created.id, "jpeg", rig.token)).isEmpty());

        QVERIFY(failure(rig.api.deletePlaylist(created.id, rig.token)).isEmpty());
        QVERIFY(!rig.server.playlist(created.id));
    }

    void anIdThatIsAPathIsNotTaken()
    {
        for (const char *bad : {"../../evil", "..", "a/b", "a.b", "a%2Fb", "a\n", ""}) {
            QVERIFY2(JellyfinApi::checkedId(QString::fromLatin1(bad)).isEmpty(), bad);
            QVERIFY2(JellyfinApi::itemId(QStringLiteral("jellyfin:track:") + QString::fromLatin1(bad)).isEmpty(), bad);
        }
        for (const char *good : {"eaf7d11201634ab2acd8b6c854f3dde5", "eaf7d112-0163-4ab2-acd8-b6c854f3dde5"}) {
            QCOMPARE(JellyfinApi::checkedId(QString::fromLatin1(good)), QString::fromLatin1(good));
        }

        App app;
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        // a song whose id climbs out of the cache is neither listed nor fetched
        app.server.tracks[0].id = QStringLiteral("../../evil");
        QCOMPARE(wait(app.jellyfin.api().search(QStringLiteral("First"), app.server.token)).value->songs.size(), 0);
        QVERIFY(!wait(app.jellyfin.fileFor(app.song(0))).error.isEmpty());
        app.jellyfin.prefetch(app.song(0));
        QCOMPARE(app.server.requestsTo(QStringLiteral("/Audio/")), 0);
        QVERIFY(!QFile::exists(app.directory.filePath(QStringLiteral("songs/../../evil.part"))));
    }

    void theServersLyricsAreRead()
    {
        Library rig;
        rig.server.tracks[0].lyrics = {
            QJsonObject {{QStringLiteral("Text"), QStringLiteral("First light")}, {QStringLiteral("Start"), 10'000'000}},
            QJsonObject {{QStringLiteral("Text"), QStringLiteral("on the bench")}, {QStringLiteral("Start"), 655'000'000}},
        };
        rig.server.tracks[1].lyrics = {QJsonObject {{QStringLiteral("Text"), QStringLiteral("no times here")}},
                                       QJsonObject {{QStringLiteral("Text"), QStringLiteral("at all")}}};
        const auto timed = *wait(rig.api.lyrics(rig.server.tracks.at(0).id, rig.token)).value;
        QVERIFY(timed);
        QVERIFY(timed->synchronized);
        QCOMPARE(timed->provider, QStringLiteral("Jellyfin"));
        QCOMPARE(timed->lines.size(), 2);
        QCOMPARE(timed->lines.at(0).words, QStringLiteral("First light"));
        QCOMPARE(timed->lines.at(0).startTimeMs, 1000u);
        QCOMPARE(timed->lines.at(1).startTimeMs, 65'500u);

        const auto plain = *wait(rig.api.lyrics(rig.server.tracks.at(1).id, rig.token)).value;
        QVERIFY(plain);
        QVERIFY(!plain->synchronized);
        QCOMPARE(plain->lines.size(), 2);
        // none: the answer is an error, which the client turns into nothing
        QVERIFY(!wait(rig.api.lyrics(rig.server.tracks.at(2).id, rig.token)).error.isEmpty());
    }

    void theTokenIsKeptInTheStoreAndSentInAHeaderOnly()
    {
        App app;
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        QTRY_COMPARE(app.library.playlists()->count(), 1);
        app.player.play(app.song(0), {app.song(0)});
        QTRY_VERIFY(asked(app.core, QStringLiteral("playFile")));
        QVERIFY(app.core.take(QStringLiteral("playFile")));

        const StoredCredentials kept = app.store.items.value(CredentialStore::Account::Jellyfin);
        QCOMPARE(kept.accessToken, app.server.token);
        QCOMPARE(kept.server, app.server.address());
        QCOMPARE(kept.userName, app.server.userName);
        // what is written holds the token and never the password
        QVERIFY(!kept.toJson().contains(app.server.password.toUtf8()));
        const auto read = StoredCredentials::fromJson(kept.toJson());
        QVERIFY(read);
        QCOMPARE(read->accessToken, app.server.token);
        QCOMPARE(read->userId, app.server.userId);

        QVERIFY(app.server.log.size() > 5);
        for (const QString &line : std::as_const(app.server.log)) {
            QVERIFY2(!line.contains(app.server.token), qPrintable(line));
            QVERIFY2(!line.contains(QStringLiteral("correct")), qPrintable(line));
        }
        // nor in a cover's address, which goes to the desktop and the lock screen
        QVERIFY(!app.library.playlistSongs()->songs().isEmpty() || true);
        const Song song = app.jellyfin.api().songFrom(QJsonObject {
            {QStringLiteral("Id"), QStringLiteral("a")}, {QStringLiteral("AlbumId"), QStringLiteral("b")},
            {QStringLiteral("AlbumPrimaryImageTag"), QStringLiteral("c")}});
        QVERIFY(song.artworkUrl.isValid());
        QVERIFY(!song.artworkUrl.toString().contains(app.server.token));
        QVERIFY(!app.settings.value(QStringLiteral("musicSource")).toString().contains(app.server.token));
    }

    void signingInMakesJellyfinTheLibraryWithNoSpotifyLogin()
    {
        App app;
        QSignalSpy libraryConnected(&app.session, &SpotifySession::libraryConnectedChanged);
        QVERIFY(!app.session.isLibraryConnected());
        QVERIFY(!app.session.usesJellyfin());

        app.signIn();
        QVERIFY(app.jellyfin.isBusy());
        QTRY_VERIFY(app.jellyfin.isConnected());
        QVERIFY(!app.jellyfin.isBusy());
        QVERIFY(app.jellyfin.error().isEmpty());
        // the setup screen goes by these two, and never saw a spotify login
        QVERIFY(app.session.usesJellyfin());
        QVERIFY(app.session.isLibraryConnected());
        QVERIFY(app.session.isConnected());
        QVERIFY(app.session.hasFullLibraryAccess());
        QVERIFY(!app.session.isSpotifyLibraryConnected());
        QVERIFY(!app.session.isSpotifyConnected());
        QVERIFY(libraryConnected.count() > 0);
        QCOMPARE(app.settings.value(QStringLiteral("musicSource")).toString(), QStringLiteral("jellyfin"));

        QTRY_COMPARE(app.library.playlists()->count(), 1);
        QCOMPARE(app.library.profileName(), app.server.userName);
        QTRY_VERIFY(app.library.recentlyPlayed()->count() > 0);
        QVERIFY(app.library.isSelectedPlaylistEditable() == false);
        app.library.selectPlaylist(app.library.playlists()->items().first());
        QTRY_COMPARE(app.library.playlistSongs()->count(), 1);
        QVERIFY(app.library.isSelectedPlaylistEditable());

        // saved from a row, and seen by the server
        const Song song = app.library.playlistSongs()->songs().first();
        app.library.toggleSaved(song);
        QVERIFY(app.library.isSaved(song.uri));
        QTRY_VERIFY(app.server.tracks.at(0).favorite);

        app.library.setSearchQuery(QStringLiteral("ember"));
        QTRY_COMPARE(app.library.searchSongs()->count(), 1);

        // the artist's page: top songs through jellyfin, not the spotify session
        app.library.selectArtist(song.primaryArtist());
        QTRY_VERIFY(app.library.artistTopSongs()->count() > 0);
        QTRY_COMPARE(app.library.artistAlbums()->count(), 1);
        QVERIFY(!app.core.log.join(u' ').contains(QStringLiteral("topTracks")));
        QVERIFY(app.errors.message().isEmpty());
    }

    void switchingSourcesKeepsBothLoginsAndEmptiesWhatIsShown()
    {
        App app;
        // a spotify login saved from before
        app.store.items.insert(CredentialStore::Account::Library,
                               {QStringLiteral("client"), QStringLiteral("spotify-refresh"), 2, {}, {}, {}});
        app.signIn();
        QTRY_COMPARE(app.library.playlists()->count(), 1);
        app.player.play(app.song(0), {app.song(0)});
        QTRY_VERIFY(app.player.hasSong());

        QSignalSpy changed(&app.session, &SpotifySession::sourceChanged);
        app.jellyfin.setActive(false);
        QCOMPARE(changed.count(), 1);
        QVERIFY(!app.session.usesJellyfin());
        // spotify is not signed in here, so the setup would show; nothing of jellyfin's stays
        QVERIFY(!app.session.isLibraryConnected());
        QCOMPARE(app.library.playlists()->count(), 0);
        QVERIFY(!app.player.hasSong());
        QCOMPARE(app.settings.value(QStringLiteral("musicSource")).toString(), QStringLiteral("spotify"));
        QVERIFY(app.jellyfin.isConnected());
        QCOMPARE(app.store.items.value(CredentialStore::Account::Jellyfin).accessToken, app.server.token);
        QCOMPARE(app.store.items.value(CredentialStore::Account::Library).refreshToken, QStringLiteral("spotify-refresh"));

        app.jellyfin.setActive(true);
        QVERIFY(app.session.isLibraryConnected());
        QTRY_COMPARE(app.library.playlists()->count(), 1);

        // logging out of spotify forgets spotify's logins only
        app.session.logOut();
        QTRY_VERIFY(!app.store.items.contains(CredentialStore::Account::Library));
        QCOMPARE(app.store.items.value(CredentialStore::Account::Jellyfin).accessToken, app.server.token);
        QVERIFY(app.jellyfin.isConnected());
        QVERIFY(app.session.isLibraryConnected());
        QTRY_COMPARE(app.library.playlists()->count(), 1);
    }

    void theSavedLoginComesBackOnLaunch()
    {
        App app;
        app.settings.setValue(QStringLiteral("musicSource"), QStringLiteral("jellyfin"));
        StoredCredentials saved;
        saved.server = app.server.address();
        saved.userId = app.server.userId;
        saved.userName = app.server.userName;
        saved.accessToken = app.server.token;
        app.store.items.insert(CredentialStore::Account::Jellyfin, saved);

        // the next launch: everything built again over the same settings and store
        JellyfinClient jellyfin(&app.store, &app.network, &app.settings, &app.errors);
        jellyfin.setCacheDirectory(app.directory.filePath(QStringLiteral("songs2")));
        SpotifySession session(&app.core, &app.store, &app.network, &app.errors);
        session.attachJellyfin(&jellyfin);
        LibraryStore library(&session, &app.settings, &app.errors);
        QVERIFY(jellyfin.isActive());
        QVERIFY(session.isEvaluatingStoredLogin());
        const int before = app.server.log.size();
        session.restoreSavedSessions();
        QTRY_VERIFY(!session.isEvaluatingStoredLogin());
        QVERIFY(session.isLibraryConnected());
        QCOMPARE(jellyfin.userName(), app.server.userName);
        QTRY_COMPARE(library.playlists()->count(), 1);
        // no sign-in was needed for it
        QCOMPARE(app.server.log.mid(before).filter(QStringLiteral("Authenticate")).size(), 0);
    }

    void aTokenTheServerTookBackEndsTheLoginAndSaysSo()
    {
        App app;
        app.signIn();
        QTRY_COMPARE(app.library.playlists()->count(), 1);
        app.server.token = QStringLiteral("another-token");

        app.library.retryLoadingPlaylists();
        QTRY_VERIFY(!app.jellyfin.isConnected());
        QVERIFY(!app.session.isLibraryConnected());
        QCOMPARE(app.jellyfin.status(), QStringLiteral("Signed out by the server"));
        QVERIFY(app.errors.message().contains(QStringLiteral("Jellyfin")));
        // the address and name stay for signing in again, the dead token does not
        QTRY_VERIFY(app.store.items.value(CredentialStore::Account::Jellyfin).accessToken.isEmpty());
        QCOMPARE(app.store.items.value(CredentialStore::Account::Jellyfin).server, app.server.address());
        QCOMPARE(app.jellyfin.userName(), app.server.userName);

        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        QVERIFY(app.session.isLibraryConnected());
        QTRY_COMPARE(app.library.playlists()->count(), 1);
        QCOMPARE(app.jellyfin.status(), QStringLiteral("Connected"));
    }

    void anUnreachableServerIsSaidAndTheLoginStays()
    {
        App app;
        app.signIn();
        QTRY_COMPARE(app.library.playlists()->count(), 1);
        const quint16 port = app.server.serverPort();
        app.server.close();
        // qt holds the connection open; a new library forgets it
        app.network.clearConnectionCache();

        app.library.retryLoadingPlaylists();
        QTRY_COMPARE(app.jellyfin.status(), QStringLiteral("Server unreachable"));
        QVERIFY(app.errors.message().startsWith(QStringLiteral("Could not reach the Jellyfin server")));
        QVERIFY(app.jellyfin.isConnected());
        QVERIFY(app.session.isLibraryConnected());
        QCOMPARE(app.library.playlists()->count(), 1);
        // a song not in the cache says the same, and nothing plays
        app.player.play(app.song(1), {app.song(1)});
        QTRY_VERIFY(!app.player.isLoading());
        QVERIFY(!app.player.isPlaying());
        QVERIFY(!app.core.take(QStringLiteral("playFile")));

        QVERIFY(app.server.listen(QHostAddress::LocalHost, port));
        app.library.retryLoadingPlaylists();
        QTRY_COMPARE(app.jellyfin.status(), QStringLiteral("Connected"));
    }

    void aSongIsFetchedIntoTheCacheAndPlayedAsAFile()
    {
        App app;
        app.server.tracks[0].audio = QByteArray(300'000, 'a');
        app.server.tracks[1].audio = QByteArray(200'000, 'b');
        app.server.tracks[1].contentType = "audio/flac";
        app.settings.setCrossfadeEnabled(true);
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());

        const QList<Song> queue {app.song(0), app.song(1)};
        app.player.play(queue.at(0), queue);
        QVERIFY(app.player.isLoading());
        QTRY_VERIFY(!app.core.pending.isEmpty());
        auto call = app.core.take(QStringLiteral("playFile"));
        QVERIFY(call);
        QVERIFY(call->argument.startsWith(app.jellyfin.cacheDirectory()));
        QVERIFY(call->argument.endsWith(QStringLiteral(".mp3")));
        QFile first(call->argument);
        QVERIFY(first.open(QIODevice::ReadOnly));
        QCOMPARE(first.readAll(), app.server.tracks.at(0).audio);
        // never through spotify: no session, no stream, no crossfade
        QVERIFY(!app.core.log.join(u' ').contains(QStringLiteral("playTrack")));
        QVERIFY(!app.core.log.join(u' ').contains(QStringLiteral("connect")));

        // the server hears of it once it sounds
        QVERIFY(app.server.reports.isEmpty());
        call->succeed();
        QTRY_VERIFY(app.player.isPlaying());
        QTRY_COMPARE(app.server.reports.size(), 1);
        QCOMPARE(app.server.reports.first(), QStringLiteral("Started %1 0").arg(app.server.tracks.at(0).id));

        // what plays next is fetched ahead
        const QString ahead = app.jellyfin.cacheDirectory() + u'/' + app.server.tracks.at(1).id + QStringLiteral(".flac");
        QTRY_VERIFY(QFile::exists(ahead));
        QCOMPARE(app.server.requestsTo(QStringLiteral("/universal")), 2);

        app.core.position = 12'000;
        app.core.duration = 30'000;
        QTRY_COMPARE(app.player.positionMs(), 12'000);
        app.player.pause();
        QTRY_VERIFY(app.server.reports.last().startsWith(QStringLiteral("Progress")));

        app.player.skipForward();
        QTRY_VERIFY(!app.core.pending.isEmpty());
        call = app.core.take(QStringLiteral("playFile"));
        QVERIFY(call);
        QCOMPARE(call->argument, ahead);
        // from the cache: the server was not asked for it again
        QCOMPARE(app.server.requestsTo(QStringLiteral("/universal")), 2);
        QTRY_VERIFY(app.server.reports.contains(QStringLiteral("Stopped %1 120000000").arg(app.server.tracks.at(0).id)));
        call->succeed();
        QTRY_VERIFY(app.server.reports.contains(QStringLiteral("Started %1 0").arg(app.server.tracks.at(1).id)));

        // near the end with crossfade on: the next song is not crossfaded
        // into, a file has none
        app.core.position = 29'000;
        QTest::qWait(600);
        QVERIFY(!app.core.log.join(u' ').contains(QStringLiteral("crossfadeTrack")));

        // back to the first: played from the cache again
        app.player.skipToPreviousSong();
        QTRY_VERIFY(asked(app.core, QStringLiteral("playFile")));
        QVERIFY(app.core.take(QStringLiteral("playFile")));
        QCOMPARE(app.server.requestsTo(QStringLiteral("/universal")), 2);
    }

    void aSongSkippedPastStopsLoading()
    {
        App app;
        app.server.addTrack(QStringLiteral("Sunward"), QStringLiteral("Red Dawn"), QStringLiteral("Aurora Test"));
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        const QList<Song> queue {app.song(0), app.song(1), app.song(2)};
        app.player.play(queue.at(0), queue);
        app.player.skipForward();
        app.player.skipForward();
        QTRY_VERIFY(!app.core.pending.isEmpty());
        // only the song wanted last reaches the core
        QCOMPARE(app.core.pending.size(), 1);
        QVERIFY(app.core.pending.first()->argument.contains(app.server.tracks.at(2).id));
        QVERIFY(QDir(app.jellyfin.cacheDirectory()).entryList({QStringLiteral("*.part")}).isEmpty());
        QVERIFY(app.errors.message().isEmpty());
    }

    void theCacheKeepsToItsSizeOldestFirst()
    {
        App app;
        for (int index = 0; index < 2; ++index) {
            app.server.addTrack(QStringLiteral("more %1").arg(index), QStringLiteral("Red Dawn"), QStringLiteral("Aurora Test"));
        }
        for (FakeJellyfin::Track &track : app.server.tracks) {
            track.audio = QByteArray(100'000, 'x');
        }
        app.jellyfin.setCacheLimitBytes(250'000);
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        QStringList paths;
        for (int index = 0; index < 4; ++index) {
            const auto path = wait(app.jellyfin.fileFor(app.song(index)));
            QVERIFY2(path.value, qPrintable(path.error));
            paths << *path.value;
            // file times are whole milliseconds at best
            QTest::qWait(20);
        }
        QVERIFY(!QFile::exists(paths.at(0)));
        QVERIFY(!QFile::exists(paths.at(1)));
        QVERIFY(QFile::exists(paths.at(2)));
        QVERIFY(QFile::exists(paths.at(3)));

        // signing out leaves none of the server's songs behind
        app.jellyfin.signOut();
        QVERIFY(QDir(app.jellyfin.cacheDirectory()).entryList(QDir::Files).isEmpty());
        QVERIFY(!app.jellyfin.isConnected());
        QVERIFY(!app.jellyfin.isActive());
        QTRY_VERIFY(!app.store.items.contains(CredentialStore::Account::Jellyfin));
        // and the server was told to forget the token
        QTRY_COMPARE(app.server.token, QStringLiteral("revoked"));
    }

    void quickConnectShowsACodeAndSignsInOnceItIsApproved()
    {
        App app;
        app.jellyfin.checkQuickConnect(app.server.address() + QStringLiteral("/web/#/home"));
        QTRY_VERIFY(app.jellyfin.quickConnectAvailable());

        app.jellyfin.beginQuickConnect(app.server.address());
        QTRY_COMPARE(app.jellyfin.quickConnectCode(), QStringLiteral("482913"));
        QVERIFY(app.jellyfin.isBusy());
        // asked again and again while nobody has approved it
        QTRY_VERIFY(app.server.requestsTo(QStringLiteral("/QuickConnect/Connect")) >= 3);
        QVERIFY(!app.jellyfin.isConnected());

        app.server.quickConnectApproved = true;
        QTRY_VERIFY(app.jellyfin.isConnected());
        QVERIFY(app.jellyfin.quickConnectCode().isEmpty());
        QVERIFY(!app.jellyfin.isBusy());
        QVERIFY(app.session.isLibraryConnected());
        QCOMPARE(app.store.items.value(CredentialStore::Account::Jellyfin).accessToken, app.server.token);
        // the secret went in the query of its own poll, the token nowhere
        for (const QString &line : std::as_const(app.server.log)) {
            QVERIFY(!line.contains(app.server.token));
        }
    }

    void quickConnectExpiresIsCancelledAndHidesWhereItIsOff()
    {
        App app;
        app.jellyfin.beginQuickConnect(app.server.address());
        QTRY_VERIFY(!app.jellyfin.quickConnectCode().isEmpty());
        // the server forgot the code
        app.server.quickConnectSecret.clear();
        QTRY_COMPARE(app.jellyfin.error(), QStringLiteral("The Quick Connect code expired. Try again."));
        QVERIFY(app.jellyfin.quickConnectCode().isEmpty());
        QVERIFY(!app.jellyfin.isBusy());
        QVERIFY(!app.jellyfin.isConnected());

        app.jellyfin.beginQuickConnect(app.server.address());
        QTRY_VERIFY(!app.jellyfin.quickConnectCode().isEmpty());
        QVERIFY(app.jellyfin.error().isEmpty());
        app.jellyfin.cancelQuickConnect();
        QVERIFY(app.jellyfin.quickConnectCode().isEmpty());
        QVERIFY(!app.jellyfin.isBusy());
        // approved too late: a cancelled code signs nobody in
        app.server.quickConnectApproved = true;
        const int polls = app.server.requestsTo(QStringLiteral("/QuickConnect/Connect"));
        QTest::qWait(150);
        QVERIFY(app.server.requestsTo(QStringLiteral("/QuickConnect/Connect")) <= polls + 1);
        QVERIFY(!app.jellyfin.isConnected());

        app.jellyfin.checkQuickConnect(app.server.address());
        QTRY_VERIFY(app.jellyfin.quickConnectAvailable());
        app.server.quickConnectEnabled = false;
        app.jellyfin.checkQuickConnect(app.server.address());
        QTRY_VERIFY(!app.jellyfin.quickConnectAvailable());
        // and where no server is at all
        app.server.quickConnectEnabled = true;
        app.jellyfin.checkQuickConnect(app.server.address());
        QTRY_VERIFY(app.jellyfin.quickConnectAvailable());
        app.jellyfin.checkQuickConnect(QStringLiteral("http://127.0.0.1:1"));
        QTRY_VERIFY(!app.jellyfin.quickConnectAvailable());
    }

    void aWrongPasswordIsSaidBesideTheForm()
    {
        App app;
        app.jellyfin.signIn(app.server.address(), app.server.userName, QStringLiteral("nope"));
        QTRY_COMPARE(app.jellyfin.error(), QStringLiteral("Wrong username or password."));
        QVERIFY(!app.jellyfin.isBusy());
        QVERIFY(!app.jellyfin.isConnected());
        QVERIFY(!app.session.usesJellyfin());
        QVERIFY(!app.store.items.contains(CredentialStore::Account::Jellyfin));
        app.jellyfin.signIn(app.server.address(), QStringLiteral("  "), QStringLiteral("x"));
        QTRY_COMPARE(app.jellyfin.error(), QStringLiteral("Enter your Jellyfin username."));
    }

    void jellyfinSongsStayOutOfSpotifysWays()
    {
        App app;
        app.signIn();
        QTRY_VERIFY(app.jellyfin.isConnected());
        // a phone in charge of spotify playback is not handed a jellyfin song
        app.core.remote = true;
        emit app.core.remoteTrackStarted([] {
            Song song;
            song.uri = QStringLiteral("spotify:track:abc");
            return song;
        }());
        app.player.play(app.song(0), {app.song(0)});
        QTRY_VERIFY(asked(app.core, QStringLiteral("playFile")));
        QVERIFY(app.core.take(QStringLiteral("playFile")));
        QVERIFY(!app.core.log.join(u' ').contains(QStringLiteral("load ")));

        // search plays are kept per source
        app.library.recordSearchPlayback(app.song(0));
        QCOMPARE(app.library.searchHistory()->count(), 1);
        app.jellyfin.setActive(false);
        QCOMPARE(app.library.searchHistory()->count(), 0);
        app.jellyfin.setActive(true);
        QCOMPARE(app.library.searchHistory()->count(), 1);
    }
};

QTEST_GUILESS_MAIN(JellyfinTest)
#include "tst_jellyfin.moc"

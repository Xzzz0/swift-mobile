#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QUrl>

namespace swift {

class ArtworkCache;
class PlaybackController;
class SpotifyAppCore;
class SpotifySession;

/// the player in android's media session, on the lock screen and headphone
/// buttons, with its audio focus and the foreground service that keeps it
/// playing in the background (PlaybackService.java). the job Mpris does on
/// linux and NowPlaying on macos.
class AndroidMedia : public QObject {
    Q_OBJECT

public:
    AndroidMedia(PlaybackController *player, SpotifyAppCore *spotifyApp, SpotifySession *session,
                 ArtworkCache *artwork, QObject *parent = nullptr);
    ~AndroidMedia() override;

    /// the paths, and the core's way to the java vm; before the core is made
    static void prepareProcess();

    /// as PlaybackService's constants
    enum Command { Play, Pause, Toggle, Next, Previous, Seek, Noisy, OutputAdded };
    void handle(int command, qint64 value);

private:
    void update();
    /// a seek moves the position by more than playback would have
    void checkForJump();
    void loadArtwork(const QUrl &url);
    /// the sound moving to headphones just plugged in closes the stream,
    /// which stops the player; it plays on from there
    void resumeIfMoved();

    PlaybackController *m_player;
    SpotifyAppCore *m_spotifyApp;
    ArtworkCache *m_artwork;
    QUrl m_artworkUrl;
    qint64 m_publishedPositionMs = 0;
    QElapsedTimer m_publishedAt;
    bool m_publishedPlaying = false;
    QElapsedTimer m_outputLostAt;
    QElapsedTimer m_outputAddedAt;
};

} // namespace swift

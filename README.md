# Swift Mobile

Swift for Android phones: a music player for Spotify, your own Jellyfin server and the files on
your phone. It has synced lyrics, visualizers, an equalizer, and a Material 3 Expressive look.

It is built from [Swift for the desktop](https://github.com/swiftify-org/swiftify), with the same
Qt Quick interface laid out for a phone and the same Rust core on top of
[librespot](https://github.com/librespot-org/librespot).

## Install

1. Download `Swift-…-arm64-v8a.apk` from the [latest release](https://github.com/Xzzz0/swift-mobile/releases/latest).
   Nearly every phone takes this one. The `x86_64` file is for emulators.
2. Open it on the phone and allow your browser or file manager to install apps when Android asks.

It needs Android 9 or newer.

## Connect your music

The first screen asks where your music is. You can change it later under Settings → Account.

- **Spotify** needs a Premium account and a client ID of your own from the
  [developer dashboard](https://developer.spotify.com/dashboard). The app shows each step.
  Spotify refuses some accounts the keys that playback needs. With those accounts every song
  fails, and `error audio key 0 1` is in the log.
- **Jellyfin** needs the address of your server, such as `http://192.168.1.10:8096`. Sign in with
  your name and password, or with Quick Connect. Swift keeps only the token, never the password.

Crossfade and jams work with Spotify only.

## Updates

While it is open, Swift looks for a new release in this repository every two hours, and once at
each start. When there is one, a card offers it. Nothing is downloaded until you tap Update, and
Android asks before it installs. You can also check under Settings → About.

The check is a plain request to GitHub that sends nothing about you or your music.

## Build it

[docs/android.md](docs/android.md) describes the toolchain, the build and how a release is made.
[docs/desktop.md](docs/desktop.md) is the desktop app's own readme.

## License

[GPL 3.0](LICENSE), as the original. Swift Mobile is a modified version of Swiftify by shredos and
its contributors, and is not affiliated with Spotify or Jellyfin.

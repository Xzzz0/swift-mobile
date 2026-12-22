# swift on android

`tools/android/build.sh` builds a signed apk for phones (`arm64-v8a`),
`tools/android/build.sh x86_64` one for the emulator. both land in `dist/`.
`tools/android/emulator.sh` opens the emulator, installs the newest x86_64 apk
and starts it.

## the toolchain

all of it is in `~/Android` (`SWIFT_ANDROID_TOOLCHAIN` points elsewhere), apart
from the system's:

- `Qt/6.12.1`: `android_arm64_v8a`, `android_x86_64` and the host's `gcc_64`,
  with qtshadertools and qtwebsockets, from aqtinstall
- `Sdk`: platform 36, build tools 37.0.0, ndk 30.0.16248370, the emulator
- `jdk`, `rust` (with the `aarch64-linux-android` and `x86_64-linux-android`
  targets) and `gradle`'s cache
- `prefix/<abi>`: QCoro, built static with that qt
- `src/android_openssl`: KDAB's openssl 3, which the apk carries for qt's https
- `swift.keystore`: the key every build is signed with. android takes an update
  only from the same key, so keep a copy

## releases and updates

raise `VERSION` in `CMakeLists.txt`, commit, and run
`tools/android/release.sh "what is new"`. it builds both apks, pushes, and
publishes them as `v<version>`. installed apps ask github for the latest
release at their start and every two hours while they run (`src/update/Updater`),
and offer it if its version is higher, its file ends in the phone's abi and
github gives its sha-256. `UpdateInstaller.java` passes the apk to android, which
refuses it unless it is signed with the same `swift.keystore`.

## what is different on a phone

- `App.mobile` switches the qml to the phone's layout; `SWIFT_MOBILE=1 swift`
  shows it on a desktop
- `PlaybackService.java` is the media session, the notification, audio focus
  and what keeps playing in the background; `AndroidMedia` is its c++ side
- `SpotifyAppCore` and `SpotifyApp.java` play spotify's songs through the
  spotify app, for an account spotify gives librespot no keys (`error audio key
  0 1` in the log); a switch in the debugging settings. the audio focus is that
  app's then: swift asking for it too would pause the song
- logins are files in the app's private directory, which backups leave out
- shaders of our own pairs are baked for opengl es 3.0, fragment shaders alone
  for 2.0 as well: they meet qt's vertex shader, and stages of two versions do
  not link
- no soloist, discord or tray

log: `adb logcat | grep -E "swift|default|qml"`

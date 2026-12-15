#!/usr/bin/env bash
# builds the android app: tools/android/build.sh [arm64-v8a|x86_64]
# (x86_64 is for the emulator). the apk lands in dist/. the toolchain lives in
# ~/Android (docs/android.md says how it got there), apart from the system's.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." > /dev/null && pwd)
abi=${1:-arm64-v8a}
A=${SWIFT_ANDROID_TOOLCHAIN:-$HOME/Android}
export JAVA_HOME=$A/jdk ANDROID_SDK_ROOT=$A/Sdk ANDROID_NDK_ROOT=$A/Sdk/ndk/30.0.16248370
export RUSTUP_HOME=$A/rust/rustup CARGO_HOME=$A/rust/cargo GRADLE_USER_HOME=$A/gradle
export PATH=$CARGO_HOME/bin:$JAVA_HOME/bin:$PATH
qt=$A/Qt/6.12.1
build=$root/build-android-$abi
case $abi in
    arm64-v8a) kit=arm64_v8a triple=aarch64-linux-android ;;
    x86_64) kit=x86_64 triple=x86_64-linux-android ;;
    *) echo "no such abi: $abi" >&2; exit 1 ;;
esac

# corrosion hands the core's c and c++ the ndk's clang without android's version
export "CFLAGS_${triple//-/_}=--target=${triple}28" "CXXFLAGS_${triple//-/_}=--target=${triple}28"

# the shapes are drawn by a tool that runs here, not on the phone
atlas=$root/build-host/shape_atlas
if [[ ! -x $atlas || $root/tools/shape_atlas/main.cpp -nt $atlas ]]; then
    mkdir -p "$root/build-host"
    g++ -std=c++20 -O2 -fPIC -I"$root/tools/shape_atlas" "$root/tools/shape_atlas/main.cpp" -o "$atlas" \
        $(pkg-config --cflags --libs Qt6Core Qt6Gui Qt6Qml)
fi

# one key for every build: android takes an update only from the same one.
# it is kept out of the repository; lose it, and the app has to be removed
# (with its logins) before a new build installs
keystore=$A/swift.keystore
if [[ ! -f $keystore ]]; then
    keytool -genkeypair -keystore "$keystore" -alias swift -keyalg RSA -keysize 3072 -validity 20000 \
        -storepass swift-local -keypass swift-local -dname "CN=Swift"
fi

"$qt/android_$kit/bin/qt-cmake" -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DQT_HOST_PATH="$qt/gcc_64" -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" \
    -DCMAKE_FIND_ROOT_PATH="$A/prefix/$kit" -DCMAKE_PREFIX_PATH="$A/prefix/$kit" \
    -DSWIFT_ANDROID_OPENSSL="$A/src/android_openssl" -DSWIFT_SHAPE_ATLAS_TOOL="$atlas" \
    -DSWIFT_ANDROID_VERSION_CODE="$(($(date +%s) / 60))" -DRust_CARGO_TARGET="$triple"
cmake --build "$build" --target swift_make_apk

unsigned=$build/android-build/build/outputs/apk/release/android-build-release-unsigned.apk
tools=$A/Sdk/build-tools/37.0.0
mkdir -p "$root/dist"
version=$(sed -n 's/^ *VERSION \([0-9.]*\)$/\1/p' "$root/CMakeLists.txt" | head -1)
version=$version$(sed -n 's/^set(SWIFT_VERSION_SUFFIX "\(.*\)")$/\1/p' "$root/CMakeLists.txt" | head -1)
apk=$root/dist/Swift-$version-$abi.apk
"$tools/zipalign" -f -P 16 4 "$unsigned" "$apk"
"$tools/apksigner" sign --ks "$keystore" --ks-pass pass:swift-local "$apk"
"$tools/apksigner" verify "$apk"
echo "$apk"

#!/usr/bin/env bash
# opens the phone emulator in a window (the a17's screen and android version),
# installs the x86_64 build into it and starts it: tools/android/emulator.sh
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." > /dev/null && pwd)
A=${SWIFT_ANDROID_TOOLCHAIN:-$HOME/Android}
export JAVA_HOME=$A/jdk ANDROID_SDK_ROOT=$A/Sdk ANDROID_HOME=$A/Sdk ANDROID_AVD_HOME=$A/avd
adb="$A/Sdk/platform-tools/adb -s emulator-5580"
if ! $adb get-state > /dev/null 2>&1; then
    setsid "$A/Sdk/emulator/emulator" -avd a17 -gpu host -no-snapshot -no-boot-anim -port 5580 \
        > "$A/emulator.log" 2>&1 < /dev/null &
fi
$adb wait-for-device
until [[ $($adb shell getprop sys.boot_completed 2> /dev/null | tr -d '\r') == 1 ]]; do sleep 1; done
apk=$(ls -t "$root"/dist/*-x86_64.apk | head -1)
$adb install -r "$apk"
$adb shell am start -n dev.quentino.swift/dev.quentino.swift.SwiftActivity

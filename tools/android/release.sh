#!/usr/bin/env bash
# publishes the version in CMakeLists.txt, which installed apps then offer as
# an update: tools/android/release.sh "what is new"
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." > /dev/null && pwd)
cd "$root"
repo=Xzzz0/swift-mobile
notes=${1:?"say what is new"}
version=$(sed -n 's/^ *VERSION \([0-9.]*\)$/\1/p' CMakeLists.txt | head -1)

if [[ -n $(git status --porcelain) ]]; then
    echo "commit first: a release is built from what is in the repository" >&2
    exit 1
fi
if gh release view "v$version" --repo "$repo" > /dev/null 2>&1; then
    echo "v$version is out already: raise VERSION in CMakeLists.txt" >&2
    exit 1
fi
tools/android/build.sh arm64-v8a
tools/android/build.sh x86_64
git push "https://github.com/$repo.git" HEAD:main
# a draft until both files are up, so no phone finds a release without them
gh release create "v$version" --repo "$repo" --draft --target "$(git rev-parse HEAD)" \
    --title "Swift Mobile $version" --notes "$notes" \
    "dist/Swift-$version-arm64-v8a.apk" "dist/Swift-$version-x86_64.apk"
gh release edit "v$version" --repo "$repo" --draft=false --latest

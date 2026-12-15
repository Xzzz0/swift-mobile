#!/usr/bin/env bash
# publishes the version in CMakeLists.txt, which installed apps then offer as
# an update: tools/android/release.sh "what is new"
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." > /dev/null && pwd)
cd "$root"
repo=Xzzz0/swift-mobile
notes=${1:?"say what is new"}
version=$(sed -n 's/^ *VERSION \([0-9.]*\)$/\1/p' CMakeLists.txt | head -1)
suffix=$(sed -n 's/^set(SWIFT_VERSION_SUFFIX "\(.*\)")$/\1/p' CMakeLists.txt | head -1)
version=$version$suffix
# a test version ("-beta.1") goes up from the beta branch as a pre-release,
# which only phones with test versions switched on are offered
if [[ -n $suffix ]]; then branch=beta; kind=(--prerelease); title="Swift Mobile $version (Beta)"
else branch=main; kind=(); title="Swift Mobile $version"; fi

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
git push "https://github.com/$repo.git" "HEAD:$branch"
# a draft until both files are up, so no phone finds a release without them
gh release create "v$version" --repo "$repo" --draft --target "$(git rev-parse HEAD)" "${kind[@]}" \
    --title "$title" --notes "$notes" \
    "dist/Swift-$version-arm64-v8a.apk" "dist/Swift-$version-x86_64.apk"
if [[ -n $suffix ]]; then
    gh release edit "v$version" --repo "$repo" --draft=false --latest=false
else
    gh release edit "v$version" --repo "$repo" --draft=false --latest
fi

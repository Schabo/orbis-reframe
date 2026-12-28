#!/usr/bin/env bash
# Download a GitHub release's files -- usually the draft the release workflow
# (.github/workflows/release.yml) made -- into dist/<target>/,
# dist/appimage/ and dist/windows/, laid out as scripts/package.sh leaves them, so
# scripts/release_test.sh tests exactly what will be published
# (docs/RELEASE.md). What was there is replaced only once the release's files
# are all here and match its SHA256SUMS. Needs the GitHub CLI, logged in
# (drafts are only visible to the repository's maintainers).
#
# Usage: scripts/fetch_release.sh vX.Y.Z
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=targets.sh
. "$REPO_ROOT/scripts/targets.sh"

tag=${1:-}
[[ $tag == v* ]] || { echo "Usage: $(basename "$0") vX.Y.Z" >&2; exit 1; }
version=${tag#v}

download=$(mktemp -d)
stage=
trap 'rm -rf "$download" ${stage:+"$stage"}' EXIT
gh release download "$tag" --dir "$download"
[[ -f "$download/SHA256SUMS" ]] \
    || { echo "$tag has no SHA256SUMS (releases up to 0.14.0 have a .sha256 per file)" >&2; exit 1; }
# Each target's folder is put together here, beside where it goes.
mkdir -p "$REPO_ROOT/dist"
stage=$(mktemp -d "$REPO_ROOT/dist/.fetch.XXXXXX")

# put TARGET FILE...: FILEs into the stage's TARGET folder, with their lines
# of the release's SHA256SUMS in its SHA256SUMS, and checked against them.
# Every file has one but the .zsync (only update tools read it, and they
# check the AppImage against the hash in it).
put() {
    local dir="$stage/$1" f line
    shift
    mkdir "$dir"
    for f in "$@"; do
        [[ -f "$download/$f" ]] || { echo "$tag has no $f" >&2; exit 1; }
        cp "$download/$f" "$dir/"
        line=$(awk -v f="$f" '$2 == f || $2 == "*" f' "$download/SHA256SUMS")
        [[ -n $line || $f == *.zsync ]] || { echo "$f isn't in the release's SHA256SUMS" >&2; exit 1; }
        [[ -z $line ]] || echo "$line" >> "$dir/SHA256SUMS"
    done
    (cd "$dir" && sha256sum -c --quiet SHA256SUMS) \
        || { echo "$tag's files don't match its SHA256SUMS" >&2; exit 1; }
}

for target in "${ORBIS_TARGETS[@]}"; do
    # The .deb's file name per target (package.sh: its Version's '~' as '.').
    case $target in
        debian-testing) deb="orbis-reframe_${version}_amd64.deb" ;;
        debian-13) deb="orbis-reframe_${version}.deb13_amd64.deb" ;;
        ubuntu-26.04) deb="orbis-reframe_${version}.ubuntu26.04_amd64.deb" ;;
    esac
    put "$target" "$deb" "orbis-reframe-$version-$target-x86_64.tar.xz" "orbis-reframe-$version-source.tar.xz"
done

# The AppImage and the files that go with it, as package.sh --target
# appimage leaves them.
put appimage "orbis-reframe-$version-x86_64.AppImage" "orbis-reframe-$version-x86_64.AppImage.zsync" \
    "orbis-reframe-$version-appimage-sources.tar"
# A download isn't executable; package.sh leaves the AppImage so.
chmod +x "$stage/appimage/orbis-reframe-$version-x86_64.AppImage"

# The Windows zip, as package.sh --target windows leaves it. It's tested by
# hand on a Windows PC.
put windows "orbis-reframe-$version-windows-x86_64.zip" "orbis-reframe-$version-windows-sources.tar"

# All there: in place of what was.
for target in "${ORBIS_TARGETS[@]}" appimage windows; do
    rm -rf "${REPO_ROOT:?}/dist/$target"
    mv -T "$stage/$target" "$REPO_ROOT/dist/$target"
    echo "== $target: $(ls "$REPO_ROOT/dist/$target" | tr '\n' ' ')"
done

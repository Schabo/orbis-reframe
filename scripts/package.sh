#!/usr/bin/env bash
# Build the release packages (docs/RELEASE.md) for one target
# (scripts/targets.sh): a clean Release build with every feature, then CPack
# (cmake/Packaging.cmake) ->
#   dist/<target>/orbis-reframe-<version>-<target>-x86_64.tar.xz
#   dist/<target>/orbis-reframe_<version>[.deb13|.ubuntu26.04]_amd64.deb
#   dist/<target>/orbis-reframe-<version>-source.tar.xz   (git archive of HEAD, GPL)
#   dist/<target>/SHA256SUMS   (the three files above)
# followed by the cheap checks (no build-machine
# paths in the binaries, every library found, --version). The GPU half of the
# release check is scripts/release_test.sh.
#
# <version> is git describe's (cmake/GitVersion.cmake): 0.1.0 on a release
# tag, 0.1.0+12.gabc1234 after it. Needs scripts/fetch_ncnn.sh run once (the
# packages carry that ncnn, or NCNN_ROOT's, never one installed here) and
# the build dependencies in docs/dev-environment.md, all of them -- a missing
# one fails the configure (ORBIS_REQUIRE_ALL_FEATURES).
#
# The target is this machine's (Debian Testing: debian-testing). Another one
# (--target debian-13, ubuntu-26.04) is built in a podman container of that release, which
# installs the build dependencies itself; the source tree is mounted into it.
# On a system that is none of the targets, name one with --target.
# --target appimage builds the AppImage instead (scripts/package_appimage.sh,
# in a Debian 13 container) into dist/appimage/. --target windows builds the
# Windows zip (scripts/package_windows.sh, cross-compiled on this machine)
# into dist/windows/.
#
# One run per target at a time; different targets can be built side by side.
#
# The .deb's Maintainer is CPACK_PACKAGE_CONTACT in cmake/Packaging.cmake;
# ORBIS_MAINTAINER="Name <email>" overrides it for one run.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=targets.sh
. "$REPO_ROOT/scripts/targets.sh"
# shellcheck source=package_checks.sh
. "$REPO_ROOT/scripts/package_checks.sh"
HOST_TARGET=$(host_target)
TARGET=$HOST_TARGET
ALLOW_DIRTY=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --allow-dirty) ALLOW_DIRTY=1; shift ;;
        --target) TARGET=$2; shift 2 ;;
        -h|--help)
            echo "Usage: $(basename "$0") [--target TARGET] [--allow-dirty]"
            echo "  --target TARGET  ${ORBIS_TARGETS[*]} (default: this machine's, $HOST_TARGET);"
            echo "                   another one is built in a podman container;"
            echo "                   appimage: the AppImage, built in a Debian 13 container"
            echo "                   windows: the Windows zip, cross-compiled here"
            echo "  --allow-dirty    package uncommitted changes (version gets .dirty)"
            echo "                   and files git doesn't have; the source archive is"
            echo "                   still HEAD"
            echo "Output: dist/<target>/ (replaced). Build dir: build-package/<target>/ (rebuilt from scratch)."
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
done
[[ "$TARGET" == windows ]] || target_image "$TARGET" > /dev/null \
    || { echo "$TARGET isn't a release target; --target takes ${ORBIS_TARGETS[*]} appimage windows" >&2; exit 1; }
BUILD_DIR="$REPO_ROOT/build-package/$TARGET"
DIST_DIR="$REPO_ROOT/dist/$TARGET"

cd "$REPO_ROOT"
if [[ "$ALLOW_DIRTY" -eq 0 && -n "$(git status --porcelain --untracked-files=no)" ]]; then
    echo "Uncommitted changes -- commit them, or pass --allow-dirty" >&2
    exit 1
fi
# CMake installs these folders whole (install(DIRECTORY ...)): a file git
# doesn't have, ignored ones included, would go into the packages without
# being in the source archive or the version.
extra=$(git ls-files --others -- resources docs/manual)
if [[ -n "$extra" ]]; then
    echo "Files that aren't in git, in folders the packages take whole:" >&2
    sed 's/^/  /' <<< "$extra" >&2
    if [[ "$ALLOW_DIRTY" -eq 0 ]]; then
        echo "Move them away or commit them, or pass --allow-dirty to package them" >&2
        exit 1
    fi
    echo "Packaged too (--allow-dirty)" >&2
fi
lock_target "$TARGET"

if [[ "$TARGET" == windows ]]; then
    # Not handed the lock's descriptor: Wine's server outlives the script.
    "$REPO_ROOT/scripts/package_windows.sh" 9>&-
    exit
fi

if [[ "$TARGET" == appimage ]]; then
    # scripts/package_appimage.sh, in Debian 13 with what it needs. Its
    # runtime is built first, here: that build runs in a container of its own.
    command -v podman > /dev/null || { echo "podman isn't installed (needed for --target appimage)" >&2; exit 1; }
    "$REPO_ROOT/scripts/build_appimage_runtime.sh"
    # The kept upstream notices match the licence review (needs Python,
    # which the build container doesn't have; the build checks their
    # checksums).
    "$REPO_ROOT/scripts/upstream_notices.py" --check appimage
    apt_cache="$REPO_ROOT/tmp/package-apt-cache/$TARGET"
    mkdir -p "$apt_cache"
    echo "== $TARGET: building in $(target_image "$TARGET")"
    podman run --rm -v "$REPO_ROOT:$REPO_ROOT" -v "$apt_cache:/var/cache/apt/archives" \
        -w "$REPO_ROOT" -e DEBIAN_FRONTEND=noninteractive -e HOME="$HOME" \
        -e ORBIS_PACKAGE_LOCKED="$TARGET" \
        ${NCNN_ROOT:+-e NCNN_ROOT="$NCNN_ROOT"} \
        "$(target_image "$TARGET")" bash -c "
            set -e
            rm -f /etc/apt/apt.conf.d/docker-clean
            apt-get update -qq
            apt-get install -y -qq --no-install-recommends \
                g++ cmake ninja-build pkgconf make nasm \
                qt6-base-dev qt6-base-dev-tools qt6-wayland qt6-svg-plugins \
                qt6-xdgdesktopportal-platformtheme \
                libvulkan-dev glslang-tools nlohmann-json3-dev zlib1g-dev \
                libva-dev libdrm-dev libffmpeg-nvenc-dev \
                libopencv-dev libopencv-contrib-dev libonnxruntime-dev libglx0 libopengl0 \
                git curl gpg file desktop-file-utils shared-mime-info zsync \
                xz-utils ca-certificates > /dev/null
            scripts/package_appimage.sh"
    exit $?
fi

if [[ "$TARGET" != "$HOST_TARGET" ]]; then
    # Another release: this script again, in a container of it, with
    # docs/dev-environment.md's build dependencies and what packaging needs.
    # The tree is mounted at the same path and HOME is passed on, so the
    # prefix map and the "no build-machine paths" check see this machine's. Downloaded .debs are kept between runs.
    command -v podman > /dev/null || { echo "podman isn't installed (needed for --target $TARGET)" >&2; exit 1; }
    apt_cache="$REPO_ROOT/tmp/package-apt-cache/$TARGET"
    mkdir -p "$apt_cache"
    echo "== $TARGET: building in $(target_image "$TARGET")"
    podman run --rm -v "$REPO_ROOT:$REPO_ROOT" -v "$apt_cache:/var/cache/apt/archives" \
        -w "$REPO_ROOT" -e DEBIAN_FRONTEND=noninteractive -e HOME="$HOME" \
        -e ORBIS_PACKAGE_LOCKED="$TARGET" \
        ${ORBIS_MAINTAINER:+-e ORBIS_MAINTAINER="$ORBIS_MAINTAINER"} \
        "$(target_image "$TARGET")" bash -c "
            set -e
            rm -f /etc/apt/apt.conf.d/docker-clean
            apt-get update -qq
            apt-get install -y -qq --no-install-recommends \
                g++ cmake ninja-build pkgconf \
                qt6-base-dev qt6-base-dev-tools qt6-wayland qt6-svg-plugins \
                libvulkan-dev glslang-tools nlohmann-json3-dev zlib1g-dev \
                libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libavfilter-dev libva-dev \
                libopencv-dev libopencv-contrib-dev libonnxruntime-dev \
                git dpkg-dev file desktop-file-utils shared-mime-info xz-utils ca-certificates > /dev/null
            scripts/package.sh --target $TARGET $([[ $ALLOW_DIRTY -eq 1 ]] && echo --allow-dirty)"
    exit $?
fi

# The version the binary will report, worked out the same way as its build.
project_version=$(sed -nE 's/^project\(orbis-reframe VERSION ([0-9.]+).*/\1/p' CMakeLists.txt)
version_header=$(mktemp)
trap 'rm -f "$version_header"' EXIT
cmake -DSOURCE_DIR="$REPO_ROOT" -DVERSION="$project_version" -DOUT="$version_header" \
    -P cmake/GitVersion.cmake
version=$(sed -nE 's/.*ORBIS_VERSION_STRING "([^"]+)".*/\1/p' "$version_header")
echo "== orbis-reframe $version ($TARGET)"

rm -rf "$BUILD_DIR" "$DIST_DIR"
mkdir -p "$DIST_DIR"

# -ffile-prefix-map: __FILE__ (asserts, logs) and debug info name files
# relative to the source tree, not this machine's checkout.
cmake -B "$BUILD_DIR" -S "$REPO_ROOT" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DORBIS_PACKAGE_TARGET="$TARGET" \
    -DORBIS_SOURCE_TREE_FALLBACK=OFF \
    -DORBIS_REQUIRE_ALL_FEATURES=ON \
    -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$REPO_ROOT/=" \
    ${ONNXRUNTIME_ROOT:+-DONNXRUNTIME_ROOT="$ONNXRUNTIME_ROOT"} \
    -DNCNN_ROOT="${NCNN_ROOT:-$("$REPO_ROOT/scripts/fetch_ncnn.sh" --print-dir)}"
cmake --build "$BUILD_DIR" -j"$(nproc)"
QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure --no-tests=error

(cd "$BUILD_DIR" && cpack -B "$DIST_DIR" \
    -D CPACK_PACKAGE_VERSION="$version" \
    ${ORBIS_MAINTAINER:+-D CPACK_PACKAGE_CONTACT="$ORBIS_MAINTAINER"})
rm -rf "$DIST_DIR/_CPack_Packages"

git archive --format=tar --prefix="orbis-reframe-$version/" HEAD \
    | xz -T0 > "$DIST_DIR/orbis-reframe-$version-source.tar.xz"

# GitHub turns a '~' in an uploaded file's name into '.', so the .deb gets
# that name here already (the package's Version: keeps the '~'); SHA256SUMS
# then names the file people download.
for f in "$DIST_DIR"/orbis-reframe_*~*.deb; do
    if [[ -e $f ]]; then mv "$f" "${f//\~/.}"; fi
done
tarball="$DIST_DIR/orbis-reframe-$version-$TARGET-$(uname -m).tar.xz"
deb=$(ls "$DIST_DIR"/orbis-reframe_*.deb)
(cd "$DIST_DIR" && sha256sum -- *.tar.xz *.deb > SHA256SUMS)

# --- cheap checks, on the unpacked tarball (the .deb holds the same tree)
echo "== checks"
check_dir="$BUILD_DIR/check"
mkdir -p "$check_dir"
tar -xJf "$tarball" -C "$check_dir"
top="$check_dir/$(basename "$tarball" .tar.xz)"
fail=0

[[ -x "$top/orbis-reframe" ]] || { echo "FAIL: no launcher at the tarball's top" >&2; fail=1; }

reported=$("$top/orbis-reframe" --version)
[[ "$reported" == "orbis-reframe $version" ]] \
    || { echo "FAIL: --version says '$reported', expected $version" >&2; fail=1; }

missing=$(ldd "$top/bin/orbis-reframe" | grep "not found" || true)
[[ -z "$missing" ]] || { echo "FAIL: libraries not found:" >&2; echo "$missing" >&2; fail=1; }
grep -q "lib/orbis-reframe/libncnn" <(ldd "$top/bin/orbis-reframe") \
    || { echo "FAIL: libncnn isn't taken from the package's lib/orbis-reframe/" >&2; fail=1; }

check_install_tree "$top" || fail=1

dpkg-deb --field "$deb" Package Version Depends Recommends Suggests
check_guide_packages "$TARGET" "$(dpkg-deb --field "$deb" Depends)" || fail=1
[[ $(dpkg-deb --contents "$deb" | grep -c "/usr/bin/orbis-reframe$") -eq 1 ]] \
    || { echo "FAIL: no /usr/bin/orbis-reframe in the .deb" >&2; fail=1; }

if [[ "$fail" -ne 0 ]]; then
    echo "== package checks failed" >&2
    exit 1
fi
echo "== done"
ls -l "$DIST_DIR"

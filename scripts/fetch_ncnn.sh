#!/usr/bin/env bash
# Download the pinned ncnn release into third_party/ncnn/ (gitignored) for
# builds with no installed ncnn. CMake picks explicit NCNN_ROOT, then an
# installed ncnn, then this fetched copy; only the fetched / NCNN_ROOT copy
# is bundled into lib/orbis-reframe/. Keep NCNN_VERSION in sync with
# CMakeLists.txt and docs/dev-environment.md, and with it
# packaging/licenses/ncnn-LICENSE.txt and ncnn-glslang-LICENSE.txt, the
# release source's LICENSE.txt and glslang/LICENSE.txt (--windows checks).
#
# --windows builds it for the Windows build instead: ncnn's Windows releases
# are MSVC builds, whose C++ ABI MinGW can't link, so the release's full
# source is cross-compiled (cmake/mingw-w64-ucrt64.cmake) with the same
# options as its Linux build -- shared, Vulkan, OpenMP -- into
# third_party/ncnn/ncnn-<version>-windows-mingw/.
#
# --print-dir prints the folder it goes to, fetched or not (with --windows,
# that one's).
#
# Each is unpacked or built in a folder of its own and moved into place when
# whole, one run at a time.
set -euo pipefail

NCNN_VERSION=20261020
NCNN_ASSET="ncnn-${NCNN_VERSION}-ubuntu-2404-shared"
NCNN_SHA256=996e07a787550b782dd5891a2a60d7fa5d8f84452bb2f244ce0f3f9c01417842
URL="https://github.com/Tencent/ncnn/releases/download/${NCNN_VERSION}/${NCNN_ASSET}.zip"
NCNN_SOURCE_SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="$REPO_ROOT/third_party/ncnn"
OUT="$DEST/$NCNN_ASSET"
WINDOWS=0
PRINT_DIR=0
for arg in "$@"; do
    case "$arg" in
        --windows) WINDOWS=1; OUT="$DEST/ncnn-${NCNN_VERSION}-windows-mingw" ;;
        --print-dir) PRINT_DIR=1 ;;
        *) echo "Usage: $(basename "$0") [--windows] [--print-dir]" >&2; exit 1 ;;
    esac
done
if [[ "$PRINT_DIR" -eq 1 ]]; then
    echo "$OUT"
    exit 0
fi

# Whether $OUT holds what a build takes from it. An unpacking or install cut
# short could leave the CMake config without the rest.
whole() {
    [[ -f "$OUT/lib/cmake/ncnn/ncnnConfig.cmake" && -f "$OUT/include/ncnn/net.h" ]] || return 1
    if [[ "$WINDOWS" -eq 1 ]]; then
        [[ -f "$OUT/lib/libncnn.dll.a" && -f "$OUT/bin/libncnn.dll" ]]
    else
        [[ -L "$OUT/lib/libncnn.so" && -L "$OUT/lib/libncnn.so.1" && -f "$OUT/lib/libncnn.so" ]]
    fi
}
if whole; then
    echo "ncnn $NCNN_VERSION already in $OUT"
    exit 0
fi
mkdir -p "$DEST"
exec 9> "$DEST/.lock"
flock 9
if whole; then # by the run this one waited for
    echo "ncnn $NCNN_VERSION already in $OUT"
    exit 0
fi
WORK=$(mktemp -d "$DEST/build.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

if [[ "$WINDOWS" -eq 1 ]]; then
    SRC_ZIP="$DEST/ncnn-${NCNN_VERSION}-full-source.zip"
    if [[ ! -f "$SRC_ZIP" ]]; then
        echo "Downloading ncnn $NCNN_VERSION's source"
        curl -fsSL --retry 3 -o "$SRC_ZIP.part" \
            "https://github.com/Tencent/ncnn/releases/download/${NCNN_VERSION}/ncnn-${NCNN_VERSION}-full-source.zip"
        mv "$SRC_ZIP.part" "$SRC_ZIP"
    fi
    echo "$NCNN_SOURCE_SHA256  $SRC_ZIP" | sha256sum -c -
    # The licence files every package ships for ncnn (packaging/licenses/)
    # are this version's: ncnn's, and glslang's, which ncnn builds in.
    for pair in LICENSE.txt:ncnn-LICENSE.txt glslang/LICENSE.txt:ncnn-glslang-LICENSE.txt; do
        unzip -p "$SRC_ZIP" "${pair%%:*}" | cmp -s - "$REPO_ROOT/packaging/licenses/${pair#*:}" \
            || { echo "packaging/licenses/${pair#*:} isn't ncnn $NCNN_VERSION's ${pair%%:*}" >&2; exit 1; }
    done
    unzip -q "$SRC_ZIP" -d "$WORK/src"
    cmake -S "$WORK/src" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$REPO_ROOT/cmake/mingw-w64-ucrt64.cmake" \
        -DCMAKE_INSTALL_PREFIX="$OUT" -DNCNN_SHARED_LIB=ON -DNCNN_VULKAN=ON \
        -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF \
        -DNCNN_BUILD_TESTS=OFF > "$WORK/configure.log" 2>&1 \
        || { tail -30 "$WORK/configure.log"; exit 1; }
    cmake --build "$WORK/build" -j"$(nproc)" > "$WORK/build.log" 2>&1 \
        || { tail -30 "$WORK/build.log"; exit 1; }
    DESTDIR="$WORK/stage" cmake --install "$WORK/build" > /dev/null
    rm -rf "$OUT"
    mv -T "$WORK/stage$OUT" "$OUT"
    echo "ncnn $NCNN_VERSION for Windows ready in $OUT"
    exit 0
fi

ZIP="$DEST/$NCNN_ASSET.zip"
if [[ ! -f "$ZIP" ]]; then
    echo "Downloading $URL"
    curl -fsSL --retry 3 -o "$ZIP.part" "$URL"
    mv "$ZIP.part" "$ZIP"
fi
echo "$NCNN_SHA256  $ZIP" | sha256sum -c -
unzip -q "$ZIP" -d "$WORK"
# The release zip stores the .so symlinks as plain files on some unzip
# versions; recreate them so the soname resolves.
LIB="$WORK/$NCNN_ASSET/lib"
REAL="$(cd "$LIB" && ls libncnn.so.1.* | head -1)"
ln -sf "$REAL" "$LIB/libncnn.so.1"
ln -sf libncnn.so.1 "$LIB/libncnn.so"
rm -rf "$OUT"
mv -T "$WORK/$NCNN_ASSET" "$OUT"
echo "ncnn $NCNN_VERSION ready in $OUT"

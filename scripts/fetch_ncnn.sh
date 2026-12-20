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
set -euo pipefail

NCNN_VERSION=20261020
NCNN_ASSET="ncnn-${NCNN_VERSION}-ubuntu-2404-shared"
NCNN_SHA256=996e07a787550b782dd5891a2a60d7fa5d8f84452bb2f244ce0f3f9c01417842
URL="https://github.com/Tencent/ncnn/releases/download/${NCNN_VERSION}/${NCNN_ASSET}.zip"
NCNN_SOURCE_SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="$REPO_ROOT/third_party/ncnn"

if [[ "${1:-}" == "--windows" ]]; then
    OUT="$DEST/ncnn-${NCNN_VERSION}-windows-mingw"
    if [[ -f "$OUT/lib/cmake/ncnn/ncnnConfig.cmake" ]]; then
        echo "ncnn $NCNN_VERSION for Windows already in $OUT"
        exit 0
    fi
    mkdir -p "$DEST"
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
    WORK=$(mktemp -d "$DEST/build.XXXXXX")
    trap 'rm -rf "$WORK"' EXIT
    unzip -q "$SRC_ZIP" -d "$WORK/src"
    cmake -S "$WORK/src" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$REPO_ROOT/cmake/mingw-w64-ucrt64.cmake" \
        -DCMAKE_INSTALL_PREFIX="$OUT" -DNCNN_SHARED_LIB=ON -DNCNN_VULKAN=ON \
        -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF \
        -DNCNN_BUILD_TESTS=OFF > "$WORK/configure.log" 2>&1 \
        || { tail -30 "$WORK/configure.log"; exit 1; }
    cmake --build "$WORK/build" -j"$(nproc)" > "$WORK/build.log" 2>&1 \
        || { tail -30 "$WORK/build.log"; exit 1; }
    rm -rf "$OUT"
    cmake --install "$WORK/build" > /dev/null
    echo "ncnn $NCNN_VERSION for Windows ready in $OUT"
    exit 0
fi

if [[ -f "$DEST/$NCNN_ASSET/lib/cmake/ncnn/ncnnConfig.cmake" ]]; then
    echo "ncnn $NCNN_VERSION already in $DEST/$NCNN_ASSET"
    exit 0
fi

mkdir -p "$DEST"
ZIP="$DEST/$NCNN_ASSET.zip"
if [[ ! -f "$ZIP" ]]; then
    echo "Downloading $URL"
    curl -fsSL --retry 3 -o "$ZIP.part" "$URL"
    mv "$ZIP.part" "$ZIP"
fi
echo "$NCNN_SHA256  $ZIP" | sha256sum -c -
rm -rf "${DEST:?}/$NCNN_ASSET"
unzip -q "$ZIP" -d "$DEST"
# The release zip stores the .so symlinks as plain files on some unzip
# versions; recreate them so the soname resolves.
LIB="$DEST/$NCNN_ASSET/lib"
REAL="$(cd "$LIB" && ls libncnn.so.1.* | head -1)"
ln -sf "$REAL" "$LIB/libncnn.so.1"
ln -sf libncnn.so.1 "$LIB/libncnn.so"
echo "ncnn $NCNN_VERSION ready in $DEST/$NCNN_ASSET"

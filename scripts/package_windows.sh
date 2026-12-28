#!/usr/bin/env bash
# The Windows build's package (scripts/package.sh --target windows): a clean
# Release build cross-compiled with every feature (docs/dev-environment.md,
# "The Windows build"), its tests under Wine, then one folder zipped ->
#   dist/windows/orbis-reframe-<version>-windows-x86_64.zip
#   dist/windows/orbis-reframe-<version>-windows-sources.tar
#     the copyleft DLLs' sources the release hosts: windows-sources.txt (the
#     list), MSYS2's source packages
#     (mingw-w64-<package>-<version>.src.tar.zst) and ffmpeg-<version>.tar.xz
#     (+ .asc)
#   dist/windows/SHA256SUMS   (the zip and the sources archive)
# the zip holding
#     orbis-reframe-<version>-windows-x86_64/
#       orbis-reframe.exe, the DLLs it loads, qt.conf, plugins/
#       share/orbis-reframe/           models, LUTs
#       share/doc/orbis-reframe/       licences, the manual
#       README.txt                     packaging/windows/README.txt
# followed by the cheap checks (--version under Wine, no build-machine paths,
# the data and licence files).
#
# The DLLs are found by walking the import tables from the program, Qt's
# plugins and ONNX Runtime (both loaded at run time) with objdump, in our
# FFmpeg's, ncnn's, the sysroot's and the compiler's folders, in that order;
# a DLL MinGW has an import library for is Windows' own and stays out. One
# found nowhere fails the package. Every DLL is mapped to the package and
# version it comes from (MSYS2's by the lock, the compiler runtime's by
# Debian's package), checked against the licence review
# (packaging/windows/licenses.tsv); each MSYS2 package brings its licence
# folder (share/doc/orbis-reframe/licenses/msys2/), and BUNDLED.txt lists
# every DLL with where it came from.
#
# Runs on the build machine with the Windows build's tools (g++-mingw-w64-ucrt64,
# nasm, wine, fonts-liberation, zip). Needs the same as package.sh otherwise.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"
BUILD_DIR="$REPO_ROOT/build-package/windows"
DIST_DIR="$REPO_ROOT/dist/windows"
TP="$REPO_ROOT/third_party"
# shellcheck source=package_checks.sh
. "$REPO_ROOT/scripts/package_checks.sh"
lock_target windows

project_version=$(sed -nE 's/^project\(orbis-reframe VERSION ([0-9.]+).*/\1/p' CMakeLists.txt)
version_header=$(mktemp)
trap 'rm -f "$version_header"' EXIT
cmake -DSOURCE_DIR="$REPO_ROOT" -DVERSION="$project_version" -DOUT="$version_header" \
    -P cmake/GitVersion.cmake
version=$(sed -nE 's/.*ORBIS_VERSION_STRING "([^"]+)".*/\1/p' "$version_header")
name="orbis-reframe-$version-windows-x86_64"
echo "== orbis-reframe $version (windows)"

# The libraries, fetched or built once and reused; the kept upstream
# notices match the licence review.
"$REPO_ROOT/scripts/windows_sysroot.py"
"$REPO_ROOT/scripts/upstream_notices.py" --check windows
"$REPO_ROOT/scripts/build_qt_host_tools.sh"
"$REPO_ROOT/scripts/build_ffmpeg.sh" --windows
"$REPO_ROOT/scripts/fetch_ncnn.sh" --windows
sysroot="$("$REPO_ROOT/scripts/windows_sysroot.py" --print-dir)/ucrt64"
ffmpeg="$("$REPO_ROOT/scripts/build_ffmpeg.sh" --windows --print-dir)/usr"
ncnn=$(echo "$TP"/ncnn/ncnn-*-windows-mingw)

rm -rf "$BUILD_DIR" "$DIST_DIR"
mkdir -p "$DIST_DIR"
PKG_CONFIG_PATH="$ffmpeg/lib/pkgconfig" cmake -B "$BUILD_DIR" -S "$REPO_ROOT" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$REPO_ROOT/cmake/mingw-w64-ucrt64.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DORBIS_SOURCE_TREE_FALLBACK=OFF \
    -DORBIS_REQUIRE_ALL_FEATURES=ON \
    -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$REPO_ROOT/=" \
    -DNCNN_ROOT="$ncnn" -DONNXRUNTIME_ROOT="$sysroot"
cmake --build "$BUILD_DIR" -j"$(nproc)"
QT_QPA_PLATFORM=offscreen ctest --test-dir "$BUILD_DIR" --output-on-failure --no-tests=error \
    -j"$(nproc)"

top="$BUILD_DIR/stage/$name"
cmake --install "$BUILD_DIR" --prefix "$top" --strip > /dev/null
cp packaging/windows/README.txt "$top/README.txt"
printf '[Paths]\nPlugins = plugins\n' > "$top/qt.conf"

# Qt's plugins: the Windows platform and style, and SVG for the icons.
plugins=(platforms/qwindows.dll styles/qmodernwindowsstyle.dll
         iconengines/qsvgicon.dll imageformats/qsvg.dll)
for p in "${plugins[@]}"; do
    mkdir -p "$top/plugins/$(dirname "$p")"
    cp "$sysroot/share/qt6/plugins/$p" "$top/plugins/$p"
done

# --- the DLLs
runtime_dirs=("$(dirname "$(x86_64-w64-mingw32ucrt-g++ -print-file-name=libstdc++-6.dll)")"
              "$(dirname "$(x86_64-w64-mingw32ucrt-g++ -print-file-name=libwinpthread-1.dll)")")
search=("$ffmpeg/bin" "$ncnn/bin" "$sysroot/bin" "${runtime_dirs[@]}")
mingw_lib=/usr/x86_64-w64-mingw32ucrt/lib
is_windows_dll() {
    local n=${1,,}
    [[ $n == api-ms-* || $n == ext-ms-* || -e "$mingw_lib/lib${n%.dll}.a" ]]
}
find_dll() {
    local d f
    for d in "${search[@]}"; do
        f=$(find "$d" -maxdepth 1 -iname "$1" -print -quit 2> /dev/null)
        [[ -n "$f" ]] && { echo "$f"; return 0; }
    done
    return 1
}
declare -A from=()
queue=("$top/orbis-reframe.exe")
for p in "${plugins[@]}"; do queue+=("$top/plugins/$p"); done
queue+=("$(find_dll onnxruntime.dll)") # loaded at run time (the voice modes)
missing=0
while [[ ${#queue[@]} -gt 0 ]]; do
    file=${queue[0]}
    queue=("${queue[@]:1}")
    base=$(basename "$file")
    if [[ "$file" != "$top"/* ]]; then
        [[ -n "${from[${base,,}]:-}" ]] && continue
        from[${base,,}]=$file
        cp "$file" "$top/$base"
    fi
    while read -r dll; do
        [[ -n "${from[${dll,,}]:-}" || -e "$top/$dll" ]] && continue
        is_windows_dll "$dll" && continue
        if found=$(find_dll "$dll"); then
            queue+=("$found")
        else
            echo "FAIL: $dll (needed by $base) not found" >&2
            missing=1
        fi
    done < <(x86_64-w64-mingw32ucrt-objdump -p "$file" | sed -nE 's/^\s*DLL Name: (.*)$/\1/p')
done
[[ "$missing" -eq 0 ]] || exit 1
# Debian's runtime DLLs and our ncnn come with their symbols (libstdc++
# alone 29 MB); MSYS2's are stripped already.
x86_64-w64-mingw32ucrt-strip --strip-unneeded "$top"/*.dll

# --- licences: every bundled DLL mapped to the package and version it comes
# from, checked against the licence review (packaging/windows/licenses.tsv);
# each package's licence texts; BUNDLED.txt lists the DLLs.
licenses="$top/share/doc/orbis-reframe/licenses"
mkdir -p "$licenses/msys2" "$licenses/ffmpeg" "$licenses/mingw-w64"
cp "$ffmpeg"/share/doc/ffmpeg/* "$licenses/ffmpeg/"
cp /usr/share/doc/gcc-mingw-w64-base/copyright "$licenses/mingw-w64/gcc-runtime-copyright"
cp /usr/share/doc/mingw-w64-common/copyright "$licenses/mingw-w64/mingw-w64-copyright"
ffmpeg_version=$("$REPO_ROOT/scripts/build_ffmpeg.sh" --print-version)
ncnn_version=$(basename "$ncnn")
ncnn_version=${ncnn_version#ncnn-}
ncnn_version=${ncnn_version%-windows-mingw}
# The upstream part of a version: without MSYS2's pkgrel or Debian's revision.
upstream() { if [[ "$1" == *-* ]]; then echo "${1%-*}"; else echo "$1"; fi; }
# Which MSYS2 package file each DLL is from, by lock row (two versions of a
# package can both be bundled), and each package's licence files: those
# under share/licenses/, or named so elsewhere (ICU keeps its in share/icu/).
declare -A owner=() pkglic=()
while read -r pkg ver file _; do
    [[ "$pkg" == \#* || -z "$pkg" ]] && continue
    while read -r f; do
        if [[ "$f" == ucrt64/bin/*.dll ]]; then
            owner[$(basename "${f,,}")]="$pkg $ver"
        elif [[ "$f" != */ && ( "$f" == ucrt64/share/licenses/* ||
                 "$(basename "${f^^}")" =~ ^(LICENSE|LICENCE|COPYING|NOTICE|COPYRIGHT) ) ]]; then
            pkglic[$pkg]+="$f"$'\n'
        fi
    done < <(tar --zstd -tf "$TP/windows/msys2/$file")
done < packaging/windows/msys2-packages.lock
# DLL <TAB> package <TAB> version <TAB> origin (msys2, debian, ours; built-in
# rows are added below).
manifest="$BUILD_DIR/bundled.tsv"
: > "$manifest"
for key in $(printf '%s\n' "${!from[@]}" | sort); do
    src=${from[$key]}
    dll=$(basename "$src")
    if [[ "$src" == "$ffmpeg"/* ]]; then
        printf '%s\tffmpeg\t%s\tours\n' "$dll" "$ffmpeg_version"
    elif [[ "$src" == "$ncnn"/* ]]; then
        printf '%s\tncnn\t%s\tours\n' "$dll" "$ncnn_version"
    elif [[ -n "${owner[$key]:-}" ]]; then
        read -r pkg ver <<< "${owner[$key]}"
        printf '%s\t%s\t%s\tmsys2\n' "$dll" "$pkg" "$ver"
    else
        # The compiler's runtime: Debian's package, by its source package.
        deb=$(dpkg -S "$(readlink -f "$src")" 2> /dev/null | sed -n '1s/:.*//p' || true)
        if [[ -z "$deb" ]]; then
            echo "FAIL: $dll: can't tell which package it comes from ($src)" >&2
            missing=1
            continue
        fi
        printf '%s\t%s\tdebian\n' "$dll" "$(dpkg-query -W -f '${source:Package}\t${source:Version}' "$deb")"
    fi
done >> "$manifest"
[[ "$missing" -eq 0 ]] || exit 1

# The review: a row for every package and upstream version bundled, and no
# row nothing bundled needs -- but a header-only library a bundled package
# was built with (its .BUILDINFO names the row's version), which goes into
# the manifest after the DLLs.
declare -A review=() used=() review_ver=() notices_of=()
while IFS=$'\t' read -r pkg ver _ offer notices _; do
    [[ -z "$pkg" || "$pkg" == \#* || "$pkg" == package ]] && continue
    review["$pkg $(upstream "$ver")"]=$offer
    review_ver["$pkg $(upstream "$ver")"]=$ver
    notices_of[$pkg]=$notices
done < packaging/windows/licenses.tsv
lic_fail=0
while IFS=$'\t' read -r dll pkg ver _; do
    k="$pkg $(upstream "$ver")"
    if [[ -z "${review[$k]:-}" ]]; then
        echo "FAIL: $dll: $pkg $ver isn't in packaging/windows/licenses.tsv (review it)" >&2
        lic_fail=1
    fi
    used[$k]=$ver
done < "$manifest"
bundled_msys2=$(awk -F'\t' '$4 == "msys2" {print $2}' "$manifest" | sort -u)
while read -r pkg uver; do
    k="$pkg $uver"
    [[ -n "${used[$k]:-}" ]] && continue
    ver=${review_ver[$k]}
    hosts=$(comm -12 <(echo "$bundled_msys2") \
        <("$REPO_ROOT/scripts/windows_sysroot.py" --built-into "$pkg" "$ver" | sort -u) | paste -sd, -)
    [[ -n "$hosts" ]] || continue
    printf '(built into %s)\t%s\t%s\tbuilt-in\n' "$hosts" "$pkg" "$ver" >> "$manifest"
    used[$k]=$ver
done < <(printf '%s\n' "${!review[@]}" | sort)
for k in "${!review[@]}"; do
    [[ -n "${used[$k]:-}" ]] \
        || { echo "FAIL: $k is in packaging/windows/licenses.tsv but nothing bundled comes from it" >&2; lic_fail=1; }
done
[[ "$lic_fail" -eq 0 ]] \
    || { echo "== the zip and its licence review (packaging/windows/licenses.tsv) differ" >&2; exit 1; }

# Each MSYS2 package's licence texts.
for pkg in $(awk -F'\t' '$4 == "msys2" { print $2 }' "$manifest" | sort -u); do
    if [[ -z "${pkglic[$pkg]:-}" ]]; then
        echo "FAIL: MSYS2 package $pkg has no licence file" >&2
        missing=1
    fi
    while read -r f; do
        [[ -z "$f" ]] && continue
        rel=${f#ucrt64/share/licenses/}
        rel=${rel#ucrt64/}
        mkdir -p "$licenses/msys2/$pkg/$(dirname "$rel")"
        cp "$sysroot/${f#ucrt64/}" "$licenses/msys2/$pkg/$rel"
    done <<< "${pkglic[$pkg]:-}"
done
# The upstream licence files MSYS2's packages don't install (the review's
# `notices`, kept in packaging/windows/notices/, checked against their
# checksums).
notices_dir="$REPO_ROOT/packaging/windows/notices"
while IFS=$'\t' read -r _ pkg ver origin; do
    [[ "$origin" == msys2 || "$origin" == built-in ]] || continue
    [[ "${notices_of[$pkg]}" != - && ! -d "$licenses/msys2/$pkg/upstream" ]] || continue
    want=${review_ver["$pkg $(upstream "$ver")"]}
    kept=$(awk -F'\t' -v p="$pkg" '$1 == p {print $2}' "$notices_dir/SOURCES.tsv" | sort -u)
    if [[ "$kept" != "$want" ]]; then
        echo "FAIL: packaging/windows/notices/$pkg is of '$kept', the review of $want (scripts/upstream_notices.py --update windows $pkg)" >&2
        missing=1
        continue
    fi
    awk -F'\t' -v p="$pkg" '$1 == p {print $6 "  " $5}' "$notices_dir/SOURCES.tsv" \
        | (cd "$notices_dir/$pkg" && sha256sum -c --quiet -) \
        || { echo "FAIL: packaging/windows/notices/$pkg doesn't match its SOURCES.tsv" >&2; missing=1; continue; }
    mkdir -p "$licenses/msys2/$pkg"
    cp -r "$notices_dir/$pkg" "$licenses/msys2/$pkg/upstream"
done < "$manifest"
[[ "$missing" -eq 0 ]] || exit 1
{
    echo "The DLLs in this folder and where each comes from, with where its"
    echo "licence texts are."
    echo
    while IFS=$'\t' read -r dll pkg ver origin; do
        case "$origin:$pkg" in
            ours:ffmpeg) echo "$dll  FFmpeg $ver, built from source (licenses/ffmpeg/)" ;;
            ours:ncnn) echo "$dll  ncnn $ver, built from source, glslang built in (licenses/ncnn-LICENSE.txt, ncnn-glslang-LICENSE.txt)" ;;
            msys2:*) echo "$dll  MSYS2 mingw-w64-ucrt-x86_64-$pkg $ver (licenses/msys2/$pkg/)" ;;
            debian:*) echo "$dll  Debian $pkg $ver, the MinGW-w64 runtime (licenses/mingw-w64/)" ;;
            built-in:*) echo "$pkg $ver: header-only, $dll (licenses/msys2/$pkg/)" ;;
        esac
    done < "$manifest"
} > "$licenses/BUNDLED.txt"

# --- the source of every copyleft component (the review's `hosted` and
# `snapshot` rows): MSYS2's source packages, signature-checked, and our
# FFmpeg's tarball go into the sources archive next to the zip, for the
# release to host; Debian's runtime is linked by exact version on
# snapshot.debian.org (checked here). The list goes into the zip and into
# that archive.
# shellcheck source=snapshot_debian.sh
. "$REPO_ROOT/scripts/snapshot_debian.sh"
snapshot_url() { echo "https://snapshot.debian.org/package/$1/${2//:/%3A}/"; }
ffmpeg_tarball="$(dirname "$(dirname "$ffmpeg")")/ffmpeg-$ffmpeg_version.tar.xz"
[[ -f "$ffmpeg_tarball" && -f "$ffmpeg_tarball.asc" ]] || { echo "FAIL: no $ffmpeg_tarball (+ .asc)" >&2; exit 1; }
declare -A offer_of=()
while IFS=$'\t' read -r pkg ver _ offer _; do
    [[ -z "$pkg" || "$pkg" == \#* || "$pkg" == package ]] && continue
    offer_of["$pkg $(upstream "$ver")"]=$offer
done < packaging/windows/licenses.tsv
hosted=()   # "package version file"
debian=()   # "source package version"
while IFS=$'\t' read -r pkg ver origin; do
    case "${offer_of["$pkg $(upstream "$ver")"]}:$origin" in
        hosted:msys2 | hosted:built-in)
            hosted+=("$pkg $ver $("$REPO_ROOT/scripts/windows_sysroot.py" --source "$pkg" "$ver")") ;;
        hosted:ours)
            [[ "$pkg" == ffmpeg ]] || { echo "FAIL: no source to host for our $pkg" >&2; exit 1; }
            hosted+=("$pkg $ver $ffmpeg_tarball") ;;
        snapshot:debian)
            debian+=("$pkg $ver") ;;
        no:*) ;;
        *) echo "FAIL: $pkg $ver ($origin): offer '${offer_of["$pkg $(upstream "$ver")"]}' doesn't fit" >&2; exit 1 ;;
    esac
done < <(cut -f2- "$manifest" | sort -u)
# Debian's runtime is built from GCC's own source package as well, which its
# binary package names (Built-Using).
for d in "${debian[@]}"; do
    read -r pkg _ <<< "$d"
    for bin in $(dpkg-query -W -f '${source:Package} ${Package}\n' | awk -v p="$pkg" '$1 == p { print $2 }'); do
        dpkg-query -W -f '${Built-Using}\n' "$bin" 2> /dev/null
    done
done | tr ',' '\n' | sed -nE 's/^ *([^ ]+) \(= ([^)]+)\).*/\1 \2/p' | sort -u > "$BUILD_DIR/built-using.txt"
while read -r pkg ver; do debian+=("$pkg $ver"); done < "$BUILD_DIR/built-using.txt"

sources_txt="$BUILD_DIR/windows-sources.txt"
{
    echo "Source code for orbis-reframe $version's Windows build"
    echo "($name.zip)"
    echo
    echo "orbis-reframe itself: orbis-reframe-$version-source.tar.xz, on the same"
    echo "release at https://github.com/Schabo/orbis-reframe/releases."
    echo
    echo "The DLLs it bundles under a copyleft licence (GPL, LGPL), with the"
    echo "source of the exact versions bundled. In"
    echo "orbis-reframe-$version-windows-sources.tar, on the same release:"
    echo
    for h in "${hosted[@]}"; do
        read -r pkg ver file <<< "$h"
        printf '  %-16s %-14s %s\n' "$pkg" "$ver" "$(basename "$file")"
    done
    echo
    echo "  (MSYS2's source packages hold the PKGBUILD, MSYS2's patches and the"
    echo "  upstream tarballs; FFmpeg's is the release tarball with FFmpeg's"
    echo "  signature, configured as licenses/ffmpeg/configure.txt says.)"
    echo
    echo "The MinGW-w64 runtime (libstdc++, libgcc_s, libgomp), from Debian's"
    echo "cross compiler, on snapshot.debian.org:"
    echo
    for d in "${debian[@]}"; do
        read -r pkg ver <<< "$d"
        printf '  %-16s %-14s %s\n' "$pkg" "$ver" "$(snapshot_url "$pkg" "$ver")"
    done
    echo
    echo "Every other bundled DLL is under a permissive licence. The licence"
    echo "texts of all of them are in the zip, in"
    echo "  share/doc/orbis-reframe/licenses/"
    echo "and"
    echo "  share/doc/orbis-reframe/licenses/BUNDLED.txt"
    echo "lists which DLL comes from which package."
} > "$sources_txt"
cp "$sources_txt" "$licenses/windows-sources.txt"

echo "== checking the snapshot.debian.org links"
for d in "${debian[@]}"; do
    read -r pkg ver <<< "$d"
    missing_msg="snapshot.debian.org has no $pkg $ver (imported every few hours)"
    rc=0
    snapshot_fetch "https://snapshot.debian.org/mr/package/$pkg/${ver//:/%3A}/srcfiles?fileinfo=1" \
        "$BUILD_DIR/snapshot-srcfiles.json" || rc=$?
    (( rc == 2 )) && { echo "FAIL: can't check $pkg $ver: snapshot.debian.org is unreachable; try again later" >&2; exit 1; }
    (( rc == 0 )) && grep -qF "\"name\":\"${pkg}_${ver#*:}.dsc\"" "$BUILD_DIR/snapshot-srcfiles.json" \
        || { echo "FAIL: $missing_msg" >&2; exit 1; }
done

(cd "$BUILD_DIR/stage" && zip -q -r -9 "$DIST_DIR/$name.zip" "$name")
# The sources this release hosts, with their list, in one archive beside the
# zip.
hosted_files=()
for h in "${hosted[@]}"; do
    read -r _ _ file <<< "$h"
    hosted_files+=("$file")
    [[ "$file" != "$ffmpeg_tarball" ]] || hosted_files+=("$file.asc")
done
sources_tar="$DIST_DIR/orbis-reframe-$version-windows-sources.tar"
make_sources_tar "$(basename "$sources_tar" .tar)" "$sources_txt" "${hosted_files[@]}"
(cd "$DIST_DIR" && sha256sum -- "$name.zip" "$(basename "$sources_tar")" > SHA256SUMS)

# --- cheap checks, on the unpacked zip
echo "== checks"
check="$BUILD_DIR/check"
mkdir -p "$check"
unzip -q "$DIST_DIR/$name.zip" -d "$check"
dir="$check/$name"
fail=0
# Wine itself, not scripts/wine_run.sh: with no build folders on its DLL
# path, so the program runs from what the zip holds.
reported=$(WINEPREFIX="$TP/windows/wineprefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" \
    wine "$dir/orbis-reframe.exe" --version | tr -d '\r')
[[ "$reported" == "orbis-reframe $version" ]] \
    || { echo "FAIL: --version says '$reported', expected $version" >&2; fail=1; }
"$REPO_ROOT/scripts/third_party_tables.sh" --check || fail=1
for needle in "$REPO_ROOT" "$HOME"; do
    hits=$(grep -rlF "$needle" "$dir" || true)
    [[ -z "$hits" ]] || { echo "FAIL: '$needle' found in:" >&2; echo "$hits" >&2; fail=1; }
done
for f in share/orbis-reframe/models/deepfilternet3/enc.onnx \
         share/orbis-reframe/models/vittrack/vittrack.onnx \
         share/orbis-reframe/models/plates/yolo_v9_s_608_license_plates_heads.ncnn.param \
         "share/orbis-reframe/luts/HLG to Rec.709.cube" share/doc/orbis-reframe/LICENSE \
         share/doc/orbis-reframe/THIRD_PARTY.md share/doc/orbis-reframe/licenses/BUNDLED.txt \
         share/doc/orbis-reframe/licenses/windows-sources.txt \
         plugins/platforms/qwindows.dll onnxruntime.dll avcodec-63.dll libncnn.dll; do
    [[ -e "$dir/$f" ]] || { echo "FAIL: $f missing" >&2; fail=1; }
done
cmp -s "$dir/share/doc/orbis-reframe/licenses/windows-sources.txt" "$sources_txt" \
    || { echo "FAIL: the sources list isn't in the zip" >&2; fail=1; }
check_sources_tar "$sources_tar" "$sources_txt" "${hosted_files[@]##*/}" || fail=1
if [[ "$fail" -ne 0 ]]; then
    echo "== package checks failed" >&2
    exit 1
fi
echo "== done"
ls -l "$DIST_DIR"

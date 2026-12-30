#!/usr/bin/env bash
# Tests of the packaging scripts' own decisions, on scratch copies of them
# with stand-ins for the tools that build, download or unpack: nothing is
# built, no network, no container. Run by ctest (release_scripts_test).
#   - scripts/targets.sh, package.sh: which system is which target, and when
#     a target is built in its container;
#   - package.sh: files git doesn't have aren't packaged;
#   - package.sh: one run per target at a time;
#   - package_checks.sh: the install guide's packages are the .deb's;
#   - fetch_ncnn.sh: an unpacking cut short isn't taken for a finished one;
#   - build_ffmpeg.sh: a build kept from another folder is used where it is;
#   - fetch_release.sh: dist/ is replaced as a whole or not at all.
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
failures=0
check() { # WHAT COMMAND...
    local what=$1
    shift
    "$@" || { echo "FAIL  $what" >&2; failures=$((failures + 1)); }
}
has() { grep -qF -- "$2" "$1" || { sed 's/^/      | /' "$1" >&2; return 1; }; }
hasnt() { ! grep -qF -- "$2" "$1" || { sed 's/^/      | /' "$1" >&2; return 1; }; }
absent() { [[ ! -e $1 ]]; }
# stand_in NAME: the script on stdin as the command NAME.
mkdir "$WORK/bin"
stand_in() {
    { echo '#!/usr/bin/env bash'; cat; } > "$WORK/bin/$1"
    chmod +x "$WORK/bin/$1"
}
# For the stand-ins, under a name none of the scripts uses.
export SCRIPTS_TEST=$WORK PATH="$WORK/bin:$PATH"
# Neither the user's git settings nor a hook's repository.
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
# Nor the settings of a package.sh that runs this as part of ctest.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE NCNN_ROOT ORBIS_PACKAGE_LOCKED

# --- targets and package.sh
declare -A OS=(
    [debian-testing]='ID=debian\nVERSION_CODENAME=forky\n'
    [debian-13]='ID=debian\nVERSION_ID="13"\n'
    [ubuntu-26.04]='ID=ubuntu\nVERSION_ID="26.04"\n'
    [fedora-44]='ID=fedora\nVERSION_ID=44\n'
    [arch]='ID=arch\n'
)
tree="$WORK/tree"
mkdir -p "$tree/resources/luts" "$tree/docs/manual" "$tree/cmake"
cp -r "$REPO_ROOT/scripts" "$tree/"
echo 'project(orbis-reframe VERSION 1.2.3' > "$tree/CMakeLists.txt"
echo '*.cube.bak' > "$tree/.gitignore"
echo lut > "$tree/resources/luts/ours.cube"
echo page > "$tree/docs/manual/README.md"
# The system the scripts see is $WORK/os-release.
sed -i "s|/etc/os-release|$WORK/os-release|g" "$tree/scripts/targets.sh"
git -C "$tree" init -q
git -C "$tree" add -A
git -C "$tree" -c user.name=t -c user.email=t@example.invalid commit -qm tree
stand_in podman <<< 'echo "container: $*"'
# The version, then the native build's configure, which goes no further.
stand_in cmake <<'SH'
for a in "$@"; do
    [[ $a != -DOUT=* ]] || { echo '#define ORBIS_VERSION_STRING "1.2.3"' > "${a#-DOUT=}"; exit 0; }
done
echo "native build: $*"
for ((i = 0; i < 100; i++)); do [[ -e $SCRIPTS_TEST/hold ]] && sleep 0.1; done
exit 9
SH

package() { # OS ARGS...: package.sh there, its output in $WORK/out
    printf "${OS[$1]}" > "$WORK/os-release"
    shift
    "$tree/scripts/package.sh" "$@" > "$WORK/out" 2>&1
}
for os in debian-testing debian-13 ubuntu-26.04; do
    package "$os"
    check "$os builds its own packages" has "$WORK/out" "native build"
    package "$os" --target "$os"
    check "$os, named, too" has "$WORK/out" "native build"
    # Also where an ncnn is installed, which CMake would take first.
    check "$os: with the fetched ncnn" has "$WORK/out" "-DNCNN_ROOT=$tree/third_party/ncnn/ncnn-"
done
NCNN_ROOT=/our/ncnn package debian-testing
check "NCNN_ROOT's ncnn when it's set" has "$WORK/out" "-DNCNN_ROOT=/our/ncnn"
for os in fedora-44 arch debian-13; do
    package "$os" --target debian-testing
    check "debian-testing on $os: in its container" has "$WORK/out" "container: run"
    check "debian-testing on $os: not built here" hasnt "$WORK/out" "native build"
done
for os in fedora-44 arch; do
    package "$os"
    check "$os isn't a target: refused" test $? -eq 1
    check "$os isn't a target: named" has "$WORK/out" "$os"
    check "$os isn't a target: nothing built" hasnt "$WORK/out" "native build"
done

# Untracked and ignored files where the install takes whole folders.
for file in resources/luts/theirs.cube resources/luts/theirs.cube.bak docs/manual/draft.md; do
    echo x > "$tree/$file"
    package debian-testing
    check "$file: refused" hasnt "$WORK/out" "native build"
    check "$file: named" has "$WORK/out" "$file"
    package fedora-44 --target debian-13
    check "$file: refused before the container" hasnt "$WORK/out" "container: run"
    package debian-testing --allow-dirty
    check "$file: packaged with --allow-dirty" has "$WORK/out" "native build"
    check "$file: which says so" has "$WORK/out" "$file"
    rm "$tree/$file"
done
echo x > "$tree/notes.txt" # not in the packages
package debian-testing
check "an untracked file elsewhere is no matter" has "$WORK/out" "native build"

# A second run while one is building. (package() writes $WORK/out.)
touch "$WORK/hold"
"$tree/scripts/package.sh" > "$WORK/first" 2>&1 &
for ((i = 0; i < 100; i++)); do grep -q "native build" "$WORK/first" && break; sleep 0.1; done
touch "$tree/dist/debian-testing/the first's"
package debian-testing
check "a second run for the target: refused" test $? -eq 1
check "a second run for the target: says why" has "$WORK/out" "already being packaged"
check "a second run for the target: the first's files stay" test -e "$tree/dist/debian-testing/the first's"
package debian-testing --target debian-13
check "another target beside it" has "$WORK/out" "container: run"
check "the container's run knows the target is locked" has "$WORK/out" "ORBIS_PACKAGE_LOCKED=debian-13"
rm "$WORK/hold"
ORBIS_PACKAGE_LOCKED=debian-testing package debian-testing
check "as package.sh in the container, under the first's lock" has "$WORK/out" "native build"
wait
package debian-testing
check "after the first run has ended" has "$WORK/out" "native build"

# --- package_checks.sh: the install guide's packages against the .deb's.
cat > "$tree/docs/manual/getting-started.md" <<'MD'
On Debian Testing, not this one:
sudo apt install decoy
### Option B: the tarball
On Debian 13, use this command:
```sh
sudo apt install \
    libpulse0 libva2 \
    libonnxruntime1.21
```
On Debian Testing, use this command:
```sh
sudo apt install \
    libpulse0 libva2 \
    libonnxruntime1.23
```
MD
guide() { # TARGET DEPENDS
    (REPO_ROOT=$tree; . "$tree/scripts/targets.sh"; . "$tree/scripts/package_checks.sh"
        check_guide_packages "$@") > "$WORK/out" 2>&1
}
guide debian-testing "libva2 (>= 2.2.0), libonnxruntime1.23, libc6 (>= 2.43), libstdc++6 (>= 14)"
check "guide: the .deb's packages" test $? -eq 0
guide debian-13 "libva2 (>= 2.2.0), libonnxruntime1.21, libc6 (>= 2.38)"
check "guide: each target's own" test $? -eq 0
guide debian-testing "libva2 (>= 2.2.0), libonnxruntime1.32, libc6 (>= 2.43)"
check "guide: a library renamed since: fails" test $? -ne 0
check "guide: ... names the old one" has "$WORK/out" "libonnxruntime1.23"
check "guide: ... and the new one" has "$WORK/out" "libonnxruntime1.32"
guide ubuntu-26.04 "libva2"
check "guide: a target it doesn't have: fails" test $? -ne 0

# --- fetch_ncnn.sh
ncnn="$WORK/ncnn"
mkdir -p "$ncnn/scripts"
echo zip > "$WORK/zip"
sha=$(sha256sum < "$WORK/zip" | cut -d' ' -f1)
sed "s/^NCNN_SHA256=.*/NCNN_SHA256=$sha/" "$REPO_ROOT/scripts/fetch_ncnn.sh" > "$ncnn/scripts/fetch_ncnn.sh"
chmod +x "$ncnn/scripts/fetch_ncnn.sh"
stand_in curl <<'SH'
while [[ $# -gt 0 ]]; do [[ $1 == -o ]] && out=$2; shift; done
cp "$SCRIPTS_TEST/zip" "$out"
SH
# The zip's order: the CMake config before the headers and libraries.
stand_in unzip <<'SH'
while [[ $# -gt 0 ]]; do case $1 in *.zip) zip=$1 ;; -d) to=$2 ;; esac; shift; done
top="$to/$(basename "$zip" .zip)"
mkdir -p "$top/lib/cmake/ncnn"
echo config > "$top/lib/cmake/ncnn/ncnnConfig.cmake"
[[ ! -e $SCRIPTS_TEST/cut ]] || exit 1
sleep 0.2
mkdir -p "$top/include/ncnn"
echo header > "$top/include/ncnn/net.h"
echo library > "$top/lib/libncnn.so.1.0.20261020"
echo libncnn.so.1.0.20261020 > "$top/lib/libncnn.so.1" # as some unzips do
SH
top="$ncnn/third_party/ncnn/$(sed -nE 's/^NCNN_VERSION=//p' "$ncnn/scripts/fetch_ncnn.sh" \
    | sed 's/.*/ncnn-&-ubuntu-2404-shared/')"
fetch_ncnn() { "$ncnn/scripts/fetch_ncnn.sh" > "$WORK/out" 2>&1; }
whole() {
    [[ -f $top/lib/cmake/ncnn/ncnnConfig.cmake && -f $top/include/ncnn/net.h \
        && $(cat "$top/lib/libncnn.so") == library && $(cat "$top/lib/libncnn.so.1") == library ]]
}
touch "$WORK/cut"
fetch_ncnn
check "ncnn: an unpacking cut short fails" test $? -ne 0
rm "$WORK/cut"
fetch_ncnn
check "ncnn: the next run unpacks it whole" whole
fetch_ncnn
check "ncnn: once there, it's kept" has "$WORK/out" "already in"
# As an older version of the script could leave it.
rm -rf "$top/include"
fetch_ncnn
check "ncnn: a copy with parts missing is unpacked again" whole
rm -rf "$ncnn/third_party"
fetch_ncnn & "$ncnn/scripts/fetch_ncnn.sh" > "$WORK/out2" 2>&1
check "ncnn: two at once, the second" test $? -eq 0
wait $!
check "ncnn: two at once, the first" test $? -eq 0
check "ncnn: two at once leave it whole" whole
check "ncnn: nothing left over" test -z "$(find "$ncnn/third_party/ncnn" -maxdepth 1 -name '*.??????' -type d)"

# --- build_ffmpeg.sh: a finished build whose .pc files name the folder it was
# built in, as an older version of the script left them, in a moved checkout.
mkdir -p "$WORK/ffmpeg/scripts"
cp "$REPO_ROOT/scripts/build_ffmpeg.sh" "$WORK/ffmpeg/scripts/"
built=$("$WORK/ffmpeg/scripts/build_ffmpeg.sh" --print-dir)
mkdir -p "$built/usr/lib/pkgconfig" "$built/usr/share/doc/ffmpeg"
printf '%s\n' 'prefix=/old/usr' 'exec_prefix=${prefix}' 'libdir=/old/usr/lib' 'includedir=/old/usr/include' '' \
    'Name: libavutil' 'Description: test' 'Version: 1' 'Libs: -L${libdir} -lavutil' 'Cflags: -I${includedir}' \
    > "$built/usr/lib/pkgconfig/libavutil.pc"
eval "$(sed -n '/^CONFIGURE_FLAGS=(/,/^)/p' "$REPO_ROOT/scripts/build_ffmpeg.sh")"
echo "${CONFIGURE_FLAGS[*]}" > "$built/usr/share/doc/ffmpeg/configure.txt"
touch "$built/usr/share/doc/ffmpeg/NOTICES.txt"
"$WORK/ffmpeg/scripts/build_ffmpeg.sh" > "$WORK/out" 2>&1
check "ffmpeg: a finished build is kept" has "$WORK/out" "already built"
folder_of() { # VARIABLE: libavutil.pc's, its path resolved
    realpath -m "$(PKG_CONFIG_LIBDIR="$built/usr/lib/pkgconfig" pkg-config --variable="$1" libavutil)"
}
check "ffmpeg: its headers here" test "$(folder_of includedir)" = "$built/usr/include"
check "ffmpeg: its libraries here" test "$(folder_of libdir)" = "$built/usr/lib"
mv "$WORK/ffmpeg" "$WORK/moved"
built="$WORK/moved${built#"$WORK/ffmpeg"}"
check "ffmpeg: moved, where it is then" test "$(folder_of includedir)" = "$built/usr/include"

# --- fetch_release.sh
release="$WORK/release" # what is on GitHub
rel="$WORK/rel"
mkdir -p "$release" "$rel/scripts"
cp "$REPO_ROOT/scripts/fetch_release.sh" "$REPO_ROOT/scripts/targets.sh" "$rel/scripts/"
stand_in gh <<'SH'
while [[ $# -gt 0 ]]; do [[ $1 == --dir ]] && out=$2; shift; done
cp "$SCRIPTS_TEST/release/"* "$out/"
SH
make_release() {
    local v=1.2.3 f
    rm -f "$release"/*
    for f in "orbis-reframe_$v"{,.deb13,.ubuntu26.04}_amd64.deb \
        "orbis-reframe-$v"-{debian-testing,debian-13,ubuntu-26.04}-x86_64.tar.xz orbis-reframe-$v-source.tar.xz \
        orbis-reframe-$v-x86_64.AppImage orbis-reframe-$v-appimage-sources.tar \
        orbis-reframe-$v-windows-x86_64.zip orbis-reframe-$v-windows-sources.tar; do
        echo "new $f" > "$release/$f"
    done
    (cd "$release" && sha256sum -- * > "$WORK/sums" && mv "$WORK/sums" SHA256SUMS)
    echo zsync > "$release/orbis-reframe-$v-x86_64.AppImage.zsync"
}
before() { # the files of the release tested before
    local t
    rm -rf "$rel/dist"
    for t in debian-testing debian-13 ubuntu-26.04 appimage windows; do
        mkdir -p "$rel/dist/$t"
        echo old > "$rel/dist/$t/old"
    done
}
untouched() { [[ $(cd "$rel/dist" && find . -mindepth 1 | sort | tr '\n' ' ') == "$(
    printf './%s ./%s/old ' appimage appimage debian-13 debian-13 debian-testing debian-testing \
        ubuntu-26.04 ubuntu-26.04 windows windows)" ]]; }
fetch_release() { "$rel/scripts/fetch_release.sh" v1.2.3 > "$WORK/out" 2>&1; }
make_release
before
fetch_release
check "release: fetched" test $? -eq 0
for t in debian-testing debian-13 ubuntu-26.04 appimage windows; do
    check "release: $t replaced" absent "$rel/dist/$t/old"
    check "release: $t's checksums" sh -c "cd '$rel/dist/$t' && sha256sum -c --quiet SHA256SUMS"
done
check "release: the AppImage runs" test -x "$rel/dist/appimage/orbis-reframe-1.2.3-x86_64.AppImage"
check "release: nothing left over" test "$(ls -A "$rel/dist" | wc -l)" -eq 5
for gone in orbis-reframe_1.2.3.deb13_amd64.deb orbis-reframe-1.2.3-x86_64.AppImage.zsync \
    orbis-reframe-1.2.3-windows-sources.tar SHA256SUMS; do
    make_release
    before
    rm "$release/$gone"
    fetch_release
    check "release without $gone: fails" test $? -ne 0
    check "release without $gone: names it" has "$WORK/out" "$gone"
    check "release without $gone: dist/ as it was" untouched
done
make_release
before
echo damaged > "$release/orbis-reframe-1.2.3-windows-x86_64.zip"
fetch_release
check "release with a damaged file: fails" test $? -ne 0
check "release with a damaged file: dist/ as it was" untouched

[[ $failures -eq 0 ]] && echo "all passed" || { echo "$failures failure(s)" >&2; exit 1; }

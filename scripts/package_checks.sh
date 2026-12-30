# What the release packages' scripts share, sourced by scripts/package.sh,
# scripts/package_appimage.sh and scripts/package_windows.sh: the checks on
# an installed tree (the unpacked tarball, the unpacked AppImage's usr/; both
# hold the install layout of docs/dev-environment.md under the folder given)
# and the archive of the sources a release hosts, and the lock on a target.

# lock_target TARGET: one packaging run per target at a time: each starts by
# deleting the target's build and dist/ folders. Exits when another run is at
# it. The lock goes with the process that took it, however that ends. A script
# this one starts, in a container too, is told by ORBIS_PACKAGE_LOCKED that
# it's taken. Needs REPO_ROOT; uses file descriptor 9.
lock_target() {
    [[ "${ORBIS_PACKAGE_LOCKED:-}" != "$1" ]] || return 0
    mkdir -p "$REPO_ROOT/build-package"
    exec 9> "$REPO_ROOT/build-package/.$1.lock"
    flock -n 9 || { echo "$1 is already being packaged in $REPO_ROOT (another run of package.sh)" >&2; exit 1; }
    export ORBIS_PACKAGE_LOCKED=$1
}

# make_sources_tar NAME LIST FILE...: DIST_DIR/NAME.tar, one folder NAME/
# holding the sources list LIST and the source archives FILE it names: one
# file on the release for each package's hosted sources, instead of a file
# each. Plain tar, as what goes in is compressed already. Needs BUILD_DIR.
make_sources_tar() {
    local name=$1 list=$2 stage="$BUILD_DIR/sources-tar"
    shift 2
    rm -rf "$stage"
    mkdir -p "$stage/$name"
    cp "$list" "$@" "$stage/$name/"
    tar -cf "$DIST_DIR/$name.tar" --sort=name --owner=0 --group=0 --numeric-owner -C "$stage" "$name"
    rm -rf "$stage"
}

# check_sources_tar TAR LIST FILE...: TAR holds LIST, unchanged, and every
# FILE (base names). Prints a FAIL line for each problem; returns 1 if there
# was one.
check_sources_tar() {
    local tar=$1 list=$2 name bad=0 f
    shift 2
    name=$(basename "$tar" .tar)
    tar -xOf "$tar" "$name/$(basename "$list")" 2> /dev/null | cmp -s - "$list" \
        || { echo "FAIL: $(basename "$tar") doesn't hold the sources list $(basename "$list")" >&2; bad=1; }
    for f in "$@"; do
        tar -tf "$tar" "$name/$f" > /dev/null 2>&1 \
            || { echo "FAIL: $f (named in the sources list) isn't in $(basename "$tar")" >&2; bad=1; }
    done
    return "$bad"
}

# check_guide_packages TARGET DEPENDS: the install guide's packages for
# TARGET's tarball are those its .deb depends on (DEPENDS, the control
# field), so that a library whose package got a new name with its version
# doesn't leave the guide with one that's gone. Prints a FAIL line for each
# problem; returns 1 if there was one. Needs targets.sh.
check_guide_packages() {
    local target=$1 bad=0 p guide depends
    guide=$(guide_packages "$target")
    [[ -n "$guide" ]] \
        || { echo "FAIL: no apt line for $target in docs/manual/getting-started.md (option B)" >&2; return 1; }
    # Without versions, and the first of alternatives.
    depends=$(tr ',' '\n' <<< "$2" | awk 'NF {print $1}')
    for p in $guide; do
        # libpulse0: loaded when there's sound to play, so not a dependency.
        [[ $p == libpulse0 ]] || grep -qxF -- "$p" <<< "$depends" \
            || { echo "FAIL: getting-started.md has $p for $target, which the .deb doesn't depend on" >&2; bad=1; }
    done
    for p in $depends; do
        case $p in
            # On every system, or (objdetect) with libopencv-contrib410.
            libc6|libgcc-s1|libstdc++6|zlib1g|libopencv-objdetect*) continue ;;
        esac
        grep -qxF -- "$p" <<< "$guide" \
            || { echo "FAIL: getting-started.md doesn't have $p for $target, which the .deb depends on" >&2; bad=1; }
    done
    return "$bad"
}

# check_install_tree DIR: no build-machine paths, the models, the LUT, the
# licence texts, the desktop entry and the file types. Prints a FAIL line
# for each problem; returns 1 if there was one. Needs REPO_ROOT and HOME.
check_install_tree() {
    local top=$1 bad=0 needle hits m f glob mime_db

    for needle in "$REPO_ROOT" "$HOME"; do
        hits=$(grep -rlF "$needle" "$top" || true)
        [[ -z "$hits" ]] || { echo "FAIL: '$needle' found in:" >&2; echo "$hits" >&2; bad=1; }
    done

    for m in deepfilternet3/enc.onnx vittrack/vittrack.onnx \
             plates/yolo_v9_s_608_license_plates_heads.ncnn.param; do
        [[ -f "$top/share/orbis-reframe/models/$m" ]] || { echo "FAIL: model $m missing" >&2; bad=1; }
    done
    [[ -f "$top/share/orbis-reframe/luts/HLG to Rec.709.cube" ]] \
        || { echo "FAIL: the HLG to Rec.709 LUT is missing" >&2; bad=1; }

    # License texts (THIRD_PARTY.md).
    for f in doc/orbis-reframe/LICENSE doc/orbis-reframe/THIRD_PARTY.md \
             doc/orbis-reframe/LICENSE.lucide doc/orbis-reframe/licenses/ncnn-LICENSE.txt \
             doc/orbis-reframe/licenses/ncnn-glslang-LICENSE.txt \
             doc/orbis-reframe/licenses/nlohmann-json-LICENSE.MIT doc/orbis-reframe/licenses/miniaudio-LICENSE \
             doc/orbis-reframe/licenses/orbis-core-LICENSE-MIT \
             doc/orbis-reframe/licenses/orbis-core-LICENSE-APACHE \
             orbis-reframe/models/deepfilternet3/LICENSE-MIT orbis-reframe/models/deepfilternet3/LICENSE-APACHE \
             orbis-reframe/models/vittrack/LICENSE-APACHE orbis-reframe/models/plates/LICENSE-MIT; do
        [[ -f "$top/share/$f" ]] || { echo "FAIL: license file share/$f missing" >&2; bad=1; }
    done

    desktop-file-validate "$top/share/applications/orbis-reframe.desktop" || bad=1
    # The file types compile, and give .orp and .insv the types the desktop
    # entry names.
    mime_db=$(mktemp -d)
    mkdir "$mime_db/packages"
    cp "$top/share/mime/packages/orbis-reframe.xml" "$mime_db/packages/" 2>/dev/null \
        || { echo "FAIL: share/mime/packages/orbis-reframe.xml missing" >&2; bad=1; }
    if update-mime-database "$mime_db" 2>/dev/null; then
        for glob in application/x-orbis-reframe-project:\*.orp video/x-insta360-insv:\*.insv; do
            cut -d: -f2- "$mime_db/globs2" | grep -qxF "$glob" \
                || { echo "FAIL: no $glob in the file types" >&2; bad=1; }
            grep -q "^MimeType=.*${glob%%:*};" "$top/share/applications/orbis-reframe.desktop" \
                || { echo "FAIL: ${glob%%:*} not in the desktop entry's MimeType" >&2; bad=1; }
        done
    else
        echo "FAIL: the file types don't compile" >&2; bad=1
    fi
    rm -rf "$mime_db"

    return "$bad"
}

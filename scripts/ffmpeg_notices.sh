#!/usr/bin/env bash
# The notices of the files in an FFmpeg build that aren't under FFmpeg's own
# licence (scripts/build_ffmpeg.sh runs this after `make`, in the built
# source folder). FFmpeg's LICENSE.md says some files are under MIT / BSD-style
# licences without giving their texts, and those licences ask for their
# notice with the binary: each such file the build compiled or included
# (every object's dependency file, *.d), with the comment that carries its
# notice, word for word. A file whose opening comment names the GNU (Lesser)
# General Public License is FFmpeg's own licence and left out. Also
# nv-codec-headers' (MIT), whose headers come from the system and so aren't in
# the dependency files, when the build enables them: INCLUDE_DIR is the
# folder their ffnvcodec/ folder is in.
#
#   scripts/ffmpeg_notices.sh SOURCE_DIR OUTPUT [INCLUDE_DIR]
set -euo pipefail

[[ $# -eq 2 || $# -eq 3 ]] || { echo "Usage: $(basename "$0") SOURCE_DIR OUTPUT [INCLUDE_DIR]" >&2; exit 1; }
nv_include=${3:-}
src=$(cd "$1" && pwd)
out=$(realpath -m "$2")
cd "$src"
[[ -f ffbuild/config.mak ]] || { echo "$src isn't a configured FFmpeg source folder" >&2; exit 1; }

# Every file named in a dependency file: the build's sources and the headers
# they include from the source folder.
mapfile -t deps < <(find . -name '*.d' -print0 \
    | xargs -0 cat \
    | tr ' \\' '\n\n' \
    | sed -e 's/:$//' -e 's|^\./||' \
    | grep -vE '^$|\.o$' \
    | sort -u)
files=()
for f in "${deps[@]}"; do
    # ffbuild/ holds the build's own tools, which run on the build machine.
    [[ "$f" == /* || "$f" == ffbuild/* || ! -f "$f" ]] && continue
    files+=("$f")
done
# nv-codec-headers: FFmpeg includes them as <ffnvcodec/...> from the
# system's include folder, which -MMD leaves out.
if grep -qx 'CONFIG_FFNVCODEC=yes' ffbuild/config.mak; then
    nvdir="$nv_include/ffnvcodec"
    [[ -n "$nv_include" && -d "$nvdir" ]] \
        || { echo "The build enables ffnvcodec: give the folder its headers are in" >&2; exit 1; }
    for f in "$nvdir"/*.h; do files+=("$f"); done
fi

# The opening comment of a file: a /* ... */ block, or the run of ; / // / #
# comment lines it starts with.
notice() {
    awk '
        !started && /^[ \t]*$/ { next }
        !started {
            started = 1
            if ($0 ~ /\/\*/) style = "block"
            else if ($0 ~ /^[ \t]*;/) style = ";"
            else if ($0 ~ /^[ \t]*\/\//) style = "//"
            else if ($0 ~ /^[ \t]*#/) style = "#"
            else exit
        }
        style == "block" { print; if ($0 ~ /\*\//) exit; next }
        style == ";" && $0 !~ /^[ \t]*;/ { exit }
        style == "//" && $0 !~ /^[ \t]*\/\// { exit }
        style == "#" && $0 !~ /^[ \t]*#/ { exit }
        { print }
    ' "$1"
}

declare -A by_text=()
order=()
for f in "${files[@]}"; do
    text=$(notice "$f")
    grep -qiE 'General Public License|LGPL' <<< "$text" && continue
    grep -qiE 'copyright|permission|licen[cs]e|public domain' <<< "$text" || continue
    name=$f
    [[ "$f" == /* ]] && name="nv-codec-headers: ffnvcodec/$(basename "$f")"
    [[ -n "${by_text[$text]:-}" ]] || order+=("$text")
    by_text[$text]+="$name"$'\n'
done

{
    echo "Notices of the files in this FFmpeg build that aren't under FFmpeg's"
    echo "own licence (LICENSE.md, COPYING.LGPLv2.1): each file, then the"
    echo "notice it carries, as written in the file. Made by"
    echo "scripts/ffmpeg_notices.sh from the build's own list of the files it"
    echo "compiled and included."
    for text in "${order[@]}"; do
        echo
        echo "================================================================================"
        printf '%s' "${by_text[$text]}" | sed 's/^/File: /'
        echo "--------------------------------------------------------------------------------"
        printf '%s\n' "$text"
    done
} > "$out"
echo "$(basename "$out"): ${#order[@]} notices from $(printf '%s' "${by_text[@]}" | grep -c .) files"

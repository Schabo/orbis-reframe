#!/bin/bash
# The headless GPU tools on tests/release/smoke.orp's clip, 2 s from its
# trim-in: stitch, playback, view (with its 10-bit check), export (8- and
# 10-bit) and plate scan each have to run through. Used by the release dev
# test (dev_test.sh) and the GPU workflow (.github/workflows/gpu.yml); needs
# the NVIDIA GPU and the clip under /footage/.
#
# Usage: gpu_tools.sh BUILD_DIR OUT_DIR [SMOKE_ORP]
# Each tool's output goes to OUT_DIR/<tool>.log, what it writes to
# OUT_DIR/tools/, and "<tool>=<exit status>" is appended to
# OUT_DIR/results.txt. Exits non-zero if any tool failed.
#
# A tool still running after `limit` (15 min) is stopped, status 124: first
# gdb (if installed) writes every thread's stack to OUT_DIR/<tool>.stacks.log,
# then it gets SIGKILL. A hang inside the driver ignores a job's cancel and
# would otherwise hold the runner, and its stacks can only be read from
# inside the container it runs in.
set -uo pipefail

limit=900 # s; the slowest tool takes under 4 min with a cold shader cache

build=$(realpath "$1")
out=$(realpath -m "$2")
orp=${3:-$(dirname "${BASH_SOURCE[0]}")/smoke.orp}
mkdir -p "$out/tools"

clip=$(sed -nE 's/.*"source": "([^"]+)".*/\1/p' "$orp" | head -1)
t0=$(sed -nE 's/.*"trimInMs": ([0-9]+).*/\1/p' "$orp" | head -1)
t1=$((t0 + 2000))
[[ -f $clip ]] || { echo "test clip missing: $clip" >&2; exit 1; }

failed=0
# step NAME CMD...: run CMD in OUT_DIR/tools with its output in NAME.log.
step() {
    local name=$1 status pid waited=0
    shift
    # Its own process group, so a stop takes anything it started too.
    (cd "$out/tools" && exec setsid "$@") > "$out/$name.log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2> /dev/null && ((waited < limit)); do
        sleep 1
        ((++waited))
    done
    if kill -0 "$pid" 2> /dev/null; then
        if command -v gdb > /dev/null; then
            timeout 120 gdb -p "$pid" -batch -ex "info threads" -ex "thread apply all bt" \
                > "$out/$name.stacks.log" 2>&1
        else
            echo "gdb not installed: no stacks" > "$out/$name.stacks.log"
        fi
        kill -KILL -- "-$pid" 2> /dev/null
        wait "$pid" 2> /dev/null
        echo "gpu_tools.sh: $name still running after $limit s; stopped (stacks in $name.stacks.log)" \
            >> "$out/$name.log"
        status=124
    else
        wait "$pid"
        status=$?
    fi
    echo "$name=$status" | tee -a "$out/results.txt"
    [[ $status -eq 0 ]] || failed=1
}

step stitch_source_smoke "$build/stitch_source_smoke" "$clip" "$t0" "$t1"
step playback_bench "$build/playback_bench" --frames 30 "$clip"
step view_compare "$build/view_compare" --at "$t0" --out "$out/tools/view" "$clip"
step reframe_export "$build/reframe_export" "$clip" "$out/tools/reframe_export.mp4" \
    --trim-in "$t0" --trim-out "$t1"
step reframe_export_10bit "$build/reframe_export" "$clip" "$out/tools/reframe_export_10bit.mp4" \
    --trim-in "$t0" --trim-out "$t1" --bit-depth 10
step plate_scan "$build/plate_scan" --t0 "$t0" --dur 2 "$clip"
exit $failed

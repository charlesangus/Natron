#!/usr/bin/env bash
# Natron Utility volume cost from a Natron AppImage: a spot-lit scene bare, with a Fog Box and with a smoke VDB, each
# timed on the CPU and the GPU through a one-frame Write. Prints median and p95 frame time per shot and device, and
# each volume shot's cost against the bare shot it was made from; everything lands in <out-dir>/results.jsonl.
#
#   tools/bench/utility_volume_bench.sh <Natron.AppImage> [out-dir]
#   tools/bench/utility_volume_bench.sh --compare <before.AppImage> <after.AppImage> [out-dir]
#
# --compare runs both AppImages in one sitting, alternating A, B, A, B over BENCH_ROUNDS rounds with the reps split
# between them so drift in the host's clock lands on both, then prints each shot's median and p95 on the two sides,
# their ratio and whether the change is beyond the noise. The same AppImage twice reports no difference.
#
# Environment (see utility_volume_bench.py for the bench's own):
#   BENCH_DEVICES, BENCH_REPS, BENCH_WARMUPS, BENCH_SIZE, BENCH_SAMPLES, BENCH_VDB, BENCH_NOISE, BENCH_NOISE_S   passed through
#   BENCH_ROUNDS         rounds of --compare (default 2)
#   BENCH_WARM_LAUNCH    1 (default) runs one discarded launch of each AppImage before the first round
#   BENCH_PROFILE=0      renders without the renderer's profile (default on, to <out-dir>/profile.jsonl)
#   BENCH_APP_ARGS       arguments placed before the script (default "-b")
#   BENCH_APPIMAGE_ARGS  arguments for the AppImage runtime (default "--appimage-extract-and-run", the host has no FUSE)
#   BENCH_DRY_RUN=1      writes the stage and lists the renders without an AppImage or Natron
#
# The AppImage runs with LD_LIBRARY_PATH removed: a host Qt on that path shadows the one inside. The node cache's disk
# tier is off, so no render is served from an earlier one. The default run is five timed renders and one warmup of
# three shots on two devices at 640x360, 27 renders in all; on an N100 the CPU ones dominate, so for a quick check
# use BENCH_DEVICES=CPU BENCH_REPS=2, and cut BENCH_REPS or BENCH_SIZE before anything else when a full run nears
# 30 minutes. Exit status 3 means a render failed; 1 is an error in the bench script; 2 is a usage error.
set -uo pipefail

[ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ] && { sed -n '2,/^set -uo/p' "$0" | sed '$d;s/^# \{0,1\}//'; exit 0; }
REPO=$(cd "$(dirname "$0")/../.." && pwd)
BENCH="$REPO/tools/bench/utility_volume_bench.py"
read -r -a APPIMAGE_ARGV <<<"${BENCH_APPIMAGE_ARGS:---appimage-extract-and-run}"
read -r -a APP_ARGV <<<"${BENCH_APP_ARGS:--b}"

COMPARE=0
if [ "${1:-}" = "--compare" ]; then
    COMPARE=1
    shift
fi
if [ "$COMPARE" = 1 ]; then
    A=${1:-}
    B=${2:-}
    OUT=$(realpath -m "${3:-$REPO/build/bench/utility-volume-compare}")
    if [ "${BENCH_DRY_RUN:-0}" != 1 ] && { [ -z "$A" ] || [ -z "$B" ]; }; then
        echo "usage: $0 --compare <before.AppImage> <after.AppImage> [out-dir]" >&2
        exit 2
    fi
else
    A=${1:-}
    OUT=$(realpath -m "${2:-$REPO/build/bench/utility-volume}")
    if [ -z "$A" ] && [ "${BENCH_DRY_RUN:-0}" != 1 ]; then
        echo "usage: $0 <Natron.AppImage> [out-dir]" >&2
        exit 2
    fi
fi
mkdir -p "$OUT"

if [ "${BENCH_DRY_RUN:-0}" = 1 ]; then
    BENCH_DRY_RUN=1 BENCH_RENDER_DIR="$OUT" python3 -I "$BENCH"
    exit $?
fi
for image in "$A" ${B:+"$B"}; do
    [ -f "$image" ] || { echo "no AppImage at $image" >&2; exit 2; }
done

with_display() {
    if [ -z "${DISPLAY:-}" ] && command -v xvfb-run > /dev/null; then
        xvfb-run --auto-servernum "$@"
    else
        "$@"
    fi
}

# run_side <AppImage> <side-dir> <results.jsonl> <reps> [rep-offset]
run_side() {
    local image dir results reps offset
    image=$(realpath "$1")
    dir=$2
    results=$3
    reps=$4
    offset=${5:-0}
    mkdir -p "$dir"
    local profile_env=()
    if [ "${BENCH_PROFILE:-1}" != 0 ]; then
        : > "$dir/profile.jsonl"
        profile_env=(NATRON_UTILITY_PROFILE="$dir/profile.jsonl")
    fi
    (cd "$REPO" && with_display env -u LD_LIBRARY_PATH -u NATRON_UTILITY_PROFILE "${profile_env[@]}" NATRON_CACHE_DISK_TIER=off \
        BENCH_RENDER_DIR="$dir" BENCH_OUT="$results" BENCH_REPS="$reps" BENCH_REP_OFFSET="$offset" \
        timeout 1800 "$image" "${APPIMAGE_ARGV[@]}" "${APP_ARGV[@]}" tools/bench/utility_volume_bench.py) 2>&1 | tee -a "$dir/bench.log"
    return "${PIPESTATUS[0]}"
}

status=0
if [ "$COMPARE" = 0 ]; then
    : > "$OUT/results.jsonl"
    run_side "$A" "$OUT" "$OUT/results.jsonl" "${BENCH_REPS:-5}"
    status=$?
else
    rounds=${BENCH_ROUNDS:-2}
    reps=$(( (${BENCH_REPS:-5} + rounds - 1) / rounds ))
    for side in a b; do : > "$OUT/$side.jsonl"; done
    # The first launch of an AppImage pays for mounting it and paging it in, and the first renders after it run on a
    # cold CPU; neither belongs to the side that happened to go first.
    if [ "${BENCH_WARM_LAUNCH:-1}" != 0 ]; then
        for side in a b; do
            if [ "$side" = a ]; then image=$A; else image=$B; fi
            run_side "$image" "$OUT/warm-$side" /dev/null 0
        done
    fi
    for round in $(seq 1 "$rounds"); do
        if [ $((round % 2)) = 1 ]; then first=a second=b; else first=b second=a; fi
        for side in $first $second; do
            if [ "$side" = a ]; then image=$A; else image=$B; fi
            run_side "$image" "$OUT/$side" "$OUT/$side.jsonl" "$reps" $(( (round - 1) * reps ))
            code=$?
            [ "$code" -eq 0 ] || status=$code
        done
    done
    BENCH_COMPARE="$OUT/a.jsonl $OUT/b.jsonl" BENCH_OUT="$OUT/compare.jsonl" python3 -I "$BENCH" || status=1
fi
[ "$status" -eq 0 ] || echo "bench exited with $status, see the logs under $OUT" >&2
exit "$status"

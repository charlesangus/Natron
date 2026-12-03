#!/usr/bin/env bash
# The overlay warp bench: ways of drawing overlays through LensDistortion, SplineWarp, STMap and
# all three chained (exact per vertex, a displacement grid, the grid in a vertex shader, exact per
# vertex threaded) and of inverse-mapping the pen, run in a background session of a release AppImage.
#
#   tools/bench/overlay_warp_bench.sh <Natron.AppImage> <out-dir>
#
# Environment:
#   BENCH_FULL           0 runs each approach once over one shape as a quick check (default 1)
#   BENCH_REQUIRE_GL     1 fails the run when the GPU approach fell back to c_emulated (default 0)
#   BENCH_APPIMAGE_ARGS  arguments for the AppImage runtime (default "--appimage-extract-and-run", the host has no FUSE)
#
# The GPU approach needs an X display with GLX: DISPLAY as set, else xvfb-run (software GL). The
# AppImage runs with LD_LIBRARY_PATH removed, since a host Qt on that path shadows the one inside,
# and with default settings, so a stored preference cannot turn GL rendering off.
# Results land in <out-dir>/overlay_warp.txt (HOST lines, then every OVERLAY_WARP_BENCH line) and
# the whole session log in <out-dir>/overlay_warp.log. Exits non-zero when a check fails or no
# result is printed; the session's own exit status is not consulted, since -b ends non-zero for a
# project without a writer even after a clean run.
set -uo pipefail

APPIMAGE=${1:-}
OUT_ARG=${2:-}
if [ -z "$APPIMAGE" ] || [ -z "$OUT_ARG" ]; then
    echo "usage: $0 <Natron.AppImage> <out-dir>" >&2
    exit 2
fi
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$(realpath -m "$OUT_ARG")
APPIMAGE=$(realpath "$APPIMAGE")
read -r -a APPIMAGE_ARGV <<<"${BENCH_APPIMAGE_ARGS:---appimage-extract-and-run}"
LOG="$OUT/overlay_warp.log"
TXT="$OUT/overlay_warp.txt"

mkdir -p "$OUT"

with_display() {
    if [ -z "${DISPLAY:-}" ] && command -v xvfb-run > /dev/null; then
        xvfb-run --auto-servernum "$@"
    else
        "$@"
    fi
}

{
    echo "HOST date=$(date -Is) hostname=$(hostname)"
    echo "HOST nproc=$(nproc)"
    echo "HOST cpu=\"$(lscpu 2> /dev/null | sed -n 's/^Model name: *//p' | head -n 1)\""
    if command -v nvidia-smi > /dev/null 2>&1; then
        timeout 10 nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2> /dev/null \
            | sed 's/^/HOST nvidia_gpu="/; s/$/"/'
    fi
    if command -v glxinfo > /dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
        timeout 5 glxinfo -B 2> /dev/null | sed -n 's/^ *OpenGL renderer string: *\(.*\)/HOST glx_renderer="\1"/p' | head -n 1
    fi
    echo "HOST display=${DISPLAY:-none} appimage=$(basename "$APPIMAGE")"
} > "$TXT"

(cd "$OUT" && with_display env -u LD_LIBRARY_PATH BENCH_FULL="${BENCH_FULL:-1}" \
    timeout 3600 "$APPIMAGE" "${APPIMAGE_ARGV[@]}" --no-settings -b "$HERE/overlay_warp_bench.py") > "$LOG" 2>&1
code=$?

grep -a '^OVERLAY_WARP_BENCH' "$LOG" >> "$TXT"

failed=0
if [ "$code" -ne 0 ]; then
    echo "the session exited with $code, which is ignored when the result lines are clean, see $LOG" >&2
fi
if ! grep -q '^OVERLAY_WARP_BENCH approach=' "$TXT"; then
    echo "no measurement was printed, see $LOG" >&2
    failed=1
fi
if ! grep -q '^OVERLAY_WARP_BENCH_RESULT ok=1' "$TXT" || ! grep -q '^OVERLAY_WARP_BENCH_DONE failures=0[[:space:]]*$' "$TXT"; then
    echo "the bench reported failed checks or no result:" >&2
    grep '^OVERLAY_WARP_BENCH_FAIL' "$TXT" >&2
    failed=1
fi
if grep -q '^OVERLAY_WARP_BENCH approach=c_emulated' "$TXT"; then
    echo "the GPU approach ran emulated on the CPU:" >&2
    grep '^OVERLAY_WARP_BENCH_INFO .*gl_unavailable' "$TXT" | sort -u >&2
    [ "${BENCH_REQUIRE_GL:-0}" = "1" ] && failed=1
fi
grep -h '^OVERLAY_WARP_BENCH_INFO .*gl_renderer' "$TXT" | head -n 1

echo "results: $TXT"
exit "$failed"

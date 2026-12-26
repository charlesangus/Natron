#!/usr/bin/env bash
# Anamorphic lens bake times and the LensTableGpu tests, on a host with a real GPU and an X display.
#
#   bash tools/bench/anamorphic_lens_gpu_host.sh [--tests <LensTableGpu test binary>] [--out <dir>] <Natron.AppImage>...
#
# With --tests it first runs the binary's LensTableGpu tests (its log is <out>/tests.log). Then, for
# each AppImage in the order given and each of three lenses, it runs tools/bench/zdefocus_focus_rack.py:
# 6 focus steps at High quality with colour off and the 36 mm film back, through
#   Venus Laowa/nanomorph-35mm-t2.4   35 mm  f/2.18
#   Atlas/orion-50mm-t2               50 mm  f/1.82
#   Classic Designs/dgauss50          50 mm  f/2
# A rack whose bakes pass 60 s in a frame stops after its second frame. Everything printed also goes
# to <out>/run.log, and the run ends with a compact summary (also <out>/summary.txt): per AppImage and
# lens, the median bake in ms with the median wall time of each bake stage, how many bakes ran on the
# device, and failures. Stage times need a build that logs them; the others show "-".
#
# The run keeps to BENCH_TOTAL_MIN minutes (default 28) and skips what no longer fits. Each AppImage
# runs under its own throwaway HOME with checkForUpdates=false, an empty cache directory and the disk
# cache off, so the user's settings are untouched and every run starts cold.
#
# Needs: python3, DISPLAY (and XAUTHORITY) of the GPU's X session, and an AppImage. With no DISPLAY the
# run stops, since a software device would make every number meaningless; BENCH_ALLOW_XVFB=1 runs under
# xvfb-run anyway.
#
# Environment:
#   RACK_FRAMES          focus steps a rack (default 6)
#   RACK_QUALITY         high or draft (default high)
#   BENCH_BAKE_LIMIT_S   the per-frame bake limit (default 60)
#   BENCH_TOTAL_MIN      the whole run's budget in minutes (default 28)
#   BENCH_TESTS_TIMEOUT_S  the test binary's limit (default 600)
set -uo pipefail

usage() {
    echo "usage: $0 [--tests <test binary>] [--out <dir>] <Natron.AppImage>..." >&2
    exit 2
}

die() {
    echo "error: $*" >&2
    exit 2
}

REPO=$(cd "$(dirname "$0")/../.." && pwd)
TESTS=""
OUT=""
IMAGES=()
while [ $# -gt 0 ]; do
    case $1 in
        --tests) [ $# -ge 2 ] || usage; TESTS=$2; shift 2 ;;
        --out) [ $# -ge 2 ] || usage; OUT=$2; shift 2 ;;
        -h | --help) usage ;;
        -*) echo "unknown option $1" >&2; usage ;;
        *) IMAGES+=("$1"); shift ;;
    esac
done
[ ${#IMAGES[@]} -gt 0 ] || usage

command -v python3 > /dev/null || die "python3 is not installed"
RACK=$REPO/tools/bench/zdefocus_focus_rack.py
[ -f "$RACK" ] || die "missing $RACK"
for i in "${!IMAGES[@]}"; do
    [ -f "${IMAGES[$i]}" ] || die "no such AppImage: ${IMAGES[$i]}"
    IMAGES[$i]=$(realpath "${IMAGES[$i]}")
    [ -x "${IMAGES[$i]}" ] || die "not executable (chmod +x it): ${IMAGES[$i]}"
done
if [ -n "$TESTS" ]; then
    [ -f "$TESTS" ] || die "no such test binary: $TESTS"
    TESTS=$(realpath "$TESTS")
    [ -x "$TESTS" ] || die "not executable: $TESTS"
fi
if [ -z "${DISPLAY:-}" ]; then
    if [ "${BENCH_ALLOW_XVFB:-0}" = 1 ] && command -v xvfb-run > /dev/null; then
        echo "warning: no DISPLAY, the racks run under xvfb-run on a software device"
    else
        die "DISPLAY is not set; point it at the GPU's X session (BENCH_ALLOW_XVFB=1 runs under xvfb-run with no GPU)"
    fi
fi
# A throwaway HOME hides ~/.Xauthority, which a desktop session's X server may need.
if [ -z "${XAUTHORITY:-}" ] && [ -f "$HOME/.Xauthority" ]; then
    export XAUTHORITY=$HOME/.Xauthority
fi

OUT=$(realpath -m "${OUT:-$REPO/build/bench/anamorphic-lens-gpu}")
mkdir -p "$OUT"
exec > >(tee "$OUT/run.log") 2>&1

FRAMES=${RACK_FRAMES:-6}
QUALITY=${RACK_QUALITY:-high}
LIMIT_S=${BENCH_BAKE_LIMIT_S:-60}
BUDGET_S=$(( ${BENCH_TOTAL_MIN:-28} * 60 ))
START=$(date +%s)
LENSES=("Venus Laowa/nanomorph-35mm-t2.4|35|2.18" "Atlas/orion-50mm-t2|50|1.82" "Classic Designs/dgauss50|50|2")

echo "host: $(hostname)  $(date -u +%FT%TZ)"
GPU=$(nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2> /dev/null | head -n 1)
[ -n "$GPU" ] || GPU=$(lspci 2> /dev/null | grep -iE 'vga|3d|display' | head -n 1)
echo "gpu: ${GPU:-unknown}  display: ${DISPLAY:-none}"
echo "racks: $FRAMES steps at $QUALITY, colour off, film back 36 mm, bake limit ${LIMIT_S} s, budget $((BUDGET_S / 60)) min"

STATUS=0
TEST_LINE="not run"
if [ -n "$TESTS" ]; then
    echo "== LensTableGpu tests: $TESTS"
    timeout "${BENCH_TESTS_TIMEOUT_S:-600}" "$TESTS" --gtest_filter='LensTableGpu.*' > "$OUT/tests.log" 2>&1
    code=$?
    passed=$(grep -c '^\[       OK \]' "$OUT/tests.log")
    failed=$(grep -c '^\[  FAILED  \].*(' "$OUT/tests.log")
    skipped=$(grep -ci 'skipped\|no device\|no gpu' "$OUT/tests.log")
    TEST_LINE="exit=$code passed=$passed failed=$failed (log $OUT/tests.log)"
    if [ "$code" -ne 0 ] || [ "$passed" -eq 0 ]; then
        STATUS=1
        grep '^\[  FAILED  \]' "$OUT/tests.log" | sort -u | head -n 10
    fi
    [ "$skipped" -gt 0 ] && TEST_LINE="$TEST_LINE; the log mentions a skip or a missing device $skipped times"
    echo "tests: $TEST_LINE"
fi

: > "$OUT/runs.tsv"
for i in "${!IMAGES[@]}"; do
    image=${IMAGES[$i]}
    label=$((i + 1))-$(basename "$image" .AppImage)
    for spec in "${LENSES[@]}"; do
        IFS='|' read -r lens focal fstop <<< "$spec"
        slug=$(echo "$lens" | tr '/ ' '__')
        dir=$OUT/$label/$slug
        left=$(( BUDGET_S - ($(date +%s) - START) ))
        if [ "$left" -lt 60 ]; then
            echo "== $label  $lens: skipped, the ${BUDGET_S} s budget is spent"
            printf '%s\t%s\t%s\n' "$label" "$lens" "skipped" >> "$OUT/runs.tsv"
            STATUS=1
            continue
        fi
        limit=$(( left < 900 ? left : 900 ))
        mkdir -p "$dir/home/.config/INRIA" "$dir/home/.cache"
        printf '[General]\ncheckForUpdates=false\n' > "$dir/home/.config/INRIA/Natron.conf"
        echo "== $label  $lens  ${focal} mm f/${fstop}  (limit ${limit} s)"
        env HOME="$dir/home" XDG_CONFIG_HOME="$dir/home/.config" XDG_CACHE_HOME="$dir/home/.cache" NATRON_CACHE_DISK_TIER=off \
            timeout "$limit" python3 -I "$RACK" --natron "$image" --frames "$FRAMES" --quality "$QUALITY" --colour off \
            --lens "$lens" --focal-length "$focal" --f-stop "$fstop" --film-back 36 --bake-limit-s "$LIMIT_S" \
            --out-dir "$dir" > "$dir/rack.log" 2>&1
        code=$?
        grep -E 'summary|median bake stages|stages are wall|limit|no lens|has no lens|Error|error' "$dir/rack.log" | tail -n 6
        if [ "$code" -ne 0 ]; then
            echo "FAILED with exit $code, see $dir/rack.log and $dir/renderer.log"
            STATUS=1
        fi
        printf '%s\t%s\t%s\n' "$label" "$lens" "$code" >> "$OUT/runs.tsv"
    done
done

echo
python3 -I - "$OUT" "$TEST_LINE" "$(( $(date +%s) - START ))" > "$OUT/summary.txt" <<'PY'
import csv
import json
import os
import sys

out, test_line, elapsed = sys.argv[1], sys.argv[2], int(sys.argv[3])
stages = ("search", "tracer", "fit", "mesh", "extend", "reach", "other")
print("SUMMARY  %d min %d s" % (elapsed // 60, elapsed % 60))
print("tests: " + test_line)
header = "%-24s %-34s %5s %9s %7s %s" % ("build", "lens", "steps", "bake ms", "device", "  ".join("%7s" % s for s in stages))
print(header)
for label, lens, code in csv.reader(open(os.path.join(out, "runs.tsv")), delimiter="\t"):
    slug = lens.replace("/", "_").replace(" ", "_")
    path = os.path.join(out, label, slug, "results.jsonl")
    row = None
    if os.path.isfile(path):
        for line in open(path):
            if line.strip() and json.loads(line).get("summary"):
                row = json.loads(line)
    if row is None:
        print("%-24s %-34s %s" % (label, lens, "no result (" + ("exit " + code if code != "skipped" else code) + ")"))
        continue
    med = row.get("stage_median_ms") or {}
    cells = "  ".join("%7s" % ("%.0f" % med[s] if s in med else "-") for s in stages)
    note = "" if code == "0" else "  exit " + code
    print("%-24s %-34s %5d %9.0f %3d/%-3d %s  fail %d%s" % (label, lens, row.get("frames_run", 0), row["median_bake_ms"],
          row.get("bakes_device", 0), row.get("bakes", 0), cells, row.get("bake_failures", 0), note))
print("stage ms are medians over the steps and add up to a step's bake only roughly; device is bakes with the device tracing a grid, of all bakes")
PY
cat "$OUT/summary.txt"
echo "log: $OUT/run.log"
exit $STATUS

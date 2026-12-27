#!/usr/bin/env bash
# Anamorphic lens bake times and the LensTableGpu tests, on a host with a real GPU and an X display.
#
#   bash tools/bench/anamorphic_lens_gpu_host.sh [--tests <LensTableGpu test binary>] [--out <dir>]
#       [--before <Natron.AppImage>]... [--cpu-pass] <Natron.AppImage>...
#
# With --tests it first runs the binary's LensTableGpu tests with NATRON_TEST_REQUIRE_GPU=1 (its log is
# <out>/tests.log); a test that skips for want of a device fails the run. Then, for each lens in turn and
# each AppImage in the order given, it runs tools/bench/zdefocus_focus_rack.py: focus steps at High quality
# with the 36 mm film back and a 320x180 project, colour off unless the rack says colour. The lens table
# depends on the film back and the format's aspect only, and 320x180 is exactly HD_720's aspect, so the
# tables are the ones a 720p project bakes, from frames that cost next to nothing. The racks run in this order,
# so a run cut short by its budget loses the last ones:
#   master         Zeiss/master-anamorphic-50mm-t1.9 50 mm  f/1.73
#   orion-colour   Atlas/orion-50mm-t2               50 mm  f/1.82  colour on
#   nanomorph      Venus Laowa/nanomorph-35mm-t2.4   35 mm  f/2.18
#   orion          Atlas/orion-50mm-t2               50 mm  f/1.82
#   dgauss         Classic Designs/dgauss50          50 mm  f/2
# An AppImage given with --before is an old build: it takes RACK_FRAMES_BEFORE counted steps and no warm-up,
# since its bakes take tens of seconds. Any other AppImage takes RACK_WARMUP uncounted steps and then
# RACK_FRAMES counted ones, because a build whose lens kernels compile in the background bakes its first
# tables on the CPU. A rack whose bakes pass BENCH_BAKE_LIMIT_S in a counted frame stops after its second.
# Short frames keep the card warm between bakes, which a user's session does not, so a new build's racks run
# once per value of BENCH_PAUSES, each sleeping that many seconds between steps (labelled -p<N>s when there
# are several). A --before build and the CPU pass use the first value alone.
# With --cpu-pass the racks then run once more on the last AppImage given with NATRON_GPU=off, which gives
# the process no GPU context, so its bakes and renders run on the CPU; that pass takes RACK_FRAMES_BEFORE
# counted steps and no warm-up, and has its own BENCH_CPU_PASS_MIN budget.
#
# Everything printed also goes to <out>/run.log. The run ends with a summary (also <out>/summary.txt): per
# build and rack the median bake in ms with the median wall time of each stage the build's bake line
# reports, and how many counted steps ran on the device, the CPU or both. A step is on the device when every
# bake in it was. The median bake is over the device steps when any ran, and over the CPU steps otherwise;
# the two are never mixed. The bakes on the CPU before the first device bake, and the time into the rack
# when that bake ended, are listed under the table. The log does not say how long the kernels took to
# compile; that time sits inside the first steps. A stage the build does not report shows "-". A second table
# gives the medians of the finer fields a bake line may carry (submits, the pack/upload/wait/download times,
# the per-pass GPU times, the remade counts). They are parts of a stage the first table already counts, so they
# do not add up to it; the table is left out when no build reports any.
#
# The run keeps to BENCH_TOTAL_MIN minutes for the racks (default 10) and skips what no longer fits. Each
# rack runs under its own throwaway HOME with checkForUpdates=false, an empty cache directory and the disk
# cache off, so the user's settings are untouched and every run starts cold.
#
# Needs: python3, DISPLAY (and XAUTHORITY) of the GPU's X session, and an AppImage. With no DISPLAY the
# run stops, since a software device would make every number meaningless; BENCH_ALLOW_XVFB=1 runs under
# xvfb-run anyway.
#
# Environment:
#   BENCH_LENSES         racks to run, a comma separated subset of master, orion-colour, nanomorph, orion,
#                        dgauss (default: all five, in that order)
#   RACK_FRAMES          counted steps of a new build's rack (default 3)
#   RACK_WARMUP          uncounted steps before them, 0 to 6 (default 3)
#   RACK_FRAMES_BEFORE   counted steps of a --before build and of the CPU pass (default 3)
#   RACK_QUALITY         high or draft (default high)
#   BENCH_FORMAT         project format: rack320x180 (default), HD_720, 2K_DCP or PC_Video
#   BENCH_PAUSES         seconds slept between steps, a space separated list (default "0 5")
#   BENCH_BAKE_LIMIT_S   the per-frame bake limit (default 60)
#   BENCH_RACK_LIMIT_S   one rack's limit (default 180)
#   BENCH_TOTAL_MIN      the racks' budget in minutes (default 10)
#   BENCH_CPU_PASS_MIN   the CPU pass's budget in minutes (default 15)
#   BENCH_TESTS_TIMEOUT_S  the test binary's limit (default 300)
#   NATRON_GPU_KEEPALIVE   reaches the application unchanged, and is printed at the start when set
set -uo pipefail

usage() {
    echo "usage: $0 [--tests <test binary>] [--out <dir>] [--before <Natron.AppImage>]... [--cpu-pass] <Natron.AppImage>..." >&2
    echo "  --before   an old build: fewer steps, no warm-up" >&2
    echo "  --cpu-pass runs the racks again on the last AppImage given with NATRON_GPU=off" >&2
    echo "  BENCH_LENSES=master,orion-colour,nanomorph,orion,dgauss picks racks; BENCH_PAUSES=\"0 5\" sets the pauses" >&2
    exit 2
}

die() {
    echo "error: $*" >&2
    exit 2
}

REPO=$(cd "$(dirname "$0")/../.." && pwd)
TESTS=""
OUT=""
CPU_PASS=0
IMAGES=()
KINDS=()
while [ $# -gt 0 ]; do
    case $1 in
        --tests) [ $# -ge 2 ] || usage; TESTS=$2; shift 2 ;;
        --out) [ $# -ge 2 ] || usage; OUT=$2; shift 2 ;;
        --before) [ $# -ge 2 ] || usage; IMAGES+=("$2"); KINDS+=(before); shift 2 ;;
        --cpu-pass) CPU_PASS=1; shift ;;
        -h | --help) usage ;;
        -*) echo "unknown option $1" >&2; usage ;;
        *) IMAGES+=("$1"); KINDS+=(new); shift ;;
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

ALL_RACKS=(
    "master|Zeiss/master-anamorphic-50mm-t1.9|50|1.73|off"
    "orion-colour|Atlas/orion-50mm-t2|50|1.82|on"
    "nanomorph|Venus Laowa/nanomorph-35mm-t2.4|35|2.18|off"
    "orion|Atlas/orion-50mm-t2|50|1.82|off"
    "dgauss|Classic Designs/dgauss50|50|2|off"
)
RACKS=()
if [ -n "${BENCH_LENSES:-}" ]; then
    IFS=',' read -r -a WANT <<< "${BENCH_LENSES// /}"
    for tag in "${WANT[@]}"; do
        found=0
        for spec in "${ALL_RACKS[@]}"; do
            if [ "${spec%%|*}" = "$tag" ]; then
                RACKS+=("$spec")
                found=1
            fi
        done
        [ "$found" = 1 ] || die "BENCH_LENSES: unknown rack '$tag' (master, orion-colour, nanomorph, orion, dgauss)"
    done
else
    RACKS=("${ALL_RACKS[@]}")
fi

OUT=$(realpath -m "${OUT:-$REPO/build/bench/anamorphic-lens-gpu}")
mkdir -p "$OUT"
exec > >(tee "$OUT/run.log") 2>&1

FRAMES=${RACK_FRAMES:-3}
WARMUP=${RACK_WARMUP:-3}
BEFORE_FRAMES=${RACK_FRAMES_BEFORE:-3}
QUALITY=${RACK_QUALITY:-high}
LIMIT_S=${BENCH_BAKE_LIMIT_S:-60}
RACK_LIMIT_S=${BENCH_RACK_LIMIT_S:-180}
BUDGET_S=$(( ${BENCH_TOTAL_MIN:-10} * 60 ))
CPU_BUDGET_S=$(( ${BENCH_CPU_PASS_MIN:-15} * 60 ))
TESTS_LIMIT_S=${BENCH_TESTS_TIMEOUT_S:-300}
export BENCH_FORMAT=${BENCH_FORMAT:-rack320x180}
read -r -a PAUSES <<< "${BENCH_PAUSES:-0 5}"
[ ${#PAUSES[@]} -gt 0 ] || PAUSES=(0)
for p in "${PAUSES[@]}"; do
    [[ $p =~ ^[0-9]+$ ]] || die "BENCH_PAUSES: '$p' is not a whole number of seconds"
done
START=$(date +%s)

N_IMAGES=${#IMAGES[@]}
N_NEW=0
for k in "${KINDS[@]}"; do
    [ "$k" = new ] && N_NEW=$((N_NEW + 1))
done
N_RACKS=$(( ${#RACKS[@]} * (N_IMAGES - N_NEW + N_NEW * ${#PAUSES[@]}) ))
N_CPU=0
[ "$CPU_PASS" = 1 ] && N_CPU=${#RACKS[@]}
MAIN_MAX=$(( N_RACKS * RACK_LIMIT_S ))
[ "$MAIN_MAX" -gt "$BUDGET_S" ] && MAIN_MAX=$BUDGET_S
CPU_MAX=$(( N_CPU * RACK_LIMIT_S ))
[ "$CPU_MAX" -gt "$CPU_BUDGET_S" ] && CPU_MAX=$CPU_BUDGET_S
TESTS_MAX=0
[ -n "$TESTS" ] && TESTS_MAX=$TESTS_LIMIT_S

echo "host: $(hostname)  $(date -u +%FT%TZ)"
GPU=$(nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2> /dev/null | head -n 1)
[ -n "$GPU" ] || GPU=$(lspci 2> /dev/null | grep -iE 'vga|3d|display' | head -n 1)
echo "gpu: ${GPU:-unknown}  display: ${DISPLAY:-none}"
[ -n "${NATRON_GPU_KEEPALIVE:-}" ] && echo "NATRON_GPU_KEEPALIVE=$NATRON_GPU_KEEPALIVE"
echo "racks: $N_RACKS ($N_IMAGES builds x ${#RACKS[@]} lenses, a new build once per pause) + $N_CPU CPU-pass; $QUALITY quality, $BENCH_FORMAT, film back 36 mm, pauses ${PAUSES[*]} s, bake limit ${LIMIT_S} s, rack limit ${RACK_LIMIT_S} s"
echo "steps: new build $WARMUP warm-up + $FRAMES counted; --before build and CPU pass $BEFORE_FRAMES counted, pause ${PAUSES[0]} s"
echo "longest possible: $(( (TESTS_MAX + MAIN_MAX + CPU_MAX + 59) / 60 )) min (tests $((TESTS_MAX / 60)), racks $((MAIN_MAX / 60)) of a $((BUDGET_S / 60)) min budget, CPU pass $((CPU_MAX / 60)) of $((CPU_BUDGET_S / 60)))"

STATUS=0
TEST_LINE="not run"
if [ -n "$TESTS" ]; then
    echo "== LensTableGpu tests: $TESTS"
    NATRON_TEST_REQUIRE_GPU=1 timeout "$TESTS_LIMIT_S" "$TESTS" --gtest_filter='LensTableGpu.*' > "$OUT/tests.log" 2>&1
    code=$?
    passed=$(grep -c '^\[       OK \]' "$OUT/tests.log")
    failed=$(grep -c '^\[  FAILED  \].*(' "$OUT/tests.log")
    skipped=$(grep -c '^\[  SKIPPED \]\|no usable Vulkan device' "$OUT/tests.log")
    TEST_LINE="exit=$code passed=$passed failed=$failed skipped=$skipped (log $OUT/tests.log)"
    if [ "$code" -ne 0 ] || [ "$passed" -eq 0 ] || [ "$skipped" -gt 0 ]; then
        STATUS=1
        grep '^\[  FAILED  \]\|^\[  SKIPPED \]' "$OUT/tests.log" | sort -u | head -n 10
        [ "$skipped" -gt 0 ] && TEST_LINE="$TEST_LINE; FAILED: a test skipped or found no usable device"
    fi
    echo "tests: $TEST_LINE"
fi

: > "$OUT/runs.tsv"
# runrack <label> <image> <rack spec> <steps> <warmup> <cpu 0|1> <left seconds> <pause seconds>
runrack() {
    local label=$1 image=$2 spec=$3 steps=$4 warm=$5 cpu=$6 left=$7 pause=$8
    local tag lens focal fstop colour
    IFS='|' read -r tag lens focal fstop colour <<< "$spec"
    local rel=$label/$tag
    local dir=$OUT/$rel
    local shown=$lens
    [ "$colour" = on ] && shown="$lens (colour)"
    mkdir -p "$dir"
    : > "$dir/results.jsonl"
    if [ "$left" -lt 60 ]; then
        echo "== $label  $shown: skipped, the budget is spent"
        printf '%s\t%s\t%s\t%s\n' "$label" "$shown" "skipped" "$rel" >> "$OUT/runs.tsv"
        STATUS=1
        return
    fi
    local limit=$(( left < RACK_LIMIT_S ? left : RACK_LIMIT_S ))
    local soft=0
    [ "$limit" -ge 120 ] && soft=$(( limit - 60 ))
    local flags=()
    [ "$cpu" = 1 ] && flags+=(--cpu)
    mkdir -p "$dir/home/.config/INRIA" "$dir/home/.cache"
    printf '[General]\ncheckForUpdates=false\n' > "$dir/home/.config/INRIA/Natron.conf"
    echo "== $label  $shown  ${focal} mm f/${fstop}  $warm warm-up + $steps counted steps, pause ${pause} s  (limit ${limit} s)"
    env HOME="$dir/home" XDG_CONFIG_HOME="$dir/home/.config" XDG_CACHE_HOME="$dir/home/.cache" NATRON_CACHE_DISK_TIER=off \
        timeout "$limit" python3 -I "$RACK" --natron "$image" --frames "$steps" --warmup "$warm" --quality "$QUALITY" --colour "$colour" \
        --lens "$lens" --focal-length "$focal" --f-stop "$fstop" --film-back 36 --bake-limit-s "$LIMIT_S" \
        --time-limit-s "$soft" --pause-s "$pause" ${flags[@]+"${flags[@]}"} --out-dir "$dir" > "$dir/rack.log" 2>&1
    local code=$?
    grep -E 'summary|median bake stages|before the first device|limit|no lens|has no lens|Error|error' "$dir/rack.log" | tail -n 6
    if [ "$code" -ne 0 ]; then
        echo "FAILED with exit $code, see $dir/rack.log and $dir/renderer.log"
        STATUS=1
    fi
    printf '%s\t%s\t%s\t%s\n' "$label" "$shown" "$code" "$rel" >> "$OUT/runs.tsv"
}

RACKS_START=$(date +%s)
for spec in "${RACKS[@]}"; do
    for i in "${!IMAGES[@]}"; do
        base=$((i + 1))-$(basename "${IMAGES[$i]}" .AppImage)
        if [ "${KINDS[$i]}" = before ]; then
            runrack "$base" "${IMAGES[$i]}" "$spec" "$BEFORE_FRAMES" 0 0 $(( BUDGET_S - ($(date +%s) - RACKS_START) )) "${PAUSES[0]}"
            continue
        fi
        for pause in "${PAUSES[@]}"; do
            label=$base
            [ ${#PAUSES[@]} -gt 1 ] && label=$base-p${pause}s
            runrack "$label" "${IMAGES[$i]}" "$spec" "$FRAMES" "$WARMUP" 0 $(( BUDGET_S - ($(date +%s) - RACKS_START) )) "$pause"
        done
    done
done

if [ "$CPU_PASS" = 1 ]; then
    last=$(( N_IMAGES - 1 ))
    label=$((N_IMAGES + 1))-$(basename "${IMAGES[$last]}" .AppImage)-cpu
    echo "== CPU-only pass on ${IMAGES[$last]}"
    CPU_START=$(date +%s)
    for spec in "${RACKS[@]}"; do
        runrack "$label" "${IMAGES[$last]}" "$spec" "$BEFORE_FRAMES" 0 1 $(( CPU_BUDGET_S - ($(date +%s) - CPU_START) )) "${PAUSES[0]}"
    done
fi

echo
python3 -I - "$OUT" "$TEST_LINE" "$(( $(date +%s) - START ))" > "$OUT/summary.txt" <<'PY'
import csv
import json
import os
import sys

out, test_line, elapsed = sys.argv[1], sys.argv[2], int(sys.argv[3])
known = ("search", "tracer", "fit", "mesh", "extend", "reach", "other")
rows = []
for label, shown, code, rel in csv.reader(open(os.path.join(out, "runs.tsv")), delimiter="\t"):
    path = os.path.join(out, rel, "results.jsonl")
    row = None
    if os.path.isfile(path):
        for line in open(path):
            if line.strip() and json.loads(line).get("summary"):
                row = json.loads(line)
    rows.append((label, shown, code, row))
extra = sorted({k for _, _, _, r in rows if r for k in (r.get("stage_median_ms") or {}) if k not in known and k != "focus"})
stages = known + tuple(extra)
print("SUMMARY  %d min %d s" % (elapsed // 60, elapsed % 60))
print("tests: " + test_line)
print("%-26s %-40s %5s %5s %6s %9s %11s  %s" % ("build", "rack", "pause", "steps", "on", "bake ms", "dev/cpu/mix", "  ".join("%7s" % s for s in stages)))
notes = []
for label, shown, code, row in rows:
    if row is None:
        print("%-26s %-40s %s" % (label, shown, "no result (" + ("exit " + code if code != "skipped" else code) + ")"))
        continue
    med = row.get("stage_median_ms") or {}
    cells = "  ".join("%7s" % ("%.0f" % med[s] if s in med else "-") for s in stages)
    note = "" if code == "0" else "  exit " + code
    median_ms = row.get("median_bake_ms")
    print("%-26s %-40s %4gs %5d %6s %9s %11s  %s  fail %d%s" % (
        label, shown, row.get("pause_s", 0), row.get("frames_run", 0), row.get("median_basis", "?"), "no median" if median_ms is None else "%.0f" % median_ms,
        "%d/%d/%d" % (row.get("steps_device", 0), row.get("steps_cpu", 0), row.get("steps_mixed", 0)),
        cells, row.get("bake_failures", 0), note))
    if row.get("first_cpu_bakes_ms"):
        notes.append("%s  %s: CPU bakes before the first device bake (ms): %s; that bake ended %s s into the rack, after %d warm-up steps"
                     % (label, shown, ", ".join("%.0f" % v for v in row["first_cpu_bakes_ms"]), row.get("first_device_end_s"), row.get("warmup_run", 0)))
    elif row.get("first_device_step") is None and row.get("bakes"):
        notes.append("%s  %s: no bake ran on the device" % (label, shown))
    if row.get("steps_cpu") and row.get("median_basis") == "device":
        notes.append("%s  %s: %d counted steps ran on the CPU and are left out of the median" % (label, shown, row["steps_cpu"]))
    if row.get("steps_mixed"):
        notes.append("%s  %s: %d counted steps mixed device and CPU bakes and are left out of the median" % (label, shown, row["steps_mixed"]))
part_names = ("submits", "batch_work", "new_allocs", "acquire_ms", "pack_ms", "upload_ms", "record_ms", "wait_ms", "download_ms",
              "unpack_ms", "gpu_trace_ms", "gpu_outline_ms", "gpu_aim_ms", "gpu_sweep_ms", "gpu_finish_ms", "remade_norays",
              "remade_nobase", "remade_sliver")
part_rows = [(label, shown, row) for label, shown, code, row in rows if row and row.get("part_median")]
if part_rows:
    present = [n for n in part_names if any(n in row["part_median"] for _, _, row in part_rows)]
    print()
    print("bake parts: medians per step over the same steps as above (counts are per step, times in ms); parts of a stage "
          "above, so they do not add up to the bake")
    print("%-26s %-40s %5s  %s" % ("build", "rack", "pause", "  ".join("%13s" % n for n in present)))
    for label, shown, row in part_rows:
        med = row["part_median"]
        print("%-26s %-40s %4gs  %s" % (label, shown, row.get("pause_s", 0),
                                         "  ".join("%13s" % ("%g" % med[n] if n in med else "-") for n in present)))
focus_by_rack = {}
for label, shown, code, row in rows:
    if row is not None:
        focus_by_rack.setdefault(shown, []).append((label, row.get("counted_focus_m")))
for shown, entries in focus_by_rack.items():
    for label, focus in entries:
        print("%s  %s: counted focus distances (m): %s" % (label, shown, ", ".join("%.3f" % v for v in focus) if focus else "none"))
    if len({tuple(f or ()) for _, f in entries}) > 1:
        notes.append("%s: FOCUS MISMATCH, the racks' counted steps did not bake the same focus distances (a different step count moves them), so their medians are not like for like" % shown)
for n in notes:
    print(n)
print("on: where the counted steps the median is over ran (device or cpu, never mixed); dev/cpu/mix: counted steps by where their bakes ran; "
      "stage ms are medians over those steps, a build's own stage names, '-' where its bake line has none")
PY
cat "$OUT/summary.txt"
echo "log: $OUT/run.log"
exit $STATUS

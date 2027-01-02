#!/usr/bin/env bash
# Runs tools/bench/forest/bench_viewer.py on one stage and writes <out>/<label>.jsonl and <out>/<label>.jsonl.done.
#
#   tools/bench/forest/run_forest_bench.sh --xvfb --appimage PATH --stage FILE [options]   # natron-dev, Xvfb
#   tools/bench/forest/run_forest_bench.sh --host --appimage PATH --stage FILE [options]   # this display's GPU
#
# Options:
#   --appimage PATH      the Natron to run (default build/release/App/Natron)
#   --stage FILE         make_forest.py's output, or Island's island.usda
#   --label NAME         the records' label and the result's name (default the stage's file name and the mode)
#   --out DIR            result directory (default build/bench/forest/out)
#   --modes M[,M...]     bbox, budgeted, full (default all three, in that order)
#   --steps N            mouse moves per 360 degree orbit (default 90; 900 must divide by it, moves of 4 px or more)
#   --reps N             orbits per mode (default 1)
#   --pitch DEG          elevation change after framing the stage (default 0)
#   --bbox-levels N      USDRead Levels for the bbox mode (default 1)
#   --load-payloads      budgeted and full open with Geometry (Load Payloads)
#   --settle-s S         quiet time before a mode's orbit (default 3; Island wants 20)
#   --settle-rss-mb MB   restart the settle window while RSS grows this much (default 0; Island wants 256)
#   --mode-limit-s S     a mode's orbits stop and are marked truncated after S seconds (default 480)
#   --step-timeout-s S   the longest wait for one step's frame (default 60)
#   --timeout S          the whole Natron run's limit (default 2400)
#   --wait               --xvfb only: run in the foreground rather than detached
#
# --xvfb runs Tests/gui/run-gui-test.sh inside the natron-dev container, re-entering it through
# tools/ci/local/devshell.sh from the host, so the stage, the AppImage and --out must be inside the
# main checkout (a worktree of it counts), which is all the container sees. It detaches (setsid) unless --wait: it prints the result
# path, and the exit code lands in <result>.done when it finishes. Under llvmpipe the frame times are
# not GPU numbers; the run proves the bench, not the viewer.
#
# --host runs in the foreground on $DISPLAY (default :0), as heavy_scene_gpu_host.sh does: it refuses a
# software renderer, warms no shader cache but keeps one under <out>/shader-cache, and samples GPU memory
# with sample_vram.sh (amdgpu sysfs, or nvidia-smi when present) into <result>.vram; heavy_scene_vram.py
# then adds vram_peak_mb and the rest to each record. A full draw that overflows VRAM is what the records
# say, not a failed run.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
SELF="$ROOT/tools/bench/forest/run_forest_bench.sh"
# A worktree's container is the main checkout's, which mounts that checkout and so every worktree in it.
MAIN="$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2> /dev/null)"
MAIN="$(dirname "${MAIN:-$ROOT/.git}")"
DEVSHELL="$MAIN/tools/ci/local/devshell.sh"
[ -x "$DEVSHELL" ] || DEVSHELL="$ROOT/tools/ci/local/devshell.sh"
mode="" appimage="" stage="" label="" outdir="$ROOT/build/bench/forest/out" modes="bbox,budgeted,full"
steps=90 reps=1 pitch=0 bbox_levels=1 load_payloads=0 settle_s=3 settle_rss_mb=0 mode_limit_s=480
step_timeout_s=60 timeout=2400 detach=1

usage() {
    sed -n '2,/^set -u/p' "$SELF" | sed '$d' | sed 's/^# \{0,1\}//'
    exit 2
}

absolute() {
    case "$1" in
        /*) echo "$1" ;;
        *) echo "$PWD/$1" ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --xvfb) mode=xvfb ;;
        --host) mode=host ;;
        --appimage) appimage="$(absolute "$2")"; shift ;;
        --stage) stage="$(absolute "$2")"; shift ;;
        --label) label="$2"; shift ;;
        --out) outdir="$(absolute "$2")"; shift ;;
        --modes) modes="$2"; shift ;;
        --steps) steps="$2"; shift ;;
        --reps) reps="$2"; shift ;;
        --pitch) pitch="$2"; shift ;;
        --bbox-levels) bbox_levels="$2"; shift ;;
        --load-payloads) load_payloads=1 ;;
        --settle-s) settle_s="$2"; shift ;;
        --settle-rss-mb) settle_rss_mb="$2"; shift ;;
        --mode-limit-s) mode_limit_s="$2"; shift ;;
        --step-timeout-s) step_timeout_s="$2"; shift ;;
        --timeout) timeout="$2"; shift ;;
        --wait) detach=0 ;;
        --detached-child) detach=0 ;;
        -h|--help) usage ;;
        *) echo "unknown option: $1" >&2; usage ;;
    esac
    shift
done

[ -n "$mode" ] || { echo "give --xvfb or --host" >&2; exit 2; }
[ -f "$stage" ] || { echo "no such stage: $stage" >&2; exit 2; }
natron="${appimage:-$ROOT/build/release/App/Natron}"
[ -e "$natron" ] || { echo "no such Natron: $natron" >&2; exit 2; }
[ -n "$label" ] || label="$(basename "$stage" | sed 's/\.[^.]*$//')-$mode"
result="$outdir/$label.jsonl"

# Normalised, so the detached or in-container re-run sees absolute paths.
args=("--$mode" --stage "$stage" --label "$label" --out "$outdir" --modes "$modes" --steps "$steps" --reps "$reps"
      --pitch "$pitch" --bbox-levels "$bbox_levels" --settle-s "$settle_s" --settle-rss-mb "$settle_rss_mb"
      --mode-limit-s "$mode_limit_s" --step-timeout-s "$step_timeout_s" --timeout "$timeout")
[ -n "$appimage" ] && args+=(--appimage "$appimage")
[ "$load_payloads" = 1 ] && args+=(--load-payloads)

if [ "$mode" = xvfb ]; then
    for path in "$stage" "$natron" "$outdir"; do
        case "$path" in
            "$ROOT"/* | "$MAIN"/*) ;;
            *) echo "--xvfb: $path is outside $MAIN, which is all the container sees" >&2; exit 2 ;;
        esac
    done
fi

if [ "$mode" = xvfb ] && [ "$detach" = 1 ]; then
    mkdir -p "$outdir"
    rm -f "$result" "$result.done"
    log="$outdir/$label.log"
    setsid nohup "$SELF" "${args[@]}" --detached-child > "$log" 2>&1 < /dev/null &
    echo "started in the background; log $log"
    echo "result $result (exit code in $result.done)"
    exit 0
fi

if [ "$mode" = xvfb ] && [ "${NATRON_IN_CONTAINER:-}" != 1 ]; then
    "$DEVSHELL" "$SELF" "${args[@]}" --wait
    rc=$?
    # The container writes .done itself; this covers a devshell that never reached it.
    [ -f "$result.done" ] || echo "$rc" > "$result.done"
    exit "$rc"
fi

mkdir -p "$outdir"
work="$outdir/$label"
mkdir -p "$work"
rm -f "$result" "$result.done"

done_with() {
    echo "$1" > "$result.done"
    echo "result $result (exit $1)"
    exit "$1"
}

export NATRON_GUI_TEST_OUT="$work" GUI_TEST_TIMEOUT="$timeout"
export FOREST_STAGE="$stage" FOREST_RESULT="$result" FOREST_LABEL="$label" FOREST_MODES="$modes" FOREST_STEPS="$steps"
export FOREST_REPS="$reps" FOREST_PITCH_DEG="$pitch" FOREST_BBOX_LEVELS="$bbox_levels" FOREST_LOAD_PAYLOADS="$load_payloads"
export FOREST_SETTLE_S="$settle_s" FOREST_SETTLE_RSS_MB="$settle_rss_mb" FOREST_MODE_LIMIT_S="$mode_limit_s"
export FOREST_STEP_TIMEOUT_S="$step_timeout_s"

cd "$ROOT" || done_with 2

if [ "$mode" = xvfb ]; then
    lock="$ROOT/build/bench/gui/.xvfb.lock"
    mkdir -p "$(dirname "$lock")"
    exec 9> "$lock"
    if ! flock -n 9; then
        echo "another --xvfb run holds $lock; waiting"
        flock 9
    fi
    Tests/gui/run-gui-test.sh tools/bench/forest/bench_viewer.py "$natron"
    done_with $?
fi

export GUI_TEST_HOST_DISPLAY="${DISPLAY:-:0}" DISPLAY="${DISPLAY:-:0}" BENCH_GPU=1 NATRON_MAIN_HEARTBEAT=1
export APPIMAGE_EXTRACT_AND_RUN=1 QT_SCALE_FACTOR=1
cache="$outdir/shader-cache"
mkdir -p "$cache"
export __GL_SHADER_DISK_CACHE=1 __GL_SHADER_DISK_CACHE_PATH="$cache" __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1
export MESA_SHADER_CACHE_DIR="$cache"
if command -v nvidia-smi > /dev/null 2>&1; then
    timeout 10 nvidia-smi --query-gpu=name,driver_version,memory.total,memory.used --format=csv > "$result.gpu.txt" 2>&1
fi

vram_device="$(tools/bench/sample_vram.sh --pick 2> /dev/null)" || vram_device=""
Tests/gui/run-gui-test.sh tools/bench/forest/bench_viewer.py "$natron" &
bench=$!
sampler=""
if [ -n "$vram_device" ]; then
    tools/bench/sample_vram.sh "$vram_device" "${VRAM_INTERVAL_S:-0.25}" "$result.vram" "$bench" 2> /dev/null &
    sampler=$!
else
    echo "vram: no amdgpu card and no nvidia-smi GPU; running without VRAM samples" >&2
fi
wait "$bench"
rc=$?
[ -n "$sampler" ] && wait "$sampler"
if [ -n "$sampler" ] && [ -s "$result.vram" ] && [ -s "$result" ]; then
    python3 -I tools/bench/heavy_scene_vram.py "$result.vram" "$result" "$label" || echo "vram: could not add the samples to the records" >&2
fi
done_with "$rc"

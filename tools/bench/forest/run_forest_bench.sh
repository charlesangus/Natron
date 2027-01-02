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
#   --modes M[,M...]     bbox, budgeted, full (default all three, in that order); keep full last, since a
#                        Full draw too big for the GPU spoils Storm's later passes in the same run
#   --steps N            mouse moves per 360 degree orbit (default 90; 900 must divide by it, moves of 4 px or more)
#   --reps N             orbits per mode (default 1)
#   --pitch DEG          elevation change after framing the stage (default 0)
#   --bbox-levels N      USDRead Levels for the bbox mode (default 1)
#   --load-payloads      budgeted and full draw with Geometry (Load Payloads); the stage opens in budgeted and
#                        the open record waits for every payload, so no mode times the load
#   --open-draw M        the mode the stage opens in (default budgeted with --load-payloads, else the first mode);
#                        full is refused unless --allow-open-full, as it spoils every mode after it
#   --allow-open-full    accept --open-draw full, for diagnosing the Full draw itself
#   --settle-s S         quiet time before a mode's orbit (default 3; Island wants 20)
#   --settle-rss-mb MB   restart the settle window while RSS grows this much (default 0; Island wants 256)
#   --settle-timeout-s S the longest settle wait, the open's load included (default 900; Island wants 1800)
#   --min-rss-mb MB      records that settled below this RSS get result "fail" (default 0, off; Island: 25000)
#   --no-shots           no screen grab per mode
#   --mode-limit-s S     a mode's orbits stop and are marked truncated after S seconds (default 480)
#   --step-timeout-s S   the longest wait for one step's frame (default 60)
#   --timeout S          the whole Natron run's limit (default 2400)
#   --sample             --host only: gdb stack samples of Natron, every thread, while a sampled mode runs
#                        (its switch, settle and orbit; never the open), into <result>.stacks. Each sample stops
#                        the process, so a sampled run's frame times are for diagnosis, not for the report
#   --sample-modes M,... the modes sampled (default all)
#   --sample-interval S  seconds between samples (default 1)
#   --symbols PATH       with --sample: the natron-symbols.tar.gz of a --debug-symbols AppImage, or the
#                        directory it unpacks to; gdb names Natron's frames from it. Without it, only the
#                        libraries' exported symbols are named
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
# say, not a failed run. It turns vsync off (NATRON_GL_SWAP_INTERVAL=0, __GL_SYNC_TO_VBLANK=0), or every
# frame waits for the display's refresh, and the profile spans on (NATRON_BUDGET_PROFILE=1,
# NATRON_DRAW_STATE_TIMING=1, NATRON_GPU_TIMER_EAGER=1); each can be overridden from the environment, and
# the records say what was set.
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
step_timeout_s=60 timeout=2400 detach=1 open_draw="" settle_timeout_s=900 min_rss_mb=0 shots=1
sample=0 sample_modes="" sample_interval=1 symbols="" allow_open_full=0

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
        --open-draw) open_draw="$2"; shift ;;
        --allow-open-full) allow_open_full=1 ;;
        --settle-timeout-s) settle_timeout_s="$2"; shift ;;
        --min-rss-mb) min_rss_mb="$2"; shift ;;
        --no-shots) shots=0 ;;
        --sample) sample=1 ;;
        --sample-modes) sample_modes="$2"; shift ;;
        --sample-interval) sample_interval="$2"; shift ;;
        --symbols) symbols="$(absolute "$2")"; shift ;;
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
[ "$sample" = 0 ] || [ "$mode" = host ] || { echo "--sample needs --host" >&2; exit 2; }
if [ "$open_draw" = full ] && [ "$allow_open_full" = 0 ]; then
    echo "--open-draw full spoils every mode's Storm numbers if the Full draw is too big for the GPU;" \
        "give --allow-open-full to run it anyway" >&2
    exit 2
fi
case ",$modes," in
    *,full,*,*) echo "warning: full is not the last of --modes $modes; the modes after it are suspect" \
        "if its draw is too big for the GPU" >&2 ;;
esac
[ -n "$label" ] || label="$(basename "$stage" | sed 's/\.[^.]*$//')-$mode"
result="$outdir/$label.jsonl"

# Normalised, so the detached or in-container re-run sees absolute paths.
args=("--$mode" --stage "$stage" --label "$label" --out "$outdir" --modes "$modes" --steps "$steps" --reps "$reps"
      --pitch "$pitch" --bbox-levels "$bbox_levels" --settle-s "$settle_s" --settle-rss-mb "$settle_rss_mb"
      --mode-limit-s "$mode_limit_s" --step-timeout-s "$step_timeout_s" --timeout "$timeout"
      --settle-timeout-s "$settle_timeout_s" --min-rss-mb "$min_rss_mb")
[ -n "$appimage" ] && args+=(--appimage "$appimage")
[ "$load_payloads" = 1 ] && args+=(--load-payloads)
[ -n "$open_draw" ] && args+=(--open-draw "$open_draw")
[ "$allow_open_full" = 1 ] && args+=(--allow-open-full)
[ "$shots" = 0 ] && args+=(--no-shots)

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
export FOREST_STEP_TIMEOUT_S="$step_timeout_s" FOREST_SETTLE_TIMEOUT_S="$settle_timeout_s" FOREST_MIN_RSS_MB="$min_rss_mb"
export FOREST_OPEN_DRAW="$open_draw" FOREST_SHOTS="$shots"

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
export NATRON_GL_SWAP_INTERVAL="${NATRON_GL_SWAP_INTERVAL:-0}" __GL_SYNC_TO_VBLANK="${__GL_SYNC_TO_VBLANK:-0}"
export NATRON_BUDGET_PROFILE="${NATRON_BUDGET_PROFILE:-1}" NATRON_DRAW_STATE_TIMING="${NATRON_DRAW_STATE_TIMING:-1}"
export NATRON_GPU_TIMER_EAGER="${NATRON_GPU_TIMER_EAGER:-1}"
cache="$outdir/shader-cache"
mkdir -p "$cache"
export __GL_SHADER_DISK_CACHE=1 __GL_SHADER_DISK_CACHE_PATH="$cache" __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1
export MESA_SHADER_CACHE_DIR="$cache"
if command -v nvidia-smi > /dev/null 2>&1; then
    timeout 10 nvidia-smi --query-gpu=name,driver_version,memory.total,memory.used --format=csv > "$result.gpu.txt" 2>&1
fi

stacks="$result.stacks"
sampling=0
if [ "$sample" = 1 ]; then
    rm -f "$stacks" "$stacks.err" "$stacks.pid" "$stacks.gate"
    if command -v gdb > /dev/null 2>&1; then
        sampling=1
    else
        echo "sample: gdb is not installed; running without stack samples" >&2
    fi
fi
if [ "$sampling" = 1 ] && [ -n "$symbols" ]; then
    if [ -d "$symbols" ]; then
        export GDB_DEBUG_DIR="$symbols"
    elif [ -f "$symbols" ] && mkdir -p "$outdir/symbols" && tar -C "$outdir/symbols" -xzf "$symbols"; then
        export GDB_DEBUG_DIR="$outdir/symbols"
    else
        echo "sample: could not use the symbols at $symbols; sampling without them" >&2
    fi
fi
if [ "$sampling" = 1 ]; then
    export FOREST_PID_FILE="$stacks.pid" FOREST_SAMPLE_GATE="$stacks.gate" FOREST_SAMPLE_MODES="$sample_modes"
    export FOREST_SYMBOLS="${GDB_DEBUG_DIR:-}"
    echo "sample: gdb every $sample_interval s while ${sample_modes:-every mode} runs, symbols ${GDB_DEBUG_DIR:-none}, into $stacks" >&2
fi

# Samples the Natron process whose launcher is $1 while the gate names a mode; never fails the run.
# sample_stacks_gdb.sh takes one sample a call, so the gate is read between samples.
sample_run() {
    local bench="$1" pid="" n=0 state rc
    : > "$stacks"
    : > "$stacks.err"
    while kill -0 "$bench" 2> /dev/null; do
        if [ -s "$stacks.pid" ]; then
            pid="$(head -n 1 "$stacks.pid")"
            kill -0 "$pid" 2> /dev/null && break
        fi
        pid=""
        sleep 0.2
    done
    [ -n "$pid" ] || return 0
    while kill -0 "$pid" 2> /dev/null; do
        state=idle
        [ -r "$stacks.gate" ] && read -r state < "$stacks.gate"
        if [ -z "$state" ] || [ "$state" = idle ]; then
            sleep 0.2
            continue
        fi
        tools/bench/sample_stacks_gdb.sh "$pid" 1 0 "$stacks.one" 2> /dev/null
        rc=$?
        [ -s "$stacks.one.err" ] && cat "$stacks.one.err" >> "$stacks.err"
        if [ "$rc" = 3 ] && [ "$n" = 0 ]; then
            echo "sample: gdb could not attach to $pid; no stacks" >> "$stacks.err"
            break
        fi
        sed "s/^=== SAMPLE 0 /=== SAMPLE $n /" "$stacks.one" >> "$stacks"
        n=$((n + 1))
        sleep "$sample_interval"
    done
    rm -f "$stacks.one" "$stacks.one.err"
    return 0
}

vram_device="$(tools/bench/sample_vram.sh --pick 2> /dev/null)" || vram_device=""
Tests/gui/run-gui-test.sh tools/bench/forest/bench_viewer.py "$natron" &
bench=$!
stack_sampler=""
if [ "$sampling" = 1 ]; then
    sample_run "$bench" &
    stack_sampler=$!
fi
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
if [ -n "$stack_sampler" ]; then
    wait "$stack_sampler"
    if [ -s "$stacks" ]; then
        echo "stacks: $(grep -c '^=== SAMPLE' "$stacks") samples in $stacks"
    else
        echo "stacks: none taken (see $stacks.err)"
    fi
fi
if [ -n "$sampler" ] && [ -s "$result.vram" ] && [ -s "$result" ]; then
    python3 -I tools/bench/heavy_scene_vram.py "$result.vram" "$result" "$label" || echo "vram: could not add the samples to the records" >&2
fi
# An NVIDIA Xid line tells a GPU reset or watchdog kill apart from a draw Storm silently dropped; release
# builds log nothing of either.
if kernel_log="$(dmesg 2>&1)"; then
    printf '%s\n' "$kernel_log" | grep -i xid > "$result.xid.txt" || echo "no Xid lines in dmesg" > "$result.xid.txt"
else
    echo "dmesg not readable: ${kernel_log%%$'\n'*}" > "$result.xid.txt"
fi
done_with "$rc"

#!/usr/bin/env bash
# Particle solver sweep: each config of a preset through particle_gpu_bench.sh, once per AppImage
# and repetition, the before and after AppImages interleaved so drift hits both alike.
#
#   tools/bench/particle_gpu_sweep.sh <preset> <out-dir> <before.AppImage> [<after.AppImage>]
#   tools/bench/particle_gpu_sweep.sh --list [<preset>...]
#
# Presets:
#   quick      one GPU config, for probing a VM
#   baseline   surface at 1M x substeps {1,4,8} x rates {0, 5k, 1M}/s; points, surface and volume at
#              1M, 4 substeps, 1M/s; 100k, 1M and 5M at 4 substeps, 1M/s; the CPU at 100k and 1M,
#              4 substeps, 1M/s
#   option-a   transfers: whole-state upload and readback, without and with births
#   option-b   births: emitter copies, count syncs and the waits around them
#   option-c   births per substep, at 1, 4 and 8 substeps
#   option-d   CPU birth sampling, per emission type and count
#
# A config of 5M particles runs only when nvidia-smi reports at least 12 GB of free device memory;
# otherwise it is recorded as skipped. --list prints each preset's configs and its estimated time
# from BENCH_FRAMES and BENCH_REPS, for one AppImage and for two.
#
# Every run's record, with config, build (before or after) and rep added, is appended to
# <out-dir>/<preset>.jsonl; particle_gpu_table.py turns it into a table. Per-run outputs and logs
# are under <out-dir>/runs/<config>/<build>-r<rep>, the device and CPU in <out-dir>/sweep-host.txt.
# Each AppImage is extracted once into BENCH_APPS_DIR/<build> (default .bench-apps beside the
# output directory), so results stay small.
#
# Environment:
#   BENCH_FRAMES   frames per run (default 48: two seconds at 24 fps)
#   BENCH_REPS     runs per config and AppImage (default 3)
#   BENCH_GPU_MODE NATRON_GPU of the GPU configs (default auto)
#   BENCH_SOURCE_POINTS, BENCH_WARMUP_FRAMES  passed to particle_gpu_bench.py
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
FRAMES=${BENCH_FRAMES:-48}
REPS=${BENCH_REPS:-3}
GPU_MODE=${BENCH_GPU_MODE:-auto}
FREE_GB_FOR_5M=12

# Prints the configs of preset $2, one per line: name emission particles substeps rate mode.
# With "list" as $1 it prints them with the estimate instead.
configs() {
    python3 -I - "$1" "$2" "$FRAMES" "$REPS" <<'PY'
import sys

what, preset, frames, reps = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
M = 1000000


def count_name(n):
    return "%dM" % (n // M) if n % M == 0 else "%dk" % (n // 1000)


def rate_name(r):
    if r == 0:
        return "0"
    return count_name(r) if r % 1000 == 0 else str(r)


def config(emission, particles, substeps, rate, mode="gpu"):
    name = "%s-%s-s%d-r%s" % (emission, count_name(particles), substeps, rate_name(rate))
    if mode == "cpu":
        name += "-cpu"
    return (name, emission, particles, substeps, rate, mode)


def baseline():
    out = []
    for substeps in (1, 4, 8):
        for rate in (0, 5000, M):
            out.append(config("surface", M, substeps, rate))
    for emission in ("points", "surface", "volume"):
        out.append(config(emission, M, 4, M))
    for particles in (100000, M, 5 * M):
        out.append(config("surface", particles, 4, M))
    for particles in (100000, M):
        out.append(config("surface", particles, 4, M, "cpu"))
    return out


PRESETS = {
    "quick": lambda: [config("surface", 100000, 4, M)],
    "baseline": baseline,
    "option-a": lambda: [config("surface", M, 1, 0), config("surface", M, 4, 0), config("surface", M, 1, M),
                         config("surface", M, 4, M), config("surface", 5 * M, 4, 0)],
    "option-b": lambda: [config("surface", M, 4, M), config("surface", M, 8, M), config("points", M, 4, M),
                         config("volume", M, 4, M), config("surface", M, 4, 5000)],
    "option-c": lambda: [config("surface", M, 1, M), config("surface", M, 4, M), config("surface", M, 8, M),
                         config("points", M, 8, M), config("volume", M, 8, M)],
    "option-d": lambda: [config("points", M, 4, M), config("surface", M, 4, M), config("volume", M, 4, M),
                         config("surface", 100000, 4, M), config("surface", 5 * M, 4, M)],
}

# A rough cost model, in seconds per run: process start and graph build, then per frame a fixed
# cost, the solve per million particles and substep, today's whole-state transfers per million
# particles, and the births on the CPU. Refit it to the baseline once measured.
START_S = 15.0
FRAME_MS = 15.0
GPU_SUBSTEP_MS_PER_M = 25.0
GPU_TRANSFER_MS_PER_M = 150.0
CPU_SUBSTEP_MS_PER_M = 120.0
BIRTH_MS_PER_K = {"points": 0.5, "surface": 1.0, "volume": 3.0}
FPS = 24.0


def run_seconds(c):
    _, emission, particles, substeps, rate, mode = c
    m = particles / float(M)
    births_k = rate / FPS / 1000.0
    if mode == "cpu":
        frame = FRAME_MS + CPU_SUBSTEP_MS_PER_M * m * substeps
    else:
        frame = FRAME_MS + GPU_SUBSTEP_MS_PER_M * m * substeps + GPU_TRANSFER_MS_PER_M * m
    frame += BIRTH_MS_PER_K[emission] * births_k
    return START_S + frames * frame / 1000.0


if preset not in PRESETS:
    sys.exit("unknown preset %r; presets: %s" % (preset, " ".join(PRESETS)))
cs = PRESETS[preset]()
seen = set()
unique = []
for c in cs:
    if c[0] not in seen:
        seen.add(c[0])
        unique.append(c)

if what == "run":
    for c in unique:
        print(" ".join(str(v) for v in c))
    sys.exit(0)

total = 0.0
print("%s: %d configs, %d frames, %d reps" % (preset, len(unique), frames, reps))
print("  %-24s %-8s %10s %9s %10s %5s %10s" % ("config", "emission", "particles", "substeps", "rate/s", "mode", "run s"))
for c in unique:
    s = run_seconds(c)
    total += s
    print("  %-24s %-8s %10d %9d %10d %5s %10.0f" % (c[0], c[1], c[2], c[3], c[4], c[5], s))
print("  estimate: %.0f min with one AppImage, %.0f min with two" % (total * reps / 60.0, 2 * total * reps / 60.0))
PY
}

if [ "${1:-}" = "--list" ]; then
    shift
    presets=("$@")
    [ ${#presets[@]} -gt 0 ] || presets=(quick baseline option-a option-b option-c option-d)
    status=0
    for preset in "${presets[@]}"; do
        configs list "$preset" || status=1
    done
    exit $status
fi

if [ $# -lt 3 ]; then
    echo "usage: $0 <preset> <out-dir> <before.AppImage> [<after.AppImage>]" >&2
    echo "       $0 --list [<preset>...]" >&2
    exit 2
fi
PRESET=$1
OUT=$(realpath -m "$2")
BEFORE=$(realpath "$3")
AFTER=${4:+$(realpath "$4")}

CONFIGS=$(configs run "$PRESET") || exit 2
APPS="${BENCH_APPS_DIR:-$(dirname "$(realpath "$OUT")")/.bench-apps}"
mkdir -p "$OUT/runs" "$APPS"
RESULTS="$OUT/$PRESET.jsonl"

{
    nvidia-smi --query-gpu=name,driver_version,memory.total,memory.free --format=csv,noheader 2> /dev/null || echo "no nvidia-smi"
    lscpu 2> /dev/null | grep -E '^(Model name|CPU\(s\)):' || true
    free -g 2> /dev/null | grep -E '^Mem:' || true
} > "$OUT/sweep-host.txt"
configs list "$PRESET" | tee "$OUT/$PRESET.plan.txt"

# Extracts AppImage $2 once into BENCH_APPS_DIR/$1 and prints its AppRun.
extract() {
    local dir="$APPS/$1"
    if [ ! -x "$dir/squashfs-root/AppRun" ]; then
        mkdir -p "$dir"
        chmod +x "$2" 2> /dev/null
        (cd "$dir" && "$2" --appimage-extract > /dev/null) || return 1
    fi
    echo "$dir/squashfs-root/AppRun"
}

builds=(before)
declare -A APPRUN
APPRUN[before]=$(extract before "$BEFORE") || { echo "could not extract $BEFORE" >&2; exit 1; }
if [ -n "$AFTER" ]; then
    builds+=(after)
    APPRUN[after]=$(extract after "$AFTER") || { echo "could not extract $AFTER" >&2; exit 1; }
fi

free_gb() {
    local mb
    mb=$(nvidia-smi --query-gpu=memory.free --format=csv,noheader,nounits 2> /dev/null | head -n 1 | tr -dc '0-9')
    [ -n "$mb" ] && echo $((mb / 1024))
}

# Appends the records of run directory $1 to RESULTS with the config's fields, or one record saying
# why there are none.
record() {
    python3 -I - "$RESULTS" "$@" <<'PY'
import json
import os
import sys

results, run_dir, preset, name, emission, particles, substeps, rate, mode, build, rep, code, skipped = sys.argv[1:]
extra = {
    "preset": preset, "config": name, "config_emission": emission, "config_particles": int(particles),
    "config_substeps": int(substeps), "config_rate": float(rate), "config_mode": mode,
    "build": build, "rep": int(rep), "exit": int(code),
}
rows = []
path = os.path.join(run_dir, "results.jsonl") if run_dir else ""
if path and os.path.exists(path):
    for line in open(path):
        if line.strip():
            row = json.loads(line)
            row.update(extra)
            rows.append(row)
if not rows:
    row = dict(extra)
    if skipped:
        row["skipped"] = skipped
    else:
        row["failed"] = True
    rows.append(row)
with open(results, "a") as f:
    for row in rows:
        f.write(json.dumps(row) + "\n")
PY
}

while read -r name emission particles substeps rate mode; do
    [ -n "$name" ] || continue
    if [ "$particles" -ge 5000000 ]; then
        gb=$(free_gb)
        if [ -z "$gb" ] || [ "$gb" -lt "$FREE_GB_FOR_5M" ]; then
            why="needs ${FREE_GB_FOR_5M} GB of free device memory, nvidia-smi reports ${gb:-none}"
            echo "skip $name: $why"
            record "" "$PRESET" "$name" "$emission" "$particles" "$substeps" "$rate" "$mode" "-" 0 0 "$why"
            continue
        fi
    fi
    nvmode=$GPU_MODE
    [ "$mode" = cpu ] && nvmode=off
    for rep in $(seq 1 "$REPS"); do
        for build in "${builds[@]}"; do
            dir="$OUT/runs/$name/$build-r$rep"
            mkdir -p "$dir"
            echo "$(date +%T) $name $build rep $rep"
            BENCH_PARTICLES=$particles BENCH_SUBSTEPS=$substeps BENCH_BIRTH_RATE=$rate BENCH_EMISSION=$emission \
                BENCH_FRAMES=$FRAMES BENCH_MODES=$nvmode BENCH_LABEL="$name" BENCH_APPIMAGE_ARGS="" \
                BENCH_TIMEOUT_S=${BENCH_TIMEOUT_S:-1800} \
                bash "$HERE/particle_gpu_bench.sh" "${APPRUN[$build]}" "$dir" < /dev/null > "$dir/sweep.log" 2>&1
            code=$?
            [ "$code" -eq 0 ] || echo "  exited with $code, see $dir/sweep.log" >&2
            record "$dir" "$PRESET" "$name" "$emission" "$particles" "$substeps" "$rate" "$mode" "$build" "$rep" "$code" ""
        done
    done
done <<< "$CONFIGS"

python3 -I "$HERE/particle_gpu_table.py" "$RESULTS"

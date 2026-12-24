#!/usr/bin/env bash
# Particle solver, CPU against the GPU resident path: the same scene in two NatronRenderer runs
# (tools/bench/particle_gpu_bench.py), NATRON_GPU=off and then auto, with a summary of both.
#
#   tools/bench/particle_gpu_bench.sh <Natron.AppImage> [out-dir]
#
# Run it on a host with a hardware Vulkan GPU and a display (DISPLAY set, or xvfb-run is used).
#
# Environment:
#   BENCH_PARTICLES, BENCH_FRAMES, BENCH_RAMP_FRAMES, BENCH_SUBSTEPS, BENCH_INTERACT,
#   BENCH_INTERACT_RADIUS, BENCH_EMISSION, BENCH_BIRTH_RATE, BENCH_SOURCE_POINTS,
#   BENCH_WARMUP_FRAMES    the scene, as in particle_gpu_bench.py
#   BENCH_GPU_MODE         NATRON_GPU of the second run (default auto; force also allows a software device)
#   BENCH_MODES            runs, in order (default "off auto")
#   BENCH_LABEL            free text stored with every record
#   BENCH_APPIMAGE_ARGS    arguments for the AppImage runtime (default "--appimage-extract-and-run"; set
#                          it empty to run a NatronRenderer binary)
#   BENCH_TIMEOUT_S        per-run limit (default 900)
#
# The AppImage runs with LD_LIBRARY_PATH removed: a host Qt on that path shadows the one inside.
# The solver frames are not counted by the application: the summary reports the "Ran on the CPU"
# notes a fallback logs, and, with nvidia-smi, the peak device memory a run added, which is zero
# when the solver never went resident on the GPU.
# Results land in <out-dir>/results.jsonl, one log per run in <out-dir>/logs, and each run's
# per-frame solve profile (NATRON_PARTICLE_PROFILE) in <out-dir>/logs/<mode>.profile.jsonl.
set -uo pipefail

APPIMAGE=${1:-}
if [ -z "$APPIMAGE" ]; then
    echo "usage: $0 <Natron.AppImage> [out-dir]" >&2
    exit 2
fi
APPIMAGE=$(realpath "$APPIMAGE")
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$(realpath -m "${2:-$REPO/build/bench/particle-gpu}")
MODES=${BENCH_MODES:-off ${BENCH_GPU_MODE:-auto}}
read -r -a APPIMAGE_ARGV <<<"${BENCH_APPIMAGE_ARGS---appimage-extract-and-run}"

mkdir -p "$OUT/logs" "$OUT/work"
: > "$OUT/results.jsonl"

with_display() {
    if [ -z "${DISPLAY:-}" ] && command -v xvfb-run > /dev/null; then
        xvfb-run --auto-servernum "$@"
    else
        "$@"
    fi
}

vram_used_mb() {
    nvidia-smi --query-gpu=memory.used --format=csv,noheader,nounits 2> /dev/null | head -n 1 | tr -dc '0-9'
}

# Writes the peak of vram_used_mb to $1 every 0.5 s until killed.
vram_sample() {
    local peak=0 v
    while :; do
        v=$(vram_used_mb)
        if [ -n "$v" ] && [ "$v" -gt "$peak" ]; then
            peak=$v
            echo "$peak" > "$1"
        fi
        sleep 0.5
    done
}

GPU_NAME=$(nvidia-smi --query-gpu=name --format=csv,noheader 2> /dev/null | head -n 1)
: > "$OUT/devices.txt"

for mode in $MODES; do
    log="$OUT/logs/$mode.log"
    peak_file="$OUT/logs/$mode.vram"
    base=$(vram_used_mb)
    echo "${base:-0}" > "$peak_file"
    vram_sample "$peak_file" &
    sampler=$!
    (cd "$REPO" && with_display env -u LD_LIBRARY_PATH NATRON_GPU="$mode" NATRON_CACHE_DISK_TIER=off \
        XDG_CACHE_HOME="$OUT/cache-$mode" BENCH_WORK_DIR="$OUT/work" BENCH_OUT="$OUT/results.jsonl" \
        BENCH_LABEL="${BENCH_LABEL:-}" NATRON_PARTICLE_PROFILE="$OUT/logs/$mode.profile.jsonl" \
        timeout "${BENCH_TIMEOUT_S:-900}" "$APPIMAGE" "${APPIMAGE_ARGV[@]}" -b tools/bench/particle_gpu_bench.py) > "$log" 2>&1
    code=$?
    kill "$sampler" 2> /dev/null
    wait "$sampler" 2> /dev/null
    echo "$mode vram_base_mb=${base:-na} vram_peak_mb=$(cat "$peak_file") exit=$code" >> "$OUT/devices.txt"
    [ "$code" -eq 0 ] || echo "NATRON_GPU=$mode exited with $code, see $log" >&2
done

python3 -I - "$OUT" "${GPU_NAME:-unknown}" <<'PY'
import json
import os
import sys

out, gpu_name = sys.argv[1], sys.argv[2]
rows = [json.loads(line) for line in open(os.path.join(out, "results.jsonl")) if line.strip()]
if not rows:
    sys.exit("no results, see %s/logs" % out)
devices = {}
for line in open(os.path.join(out, "devices.txt")):
    parts = line.split()
    devices[parts[0]] = dict(p.split("=") for p in parts[1:])


def fallback_notes(mode):
    try:
        text = open(os.path.join(out, "logs", mode + ".log"), errors="replace").read()
    except OSError:
        return "n/a"
    return str(text.count("Ran on the CPU"))


first = rows[0]
print("GPU device: %s" % gpu_name)
rate = first.get("birth_rate")
print("%d particles, %d frames, %d substep(s), interact=%s, %s emission, birth rate %s, %d warm-up frame(s)%s" % (
    first["particles"], first["frames"], first["substeps"], first["interact"], first.get("emission", "surface"),
    "ramp" if rate is None else "%g/s" % rate, first.get("warmup_frames", 0), "" if first.get("settled", True) else " (not settled)"))
print("%-6s %10s %10s %10s %10s %10s %12s %10s" % ("gpu", "mean ms", "median ms", "p95 ms", "first ms", "total s", "vram +MB", "fallbacks"))
by_mode = {}
for r in rows:
    mode = r["gpu"]
    by_mode[mode] = r
    d = devices.get(mode, {})
    try:
        added = int(d["vram_peak_mb"]) - int(d["vram_base_mb"])
    except (KeyError, ValueError):
        added = "n/a"
    print("%-6s %10.1f %10.1f %10.1f %10.1f %10.2f %12s %10s" % (
        mode, r["frame_mean_ms"], r["frame_median_ms"], r["frame_p95_ms"], r["frame_first_ms"], r["total_s"], added, fallback_notes(mode)))
print("after the warm-up, per frame:")
print("%-6s %10s %10s %10s %10s %10s %10s %10s %8s %9s" % (
    "gpu", "steady ms", "solve ms", "upload ms", "readbk ms", "wait ms", "birth ms", "record ms", "submits", "resident"))
for mode, r in by_mode.items():
    def field(key, fmt="%.1f"):
        return fmt % r[key] if key in r else "n/a"
    print("%-6s %10s %10s %10s %10s %10s %10s %10s %8s %9s" % (
        mode, field("steady_mean_ms"), field("solve_ms"), field("upload_ms"), field("readback_ms"), field("wait_ms"),
        field("birth_cpu_ms"), field("record_ms"), field("submits"), field("resident_hits", "%d")))
cpu = by_mode.get("off")
gpu = [r for m, r in by_mode.items() if m != "off"]
if cpu and gpu:
    g = gpu[0]
    print("speedup (CPU/GPU): mean %.2fx, median %.2fx, total %.2fx" % (
        cpu["frame_mean_ms"] / g["frame_mean_ms"], cpu["frame_median_ms"] / g["frame_median_ms"], cpu["total_s"] / g["total_s"]))
    if g["frame_median_ms"] > 0.9 * cpu["frame_median_ms"]:
        print("warning: the GPU run is within 10%% of the CPU run; check that the solver went resident (vram +MB, logs/%s.log)" % g["gpu"])
PY

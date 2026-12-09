#!/usr/bin/env bash
# Diagnoses the unrolled SEA-RAFT ncnn models on a GPU VM, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/flowdiag-vm.sh [INPUT_DIR]
# INPUT_DIR (default /root/work/flowdiag) holds
#   onnx/model_i<K>.onnx               the packaged model
#   onnx/model_i<K>.ncnn-source.onnx   the graph pnnx converted
#   ncnn/model_i<K>.ncnn.param         optional, with model_i<K>.ncnn.bin; a count missing either file is
#                                      converted again from its ncnn-source.onnx at TRACE_SIZES
# OUT (default /root/work/out) gets $OUT/flowdiag/: summary.txt, steps.txt, probes.log, logs/, cases/<count>__<size>/,
# gdb/. COUNT (default 2), SIZES (default 256x192,384x256,1024x576), MORE_COUNTS (default 4,8), TIMING_SIZE
# (default 1024x576), TRACE_SIZES (default 256x192,384x256), REPS (default 3) may be set.
# Steps: preflight (nvidia-smi), venv, a probe with ncnn (exit 3 when the GPU is absent), convert (only what is missing),
# ortcmp (the packaged against the ncnn-source graph on ORT), sweep (ncnn-blob-compare.py --outputs-only on cpu
# and vk32 per size), gdb (the first crashing case rerun under gdb, plus the in-process run of it),
# more (outputs-only and a timed in-process run for MORE_COUNTS on vk32, only when cpu and vk32 both
# ran at some size). The GPU is probed before and after every step.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
IN=${1:-/root/work/flowdiag}
OUT_ROOT=${OUT:-/root/work/out}
OUT="$OUT_ROOT/flowdiag"
WORK=${WORK:-/root/work/flowdiag-work}
COUNT=${COUNT:-2}
SIZES=${SIZES:-256x192,384x256,1024x576}
MORE_COUNTS=${MORE_COUNTS:-4,8}
TIMING_SIZE=${TIMING_SIZE:-1024x576}
TRACE_SIZES=${TRACE_SIZES:-256x192,384x256}
REPS=${REPS:-3}
BC="$REPO/tools/ai/ncnn-blob-compare.py"
GLUE="$HERE/flowdiag.py"

mkdir -p "$OUT/logs" "$OUT/cases" "$OUT/gdb" "$WORK" "$IN/ncnn"
STEPS="$OUT/steps.txt"
PROBES="$OUT/probes.log"
: >"$STEPS"
: >"$PROBES"

export DEBIAN_FRONTEND=noninteractive
if ! command -v gdb >/dev/null 2>&1 || ! command -v curl >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl gdb >/dev/null
fi

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"

probe() {
    local label=$1 rc=0
    {
        echo "== $(date -u +%FT%TZ) probe $label"
        nvidia-smi --query-gpu=name,driver_version,memory.used,memory.total,temperature.gpu --format=csv,noheader 2>&1 ||
            echo "nvidia-smi failed"
        ls -l /dev/nvidia* 2>&1
        echo "-- vulkaninfo DISPLAY=:0"
        DISPLAY=:0 timeout 60 vulkaninfo --summary 2>&1 | grep -E 'deviceName|driverInfo|ERROR|failed' || echo "none"
        echo "-- vulkaninfo no DISPLAY"
        env -u DISPLAY timeout 60 vulkaninfo --summary 2>&1 | grep -E 'deviceName|driverInfo|ERROR|failed' || echo "none"
        echo "-- ncnn"
        [ -x "$PY" ] && env -u DISPLAY timeout 60 "$PY" -I -c \
            'import ncnn; r = ncnn.create_gpu_instance(); print("create_gpu_instance", r, "gpu_count", ncnn.get_gpu_count()); ncnn.destroy_gpu_instance()' 2>&1
        rc=$?
        echo "ncnn probe exit $rc"
    } >>"$PROBES" 2>&1
    tail -n 25 "$PROBES" | grep -E 'ncnn probe|gpu_count' | tail -n 2
    return "$rc"
}

step() {
    local name=$1
    shift
    probe "before $name"
    echo "== $name"
    "$@" 2>&1 | tee "$OUT/logs/$name.log"
    local rc=${PIPESTATUS[0]}
    echo "$name $rc $(date -u +%FT%TZ)" >>"$STEPS"
    probe "after $name"
    return "$rc"
}

{
    nvidia-smi 2>&1 | head -n 20
    lscpu | sed -n 's/^Model name:\s*//p'
    echo "logical CPUs: $(nproc)"
    free -g | sed -n 2p
} >"$OUT/machine.txt" 2>&1

echo "== preflight"
if ! nvidia-smi -L >"$OUT/logs/preflight.log" 2>&1; then
    cat "$OUT/logs/preflight.log"
    echo "preflight 3 nvidia-smi found no GPU" >>"$STEPS"
    echo "GPU absent at start; aborting" >&2
    exit 3
fi
step venv setup_convcheck_venv || exit 2
probe "preflight with ncnn"
if ! grep -q 'gpu_count [1-9]' "$PROBES"; then
    tail -n 30 "$PROBES"
    echo "preflight 3 ncnn sees no Vulkan device" >>"$STEPS"
    echo "GPU absent at start; aborting" >&2
    exit 3
fi
echo "preflight 0" >>"$STEPS"

convert_missing() {
    local k src=$1 rc=0
    for k in ${src//,/ }; do
        local stem="model_i$k"
        if [ -s "$IN/ncnn/$stem.ncnn.param" ] && [ -s "$IN/ncnn/$stem.ncnn.bin" ]; then
            echo "$stem: provided"
            continue
        fi
        "$PY" -I "$GLUE" pnnx "$IN/onnx/$stem.ncnn-source.onnx" "$IN/ncnn" "$stem" "$TRACE_SIZES" || rc=1
    done
    return "$rc"
}
ALL_COUNTS="$COUNT,$MORE_COUNTS"
step convert convert_missing "$ALL_COUNTS"

step ortcmp "$PY" -I "$GLUE" ortcmp "$IN/onnx/model_i$COUNT.onnx" "$IN/onnx/model_i$COUNT.ncnn-source.onnx" "${SIZES%%,*}"

SRC_ONNX="$IN/onnx/model_i$COUNT.ncnn-source.onnx"
PARAM="$IN/ncnn/model_i$COUNT.ncnn.param"
BIN="$IN/ncnn/model_i$COUNT.ncnn.bin"

bc_cmd() {
    local onnx=$1 param=$2 bin=$3 size=$4 modes=$5 work=$6
    BC_CMD=("$PY" -I "$BC" --onnx "$onnx" --param "$param" --bin "$bin" --outputs-only --modes "$modes" --work "$work")
    local s
    while IFS= read -r s; do
        BC_CMD+=(--shape "$s")
    done < <("$PY" -I "$GLUE" shapes "$onnx" "$size")
}

run_case() {
    local label=$1 onnx=$2 param=$3 bin=$4 size=$5 modes=$6
    local dir="$OUT/cases/${label}__$size"
    mkdir -p "$dir"
    bc_cmd "$onnx" "$param" "$bin" "$size" "$modes" "$dir/work"
    printf '%q ' "${BC_CMD[@]}" >"$dir/cmd.txt"
    echo >>"$dir/cmd.txt"
    echo "== case $label $size $modes ($(date -u +%FT%TZ))"
    "${BC_CMD[@]}" >"$dir/log.txt" 2>&1
    echo $? >"$dir/rc"
    tail -n 6 "$dir/log.txt"
}

sweep() {
    local size
    for size in ${SIZES//,/ }; do
        probe "before case i$COUNT $size"
        run_case "i$COUNT" "$SRC_ONNX" "$PARAM" "$BIN" "$size" cpu,vk32
        rm -rf "$OUT/cases/i${COUNT}__$size/work/ort-tensors"
    done
}
step sweep sweep

"$PY" -I "$GLUE" summary "$OUT/cases" "$OUT/summary.txt" >/dev/null

first_crash() {
    local size mode
    for size in ${SIZES//,/ }; do
        for mode in cpu vk32; do
            if grep -q "^  $mode: FAILED the ncnn process died" "$OUT/cases/i${COUNT}__$size/log.txt" 2>/dev/null; then
                echo "$size $mode"
                return 0
            fi
        done
    done
    return 1
}

gdb_case() {
    local crash size mode
    if ! crash=$(first_crash); then
        echo "no crashing case in the sweep; nothing to trace"
        return 0
    fi
    read -r size mode <<<"$crash"
    echo "first crash: i$COUNT $size $mode"
    local dir="$OUT/gdb/i${COUNT}__${size}__$mode"
    mkdir -p "$dir"
    bc_cmd "$SRC_ONNX" "$PARAM" "$BIN" "$size" "$mode" "$dir/work"
    printf '%q ' gdb -batch -ex "set pagination off" -ex "set follow-fork-mode child" -ex run -ex bt \
        -ex "thread apply all bt 30" --args "${BC_CMD[@]}" >"$dir/blob-compare-gdb-cmd.txt"
    timeout 3000 gdb -batch -ex "set pagination off" -ex "set follow-fork-mode child" -ex run -ex bt \
        -ex "thread apply all bt 30" --args "${BC_CMD[@]}" >"$dir/blob-compare-gdb.txt" 2>&1
    echo "blob-compare under gdb exit $?"
    timeout 3000 gdb -batch -ex "set pagination off" -ex run -ex bt -ex "thread apply all bt 30" --args \
        "$PY" -I "$GLUE" run --onnx "$SRC_ONNX" --param "$PARAM" --bin "$BIN" --size "$size" --mode "$mode" --reps 1 \
        >"$dir/in-process-gdb.txt" 2>&1
    echo "in-process run under gdb exit $?"
    grep -nE 'SIGSEGV|^#[0-9]+ ' "$dir/blob-compare-gdb.txt" | head -n 12
    grep -nE 'SIGSEGV|^#[0-9]+ ' "$dir/in-process-gdb.txt" | head -n 12
}
step gdb gdb_case

both_ran() {
    local size
    for size in ${SIZES//,/ }; do
        if [ "$size" = "$TIMING_SIZE" ] && "$PY" -I -c '
import json, sys
m = json.load(open(sys.argv[1]))["modes"]
sys.exit(0 if all(k in m and "error" not in m[k] for k in ("cpu", "vk32")) else 1)' \
            "$OUT/cases/i${COUNT}__$size/work/blob-compare-report.json" 2>/dev/null; then
            return 0
        fi
    done
    return 1
}

more_counts() {
    if ! both_ran; then
        echo "cpu and vk32 did not both run at $TIMING_SIZE; skipping $MORE_COUNTS"
        return 0
    fi
    local k
    for k in ${MORE_COUNTS//,/ }; do
        local stem="model_i$k"
        probe "before $stem"
        run_case "i$k" "$IN/onnx/$stem.ncnn-source.onnx" "$IN/ncnn/$stem.ncnn.param" "$IN/ncnn/$stem.ncnn.bin" \
            "$TIMING_SIZE" vk32
        rm -rf "$OUT/cases/i${k}__$TIMING_SIZE/work/ort-tensors"
        "$PY" -I "$GLUE" run --onnx "$IN/onnx/$stem.ncnn-source.onnx" --param "$IN/ncnn/$stem.ncnn.param" \
            --bin "$IN/ncnn/$stem.ncnn.bin" --size "$TIMING_SIZE" --mode vk32 --reps "$REPS" |
            tee "$OUT/timing-i$k.json"
    done
}
step more more_counts

"$PY" -I "$GLUE" summary "$OUT/cases" "$OUT/summary.txt" >/dev/null
{
    echo
    echo "timing (median of $REPS, vk32, in-process, $TIMING_SIZE):"
    cat "$OUT"/timing-i*.json 2>/dev/null
    echo
    echo "steps:"
    cat "$STEPS"
} >>"$OUT/summary.txt"
cat "$OUT/summary.txt"
exit 0

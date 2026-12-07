#!/usr/bin/env bash
# Converts, benches and stages the re-exported segmentation packages on a GPU VM, from the repo root
# (/root/work/repo):
#   bash tools/ai/reexport/convert-bench-vm.sh [reexport-segmentation.py options]
# Uses $OUT/reexport-manifest.json and $OUT/packages from an earlier reexport-vm.sh in the same session;
# when there is no manifest (or REEXPORT=1) it runs reexport-vm.sh first, with the options given.
# MODELS, OUT and WORK are as in encoders-vm.sh; REPS (default 3) is the bench's timed runs; RELEASE_BASE_URL
# is where the packages will be published.
#
# Writes to $OUT:
#   reference-src/<package>/   the original packages' .onnx and config.json (the ORT CPU reference)
#   convert/                   convert-ncnn-models.py on the re-export manifest, with its fragment
#   convert-repeat/            the same conversion again, compared file by file and zip by zip
#   bench/                     bench-inference.py's report and parity-filtered fragment
#   host-path-iou.json         SAM end to end: original on ORT CPU vs converted re-export on ncnn Vulkan
#   vulkan-before-host-path.txt  X server, vulkaninfo and NVIDIA kernel messages just before host-path-iou.py
#   staged/segmentation/       the kept models' .ncnn.dtmodel and re-exported .dtmodel, and the fragment
#   ncnn-reexport-segmentation-fragment.json, stage-report.json, bench-report.md, machine.txt, *.log
# Exits 0 when bench-report.md was written, whatever the models' verdicts; the steps' exit statuses
# are in the report.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
MODELS=${MODELS:-mask-object-sam21-tiny,mask-object-sam21-small,mask-object-sam21-base-plus,mask-object-segnext-b2hq}
REPS=${REPS:-3}
RELEASE_BASE_URL=${RELEASE_BASE_URL:-https://github.com/charlesangus/natron-models/releases/download/ncnn-models-2}
export OUT WORK MODELS

mkdir -p "$OUT"
STEPS="$OUT/convert-bench-steps.txt"
: >"$STEPS"

step() {
    local name=$1
    shift
    echo "== $name"
    "$@" 2>&1 | tee "$OUT/$name.log"
    local rc=${PIPESTATUS[0]}
    echo "$name $rc" >>"$STEPS"
    return "$rc"
}

if [ "${REEXPORT:-0}" = 1 ] || [ ! -f "$OUT/reexport-manifest.json" ]; then
    CONVERT_CHECK= step reexport bash "$HERE/reexport-vm.sh" "$@"
fi

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    mkdir -p "$WORK"
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi

CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
setup_venv() {
    mkdir -p "$CHECK_WORK"
    if [ ! -x "$PY" ]; then
        "$UV" venv -q --clear --python 3.12 "$CHECK_WORK/venv" || return 1
    fi
    # The pins of reexport-vm.sh's convert check, the converter and the bench.
    "$UV" pip install -q --python "$PY" --index-url https://download.pytorch.org/whl/cpu torch==2.6.0 &&
        "$UV" pip install -q --python "$PY" pnnx==20261020 onnx==1.23.2 onnxruntime==1.32.0 ncnn==1.0.20261020 \
            openvino==2026.5.0 numpy pillow tqdm &&
        "$UV" pip freeze --python "$PY" >"$OUT/pip-freeze-convcheck.txt"
}
step venv setup_venv

{
    nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>&1 || echo "no nvidia-smi"
    lscpu | sed -n 's/^Model name:\s*//p'
    echo "logical CPUs: $(nproc)"
    free -g | sed -n 2p
    if command -v vulkaninfo >/dev/null; then
        vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverInfo' || true
    fi
} >"$OUT/machine.txt"
cat "$OUT/machine.txt"

step bench-self-test "$PY" -I "$REPO/tools/ai/bench-inference.py" --self-test

step reference "$PY" -I "$HERE/stage-segmentation.py" reference --manifest "$REPO/Engine/Ai/data/ai_models.json" \
    --models "$MODELS" --dest "$OUT/reference-src" --cache-dir "$WORK/runs/package-cache"

rm -rf "${OUT:?}/convert" "${OUT:?}/convert-repeat"
step convert "$PY" -I "$REPO/tools/ai/convert-ncnn-models.py" --manifest "$OUT/reexport-manifest.json" \
    --models "$MODELS" --out "$OUT/convert" --timeout 3600 \
    --fragment-out "$OUT/convert/ncnn-fragment.json" --release-base-url "$RELEASE_BASE_URL"
step convert-repeat "$PY" -I "$REPO/tools/ai/convert-ncnn-models.py" --manifest "$OUT/reexport-manifest.json" \
    --models "$MODELS" --out "$OUT/convert-repeat" --timeout 3600
rm -rf "${OUT:?}/convert-repeat/src" "${OUT:?}/convert-repeat/ncnn" "${OUT:?}/convert-repeat/packages"

# --no-trim: the parity filter needs ncnn-vk32 on every model, which trimming skips for the large ones.
step bench "$PY" -I "$REPO/tools/ai/bench-inference.py" --converted "$OUT/convert" --out "$OUT/bench" \
    --manifest "$OUT/reexport-manifest.json" --reference-manifest "$REPO/Engine/Ai/data/ai_models.json" \
    --reference-src "$OUT/reference-src" --fragment "$OUT/convert/ncnn-fragment.json" \
    --models "$MODELS" --reps "$REPS" --no-trim

{
    echo "DISPLAY=${DISPLAY:-unset}; Xorg running: $(pgrep -x Xorg >/dev/null && echo yes || echo no)"
    vulkaninfo --summary 2>&1 | grep -E 'deviceName|driverInfo|ERROR' || echo "vulkaninfo listed no device"
    dmesg 2>/dev/null | grep -iE 'NVRM|Xid' | tail -n 20
} >"$OUT/vulkan-before-host-path.txt"
step host-path "$PY" -I "$HERE/host-path-iou.py" --reference-src "$OUT/reference-src" --converted "$OUT/convert" \
    --manifest "$OUT/reexport-manifest.json" --models "$MODELS" --out "$OUT/host-path-iou.json"

rm -f "$OUT/bench-report.md"
step stage "$PY" -I "$HERE/stage-segmentation.py" stage --out "$OUT" --release-base-url "$RELEASE_BASE_URL" \
    --models "$MODELS" --steps "$STEPS"

cat "$STEPS"
if [ -f "$OUT/bench-report.md" ]; then
    exit 0
fi
echo "no bench-report.md was written" >&2
exit 1

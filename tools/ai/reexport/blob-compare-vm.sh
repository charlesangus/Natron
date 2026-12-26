#!/usr/bin/env bash
# Runs ncnn-blob-compare.py (ORT CPU against ncnn CPU and Vulkan fp32, blob by blob) on manifest models,
# on a GPU VM, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/blob-compare-vm.sh [ncnn-blob-compare.py options]
# MODELS (default "denoise-nafnet denoise-nind", ids or packages of Engine/Ai/data/ai_models.json), MODES
# (default cpu,vk32), OUT (default /root/work/out) and WORK (default /root/work/blobcmp). Each model is
# downloaded by sha256 and converted with the pinned pnnx as convert-ncnn-models.py converts it.
#
# Writes to $OUT/blob-compare/<model>/: blob-compare-report.json, run.log, the .ncnn.param and .pnnx.param,
# and pnnx-info.json (pnnx command, log tail on failure); $OUT/blob-compare/summary.txt holds each model's
# verdict lines. The models, weights and pnnx outputs stay under $WORK, which is not fetched (each is
# 100+ MB). Exits non-zero when a comparison failed to run; a divergence found is a result, not a failure.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/blobcmp}
MODELS=${MODELS:-denoise-nafnet denoise-nind}
MODES=${MODES:-cpu,vk32}

RESULTS="$OUT/blob-compare"
rm -rf "${RESULTS:?}"
mkdir -p "$RESULTS" "$WORK"

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
setup_convcheck_venv || exit 1

status=0
for model in ${MODELS//,/ }; do
    dest="$RESULTS/$model"
    work="$WORK/$model"
    mkdir -p "$dest"
    echo "== $model"
    "$PY" -I "$HERE/../ncnn-blob-compare.py" --model "$model" --modes "$MODES" --work "$work" \
        --cache-dir "$WORK/cache" "$@" 2>&1 | tee "$dest/run.log"
    rc=${PIPESTATUS[0]}
    if [ "$rc" -ne 0 ]; then
        status=$rc
    fi
    cp "$work/blob-compare-report.json" "$work/pnnx-info.json" "$dest/" 2>/dev/null
    cp "$work"/pnnx/*.ncnn.param "$work"/pnnx/*.pnnx.param "$dest/" 2>/dev/null
    {
        echo "== $model (exit $rc)"
        grep -E "^  (cpu|vk32)|FIRST|no blob exceeds|no harmful|FAILED|setup failed" "$dest/run.log"
    } >>"$RESULTS/summary.txt"
done
cat "$RESULTS/summary.txt"
exit "$status"

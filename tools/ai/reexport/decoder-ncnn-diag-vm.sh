#!/usr/bin/env bash
# Re-exports one SAM 2.1 decoder, converts it with the pinned pnnx and runs decoder-ncnn-diag.py on
# it (ORT CPU against ncnn CPU and Vulkan fp32, blob by blob), on a GPU VM, from the repo root
# (/root/work/repo):
#   bash tools/ai/reexport/decoder-ncnn-diag-vm.sh [reexport-segmentation.py options]
# MODEL (default mask-object-sam21-tiny), OUT and WORK are as in encoders-vm.sh. SKIP_REEXPORT=1
# diagnoses $OUT/decoders/$MODEL/decoder.onnx as it is. BASELINE_ONNX names another decoder.onnx to
# diagnose the same way, for example an earlier export uploaded to the VM; its directory (or
# BASELINE_PACKAGE_DIR) must hold that package's config.json and prompt_encoder.bin. The decoder is
# fed the shipped encoder's outputs on the bench's seeded input when the re-export left the shipped
# package under $WORK/runs/packages, seeded noise otherwise.
#
# Writes to $OUT/decoder-diag/: new/ (and baseline/) with diag-report.json and pnnx/ (the .ncnn and
# .pnnx params, pnnx.log), new.log, baseline.log, reexport.log, and the decoder re-export's own
# reports in $OUT (decoders-report.md). Exits non-zero when the re-export or a diagnosis fails to run.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
MODEL=${MODEL:-mask-object-sam21-tiny}
export OUT WORK

DIAG="$OUT/decoder-diag"
rm -rf "${DIAG:?}"
mkdir -p "$DIAG"

if [ "${SKIP_REEXPORT:-0}" != 1 ]; then
    MODELS=$MODEL PART=decoders bash "$HERE/encoders-vm.sh" "$@" 2>&1 | tee "$DIAG/reexport.log"
    if [ "${PIPESTATUS[0]}" -ne 0 ]; then
        echo "the decoder re-export failed; see $DIAG/reexport.log and $OUT/decoders-report.md" >&2
        exit 1
    fi
fi

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    mkdir -p "$WORK"
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
setup_convcheck_venv || exit 1

ENCODER=""
if [ -d "$WORK/runs/packages" ]; then
    ENCODER=$(find "$WORK/runs/packages" -path "*/$MODEL-x-*/encoder.onnx" -print -quit)
fi
echo "encoder for the features: ${ENCODER:-none, seeded noise}"

status=0
diagnose() {
    local label=$1 onnx=$2 pkg=$3
    local args=(--onnx "$onnx" --package-dir "$pkg" --work "$DIAG/$label")
    if [ -n "$ENCODER" ]; then
        args+=(--encoder "$ENCODER")
    fi
    "$PY" -I "$HERE/decoder-ncnn-diag.py" "${args[@]}" 2>&1 | tee "$DIAG/$label.log"
    local rc=${PIPESTATUS[0]}
    if [ "$rc" -ne 0 ]; then
        status=$rc
    fi
}

diagnose new "$OUT/decoders/$MODEL/decoder.onnx" "$OUT/decoders/$MODEL"
if [ -n "${BASELINE_ONNX:-}" ]; then
    diagnose baseline "$BASELINE_ONNX" "${BASELINE_PACKAGE_DIR:-$(dirname "$BASELINE_ONNX")}"
fi
exit "$status"

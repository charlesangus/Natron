#!/usr/bin/env bash
# Runs the encoder, decoder and package parts of reexport-segmentation.py in one VM session, then
# checks the package with the converter, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/reexport-vm.sh [reexport-segmentation.py options]
# MODELS and OUT are as in encoders-vm.sh. Leaves $OUT/packages/<id>.dtmodel, $OUT/reexport-manifest.json
# and $OUT/convert-check/ (the converter's output for CONVERT_CHECK, default mask-object-sam21-tiny;
# empty skips it). Upload $OUT/packages, $OUT/reexport-manifest.json, $OUT/encoders, $OUT/decoders and
# the *-report.* and *.log files; the manifest's file:// urls name $OUT/packages, so conversion and
# bench runs that use it must happen on this VM or after copying the packages to the same path.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
CONVERT_CHECK=${CONVERT_CHECK-mask-object-sam21-tiny}
export OUT WORK

for part in encoders decoders package; do
    PART=$part bash "$HERE/encoders-vm.sh" "$@"
done

[ -n "$CONVERT_CHECK" ] || exit 0

CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
mkdir -p "$CHECK_WORK"
export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
PY="$CHECK_WORK/venv/bin/python"
if [ ! -x "$PY" ]; then
    "$UV" venv -q --clear --python 3.12 "$CHECK_WORK/venv"
fi
# Versions are those of probe-vm.sh and the converter's pins (onnx 1.23.2, pnnx 20261020).
"$UV" pip install -q --python "$PY" --index-url https://download.pytorch.org/whl/cpu torch==2.6.0
"$UV" pip install -q --python "$PY" pnnx==20261020 onnx==1.23.2 onnxruntime==1.32.0 ncnn==1.0.20261020 \
    openvino==2026.5.0 numpy pillow tqdm
"$UV" pip freeze --python "$PY" >"$OUT/pip-freeze-convcheck.txt"

rm -rf "${OUT:?}/convert-check"
"$PY" -I "$REPO/tools/ai/convert-ncnn-models.py" --manifest "$OUT/reexport-manifest.json" \
    --models "$CONVERT_CHECK" --out "$OUT/convert-check" --timeout 1800 2>&1 | tee "$OUT/convert-check.log"
test "${PIPESTATUS[0]}" -eq 0

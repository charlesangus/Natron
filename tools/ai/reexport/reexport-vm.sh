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
export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
setup_convcheck_venv

rm -rf "${OUT:?}/convert-check"
"$PY" -I "$REPO/tools/ai/convert-ncnn-models.py" --manifest "$OUT/reexport-manifest.json" \
    --models "$CONVERT_CHECK" --out "$OUT/convert-check" --timeout 1800 2>&1 | tee "$OUT/convert-check.log"
test "${PIPESTATUS[0]}" -eq 0

#!/usr/bin/env bash
# Re-exports, converts, benches and stages the upscale and denoise packages on a GPU VM, from the repo
# root (/root/work/repo):
#   bash tools/ai/reexport/upscale-denoise-vm.sh
# MODELS (default every id below), OUT (default /root/work/out), WORK (default /root/work/upscale-denoise),
# REPS (the bench's timed runs, default 3) and RELEASE_BASE_URL (where the packages will be published)
# may be set. Steps, in order, each logged to $OUT/<step>.log with its exit status in
# $OUT/upscale-denoise-steps.txt:
#   venv               convcheck-venv.sh's converter venv
#   upscale-self-test  reexport-upscale.py --self-test --ort
#   reexport           reexport-upscale.py package --ort into $WORK/reexport: the rewritten RealPLKSR and
#                      NAFNet packages, BSRGAN repacked, reexport-manifest.json (BSRGAN x2 carries
#                      ncnnConvert: free spatial, traced at 64 with inputshape2 128)
#   reexport-repeat    the same package step again in a second process into $WORK/reexport-repeat, for the
#                      cross-process comparison of the package sha256s
#   bench-self-test    bench-inference.py --self-test
#   reference          the original packages unpacked to $WORK/reference-src (the ORT CPU reference)
#   convert            convert-ncnn-models.py on the re-export manifest into $WORK/convert, one model at a
#                      time (pnnx peaks near 23 GB on NAFNet and BSRGAN x2), with its fragment
#   convert-repeat     the same conversion again into $WORK/convert-repeat, compared file by file
#   bench              bench-inference.py --no-trim into $OUT/bench; every model runs at its ONNX's fixed
#                      size, the tile the nodes cut from config.json (BSRGAN x2's free-spatial ncnn at 512)
#   stage              stage-upscale-denoise.py stage
# Fetch from $OUT: bench-report.md, stage-report.json, ncnn-reexport-upscale-denoise-fragment.json,
# staged/upscale-denoise/, bench/, the *-report.json copies, machine.txt and the logs.
# Exits 0 when bench-report.md was written, whatever the models' verdicts; the steps' exit statuses
# are in the report.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/upscale-denoise}
MODELS=${MODELS:-upscale-realplksr-x2,upscale-realplksr-x4,upscale-bsrgan-x2,upscale-bsrgan-x4,denoise-nafnet}
REPS=${REPS:-3}
RELEASE_BASE_URL=${RELEASE_BASE_URL:-https://github.com/charlesangus/natron-models/releases/download/ncnn-models-2}
MAIN_MANIFEST="$REPO/Engine/Ai/data/ai_models.json"
CACHE="$WORK/package-cache"

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl >/dev/null
fi

mkdir -p "$OUT" "$WORK"
STEPS="$OUT/upscale-denoise-steps.txt"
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

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi

CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
step venv setup_convcheck_venv

{
    nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>&1 || echo "no nvidia-smi"
    lscpu | sed -n 's/^Model name:\s*//p'
    echo "logical CPUs: $(nproc)"
    free -g | sed -n 2p
    df -h "$WORK" | sed -n 2p
    if command -v vulkaninfo >/dev/null; then
        vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverInfo' || true
    fi
} >"$OUT/machine.txt"
cat "$OUT/machine.txt"

UPSCALE="$REPO/tools/ai/reexport-upscale.py"
CONVERT="$REPO/tools/ai/convert-ncnn-models.py"
REEXPORT="$WORK/reexport"

step upscale-self-test "$PY" -I "$UPSCALE" --self-test --ort

rm -rf "${WORK:?}/reexport" "${WORK:?}/reexport-work"
step reexport "$PY" -I "$UPSCALE" package --out "$REEXPORT" --work "$WORK/reexport-work" \
    --manifest "$MAIN_MANIFEST" --cache-dir "$CACHE" --ort
rm -rf "${WORK:?}/reexport-work"
mkdir -p "$OUT/reexport"
cp "$REEXPORT"/*.json "$OUT/reexport/" 2>/dev/null

rm -rf "${WORK:?}/reexport-repeat" "${WORK:?}/reexport-repeat-work"
step reexport-repeat "$PY" -I "$UPSCALE" package --out "$WORK/reexport-repeat" --work "$WORK/reexport-repeat-work" \
    --manifest "$MAIN_MANIFEST" --cache-dir "$CACHE" --ort
rm -rf "${WORK:?}/reexport-repeat-work"
mkdir -p "$OUT/reexport-repeat"
cp "$WORK/reexport-repeat"/*.json "$OUT/reexport-repeat/" 2>/dev/null

step bench-self-test "$PY" -I "$REPO/tools/ai/bench-inference.py" --self-test

rm -rf "${WORK:?}/reference-src"
step reference "$PY" -I "$HERE/stage-upscale-denoise.py" reference --manifest "$MAIN_MANIFEST" \
    --models "$MODELS" --dest "$WORK/reference-src" --cache-dir "$CACHE"

rm -rf "${WORK:?}/convert" "${WORK:?}/convert-repeat"
step convert "$PY" -I "$CONVERT" --manifest "$REEXPORT/reexport-manifest.json" --models "$MODELS" \
    --out "$WORK/convert" --timeout 3600 \
    --fragment-out "$WORK/convert/ncnn-fragment.json" --release-base-url "$RELEASE_BASE_URL"
step convert-repeat "$PY" -I "$CONVERT" --manifest "$REEXPORT/reexport-manifest.json" --models "$MODELS" \
    --out "$WORK/convert-repeat" --timeout 3600
rm -rf "${WORK:?}/convert-repeat/src" "${WORK:?}/convert-repeat/ncnn" "${WORK:?}/convert-repeat/packages"
mkdir -p "$OUT/convert" "$OUT/convert-repeat"
cp "$WORK/convert"/*.json "$OUT/convert/" 2>/dev/null
cp "$WORK/convert-repeat"/*.json "$OUT/convert-repeat/" 2>/dev/null

# --no-trim: the parity filter needs ncnn-vk32 on every model, which trimming skips for the large ones.
rm -rf "${OUT:?}/bench"
step bench "$PY" -I "$REPO/tools/ai/bench-inference.py" --converted "$WORK/convert" --out "$OUT/bench" \
    --manifest "$REEXPORT/reexport-manifest.json" --reference-manifest "$MAIN_MANIFEST" \
    --reference-src "$WORK/reference-src" --fragment "$WORK/convert/ncnn-fragment.json" \
    --models "$MODELS" --reps "$REPS" --no-trim

rm -f "$OUT/bench-report.md"
step stage "$PY" -I "$HERE/stage-upscale-denoise.py" stage --out "$OUT" --release-base-url "$RELEASE_BASE_URL" \
    --reexport "$REEXPORT" --reexport-repeat "$OUT/reexport-repeat" --convert "$WORK/convert" --convert-repeat "$WORK/convert-repeat" \
    --bench "$OUT/bench" --models "$MODELS" --steps "$STEPS"

cat "$STEPS"
if [ -f "$OUT/bench-report.md" ]; then
    exit 0
fi
echo "no bench-report.md was written" >&2
exit 1

#!/usr/bin/env bash
# Exports SEA-RAFT M unrolled at fixed refinement counts, converts every count to ncnn, benches and
# measures it against the published Loop model, and stages what passes, on a GPU VM, from the repo root
# (/root/work/repo):
#   bash tools/ai/reexport/flow-convert-bench-vm.sh
# OUT (default /root/work/out), WORK (default /root/work/flow-convert), COUNTS (default 2,4,8), REPS (the
# bench's timed runs, default 3), TRACE_SIZES (pnnx's trace and inputshape2 sizes, WIDTHxHEIGHT, default
# 256x192,384x256: different sides keep height and width distinct symbols), BENCH_SIZE (default 1024x576,
# a 1920x1080 frame at the node's default Max Inference Size), RELEASE_BASE_URL and MODE may be set.
# MODE=convert-only runs export, convcheck-venv, convert-self-test, manifest, reference, convert-first and,
# when that passes, convert, then exits with convert-first-check's status (or convert's): no bench, epe,
# convert-repeat or stage. Steps, in order, each logged to $OUT/<step>.log with its exit status in
# $OUT/flow-convert-bench-steps.txt:
#   export             flow-vm.sh into $WORK/export: the unrolled package and its ncnn sources from two
#                      processes, checked against the Loop model (its own steps in $OUT/flow-steps.txt)
#   convcheck-venv     convcheck-venv.sh's converter venv
#   convert-self-test  convert-ncnn-models.py --self-test
#   bench-self-test    bench-inference.py --self-test
#   stage-self-test    stage-flow.py self-test
#   manifest           stage-flow.py manifest into $WORK/reexport: reexport-manifest.json, each model_i<K>.onnx
#                      referenced to the published model.onnx fed iterations=K, traced at TRACE_SIZES and
#                      converted from its model_i<K>.ncnn-source.onnx
#   reference          the published Loop package unpacked to $WORK/reference-src
#   convert-first      the smallest count alone into $WORK/convert-first; when pnnx fails on it the run
#                      stops here, the report naming the op from pnnx's log, and exits 1. pnnx's full log,
#                      its intermediates (.pnnx.param, _pnnx.py, .pnnx.onnx, .ncnn.param as far as written)
#                      and, after a std::stoi abort, a gdb backtrace go to $OUT/convert-first/intermediates
#   convert            every count into $WORK/convert, one at a time, with its fragment; intermediates
#                      in $OUT/convert/intermediates
#   convert-repeat     the same conversion again into $WORK/convert-repeat, compared file by file
#   bench              bench-inference.py --no-trim at BENCH_SIZE into $OUT/bench: ncnn (Vulkan fp32, fp16
#                      storage, fp16, CPU) on each count's converted ncnn source, OpenVINO and ORT on its
#                      packaged model_i<K>.onnx, against the Loop model at that count
#   epe                stage-flow.py epe: end-point error of each count against the largest, on ORT CPU and
#                      ncnn Vulkan fp32, on a shifted 1024x576 pair, into $OUT/flow-epe.json
#   stage              stage-flow.py stage
# Fetch from $OUT: flow-bench-report.md, stage-report.json, ncnn-reexport-flow-fragment.json,
# staged/flow/, bench/, flow-epe.json, the *-report.json copies, the intermediates, machine.txt and the logs.
# Exits 0 when flow-bench-report.md was written after the full run, whatever the verdicts; the steps'
# exit statuses are in the report.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/flow-convert}
COUNTS=${COUNTS:-2,4,8}
REPS=${REPS:-3}
TRACE_SIZES=${TRACE_SIZES:-256x192,384x256}
BENCH_SIZE=${BENCH_SIZE:-1024x576}
RELEASE_BASE_URL=${RELEASE_BASE_URL:-https://github.com/charlesangus/natron-models/releases/download/ncnn-models-2}
MAIN_MANIFEST="$REPO/Engine/Ai/data/ai_models.json"
PACKAGE=optical-flow-searaft-m
MODEL=optical-flow-searaft-m
FIRST_FILE="model_i${COUNTS%%,*}.onnx"
MODE=${MODE:-full}
case "$MODE" in
full | convert-only) ;;
*)
    echo "MODE must be full or convert-only, not $MODE" >&2
    exit 2
    ;;
esac

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1 || ! command -v gdb >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl gdb >/dev/null
fi

mkdir -p "$OUT" "$WORK"
STEPS="$OUT/flow-convert-bench-steps.txt"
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

rm -rf "${WORK:?}/export"
step export env OUT="$OUT" WORK="$WORK/export" COUNTS="$COUNTS" bash "$HERE/flow-vm.sh"
EXPORTED="$WORK/export/unrolled/$PACKAGE.dtmodel"

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi

CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
step convcheck-venv setup_convcheck_venv

CONVERT="$REPO/tools/ai/convert-ncnn-models.py"
BENCH="$REPO/tools/ai/bench-inference.py"
STAGE="$HERE/stage-flow.py"
REEXPORT="$WORK/reexport"

step convert-self-test "$PY" -I "$CONVERT" --self-test
if [ "$MODE" = full ]; then
    step bench-self-test "$PY" -I "$BENCH" --self-test
    step stage-self-test "$PY" -I "$STAGE" self-test
fi

rm -rf "${WORK:?}/reexport"
step manifest "$PY" -I "$STAGE" manifest --package "$EXPORTED" --manifest "$MAIN_MANIFEST" --out "$REEXPORT" \
    --tile-sizes "$TRACE_SIZES" --ncnn-sources "$WORK/export/unrolled/$PACKAGE.ncnn-source.zip"
mkdir -p "$OUT/reexport"
cp "$REEXPORT/reexport-manifest.json" "$OUT/reexport/" 2>/dev/null

rm -rf "${WORK:?}/reference-src"
step reference "$PY" -I "$HERE/stage-segmentation.py" reference --manifest "$MAIN_MANIFEST" --models "$MODEL" \
    --dest "$WORK/reference-src" --cache-dir "$WORK/package-cache"

stage() {
    rm -f "$OUT/flow-bench-report.md"
    step stage "$PY" -I "$STAGE" stage --out "$OUT" --release-base-url "$RELEASE_BASE_URL" \
        --reexport "$REEXPORT" --export "$WORK/export/unrolled" --export-repeat "$WORK/export/unrolled-repeat" \
        --convert "$WORK/convert" --convert-repeat "$WORK/convert-repeat" --convert-first "$WORK/convert-first" \
        --bench "$OUT/bench" --epe "$OUT/flow-epe.json" --loop-manifest "$MAIN_MANIFEST" --steps "$STEPS"
}

rm -rf "${WORK:?}/convert-first" "${WORK:?}/convert" "${WORK:?}/convert-repeat" "${OUT:?}/bench"
rm -rf "${OUT:?}/convert-first" "${OUT:?}/convert"
rm -f "$OUT/flow-epe.json"
step convert-first "$PY" -I "$CONVERT" --manifest "$REEXPORT/reexport-manifest.json" --models "$MODEL" \
    --files "$FIRST_FILE" --out "$WORK/convert-first" --timeout 3600 \
    --keep-intermediates "$OUT/convert-first/intermediates"
mkdir -p "$OUT/convert-first"
cp "$WORK/convert-first/convert-report.json" "$OUT/convert-first/" 2>/dev/null
if ! step convert-first-check "$PY" -I "$STAGE" check-convert --report "$WORK/convert-first/convert-report.json" \
    --file "$FIRST_FILE"; then
    if [ "$MODE" = full ]; then
        stage
    fi
    cat "$STEPS"
    echo "$FIRST_FILE did not convert; see $OUT/convert-first-check.log and $OUT/convert-first/intermediates" >&2
    exit 1
fi

step convert "$PY" -I "$CONVERT" --manifest "$REEXPORT/reexport-manifest.json" --models "$MODEL" \
    --out "$WORK/convert" --timeout 3600 --keep-intermediates "$OUT/convert/intermediates" \
    --fragment-out "$WORK/convert/ncnn-fragment.json" --release-base-url "$RELEASE_BASE_URL"
CONVERT_RC=$?
if [ "$MODE" = convert-only ]; then
    mkdir -p "$OUT/convert"
    cp "$WORK/convert"/*.json "$OUT/convert/" 2>/dev/null
    cat "$STEPS"
    exit "$CONVERT_RC"
fi
step convert-repeat "$PY" -I "$CONVERT" --manifest "$REEXPORT/reexport-manifest.json" --models "$MODEL" \
    --out "$WORK/convert-repeat" --timeout 3600
rm -rf "${WORK:?}/convert-repeat/src" "${WORK:?}/convert-repeat/ncnn" "${WORK:?}/convert-repeat/packages"
mkdir -p "$OUT/convert" "$OUT/convert-repeat"
cp "$WORK/convert"/*.json "$OUT/convert/" 2>/dev/null
cp "$WORK/convert-repeat"/*.json "$OUT/convert-repeat/" 2>/dev/null

# --no-trim: the parity filter needs ncnn-vk32 on every count, which trimming skips for large models.
step bench "$PY" -I "$BENCH" --converted "$WORK/convert" --out "$OUT/bench" \
    --manifest "$REEXPORT/reexport-manifest.json" --reference-manifest "$MAIN_MANIFEST" \
    --reference-src "$WORK/reference-src" --fragment "$WORK/convert/ncnn-fragment.json" \
    --models "$MODEL" --reps "$REPS" --tile-sizes "$BENCH_SIZE" --no-trim

step epe "$PY" -I "$STAGE" epe --onnx-dir "$WORK/convert/src/$PACKAGE" --ncnn-dir "$WORK/convert/ncnn/$PACKAGE" \
    --out "$OUT/flow-epe.json"

stage

cat "$STEPS"
if [ -f "$OUT/flow-bench-report.md" ]; then
    exit 0
fi
echo "no flow-bench-report.md was written" >&2
exit 1

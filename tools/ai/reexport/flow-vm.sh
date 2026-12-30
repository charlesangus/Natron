#!/usr/bin/env bash
# Exports SEA-RAFT M unrolled at fixed iteration counts, verifies and packages it on a VM, from the repo root
# (/root/work/repo, which needs only tools/ai and Engine/Ai/data):
#   bash tools/ai/reexport/flow-vm.sh
# COUNTS (default 2,4,8), OUT (default /root/work/out) and WORK (default /root/work/flow) may be set. CPU only.
# Steps, in order, each logged to $OUT/<step>.log with its exit status in $OUT/flow-steps.txt:
#   venv            uv venv with export-flow-model.py's torch and onnx pins, onnxruntime and the export's
#                   other imports; pip freeze in $OUT/pip-freeze-flow.txt
#   sources         SEA-RAFT at the pinned commit and the spring-M weights
#   self-test       export-flow-model.py --self-test: both converter rewrites on a small synthetic graph
#   unrolled        export-flow-model.py --unroll $COUNTS --verify into $WORK/unrolled: the Loop model against
#                   PyTorch, each model_i<K>.onnx and model_i<K>.ncnn-source.onnx against the Loop model at
#                   iterations=K, the shift, the no-Loop/If/Scan check and the converter checks
#   unrolled-repeat the same export without --verify in a second process into $WORK/unrolled-repeat
#   repeat-compare  the two runs' package, ncnn-source zip and .onnx sha256s, which must be equal
#   loop-verify     export-flow-model.py --verify without --unroll into $WORK/loop; passes when the export
#                   fails and names the Loop node
#   published-check --check-control-flow on the published Loop package (must name the Loop) and on the
#                   unrolled package and its ncnn sources (must find none)
# Fetch from $OUT: flow-report.txt, flow-steps.txt, the logs, package/optical-flow-searaft-m.dtmodel and
# package/optical-flow-searaft-m.ncnn-source.zip.
# Exits 0 when every step passed.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/flow}
COUNTS=${COUNTS:-2,4,8}
EXPORT="$REPO/tools/ai/export-flow-model.py"
MAIN_MANIFEST="$REPO/Engine/Ai/data/ai_models.json"
PACKAGE=optical-flow-searaft-m

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1 || [ ! -x /usr/bin/time ]; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl time >/dev/null
fi

mkdir -p "$OUT" "$WORK"
STEPS="$OUT/flow-steps.txt"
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

pin() {
    sed -n "s/^$1 = \"\\(.*\\)\"$/\\1/p" "$EXPORT"
}

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
PY="$WORK/venv/bin/python"

setup_venv() {
    if [ ! -x "$PY" ]; then
        "$UV" venv -q --clear --python 3.12 "$WORK/venv" || return 1
    fi
    "$UV" pip install -q --python "$PY" --index-url https://download.pytorch.org/whl/cpu "torch==$(pin TORCH_VERSION)" &&
        "$UV" pip install -q --python "$PY" "onnx==$(pin ONNX_VERSION)" onnxruntime==1.32.0 safetensors numpy scipy \
            huggingface_hub &&
        "$UV" pip freeze --python "$PY" >"$OUT/pip-freeze-flow.txt"
}

COMMIT=$(pin SEA_RAFT_COMMIT)
SEA_RAFT="$WORK/SEA-RAFT-$COMMIT"
WEIGHTS="$WORK/weights/model.safetensors"
LOOP_PACKAGE="$WORK/published/$PACKAGE.dtmodel"

fetch_sources() {
    if [ ! -d "$SEA_RAFT/core" ]; then
        curl --retry 10 --retry-delay 60 --retry-all-errors -fsSL "https://github.com/princeton-vl/SEA-RAFT/archive/$COMMIT.tar.gz" | tar -xz -C "$WORK" || return 1
    fi
    mkdir -p "$WORK/weights" "$WORK/published"
    if [ ! -f "$WEIGHTS" ]; then
        curl --retry 10 --retry-delay 60 --retry-all-errors -fsSL -o "$WEIGHTS.part" \
            https://huggingface.co/MemorySlices/Tartan-C-T-TSKH-spring540x960-M/resolve/main/model.safetensors &&
            mv "$WEIGHTS.part" "$WEIGHTS" || return 1
    fi
    sha256sum "$WEIGHTS"
    local url sha
    url=$("$PY" -I -c 'import json, sys
for m in json.load(open(sys.argv[1]))["models"]:
    if m["id"] == sys.argv[2]:
        print(m["packages"]["onnx"]["url"], m["packages"]["onnx"]["sha256"])' "$MAIN_MANIFEST" "$PACKAGE")
    sha=${url#* }
    url=${url% *}
    if [ ! -f "$LOOP_PACKAGE" ]; then
        curl --retry 10 --retry-delay 60 --retry-all-errors -fsSL -o "$LOOP_PACKAGE" "$url" || return 1
    fi
    echo "$sha  $LOOP_PACKAGE" | sha256sum -c -
}

compare_runs() {
    local rc=0 name a b
    for name in "$PACKAGE.dtmodel" "$PACKAGE.ncnn-source.zip" $(cd "$WORK/unrolled" && ls model_i*.onnx); do
        a=$(sha256sum <"$WORK/unrolled/$name" | cut -d' ' -f1)
        b=$(sha256sum <"$WORK/unrolled-repeat/$name" 2>/dev/null | cut -d' ' -f1)
        if [ "$a" = "$b" ]; then
            echo "$name: identical, sha256 $a, $(stat -c %s "$WORK/unrolled/$name") bytes"
        else
            echo "$name: differs ($a against ${b:-missing})"
            rc=1
        fi
    done
    return "$rc"
}

loop_verify() {
    local log rc
    log=$("$PY" -I "$EXPORT" --weights "$WEIGHTS" --sea-raft "$SEA_RAFT" --out "$WORK/loop" --verify 2>&1)
    rc=$?
    echo "$log"
    if [ "$rc" -eq 0 ]; then
        echo "expected --verify to fail on the Loop model"
        return 1
    fi
    if ! grep -q "Loop node" <<<"$log"; then
        echo "--verify failed (exit $rc) without naming a Loop node"
        return 1
    fi
    echo "--verify failed on the Loop model (exit $rc) and named the Loop node, as expected"
}

published_check() {
    local rc=0
    if "$PY" -I "$EXPORT" --check-control-flow "$LOOP_PACKAGE"; then
        echo "expected the published Loop package to fail the check"
        rc=1
    fi
    "$PY" -I "$EXPORT" --check-control-flow "$WORK/unrolled/$PACKAGE.dtmodel" \
        "$WORK/unrolled/$PACKAGE.ncnn-source.zip" || rc=1
    return "$rc"
}

step venv setup_venv

{
    lscpu | sed -n 's/^Model name:\s*//p'
    echo "logical CPUs: $(nproc)"
    free -g | sed -n 2p
    df -h "$WORK" | sed -n 2p
} >"$OUT/machine.txt"
cat "$OUT/machine.txt"

step sources fetch_sources
step self-test "$PY" -I "$EXPORT" --self-test

rm -rf "${WORK:?}/unrolled" "${WORK:?}/unrolled-repeat" "${WORK:?}/loop"
step unrolled /usr/bin/time -v "$PY" -I "$EXPORT" --weights "$WEIGHTS" --sea-raft "$SEA_RAFT" \
    --out "$WORK/unrolled" --unroll "$COUNTS" --verify
step unrolled-repeat "$PY" -I "$EXPORT" --weights "$WEIGHTS" --sea-raft "$SEA_RAFT" \
    --out "$WORK/unrolled-repeat" --unroll "$COUNTS"
step repeat-compare compare_runs
step loop-verify loop_verify
step published-check published_check

mkdir -p "$OUT/package"
cp "$WORK/unrolled/$PACKAGE.dtmodel" "$WORK/unrolled/$PACKAGE.ncnn-source.zip" "$OUT/package/" 2>/dev/null

{
    echo "counts: $COUNTS"
    cat "$OUT/machine.txt"
    echo
    echo "steps:"
    cat "$STEPS"
    echo
    echo "files:"
    grep -h "bytes, sha256" "$OUT/unrolled.log"
    echo
    echo "parity against the Loop model:"
    grep -h "against the Loop model\|inputs:" "$OUT/unrolled.log"
    grep -h "largest difference from the PyTorch model" "$OUT/unrolled.log"
    echo
    echo "control flow:"
    grep -h "Loop, If or Scan\|Loop node" "$OUT/unrolled.log" "$OUT/loop-verify.log" "$OUT/published-check.log"
    echo
    echo "converter checks:"
    grep -h "rank\|axes as an input\|identical\|cannot convert\|pnnx" "$OUT/self-test.log" "$OUT/unrolled.log"
    echo
    grep -h "Maximum resident set size\|Elapsed (wall clock)" "$OUT/unrolled.log"
    echo
    cat "$OUT/repeat-compare.log"
} >"$OUT/flow-report.txt"
cat "$OUT/flow-report.txt"

if awk '$2 != 0 { bad = 1 } END { exit bad }' "$STEPS"; then
    exit 0
fi
echo "a step failed; see $OUT/flow-steps.txt" >&2
exit 1

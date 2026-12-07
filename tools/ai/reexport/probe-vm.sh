#!/usr/bin/env bash
# Runs probe_window_block.py on a cloud GPU VM, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/probe-vm.sh [probe_window_block.py options]
# Installs the pinned Python deps into a venv, fetches sam2 at the pinned commit, and writes
# probe-report.{json,md} and probe.log to $OUT (default /root/work/out).
set -euo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/probe}
SAM2_COMMIT=2b90b9f5ceec907a1c18123530e92e794ad901a4
SAM2_URL=https://github.com/facebookresearch/sam2

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
# ncnn's wheel loads libvulkan.so.1 at run time; the NVIDIA driver only ships the ICD.
apt-get install -y -qq python3-venv python3-pip git libvulkan1 >/dev/null

mkdir -p "$OUT" "$WORK"
PY="$WORK/venv/bin/python"
if [ ! -x "$PY" ]; then
    python3 -m venv "$WORK/venv"
fi
"$PY" -m pip install -q --upgrade pip
# torch first, from the CPU index, so pnnx's dependency on torch does not pull the CUDA build.
"$PY" -m pip install -q --index-url https://download.pytorch.org/whl/cpu torch==2.6.0
"$PY" -m pip install -q pnnx==20261020 onnx==1.23.2 onnxruntime==1.32.0 ncnn==1.0.20261020 \
    openvino==2026.5.0 numpy hydra-core==1.3.2 iopath==0.1.10 pillow tqdm
"$PY" -m pip freeze >"$OUT/pip-freeze.txt"

SAM2="$WORK/sam2"
if [ ! -d "$SAM2/.git" ]; then
    git init -q "$SAM2"
    git -C "$SAM2" remote add origin "$SAM2_URL"
fi
if [ "$(git -C "$SAM2" rev-parse -q --verify HEAD || true)" != "$SAM2_COMMIT" ]; then
    git -C "$SAM2" fetch -q --depth 1 origin "$SAM2_COMMIT"
    git -C "$SAM2" checkout -q --detach FETCH_HEAD
fi
test "$(git -C "$SAM2" rev-parse HEAD)" = "$SAM2_COMMIT"

"$PY" -I "$REPO/tools/ai/reexport/probe_window_block.py" --sam2 "$SAM2" --out "$OUT" \
    --work "$WORK/runs" "$@" 2>&1 | tee "$OUT/probe.log"

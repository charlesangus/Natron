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
if ! command -v curl >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1 || ! ldconfig -p | grep -q libvulkan.so.1; then
    apt-get update -qq
    # ncnn's wheel loads libvulkan.so.1 at run time; the NVIDIA driver only ships the ICD.
    apt-get install -y -qq ca-certificates curl git libvulkan1 >/dev/null
fi

mkdir -p "$OUT" "$WORK"
# onnxruntime 1.32 needs Python >= 3.11, newer than the image's system python, so uv supplies its own.
export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
if [ ! -x "$UV_UNMANAGED_INSTALL/uv" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
UV="$UV_UNMANAGED_INSTALL/uv"
PY="$WORK/venv/bin/python"
if [ ! -x "$PY" ] || ! "$PY" -c 'import sys; sys.exit(sys.version_info[:2] != (3, 12))'; then
    "$UV" venv -q --clear --python 3.12 "$WORK/venv"
fi
"$PY" --version
if ! "$PY" -c 'import sys; sys.exit(sys.version_info < (3, 11))'; then
    echo "probe-vm: venv python is $("$PY" --version 2>&1), need >= 3.11 for onnxruntime 1.32" >&2
    exit 1
fi
# torch first, from the CPU index, so pnnx's dependency on torch does not pull the CUDA build.
"$UV" pip install -q --python "$PY" --index-url https://download.pytorch.org/whl/cpu torch==2.6.0
"$UV" pip install -q --python "$PY" pnnx==20261020 onnx==1.23.2 onnxruntime==1.32.0 ncnn==1.0.20261020 \
    openvino==2026.5.0 numpy hydra-core==1.3.2 iopath==0.1.10 pillow tqdm
"$UV" pip freeze --python "$PY" >"$OUT/pip-freeze.txt"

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

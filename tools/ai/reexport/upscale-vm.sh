#!/usr/bin/env bash
# Runs reexport-upscale.py on a cloud VM with ONNX Runtime, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/upscale-vm.sh [command [options]]     (default command: realplksr)
# Builds the converter's venv (convcheck-venv.sh), runs the script's --self-test on ORT CPU, then the
# command with --out $OUT --work $WORK/upscale --ort. No GPU is used. Writes to $OUT (default
# /root/work/out): <command>/ (the rewritten files), <command>-report.json, upscale-self-test.log,
# upscale-<command>.log, upscale-machine.txt and pip-freeze-convcheck.txt. Exits non-zero if the
# self-test or the command fails.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
COMMAND=${1:-realplksr}
[ $# -gt 0 ] && shift

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl >/dev/null
fi

mkdir -p "$OUT" "$WORK"
{ free -g; nproc; } | tee "$OUT/upscale-machine.txt"

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
if [ ! -x "$UV_UNMANAGED_INSTALL/uv" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
UV="$UV_UNMANAGED_INSTALL/uv"
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
setup_convcheck_venv

SCRIPT="$REPO/tools/ai/reexport-upscale.py"
status=0
"$PY" -I "$SCRIPT" --self-test --ort 2>&1 | tee "$OUT/upscale-self-test.log" || status=$?
"$PY" -I "$SCRIPT" "$COMMAND" --out "$OUT" --work "$WORK/upscale" --ort "$@" 2>&1 |
    tee "$OUT/upscale-$COMMAND.log" || status=$?
exit "$status"

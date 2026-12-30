#!/usr/bin/env bash
# Runs the decoder half of reexport-segmentation.py on a cloud VM, from the repo root:
#   bash tools/ai/reexport/decoders-vm.sh [reexport-segmentation.py options]
# Same setup, environment and needs as encoders-vm.sh; writes decoders/<id>/{decoder.onnx,
# prompt_encoder.bin (SAM), golden-prompts.json, config.json}, decoders/<id>.json and
# decoders-report.{json,md} to $OUT (default /root/work/out).
set -euo pipefail
PART=decoders exec bash "$(dirname "${BASH_SOURCE[0]}")/encoders-vm.sh" "$@"

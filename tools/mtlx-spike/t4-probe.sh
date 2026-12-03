#!/usr/bin/env bash
# Usage: tools/mtlx-spike/t4-probe.sh <outdir>
#
# M439 T4: evaluates ND_noise3d_float on a 64x64 grid into <outdir>/noise3d.exr. The OSL route generates OSL with
# MaterialX's OSL generator, compiles it with oslc and runs testshade (P over testshade's default 0..1 grid, z=1,
# scaled by 8 in the graph). If oslc or testshade is missing or fails, the GLSL route renders the same graph with
# MaterialXRenderGlsl on $DISPLAY (default :0), a texture-space quad. <outdir>/t4.log records every command, its
# exit status and seconds; its last line names the route that produced the EXR. Installs with apt when run as
# root, and the MaterialX wheel with pip --target, so neither a venv nor --break-system-packages is needed.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 <outdir>" >&2
    exit 2
fi
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$1"
OUT="$(cd "$1" && pwd)"
LOG="$OUT/t4.log"
: > "$LOG"

step() {
    local started=$SECONDS rc
    echo "+ $*" >> "$LOG"
    "$@" >> "$LOG" 2>&1
    rc=$?
    echo "= exit $rc in $((SECONDS - started))s" >> "$LOG"
    return $rc
}

export DEBIAN_FRONTEND=noninteractive
if command -v apt-get > /dev/null 2>&1 && [ "$(id -u)" = 0 ]; then
    step apt-get update -qq
    step apt-get install -y -qq openshadinglanguage python3-pip
    step dpkg -L openshadinglanguage
fi
step command -v oslc testshade
step oslc --version
step testshade --help

PYLIB="$OUT/pylib"
step python3 -m pip --version
step python3 -m pip install -q --target "$PYLIB" MaterialX==1.39.5 OpenEXR numpy \
    || step python3 -m pip install -q --target "$PYLIB" MaterialX OpenEXR numpy
export PYTHONPATH="$PYLIB${PYTHONPATH:+:$PYTHONPATH}"

route=none
if step python3 "$HERE/t4_noise.py" osl "$OUT"; then
    INCLUDE="$(sed -n 's/^include //p' "$LOG" | tail -n 1)"
    if command -v oslc > /dev/null 2>&1 && command -v testshade > /dev/null 2>&1 \
        && step oslc -I"$INCLUDE" -o "$OUT/noise3d.oso" "$OUT/noise3d.osl" \
        && step env -C "$OUT" testshade -g 64 64 -od float -o out "$OUT/noise3d.exr" noise3d \
        && [ -s "$OUT/noise3d.exr" ]; then
        route=osl
    fi
fi
if [ "$route" = none ]; then
    if step env DISPLAY="${DISPLAY:-:0}" python3 "$HERE/t4_noise.py" glsl "$OUT" && [ -s "$OUT/noise3d.exr" ]; then
        route=glsl
    fi
fi
echo "route=$route" >> "$LOG"
echo "t4 route=$route (log $LOG)"
[ "$route" != none ]

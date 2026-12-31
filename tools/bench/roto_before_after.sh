#!/usr/bin/env bash
# Before/after roto benches of two AppImages in one command: the render matrix, then the stroke
# latency ops, then both comparison tables.
#
#   tools/bench/roto_before_after.sh [--xvfb] <before.AppImage> <after.AppImage> <out-dir>
#
# The render matrix (roto_render_bench.sh) runs one shape count at a time, before then after and
# after then before in turn, so machine drift lands on both builds. The stroke ops
# (gui/run.sh --driver roto) then run on each build in turn, each to completion.
# --host (default) drives the machine's own display, as on a cloud VM with a real Xorg; --xvfb
# runs them in the natron-dev container instead, for a dry run on a machine with no display, and
# needs <out-dir> inside the checkout.
#
# Results: <out-dir>/{before,after}/results.jsonl (render), <out-dir>/{before,after}/gui/*-roto.jsonl
# (strokes), per-scenario logs beside them, and comparison.txt with both tables.
#
# Environment, every one overridable:
#   BENCH_ROTO_COUNTS    shape counts, one render pass each (default "30 100 300")
#   BENCH_ROTO_RES, BENCH_ROTO_NODES, BENCH_ROTO_FEATHERS, BENCH_ROTO_MOTIONS, BENCH_FRAMES,
#   BENCH_THREADS, BENCH_ROTO_PROFILE   as in roto_render_bench.sh (its defaults otherwise)
#   BENCH_ROTO_STROKES   stroke projects to render (default empty: the stroke ops below cover strokes)
#   ROTO_BA_OPS          stroke ops (default stroke_5px,stroke_50px,stroke_300px,pen_up)
#   ROTO_BENCH_*         the roto driver's matrix (brushes, formats, upstream sizes; see gui/roto_bench.py)
#   ROTO_BA_SKIP_RENDER, ROTO_BA_SKIP_GUI   1 to leave that half out
#   ROTO_BA_EST_SCENARIO_S  seconds assumed per render scenario in the estimate (default 15)
set -uo pipefail

mode=--host
if [ "${1:-}" = --xvfb ]; then
    mode=--xvfb
    shift
fi
if [ $# -ne 3 ]; then
    echo "usage: $0 [--xvfb] <before.AppImage> <after.AppImage> <out-dir>" >&2
    exit 2
fi
HERE=$(cd "$(dirname "$0")" && pwd)
BEFORE=$(realpath "$1")
AFTER=$(realpath "$2")
OUT=$(realpath -m "$3")
for f in "$BEFORE" "$AFTER"; do
    [ -f "$f" ] || { echo "no AppImage at $f" >&2; exit 2; }
done

COUNTS=${BENCH_ROTO_COUNTS:-30 100 300}
NODES=${BENCH_ROTO_NODES:-roto rotopaint}
FEATHERS=${BENCH_ROTO_FEATHERS:-0 20}
MOTIONS=${BENCH_ROTO_MOTIONS:-still keyed}
RES=${BENCH_ROTO_RES:-2k uhd}
OPS=${ROTO_BA_OPS:-stroke_5px,stroke_50px,stroke_300px,pen_up}
export BENCH_ROTO_STROKES=${BENCH_ROTO_STROKES-}
export BENCH_ROTO_NODES=$NODES BENCH_ROTO_FEATHERS=$FEATHERS BENCH_ROTO_MOTIONS=$MOTIONS BENCH_ROTO_RES=$RES

words() { set -- $1; echo $#; }
commas() { local v=$1; v=${v//,/ }; words "$v"; }

scenarios=$(( $(words "$NODES") * $(words "$COUNTS") * $(words "$FEATHERS") * $(words "$MOTIONS") * $(words "$RES") ))
render_est=0
if [ "${ROTO_BA_SKIP_RENDER:-0}" != 1 ]; then
    render_est=$(( (scenarios + $(words "$COUNTS") * $(words "$RES")) * ${ROTO_BA_EST_SCENARIO_S:-15} ))
fi
# The full stroke matrix (3 brushes and pen_up, 2 formats, 2 upstream sizes) took 634 s on the dev
# host: 69 s calibration and 540 s of ops over 16 op x format x upstream cells.
gui_est=0
if [ "${ROTO_BA_SKIP_GUI:-0}" != 1 ]; then
    cells=$(( $(commas "$OPS") * $(commas "${ROTO_BENCH_FORMATS:-2k,4k}") * $(commas "${ROTO_BENCH_UPSTREAM:-0,300}") ))
    gui_est=$(( 69 + 540 * cells / 16 ))
fi
per_build=$(( render_est / 2 + gui_est ))
echo "estimated wall time: render $render_est s (both builds), strokes $gui_est s per build, total $(( render_est + 2 * gui_est )) s; about $per_build s per build (budget 1800)"

started=$SECONDS
mkdir -p "$OUT/before" "$OUT/after"

run_render() {
    local label=$1 appimage=$2 count=$3 dir="$OUT/$1/render-n$3"
    BENCH_ROTO_COUNTS=$count BENCH_LABEL="${BENCH_LABEL:-}$label" "$HERE/roto_render_bench.sh" "$appimage" "$dir" \
        > "$OUT/$label/render-n$count.log" 2>&1 || { echo "render pass $label n=$count failed, see $OUT/$label/render-n$count.log" >&2; return 1; }
    cat "$dir/results.jsonl" >> "$OUT/$label/results.jsonl"
}

if [ "${ROTO_BA_SKIP_RENDER:-0}" != 1 ]; then
    : > "$OUT/before/results.jsonl"
    : > "$OUT/after/results.jsonl"
    flip=0
    for count in $COUNTS; do
        if [ $flip -eq 0 ]; then
            run_render before "$BEFORE" "$count" && run_render after "$AFTER" "$count" || exit 1
        else
            run_render after "$AFTER" "$count" && run_render before "$BEFORE" "$count" || exit 1
        fi
        flip=$(( 1 - flip ))
    done
fi
render_s=$(( SECONDS - started ))

run_gui() {
    local label=$1 appimage=$2
    local t0=$SECONDS
    mkdir -p "$OUT/$label/gui"
    "$HERE/gui/run.sh" $mode --wait --driver roto --ops "$OPS" --appimage "$appimage" --out "$OUT/$label/gui" \
        > "$OUT/$label/gui.log" 2>&1
    local code=$?
    echo "$label strokes: exit $code in $(( SECONDS - t0 )) s (log $OUT/$label/gui.log)"
    return 0
}

gui_s=0
if [ "${ROTO_BA_SKIP_GUI:-0}" != 1 ]; then
    t0=$SECONDS
    run_gui before "$BEFORE"
    run_gui after "$AFTER"
    gui_s=$(( SECONDS - t0 ))
fi

latest() { ls -t "$OUT/$1"/gui/*-roto.jsonl 2> /dev/null | head -n 1; }

{
    if [ "${ROTO_BA_SKIP_RENDER:-0}" != 1 ]; then
        echo "== render: before vs after"
        python3 "$HERE/compare.py" "$OUT/before/results.jsonl" "$OUT/after/results.jsonl"
    fi
    if [ "${ROTO_BA_SKIP_GUI:-0}" != 1 ]; then
        gb=$(latest before)
        ga=$(latest after)
        echo "== strokes: before vs after"
        if [ -n "$gb" ] && [ -n "$ga" ]; then
            python3 "$HERE/gui/compare.py" "$gb" "$ga"
        else
            echo "no stroke result to compare (before: ${gb:-none}, after: ${ga:-none})"
        fi
    fi
} 2>&1 | tee "$OUT/comparison.txt"

echo "wall time: estimated $(( render_est + 2 * gui_est )) s, actual $(( SECONDS - started )) s (render $render_s s, strokes $gui_s s)"

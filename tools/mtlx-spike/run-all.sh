#!/usr/bin/env bash
# Usage: tools/mtlx-spike/run-all.sh <Natron.AppImage | extracted AppDir> <outdir>
#
# Renders mtlx_spike.usda and mtlx_ref.usda with Cycles, MoonRay and Storm, in NatronRenderer and in the
# GUI scene view, once per material filter insert mode, with NATRON_MTLX_SPIKE=1, and collects into
# <outdir>:
#   bundle.txt                      what the bundle carries of MaterialX, usdMtlx and hdMtlx
#   batch/<case>.{exr,png,jsonl,log} one NatronRenderer run each; .jsonl is the filter's log
#   gui/<case>/                     screenshots, results.txt and natron.log of one GUI run; <case>.jsonl beside it
#   summary.tsv                     case, kind, exit status, seconds
#
# A case is <usd stem>_<mode>[_<renderer>]. Modes are the NATRON_MTLX_SPIKE_INSERT values, plus "off"
# (the filter disabled, for a baseline image) and "remap" (registry insertion with the mtlx network
# copied into SPIKE_REMAP's contexts).
#
# Environment:
#   SPIKE_MODES       modes to run (default "off registry engine both remap")
#   SPIKE_RENDERERS   batch renderer plugin ids (default HdCyclesPlugin HdMoonrayRendererPlugin HdStormRendererPlugin)
#   SPIKE_REMAP       render contexts the remap mode copies mtlx into (default cycles,moonray)
#   SPIKE_SIZE        batch image size (default 640x360)
#   SPIKE_TIMEOUT     seconds per batch run (default 300)
#   SPIKE_GUI         0 skips the GUI runs (default 1)
#   SPIKE_GUI_MODES   modes for the GUI runs (default "registry engine both remap")
#   SPIKE_MTLX_LIBS   if set, every run also gets PXR_MTLX_STDLIB_SEARCH_PATHS=<this>, for a bundle
#                     that lacks the MaterialX data libraries
# GUI runs go through Tests/gui/run-gui-test.sh, so GUI_TEST_HOST_DISPLAY=:0 uses a real display and
# GUI_TEST_TIMEOUT bounds each run (set here to 900 unless already set).
set -u

if [ $# -ne 2 ]; then
    echo "usage: $0 <Natron.AppImage | extracted AppDir> <outdir>" >&2
    exit 2
fi

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SOURCE="$(readlink -f "$1")"
mkdir -p "$2"
OUT="$(cd "$2" && pwd)"
mkdir -p "$OUT/batch" "$OUT/gui"

if [ -f "$SOURCE" ]; then
    if [ ! -x "$OUT/appdir/squashfs-root/AppRun" ]; then
        mkdir -p "$OUT/appdir"
        chmod +x "$SOURCE"
        (cd "$OUT/appdir" && "$SOURCE" --appimage-extract > /dev/null) || { echo "cannot extract $SOURCE" >&2; exit 1; }
    fi
    APP="$OUT/appdir/squashfs-root"
else
    APP="$SOURCE"
fi
RENDERER_BIN="$APP/bin/NatronRenderer"
[ -x "$RENDERER_BIN" ] || { echo "no bin/NatronRenderer under $APP" >&2; exit 1; }
[ -x "$APP/AppRun" ] || { echo "no AppRun under $APP" >&2; exit 1; }

MODES="${SPIKE_MODES:-off registry engine both remap}"
RENDERERS="${SPIKE_RENDERERS:-HdCyclesPlugin HdMoonrayRendererPlugin HdStormRendererPlugin}"
GUI_MODES="${SPIKE_GUI_MODES:-registry engine both remap}"
TIMEOUT="${SPIKE_TIMEOUT:-300}"
export GUI_TEST_TIMEOUT="${GUI_TEST_TIMEOUT:-900}"
# The GUI is handed the extracted AppRun, which run-gui-test.sh runs under the caller's HOME; a fresh
# one keeps the first-launch update question from blocking the script and the host's settings out.
export HOME="$OUT/home"
mkdir -p "$HOME/.config/INRIA" "$HOME/.cache"
printf '[General]\ncheckForUpdates=false\n' > "$HOME/.config/INRIA/Natron.conf"
if [ -n "${SPIKE_MTLX_LIBS:-}" ]; then
    export PXR_MTLX_STDLIB_SEARCH_PATHS="$SPIKE_MTLX_LIBS"
fi

{
    echo "== bundle: $APP"
    echo "-- MaterialX data libraries (stdlib, pbrlib, bxdf)"
    find "$APP" -type d \( -name stdlib -o -name pbrlib -o -name bxdf \) 2>/dev/null
    echo "-- open_pbr definitions"
    find "$APP" -name '*open_pbr*' 2>/dev/null
    echo "-- MaterialX, usdMtlx and hdMtlx libraries"
    find "$APP" \( -name 'libMaterialX*' -o -name '*usdMtlx*' -o -name '*hdMtlx*' \) 2>/dev/null
    echo "-- usdMtlx plugInfo"
    find "$APP" -path '*usdMtlx*' -name plugInfo.json 2>/dev/null
} > "$OUT/bundle.txt"

printf 'case\tkind\tstatus\tseconds\n' > "$OUT/summary.tsv"

short_name() {
    case "$1" in
        HdCyclesPlugin) echo cycles ;;
        HdMoonrayRendererPlugin) echo moonray ;;
        HdStormRendererPlugin) echo storm ;;
        *) echo "$1" ;;
    esac
}

# Prints the env assignments for one mode, one per line.
mode_env() {
    case "$1" in
        off) echo "NATRON_MTLX_SPIKE=0" ;;
        registry | engine | both) printf 'NATRON_MTLX_SPIKE=1\nNATRON_MTLX_SPIKE_INSERT=%s\n' "$1" ;;
        remap) printf 'NATRON_MTLX_SPIKE=1\nNATRON_MTLX_SPIKE_INSERT=registry\nNATRON_MTLX_SPIKE_REMAP=%s\n' "${SPIKE_REMAP:-cycles,moonray}" ;;
        *) return 1 ;;
    esac
}

record() {
    printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" >> "$OUT/summary.tsv"
    echo "$2 $1: status $3 in ${4}s"
}

for usd in mtlx_spike mtlx_ref; do
    for mode in $MODES; do
        if ! settings="$(mode_env "$mode")"; then
            echo "unknown mode $mode" >&2
            continue
        fi
        mapfile -t assignments <<< "$settings"
        for renderer in $RENDERERS; do
            case_name="${usd}_${mode}_$(short_name "$renderer")"
            started=$SECONDS
            env "${assignments[@]}" \
                NATRON_MTLX_SPIKE_LOG="$OUT/batch/$case_name.jsonl" \
                SPIKE_USD="$HERE/$usd.usda" \
                SPIKE_RENDERER="$renderer" \
                SPIKE_OUT="$OUT/batch/$case_name" \
                SPIKE_SIZE="${SPIKE_SIZE:-640x360}" \
                timeout -k 30 "$TIMEOUT" "$RENDERER_BIN" -b "$HERE/render_batch.py" \
                > "$OUT/batch/$case_name.log" 2>&1 < /dev/null
            record "$case_name" batch $? $((SECONDS - started))
        done
    done
done

if [ "${SPIKE_GUI:-1}" != "0" ]; then
    for usd in mtlx_spike mtlx_ref; do
        for mode in $GUI_MODES; do
            if ! settings="$(mode_env "$mode")"; then
                echo "unknown mode $mode" >&2
                continue
            fi
            mapfile -t assignments <<< "$settings"
            case_name="${usd}_${mode}"
            mkdir -p "$OUT/gui/$case_name"
            started=$SECONDS
            env "${assignments[@]}" \
                NATRON_MTLX_SPIKE_LOG="$OUT/gui/$case_name.jsonl" \
                NATRON_GUI_TEST_OUT="$OUT/gui/$case_name" \
                SPIKE_USD="$HERE/$usd.usda" \
                SPIKE_TAG="$case_name" \
                "$ROOT/Tests/gui/run-gui-test.sh" "$HERE/gui_shots.py" "$APP/AppRun" \
                > "$OUT/gui/$case_name.runner.log" 2>&1 < /dev/null
            record "$case_name" gui $? $((SECONDS - started))
        done
    done
fi

echo "results in $OUT (summary.tsv, bundle.txt)"

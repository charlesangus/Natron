#!/usr/bin/env bash
# A/B timing of the AI nodes on the CPU between two AppImages in one sitting on one machine: render
# each node with AI Device = CPU in NatronRenderer, one untimed warm-up render, then BENCH_REPS timed
# ones, and write a before/after table. Informational: it gates nothing.
#
#   tools/bench/ai/ai-cpu-ab.sh <before.AppImage> <after.AppImage> [out-dir]
#
# Each app downloads its models through its own `--download-model`, into its own throwaway HOME, so
# each reads its own manifest and verifies its own sha256 and the two never share a models folder.
#
# Environment:
#   BENCH_CASES        cases to run (default "denoise upscale4 upscale2 raw flow")
#   BENCH_REPS         timed renders per case after the warm-up (default 3)
#   BENCH_DENOISE_SIZE, BENCH_UPSCALE_SIZE, BENCH_FLOW_SIZE  input sizes as WxH (defaults 256x256,
#                      96x96, 384x256); the upscale input is the pre-scale size
#   BENCH_RAW_FILE     a Bayer raw file for the raw case (default Tests/fixtures/raw/reference/hotpixels-bayer.dng
#                      of this checkout); the case is skipped when the file is missing or a Git LFS pointer
#   BENCH_CASE_TIMEOUT seconds one case may take per app (default 900)
#   BENCH_AI_THREADS   the AI Threads setting, 0 = every core (default 0)
#   BENCH_COOLDOWN     seconds to sleep between cases (default 0)
#
# Results: <out-dir>/ai-cpu-ab.md, ai-cpu-ab.json, results.jsonl and one log per app and case in <out-dir>/logs.
set -uo pipefail

BEFORE=${1:-}
AFTER=${2:-}
if [ -z "$BEFORE" ] || [ -z "$AFTER" ]; then
    echo "usage: $0 <before.AppImage> <after.AppImage> [out-dir]" >&2
    exit 2
fi
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=$(realpath -m "${3:-$REPO/out}")
CASES=${BENCH_CASES:-denoise upscale4 upscale2 raw flow}
REPS=${BENCH_REPS:-3}
TIMEOUT=${BENCH_CASE_TIMEOUT:-900}
THREADS=${BENCH_AI_THREADS:-0}
RAW=${BENCH_RAW_FILE:-$REPO/Tests/fixtures/raw/reference/hotpixels-bayer.dng}

mkdir -p "$OUT/logs"
: > "$OUT/results.jsonl"

prepare_app() {
    local label=$1 image
    image=$(realpath "$2") || return 1
    local root="$OUT/$label"
    mkdir -p "$root/extract" "$root/home/.config/INRIA" "$root/home/.local/share" "$root/home/.cache" "$root/render"
    # Without this the first launch blocks on a modal update question.
    printf '[General]\ncheckForUpdates=false\n' > "$root/home/.config/INRIA/Natron.conf"
    if [ ! -d "$root/extract/squashfs-root" ]; then
        chmod +x "$image"
        (cd "$root/extract" && "$image" --appimage-extract > /dev/null 2>&1) || return 1
    fi
    [ -x "$root/extract/squashfs-root/AppRun" ]
}

# Prints the command line prefix for an app: its renderer when the bundle has one, else AppRun in background mode.
renderer_argv() {
    local bundle="$OUT/$1/extract/squashfs-root"
    if [ -x "$bundle/bin/NatronRenderer" ]; then
        echo "$bundle/bin/NatronRenderer"
    else
        echo "$bundle/AppRun -b"
    fi
}

with_display() {
    if [ -z "${DISPLAY:-}" ] && command -v xvfb-run > /dev/null; then
        xvfb-run --auto-servernum "$@"
    else
        "$@"
    fi
}

app_env() {
    local root="$OUT/$1"
    echo "HOME=$root/home" "XDG_CONFIG_HOME=$root/home/.config" "XDG_DATA_HOME=$root/home/.local/share" \
        "XDG_CACHE_HOME=$root/home/.cache" "NATRON_CACHE_DISK_TIER=off" "NATRON_AI_DEVICE=cpu"
}

model_ids() {
    case $1 in
        denoise) echo denoise-nind ;;
        upscale4) echo upscale-bsrgan-x4 ;;
        upscale2) echo upscale-bsrgan-x2 ;;
        raw) echo rawdenoise-nind-bayer ;;
        flow) echo optical-flow-searaft-m ;;
    esac
}

for label in before after; do
    image=$BEFORE
    [ "$label" = after ] && image=$AFTER
    if ! prepare_app "$label" "$image"; then
        echo "cannot extract $image" >&2
        exit 2
    fi
done

raw_usable=0
if [ -f "$RAW" ] && [ "$(stat -c %s "$RAW")" -gt 4096 ]; then
    raw_usable=1
fi

declare -A installed
for case_name in $CASES; do
    if [ "$case_name" = raw ] && [ "$raw_usable" -eq 0 ]; then
        echo "skip raw: no usable raw file at $RAW (missing or a Git LFS pointer)"
        continue
    fi
    model=$(model_ids "$case_name")
    for label in before after; do
        key="$label/$model"
        [ -n "${installed[$key]:-}" ] && continue
        log="$OUT/logs/$label-download-$model.log"
        read -r -a argv <<<"$(renderer_argv "$label")"
        read -r -a env_argv <<<"$(app_env "$label")"
        env -u LD_LIBRARY_PATH "${env_argv[@]}" timeout 1800 "${argv[@]}" --download-model "$model" > "$log" 2>&1
        code=$?
        if [ "$code" -ne 0 ]; then
            echo "$label: --download-model $model exited $code, see $log" >&2
            installed[$key]=failed
        else
            installed[$key]=ok
        fi
    done
done

for case_name in $CASES; do
    if [ "$case_name" = raw ] && [ "$raw_usable" -eq 0 ]; then
        continue
    fi
    model=$(model_ids "$case_name")
    for label in before after; do
        log="$OUT/logs/$label-$case_name.log"
        if [ "${installed[$label/$model]:-}" != ok ]; then
            echo "$label $case_name: model $model not installed, skipped" | tee "$log" >&2
            printf '{"label": "%s", "case": "%s", "model": "%s", "ok": false, "error": "model download failed"}\n' \
                "$label" "$case_name" "$model" >> "$OUT/results.jsonl"
            continue
        fi
        if [ "${BENCH_COOLDOWN:-0}" -gt 0 ]; then
            sleep "$BENCH_COOLDOWN"
        fi
        echo "$label $case_name ..."
        read -r -a argv <<<"$(renderer_argv "$label")"
        read -r -a env_argv <<<"$(app_env "$label")"
        (cd "$OUT/$label" && with_display env -u LD_LIBRARY_PATH "${env_argv[@]}" \
            BENCH_LABEL="$label" BENCH_CASE="$case_name" BENCH_MODEL="$model" BENCH_REPS="$REPS" \
            BENCH_AI_THREADS="$THREADS" BENCH_OUT="$OUT/results.jsonl" BENCH_RENDER_DIR="$OUT/$label/render" \
            BENCH_RAW_FILE="$RAW" BENCH_DENOISE_SIZE="${BENCH_DENOISE_SIZE:-256x256}" \
            BENCH_UPSCALE_SIZE="${BENCH_UPSCALE_SIZE:-96x96}" BENCH_FLOW_SIZE="${BENCH_FLOW_SIZE:-384x256}" \
            timeout "$TIMEOUT" "${argv[@]}" "$HERE/ai_cpu_bench.py") > "$log" 2>&1
        code=$?
        if [ "$code" -ne 0 ]; then
            echo "$label $case_name exited $code, see $log" >&2
            printf '{"label": "%s", "case": "%s", "model": "%s", "ok": false, "error": "renderer exited %s"}\n' \
                "$label" "$case_name" "$model" "$code" >> "$OUT/results.jsonl"
        fi
    done
done

python3 -I "$HERE/ai_cpu_report.py" "$OUT/results.jsonl" "$OUT" "$THREADS"

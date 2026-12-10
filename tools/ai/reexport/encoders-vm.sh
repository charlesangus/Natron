#!/usr/bin/env bash
# Runs reexport-segmentation.py on a cloud VM, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/encoders-vm.sh [reexport-segmentation.py options]
# PART (encoders, decoders or package, default encoders) picks the half; decoders-vm.sh sets it to
# decoders and reexport-vm.sh runs all three.
# MODELS (comma list, default all four) picks the models. Needs about 32 GB RAM and 60 GB disk;
# no GPU is used. Checks out darktable-ai at the release-5.6.0 commit with its sam2 and SegNext
# submodules, builds its locked venvs (uv sync --frozen, one per dependency group, as its release
# workflow does) and writes $PART/<id>/..., $PART/<id>.json, $PART-report.{json,md}, the pip
# freezes and the logs to $OUT (default /root/work/out).
set -euo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
PART=${PART:-encoders}
case "$PART" in
    encoders | decoders | package) ;;
    *) echo "PART must be encoders, decoders or package" >&2; exit 2 ;;
esac
MODELS=${MODELS:-mask-object-sam21-tiny,mask-object-sam21-small,mask-object-sam21-base-plus,mask-object-segnext-b2hq}
DTAI_COMMIT=6bcd41c6f296ca692e6f845b25cf7cdb8148305c
DTAI_URL=https://github.com/darktable-org/darktable-ai
SAM2_COMMIT=2b90b9f5ceec907a1c18123530e92e794ad901a4
SAM2_URL=https://github.com/facebookresearch/sam2
SEGNEXT_COMMIT=db045f6d6bab73029457e2ced4fec4a92cc69600
SEGNEXT_URL=https://github.com/uncbiag/SegNext

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl git >/dev/null
fi

mkdir -p "$OUT" "$WORK"
free -g | tee "$OUT/$PART-machine.txt"
nproc | tee -a "$OUT/$PART-machine.txt"

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
if [ ! -x "$UV_UNMANAGED_INSTALL/uv" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
UV="$UV_UNMANAGED_INSTALL/uv"
"$UV" --version

checkout() {
    local dir=$1 url=$2 commit=$3
    if [ ! -d "$dir/.git" ]; then
        mkdir -p "$dir"
        git init -q "$dir"
        git -C "$dir" remote add origin "$url"
    fi
    if [ "$(git -C "$dir" rev-parse -q --verify HEAD || true)" != "$commit" ]; then
        git -C "$dir" fetch -q --depth 1 origin "$commit"
        git -C "$dir" checkout -q --detach FETCH_HEAD
    fi
    test "$(git -C "$dir" rev-parse HEAD)" = "$commit"
}

DTAI="$WORK/darktable-ai"
checkout "$DTAI" "$DTAI_URL" "$DTAI_COMMIT"
test "$(git -C "$DTAI" ls-tree HEAD vendor/sam2 | awk '{print $3}')" = "$SAM2_COMMIT"
test "$(git -C "$DTAI" ls-tree HEAD vendor/SegNext | awk '{print $3}')" = "$SEGNEXT_COMMIT"
checkout "$DTAI/vendor/sam2" "$SAM2_URL" "$SAM2_COMMIT"
checkout "$DTAI/vendor/SegNext" "$SEGNEXT_URL" "$SEGNEXT_COMMIT"

SAM_MODELS=$(tr ',' '\n' <<<"$MODELS" | grep '^mask-object-sam21-' | paste -sd, - || true)
SEGNEXT_MODELS=$(tr ',' '\n' <<<"$MODELS" | grep '^mask-object-segnext-' | paste -sd, - || true)

cd "$WORK"
status=0
run_group() {
    local group=$1 models=$2
    [ -n "$models" ] || return 0
    local venv="$WORK/venv-$group"
    UV_PROJECT_ENVIRONMENT="$venv" "$UV" sync -q --frozen --project "$DTAI" --python 3.12 --group "$group"
    "$UV" pip freeze --python "$venv/bin/python" >"$OUT/pip-freeze-$group.txt"
    set +e
    "$venv/bin/python" -I "$REPO/tools/ai/reexport-segmentation.py" --dtai "$DTAI" --out "$OUT" \
        --work "$WORK/runs" --models "$models" --parts "$PART" "${@:3}" 2>&1 | tee "$OUT/$PART-$group.log"
    local rc=${PIPESTATUS[0]}
    set -e
    if [ "$rc" -ne 0 ]; then
        status=$rc
    fi
}
run_group sam21 "$SAM_MODELS" "$@"
run_group segnext "$SEGNEXT_MODELS" "$@"

cat "$OUT/$PART-report.md" || true
exit "$status"

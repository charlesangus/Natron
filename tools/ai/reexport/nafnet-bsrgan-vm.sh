#!/usr/bin/env bash
# Checks the NAFNet reduction rewrite end to end and converts BSRGAN x2 at small trace sizes, on a GPU
# VM, from the repo root (/root/work/repo):
#   bash tools/ai/reexport/nafnet-bsrgan-vm.sh
# Steps, each logged to $OUT/<step>.log, with "<step> <exit status>" lines in $OUT/nafnet-bsrgan-steps.txt:
#   upscale-self-test   reexport-upscale.py --self-test --ort
#   nafnet-rewrite      reexport-upscale.py nafnet --ort into $WORK/nafnet-out (the rewritten model and
#                       package stay on the VM; the rewrite is deterministic, so the report's sha256s
#                       identify them); ORT CPU against the original, and the gate it was held to, in
#                       $OUT/nafnet-report.json
#   nafnet-parity       ncnn-blob-compare.py --outputs-only on the rewritten model, pnnx-converted at
#                       its own 768x768 as convert-ncnn-models.py converts it, on $PARITY_MODES
#                       (default cpu,vk32) against ORT CPU on the seeded input, at max rel
#                       $NAFNET_NCNN_TOL (default 1e-4); report and pnnx info in
#                       $OUT/parity-nafnet-rewritten/
#   nafnet-blob-compare only for the modes nafnet-parity failed or could not run: the per-blob walk
#                       with --free-spatial at $BLOB_SIZE (default 256; traced at $BLOB_SIZE and twice
#                       that), since at 768 the walk needs more than 48 GB; report, params and pnnx info
#                       in $OUT/blob-compare-nafnet-rewritten/
#   bsrgan-x2-convert   convert-ncnn-models.py --free-spatial on upscale-bsrgan's model_x2.onnx with
#                       --tile-sizes $BSRGAN_TILES (default 64,128): the ONNX is exported at a fixed
#                       512x512, which is traced as is without --free-spatial; its report, with pnnx's
#                       shapes and peak RSS, is $OUT/bsrgan-x2-convert-report.json (the ncnn files stay
#                       under $WORK)
# $OUT/nafnet-bsrgan-summary.txt holds the numbers the milestone records: NAFNet's ORT max rel and its
# gate, the ncnn output parity per mode, the blob walk's verdict when it ran, and BSRGAN x2's pnnx
# shapes, status and peak pnnx RSS. Exits non-zero when a step failed or an expectation is not met.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/root/work/out}
WORK=${WORK:-/root/work/reexport}
CHECK_WORK=${CHECK_WORK:-/root/work/convcheck}
PARITY_MODES=${PARITY_MODES:-cpu,vk32}
BLOB_SIZE=${BLOB_SIZE:-256}
BSRGAN_TILES=${BSRGAN_TILES:-64,128}
NAFNET_NCNN_TOL=${NAFNET_NCNN_TOL:-1e-4}

mkdir -p "$OUT" "$WORK"
STEPS="$OUT/nafnet-bsrgan-steps.txt"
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

export DEBIAN_FRONTEND=noninteractive
if ! command -v curl >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y -qq ca-certificates curl >/dev/null
fi

{
    nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>&1 || echo "no nvidia-smi"
    lscpu | sed -n 's/^Model name:\s*//p'
    echo "logical CPUs: $(nproc)"
    free -g | sed -n 2p
} >"$OUT/machine.txt"
cat "$OUT/machine.txt"

export UV_UNMANAGED_INSTALL="$WORK/uv-bin"
UV="$UV_UNMANAGED_INSTALL/uv"
if [ ! -x "$UV" ]; then
    curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null
fi
PY="$CHECK_WORK/venv/bin/python"
# shellcheck source=convcheck-venv.sh
. "$HERE/convcheck-venv.sh"
step venv setup_convcheck_venv || exit 1

UPSCALE="$REPO/tools/ai/reexport-upscale.py"
step upscale-self-test "$PY" -I "$UPSCALE" --self-test --ort
NAFNET_OUT="$WORK/nafnet-out"
step nafnet-rewrite "$PY" -I "$UPSCALE" nafnet --out "$NAFNET_OUT" --work "$WORK/upscale" --ort
cp "$NAFNET_OUT/nafnet-report.json" "$OUT/" 2>/dev/null

COMPARE="$REPO/tools/ai/ncnn-blob-compare.py"
PARITY_OUT="$OUT/parity-nafnet-rewritten"
PARITY_WORK="$WORK/parity-nafnet-rewritten"
BLOB_OUT="$OUT/blob-compare-nafnet-rewritten"
BLOB_WORK="$WORK/blobcmp-nafnet-rewritten"
rm -rf "${PARITY_OUT:?}" "${PARITY_WORK:?}" "${BLOB_OUT:?}" "${BLOB_WORK:?}"
mkdir -p "$PARITY_OUT" "$BLOB_OUT"
if [ -f "$NAFNET_OUT/nafnet/model.onnx" ]; then
    step nafnet-parity "$PY" -I "$COMPARE" --onnx "$NAFNET_OUT/nafnet/model.onnx" --outputs-only \
        --output-tol "$NAFNET_NCNN_TOL" --modes "$PARITY_MODES" --work "$PARITY_WORK"
    cp "$PARITY_WORK/blob-compare-report.json" "$PARITY_WORK/pnnx-info.json" "$PARITY_OUT/" 2>/dev/null
    WALK_MODES=$("$PY" -I - "$PARITY_WORK/blob-compare-report.json" "$PARITY_MODES" <<'PYEOF'
import json
import sys

try:
    modes = json.load(open(sys.argv[1]))["modes"]
except (OSError, ValueError, KeyError):
    modes = {}
print(",".join(m for m in sys.argv[2].split(",") if m and not modes.get(m, {}).get("pass")))
PYEOF
)
    if [ -n "$WALK_MODES" ]; then
        step nafnet-blob-compare "$PY" -I "$COMPARE" --onnx "$NAFNET_OUT/nafnet/model.onnx" --free-spatial \
            --size "$BLOB_SIZE" --tile-sizes "$BLOB_SIZE,$((BLOB_SIZE * 2))" --modes "$WALK_MODES" --work "$BLOB_WORK"
        cp "$BLOB_WORK/blob-compare-report.json" "$BLOB_WORK/pnnx-info.json" "$BLOB_OUT/" 2>/dev/null
        cp "$BLOB_WORK"/pnnx/*.ncnn.param "$BLOB_WORK"/pnnx/*.pnnx.param "$BLOB_OUT/" 2>/dev/null
    else
        echo "nafnet-blob-compare not needed: every mode within $NAFNET_NCNN_TOL"
    fi
else
    echo "nafnet-parity skipped (no rewritten model)" | tee -a "$STEPS"
fi

CONVERT_OUT="$WORK/bsrgan-x2-convert"
rm -rf "${CONVERT_OUT:?}"
step bsrgan-x2-convert "$PY" -I "$REPO/tools/ai/convert-ncnn-models.py" --out "$CONVERT_OUT" \
    --models upscale-bsrgan-x2 --files model_x2.onnx --tile-sizes "$BSRGAN_TILES" --free-spatial \
    --cache-dir "$WORK/cache"
cp "$CONVERT_OUT/convert-report.json" "$OUT/bsrgan-x2-convert-report.json" 2>/dev/null
free -g | sed -n 2p >>"$OUT/machine.txt"

"$PY" -I - "$OUT" "$NAFNET_NCNN_TOL" "$STEPS" "$BSRGAN_TILES" <<'EOF' | tee "$OUT/nafnet-bsrgan-summary.txt"
import json
import sys
from pathlib import Path

out, tol, steps = Path(sys.argv[1]), float(sys.argv[2]), Path(sys.argv[3])
tiles = [int(t) for t in sys.argv[4].split(",")]


def load(path):
    try:
        return json.loads(path.read_text())
    except (OSError, ValueError) as exc:
        return {"missing": str(exc)}


problems = ["step " + line for line in steps.read_text().splitlines() if line.split()[-1] != "0"]

naf = load(out / "nafnet-report.json")
model = naf.get("models", {}).get("model.onnx", {})
ort = model.get("ort", {})
print("nafnet rewrite: ok=%s reductions=%s channels=%s model sha256 %s package sha256 %s" % (
    naf.get("ok"), model.get("reductions"), model.get("channelCounts"), model.get("sha256"),
    naf.get("packageSha256")))
gate = model.get("gate", {})
print("  ORT gate: %s, max rel %s" % (gate.get("kind"), gate.get("maxRel")))
for case in ("seeded", "crop"):
    c = ort.get(case, {})
    print("  ORT rewritten vs original, %s: maxRel %s meanRel %s bitIdentical %s" % (
        case, c.get("maxRel"), c.get("meanRel"), c.get("bitIdentical")))
if not naf.get("ok"):
    problems.append("nafnet rewrite failed: %s" % (naf.get("failures") or naf.get("missing")))

parity = load(out / "parity-nafnet-rewritten" / "blob-compare-report.json")
if "missing" in parity:
    problems.append("no NAFNet ncnn parity report")
print("nafnet ncnn parity on %s:" % parity.get("inputs"))
for mode, m in sorted(parity.get("modes", {}).items()):
    if "error" in m:
        print("  %s: %s" % (mode, m["error"]))
        problems.append("nafnet parity %s did not run" % mode)
        continue
    outs = {k: v.get("maxRel") for k, v in m.get("outputs", {}).items()}
    print("  %s: outputs maxRel %s, tolerance %s: %s" % (
        mode, outs, m.get("tolerance"), "pass" if m.get("pass") else "FAIL"))
    if not m.get("pass"):
        problems.append("nafnet parity %s output maxRel %s above %g" % (mode, outs, tol))

blob = load(out / "blob-compare-nafnet-rewritten" / "blob-compare-report.json")
if "missing" in blob:
    print("blob walk: not run")
else:
    print("blob walk on %s (spatial axes freed from %s):" % (blob.get("inputs"), blob.get("freedSpatial")))
for mode, m in sorted(blob.get("modes", {}).items()):
    if "error" in m:
        print("blob compare %s: %s" % (mode, m["error"]))
        problems.append("blob compare %s did not run" % mode)
        continue
    outs = {k: v.get("maxRel") for k, v in m.get("outputs", {}).items()}
    first = m.get("firstExceeding") or {}
    print("blob compare %s: outputs maxRel %s; counts %s; first exceeding %s" % (
        mode, outs, m.get("counts"), first.get("layer") or "none"))
    if first:
        problems.append("blob compare %s diverges at %s" % (mode, first.get("layer")))
    if m.get("counts", {}).get("extractErrors"):
        print("NOTE blob compare %s could not extract %d blobs; they are not compared" % (
            mode, m["counts"]["extractErrors"]))

conv = load(out / "bsrgan-x2-convert-report.json")
entry = conv.get("packages", {}).get("upscale-bsrgan", {}).get("models", {}).get("model_x2.onnx", {})
rss = entry.get("pnnxPeakRssMiB", entry.get("pnnxPeakRssAtMostMiB"))
print("bsrgan x2 convert (inputshape %s, inputshape2 %s, spatial axes freed from %s): status %s, "
      "pnnx exit %s, peak pnnx RSS %s MiB%s%s" % (
          entry.get("inputshape"), entry.get("inputshape2"), entry.get("freedSpatial"), entry.get("status"),
          entry.get("pnnxExit"), rss, "" if "pnnxPeakRssMiB" in entry else " (upper bound)",
          ", signal %s" % entry["pnnxSignal"] if "pnnxSignal" in entry else ""))
want = ["[1,3,%d,%d]f32" % (t, t) for t in tiles]
if [entry.get("inputshape"), entry.get("inputshape2")] != want:
    problems.append("bsrgan x2 traced at %s / %s, not %s" % (
        entry.get("inputshape"), entry.get("inputshape2"), want))
if entry.get("status") != "ok":
    problems.append("bsrgan x2 conversion %s" % (entry.get("status") or conv.get("missing")))

for p in problems:
    print("PROBLEM " + p)
print("verdict: %s" % ("ok" if not problems else "%d problem(s)" % len(problems)))
sys.exit(1 if problems else 0)
EOF
exit "${PIPESTATUS[0]}"

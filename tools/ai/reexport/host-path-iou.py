#!/usr/bin/env python3
"""End-to-end SAM mask agreement between the original package on ORT CPU and the re-exported,
converted package on ncnn, through the host's own pre- and prompt processing.

usage: python3 -I host-path-iou.py --reference-src <dir> --converted <dir> --out <json>
                                   [--models <id>,...] [--manifest <reexport-manifest.json>]

--reference-src holds the original packages unpacked as <package>/{encoder,decoder}.onnx;
--converted is convert-ncnn-models.py's --out for the re-exported manifest (src/<package>/ holds the
re-exported .onnx, config.json and prompt_encoder.bin, ncnn/<package>/ the converted files).

For each SAM model, the fixture Tests/fixtures/moonray-texture.png is fitted into the 1024 input the
way Segmenter::preprocess does it (pixel-centre bilinear, ImageNet normalisation, zero padding right
and below) and run through:
  reference     ORT CPU, original encoder and decoder, point_coords/point_labels with the trailing
                (0, 0)/-1 point the old host appended
  ort-reexport  ORT CPU, re-exported encoder and decoder with host-encoded sparse_embeddings/sparse_bias
  ncnn-vk32     ncnn Vulkan with every fp16 option off, converted re-export
  ncnn-vk16     ncnn Vulkan with its default fp16 options, converted re-export
  ncnn-vk16s    ncnn Vulkan with fp16 storage and packed, fp32 arithmetic, converted re-export
for two prompts: one positive click at the crop centre, and a box over the crop's middle half. Each
run's mask is the one Segmenter keeps (highest iou_predictions, first on ties), thresholded at logit
0 at the decoder's 256x256 resolution; the IoU against the reference's mask is reported, plus whether
the same mask index was picked and the IoU of every mask index. The target is IoU >= --target on
both ort-reexport and ncnn-vk32 for every prompt; the others are reported.
"""

import argparse
import importlib.util
import json
import sys
import time
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent.parent
CROP = REPO / "Tests" / "fixtures" / "moonray-texture.png"
INPUT_SIZE = 1024
IMAGE_MEAN = np.array([123.675, 116.28, 103.53], np.float32)
IMAGE_STD = np.array([58.395, 57.12, 57.375], np.float32)
JUDGED = ["ort-reexport", "ncnn-vk32"]
CANDIDATES = ["ort-reexport", "ncnn-vk32", "ncnn-vk16", "ncnn-vk16s"]


def load_bench():
    spec = importlib.util.spec_from_file_location("bench_inference", HERE.parent / "bench-inference.py")
    module = importlib.util.module_from_spec(spec)
    # The spawned workers unpickle bench_inference functions by module name.
    sys.modules["bench_inference"] = module
    spec.loader.exec_module(module)
    return module


bench = load_bench()


def preprocess(rgb8):
    """Segmenter::preprocess in float32: the image top-left in a zero-padded square, and the scale."""
    height, width = rgb8.shape[:2]
    scale = np.float32(INPUT_SIZE) / np.float32(max(width, height))
    new_w = min(int(np.float32(width) * scale + np.float32(0.5)), INPUT_SIZE)
    new_h = min(int(np.float32(height) * scale + np.float32(0.5)), INPUT_SIZE)
    src = rgb8.astype(np.float32)

    def taps(n, size):
        s = np.maximum((np.arange(n, dtype=np.float32) + np.float32(0.5)) / scale - np.float32(0.5), np.float32(0.0))
        i0 = np.minimum(s.astype(np.int64), size - 1)
        i1 = np.where(i0 + 1 < size, i0 + 1, i0)
        return i0, i1, (s - i0.astype(np.float32)).astype(np.float32)

    y0, y1, fy = taps(new_h, height)
    x0, x1, fx = taps(new_w, width)
    fy = fy[:, None, None]
    fx = fx[None, :, None]
    one = np.float32(1.0)
    v00 = src[y0][:, x0]
    v01 = src[y0][:, x1]
    v10 = src[y1][:, x0]
    v11 = src[y1][:, x1]
    value = v00 * (one - fx) * (one - fy) + v01 * fx * (one - fy) + v10 * (one - fx) * fy + v11 * fx * fy
    out = np.zeros([1, 3, INPUT_SIZE, INPUT_SIZE], np.float32)
    out[0, :, :new_h, :new_w] = ((value - IMAGE_MEAN) / IMAGE_STD).transpose(2, 0, 1)
    return out, float(scale)


def prompt_sets(width, height):
    cx, cy = width / 2.0, height / 2.0
    return {
        "click": [(cx, cy, 1)],
        "box": [(width * 0.25, height * 0.25, 2), (width * 0.75, height * 0.75, 3)],
    }


def legacy_prompts(prompts, scale):
    coords = [[x * scale, y * scale] for x, y, _ in prompts] + [[0.0, 0.0]]
    labels = [[float(label) for _, _, label in prompts] + [-1.0]]
    return {"point_coords": np.array([coords], np.float32), "point_labels": np.array(labels, np.float32)}


def decoder_feeds(inputs, encoded, prompt):
    feeds = {}
    for inp in inputs:
        n = inp["name"]
        if n in encoded:
            feeds[n] = np.ascontiguousarray(encoded[n], np.float32)
        elif n in prompt:
            feeds[n] = prompt[n].astype(inp["dtype"])
        elif n == "mask_input":
            feeds[n] = np.zeros([1, 1, 256, 256], np.float32)
        elif n == "has_mask_input":
            feeds[n] = np.zeros([1], np.float32)
        else:
            raise RuntimeError("no feed for decoder input %s" % n)
    return feeds


def with_batch(arrays, outputs):
    """ncnn drops the batch axis; put it back to the ONNX rank."""
    out = []
    for arr, info in zip(arrays, outputs):
        arr = np.asarray(arr, np.float32)
        while arr.ndim < len(info["dims"]):
            arr = arr[None]
        out.append(arr)
    return out


class Engine:
    """Encoder and decoder runners for one package on one engine."""

    def __init__(self, kind, enc_onnx, dec_onnx, ncnn_dir=None, mode=None, threads=4):
        self.kind = kind
        self.enc_onnx = enc_onnx
        self.dec_onnx = dec_onnx
        self.ncnn_dir = ncnn_dir
        self.mode = mode
        self.threads = threads
        self.enc_in, self.enc_out = bench.graph_io(enc_onnx)
        self.dec_in, self.dec_out = bench.graph_io(dec_onnx)

    def _run(self, onnx_path, stem, inputs, outputs, feeds):
        case = bench.Case(stem, feeds, None)
        if self.kind == "ort":
            runner = bench.ort_runner(onnx_path, self.threads, inputs, outputs, case)
        else:
            runner = bench.ncnn_runner(self.ncnn_dir / (stem + ".ncnn.param"), self.ncnn_dir / (stem + ".ncnn.bin"),
                                       inputs, outputs, case, self.mode, self.threads)
        try:
            result = runner.call()
        finally:
            if runner.close:
                runner.close()
        return with_batch(result, outputs) if self.kind == "ncnn" else [np.asarray(r, np.float32) for r in result]

    def encode(self, image):
        outs = self._run(self.enc_onnx, "encoder", self.enc_in, self.enc_out, {self.enc_in[0]["name"]: image})
        return dict(zip([o["name"] for o in self.enc_out], outs))

    def decode(self, encoded, prompt):
        outs = self._run(self.dec_onnx, "decoder", self.dec_in, self.dec_out, decoder_feeds(self.dec_in, encoded, prompt))
        named = dict(zip([o["name"] for o in self.dec_out], outs))
        if "masks" not in named or "iou_predictions" not in named:
            raise RuntimeError("decoder outputs %s, expected masks and iou_predictions" % sorted(named))
        return named["masks"].reshape(-1, named["masks"].shape[-2], named["masks"].shape[-1]), named["iou_predictions"].reshape(-1)


def binary_iou(a, b):
    inter = np.count_nonzero(a & b)
    union = np.count_nonzero(a | b)
    return float(inter) / float(union) if union else 1.0


def compare(ref, got):
    ref_masks, ref_iou = ref
    masks, iou = got
    ref_best = int(np.argmax(ref_iou))
    best = int(np.argmax(iou))
    finite = bool(np.isfinite(masks).all() and np.isfinite(iou).all())
    per_index = [float(binary_iou(ref_masks[i] > 0, masks[i] > 0)) for i in range(min(len(ref_masks), len(masks)))]
    return {
        "iou": float(binary_iou(ref_masks[ref_best] > 0, masks[best] > 0)) if finite else 0.0,
        "sameIndex": bool(best == ref_best),
        "bestIndex": best,
        "referenceBestIndex": ref_best,
        "perIndexIou": per_index,
        "maskPixels": int(np.count_nonzero(masks[best] > 0)),
        "referenceMaskPixels": int(np.count_nonzero(ref_masks[ref_best] > 0)),
        "finite": finite,
    }


def reference_outputs(ref_dir, image, prompts, scale, threads):
    reference = Engine("ort", ref_dir / "encoder.onnx", ref_dir / "decoder.onnx", threads=threads)
    ref_enc = reference.encode(image)
    return {name: reference.decode(ref_enc, legacy_prompts(p, scale)) for name, p in prompts.items()}


def candidate_cell(kind, mode, cand_src, cand_ncnn, threads, image, prompts, ref_out, weights, slots, scale):
    engine = Engine(kind, cand_src / "encoder.onnx", cand_src / "decoder.onnx", cand_ncnn, mode, threads)
    cell = {}
    t0 = time.time()
    enc = engine.encode(image)
    for name, p in prompts.items():
        emb, bias = bench.encode_sam_prompts(p, weights, slots, INPUT_SIZE, scale)
        got = engine.decode(enc, {"sparse_embeddings": emb, "sparse_bias": bias})
        cell[name] = compare(ref_out[name], got)
    cell["seconds"] = float(round(time.time() - t0, 2))
    return cell


def run_model(package, ref_dir, cand_src, cand_ncnn, image, scale, prompts, vk, threads, timeout):
    """Each engine runs in its own spawned process, as in bench-inference.py, so the ncnn Vulkan
    runs get the same process setup as the bench's and one engine's crash costs one cell."""
    weights = bench.read_prompt_weights(cand_src / bench.package_attributes(cand_src).get("prompt_encoder", bench.PROMPT_WEIGHTS_DEFAULT))
    result = {"package": package, "scale": scale, "prompts": {}, "engines": {}}
    missing = [str(p) for p in (ref_dir / "encoder.onnx", ref_dir / "decoder.onnx") if not p.is_file()]
    if missing:
        raise RuntimeError("reference .onnx missing: %s" % ", ".join(missing))
    ref_out = bench.run_in_child(timeout, reference_outputs, ref_dir, image, prompts, scale, threads)

    dec_in, _ = bench.graph_io(cand_src / "decoder.onnx")
    slots = next((i["dims"][1] for i in dec_in if i["name"] == "sparse_embeddings"), bench.SAM_PROMPT_SLOTS)
    engines = {"ort-reexport": ("ort", None), "ncnn-vk32": ("ncnn", "vk32"), "ncnn-vk16": ("ncnn", "vk16"),
               "ncnn-vk16s": ("ncnn", "vk16s")}
    for label in CANDIDATES:
        kind, mode = engines[label]
        if kind == "ncnn" and not vk.get("available"):
            result["engines"][label] = {"error": "Vulkan unavailable: %s" % vk.get("why")}
            continue
        try:
            result["engines"][label] = bench.run_in_child(timeout, candidate_cell, kind, mode, cand_src, cand_ncnn, threads,
                                                          image, prompts, ref_out, weights, slots, scale)
        except bench.ChildFailed as exc:
            result["engines"][label] = {"error": str(exc)}
    result["prompts"] = {k: [list(map(float, p)) for p in v] for k, v in prompts.items()}
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--reference-src", type=Path, required=True)
    ap.add_argument("--converted", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--manifest", type=Path, help="re-export manifest; default every mask-object-sam* package under --converted/src")
    ap.add_argument("--models", default="")
    ap.add_argument("--target", type=float, default=0.99)
    ap.add_argument("--threads", type=int, default=bench.physical_cores())
    ap.add_argument("--engine-timeout", type=int, default=1800, help="seconds before one engine's run on one model is abandoned")
    args = ap.parse_args()

    from PIL import Image

    rgb8 = np.asarray(Image.open(CROP).convert("RGB"), np.uint8)
    height, width = rgb8.shape[:2]
    image, scale = preprocess(rgb8)
    prompts = prompt_sets(width, height)

    if args.manifest:
        packages = {e["id"]: e["package"] for e in json.loads(args.manifest.read_text())["models"]}
    else:
        packages = {p.name: p.name for p in sorted((args.converted / "src").iterdir())}
    wanted = [m for m in args.models.split(",") if m] or list(packages)
    sam = [m for m in wanted if m.startswith("mask-object-sam") and m in packages]

    vk = bench.vulkan_state()
    print("vulkan: %s" % (vk.get("device") or vk.get("why")), flush=True)
    if vk.get("displayDropped"):
        print("vulkan: found only without DISPLAY=%s" % vk["displayDropped"], flush=True)
    report = {"crop": str(CROP.relative_to(REPO)), "cropSize": [width, height], "target": float(args.target),
              "judged": " and ".join(JUDGED), "threshold": "logit > 0 at the decoder's 256x256 output", "vulkan": vk, "models": {}}
    failed = []
    for model_id in sam:
        package = packages[model_id]
        print("== %s" % model_id, flush=True)
        try:
            res = run_model(package, args.reference_src / package, args.converted / "src" / package,
                            args.converted / "ncnn" / package, image, scale, prompts, vk, args.threads, args.engine_timeout)
        except Exception as exc:
            res = {"package": package, "error": "%s: %s" % (type(exc).__name__, str(exc)[:300])}
        ious = []
        for engine in JUDGED:
            judged = res.get("engines", {}).get(engine, {})
            ious += [float(judged[p]["iou"]) for p in prompts if p in judged]
        res["pass"] = bool(len(ious) == len(JUDGED) * len(prompts) and min(ious) >= args.target)
        if not res["pass"]:
            failed.append(model_id)
        for label, cell in res.get("engines", {}).items():
            if "error" in cell:
                print("   %-12s error: %s" % (label, cell["error"]), flush=True)
                continue
            print("   %-12s %s" % (label, "  ".join("%s IoU %.4f%s" % (p, cell[p]["iou"], "" if cell[p]["sameIndex"] else " (other mask)")
                                                   for p in prompts)), flush=True)
        if "error" in res:
            print("   error: %s" % res["error"], flush=True)
        report["models"][model_id] = res
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2) + "\n")
    print("%d SAM model(s), %d below IoU %.2f on %s: %s" % (len(sam), len(failed), args.target, " and ".join(JUDGED), ", ".join(failed) or "none"))
    sys.exit(1 if failed or not sam else 0)


if __name__ == "__main__":
    main()

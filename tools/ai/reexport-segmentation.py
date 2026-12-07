#!/usr/bin/env python3
"""Re-export the SAM 2.1 and SegNext object-select models for ncnn: encoders with no tensor above
rank 4, decoders that take host-encoded prompts.

usage: python -I reexport-segmentation.py --dtai <darktable-ai checkout> --out <dir> [--work <dir>]
                                          [--models <id>,...] [--parts encoders,decoders,package]
                                          [--manifest <ai_models.json>] [--checkpoint <id>=<path> ...]
                                          [--no-repeat]

Runs inside a venv made by `uv sync --frozen --group sam21` (SAM models) or `--group segnext`
(SegNext) in a darktable-ai checkout at the pinned release commit, with vendor/sam2 and
vendor/SegNext checked out at their pinned commits; tools/ai/reexport/encoders-vm.sh sets that up.
The export code is darktable-ai's own convert.py, imported from the checkout and run unchanged,
so the toolchain is the one the shipped packages were built with.

Encoders, per model:
  1. Fetch the shipped package named in the manifest (sha256-checked) and the upstream checkpoint.
  2. Run the unmodified upstream encoder export and check that it reproduces the shipped
     encoder.onnx: byte-identical, or the same initializers, or (failing both) ORT outputs within
     REPRO_REL. No checkpoint hash is published, so this is what proves the weights are the same.
  3. Patch the window partition, un-partition and qkv split to the rank-4 b1-headfold layout
     (tools/ai/reexport/rank4.py), check the patched encoder against the unpatched one in PyTorch,
     export it the same way, and write it with fixed metadata to <out>/encoders/<id>/encoder.onnx.
     Unless --no-repeat, export it a second time and check the bytes are identical.
  4. Count the ops above rank 4 in the shipped and the new encoder (strict onnx shape inference on
     the new one), and compare the new encoder with the shipped one on ORT CPU on a seeded random
     image and on the Tests/fixtures/moonray-texture.png crop.

Decoders, per model, into <out>/decoders/<id>/:
  1. Reproduce the shipped decoder.onnx with the unmodified upstream export, as for the encoders.
  2. SAM: write prompt_encoder.bin (G, the four label embeddings and not_a_point from the
     checkpoint), read it back, and find each array bit for bit among the shipped decoder's
     constants.
  3. Encode fixed prompt sets the way the host does (bench-inference.py's encode_sam_prompts and
     click_maps), check them against upstream's PyTorch prompt encoding, and write them with the
     reference embeddings (SAM) or click-map hashes (SegNext) to golden-prompts.json.
  4. Export the decoder with fixed shapes and the prompt-masking subgraph replaced by the host
     inputs: SAM takes sparse_embeddings [1,32,256] and sparse_bias [1,32], which masks the token
     keys of its four token-attention sites, and computes LayerNorm2d's channel means as a 1x1
     convolution; SegNext takes click_maps [1,2,1024,1024], with its fusion-block qkv split at
     rank 4. Load it in ORT, fix its metadata, and export it again to
     check the bytes are identical.
  5. Check the input/output signature, that none of FORBIDDEN_OPS and no tensor above rank 4
     remain, and that the new decoder fed host-encoded prompts matches the shipped decoder fed the
     same prompts on ORT CPU, both on the shipped encoder's outputs for the crop, for every prompt
     set and once with mask feedback.
  6. Write config.json with the prompt attributes (SAM: prompt_points, prompt_encoder; SegNext:
     click_radius).

Package, per model, from the encoders and decoders parts' outputs (both must have status ok):
  Writes <out>/packages/<id>.dtmodel, a zip of encoder.onnx, decoder.onnx, config.json,
  prompt_encoder.bin (SAM) and whatever LICENSE/README/COPYING files the shipped package carries,
  with sorted members, fixed timestamps and permissions and one compression level, so the same inputs
  give the same bytes (checked by building it twice unless --no-repeat). Also writes
  <out>/reexport-manifest.json in the source manifest's schema (2 only) with `url` a file:// path to
  the package, sha256 and size filled, which convert-ncnn-models.py --manifest and
  bench-inference.py --manifest take as they are. golden-prompts.json stays out of the package.

Writes <out>/<part>/<id>.json per model and regenerates <out>/<part>-report.{json,md} from all of
them. Exits non-zero if any model of this run fails a check.
"""

import argparse
import contextlib
import gc
import hashlib
import importlib.util
import json
import os
import re
import shutil
import stat
import sys
import time
import urllib.parse
import urllib.request
import warnings
import zipfile
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent

TORCH_VERSION = "2.6.0"
ONNX_VERSION = "1.20.1"
ONNXSIM_VERSION = "0.6.2"
ONNXRUNTIME_VERSION = "1.24.2"
DTAI_COMMIT = "6bcd41c6f296ca692e6f845b25cf7cdb8148305c"
SAM2_COMMIT = "2b90b9f5ceec907a1c18123530e92e794ad901a4"
SEGNEXT_COMMIT = "db045f6d6bab73029457e2ced4fec4a92cc69600"
OPSET = 20
SEED = 804
INPUT_SIZE = 1024
TARGET_REL = 1e-4
TORCH_REL = 1e-4
REPRO_REL = 1e-6
LAYOUT = "b1-headfold"

SAM_CKPT = "https://dl.fbaipublicfiles.com/segment_anything_2/092824/"
MODELS = {
    "mask-object-sam21-tiny": dict(arch="sam2", config="configs/sam2.1/sam2.1_hiera_t.yaml",
                                   checkpoint=SAM_CKPT + "sam2.1_hiera_tiny.pt", above4=60),
    "mask-object-sam21-small": dict(arch="sam2", config="configs/sam2.1/sam2.1_hiera_s.yaml",
                                    checkpoint=SAM_CKPT + "sam2.1_hiera_small.pt", above4=84),
    "mask-object-sam21-base-plus": dict(arch="sam2", config="configs/sam2.1/sam2.1_hiera_b+.yaml",
                                        checkpoint=SAM_CKPT + "sam2.1_hiera_base_plus.pt", above4=132),
    "mask-object-segnext-b2hq": dict(arch="segnext", gdrive="1qkXIvxnlY3Z4xLYGWJcoAHBUNyDmvwPS",
                                     checkpoint_name="vitb_sa2_cocolvis_hq44k_epoch_0.pth", above4=40),
}
UPSTREAM_SCRIPT = {"sam2": "models/mask-object-sam21-small/convert.py",
                   "segnext": "models/mask-object-segnext-b2hq/convert.py"}
OUTPUT_NAMES = {"sam2": ["high_res_feats_0", "high_res_feats_1", "image_embed"], "segnext": ["image_feats"]}
PARTS = ("encoders", "decoders", "package")
SAM_SLOTS = 32

DECODER_INPUTS = {
    "sam2": [("image_embed", [1, 256, 64, 64]), ("high_res_feats_0", [1, 32, 256, 256]),
             ("high_res_feats_1", [1, 64, 128, 128]), ("sparse_embeddings", [1, SAM_SLOTS, 256]),
             ("sparse_bias", [1, SAM_SLOTS]), ("mask_input", [1, 1, 256, 256]), ("has_mask_input", [1])],
    "segnext": [("image_feats", [1, 768, 64, 64]), ("click_maps", [1, 2, INPUT_SIZE, INPUT_SIZE]),
                ("prev_mask", [1, 1, INPUT_SIZE, INPUT_SIZE])],
}
DECODER_OUTPUTS = {"sam2": ["masks", "iou_predictions"], "segnext": ["mask"]}
# Outputs in [0, 1] are judged by absolute error: an IoU prediction near 0 (a contradictory prompt
# set) makes a ratio to the reference's largest value explode on rounding noise.
PROBABILITY_OUTPUTS = {"sam2": ("iou_predictions",), "segnext": ("mask",)}
# (output, threshold) the host binarises: SAM masks are logits, SegNext's are probabilities.
MASK_OUTPUT = {"sam2": ("masks", 0.0), "segnext": ("mask", 0.5)}
MASK_IOU_MIN = 0.99
DECODER_REWRITE = {"sam2": "host prompt encoding, %d slots, additive token-key bias, channel mean by 1x1 conv"
                           % SAM_SLOTS,
                   "segnext": "host click maps, rank 4, " + LAYOUT}
SAM_OUTPUT_TOKENS = 6
# Prompt masking and index arithmetic over a dynamic point count; ncnn has none of them. Every Cast
# in today's decoders is either label selection or the sqrt(head_dim) of an attention computed from
# a runtime Shape, which constant-folds once all shapes are fixed, so no Cast may survive either.
FORBIDDEN_OPS = ("Equal", "Where", "Not", "Range", "Cast", "ScatterND", "OneHot", "LessOrEqual", "Less",
                 "Greater", "GreaterOrEqual", "And", "Or", "Xor", "NonZero")
# Allowed, but listed in the report: their presence means some shape was left to run time.
SHAPE_OPS = ("Shape", "ConstantOfShape", "Expand", "Tile", "ReduceMin")
EMBED_TOL = 1e-5


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


convert = load_file_module("convert_ncnn_models", HERE / "convert-ncnn-models.py")
bench = load_file_module("bench_inference", HERE / "bench-inference.py")
rank4 = load_file_module("reexport_rank4", HERE / "reexport" / "rank4.py")


def check_versions():
    from importlib.metadata import version

    got = {name: version(name).split("+")[0] for name in ("torch", "onnx", "onnxsim", "onnxruntime")}
    want = {"torch": TORCH_VERSION, "onnx": ONNX_VERSION, "onnxsim": ONNXSIM_VERSION,
            "onnxruntime": ONNXRUNTIME_VERSION}
    wrong = ["%s %s (want %s)" % (k, got[k], want[k]) for k in want if got[k] != want[k]]
    if wrong:
        sys.exit("wrong tool versions, the export would not match the shipped one: " + ", ".join(wrong))
    return got


def check_checkout(dtai):
    import subprocess

    def head(path):
        return subprocess.run(["git", "-C", str(path), "rev-parse", "HEAD"], capture_output=True,
                              text=True, check=True).stdout.strip()

    for path, want in ((dtai, DTAI_COMMIT), (dtai / "vendor" / "sam2", SAM2_COMMIT),
                       (dtai / "vendor" / "SegNext", SEGNEXT_COMMIT)):
        got = head(path)
        if got != want:
            sys.exit("%s is at %s, want %s" % (path, got, want))




def onnx_package(entry):
    """The ONNX package of a manifest entry: schema 3 nests it under packages.onnx, schema 2 has it
    at the top level."""
    pkg = entry.get("packages", {}).get("onnx", entry)
    return {k: pkg[k] for k in ("url", "sha256", "size")}


def shipped_package(model_id, manifest, work, need):
    """The shipped package's files by name, unpacked into a new directory under <work>/packages."""
    entries = {m["id"]: m for m in json.loads(manifest.read_text())["models"]}
    if model_id not in entries:
        raise RuntimeError("%s is not in %s" % (model_id, manifest))
    pkg = onnx_package(entries[model_id])
    dl = convert.fresh_dir(work / "packages", model_id + "-")
    archive = convert.download(pkg["url"], pkg["sha256"], pkg["size"], dl, work / "package-cache")
    unpacked = convert.fresh_dir(work / "packages", model_id + "-x-")
    files = {f.name: f for f in convert.unpack(archive, unpacked)}
    shutil.rmtree(dl)
    missing = [n for n in need if n not in files]
    if missing:
        raise RuntimeError("no %s in %s" % (", ".join(missing), pkg["url"]))
    return files, pkg


def shipped_encoder(model_id, manifest, work):
    files, pkg = shipped_package(model_id, manifest, work, ["encoder.onnx"])
    return files["encoder.onnx"], pkg


def fetch(url, dest):
    req = urllib.request.Request(url, headers={"User-Agent": "reexport-segmentation"})
    part = dest.with_name(dest.name + ".part")
    with urllib.request.urlopen(req, timeout=300) as resp, open(part, "wb") as out:
        shutil.copyfileobj(resp, out, 1 << 20)
    part.rename(dest)


def checkpoint(model_id, cfg, work, overrides):
    """The upstream checkpoint, downloaded once into its own directory under <work>/checkpoints."""
    if model_id in overrides:
        path = Path(overrides[model_id])
    else:
        if "gdrive" in cfg:
            name = cfg["checkpoint_name"]
            # darktable-ai's own download path for gdrive:// checkpoints.
            url = ("https://drive.usercontent.google.com/download?" +
                   urllib.parse.urlencode({"id": cfg["gdrive"], "export": "download", "confirm": "t"}))
        else:
            url = cfg["checkpoint"]
            name = url.rsplit("/", 1)[-1]
        folder = work / "checkpoints" / model_id
        folder.mkdir(parents=True, exist_ok=True)
        path = folder / name
        if not path.is_file():
            fetch(url, path)
    with open(path, "rb") as f:
        head = f.read(64)
    # Google Drive answers a refused download (quota, virus-scan page) with HTML and status 200.
    if head.lstrip().startswith(b"<"):
        raise RuntimeError("%s is an HTML page, not a checkpoint; pass --checkpoint %s=<file>"
                           % (path, model_id))
    return path, convert.sha256_file(path)




def load_upstream(arch, dtai):
    if arch == "sam2":
        for p in (dtai / "vendor" / "sam2" / "src", dtai / "vendor" / "sam2"):
            if str(p) not in sys.path:
                sys.path.insert(0, str(p))
    os.environ["DTAI_ROOT"] = str(dtai)
    return load_file_module("dtai_convert_" + arch, dtai / UPSTREAM_SCRIPT[arch])


def build(arch, upstream, config, ckpt):
    if arch == "sam2":
        model = upstream.build_sam2(config, str(ckpt), device="cpu")
        return model, upstream.SAM2EncoderOnnxModel(model).eval()
    model = upstream.load_segnext_model(str(ckpt))
    return model, upstream.SegNextEncoderOnnx(model).eval()


def hiera_block_forward(self, x):
    """sam2 MultiScaleBlock.forward at rank 4."""
    from sam2.modeling.backbones.hieradet import do_pool

    size = int(x.shape[1])
    shortcut = x
    x = self.norm1(x)
    if self.dim != self.dim_out:
        shortcut = do_pool(self.proj(x), self.pool)
    window = self.window_size or size
    windows = rank4.partition(x, window)
    attn = self.attn
    q, k, v = rank4.qkv_slices(attn.qkv(windows), attn.dim_out)
    window_out = window
    if self.q_stride:
        q = rank4.pool_windows(q, attn.q_pool, window)
        window_out = window // self.q_stride[0]
    heads = attn.num_heads
    out = rank4.attend(rank4.fold_heads(q, heads), rank4.fold_heads(k, heads), rank4.fold_heads(v, heads),
                       (attn.dim_out // heads) ** -0.5)
    out = attn.proj(rank4.unfold_heads(out, windows.shape[1]))
    x = rank4.unpartition(out, window_out, shortcut.shape[1])
    x = shortcut + self.drop_path(x)
    return x + self.drop_path(self.mlp(self.norm2(x)))


def vit_attention_forward(self, x):
    """SegNext Attention.forward at rank 4, for [1, N, C] (global) and [1, windows, tokens, C]."""
    shape = x.shape
    windows = x if x.dim() == 4 else x.reshape(1, 1, shape[1], shape[2])
    q, k, v = rank4.qkv_slices(self.qkv(windows), shape[-1])
    heads = self.num_heads
    out = rank4.attend(rank4.fold_heads(q, heads), rank4.fold_heads(k, heads), rank4.fold_heads(v, heads),
                       self.scale, scale_logits=True)
    out = self.proj_drop(self.proj(rank4.unfold_heads(out, windows.shape[1])))
    return out.reshape(shape)


def vit_window_geometry(vit, x_size, win_size):
    patch = vit.patch_embed.patch_size
    grid = x_size[0] // patch[0]
    if x_size[1] // patch[1] != grid:
        raise ValueError("SegNext window split needs a square grid")
    n_side = grid // (win_size[0] // patch[0])
    window = grid // n_side
    if window * n_side != grid:
        raise ValueError("SegNext grid %d does not split into %d windows per side" % (grid, n_side))
    return grid, window


def vit_window_split(self, x, x_size=(448, 448), win_size=(224, 224)):
    """[1, N, C] into [1, windows, tokens, C]; window order differs from upstream, which nothing
    between the split and its reverse depends on."""
    grid, window = vit_window_geometry(self, x_size, win_size)
    return rank4.partition(x.reshape(1, grid, grid, x.shape[-1]), window)


def vit_window_split_reverse(self, x, x_size=(448, 448), win_size=(224, 224)):
    grid, window = vit_window_geometry(self, x_size, win_size)
    return rank4.unpartition(x, window, grid).reshape(1, grid * grid, x.shape[-1])


@contextlib.contextmanager
def rank4_patches(arch):
    if arch == "sam2":
        from sam2.modeling.backbones import hieradet

        patches = [(hieradet.MultiScaleBlock, "forward", hiera_block_forward)]
    else:
        from isegm.model.modeling import models_vit

        patches = [(models_vit.Attention, "forward", vit_attention_forward),
                   (models_vit.VisionTransformer, "window_split", vit_window_split),
                   (models_vit.VisionTransformer, "window_split_reverse", vit_window_split_reverse)]
    with patched(patches):
        yield


@contextlib.contextmanager
def patched(patches):
    """Sets (owner, name, fn) attributes for the duration and restores the originals."""
    saved = [(owner, name, owner.__dict__[name]) for owner, name, _ in patches]
    try:
        for owner, name, fn in patches:
            setattr(owner, name, fn)
        yield
    finally:
        for owner, name, fn in saved:
            setattr(owner, name, fn)


def upstream_export(upstream, model, path):
    import torch

    path.parent.mkdir(parents=True, exist_ok=True)
    torch.manual_seed(SEED)
    upstream.run_encoder_export(model, output=str(path), opset=OPSET)


def finalize(path, model_id, part="encoder", rewrite="rank 4, " + LAYOUT):
    """Rewrites the export with fixed metadata and no doc strings, so reruns are byte-identical."""
    import onnx

    m = onnx.load(str(path))
    m.producer_name = "pytorch"
    m.producer_version = TORCH_VERSION
    m.doc_string = ""
    m.graph.doc_string = ""
    for node in m.graph.node:
        node.doc_string = ""
    del m.metadata_props[:]
    for key, value in (("source", "darktable-ai %s, %s %s" % (DTAI_COMMIT, model_id, part)),
                       ("rewrite", rewrite)):
        m.metadata_props.add(key=key, value=value)
    onnx.save(m, str(path))




def tensor_digest(t):
    from onnx import numpy_helper

    a = numpy_helper.to_array(t)
    return hashlib.sha256(str(a.dtype).encode() + str(a.shape).encode() + a.tobytes()).hexdigest()


def compare_models(shipped, ours):
    """How closely an export matches the shipped file: identical bytes, the same graph and
    initializers, or the same initializer contents under any names."""
    import onnx

    a_sha, b_sha = convert.sha256_file(shipped), convert.sha256_file(ours)
    out = {"shippedSha256": a_sha, "exportSha256": b_sha}
    if a_sha == b_sha:
        out["level"] = "identical"
        return out
    a, b = onnx.load(str(shipped)), onnx.load(str(ours))
    a_ops, b_ops = [n.op_type for n in a.graph.node], [n.op_type for n in b.graph.node]
    a_init = sorted(tensor_digest(t) for t in a.graph.initializer)
    b_init = sorted(tensor_digest(t) for t in b.graph.initializer)
    out.update(nodes=[len(a_ops), len(b_ops)], initializers=[len(a_init), len(b_init)],
               producer=[a.producer_name + " " + a.producer_version, b.producer_name + " " + b.producer_version])
    missing = len(set(a_init) - set(b_init))
    out["shippedInitializersNotInExport"] = missing
    if a_init == b_init:
        out["level"] = "same-graph-and-weights" if a_ops == b_ops else "same-weights"
    else:
        out["level"] = "different"
    return out


def feeds(arch):
    rng = np.random.default_rng(SEED)
    seeded = rng.uniform(0.0, 1.0, (3, INPUT_SIZE, INPUT_SIZE)).astype(np.float32)
    crop = bench.real_crop(INPUT_SIZE, INPUT_SIZE)
    cases = {"seeded": seeded, "crop": crop}
    for name, img in cases.items():
        if arch == "sam2":
            # Segmenter normalises outside the graph for SAM; SegNext bakes it in.
            img = (img * 255.0 - bench.IMAGENET_MEAN[:, None, None]) / bench.IMAGENET_STD[:, None, None]
        cases[name] = {"image": img[None].astype(np.float32)}
    return cases


def ort_outputs(path, cases):
    import onnxruntime

    sess = onnxruntime.InferenceSession(str(path), providers=["CPUExecutionProvider"])
    names = [o.name for o in sess.get_outputs()]
    results = {name: sess.run(None, feed) for name, feed in cases.items()}
    del sess
    gc.collect()
    return names, results


def torch_parity(wrapper, arch, cases):
    import torch

    x = torch.from_numpy(cases["seeded"]["image"])
    with torch.no_grad():
        ref = [t.numpy() for t in wrapper(x)] if arch == "sam2" else [wrapper(x).numpy()]
        with rank4_patches(arch):
            got = [t.numpy() for t in wrapper(x)] if arch == "sam2" else [wrapper(x).numpy()]
    return bench.compare(ref, got)


def ort_load_error(path):
    """None if ORT CPU loads the model, else the error and the node it names."""
    import onnxruntime

    try:
        sess = onnxruntime.InferenceSession(str(path), providers=["CPUExecutionProvider"])
    except Exception as exc:
        msg = str(exc)
        node = re.search(r"Node \(([^)]*)\)", msg)
        return {"node": node.group(1) if node else None, "error": msg[:600]}
    del sess
    return None


def hiera_block_checks(model, cases, work):
    """Every trunk block, patched, against the unpatched block on the input it gets in the encoder:
    in PyTorch, and exported alone at the encoder's opset and run on ORT CPU. Eager parity cannot
    see shape arithmetic that the exporter traces differently; the per-block export can, and names
    the block."""
    import onnxruntime
    import torch

    blocks = model.image_encoder.trunk.blocks
    inputs = {}

    def grab(i):
        return lambda module, args: inputs.setdefault(i, args[0].detach().clone())

    hooks = [b.register_forward_pre_hook(grab(i)) for i, b in enumerate(blocks)]
    try:
        with torch.no_grad():
            model.image_encoder(torch.from_numpy(cases["seeded"]["image"]))
    finally:
        for hook in hooks:
            hook.remove()
    path = work / "blocks" / "block.onnx"
    path.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    for i, block in enumerate(blocks):
        x = inputs[i]
        row = {"block": i, "size": int(x.shape[1]), "dim": block.dim, "dimOut": block.dim_out,
               "heads": block.attn.num_heads, "window": block.window_size,
               "qStride": list(block.q_stride) if block.q_stride else None}
        with torch.no_grad():
            ref = block(x).numpy()
            with rank4_patches("sam2"):
                got = block(x).numpy()
        row["torch"] = cell(bench.compare([ref], [got]))
        try:
            with rank4_patches("sam2"), warnings.catch_warnings():
                warnings.simplefilter("ignore")
                torch.onnx.export(block, (x,), str(path), opset_version=OPSET, input_names=["x"],
                                  output_names=["y"])
            load = ort_load_error(path)
            if load:
                row["ort"] = {"error": load}
            else:
                sess = onnxruntime.InferenceSession(str(path), providers=["CPUExecutionProvider"])
                row["ort"] = cell(bench.compare([ref], sess.run(None, {"x": x.numpy()})))
                del sess
        except Exception as exc:
            row["ort"] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:400])}
        row["ok"] = passes(row["torch"], TORCH_REL) and passes(row["ort"], TORCH_REL)
        print("    block %d size %d dim %d->%d heads %d window %d q_stride %s: torch %s, ORT %s%s" % (
            i, row["size"], row["dim"], row["dimOut"], row["heads"], row["window"], row["qStride"],
            fmt(row["torch"]), fmt(row["ort"]), "" if row["ok"] else "  FAILED"), flush=True)
        rows.append(row)
    path.unlink(missing_ok=True)
    return rows


def cell(cmp):
    keys = ("maxRel", "maxAbs", "meanRel", "nonFinite", "refNonFinite")
    return {k: cmp[k] for k in keys if k in cmp} if "maxRel" in cmp else {"error": cmp}


def passes(cmp, tol):
    return "maxRel" in cmp and not cmp.get("nonFinite") and not cmp.get("refNonFinite") and cmp["maxRel"] <= tol


def total(ranks):
    return sum(ranks.get("aboveRank4", {}).values())


def run_model(model_id, args, upstreams, rep):
    """Fills rep in place, so a step that raises leaves the results of the steps before it."""
    cfg = MODELS[model_id]
    arch = cfg["arch"]
    started = time.time()
    work = args.work / model_id
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    shipped, pkg = shipped_encoder(model_id, args.manifest, args.work)
    rep["shippedPackage"] = pkg
    ckpt, ckpt_sha = checkpoint(model_id, cfg, args.work, args.checkpoints)
    rep["checkpoint"] = {"file": ckpt.name, "sha256": ckpt_sha, "size": ckpt.stat().st_size}

    if arch not in upstreams:
        upstreams[arch] = load_upstream(arch, args.dtai)
    upstream = upstreams[arch]
    model, wrapper = build(arch, upstream, cfg.get("config"), ckpt)
    cases = feeds(arch)

    print("  unmodified upstream export", flush=True)
    repro_path = work / "upstream" / "encoder.onnx"
    upstream_export(upstream, model, repro_path)
    repro = compare_models(shipped, repro_path)
    print("  ORT on the shipped encoder", flush=True)
    shipped_names, shipped_out = ort_outputs(shipped, cases)
    if shipped_names != OUTPUT_NAMES[arch]:
        rep["failures"].append("shipped encoder outputs %s, expected %s" % (shipped_names, OUTPUT_NAMES[arch]))
    if repro["level"] == "different":
        _, repro_out = ort_outputs(repro_path, {"seeded": cases["seeded"]})
        cmp = bench.compare(shipped_out["seeded"], repro_out["seeded"])
        repro["ortSeeded"] = cell(cmp)
        repro["ok"] = passes(cmp, REPRO_REL)
        repro["level"] = "same-outputs" if repro["ok"] else "different"
    else:
        repro["ok"] = True
    rep["reproduction"] = repro
    if not repro["ok"]:
        rep["failures"].append("the unmodified upstream export does not reproduce the shipped encoder "
                               "(initializers differ and ORT max rel exceeds %g): the checkpoint or the "
                               "toolchain is not the one the package was built with" % REPRO_REL)
    repro_path.unlink()

    print("  torch parity, patched vs upstream modules", flush=True)
    tcmp = torch_parity(wrapper, arch, cases)
    rep["torchSeeded"] = cell(tcmp)
    if not passes(tcmp, TORCH_REL):
        rep["failures"].append("patched encoder differs from upstream in PyTorch")
    if arch == "sam2":
        print("  per-block parity, patched vs upstream, PyTorch and per-block ORT", flush=True)
        rep["blocks"] = hiera_block_checks(model, cases, work)
        bad = [r["block"] for r in rep["blocks"] if not r["ok"]]
        if bad:
            rep["failures"].append("patched trunk blocks %s differ from upstream (see blocks)" % bad)

    print("  rank-4 export", flush=True)
    final = args.out / "encoders" / model_id / "encoder.onnx"
    final.parent.mkdir(parents=True, exist_ok=True)
    if final.exists():
        final.unlink()
    try:
        with rank4_patches(arch):
            upstream_export(upstream, model, final)
    except Exception as exc:
        rep["failures"].append("rank-4 export: %s: %s" % (type(exc).__name__, str(exc)[:600]))
    if not final.is_file():
        return rep
    load = ort_load_error(final)
    if load:
        rep["ortLoad"] = load
        if not any(f.startswith("rank-4 export") for f in rep["failures"]):
            rep["failures"].append("ORT cannot load the rank-4 encoder at node %s: %s" % (load["node"], load["error"]))
        return rep
    finalize(final, model_id)
    rep["encoder"] = {"path": str(final.relative_to(args.out)), "sha256": convert.sha256_file(final),
                      "size": final.stat().st_size}
    if args.repeat:
        print("  rank-4 export, repeat", flush=True)
        again = work / "repeat" / "encoder.onnx"
        with rank4_patches(arch):
            upstream_export(upstream, model, again)
        finalize(again, model_id)
        rep["deterministic"] = convert.sha256_file(again) == rep["encoder"]["sha256"]
        if not rep["deterministic"]:
            rep["failures"].append("two rank-4 exports differ in bytes")
        again.unlink()
    del model, wrapper
    gc.collect()

    print("  rank check", flush=True)
    try:
        rep["ranksBefore"] = rank4.rank_check(shipped)
    except Exception as exc:
        rep["ranksBefore"] = rank4.rank_check(shipped, strict=False)
        rep["ranksBefore"]["strictError"] = "%s: %s" % (type(exc).__name__, str(exc)[:300])
    rep["ranksBefore"]["expectedTotal"] = cfg["above4"]
    try:
        rep["ranksAfter"] = rank4.rank_check(final)
    except Exception as exc:
        rep["ranksAfter"] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:400])}
        rep["failures"].append("strict shape inference fails on the new encoder")
    after = rep["ranksAfter"]
    if after.get("aboveRank4") or after.get("unknownRank"):
        rep["failures"].append("new encoder has ops above rank 4 or of unknown rank")

    print("  ORT parity, new vs shipped", flush=True)
    names, new_out = ort_outputs(final, cases)
    if names != shipped_names:
        rep["failures"].append("output names changed: %s vs %s" % (names, shipped_names))
    rep["ort"] = {}
    for case in cases:
        cmp = bench.compare(shipped_out[case], new_out[case])
        rep["ort"][case] = cell(cmp)
        if not passes(cmp, TARGET_REL):
            rep["failures"].append("ORT %s max rel above %g" % (case, TARGET_REL))

    shutil.rmtree(shipped.parent, ignore_errors=True)
    rep["seconds"] = round(time.time() - started, 1)
    return rep


LEGACY_INPUTS = {"sam2": ["image_embed", "high_res_feats_0", "high_res_feats_1", "point_coords", "point_labels",
                          "mask_input", "has_mask_input"],
                 "segnext": ["image_feats", "point_coords", "point_labels", "prev_mask"]}


def sam_attention_forward(original):
    """sam2's Attention.forward, plus token_key_bias added to the logits before the softmax when an
    instance has one set; instances without it run the original."""

    def forward(self, q, k, v):
        bias = getattr(self, "token_key_bias", None)
        if bias is None:
            return original(self, q, k, v)
        import torch.nn.functional as F

        q = self._separate_heads(self.q_proj(q), self.num_heads)
        k = self._separate_heads(self.k_proj(k), self.num_heads)
        v = self._separate_heads(self.v_proj(v), self.num_heads)
        dropout_p = getattr(self, "dropout_p", 0.0) if self.training else 0.0
        # A float mask exports as one Add on the logits; a bool mask would export as Where.
        out = F.scaled_dot_product_attention(q, k, v, attn_mask=bias, dropout_p=dropout_p)
        return self.out_proj(self._recombine_heads(out))

    return forward


def layer_norm_2d_forward(self, x):
    """sam2's LayerNorm2d with each channel mean taken by a 1x1 convolution of weight 1/C.

    pnnx 20261020 turns the ReduceMean over the channel axis into an ncnn Reduction with an empty
    axis list, so ncnn does not average over channels and the LayerNorm2d layers of the mask
    downscaling and the output upscaling come out wrong. A Convolution has no axis to lose. C is a
    power of two in every SAM 2.1 decoder, so x/C is exact and only the summation order differs."""
    import torch
    import torch.nn.functional as F

    channels = x.shape[1]
    ones = torch.full((1, channels, 1, 1), 1.0 / channels, dtype=x.dtype)
    u = F.conv2d(x, ones)
    s = F.conv2d((x - u).pow(2), ones)
    x = (x - u) / torch.sqrt(s + self.eps)
    return self.weight[:, None, None] * x + self.bias[:, None, None]


@contextlib.contextmanager
def decoder_patches(arch):
    if arch == "sam2":
        from sam2.modeling import sam2_utils
        from sam2.modeling.sam import transformer

        original = transformer.Attention.__dict__["forward"]
        patches = [(transformer.Attention, "forward", sam_attention_forward(original)),
                   (sam2_utils.LayerNorm2d, "forward", layer_norm_2d_forward)]
    else:
        from isegm.model.modeling import models_vit

        patches = [(models_vit.Attention, "forward", vit_attention_forward)]
    with patched(patches):
        yield


def sam_host_decoder(upstream, model):
    """Upstream's SAM decoder wrapper with the point encoding taken from the inputs: its
    point_coords and point_labels positions become sparse_embeddings and sparse_bias. The bias,
    behind zeros for the output tokens, masks the token keys of self_attn and
    cross_attn_image_to_token in every layer; tokens are only queries everywhere else, and only the
    output tokens are read, so padding slots cannot reach the masks."""
    import torch

    dec = model.sam_mask_decoder
    sites = [a for layer in dec.transformer.layers for a in (layer.self_attn, layer.cross_attn_image_to_token)]
    n_out = dec.num_mask_tokens + 1 + (1 if getattr(dec, "pred_obj_scores", False) else 0)
    if len(sites) != 4 or n_out != SAM_OUTPUT_TOKENS:
        raise RuntimeError("SAM decoder has %d token-key attentions and %d output tokens, the contract "
                           "says 4 and %d" % (len(sites), n_out, SAM_OUTPUT_TOKENS))

    class HostPromptSamDecoder(upstream.SAM2DecoderOnnxModel):
        def _embed_points(self, sparse_embeddings, sparse_bias):
            slots = int(sparse_bias.shape[1])
            bias = torch.cat([torch.zeros(1, n_out, dtype=sparse_bias.dtype), sparse_bias], dim=1)
            bias = bias.reshape(1, 1, 1, n_out + slots)
            for attn in sites:
                attn.token_key_bias = bias
            return sparse_embeddings

        def forward(self, *inputs):
            try:
                return super().forward(*inputs)
            finally:
                for attn in sites:
                    attn.token_key_bias = None

    return HostPromptSamDecoder(model, multimask_output=True).eval()


def segnext_host_decoder(upstream, model):
    """Upstream's SegNext decoder wrapper taking the click maps instead of computing them."""

    class HostClickSegNextDecoder(upstream.SegNextDecoderOnnx):
        def forward(self, image_feats, click_maps, prev_mask):
            return super().forward(image_feats, click_maps, None, prev_mask)

        def _compute_dist_maps(self, click_maps, labels):
            return click_maps

    return HostClickSegNextDecoder(model).eval()


def upstream_decoder(arch, upstream, model):
    if arch == "sam2":
        return upstream.SAM2DecoderOnnxModel(model, multimask_output=True).eval()
    return upstream.SegNextDecoderOnnx(model).eval()


def f32(values):
    """float32 values as the shortest decimal that reads back to the same float32."""
    return [float(str(v)) for v in np.asarray(values, np.float32).reshape(-1)]


def spread_points(n, seed):
    """n prompts at 1/64-pixel positions, two positive to one negative."""
    rng = np.random.default_rng(seed)
    xy = np.round(rng.uniform(24.0, INPUT_SIZE - 24.0, (n, 2)) * 64.0) / 64.0
    return [(float(x), float(y), 0 if i % 3 == 2 else 1) for i, (x, y) in enumerate(xy)]


def prompt_sets(arch):
    """(name, prompts) in decoder pixels, enc.scale already applied. The SAM sets end with the most
    prompts the slots hold (all live, no padding slot) and one fewer (one padding slot)."""
    three = [(400.5, 380.25, 1), (610.75, 620.5, 0), (512.0, 700.125, 1)]
    if arch == "sam2":
        box = [(300.25, 280.5, 2), (720.75, 760.25, 3)]
        most = SAM_SLOTS - bench.SAM_NOT_A_POINT_SLOTS
        return [("1 point", [(512.25, 498.75, 1)]), ("3 points", three), ("box", box),
                ("box + 2 points", box + [(500.5, 520.25, 1), (350.75, 700.5, 0)]),
                ("%d points" % (most - 1), spread_points(most - 1, SEED + 1)),
                ("%d points" % most, spread_points(most, SEED + 2))]
    # Off-grid coordinates put pixel centres right at a disk edge; the corners clip disks.
    return [("1 click", [(512.25, 498.75, 1)]), ("3 clicks", three),
            ("24 clicks", spread_points(24, SEED + 1)),
            ("overlaps and borders", [(500.3, 500.7, 1), (503.6, 502.2, 0), (1.25, 1022.75, 1), (0.0, 0.0, 0),
                                      (1023.0, 4.5, 0), (507.0, 497.0, 1)])]


def legacy_prompt_feeds(arch, prompts):
    """Today's decoder inputs as Segmenter::decodeLocked builds them: SAM gets a trailing (0, 0)
    point labelled -1."""
    coords = [[x, y] for x, y, _ in prompts]
    labels = [float(label) for _, _, label in prompts]
    if arch == "sam2":
        coords.append([0.0, 0.0])
        labels.append(-1.0)
    return {"point_coords": np.array([coords], np.float32), "point_labels": np.array([labels], np.float32)}


def host_prompt_feeds(arch, prompts, weights):
    if arch == "sam2":
        emb, bias = bench.encode_sam_prompts(prompts, weights, SAM_SLOTS, INPUT_SIZE)
        return {"sparse_embeddings": emb, "sparse_bias": bias}
    return {"click_maps": bench.click_maps(prompts, INPUT_SIZE, bench.SEGNEXT_CLICK_RADIUS)}


def mask_feeds(arch, prev):
    if arch == "sam2":
        mask = np.zeros([1, 1, 256, 256], np.float32) if prev is None else prev
        return {"mask_input": mask, "has_mask_input": np.array([0.0 if prev is None else 1.0], np.float32)}
    return {"prev_mask": np.zeros([1, 1, INPUT_SIZE, INPUT_SIZE], np.float32) if prev is None else prev}


def decoder_feed(arch, enc, prompts, prev, host=False, weights=None):
    """Today's decoder inputs, or with host=True the new decoder's."""
    feed = dict(enc)
    feed.update(host_prompt_feeds(arch, prompts, weights) if host else legacy_prompt_feeds(arch, prompts))
    feed.update(mask_feeds(arch, prev))
    return feed


def feedback_mask(arch, outputs):
    """What Segmenter feeds back: SAM's highest-IoU mask (first on ties), SegNext's mask."""
    if arch == "sam2":
        masks, iou = outputs
        best = int(np.argmax(iou[0]))
        return np.ascontiguousarray(masks[:, best:best + 1], np.float32)
    return np.ascontiguousarray(outputs[0], np.float32)


def sam_prompt_weights(model):
    pe = model.sam_prompt_encoder
    gauss = pe.pe_layer.positional_encoding_gaussian_matrix.detach().numpy().astype(np.float32)
    points = np.concatenate([pe.point_embeddings[i].weight.detach().numpy()
                             for i in range(pe.num_point_embeddings)]).astype(np.float32)
    not_a_point = pe.not_a_point_embed.weight.detach().numpy().reshape(-1).astype(np.float32)
    return gauss, points, not_a_point


def write_prompt_weights(path, weights):
    """The NPEW file: magic, uint32 version 1, embed_dim, num_freqs, num_labels, then float32 G
    [2][num_freqs], point_embeddings [num_labels][embed_dim] and not_a_point [embed_dim], all
    little-endian."""
    import struct

    gauss, points, not_a_point = weights
    if gauss.shape != (2, 128) or points.shape != (4, 256) or not_a_point.shape != (256,):
        raise RuntimeError("prompt encoder shapes %s %s %s, the contract says (2,128) (4,256) (256,)"
                           % (gauss.shape, points.shape, not_a_point.shape))
    blob = (bench.PROMPT_WEIGHTS_MAGIC + struct.pack("<4I", 1, not_a_point.shape[0], gauss.shape[1], points.shape[0])
            + gauss.astype("<f4").tobytes() + points.astype("<f4").tobytes() + not_a_point.astype("<f4").tobytes())
    path.write_bytes(blob)
    return len(blob)


def onnx_float_constants(path):
    import onnx
    from onnx import numpy_helper

    m = onnx.load(str(path))
    arrays = [numpy_helper.to_array(t) for t in m.graph.initializer]
    for node in m.graph.node:
        if node.op_type == "Constant":
            arrays += [numpy_helper.to_array(a.t) for a in node.attribute if a.name == "value"]
    return [a for a in arrays if a.dtype == np.float32]


def weights_cross_check(weights, shipped_decoder):
    """Where each prompt-encoder array appears bit for bit among the shipped decoder's constants."""
    constants = onnx_float_constants(shipped_decoder)
    gauss, points, not_a_point = weights
    wanted = ([("G", gauss)] + [("point_embeddings[%d]" % i, points[i]) for i in range(len(points))]
              + [("not_a_point", not_a_point)])
    out = {}
    for name, want in wanted:
        flat = want.reshape(-1)
        same = [a.reshape(-1) for a in constants if a.size == flat.size]
        if any(np.array_equal(a, flat) for a in same):
            out[name] = "exact"
        elif want.ndim == 2 and any(np.array_equal(a, want.T.reshape(-1)) for a in same):
            out[name] = "exact, transposed"
        else:
            out[name] = {"closestMaxAbs": min((float(np.abs(a - flat).max()) for a in same), default=None)}
    return out


def golden_prompts(arch, model_id, reference, sets, weights, rep):
    """golden-prompts.json content, and the host encoding checked against the upstream PyTorch
    encoding of the same prompts."""
    import torch

    golden = {"model": model_id, "arch": arch, "inputSize": INPUT_SIZE,
              "coordinates": "decoder input pixels, enc.scale applied; (x, y) with x the column",
              "sets": []}
    if arch == "sam2":
        golden.update(promptPoints=SAM_SLOTS, notAPointSlots=bench.SAM_NOT_A_POINT_SLOTS,
                      padBias=float(bench.SAM_PAD_BIAS), promptEncoder=bench.PROMPT_WEIGHTS_DEFAULT,
                      sparseEmbeddings="reference rows of the live slots (prompts, then 2 not_a_point); "
                                       "the remaining slots hold not_a_point")
    else:
        golden.update(clickRadius=bench.SEGNEXT_CLICK_RADIUS,
                      clickMaps="sha256 of the float32 little-endian [1,2,%d,%d] maps, channel 0 label 1, "
                                "channel 1 label 0" % (INPUT_SIZE, INPUT_SIZE))
    checks = []
    for name, prompts in sets:
        legacy = legacy_prompt_feeds(arch, prompts)
        coords, labels = torch.from_numpy(legacy["point_coords"]), torch.from_numpy(legacy["point_labels"])
        host = host_prompt_feeds(arch, prompts, weights)
        entry = {"name": name, "points": [f32([x, y]) for x, y, _ in prompts], "labels": [int(l) for _, _, l in prompts]}
        with torch.no_grad():
            if arch == "sam2":
                ref = reference._embed_points(coords, labels).numpy()[0]
                live = ref.shape[0]
                emb, bias = host["sparse_embeddings"][0], host["sparse_bias"][0]
                diff = float(np.abs(emb[:live] - ref).max())
                pad_ok = bool(np.array_equal(emb[live:], np.tile(weights[2], (SAM_SLOTS - live, 1))))
                bias_ok = bool(np.all(bias[:live] == 0.0) and np.all(bias[live:] == np.float32(bench.SAM_PAD_BIAS)))
                entry.update(liveSlots=live, sparseEmbeddings=[f32(row) for row in ref], sparseBias=f32(bias))
                check = {"set": name, "liveSlots": live, "hostVsTorchMaxAbs": diff, "paddingIsNotAPoint": pad_ok,
                         "bias": bias_ok, "ok": diff <= EMBED_TOL and pad_ok and bias_ok}
            else:
                ref = reference._compute_dist_maps(coords, labels).numpy()
                maps = host["click_maps"]
                differ = int(np.count_nonzero(ref != maps))
                entry.update(clickMapSha256=hashlib.sha256(maps.astype("<f4").tobytes()).hexdigest(),
                             onPixels=[int(maps[0, c].sum()) for c in range(2)])
                check = {"set": name, "pixelsDifferingFromTorch": differ, "onPixels": entry["onPixels"],
                         "ok": differ == 0}
        golden["sets"].append(entry)
        checks.append(check)
        if not check["ok"]:
            rep["failures"].append("host prompt encoding differs from upstream PyTorch for %s" % name)
    return golden, checks


def decoder_signature(path):
    import onnx

    g = onnx.load(str(path)).graph
    inits = {i.name for i in g.initializer}

    def dims(vi):
        return [d.dim_value if d.HasField("dim_value") else (d.dim_param or None) for d in vi.type.tensor_type.shape.dim]

    return [[i.name, dims(i)] for i in g.input if i.name not in inits], [o.name for o in g.output]


def op_counts(path):
    import onnx

    counts = {}
    for node in onnx.load(str(path)).graph.node:
        counts[node.op_type] = counts.get(node.op_type, 0) + 1
    return counts


def pick(counts, names):
    return {k: counts[k] for k in names if counts.get(k)}


def as_list(out):
    return [t.numpy() for t in out] if isinstance(out, (tuple, list)) else [out.numpy()]


def mask_ious(ref, got, threshold):
    """IoU of ref > threshold and got > threshold per mask channel (1 when both are empty), and the
    count of pixels that differ."""
    r = np.asarray(ref)
    a = r.reshape(-1, r.shape[-2] * r.shape[-1]) > threshold
    b = np.asarray(got).reshape(a.shape) > threshold
    inter = np.count_nonzero(a & b, axis=1)
    union = np.count_nonzero(a | b, axis=1)
    ious = [float(i) / u if u else 1.0 for i, u in zip(inter, union)]
    return ious, int(np.count_nonzero(a != b))


def decoder_compare(arch, ref, got):
    """Per-output errors on each output's own scale (relative to the reference's largest value for
    logits, absolute for probabilities), the node tolerances on that scale, binary-mask IoU, and for
    SAM whether the highest IoU prediction picks the same mask."""
    names = DECODER_OUTPUTS[arch]
    if len(ref) != len(names) or len(got) != len(names):
        return {"error": "output counts %d / %d, expected %d" % (len(ref), len(got), len(names))}
    out = {"outputs": {}, "nonFinite": 0}
    for name, r, g in zip(names, ref, got):
        cmp = bench.compare([r], [g])
        if "maxRel" not in cmp:
            return {"error": {name: cmp}}
        prob = name in PROBABILITY_OUTPUTS[arch]
        cmp["scale"] = "abs" if prob else "rel"
        cmp["scaledMax"] = cmp["maxAbs"] if prob else cmp["maxRel"]
        cmp["scaledMean"] = cmp["meanAbs"] if prob else cmp["meanRel"]
        out["outputs"][name] = cmp
        out["nonFinite"] += cmp.get("nonFinite", 0) + cmp.get("refNonFinite", 0)
    scaled = list(out["outputs"].values())
    out["scaledMax"] = max(c["scaledMax"] for c in scaled)
    out["scaledMean"] = max(c["scaledMean"] for c in scaled)
    out["maxAbs"] = max(c["maxAbs"] for c in scaled)
    out["meanAbs"] = max(c["meanAbs"] for c in scaled)
    out["node"] = out["scaledMax"] <= bench.NODE_MAX_TOL and out["scaledMean"] <= bench.NODE_MEAN_TOL
    mask_name, threshold = MASK_OUTPUT[arch]
    k = names.index(mask_name)
    out["maskIous"], out["maskPixelsDiffer"] = mask_ious(ref[k], got[k], threshold)
    out["maskIou"] = min(out["maskIous"])
    if arch == "sam2":
        r_iou = np.asarray(ref[names.index("iou_predictions")], np.float64).reshape(-1)
        g_iou = np.asarray(got[names.index("iou_predictions")], np.float64).reshape(-1)
        top = np.sort(r_iou)[::-1]
        out["bestMask"] = [int(np.argmax(r_iou)), int(np.argmax(g_iou))]
        # A near-tie can flip on rounding; only a flip the reference's margin rules out is an error.
        out["bestMarginRef"] = float(top[0] - top[1]) if top.size > 1 else float("inf")
    return out


def decoder_passes(c, tol):
    if "error" in c or c["nonFinite"] or c["scaledMax"] > tol or c["maskIou"] < MASK_IOU_MIN:
        return False
    best = c.get("bestMask")
    return best is None or best[0] == best[1] or c["bestMarginRef"] <= c["outputs"]["iou_predictions"]["maxAbs"]


def decoder_torch_parity(arch, upstream_wrapper, host_wrapper, enc, prompts, weights):
    """The host-prompt decoder under the patches against the upstream decoder, in PyTorch."""
    import torch

    legacy = decoder_feed(arch, enc, prompts, None)
    host = decoder_feed(arch, enc, prompts, None, True, weights)
    with torch.no_grad():
        ref = as_list(upstream_wrapper(*[torch.from_numpy(legacy[n]) for n in LEGACY_INPUTS[arch]]))
        with decoder_patches(arch):
            got = as_list(host_wrapper(*[torch.from_numpy(host[n]) for n, _ in DECODER_INPUTS[arch]]))
    return decoder_compare(arch, ref, got)


def export_host_decoder(arch, upstream, wrapper, feed, path):
    import torch

    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        path.unlink()
    names = [n for n, _ in DECODER_INPUTS[arch]]
    args = tuple(torch.from_numpy(np.ascontiguousarray(feed[n])) for n in names)
    torch.manual_seed(SEED)
    with decoder_patches(arch), warnings.catch_warnings():
        warnings.simplefilter("ignore")
        torch.onnx.export(wrapper, args, str(path), export_params=True, verbose=False, opset_version=OPSET,
                          do_constant_folding=True, input_names=names, output_names=DECODER_OUTPUTS[arch],
                          dynamo=False)
    upstream.simplify_model(str(path))


def upstream_decoder_export(arch, upstream, model, enc, path):
    import torch

    path.parent.mkdir(parents=True, exist_ok=True)
    t = {k: torch.from_numpy(v) for k, v in enc.items()}
    torch.manual_seed(SEED)
    if arch == "sam2":
        upstream.run_decoder_export(model, output=str(path), opset=OPSET, high_res_feats_0=t["high_res_feats_0"],
                                    high_res_feats_1=t["high_res_feats_1"], image_embed=t["image_embed"])
    else:
        upstream.run_decoder_export(model, str(path), OPSET, t["image_feats"])


def check_contract_constants():
    want = {"SAM_PROMPT_SLOTS": SAM_SLOTS, "SAM_PAD_BIAS": -1e4, "SAM_NOT_A_POINT_SLOTS": 2,
            "SEGNEXT_CLICK_RADIUS": 5, "PROMPT_WEIGHTS_MAGIC": b"NPEW", "PROMPT_WEIGHTS_DEFAULT": "prompt_encoder.bin"}
    wrong = ["%s=%r" % (k, getattr(bench, k)) for k, v in want.items() if getattr(bench, k) != v]
    if wrong:
        raise RuntimeError("bench-inference.py's host prompt encoding disagrees with the contract: " + ", ".join(wrong))


def run_decoder(model_id, args, upstreams, rep):
    """Fills rep in place, so a step that raises leaves the results of the steps before it."""
    import onnxruntime

    check_contract_constants()
    cfg = MODELS[model_id]
    arch = cfg["arch"]
    started = time.time()
    work = args.work / (model_id + "-decoder")
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    out_dir = args.out / "decoders" / model_id
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)

    files, pkg = shipped_package(model_id, args.manifest, args.work, ["encoder.onnx", "decoder.onnx", "config.json"])
    rep["shippedPackage"] = pkg
    shipped = files["decoder.onnx"]
    ckpt, ckpt_sha = checkpoint(model_id, cfg, args.work, args.checkpoints)
    rep["checkpoint"] = {"file": ckpt.name, "sha256": ckpt_sha, "size": ckpt.stat().st_size}
    if arch not in upstreams:
        upstreams[arch] = load_upstream(arch, args.dtai)
    upstream = upstreams[arch]
    model, _ = build(arch, upstream, cfg.get("config"), ckpt)
    reference = upstream_decoder(arch, upstream, model)
    host_wrapper = sam_host_decoder(upstream, model) if arch == "sam2" else segnext_host_decoder(upstream, model)

    legacy_inputs, legacy_outputs = decoder_signature(shipped)
    if [n for n, _ in legacy_inputs] != LEGACY_INPUTS[arch] or legacy_outputs != DECODER_OUTPUTS[arch]:
        raise RuntimeError("shipped decoder takes %s and gives %s" % (legacy_inputs, legacy_outputs))

    print("  shipped encoder on the crop", flush=True)
    names, outs = ort_outputs(files["encoder.onnx"], {"crop": feeds(arch)["crop"]})
    enc = dict(zip(names, outs["crop"]))
    sets = prompt_sets(arch)

    print("  unmodified upstream decoder export", flush=True)
    repro_path = work / "upstream" / "decoder.onnx"
    upstream_decoder_export(arch, upstream, model, enc, repro_path)
    repro = compare_models(shipped, repro_path)
    if repro["level"] == "different":
        feed = decoder_feed(arch, enc, sets[1][1], None)
        _, a = ort_outputs(shipped, {"x": feed})
        _, b = ort_outputs(repro_path, {"x": feed})
        cmp = bench.compare(a["x"], b["x"])
        repro["ort"] = cell(cmp)
        repro["ok"] = passes(cmp, REPRO_REL)
        repro["level"] = "same-outputs" if repro["ok"] else "different"
    else:
        repro["ok"] = True
    rep["reproduction"] = repro
    if not repro["ok"]:
        rep["failures"].append("the unmodified upstream export does not reproduce the shipped decoder")
    repro_path.unlink()

    weights = None
    if arch == "sam2":
        print("  prompt encoder weights", flush=True)
        source = sam_prompt_weights(model)
        bin_path = out_dir / bench.PROMPT_WEIGHTS_DEFAULT
        size = write_prompt_weights(bin_path, source)
        weights = bench.read_prompt_weights(bin_path)
        read_back = all(np.array_equal(a, b) for a, b in zip(weights, source))
        cross = weights_cross_check(source, shipped)
        rep["promptEncoder"] = {"file": bin_path.name, "size": size, "sha256": convert.sha256_file(bin_path),
                                "readBackExact": read_back, "vsShippedDecoder": cross}
        if size != 6164 or not read_back:
            rep["failures"].append("%s is %d bytes or does not read back exactly" % (bin_path.name, size))
        bad = [k for k, v in cross.items() if not (isinstance(v, str) and v.startswith("exact"))]
        if bad:
            rep["failures"].append("prompt encoder arrays %s are not constants of the shipped decoder" % bad)

    print("  golden prompts", flush=True)
    golden, checks = golden_prompts(arch, model_id, reference, sets, weights, rep)
    rep["goldenChecks"] = checks

    print("  torch parity, host-prompt decoder vs upstream", flush=True)
    rep["torch"] = {}
    for name, prompts in sets:
        cmp = decoder_torch_parity(arch, reference, host_wrapper, enc, prompts, weights)
        rep["torch"][name] = cmp
        print("    %-34s %s" % (name, decoder_fmt(cmp)), flush=True)
        if not decoder_passes(cmp, TORCH_REL):
            rep["failures"].append("host-prompt decoder differs from upstream in PyTorch for %s" % name)

    print("  decoder export", flush=True)
    final = out_dir / "decoder.onnx"
    export_feed = decoder_feed(arch, enc, sets[1][1], None, True, weights)
    try:
        export_host_decoder(arch, upstream, host_wrapper, export_feed, final)
    except Exception as exc:
        rep["failures"].append("decoder export: %s: %s" % (type(exc).__name__, str(exc)[:600]))
    if not final.is_file():
        return rep
    load = ort_load_error(final)
    if load:
        rep["ortLoad"] = load
        rep["failures"].append("ORT cannot load the new decoder at node %s: %s" % (load["node"], load["error"]))
        return rep
    finalize(final, model_id, "decoder", DECODER_REWRITE[arch])
    rep["decoder"] = {"path": str(final.relative_to(args.out)), "sha256": convert.sha256_file(final),
                      "size": final.stat().st_size}
    if args.repeat:
        print("  decoder export, repeat", flush=True)
        again = work / "repeat" / "decoder.onnx"
        export_host_decoder(arch, upstream, host_wrapper, export_feed, again)
        finalize(again, model_id, "decoder", DECODER_REWRITE[arch])
        rep["deterministic"] = convert.sha256_file(again) == rep["decoder"]["sha256"]
        if not rep["deterministic"]:
            rep["failures"].append("two decoder exports differ in bytes")
        again.unlink()

    print("  graph checks", flush=True)
    inputs, outputs = decoder_signature(final)
    rep["signature"] = {"inputs": inputs, "outputs": outputs}
    if inputs != [[n, s] for n, s in DECODER_INPUTS[arch]] or outputs != DECODER_OUTPUTS[arch]:
        rep["failures"].append("new decoder signature %s -> %s is not the contract's" % (inputs, outputs))
    before, after = op_counts(shipped), op_counts(final)
    rep["ops"] = {"before": before, "after": after, "forbidden": list(FORBIDDEN_OPS),
                  "forbiddenBefore": pick(before, FORBIDDEN_OPS), "forbiddenAfter": pick(after, FORBIDDEN_OPS),
                  "shapeOpsAfter": pick(after, SHAPE_OPS)}
    if rep["ops"]["forbiddenAfter"]:
        rep["failures"].append("new decoder still has %s" % rep["ops"]["forbiddenAfter"])
    rep["ranksBefore"] = rank4.rank_check(shipped, strict=False)
    try:
        rep["ranksAfter"] = rank4.rank_check(final)
    except Exception as exc:
        rep["ranksAfter"] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:400])}
        rep["failures"].append("strict shape inference fails on the new decoder")
    after_ranks = rep["ranksAfter"]
    if after_ranks.get("aboveRank4") or after_ranks.get("unknownRank"):
        rep["failures"].append("new decoder has ops above rank 4 or of unknown rank")

    print("  ORT parity, new decoder with host prompts vs shipped decoder", flush=True)
    old_sess = onnxruntime.InferenceSession(str(shipped), providers=["CPUExecutionProvider"])
    new_sess = onnxruntime.InferenceSession(str(final), providers=["CPUExecutionProvider"])
    rep["ort"] = []

    def parity(name, prompts, prev):
        ref = old_sess.run(None, decoder_feed(arch, enc, prompts, prev))
        got = new_sess.run(None, decoder_feed(arch, enc, prompts, prev, True, weights))
        cmp = decoder_compare(arch, ref, got)
        label = name + (", mask feedback" if prev is not None else "")
        rep["ort"].append({"set": name, "maskFeedback": prev is not None, **cmp})
        print("    %-34s %s" % (label, decoder_fmt(cmp)), flush=True)
        if not decoder_passes(cmp, TARGET_REL):
            rep["failures"].append("ORT %s: %s" % (label, decoder_fmt(cmp)))
        return ref

    first = None
    for name, prompts in sets:
        ref = parity(name, prompts, None)
        if first is None:
            first = ref
    # Both decoders get the shipped decoder's mask from the first set, so only the prompt path differs.
    parity(sets[1][0], sets[1][1], feedback_mask(arch, first))
    del old_sess, new_sess
    gc.collect()

    config = json.loads(files["config.json"].read_text())
    attrs = config.setdefault("attributes", {})
    if arch == "sam2":
        attrs.update(prompt_points=SAM_SLOTS, prompt_encoder=bench.PROMPT_WEIGHTS_DEFAULT)
    else:
        attrs["click_radius"] = bench.SEGNEXT_CLICK_RADIUS
    (out_dir / "config.json").write_text(json.dumps(config, indent=4) + "\n")
    (out_dir / "golden-prompts.json").write_text(json.dumps(golden, indent=1) + "\n")
    rep["golden"] = {"file": "golden-prompts.json", "sets": [s["name"] for s in golden["sets"]],
                     "size": (out_dir / "golden-prompts.json").stat().st_size}

    shutil.rmtree(shipped.parent, ignore_errors=True)
    rep["seconds"] = round(time.time() - started, 1)
    return rep


def fmt(c):
    if "maxRel" not in c:
        return "error"
    if c.get("nonFinite") or c.get("refNonFinite"):
        return "NaN(%d/%d)" % (c.get("nonFinite", 0), c.get("refNonFinite", 0))
    return "%.2e" % c["maxRel"]


def decoder_fmt(c):
    if "error" in c:
        return "error %s" % (c["error"],)
    if c["nonFinite"]:
        return "NaN(%d)" % c["nonFinite"]
    parts = ["%s %.2e %s" % (name, o["scaledMax"], o["scale"]) for name, o in c["outputs"].items()]
    parts.append("mean %.1e" % c["scaledMean"])
    parts.append("mask IoU %.4f (%d px)" % (c["maskIou"], c["maskPixelsDiffer"]))
    if "bestMask" in c:
        parts.append("best %d/%d (ref margin %.1e)" % (c["bestMask"][0], c["bestMask"][1], c["bestMarginRef"]))
    parts.append("node " + ("ok" if c["node"] else "FAILED"))
    return ", ".join(parts)


def decoder_worst(cells):
    good = [c for c in cells if "error" not in c]
    if len(good) != len(cells) or not good:
        return "error"
    w = max(good, key=lambda c: (bool(c["nonFinite"]), c["scaledMax"]))
    if w["nonFinite"]:
        return "NaN(%d)" % w["nonFinite"]
    return "%.2e, IoU >= %.4f" % (w["scaledMax"], min(c["maskIou"] for c in good))


def write_report(out):
    reports = {}
    for model_id in MODELS:
        path = out / "encoders" / (model_id + ".json")
        if path.is_file():
            reports[model_id] = json.loads(path.read_text())
    combined = {"layout": LAYOUT, "targetMaxRel": TARGET_REL, "reproMaxRel": REPRO_REL,
                "pins": {"darktable-ai": DTAI_COMMIT, "sam2": SAM2_COMMIT, "SegNext": SEGNEXT_COMMIT,
                         "torch": TORCH_VERSION, "onnx": ONNX_VERSION, "onnxsim": ONNXSIM_VERSION,
                         "onnxruntime": ONNXRUNTIME_VERSION, "opset": OPSET},
                "models": reports}
    (out / "encoders-report.json").write_text(json.dumps(combined, indent=1) + "\n")
    lines = ["Rank-4 encoder re-exports (%s); ORT CPU target max rel <= %g vs the shipped encoder." % (LAYOUT, TARGET_REL),
             "", "| model | status | reproduction | >4D before (expected) | >4D after | unknown rank after | "
             "torch | ORT seeded | ORT crop | deterministic | s |", "|---" * 11 + "|"]
    for model_id, r in reports.items():
        before, after = r.get("ranksBefore", {}), r.get("ranksAfter", {})
        repro = r.get("reproduction")
        repro_cell = (repro["level"] + ("" if repro.get("ok") else ", FAILED")) if repro else "not run"
        lines.append("| %s | %s | %s | %s (%s) | %s | %s | %s | %s | %s | %s | %s |" % (
            model_id, r["status"], repro_cell,
            total(before) if "aboveRank4" in before else "?", before.get("expectedTotal", "?"),
            total(after) if "aboveRank4" in after else "error",
            sum(after.get("unknownRank", {}).values()) if "unknownRank" in after else "error",
            fmt(r.get("torchSeeded", {})), fmt(r.get("ort", {}).get("seeded", {})),
            fmt(r.get("ort", {}).get("crop", {})), r.get("deterministic", "not run"), r.get("seconds", "")))
    for model_id, r in reports.items():
        if r["failures"]:
            lines += ["", "%s failures:" % model_id] + ["- " + f for f in r["failures"]]
    md = "\n".join(lines) + "\n"
    (out / "encoders-report.md").write_text(md)
    return md


def write_decoder_report(out):
    reports = {}
    for model_id in MODELS:
        path = out / "decoders" / (model_id + ".json")
        if path.is_file():
            reports[model_id] = json.loads(path.read_text())
    combined = {"targetMaxRel": TARGET_REL, "torchMaxRel": TORCH_REL, "embeddingMaxAbs": EMBED_TOL,
                "maskIouMin": MASK_IOU_MIN, "nodeMaxTol": bench.NODE_MAX_TOL, "nodeMeanTol": bench.NODE_MEAN_TOL,
                "forbiddenOps": list(FORBIDDEN_OPS), "promptPoints": SAM_SLOTS,
                "pins": {"darktable-ai": DTAI_COMMIT, "sam2": SAM2_COMMIT, "SegNext": SEGNEXT_COMMIT,
                         "torch": TORCH_VERSION, "onnx": ONNX_VERSION, "onnxsim": ONNXSIM_VERSION,
                         "onnxruntime": ONNXRUNTIME_VERSION, "opset": OPSET},
                "models": reports}
    (out / "decoders-report.json").write_text(json.dumps(combined, indent=1) + "\n")
    lines = ["Decoder re-exports with host-supplied prompts; ORT CPU, new decoder fed host-encoded prompts vs "
             "the shipped decoder fed the same prompts the old way, both on the shipped encoder's outputs for "
             "the crop. Each output is judged on its own scale: logits (SAM masks) by max abs error over the "
             "reference's max abs, probabilities (IoU predictions, SegNext masks) by max abs error; target <= %g "
             "(PyTorch %g), binary-mask IoU >= %g per mask channel, and SAM's highest IoU prediction picking the "
             "same mask unless the reference's top two are within the IoU error. Node tolerances (max %g, mean %g) "
             "on the same scale are reported alongside." % (TARGET_REL, TORCH_REL, MASK_IOU_MIN, bench.NODE_MAX_TOL,
                                                            bench.NODE_MEAN_TOL),
             "Forbidden op types (none may remain): %s. Shape-machinery ops listed when present: %s."
             % (", ".join(FORBIDDEN_OPS), ", ".join(SHAPE_OPS)),
             "", "| model | status | reproduction | weights vs shipped | host prompts vs torch | torch | "
             "forbidden before | forbidden after | shape ops after | >4D after | worst ORT | mask feedback | "
             "deterministic | s |", "|---" * 14 + "|"]
    for model_id, r in reports.items():
        repro = r.get("reproduction")
        repro_cell = (repro["level"] + ("" if repro.get("ok") else ", FAILED")) if repro else "not run"
        pe = r.get("promptEncoder")
        if pe:
            weights_cell = "ok" if all(isinstance(v, str) for v in pe["vsShippedDecoder"].values()) else "FAILED"
        else:
            weights_cell = "n/a"
        checks = r.get("goldenChecks", [])
        if not checks:
            golden_cell = "not run"
        elif r["arch"] == "sam2":
            golden_cell = "%.1e abs%s" % (max(c["hostVsTorchMaxAbs"] for c in checks),
                                         "" if all(c["ok"] for c in checks) else ", FAILED")
        else:
            golden_cell = "%d px differ" % sum(c["pixelsDifferingFromTorch"] for c in checks)
        ops = r.get("ops", {})
        after = r.get("ranksAfter", {})
        ort = r.get("ort", [])
        plain = [c for c in ort if not c["maskFeedback"]]
        fed = [c for c in ort if c["maskFeedback"]]
        lines.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
            model_id, r["status"], repro_cell, weights_cell, golden_cell,
            decoder_worst(list(r.get("torch", {}).values())) if r.get("torch") else "not run",
            ops.get("forbiddenBefore", "?"), ops.get("forbiddenAfter", "?"), ops.get("shapeOpsAfter", "?"),
            total(after) if "aboveRank4" in after else "error",
            decoder_worst(plain) if plain else "not run", decoder_worst(fed) if fed else "not run",
            r.get("deterministic", "not run"), r.get("seconds", "")))
    for model_id, r in reports.items():
        if r.get("torch"):
            lines += ["", "%s, PyTorch host-prompt vs upstream per prompt set:" % model_id, ""]
            lines += ["- %s: %s" % (name, decoder_fmt(c)) for name, c in r["torch"].items()]
        if r.get("ort"):
            lines += ["", "%s, ORT per prompt set:" % model_id, ""]
            lines += ["- %s%s: %s" % (c["set"], ", mask feedback" if c["maskFeedback"] else "", decoder_fmt(c))
                      for c in r["ort"]]
    for model_id, r in reports.items():
        if r["failures"]:
            lines += ["", "%s failures:" % model_id] + ["- " + f for f in r["failures"]]
    md = "\n".join(lines) + "\n"
    (out / "decoders-report.md").write_text(md)
    return md


ZIP_TIME = (1980, 1, 1, 0, 0, 0)
EXTRA_FILE_PREFIXES = ("LICENSE", "README", "COPYING")


def write_zip(path, members):
    """Writes members ({name: Path}) as a zip whose bytes depend only on the names and contents."""
    with open(path, "wb") as raw, zipfile.ZipFile(raw, "w") as z:
        for name in sorted(members):
            info = zipfile.ZipInfo(name, date_time=ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            with open(members[name], "rb") as src, z.open(info, "w", force_zip64=True) as dst:
                shutil.copyfileobj(src, dst, 1 << 20)


def check_zip(path, members):
    with zipfile.ZipFile(path) as z:
        if z.testzip() is not None:
            raise RuntimeError("%s fails its CRC check" % path.name)
        if sorted(z.namelist()) != sorted(members):
            raise RuntimeError("%s holds %s, want %s" % (path.name, z.namelist(), sorted(members)))
        for name, src in members.items():
            if hashlib.sha256(z.read(name)).hexdigest() != convert.sha256_file(src):
                raise RuntimeError("%s: %s differs from its source" % (path.name, name))


def stage_failures(args, model_id):
    bad = []
    for part in ("encoders", "decoders"):
        path = args.out / part / (model_id + ".json")
        if not path.is_file():
            bad.append("no %s result for %s (run --parts %s first)" % (part, model_id, part))
        elif json.loads(path.read_text()).get("status") != "ok":
            bad.append("%s result for %s is not ok" % (part, model_id))
    return bad


def run_package(model_id, args, upstreams, rep):
    bad = stage_failures(args, model_id)
    if bad:
        raise RuntimeError("; ".join(bad))
    arch = MODELS[model_id]["arch"]
    enc_dir = args.out / "encoders" / model_id
    dec_dir = args.out / "decoders" / model_id
    members = {"encoder.onnx": enc_dir / "encoder.onnx", "decoder.onnx": dec_dir / "decoder.onnx",
               "config.json": dec_dir / "config.json"}
    if arch == "sam2":
        members["prompt_encoder.bin"] = dec_dir / "prompt_encoder.bin"
    shipped, pkg = shipped_package(model_id, args.manifest, args.work, [])
    rep["shippedPackage"] = pkg
    rep["shippedMembers"] = sorted(shipped)
    for name, path in shipped.items():
        if name.upper().startswith(EXTRA_FILE_PREFIXES):
            members[name] = path
    missing = [n for n, p in members.items() if not p.is_file()]
    if missing:
        raise RuntimeError("missing %s" % ", ".join(missing))

    pkg_dir = args.out / "packages"
    pkg_dir.mkdir(parents=True, exist_ok=True)
    target = pkg_dir / (model_id + ".dtmodel")
    write_zip(target, members)
    check_zip(target, members)
    digest = convert.sha256_file(target)
    if args.repeat:
        again = pkg_dir / (model_id + ".repeat.tmp")
        write_zip(again, members)
        same = convert.sha256_file(again) == digest
        again.unlink()
        rep["deterministic"] = same
        if not same:
            rep["failures"].append("a second packaging gave different bytes")
    rep["package"] = {"file": target.name, "sha256": digest, "size": target.stat().st_size,
                      "members": sorted(members)}
    shutil.rmtree(next(iter(shipped.values())).parent, ignore_errors=True)


def write_package_manifest(args):
    """reexport-manifest.json: the source manifest's entries for every model whose package result is
    ok, including those from an earlier run in the same --out."""
    source = json.loads(args.manifest.read_text())
    if source.get("schema") != 2:
        raise RuntimeError("%s is schema %s; this writer emits the flat schema 2 entries" %
                           (args.manifest, source.get("schema")))
    by_id = {e["id"]: e for e in source["models"]}
    entries = []
    for model_id in MODELS:
        path = args.out / "package" / (model_id + ".json")
        rep = json.loads(path.read_text()) if path.is_file() else {}
        if rep.get("status") != "ok":
            continue
        pkg = rep["package"]
        entry = dict(by_id[model_id])
        entry["files"] = [m for m in pkg["members"] if m.endswith((".onnx", ".bin"))]
        entry["url"] = (args.out / "packages" / pkg["file"]).as_uri()
        entry["sha256"] = pkg["sha256"]
        entry["size"] = pkg["size"]
        entries.append(entry)
    manifest = {"schema": source["schema"], "source": source.get("source"), "models": entries}
    (args.out / "reexport-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return len(entries)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--dtai", type=Path, required=True, help="darktable-ai checkout at the pinned commit")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--work", type=Path, help="scratch for packages, checkpoints and exports; default <out>/work")
    ap.add_argument("--models", default=",".join(MODELS))
    ap.add_argument("--manifest", type=Path, default=convert.DEFAULT_MANIFEST)
    ap.add_argument("--checkpoint", action="append", default=[], metavar="ID=PATH",
                    help="use a local checkpoint file instead of downloading it")
    ap.add_argument("--no-repeat", dest="repeat", action="store_false",
                    help="skip the second export that checks the output is byte-identical")
    ap.add_argument("--parts", default=",".join(PARTS), help="encoders, decoders and package, comma-separated; package needs the other two")
    args = ap.parse_args()

    parts = [p for p in args.parts.split(",") if p]
    if not parts or any(p not in PARTS for p in parts):
        sys.exit("--parts takes %s" % ", ".join(PARTS))

    models = [m for m in args.models.split(",") if m]
    unknown = [m for m in models if m not in MODELS]
    if unknown:
        sys.exit("unknown model: %s" % ", ".join(unknown))
    args.checkpoints = dict(c.split("=", 1) for c in args.checkpoint)
    args.dtai = args.dtai.resolve()
    args.out = args.out.resolve()
    args.work = (args.work or args.out / "work").resolve()
    versions = {}
    if parts != ["package"]:
        check_checkout(args.dtai)
        versions = check_versions()
    print("versions: %s" % json.dumps(versions), flush=True)

    upstreams = {}
    failed = []
    for part in parts:
        (args.out / part).mkdir(parents=True, exist_ok=True)
        for model_id in models:
            arch = MODELS[model_id]["arch"]
            print("%s, %s" % (model_id, part), flush=True)
            if part == "encoders":
                rep, run = {"id": model_id, "arch": arch, "layout": LAYOUT, "failures": []}, run_model
            elif part == "package":
                rep, run = {"id": model_id, "arch": arch, "failures": []}, run_package
            else:
                rep, run = {"id": model_id, "arch": arch, "rewrite": DECODER_REWRITE[arch], "failures": []}, run_decoder
            try:
                run(model_id, args, upstreams, rep)
            except Exception as exc:
                import traceback

                traceback.print_exc()
                rep["failures"].append("%s: %s" % (type(exc).__name__, str(exc)[:600]))
            rep["status"] = "ok" if not rep["failures"] else "failed"
            rep["versions"] = versions
            (args.out / part / (model_id + ".json")).write_text(json.dumps(rep, indent=1) + "\n")
            print("  %s%s" % (rep["status"], "".join("\n    " + f for f in rep["failures"])), flush=True)
            if rep["status"] != "ok":
                failed.append("%s %s" % (model_id, part.rstrip("s")))
            gc.collect()
        if part == "package":
            print("\nreexport-manifest.json: %d of %d packages" % (write_package_manifest(args), len(MODELS)),
                  flush=True)
        else:
            print("\n" + (write_report if part == "encoders" else write_decoder_report)(args.out), flush=True)
    if failed:
        sys.exit("failed: %s" % ", ".join(failed))

if __name__ == "__main__":
    main()

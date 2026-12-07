#!/usr/bin/env python3
"""Re-export the SAM 2.1 and SegNext object-select encoders with no tensor above rank 4.

usage: python -I reexport-segmentation.py --dtai <darktable-ai checkout> --out <dir> [--work <dir>]
                                          [--models <id>,...] [--manifest <ai_models.json>]
                                          [--checkpoint <id>=<path> ...] [--no-repeat]

Runs inside a venv made by `uv sync --frozen --group sam21` (SAM models) or `--group segnext`
(SegNext) in a darktable-ai checkout at the pinned release commit, with vendor/sam2 and
vendor/SegNext checked out at their pinned commits; tools/ai/reexport/encoders-vm.sh sets that up.
The export code is darktable-ai's own convert.py, imported from the checkout and run unchanged,
so the toolchain is the one the shipped packages were built with.

Per model:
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

Writes <out>/encoders/<id>.json per model and regenerates <out>/encoders-report.{json,md} from all
of them. Exits non-zero if any model of this run fails a check.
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
import sys
import time
import urllib.parse
import urllib.request
import warnings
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


def shipped_encoder(model_id, manifest, work):
    entries = {m["id"]: m for m in json.loads(manifest.read_text())["models"]}
    if model_id not in entries:
        raise RuntimeError("%s is not in %s" % (model_id, manifest))
    pkg = onnx_package(entries[model_id])
    dl = convert.fresh_dir(work / "packages", model_id + "-")
    archive = convert.download(pkg["url"], pkg["sha256"], pkg["size"], dl, work / "package-cache")
    unpacked = convert.fresh_dir(work / "packages", model_id + "-x-")
    files = {f.name: f for f in convert.unpack(archive, unpacked)}
    shutil.rmtree(dl)
    if "encoder.onnx" not in files:
        raise RuntimeError("no encoder.onnx in %s" % pkg["url"])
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


def finalize(path, model_id):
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
    for key, value in (("source", "darktable-ai %s, %s encoder" % (DTAI_COMMIT, model_id)),
                       ("rewrite", "rank 4, %s" % LAYOUT)):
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




def fmt(c):
    if "maxRel" not in c:
        return "error"
    if c.get("nonFinite") or c.get("refNonFinite"):
        return "NaN(%d/%d)" % (c.get("nonFinite", 0), c.get("refNonFinite", 0))
    return "%.2e" % c["maxRel"]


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
    args = ap.parse_args()

    models = [m for m in args.models.split(",") if m]
    unknown = [m for m in models if m not in MODELS]
    if unknown:
        sys.exit("unknown model: %s" % ", ".join(unknown))
    args.checkpoints = dict(c.split("=", 1) for c in args.checkpoint)
    args.dtai = args.dtai.resolve()
    args.out = args.out.resolve()
    args.work = (args.work or args.out / "work").resolve()
    check_checkout(args.dtai)
    versions = check_versions()
    print("versions: %s" % json.dumps(versions), flush=True)
    (args.out / "encoders").mkdir(parents=True, exist_ok=True)

    upstreams = {}
    failed = []
    for model_id in models:
        print(model_id, flush=True)
        rep = {"id": model_id, "arch": MODELS[model_id]["arch"], "layout": LAYOUT, "failures": []}
        try:
            run_model(model_id, args, upstreams, rep)
        except Exception as exc:
            import traceback

            traceback.print_exc()
            rep["failures"].append("%s: %s" % (type(exc).__name__, str(exc)[:600]))
        rep["status"] = "ok" if not rep["failures"] else "failed"
        rep["versions"] = versions
        (args.out / "encoders" / (model_id + ".json")).write_text(json.dumps(rep, indent=1) + "\n")
        print("  %s%s" % (rep["status"], "".join("\n    " + f for f in rep["failures"])), flush=True)
        if rep["status"] != "ok":
            failed.append(model_id)
        gc.collect()

    print("\n" + write_report(args.out), flush=True)
    if failed:
        sys.exit("failed: %s" % ", ".join(failed))


if __name__ == "__main__":
    main()

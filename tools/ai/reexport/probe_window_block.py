#!/usr/bin/env python3
"""Probe whether Hiera and SegNext window-attention blocks rewritten at rank 4 convert with pnnx.

usage: python3 -I probe_window_block.py --sam2 <sam2 checkout> --out <dir> [--work <dir>]
                                        [--blocks <name>,...] [--layouts <name>,...]
                                        [--threads N] [--pnnx <elf>]

Needs a venv holding torch==2.6.0 (CPU), the converter's pins (pnnx, onnx), the bench's engines
(onnxruntime, ncnn, openvino), plus hydra-core, iopath, pillow and tqdm for importing sam2.
tools/ai/reexport/probe-vm.sh installs them.

Each block is built at the SAM 2.1 tiny (or SegNext ViT-B) encoder's real feature size. The
reference is sam2's own MultiScaleBlock at the pinned checkout (SegNext: a ViTDet-style block with
the timm qkv reshape/permute/index split). Every layout rewrites window partition, un-partition
and the qkv split so that no tensor exceeds rank 4, shares the reference's parameters, and must
match it in PyTorch before it is exported:

  b1-headloop   every tensor keeps a leading 1; the window count is folded into axis 1 (windows in
                column-major order, which un-partition inverts); heads are sliced one by one
  b1-headfold   as b1-headloop, but heads are folded into the window axis through one rank-4
                intermediate without the leading 1
  nobatch       windows sit in axis 0 as upstream does, heads split by reshape/permute at rank 4

Each layout is exported at opset 20 with fixed shapes, checked with onnx shape inference for any
tensor above rank 4, converted by convert-ncnn-models.py's own pnnx call, and run on ORT CPU, ncnn
CPU, ncnn Vulkan fp32, OpenVINO f32 and OpenVINO default precision. Errors are against the
reference block's PyTorch output: max abs error over the reference's largest magnitude, as
bench-inference.py measures it. Writes <out>/probe-report.json and <out>/probe-report.md.
"""

import argparse
import importlib.util
import json
import multiprocessing
import sys
import types
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent


def load_tool(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE.parent / filename)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


convert = load_tool("convert_ncnn_models", "convert-ncnn-models.py")
bench = load_tool("bench_inference", "bench-inference.py")

OPSET = 20
SEED = 804
TARGET_REL = 1e-5
TORCH_REL = 1e-5
TARGET_ENGINES = ("ncnn-vk32", "ov-f32")
ENGINES = ("ort", "ncnn-cpu", "ncnn-vk32", "ov-f32", "ov")
LAYOUTS = ("b1-headloop", "b1-headfold", "nobatch")
ENGINE_TIMEOUT = 900
PNNX_TIMEOUT = 1800

# Hiera-T at 1024 input: stages (1, 2, 7, 2), window_spec (8, 4, 14, 7), global blocks (5, 7, 9),
# q-pool blocks (1, 3, 10). SegNext ViT-B: 64x64 tokens, 768 channels, 12 heads, 16-wide windows.
BLOCKS = {
    "hiera-t-b0-w8": dict(kind="hiera", size=256, dim=96, dim_out=96, heads=1, window=8, q_pool=False),
    "hiera-t-b1-w8-qpool": dict(kind="hiera", size=256, dim=96, dim_out=192, heads=2, window=8, q_pool=True),
    "hiera-t-b4-w14-pad": dict(kind="hiera", size=64, dim=384, dim_out=384, heads=4, window=14, q_pool=False),
    "hiera-t-b5-global": dict(kind="hiera", size=64, dim=384, dim_out=384, heads=4, window=0, q_pool=False),
    "hiera-t-b10-w14-pad-qpool": dict(kind="hiera", size=64, dim=384, dim_out=768, heads=8, window=14, q_pool=True),
    "segnext-global": dict(kind="segnext", size=64, dim=768, dim_out=768, heads=12, window=0, q_pool=False),
    "segnext-w16": dict(kind="segnext", size=64, dim=768, dim_out=768, heads=12, window=16, q_pool=False),
}


def build_reference(cfg, sam2_utils):
    import torch.nn as nn

    if cfg["kind"] == "hiera":
        from sam2.modeling.backbones.hieradet import MultiScaleBlock

        return MultiScaleBlock(dim=cfg["dim"], dim_out=cfg["dim_out"], num_heads=cfg["heads"],
                               q_stride=(2, 2) if cfg["q_pool"] else None, window_size=cfg["window"])

    class VitAttention(nn.Module):
        def __init__(self, dim, heads):
            super().__init__()
            self.dim_out = dim
            self.num_heads = heads
            self.q_pool = None
            self.qkv = nn.Linear(dim, dim * 3)
            self.proj = nn.Linear(dim, dim)

        def forward(self, x):
            b, h, w, c = x.shape
            qkv = self.qkv(x).reshape(b, h * w, 3, self.num_heads, -1).permute(2, 0, 3, 1, 4)
            q, k, v = qkv[0], qkv[1], qkv[2]
            attn = ((q * (q.shape[-1] ** -0.5)) @ k.transpose(-2, -1)).softmax(dim=-1)
            return self.proj((attn @ v).transpose(1, 2).reshape(b, h, w, c))

    class VitBlock(nn.Module):
        def __init__(self, dim, heads, window):
            super().__init__()
            self.dim = self.dim_out = dim
            self.window_size = window
            self.pool = self.q_stride = None
            self.norm1 = nn.LayerNorm(dim, eps=1e-6)
            self.attn = VitAttention(dim, heads)
            self.norm2 = nn.LayerNorm(dim, eps=1e-6)
            self.mlp = nn.Sequential(nn.Linear(dim, dim * 4), nn.GELU(), nn.Linear(dim * 4, dim))

        def forward(self, x):
            shortcut = x
            x = self.norm1(x)
            if self.window_size > 0:
                h, w = x.shape[1], x.shape[2]
                x, pad_hw = sam2_utils.window_partition(x, self.window_size)
            x = self.attn(x)
            if self.window_size > 0:
                x = sam2_utils.window_unpartition(x, self.window_size, pad_hw, (h, w))
            x = shortcut + x
            return x + self.mlp(self.norm2(x))

    return VitBlock(cfg["dim"], cfg["heads"], cfg["window"])


def make_rewritten(ref, cfg, layout):
    import torch
    import torch.nn as nn
    import torch.nn.functional as F

    size = cfg["size"]
    window = cfg["window"] or size
    pad = (window - size % window) % window
    padded = size + pad
    nh = nw = padded // window
    n_win = nh * nw
    pool = cfg["q_pool"]
    window_out = window // 2 if pool else window
    size_out = size // 2 if pool else size
    padded_out = nh * window_out
    heads = cfg["heads"]
    dim_out = cfg["dim_out"]
    head_dim = dim_out // heads
    scale = head_dim ** -0.5

    def partition(x, c):
        if pad:
            x = F.pad(x, (0, 0, 0, pad, 0, pad))
        if layout == "nobatch":
            x = x.reshape(nh, window, nw, window * c).permute(0, 2, 1, 3)
            return x.reshape(n_win, window * window, c)
        if n_win > 1:
            x = x.reshape(1, padded, nw, window * c).permute(0, 2, 1, 3)
        return x.reshape(1, n_win, window * window, c)

    def unpartition(x, c):
        if layout == "nobatch":
            x = x.reshape(nh, nw, window_out, window_out * c).permute(0, 2, 1, 3)
        elif n_win > 1:
            x = x.reshape(1, nw, padded_out, window_out * c).permute(0, 2, 1, 3)
        x = x.reshape(1, padded_out, padded_out, c)
        if padded_out > size_out:
            x = x[:, :size_out, :size_out, :]
        return x

    def pool_windows(q, tokens):
        # Window rows are even, so 2x2 pooling over the stacked rows never straddles two windows.
        if layout == "nobatch":
            q = q.reshape(n_win, window, window, dim_out).permute(0, 3, 1, 2)
            q = ref.pool(q).permute(0, 2, 3, 1)
            return q.reshape(n_win, tokens // 4, dim_out)
        q = q.reshape(1, n_win * window, window, dim_out).permute(0, 3, 1, 2)
        q = ref.pool(q).permute(0, 2, 3, 1)
        return q.reshape(1, n_win, tokens // 4, dim_out)

    def attend(q, k, v):
        return ((q * scale) @ k.transpose(-1, -2)).softmax(dim=-1) @ v

    def attention(x):
        attn = ref.attn
        tokens = window * window
        qkv = attn.qkv(x)
        q = qkv[..., :dim_out]
        k = qkv[..., dim_out:2 * dim_out]
        v = qkv[..., 2 * dim_out:]
        if pool:
            q = pool_windows(q, tokens)
        tq = tokens // 4 if pool else tokens
        if layout == "b1-headloop":
            outs = [attend(q[..., h * head_dim:(h + 1) * head_dim], k[..., h * head_dim:(h + 1) * head_dim],
                           v[..., h * head_dim:(h + 1) * head_dim]) for h in range(heads)]
            out = outs[0] if heads == 1 else torch.cat(outs, dim=-1)
        elif layout == "b1-headfold":
            def split(t, n):
                return t.reshape(n_win, n, heads, head_dim).permute(0, 2, 1, 3).reshape(1, n_win * heads, n, head_dim)

            out = attend(split(q, tq), split(k, tokens), split(v, tokens))
            out = out.reshape(n_win, heads, tq, head_dim).permute(0, 2, 1, 3).reshape(1, n_win, tq, dim_out)
        else:
            def split(t, n):
                return t.reshape(n_win, n, heads, head_dim).permute(0, 2, 1, 3)

            out = attend(split(q, tq), split(k, tokens), split(v, tokens))
            out = out.permute(0, 2, 1, 3).reshape(n_win, tq, dim_out)
        return attn.proj(out)

    class Rewritten(nn.Module):
        def __init__(self):
            super().__init__()
            self.ref = ref

        def forward(self, x):
            shortcut = x
            x = ref.norm1(x)
            if ref.dim != ref.dim_out:
                shortcut = ref.proj(x).permute(0, 3, 1, 2)
                shortcut = ref.pool(shortcut).permute(0, 2, 3, 1)
            x = unpartition(attention(partition(x, cfg["dim"])), dim_out)
            x = shortcut + x
            return x + ref.mlp(ref.norm2(x))

    return Rewritten().eval()


def export(module, x, path):
    import torch

    with torch.no_grad():
        torch.onnx.export(module, (x,), str(path), opset_version=OPSET, dynamo=False,
                          input_names=["input"], output_names=["output"], do_constant_folding=True)


def rank_check(path):
    """Ops whose outputs are above rank 4 or of unknown rank, by op type, after onnx shape inference."""
    import onnx

    model = onnx.shape_inference.infer_shapes(onnx.load(str(path)), strict_mode=True)
    ranks = {}
    for vi in list(model.graph.value_info) + list(model.graph.output) + list(model.graph.input):
        tt = vi.type.tensor_type
        ranks[vi.name] = len(tt.shape.dim) if tt.HasField("shape") else None
    above, unknown = {}, {}
    for node in model.graph.node:
        for name in node.output:
            if not name:
                continue
            rank = ranks.get(name)
            if rank is None:
                unknown[node.op_type] = unknown.get(node.op_type, 0) + 1
            elif rank > 4:
                above[node.op_type] = above.get(node.op_type, 0) + 1
    for init in model.graph.initializer:
        if len(init.dims) > 4:
            above["initializer"] = above.get("initializer", 0) + 1
    return {"aboveRank4": above, "unknownRank": unknown, "nodes": len(model.graph.node)}


def rel_error(ref, got):
    ref = np.asarray(ref, np.float64).reshape(-1)
    got = np.asarray(got, np.float64).reshape(-1)
    return float(np.abs(ref - got).max() / max(float(np.abs(ref).max()), 1e-12))


def engine_child(conn, engine, onnx_path, param, bin_path, feed, threads):
    try:
        case = types.SimpleNamespace(feeds={"input": feed})
        inputs = [{"name": "input"}]
        outputs = [{"name": "output"}]
        if engine == "ort":
            runner = bench.ort_runner(Path(onnx_path), threads, inputs, outputs, case)
        elif engine.startswith("ncnn-"):
            runner = bench.ncnn_runner(Path(param), Path(bin_path), inputs, outputs, case,
                                       bench.NCNN_MODES[engine], threads)
        else:
            runner = bench.ov_runner(Path(onnx_path), inputs, outputs, case, engine == "ov-f32", threads)
        try:
            conn.send(("ok", runner.call()))
        finally:
            if runner.close:
                runner.close()
    except BaseException as exc:
        conn.send(("error", "%s: %s" % (type(exc).__name__, str(exc)[:400])))
    conn.close()


def run_engine(engine, onnx_path, param, bin_path, feed, threads):
    """One engine in its own process, so a crash or an OOM kill costs one cell, not the probe."""
    ctx = multiprocessing.get_context("spawn")
    recv, send = ctx.Pipe(False)
    proc = ctx.Process(target=engine_child,
                       args=(send, engine, str(onnx_path), str(param), str(bin_path), feed, threads))
    proc.start()
    send.close()
    try:
        if recv.poll(ENGINE_TIMEOUT):
            status, payload = recv.recv()
        else:
            proc.kill()
            status, payload = "error", "no result in %d s" % ENGINE_TIMEOUT
    except EOFError:
        proc.join()
        status, payload = "error", "worker died (exit %s)" % proc.exitcode
    proc.join()
    return status, payload


def probe_layout(name, cfg, layout, ref_module, x, ref_out, args, pnnx, vk, block_dir):
    import torch

    result = {"layout": layout}
    module = make_rewritten(ref_module, cfg, layout)
    with torch.no_grad():
        got = module(x).numpy()
    result["torchRel"] = rel_error(ref_out, got)
    if not result["torchRel"] <= TORCH_REL:
        result["status"] = "torch-mismatch"
        return result

    work = convert.fresh_dir(block_dir, layout + "-")
    # pnnx writes its outputs under the input stem with '-' turned into '_', so keep the stem free of '-'.
    onnx_path = work / ("%s_%s.onnx" % (name.replace("-", "_"), layout.replace("-", "_")))
    try:
        export(module, x, onnx_path)
    except Exception as exc:
        result["status"] = "export-failed"
        result["detail"] = "%s: %s" % (type(exc).__name__, str(exc)[:400])
        return result
    result["ranks"] = rank_check(onnx_path)
    if result["ranks"]["aboveRank4"] or result["ranks"]["unknownRank"]:
        result["status"] = "rank-above-4"
        return result

    inputs = convert.graph_inputs(onnx_path)
    ok, info, files = convert.run_pnnx(pnnx, onnx_path, inputs, (256, 512), False, PNNX_TIMEOUT,
                                       convert.fresh_dir(work, "pnnx-"))
    result["pnnx"] = {k: info[k] for k in ("command", "pnnxExit", "unsupportedOps", "logTail", "pnnxSignal")
                      if k in info}
    if not ok:
        result["status"] = "pnnx-failed"
        out_dir = next(iter(sorted(work.glob("pnnx-*"))), None)
        stem = onnx_path.stem
        result["pnnx"]["expectedFiles"] = [stem + ".ncnn.param", stem + ".ncnn.bin"]
        result["pnnx"]["presentFiles"] = sorted(f.name for f in out_dir.iterdir()) if out_dir else []
        return result
    param, bin_path = files

    feed = x.numpy()
    result["engines"] = {}
    for engine in ENGINES:
        if engine == "ncnn-vk32" and not vk["available"]:
            result["engines"][engine] = {"status": "unavailable", "detail": vk["why"]}
            continue
        status, payload = run_engine(engine, onnx_path, param, bin_path, feed, args.threads)
        if status != "ok":
            result["engines"][engine] = {"status": "error", "detail": payload}
            continue
        cmp = bench.compare([ref_out], payload)
        if "maxRel" not in cmp:
            result["engines"][engine] = {"status": "error", "detail": json.dumps(cmp)}
            continue
        result["engines"][engine] = {"status": "ok", "maxRel": cmp["maxRel"], "maxAbs": cmp["maxAbs"],
                                     "meanRel": cmp["meanRel"], "nonFinite": cmp["nonFinite"]}
    target = [result["engines"][e] for e in TARGET_ENGINES]
    result["status"] = "converted"
    result["meetsTarget"] = all(r["status"] == "ok" and r["maxRel"] <= TARGET_REL for r in target)
    return result


def probe_block(name, cfg, args, pnnx, vk, sam2_utils):
    import torch

    torch.manual_seed(SEED)
    ref_module = build_reference(cfg, sam2_utils).eval()
    with torch.no_grad():
        for p in ref_module.parameters():
            p.add_(0.05 * torch.randn_like(p))
    x = torch.randn(1, cfg["size"], cfg["size"], cfg["dim"], generator=torch.Generator().manual_seed(SEED))
    with torch.no_grad():
        ref_out = ref_module(x).numpy()

    block_dir = convert.fresh_dir(args.work, name + "-")
    original = block_dir / (name + "-original.onnx")
    entry = {"config": cfg, "outputShape": list(ref_out.shape), "layouts": {}}
    try:
        export(ref_module, x, original)
        entry["originalRanks"] = rank_check(original)
    except Exception as exc:
        entry["originalRanks"] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:400])}
    for layout in args.layouts:
        print("  %s / %s" % (name, layout), flush=True)
        try:
            res = probe_layout(name, cfg, layout, ref_module, x, ref_out, args, pnnx, vk, block_dir)
        except Exception as exc:
            res = {"layout": layout, "status": "error", "detail": "%s: %s" % (type(exc).__name__, str(exc)[:400])}
        entry["layouts"][layout] = res
        print("    " + summary_line(res), flush=True)
    return entry


def fmt_rel(r):
    if r.get("status") != "ok":
        return r.get("status", "?")
    if r["nonFinite"]:
        return "NaN(%d)" % r["nonFinite"]
    return "%.2e" % r["maxRel"]


def summary_line(res):
    status = res["status"]
    if status == "converted":
        cells = ", ".join("%s %s" % (e, fmt_rel(res["engines"][e])) for e in ENGINES)
        return "converted, torch %.2e; %s; target %s" % (res["torchRel"], cells,
                                                        "met" if res["meetsTarget"] else "missed")
    if status == "pnnx-failed":
        p = res.get("pnnx", {})
        blocking = p.get("unsupportedOps") or {"pnnx exit": p.get("pnnxExit"), "signal": p.get("pnnxSignal")}
        return "pnnx failed, blocking: %s" % json.dumps(blocking)
    if status == "rank-above-4":
        return "rank above 4: %s, unknown rank: %s" % (json.dumps(res["ranks"]["aboveRank4"]),
                                                      json.dumps(res["ranks"]["unknownRank"]))
    if status == "torch-mismatch":
        return "rewrite differs from the reference in PyTorch: max rel %.2e" % res["torchRel"]
    return "%s: %s" % (status, res.get("detail", ""))


def markdown(report):
    lines = ["Vulkan: %s; threads %d; target max rel <= %g on %s" % (
        report["vulkan"].get("device", report["vulkan"].get("why")), report["threads"], TARGET_REL,
        " and ".join(TARGET_ENGINES)), "",
        "| block | original >4D ops | layout | status | torch | " + " | ".join(ENGINES) + " |",
        "|---" * (5 + len(ENGINES)) + "|"]
    for name, entry in report["blocks"].items():
        orig = entry.get("originalRanks", {})
        orig_cell = json.dumps(orig.get("aboveRank4", orig.get("error", "")))
        for layout, res in entry["layouts"].items():
            engines = res.get("engines", {})
            cells = [fmt_rel(engines[e]) if e in engines else "" for e in ENGINES]
            torch_cell = "%.2e" % res["torchRel"] if "torchRel" in res else ""
            status = res["status"]
            if status == "converted":
                status += ", target met" if res["meetsTarget"] else ", target missed"
            lines.append("| %s | %s | %s | %s | %s | %s |" % (name, orig_cell, layout, status, torch_cell,
                                                             " | ".join(cells)))
    lines += ["", "Layouts:"]
    for layout, verdict in report["verdict"].items():
        lines.append("- %s: %s" % (layout, verdict))
    return "\n".join(lines) + "\n"


def verdicts(report, layouts):
    out = {}
    for layout in layouts:
        results = [entry["layouts"][layout] for entry in report["blocks"].values()]
        failed = [r for r in results if r["status"] != "converted"]
        if failed:
            blockers = sorted({summary_line(r) for r in failed})
            out[layout] = "does not convert on every block: " + "; ".join(blockers)
        elif all(r["meetsTarget"] for r in results):
            out[layout] = "converts on every block and meets the target"
        else:
            out[layout] = "converts on every block, target missed on some"
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--sam2", type=Path, required=True, help="sam2 checkout at the pinned commit")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--work", type=Path, help="scratch directory for ONNX and ncnn files; default <out>/work")
    ap.add_argument("--blocks", default=",".join(BLOCKS))
    ap.add_argument("--layouts", default=",".join(LAYOUTS))
    ap.add_argument("--threads", type=int, default=0, help="engine threads; default the physical cores")
    ap.add_argument("--pnnx", help="pnnx ELF binary; default the one in the installed pnnx package")
    args = ap.parse_args()

    blocks = [b for b in args.blocks.split(",") if b]
    args.layouts = [l for l in args.layouts.split(",") if l]
    unknown = [b for b in blocks if b not in BLOCKS] + [l for l in args.layouts if l not in LAYOUTS]
    if unknown:
        sys.exit("unknown block or layout: %s" % ", ".join(unknown))
    if not (args.sam2 / "sam2" / "modeling" / "backbones" / "hieradet.py").is_file():
        sys.exit("%s is not a sam2 checkout" % args.sam2)
    sys.path.insert(0, str(args.sam2.resolve()))
    import sam2.modeling.backbones.utils as sam2_utils
    import torch

    convert.check_versions()
    pnnx = convert.find_pnnx(args.pnnx)
    args.threads = args.threads or bench.physical_cores()
    args.work = args.work or args.out / "work"
    args.out.mkdir(parents=True, exist_ok=True)
    torch.set_num_threads(args.threads)
    vk = bench.vulkan_state()
    if vk.get("software"):
        vk = {"available": False, "why": "software Vulkan (%s) says nothing about a GPU" % vk["device"]}
    print("torch %s, pnnx %s, vulkan: %s, threads %d" % (torch.__version__, convert.PNNX_VERSION,
                                                         vk.get("device") or vk.get("why"), args.threads), flush=True)

    report = {"torch": torch.__version__, "pnnx": convert.PNNX_VERSION, "opset": OPSET, "seed": SEED,
              "vulkan": vk, "threads": args.threads, "targetMaxRel": TARGET_REL, "blocks": {}}
    for name in blocks:
        print(name, flush=True)
        report["blocks"][name] = probe_block(name, BLOCKS[name], args, pnnx, vk, sam2_utils)
    report["verdict"] = verdicts(report, args.layouts)

    (args.out / "probe-report.json").write_text(json.dumps(report, indent=1) + "\n")
    md = markdown(report)
    (args.out / "probe-report.md").write_text(md)
    print("\n" + md, flush=True)
    converted = [l for l, v in report["verdict"].items() if v.startswith("converts")]
    print("converted layouts: %s" % (", ".join(converted) or "none"), flush=True)


if __name__ == "__main__":
    main()

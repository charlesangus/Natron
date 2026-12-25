#!/usr/bin/env python3
"""Find the first op where a pnnx-converted SAM 2.1 decoder parts from ONNX Runtime.

usage: python3 -I decoder-ncnn-diag.py --onnx <decoder.onnx> [--package-dir <dir>] [--encoder <encoder.onnx>]
                                       [--param <x.ncnn.param> --bin <x.ncnn.bin>] [--work <dir>]
                                       [--modes cpu,vk32] [--tol-cpu 1e-3] [--tol-vk 1e-2] [--threads N]
       python3 -I decoder-ncnn-diag.py --lint <x.ncnn.param>

Converts --onnx with the pinned pnnx exactly as convert-ncnn-models.py does (unless --param and
--bin name an existing conversion), then runs two cases, the bench's (two prompt points, no mask)
and the same prompts with mask feedback (has_mask_input 1, mask_input the first case's first ORT
mask), so the mask-downscaling path is exercised too. Feeds are bench-inference.py's: the encoder
outputs come from --encoder on the bench's seeded SAM encoder input, or from seeded normal noise
without it; the prompts are encoded from the package's prompt_encoder.bin.

ORT CPU runs a copy of the graph with every float node output added as a graph output. ncnn runs
with light mode off and every blob of the param is extracted, in layer order. Each blob is paired
with the ONNX tensor of the same element count it matches best (max abs error over the tensor's
largest magnitude, leading and inner unit axes ignored); pnnx names blobs by number, so values are
the only link. A blob matches when that error is within the mode's tolerance. A mismatching blob is
harmful when it is a net output or feeds a layer with a harmful output; the first diverging op is
the first layer whose inputs are all matching or harmless and which writes a harmful blob.

The lint (also run on every conversion) flags ncnn layers whose parameters are known to be lost by
pnnx, such as a Reduction with reduce_all 0 and an empty axis list, and prints pnnx's own
torch.mean lines from the .pnnx.param beside the ncnn param when there is one.

Writes <work>/diag-report.json (every blob, every case and mode) and prints a summary. Needs the
convert-bench venv (pnnx, onnx, onnxruntime, ncnn, numpy, pillow).
"""

import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
AI = HERE.parent
TILES = [256, 512]
PACKAGE = "mask-object-sam21-tiny"


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


bench = load_file_module("bench_inference", AI / "bench-inference.py")
convert = load_file_module("convert_ncnn_models", AI / "convert-ncnn-models.py")


def parse_param(path):
    lines = Path(path).read_text().splitlines()
    if not lines or lines[0].strip() != "7767517":
        raise RuntimeError("%s is not an ncnn param file" % path)
    layers = []
    for line in lines[2:]:
        f = line.split()
        if not f:
            continue
        nin, nout = int(f[2]), int(f[3])
        layers.append({"type": f[0], "name": f[1], "inputs": f[4:4 + nin],
                       "outputs": f[4 + nin:4 + nin + nout], "params": f[4 + nin + nout:], "line": line.strip()})
    return layers


def lint(layers):
    findings = []
    for layer in layers:
        params = dict(p.split("=", 1) for p in layer["params"] if "=" in p)
        if layer["type"] == "Reduction" and params.get("1", "1") == "0":
            axes = params.get("-23303", "0").split(",")
            if int(axes[0]) == 0:
                findings.append({"layer": layer["name"], "issue": "Reduction with reduce_all 0 and no axes: "
                                 "ncnn reduces nothing (or not the axis the ONNX graph names)",
                                 "line": layer["line"]})
    return findings


def pnnx_mean_lines(param):
    pnnx_param = Path(str(param).replace(".ncnn.param", ".pnnx.param"))
    if not pnnx_param.is_file():
        return []
    return [line.strip() for line in pnnx_param.read_text().splitlines() if "mean" in line.split(" ", 1)[0]]


def run_pnnx(onnx_path, work):
    pnnx = convert.find_pnnx(None)
    inputs = convert.graph_inputs(onnx_path)
    if convert.has_dynamic_axes(inputs):
        raise RuntimeError("the decoder has dynamic axes; this diagnostic expects fixed shapes")
    shapes = convert.shapes_for(inputs, TILES[0])
    work.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(onnx_path, work / onnx_path.name)
    cmd = [str(pnnx), onnx_path.name, "inputshape=" + convert.shape_arg(inputs, shapes), "fp16=0"]
    print("pnnx " + " ".join(cmd[1:]), flush=True)
    proc = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          env={"PATH": os.environ.get("PATH", ""), "HOME": str(work)})
    (work / "pnnx.log").write_bytes(proc.stdout)
    param, binf = work / (onnx_path.stem + ".ncnn.param"), work / (onnx_path.stem + ".ncnn.bin")
    if proc.returncode != 0 or not param.is_file():
        raise RuntimeError("pnnx failed (%s); see %s" % (proc.returncode, work / "pnnx.log"))
    return param, binf


def encoder_outputs(encoder, decoder_inputs, seed):
    if encoder is not None:
        enc_in, enc_outs = bench.graph_io(encoder)
        case = bench.make_cases(PACKAGE, "encoder", enc_in, "mask-object", TILES, {})[0]
        runner = bench.ort_runner(encoder, os.cpu_count() or 1, enc_in, enc_outs, case)
        return dict(zip([o["name"] for o in enc_outs], runner.call()))
    rng = np.random.default_rng(seed)
    wanted = ("image_embed", "high_res_feats_0", "high_res_feats_1")
    return {i["name"]: rng.standard_normal([d or 1 for d in i["dims"]]).astype(np.float32)
            for i in decoder_inputs if i["name"] in wanted}


def ort_session(path, threads):
    import onnxruntime as ort

    so = ort.SessionOptions()
    so.intra_op_num_threads = threads
    so.log_severity_level = 3
    so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_DISABLE_ALL
    return ort.InferenceSession(str(path), so, providers=["CPUExecutionProvider"])


def expose_intermediates(onnx_path, work):
    """A copy of the graph whose outputs are its own outputs plus every float node output."""
    import onnx

    model = onnx.load(str(onnx_path))
    inferred = onnx.shape_inference.infer_shapes(model)
    types = {}
    for v in list(inferred.graph.value_info) + list(inferred.graph.output) + list(inferred.graph.input):
        types[v.name] = v.type.tensor_type.elem_type
    have = {o.name for o in model.graph.output}
    for node in model.graph.node:
        for name in node.output:
            if name and name not in have and types.get(name) == onnx.TensorProto.FLOAT:
                model.graph.output.append(onnx.helper.make_tensor_value_info(name, onnx.TensorProto.FLOAT, None))
                have.add(name)
    path = work / (onnx_path.stem + ".all-outputs.onnx")
    onnx.save(model, str(path))
    constants = {}
    from onnx import numpy_helper

    for init in model.graph.initializer:
        arr = numpy_helper.to_array(init)
        if arr.dtype == np.float32:
            constants["initializer " + init.name] = arr
    return path, constants


def ncnn_net(param, binf, mode, threads):
    import ncnn

    net = ncnn.Net()
    opt = net.opt
    opt.num_threads = threads
    if hasattr(opt, "lightmode"):
        opt.lightmode = False
    if mode == "cpu":
        opt.use_vulkan_compute = False
    else:
        ncnn.create_gpu_instance()
        opt.use_vulkan_compute = True
    for flag in bench.FP16_FLAGS:
        setattr(opt, flag, False)
    if net.load_param(str(param)) != 0 or net.load_model(str(binf)) != 0:
        raise RuntimeError("ncnn could not load %s" % param)
    return net


def ncnn_blobs(net, layers, inputs, feeds):
    import ncnn

    in_names = bench.pnnx_order(list(net.input_names()), "in", len(inputs))
    ex = net.create_extractor()
    if hasattr(ex, "set_light_mode"):
        ex.set_light_mode(False)
    for name, inp in zip(in_names, inputs):
        arr = feeds[inp["name"]]
        if arr.ndim > 1:
            arr = arr[0]
        ex.input(name, ncnn.Mat(np.ascontiguousarray(arr, np.float32)).clone())
    blobs, errors = {}, {}
    for layer in layers:
        for blob in layer["outputs"]:
            ret, mat = ex.extract(blob)
            if ret != 0:
                errors[blob] = "extract returned %d" % ret
                continue
            blobs[blob] = np.array(mat).copy()
    return blobs, errors, dict(zip(in_names, [i["name"] for i in inputs]))


def squeezed_shape(a):
    return tuple(d for d in a.shape if d != 1)


def rel_error(ref, got):
    ref = ref.reshape(-1).astype(np.float64)
    got = got.reshape(-1).astype(np.float64)
    if not np.all(np.isfinite(got)):
        return float("inf")
    scale = max(float(np.abs(ref).max()) if ref.size else 0.0, 1e-12)
    return float(np.abs(ref - got).max()) / scale


class Pool:
    """ONNX tensors grouped by element count, for pairing ncnn blobs by value."""

    def __init__(self, tensors):
        self.by_size = {}
        for name, arr in tensors.items():
            self.by_size.setdefault(arr.size, []).append((name, arr))

    def best(self, got):
        best = (float("inf"), None, False)
        for name, ref in self.by_size.get(got.size, []):
            err = rel_error(ref, got)
            same = squeezed_shape(ref) == squeezed_shape(got)
            if (err, not same) < (best[0], not best[2]):
                best = (err, name, same)
        return best


def diverge(layers, status, net_outputs):
    """Marks harmful blobs and returns the layers where harm starts, in layer order."""
    consumers = {}
    for layer in layers:
        for blob in layer["inputs"]:
            consumers.setdefault(blob, []).append(layer)
    harmful = {}
    for layer in reversed(layers):
        for blob in layer["outputs"]:
            if status.get(blob, {}).get("match", False):
                harmful[blob] = False
                continue
            harmful[blob] = blob in net_outputs or any(harmful.get(o, False) for c in consumers.get(blob, [])
                                                       for o in c["outputs"])
    starts = []
    for layer in layers:
        if any(harmful.get(b, False) for b in layer["inputs"]):
            continue
        if any(harmful.get(b, False) for b in layer["outputs"]):
            starts.append(layer)
    return harmful, starts


def run_case(label, feeds, inputs, layers, param, binf, ort_tensors, constants, modes, tols, threads):
    pool = Pool({**constants, **ort_tensors, **{"input " + k: v for k, v in feeds.items()}})
    net_outputs = {b for layer in layers for b in layer["outputs"] if b.startswith("out")}
    result = {}
    for mode in modes:
        tol = tols[mode]
        try:
            net = ncnn_net(param, binf, mode, threads)
            blobs, errors, in_map = ncnn_blobs(net, layers, inputs, feeds)
        except Exception as e:
            result[mode] = {"error": "%s: %s" % (type(e).__name__, e)}
            print("  %s: %s" % (mode, result[mode]["error"]), flush=True)
            continue
        status = {}
        for name, onnx_name in in_map.items():
            status[name] = {"match": True, "onnx": "input " + onnx_name, "rel": 0.0}
        for blob, arr in blobs.items():
            err, name, same = pool.best(arr)
            status[blob] = {"match": err <= tol, "onnx": name, "rel": err, "sameShape": same,
                            "shape": list(arr.shape)}
        for blob, msg in errors.items():
            status[blob] = {"match": False, "error": msg}
        harmful, starts = diverge(layers, status, net_outputs)
        outs = {b: status.get(b, {}) for b in sorted(net_outputs)}
        rows = []
        for layer in layers:
            for blob in layer["outputs"]:
                s = status.get(blob, {})
                rows.append({"layer": layer["name"], "type": layer["type"], "blob": blob, "shape": s.get("shape"),
                             "onnx": s.get("onnx"), "rel": s.get("rel"), "match": s.get("match"),
                             "harmful": harmful.get(blob, False), "error": s.get("error")})
        result[mode] = {"tol": tol, "outputs": outs, "firstDiverging": [l["line"] for l in starts[:8]], "blobs": rows}
        print("  %s (tol %.0e): outputs %s" % (mode, tol, ", ".join(
            "%s %s" % (b, fmt_rel(s.get("rel"))) for b, s in outs.items())), flush=True)
        if not starts:
            print("    no harmful divergence", flush=True)
        for i, layer in enumerate(starts[:8]):
            bad = [b for b in layer["outputs"] if harmful.get(b)]
            s = status.get(bad[0], {})
            print("    %s %s" % ("FIRST DIVERGING" if i == 0 else "also diverges  ", layer["line"]), flush=True)
            print("        blob %s shape %s: best ONNX %s at %s%s" % (
                bad[0], s.get("shape"), s.get("onnx"), fmt_rel(s.get("rel")),
                "" if s.get("sameShape", True) else " (different shape)"), flush=True)
            for b in layer["inputs"]:
                si = status.get(b, {})
                print("        in  %s shape %s = %s (%s)" % (b, si.get("shape"), si.get("onnx"), fmt_rel(si.get("rel"))),
                      flush=True)
        if errors:
            print("    %d blobs could not be extracted, first %s" % (len(errors), next(iter(errors.items()))),
                  flush=True)
        net.clear()
    return result


def fmt_rel(v):
    return "-" if v is None else "%.2e" % v


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--onnx", type=Path)
    ap.add_argument("--package-dir", type=Path, help="config.json and prompt_encoder.bin; default the --onnx directory")
    ap.add_argument("--encoder", type=Path, help="encoder.onnx for realistic features; default seeded noise")
    ap.add_argument("--param", type=Path, help="an existing conversion of --onnx, instead of running pnnx")
    ap.add_argument("--bin", type=Path)
    ap.add_argument("--work", type=Path, default=Path("decoder-ncnn-diag"))
    ap.add_argument("--modes", default="cpu,vk32")
    ap.add_argument("--tol-cpu", type=float, default=1e-3)
    ap.add_argument("--tol-vk", type=float, default=1e-2)
    ap.add_argument("--threads", type=int, default=bench.physical_cores())
    ap.add_argument("--lint", type=Path, help="only lint this ncnn param")
    args = ap.parse_args()

    if args.lint:
        findings = lint(parse_param(args.lint))
        for f in findings:
            print("%s: %s\n    %s" % (f["layer"], f["issue"], f["line"]))
        for line in pnnx_mean_lines(args.lint):
            print("pnnx: " + line)
        print("%d finding(s)" % len(findings))
        return 1 if findings else 0
    if not args.onnx:
        ap.error("--onnx is required unless --lint is given")

    args.work.mkdir(parents=True, exist_ok=True)
    package_dir = args.package_dir or args.onnx.parent
    if args.param:
        param, binf = args.param, args.bin or args.param.with_suffix(".bin")
    else:
        param, binf = run_pnnx(args.onnx.resolve(), args.work / "pnnx")
    layers = parse_param(param)
    findings = lint(layers)
    report = {"onnx": str(args.onnx), "param": str(param), "lint": findings, "pnnxMean": pnnx_mean_lines(param),
              "cases": {}}
    print("lint: %d finding(s)" % len(findings), flush=True)
    for f in findings:
        print("  %s: %s" % (f["layer"], f["line"]), flush=True)
    for line in report["pnnxMean"]:
        print("  pnnx: " + line, flush=True)

    inputs, outputs = bench.graph_io(args.onnx)
    enc = encoder_outputs(args.encoder, inputs, bench.SEED)
    base = bench.make_cases(PACKAGE, "decoder", inputs, "mask-object", TILES, enc, package_dir)[0].feeds
    all_path, constants = expose_intermediates(args.onnx, args.work)
    sess = ort_session(all_path, args.threads)
    out_names = [o.name for o in sess.get_outputs()]
    first_mask = None
    modes = [m for m in args.modes.split(",") if m]
    tols = {m: (args.tol_cpu if m == "cpu" else args.tol_vk) for m in modes}
    for label in ("bench prompts", "mask feedback"):
        feeds = dict(base)
        if label == "mask feedback":
            feeds["mask_input"] = np.ascontiguousarray(first_mask[:, :1], np.float32)
            feeds["has_mask_input"] = np.ones([1], np.float32)
        ort_tensors = dict(zip(out_names, sess.run(None, feeds)))
        if first_mask is None:
            first_mask = ort_tensors[outputs[0]["name"]]
        print("case: %s" % label, flush=True)
        report["cases"][label] = run_case(label, feeds, inputs, layers, param, binf, ort_tensors, constants, modes,
                                          tols, args.threads)
    out = args.work / "diag-report.json"
    out.write_text(json.dumps(report, indent=1, default=str))
    print("wrote %s" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())

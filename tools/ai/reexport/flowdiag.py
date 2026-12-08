#!/usr/bin/env python3
"""Helpers for flowdiag-vm.sh: shape arguments, pnnx re-conversion, an in-process ncnn run, an ORT
cross-check of two ONNX graphs, and the summary table. Run with the convcheck venv's python, -I.

usage: flowdiag.py shapes <onnx> <WIDTHxHEIGHT>
       flowdiag.py pnnx <source.onnx> <outdir> <stem> <tile,tile>
       flowdiag.py run --onnx <x.onnx> --param <p> --bin <b> --size WIDTHxHEIGHT --mode cpu|vk32
                       [--reps 3] [--threads N]
       flowdiag.py ortcmp <a.onnx> <b.onnx> <WIDTHxHEIGHT>
       flowdiag.py summary <cases-dir> <out.txt>
"""

import argparse
import importlib.util
import json
import shutil
import statistics
import sys
import time
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
AI = HERE.parent


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def modules():
    diag = load_file_module("decoder_ncnn_diag", HERE / "decoder-ncnn-diag.py")
    sys.modules["bench_inference"] = diag.bench
    blob = load_file_module("ncnn_blob_compare", AI / "ncnn-blob-compare.py")
    return diag, blob


def parse_size(text):
    width, height = text.lower().split("x")
    return int(height), int(width)


def shape_args(onnx_path, size):
    diag, _ = modules()
    height, width = parse_size(size)
    return ["%s=1,3,%d,%d" % (i["name"], height, width) for i in diag.convert.graph_inputs(onnx_path)]


def cmd_shapes(args):
    for item in shape_args(Path(args.onnx), args.size):
        print(item)
    return 0


def cmd_pnnx(args):
    diag, _ = modules()
    convert = diag.convert
    out = Path(args.outdir)
    work = out / ("pnnx-" + args.stem)
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    local = work / (args.stem + ".onnx")
    shutil.copyfile(args.source, local)
    run_dir = work / "run"
    run_dir.mkdir()
    ok, info, files = convert.run_pnnx(convert.find_pnnx(None), local, convert.graph_inputs(local),
                                       args.tiles.split(","), False, 3600, run_dir)
    (work / "pnnx-info.json").write_text(json.dumps(info, indent=1, default=str))
    if not ok:
        print("pnnx failed: %s" % json.dumps({k: info.get(k) for k in ("pnnxExit", "logTail")}, default=str)[:3000])
        return 1
    shutil.copyfile(files[0], out / (args.stem + ".ncnn.param"))
    shutil.copyfile(files[1], out / (args.stem + ".ncnn.bin"))
    print("converted %s: %s" % (args.stem, " ".join(info["command"])))
    return 0


def cmd_run(args):
    diag, blob = modules()
    bench = diag.bench
    inputs, outputs = bench.graph_io(Path(args.onnx))
    height, width = parse_size(args.size)
    shapes = {i["name"]: [1, 3, height, width] for i in inputs}
    feeds, _ = blob.make_feeds(inputs, shapes, 0, bench.SEED, None, False)
    names = [o["name"] for o in outputs]
    net = diag.ncnn_net(Path(args.param), Path(args.bin), args.mode, args.threads or bench.physical_cores())
    out_blobs = bench.pnnx_order(list(net.output_names()), "out", len(names))
    times = []
    for rep in range(args.reps):
        start = time.perf_counter()
        ex = blob.extractor(net, inputs, feeds, True)
        for b in out_blobs:
            ret, mat = ex.extract(b)
            if ret != 0:
                print(json.dumps({"error": "extract %s returned %d" % (b, ret)}), flush=True)
                return 1
            np.array(mat)
        times.append(time.perf_counter() - start)
    print(json.dumps({"mode": args.mode, "size": args.size, "timesSeconds": times,
                      "medianSeconds": statistics.median(times)}), flush=True)
    return 0


def cmd_ortcmp(args):
    import onnxruntime as ort

    diag, blob = modules()
    bench = diag.bench
    inputs, outputs = bench.graph_io(Path(args.a))
    height, width = parse_size(args.size)
    shapes = {i["name"]: [1, 3, height, width] for i in inputs}
    feeds, _ = blob.make_feeds(inputs, shapes, 0, bench.SEED, None, False)
    opts = ort.SessionOptions()
    opts.graph_optimization_level = ort.GraphOptimizationLevel.ORT_DISABLE_ALL
    results = []
    for path in (args.a, args.b):
        sess = ort.InferenceSession(Path(path).read_bytes(), opts, providers=["CPUExecutionProvider"])
        results.append([np.asarray(x) for x in sess.run(None, feeds)])
    rows = {}
    for o, x, y in zip(outputs, *results):
        rows[o["name"]] = blob.blob_error(x, y, 1e-4)
    print(json.dumps(rows, default=float, indent=1))
    return 0


def status_of(result):
    if "error" not in result:
        return "ok", result
    err = result["error"]
    if "died" in err:
        return "crash", err
    if "no Vulkan" in err:
        return "no-vulkan", err
    return "error", err


def cmd_summary(args):
    rows = []
    for case in sorted(Path(args.cases).iterdir()):
        if not case.is_dir():
            continue
        rc = (case / "rc").read_text().strip() if (case / "rc").exists() else "?"
        report = case / "work" / "blob-compare-report.json"
        label, _, size = case.name.partition("__")
        if not report.exists():
            rows.append((label, size, "-", "error", "-", "-", "no report, rc %s" % rc))
            continue
        modes = json.loads(report.read_text())["modes"]
        for mode, result in modes.items():
            status, detail = status_of(result)
            if status == "ok":
                outs = detail.get("outputs", {})
                worst = max((o.get("maxRel", float("inf")) for o in outs.values()), default=float("nan"))
                rows.append((label, size, mode, "ok", "%.3e" % worst, "pass" if detail.get("pass") else "over-tol", ""))
            else:
                rows.append((label, size, mode, status, "-", "-", str(detail)[:90]))
    header = ("case", "size", "mode", "status", "max rel vs ORT", "tol", "note")
    table = [header] + rows
    widths = [max(len(str(r[i])) for r in table) for i in range(len(header))]
    lines = ["  ".join(str(c).ljust(w) for c, w in zip(r, widths)).rstrip() for r in table]
    Path(args.out).write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("shapes")
    p.add_argument("onnx")
    p.add_argument("size")
    p.set_defaults(fn=cmd_shapes)
    p = sub.add_parser("pnnx")
    p.add_argument("source")
    p.add_argument("outdir")
    p.add_argument("stem")
    p.add_argument("tiles")
    p.set_defaults(fn=cmd_pnnx)
    p = sub.add_parser("run")
    p.add_argument("--onnx", required=True)
    p.add_argument("--param", required=True)
    p.add_argument("--bin", required=True)
    p.add_argument("--size", required=True)
    p.add_argument("--mode", choices=["cpu", "vk32"], required=True)
    p.add_argument("--reps", type=int, default=3)
    p.add_argument("--threads", type=int, default=None)
    p.set_defaults(fn=cmd_run)
    p = sub.add_parser("ortcmp")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("size")
    p.set_defaults(fn=cmd_ortcmp)
    p = sub.add_parser("summary")
    p.add_argument("cases")
    p.add_argument("out")
    p.set_defaults(fn=cmd_summary)
    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())

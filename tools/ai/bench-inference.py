#!/usr/bin/env python3
"""Parity and timing of the converted models across inference engines.

usage: python3 -I bench-inference.py --converted <dir> [--out <dir>] [--models <id|package>,...]
                                     [--reps 3] [--tile-sizes 256,512] [--threads N]
                                     [--skip-vulkan] [--no-trim]
                                     [--fragment ncnn-manifest-fragment.json] [--parity-rel-tol 1e-3]

--converted is the --out directory of convert-ncnn-models.py (its src/ holds the original .onnx
files, its ncnn/ the converted ones). Needs, in the venv:
    pip install onnxruntime==1.32.0 ncnn==1.0.20261020 openvino==2026.5.0 onnx==1.23.2 numpy pillow

Engines, per model file and input size:
  ort          ONNX Runtime CPU on the .onnx: the reference, and the timing baseline
  ncnn-cpu     ncnn CPU, fp32 arithmetic
  ncnn-vk16    ncnn Vulkan with its default fp16 storage and arithmetic
  ncnn-vk16s   ncnn Vulkan with fp16 storage but fp32 arithmetic
  ncnn-vk32    ncnn Vulkan with every fp16 option off
  ov           OpenVINO CPU with the default precision hint
  ov-f32       OpenVINO CPU with the f32 precision hint
Each cell is the median of --reps timed runs after one warm-up run, in ms, with the error against
ort's output: max abs, and max abs relative to the reference's largest magnitude. The warm-up run
is the one checked. `ort-self` repeats ort and must differ by exactly 0. A Vulkan device that is
software (llvmpipe) gets one run of the first case only, flagged `sw`, because its time says nothing about a GPU. Where
an engine cannot run a model the cell says why in one word: `unavailable`, `not-converted` or
`error`, and the report json has the message. A cell whose output holds NaN or infinity says
`NaN(n)` with the count, and its errors are infinite.

--threads defaults to the physical cores this process may run on, not the logical CPUs.

A model whose ONNX input has a fixed height and width that is image-to-image also gets one seeded
case at another tile size (`resized` in its label) on ncnn-cpu and ncnn-vk32 only, one run each,
checked against OpenVINO f32 with the model reshaped to that size, since ORT refuses a size the
graph does not declare. A converted net that cannot take the size shows `error` there.

With --fragment (the manifest fragment convert-ncnn-models.py wrote) the bench also writes
ncnn-manifest-fragment.parity-ok.json to --out: the fragment without the models whose best fp32 ncnn
engine (ncnn-cpu or ncnn-vk32, by its worst max rel error over the ORT-checked cases) is above
--parity-rel-tol, or whose fp32 ncnn cells produced non-finite output. Non-finite fp16 output keeps the model and is
noted as needing fp32. Reasons go to the report.

Inputs are seeded (numpy default_rng, seed 770) in the range the node feeds the model: [0, 1] for
the denoisers, upscalers and the SegNext encoder (which normalises inside), ImageNet-normalised
noise for SAM encoders, [0, 255] for the optical-flow pair. Image-to-image models are also run on
a real crop, Tests/fixtures/moonray-texture.png reflect-padded to the size; flow gets that crop
and the same crop shifted by (4, 2) pixels. Decoders are fed the ORT encoder's outputs plus two
prompt points. The big mask-object variants are trimmed (one rep, no vk32 or ov-f32) unless
--no-trim.
"""

import argparse
import json
import multiprocessing
import os
import statistics
import sys
import time
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parent.parent.parent
DEFAULT_MANIFEST = REPO / "Engine" / "Ai" / "data" / "ai_models.json"
CROP = REPO / "Tests" / "fixtures" / "moonray-texture.png"
SEED = 770
ENGINES = ["ort", "ncnn-cpu", "ncnn-vk16", "ncnn-vk16s", "ncnn-vk32", "ov", "ov-f32"]
RESIZED_ENGINES = ["ov-f32", "ncnn-cpu", "ncnn-vk32"]
FP32_NCNN = ("ncnn-cpu", "ncnn-vk32")
NCNN_MODES = {"ncnn-cpu": "cpu", "ncnn-vk16": "vk16", "ncnn-vk16s": "vk16s", "ncnn-vk32": "vk32"}
FP16_FLAGS = ("use_fp16_packed", "use_fp16_storage", "use_fp16_arithmetic", "use_bf16_packed", "use_bf16_storage")
# Every one of these but the tiny variant costs minutes per run on a 4-core CPU.
TRIMMED = {"mask-object-segnext-b2hq", "mask-object-sam21-small", "mask-object-sam21-base-plus"}
TRIMMED_ENGINES = ["ort", "ncnn-cpu", "ncnn-vk16", "ov"]
IMAGENET_MEAN = np.array([123.675, 116.28, 103.53], np.float32)
IMAGENET_STD = np.array([58.395, 57.12, 57.375], np.float32)
ONNX_NP = {1: np.float32, 10: np.float16, 6: np.int32, 7: np.int64, 2: np.uint8, 3: np.int8}


class Unavailable(Exception):
    pass


def graph_io(path):
    import onnx

    model = onnx.load(str(path), load_external_data=False)
    inits = {i.name for i in model.graph.initializer}

    def describe(values):
        out = []
        for v in values:
            if v.name in inits:
                continue
            tt = v.type.tensor_type
            dims = [d.dim_value if d.HasField("dim_value") and d.dim_value > 0 else None for d in tt.shape.dim]
            out.append({"name": v.name, "dtype": ONNX_NP.get(tt.elem_type, np.float32), "dims": dims})
        return out

    return describe(model.graph.input), describe(model.graph.output)


def real_crop(height, width):
    """The fixture as float [0, 1] CHW, reflect-padded up to the size, as the tiler pads."""
    from PIL import Image

    img = np.asarray(Image.open(CROP).convert("RGB"), np.float32) / 255.0
    h, w = img.shape[:2]
    img = img[: min(h, height), : min(w, width)]
    img = np.pad(img, ((0, height - img.shape[0]), (0, width - img.shape[1]), (0, 0)), mode="reflect")
    return np.ascontiguousarray(img.transpose(2, 0, 1))


def classify(inputs):
    names = [i["name"] for i in inputs]
    if names[:2] == ["image1", "image2"]:
        return "flow"
    return "other"


class Case:
    def __init__(self, label, feeds, size, resized=False):
        self.label = label
        self.feeds = feeds
        self.size = size
        self.resized = resized


def spatial_sizes(inputs, tiles):
    first = inputs[0]["dims"]
    if len(first) == 4 and (first[2] is None or first[3] is None):
        return [(t, t) for t in tiles]
    if len(first) == 4:
        return [(first[2], first[3])]
    return [None]


def other_size(fixed, tiles):
    """A tile size other than the model's fixed one, the largest smaller one first to keep it cheap."""
    others = [t for t in tiles if (t, t) != tuple(fixed)]
    if not others:
        return None
    smaller = [t for t in others if t < min(fixed)]
    t = max(smaller) if smaller else min(others)
    return (t, t)


def make_cases(package, stem, inputs, task, tiles, encoder_outputs):
    """Seeded and, where it makes sense, real-crop feeds for one model file."""
    rng = np.random.default_rng(SEED)
    cases = []
    is_sam_encoder = task == "mask-object" and stem == "encoder" and package.startswith("mask-object-sam")
    is_decoder = task == "mask-object" and stem == "decoder"
    kind = classify(inputs)

    if is_decoder:
        feeds = {}
        for inp in inputs:
            n = inp["name"]
            if n in encoder_outputs:
                feeds[n] = encoder_outputs[n]
            elif "coord" in n:
                feeds[n] = np.array([[[512.0, 512.0], [0.0, 0.0]]], np.float32)
            elif "label" in n:
                feeds[n] = np.array([[1.0, -1.0]], np.float32)
            elif "has" in n:
                feeds[n] = np.zeros([1], np.float32)
            else:
                shape = [d if d else 2 for d in inp["dims"]]
                feeds[n] = np.zeros(shape, inp["dtype"])
        return [Case("encoder-output", feeds, None)]

    image_to_image = len(inputs) >= 1 and all(len(i["dims"]) == 4 and i["dims"][1] in (3, None) for i in inputs if i["name"] != "iterations")
    sizes = spatial_sizes(inputs, tiles)
    for size in sizes:
        feeds = {}
        for inp in inputs:
            dims = [d if d else 1 for d in inp["dims"]]
            if len(dims) == 4 and size is not None and inp["dims"][2] is None:
                dims[2], dims[3] = size
            if inp["name"] == "iterations":
                feeds["iterations"] = np.array([4.0], np.float32)  # OpticalFlowSpec's default
                continue
            lo, hi = (0.0, 255.0) if kind == "flow" else (0.0, 1.0)
            arr = rng.uniform(lo, hi, dims).astype(np.float32)
            if is_sam_encoder:
                arr = ((arr * 255.0 - IMAGENET_MEAN[None, :, None, None]) / IMAGENET_STD[None, :, None, None]).astype(np.float32)
            feeds[inp["name"]] = arr.astype(inp["dtype"])
        label = "seeded" + ("" if size is None else " %dx%d" % size)
        cases.append(Case(label, feeds, size))

        if image_to_image and size is not None and CROP.is_file():
            crop = real_crop(*size)
            real = {}
            for inp in inputs:
                n = inp["name"]
                if n == "iterations":
                    real[n] = feeds[n]
                elif kind == "flow":
                    img = crop * 255.0
                    real[n] = (np.roll(img, (2, 4), axis=(1, 2)) if n == "image2" else img)[None].astype(np.float32)
                elif is_sam_encoder:
                    real[n] = ((crop * 255.0 - IMAGENET_MEAN[:, None, None]) / IMAGENET_STD[:, None, None])[None].astype(np.float32)
                else:
                    real[n] = crop[None].astype(inp["dtype"])
            cases.append(Case("real crop %dx%d" % size, real, size))

    first = inputs[0]["dims"] if inputs else []
    fixed_spatial = len(first) == 4 and first[2] is not None and first[3] is not None
    if fixed_spatial and task != "mask-object" and all(len(i["dims"]) == 4 for i in inputs):
        size = other_size((first[2], first[3]), tiles)
        if size is not None:
            alt_rng = np.random.default_rng(SEED + 1)
            lo, hi = (0.0, 255.0) if kind == "flow" else (0.0, 1.0)
            feeds = {}
            for inp in inputs:
                dims = [1, inp["dims"][1] or 3, size[0], size[1]]
                feeds[inp["name"]] = alt_rng.uniform(lo, hi, dims).astype(inp["dtype"])
            label = "seeded %dx%d resized (fixed %dx%d)" % (size + (first[2], first[3]))
            cases.append(Case(label, feeds, size, resized=True))
    return cases


def vulkan_state():
    try:
        import ncnn

        ncnn.create_gpu_instance()
        count = ncnn.get_gpu_count()
        if count < 1:
            return {"available": False, "why": "no Vulkan device"}
        name = ncnn.get_gpu_info(0).device_name()
        ncnn.destroy_gpu_instance()
        return {"available": True, "device": name, "software": "llvmpipe" in name.lower() or "lavapipe" in name.lower()}
    except Exception as exc:
        return {"available": False, "why": "ncnn Vulkan: %s" % exc}


class Runner:
    """A prepared engine for one model file and size; call() returns the output arrays."""

    def __init__(self, call, close=None):
        self.call = call
        self.close = close


def ort_runner(onnx_path, threads, inputs, outputs, case):
    import onnxruntime as ort

    so = ort.SessionOptions()
    so.intra_op_num_threads = threads
    so.log_severity_level = 3
    sess = ort.InferenceSession(str(onnx_path), so, providers=["CPUExecutionProvider"])
    return Runner(lambda: sess.run([o["name"] for o in outputs], case.feeds))


def ncnn_runner(param, bin_path, inputs, outputs, case, mode, threads):
    import ncnn

    if not param.is_file():
        raise Unavailable("not-converted")
    net = ncnn.Net()
    opt = net.opt
    opt.num_threads = threads
    if mode == "cpu":
        opt.use_vulkan_compute = False
        for flag in FP16_FLAGS:
            setattr(opt, flag, False)
    else:
        ncnn.create_gpu_instance()
        opt.use_vulkan_compute = True
        if mode == "vk32":
            for flag in FP16_FLAGS:
                setattr(opt, flag, False)
        elif mode == "vk16s":
            opt.use_fp16_packed = True
            opt.use_fp16_storage = True
            opt.use_fp16_arithmetic = False
            opt.use_bf16_packed = False
            opt.use_bf16_storage = False
    if net.load_param(str(param)) != 0 or net.load_model(str(bin_path)) != 0:
        raise RuntimeError("ncnn could not load the converted files")
    in_names = net.input_names()
    out_names = net.output_names()
    if len(in_names) != len(inputs):
        raise RuntimeError("converted net has %d inputs, the ONNX graph %d" % (len(in_names), len(inputs)))

    mats = []
    for name, inp in zip(in_names, inputs):
        arr = case.feeds[inp["name"]]
        # ncnn has no batch axis; a rank-1 input such as iterations [1] has none to drop either.
        if arr.ndim > 1:
            if arr.shape[0] != 1:
                raise RuntimeError("batch size is not 1")
            arr = arr[0]
        arr = np.ascontiguousarray(arr, np.float32)
        mats.append((name, arr))

    def call():
        ex = net.create_extractor()
        for name, arr in mats:
            ex.input(name, ncnn.Mat(arr).clone())
        outs = []
        for name, ref in zip(out_names, outputs):
            ret, mat = ex.extract(name)
            if ret != 0:
                raise RuntimeError("extract %s failed (%d)" % (name, ret))
            outs.append(np.array(mat))
        return outs

    return Runner(call, lambda: net.clear())


def ov_runner(onnx_path, inputs, outputs, case, f32, threads):
    import openvino as ov

    core = ov.Core()
    model = core.read_model(str(onnx_path))
    model.reshape({i["name"]: list(case.feeds[i["name"]].shape) for i in inputs})
    config = {"PERFORMANCE_HINT": "LATENCY", "INFERENCE_NUM_THREADS": threads}
    if f32:
        config["INFERENCE_PRECISION_HINT"] = "f32"
    compiled = core.compile_model(model, "CPU", config)
    req = compiled.create_infer_request()

    def call():
        res = req.infer({i["name"]: case.feeds[i["name"]] for i in inputs})
        return [res[compiled.output(k)] for k in range(len(outputs))]

    return Runner(call)


def compare(ref, got):
    worst_abs = worst_rel = mean_abs = 0.0
    non_finite = 0
    for r, g in zip(ref, got):
        r = np.asarray(r, np.float64)
        g = np.asarray(g, np.float64)
        if r.size != g.size:
            return {"shapeMismatch": [list(r.shape), list(g.shape)]}
        # max() over a NaN difference is NaN, and Python's max(0.0, nan) is 0.0: a broken output
        # would read as perfect parity, so non-finite values are counted and the errors made infinite.
        bad = int(np.count_nonzero(~np.isfinite(g)))
        if bad:
            non_finite += bad
            continue
        d = np.abs(r.reshape(-1) - g.reshape(-1))
        scale = max(float(np.abs(r).max()), 1e-12)
        worst_abs = max(worst_abs, float(d.max()))
        worst_rel = max(worst_rel, float(d.max()) / scale)
        mean_abs = max(mean_abs, float(d.mean()))
    if non_finite:
        return {"maxAbs": float("inf"), "maxRel": float("inf"), "meanAbs": float("inf"), "nonFinite": non_finite}
    return {"maxAbs": worst_abs, "maxRel": worst_rel, "meanAbs": mean_abs, "nonFinite": 0}


def time_runner(runner, reps, budget, single):
    """Warm-up (checked), then up to reps timed runs inside budget seconds; returns (first output, ms list)."""
    t0 = time.perf_counter()
    first = runner.call()
    warm = time.perf_counter() - t0
    if single:
        return first, [warm * 1000.0]
    n = max(1, min(reps, int(budget / max(warm, 1e-6))))
    times = []
    for _ in range(n):
        t0 = time.perf_counter()
        runner.call()
        times.append((time.perf_counter() - t0) * 1000.0)
    return first, times


def run_engine(engine, args, vk, paths, inputs, outputs, case, ref, trimmed, first_case=True):
    onnx_path, param, bin_path = paths
    if engine.startswith("ncnn-vk"):
        if args.skip_vulkan:
            return {"status": "unavailable", "detail": "--skip-vulkan"}, None
        if not vk["available"]:
            return {"status": "unavailable", "detail": vk["why"]}, None
        if vk.get("software") and not first_case:
            return {"status": "skipped", "detail": "software Vulkan runs the first case only"}, None
    runner = None
    try:
        if engine == "ort":
            runner = ort_runner(onnx_path, args.threads, inputs, outputs, case)
        elif engine in NCNN_MODES:
            runner = ncnn_runner(param, bin_path, inputs, outputs, case, NCNN_MODES[engine], args.threads)
        elif engine == "ov":
            runner = ov_runner(onnx_path, inputs, outputs, case, False, args.threads)
        elif engine == "ov-f32":
            runner = ov_runner(onnx_path, inputs, outputs, case, True, args.threads)
        software = engine.startswith("ncnn-vk") and vk.get("software")
        first, times = time_runner(runner, 1 if trimmed else args.reps, args.budget, bool(software))
        result = {"status": "ok", "msMedian": statistics.median(times), "msMin": min(times), "runs": len(times)}
        if software:
            result["software"] = True
        if ref is not None:
            result.update(compare(ref, first))
        return result, first
    except Unavailable as exc:
        return {"status": "not-converted"}, None
    except Exception as exc:
        return {"status": "error", "detail": "%s: %s" % (type(exc).__name__, str(exc)[:300])}, None
    finally:
        if runner is not None and runner.close:
            runner.close()


def _child(conn, *call_args):
    try:
        conn.send(run_engine(*call_args))
    except BaseException as exc:
        conn.send(({"status": "error", "detail": "%s: %s" % (type(exc).__name__, str(exc)[:300])}, None))
    conn.close()


def run_isolated(timeout, *call_args):
    """run_engine in its own process: engine memory is returned to the OS, and a kill by the OOM
    killer or a hang costs one cell, not the run."""
    ctx = multiprocessing.get_context("spawn")
    recv, send = ctx.Pipe(False)
    proc = ctx.Process(target=_child, args=(send,) + call_args)
    proc.start()
    send.close()
    try:
        if recv.poll(timeout):
            result = recv.recv()
        else:
            proc.kill()
            result = ({"status": "error", "detail": "no result in %d s" % timeout}, None)
    except EOFError:
        proc.join()
        result = ({"status": "error", "detail": "worker died (exit %s)" % proc.exitcode}, None)
    proc.join()
    return result


def fmt_cell(r):
    if r is None:
        return "-"
    if r["status"] != "ok":
        return r["status"]
    cell = "%.0f ms" % r["msMedian"]
    if r.get("software"):
        cell += " sw"
    if r.get("nonFinite"):
        cell += " NaN(%d)" % r["nonFinite"]
    elif "maxAbs" in r:
        cell += " (%.1e / %.1e)" % (r["maxAbs"], r["maxRel"])
    elif "shapeMismatch" in r:
        cell += " (shape %s vs %s)" % tuple(r["shapeMismatch"])
    return cell


def markdown(report):
    lines = ["Host: %s, %d threads (%d physical cores, %d logical CPUs available), Vulkan: %s" % (
                 report["host"], report["threads"], report["physicalCores"], report["logicalCpus"],
                 report["vulkan"].get("device", report["vulkan"].get("why", "unavailable"))),
             "", "Cells: median ms, then (max abs error / max abs error relative to the reference's largest value) against ORT CPU;"
             " `resized` rows are checked against ov-f32 instead. NaN(n): n non-finite output values.", "",
             "| model | file | input | " + " | ".join(ENGINES) + " | ort-self |", "|" + "---|" * (4 + len(ENGINES))]
    for mid, files in report["models"].items():
        for fname, cases in files.items():
            for label, res in cases.items():
                if "error" in res:
                    lines.append("| %s | %s | %s | %s |" % (mid, fname, label, res["error"]))
                    continue
                self_err = res["engines"].get("ort-self", {}).get("maxAbs")
                lines.append("| %s | %s | %s | %s | %s |" % (
                    mid, fname, label, " | ".join(fmt_cell(res["engines"].get(e)) for e in ENGINES),
                    "-" if self_err is None else ("%g" % self_err)))
    return "\n".join(lines) + "\n"


def physical_cores():
    """Distinct (package, core) pairs among the CPUs this process may run on."""
    allowed = os.sched_getaffinity(0)
    cores = set()
    try:
        text = open("/proc/cpuinfo").read()
    except OSError:
        text = ""
    for block in text.split("\n\n"):
        fields = {}
        for line in block.splitlines():
            key, _, value = line.partition(":")
            fields[key.strip()] = value.strip()
        if "processor" not in fields or "core id" not in fields:
            continue
        if int(fields["processor"]) in allowed:
            cores.add((fields.get("physical id", "0"), fields["core id"]))
    return len(cores) or len(allowed) or 1


def parity_verdict(files, tol):
    """(passes, reason) for one model's bench results, from the cases checked against ORT."""
    worst = {e: 0.0 for e in FP32_NCNN}
    counted = 0
    fp16_bad = set()
    for fname, cases in files.items():
        for label, res in cases.items():
            if "error" in res:
                return False, "%s: %s" % (fname, res["error"])
            if res.get("reference", "ort") != "ort":
                continue
            for engine, r in res["engines"].items():
                if not engine.startswith("ncnn") or not r.get("nonFinite"):
                    continue
                if engine not in FP32_NCNN:
                    fp16_bad.add(engine)
                else:
                    return False, "%s %s %s: %d non-finite output values" % (fname, label, engine, r["nonFinite"])
            counted += 1
            for engine in FP32_NCNN:
                r = res["engines"].get(engine)
                if r is None or r.get("status") != "ok" or "maxRel" not in r:
                    worst[engine] = float("inf")
                else:
                    worst[engine] = max(worst[engine], r["maxRel"])
    if not counted:
        return False, "no case checked against ORT"
    best = min(FP32_NCNN, key=lambda e: worst[e])
    if worst[best] > tol:
        return False, "best fp32 ncnn engine %s has max rel error %.2e > %g" % (best, worst[best], tol)
    why = "%s max rel error %.2e" % (best, worst[best])
    if fp16_bad:
        why += "; fp16 non-finite (%s): needs fp32" % ", ".join(sorted(fp16_bad))
    return True, why


def filter_fragment(fragment_path, report, tol, out_path):
    fragment = json.loads(fragment_path.read_text())
    kept = []
    verdicts = {}
    for entry in fragment["models"]:
        files = report["models"].get(entry["sourceId"])
        ok, why = (False, "not benched") if files is None else parity_verdict(files, tol)
        verdicts[entry["id"]] = {"kept": ok, "why": why}
        if ok:
            kept.append(entry)
    out_path.write_text(json.dumps({"models": kept}, indent=2) + "\n")
    return verdicts


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--converted", required=True, type=Path)
    ap.add_argument("--out", type=Path, help="where bench-report.json and .md go; default --converted")
    ap.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    ap.add_argument("--models", default="", help="comma list of manifest ids or package names; default all")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--tile-sizes", default="256,512")
    ap.add_argument("--threads", type=int, default=physical_cores(), help="default: physical cores available")
    ap.add_argument("--budget", type=float, default=90.0, help="seconds of timed runs allowed per engine and case")
    ap.add_argument("--engine-timeout", type=int, default=1200, help="seconds before one engine's run on one case is abandoned")
    ap.add_argument("--skip-vulkan", action="store_true")
    ap.add_argument("--no-trim", action="store_true")
    ap.add_argument("--fragment", type=Path, help="convert-ncnn-models.py's manifest fragment; writes ncnn-manifest-fragment.parity-ok.json to --out")
    ap.add_argument("--parity-rel-tol", type=float, default=1e-3, help="largest max rel error a kept model's best fp32 ncnn engine may have")
    args = ap.parse_args()
    if args.fragment and not args.fragment.is_file():
        sys.exit("no fragment at %s" % args.fragment)

    tiles = [int(t) for t in args.tile_sizes.split(",")]
    manifest = json.loads(args.manifest.read_text())
    wanted = {m for m in args.models.split(",") if m}
    entries = [e for e in manifest["models"] if not wanted or e["id"] in wanted or e["package"] in wanted]
    vk = {"available": False, "why": "--skip-vulkan"} if args.skip_vulkan else vulkan_state()
    out_dir = args.out or args.converted
    out_dir.mkdir(parents=True, exist_ok=True)
    report = {"host": os.uname().nodename, "threads": args.threads, "physicalCores": physical_cores(),
              "logicalCpus": len(os.sched_getaffinity(0)), "reps": args.reps, "tileSizes": tiles,
              "vulkan": vk, "models": {}}
    t_start = time.time()
    print("threads: %d (%d physical cores, %d logical CPUs available)" % (args.threads, report["physicalCores"], report["logicalCpus"]), flush=True)
    print("vulkan: %s" % (vk.get("device") or vk.get("why")), flush=True)

    encoder_cache = {}
    for e in entries:
        trimmed = e["package"] in TRIMMED and not args.no_trim
        engines = TRIMMED_ENGINES if trimmed else ENGINES
        files = report["models"].setdefault(e["id"], {})
        for fname in e["files"]:
            stem = Path(fname).stem
            onnx_path = args.converted / "src" / e["package"] / fname
            paths = (onnx_path, args.converted / "ncnn" / e["package"] / (stem + ".ncnn.param"),
                     args.converted / "ncnn" / e["package"] / (stem + ".ncnn.bin"))
            cases_out = files.setdefault(fname, {})
            print("== %s %s" % (e["id"], fname), flush=True)
            if not onnx_path.is_file():
                cases_out["-"] = {"error": "original .onnx missing under %s" % onnx_path}
                continue
            try:
                inputs, outputs = graph_io(onnx_path)
                enc_out = {}
                if e["task"] == "mask-object" and stem == "decoder":
                    key = (e["package"],)
                    if key not in encoder_cache:
                        enc_path = args.converted / "src" / e["package"] / "encoder.onnx"
                        enc_in, enc_outs = graph_io(enc_path)
                        enc_case = make_cases(e["package"], "encoder", enc_in, e["task"], tiles, {})[0]
                        enc_runner = ort_runner(enc_path, args.threads, enc_in, enc_outs, enc_case)
                        encoder_cache[key] = dict(zip([o["name"] for o in enc_outs], enc_runner.call()))
                    enc_out = encoder_cache[key]
                cases = make_cases(e["package"], stem, inputs, e["task"], tiles, enc_out)
            except Exception as exc:
                cases_out["-"] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:300])}
                continue
            for case_index, case in enumerate(cases):
                res = {}
                ref = None
                if case.resized:
                    case_out = {"engines": res, "reference": "ov-f32"}
                    for engine in [e for e in RESIZED_ENGINES if e in engines]:
                        if engine != "ov-f32" and ref is None:
                            res[engine] = {"status": "unavailable", "detail": "no ov-f32 reference at this size"}
                        else:
                            r, first = run_isolated(args.engine_timeout, engine, args, vk, paths, inputs, outputs, case, ref, True, False)
                            res[engine] = r
                            if engine == "ov-f32":
                                ref = first
                        print("   %-18s %-10s %s" % (case.label, engine, fmt_cell(res[engine])), flush=True)
                    cases_out[case.label] = case_out
                    continue
                for engine in engines:
                    r, first = run_isolated(args.engine_timeout, engine, args, vk, paths, inputs, outputs, case, ref, trimmed, case_index == 0)
                    res[engine] = r
                    if engine == "ort" and first is not None:
                        ref = first
                        # A second ORT run on the same feeds must match bit for bit.
                        again = run_isolated(args.engine_timeout, "ort", args, vk, paths, inputs, outputs, case, ref, True)
                        if again[0]["status"] == "ok":
                            res["ort-self"] = {"status": "ok", "maxAbs": again[0]["maxAbs"]}
                    print("   %-18s %-10s %s" % (case.label, engine, fmt_cell(r)), flush=True)
                cases_out[case.label] = {"engines": res}

    report["seconds"] = round(time.time() - t_start, 1)
    if args.fragment:
        kept_path = out_dir / "ncnn-manifest-fragment.parity-ok.json"
        report["parityFilter"] = {"fragment": str(args.fragment), "relTol": args.parity_rel_tol,
                                  "models": filter_fragment(args.fragment, report, args.parity_rel_tol, kept_path)}
        for mid, v in report["parityFilter"]["models"].items():
            print("%s %s: %s" % ("keep" if v["kept"] else "drop", mid, v["why"]), flush=True)
        print("parity-filtered fragment: %s" % kept_path, flush=True)
    (out_dir / "bench-report.json").write_text(json.dumps(report, indent=2) + "\n")
    md = markdown(report)
    (out_dir / "bench-report.md").write_text(md)
    print()
    print(md)


if __name__ == "__main__":
    main()

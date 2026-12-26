#!/usr/bin/env python3
"""Compare a pnnx-converted ncnn model with ONNX Runtime blob by blob and name the first diverging op.

usage: python3 -I ncnn-blob-compare.py (--onnx <model.onnx> | --model <id|package> [--file <name.onnx>])
                                       [--manifest ai_models.json] [--cache-dir <dir>]
                                       [--param <x.ncnn.param> [--bin <x.ncnn.bin>]] [--tile-sizes 256,512]
                                       [--size 256] [--shape [name=]1,3,256,256 ...] [--image <png> [--linear]]
                                       [--seed 770] [--modes cpu,vk32] [--threshold 1e-3] [--threshold-vk <t>]
                                       [--abs-floor 1e-4] [--chunk 128] [--threads N] [--timeout 1800]
                                       [--free-spatial] [--outputs-only [--output-tol 1e-4]]
                                       [--keep-ncnn-blobs] [--work <dir>]
       python3 -I ncnn-blob-compare.py --self-test

The model is either an .onnx file or a manifest entry (downloaded by sha256 into a fresh directory and
unpacked as convert-ncnn-models.py does). Without --param it is converted with the pinned pnnx exactly
as convert-ncnn-models.py converts it (same inputshape/inputshape2 from --tile-sizes, fp16 weights off).

Inputs: every graph input gets seeded uniform [0, 1) noise of its shape (--shape, or the ONNX dims with
batch 1, a dynamic channel axis 3 and dynamic spatial axes --size). --image replaces the first 3-channel
4D input with that picture as float [0, 1], cropped from the top left and reflect-padded to the size.
A model exported at one fixed size ignores --size; --free-spatial clears the height and width of its 4D
inputs and outputs first (convert-ncnn-models.py --free-spatial, whose caveats apply: fully
convolutional graphs only), so both ORT and the pnnx trace (--tile-sizes) use the smaller size. Every
blob of the walk is held at once by ncnn or ORT at some point, so the input size sets the memory: NAFNet
at its fixed 768x768 was killed on a 48 GB VM; at 256x256 it needs about a ninth of that.

--outputs-only: ORT runs the plain graph, each ncnn mode extracts only the graph outputs (light mode
on), and each output passes when its maxRel is at most --output-tol. This is the cheap parity check;
run the blob walk only when it fails.

Reference: a copy of the graph with float node outputs added as graph outputs runs on ORT CPU with graph
optimisation off, --chunk outputs per session (on an ORT error the chunk is halved and the run
restarted). Each tensor is written to <work>/ort-tensors/ as it arrives and read back memory-mapped,
so the process holds one chunk in RAM and the page cache holds the rest.

ncnn: each mode (cpu, vk32 = Vulkan with every fp16/bf16 option off) runs in a forked process and
extracts every layer output blob of the .ncnn.param by name, in layer order, comparing each as it
comes and keeping only its statistics. The extractor runs in light mode: ncnn frees a blob once its
one consumer (ncnn gives every blob one consumer, adding Split layers) has run, and extracting in
layer order reaches each blob before its consumer, so nothing is computed twice and ncnn holds only
the live blobs. --keep-ncnn-blobs turns light mode off (ncnn keeps every blob). ncnn has no batch
axis, so a batch-1 ONNX tensor and its ncnn blob agree once both are flattened (NCHW with N=1 and ncnn's
CHW, or (1,N,D) and ncnn's h=N, w=D, have the same element order); shapes are compared with unit axes
dropped only to flag a layout change.

Mapping ONNX tensor names to ncnn blobs. pnnx keeps ONNX names only for the graph inputs and outputs (by
position: the k-th ONNX input is in<k>, the k-th output out<k>) and for constants (a .pnnx.param
pnnx.Attribute and the .ncnn.param MemoryData keep the initializer's or Constant's name). Every other
operand is renumbered, and the .pnnx.param and .ncnn.param numberings differ (ncnn inserts Split layers
and rewrites ops), so the rest is paired by value, in layer order:
  1. in<k>/out<k> pair with the k-th ONNX input/output, and a MemoryData blob with the ONNX tensor of
     its layer's name (a trailing ".data" dropped), when one exists;
  2. a Split output pairs with whatever its input paired with;
  3. otherwise the candidates are the ONNX tensors with the blob's element count. Those reachable in the
     ONNX graph from the tensors the layer's inputs paired with are tried first; the best of them by
     error is taken if it is within the threshold, else the best of all candidates if that one is, else
     the best reachable one (so a diverged blob is reported beside its structural counterpart). Equal
     errors go to the earliest tensor in graph order, so a value-preserving copy (Reshape, Identity)
     pairs with the tensor its ONNX consumers read. Candidates are shortlisted on a fixed sample of
     elements before the full comparison.
Blobs with no ONNX tensor of their size are "unpaired": not counted as divergence unless non-finite.

Error metric, per blob on its own scale: maxRel = max|ort - ncnn| / max(max|ort|, --abs-floor). The
floor keeps near-zero tensors (gates, small residuals) from turning fp32 noise into huge ratios; a
global scale would instead hide divergence in small tensors. meanRel = mean|ort - ncnn| / max(99th
percentile of |ort|, floor) is reported beside it. A non-finite ncnn value where ORT is finite is an
infinite error. A blob diverges when maxRel exceeds the mode's threshold (--threshold, or
--threshold-vk for vk32).

Output: per mode, the output errors, then the first blob in layer (topological) order whose error
exceeds the threshold, with its ncnn layer, the inputs' pairings and errors, the consuming layers, the
paired ONNX tensor's producer and consumers, and the ONNX nodes that read the inputs' counterparts.
Also the first layer where harmful divergence starts (a blob is harmful when it mismatches and reaches
an output through mismatching blobs), which skips mismatches nothing downstream depends on, and the
param lint of decoder-ncnn-diag.py. Writes <work>/blob-compare-report.json with every blob's error.

Exits 0 when every requested mode ran (whatever the walk found; with --outputs-only, and every output
was within --output-tol), 3 when every mode ran but an output exceeded --output-tol (--outputs-only),
1 when a mode failed to run, 2 on a setup error. Needs the convcheck venv (pnnx, onnx, onnxruntime, ncnn, numpy, pillow); --self-test needs only
onnx and numpy.
"""

import argparse
import importlib.util
import json
import multiprocessing
import shutil
import sys
import traceback
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
DEFAULT_THRESHOLD = 1e-3
DEFAULT_ABS_FLOOR = 1e-4
SAMPLE = 2048
SHORTLIST = 4
REPORT_FIRST = 8
DEFAULT_CHUNK = 128
DEFAULT_OUTPUT_TOL = 1e-4


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


diag = load_file_module("decoder_ncnn_diag", HERE / "reexport" / "decoder-ncnn-diag.py")
bench = diag.bench
convert = diag.convert
# bench.vulkan_state probes in a spawned process, which unpickles its function by this module name.
sys.modules["bench_inference"] = bench


def blob_error(ref, got, floor):
    ref = np.asarray(ref, np.float64).reshape(-1)
    got = np.asarray(got, np.float64).reshape(-1)
    inf = float("inf")
    if ref.size != got.size:
        return {"maxRel": inf, "meanRel": inf, "maxAbs": inf, "sizeMismatch": [int(ref.size), int(got.size)]}
    fin = np.isfinite(ref)
    if not fin.all() and not np.array_equal(ref[~fin], got[~fin], equal_nan=True):
        return {"maxRel": inf, "meanRel": inf, "maxAbs": inf, "nonFinite": int(np.count_nonzero(~np.isfinite(got)))}
    r, g = ref[fin], got[fin]
    bad = int(np.count_nonzero(~np.isfinite(g)))
    if bad:
        return {"maxRel": inf, "meanRel": inf, "maxAbs": inf, "nonFinite": bad}
    if r.size == 0:
        return {"maxRel": 0.0, "meanRel": 0.0, "maxAbs": 0.0}
    d = np.abs(r - g)
    mag = np.abs(r)
    max_abs = float(d.max())
    return {"maxRel": max_abs / max(float(mag.max()), floor),
            "meanRel": float(d.mean()) / max(float(np.percentile(mag, 99)), floor), "maxAbs": max_abs}


class OnnxGraph:
    """Names, producers, consumers and reachability of an ONNX graph; tensor ids follow graph order."""

    FLOAT_TYPES = (1, 10, 11)

    def __init__(self, model):
        import onnx

        self.model = model
        g = model.graph
        self.nodes = list(g.node)
        self.inputs = [v.name for v in g.input if v.name not in {i.name for i in g.initializer}]
        self.outputs = [v.name for v in g.output]
        self.ids = {}
        for name in self.inputs + [i.name for i in g.initializer]:
            self.ids.setdefault(name, len(self.ids))
        self.producer, self.consumers = {}, {}
        for k, node in enumerate(self.nodes):
            for name in node.input:
                if name:
                    self.consumers.setdefault(name, []).append(k)
            for name in node.output:
                if name:
                    self.producer[name] = k
                    self.ids.setdefault(name, len(self.ids))
        self.desc = {name: 0 for name in self.ids}
        for node in reversed(self.nodes):
            reach = 0
            for name in node.output:
                if name:
                    reach |= (1 << self.ids[name]) | self.desc[name]
            for name in node.input:
                if name:
                    self.desc[name] = self.desc.get(name, 0) | reach
        inferred = onnx.shape_inference.infer_shapes(model)
        types = {}
        for v in list(inferred.graph.value_info) + list(inferred.graph.output) + list(inferred.graph.input):
            types[v.name] = v.type.tensor_type.elem_type
        self.exposable, self.untyped = [], []
        have = set(self.outputs)
        for node in self.nodes:
            for name in node.output:
                if not name or name in have:
                    continue
                have.add(name)
                t = types.get(name, 0)
                if t in self.FLOAT_TYPES:
                    self.exposable.append((name, t))
                elif t == 0:
                    self.untyped.append(name)

    def initializers(self):
        from onnx import numpy_helper

        out = {}
        for init in self.model.graph.initializer:
            if init.data_type in self.FLOAT_TYPES:
                out[init.name] = numpy_helper.to_array(init).astype(np.float32)
        return out

    def with_outputs(self, extra):
        import onnx

        m = onnx.ModelProto()
        m.CopyFrom(self.model)
        for name, t in extra:
            m.graph.output.append(onnx.helper.make_tensor_value_info(name, t, None))
        return m.SerializeToString()

    def node_text(self, k):
        n = self.nodes[k]
        return "%s %s (in %s, out %s)" % (n.op_type, n.name or "#%d" % k, ", ".join(n.input), ", ".join(n.output))

    def neighbours(self, name):
        p = self.producer.get(name)
        return {"producer": None if p is None else self.node_text(p),
                "producerOp": None if p is None else self.nodes[p].op_type,
                "consumers": ["%s %s" % (self.nodes[k].op_type, self.nodes[k].name or "#%d" % k)
                              for k in self.consumers.get(name, [])]}


def ort_session_factory(threads):
    import onnxruntime as ort

    def make(model_bytes):
        so = ort.SessionOptions()
        so.intra_op_num_threads = threads
        so.log_severity_level = 3
        so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_DISABLE_ALL
        return ort.InferenceSession(model_bytes, so, providers=["CPUExecutionProvider"])

    return make


def run_reference(graph, feeds, make_session, chunk=None, min_chunk=8, spill=None):
    """Every exposable tensor and the graph outputs from ORT, in chunks of outputs; returns (tensors, chunk).
    With spill (a directory), the tensors come back memory-mapped from .npy files written there."""
    extra = graph.exposable
    size = min(chunk or DEFAULT_CHUNK, max(len(extra), 1))
    while True:
        tensors = {}
        # A fresh directory per attempt: rewriting a file an earlier attempt still maps would fault.
        where = None if spill is None else spill / ("chunk-%d" % size)
        if where is not None:
            where.mkdir(parents=True, exist_ok=True)
        try:
            for start in range(0, max(len(extra), 1), size):
                part = extra[start:start + size]
                sess = make_session(graph.with_outputs(part))
                names = [o.name for o in sess.get_outputs()]
                for name, arr in zip(names, sess.run(None, feeds)):
                    if name in tensors:
                        continue
                    arr = np.asarray(arr)
                    if arr.dtype.kind == "f":
                        arr = arr.astype(np.float32, copy=False)
                    if where is not None:
                        path = where / ("%05d.npy" % len(tensors))
                        np.save(path, arr)
                        arr = np.load(path, mmap_mode="r")
                    tensors[name] = arr
                del sess
            return tensors, size
        except Exception as exc:
            if chunk is not None or size <= min_chunk:
                raise
            size = max(size // 2, min_chunk)
            print("ORT refused %d extra outputs at once (%s: %s); chunks of %d" % (
                len(extra), type(exc).__name__, str(exc).splitlines()[0][:200] if str(exc) else "", size), flush=True)


class Matcher:
    """ONNX tensors grouped by element count, with a fixed element sample of each for shortlisting."""

    def __init__(self, tensors, ids, floor):
        self.floor = floor
        self.groups = {}
        by_size = {}
        for name, arr in tensors.items():
            if arr.dtype.kind != "f" or name not in ids:
                continue
            by_size.setdefault(arr.size, []).append(name)
        for size, names in by_size.items():
            names.sort(key=lambda n: ids[n])
            if size <= SAMPLE:
                idx = np.arange(size)
            else:
                idx = np.sort(np.random.default_rng(size).choice(size, SAMPLE, replace=False))
            flat = [tensors[n].reshape(-1) for n in names]
            samples = np.stack([np.nan_to_num(f[idx].astype(np.float64)) for f in flat])
            scales = np.array([max(float(np.nanmax(np.abs(f))) if f.size and np.isfinite(f).any() else 0.0, floor)
                               for f in flat])
            self.groups[size] = {"names": names, "ids": np.array([ids[n] for n in names]), "idx": idx,
                                 "samples": samples, "scales": scales}
        self.tensors = tensors

    def candidates(self, size):
        return self.groups.get(size)

    def pick(self, group, got, mask):
        g = np.nan_to_num(got.reshape(-1).astype(np.float64))
        sample_err = np.abs(group["samples"] - g[group["idx"]][None, :]).max(axis=1) / group["scales"]
        sel = np.nonzero(mask)[0]
        if sel.size == 0:
            return None
        order = sel[np.lexsort((group["ids"][sel], sample_err[sel]))][:SHORTLIST]
        best = None
        for k in order:
            name = group["names"][k]
            err = blob_error(self.tensors[name], got, self.floor)
            key = (err["maxRel"], int(group["ids"][k]))
            if best is None or key < best[0]:
                best = (key, name, err)
        return best[1], best[2]

    def match(self, got, allowed, threshold):
        """(name, error, structural) for the blob, or None when no ONNX tensor has its size."""
        group = self.candidates(got.size)
        if group is None:
            return None
        everything = np.ones(len(group["names"]), bool)
        struct = None
        if allowed is not None:
            mask = np.array([(allowed >> int(i)) & 1 == 1 for i in group["ids"]])
            struct = self.pick(group, got, mask)
            if struct is not None and struct[1]["maxRel"] <= threshold:
                return struct[0], struct[1], True
        glob = self.pick(group, got, everything)
        if glob[1]["maxRel"] <= threshold or struct is None:
            return glob[0], glob[1], False
        return struct[0], struct[1], True


def squeezed(shape):
    return tuple(d for d in shape if d != 1)


def compare_mode(graph, tensors, matcher, layers, blobs, errors, threshold, floor):
    """Pairs every blob in layer order and finds the first divergence; returns the mode's result dict.
    blobs.get(blob) is called once per blob, in layer order, and may record a failure in errors."""
    status = {}
    in_names = ["in%d" % k for k in range(len(graph.inputs))]
    out_names = ["out%d" % k for k in range(len(graph.outputs))]
    anchors = dict(zip(in_names, graph.inputs))
    anchors.update(zip(out_names, graph.outputs))
    producer = {}
    consumers = {}
    for layer in layers:
        for b in layer["outputs"]:
            producer[b] = layer
        for b in layer["inputs"]:
            consumers.setdefault(b, []).append(layer)

    def pair(blob, name, how, got):
        ref = tensors[name]
        err = blob_error(ref, got, floor)
        status[blob] = {"onnx": name, "how": how, **err, "shape": list(got.shape),
                        "sameShape": squeezed(ref.shape) == squeezed(got.shape)}

    for layer in layers:
        for blob in layer["outputs"]:
            got = blobs.get(blob)
            if blob in errors:
                status[blob] = {"how": "error", "error": errors[blob], "maxRel": float("inf")}
                continue
            if got is None:
                continue
            name = anchors.get(blob)
            if name is None and layer["type"] == "MemoryData":
                for cand in (layer["name"], layer["name"].removesuffix(".data")):
                    if cand in tensors and tensors[cand].size == got.size:
                        name = cand
                        break
            if name is not None and name in tensors:
                pair(blob, name, "name", got)
                continue
            if layer["type"] == "Split" and status.get(layer["inputs"][0], {}).get("onnx"):
                pair(blob, status[layer["inputs"][0]]["onnx"], "split", got)
                continue
            allowed = None
            for b in layer["inputs"]:
                src = status.get(b, {}).get("onnx")
                if src is not None and src in graph.desc:
                    allowed = (allowed or 0) | graph.desc[src]
            found = matcher.match(got, allowed, threshold)
            if found is None:
                fin = bool(np.isfinite(got).all())
                status[blob] = {"how": "unpaired", "shape": list(got.shape),
                                "maxRel": 0.0 if fin else float("inf"), "nonFinite": 0 if fin else
                                int(np.count_nonzero(~np.isfinite(got)))}
                continue
            onnx_name, err, structural = found
            status[blob] = {"onnx": onnx_name, "how": "value" if structural else "value-global", **err,
                            "shape": list(got.shape),
                            "sameShape": squeezed(tensors[onnx_name].shape) == squeezed(got.shape)}

    for s in status.values():
        s["match"] = s["maxRel"] <= threshold

    first = None
    rows = []
    for layer in layers:
        for blob in layer["outputs"]:
            s = status.get(blob)
            if s is None:
                continue
            name = s.get("onnx")
            rows.append({"layer": layer["name"], "type": layer["type"], "blob": blob, "shape": s.get("shape"),
                         "onnx": name, "onnxOp": graph.neighbours(name)["producerOp"] if name else None,
                         "how": s["how"], "maxRel": s["maxRel"], "meanRel": s.get("meanRel"),
                         "match": s["match"], "sameShape": s.get("sameShape"), "error": s.get("error")})
            if first is None and not s["match"]:
                first = (layer, blob)

    harmful, starts = diag.diverge(layers, {b: {"match": s["match"]} for b, s in status.items()}, set(out_names))
    for row in rows:
        row["harmful"] = harmful.get(row["blob"], False)

    def detail(layer, blob):
        s = status[blob]
        d = {"layer": layer["line"], "blob": blob, "shape": s.get("shape"), "onnx": s.get("onnx"), "how": s["how"],
             "maxRel": s["maxRel"], "meanRel": s.get("meanRel"), "sameShape": s.get("sameShape"),
             "inputs": [], "consumers": ["%s %s" % (c["type"], c["name"]) for c in consumers.get(blob, [])]}
        if s.get("onnx"):
            d["onnxNeighbours"] = graph.neighbours(s["onnx"])
        expected = []
        for b in layer["inputs"]:
            si = status.get(b, {})
            d["inputs"].append({"blob": b, "shape": si.get("shape"), "onnx": si.get("onnx"), "how": si.get("how"),
                                "maxRel": si.get("maxRel"),
                                "producer": "%s %s" % (producer[b]["type"], producer[b]["name"]) if b in producer else None})
            for k in graph.consumers.get(si.get("onnx"), []):
                text = graph.node_text(k)
                if text not in expected:
                    expected.append(text)
        d["onnxReadersOfInputs"] = expected
        return d

    counts = {"blobs": len(status), "exceeding": sum(1 for s in status.values() if not s["match"]),
              "unpaired": sum(1 for s in status.values() if s["how"] == "unpaired"),
              "extractErrors": len(errors)}
    return {"threshold": threshold,
            "outputs": {b: {k: status[b].get(k) for k in ("onnx", "maxRel", "meanRel", "maxAbs")}
                        for b in out_names if b in status},
            "counts": counts,
            "worst": sorted(({"blob": r["blob"], "type": r["type"], "maxRel": r["maxRel"]} for r in rows
                             if r["how"] != "unpaired"), key=lambda r: -r["maxRel"])[:REPORT_FIRST],
            "firstExceeding": detail(*first) if first else None,
            "firstHarmful": [detail(layer, next(b for b in layer["outputs"] if harmful.get(b)))
                             for layer in starts[:REPORT_FIRST]],
            "blobs": rows}


def fmt(v):
    return "-" if v is None else "%.2e" % v


def print_detail(label, d):
    print("    %s %s" % (label, d["layer"]), flush=True)
    print("        blob %s shape %s: ONNX %s (%s) maxRel %s meanRel %s%s" % (
        d["blob"], d["shape"], d["onnx"], d["how"], fmt(d["maxRel"]), fmt(d.get("meanRel")),
        "" if d.get("sameShape", True) else ", different shape"), flush=True)
    nb = d.get("onnxNeighbours")
    if nb:
        print("        ONNX producer: %s" % nb["producer"], flush=True)
        print("        ONNX consumers: %s" % (", ".join(nb["consumers"]) or "-"), flush=True)
    for i in d["inputs"]:
        print("        in  %s shape %s from %s = ONNX %s (%s) maxRel %s" % (
            i["blob"], i["shape"], i["producer"], i["onnx"], i["how"], fmt(i["maxRel"])), flush=True)
    print("        ncnn consumers: %s" % (", ".join(d["consumers"]) or "-"), flush=True)
    for text in d["onnxReadersOfInputs"][:REPORT_FIRST]:
        print("        ONNX reads the inputs: %s" % text, flush=True)


def print_mode(mode, r):
    if "error" in r:
        print("  %s: FAILED %s" % (mode, r["error"]), flush=True)
        return
    if r.get("outputsOnly"):
        print("  %s outputs only (tolerance %.0e): %s: %s" % (
            mode, r["tolerance"], ", ".join("%s %s" % (b, fmt(s["maxRel"])) for b, s in r["outputs"].items()),
            "pass" if r["pass"] else "FAIL"), flush=True)
        return
    c = r["counts"]
    print("  %s (threshold %.0e): outputs %s; %d blobs, %d exceeding, %d unpaired, %d not extracted" % (
        mode, r["threshold"], ", ".join("%s %s" % (b, fmt(s["maxRel"])) for b, s in r["outputs"].items()),
        c["blobs"], c["exceeding"], c["unpaired"], c["extractErrors"]), flush=True)
    if r["firstExceeding"] is None:
        print("    no blob exceeds the threshold", flush=True)
    else:
        print_detail("FIRST EXCEEDING", r["firstExceeding"])
    if r["firstHarmful"] and r["firstHarmful"][0]["blob"] != (r["firstExceeding"] or {}).get("blob"):
        print_detail("FIRST HARMFUL  ", r["firstHarmful"][0])
    elif not r["firstHarmful"]:
        print("    no harmful divergence", flush=True)


def extractor(net, inputs, feeds, light):
    import ncnn

    in_names = bench.pnnx_order(list(net.input_names()), "in", len(inputs))
    ex = net.create_extractor()
    if hasattr(ex, "set_light_mode"):
        ex.set_light_mode(light)
    for name, inp in zip(in_names, inputs):
        arr = feeds[inp["name"]]
        if arr.ndim > 1:
            arr = arr[0]
        ex.input(name, ncnn.Mat(np.ascontiguousarray(arr, np.float32)).clone())
    return ex


class StreamedBlobs:
    """Blobs extracted on request and not kept; a failed extraction is recorded in errors."""

    def __init__(self, ex, errors):
        self.ex = ex
        self.errors = errors

    def get(self, blob):
        ret, mat = self.ex.extract(blob)
        if ret != 0:
            self.errors[blob] = "extract returned %d" % ret
            return None
        return np.array(mat)


def compare_outputs(ex, out_blobs, onnx_names, reference, tol, floor):
    outputs = {}
    for blob, name in zip(out_blobs, onnx_names):
        ret, mat = ex.extract(blob)
        if ret != 0:
            outputs[blob] = {"onnx": name, "error": "extract returned %d" % ret, "maxRel": float("inf")}
            continue
        got = np.array(mat)
        outputs[blob] = {"onnx": name, **blob_error(reference[name], got, floor), "shape": list(got.shape)}
    return {"outputsOnly": True, "tolerance": tol, "outputs": outputs,
            "pass": all(o["maxRel"] <= tol for o in outputs.values())}


def ncnn_mode_child(conn, mode, param, binf, threads, measure):
    try:
        net = diag.ncnn_net(param, binf, mode, threads)
        result = measure(net)
        net.clear()
        if mode != "cpu":
            import ncnn

            ncnn.destroy_gpu_instance()
        conn.send(result)
    except BaseException as exc:
        conn.send({"error": "%s: %s" % (type(exc).__name__, exc), "traceback": traceback.format_exc()})
    finally:
        conn.close()


def run_mode_forked(timeout, *args):
    # fork, not spawn: the child inherits the ORT tensors (memory maps and the matcher's samples)
    # instead of receiving them pickled, and a Vulkan driver crash takes down only that mode. The parent never touches ncnn, so no GPU instance
    # or OpenMP pool is copied into the child.
    ctx = multiprocessing.get_context("fork")
    recv, send = ctx.Pipe(duplex=False)
    proc = ctx.Process(target=ncnn_mode_child, args=(send,) + args)
    proc.start()
    send.close()
    result = None
    if recv.poll(timeout):
        try:
            result = recv.recv()
        except EOFError:
            result = None
    proc.join(10)
    if proc.is_alive():
        proc.kill()
        proc.join()
    if result is None:
        result = {"error": "the ncnn process died (exit %s) or timed out after %d s" % (proc.exitcode, timeout)}
    return result


def parse_shapes(items):
    shapes = {}
    for item in items or []:
        name, _, dims = item.rpartition("=")
        shapes[name or None] = [int(d) for d in dims.split(",")]
    return shapes


def image_input(path, height, width, linear):
    from PIL import Image

    img = np.asarray(Image.open(path).convert("RGB"), np.float32) / 255.0
    if linear:
        img = np.where(img <= 0.04045, img / 12.92, ((img + 0.055) / 1.055) ** 2.4).astype(np.float32)
    img = img[:height, :width]
    img = np.pad(img, ((0, height - img.shape[0]), (0, width - img.shape[1]), (0, 0)), mode="reflect")
    return np.ascontiguousarray(img.transpose(2, 0, 1))[None]


def make_feeds(inputs, shapes, size, seed, image, linear):
    rng = np.random.default_rng(seed)
    feeds, described = {}, {}
    image_used = image is None
    for k, inp in enumerate(inputs):
        shape = shapes.get(inp["name"]) or (shapes.get(None) if k == 0 else None) \
            or bench.feed_dims(inp["dims"], (size, size))
        if not image_used and len(shape) == 4 and shape[1] == 3:
            feeds[inp["name"]] = image_input(image, shape[2], shape[3], linear).astype(inp["dtype"])
            described[inp["name"]] = {"shape": shape, "source": str(image)}
            image_used = True
            continue
        feeds[inp["name"]] = rng.uniform(0.0, 1.0, shape).astype(inp["dtype"])
        described[inp["name"]] = {"shape": shape, "source": "seeded uniform [0,1) seed %d" % seed}
    if not image_used:
        raise RuntimeError("--image given but no input is a 3-channel 4D tensor")
    return feeds, described


def fetch_model(args, work):
    manifest = json.loads(args.manifest.read_text())
    entry = next((e for e in manifest["models"]
                  if bench.entry_id(e) == args.model or bench.entry_package(e) == args.model), None)
    if entry is None:
        raise RuntimeError("%s is not an id or package in %s" % (args.model, args.manifest))
    pkg = entry["packages"]["onnx"] if "packages" in entry else entry
    dl = convert.fresh_dir(work / "download", "dl-")
    ex = convert.fresh_dir(work / "download", "unpack-")
    archive = convert.download(pkg["url"], pkg["sha256"], pkg["size"], dl, args.cache_dir)
    files = {p.name: p for p in convert.unpack(archive, ex)}
    want = args.file or next(f for f in bench.entry_files(entry) if bench.is_model_file(f))
    if want not in files:
        raise RuntimeError("%s is not in the package (has %s)" % (want, ", ".join(sorted(files))))
    return files[want]


def convert_model(onnx_path, tiles, timeout, work):
    """pnnx on a copy whose name has '-' turned to '_', since pnnx writes its outputs under that name."""
    src = work / "src"
    src.mkdir(parents=True, exist_ok=True)
    local = src / onnx_path.name.replace("-", "_")
    shutil.copyfile(onnx_path, local)
    pnnx_dir = work / "pnnx"
    if pnnx_dir.exists():
        shutil.rmtree(pnnx_dir)
    pnnx_dir.mkdir(parents=True)
    pnnx = convert.find_pnnx(None)
    inputs = convert.graph_inputs(local)
    ok, info, files = convert.run_pnnx(pnnx, local, inputs, tiles, False, timeout, pnnx_dir)
    (work / "pnnx-info.json").write_text(json.dumps(info, indent=1, default=str))
    if not ok:
        raise RuntimeError("pnnx conversion failed: %s" % json.dumps(
            {k: info.get(k) for k in ("pnnxExit", "unsupportedOps", "logTail")}, default=str)[:4000])
    print("pnnx " + " ".join(info["command"]), flush=True)
    return files[0], files[1]


def pnnx_attributes(param):
    path = Path(str(param).replace(".ncnn.param", ".pnnx.param"))
    if not path.is_file():
        return None
    return [layer["name"] for layer in diag.parse_param(path) if layer["type"] == "pnnx.Attribute"]


def run(args):
    import onnx

    args.work.mkdir(parents=True, exist_ok=True)
    onnx_path = args.onnx.resolve() if args.onnx else fetch_model(args, args.work)
    freed = None
    if args.free_spatial:
        free_dir = args.work / "free"
        free_dir.mkdir(parents=True, exist_ok=True)
        freed = convert.free_spatial(onnx_path, free_dir / onnx_path.name)
        onnx_path = free_dir / onnx_path.name
        print("free spatial axes: %s were %s" % (onnx_path.name, freed), flush=True)
    tiles = [int(t) for t in args.tile_sizes.split(",")]
    if args.param:
        param, binf = args.param, args.bin or args.param.with_suffix(".bin")
    else:
        param, binf = convert_model(onnx_path, tiles, args.timeout, args.work)
    layers = diag.parse_param(param)
    findings = diag.lint(layers)

    inputs, outputs = bench.graph_io(onnx_path)
    feeds, described = make_feeds(inputs, parse_shapes(args.shape), args.size, args.seed, args.image, args.linear)
    report = {"onnx": str(onnx_path), "param": str(param), "inputs": described, "seed": args.seed,
              "absFloor": args.abs_floor, "freedSpatial": freed, "outputsOnly": args.outputs_only,
              "lightMode": not args.keep_ncnn_blobs, "lint": findings, "modes": {}}
    make_session = ort_session_factory(args.threads)
    spill = args.work / "ort-tensors"
    shutil.rmtree(spill, ignore_errors=True)

    if args.outputs_only:
        onnx_names = [o["name"] for o in outputs]
        sess = make_session(onnx_path.read_bytes())
        reference = {o.name: np.asarray(a) for o, a in zip(sess.get_outputs(), sess.run(None, feeds))}
        del sess
        print("ONNX %s: ORT outputs %s; ncnn %s: %d layers" % (
            onnx_path.name, {k: list(v.shape) for k, v in reference.items()}, param.name, len(layers)), flush=True)

        def measure_for(threshold):
            def measure(net):
                out_blobs = bench.pnnx_order(list(net.output_names()), "out", len(onnx_names))
                ex = extractor(net, inputs, feeds, True)
                return compare_outputs(ex, out_blobs, onnx_names, reference, args.output_tol, args.abs_floor)
            return measure
    else:
        attributes = pnnx_attributes(param)
        memory_named = [layer["name"] for layer in layers if layer["type"] == "MemoryData"]
        graph = OnnxGraph(onnx.load(str(onnx_path)))
        print("ONNX %s: %d nodes, %d float tensors exposed, %d untyped skipped; ncnn %s: %d layers" % (
            onnx_path.name, len(graph.nodes), len(graph.exposable), len(graph.untyped), param.name, len(layers)),
            flush=True)
        tensors, chunk = run_reference(graph, feeds, make_session, args.chunk, spill=spill)
        tensors.update(graph.initializers())
        tensors.update({k: np.asarray(v, np.float32) for k, v in feeds.items()})
        matcher = Matcher(tensors, graph.ids, args.abs_floor)
        report.update({"ortChunk": chunk, "exposed": len(graph.exposable), "untyped": graph.untyped,
                       "constantAnchors": {"memoryData": len(memory_named),
                                           "namedInOnnx": sum(1 for n in memory_named
                                                              if n in tensors or n.removesuffix(".data") in tensors),
                                           "pnnxAttributes": attributes}})

        def measure_for(threshold):
            def measure(net):
                errors = {}
                blobs = StreamedBlobs(extractor(net, inputs, feeds, not args.keep_ncnn_blobs), errors)
                return compare_mode(graph, tensors, matcher, layers, blobs, errors, threshold, args.abs_floor)
            return measure

    print("lint: %d finding(s)" % len(findings), flush=True)
    for f in findings:
        print("  %s: %s" % (f["layer"], f["line"]), flush=True)

    modes = [m for m in args.modes.split(",") if m]
    if any(m != "cpu" for m in modes):
        vk = bench.vulkan_state()
        report["vulkan"] = vk
        print("vulkan: %s" % json.dumps(vk), flush=True)
    failed = exceeded = False
    for mode in modes:
        threshold = args.threshold_vk if (mode != "cpu" and args.threshold_vk is not None) else args.threshold
        if mode != "cpu" and not report["vulkan"].get("available"):
            result = {"error": "no Vulkan device: %s" % report["vulkan"].get("why")}
        else:
            result = run_mode_forked(args.timeout, mode, param, binf, args.threads, measure_for(threshold))
        report["modes"][mode] = result
        failed = failed or "error" in result
        exceeded = exceeded or (args.outputs_only and not result.get("pass", True))
        print_mode(mode, result)
    out = args.work / "blob-compare-report.json"
    out.write_text(json.dumps(report, indent=1, default=str))
    print("wrote %s" % out, flush=True)
    shutil.rmtree(spill, ignore_errors=True)
    return 1 if failed else 3 if exceeded else 0


def self_test():
    """A tiny graph with a LayerNorm-style channel mean, run through the pairing with numpy-made blobs."""
    import onnx
    from onnx import TensorProto, helper, numpy_helper

    rng = np.random.default_rng(1)
    w = rng.standard_normal((4, 3, 3, 3)).astype(np.float32)
    s = np.full((1, 4, 1, 1), 0.5, np.float32)
    nodes = [helper.make_node("Conv", ["x", "w"], ["a"], pads=[1, 1, 1, 1]),
             helper.make_node("ReduceMean", ["a", "axes"], ["m"], keepdims=1),
             helper.make_node("Sub", ["a", "m"], ["c"]),
             helper.make_node("Mul", ["c", "s"], ["d"]),
             helper.make_node("Mul", ["c", "tiny"], ["e"]),
             helper.make_node("Add", ["d", "e"], ["y"]),
             helper.make_node("Reshape", ["y", "flat"], ["z"])]
    inits = [numpy_helper.from_array(w, "w"), numpy_helper.from_array(np.array([1], np.int64), "axes"),
             numpy_helper.from_array(s, "s"), numpy_helper.from_array(np.full((1, 1, 1, 1), 1e-9, np.float32), "tiny"),
             numpy_helper.from_array(np.array([1, 4, 64], np.int64), "flat")]
    g = helper.make_graph(nodes, "t", [helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, 3, 8, 8])],
                          [helper.make_tensor_value_info("z", TensorProto.FLOAT, [1, 4, 64])], inits)
    model = helper.make_model(g, opset_imports=[helper.make_opsetid("", 18)])
    onnx.checker.check_model(model)
    graph = OnnxGraph(model)
    assert graph.inputs == ["x"] and graph.outputs == ["z"], (graph.inputs, graph.outputs)
    assert [n for n, _ in graph.exposable] == ["a", "m", "c", "d", "e", "y"], graph.exposable

    x = rng.uniform(0, 1, (1, 3, 8, 8)).astype(np.float32)
    xp = np.pad(x, ((0, 0), (0, 0), (1, 1), (1, 1)))
    a = np.zeros((1, 4, 8, 8), np.float32)
    for o in range(4):
        for i in range(8):
            for j in range(8):
                a[0, o, i, j] = (xp[0, :, i:i + 3, j:j + 3] * w[o]).sum()
    m = a.mean(axis=1, keepdims=True)
    c = a - m
    d = c * s
    e = c * np.float32(1e-9)
    y = d + e
    ref = {"x": x, "a": a, "m": m, "c": c, "d": d, "e": e, "y": y, "z": y.reshape(1, 4, 64)}

    class FakeSession:
        def __init__(self, names, limit):
            if len(names) > limit:
                raise RuntimeError("too many outputs")
            self.names = names

        def get_outputs(self):
            return [type("O", (), {"name": n})() for n in self.names]

        def run(self, _, feeds):
            return [ref[n] for n in self.names]

    def factory(limit):
        def make(model_bytes):
            mm = onnx.ModelProto()
            mm.ParseFromString(model_bytes)
            return FakeSession([o.name for o in mm.graph.output], limit)
        return make

    tensors, chunk = run_reference(graph, {"x": x}, factory(4), min_chunk=1)
    assert chunk == 3 and set(tensors) == {"z", "a", "m", "c", "d", "e", "y"}, (chunk, sorted(tensors))
    tensors.update(graph.initializers())
    tensors["x"] = x

    param = """7767517
9 10
Input in0 0 1 in0
Convolution conv_0 1 1 in0 1 0=4 1=3
Split splitncnn_0 1 3 1 2 3 4
Reduction mean_0 1 1 2 5 0=3 1=0
BinaryOp sub_0 2 1 3 5 6 0=1
Split splitncnn_1 1 2 6 7 8
MemoryData s 0 1 9 0=1 1=1 2=4
BinaryOp mul_0 2 1 7 9 10 0=2
BinaryOp add_0 2 1 10 8 out0 0=0
"""
    tmp = Path(__import__("tempfile").mkdtemp(prefix="blob-compare-self-test-"))
    (tmp / "t.ncnn.param").write_text(param)
    layers = diag.parse_param(tmp / "t.ncnn.param")

    def blobs_from(mv, out_noise, out_nan=False):
        cc = a - mv
        out = (cc * s + cc * np.float32(1e-9))[0] + out_noise
        if out_nan:
            out[0, 0, 0] = np.nan
        return {"in0": x[0], "1": a[0], "2": a[0], "3": a[0], "4": a[0], "5": mv[0], "6": cc[0], "7": cc[0],
                "8": cc[0], "9": s[0], "10": (cc * s)[0], "out0": out.reshape(4, 64)}

    noise = (rng.standard_normal(y.shape[1:]) * 1e-7).astype(np.float32)
    good = blobs_from(m, noise)
    ids = graph.ids
    for floor, expect_first in ((DEFAULT_ABS_FLOOR, None), (1e-12, None)):
        r = compare_mode(graph, tensors, Matcher(tensors, ids, floor), layers, good, {}, DEFAULT_THRESHOLD, floor)
        assert r["firstExceeding"] is None, r["firstExceeding"]
        pairs = {row["blob"]: row["onnx"] for row in r["blobs"]}
        assert pairs["1"] == "a" and pairs["5"] == "m" and pairs["6"] == "c" and pairs["10"] == "d", pairs
        assert pairs["9"] == "s" and pairs["out0"] == "z" and pairs["8"] == "c", pairs
        assert r["outputs"]["out0"]["maxRel"] < 1e-5, r["outputs"]

    rel_tiny = blob_error(e, e + 1e-11, DEFAULT_ABS_FLOOR)["maxRel"]
    rel_tiny_unfloored = blob_error(e, e + 1e-11, 1e-12)["maxRel"]
    assert rel_tiny < 1e-6 and rel_tiny_unfloored > DEFAULT_THRESHOLD, (rel_tiny, rel_tiny_unfloored)

    wrong = blobs_from(a[:, :1], 0.0)
    r = compare_mode(graph, tensors, Matcher(tensors, ids, DEFAULT_ABS_FLOOR), layers, wrong, {}, DEFAULT_THRESHOLD,
                     DEFAULT_ABS_FLOOR)
    fe = r["firstExceeding"]
    assert fe is not None and fe["blob"] == "5" and fe["layer"].startswith("Reduction"), fe
    assert fe["onnx"] == "m" and fe["onnxNeighbours"]["producerOp"] == "ReduceMean", fe
    assert any(t.startswith("ReduceMean") for t in fe["onnxReadersOfInputs"]), fe["onnxReadersOfInputs"]
    assert r["firstHarmful"] and r["firstHarmful"][0]["blob"] == "5", r["firstHarmful"]

    nan = blobs_from(m, 0.0, out_nan=True)
    r = compare_mode(graph, tensors, Matcher(tensors, ids, DEFAULT_ABS_FLOOR), layers, nan, {}, DEFAULT_THRESHOLD,
                     DEFAULT_ABS_FLOOR)
    assert r["firstExceeding"]["blob"] == "out0" and r["firstExceeding"]["maxRel"] == float("inf"), r["firstExceeding"]

    spilled, spill_chunk = run_reference(graph, {"x": x}, factory(4), min_chunk=1, spill=tmp / "ort")
    assert spill_chunk == 3 and set(spilled) == set(ref) - {"x"}, (spill_chunk, sorted(spilled))
    assert all(isinstance(v, np.memmap) and np.array_equal(v, ref[k]) for k, v in spilled.items())

    class FakeExtractor:
        def __init__(self, blobs, broken):
            self.blobs, self.broken, self.calls = blobs, broken, []

        def extract(self, name):
            self.calls.append(name)
            if name in self.broken:
                return -100, None
            return 0, self.blobs[name]

    errors = {}
    fake = FakeExtractor(good, {"10"})
    r = compare_mode(graph, tensors, Matcher(tensors, ids, DEFAULT_ABS_FLOOR), layers, StreamedBlobs(fake, errors),
                     errors, DEFAULT_THRESHOLD, DEFAULT_ABS_FLOOR)
    assert fake.calls == [b for layer in layers for b in layer["outputs"]], fake.calls
    assert errors == {"10": "extract returned -100"} and r["counts"]["extractErrors"] == 1, (errors, r["counts"])
    assert r["firstExceeding"]["blob"] == "10" and r["outputs"]["out0"]["maxRel"] < 1e-5, r["firstExceeding"]

    z = {"z": y.reshape(1, 4, 64)}
    ok = compare_outputs(FakeExtractor(good, set()), ["out0"], ["z"], z, DEFAULT_OUTPUT_TOL, DEFAULT_ABS_FLOOR)
    assert ok["pass"] and ok["outputs"]["out0"]["onnx"] == "z", ok
    bad = compare_outputs(FakeExtractor(wrong, set()), ["out0"], ["z"], z, DEFAULT_OUTPUT_TOL, DEFAULT_ABS_FLOOR)
    assert not bad["pass"] and bad["outputs"]["out0"]["maxRel"] > DEFAULT_OUTPUT_TOL, bad
    gone = compare_outputs(FakeExtractor(good, {"out0"}), ["out0"], ["z"], z, DEFAULT_OUTPUT_TOL, DEFAULT_ABS_FLOOR)
    assert not gone["pass"] and "error" in gone["outputs"]["out0"], gone

    onnx.save(model, str(tmp / "fixed.onnx"))
    fixed = convert.free_spatial(tmp / "fixed.onnx", tmp / "free.onnx")
    assert fixed == {"x": [1, 3, 8, 8]}, fixed
    assert convert.graph_inputs(tmp / "free.onnx")[0]["dims"] == [1, 3, None, None]
    freed = onnx.load(str(tmp / "free.onnx"))
    assert [d.dim_value for d in freed.graph.output[0].type.tensor_type.shape.dim] == [1, 4, 64]

    shutil.rmtree(tmp)
    print("self-test passed")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--onnx", type=Path)
    ap.add_argument("--model", help="manifest id or package name, downloaded and checked by sha256")
    ap.add_argument("--file", help="the .onnx in the package; default the first one the manifest lists")
    ap.add_argument("--manifest", type=Path, default=convert.DEFAULT_MANIFEST)
    ap.add_argument("--cache-dir", type=Path)
    ap.add_argument("--param", type=Path, help="an existing conversion of the model, instead of running pnnx")
    ap.add_argument("--bin", type=Path)
    ap.add_argument("--tile-sizes", default="256,512", help="pnnx trace sizes, as convert-ncnn-models.py")
    ap.add_argument("--size", type=int, default=256, help="dynamic spatial axes of the compared input")
    ap.add_argument("--shape", action="append", help="[input=]d,d,... ; without a name, the first input")
    ap.add_argument("--image", type=Path)
    ap.add_argument("--linear", action="store_true", help="convert --image from sRGB to linear")
    ap.add_argument("--seed", type=int, default=bench.SEED)
    ap.add_argument("--modes", default="cpu,vk32")
    ap.add_argument("--threshold", type=float, default=DEFAULT_THRESHOLD)
    ap.add_argument("--threshold-vk", type=float, help="threshold for Vulkan modes; default --threshold")
    ap.add_argument("--abs-floor", type=float, default=DEFAULT_ABS_FLOOR)
    ap.add_argument("--chunk", type=int, help="extra ORT outputs per session; default %d, halved on an ORT error"
                    % DEFAULT_CHUNK)
    ap.add_argument("--threads", type=int)
    ap.add_argument("--timeout", type=int, default=1800, help="seconds, for pnnx and for each ncnn mode")
    ap.add_argument("--free-spatial", action="store_true",
                    help="treat a fixed-size model's height and width as dynamic, so --size applies")
    ap.add_argument("--outputs-only", action="store_true", help="compare only the graph outputs")
    ap.add_argument("--output-tol", type=float, default=DEFAULT_OUTPUT_TOL,
                    help="max rel an output may have with --outputs-only")
    ap.add_argument("--keep-ncnn-blobs", action="store_true", help="extractor light mode off")
    ap.add_argument("--work", type=Path, default=Path("ncnn-blob-compare"))
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if bool(args.onnx) == bool(args.model):
        ap.error("give exactly one of --onnx and --model")
    unknown = [m for m in args.modes.split(",") if m and m not in ("cpu", "vk32")]
    if unknown:
        ap.error("unknown modes %s (cpu, vk32)" % ",".join(unknown))
    if args.threads is None:
        args.threads = bench.physical_cores()
    try:
        return run(args)
    except Exception as exc:
        traceback.print_exc()
        print("setup failed: %s: %s" % (type(exc).__name__, exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Rewrite the upscale models' ONNX graphs so that pnnx can convert them for ncnn.

usage: python -I reexport-upscale.py --self-test [--ort]
       python -I reexport-upscale.py (realplksr | nafnet | bsrgan | package) --out <dir> --work <dir>
                                     [--manifest <ai_models.json>] [--cache-dir <dir>] [--ort]

realplksr:
  1. Fetch the upscale-realplksr package named by the manifest (sha256-checked) into a new directory
     under <work> and unpack it into another.
  2. In each of its ONNX files, find the residual's channel tile: the 4D input x [N, C, H, W]
     unsqueezed at axis 2, tiled by (1, 1, r, 1, 1) and reshaped to [N, C * r, H, W] before it is
     added to the last convolution and fed to DepthToSpace. Print that subgraph.
  3. Replace it with a rank-4 equivalent: Slice each input channel and Concat along the channel
     axis, every slice r times in a row ([x0] * r + [x1] * r + ...), which is the element order of
     the original Tile and Reshape (channel j of the result is input channel j // r; the self-test
     proves it). Remove the Unsqueeze, Tile and the dead shape arithmetic behind the Reshape.
  4. Check with strict onnx shape inference that no tensor above rank 4 (or of unknown rank)
     remains, rewrite each file a second time in the same process (a repeat check, not a cross-process one), and write the
     rewritten files with the package's other members to <out>/realplksr/.
  5. With --ort, run the original and the rewritten model on ORT CPU on a seeded random image and on
     the Tests/fixtures/moonray-texture.png crop, and fail above max rel DATA_MOVEMENT_REL: the
     rewrite only moves data, so anything above float rounding of the input is an error.
  Writes <out>/realplksr-report.json and exits non-zero if any check fails.

nafnet:
  Fetches denoise-nafnet the same way and rewrites every reduction whose axes pnnx 20261020 loses.
  pnnx writes a ReduceMean whose axes come as an input (opset 18 and later) as an ncnn Reduction
  with an empty axis list, so ncnn reduces over nothing; NAFNet's LayerNorm2d takes both of its
  channel means that way. Every Reduce* and Global*Pool node is listed in the report:
    ReduceMean / ReduceSum over axis 1 of a rank-4 tensor with keepdims=1 -> a 1x1 Conv to one
      channel with weights 1/C (or 1), no bias. A Convolution has no axis to lose. C is a power of
      two in NAFNet, so x/C is exact and only the summation order differs.
    ReduceMean over axes 2 and 3 of a rank-4 tensor with keepdims=1 -> GlobalAveragePool.
    GlobalAveragePool and GlobalMaxPool -> kept (pnnx writes them as global ncnn Pooling).
    Any other reduction -> not rewritten and the command fails, naming it.
  The graph's input and output names and shapes are unchanged. Checks ranks and determinism as
  realplksr does; with --ort, compares on ORT CPU against the original at max rel REDUCTION_REL
  when a reduction was rewritten (DATA_MOVEMENT_REL when none was). Each 1x1 Conv sums its C
  channels in a different order than ORT's ReduceMean, which moves the mean by a few float32 ulps;
  NAFNet chains 36 blocks of these, and the ulps carried through the residual path reach about
  1.4e-6 of the output's scale on the full model (seeded and crop), so a 1e-6 gate would reject
  an exact rewrite. 1e-5 is about 80 float32 ulps relative and still two orders of magnitude below
  the 1e-3 that marks a real divergence in ncnn-blob-compare.py.
  Each model's report entry records the gate it was held to ("gate": kind and maxRel).

bsrgan:
  Fetches upscale-bsrgan and runs the same checks on its x2 and x4 files without changing them (ORT is
  not run on a byte-identical file). BSRGAN x2 needs no ONNX change: the converter frees its spatial
  axes (NCNN_CONVERT).

package:
  Runs realplksr, bsrgan and nafnet, then writes <out>/reexport-manifest.json: every source manifest
  entry whose package passed, in the flat re-export manifest layout convert-ncnn-models.py reads (package, files in the
  source entry's order, url a file:// path to <out>/packages/<package>.dtmodel, sha256, size, and the
  licence and card fields copied), plus "ncnnConvert" ({"freeSpatial", "tileSizes"}) for the entries
  in NCNN_CONVERT, which convert-ncnn-models.py applies to that entry's files. <out>/package-report.json
  sums up the three runs. Exits non-zero if any of them failed; the manifest then holds the others.

Every command writes the rewritten files to <out>/<command>/ and the package, with the source's
member names in the source's order, fixed timestamps and permissions, to
<out>/packages/<package>.dtmodel, and writes it a second time in the same process to check the repeat is identical; running the
command twice and comparing the sha256s is the cross-process check.
--cache-dir keeps the downloaded source packages, keyed by sha256, between runs.

--self-test builds small models with the same Unsqueeze, Tile, shape-chain Reshape, Add and
DepthToSpace pattern for several channel counts and block sizes, rewrites them, and checks with a
numpy evaluator (and ORT with --ort) that the rewritten graph gives identical outputs and that the
DepthToSpace output is the nearest-neighbour upsampled input plus the feature term. It also builds
LayerNorm2d graphs as NAFNet exports them (axes as an input at opset 20, as an attribute at
opset 17) with a channel-attention pool and a spatial mean, rewrites them, and checks the outputs
against the originals at max rel DATA_MOVEMENT_REL on numpy (and ORT with --ort); tiny graphs stay
well inside it. Last, it builds the re-export manifest entries of the five models from
Engine/Ai/data/ai_models.json and checks their layout and copied fields.
"""

import argparse
import hashlib
import importlib.util
import json
import shutil
import stat
import sys
import tempfile
import zipfile
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
MANIFEST = REPO / "Engine" / "Ai" / "data" / "ai_models.json"
SEED = 805
DATA_MOVEMENT_REL = 1e-6
REDUCTION_REL = 1e-5
REALPLKSR_PACKAGE = "upscale-realplksr"
REWRITE_NOTE = "channel tile as a Concat of per-channel Slices, rank 4"
NAFNET_PACKAGE = "denoise-nafnet"
NAFNET_REWRITE_NOTE = "channel means as 1x1 convolutions, spatial means as GlobalAveragePool"
REDUCE_OPS = ("ReduceMean", "ReduceSum", "ReduceSumSquare", "ReduceMax", "ReduceMin", "ReduceProd",
              "ReduceL1", "ReduceL2", "ReduceLogSum", "ReduceLogSumExp")
GLOBAL_POOLS = ("GlobalAveragePool", "GlobalMaxPool")
BSRGAN_PACKAGE = "upscale-bsrgan"
PACKAGE_COMMANDS = (("realplksr", REALPLKSR_PACKAGE), ("bsrgan", BSRGAN_PACKAGE), ("nafnet", NAFNET_PACKAGE))
FLAT_PACKAGE_KEYS = ("package", "files", "url", "sha256", "size")
# pnnx needs about 50 GB to trace BSRGAN x2 at its exported 512x512; the graph is convolutions plus a
# Resize by scales, so the converter clears its spatial axes and traces it at 64 and 128 (22.5 GB).
NCNN_CONVERT = {"upscale-bsrgan-x2": {"freeSpatial": True, "tileSizes": [64, 128]}}


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


convert = load_file_module("convert_ncnn_models", HERE / "convert-ncnn-models.py")
bench = load_file_module("bench_inference", HERE / "bench-inference.py")
rank4 = load_file_module("reexport_rank4", HERE / "reexport" / "rank4.py")


def attrs(node):
    return {a.name: helper.get_attribute_value(a) for a in node.attribute}


def text_attr(value):
    return value.decode() if isinstance(value, bytes) else value


def op_constant(node, _inputs):
    a = attrs(node)
    if "value" in a:
        return [numpy_helper.to_array(a["value"])]
    if "value_ints" in a:
        return [np.array(a["value_ints"], np.int64)]
    if "value_int" in a:
        return [np.array(a["value_int"], np.int64)]
    if "value_floats" in a:
        return [np.array(a["value_floats"], np.float32)]
    if "value_float" in a:
        return [np.array(a["value_float"], np.float32)]
    raise ValueError("unsupported Constant form in %s" % node.name)


def op_unsqueeze(node, inputs):
    x = inputs[0]
    axes = inputs[1] if len(inputs) > 1 else attrs(node)["axes"]
    rank = x.ndim + len(axes)
    for axis in sorted(int(a) % rank for a in axes):
        x = np.expand_dims(x, axis)
    return [x]


def op_shape(node, inputs):
    a = attrs(node)
    dims = list(inputs[0].shape)[a.get("start", 0):a.get("end", None)]
    return [np.array(dims, np.int64)]


def op_slice(node, inputs):
    x, starts, ends = inputs[0], inputs[1], inputs[2]
    axes = inputs[3] if len(inputs) > 3 and inputs[3] is not None else range(len(starts))
    steps = inputs[4] if len(inputs) > 4 and inputs[4] is not None else [1] * len(starts)
    index = [slice(None)] * x.ndim
    for s, e, a, st in zip(starts, ends, axes, steps):
        index[int(a) % x.ndim] = slice(int(s), int(e), int(st))
    return [x[tuple(index)]]


def reshape_target(in_shape, target, allowzero=0):
    out = [int(in_shape[i]) if (t == 0 and not allowzero) else int(t) for i, t in enumerate(target)]
    if out.count(-1) > 1:
        raise ValueError("reshape target %s has more than one -1" % list(target))
    if -1 in out:
        known = int(np.prod([d for d in out if d != -1]))
        out[out.index(-1)] = int(np.prod(in_shape)) // known
    if int(np.prod(out)) != int(np.prod(in_shape)):
        raise ValueError("cannot reshape %s to %s" % (list(in_shape), list(target)))
    return out


def op_reshape(node, inputs):
    return [inputs[0].reshape(reshape_target(inputs[0].shape, inputs[1], attrs(node).get("allowzero", 0)))]


def op_depth_to_space(node, inputs):
    x = inputs[0]
    a = attrs(node)
    bs, mode = a["blocksize"], text_attr(a.get("mode", "DCR"))
    n, c, h, w = x.shape
    oc = c // (bs * bs)
    if mode == "CRD":
        y = x.reshape(n, oc, bs, bs, h, w).transpose(0, 1, 4, 2, 5, 3)
    else:
        y = x.reshape(n, bs, bs, oc, h, w).transpose(0, 3, 4, 1, 5, 2)
    return [y.reshape(n, oc, h * bs, w * bs)]


def reduce_axes(node, inputs, rank):
    """Normalized axes of a Reduce* node, or None for all axes."""
    if len(inputs) > 1 and inputs[1] is not None:
        axes = [int(a) for a in np.ravel(inputs[1])]
    else:
        axes = attrs(node).get("axes")
    if not axes:
        return None
    return sorted(int(a) % rank for a in axes)


def op_reduce_mean(node, inputs):
    x = inputs[0]
    axes = reduce_axes(node, inputs, x.ndim)
    return [np.mean(x, axis=None if axes is None else tuple(axes), keepdims=bool(attrs(node).get("keepdims", 1)))]


def op_conv_1x1(node, inputs):
    w = inputs[1]
    if w.shape[2:] != (1, 1) or attrs(node).get("group", 1) != 1:
        raise ValueError("the numpy evaluator only has ungrouped 1x1 Conv, not %s" % node.name)
    y = np.einsum("oc,nchw->nohw", w[:, :, 0, 0], inputs[0])
    if len(inputs) > 2 and inputs[2] is not None:
        y = y + inputs[2][None, :, None, None]
    return [y.astype(inputs[0].dtype)]


OPS = {
    "Constant": op_constant,
    "Unsqueeze": op_unsqueeze,
    "Tile": lambda node, i: [np.tile(i[0], [int(r) for r in i[1]])],
    "Shape": op_shape,
    "Slice": op_slice,
    "Concat": lambda node, i: [np.concatenate(i, axis=attrs(node)["axis"])],
    "Reshape": op_reshape,
    "Add": lambda node, i: [i[0] + i[1]],
    "Sub": lambda node, i: [i[0] - i[1]],
    "Mul": lambda node, i: [i[0] * i[1]],
    "Div": lambda node, i: [i[0] / i[1]],
    "Pow": lambda node, i: [np.power(i[0], i[1]).astype(i[0].dtype)],
    "Sqrt": lambda node, i: [np.sqrt(i[0])],
    "ReduceMean": op_reduce_mean,
    "GlobalAveragePool": lambda node, i: [np.mean(i[0], axis=(2, 3), keepdims=True)],
    "Conv": op_conv_1x1,
    "DepthToSpace": op_depth_to_space,
}


def run_numpy(model, feeds):
    """Evaluates a graph made of the ops in OPS, in node order."""
    values = {t.name: numpy_helper.to_array(t) for t in model.graph.initializer}
    values.update(feeds)
    for node in model.graph.node:
        if node.op_type not in OPS:
            raise ValueError("the numpy evaluator has no %s" % node.op_type)
        ins = [values[n] if n else None for n in node.input]
        for name, value in zip(node.output, OPS[node.op_type](node, ins)):
            values[name] = value
    return [values[o.name] for o in model.graph.output]


class Graph:
    """Producers, consumers, constants and inferred static shapes of one model."""

    def __init__(self, model):
        self.model = model
        self.nodes = list(model.graph.node)
        self.producer = {o: n for n in self.nodes for o in n.output if o}
        self.consumers = {}
        for n in self.nodes:
            for i in n.input:
                self.consumers.setdefault(i, []).append(n)
        self.inits = {t.name: t for t in model.graph.initializer}
        inferred = onnx.shape_inference.infer_shapes(model)
        self.shapes, self.types = {}, {}
        for vi in (list(inferred.graph.input) + list(inferred.graph.value_info) + list(inferred.graph.output)):
            tt = vi.type.tensor_type
            self.types[vi.name] = tt.elem_type
            if tt.HasField("shape"):
                self.shapes[vi.name] = [d.dim_value if d.HasField("dim_value") else None for d in tt.shape.dim]
        self.graph_outputs = {o.name for o in model.graph.output}

    def static_shape(self, name):
        shape = self.shapes.get(name)
        if shape is None or any(d is None for d in shape):
            raise ValueError("%s has no static shape (%s)" % (name, shape))
        return shape

    def value(self, name):
        """The value of a tensor computable from constants and static shapes alone."""
        if name in self.inits:
            return numpy_helper.to_array(self.inits[name])
        node = self.producer.get(name)
        if node is None:
            raise ValueError("%s is a graph input, not a constant" % name)
        if node.op_type == "Shape":
            return op_shape(node, [np.empty(self.static_shape(node.input[0]), np.uint8)])[0]
        if node.op_type not in OPS:
            raise ValueError("cannot fold %s (%s)" % (name, node.op_type))
        ins = [self.value(i) if i else None for i in node.input]
        return OPS[node.op_type](node, ins)[list(node.output).index(name)]

    def ancestors_until(self, name, stop):
        """Nodes producing name, walking back until a tensor in stop or a graph input."""
        seen, order, todo = set(), [], [name]
        while todo:
            t = todo.pop()
            node = self.producer.get(t)
            if node is None or t in stop or id(node) in seen:
                continue
            seen.add(id(node))
            order.append(node)
            todo.extend(i for i in node.input if i)
        return [n for n in self.nodes if id(n) in seen]


def find_channel_tiles(model):
    """Every Unsqueeze(axis 2) -> Tile(1, 1, r, 1, 1) -> Reshape([N, C * r, H, W]) of a 4D tensor."""
    g = Graph(model)
    sites = []
    for tile in (n for n in g.nodes if n.op_type == "Tile"):
        unsq = g.producer.get(tile.input[0])
        if unsq is None or unsq.op_type != "Unsqueeze":
            raise ValueError("%s: input is not an Unsqueeze" % tile.name)
        axes = g.value(unsq.input[1]) if len(unsq.input) > 1 else attrs(unsq)["axes"]
        if [int(a) for a in np.ravel(axes)] != [2]:
            raise ValueError("%s: unsqueeze axes %s, want [2]" % (unsq.name, list(np.ravel(axes))))
        if [n.name for n in g.consumers.get(unsq.output[0], [])] != [tile.name]:
            raise ValueError("%s: output has consumers other than %s" % (unsq.name, tile.name))
        x = unsq.input[0]
        xshape = g.static_shape(x)
        if len(xshape) != 4:
            raise ValueError("%s: tiled tensor %s has rank %d" % (tile.name, x, len(xshape)))
        reps = [int(r) for r in g.value(tile.input[1])]
        if len(reps) != 5 or [reps[i] for i in (0, 1, 3, 4)] != [1, 1, 1, 1]:
            raise ValueError("%s: repeats %s, want (1, 1, r, 1, 1)" % (tile.name, reps))
        r = reps[2]
        tile_out = tile.output[0]
        users = g.consumers.get(tile_out, [])
        reshapes = [n for n in users if n.op_type == "Reshape" and n.input[0] == tile_out]
        others = [n for n in users if n not in reshapes and n.op_type != "Shape"]
        if len(reshapes) != 1 or others or tile_out in g.graph_outputs:
            raise ValueError("%s: output feeds %s, want one Reshape and Shapes" % (
                tile.name, [n.op_type for n in users]))
        reshape = reshapes[0]
        tiled_shape = [xshape[0], xshape[1], r, xshape[2], xshape[3]]
        target = [int(t) for t in g.value(reshape.input[1])]
        resolved = reshape_target(tiled_shape, target, attrs(reshape).get("allowzero", 0))
        want = [xshape[0], xshape[1] * r, xshape[2], xshape[3]]
        if resolved != want:
            raise ValueError("%s: reshapes %s to %s, want %s" % (reshape.name, tiled_shape, resolved, want))
        shape_chain = g.ancestors_until(reshape.input[1], {tile_out})
        downstream, frontier = [], [reshape.output[0]]
        for _ in range(3):
            nxt = []
            for t in frontier:
                for n in g.consumers.get(t, []):
                    downstream.append(n)
                    nxt.extend(n.output)
            frontier = nxt
        d2s = [n for n in downstream if n.op_type == "DepthToSpace"]
        sites.append({
            "x": x, "xShape": xshape, "repeats": reps, "r": r, "reshapeTarget": target,
            "unsqueeze": unsq.name, "tile": tile.name, "reshape": reshape.name, "output": reshape.output[0],
            "depthToSpace": [{"name": n.name, "blocksize": attrs(n)["blocksize"],
                              "mode": text_attr(attrs(n).get("mode", "DCR"))} for n in d2s],
            "subgraph": [describe_node(g, n) for n in [unsq, tile] + shape_chain + [reshape] + downstream],
        })
    return sites


def describe_node(g, node):
    consts = {}
    for i in node.input:
        try:
            v = g.value(i)
        except ValueError:
            continue
        if v.size <= 8:
            consts[i] = v.tolist()
    a = {k: (text_attr(v) if isinstance(v, bytes) else v) for k, v in attrs(node).items()
         if not isinstance(v, onnx.TensorProto)}
    return {"op": node.op_type, "name": node.name, "inputs": list(node.input), "outputs": list(node.output),
            "attrs": a, "constants": consts, "shapes": [g.shapes.get(o) for o in node.output]}


def print_site(label, site):
    print("%s: %s [%s] -> Unsqueeze(2) -> Tile %s -> Reshape %s -> %s" % (
        label, site["x"], ",".join(map(str, site["xShape"])), site["repeats"], site["reshapeTarget"], site["output"]))
    for d in site["subgraph"]:
        extra = " ".join("%s=%s" % kv for kv in sorted(d["attrs"].items()))
        print("  %-13s %-34s %s -> %s %s %s %s" % (d["op"], d["name"], d["inputs"], d["outputs"], d["shapes"],
                                                    d["constants"] or "", extra))


def unique_name(taken, base):
    name, k = base, 1
    while name in taken:
        name, k = "%s_%d" % (base, k), k + 1
    taken.add(name)
    return name


def channel_tile_nodes(site, taken):
    """Slices of each input channel, concatenated r at a time along axis 1: channel j is x[:, j // r]."""
    x, c, r = site["x"], site["xShape"][1], site["r"]
    base = site["tile"] + "_rank4"
    nodes, inits, parts = [], [], []
    for ch in range(c if c > 1 else 0):
        consts = {}
        for key, val in (("starts", ch), ("ends", ch + 1), ("axes", 1)):
            consts[key] = unique_name(taken, "%s/%s_%d" % (base, key, ch))
            inits.append(numpy_helper.from_array(np.array([val], np.int64), consts[key]))
        out = unique_name(taken, "%s/channel_%d" % (base, ch))
        nodes.append(helper.make_node("Slice", [x, consts["starts"], consts["ends"], consts["axes"]], [out],
                                      name=unique_name(taken, "%s/Slice_%d" % (base, ch))))
        parts.extend([out] * r)
    if c == 1:
        parts = [x] * r
    nodes.append(helper.make_node("Concat", parts, [site["output"]], name=unique_name(taken, base + "/Concat"),
                                  axis=1))
    return nodes, inits


def remove_dead(model):
    """Drops nodes none of whose outputs reach a graph output, then initializers nothing reads."""
    graph = model.graph
    live = {o.name for o in graph.output}
    keep = []
    for node in reversed(list(graph.node)):
        if any(o in live for o in node.output):
            keep.append(node)
            live.update(i for i in node.input if i)
    keep.reverse()
    removed = [n for n in graph.node if n not in keep]
    removed_desc = [(n.op_type, n.name) for n in removed]
    del graph.node[:]
    graph.node.extend(keep)
    inits = [t for t in graph.initializer if t.name in live]
    dropped_inits = len(graph.initializer) - len(inits)
    del graph.initializer[:]
    graph.initializer.extend(inits)
    produced = {o for n in keep for o in n.output}
    vis = [v for v in graph.value_info if v.name in produced]
    del graph.value_info[:]
    graph.value_info.extend(vis)
    return removed_desc, dropped_inits


def op_counts(model):
    counts = {}
    for n in model.graph.node:
        counts[n.op_type] = counts.get(n.op_type, 0) + 1
    return dict(sorted(counts.items()))


def rewrite_channel_tiles(data):
    """The serialized model with every channel tile replaced; returns (bytes, sites, report)."""
    model = onnx.load_from_string(data)
    sites = find_channel_tiles(model)
    if not sites:
        raise ValueError("no channel tile found")
    taken = {o for n in model.graph.node for o in list(n.output) + [n.name]}
    taken |= {t.name for t in model.graph.initializer} | {i.name for i in model.graph.input}
    by_reshape = {}
    for site in sites:
        by_reshape[site["reshape"]] = channel_tile_nodes(site, taken)
    new_nodes = []
    for node in model.graph.node:
        if node.op_type == "Reshape" and node.name in by_reshape:
            nodes, inits = by_reshape[node.name]
            new_nodes.extend(nodes)
            model.graph.initializer.extend(inits)
        else:
            new_nodes.append(node)
    before = op_counts(model)
    del model.graph.node[:]
    model.graph.node.extend(new_nodes)
    removed, dropped_inits = remove_dead(model)
    left = [n.op_type for n in model.graph.node if n.op_type in ("Tile", "Unsqueeze")]
    if left:
        raise ValueError("still in the graph after the rewrite: %s" % left)
    model.metadata_props.add(key="rewrite", value=REWRITE_NOTE)
    onnx.checker.check_model(model)
    report = {"opsBefore": before, "opsAfter": op_counts(model), "removedNodes": removed,
              "removedInitializers": dropped_inits}
    return model.SerializeToString(), sites, report


def classify_reduction(g, node):
    """(action, description) of one Reduce* or Global*Pool node; action is kept, conv,
    globalAveragePool or unhandled."""
    x = node.input[0]
    shape = g.shapes.get(x)
    d = {"op": node.op_type, "name": node.name, "input": x, "output": node.output[0], "inputShape": shape}
    if node.op_type in GLOBAL_POOLS:
        return "kept", d
    a = attrs(node)
    if len(node.input) > 1 and node.input[1]:
        d["axesFrom"] = "input"
        try:
            axes = [int(v) for v in np.ravel(g.value(node.input[1]))]
        except ValueError as exc:
            d["reason"] = "axes are not constant: %s" % exc
            return "unhandled", d
    else:
        d["axesFrom"] = "attribute"
        axes = [int(v) for v in a.get("axes", [])]
    keepdims = int(a.get("keepdims", 1))
    d.update(axes=axes, keepdims=keepdims)
    if shape is None or len(shape) != 4:
        d["reason"] = "input is not rank 4"
        return "unhandled", d
    if not axes or not keepdims:
        d["reason"] = "reduces over every axis" if not axes else "keepdims=0"
        return "unhandled", d
    norm = sorted(v % 4 for v in axes)
    if norm == [1] and node.op_type in ("ReduceMean", "ReduceSum"):
        if not isinstance(shape[1], int) or shape[1] <= 0:
            d["reason"] = "channel count is not static"
            return "unhandled", d
        if g.types.get(x) != TensorProto.FLOAT:
            d["reason"] = "input is not float32"
            return "unhandled", d
        d["channels"] = shape[1]
        return "conv", d
    if norm == [2, 3] and node.op_type == "ReduceMean":
        return "globalAveragePool", d
    d["reason"] = "no pnnx-safe form for %s over axes %s" % (node.op_type, norm)
    return "unhandled", d


def reduction_nodes(node, action, d, taken):
    """The replacement for one reduction, writing the same output tensor."""
    base = node.name or node.output[0]
    if action == "globalAveragePool":
        return [helper.make_node("GlobalAveragePool", [d["input"]], [d["output"]],
                                 name=unique_name(taken, base + "_global_pool"))], []
    c = d["channels"]
    scale = 1.0 / c if node.op_type == "ReduceMean" else 1.0
    weight = unique_name(taken, base + "_channel_weight")
    init = numpy_helper.from_array(np.full((1, c, 1, 1), scale, np.float32), weight)
    conv = helper.make_node("Conv", [d["input"], weight], [d["output"]], name=unique_name(taken, base + "_conv1x1"),
                            kernel_shape=[1, 1])
    return [conv], [init]


def rewrite_reductions(data):
    """The serialized model with every reduction pnnx mishandles rewritten; returns (bytes, sites, report)."""
    model = onnx.load_from_string(data)
    signature = [p.SerializeToString() for p in list(model.graph.input) + list(model.graph.output)]
    g = Graph(model)
    taken = {o for n in model.graph.node for o in list(n.output) + [n.name]}
    taken |= {t.name for t in model.graph.initializer} | {i.name for i in model.graph.input}
    sites, replace, unhandled = [], {}, []
    for node in g.nodes:
        if node.op_type not in REDUCE_OPS + GLOBAL_POOLS:
            continue
        action, d = classify_reduction(g, node)
        d["action"] = action
        sites.append(d)
        if action == "unhandled":
            unhandled.append("%s %s: %s" % (node.op_type, node.name, d["reason"]))
        elif action != "kept":
            replace[id(node)] = reduction_nodes(node, action, d, taken)
    if unhandled:
        raise ValueError("reductions with no rewrite: %s" % "; ".join(unhandled))
    if not replace:
        raise ValueError("no reduction to rewrite")
    before = op_counts(model)
    new_nodes = []
    for node in model.graph.node:
        if id(node) in replace:
            nodes, inits = replace[id(node)]
            new_nodes.extend(nodes)
            model.graph.initializer.extend(inits)
        else:
            new_nodes.append(node)
    del model.graph.node[:]
    model.graph.node.extend(new_nodes)
    removed, dropped_inits = remove_dead(model)
    if [p.SerializeToString() for p in list(model.graph.input) + list(model.graph.output)] != signature:
        raise ValueError("the rewrite changed the graph's inputs or outputs")
    model.metadata_props.add(key="rewrite", value=NAFNET_REWRITE_NOTE)
    onnx.checker.check_model(model)
    actions = {}
    for d in sites:
        actions[d["action"]] = actions.get(d["action"], 0) + 1
    report = {"opsBefore": before, "opsAfter": op_counts(model), "removedNodes": removed,
              "removedInitializers": dropped_inits, "reductions": dict(sorted(actions.items())),
              "channelCounts": sorted({d["channels"] for d in sites if "channels" in d})}
    return model.SerializeToString(), sites, report


def print_reductions(label, sites):
    groups = {}
    for d in sites:
        key = (d["action"], d["op"], d.get("axesFrom"), str(d.get("axes")), d.get("keepdims"), d.get("channels"))
        groups[key] = groups.get(key, 0) + 1
    for (action, op, src, axes, keep, c), n in sorted(groups.items(), key=lambda kv: [str(v) for v in kv[0]]):
        print("%s: %3d x %-17s axes %s (%s) keepdims %s C=%s -> %s" % (label, n, op, axes, src, keep, c, action))


def ranks(path):
    out = rank4.rank_check(path, strict=True)
    out["ok"] = not out["aboveRank4"] and not out["unknownRank"]
    return out


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def ort_compare(original, rewritten, seed, target_rel):
    import onnxruntime

    sa = onnxruntime.InferenceSession(str(original), providers=["CPUExecutionProvider"])
    sb = onnxruntime.InferenceSession(str(rewritten), providers=["CPUExecutionProvider"])
    ia, ib = sa.get_inputs()[0], sb.get_inputs()[0]
    sig = lambda s: [(o.name, list(o.shape)) for o in list(s.get_inputs()) + list(s.get_outputs())]
    if sig(sa) != sig(sb):
        return {"signatureMismatch": [sig(sa), sig(sb)], "ok": False}
    n, c, h, w = ia.shape
    rng = np.random.default_rng(seed)
    cases = {"seeded": rng.uniform(0.0, 1.0, (n, c, h, w)).astype(np.float32),
             "crop": bench.real_crop(h, w)[None].astype(np.float32)}
    out = {"signature": sig(sa), "ok": True}
    for name, img in cases.items():
        ra = sa.run(None, {ia.name: img})
        rb = sb.run(None, {ib.name: img})
        cmp = bench.compare(ra, rb)
        cmp["bitIdentical"] = all(np.array_equal(a, b) for a, b in zip(ra, rb))
        cmp["ok"] = cmp.get("maxRel", float("inf")) <= target_rel and not cmp.get("nonFinite")
        out[name] = cmp
        out["ok"] = out["ok"] and cmp["ok"]
    return out


def package_files(manifest, package):
    """(onnx package entry, file names) of every manifest model shipped in package."""
    entries = json.loads(Path(manifest).read_text())["models"]
    pkgs, names = [], []
    for e in entries:
        pkg = e.get("packages", {}).get("onnx", e)
        if pkg.get("package") == package:
            pkgs.append({k: pkg[k] for k in ("url", "sha256", "size")})
            names.extend(f for f in pkg.get("files", []) if f not in names)
    if not pkgs:
        raise SystemExit("no model in %s ships %s" % (manifest, package))
    if any(p != pkgs[0] for p in pkgs):
        raise SystemExit("models of %s disagree on url/sha256/size: %s" % (package, pkgs))
    return pkgs[0], names


def write_source_package(archive, files, path):
    """Zips files (by basename) under the archive's member names, in the archive's member order."""
    with zipfile.ZipFile(archive) as z:
        names = [i.filename for i in z.infolist() if not i.is_dir()]
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as raw, zipfile.ZipFile(raw, "w") as out:
        for name in names:
            info = zipfile.ZipInfo(name, date_time=convert.ZIP_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            with open(files[name.replace("\\", "/").split("/")[-1]], "rb") as src, \
                    out.open(info, "w", force_zip64=True) as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
    return names


def run_rewrite(args, command, package, rewrite, show, gate):
    out_dir = Path(args.out).resolve()
    work = Path(args.work).resolve()
    pkg, onnx_names = package_files(args.manifest, package)
    dl = convert.fresh_dir(work / "download", package + "-")
    archive = convert.download(pkg["url"], pkg["sha256"], pkg["size"], dl, getattr(args, "cache_dir", None))
    unpacked = convert.fresh_dir(work / "unpacked", package + "-")
    members = convert.unpack(archive, unpacked)
    files = {f.name: f for f in members}
    missing = [n for n in onnx_names if n not in files]
    if missing:
        raise SystemExit("no %s in %s" % (", ".join(missing), pkg["url"]))

    dest = out_dir / command
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    rep = {"package": package, "source": pkg, "sourceFiles": [f.name for f in members],
           "unpacked": str(unpacked), "models": {}, "failures": []}
    for f in members:
        if f.name not in onnx_names:
            shutil.copyfile(f, dest / f.name)
            continue
        data = f.read_bytes()
        new, sites, info = rewrite(data)
        show(f.name, sites)
        again = rewrite(data)[0]
        target = dest / f.name
        target.write_bytes(new)
        kind, target_rel = gate(sites)
        m = {"sourceSha256": sha256_bytes(data), "sha256": sha256_bytes(new), "size": len(new),
             "repeatIdentical": again == new, "sites": sites, "gate": {"kind": kind, "maxRel": target_rel}, **info}
        m["unchanged"] = new == data
        del data, again
        with tempfile.TemporaryDirectory(dir=work) as tmp:
            src_copy = Path(tmp) / f.name
            shutil.copyfile(f, src_copy)
            m["ranksBefore"] = rank4.rank_check(src_copy, strict=False)
        m["ranksAfter"] = ranks(target)
        if not m["repeatIdentical"]:
            rep["failures"].append("%s: two rewrites differ" % f.name)
        if not m["ranksAfter"]["ok"]:
            rep["failures"].append("%s: ranks after rewrite %s" % (f.name, m["ranksAfter"]))
        if args.ort and m["unchanged"]:
            m["ort"] = {"ok": True, "skipped": "the file is byte-identical to the original"}
        elif args.ort:
            m["ort"] = ort_compare(f, target, SEED, target_rel)
            if not m["ort"]["ok"]:
                rep["failures"].append("%s: ORT rewritten vs original above max rel %g (%s gate)" % (
                    f.name, target_rel, kind))
        rep["models"][f.name] = m
        print("%s: %s -> %s, removed %d nodes, ranks after %s, in-process repeat identical %s%s" % (
            f.name, m["sourceSha256"][:12], m["sha256"][:12], len(info["removedNodes"]),
            m["ranksAfter"], m["repeatIdentical"],
            "" if not args.ort else ", unchanged, ORT not run" if m["unchanged"] else
            ", ORT seeded maxRel %g crop maxRel %g (%s gate %g)" % (
                m["ort"].get("seeded", {}).get("maxRel", float("nan")),
                m["ort"].get("crop", {}).get("maxRel", float("nan")), kind, target_rel)))
    zip_path = out_dir / "packages" / (package + ".dtmodel")
    files = {p.name: p for p in dest.iterdir()}
    rep["packageMembers"] = write_source_package(archive, files, zip_path)
    rep["packageSha256"] = convert.sha256_file(zip_path)
    rep["packageSize"] = zip_path.stat().st_size
    again_path = zip_path.with_suffix(".repeat.tmp")
    write_source_package(archive, files, again_path)
    rep["packageRepeatIdentical"] = convert.sha256_file(again_path) == rep["packageSha256"]
    again_path.unlink()
    if not rep["packageRepeatIdentical"]:
        rep["failures"].append("%s: a second in-process packaging gave different bytes" % zip_path.name)
    rep["ok"] = not rep["failures"]
    (out_dir / ("%s-report.json" % command)).write_text(json.dumps(rep, indent=1, sort_keys=True) + "\n")
    for line in rep["failures"]:
        print("FAIL " + line)
    return 0 if rep["ok"] else 1


def cmd_realplksr(args):
    def show(name, sites):
        for k, site in enumerate(sites):
            print_site("%s site %d" % (name, k), site)

    return run_rewrite(args, "realplksr", REALPLKSR_PACKAGE, rewrite_channel_tiles, show,
                       lambda sites: ("data-movement", DATA_MOVEMENT_REL))


def reduction_gate(sites):
    if any(d["action"] != "kept" for d in sites):
        return "reduction", REDUCTION_REL
    return "data-movement", DATA_MOVEMENT_REL


def cmd_nafnet(args):
    return run_rewrite(args, "nafnet", NAFNET_PACKAGE, rewrite_reductions, print_reductions, reduction_gate)


def unchanged(data):
    return data, [], {"removedNodes": []}


def cmd_bsrgan(args):
    return run_rewrite(args, "bsrgan", BSRGAN_PACKAGE, unchanged, lambda name, sites: None,
                       lambda sites: ("data-movement", DATA_MOVEMENT_REL))


COMMANDS = {"realplksr": cmd_realplksr, "nafnet": cmd_nafnet, "bsrgan": cmd_bsrgan}


def reexport_entry(entry, package_path, digest, size):
    """The source manifest entry in the flat layout of a re-export manifest, its package at package_path."""
    onnx_pkg = entry.get("packages", {}).get("onnx", entry)
    flat = {"id": entry["id"], "task": entry["task"], "name": entry["name"], "package": onnx_pkg["package"],
            "files": list(onnx_pkg["files"]), "url": package_path.as_uri(), "sha256": digest, "size": size}
    for key, value in entry.items():
        if key not in flat and key not in FLAT_PACKAGE_KEYS and key != "packages":
            flat[key] = value
    if entry["id"] in NCNN_CONVERT:
        flat["ncnnConvert"] = dict(NCNN_CONVERT[entry["id"]])
    return flat


def cmd_package(args):
    out_dir = Path(args.out).resolve()
    source = json.loads(Path(args.manifest).read_text())
    summary = {"sourceManifest": str(args.manifest), "packages": {}, "failures": []}
    for command, package in PACKAGE_COMMANDS:
        print("== %s (%s)" % (package, command), flush=True)
        rep_path = out_dir / ("%s-report.json" % command)
        rep_path.unlink(missing_ok=True)
        error = None
        try:
            COMMANDS[command](args)
        except (Exception, SystemExit) as exc:
            error = "%s: %s" % (type(exc).__name__, str(exc)[:600])
            print("FAIL %s: %s" % (command, error), flush=True)
        rep = json.loads(rep_path.read_text()) if rep_path.is_file() else {"ok": False, "failures": [error or "no report"]}
        summary["packages"][package] = {
            "command": command, "ok": bool(rep.get("ok")) and error is None,
            "repeatIdentical": rep.get("packageRepeatIdentical"), "sha256": rep.get("packageSha256"),
            "size": rep.get("packageSize"), "members": rep.get("packageMembers", []),
            "unchangedFiles": sorted(n for n, m in rep.get("models", {}).items() if m.get("unchanged")),
            "failures": rep.get("failures", []) + ([error] if error else [])}
        summary["failures"] += ["%s: %s" % (package, f) for f in summary["packages"][package]["failures"]]

    entries = []
    for entry in source["models"]:
        package = entry.get("packages", {}).get("onnx", entry).get("package")
        result = summary["packages"].get(package)
        if result is None or not result["ok"]:
            continue
        flat = reexport_entry(entry, out_dir / "packages" / (package + ".dtmodel"), result["sha256"], result["size"])
        members = [m.replace("\\", "/").split("/")[-1] for m in result["members"]]
        missing = [f for f in flat["files"] if f not in members]
        if missing:
            summary["failures"].append("%s: %s not in %s.dtmodel" % (entry["id"], ", ".join(missing), package))
            continue
        entries.append(flat)
    # The source manifest is schema 3 (per-format packages); the converter and the bench read these flat
    # entries in the re-export manifest layout.
    manifest = {"schema": 2, "source": source.get("source"), "models": entries}
    (out_dir / "reexport-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    summary["models"] = [e["id"] for e in entries]
    summary["ok"] = not summary["failures"]
    (out_dir / "package-report.json").write_text(json.dumps(summary, indent=1, sort_keys=True) + "\n")
    print("reexport-manifest.json: %s" % ", ".join(summary["models"]))
    for line in summary["failures"]:
        print("FAIL " + line)
    return 0 if summary["ok"] else 1


def tiny_tile_model(c, r, bs, h, w):
    """input [1, C, H, W] and feat [1, C * r, H, W] through the exported pattern: Unsqueeze(2), Tile,
    a Reshape whose target comes from Shape, Slice and Concat of the tiled tensor, Add, DepthToSpace."""
    def const(name, values):
        return helper.make_node("Constant", [], [name], name=name + "_node",
                                value=numpy_helper.from_array(np.array(values, np.int64), name))
    nodes = [
        const("axes", [2]),
        helper.make_node("Unsqueeze", ["input", "axes"], ["unsq"], name="/Unsqueeze"),
        const("reps", [1, 1, r, 1, 1]),
        helper.make_node("Tile", ["unsq", "reps"], ["tiled"], name="/Tile"),
        helper.make_node("Shape", ["tiled"], ["shape"], name="/Shape"),
        const("s0", [0]), const("e0", [1]), const("a0", [0]),
        helper.make_node("Slice", ["shape", "s0", "e0", "a0"], ["lead"], name="/Slice"),
        const("s1", [3]), const("e1", [5]), const("a1", [0]),
        helper.make_node("Slice", ["shape", "s1", "e1", "a1"], ["tail"], name="/Slice_1"),
        const("minus1", [-1]),
        helper.make_node("Concat", ["lead", "minus1", "tail"], ["target"], name="/Concat", axis=0),
        helper.make_node("Reshape", ["tiled", "target"], ["flat"], name="/Reshape"),
        helper.make_node("Add", ["feat", "flat"], ["sum"], name="/Add"),
        helper.make_node("DepthToSpace", ["sum"], ["output"], name="/DepthToSpace", blocksize=bs, mode="CRD"),
    ]
    graph = helper.make_graph(
        nodes, "tile",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, c, h, w]),
         helper.make_tensor_value_info("feat", TensorProto.FLOAT, [1, c * r, h, w])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, c, h * bs, w * bs])])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 20)])
    model.ir_version = 9
    onnx.checker.check_model(model)
    return model


def ordering_proof(c, r, h, w):
    """Tile on the unsqueezed tensor then Reshape gives channel j = x[:, j // r] (repeat_interleave),
    which equals concatenating each channel slice r times in a row and not r copies of x."""
    x = np.arange(2 * c * h * w, dtype=np.float32).reshape(2, c, h, w)
    tiled = np.tile(x[:, :, None], (1, 1, r, 1, 1)).reshape(2, c * r, h, w)
    assert np.array_equal(tiled, np.repeat(x, r, axis=1))
    for j in range(c * r):
        assert np.array_equal(tiled[:, j], x[:, j // r])
    slices = np.concatenate([x[:, ch:ch + 1] for ch in range(c) for _ in range(r)], axis=1)
    assert np.array_equal(tiled, slices)
    if c > 1:
        assert not np.array_equal(tiled, np.concatenate([x] * r, axis=1))


def tiny_layernorm_model(c, h, w, opset):
    """LayerNorm2d as NAFNet exports it (two channel ReduceMeans), a channel-attention pool and 1x1
    Conv, and a mean over the spatial axes; axes are an input at opset 18 and later, else attributes."""
    rng = np.random.default_rng(SEED + c + opset)
    inits = [numpy_helper.from_array(rng.standard_normal((1, c, 1, 1)).astype(np.float32), "gamma"),
             numpy_helper.from_array(rng.standard_normal((1, c, 1, 1)).astype(np.float32), "beta"),
             numpy_helper.from_array(rng.standard_normal((c, c, 1, 1)).astype(np.float32) / c, "sca_w"),
             numpy_helper.from_array(rng.standard_normal((c,)).astype(np.float32), "sca_b"),
             numpy_helper.from_array(np.array(2.0, np.float32), "two"),
             numpy_helper.from_array(np.array(1e-6, np.float32), "eps")]
    nodes = []

    def mean(x, out, axes, name):
        if opset >= 18:
            nodes.append(helper.make_node("Constant", [], [name + "_axes"], name=name + "/Constant",
                                          value=numpy_helper.from_array(np.array(axes, np.int64), name + "_axes")))
            nodes.append(helper.make_node("ReduceMean", [x, name + "_axes"], [out], name=name, keepdims=1))
        else:
            nodes.append(helper.make_node("ReduceMean", [x], [out], name=name, axes=axes, keepdims=1))

    channel_axis = [1] if opset >= 18 else [-3]
    mean("input", "mu", channel_axis, "/norm1/ReduceMean")
    nodes += [helper.make_node("Sub", ["input", "mu"], ["d"], name="/norm1/Sub"),
              helper.make_node("Sub", ["input", "mu"], ["d2"], name="/norm1/Sub_1"),
              helper.make_node("Pow", ["d", "two"], ["sq"], name="/norm1/Pow")]
    mean("sq", "var", channel_axis, "/norm1/ReduceMean_1")
    nodes += [helper.make_node("Add", ["var", "eps"], ["ve"], name="/norm1/Add"),
              helper.make_node("Sqrt", ["ve"], ["sd"], name="/norm1/Sqrt"),
              helper.make_node("Div", ["d2", "sd"], ["nrm"], name="/norm1/Div"),
              helper.make_node("Mul", ["nrm", "gamma"], ["scaled"], name="/norm1/Mul"),
              helper.make_node("Add", ["scaled", "beta"], ["y"], name="/norm1/Add_1"),
              helper.make_node("GlobalAveragePool", ["y"], ["pooled"], name="/sca/GlobalAveragePool"),
              helper.make_node("Conv", ["pooled", "sca_w", "sca_b"], ["att"], name="/sca/Conv", kernel_shape=[1, 1]),
              helper.make_node("Mul", ["y", "att"], ["z"], name="/Mul")]
    mean("z", "smean", [2, 3] if opset >= 18 else [-1, -2], "/spatial/ReduceMean")
    nodes.append(helper.make_node("Add", ["z", "smean"], ["output"], name="/Add"))
    graph = helper.make_graph(nodes, "layernorm2d",
                              [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, c, h, w])],
                              [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, c, h, w])], inits)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", opset)])
    model.ir_version = 9
    onnx.checker.check_model(model)
    return model


def max_rel(ref, got):
    return float(np.max(np.abs(ref.astype(np.float64) - got)) / max(float(np.max(np.abs(ref))), 1e-12))


def reduction_self_test(args, tmp):
    for c, h, w, opset in ((32, 6, 5, 20), (64, 4, 4, 20), (3, 5, 7, 20), (16, 3, 4, 17)):
        model = tiny_layernorm_model(c, h, w, opset)
        data = model.SerializeToString()
        new, sites, rep = rewrite_reductions(data)
        assert new == rewrite_reductions(data)[0]
        assert rep["reductions"] == {"conv": 2, "globalAveragePool": 1, "kept": 1}, rep["reductions"]
        rewritten = onnx.load_from_string(new)
        ops = op_counts(rewritten)
        assert "ReduceMean" not in ops and "Constant" not in ops, ops
        assert ops["Conv"] == 3 and ops["GlobalAveragePool"] == 2, ops
        assert [i.name for i in rewritten.graph.input] == ["input"]
        assert [o.name for o in rewritten.graph.output] == ["output"]
        path = Path(tmp) / ("layernorm-%d-%d.onnx" % (c, opset))
        path.write_bytes(new)
        rk = ranks(path)
        assert rk["ok"], rk
        rng = np.random.default_rng(SEED + 7 * c)
        feeds = {"input": (5.0 + 3.0 * rng.standard_normal((1, c, h, w))).astype(np.float32)}
        ref = run_numpy(model, feeds)[0]
        got = run_numpy(rewritten, feeds)[0]
        rel = max_rel(ref, got)
        assert rel <= DATA_MOVEMENT_REL, rel
        line = "self-test LayerNorm2d C=%d opset %d %dx%d: numpy max rel %.3g, ranks ok" % (c, opset, h, w, rel)
        if args.ort:
            import onnxruntime

            orig_path = Path(tmp) / ("layernorm-orig-%d-%d.onnx" % (c, opset))
            orig_path.write_bytes(data)
            outs = [onnxruntime.InferenceSession(str(p), providers=["CPUExecutionProvider"]).run(None, feeds)[0]
                    for p in (orig_path, path)]
            ort_rel = max_rel(outs[0], outs[1])
            assert ort_rel <= DATA_MOVEMENT_REL, ort_rel
            assert max_rel(ref, outs[0]) <= 1e-5
            line += ", ORT max rel %.3g" % ort_rel
        print(line)
    bad =tiny_layernorm_model(8, 2, 2, 20)
    for node in bad.graph.node:
        if node.op_type == "ReduceMean":
            node.op_type = "ReduceMax"
    try:
        rewrite_reductions(bad.SerializeToString())
    except ValueError as exc:
        assert "ReduceMax" in str(exc), exc
    else:
        raise AssertionError("a channel ReduceMax was not refused")
    print("self-test: an unhandled reduction is refused")
    assert reduction_gate(sites) == ("reduction", REDUCTION_REL)
    assert reduction_gate([{"action": "kept"}]) == ("data-movement", DATA_MOVEMENT_REL)


def manifest_entry_self_test():
    entries = {e["id"]: e for e in json.loads(MANIFEST.read_text())["models"]}
    path = Path("/nonexistent/packages/upscale-bsrgan.dtmodel")
    for model_id in ("upscale-bsrgan-x2", "upscale-bsrgan-x4", "upscale-realplksr-x2", "upscale-realplksr-x4",
                     "denoise-nafnet"):
        source = entries[model_id]
        flat = reexport_entry(source, path, "0" * 64, 7)
        onnx_pkg = source["packages"]["onnx"]
        assert list(flat)[:8] == ["id", "task", "name"] + list(FLAT_PACKAGE_KEYS), list(flat)
        assert flat["files"] == onnx_pkg["files"] and flat["package"] == onnx_pkg["package"]
        assert flat["url"] == path.as_uri() and (flat["sha256"], flat["size"]) == ("0" * 64, 7)
        assert "packages" not in flat
        for key in ("weightsLicence", "trainingDataLicence", "osaid", "cardUrl", "default"):
            assert flat[key] == source[key], key
        assert flat.get("ncnnConvert") == NCNN_CONVERT.get(model_id)
        assert reexport_entry(flat, path, "0" * 64, 7) == flat
    print("self-test re-export manifest entries: flat layout, licences copied, BSRGAN x2 conversion options")


def cmd_self_test(args):
    with tempfile.TemporaryDirectory() as tmp:
        reduction_self_test(args, tmp)
        for c, r, bs, h, w in ((3, 4, 2, 5, 7), (3, 16, 4, 3, 4), (1, 4, 2, 4, 4), (2, 9, 3, 2, 3)):
            ordering_proof(c, r, h, w)
            model = tiny_tile_model(c, r, bs, h, w)
            data = model.SerializeToString()
            new, sites, _ = rewrite_channel_tiles(data)
            assert len(sites) == 1 and sites[0]["r"] == r, sites
            assert new == rewrite_channel_tiles(data)[0]
            path = Path(tmp) / ("tile-%d-%d.onnx" % (c, r))
            path.write_bytes(new)
            rk = ranks(path)
            assert rk["ok"], rk
            rewritten = onnx.load_from_string(new)
            gone = {"Tile", "Unsqueeze", "Shape", "Reshape"} & set(op_counts(rewritten))
            assert not gone, gone
            rng = np.random.default_rng(SEED + c * 100 + r)
            feeds = {"input": rng.standard_normal((1, c, h, w)).astype(np.float32),
                     "feat": rng.standard_normal((1, c * r, h, w)).astype(np.float32)}
            ref = run_numpy(model, feeds)[0]
            got = run_numpy(rewritten, feeds)[0]
            assert np.array_equal(ref, got)
            up = np.repeat(np.repeat(feeds["input"], bs, axis=2), bs, axis=3)
            feat_only = op_depth_to_space(rewritten.graph.node[-1], [feeds["feat"]])[0]
            assert np.allclose(ref, up + feat_only, rtol=0, atol=1e-6)
            line = "self-test C=%d r=%d bs=%d %dx%d: numpy identical, ranks ok" % (c, r, bs, h, w)
            if args.ort:
                import onnxruntime

                orig_path = Path(tmp) / ("orig-%d-%d.onnx" % (c, r))
                orig_path.write_bytes(data)
                outs = [onnxruntime.InferenceSession(str(p), providers=["CPUExecutionProvider"]).run(None, feeds)[0]
                        for p in (orig_path, path)]
                assert np.array_equal(outs[0], outs[1])
                assert np.array_equal(outs[0], ref)
                line += ", ORT identical to numpy"
            print(line)
    manifest_entry_self_test()
    print("self-test passed")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--self-test", action="store_true", help="check the rewrite on small synthetic models")
    ap.add_argument("--ort", action="store_true", help="also compare on ONNX Runtime CPU")
    sub = ap.add_subparsers(dest="command")
    for name, text in (("realplksr", "rewrite RealPLKSR x2/x4's 5D channel tile at rank 4"),
                       ("nafnet", "rewrite NAFNet's reductions into forms pnnx converts"),
                       ("bsrgan", "repackage BSRGAN x2/x4 unchanged"),
                       ("package", "all three, then reexport-manifest.json")):
        p = sub.add_parser(name, help=text)
        p.add_argument("--out", required=True)
        p.add_argument("--work", required=True)
        p.add_argument("--manifest", default=str(MANIFEST))
        p.add_argument("--cache-dir", type=Path, help="keeps verified downloads, keyed by sha256, between runs")
        p.add_argument("--ort", action="store_true", default=argparse.SUPPRESS)
    args = ap.parse_args()
    if args.self_test == bool(args.command):
        ap.error("give either --self-test or a command")
    if args.self_test:
        return cmd_self_test(args)
    return {**COMMANDS, "package": cmd_package}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())

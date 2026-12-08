#!/usr/bin/env python3
"""Export SEA-RAFT to ONNX and package it as optical-flow-searaft-m.dtmodel.

usage: export-flow-model.py --weights <spring-M.safetensors> --sea-raft <checkout>
                            [--out <dir>] [--unroll <K>[,<K>...]] [--verify]
       export-flow-model.py --check-control-flow <model.onnx|package.dtmodel>...
       export-flow-model.py --self-test

The model is SEA-RAFT (github.com/princeton-vl/SEA-RAFT, BSD-3-Clause) at
commit SEA_RAFT_COMMIT, variant Tartan-C-T-TSKH-spring540x960-M with the
config/eval/spring-M.json architecture. --weights is that variant's
model.safetensors (Hugging Face MemorySlices/Tartan-C-T-TSKH-spring540x960-M,
sha256 WEIGHTS_SHA256), and --sea-raft a checkout of the repository at the
pinned commit.

model.onnx takes
  image1, image2  float32 [1, 3, H, W], RGB 0..255, H and W multiples of 8
  iterations      float32 [1], the refinement iterations (rounded down, 0 or more)
and returns
  flow            float32 [1, 2, H, W], the displacement from image1 to image2
                  in pixels, x then y.

The network is exported as three traced pieces (the feature, context and
correlation encoder, one refinement step, and the convex upsampler), which are
joined into one graph with an ONNX Loop around the step, so the iteration count
is a run-time input rather than an unrolled constant.

--unroll 2,4,8 instead joins K copies of the step in sequence for each count K,
writes them as model_i<K>.onnx (inputs image1 and image2 only; the copies share
the step's weights, so a file grows by the step's constants per copy, not by its
weights) and packages them together. config.json lists each file's count under
attributes.model_i<K>.iterations. ncnn and OpenVINO cancel a run only between
graph nodes, and a Loop runs every iteration as one node, so the unrolled models
keep abort latency at one node.

Each unrolled model comes in two forms. model_i<K>.onnx, the one packaged and
the one ONNX Runtime and OpenVINO run, only drops the tensors above rank 4: the
four correlation volumes lose a rank-6 Reshape and Transpose that only move a
size-1 axis and build their shape from one-element constants, and the convex
upsampler's rank-7 softmax, unfold and ReduceSum become a rank-4 Softmax, Slices
of the padded flow, Mul and Add per neighbour and a DepthToSpace, with an
explicit constant mode on its Pad. Its lookup keeps sampling the correlation
volumes with a batch of H*W, which runs several times faster on the CPU.

model_i<K>.ncnn-source.onnx, written next to it and zipped into
optical-flow-searaft-m.ncnn-source.zip but not packaged, is what
convert-ncnn-models.py hands pnnx in place of model_i<K>.onnx (the manifest's
ncnnConvert names it per file). On top of the same rewrites it has no
reduction taking its axes as an input, no Expand to a computed shape, no Pad
without a mode, no Range, ConstantOfShape or Tile, no Resize of a constant and
no Reshape whose shape Concat has a constant part longer than one element (pnnx
keeps such a part as an operand and its batch-index pass then fails to parse
the shape). Each step's coordinate grid, a meshgrid Expanded to the flow's size,
stacked, Tiled over the batch and added to the flow, becomes a ramp per axis,
doubled up by Pad, Slice and Add from a line of ones (the flow cut to one row or
column, times 0 plus 1), added to its flow channel by broadcasting, and the two
channels concatenated. Each step's correlation lookup, which samples a 9x9
window from a volume holding one correlation map per pixel (a batch of H*W,
which ncnn has no form for, and H*W*H2*W2 floats: about 340 MB at level 0 for a
1024x576 frame), instead samples each pyramid level of the second image's
features once per window offset and takes the dot product with the first
image's features, one channel per offset in the order the lookup gave them.
The rewrite moves the same values, sums the nine neighbours in order and builds
the same sampling grids, so it can differ from the original only in summation
order.

The package is a zip laid out like a darktable-ai release asset, with fixed
timestamps, so with the same weights and the same torch and onnx versions
(TORCH_VERSION, ONNX_VERSION) a second run writes a byte-identical file; so is
the ncnn-source zip, without config.json. --verify runs the exported model with
ONNX Runtime on the CPU. It fails unless the flow matches SEA-RAFT's own
PyTorch forward on a 384x256 pair, at several iteration counts, and unless on a
1024x576 pair whose second image is the first shifted, the flow matches the
shift. With --unroll it instead fails unless each model_i<K>.onnx matches the
Loop model run with iterations=K at a largest difference of at most
STANDARD_MAX_REL of the reference's largest magnitude, and each ncnn source at
most UNROLL_MAX_REL, on a seeded 384x256 pair and on the shifted 1024x576 pair.
Either way it then fails if any graph or subgraph of an exported model holds a
Loop, If or Scan node, naming each one, so --verify without --unroll always
fails on the Loop. With --unroll it last fails if, after strict shape
inference, a model holds a tensor above rank 4 or of unknown rank, or an ncnn
source holds anything else pnnx or ncnn cannot convert (see
converter_problems). --check-control-flow runs only the control-flow check, on
.onnx files or on the .onnx members of packages, and needs only onnx.
--self-test runs both rewrites on a small graph built like the export's
correlation lookup, upsampler and coordinate grid and fails unless each result
passes its check and gives identical outputs under onnx's reference evaluator,
the alternate lookup's within LOOKUP_MAX_REL; it needs only onnx and numpy.

The export needs torch, safetensors, numpy, scipy (SEA-RAFT's utils import
it), huggingface_hub (its RAFT class derives from a hub mixin) and onnx;
--verify also needs onnxruntime. torchvision is not needed.
"""

import argparse
import hashlib
import io
import json
import os
import sys
import zipfile

SEA_RAFT_COMMIT = "9137517ba24e628442aec097d3afe71d03503b75"
WEIGHTS_SHA256 = "cb8cfbf14c5e0f6734b64add383708b7ff68cc6089a0007c67165d4761346102"
TORCH_VERSION = "2.15.0"
ONNX_VERSION = "1.23.2"
OPSET = 17
PACKAGE = "optical-flow-searaft-m"
MODEL_FILE = "model.onnx"
UNROLLED_FILE = "model_i%d.onnx"
NCNN_SOURCE_FILE = "model_i%d.ncnn-source.onnx"
NCNN_SOURCES = PACKAGE + ".ncnn-source.zip"
STANDARD_MAX_REL = 1e-5
# The alternate correlation lookup computes each window value as a sampled-feature
# dot product instead of sampling a precomputed volume, so float summation order
# differs and the gap grows over iterations. 1e-4 bounds that, far inside the
# node tolerance.
UNROLL_MAX_REL = 1e-4
LOOKUP_MAX_REL = 1e-6
CONTROL_FLOW_OPS = ("Loop", "If", "Scan")

# config/eval/spring-M.json, minus the training-only fields.
ARCH = {
    "use_var": True,
    "var_min": 0,
    "var_max": 10,
    "pretrain": "resnet34",
    "initial_dim": 64,
    "block_dims": [64, 128, 256],
    "radius": 4,
    "dim": 128,
    "num_blocks": 2,
    "iters": 4,
}

TRAINING_DATA_LICENCE = (
    "TartanAir: CC BY 4.0; Spring: CC BY 4.0; FlyingChairs: research use only, no commercial use; "
    "FlyingThings3D: research use (terms unconfirmed); MPI Sintel: research use (MPI PS:License 1.0, unconfirmed); "
    "KITTI 2015: CC BY-NC-SA 3.0; HD1K: terms unconfirmed"
)


def config_json(counts=None):
    if counts:
        description = ("SEA-RAFT optical flow, medium size, fine-tuned on Spring, one model per refinement "
                       "iteration count. Inputs image1, image2 (RGB 0..255); output flow in pixels.")
        attributes = {"multiple_of": 8}
        for count in counts:
            attributes[UNROLLED_FILE[:-len(".onnx")] % count] = {"iterations": count}
    else:
        description = ("SEA-RAFT optical flow, medium size, fine-tuned on Spring. "
                       "Inputs image1, image2 (RGB 0..255) and iterations; output flow in pixels.")
        attributes = {"multiple_of": 8, "default_iterations": ARCH["iters"]}
    return {
        "id": PACKAGE,
        "name": "SEA-RAFT M (Spring)",
        "description": description,
        "task": "optical-flow",
        "arch": "sea-raft",
        "backend": "onnx",
        "version": "2.0" if counts else "1.0",
        "tiling": False,
        "model_card": {
            "license": "BSD-3-Clause",
            "training_data_license": TRAINING_DATA_LICENCE,
            "source": "https://github.com/princeton-vl/SEA-RAFT/tree/" + SEA_RAFT_COMMIT,
            "weights": "https://huggingface.co/MemorySlices/Tartan-C-T-TSKH-spring540x960-M",
        },
        "attributes": attributes,
    }


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def load_model(weights, sea_raft):
    import torch
    from safetensors import safe_open
    from safetensors.torch import load_file

    sys.path.insert(0, os.path.join(sea_raft, "core"))
    import extractor
    import raft

    # The torchvision ImageNet initialisation is overwritten by the checkpoint, so skip its download.
    original = extractor.ResNetFPN._init_weights

    def no_pretrained(self, args):
        self.init_weight = False
        original(self, args)

    extractor.ResNetFPN._init_weights = no_pretrained
    model = raft.RAFT(argparse.Namespace(**ARCH))
    state = load_file(weights)
    # The checkpoint stores each downsample BatchNorm once, under its bn3 name, and maps the
    # downsample name to it in the metadata; restore those so the strict load finds every key.
    with safe_open(weights, "pt") as f:
        aliases = f.metadata() or {}
    for alias, stored in aliases.items():
        if stored in state:
            state[alias] = state[stored]
    model.load_state_dict(state, strict=True)
    model.eval()
    torch.set_grad_enabled(False)
    return model


def pieces(model):
    import torch
    import torch.nn as nn
    from corr import CorrBlock
    from utils.utils import coords_grid

    args = model.args

    class Encoder(nn.Module):
        def __init__(self):
            super().__init__()
            self.m = model

        def forward(self, image1, image2):
            m = self.m
            image1 = 2 * (image1 / 255.0) - 1.0
            image2 = 2 * (image2 / 255.0) - 1.0
            cnet = m.init_conv(m.cnet(torch.cat([image1, image2], dim=1)))
            net, context = torch.split(cnet, [args.dim, args.dim], dim=1)
            flow_8x = m.flow_head(net)[:, :2]
            corr = CorrBlock(m.fnet(image1), m.fnet(image2), args)
            return (net, context, flow_8x) + tuple(corr.corr_pyramid)

    class Step(nn.Module):
        def __init__(self):
            super().__init__()
            self.m = model

        def forward(self, net, context, flow_8x, corr0, corr1, corr2, corr3):
            m = self.m
            corr_fn = CorrBlock.__new__(CorrBlock)
            corr_fn.num_levels = args.corr_levels
            corr_fn.radius = args.corr_radius
            corr_fn.args = args
            corr_fn.corr_pyramid = [corr0, corr1, corr2, corr3]
            N, _, H, W = flow_8x.shape
            coords2 = coords_grid(N, H, W, device=flow_8x.device) + flow_8x
            corr = corr_fn(coords2)
            net = m.update_block(net, context, corr, flow_8x)
            flow_8x = flow_8x + m.flow_head(net)[:, :2]
            return net, flow_8x

    class Head(nn.Module):
        def __init__(self):
            super().__init__()
            self.m = model

        def forward(self, net, flow_8x):
            m = self.m
            weight = .25 * m.upsample_weight(net)
            info = torch.zeros_like(flow_8x)
            flow, _ = m.upsample_data(flow_8x, info, weight)
            return flow

    return Encoder().eval(), Step().eval(), Head().eval()


def export_piece(module, example, input_names, output_names, dynamic_axes):
    import onnx
    import torch

    buffer = io.BytesIO()
    torch.onnx.export(module, example, buffer, input_names=input_names, output_names=output_names,
                      dynamic_axes=dynamic_axes, opset_version=OPSET, do_constant_folding=True, dynamo=False)
    return onnx.load_from_string(buffer.getvalue())


def export_pieces(model):
    import torch

    encoder, step, head = pieces(model)
    # The correlation pyramid halves the 1/8-size map four times, so 128 is the smallest side it takes.
    h, w = 128, 192
    image = torch.rand(1, 3, h, w) * 255
    with torch.no_grad():
        enc_out = encoder(image, image)
    image_axes = {2: "height", 3: "width"}
    low_axes = {2: "h8", 3: "w8"}
    corr_names = ["corr%d" % i for i in range(4)]
    corr_axes = {name: {0: "hw8", 2: "ch%d" % i, 3: "cw%d" % i} for i, name in enumerate(corr_names)}

    def corr_dyn():
        return dict(corr_axes)

    enc = export_piece(encoder, (image, image), ["image1", "image2"], ["net", "context", "flow_8x"] + corr_names,
                       dict({"image1": image_axes, "image2": image_axes, "net": low_axes, "context": low_axes,
                             "flow_8x": low_axes}, **corr_dyn()))
    stp = export_piece(step, tuple(enc_out), ["net", "context", "flow_8x"] + corr_names, ["net_out", "flow_8x_out"],
                       dict({"net": low_axes, "context": low_axes, "flow_8x": low_axes, "net_out": low_axes,
                             "flow_8x_out": low_axes}, **corr_dyn()))
    hd = export_piece(head, (enc_out[0], enc_out[2]), ["net", "flow_8x"], ["flow"],
                      {"net": low_axes, "flow_8x": low_axes, "flow": image_axes})
    return enc, stp, hd


def rename_graph(graph, prefix, keep):
    """Prefix every value and node name in graph except the names in keep, which map to new names."""
    from onnx import AttributeProto

    def name(n):
        if n == "":
            return n
        if n in keep:
            return keep[n]
        return prefix + n

    for node in graph.node:
        for a in node.attribute:
            if a.type in (AttributeProto.GRAPH, AttributeProto.GRAPHS):
                sys.exit("%s: node %s holds a subgraph, which the joiner does not handle" % (prefix, node.name))
        node.name = prefix + node.name
        node.input[:] = [name(n) for n in node.input]
        node.output[:] = [name(n) for n in node.output]
    for init in graph.initializer:
        init.name = name(init.name)
    for value in list(graph.input) + list(graph.output):
        value.name = name(value.name)
    del graph.value_info[:]


def join(enc, stp, hd):
    import onnx
    from onnx import TensorProto, helper

    rename_graph(enc.graph, "enc/", {n: n for n in ["image1", "image2"]})
    enc_out = {o.name[len("enc/"):]: o.name for o in enc.graph.output}

    body_keep = {"net": "loop/net_in", "flow_8x": "loop/flow_in", "net_out": "loop/net_out",
                 "flow_8x_out": "loop/flow_out", "context": enc_out["context"]}
    for i in range(4):
        body_keep["corr%d" % i] = enc_out["corr%d" % i]
    rename_graph(stp.graph, "step/", body_keep)

    rename_graph(hd.graph, "head/", {"net": "loop/net_final", "flow_8x": "loop/flow_final", "flow": "flow"})

    float_low = lambda n, c: helper.make_tensor_value_info(n, TensorProto.FLOAT, [1, c, "h8", "w8"])
    body = helper.make_graph(
        list(stp.graph.node) + [helper.make_node("Identity", ["loop/cond_in"], ["loop/cond_out"], name="loop/cond")],
        "refine",
        [helper.make_tensor_value_info("loop/iter", TensorProto.INT64, []),
         helper.make_tensor_value_info("loop/cond_in", TensorProto.BOOL, []),
         float_low("loop/net_in", ARCH["dim"]), float_low("loop/flow_in", 2)],
        [helper.make_tensor_value_info("loop/cond_out", TensorProto.BOOL, []),
         float_low("loop/net_out", ARCH["dim"]), float_low("loop/flow_out", 2)])

    nodes = list(enc.graph.node)
    nodes += [
        helper.make_node("Constant", [], ["iters/zero"], name="iters/zero",
                         value=helper.make_tensor("iters/zero_v", TensorProto.FLOAT, [1], [0.0])),
        helper.make_node("Max", ["iterations", "iters/zero"], ["iters/nonneg"], name="iters/max"),
        helper.make_node("Floor", ["iters/nonneg"], ["iters/floor"], name="iters/floor"),
        helper.make_node("Cast", ["iters/floor"], ["iters/int"], name="iters/cast", to=TensorProto.INT64),
        helper.make_node("Constant", [], ["iters/scalar_shape"], name="iters/scalar_shape",
                         value=helper.make_tensor("iters/scalar_shape_v", TensorProto.INT64, [0], [])),
        helper.make_node("Reshape", ["iters/int", "iters/scalar_shape"], ["iters/count"], name="iters/reshape"),
        helper.make_node("Constant", [], ["iters/true"], name="iters/true",
                         value=helper.make_tensor("iters/true_v", TensorProto.BOOL, [], [True])),
        helper.make_node("Loop", ["iters/count", "iters/true", enc_out["net"], enc_out["flow_8x"]],
                         ["loop/net_final", "loop/flow_final"], name="loop", body=body),
    ]
    nodes += list(hd.graph.node)

    return finish(nodes, "sea_raft_m", [helper.make_tensor_value_info("iterations", TensorProto.FLOAT, [1])],
                  list(enc.graph.initializer) + list(stp.graph.initializer) + list(hd.graph.initializer))


def join_unrolled(enc, stp, hd, count, alternate=False):
    """The pieces as one graph with count copies of the step in sequence instead of a Loop, through
    converter_rewrite with alternate. Renames the pieces in place."""
    import onnx

    rename_graph(enc.graph, "enc/", {n: n for n in ["image1", "image2"]})
    enc_out = {o.name[len("enc/"):]: o.name for o in enc.graph.output}

    # Every copy maps the step's weights to the one set of names, so they are stored once.
    shared = {init.name: "step/" + init.name for init in stp.graph.initializer}
    step_bytes = stp.SerializeToString()
    nodes = list(enc.graph.node)
    initializers = None
    net, flow = enc_out["net"], enc_out["flow_8x"]
    for k in range(count):
        copy = onnx.load_from_string(step_bytes)
        prefix = "step%d/" % k
        keep = dict(shared)
        keep.update({"net": net, "flow_8x": flow, "context": enc_out["context"],
                     "net_out": prefix + "net_out", "flow_8x_out": prefix + "flow_out"})
        for i in range(4):
            keep["corr%d" % i] = enc_out["corr%d" % i]
        rename_graph(copy.graph, prefix, keep)
        nodes += list(copy.graph.node)
        if initializers is None:
            initializers = list(copy.graph.initializer)
        net, flow = prefix + "net_out", prefix + "flow_out"

    rename_graph(hd.graph, "head/", {"net": net, "flow_8x": flow, "flow": "flow"})
    nodes += list(hd.graph.node)
    return finish(nodes, "sea_raft_m_i%d" % count, [],
                  list(enc.graph.initializer) + initializers + list(hd.graph.initializer),
                  rewrite=lambda model: converter_rewrite(model, grids=count, alternate=alternate))


def finish(nodes, name, extra_inputs, initializers, rewrite=None):
    import onnx
    from onnx import TensorProto, helper

    image = lambda n: helper.make_tensor_value_info(n, TensorProto.FLOAT, [1, 3, "height", "width"])
    graph = helper.make_graph(
        nodes, name, [image("image1"), image("image2")] + extra_inputs,
        [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
        initializer=initializers)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)],
                              producer_name="Natron tools/ai/export-flow-model.py", producer_version="1")
    model.ir_version = 8
    model.doc_string = "SEA-RAFT M (Tartan-C-T-TSKH-spring540x960-M), BSD-3-Clause, commit " + SEA_RAFT_COMMIT
    if rewrite:
        rewrite(model)
    onnx.checker.check_model(model, full_check=True)
    return model.SerializeToString()


def attribute(node, name, default=None):
    from onnx import helper

    for a in node.attribute:
        if a.name == name:
            return helper.get_attribute_value(a)
    return default


class Surgery:
    """Producer, consumer, constant and rank lookups over a model's top-level graph, for rewrites that replace
    one node with a list of nodes and leave the nodes they bypass for prune()."""

    def __init__(self, model):
        self.model = model
        self.graph = model.graph
        self.infer()

    def infer(self, data_prop=False):
        """Takes ranks and dims from shape inference over the graph as it now stands."""
        import onnx

        inferred = onnx.shape_inference.infer_shapes(self.model, data_prop=data_prop)
        self.ranks, self.dims = {}, {}
        for value in list(inferred.graph.value_info) + list(inferred.graph.input) + list(inferred.graph.output):
            tensor = value.type.tensor_type
            self.ranks[value.name] = len(tensor.shape.dim) if tensor.HasField("shape") else None
            if tensor.HasField("shape"):
                self.dims[value.name] = [d.dim_value if d.HasField("dim_value") else None for d in tensor.shape.dim]
        for init in self.graph.initializer:
            self.ranks[init.name] = len(init.dims)
            self.dims[init.name] = list(init.dims)
        self.initializers = {init.name: init for init in self.graph.initializer}
        self.index()

    def index(self):
        self.producers, self.consumers = {}, {}
        for node in self.graph.node:
            for name in node.output:
                self.producers[name] = node
            for name in node.input:
                self.consumers.setdefault(name, []).append(node)

    def producer(self, name, op_type):
        node = self.producers.get(name)
        return node if node is not None and node.op_type == op_type else None

    def users(self, name):
        return self.consumers.get(name, [])

    def const(self, name):
        from onnx import numpy_helper

        if name in self.initializers:
            return numpy_helper.to_array(self.initializers[name])
        node = self.producer(name, "Constant")
        value = attribute(node, "value") if node is not None else None
        return None if value is None else numpy_helper.to_array(value)

    def ints(self, name):
        value = self.const(name)
        return None if value is None else [int(v) for v in value.ravel()]

    def shape_parts(self, name):
        """The entries of a shape tensor built by a Concat of one-element tensors: an int for each constant
        entry, the one-element tensor's name for each other entry."""
        concat = self.producer(name, "Concat")
        if concat is None:
            return self.ints(name)
        parts = []
        for part in concat.input:
            value = self.ints(part)
            if value is None:
                parts.append(part)
            elif len(value) == 1:
                parts.append(value[0])
            else:
                return None
        return parts

    def shape_dims(self, name, source):
        """The axes of source whose sizes multiply to the scalar or one-element tensor name, when name is
        Gather(Shape(source), axis), a Mul of such, or an Unsqueeze of either; None otherwise."""
        unsqueeze = self.producer(name, "Unsqueeze")
        if unsqueeze is not None:
            return self.shape_dims(unsqueeze.input[0], source)
        mul = self.producer(name, "Mul")
        if mul is not None:
            a, b = (self.shape_dims(n, source) for n in mul.input)
            return None if a is None or b is None else sorted(a + b)
        gather = self.producer(name, "Gather")
        if gather is None or attribute(gather, "axis", 0) != 0:
            return None
        shape = self.producer(gather.input[0], "Shape")
        index = self.ints(gather.input[1])
        if shape is None or shape.input[0] != source or attribute(shape, "start") is not None or not index:
            return None
        return index

    def size_entry(self, name):
        """Whether the one-element tensor name is Unsqueeze(Gather(Shape(x), k), [0]) for a constant scalar k,
        which pnnx turns into x.size(k)."""
        unsqueeze = self.producer(name, "Unsqueeze")
        gather = self.producer(unsqueeze.input[0], "Gather") if unsqueeze is not None else None
        if gather is None or self.ints(unsqueeze.input[1]) != [0] or attribute(gather, "axis", 0) != 0:
            return False
        shape = self.producer(gather.input[0], "Shape")
        index = self.const(gather.input[1])
        return (shape is not None and attribute(shape, "start") is None and attribute(shape, "end") is None and
                index is not None and index.ndim == 0)

    def scalar_value(self, name):
        """The int that the integer scalar or one-element tensor name always holds, from constants and the static
        dims of shape inference through Gather(Shape), Unsqueeze, Squeeze, integer Cast, Add, Sub, Mul and Div;
        None when it depends on a dynamic dim or another op."""
        from onnx import TensorProto

        value = self.const(name)
        if value is not None:
            return int(value.ravel()[0]) if value.size == 1 and value.dtype.kind in "iu" else None
        node = self.producers.get(name)
        if node is None:
            return None
        if node.op_type in ("Unsqueeze", "Squeeze"):
            return self.scalar_value(node.input[0])
        if node.op_type == "Cast":
            return self.scalar_value(node.input[0]) if attribute(node, "to") in (TensorProto.INT64,
                                                                                 TensorProto.INT32) else None
        if node.op_type == "Gather":
            shape = self.producer(node.input[0], "Shape")
            index = self.ints(node.input[1])
            dims = self.dims.get(shape.input[0]) if shape is not None else None
            if (dims is None or index is None or len(index) != 1 or attribute(node, "axis", 0) != 0 or
                    attribute(shape, "start") is not None or attribute(shape, "end") is not None or
                    not -len(dims) <= index[0] < len(dims)):
                return None
            dim = dims[index[0]]
            return dim if dim else None
        if node.op_type in ("Add", "Sub", "Mul", "Div"):
            a, b = (self.scalar_value(n) for n in node.input)
            if a is None or b is None or (node.op_type == "Div" and (b <= 0 or a < 0)):
                return None
            return {"Add": a + b, "Sub": a - b, "Mul": a * b, "Div": a // b if b else None}[node.op_type]
        return None

    def replace(self, old, new_nodes):
        """Puts new_nodes, which must produce old's outputs, where old was."""
        nodes = list(self.graph.node)
        at = next(i for i, node in enumerate(nodes) if list(node.output) == list(old.output))
        del self.graph.node[:]
        self.graph.node.extend(nodes[:at] + new_nodes + nodes[at + 1:])
        self.index()

    def toposort(self):
        """Orders the nodes so that each comes after the producers of its inputs, keeping the existing order
        wherever it already allows that."""
        import heapq

        nodes = list(self.graph.node)
        made_by = {name: i for i, node in enumerate(nodes) for name in node.output}
        waiting = [0] * len(nodes)
        users = [[] for _ in nodes]
        for i, node in enumerate(nodes):
            for p in {made_by[name] for name in node.input if name in made_by}:
                waiting[i] += 1
                users[p].append(i)
        ready = [i for i, count in enumerate(waiting) if count == 0]
        heapq.heapify(ready)
        order = []
        while ready:
            i = heapq.heappop(ready)
            order.append(i)
            for u in users[i]:
                waiting[u] -= 1
                if waiting[u] == 0:
                    heapq.heappush(ready, u)
        if len(order) != len(nodes):
            sys.exit("converter rewrite: the rewritten graph has a cycle")
        del self.graph.node[:]
        self.graph.node.extend(nodes[i] for i in order)
        self.index()

    def prune(self):
        """Drops the nodes and initializers no graph output depends on."""
        self.toposort()
        live = {o.name for o in self.graph.output}
        kept = []
        for node in reversed(list(self.graph.node)):
            if any(name in live for name in node.output):
                kept.append(node)
                live.update(node.input)
        del self.graph.node[:]
        self.graph.node.extend(reversed(kept))
        initializers = [init for init in self.graph.initializer if init.name in live]
        del self.graph.initializer[:]
        self.graph.initializer.extend(initializers)
        self.index()


def int_constant(name, values):
    import numpy as np
    from onnx import helper, numpy_helper

    return helper.make_node("Constant", [], [name], name=name,
                            value=numpy_helper.from_array(np.array(values, dtype=np.int64), name + "_v"))


def float_constant(name, values, dims):
    import numpy as np
    from onnx import helper, numpy_helper

    return helper.make_node("Constant", [], [name], name=name, value=numpy_helper.from_array(
        np.array(values, dtype=np.float32).reshape(dims), name + "_v"))


class Lines:
    """Float lines sized by one dim of a tensor, built without Range, ConstantOfShape, Expand or a computed Slice,
    none of which pnnx converts to ncnn. Each method returns (name, nodes), with no nodes when an earlier call made
    the same line; the caller puts the nodes in the graph and the Surgery's toposort orders them."""

    # Float32 holds every integer up to 2**24 exactly, and Cast(int64 -> float) of a larger index rounds, so a
    # count that stops at 2**24 is exact wherever the original values are.
    DOUBLINGS = 24

    def __init__(self):
        self.made = set()

    def take(self, name, build):
        if name in self.made:
            return name, []
        self.made.add(name)
        return name, build(name)

    def ones(self, source, axis, along):
        """Ones of shape [1, 1, 1, n] for along 3 or [1, 1, n, 1] for along 2, n = source.shape[axis] for a
        rank-4 source with a batch of 1 and axis 2 or 3: the source cut to its first element on the other two
        non-batch axes by constant Slices, moved by a Transpose when along is not axis, times 0 plus 1. pnnx
        keeps neither a Resize of a constant nor a size() it would need for the shape, and x * 0 + 1 is exactly
        1 for every finite x."""
        from onnx import helper

        def build(name):
            p = name + "/"
            cut = [a for a in (1, 2, 3) if a != axis]
            nodes = [int_constant(p + "starts", [0, 0]), int_constant(p + "ends", [1, 1]),
                     int_constant(p + "axes", cut),
                     helper.make_node("Slice", [source, p + "starts", p + "ends", p + "axes"], [p + "cut"],
                                      name=p + "cut")]
            line = p + "cut"
            if along != axis:
                perm = [0, 1, 2, 3]
                perm[axis], perm[along] = along, axis
                nodes.append(helper.make_node("Transpose", [line], [p + "moved"], name=p + "moved", perm=perm))
                line = p + "moved"
            return nodes + [float_constant(p + "zero", [0.0], []), float_constant(p + "one", [1.0], []),
                            helper.make_node("Mul", [line, p + "zero"], [p + "zeros"], name=p + "zeros"),
                            helper.make_node("Add", [p + "zeros", p + "one"], [name], name=name)]

        return self.take("lines/%s/ones%d_%d" % (source, axis, along), build)

    def ramp(self, source, axis, along):
        """0, 1, ..., n - 1 as floats along axis along, shaped as ones(). A prefix count of the ones by doubling:
        each round adds a copy shifted by 2**k, the shift being a constant Pad and a Slice with a constant negative
        end, so the ramp is a sum of ones and zeros and exact."""
        from onnx import helper

        def build(name):
            p = name + "/"
            total, nodes = self.ones(source, axis, along)
            nodes = nodes + [int_constant(p + "starts", [0]), int_constant(p + "axes", [along])]
            for k in range(self.DOUBLINGS):
                shift = 1 << k
                n = p + "d%d" % k
                pads = [0] * 8
                pads[along] = shift
                nodes += [int_constant(n + "_pads", pads), int_constant(n + "_ends", [-shift]),
                          helper.make_node("Pad", [total, n + "_pads"], [n + "_padded"], name=n + "_padded",
                                           mode="constant"),
                          helper.make_node("Slice", [n + "_padded", p + "starts", n + "_ends", p + "axes"],
                                           [n + "_shifted"], name=n + "_shifted"),
                          helper.make_node("Add", [total, n + "_shifted"], [n + "_count"], name=n + "_count")]
                total = n + "_count"
            return nodes + [float_constant(p + "one", [1.0], []),
                            helper.make_node("Sub", [total, p + "one"], [name], name=name)]

        return self.take("lines/%s/ramp%d_%d" % (source, axis, along), build)

    def length(self, source, axis):
        """[1, 1, 1, 1] holding source.shape[axis] as a float: a row of ones times a column of ones."""
        from onnx import helper

        def build(name):
            row, nodes = self.ones(source, axis, 3)
            column, more = self.ones(source, axis, 2)
            return nodes + more + [helper.make_node("MatMul", [row, column], [name], name=name)]

        return self.take(self.length_name(source, axis), build)

    @staticmethod
    def length_name(source, axis):
        return "lines/%s/length%d" % (source, axis)


def flatten_correlation(s):
    """Rewrites each correlation volume of CorrBlock.corr at rank 4. The export computes it as
      Reshape(m, [B, 1, H, W, H2, W2]) -> Transpose(0, 2, 3, 1, 4, 5) -> Div(scalar) -> Reshape([B*H*W, 1, H2, W2])
    with m = fmap1^T fmap2 as [B, 1, H*W, H2*W2]. The Transpose moves only the size-1 axis, so the data never moves
    and Div(m, scalar) -> Reshape([-1, 1, H2, W2]) gives the same tensor without the rank-6 intermediates."""
    from onnx import helper

    count = 0
    for div in [n for n in s.graph.node if n.op_type == "Div"]:
        transpose = s.producer(div.input[0], "Transpose")
        if transpose is None or attribute(transpose, "perm") != [0, 2, 3, 1, 4, 5]:
            continue
        reshape6 = s.producer(transpose.input[0], "Reshape")
        dims = s.shape_parts(reshape6.input[1]) if reshape6 is not None else None
        if dims is None or len(dims) != 6 or dims[1] != 1:
            continue
        if s.ranks.get(div.input[1]) != 0:
            continue
        if s.users(reshape6.output[0]) != [transpose] or s.users(transpose.output[0]) != [div]:
            continue
        others = [n for n in s.users(div.output[0]) if n.op_type != "Shape"]
        if len(others) != 1 or others[0].op_type != "Reshape" or others[0].input[0] != div.output[0]:
            continue
        reshape4 = others[0]
        out_dims = s.shape_parts(reshape4.input[1])
        if out_dims is None or len(out_dims) != 4:
            continue
        sources = [s.shape_dims(d, div.output[0]) if isinstance(d, str) else None for d in out_dims]
        if sources != [[0, 1, 2], [3], [4], [5]]:
            continue
        prefix = reshape4.name + "_rank4/"
        # One constant per entry: pnnx inlines only one-element constants into a shape list, and passes a longer
        # one as an argument that its ncnn pass then fails to parse as an int (stoi).
        new = [int_constant(prefix + "lead", [-1]), int_constant(prefix + "one", [1])]
        pieces = [prefix + "lead", prefix + "one"]
        for k, dim in ((4, dims[4]), (5, dims[5])):
            if isinstance(dim, int):
                new.append(int_constant(prefix + "dim%d" % k, [dim]))
                pieces.append(prefix + "dim%d" % k)
            else:
                pieces.append(dim)
        new += [
            helper.make_node("Div", [reshape6.input[0], div.input[1]], [prefix + "scaled"], name=prefix + "div"),
            helper.make_node("Concat", pieces, [prefix + "shape"], name=prefix + "shape", axis=0),
            helper.make_node("Reshape", [prefix + "scaled", prefix + "shape"], list(reshape4.output),
                             name=prefix + "reshape"),
        ]
        s.replace(reshape4, new)
        count += 1
    return count


def unfold_indices_ok(s, name):
    """Whether name is Unsqueeze(Range(0, n, 1), 0) + [[0], [1], [2]], the row or column indices of F.unfold
    with a 3x3 kernel."""
    add = s.producer(name, "Add")
    if add is None:
        return False
    for offsets, other in ((add.input[1], add.input[0]), (add.input[0], add.input[1])):
        if s.ints(offsets) == [0, 1, 2] and s.const(offsets).shape == (3, 1):
            unsqueeze = s.producer(other, "Unsqueeze")
            rng = s.producer(unsqueeze.input[0], "Range") if unsqueeze is not None else None
            return (rng is not None and s.ints(unsqueeze.input[1]) == [0] and s.ints(rng.input[0]) == [0]
                    and s.ints(rng.input[2]) == [1])
    return False


def rewrite_upsampler(s):
    """Rewrites RAFT's convex upsampling at rank 4. The export computes it as
      mask  = Softmax(Reshape(m, [N, 1, 9, f, f, H, W]), axis 2)          m: [N, 9*f*f, H, W]
      up    = Reshape(F.unfold(flow, 3x3, padding 1), [N, C, 9, 1, 1, H, W]), the unfold as Pad, two Gathers,
              Transpose and Reshape
      out   = Reshape(Transpose(ReduceSum(mask * up, axes [2]), (0, 1, 4, 2, 5, 3)), [N, C, f*H, f*W])
    with ranks up to 7 and a ReduceSum whose axes are an input. The rewrite keeps the channel order of m, k*f*f + s
    for neighbour k = 3*row + column and sub-pixel s, takes the softmax over k as axis 1 of [N, 9, f*f*H, W],
    reads each neighbour as a Slice of the padded flow, sums the nine products per flow channel in neighbour order
    with Mul and Add, and lays out the [N, C*f*f, H, W] sum with DepthToSpace in CRD order, which is the
    Transpose and Reshape above. The Pad is kept, with its mode written out."""
    from onnx import helper

    INT64_MAX = (1 << 63) - 1
    count = 0
    for softmax in [n for n in s.graph.node if n.op_type == "Softmax"]:
        if attribute(softmax, "axis") != 2:
            continue
        reshape = s.producer(softmax.input[0], "Reshape")
        dims = s.shape_parts(reshape.input[1]) if reshape is not None else None
        if dims is None or len(dims) != 7 or dims[1:3] != [1, 9] or not isinstance(dims[3], int) or dims[3] != dims[4]:
            continue
        factor = dims[3]
        mask = reshape.input[0]
        if s.ranks.get(mask) != 4 or len(s.users(softmax.output[0])) != 1:
            continue
        mul = s.users(softmax.output[0])[0]
        if mul.op_type != "Mul" or len(s.users(mul.output[0])) != 1:
            continue
        up = mul.input[1] if mul.input[0] == softmax.output[0] else mul.input[0]
        reduce = s.users(mul.output[0])[0]
        axes = s.ints(reduce.input[1]) if len(reduce.input) > 1 else attribute(reduce, "axes")
        if reduce.op_type != "ReduceSum" or axes != [2] or attribute(reduce, "keepdims", 1) != 0:
            continue
        users = s.users(reduce.output[0])
        if len(users) != 1 or users[0].op_type != "Transpose" or attribute(users[0], "perm") != [0, 1, 4, 2, 5, 3]:
            continue
        users = s.users(users[0].output[0])
        if len(users) != 1 or users[0].op_type != "Reshape":
            continue
        out = users[0]
        out_dims = s.shape_parts(out.input[1])
        up_reshape = s.producer(up, "Reshape")
        up_dims = s.shape_parts(up_reshape.input[1]) if up_reshape is not None else None
        if (out_dims is None or len(out_dims) != 4 or up_dims is None or len(up_dims) != 7 or
                not isinstance(up_dims[1], int) or up_dims[2:5] != [9, 1, 1] or out_dims[1] != up_dims[1]):
            continue
        channels = up_dims[1]
        flat = s.producer(up_reshape.input[0], "Reshape")
        swap = s.producer(flat.input[0], "Transpose") if flat is not None else None
        if swap is None or attribute(swap, "perm") != [0, 1, 2, 4, 3, 5]:
            continue
        columns = s.producer(swap.input[0], "Gather")
        rows = s.producer(columns.input[0], "Gather") if columns is not None else None
        pad = s.producer(rows.input[0], "Pad") if rows is not None else None
        if (pad is None or attribute(columns, "axis") != 4 or attribute(rows, "axis") != 2 or
                not unfold_indices_ok(s, columns.input[1]) or not unfold_indices_ok(s, rows.input[1])):
            continue
        if (s.ints(pad.input[1]) != [0, 0, 1, 1, 0, 0, 1, 1] or attribute(pad, "mode", b"constant") != b"constant" or
                (len(pad.input) > 2 and pad.input[2] and s.ints(pad.input[2]) != [0]) or
                s.ranks.get(pad.input[0]) != 4):
            continue
        # pnnx matches a Pad only when mode is written out, and the export leaves it at its default.
        if attribute(pad, "mode") is None:
            pad.attribute.append(helper.make_attribute("mode", "constant"))

        prefix = out.name + "_rank4/"
        area = factor * factor
        new = [int_constant(prefix + "grouped", [0, 9, -1, 0]), int_constant(prefix + "flat", [0, 9 * area, -1, 0]),
               helper.make_node("Reshape", [mask, prefix + "grouped"], [prefix + "logits"], name=prefix + "group"),
               helper.make_node("Softmax", [prefix + "logits"], [prefix + "weights"], name=prefix + "softmax", axis=1),
               helper.make_node("Reshape", [prefix + "weights", prefix + "flat"], [prefix + "mask"],
                                name=prefix + "ungroup")]

        def slice_node(name, source, starts, ends, axes):
            n = prefix + name
            return [int_constant(n + "_starts", starts), int_constant(n + "_ends", ends),
                    int_constant(n + "_axes", axes),
                    helper.make_node("Slice", [source, n + "_starts", n + "_ends", n + "_axes"], [n], name=n)]

        for k in range(9):
            new += slice_node("mask%d" % k, prefix + "mask", [k * area], [(k + 1) * area], [1])
        sums = []
        for c in range(channels):
            total = None
            for k in range(9):
                row, column = divmod(k, 3)
                end = lambda offset: offset - 2 if offset < 2 else INT64_MAX
                new += slice_node("up%d_%d" % (c, k), pad.output[0], [c, row, column], [c + 1, end(row), end(column)],
                                  [1, 2, 3])
                term = prefix + "term%d_%d" % (c, k)
                new.append(helper.make_node("Mul", [prefix + "mask%d" % k, prefix + "up%d_%d" % (c, k)], [term],
                                            name=term))
                if total is not None:
                    term_sum = prefix + "sum%d_%d" % (c, k)
                    new.append(helper.make_node("Add", [total, term], [term_sum], name=term_sum))
                    term = term_sum
                total = term
            sums.append(total)
        new += [helper.make_node("Concat", sums, [prefix + "sums"], name=prefix + "sums", axis=1),
                helper.make_node("DepthToSpace", [prefix + "sums"], list(out.output), name=prefix + "shuffle",
                                 blocksize=factor, mode="CRD")]
        s.replace(out, new)
        count += 1
    return count


def grid_line(s, expand, axis):
    """(Range node, name of Shape(line)) when expand is Expand(Reshape(line, shape), size) with
    line = Reshape(Range(0, n, 1), [-1]) and shape [n, 1] for axis 0 or [1, n] for axis 1 (one coordinate of
    torch.meshgrid); None otherwise."""
    reshape = s.producer(expand.input[0], "Reshape")
    parts = s.shape_parts(reshape.input[1]) if reshape is not None else None
    if parts is None or len(parts) != 2 or parts[1 - axis] != 1 or not isinstance(parts[axis], str):
        return None
    line = reshape.input[0]
    length = s.producer(parts[axis], "Shape")
    flat = s.producer(line, "Reshape")
    rng = s.producer(flat.input[0], "Range") if flat is not None else None
    if (length is None or length.input[0] != line or attribute(length, "start") is not None or
            attribute(length, "end") is not None or rng is None or s.ints(flat.input[1]) != [-1] or
            s.ints(rng.input[0]) != [0] or s.ints(rng.input[2]) != [1]):
        return None
    return rng, parts[axis]


def range_limit_dims(s, rng, source):
    from onnx import TensorProto

    limit = rng.input[1]
    cast = s.producer(limit, "Cast")
    if cast is not None and attribute(cast, "to") == TensorProto.INT64:
        limit = cast.input[0]
    return s.shape_dims(limit, source)


def rewrite_coords_grid(s, lines):
    """Rewrites coords_grid(N, H, W) + flow in each refinement step without Expand or Range. The export computes
    it as
      x, y  = Expand(Reshape(Range(0, W, 1), [1, W]), [H, W]), Expand(Reshape(Range(0, H, 1), [H, 1]), [H, W])
      grid  = Tile(Expand(Unsqueeze(Cast(Concat(x[None], y[None]), float), 0), ones(4)), [N, 1, 1, 1])
      out   = grid + flow                                                  flow: [N, 2, H, W]
    with Expands whose shape is computed and Ranges, neither of which pnnx converts. The rewrite adds a
    [1, 1, 1, W] float ramp from Lines to flow channel 0 and a [1, 1, H, 1] one to flow channel 1 and
    concatenates the two, letting the Add broadcast what the Expands and the Tile spelled out; every element is
    the same sum."""
    from onnx import TensorProto, helper, numpy_helper

    count = 0
    for tile in [n for n in s.graph.node if n.op_type == "Tile"]:
        users = s.users(tile.output[0])
        if len(users) != 1 or users[0].op_type != "Add":
            continue
        add = users[0]
        grid_first = add.input[0] == tile.output[0]
        flow = add.input[1] if grid_first else add.input[0]
        dims = s.dims.get(flow)
        if dims is None or len(dims) != 4 or dims[1] != 2:
            continue
        repeats = s.shape_parts(tile.input[1])
        if (repeats is None or len(repeats) != 4 or repeats[1:] != [1, 1, 1] or
                (repeats[0] != 1 and (not isinstance(repeats[0], str) or s.shape_dims(repeats[0], flow) != [0]))):
            continue
        expand = s.producer(tile.input[0], "Expand")
        if expand is None:
            continue
        ones = s.ints(expand.input[1])
        fill = s.producer(expand.input[1], "ConstantOfShape")
        if ones is None and fill is not None:
            value = attribute(fill, "value")
            ones = None if value is None else [int(v) for v in numpy_helper.to_array(value).ravel()]
        if ones is None or set(ones) != {1}:
            continue
        unsqueeze = s.producer(expand.input[0], "Unsqueeze")
        cast = s.producer(unsqueeze.input[0], "Cast") if unsqueeze is not None else None
        concat = s.producer(cast.input[0], "Concat") if cast is not None else None
        if (concat is None or s.ints(unsqueeze.input[1]) != [0] or attribute(cast, "to") != TensorProto.FLOAT or
                attribute(concat, "axis") != 0 or len(concat.input) != 2):
            continue
        matched = []
        for part, axis in zip(concat.input, (1, 0)):
            one = s.producer(part, "Unsqueeze")
            grid = s.producer(one.input[0], "Expand") if one is not None else None
            line = grid_line(s, grid, axis) if grid is not None and s.ints(one.input[1]) == [0] else None
            matched.append((grid, line))
        if any(line is None for _, line in matched):
            continue
        (x_grid, (x_range, x_length)), (y_grid, (y_range, y_length)) = matched
        if (x_grid.input[1] != y_grid.input[1] or s.shape_parts(x_grid.input[1]) != [y_length, x_length] or
                range_limit_dims(s, x_range, flow) != [3] or range_limit_dims(s, y_range, flow) != [2]):
            continue

        prefix = add.name + "_grid/"
        new = []
        sums = []
        for c, axis in enumerate((3, 2)):
            n = prefix + "c%d" % c
            coord, nodes = lines.ramp(flow, axis, axis)
            new += nodes + [
                int_constant(n + "_starts", [c]), int_constant(n + "_ends", [c + 1]), int_constant(n + "_axes", [1]),
                helper.make_node("Slice", [flow, n + "_starts", n + "_ends", n + "_axes"], [n + "_flow"],
                                 name=n + "_flow")]
            operands = [coord, n + "_flow"] if grid_first else [n + "_flow", coord]
            new.append(helper.make_node("Add", operands, [n + "_sum"], name=n + "_sum"))
            sums.append(n + "_sum")
        new.append(helper.make_node("Concat", sums, list(add.output), name=prefix + "concat", axis=1))
        s.replace(add, new)
        count += 1
    return count


def unsqueezed(s, name):
    """The scalar that name unsqueezes at axis 0, or name itself."""
    unsqueeze = s.producer(name, "Unsqueeze")
    return unsqueeze.input[0] if unsqueeze is not None and s.ints(unsqueeze.input[1]) == [0] else name


def leading_dim(s, name):
    """The scalar that gives the first dim of name when name is Reshape(x, [d, ...]), possibly followed by
    arithmetic with rank-0 constants; None otherwise."""
    node = s.producers.get(name)
    while node is not None and node.op_type in ("Add", "Sub", "Mul", "Div"):
        scalars = [n for n in node.input if s.const(n) is not None and s.const(n).ndim == 0]
        if len(scalars) != 1:
            return None
        node = s.producers.get(node.input[1] if node.input[0] == scalars[0] else node.input[0])
    if node is None or node.op_type != "Reshape":
        return None
    parts = s.shape_parts(node.input[1])
    return unsqueezed(s, parts[0]) if parts and isinstance(parts[0], str) else None


def drop_unit_fill(s):
    """Rewrites the window offsets of each step's correlation lookup without ConstantOfShape. The export computes
      delta = C * Reshape(ConstantOfShape([N, 1, H, W], 1.0), [N*H*W, 1, 1, 1])        C: [1, 9, 9, 2] constant
      out_i = Reshape(coords, [N*H*W, 1, 1, 2]) / r_i + delta
    where pnnx converts no ConstantOfShape to a computed shape. Times one, delta is C broadcast to N*H*W rows, and
    each out_i has N*H*W rows from its other operand, so out_i = Reshape(...) / r_i + C holds the same elements.
    Matches only when that other operand's row count is the same scalar as the one the ones were reshaped to."""
    import numpy as np
    from onnx import numpy_helper

    count = 0
    outputs = {o.name for o in s.graph.output}
    for mul in [n for n in s.graph.node if n.op_type == "Mul"]:
        for k in (0, 1):
            constant = s.const(mul.input[k])
            reshape = s.producer(mul.input[1 - k], "Reshape")
            fill = s.producer(reshape.input[0], "ConstantOfShape") if reshape is not None else None
            value = attribute(fill, "value") if fill is not None else None
            if (constant is None or constant.ndim != 4 or constant.shape[0] != 1 or value is None or
                    numpy_helper.to_array(value).dtype != np.float32 or
                    not np.all(numpy_helper.to_array(value) == 1.0)):
                continue
            parts = s.shape_parts(reshape.input[1])
            if parts is None or len(parts) != 4 or parts[1:] != [1, 1, 1] or not isinstance(parts[0], str):
                continue
            rows = unsqueezed(s, parts[0])
            adds = s.users(mul.output[0])
            if mul.output[0] in outputs or not adds or any(
                    add.op_type != "Add" or list(add.input).count(mul.output[0]) != 1 or
                    s.ranks.get(add.input[1] if add.input[0] == mul.output[0] else add.input[0]) != 4 or
                    leading_dim(s, add.input[1] if add.input[0] == mul.output[0] else add.input[0]) != rows
                    for add in adds):
                continue
            for add in adds:
                add.input[list(add.input).index(mul.output[0])] = mul.input[k]
            s.index()
            count += 1
            break
    return count


def rewrite_shape_divisors(s, lines):
    """Rewrites each x / Cast(t.shape[k] - 1, float) on a rank-4 x, the grid_sample normalisation of each step's
    correlation lookup, as x / (length - 1.0) with length from Lines. pnnx keeps t.size(k) inside the arithmetic
    and has no ncnn form for it. Both divisors are the same float for every size below 2**24."""
    from onnx import TensorProto, helper

    count = 0
    for div in [n for n in s.graph.node if n.op_type == "Div"]:
        cast = s.producer(div.input[1], "Cast")
        sub = s.producer(cast.input[0], "Sub") if cast is not None else None
        gather = s.producer(sub.input[0], "Gather") if sub is not None else None
        shape = s.producer(gather.input[0], "Shape") if gather is not None else None
        index = s.const(gather.input[1]) if gather is not None else None
        if (shape is None or attribute(cast, "to") != TensorProto.FLOAT or s.ints(sub.input[1]) != [1] or
                attribute(gather, "axis", 0) != 0 or attribute(shape, "start") is not None or
                attribute(shape, "end") is not None or index is None or index.ndim != 0 or
                s.ranks.get(div.input[0]) != 4 or s.ranks.get(shape.input[0]) is None):
            continue
        axis = int(index) % s.ranks[shape.input[0]]
        length, new = lines.length(shape.input[0], axis)
        n = div.name + "_divisor/"
        new = new + [float_constant(n + "one", [1.0], []),
                     helper.make_node("Sub", [length, n + "one"], [n + "value"], name=n + "value"),
                     helper.make_node("Div", [div.input[0], n + "value"], list(div.output), name=div.name)]
        s.replace(div, new)
        count += 1
    return count


def fold_reshape_shapes(s):
    """Writes each Reshape shape built by a Concat as constants and x.size(k) entries only. pnnx writes any other
    computed entry as a bare operand, which its ncnn pass parses as an int (stoi) and aborts on. An entry whose
    value shape inference fixes becomes that constant, and a single entry it does not fix becomes -1, which
    Reshape infers from the element count: the same value whenever the other entries are not zero. A shape left
    with no size entry becomes one constant. Leaves shapes with two such entries for the converter check."""
    import onnx

    count = 0
    for reshape in [n for n in s.graph.node if n.op_type == "Reshape"]:
        concat = s.producer(reshape.input[1], "Concat")
        if concat is None:
            continue
        entries, changed = [], False
        for part in concat.input:
            values = s.ints(part)
            known = s.scalar_value(part) if values is None else None
            if values is not None:
                entries += values
                changed = changed or len(values) != 1
            elif known is not None and known > 0:
                entries.append(known)
                changed = True
            else:
                entries.append(part)
        computed = [i for i, e in enumerate(entries) if isinstance(e, str) and not s.size_entry(e)]
        if len(computed) > 1 or (computed and -1 in entries):
            continue
        if computed:
            entries[computed[0]] = -1
            changed = True
        if not changed:
            continue
        prefix = reshape.name + "_shape/"
        if all(isinstance(e, int) for e in entries):
            new = [int_constant(prefix + "shape", entries)]
        else:
            new = [int_constant(prefix + "e%d" % i, [e]) for i, e in enumerate(entries) if isinstance(e, int)]
            parts = [prefix + "e%d" % i if isinstance(e, int) else e for i, e in enumerate(entries)]
            new.append(onnx.helper.make_node("Concat", parts, [prefix + "shape"], name=prefix + "shape", axis=0))
        folded = onnx.NodeProto()
        folded.CopyFrom(reshape)
        folded.input[1] = prefix + "shape"
        s.replace(reshape, new + [folded])
        count += 1
    return count


def fold_shape_scalars(s):
    """Writes each float scalar that arithmetic on data takes and that shape inference fixes, such as the
    correlation scale Sqrt(Cast(C, float)) for a static channel count C, as a constant. pnnx keeps size() inside
    such arithmetic and has no ncnn form for it. The constant is computed in float32 with the same correctly
    rounded Cast and Sqrt, so it is the same value."""
    import numpy as np
    from onnx import TensorProto

    def value(name):
        node = s.producers.get(name)
        if node is None or s.ranks.get(name) != 0:
            return None
        if node.op_type == "Cast" and attribute(node, "to") == TensorProto.FLOAT:
            known = s.scalar_value(node.input[0])
            return None if known is None else np.float32(known)
        if node.op_type == "Sqrt":
            inner = value(node.input[0])
            return None if inner is None else np.sqrt(inner)
        return None

    count = 0
    for node in [n for n in s.graph.node if n.op_type in ("Add", "Sub", "Mul", "Div", "Pow", "Max", "Min")]:
        for k, name in enumerate(node.input):
            known = value(name)
            if known is None:
                continue
            constant = "%s_folded%d" % (node.name, k)
            s.graph.node.append(float_constant(constant, [known], []))
            node.input[k] = constant
            count += 1
    s.index()
    return count


def correlation_inputs(s, corr):
    """(fmap1, fmap2, scale) when corr is the rank-4 volume flatten_correlation writes,
      Reshape(Div(MatMul(Transpose(Reshape(fmap1, [1, 1, C, H*W]), [0, 1, 3, 2]), Reshape(fmap2, [1, 1, C, H2*W2])),
                  scale), [-1, 1, H2, W2])
    with fmap1 and fmap2 [1, C, ., .] for a static C, H2 and W2 the sizes of fmap2's axes 2 and 3, and each
    flattening shape spelled either as constants or from the fmap's own sizes; None otherwise."""
    reshape = s.producer(corr, "Reshape")
    div = s.producer(reshape.input[0], "Div") if reshape is not None else None
    matmul = s.producer(div.input[0], "MatMul") if div is not None else None
    left = s.producer(matmul.input[0], "Transpose") if matmul is not None else None
    flat1 = s.producer(left.input[0], "Reshape") if left is not None else None
    flat2 = s.producer(matmul.input[1], "Reshape") if matmul is not None else None
    if flat1 is None or flat2 is None or attribute(left, "perm") != [0, 1, 3, 2] or s.ranks.get(div.input[1]) != 0:
        return None
    fmap1, fmap2 = flat1.input[0], flat2.input[0]
    dims1, dims2 = s.dims.get(fmap1), s.dims.get(fmap2)
    if (dims1 is None or dims2 is None or len(dims1) != 4 or len(dims2) != 4 or dims1[0] != 1 or dims2[0] != 1 or
            not dims1[1] or dims1[1] != dims2[1]):
        return None

    def flattened(shape, fmap):
        parts = s.shape_parts(shape)
        if parts is None or len(parts) != 4:
            return False
        for part, want in zip(parts[:3], (1, 1, dims1[1])):
            if (part if isinstance(part, int) else s.scalar_value(part)) != want:
                return False
        return parts[3] == -1 or (isinstance(parts[3], str) and s.shape_dims(parts[3], fmap) == [2, 3])

    if not flattened(flat1.input[1], fmap1) or not flattened(flat2.input[1], fmap2):
        return None
    parts = s.shape_parts(reshape.input[1])
    if parts is None or len(parts) != 4 or parts[:2] != [-1, 1]:
        return None
    for part, axis in zip(parts[2:], (2, 3)):
        if part != dims2[axis] or not isinstance(part, int):
            if not isinstance(part, str) or s.shape_dims(part, fmap2) != [axis]:
                return None
    return fmap1, fmap2, div.input[1]


def scalar_const(s, name):
    value = s.const(name)
    return None if value is None or value.size != 1 or value.ndim > 1 else float(value.ravel()[0])


def rewrite_correlation_lookup(s, lines):
    """Rewrites each step's correlation lookup so that every tensor has a batch of 1. After the rewrites above the
    export computes, for each pyramid level l with corr_l from correlation_inputs,
      centres = Reshape(T, [-1, 1, 1, 2]) / r_l                      T: the coordinates, [1, H, W, 2]
      x, y    = Split(centres + D, [1, 1], axis -1)                   D: the [1, A, B, 2] window offsets
      grid    = Concat(2 x / (corr_l.shape[3] - 1) - 1, 2 y / (corr_l.shape[2] - 1) - 1)
      out_l   = Reshape(GridSample(corr_l, grid), [1, H, W, -1])      [H*W, 1, A, B] -> [1, H, W, A*B]
    then Transpose(Concat(out_0, ..., out_3, axis -1), [0, 3, 1, 2]). corr_l holds one H2_l x W2_l map per pixel of
    T, a batch of H*W that ncnn has no form for, and needs H*W*H2*W2 floats at level 0. corr_l is fmap1 . fmap2_l /
    scale at each pixel, and bilinear sampling with zero padding is linear in the sampled map, so sampling fmap2_l
    and taking the dot product with fmap1 gives the same values. Window offset k = a*B + b becomes channel k of the
    level, the order the Reshape gives it: the grid for k is channels 2k and 2k + 1 of A*B copies of the centres
    concatenated on the last axis (a Concat rather than a Tile, which pnnx has no ncnn form for) plus D flattened,
    put through the same Mul, Div and Sub as the original, so it holds the same floats. A 1x1
    Conv with unit weights sums the product over channels. The values differ from the original only in summation
    order."""
    import numpy as np
    from onnx import helper, numpy_helper

    # The coordinates come from a Tile to a computed count until rewrite_coords_grid, so only the rewritten graph
    # shows their batch of 1.
    s.toposort()
    s.infer(data_prop=True)

    def fail(node, what):
        sys.exit("converter rewrite: correlation lookup %s: %s" % (node.name, what))

    def level(reshape, sample):
        """The matched pieces of one level of the lookup, exiting when any is not as the docstring describes."""
        corr, grid = sample.input
        found = correlation_inputs(s, corr)
        if found is None:
            fail(sample, "%s is not a correlation volume from flatten_correlation" % corr)
        fmap1, fmap2, scale = found
        concat = s.producer(grid, "Concat")
        if concat is None or len(concat.input) != 2 or attribute(concat, "axis") not in (-1, 3):
            fail(sample, "the grid is not a Concat of two coordinates on the last axis")
        split, offsets, twos, ones, spans = None, [], [], [], []
        for j, part in enumerate(concat.input):
            sub = s.producer(part, "Sub")
            div = s.producer(sub.input[0], "Div") if sub is not None else None
            span = s.producer(div.input[1], "Sub") if div is not None else None
            mul = s.producer(div.input[0], "Mul") if div is not None else None
            if sub is None or scalar_const(s, sub.input[1]) is None or span is None or mul is None:
                fail(sample, "grid coordinate %d is not 2 v / (n - 1) - 1" % j)
            if span.input[0] != Lines.length_name(corr, 3 - j) or scalar_const(s, span.input[1]) is None:
                fail(sample, "grid coordinate %d is not divided by %s's size along axis %d less one"
                     % (j, corr, 3 - j))
            k = 1 if scalar_const(s, mul.input[1]) is not None else 0
            this = s.producer(mul.input[1 - k], "Split")
            if scalar_const(s, mul.input[k]) is None or this is None or list(this.output).index(mul.input[1 - k]) != j:
                fail(sample, "grid coordinate %d is not a constant times part %d of a Split" % (j, j))
            if split not in (None, this):
                fail(sample, "the grid coordinates come from different Splits")
            split = this
            twos.append(scalar_const(s, mul.input[k]))
            ones.append(scalar_const(s, sub.input[1]))
            spans.append(scalar_const(s, span.input[1]))
        if (len(split.output) != 2 or attribute(split, "axis") not in (-1, 3) or
                (len(split.input) > 1 and s.ints(split.input[1]) != [1, 1])):
            fail(sample, "the Split is not into two ones along the last axis")
        add = s.producer(split.input[0], "Add")
        k = 1 if add is not None and s.const(add.input[1]) is not None else 0
        window = s.const(add.input[k]) if add is not None else None
        centres = s.producer(add.input[1 - k], "Div") if add is not None else None
        if (window is None or window.ndim != 4 or window.shape[0] != 1 or window.shape[3] != 2 or centres is None or
                scalar_const(s, centres.input[1]) is None):
            fail(sample, "the split coordinates are not centres / r plus constant [1, A, B, 2] offsets")
        rows = s.producer(centres.input[0], "Reshape")
        coords = rows.input[0] if rows is not None else None
        dims = s.dims.get(coords)
        parts = s.shape_parts(rows.input[1]) if rows is not None else None
        if (dims is None or len(dims) != 4 or dims[0] != 1 or dims[3] != 2 or parts is None or parts[1:] != [1, 1, 2]
                or (parts[0] != -1 and (not isinstance(parts[0], str) or
                                        s.shape_dims(parts[0], coords) != [0, 1, 2]))):
            fail(sample, "the centres are not coordinates [1, H, W, 2] reshaped to [H*W, 1, 1, 2]")
        out = s.shape_parts(reshape.input[1])
        if (out is None or len(out) != 4 or out[3] != -1 or
                [s.shape_dims(p, coords) if isinstance(p, str) else p for p in out[:3]] != [[0], [1], [2]]):
            fail(sample, "the sampled windows are not reshaped to [1, H, W, -1] of the coordinates")
        return dict(fmap1=fmap1, fmap2=fmap2, scale=scale, coords=coords, r=centres.input[1],
                    window=window.astype(np.float32), twos=twos, ones=ones, spans=spans, sample=sample)

    count = 0
    for transpose in [n for n in s.graph.node if n.op_type == "Transpose" and attribute(n, "perm") == [0, 3, 1, 2]]:
        concat = s.producer(transpose.input[0], "Concat")
        reshapes = [s.producer(n, "Reshape") for n in concat.input] if concat is not None else [None]
        samples = [s.producer(r.input[0], "GridSample") if r is not None else None for r in reshapes]
        if any(sample is None for sample in samples):
            continue
        if attribute(concat, "axis") not in (-1, 3):
            fail(transpose, "the levels are not concatenated on the last axis")
        levels = [level(r, g) for r, g in zip(reshapes, samples)]
        if len({(lv["fmap1"], lv["coords"]) for lv in levels}) != 1:
            fail(transpose, "the levels do not share one fmap1 and one set of coordinates")
        channels = s.dims[levels[0]["fmap1"]][1]
        weights = "lookup/channel_sum%d" % channels
        if weights not in s.initializers:
            init = numpy_helper.from_array(np.ones((1, channels, 1, 1), dtype=np.float32), weights)
            s.graph.initializer.append(init)
            s.initializers[weights] = init

        prefix = transpose.name + "_lookup/"
        new, sums = [], []
        for i, lv in enumerate(levels):
            p = prefix + "l%d/" % i
            count_k = lv["window"].shape[1] * lv["window"].shape[2]
            interleave = lambda pair: np.tile(np.array(pair, dtype=np.float32), count_k).reshape(1, 1, 1, -1)
            lengths = []
            for axis in (3, 2):
                length, nodes = lines.length(lv["fmap2"], axis)
                new += nodes
                lengths.append(length)
            new += [
                helper.make_node("Div", [lv["coords"], lv["r"]], [p + "centres"], name=p + "centres"),
                helper.make_node("Concat", [p + "centres"] * count_k, [p + "tiled"], name=p + "tiled", axis=3),
                float_constant(p + "window", lv["window"].ravel(), [1, 1, 1, 2 * count_k]),
                helper.make_node("Add", [p + "tiled", p + "window"], [p + "shifted"], name=p + "shifted"),
                float_constant(p + "twos", interleave(lv["twos"]).ravel(), [1, 1, 1, 2 * count_k]),
                helper.make_node("Mul", [p + "shifted", p + "twos"], [p + "doubled"], name=p + "doubled"),
                float_constant(p + "span_x_one", [lv["spans"][0]], []),
                float_constant(p + "span_y_one", [lv["spans"][1]], []),
                helper.make_node("Sub", [lengths[0], p + "span_x_one"], [p + "span_x"], name=p + "span_x"),
                helper.make_node("Sub", [lengths[1], p + "span_y_one"], [p + "span_y"], name=p + "span_y"),
                helper.make_node("Concat", [p + "span_x", p + "span_y"], [p + "span"], name=p + "span", axis=3),
                helper.make_node("Concat", [p + "span"] * count_k, [p + "spans"], name=p + "spans", axis=3),
                helper.make_node("Div", [p + "doubled", p + "spans"], [p + "scaled"], name=p + "scaled"),
                float_constant(p + "ones", interleave(lv["ones"]).ravel(), [1, 1, 1, 2 * count_k]),
                helper.make_node("Sub", [p + "scaled", p + "ones"], [p + "grid"], name=p + "grid"),
                int_constant(p + "split", [2] * count_k),
                helper.make_node("Split", [p + "grid", p + "split"], [p + "grid%d" % k for k in range(count_k)],
                                 name=p + "split", axis=3),
            ]
            dots = []
            for k in range(count_k):
                sample = onnx_copy(lv["sample"])
                sample.input[:] = [lv["fmap2"], p + "grid%d" % k]
                sample.output[:] = [p + "sample%d" % k]
                sample.name = p + "sample%d" % k
                new += [sample,
                        helper.make_node("Mul", [lv["fmap1"], p + "sample%d" % k], [p + "product%d" % k],
                                         name=p + "product%d" % k),
                        helper.make_node("Conv", [p + "product%d" % k, weights], [p + "dot%d" % k],
                                         name=p + "dot%d" % k, kernel_shape=[1, 1])]
                dots.append(p + "dot%d" % k)
            new += [helper.make_node("Concat", dots, [p + "dots"], name=p + "dots", axis=1),
                    helper.make_node("Div", [p + "dots", lv["scale"]], [p + "corr"], name=p + "corr")]
            sums.append(p + "corr")
        new.append(helper.make_node("Concat", sums, list(transpose.output), name=prefix + "levels", axis=1))
        s.replace(transpose, new)
        count += 1
    return count


def onnx_copy(node):
    import onnx

    copy = onnx.NodeProto()
    copy.CopyFrom(node)
    return copy


def converter_rewrite(model, correlations=4, upsamplers=1, grids=1, divisors=8, alternate=True):
    """Rewrites the rank-6 correlation volumes and the rank-7 convex upsampler at rank 4 or below. With alternate,
    also rewrites each step's coordinate grid, window offsets and grid_sample divisors without Range,
    ConstantOfShape, Expand or a size() inside arithmetic, then each step's correlation lookup to sample the
    feature pyramid instead of the per-pixel correlation volumes, and writes every Reshape shape as constants and
    size() entries and each static float scalar of shape arithmetic as a constant. The converters (pnnx and ncnn)
    take no tensor above rank 4 or with a batch other than 1, write a reduction whose axes are an input as one over
    no axes and convert none of those ops. Without alternate the lookup keeps its batch of H*W, which ONNX Runtime
    and OpenVINO run several times faster on the CPU. Exits unless it finds the expected numbers of correlation
    volumes and upsamplers and, with alternate, of grids, one window offset and one lookup per grid and divisors
    per grid."""
    s = Surgery(model)
    found = (flatten_correlation(s), rewrite_upsampler(s))
    expected = (correlations, upsamplers)
    if alternate:
        lines = Lines()
        found += (rewrite_coords_grid(s, lines), drop_unit_fill(s), rewrite_shape_divisors(s, lines))
        found += (rewrite_correlation_lookup(s, lines),)
        expected += (grids, grids, divisors * grids, grids)
    s.prune()
    if alternate:
        fold_reshape_shapes(s)
        fold_shape_scalars(s)
        s.prune()
    if found != expected:
        what = ["correlation volumes", "upsamplers", "coordinate grids", "window offsets", "grid_sample divisors",
                "correlation lookups"][:len(found)]
        sys.exit("converter rewrite: found %s, expected %s" % (
            ", ".join("%d %s" % (n, w) for n, w in zip(found, what)), ", ".join(str(n) for n in expected)))


SHAPE_ARITHMETIC = {"Shape", "Gather", "Unsqueeze", "Squeeze", "Concat", "Cast", "Add", "Sub", "Mul", "Div", "Slice",
                    "Floor", "Ceil", "Sqrt", "Max", "Min", "Neg", "Mod", "Reshape", "Equal", "Where"}


def converter_problems(model_bytes, ncnn=True):
    """In the top-level graph: each tensor above rank 4 or of unknown rank after strict shape inference, and with
    ncnn (the checks for the pnnx source) also each tensor of rank 2 or more computed from the graph inputs, not
    from shapes, whose first dim is not 1, each reduction whose axes are an input, each Expand to a computed shape,
    each Pad without a mode attribute or with computed pads, each Range, ConstantOfShape and Tile, each Resize of
    a constant or to computed sizes, each Reshape size entry that is neither a constant nor x.size(k), each Reshape
    shape Concat with a constant part of more than one element, each computed parameter of Slice, Split,
    Unsqueeze, Squeeze, Gather or Resize on data, and each arithmetic op on data that takes a value computed from
    tensor shapes. pnnx leaves a Tile, a Resize of a constant and the size() expressions of computed Resize sizes
    unconverted."""
    import onnx

    model = onnx.shape_inference.infer_shapes(onnx.load_from_string(model_bytes), strict_mode=True, data_prop=True)
    ranks, batches = {}, {}
    for value in list(model.graph.value_info) + list(model.graph.input) + list(model.graph.output):
        tensor = value.type.tensor_type
        ranks[value.name] = len(tensor.shape.dim) if tensor.HasField("shape") else None
        if tensor.HasField("shape") and tensor.shape.dim:
            first = tensor.shape.dim[0]
            batches[value.name] = first.dim_value if first.HasField("dim_value") else (first.dim_param or "unknown")
    constants = {init.name: init.dims for init in model.graph.initializer}
    producers = {}
    for node in model.graph.node:
        for name in node.output:
            producers[name] = node
        value = attribute(node, "value") if node.op_type == "Constant" else None
        if value is not None:
            constants[node.output[0]] = value.dims
    s = Surgery(model)
    from_shapes = set()
    for node in model.graph.node:
        inputs = [name for name in node.input if name]
        if node.op_type == "Shape" or (
                node.op_type in SHAPE_ARITHMETIC and all(n in constants or n in from_shapes for n in inputs) and
                any(n in from_shapes for n in inputs)):
            from_shapes.update(node.output)

    def size_entries(node, name, what):
        if name in constants:
            return []
        concat = producers.get(name)
        if concat is None or concat.op_type != "Concat":
            return ["%s %s takes a computed %s that is not a Concat" % (node.op_type, node.name, what)]
        found = []
        for part in concat.input:
            if part in constants:
                if node.op_type == "Reshape" and list(constants[part]) != [1]:
                    found.append("Reshape %s: its shape Concat takes %s, a constant of shape %s"
                                 % (node.name, part, list(constants[part])))
            elif not s.size_entry(part):
                found.append("%s %s: %s entry %s is computed, not a constant or a size(), and pnnx writes it as a "
                             "bare operand" % (node.op_type, node.name, what, part))
        return found

    from_data = {value.name for value in model.graph.input}
    for node in model.graph.node:
        if any(name in from_data for name in node.input):
            from_data.update(node.output)

    problems = []
    for init in model.graph.initializer:
        if len(init.dims) > 4:
            problems.append("initializer %s has rank %d" % (init.name, len(init.dims)))
    for node in model.graph.node:
        for name in node.output:
            rank = ranks.get(name) if name else 0
            if rank is None:
                problems.append("%s %s: %s has unknown rank" % (node.op_type, node.name, name))
            elif rank > 4:
                problems.append("%s %s: %s has rank %d" % (node.op_type, node.name, name, rank))
            elif (ncnn and rank >= 2 and name in from_data and name not in from_shapes and
                  batches.get(name) != 1):
                problems.append("%s %s: %s has batch %s, and ncnn holds no batch" % (node.op_type, node.name, name,
                                                                                     batches.get(name)))
        if not ncnn:
            continue
        computed = lambda names: [n for n in names if n and n not in constants]
        if node.op_type.startswith("Reduce") and len(node.input) > 1 and node.input[1]:
            problems.append("%s %s takes its axes as an input" % (node.op_type, node.name))
        if node.op_type == "Expand" and node.input[1] not in constants:
            problems.append("Expand %s expands to a computed shape" % node.name)
        if node.op_type == "Pad":
            if attribute(node, "mode") is None:
                problems.append("Pad %s has no mode attribute" % node.name)
            if computed(node.input[1:]):
                problems.append("Pad %s takes computed pads or value" % node.name)
        if node.op_type == "Range":
            problems.append("Range %s: pnnx converts no Range to ncnn" % node.name)
        if node.op_type == "ConstantOfShape":
            problems.append("ConstantOfShape %s: pnnx converts no ConstantOfShape to ncnn" % node.name)
        if node.op_type == "Tile":
            problems.append("Tile %s: pnnx converts no Tile to ncnn" % node.name)
        if node.op_type == "Reshape":
            problems += size_entries(node, node.input[1], "shape")
        if node.op_type == "Resize":
            if node.input[0] in constants:
                problems.append("Resize %s resizes the constant %s, which pnnx keeps as an operand" % (
                    node.name, node.input[0]))
            if computed(node.input[1:3]):
                problems.append("Resize %s takes a computed roi or scales" % node.name)
            if computed(node.input[3:4]):
                problems.append("Resize %s takes the computed sizes %s, whose size() entries pnnx leaves as "
                                "expressions" % (node.name, node.input[3]))
        if (node.op_type in ("Slice", "Split", "Unsqueeze", "Squeeze", "Gather") and
                not any(name in from_shapes for name in node.output)):
            for name in computed(node.input[1:]):
                problems.append("%s %s takes the computed parameter %s" % (node.op_type, node.name, name))
        if (node.op_type in ("Add", "Sub", "Mul", "Div", "Pow", "Max", "Min") and
                not any(name in from_shapes for name in node.output)):
            for name in node.input:
                if name in from_shapes:
                    problems.append("%s %s takes %s, computed from tensor shapes, which pnnx keeps as size() "
                                    "arithmetic with no ncnn form" % (node.op_type, node.name, name))
    return problems


def synthetic_model():
    """A small graph holding one convex upsampler, one coordinate grid and one correlation lookup over two pyramid
    levels, with its correlation volumes, window offsets and grid_sample divisors, built op for op as the torch
    export builds them, with outputs flow, coords and lookup. The window is 3x5 rather than 9x9, so that the
    lookup's channel order depends on which window axis is the row."""
    import numpy as np
    from onnx import TensorProto, helper, numpy_helper

    nodes = []

    def node(op, inputs, name, **attrs):
        nodes.append(helper.make_node(op, inputs, [name], name=name, **attrs))
        return name

    def const(name, values, dtype=np.int64):
        value = numpy_helper.from_array(np.array(values, dtype=dtype), name + "_v")
        nodes.append(helper.make_node("Constant", [], [name], name=name, value=value))
        return name

    def dim(source, axis, name):
        return node("Gather", [node("Shape", [source], name + "_shape"), const(name + "_axis", axis)], name, axis=0)

    def one(x, name):
        return node("Unsqueeze", [x, const(name + "_axes", [0])], name)

    def shape(name, parts):
        return node("Concat", [const("%s_%d" % (name, i), [p]) if isinstance(p, int) else one(p, "%s_%d" % (name, i))
                               for i, p in enumerate(parts)], name, axis=0)

    b, c, h, w = (dim("fmap1", i, "c/d%d" % i) for i in range(4))
    hw = node("Mul", [h, w], "c/hw")
    per_group = node("Div", [c, const("c/groups", 1)], "c/per_group")
    per_group = node("Cast", [node("Cast", [per_group], "c/int", to=TensorProto.INT64)], "c/int2", to=TensorProto.INT64)
    left = node("Transpose", [node("Reshape", ["fmap1", shape("c/flat", [b, 1, per_group, hw])], "c/f1")], "c/f1t",
                perm=[0, 1, 3, 2])
    scale = node("Sqrt", [node("Cast", [c], "c/cast", to=TensorProto.FLOAT)], "c/sqrt")
    scales = const("c/scales", [1.0, 1.0, 0.5, 0.5], np.float32)
    volumes, fmap2 = [], "fmap2"
    for i in range(2):
        p = "c%d/" % i
        if i:
            fmap2 = node("Resize", [fmap2, "", scales], p + "fmap2", mode="linear",
                         coordinate_transformation_mode="half_pixel")
        h2, w2 = (dim(fmap2, k, p + "d%d" % k) for k in (2, 3))
        right = node("Reshape", [fmap2, shape(p + "flat", [b, 1, per_group, node("Mul", [h2, w2], p + "hw")])],
                     p + "f2")
        volume = node("MatMul", [left, right], p + "matmul")
        six = node("Reshape", [volume, shape(p + "six", [b, 1, h, w, h2, w2])], p + "r6")
        moved = node("Transpose", [six], p + "t6", perm=[0, 2, 3, 1, 4, 5])
        scaled = node("Div", [moved, scale], p + "div")
        d = [dim(scaled, k, p + "o%d" % k) for k in range(6)]
        lead = node("Mul", [node("Mul", [d[0], d[1]], p + "m01"), d[2]], p + "m012")
        volumes.append(node("Reshape", [scaled, shape(p + "four", [lead, d[3], d[4], d[5]])], p + "corr"))

    n, ch, fh, fw = (dim("flow8", i, "u/d%d" % i) for i in range(4))
    weights = node("Reshape", ["mask", shape("u/mshape", [n, 1, 9, 8, 8, fh, fw])], "u/mask7")
    weights = node("Softmax", [weights], "u/softmax", axis=2)
    scaled_flow = node("Mul", ["flow8", const("u/eight", 8.0, np.float32)], "u/flow")
    padded = node("Pad", [scaled_flow, const("u/pads", [0, 0, 1, 1, 0, 0, 1, 1])], "u/pad")

    def indices(axis, name):
        size = node("Sub", [node("Add", [dim(scaled_flow, axis, name + "_n"), const(name + "_two", 2)], name + "_add"),
                            const(name + "_two2", 2)], name + "_sub")
        line = node("Range", [const(name + "_start", 0), size, const(name + "_step", 1)], name + "_range")
        return node("Add", [one(line, name + "_row"), const(name + "_offsets", [[0], [1], [2]])], name)

    rows = node("Gather", [padded, indices(2, "u/ri")], "u/rows", axis=2)
    cols = node("Gather", [rows, indices(3, "u/ci")], "u/cols", axis=4)
    patches = node("Transpose", [cols], "u/patches", perm=[0, 1, 2, 4, 3, 5])
    unfolded = node("Reshape", [patches, shape("u/ushape", [n, node("Mul", [ch, const("u/nine", 9)], "u/c9"), -1])],
                    "u/unfold")
    up = node("Reshape", [unfolded, shape("u/upshape", [n, 2, 9, 1, 1, fh, fw])], "u/up7")
    summed = node("ReduceSum", [node("Mul", [weights, up], "u/product"), const("u/axes", [2])], "u/sum", keepdims=0)
    shuffled = node("Transpose", [summed], "u/shuffle", perm=[0, 1, 4, 2, 5, 3])
    big = [node("Mul", [x, const("u/f%d" % i, 8)], "u/big%d" % i) for i, x in enumerate((fh, fw))]
    node("Reshape", [shuffled, shape("u/outshape", [n, 2] + big)], "flow")

    lines = []
    for axis in (2, 3):
        count = node("Cast", [dim("step_flow", axis, "g/n%d" % axis)], "g/count%d" % axis, to=TensorProto.INT64)
        line = node("Range", [const("g/start%d" % axis, 0), count, const("g/step%d" % axis, 1)], "g/range%d" % axis)
        lines.append(node("Reshape", [line, const("g/flat%d" % axis, [-1])], "g/line%d" % axis))
    lengths = [node("Shape", [line], line + "_length") for line in lines]
    size = node("Concat", lengths, "g/size", axis=0)
    y_shape = node("Concat", [lengths[0], const("g/y1", [1])], "g/yshape", axis=0)
    x_shape = node("Concat", [const("g/x1", [1]), lengths[1]], "g/xshape", axis=0)
    y = node("Expand", [node("Reshape", [lines[0], y_shape], "g/ycolumn"), size], "g/y")
    x = node("Expand", [node("Reshape", [lines[1], x_shape], "g/xrow"), size], "g/x")
    stacked = node("Concat", [one(x, "g/x0"), one(y, "g/y0")], "g/stack", axis=0)
    grid = one(node("Cast", [stacked], "g/float", to=TensorProto.FLOAT), "g/grid")
    batch = dim("step_flow", 0, "g/batch")
    ones = node("ConstantOfShape", [node("Shape", [shape("g/ones", [batch, 1, 1, 1])], "g/rank")], "g/ones_shape",
                value=numpy_helper.from_array(np.array([1], dtype=np.int64), "g/one_v"))
    tiled = node("Tile", [node("Expand", [grid, ones], "g/expand"), shape("g/repeats", [batch, 1, 1, 1])], "g/tile")
    node("Add", [tiled, "step_flow"], "coords")

    moved = node("Transpose", ["lookup_flow"], "f/moved", perm=[0, 2, 3, 1])
    tb, th, tw = (dim(moved, i, "f/d%d" % i) for i in range(3))
    rows = node("Mul", [node("Mul", [tb, th], "f/bh"), tw], "f/rows")
    unit = node("ConstantOfShape", [shape("f/unit_shape", [tb, 1, th, tw])], "f/unit",
                value=numpy_helper.from_array(np.array([1.0], dtype=np.float32), "f/unit_v"))
    window = const("f/window", np.arange(30).reshape(1, 3, 5, 2) * 0.75 - 11.0, np.float32)
    delta = node("Mul", [window, node("Reshape", [unit, shape("f/unit_rows", [rows, 1, 1, 1])], "f/unit_rows_r")],
                 "f/delta")
    centres = node("Reshape", [moved, shape("f/centre_rows", [rows, 1, 1, 2])], "f/centres")
    windows = []
    for i, volume in enumerate(volumes):
        p = "f%d/" % i
        offsets = node("Add", [node("Div", [centres, const(p + "level", 2.0 ** i, np.float32)], p + "scaled"), delta],
                       p + "offsets")
        nodes.append(helper.make_node("Split", [offsets, const(p + "halves", [1, 1])], [p + "x", p + "y"],
                                      name=p + "split", axis=-1))
        normalised = []
        for name, axis in ((p + "x", 3), (p + "y", 2)):
            span = node("Sub", [dim(volume, axis, name + "_n"), const(name + "_one", 1)], name + "_span")
            doubled = node("Mul", [name, const(name + "_two", 2.0, np.float32)], name + "_doubled")
            ratio = node("Div", [doubled, node("Cast", [span], name + "_float", to=TensorProto.FLOAT)], name + "_ratio")
            normalised.append(node("Sub", [ratio, const(name + "_unit", 1.0, np.float32)], name + "_norm"))
        grid = node("Concat", normalised, p + "grid", axis=-1)
        sample = node("GridSample", [volume, grid], p + "sample", align_corners=1, mode="bilinear",
                      padding_mode="zeros")
        windows.append(node("Reshape", [sample, shape(p + "out", [tb, th, tw, -1])], p + "window"))
    node("Transpose", [node("Concat", windows, "f/levels", axis=-1)], "lookup", perm=[0, 3, 1, 2])

    value = lambda name, dims: helper.make_tensor_value_info(name, TensorProto.FLOAT, dims)
    graph = helper.make_graph(
        nodes, "synthetic",
        [value("fmap1", [1, 4, "h", "w"]), value("fmap2", [1, 4, "h", "w"]), value("mask", [1, 576, "fh", "fw"]),
         value("flow8", [1, 2, "fh", "fw"]), value("step_flow", [1, 2, "gh", "gw"]),
         value("lookup_flow", [1, 2, "h", "w"])],
        [value("flow", [1, 2, None, None]), value("coords", [None, 2, None, None]),
         value("lookup", [1, 30, None, None])])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    return model


def constant_resize_model():
    """A graph that resizes a constant to sizes taken from its input's shape, as a coordinate ramp built from a
    Resize of ones would."""
    from onnx import TensorProto, helper

    nodes = [float_constant("unit", [1.0], [1, 1, 1, 1]), int_constant("starts", [2]), int_constant("ends", [4]),
             helper.make_node("Shape", ["x"], ["shape"], name="shape"),
             helper.make_node("Slice", ["shape", "starts", "ends"], ["hw"], name="hw"),
             helper.make_node("Resize", ["unit", "", "", "hw"], ["ones"], name="ones", mode="nearest", axes=[2, 3]),
             helper.make_node("Add", ["x", "ones"], ["y"], name="y")]
    graph = helper.make_graph(nodes, "constant_resize",
                              [helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, 1, "h", "w"])],
                              [helper.make_tensor_value_info("y", TensorProto.FLOAT, [1, 1, None, None])])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)])
    model.ir_version = 8
    return model


def self_test():
    """Whether the standard and the alternate converter rewrites of the synthetic graph leave nothing for their
    converter checks to find and give the same outputs as the original under onnx's reference evaluator, at
    several sizes, and whether the ncnn check finds each kind of problem it looks for."""
    import numpy as np
    import onnx
    from onnx.reference import ReferenceEvaluator

    original = synthetic_model()
    onnx.checker.check_model(original, full_check=True)
    standard = synthetic_model()
    converter_rewrite(standard, correlations=2, upsamplers=1, alternate=False)
    alternate = synthetic_model()
    converter_rewrite(alternate, correlations=2, upsamplers=1, grids=1, divisors=4)
    ok = True
    for model in (standard, alternate):
        onnx.checker.check_model(model, full_check=True)
    problems = converter_problems(original.SerializeToString())
    problems += converter_problems(constant_resize_model().SerializeToString())
    for kind in ("has rank", "takes its axes", "Expand", "no mode attribute", "bare operand", "Range",
                 "ConstantOfShape", "Tile", "resizes the constant", "computed sizes", "computed from tensor shapes",
                 "has batch"):
        if not any(kind in problem for problem in problems):
            print("self-test: the ncnn converter check finds nothing with '%s' in the synthetic graphs" % kind)
            ok = False
    if not any("has rank" in p for p in converter_problems(original.SerializeToString(), ncnn=False)):
        print("self-test: the standard converter check finds no rank above 4 in the synthetic graph")
        ok = False
    ok = check_converter("self-test standard graph", standard.SerializeToString(), ncnn=False) and ok
    ok = check_converter("self-test alternate graph", alternate.SerializeToString()) and ok

    def evaluable(model):
        # onnx's reference GridSample implements only the opset 20 name of bilinear sampling, "linear".
        copy = onnx.ModelProto()
        copy.CopyFrom(model)
        for node in copy.graph.node:
            for a in node.attribute:
                if node.op_type == "GridSample" and a.name == "mode" and a.s == b"bilinear":
                    a.s = b"linear"
        return ReferenceEvaluator(copy)

    reference = evaluable(original)
    candidates = (("standard", evaluable(standard)), ("alternate", evaluable(alternate)))
    rng = np.random.default_rng(5)
    # The alternate lookup sums each dot product in another order, so only it may differ, and only by rounding.
    for h, w, fh, fw, gh, gw in ((4, 6, 2, 3, 1, 1), (5, 4, 5, 4, 3, 5), (6, 7, 7, 6, 6, 4)):
        feeds = {"fmap1": rng.standard_normal((1, 4, h, w), dtype=np.float32),
                 "fmap2": rng.standard_normal((1, 4, h, w), dtype=np.float32),
                 "mask": rng.standard_normal((1, 576, fh, fw), dtype=np.float32) * 4,
                 "flow8": rng.standard_normal((1, 2, fh, fw), dtype=np.float32) * 3,
                 "step_flow": rng.standard_normal((1, 2, gh, gw), dtype=np.float32) * 3,
                 "lookup_flow": rng.standard_normal((1, 2, h, w), dtype=np.float32) * 3}
        expected = reference.run(None, feeds)
        for label, candidate in candidates:
            got = candidate.run(None, feeds)
            for name, e, g in zip(("flow", "coords", "lookup"), expected, got):
                if e.shape != g.shape:
                    result, passed = "shape %s, expected %s" % (g.shape, e.shape), False
                elif np.array_equal(e, g):
                    result, passed = "shape %s, identical" % (g.shape,), True
                else:
                    rel = max_rel(e, g)
                    result = "shape %s, max rel %.2e" % (g.shape, rel)
                    passed = label == "alternate" and name == "lookup" and rel <= LOOKUP_MAX_REL
                print("self-test %s %dx%d, %dx%d, %dx%d %s: %s" % (label, w, h, fw, fh, gw, gh, name, result))
                ok = ok and passed
    return ok


def check_converter(label, model_bytes, ncnn=True):
    problems = converter_problems(model_bytes, ncnn)
    for problem in problems:
        print("%s: %s" % (label, problem))
    if problems:
        pass
    elif ncnn:
        print("%s: no tensor above rank 4, no data with a batch other than 1, no reduction with axes as an input, "
              "no Expand to a computed shape, no Pad without a mode or with computed pads, no Range, "
              "ConstantOfShape or Tile, no Resize of a constant or to computed sizes, no Reshape size entry other "
              "than a constant or a size(), no Reshape shape Concat with a longer constant part, no computed Slice, "
              "Split, Unsqueeze, Squeeze, Gather or Resize parameter and no arithmetic on data with a value "
              "computed from tensor shapes" % label)
    else:
        print("%s: no tensor above rank 4 or of unknown rank" % label)
    return not problems


def control_flow_nodes(graph, where):
    """(graph path, node name, op type) of every Loop, If or Scan node in graph and its subgraphs."""
    from onnx import AttributeProto

    found = []
    for node in graph.node:
        if node.op_type in CONTROL_FLOW_OPS:
            found.append((where, node.name, node.op_type))
        for a in node.attribute:
            if a.type == AttributeProto.GRAPH:
                found += control_flow_nodes(a.g, "%s/%s.%s" % (where, node.name, a.name))
            elif a.type == AttributeProto.GRAPHS:
                for i, g in enumerate(a.graphs):
                    found += control_flow_nodes(g, "%s/%s.%s[%d]" % (where, node.name, a.name, i))
    return found


def check_control_flow(label, model_bytes):
    """Whether the model holds no Loop, If or Scan node; prints each one it finds."""
    import onnx

    model = onnx.load_from_string(model_bytes)
    found = control_flow_nodes(model.graph, model.graph.name or "graph")
    for where, name, op in found:
        print("%s: %s node %s in %s" % (label, op, name or "(unnamed)", where))
    if not found:
        print("%s: no Loop, If or Scan node" % label)
    return not found


def check_control_flow_files(paths):
    ok = True
    for path in paths:
        if zipfile.is_zipfile(path):
            with zipfile.ZipFile(path) as archive:
                members = [n for n in archive.namelist() if n.endswith(".onnx")]
                if not members:
                    print("%s: no .onnx member" % path)
                    ok = False
                for name in members:
                    ok = check_control_flow("%s:%s" % (path, name), archive.read(name)) and ok
        else:
            with open(path, "rb") as f:
                ok = check_control_flow(path, f.read()) and ok
    return ok


def member(name):
    info = zipfile.ZipInfo(PACKAGE + "/" + name, date_time=(1980, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.create_system = 3
    info.external_attr = 0o644 << 16
    return info


def package(files, path, counts=None, config=True):
    with zipfile.ZipFile(path, "w") as archive:
        if config:
            archive.writestr(member("config.json"), json.dumps(config_json(counts), indent=4) + "\n")
        for name, data in files:
            archive.writestr(member(name), data)


def shifted_pair(width, height, dx, dy):
    import numpy as np

    rng = np.random.default_rng(221)
    pad = 32
    base = rng.random((3, height + 2 * pad, width + 2 * pad), dtype=np.float32)
    # Smooth noise has structure at several scales, which a flow model can match.
    for _ in range(3):
        base = (base + np.roll(base, 1, 1) + np.roll(base, -1, 1) + np.roll(base, 1, 2) + np.roll(base, -1, 2)) / 5
    base = (base - base.min()) / (base.max() - base.min()) * 255
    first = base[:, pad:pad + height, pad:pad + width]
    second = base[:, pad - dy:pad - dy + height, pad - dx:pad - dx + width]
    return first[None].copy(), second[None].copy()


def verify(model_path, iterations_list):
    import time

    import numpy as np
    import onnxruntime as ort

    session = ort.InferenceSession(model_path, providers=["CPUExecutionProvider"])
    print("inputs:", [(i.name, i.type, i.shape) for i in session.get_inputs()])
    print("outputs:", [(o.name, o.type, o.shape) for o in session.get_outputs()])
    width, height, dx, dy = 1024, 576, 7, -4
    first, second = shifted_pair(width, height, dx, dy)
    ok = True
    margin = 32
    for iterations in iterations_list:
        start = time.monotonic()
        (flow,) = session.run(["flow"], {"image1": first, "image2": second,
                                         "iterations": np.array([iterations], dtype=np.float32)})
        elapsed = time.monotonic() - start
        inner = flow[0, :, margin:-margin, margin:-margin]
        err = np.hypot(inner[0] - dx, inner[1] - dy)
        print("iterations %d: %.2f s, mean flow (%.3f, %.3f), mean EPE %.3f, median %.3f"
              % (iterations, elapsed, inner[0].mean(), inner[1].mean(), err.mean(), np.median(err)))
        if iterations >= 2 and np.median(err) > 0.25:
            ok = False
    return ok


def matches_torch(model_source, model, iterations_list):
    """Whether the ONNX graph (a path or the serialized model) gives what SEA-RAFT's own forward gives at each
    iteration count."""
    import numpy as np
    import onnxruntime as ort
    import torch

    session = ort.InferenceSession(model_source, providers=["CPUExecutionProvider"])
    first, second = shifted_pair(384, 256, 3, 2)
    ok = True
    for iterations in iterations_list:
        (flow,) = session.run(["flow"], {"image1": first, "image2": second,
                                         "iterations": np.array([iterations], dtype=np.float32)})
        reference = model(torch.from_numpy(first), torch.from_numpy(second), iters=iterations,
                          test_mode=True)["final"].numpy()
        diff = float(np.abs(flow - reference).max())
        print("iterations %d: largest difference from the PyTorch model %.2e px" % (iterations, diff))
        if diff > 1e-3:
            ok = False
    return ok


def max_rel(reference, got):
    import numpy as np

    return float(np.max(np.abs(reference.astype(np.float64) - got)) / max(float(np.max(np.abs(reference))), 1e-12))


def matches_loop(loop_bytes, variants):
    """Whether each unrolled model (count, path, largest relative difference, form) gives what the Loop model
    gives with iterations=count, on a seeded pair and on the shifted pair, and whether its flow on the shifted
    pair matches the shift."""
    import time

    import numpy as np
    import onnxruntime as ort

    rng = np.random.default_rng(8)
    seeded = tuple((rng.random((1, 3, 256, 384), dtype=np.float32) * 255) for _ in range(2))
    width, height, dx, dy = 1024, 576, 7, -4
    pairs = [("seeded 384x256", seeded), ("shifted %dx%d" % (width, height), shifted_pair(width, height, dx, dy))]
    margin = 32
    reference = ort.InferenceSession(loop_bytes, providers=["CPUExecutionProvider"])
    ok = True
    for count, path, tolerance, form in variants:
        session = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
        print("%s inputs:" % os.path.basename(path), [(i.name, i.type, i.shape) for i in session.get_inputs()])
        for label, (first, second) in pairs:
            start = time.monotonic()
            (expected,) = reference.run(["flow"], {"image1": first, "image2": second,
                                                   "iterations": np.array([count], dtype=np.float32)})
            loop_time = time.monotonic() - start
            start = time.monotonic()
            (flow,) = session.run(["flow"], {"image1": first, "image2": second})
            unrolled_time = time.monotonic() - start
            rel = max_rel(expected, flow)
            line = ("iterations %d, %s form, %s: max rel %.2e against the Loop model (Loop %.2f s, unrolled %.2f s)"
                    % (count, form, label, rel, loop_time, unrolled_time))
            if rel > tolerance:
                ok = False
                line += ", over %.0e" % tolerance
            if label.startswith("shifted"):
                inner = flow[0, :, margin:-margin, margin:-margin]
                err = np.hypot(inner[0] - dx, inner[1] - dy)
                line += ", mean EPE %.3f, median %.3f" % (err.mean(), np.median(err))
                if count >= 2 and np.median(err) > 0.25:
                    ok = False
                    line += ", off the shift"
            print(line)
    return ok


def unroll_counts(text):
    try:
        counts = sorted({int(t) for t in text.split(",")})
    except ValueError:
        raise argparse.ArgumentTypeError("not a comma-separated list of counts: %r" % text)
    if not counts or counts[0] < 1:
        raise argparse.ArgumentTypeError("counts must be 1 or more: %r" % text)
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--weights", help="Tartan-C-T-TSKH-spring540x960-M model.safetensors")
    parser.add_argument("--sea-raft", help="SEA-RAFT checkout at %s" % SEA_RAFT_COMMIT)
    parser.add_argument("--out", default=".", help="folder the package is written to")
    parser.add_argument("--unroll", type=unroll_counts, metavar="K[,K...]",
                        help="export the step unrolled, one %s per count, instead of the Loop model" % UNROLLED_FILE)
    parser.add_argument("--verify", action="store_true", help="check the model with ONNX Runtime on the CPU")
    parser.add_argument("--check-control-flow", nargs="+", metavar="FILE",
                        help="only check these .onnx files or packages for Loop, If and Scan nodes")
    parser.add_argument("--self-test", action="store_true",
                        help="only check the converter rewrite on a small synthetic graph (needs onnx and numpy)")
    args = parser.parse_args()

    if args.check_control_flow:
        return 0 if check_control_flow_files(args.check_control_flow) else 1
    if args.self_test:
        return 0 if self_test() else 1
    if not args.weights or not args.sea_raft:
        parser.error("--weights and --sea-raft are required")

    import onnx
    import torch

    if sha256_file(args.weights) != WEIGHTS_SHA256:
        sys.exit("%s: sha256 is not %s" % (args.weights, WEIGHTS_SHA256))
    for module, pinned in ((torch, TORCH_VERSION), (onnx, ONNX_VERSION)):
        if module.__version__.split("+")[0] != pinned:
            print("warning: %s %s, not %s: the package may not be byte-identical"
                  % (module.__name__, module.__version__, pinned), file=sys.stderr)

    model = load_model(args.weights, args.sea_raft)
    piece_bytes = [piece.SerializeToString() for piece in export_pieces(model)]
    fresh = lambda: [onnx.load_from_string(b) for b in piece_bytes]
    loop_bytes = join(*fresh())
    sources = []
    if args.unroll:
        files = [(UNROLLED_FILE % count, join_unrolled(*fresh(), count)) for count in args.unroll]
        sources = [(NCNN_SOURCE_FILE % count, join_unrolled(*fresh(), count, alternate=True))
                   for count in args.unroll]
    else:
        files = [(MODEL_FILE, loop_bytes)]
    os.makedirs(args.out, exist_ok=True)
    paths = {}
    for name, data in files + sources:
        path = os.path.join(args.out, name)
        with open(path, "wb") as f:
            f.write(data)
        paths[name] = path
        print("%s: %d bytes, sha256 %s" % (path, len(data), hashlib.sha256(data).hexdigest()))
    archives = [(os.path.join(args.out, PACKAGE + ".dtmodel"), files, True)]
    if sources:
        archives.append((os.path.join(args.out, NCNN_SOURCES), sources, False))
    for archive, members, config in archives:
        package(members, archive, args.unroll, config)
        print("%s: %d bytes, sha256 %s" % (archive, os.path.getsize(archive), sha256_file(archive)))

    if not args.verify:
        return 0
    if not matches_torch(loop_bytes, model, [0, 1, 4, 8]):
        sys.exit("the ONNX model does not match the PyTorch model")
    if args.unroll:
        variants = []
        for count in args.unroll:
            variants += [(count, paths[UNROLLED_FILE % count], STANDARD_MAX_REL, "standard"),
                         (count, paths[NCNN_SOURCE_FILE % count], UNROLL_MAX_REL, "ncnn-source")]
        if not matches_loop(loop_bytes, variants):
            sys.exit("an unrolled model does not match the Loop model, or its flow does not match the shift")
    elif not verify(paths[MODEL_FILE], [0, 1, 2, 4, 6, 8, 12]):
        sys.exit("the flow on the shifted pair does not match the shift")
    ok = True
    for (name, data) in files + sources:
        ok = check_control_flow(name, data) and ok
    if not ok:
        sys.exit("an exported model holds a Loop, If or Scan node")
    if args.unroll:
        for (name, data) in files:
            ok = check_converter(name, data, ncnn=False) and ok
        for (name, data) in sources:
            ok = check_converter(name, data) and ok
        if not ok:
            sys.exit("an unrolled model holds something its converter cannot convert")
    return 0


if __name__ == "__main__":
    sys.exit(main())

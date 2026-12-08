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

The unrolled models are also rewritten into forms pnnx and ncnn convert: no
tensor above rank 4, no reduction taking its axes as an input, no Expand to a
computed shape, no Pad without a mode, and no Reshape whose shape Concat has a
constant part longer than one element (pnnx keeps such a part as an operand and
its batch-index pass then fails to parse the shape). The four correlation
volumes drop a rank-6 Reshape and Transpose that only move a size-1 axis and
build their shape from one-element constants. The convex upsampler's rank-7
softmax, unfold and ReduceSum become a rank-4 Softmax, Slices of the padded
flow, Mul and Add per neighbour and a DepthToSpace, and its Pad gets an explicit
constant mode. Each step's coordinate grid, a meshgrid Expanded to the flow's
size, stacked, Tiled over the batch and added to the flow, becomes each Range
reshaped to a row or column, added to its flow channel by broadcasting, and the
two channels concatenated. The rewrite moves the same values and sums the nine
neighbours in order, so it can differ from the original only in summation order.

The package is a zip laid out like a darktable-ai release asset, with fixed
timestamps, so with the same weights and the same torch and onnx versions
(TORCH_VERSION, ONNX_VERSION) a second run writes a byte-identical file.
--verify runs the exported model with ONNX Runtime on the CPU. It fails
unless the flow matches SEA-RAFT's own PyTorch forward on a 384x256 pair, at
several iteration counts, and unless on a 1024x576 pair whose second image is
the first shifted, the flow matches the shift. With --unroll it instead fails
unless each model_i<K>.onnx matches the Loop model run with iterations=K, at a
largest difference of at most UNROLL_MAX_REL of the reference's largest
magnitude, on a seeded 384x256 pair and on the shifted 1024x576 pair. Either way
it then fails if any graph or subgraph of an exported model holds a Loop, If or
Scan node, naming each one, so --verify without --unroll always fails on the
Loop. With --unroll it last fails if, after strict shape inference, a model
holds a tensor above rank 4 or of unknown rank, a reduction with axes as an
input, an Expand to a computed shape, a Pad without a mode or with computed pads,
or a Reshape shape Concat with a constant part longer than one element. --check-control-flow runs only the control-flow check, on .onnx files or
on the .onnx members of packages, and needs only onnx. --self-test runs the
converter rewrite on a small graph built like the export's correlation,
upsampler and coordinate grid and fails unless the result passes that check and gives
identical outputs under onnx's reference evaluator; it needs only onnx and
numpy.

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
UNROLL_MAX_REL = 1e-5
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


def join_unrolled(enc, stp, hd, count):
    """The pieces as one graph with count copies of the step in sequence instead of a Loop."""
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
                  rewrite=lambda model: converter_rewrite(model, grids=count))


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
        import onnx

        self.model = model
        self.graph = model.graph
        inferred = onnx.shape_inference.infer_shapes(model)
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

    def replace(self, old, new_nodes):
        """Puts new_nodes, which must produce old's outputs, where old was."""
        nodes = list(self.graph.node)
        at = next(i for i, node in enumerate(nodes) if list(node.output) == list(old.output))
        del self.graph.node[:]
        self.graph.node.extend(nodes[:at] + new_nodes + nodes[at + 1:])
        self.index()

    def prune(self):
        """Drops the nodes and initializers no graph output depends on."""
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


def rewrite_coords_grid(s):
    """Rewrites coords_grid(N, H, W) + flow in each refinement step without Expand. The export computes it as
      x, y  = Expand(Reshape(Range(0, W, 1), [1, W]), [H, W]), Expand(Reshape(Range(0, H, 1), [H, 1]), [H, W])
      grid  = Tile(Expand(Unsqueeze(Cast(Concat(x[None], y[None]), float), 0), ones(4)), [N, 1, 1, 1])
      out   = grid + flow                                                  flow: [N, 2, H, W]
    with Expands whose shape is computed, which pnnx does not convert. The rewrite adds the Range as a
    [1, 1, 1, W] row to flow channel 0 and as a [1, 1, H, 1] column to flow channel 1 and concatenates the two,
    letting the Add broadcast what the Expands and the Tile spelled out; every element is the same sum."""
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
        lines = []
        for part, axis in zip(concat.input, (1, 0)):
            one = s.producer(part, "Unsqueeze")
            grid = s.producer(one.input[0], "Expand") if one is not None else None
            line = grid_line(s, grid, axis) if grid is not None and s.ints(one.input[1]) == [0] else None
            lines.append((grid, line))
        if any(line is None for _, line in lines):
            continue
        (x_grid, (x_range, x_length)), (y_grid, (y_range, y_length)) = lines
        if (x_grid.input[1] != y_grid.input[1] or s.shape_parts(x_grid.input[1]) != [y_length, x_length] or
                range_limit_dims(s, x_range, flow) != [3] or range_limit_dims(s, y_range, flow) != [2]):
            continue

        prefix = add.name + "_grid/"
        new = [int_constant(prefix + "row_shape", [1, 1, 1, -1]), int_constant(prefix + "column_shape", [1, 1, -1, 1])]
        sums = []
        for c, (rng, shape) in enumerate(((x_range, "row_shape"), (y_range, "column_shape"))):
            n = prefix + "c%d" % c
            new += [helper.make_node("Reshape", [rng.output[0], prefix + shape], [n + "_index"], name=n + "_index"),
                    helper.make_node("Cast", [n + "_index"], [n + "_coord"], name=n + "_coord", to=TensorProto.FLOAT),
                    int_constant(n + "_starts", [c]), int_constant(n + "_ends", [c + 1]), int_constant(n + "_axes", [1]),
                    helper.make_node("Slice", [flow, n + "_starts", n + "_ends", n + "_axes"], [n + "_flow"],
                                     name=n + "_flow")]
            operands = [n + "_coord", n + "_flow"] if grid_first else [n + "_flow", n + "_coord"]
            new.append(helper.make_node("Add", operands, [n + "_sum"], name=n + "_sum"))
            sums.append(n + "_sum")
        new.append(helper.make_node("Concat", sums, list(add.output), name=prefix + "concat", axis=1))
        s.replace(add, new)
        count += 1
    return count


def converter_rewrite(model, correlations=4, upsamplers=1, grids=1):
    """Rewrites the rank-6 correlation volumes and the rank-7 convex upsampler at rank 4 or below, and each step's
    coordinate grid without Expand, for converters (pnnx and ncnn) that take no tensor above rank 4, write a
    reduction whose axes are an input as one over no axes and convert no Expand to a computed shape. Exits unless
    it finds the expected numbers of correlation volumes, upsamplers and grids."""
    s = Surgery(model)
    found = (flatten_correlation(s), rewrite_upsampler(s), rewrite_coords_grid(s))
    s.prune()
    expected = (correlations, upsamplers, grids)
    if found != expected:
        sys.exit("converter rewrite: found %d correlation volumes, %d upsamplers and %d coordinate grids, "
                 "expected %d, %d and %d" % (found + expected))


def converter_problems(model_bytes):
    """In the top-level graph: each tensor above rank 4 or of unknown rank after strict shape inference, each
    reduction whose axes are an input, each Expand to a computed shape, each Pad without a mode attribute or with
    computed pads, and each Reshape whose shape is a Concat with a constant part of more than one element."""
    import onnx

    model = onnx.shape_inference.infer_shapes(onnx.load_from_string(model_bytes), strict_mode=True, data_prop=True)
    ranks = {}
    for value in list(model.graph.value_info) + list(model.graph.input) + list(model.graph.output):
        tensor = value.type.tensor_type
        ranks[value.name] = len(tensor.shape.dim) if tensor.HasField("shape") else None
    constants = {init.name: init.dims for init in model.graph.initializer}
    producers = {}
    for node in model.graph.node:
        for name in node.output:
            producers[name] = node
        value = attribute(node, "value") if node.op_type == "Constant" else None
        if value is not None:
            constants[node.output[0]] = value.dims
    problems = []
    for init in model.graph.initializer:
        if len(init.dims) > 4:
            problems.append("initializer %s has rank %d" % (init.name, len(init.dims)))
    for node in model.graph.node:
        if node.op_type.startswith("Reduce") and len(node.input) > 1 and node.input[1]:
            problems.append("%s %s takes its axes as an input" % (node.op_type, node.name))
        if node.op_type == "Expand" and node.input[1] not in constants:
            problems.append("Expand %s expands to a computed shape" % node.name)
        if node.op_type == "Pad":
            if attribute(node, "mode") is None:
                problems.append("Pad %s has no mode attribute" % node.name)
            if any(name and name not in constants for name in node.input[1:]):
                problems.append("Pad %s takes computed pads or value" % node.name)
        if node.op_type == "Reshape" and node.input[1] in producers and producers[node.input[1]].op_type == "Concat":
            for part in producers[node.input[1]].input:
                if part in constants and list(constants[part]) != [1]:
                    problems.append("Reshape %s: its shape Concat takes %s, a constant of shape %s"
                                    % (node.name, part, list(constants[part])))
        for name in node.output:
            if not name:
                continue
            rank = ranks.get(name)
            if rank is None:
                problems.append("%s %s: %s has unknown rank" % (node.op_type, node.name, name))
            elif rank > 4:
                problems.append("%s %s: %s has rank %d" % (node.op_type, node.name, name, rank))
    return problems


def synthetic_model():
    """A small graph holding one correlation volume, one convex upsampler and one coordinate grid built op for op
    as the torch export builds them, with outputs corr, flow and coords."""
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
    flat = shape("c/flat", [b, 1, c, hw])
    left = node("Transpose", [node("Reshape", ["fmap1", flat], "c/f1")], "c/f1t", perm=[0, 1, 3, 2])
    volume = node("MatMul", [left, node("Reshape", ["fmap2", flat], "c/f2")], "c/matmul")
    six = node("Reshape", [volume, shape("c/six", [b, 1, h, w, h, w])], "c/r6")
    moved = node("Transpose", [six], "c/t6", perm=[0, 2, 3, 1, 4, 5])
    scale = node("Sqrt", [node("Cast", [c], "c/cast", to=TensorProto.FLOAT)], "c/sqrt")
    scaled = node("Div", [moved, scale], "c/div")
    d = [dim(scaled, i, "c/o%d" % i) for i in range(6)]
    lead = node("Mul", [node("Mul", [d[0], d[1]], "c/m01"), d[2]], "c/m012")
    node("Reshape", [scaled, shape("c/four", [lead, d[3], d[4], d[5]])], "corr")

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

    value = lambda name, dims: helper.make_tensor_value_info(name, TensorProto.FLOAT, dims)
    graph = helper.make_graph(
        nodes, "synthetic",
        [value("fmap1", [1, 4, "h", "w"]), value("fmap2", [1, 4, "h", "w"]), value("mask", [1, 576, "fh", "fw"]),
         value("flow8", [1, 2, "fh", "fw"]), value("step_flow", [1, 2, "gh", "gw"])],
        [value("corr", [None, 1, None, None]), value("flow", [1, 2, None, None]),
         value("coords", [None, 2, None, None])])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    return model


def self_test():
    """Whether the converter rewrite of the synthetic graph leaves nothing for the converter check to find and
    gives the same outputs as the original under onnx's reference evaluator, at several sizes."""
    import numpy as np
    import onnx
    from onnx.reference import ReferenceEvaluator

    original = synthetic_model()
    onnx.checker.check_model(original, full_check=True)
    rewritten = synthetic_model()
    converter_rewrite(rewritten, correlations=1, upsamplers=1, grids=1)
    onnx.checker.check_model(rewritten, full_check=True)
    ok = True
    problems = converter_problems(original.SerializeToString())
    for kind in ("has rank", "takes its axes", "Expand", "no mode attribute"):
        if not any(kind in problem for problem in problems):
            print("self-test: the converter check finds nothing with '%s' in the synthetic graph" % kind)
            ok = False
    ok = check_converter("self-test rewritten graph", rewritten.SerializeToString()) and ok
    reference, candidate = ReferenceEvaluator(original), ReferenceEvaluator(rewritten)
    rng = np.random.default_rng(5)
    for h, w, fh, fw, gh, gw in ((3, 5, 2, 3, 1, 1), (4, 4, 5, 4, 3, 5), (6, 7, 7, 6, 6, 4)):
        feeds = {"fmap1": rng.standard_normal((1, 4, h, w), dtype=np.float32),
                 "fmap2": rng.standard_normal((1, 4, h, w), dtype=np.float32),
                 "mask": rng.standard_normal((1, 576, fh, fw), dtype=np.float32) * 4,
                 "flow8": rng.standard_normal((1, 2, fh, fw), dtype=np.float32) * 3,
                 "step_flow": rng.standard_normal((1, 2, gh, gw), dtype=np.float32) * 3}
        expected = reference.run(None, feeds)
        got = candidate.run(None, feeds)
        for name, e, g in zip(("corr", "flow", "coords"), expected, got):
            if e.shape != g.shape:
                result = "shape %s, expected %s" % (g.shape, e.shape)
            elif np.array_equal(e, g):
                result = "shape %s, identical" % (g.shape,)
            else:
                result = "shape %s, max rel %.2e" % (g.shape, max_rel(e, g))
            print("self-test %dx%d, %dx%d, %dx%d %s: %s" % (w, h, fw, fh, gw, gh, name, result))
            ok = ok and result.endswith("identical")
    return ok


def check_converter(label, model_bytes):
    problems = converter_problems(model_bytes)
    for problem in problems:
        print("%s: %s" % (label, problem))
    if not problems:
        print("%s: no tensor above rank 4, no reduction with axes as an input, no Expand to a computed shape, no Pad "
              "without a mode or with computed pads, no Reshape shape Concat with a longer constant part" % label)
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


def package(files, path, counts=None):
    with zipfile.ZipFile(path, "w") as archive:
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
    """Whether each unrolled model (count, path) gives what the Loop model gives with iterations=count, on a
    seeded pair and on the shifted pair, and whether its flow on the shifted pair matches the shift."""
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
    for count, path in variants:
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
            line = ("iterations %d, %s: max rel %.2e against the Loop model (Loop %.2f s, unrolled %.2f s)"
                    % (count, label, rel, loop_time, unrolled_time))
            if rel > UNROLL_MAX_REL:
                ok = False
                line += ", over %.0e" % UNROLL_MAX_REL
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
    if args.unroll:
        files = [(UNROLLED_FILE % count, join_unrolled(*fresh(), count)) for count in args.unroll]
    else:
        files = [(MODEL_FILE, loop_bytes)]
    os.makedirs(args.out, exist_ok=True)
    paths = []
    for name, data in files:
        path = os.path.join(args.out, name)
        with open(path, "wb") as f:
            f.write(data)
        paths.append(path)
        print("%s: %d bytes, sha256 %s" % (path, len(data), hashlib.sha256(data).hexdigest()))
    archive = os.path.join(args.out, PACKAGE + ".dtmodel")
    package(files, archive, args.unroll)
    print("%s: %d bytes, sha256 %s" % (archive, os.path.getsize(archive), sha256_file(archive)))

    if not args.verify:
        return 0
    if not matches_torch(loop_bytes, model, [0, 1, 4, 8]):
        sys.exit("the ONNX model does not match the PyTorch model")
    if args.unroll:
        if not matches_loop(loop_bytes, list(zip(args.unroll, paths))):
            sys.exit("an unrolled model does not match the Loop model, or its flow does not match the shift")
    elif not verify(paths[0], [0, 1, 2, 4, 6, 8, 12]):
        sys.exit("the flow on the shifted pair does not match the shift")
    ok = True
    for (name, data) in files:
        ok = check_control_flow(name, data) and ok
    if not ok:
        sys.exit("an exported model holds a Loop, If or Scan node")
    if args.unroll:
        for (name, data) in files:
            ok = check_converter(name, data) and ok
        if not ok:
            sys.exit("an unrolled model holds something pnnx or ncnn cannot convert")
    return 0


if __name__ == "__main__":
    sys.exit(main())

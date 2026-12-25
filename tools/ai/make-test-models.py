#!/usr/bin/env python3
"""Write the tiny ONNX models Tests/Ai runs against the real OpenVINO.

usage: make-test-models.py [--out <dir>] [--check]

The models are committed under Tests/fixtures/ai, so building and testing never
need the onnx package; only regenerating them does (pip install onnx). Output
is deterministic: the same onnx release writes byte-identical files. --check
writes nothing and exits non-zero when a committed model differs from what
the script would write.

Every image model takes one NCHW input, 'image', and returns one output,
'output'. They use opset 17 and IR version 8, which OpenVINO's ONNX frontend
reads.
"""
import argparse
import importlib.util
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ncnn_fixtures

try:
    import onnx
    from onnx import TensorProto, helper
except ImportError:
    onnx = None

OPSET = 17
IR_VERSION = 8
PRODUCER = "Natron tools/ai/make-test-models.py"


def image_value(name, elem_type, height="height", width="width"):
    return helper.make_tensor_value_info(name, elem_type, [1, 3, height, width])


def model(name, nodes, inputs, outputs, initializers=()):
    graph = helper.make_graph(nodes, name, inputs, outputs, initializer=list(initializers))
    m = helper.make_model(graph,
                          opset_imports=[helper.make_opsetid("", OPSET)],
                          producer_name=PRODUCER,
                          ir_version=IR_VERSION)
    onnx.checker.check_model(m, full_check=True)
    return m


def identity(elem_type, name):
    return model(name,
                 [helper.make_node("Identity", ["image"], ["output"])],
                 [image_value("image", elem_type)],
                 [image_value("output", elem_type)])


def identity_fixed():
    # A model with a fixed 64x64 input: the tiler clamps its tiles to that size and pads smaller ones.
    return model("identity_64",
                 [helper.make_node("Identity", ["image"], ["output"])],
                 [image_value("image", TensorProto.FLOAT, 64, 64)],
                 [image_value("output", TensorProto.FLOAT, 64, 64)])


def scale2(elem_type, name):
    two = helper.make_tensor("two", elem_type, [], [2.0])
    return model(name,
                 [helper.make_node("Mul", ["image", "two"], ["output"])],
                 [image_value("image", elem_type)],
                 [image_value("output", elem_type)],
                 [two])


def upscale_nearest(factor):
    # Asymmetric coordinates with floor rounding: output pixel (x, y) is input pixel
    # (x/factor, y/factor).
    scales = helper.make_tensor("scales", TensorProto.FLOAT, [4], [1.0, 1.0, float(factor), float(factor)])
    resize = helper.make_node("Resize", ["image", "", "scales"], ["output"],
                              mode="nearest",
                              coordinate_transformation_mode="asymmetric",
                              nearest_mode="floor")
    return model("upscale%d_nearest" % factor,
                 [resize],
                 [image_value("image", TensorProto.FLOAT)],
                 [image_value("output", TensorProto.FLOAT, "height%d" % factor, "width%d" % factor)],
                 [scales])


def box_blur3():
    # A per-channel 3x3 mean whose zero padding darkens a tile's edge pixels, so a tiler that hands
    # the model no context past the image's edge shows there.
    weights = helper.make_tensor("weights", TensorProto.FLOAT, [3, 1, 3, 3], [1.0 / 9.0] * 27)
    blur = helper.make_node("Conv", ["image", "weights"], ["output"],
                            group=3, kernel_shape=[3, 3], pads=[1, 1, 1, 1])
    return model("box_blur3",
                 [blur],
                 [image_value("image", TensorProto.FLOAT)],
                 [image_value("output", TensorProto.FLOAT)],
                 [weights])


def upscale_blur3(factor, size=None):
    # box_blur3 followed by upscale_nearest: an upscaler whose every output pixel depends on its
    # source pixel's neighbours, so a tile placed, cropped or blended at the wrong scale shows.
    weights = helper.make_tensor("weights", TensorProto.FLOAT, [3, 1, 3, 3], [1.0 / 9.0] * 27)
    scales = helper.make_tensor("scales", TensorProto.FLOAT, [4], [1.0, 1.0, float(factor), float(factor)])
    blur = helper.make_node("Conv", ["image", "weights"], ["blurred"],
                            group=3, kernel_shape=[3, 3], pads=[1, 1, 1, 1])
    resize = helper.make_node("Resize", ["blurred", "", "scales"], ["output"],
                              mode="nearest",
                              coordinate_transformation_mode="asymmetric",
                              nearest_mode="floor")
    height, width = (size, size) if size else ("height", "width")
    out_height, out_width = (size * factor, size * factor) if size else ("height%d" % factor, "width%d" % factor)
    return model("upscale%d_blur3" % factor,
                 [blur, resize],
                 [image_value("image", TensorProto.FLOAT, height, width)],
                 [image_value("output", TensorProto.FLOAT, out_height, out_width)],
                 [weights, scales])


SLOW_CHAIN_LENGTH = 1000


def slow_chain():
    # OpenVINO only checks for a cancel between top-level nodes, and a Loop's whole body runs as one
    # node, so a model it must be able to stop is a long chain of separate, costly nodes instead.
    nodes = []
    previous = "input"
    for i in range(SLOW_CHAIN_LENGTH):
        name = "output" if i == SLOW_CHAIN_LENGTH - 1 else "product%d" % i
        nodes.append(helper.make_node("MatMul", [previous, "input"], [name]))
        previous = name
    return model("slow_chain",
                 nodes,
                 [helper.make_tensor_value_info("input", TensorProto.FLOAT, ["n", "n"])],
                 [helper.make_tensor_value_info("output", TensorProto.FLOAT, ["n", "n"])])


# Stand-ins for darktable-ai's two-graph "mask" models, at a 64-pixel input size. Their "features"
# are the image's channel mean, and their mask is that feature thresholded, so a bright object on a
# dark ground segments as itself wherever the prompt is. The decoders take the host-encoded prompts
# the re-exported models take, and use them, so a host that pads or encodes them wrongly changes the
# mask.
SEG_SIZE = 64
SEG_LOW = SEG_SIZE // 4

# SAM's prompt-encoder weights at a tiny size: G [2][4], point_embeddings [4][8], not_a_point [8].
SEG_PROMPT_FREQS = 4
SEG_PROMPT_DIM = 2 * SEG_PROMPT_FREQS
SEG_PROMPT_SLOTS = 32
SEG_GAUSSIAN = [[0.25, -0.5, 1.0, 0.125], [0.5, 0.75, -0.25, 2.0]]
SEG_LABEL_OFFSETS = [-0.5, 0.5, 0.25, -0.25]
SEG_POINT_EMBEDDINGS = [[o + 0.0625 * d for d in range(SEG_PROMPT_DIM)] for o in SEG_LABEL_OFFSETS]
SEG_NOT_A_POINT = [1.0 - 0.0625 * d for d in range(SEG_PROMPT_DIM)]

# The fake SAM object logits: 2 * image_embed + 0.25 * (the bias-weighted mean over prompt slots of
# the mean embedding) + 0.25 * has_mask_input * (the mean of mask_input). The gains keep every term
# small next to the image's, so the object still segments as itself.
SAM_IMAGE_GAIN = 2.0
SAM_PROMPT_GAIN = 0.25
SAM_FEEDBACK_GAIN = 0.25

# The fake SegNext logits: 40 (features - 0.5) + 10 (positive map - negative map) + 4 prev_mask.
SEGNEXT_CLICK_GAIN = 10.0
SEGNEXT_FEEDBACK_GAIN = 4.0


def sam_prompt_weights():
    """The weights file the C++ SamPromptWeights reader takes: "NPEW", version, dims, float32 arrays."""
    flat = [v for row in SEG_GAUSSIAN for v in row]
    flat += [v for row in SEG_POINT_EMBEDDINGS for v in row]
    flat += SEG_NOT_A_POINT
    return (b"NPEW" + struct.pack("<4I", 1, SEG_PROMPT_DIM, SEG_PROMPT_FREQS, len(SEG_LABEL_OFFSETS))
            + struct.pack("<%df" % len(flat), *flat))


def bench_module():
    """tools/ai/bench-inference.py, whose prompt encodings are the reference the host must match."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "bench-inference.py")
    spec = importlib.util.spec_from_file_location("bench_inference", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def seg_prompts_golden():
    """SAM embeddings and SegNext click maps for a few prompt sets, from the bench's reference."""
    import numpy as np
    bench = bench_module()
    weights = (np.array(SEG_GAUSSIAN, np.float32), np.array(SEG_POINT_EMBEDDINGS, np.float32),
               np.array(SEG_NOT_A_POINT, np.float32))
    sam_cases = [
        {"slots": 4, "inputSize": SEG_SIZE, "scale": 1.0, "points": [[0.0, 31.5, 1]]},
        {"slots": 6, "inputSize": SEG_SIZE, "scale": 0.5,
         "points": [[20.0, 40.0, 0], [100.0, 12.0, 2], [126.0, 90.0, 3]]},
    ]
    for case in sam_cases:
        emb, bias = bench.encode_sam_prompts([tuple(p) for p in case["points"]], weights, slots=case["slots"],
                                             input_size=case["inputSize"], scale=case["scale"])
        case["embeddings"] = [float(v) for v in emb.reshape(-1)]
        case["bias"] = [float(v) for v in bias.reshape(-1)]
    click_cases = [
        {"size": 16, "radius": 5, "scale": 1.0, "points": [[3.0, 2.0, 1], [12.25, 9.5, 0], [8.0, 8.0, 2]]},
        {"size": 16, "radius": 3, "scale": 0.5, "points": [[10.0, 20.0, 1], [11.0, 21.0, 1]]},
    ]
    for case in click_cases:
        maps = bench.click_maps([tuple(p) for p in case["points"]], size=case["size"], radius=case["radius"],
                                scale=case["scale"])
        case["positive"] = [int(i) for i in maps[0, 0].reshape(-1).nonzero()[0]]
        case["negative"] = [int(i) for i in maps[0, 1].reshape(-1).nonzero()[0]]
    golden = {"weights": "seg-sam-prompt-encoder.bin", "sam": sam_cases, "clickMaps": click_cases}
    return (json.dumps(golden, indent=1, sort_keys=True) + "\n").encode("ascii")


def segnext_encoder():
    return model("fake_segnext_encoder",
                 [helper.make_node("ReduceMean", ["image"], ["image_feats"], axes=[1], keepdims=1)],
                 [image_value("image", TensorProto.FLOAT, SEG_SIZE, SEG_SIZE)],
                 [helper.make_tensor_value_info("image_feats", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE])])


def segnext_decoder():
    half = helper.make_tensor("half", TensorProto.FLOAT, [], [0.5])
    gain = helper.make_tensor("gain", TensorProto.FLOAT, [], [40.0])
    click_gain = helper.make_tensor("click_gain", TensorProto.FLOAT, [1, 2, 1, 1],
                                    [SEGNEXT_CLICK_GAIN, -SEGNEXT_CLICK_GAIN])
    channel_axis = helper.make_tensor("channel_axis", TensorProto.INT64, [1], [1])
    feedback_gain = helper.make_tensor("feedback_gain", TensorProto.FLOAT, [], [SEGNEXT_FEEDBACK_GAIN])
    return model("fake_segnext_decoder",
                 [helper.make_node("Sub", ["image_feats", "half"], ["centred"]),
                  helper.make_node("Mul", ["centred", "gain"], ["image_logits"]),
                  helper.make_node("Mul", ["click_maps", "click_gain"], ["signed_clicks"]),
                  helper.make_node("ReduceSum", ["signed_clicks", "channel_axis"], ["click_logits"], keepdims=1),
                  helper.make_node("Mul", ["prev_mask", "feedback_gain"], ["feedback_logits"]),
                  helper.make_node("Add", ["image_logits", "click_logits"], ["prompted"]),
                  helper.make_node("Add", ["prompted", "feedback_logits"], ["logits"]),
                  helper.make_node("Sigmoid", ["logits"], ["mask"])],
                 [helper.make_tensor_value_info("image_feats", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE]),
                  helper.make_tensor_value_info("click_maps", TensorProto.FLOAT, [1, 2, SEG_SIZE, SEG_SIZE]),
                  helper.make_tensor_value_info("prev_mask", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE])],
                 [helper.make_tensor_value_info("mask", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE])],
                 [half, gain, click_gain, channel_axis, feedback_gain])


def sam_encoder():
    # Outputs in another order, and under a longer name, than the decoder takes them.
    return model("fake_sam_encoder",
                 [helper.make_node("Identity", ["image"], ["high_res_feats_0"]),
                  helper.make_node("ReduceMean", ["image"], ["image_embeddings"], axes=[1], keepdims=1)],
                 [image_value("image", TensorProto.FLOAT, SEG_SIZE, SEG_SIZE)],
                 [image_value("high_res_feats_0", TensorProto.FLOAT, SEG_SIZE, SEG_SIZE),
                  helper.make_tensor_value_info("image_embeddings", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE])])


def sam_masks(object_logits, dynamic=False):
    """Three logit masks, the inverse, the object and nothing, with an IoU head that always picks
    the object, and their 4x4 max-pool as the low-resolution masks, whose size is symbolic when dynamic."""
    neg = helper.make_tensor("neg", TensorProto.FLOAT, [], [-SAM_IMAGE_GAIN])
    zero = helper.make_tensor("zero", TensorProto.FLOAT, [], [0.0])
    iou = helper.make_tensor("iou", TensorProto.FLOAT, [1, 3], [0.2, 0.9, 0.5])
    nodes = [helper.make_node("Mul", ["image_embed", "neg"], ["inverse"]),
             helper.make_node("Mul", ["image_embed", "zero"], ["nothing"]),
             helper.make_node("Concat", ["inverse", object_logits, "nothing"], ["masks"], axis=1),
             helper.make_node("Identity", ["iou"], ["iou_predictions"]),
             helper.make_node("MaxPool", ["masks"], ["low_res_masks"], kernel_shape=[4, 4], strides=[4, 4])]
    outputs = [helper.make_tensor_value_info("masks", TensorProto.FLOAT, [1, 3, SEG_SIZE, SEG_SIZE]),
               helper.make_tensor_value_info("iou_predictions", TensorProto.FLOAT, [1, 3]),
               helper.make_tensor_value_info("low_res_masks", TensorProto.FLOAT,
                                              [1, 3, "low_h", "low_w"] if dynamic else [1, 3, SEG_LOW, SEG_LOW])]
    return nodes, outputs, [neg, zero, iou]


def sam_feature_inputs():
    return [helper.make_tensor_value_info("image_embed", TensorProto.FLOAT, [1, 1, SEG_SIZE, SEG_SIZE]),
            image_value("high_res_feats_0", TensorProto.FLOAT, SEG_SIZE, SEG_SIZE)]


def sam_feedback_inputs(dynamic=False):
    return [helper.make_tensor_value_info("mask_input", TensorProto.FLOAT,
                                          [1, 1, "mask_h", "mask_w"] if dynamic else [1, 1, SEG_LOW, SEG_LOW]),
            helper.make_tensor_value_info("has_mask_input", TensorProto.FLOAT, [1])]


def sam_decoder(dynamic=False):
    # With dynamic, every size of the prompt and mask inputs and of low_res_masks is symbolic, which
    # OpenVINO reports as -1, as a decoder exported with dynamic axes does.
    # softmax(sparse_bias) weighs the slots as attention under the additive key mask does: live
    # slots equally, padding slots (bias -1e4) by an exact 0.
    image_gain = helper.make_tensor("image_gain", TensorProto.FLOAT, [], [SAM_IMAGE_GAIN])
    prompt_gain = helper.make_tensor("prompt_gain", TensorProto.FLOAT, [], [SAM_PROMPT_GAIN])
    feedback_gain = helper.make_tensor("feedback_gain", TensorProto.FLOAT, [], [SAM_FEEDBACK_GAIN])
    slot_axis = helper.make_tensor("slot_axis", TensorProto.INT64, [1], [1])
    nodes = [helper.make_node("Mul", ["image_embed", "image_gain"], ["image_logits"]),
             helper.make_node("Softmax", ["sparse_bias"], ["slot_weights"], axis=-1),
             helper.make_node("Unsqueeze", ["slot_weights", "slot_axis"], ["slot_row"]),
             helper.make_node("MatMul", ["slot_row", "sparse_embeddings"], ["pooled"]),
             helper.make_node("ReduceMean", ["pooled"], ["prompt_mean"], axes=[1, 2], keepdims=1),
             helper.make_node("Mul", ["prompt_mean", "prompt_gain"], ["prompt_logits"]),
             helper.make_node("ReduceMean", ["mask_input"], ["feedback_mean"], axes=[1, 2, 3], keepdims=1),
             helper.make_node("Mul", ["feedback_mean", "has_mask_input"], ["feedback_on"]),
             helper.make_node("Mul", ["feedback_on", "feedback_gain"], ["feedback_logits"]),
             helper.make_node("Add", ["image_logits", "prompt_logits"], ["prompted"]),
             helper.make_node("Add", ["prompted", "feedback_logits"], ["object"])]
    mask_nodes, outputs, mask_initializers = sam_masks("object", dynamic)
    embeddings_shape = ["batch", "slots", "embed"] if dynamic else [1, SEG_PROMPT_SLOTS, SEG_PROMPT_DIM]
    bias_shape = ["batch", "slots"] if dynamic else [1, SEG_PROMPT_SLOTS]
    return model("fake_sam_decoder_dynamic" if dynamic else "fake_sam_decoder",
                 nodes + mask_nodes,
                 sam_feature_inputs()
                 + [helper.make_tensor_value_info("sparse_embeddings", TensorProto.FLOAT, embeddings_shape),
                    helper.make_tensor_value_info("sparse_bias", TensorProto.FLOAT, bias_shape)]
                 + sam_feedback_inputs(dynamic),
                 outputs,
                 [image_gain, prompt_gain, feedback_gain, slot_axis] + mask_initializers)


def sam_decoder_points():
    # The decoder signature before host prompt encoding, which the Segmenter must refuse.
    image_gain = helper.make_tensor("image_gain", TensorProto.FLOAT, [], [SAM_IMAGE_GAIN])
    mask_nodes, outputs, mask_initializers = sam_masks("object")
    return model("fake_sam_decoder_points",
                 [helper.make_node("Mul", ["image_embed", "image_gain"], ["object"])] + mask_nodes,
                 sam_feature_inputs()
                 + [helper.make_tensor_value_info("point_coords", TensorProto.FLOAT, [1, "points", 2]),
                    helper.make_tensor_value_info("point_labels", TensorProto.FLOAT, [1, "points"])]
                 + sam_feedback_inputs(),
                 outputs,
                 [image_gain] + mask_initializers)


# The constant flow flow-constant.onnx returns, in pixels: dx then dy.
FLOW_DX = 2.5
FLOW_DY = -1.5


def flow_constant():
    # A RAFT-shaped model: two images in, [1, 2, height, width] flow out, the same everywhere.
    # Only the images' size reaches the output, so tests check geometry and not quality.
    tail = helper.make_tensor("tail_start", TensorProto.INT64, [1], [2])
    tail_end = helper.make_tensor("tail_end", TensorProto.INT64, [1], [4])
    head = helper.make_tensor("flow_head", TensorProto.INT64, [2], [1, 2])
    zero = helper.make_tensor("zero", TensorProto.FLOAT, [1], [0.0])
    offset = helper.make_tensor("offset", TensorProto.FLOAT, [1, 2, 1, 1], [FLOW_DX, FLOW_DY])
    return model("flow_constant",
                 [helper.make_node("Shape", ["image1"], ["dims"]),
                  helper.make_node("Slice", ["dims", "tail_start", "tail_end"], ["size"]),
                  helper.make_node("Concat", ["flow_head", "size"], ["flow_dims"], axis=0),
                  helper.make_node("ConstantOfShape", ["flow_dims"], ["zeros"], value=zero),
                  helper.make_node("Add", ["zeros", "offset"], ["flow"])],
                 [image_value("image1", TensorProto.FLOAT), image_value("image2", TensorProto.FLOAT)],
                 [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
                 [tail, tail_end, head, offset])

# flow-order.onnx's gain per unit of brightness difference: dx and dy per 1 of (mean image2 - mean image1)
# at the model's 0..255 input scale.
FLOW_ORDER_GAIN_DX = 1.0 / 255.0
FLOW_ORDER_GAIN_DY = 2.0 / 255.0


def flow_order():
    # The flow is the same everywhere and equals gain * (mean of image2 - mean of image1), so
    # feeding the images in the other order flips its sign.
    zero = helper.make_tensor("zero", TensorProto.FLOAT, [1], [0.0])
    gain = helper.make_tensor("gain", TensorProto.FLOAT, [1, 2, 1, 1], [FLOW_ORDER_GAIN_DX, FLOW_ORDER_GAIN_DY])
    tail = helper.make_tensor("tail_start", TensorProto.INT64, [1], [2])
    tail_end = helper.make_tensor("tail_end", TensorProto.INT64, [1], [4])
    head = helper.make_tensor("flow_head", TensorProto.INT64, [2], [1, 2])
    return model("flow_order",
                 [helper.make_node("Shape", ["image1"], ["dims"]),
                  helper.make_node("Slice", ["dims", "tail_start", "tail_end"], ["size"]),
                  helper.make_node("Concat", ["flow_head", "size"], ["flow_dims"], axis=0),
                  helper.make_node("ConstantOfShape", ["flow_dims"], ["zeros"], value=zero),
                  helper.make_node("ReduceMean", ["image1"], ["mean1"], axes=[1, 2, 3], keepdims=1),
                  helper.make_node("ReduceMean", ["image2"], ["mean2"], axes=[1, 2, 3], keepdims=1),
                  helper.make_node("Sub", ["mean2", "mean1"], ["difference"]),
                  helper.make_node("Mul", ["difference", "gain"], ["scaled"]),
                  helper.make_node("Add", ["zeros", "scaled"], ["flow"])],
                 [image_value("image1", TensorProto.FLOAT), image_value("image2", TensorProto.FLOAT)],
                 [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
                 [tail, tail_end, head, gain])


def flow_position():
    # dx is the column and dy the row of each pixel of the padded input, so a flow cropped at the
    # wrong offset, or read from the wrong channel, differs from the pixel's own coordinates.
    zero = helper.make_tensor("zero_f", TensorProto.FLOAT, [], [0.0])
    one = helper.make_tensor("one_f", TensorProto.FLOAT, [], [1.0])
    height_start = helper.make_tensor("height_start", TensorProto.INT64, [1], [2])
    height_end = helper.make_tensor("height_end", TensorProto.INT64, [1], [3])
    width_start = helper.make_tensor("width_start", TensorProto.INT64, [1], [3])
    width_end = helper.make_tensor("width_end", TensorProto.INT64, [1], [4])
    axes = helper.make_tensor("squeeze_axes", TensorProto.INT64, [1], [0])
    column_shape = helper.make_tensor("column_shape", TensorProto.INT64, [4], [1, 1, 1, -1])
    row_shape = helper.make_tensor("row_shape", TensorProto.INT64, [4], [1, 1, -1, 1])
    only_x = helper.make_tensor("only_x", TensorProto.FLOAT, [1, 2, 1, 1], [1.0, 0.0])
    only_y = helper.make_tensor("only_y", TensorProto.FLOAT, [1, 2, 1, 1], [0.0, 1.0])
    return model("flow_position",
                 [helper.make_node("Shape", ["image1"], ["dims"]),
                  helper.make_node("Slice", ["dims", "height_start", "height_end"], ["height_1"]),
                  helper.make_node("Slice", ["dims", "width_start", "width_end"], ["width_1"]),
                  helper.make_node("Squeeze", ["height_1", "squeeze_axes"], ["height"]),
                  helper.make_node("Squeeze", ["width_1", "squeeze_axes"], ["width"]),
                  helper.make_node("Cast", ["height"], ["height_f"], to=TensorProto.FLOAT),
                  helper.make_node("Cast", ["width"], ["width_f"], to=TensorProto.FLOAT),
                  helper.make_node("Range", ["zero_f", "width_f", "one_f"], ["columns"]),
                  helper.make_node("Range", ["zero_f", "height_f", "one_f"], ["rows"]),
                  helper.make_node("Reshape", ["columns", "column_shape"], ["columns_4d"]),
                  helper.make_node("Reshape", ["rows", "row_shape"], ["rows_4d"]),
                  helper.make_node("Mul", ["columns_4d", "only_x"], ["x_part"]),
                  helper.make_node("Mul", ["rows_4d", "only_y"], ["y_part"]),
                  helper.make_node("Add", ["x_part", "y_part"], ["flow"])],
                 [image_value("image1", TensorProto.FLOAT), image_value("image2", TensorProto.FLOAT)],
                 [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
                 [zero, one, height_start, height_end, width_start, width_end, axes, column_shape, row_shape,
                  only_x, only_y])


# flow-iterations.onnx's flow per refinement iteration it is given: dx then dy.
FLOW_ITERATIONS_DX = 1.0
FLOW_ITERATIONS_DY = 2.0


def flow_iterations():
    # The two images and an 'iterations' float [1] input, as the packaged SEA-RAFT takes; the flow is
    # the same everywhere and proportional to the iteration count, so a test sees what reached it.
    tail = helper.make_tensor("tail_start", TensorProto.INT64, [1], [2])
    tail_end = helper.make_tensor("tail_end", TensorProto.INT64, [1], [4])
    head = helper.make_tensor("flow_head", TensorProto.INT64, [2], [1, 2])
    zero = helper.make_tensor("zero", TensorProto.FLOAT, [1], [0.0])
    per = helper.make_tensor("per_iteration", TensorProto.FLOAT, [1, 2, 1, 1], [FLOW_ITERATIONS_DX, FLOW_ITERATIONS_DY])
    return model("flow_iterations",
                 [helper.make_node("Shape", ["image1"], ["dims"]),
                  helper.make_node("Slice", ["dims", "tail_start", "tail_end"], ["size"]),
                  helper.make_node("Concat", ["flow_head", "size"], ["flow_dims"], axis=0),
                  helper.make_node("ConstantOfShape", ["flow_dims"], ["zeros"], value=zero),
                  helper.make_node("Mul", ["iterations", "per_iteration"], ["offset"]),
                  helper.make_node("Add", ["zeros", "offset"], ["flow"])],
                 [image_value("image1", TensorProto.FLOAT), image_value("image2", TensorProto.FLOAT),
                  helper.make_tensor_value_info("iterations", TensorProto.FLOAT, [1])],
                 [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
                 [tail, tail_end, head, per])


def flow_fixed(count):
    # An unrolled SEA-RAFT stand-in: the two images only, no 'iterations' input, and the flow of
    # flow-iterations.onnx at count iterations, so a test sees which variant ran.
    tail = helper.make_tensor("tail_start", TensorProto.INT64, [1], [2])
    tail_end = helper.make_tensor("tail_end", TensorProto.INT64, [1], [4])
    head = helper.make_tensor("flow_head", TensorProto.INT64, [2], [1, 2])
    zero = helper.make_tensor("zero", TensorProto.FLOAT, [1], [0.0])
    offset = helper.make_tensor("offset", TensorProto.FLOAT, [1, 2, 1, 1],
                                [count * FLOW_ITERATIONS_DX, count * FLOW_ITERATIONS_DY])
    return model("flow_i%d" % count,
                 [helper.make_node("Shape", ["image1"], ["dims"]),
                  helper.make_node("Slice", ["dims", "tail_start", "tail_end"], ["size"]),
                  helper.make_node("Concat", ["flow_head", "size"], ["flow_dims"], axis=0),
                  helper.make_node("ConstantOfShape", ["flow_dims"], ["zeros"], value=zero),
                  helper.make_node("Add", ["zeros", "offset"], ["flow"])],
                 [image_value("image1", TensorProto.FLOAT), image_value("image2", TensorProto.FLOAT)],
                 [helper.make_tensor_value_info("flow", TensorProto.FLOAT, [1, 2, "height", "width"])],
                 [tail, tail_end, head, offset])


MODELS = {
    "identity.onnx": lambda: identity(TensorProto.FLOAT, "identity"),
    "identity-fp16.onnx": lambda: identity(TensorProto.FLOAT16, "identity_fp16"),
    "identity-64.onnx": identity_fixed,
    "scale2.onnx": lambda: scale2(TensorProto.FLOAT, "scale2"),
    "scale2-fp16.onnx": lambda: scale2(TensorProto.FLOAT16, "scale2_fp16"),
    "upscale2-nearest.onnx": lambda: upscale_nearest(2),
    "upscale4-nearest.onnx": lambda: upscale_nearest(4),
    "box-blur3.onnx": box_blur3,
    "upscale2-blur3.onnx": lambda: upscale_blur3(2),
    "upscale4-blur3.onnx": lambda: upscale_blur3(4),
    "upscale2-blur3-64.onnx": lambda: upscale_blur3(2, 64),
    "slow-chain.onnx": slow_chain,
    "flow-constant.onnx": flow_constant,
    "flow-order.onnx": flow_order,
    "flow-position.onnx": flow_position,
    "flow-iterations.onnx": flow_iterations,
    "flow-i2.onnx": lambda: flow_fixed(2),
    "flow-i8.onnx": lambda: flow_fixed(8),
    "seg-segnext-encoder.onnx": segnext_encoder,
    "seg-segnext-decoder.onnx": segnext_decoder,
    "seg-sam-encoder.onnx": sam_encoder,
    "seg-sam-decoder.onnx": sam_decoder,
    "seg-sam-decoder-dynamic.onnx": lambda: sam_decoder(True),
    "seg-sam-decoder-points.onnx": sam_decoder_points,
}


def segnext_encoder_ncnn():
    # seg-segnext-encoder.onnx's channel mean, as a 1x1 convolution.
    net = ncnn_fixtures.Net()
    net.layer("Input", "image", [], ["image"], "0=%d 1=%d 2=3" % (SEG_SIZE, SEG_SIZE))
    net.convolution("mean", "image", "image_feats", 1, 3, 1, [1.0 / 3.0] * 3)
    return net.result()


def segnext_decoder_ncnn():
    # seg-segnext-decoder.onnx's mask: BinaryOp 0=1 subtracts, 0=2 multiplies, 0=0 adds, by the
    # scalar 2= under 1=1; the signed click sum is a 1x1 convolution over the two click maps.
    net = ncnn_fixtures.Net()
    for name, channels in (("image_feats", 1), ("click_maps", 2), ("prev_mask", 1)):
        net.layer("Input", name, [], [name], "0=%d 1=%d 2=%d" % (SEG_SIZE, SEG_SIZE, channels))
    net.layer("BinaryOp", "centre", ["image_feats"], ["centred"], "0=1 1=1 2=0.5")
    net.layer("BinaryOp", "gain", ["centred"], ["image_logits"], "0=2 1=1 2=40.0")
    net.convolution("clicks", "click_maps", "click_logits", 1, 2, 1, [SEGNEXT_CLICK_GAIN, -SEGNEXT_CLICK_GAIN])
    net.layer("BinaryOp", "feedback", ["prev_mask"], ["feedback_logits"], "0=2 1=1 2=%.1f" % SEGNEXT_FEEDBACK_GAIN)
    net.layer("BinaryOp", "prompt", ["image_logits", "click_logits"], ["prompted"], "0=0")
    net.layer("BinaryOp", "refine", ["prompted", "feedback_logits"], ["logits"], "0=0")
    net.layer("Sigmoid", "probability", ["logits"], ["mask"])
    return net.result()


# Each is written as <name>.ncnn.param and <name>.ncnn.bin. There is no float16 variant: ncnn
# stores a float32 model at half precision when the session asks for it.
NCNN_MODELS = {
    "identity": ncnn_fixtures.identity,
    "identity-64": lambda: ncnn_fixtures.identity(64, 64),
    "scale2": ncnn_fixtures.scale2,
    "upscale2-nearest": lambda: ncnn_fixtures.upscale_nearest(2),
    "upscale4-nearest": lambda: ncnn_fixtures.upscale_nearest(4),
    "slow-chain": ncnn_fixtures.slow_chain,
    "seg-segnext-encoder": segnext_encoder_ncnn,
    "seg-segnext-decoder": segnext_decoder_ncnn,
}


def outputs():
    """Every file to write, by name: ONNX models while onnx is importable, then the ncnn networks."""
    files = {}
    if onnx is None:
        print("onnx is not installed: leaving the .onnx models alone", file=sys.stderr)
    else:
        for name, make in MODELS.items():
            files[name] = make().SerializeToString(deterministic=True)
        files["seg-prompts-golden.json"] = seg_prompts_golden()
    files["seg-sam-prompt-encoder.bin"] = sam_prompt_weights()
    for name, make in NCNN_MODELS.items():
        param, weights = make()
        files[name + ".ncnn.param"] = param.encode("ascii")
        files[name + ".ncnn.bin"] = weights
    return files


def main():
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", default=os.path.join(root, "Tests", "fixtures", "ai"))
    parser.add_argument("--check", action="store_true",
                        help="compare against the files in --out instead of writing them")
    args = parser.parse_args()

    stale = []
    os.makedirs(args.out, exist_ok=True)
    for name, data in sorted(outputs().items()):
        path = os.path.join(args.out, name)
        if args.check:
            try:
                with open(path, "rb") as f:
                    if f.read() != data:
                        stale.append(name)
            except FileNotFoundError:
                stale.append(name)
            continue
        with open(path, "wb") as f:
            f.write(data)
        print(f"{path}: {len(data)} bytes")

    if stale:
        print("out of date: " + ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

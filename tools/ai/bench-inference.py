#!/usr/bin/env python3
"""Parity and timing of the converted models across inference engines.

usage: python3 -I bench-inference.py --converted <dir> [--out <dir>] [--models <id|package>,...]
                                     [--reps 3] [--tile-sizes 256,512] [--threads N]
                                     [--skip-vulkan] [--no-trim]
                                     [--fragment ncnn-manifest-fragment.json]
                                     [--parity-max-tol 3e-2] [--parity-mean-tol 2e-3]
                                     [--reference-manifest <ai_models.json>] [--reference-src <dir>]
       python3 -I bench-inference.py --self-test
       python3 -I bench-inference.py --refilter <bench-report.json> --fragment <fragment> [--out <dir>]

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
ort's output: max abs, max abs relative to the reference's largest magnitude, and mean abs relative
to the 99th percentile of the reference's magnitude. The warm-up run is the one checked. `ort-self` repeats ort; a
difference other than 0 is marked `nondet` in the markdown. With --reference-manifest it repeats the
reference graph instead and is labelled "(reference repeat)", not a determinism check of the candidate. A Vulkan device that is software
(llvmpipe) gets one run of the first case only, flagged `sw`, because its time says nothing about a
GPU. Where an engine cannot run a model the cell says why in one word: `unavailable`, `skipped`,
`not-converted` or `error`, and the report json has the message. A cell whose output holds NaN or
infinity says `NaN(n)` with the count, and its errors are infinite; so does a cell whose reference
holds them (`refNaN(n)`).

--threads defaults to the physical cores this process may run on, not the logical CPUs.

A model whose ONNX input has a fixed height and width that is image-to-image also gets one seeded
case at another tile size (`resized` in its label) on ncnn-cpu and ncnn-vk32 only, one run each,
checked against OpenVINO f32 with the model reshaped to that size, since ORT refuses a size the
graph does not declare. A converted net that cannot take the size shows `error` there. The sizes
come from the .onnx under src/, never from the ncnn param: a model converted with free spatial axes
(convert-ncnn-models.py's ncnnConvert or --free-spatial, e.g. BSRGAN x2) is run on ncnn at the ONNX's
fixed size, which is also the tile the upscale and denoise nodes cut for it (config.json's
input_sizes), and at the resized case's size.

With --fragment (the manifest fragment convert-ncnn-models.py wrote) the bench also writes
ncnn-manifest-fragment.parity-ok.json to --out. ncnn is the GPU engine, so a model is kept only when
ncnn-vk32 ran every case checked against ORT with finite output, max rel error at most
--parity-max-tol and mean rel error at most --parity-mean-tol; a vk32 cell that is unavailable or
skipped counts as not verified. ncnn-cpu is reported, not judged. Each kept entry gets `fp16` (ncnn's
default fp16 storage and arithmetic, ncnn-vk16, passes the same test) and `fp16Storage` (ncnn-vk16s
does), and `default` from the source manifest entry when the fragment lacks it. The defaults are the
node tests' tolerances on normalised values (kReferenceMaxTolerance and kReferenceMeanTolerance in
Tests/Native/NativeRawNeuralDenoise_Test.cpp). Reasons go to the report. --refilter applies the same
filter to a saved bench-report.json, with no engine run; cells from a report written before the mean
rel error was recorded are judged on max rel error alone, and the reason says so.

With --reference-manifest the reference is not the candidate's own ORT run: each model id is looked
up in that manifest and ORT CPU runs its original package, read from --reference-src/<package>/
(default <converted>/src), while every engine, ORT included, runs the --manifest package under
<converted>/src and is compared to that reference. Where the two are the same file the bench behaves
as without the option. A decoder whose inputs changed gets the same prompts in both layouts: the
original takes point_coords and point_labels with the host's (0,0)/-1 point appended; a re-exported
SAM decoder takes sparse_embeddings and sparse_bias encoded as the host does it from the package's
prompt_encoder weights file, a re-exported SegNext decoder takes click_maps. Both decoders are fed
the original encoder's outputs. The resized cases keep their own OpenVINO reference. The reference's
own ORT CPU run is timed like the other engines and kept in the report as `ort-reference`.

A --manifest entry may name, per model file, a different reference file and extra reference inputs:
    "referenceFiles": {"model_i2.onnx": {"file": "model.onnx", "feeds": {"iterations": [2]}}}
compares model_i2.onnx with the reference package's model.onnx fed iterations=2 (a fixed-count flow
model against the model taking the count as an input). A feed must name an input of the reference
graph; its values are cast to that input's type.

--tile-sizes lists the sizes a model with dynamic height and width runs at, each an edge (256) or
WIDTHxHEIGHT (1024x576); case labels give WIDTHxHEIGHT.

Inputs are seeded (numpy default_rng, seed 770) in the range the node feeds the model: [0, 1] for
the denoisers, upscalers and the SegNext encoder (which normalises inside), and for the RawNIND
models, which RawNeuralDenoise and NeuralDenoise feed normalised photosites and scene-linear
Rec.2020; ImageNet-normalised noise for SAM encoders, [0, 255] for the optical-flow pair.
Image-to-image models are also run on a real crop, Tests/fixtures/moonray-texture.png
reflect-padded to the size, decoded from sRGB to linear for the models that take linear values;
the Bayer model gets that crop sampled into packed R, G, G, B planes. Flow gets the crop and the
same crop shifted by (4, 2) pixels. Decoders are fed the ORT encoder's outputs plus two prompt
points. The big mask-object variants are trimmed (one rep, no vk32 or ov-f32) unless --no-trim.
"""

import argparse
import json
import multiprocessing
import os
import statistics
import struct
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
GPU_FP32 = "ncnn-vk32"
FP16_MODES = {"fp16": "ncnn-vk16", "fp16Storage": "ncnn-vk16s"}
NCNN_MODES = {"ncnn-cpu": "cpu", "ncnn-vk16": "vk16", "ncnn-vk16s": "vk16s", "ncnn-vk32": "vk32"}
FP16_FLAGS = ("use_fp16_packed", "use_fp16_storage", "use_fp16_arithmetic", "use_bf16_packed", "use_bf16_storage")
# Every one of these but the tiny variant costs minutes per run on a 4-core CPU.
TRIMMED = {"mask-object-segnext-b2hq", "mask-object-sam21-small", "mask-object-sam21-base-plus"}
TRIMMED_ENGINES = ["ort", "ncnn-cpu", "ncnn-vk16", "ov"]
IMAGENET_MEAN = np.array([123.675, 116.28, 103.53], np.float32)
IMAGENET_STD = np.array([58.395, 57.12, 57.375], np.float32)
ONNX_NP = {1: np.float32, 10: np.float16, 6: np.int32, 7: np.int64, 2: np.uint8, 3: np.int8}
LINEAR_TASKS = {"denoise-linear", "denoise-raw-bayer"}
BAYER_TASK = "denoise-raw-bayer"
# Tests/Native/NativeRawNeuralDenoise_Test.cpp's kReferenceMaxTolerance and kReferenceMeanTolerance.
NODE_MAX_TOL = 3e-2
NODE_MEAN_TOL = 2e-3


PROMPTS = [(512.0, 512.0, 1), (300.0, 700.0, 0)]
SAM_PROMPT_SLOTS = 32
SAM_PAD_BIAS = -1e4
SAM_NOT_A_POINT_SLOTS = 2
PROMPT_WEIGHTS_MAGIC = b"NPEW"
PROMPT_WEIGHTS_DEFAULT = "prompt_encoder.bin"
SEGNEXT_CLICK_RADIUS = 5
DEFAULT_INPUT_SIZE = 1024


class Unavailable(Exception):
    pass


def entry_id(entry):
    return entry["id"]


def entry_package(entry):
    """The ONNX package name, from a flat entry or one with per-format packages."""
    if "package" in entry:
        return entry["package"]
    return entry["packages"]["onnx"].get("package", entry["id"])


def entry_files(entry):
    if "files" in entry:
        return entry["files"]
    return entry["packages"]["onnx"]["files"]


def is_model_file(name):
    """Packages also list data files such as prompt_encoder.bin; only the .onnx members are models."""
    return name.endswith(".onnx")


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


def real_crop(height, width, linear=False):
    """The fixture as float [0, 1] CHW, reflect-padded up to the size, as the tiler pads."""
    from PIL import Image

    img = np.asarray(Image.open(CROP).convert("RGB"), np.float32) / 255.0
    if linear:
        img = np.where(img <= 0.04045, img / 12.92, ((img + 0.055) / 1.055) ** 2.4).astype(np.float32)
    h, w = img.shape[:2]
    img = img[: min(h, height), : min(w, width)]
    img = np.pad(img, ((0, height - img.shape[0]), (0, width - img.shape[1]), (0, 0)), mode="reflect")
    return np.ascontiguousarray(img.transpose(2, 0, 1))


def bayer_crop(height, width):
    """The linear crop at twice the size sampled as an RGGB mosaic, packed into R, G, G, B planes."""
    rgb = real_crop(2 * height, 2 * width, linear=True)
    return np.stack([rgb[0, 0::2, 0::2], rgb[1, 0::2, 1::2], rgb[1, 1::2, 0::2], rgb[2, 1::2, 1::2]])


def feed_dims(dims, size=None):
    """A concrete shape: batch 1, a dynamic 4D channel axis 3 as the converter traces it, the
    spatial axes the size, any other dynamic axis 1."""
    out = []
    for i, d in enumerate(dims):
        if d:
            out.append(d)
        elif len(dims) == 4 and i == 1:
            out.append(3)
        elif len(dims) == 4 and i >= 2 and size is not None:
            out.append(size[i - 2])
        else:
            out.append(1)
    return out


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


def tile_hw(text):
    """(height, width) of a --tile-sizes element: an edge or WIDTHxHEIGHT."""
    text = str(text).strip().lower()
    if "x" in text:
        width, height = text.split("x", 1)
        return int(height), int(width)
    return int(text), int(text)


def size_label(size):
    return "%dx%d" % (size[1], size[0])


def spatial_sizes(inputs, tiles):
    first = inputs[0]["dims"]
    if len(first) == 4 and (first[2] is None or first[3] is None):
        return list(tiles)
    if len(first) == 4:
        return [(first[2], first[3])]
    return [None]


def other_size(fixed, tiles):
    """A tile size other than the model's fixed one, the largest smaller one first to keep it cheap."""
    others = [t for t in tiles if t != tuple(fixed)]
    if not others:
        return None
    smaller = [t for t in others if max(t) < min(fixed)]
    return max(smaller) if smaller else min(others)


def read_prompt_weights(path):
    """G [2,F], point_embeddings [L,D] and not_a_point [D] from a prompt-encoder weights file."""
    data = Path(path).read_bytes()
    if len(data) < 20 or data[:4] != PROMPT_WEIGHTS_MAGIC:
        raise ValueError("%s is not a prompt-encoder weights file" % path)
    version, dim, freqs, labels = struct.unpack("<4I", data[4:20])
    if version != 1:
        raise ValueError("%s: unsupported version %d" % (path, version))
    count = 2 * freqs + labels * dim + dim
    if len(data) != 20 + 4 * count:
        raise ValueError("%s: size %d does not match its header" % (path, len(data)))
    flat = np.frombuffer(data, "<f4", count, 20).astype(np.float32)
    gauss = flat[:2 * freqs].reshape(2, freqs)
    points = flat[2 * freqs:2 * freqs + labels * dim].reshape(labels, dim)
    return gauss, points, flat[2 * freqs + labels * dim:]


def encode_sam_prompts(prompts, weights, slots=SAM_PROMPT_SLOTS, input_size=DEFAULT_INPUT_SIZE, scale=1.0):
    """sparse_embeddings [1,slots,2*F] and sparse_bias [1,slots]. The prompts, then the two
    not_a_point slots today's decoder sees, are live; the rest are not_a_point with a -1e4 bias."""
    gauss, points, not_a_point = weights
    dim = not_a_point.shape[0]
    live = len(prompts) + SAM_NOT_A_POINT_SLOTS
    if live > slots:
        raise ValueError("%d prompts need %d slots, the model has %d" % (len(prompts), live, slots))
    emb = np.tile(not_a_point, (slots, 1)).astype(np.float32)
    bias = np.full([slots], SAM_PAD_BIAS, np.float32)
    bias[:live] = 0.0
    two_pi = np.float32(2.0 * np.pi)
    for i, (x, y, label) in enumerate(prompts):
        u = np.array([x, y], np.float32) * np.float32(scale) + np.float32(0.5)
        u = np.float32(2.0) * (u / np.float32(input_size)) - np.float32(1.0)
        angle = (u[0] * gauss[0] + u[1] * gauss[1]) * two_pi
        pe = np.concatenate([np.sin(angle), np.cos(angle)]).astype(np.float32)
        if pe.shape[0] != dim:
            raise ValueError("positional encoding has %d values, the embeddings %d" % (pe.shape[0], dim))
        emb[i] = pe + points[int(label)]
    return emb[None], bias[None]


def click_maps(prompts, size=DEFAULT_INPUT_SIZE, radius=SEGNEXT_CLICK_RADIUS, scale=1.0):
    """[1,2,size,size] disks: channel 0 around label 1 prompts, channel 1 around label 0, the squared
    distance computed in float32 one operation at a time so no fused multiply-add can move an edge."""
    rows = np.arange(size, dtype=np.float32)[:, None]
    cols = np.arange(size, dtype=np.float32)[None, :]
    limit = np.float32(radius * radius)
    out = np.zeros([1, 2, size, size], np.float32)
    for x, y, label in prompts:
        if label not in (0, 1):
            continue
        dy = rows - np.float32(y * scale)
        dx = cols - np.float32(x * scale)
        d2 = dy * dy + dx * dx
        out[0, 1 - int(label)][d2 <= limit] = 1.0
    return out


def self_test():
    """Checks the prompt encodings against values worked out by hand."""
    freqs, dim = 4, 8
    gauss = np.zeros([2, freqs], np.float32)
    gauss[0, 0] = 0.25
    gauss[1, 1] = 0.5
    points = np.arange(4 * dim, dtype=np.float32).reshape(4, dim) * 0.001
    not_a_point = np.full([dim], 7.0, np.float32)
    emb, bias = encode_sam_prompts([(0.0, 511.5, 1)], (gauss, points, not_a_point), slots=6, input_size=1024)
    ux, uy = -1.0 + 2.0 ** -10, 0.0
    angle = [2 * np.pi * ux * 0.25, 2 * np.pi * uy * 0.5, 0.0, 0.0]
    want = np.array([np.sin(a) for a in angle] + [np.cos(a) for a in angle]) + points[1]
    assert emb.shape == (1, 6, dim) and bias.shape == (1, 6)
    assert np.allclose(emb[0, 0], want, atol=1e-6), (emb[0, 0], want)
    assert np.array_equal(emb[0, 1:], np.tile(not_a_point, (5, 1)))
    assert bias[0].tolist() == [0.0, 0.0, 0.0, SAM_PAD_BIAS, SAM_PAD_BIAS, SAM_PAD_BIAS]
    try:
        encode_sam_prompts([(0.0, 0.0, 1)] * 5, (gauss, points, not_a_point), slots=6)
    except ValueError:
        pass
    else:
        raise AssertionError("too many prompts accepted")

    maps = click_maps([(3.0, 2.0, 1)], size=16, radius=5)
    assert maps.shape == (1, 2, 16, 16)
    assert maps[0, 0, 2, 8] == 1.0 and maps[0, 0, 2, 9] == 0.0
    assert maps[0, 0, 5, 7] == 1.0 and maps[0, 0, 6, 7] == 0.0
    assert maps[0, 0].sum() == sum(1 for r in range(16) for c in range(16) if (r - 2) ** 2 + (c - 3) ** 2 <= 25)
    assert not maps[0, 1].any()
    assert pnnx_order(["out1", "out0"], "out", 2) == ["out0", "out1"]
    assert pnnx_order(["in0", "in2", "in1"], "in", 3) == ["in0", "in1", "in2"]

    blob = (PROMPT_WEIGHTS_MAGIC + struct.pack("<4I", 1, dim, freqs, 4)
            + gauss.tobytes() + points.tobytes() + not_a_point.tobytes())
    tmp = Path(os.environ.get("TMPDIR", "/tmp")) / ("bench-self-test-%d.bin" % os.getpid())
    tmp.write_bytes(blob)
    try:
        g, p, n = read_prompt_weights(tmp)
        assert np.array_equal(g, gauss) and np.array_equal(p, points) and np.array_equal(n, not_a_point)
        tmp.write_bytes(blob[:-4])
        try:
            read_prompt_weights(tmp)
        except ValueError:
            pass
        else:
            raise AssertionError("short file accepted")
    finally:
        tmp.unlink()

    assert tile_hw("1024x576") == (576, 1024) and tile_hw(" 256 ") == (256, 256)
    assert size_label((576, 1024)) == "1024x576"
    assert other_size((512, 512), [(256, 256), (512, 512)]) == (256, 256)
    assert other_size((512, 512), [(512, 512)]) is None
    loop_in = [{"name": "image1", "dtype": np.float32, "dims": [1, 3, None, None]},
               {"name": "image2", "dtype": np.float32, "dims": [1, 3, None, None]},
               {"name": "iterations", "dtype": np.float32, "dims": [1]}]
    fixed_in = loop_in[:2]
    sizes = [tile_hw("64x48")]
    fixed_cases = make_cases("flow", "model_i2", fixed_in, "optical-flow", sizes, {})
    loop_cases = make_cases("flow", "model", loop_in, "optical-flow", sizes, {})
    assert [c.label for c in fixed_cases] == [c.label for c in loop_cases], [c.label for c in loop_cases]
    assert fixed_cases[0].label == "seeded 64x48" and fixed_cases[0].feeds["image1"].shape == (1, 3, 48, 64)
    for fixed, loop in zip(fixed_cases, loop_cases):
        apply_reference_feeds(loop, loop_in, {"iterations": [2]})
        assert loop.feeds["iterations"].dtype == np.float32 and loop.feeds["iterations"].tolist() == [2.0]
        assert all(np.array_equal(fixed.feeds[n], loop.feeds[n]) for n in ("image1", "image2")), fixed.label
    try:
        apply_reference_feeds(loop_cases[0], fixed_in, {"iterations": [2]})
    except RuntimeError:
        pass
    else:
        raise AssertionError("a feed the reference graph lacks was accepted")
    print("self-test ok")


def package_attributes(package_dir):
    path = Path(package_dir) / "config.json"
    if not path.is_file():
        return {}
    return json.loads(path.read_text()).get("attributes", {})


def decoder_prompt_feeds(inputs, package_dir):
    """The prompt tensors of a decoder in whichever layout it takes, for PROMPTS."""
    names = [i["name"] for i in inputs]
    if "sparse_embeddings" in names:
        attrs = package_attributes(package_dir)
        weights = read_prompt_weights(Path(package_dir) / attrs.get("prompt_encoder", PROMPT_WEIGHTS_DEFAULT))
        slots = next(i["dims"][1] for i in inputs if i["name"] == "sparse_embeddings") or SAM_PROMPT_SLOTS
        emb, bias = encode_sam_prompts(PROMPTS, weights, slots, attrs.get("input_size", DEFAULT_INPUT_SIZE))
        return {"sparse_embeddings": emb, "sparse_bias": bias}
    if "click_maps" in names:
        attrs = package_attributes(package_dir)
        size = attrs.get("input_size", DEFAULT_INPUT_SIZE)
        return {"click_maps": click_maps(PROMPTS, size, attrs.get("click_radius", SEGNEXT_CLICK_RADIUS))}
    coords = [[x, y] for x, y, _ in PROMPTS] + [[0.0, 0.0]]
    labels = [[float(label) for _, _, label in PROMPTS] + [-1.0]]
    return {"coords": np.array([coords], np.float32), "labels": np.array(labels, np.float32)}


def make_cases(package, stem, inputs, task, tiles, encoder_outputs, package_dir=None):
    """Seeded and, where it makes sense, real-crop feeds for one model file. package_dir is where a
    re-exported decoder's config.json and prompt weights are."""
    rng = np.random.default_rng(SEED)
    cases = []
    is_sam_encoder = task == "mask-object" and stem == "encoder" and package.startswith("mask-object-sam")
    is_decoder = task == "mask-object" and stem == "decoder"
    kind = classify(inputs)

    if is_decoder:
        prompt = decoder_prompt_feeds(inputs, package_dir)
        feeds = {}
        for inp in inputs:
            n = inp["name"]
            if n in encoder_outputs:
                feeds[n] = encoder_outputs[n]
            elif n in prompt:
                feeds[n] = prompt[n]
            elif "coord" in n:
                feeds[n] = prompt["coords"].astype(inp["dtype"])
            elif "label" in n:
                feeds[n] = prompt["labels"].astype(inp["dtype"])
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
            dims = feed_dims(inp["dims"], size)
            if inp["name"] == "iterations":
                feeds["iterations"] = np.array([4.0], np.float32)  # OpticalFlowSpec's default
                continue
            lo, hi = (0.0, 255.0) if kind == "flow" else (0.0, 1.0)
            arr = rng.uniform(lo, hi, dims).astype(np.float32)
            if is_sam_encoder:
                arr = ((arr * 255.0 - IMAGENET_MEAN[None, :, None, None]) / IMAGENET_STD[None, :, None, None]).astype(np.float32)
            feeds[inp["name"]] = arr.astype(inp["dtype"])
        label = "seeded" + ("" if size is None else " " + size_label(size))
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
                    real[n] = (real_crop(*size, linear=True) if task in LINEAR_TASKS else crop)[None].astype(inp["dtype"])
            cases.append(Case("real crop " + size_label(size), real, size))
        elif task == BAYER_TASK and size is not None and len(inputs) == 1 and inputs[0]["dims"][1] == 4 and CROP.is_file():
            real = {inputs[0]["name"]: bayer_crop(*size)[None].astype(inputs[0]["dtype"])}
            cases.append(Case("real crop mosaic " + size_label(size), real, size))

    first = inputs[0]["dims"] if inputs else []
    fixed_spatial = len(first) == 4 and first[2] is not None and first[3] is not None
    if fixed_spatial and task != "mask-object" and all(len(i["dims"]) == 4 for i in inputs):
        size = other_size((first[2], first[3]), tiles)
        if size is not None:
            alt_rng = np.random.default_rng(SEED + 1)
            lo, hi = (0.0, 255.0) if kind == "flow" else (0.0, 1.0)
            feeds = {}
            for inp in inputs:
                dims = feed_dims([1, inp["dims"][1], None, None], size)
                feeds[inp["name"]] = alt_rng.uniform(lo, hi, dims).astype(inp["dtype"])
            label = "seeded %s resized (fixed %s)" % (size_label(size), size_label((first[2], first[3])))
            cases.append(Case(label, feeds, size, resized=True))
    return cases


def apply_reference_feeds(case, inputs, feeds):
    """Overrides the case's feeds with a referenceFiles entry's values, cast to the inputs' types."""
    by_name = {i["name"]: i for i in inputs}
    for name, values in feeds.items():
        if name not in by_name:
            raise RuntimeError("reference feed %s is not an input of the reference graph (%s)" % (name, ", ".join(by_name)))
        case.feeds[name] = np.asarray(values, by_name[name]["dtype"]).reshape(feed_dims(by_name[name]["dims"]))


def probe_vulkan():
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


def vulkan_state(timeout=120):
    """probe_vulkan in a spawned process, as the engines run, so the caller never holds a Vulkan
    instance. Without a device and with DISPLAY set, probes again without it and, if that finds one,
    drops DISPLAY from this process's environment for the workers it spawns afterwards."""

    def probe():
        try:
            return run_in_child(timeout, probe_vulkan)
        except ChildFailed as exc:
            return {"available": False, "why": "Vulkan probe: %s" % exc}

    state = probe()
    display = os.environ.get("DISPLAY")
    if state["available"] or not display:
        return state
    # NVIDIA's ICD fails vkEnumeratePhysicalDevices when DISPLAY names an X server it cannot reach;
    # compute needs no display.
    del os.environ["DISPLAY"]
    retry = probe()
    if retry["available"]:
        retry["displayDropped"] = "%s (with it: %s)" % (display, state["why"])
        return retry
    os.environ["DISPLAY"] = display
    return state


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


def pnnx_order(names, prefix, count):
    """Blob names in ONNX graph order. pnnx names the graph's k-th input in<k> and k-th output out<k>,
    but the param file, and so net.input_names()/output_names(), lists them in layer order."""
    if len(names) != count:
        raise RuntimeError("converted net has %d %sputs, the ONNX graph %d" % (len(names), prefix, count))
    want = ["%s%d" % (prefix, k) for k in range(count)]
    if sorted(names) != sorted(want):
        raise RuntimeError("converted net's %sput blobs %s are not pnnx's %s" % (prefix, names, want))
    return want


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
    in_names = pnnx_order(list(net.input_names()), "in", len(inputs))
    out_names = pnnx_order(list(net.output_names()), "out", len(outputs))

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
    if len(ref) != len(got):
        return {"outputCountMismatch": [len(ref), len(got)]}
    worst_abs = worst_rel = mean_abs = mean_rel = 0.0
    non_finite = ref_non_finite = 0
    for r, g in zip(ref, got):
        r = np.asarray(r, np.float64)
        g = np.asarray(g, np.float64)
        if r.size != g.size:
            return {"shapeMismatch": [list(r.shape), list(g.shape)]}
        # max() over a NaN difference is NaN, and Python's max(0.0, nan) is 0.0: a broken output
        # would read as perfect parity, so non-finite values are counted and the errors made infinite.
        bad = int(np.count_nonzero(~np.isfinite(g)))
        ref_bad = int(np.count_nonzero(~np.isfinite(r)))
        if bad or ref_bad:
            non_finite += bad
            ref_non_finite += ref_bad
            continue
        d = np.abs(r.reshape(-1) - g.reshape(-1))
        magnitude = np.abs(r)
        worst_abs = max(worst_abs, float(d.max()))
        worst_rel = max(worst_rel, float(d.max()) / max(float(magnitude.max()), 1e-12))
        mean_abs = max(mean_abs, float(d.mean()))
        # Against the 99th percentile, so a few huge reference values cannot hide errors elsewhere.
        mean_rel = max(mean_rel, float(d.mean()) / max(float(np.percentile(magnitude, 99)), 1e-12))
    if non_finite or ref_non_finite:
        inf = float("inf")
        return {"maxAbs": inf, "maxRel": inf, "meanAbs": inf, "meanRel": inf, "nonFinite": non_finite,
                "refNonFinite": ref_non_finite}
    return {"maxAbs": worst_abs, "maxRel": worst_rel, "meanAbs": mean_abs, "meanRel": mean_rel, "nonFinite": 0}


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
    except Unavailable:
        return {"status": "not-converted"}, None
    except Exception as exc:
        return {"status": "error", "detail": "%s: %s" % (type(exc).__name__, str(exc)[:300])}, None
    finally:
        if runner is not None and runner.close:
            runner.close()


class ChildFailed(Exception):
    pass


def _child(conn, fn, args):
    try:
        conn.send((True, fn(*args)))
    except BaseException as exc:
        conn.send((False, "%s: %s" % (type(exc).__name__, str(exc)[:300])))
    conn.close()


def run_in_child(timeout, fn, *args):
    """fn(*args) in its own spawned process: engine memory is returned to the OS, and a kill by the
    OOM killer, a hang or an exception raises ChildFailed here instead of ending the run. fn must be
    a module-level function of an importable module or of the main script."""
    ctx = multiprocessing.get_context("spawn")
    recv, send = ctx.Pipe(False)
    proc = ctx.Process(target=_child, args=(send, fn, args))
    proc.start()
    send.close()
    try:
        if not recv.poll(timeout):
            proc.kill()
            proc.join()
            raise ChildFailed("no result in %d s" % timeout)
        ok, value = recv.recv()
    except EOFError:
        proc.join()
        raise ChildFailed("worker died (exit %s)" % proc.exitcode)
    proc.join()
    if not ok:
        raise ChildFailed(value)
    return value


def run_isolated(timeout, *call_args):
    """run_engine in its own process; a failure costs one cell, not the run."""
    try:
        return run_in_child(timeout, run_engine, *call_args)
    except ChildFailed as exc:
        return {"status": "error", "detail": str(exc)}, None


def fmt_cell(r):
    if r is None:
        return "-"
    if r["status"] != "ok":
        return r["status"]
    cell = "%.0f ms" % r["msMedian"]
    if r.get("software"):
        cell += " sw"
    if r.get("nonFinite") or r.get("refNonFinite"):
        if r.get("nonFinite"):
            cell += " NaN(%d)" % r["nonFinite"]
        if r.get("refNonFinite"):
            cell += " refNaN(%d)" % r["refNonFinite"]
    elif "maxAbs" in r:
        cell += " (%.1e / %.1e" % (r["maxAbs"], r["maxRel"])
        cell += (" / %.1e)" % r["meanRel"]) if "meanRel" in r else ")"
    elif "shapeMismatch" in r:
        cell += " (shape %s vs %s)" % tuple(r["shapeMismatch"])
    elif "outputCountMismatch" in r:
        cell += " (%d outputs vs %d)" % tuple(r["outputCountMismatch"])
    return cell


def fmt_self(r, of_reference=False):
    if r is None:
        return "-"
    if r.get("status") != "ok":
        return r.get("status", "-")
    if "maxAbs" not in r:
        return "no comparison"
    if of_reference:
        return "%g (reference repeat)" % r["maxAbs"] + (" ref nondet" if r["maxAbs"] != 0 else "")
    return "%g" % r["maxAbs"] + (" nondet" if r["maxAbs"] != 0 else "")


def markdown(report):
    lines = ["Host: %s, %d threads (%d physical cores, %d logical CPUs available), Vulkan: %s" % (
                 report["host"], report["threads"], report["physicalCores"], report["logicalCpus"],
                 report["vulkan"].get("device", report["vulkan"].get("why", "unavailable"))),
             "", "Cells: median ms, then (max abs error / max abs error relative to the reference's largest value"
             " / mean abs error relative to the reference's 99th-percentile magnitude) against ORT CPU; `resized` rows are checked"
             " against ov-f32 instead. NaN(n): n non-finite output values; refNaN(n): n in the reference.", "",
             "| model | file | input | " + " | ".join(ENGINES) + " | ort-self |", "|" + "---|" * (4 + len(ENGINES))]
    for mid, files in report["models"].items():
        for fname, cases in files.items():
            for label, res in cases.items():
                if "error" in res:
                    lines.append("| %s | %s | %s | %s |" % (mid, fname, label, res["error"]))
                    continue
                lines.append("| %s | %s | %s | %s | %s |" % (
                    mid, fname, label, " | ".join(fmt_cell(res["engines"].get(e)) for e in ENGINES),
                    fmt_self(res["engines"].get("ort-self"), res.get("ortSelfOf") == "reference")))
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


def cell_failure(r, max_tol, mean_tol):
    """Why one engine's result on one ORT-checked case fails the parity test, or None."""
    if r is None:
        return "not run"
    if r.get("status") != "ok":
        return r.get("status", "not run")
    if r.get("nonFinite"):
        return "%d non-finite output values" % r["nonFinite"]
    if r.get("refNonFinite"):
        return "%d non-finite reference values" % r["refNonFinite"]
    if "maxRel" not in r:
        return "no comparable output (%s)" % ", ".join(k for k in ("shapeMismatch", "outputCountMismatch") if k in r)
    if r["maxRel"] > max_tol:
        return "max rel error %.2e > %g" % (r["maxRel"], max_tol)
    if r.get("meanRel", 0.0) > mean_tol:
        return "mean rel error %.2e > %g" % (r["meanRel"], mean_tol)
    return None


def parity_verdict(files, max_tol, mean_tol):
    """The fragment fields for one model from its cases checked against ORT: kept (ncnn-vk32
    passes), fp16, fp16Storage, and the reason."""
    engines = [GPU_FP32, "ncnn-cpu"] + list(FP16_MODES.values())
    failure = {e: None for e in engines}
    worst = {e: [0.0, 0.0] for e in engines}
    unmeasured_mean = set()
    nondet = []
    counted = 0
    for fname, cases in files.items():
        if not is_model_file(fname):
            continue
        for label, res in cases.items():
            if "error" in res:
                return {"kept": False, "why": "%s: %s" % (fname, res["error"]), "fp16": False, "fp16Storage": False}
            if res.get("reference", "ort") != "ort":
                continue
            counted += 1
            this_self = res["engines"].get("ort-self")
            if this_self is None or this_self.get("status") != "ok" or this_self.get("maxAbs") != 0.0:
                nondet.append("%s %s" % (fname, label))
            for engine in engines:
                r = res["engines"].get(engine)
                why = cell_failure(r, max_tol, mean_tol)
                if why is not None:
                    failure[engine] = failure[engine] or "%s %s: %s" % (fname, label, why)
                    continue
                worst[engine][0] = max(worst[engine][0], r["maxRel"])
                if "meanRel" in r:
                    worst[engine][1] = max(worst[engine][1], r["meanRel"])
                else:
                    unmeasured_mean.add(engine)
    if not counted:
        return {"kept": False, "why": "no case checked against ORT", "fp16": False, "fp16Storage": False}

    def summary(engine):
        if failure[engine]:
            return "%s fails (%s)" % (engine, failure[engine])
        mean = "mean rel not in the report" if engine in unmeasured_mean else "mean rel %.2e" % worst[engine][1]
        return "%s max rel %.2e, %s" % (engine, worst[engine][0], mean)

    kept = failure[GPU_FP32] is None
    parts = [summary(GPU_FP32), "reported only: " + summary("ncnn-cpu")]
    verdict = {"kept": kept}
    for field, engine in FP16_MODES.items():
        verdict[field] = kept and failure[engine] is None
        parts.append("%s %s: %s" % (field, "yes" if verdict[field] else "no", summary(engine)))
    if nondet:
        parts.append("ORT's repeat run differs or did not run on " + ", ".join(nondet))
    verdict["why"] = "; ".join(parts)
    return verdict


def filter_fragment(fragment_path, report, max_tol, mean_tol, out_path, manifest_path):
    fragment = json.loads(fragment_path.read_text())
    defaults = {e["id"]: e.get("default", False) for e in json.loads(manifest_path.read_text())["models"]}
    kept = []
    verdicts = {}
    for entry in fragment["models"]:
        files = report["models"].get(entry["sourceId"])
        if files is None:
            verdict = {"kept": False, "why": "not benched", "fp16": False, "fp16Storage": False}
        else:
            verdict = parity_verdict(files, max_tol, mean_tol)
        verdicts[entry["id"]] = verdict
        if verdict["kept"]:
            out = dict(entry)
            out.setdefault("default", defaults.get(entry["sourceId"], False))
            out["fp16"] = verdict["fp16"]
            out["fp16Storage"] = verdict["fp16Storage"]
            kept.append(out)
    out_path.write_text(json.dumps({"models": kept}, indent=2) + "\n")
    return verdicts


def print_verdicts(verdicts, kept_path):
    for mid, v in verdicts.items():
        print("%s %s: %s" % ("keep" if v["kept"] else "drop", mid, v["why"]), flush=True)
    print("parity-filtered fragment: %s" % kept_path, flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--converted", type=Path, help="convert-ncnn-models.py's --out; needed unless --refilter")
    ap.add_argument("--out", type=Path, help="where bench-report.json and .md go; default --converted, or with --refilter the report's directory")
    ap.add_argument("--refilter", type=Path, metavar="BENCH_REPORT", help="run only the --fragment filter on this saved bench-report.json")
    ap.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    ap.add_argument("--reference-manifest", type=Path, default=DEFAULT_MANIFEST,
                    help="manifest whose original packages give the ORT CPU reference; default the shipped ai_models.json")
    ap.add_argument("--reference-src", type=Path, help="directory holding the reference manifest's packages; default <converted>/src")
    ap.add_argument("--self-test", action="store_true", help="check the prompt encodings against hand-computed values and exit")
    ap.add_argument("--models", default="", help="comma list of manifest ids or package names; default all")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--tile-sizes", default="256,512", help="sizes for dynamic height and width, each an edge or WIDTHxHEIGHT")
    ap.add_argument("--threads", type=int, default=physical_cores(), help="default: physical cores available")
    ap.add_argument("--budget", type=float, default=90.0, help="seconds of timed runs allowed per engine and case")
    ap.add_argument("--engine-timeout", type=int, default=1200, help="seconds before one engine's run on one case is abandoned")
    ap.add_argument("--skip-vulkan", action="store_true")
    ap.add_argument("--no-trim", action="store_true")
    ap.add_argument("--fragment", type=Path, help="convert-ncnn-models.py's manifest fragment; writes ncnn-manifest-fragment.parity-ok.json to --out")
    ap.add_argument("--parity-max-tol", type=float, default=NODE_MAX_TOL,
                    help="largest max rel error ncnn-vk32 (and, for the fp16 fields, vk16/vk16s) may have; default the node tests' max tolerance")
    ap.add_argument("--parity-mean-tol", type=float, default=NODE_MEAN_TOL,
                    help="largest mean rel error, as --parity-max-tol; default the node tests' mean tolerance")
    args = ap.parse_args()
    if args.self_test:
        self_test()
        return
    if args.fragment and not args.fragment.is_file():
        sys.exit("no fragment at %s" % args.fragment)

    if args.refilter:
        if not args.fragment:
            sys.exit("--refilter needs --fragment")
        report = json.loads(args.refilter.read_text())
        out_dir = args.out or args.refilter.parent
        out_dir.mkdir(parents=True, exist_ok=True)
        kept_path = out_dir / "ncnn-manifest-fragment.parity-ok.json"
        verdicts = filter_fragment(args.fragment, report, args.parity_max_tol, args.parity_mean_tol, kept_path, args.manifest)
        print_verdicts(verdicts, kept_path)
        return
    if not args.converted:
        sys.exit("--converted is needed unless --refilter")

    try:
        tiles = [tile_hw(t) for t in args.tile_sizes.split(",")]
    except ValueError:
        sys.exit("--tile-sizes takes sizes, each an edge or WIDTHxHEIGHT")
    manifest = json.loads(args.manifest.read_text())
    reference_entries = {entry_id(e): e for e in json.loads(args.reference_manifest.read_text())["models"]}
    reference_src = args.reference_src or args.converted / "src"
    wanted = {m for m in args.models.split(",") if m}
    entries = [e for e in manifest["models"] if not wanted or entry_id(e) in wanted or entry_package(e) in wanted]
    vk = {"available": False, "why": "--skip-vulkan"} if args.skip_vulkan else vulkan_state()
    out_dir = args.out or args.converted
    out_dir.mkdir(parents=True, exist_ok=True)
    report = {"host": os.uname().nodename, "threads": args.threads, "physicalCores": physical_cores(),
              "logicalCpus": len(os.sched_getaffinity(0)), "reps": args.reps, "tileSizes": tiles,
              "vulkan": vk, "models": {}}
    t_start = time.time()
    print("threads: %d (%d physical cores, %d logical CPUs available)" % (args.threads, report["physicalCores"], report["logicalCpus"]), flush=True)
    print("vulkan: %s" % (vk.get("device") or vk.get("why")), flush=True)
    if vk.get("displayDropped"):
        print("vulkan: found only without DISPLAY=%s" % vk["displayDropped"], flush=True)

    encoder_cache = {}
    for e in entries:
        package = entry_package(e)
        trimmed = package in TRIMMED and not args.no_trim
        engines = TRIMMED_ENGINES if trimmed else ENGINES
        files = report["models"].setdefault(entry_id(e), {})
        ref_entry = reference_entries.get(entry_id(e))
        ref_package = entry_package(ref_entry) if ref_entry else None
        for fname in [f for f in entry_files(e) if is_model_file(f)]:
            stem = Path(fname).stem
            package_dir = args.converted / "src" / package
            onnx_path = package_dir / fname
            paths = (onnx_path, args.converted / "ncnn" / package / (stem + ".ncnn.param"),
                     args.converted / "ncnn" / package / (stem + ".ncnn.bin"))
            cases_out = files.setdefault(fname, {})
            print("== %s %s" % (entry_id(e), fname), flush=True)
            if ref_entry is None:
                cases_out["-"] = {"error": "id not in the reference manifest %s" % args.reference_manifest}
                continue
            ref_spec = e.get("referenceFiles", {}).get(fname, {})
            ref_fname = ref_spec.get("file", fname)
            ref_path = reference_src / ref_package / ref_fname
            ref_paths = (ref_path, None, None)
            distinct = ref_path.resolve() != onnx_path.resolve()
            if not onnx_path.is_file():
                cases_out["-"] = {"error": "original .onnx missing under %s" % onnx_path}
                continue
            if distinct and not ref_path.is_file():
                cases_out["-"] = {"error": "reference .onnx missing under %s" % ref_path}
                continue
            try:
                inputs, outputs = graph_io(onnx_path)
                enc_out = {}
                if e["task"] == "mask-object" and stem == "decoder":
                    key = (ref_package,)
                    if key not in encoder_cache:
                        enc_path = reference_src / ref_package / "encoder.onnx"
                        enc_in, enc_outs = graph_io(enc_path)
                        enc_case = make_cases(ref_package, "encoder", enc_in, e["task"], tiles, {})[0]
                        enc_runner = ort_runner(enc_path, args.threads, enc_in, enc_outs, enc_case)
                        encoder_cache[key] = dict(zip([o["name"] for o in enc_outs], enc_runner.call()))
                    enc_out = encoder_cache[key]
                cases = make_cases(package, stem, inputs, e["task"], tiles, enc_out, package_dir)
                ref_cases = ref_inputs = ref_outputs = None
                if distinct:
                    ref_inputs, ref_outputs = graph_io(ref_path)
                    ref_cases = make_cases(ref_package, Path(ref_fname).stem, ref_inputs, e["task"], tiles, enc_out,
                                           ref_path.parent)
                    if [c.label for c in cases if not c.resized] != [c.label for c in ref_cases if not c.resized]:
                        raise RuntimeError("the reference and candidate graphs give different cases")
                    for ref_case in ref_cases:
                        apply_reference_feeds(ref_case, ref_inputs, ref_spec.get("feeds", {}))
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
                if distinct:
                    ref_case = ref_cases[case_index]
                    r, ref = run_isolated(args.engine_timeout, "ort", args, vk, ref_paths, ref_inputs, ref_outputs, ref_case, None, trimmed)
                    res["ort-reference"] = r
                    if ref is None:
                        cases_out[case.label] = {"engines": res}
                        print("   %-18s reference %s" % (case.label, fmt_cell(r)), flush=True)
                        continue
                for engine in engines:
                    r, first = run_isolated(args.engine_timeout, engine, args, vk, paths, inputs, outputs, case, ref, trimmed, case_index == 0)
                    res[engine] = r
                    if engine == "ort" and first is not None and not distinct:
                        ref = first
                        # Any difference here bounds how closely another engine can be expected to match.
                        res["ort-self"] = run_isolated(args.engine_timeout, "ort", args, vk, paths, inputs, outputs, case, ref, True)[0]
                    print("   %-18s %-10s %s" % (case.label, engine, fmt_cell(r)), flush=True)
                if distinct:
                    res["ort-self"] = run_isolated(args.engine_timeout, "ort", args, vk, ref_paths, ref_inputs, ref_outputs, ref_case, ref, True)[0]
                cases_out[case.label] = {"engines": res}
                if distinct:
                    cases_out[case.label]["ortSelfOf"] = "reference"

    report["seconds"] = round(time.time() - t_start, 1)
    if args.fragment:
        kept_path = out_dir / "ncnn-manifest-fragment.parity-ok.json"
        verdicts = filter_fragment(args.fragment, report, args.parity_max_tol, args.parity_mean_tol, kept_path, args.manifest)
        report["parityFilter"] = {"fragment": str(args.fragment), "maxTol": args.parity_max_tol,
                                  "meanTol": args.parity_mean_tol, "models": verdicts}
        print_verdicts(verdicts, kept_path)
    (out_dir / "bench-report.json").write_text(json.dumps(report, indent=2) + "\n")
    md = markdown(report)
    (out_dir / "bench-report.md").write_text(md)
    print()
    print(md)


if __name__ == "__main__":
    main()

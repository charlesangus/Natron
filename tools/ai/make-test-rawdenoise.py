#!/usr/bin/env python3
"""Write Tests/fixtures/ai/rawdenoise.dtmodel, the package RawNeuralDenoise's tests install.

usage: make-test-rawdenoise.py [--out <dir>] [--check]

Three ncnn stand-ins for RawNIND's Bayer model, shaped like it: a static [1, 4, 128, 128] input of
packed R, G, G, B planes and a [1, 3, 256, 256] output. Each 2x2 block of the output is its
block's (R, (G1 + G2) / 2, B), so the result depends on no neighbour and no tile placement.

- model_bayer.ncnn.param returns that times 1000, under output_scale match_gain, which brings a grey
  field back to its input level.
- model_bayer_absolute.ncnn.param returns it as is, under output_scale absolute.
- model_bayer_planes.ncnn.param, under output_scale absolute, reads a 3x3 block neighbourhood with a
  different tap for each of the four planes and each of the four directions, so a swapped green
  plane, a shifted block grid or a wrong mirror at the image edge changes the result. Every site
  of an output block takes the block's (R, G, B); PLANE_TAPS lists the taps.

The package is laid out like make-test-dtmodel.py's, and the output is byte-identical from run
to run; --check writes nothing and exits non-zero when the committed package differs.
"""

import argparse
import hashlib
import io
import json
import os
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ncnn_fixtures

PACKAGE = "test-rawdenoise"
TILE = 128

POLICY = {
    "input_kind": "bayer_v1",
    "bayer_orientation": "force_rggb",
    "edge_pad": "mirror_cropped",
    "wb_norm": "none",
}

CONFIG = {
    "id": PACKAGE,
    "name": "test raw denoise",
    "description": "per-block Bayer superpixel, for Tests/Native",
    "task": "rawdenoise",
    "arch": "superpixel",
    "backend": "ncnn",
    "version": "1.0",
    "tiling": True,
    "model_card": {
        "license": "MIT",
        "training_data_license": "none",
    },
    "attributes": {
        "input_sizes": [TILE],
        "model_bayer": dict(POLICY, output_scale="match_gain"),
        "model_bayer_absolute": dict(POLICY, output_scale="absolute"),
        "model_bayer_planes": dict(POLICY, output_scale="absolute"),
    },
}


# (plane, rows down, columns right, weight) of each output colour; planes are R, G1, G2, B.
PLANE_TAPS = [
    [(0, 0, 0, 1.0), (1, 0, -1, 0.5), (3, 1, 0, 0.25)],
    [(1, 0, 0, 0.5), (2, 0, 0, 0.25), (2, -1, 0, 0.25), (1, 0, 1, 0.125)],
    [(3, 0, 0, 1.0), (2, 1, 1, 0.5), (0, -1, -1, 0.25)],
]


def planes():
    weights = [0.] * (12 * 4 * 9)
    for colour, taps in enumerate(PLANE_TAPS):
        for plane, down, right, weight in taps:
            for site in range(4):
                weights[(((colour * 4 + site) * 4 + plane) * 3 + 1 + down) * 3 + 1 + right] = weight
    return ncnn_fixtures.packed_blocks(weights, 3)


def superpixel(gain):
    # Output channel c * 4 + k of the 1x1 convolution lands on site k of colour c's 2x2 block.
    rows = [[gain, 0., 0., 0.], [0., 0.5 * gain, 0.5 * gain, 0.], [0., 0., 0., gain]]
    weights = []
    for row in rows:
        for _ in range(4):
            weights.extend(row)
    return ncnn_fixtures.packed_blocks(weights, 1)


def member(name):
    info = zipfile.ZipInfo(PACKAGE + "/" + name, date_time=(1980, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.create_system = 3
    info.external_attr = 0o644 << 16
    return info


def build():
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as archive:
        archive.writestr(member("config.json"), json.dumps(CONFIG, indent=4) + "\n")
        for name, (param, weights) in (("model_bayer", superpixel(1000.)),
                                       ("model_bayer_absolute", superpixel(1.)),
                                       ("model_bayer_planes", planes())):
            archive.writestr(member(name + ".ncnn.param"), param)
            archive.writestr(member(name + ".ncnn.bin"), weights)
    return buffer.getvalue()


def main():
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", default=os.path.join(root, "Tests", "fixtures", "ai"))
    parser.add_argument("--check", action="store_true",
                        help="compare against the package in --out instead of writing it")
    args = parser.parse_args()

    data = build()
    path = os.path.join(args.out, "rawdenoise.dtmodel")
    if args.check:
        try:
            with open(path, "rb") as f:
                if f.read() == data:
                    return 0
        except FileNotFoundError:
            pass
        print("out of date: rawdenoise.dtmodel", file=sys.stderr)
        return 1
    with open(path, "wb") as f:
        f.write(data)
    print("%s sha256 %s size %d" % (path, hashlib.sha256(data).hexdigest(), len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

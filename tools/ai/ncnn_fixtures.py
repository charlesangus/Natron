"""Writers for the tiny ncnn networks Tests/Ai and Tests/Native run, with no dependency but the standard library.

A network is a text description (<name>.ncnn.param) and its weights (<name>.ncnn.bin). Both are
written directly, so regenerating them needs neither pnnx nor ncnn. Every function returns
(param text, bin bytes), and the output is the same on every run.

Every image network takes one NCHW input, 'image', and returns one output, 'output', like the ONNX
models of make-test-models.py.
"""
import struct

MAGIC = 7767517


class Net:
    def __init__(self):
        self.layers = []
        self.weights = bytearray()

    def layer(self, kind, name, bottoms, tops, params=""):
        self.layers.append((kind, name, list(bottoms), list(tops), params))

    def convolution(self, name, bottom, top, out_channels, in_channels, kernel, weights, pad=0):
        # Weights are [out][in][kernel][kernel]; the weight buffer carries ncnn's 4-byte float32
        # flag, the bias after it does not.
        assert len(weights) == out_channels * in_channels * kernel * kernel
        params = "0=%d 1=%d 5=1 6=%d" % (out_channels, kernel, len(weights))
        if pad:
            params += " 4=%d" % pad
        self.layer("Convolution", name, [bottom], [top], params)
        self.weights += struct.pack("<I", 0)
        self.weights += struct.pack("<%df" % len(weights), *weights)
        self.weights += struct.pack("<%df" % out_channels, *([0.0] * out_channels))

    def param_text(self):
        blobs = []
        for _, _, bottoms, tops, _ in self.layers:
            for blob in bottoms + tops:
                if blob not in blobs:
                    blobs.append(blob)
        lines = [str(MAGIC), "%d %d" % (len(self.layers), len(blobs))]
        for kind, name, bottoms, tops, params in self.layers:
            fields = [kind, name, str(len(bottoms)), str(len(tops))] + bottoms + tops
            if params:
                fields.append(params)
            lines.append(" ".join(fields))
        return "\n".join(lines) + "\n"

    def result(self):
        return self.param_text(), bytes(self.weights)


def input_layer(net, width=0, height=0, channels=0):
    params = ""
    if width and height and channels:
        params = "0=%d 1=%d 2=%d" % (width, height, channels)
    net.layer("Input", "image", [], ["image"], params)


def scaled_identity(channels, gain):
    weights = []
    for out in range(channels):
        for src in range(channels):
            weights.append(gain if out == src else 0.0)
    return weights


def pointwise(gain, width=0, height=0):
    net = Net()
    input_layer(net, width, height, 3 if width else 0)
    net.convolution("conv", "image", "output", 3, 3, 1, scaled_identity(3, gain))
    return net


def identity(width=0, height=0):
    return pointwise(1.0, width, height).result()


def scale2():
    return pointwise(2.0).result()


def upscale_nearest(factor):
    # Interp's nearest mode reads input pixel (x / factor, y / factor) for output pixel (x, y).
    net = Net()
    input_layer(net)
    net.convolution("conv", "image", "scaled", 3, 3, 1, scaled_identity(3, 1.0))
    net.layer("Interp", "resize", ["scaled"], ["output"], "0=1 1=%.1f 2=%.1f" % (factor, factor))
    return net.result()


def slow_chain(length=1000):
    # Max pooling needs no weights, so the chain's length costs no file size.
    net = Net()
    input_layer(net)
    previous = "image"
    for i in range(length):
        top = "output" if i == length - 1 else "pool%d" % i
        net.layer("Pooling", "pool%d" % i, [previous], [top], "0=0 1=3 2=1 3=1")
        previous = top
    return net.result()


def packed_blocks(weights, kernel):
    # A [12, 4, kernel, kernel] convolution, then a depth-to-space by 2 in column-row-depth order:
    # output channel c * 4 + k of the convolution lands on site k of colour c's 2x2 block.
    net = Net()
    input_layer(net, 128, 128, 4)
    net.convolution("conv", "image", "blocks", 12, 4, kernel, weights, pad=kernel // 2)
    net.layer("PixelShuffle", "blocks_to_space", ["blocks"], ["output"], "0=2 1=0")
    return net.result()

"""Windowed attention rewritten so that no tensor exceeds rank 4, for ncnn.

Layout b1-headfold: every tensor keeps a leading axis of 1, which is ncnn's batch of one. The
windows of a square [1, H, W, C] map are folded into axis 1 in column-major order (unpartition
inverts it), giving [1, windows, tokens, C]. For the attention matmuls the heads of every window are
folded into that same axis, [1, windows * heads, tokens, C / heads], through one rank-4
intermediate. q, k and v are taken from the fused qkv projection by slicing its channel axis, which
replaces the 5D reshape and unbind or index of the upstream code.

Load with importlib from a file path (tools/ai/reexport/rank4.py), since the scripts run under
python -I and so do not have their own directory on sys.path.
"""

import math


def window_grid(size, window):
    """(window, windows per side, padded size) of a square map; window 0 is one global window."""
    window = window or size
    # The ONNX exporter lowers a traced floor_divide to a truncating Div, so a ceil written as
    # -(-a // b) exports as a floor; keep every operand non-negative.
    per_side = (size + window - 1) // window
    return window, per_side, per_side * window


def partition(x, window):
    """[1, H, W, C] with H == W into [1, windows, window * window, C], zero-padding H and W up to a
    multiple of window as the upstream window_partition does."""
    # Plain ints: a traced size would mix exported shape arithmetic with values the tracer freezes
    # (Python branches, isqrt), and the two disagree whenever the arithmetic exports differently.
    size, width, c = int(x.shape[1]), int(x.shape[2]), int(x.shape[3])
    if size != width:
        raise ValueError("partition needs a square map, got %dx%d" % (size, width))
    window, per_side, padded = window_grid(size, window)
    if padded > size:
        import torch.nn.functional as F

        x = F.pad(x, (0, 0, 0, padded - size, 0, padded - size))
    if per_side > 1:
        x = x.reshape(1, padded, per_side, window * c).permute(0, 2, 1, 3)
    return x.reshape(1, per_side * per_side, window * window, c)


def unpartition(x, window, size):
    """Inverse of partition: [1, windows, window * window, C] into [1, size, size, C], cropping the
    padding."""
    n_win, c, size = int(x.shape[1]), int(x.shape[3]), int(size)
    per_side = math.isqrt(n_win)
    if per_side * per_side != n_win:
        raise ValueError("%d windows do not tile a square map" % n_win)
    padded = per_side * window
    if per_side > 1:
        x = x.reshape(1, per_side, padded, window * c).permute(0, 2, 1, 3)
    x = x.reshape(1, padded, padded, c)
    if padded > size:
        x = x[:, :size, :size, :]
    return x


def pool_windows(q, pool, window):
    """Pools each window of q [1, windows, window * window, C] with a 2D pooling module.

    The windows are stacked along the rows of one [1, C, windows * window, window] map. A pooling
    stride that divides window never lets a pooling cell straddle two windows."""
    n_win, c = q.shape[1], q.shape[3]
    stride = pool.stride if isinstance(pool.stride, int) else pool.stride[0]
    if window % stride:
        raise ValueError("pool stride %d does not divide window %d" % (stride, window))
    q = q.reshape(1, n_win * window, window, c).permute(0, 3, 1, 2)
    q = pool(q).permute(0, 2, 3, 1)
    return q.reshape(1, n_win, (window // stride) ** 2, c)


def qkv_slices(qkv, dim):
    """q, k, v from a fused projection whose last axis is [q | k | v], each dim wide."""
    return qkv[..., :dim], qkv[..., dim:2 * dim], qkv[..., 2 * dim:]


def fold_heads(t, heads):
    """[1, windows, tokens, C] into [1, windows * heads, tokens, C / heads]."""
    n_win, tokens, c = t.shape[1], t.shape[2], t.shape[3]
    head_dim = c // heads
    return t.reshape(n_win, tokens, heads, head_dim).permute(0, 2, 1, 3).reshape(1, n_win * heads, tokens, head_dim)


def unfold_heads(t, n_win):
    """Inverse of fold_heads: [1, windows * heads, tokens, C / heads] into [1, windows, tokens, C]."""
    heads = t.shape[1] // n_win
    tokens, head_dim = t.shape[2], t.shape[3]
    return t.reshape(n_win, heads, tokens, head_dim).permute(0, 2, 1, 3).reshape(1, n_win, tokens, heads * head_dim)


def attend(q, k, v, scale, scale_logits=False):
    """Softmax attention over the last two axes. scale_logits scales q k^T instead of q, to keep the
    rounding of models that scale after the matmul."""
    if scale_logits:
        logits = (q @ k.transpose(-1, -2)) * scale
    else:
        logits = (q * scale) @ k.transpose(-1, -2)
    return logits.softmax(dim=-1) @ v


def rank_check(path, strict=True):
    """Ops whose outputs are above rank 4 or of unknown rank, by op type, after onnx shape inference."""
    import onnx

    model = onnx.shape_inference.infer_shapes(onnx.load(str(path)), strict_mode=strict)
    ranks = {}
    for vi in list(model.graph.value_info) + list(model.graph.output) + list(model.graph.input):
        tt = vi.type.tensor_type
        ranks[vi.name] = len(tt.shape.dim) if tt.HasField("shape") else None
    above, unknown = {}, {}
    for node in model.graph.node:
        for name in node.output:
            if not name:
                continue
            rank = ranks.get(name)
            if rank is None:
                unknown[node.op_type] = unknown.get(node.op_type, 0) + 1
            elif rank > 4:
                above[node.op_type] = above.get(node.op_type, 0) + 1
    for init in model.graph.initializer:
        if len(init.dims) > 4:
            above["initializer"] = above.get("initializer", 0) + 1
    return {"aboveRank4": above, "unknownRank": unknown, "nodes": len(model.graph.node)}

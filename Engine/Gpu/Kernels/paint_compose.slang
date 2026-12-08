// Composes the texels a stroke changed into the colour a frozen texture shows, as
// LiveTextureStore::rewriteFrozen() rewrites them: each rectangle's pages are read as TexelPages
// publishes them, else as the tile under the stroke holds them; a straight texture divides out the
// alpha and fills the colour of the transparent texels within kTransparentFillBand of a covered one.
//
// One dispatch per stage over a batch of rectangles, one per row of threads: stage 0 reads the rendered rectangle
// into the scratch, stages 1 to 8 fill the texels at that distance, and stage 9 packs the written
// rectangle into the output.

// Per rectangle, 16 ints: the rendered rectangle's x, y, width and height in tile texels, the
// written one's, its first scratch texel, its first output texel, its first page table entry,
// the page coordinates of the table's first page, and the pages per table row.
[[vk::binding(0, 0)]] StructuredBuffer<int> paintComposeRects;
// Per page of a rendered rectangle, row by row: its slot in the paint atlas, -2 minus its slot in
// the below atlas, or -1 for zeros.
[[vk::binding(1, 0)]] StructuredBuffer<int> paintComposePages;
[[vk::binding(2, 0)]] StructuredBuffer<float> paintComposeOut;
[[vk::binding(3, 0)]] StructuredBuffer<float> paintComposeFill;
[[vk::binding(4, 0)]] StructuredBuffer<uint> paintComposeFilled;
[[vk::binding(5, 0)]] StructuredBuffer<float> paintComposeBelow;
[[vk::binding(6, 0)]] RWStructuredBuffer<float4> paintComposeScratch;
// Per scratch texel, its distance from a covered texel, 255 for none yet.
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> paintComposeDistance;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> paintComposeTexels;

struct PaintComposeParams
{
    uint rectCount;
    uint stage;
    // 1: the texture is premultiplied, so neither divided nor filled.
    uint flags;
    // The rectangle of the dispatch's first row.
    uint firstRect;
};
[[vk::push_constant]] ConstantBuffer<PaintComposeParams> paintCompose;

static const int kPaintComposePageSize = 64;
static const int kPaintComposePageTexels = 4096;
static const int kPaintComposePageFloats = 4096 * 5;
static const int kPaintComposeRectInts = 16;
static const uint kPaintComposeUnreached = 255u;
static const uint kPaintComposePackStage = 9u;

float paintComposeHalfToFloat(uint h)
{
    const uint sign = (h & 0x8000u) << 16;
    const uint exponent = (h >> 10) & 0x1fu;
    const uint mantissa = h & 0x3ffu;
    float value = 0.0;
    if (exponent == 0u) {
        // mantissa * 2^-24, exact.
        value = float(mantissa) * 5.9604644775390625e-8;
        if (sign != 0u) {
            value = -value;
        }
    } else if (exponent == 31u) {
        value = asfloat(sign | 0x7f800000u | (mantissa << 13));
    } else {
        value = asfloat(sign | ((exponent + 112u) << 23) | (mantissa << 13));
    }
    return value;
}

// v rounded to the nearest half, ties to even, bit for bit as GpuTexelPaint's roundToHalf().
float paintComposeRoundToHalf(float v)
{
    const uint bits = asuint(v);
    const uint sign = (bits >> 16) & 0x8000u;
    const uint magnitude = bits & 0x7fffffffu;
    uint h = 0u;
    if (magnitude >= 0x7f800000u) {
        h = sign | 0x7c00u | ((magnitude > 0x7f800000u) ? 0x200u : 0u);
    } else if (magnitude >= 0x477ff000u) {
        h = sign | 0x7c00u;
    } else if (magnitude < 0x38800000u) {
        // A half subnormal: the float's significand shifted to units of 2^-24, rounded to even.
        const uint exponent = magnitude >> 23;
        uint q = 0u;
        if (exponent >= 102u) {
            const uint significand = (magnitude & 0x7fffffu) | 0x800000u;
            const uint shift = 126u - exponent;
            q = significand >> shift;
            const uint rest = significand & ((1u << shift) - 1u);
            const uint halfway = 1u << (shift - 1u);
            if ((rest > halfway) || ((rest == halfway) && ((q & 1u) != 0u))) {
                q = q + 1u;
            }
        }
        h = sign | q;
    } else {
        const uint mantissa = magnitude & 0x7fffffu;
        h = (((magnitude >> 23) - 112u) << 10) | (mantissa >> 13);
        const uint rest = mantissa & 0x1fffu;
        if ((rest > 0x1000u) || ((rest == 0x1000u) && ((h & 1u) != 0u))) {
            h = h + 1u;
        }
        h = h | sign;
    }
    return paintComposeHalfToFloat(h);
}

// The texel at (x, y) of the tile as the node renders it under the stroke.
float4 paintComposeRendered(uint rect, int x, int y)
{
    const uint at = rect * kPaintComposeRectInts;
    const int px = x / kPaintComposePageSize;
    const int py = y / kPaintComposePageSize;
    const int entry = paintComposePages[paintComposeRects[at + 10] + (py - paintComposeRects[at + 12]) * paintComposeRects[at + 13]
                                        + (px - paintComposeRects[at + 11])];
    const int local = (y - py * kPaintComposePageSize) * kPaintComposePageSize + (x - px * kPaintComposePageSize);
    float4 value = float4(0.0, 0.0, 0.0, 0.0);
    if (entry >= 0) {
        // As TexelPages publishes the page: where the gutter filled a texel, its fill.
        const bool filled = paintComposeFilled[uint(entry) * kPaintComposePageTexels + local] != 0u;
        const uint first = uint(entry) * kPaintComposePageFloats + 4u * uint(local);
        float4 raw = float4(paintComposeOut[first], paintComposeOut[first + 1u], paintComposeOut[first + 2u], paintComposeOut[first + 3u]);
        if (filled) {
            raw = float4(paintComposeFill[first], paintComposeFill[first + 1u], paintComposeFill[first + 2u], paintComposeFill[first + 3u]);
        }
        value = float4(paintComposeRoundToHalf(raw.x), paintComposeRoundToHalf(raw.y), paintComposeRoundToHalf(raw.z),
                       paintComposeRoundToHalf(raw.w));
    } else if (entry <= -2) {
        const uint first = uint(-entry - 2) * kPaintComposePageFloats + 4u * uint(local);
        value = float4(paintComposeBelow[first], paintComposeBelow[first + 1u], paintComposeBelow[first + 2u], paintComposeBelow[first + 3u]);
    }
    return value;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_compose(uint3 tid : SV_DispatchThreadID)
{
    if (tid.y >= paintCompose.rectCount) {
        return;
    }
    const uint rect = paintCompose.firstRect + tid.y;
    const uint at = rect * kPaintComposeRectInts;
    const int width = paintComposeRects[at + 2];
    const int height = paintComposeRects[at + 3];
    const uint scratchFirst = uint(paintComposeRects[at + 8]);
    const uint stage = paintCompose.stage;
    const bool premultiplied = (paintCompose.flags & 1u) != 0u;

    if (stage == kPaintComposePackStage) {
        const int writtenWidth = paintComposeRects[at + 6];
        if (tid.x >= uint(writtenWidth * paintComposeRects[at + 7])) {
            return;
        }
        const int x = paintComposeRects[at + 4] + int(tid.x) % writtenWidth;
        const int y = paintComposeRects[at + 5] + int(tid.x) / writtenWidth;
        const float4 texel = paintComposeScratch[scratchFirst + uint((y - paintComposeRects[at + 1]) * width + (x - paintComposeRects[at]))];
        const uint to = 4u * (uint(paintComposeRects[at + 9]) + tid.x);
        paintComposeTexels[to] = texel.x;
        paintComposeTexels[to + 1u] = texel.y;
        paintComposeTexels[to + 2u] = texel.z;
        paintComposeTexels[to + 3u] = texel.w;
        return;
    }
    if (tid.x >= uint(width * height)) {
        return;
    }
    const int sx = int(tid.x) % width;
    const int sy = int(tid.x) / width;
    const uint self = scratchFirst + tid.x;

    if (stage == 0u) {
        float4 texel = paintComposeRendered(rect, paintComposeRects[at] + sx, paintComposeRects[at + 1] + sy);
        if (!premultiplied) {
            // As copyRow() divides it out.
            const float unpremult = (texel.w >= 1.17549435e-38) ? (1.0 / texel.w) : 1.0;
            texel.x = texel.x * unpremult;
            texel.y = texel.y * unpremult;
            texel.z = texel.z * unpremult;
        }
        paintComposeScratch[self] = texel;
        paintComposeDistance[self] = (texel.w > 0.0) ? 0u : kPaintComposeUnreached;
        return;
    }

    // A fill stage: distances only go from unreached to this stage's, and colours are written only
    // where they do, so the texels one step nearer read the same throughout the dispatch.
    if (paintComposeDistance[self] != kPaintComposeUnreached) {
        return;
    }
    const uint nearer = stage - 1u;
    const int y0 = max(sy - 1, 0);
    const int y1 = min(sy + 1, height - 1);
    const int x0 = max(sx - 1, 0);
    const int x1 = min(sx + 1, width - 1);
    bool reached = false;
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int ny = y0; ny <= y1; ++ny) {
        for (int nx = x0; nx <= x1; ++nx) {
            const uint n = scratchFirst + uint(ny * width + nx);
            if (paintComposeDistance[n] == nearer) {
                reached = true;
                const float4 from = paintComposeScratch[n];
                const float weight = (stage == 1u) ? from.w : 1.0;
                sum.x = sum.x + from.x * weight;
                sum.y = sum.y + from.y * weight;
                sum.z = sum.z + from.z * weight;
                sum.w = sum.w + weight;
            }
        }
    }
    if (!reached) {
        return;
    }
    paintComposeDistance[self] = stage;
    if (sum.w > 0.0) {
        const float4 was = paintComposeScratch[self];
        paintComposeScratch[self] = float4(sum.x / sum.w, sum.y / sum.w, sum.z / sum.w, was.w);
    }
}

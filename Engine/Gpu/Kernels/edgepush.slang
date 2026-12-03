// EdgePush's push-pull fill (Engine/Nodes/Filter/EdgePush.cpp), recorded by its pass list's GPU
// recorder over the whole fill extent, after EdgeFillKit's weights: the base level of
// (straight colour * w, w), its [1 3 3 1] / 8 halvings, the bicubic upsampling of each coarser
// level merged over the finer one, and the composite of the normalised fill with the source.
//
// Every level and row buffer is tightly packed, four floats a pixel from its bottom row. Each
// separable step runs its rows then its columns, as the CPU does, and the arithmetic is `precise`
// so that no product and sum fuse where the CPU rounds both.
//
// The CPU stops halving at the first level after the base with no pixel of zero weight. The
// device halves down to one pixel, marks in flagBuf each level that has such a pixel, and the
// upward steps skip every level past the first unmarked one, so the levels that count are the
// CPU's.
//
// EdgePushParams mirrors EdgePushGpuParams in Engine/Nodes/Filter/EdgePush.cpp.

struct EdgePushParams
{
    // The fill extent, the rect of the weights and of the base level.
    int extX1;
    int extY1;
    uint extWidth;
    uint extHeight;
    // The level or rows read.
    uint inWidth;
    uint inHeight;
    // The level or rows written; for the composite, the output rect's size.
    uint outWidth;
    uint outHeight;
    // down_cols: the level written. up_rows: the level read. up_merge: the level written.
    uint level;
    // The level of one pixel the halving ends at.
    uint lastLevel;
    // kFlag*.
    uint flags;
    // The source's pixels that exist, the first at srcOffset; none when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // composite: the output rect at (outX1, outY1), its first pixel at dstOffset.
    int outX1;
    int outY1;
    uint dstOffset;
    uint dstStride;
    uint dstChannels;
    uint pad;
};

// base and composite: the source image.
StructuredBuffer<uint> srcBuf;
// base and composite: the solid weights over the extent, extWidth floats a row.
StructuredBuffer<float> weightBuf;
// The level or rows read.
StructuredBuffer<float> inBuf;
// Per level, whether it has a pixel of no weight: written by down_cols, read by the upward steps.
RWStructuredBuffer<uint> flagBuf;
// The level, rows or output written.
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgePushParams> params;

// Mirrored in Engine/Nodes/Filter/EdgePush.cpp.
static const uint kFlagSourcePremultiplied = 1;
static const uint kFlagPremultiplyOutput = 2;
// composite: fill the extent, rather than pass the source through.
static const uint kFlagFill = 4;
// composite: inBuf is the base level itself, the extent being one pixel.
static const uint kFlagDirect = 8;

// EdgePush::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

// BloomKernels::kDown.
static const float kDown[4] = { 0.125, 0.375, 0.375, 0.125 };

int floorDiv(int a, int b)
{
    const int q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

// BloomKernels::upTaps(), whose weights for a factor of 2 are exact in float.
void upTaps(int factor, int x, out int i0, out float w[4], out int count)
{
    w[0] = 1.0;
    w[1] = 0.0;
    w[2] = 0.0;
    w[3] = 0.0;
    if (factor == 1) {
        i0 = x;
        count = 1;
        return;
    }
    const int num = 2 * x + 1 - factor;
    const int den = 2 * factor;
    const int i = floorDiv(num, den);
    const float f = float(num - i * den) / float(den);
    const float f2 = f * f;
    const float f3 = f2 * f;
    i0 = i - 1;
    w[0] = 0.5 * (-f3 + 2.0 * f2 - f);
    w[1] = 0.5 * (3.0 * f3 - 5.0 * f2 + 2.0);
    w[2] = 0.5 * (-3.0 * f3 + 4.0 * f2 + f);
    w[3] = 0.5 * (f3 - f2);
    count = 4;
}

float4 readIn(uint x, uint y)
{
    const uint i = (y * params.inWidth + x) * 4u;
    return float4(inBuf[i], inBuf[i + 1u], inBuf[i + 2u], inBuf[i + 3u]);
}

void writeOut(uint i, float4 v)
{
    outBuf[i * 4u] = v.x;
    outBuf[i * 4u + 1u] = v.y;
    outBuf[i * 4u + 2u] = v.z;
    outBuf[i * 4u + 3u] = v.w;
}

// normalise() in EdgePush.cpp: the colour divided by the weight, nothing where that is not positive.
float4 normalised(float4 v)
{
    if (!(v.w > 0.0))
        return float4(0.0, 0.0, 0.0, 0.0);
    return float4(v.x / v.w, v.y / v.w, v.z / v.w, 1.0);
}

// The first level after the base with no pixel of zero weight, or the last level.
uint stopLevel()
{
    for (uint k = 1u; k < params.lastLevel; ++k) {
        if (flagBuf[k] == 0u)
            return k;
    }
    return params.lastLevel;
}

// Component c of the source at (x, y), 0 past its pixels.
float sourceValue(int x, int y, uint c)
{
    if (x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2 || c >= params.srcChannels)
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + c]);
}

float straightColour(float colour, float alpha)
{
    return ((params.flags & kFlagSourcePremultiplied) != 0u && alpha > kAlphaEpsilon) ? (colour / alpha) : colour;
}

// The base level over the extent: the straight colour times the weight where that is positive, and
// the weight, held at 0 or above.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_base(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const int x = params.extX1 + int(tid.x);
    const int y = params.extY1 + int(tid.y);
    const uint i = tid.y * params.extWidth + tid.x;
    const float w = weightBuf[i];
    const float a = sourceValue(x, y, 3u);
    float4 v = float4(0.0, 0.0, 0.0, max(w, 0.0));
    if (w > 0.0) {
        precise float r = straightColour(sourceValue(x, y, 0u), a) * w;
        precise float g = straightColour(sourceValue(x, y, 1u), a) * w;
        precise float b = straightColour(sourceValue(x, y, 2u), a) * w;
        v.xyz = float3(r, g, b);
    }
    writeOut(i, v);
}

// The rows of the level in inBuf halved into outBuf: sample j of a row of n from samples 2j - 1 to
// 2j + 2, zero past its ends; a row of one sample is kept.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_down_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int n = int(params.inWidth);
    if (n <= 1) {
        writeOut(tid.y * params.outWidth + tid.x, readIn(0u, tid.y));
        return;
    }
    precise float4 v = float4(0.0, 0.0, 0.0, 0.0);
    for (int t = 0; t < 4; ++t) {
        const int k = 2 * int(tid.x) - 1 + t;
        if (k >= 0 && k < n) {
            precise float4 term = kDown[t] * readIn(uint(k), tid.y);
            v = v + term;
        }
    }
    writeOut(tid.y * params.outWidth + tid.x, v);
}

// The columns of the halved rows in inBuf halved into the next level, marking in flagBuf whether
// the level has a pixel of no weight.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_down_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int n = int(params.inHeight);
    precise float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (n <= 1) {
        v = readIn(tid.x, 0u);
    } else {
        for (int t = 0; t < 4; ++t) {
            const int k = 2 * int(tid.y) - 1 + t;
            if (k >= 0 && k < n) {
                precise float4 term = kDown[t] * readIn(tid.x, uint(k));
                v = v + term;
            }
        }
    }
    writeOut(tid.y * params.outWidth + tid.x, v);
    if (!(v.w > 0.0))
        flagBuf[params.level] = 1u;
}

// Pixel (x, y) of inBuf, normalised when it is the top level, which the CPU normalises before it
// upsamples it.
float4 upSource(uint x, uint y, bool top)
{
    const float4 v = readIn(x, y);
    return top ? normalised(v) : v;
}

// The rows of the level in inBuf upsampled bicubically to outWidth, nothing for a level past the
// top one.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_up_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint top = stopLevel();
    if (params.level > top)
        return;
    const bool normalise = (params.level == top);
    const int m = int(params.inWidth);
    int i0;
    float w[4];
    int count;
    upTaps((params.outWidth > 1u) ? 2 : 1, int(tid.x), i0, w, count);
    precise float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (count == 1) {
        v = upSource(uint(clamp(i0, 0, m - 1)), tid.y, normalise);
    } else {
        for (int k = 0; k < count; ++k) {
            precise float4 term = w[k] * upSource(uint(clamp(i0 + k, 0, m - 1)), tid.y, normalise);
            v = v + term;
        }
    }
    writeOut(tid.y * params.outWidth + tid.x, v);
}

// The columns of the upsampled rows in inBuf, to the height outHeight, at column x and row y.
float4 upColumn(uint x, uint y, uint outHeight)
{
    const int m = int(params.inHeight);
    int i0;
    float w[4];
    int count;
    upTaps((outHeight > 1u) ? 2 : 1, int(y), i0, w, count);
    if (count == 1)
        return readIn(x, uint(clamp(i0, 0, m - 1)));
    precise float4 v = float4(0.0, 0.0, 0.0, 0.0);
    for (int k = 0; k < count; ++k) {
        precise float4 term = w[k] * readIn(x, uint(clamp(i0 + k, 0, m - 1)));
        v = v + term;
    }
    return v;
}

// The level in outBuf, below the top one, merged in place over the upsampling of the coarser one:
// a + b * (1 - alpha a).
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_up_merge(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    if (params.level >= stopLevel())
        return;
    const float4 up = upColumn(tid.x, tid.y, params.outHeight);
    const uint i = (tid.y * params.outWidth + tid.x) * 4u;
    const float t = 1.0 - outBuf[i + 3u];
    for (uint p = 0u; p < 4u; ++p) {
        precise float term = up[p] * t;
        precise float sum = outBuf[i + p] + term;
        outBuf[i + p] = sum;
    }
}

// The output rect: within the extent with kFlagFill, w * straight + (1 - w) * fill, the straight
// colour where w reaches 1 and the fill where it is 0, times the source's alpha with
// kFlagPremultiplyOutput, and the source's alpha; the source everywhere else.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_composite(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * params.dstChannels;
    const int ex = x - params.extX1;
    const int ey = y - params.extY1;
    const bool inExtent = ex >= 0 && ey >= 0 && ex < int(params.extWidth) && ey < int(params.extHeight);
    if ((params.flags & kFlagFill) == 0u || !inExtent) {
        for (uint c = 0u; c < params.dstChannels; ++c)
            outBuf[dst + c] = sourceValue(x, y, c);
        return;
    }
    float4 fill;
    if ((params.flags & kFlagDirect) != 0u)
        fill = normalised(readIn(uint(ex), uint(ey)));
    else
        fill = normalised(upColumn(uint(ex), uint(ey), params.extHeight));
    const float w = weightBuf[uint(ey) * params.extWidth + uint(ex)];
    const float a = sourceValue(x, y, 3u);
    for (uint c = 0u; c < 3u; ++c) {
        precise float v;
        if (w >= 1.0) {
            v = straightColour(sourceValue(x, y, c), a);
        } else if (w > 0.0) {
            precise float kept = w * straightColour(sourceValue(x, y, c), a);
            precise float filled = (1.0 - w) * fill[c];
            v = kept + filled;
        } else {
            v = fill[c];
        }
        precise float out = ((params.flags & kFlagPremultiplyOutput) != 0u) ? (v * a) : v;
        outBuf[dst + c] = out;
    }
    outBuf[dst + 3u] = a;
}

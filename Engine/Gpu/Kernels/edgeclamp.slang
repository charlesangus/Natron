// EdgeClamp's fill (Engine/Nodes/Filter/EdgeClamp.cpp), recorded by its pass list's GPU recorder
// over the whole fill extent, after EdgeFillKit's weights: the seeds, every pixel of positive
// weight; the exact nearest seed of every pixel (nearestseed.slang); that seed's straight colour
// and its distance; with smoothing, a Gaussian blur of the colour along the rows and then the
// columns whose radius grows with that distance (EdgeClampMath.h); and the composite of the fill
// with the source.
//
// The seed kernels run one thread a line, in groups of 64 lines. Every buffer is tightly packed,
// four floats a pixel from its bottom row: a seed is held as its x and y within the extent, -1 for
// none, and a colour as red, green and blue with, from the resolve on, the distance to its seed in
// the fourth. The blur's arithmetic is `precise` so that nothing is reassociated or fused where the
// CPU rounds each operation. Parity with the CPU is a tolerance, not bit-exact: the device's sqrt
// is not correctly rounded.
//
// EdgeClampParams mirrors EdgeClampGpuParams in Engine/Nodes/Filter/EdgeClamp.cpp.

import nearestseed;

struct EdgeClampParams
{
    // The fill extent, the rect of the weights and of every buffer but the output.
    int extX1;
    int extY1;
    uint extWidth;
    uint extHeight;
    // The buffer read, and the one written; for the composite, the output rect's size.
    uint inWidth;
    uint inHeight;
    uint outWidth;
    uint outHeight;
    // The smoothing in pixels; 0 leaves the fill unblurred, and its kernels are not recorded.
    float smoothing;
    // The smoothing kernels: the first row of the band dispatched, whose rows are tid.y + bandFirstRow.
    uint bandFirstRow;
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

// resolve and composite: the source image.
StructuredBuffer<uint> srcBuf;
// seed_cols and composite: the solid weights over the extent, extWidth floats a row.
StructuredBuffer<float> weightBuf;
// The seeds or colours read.
StructuredBuffer<float> inBuf;
// Bound by every kernel and read by none.
RWStructuredBuffer<uint> flagBuf;
// The seeds, colours or output written.
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgeClampParams> params;

// Mirrored in Engine/Nodes/Filter/EdgeClamp.cpp.
static const uint kFlagSourcePremultiplied = 1;
static const uint kFlagPremultiplyOutput = 2;
// composite: fill the extent, rather than pass the source through.
static const uint kFlagFill = 4;

// EdgeFillKit::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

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

// Every pixel of positive weight is a seed.
struct SolidSeeds : INearestSeedTest
{
    bool isSeed(int x, int y)
    {
        return weightBuf[uint(y) * params.extWidth + uint(x)] > 0.0;
    }
};

// The nearest seed within each column, one thread a column, from the weights.
[shader("compute")]
[numthreads(64, 1, 1)]
void edgeclamp_seed_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth)
        return;
    SolidSeeds seeds;
    nearestSeedColumn(seeds, outBuf, tid.x, params.extWidth, params.extHeight);
}

// The exact nearest seed of every pixel of a row, one thread a row.
[shader("compute")]
[numthreads(64, 1, 1)]
void edgeclamp_seed_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extHeight)
        return;
    nearestSeedRow(inBuf, outBuf, tid.x, params.extWidth);
}

// The straight colour of each pixel's seed, black with none, and the distance to it.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgeclamp_resolve(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const float4 c = readIn(tid.x, tid.y);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (c.x >= 0.0) {
        const int sx = params.extX1 + int(c.x);
        const int sy = params.extY1 + int(c.y);
        const float a = sourceValue(sx, sy, 3u);
        v.x = straightColour(sourceValue(sx, sy, 0u), a);
        v.y = straightColour(sourceValue(sx, sy, 1u), a);
        v.z = straightColour(sourceValue(sx, sy, 2u), a);
        const int ddx = int(c.x) - int(tid.x);
        const int ddy = int(c.y) - int(tid.y);
        v.w = sqrt(float(ddx * ddx + ddy * ddy));
    }
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// EdgeClampMath::kGaussianTail.
static const float kGaussianTail = 0.011108996538242306;

// EdgeClampMath::smoothingRadius().
float smoothingRadius(float distance)
{
    precise float r = min(params.smoothing, distance) / 1.41421356;
    return r;
}

// EdgeClampMath::smoothingTaps().
int smoothingTaps(float r)
{
    return (r > 1.0) ? (int(ceil(r)) - 1) : 0;
}

// EdgeClampMath::smoothingWeight().
float smoothingWeight(int k, float r)
{
    precise float q = float(k) / r;
    precise float a = -4.5 * q;
    precise float e = exp(a * q);
    precise float w = e - kGaussianTail;
    return w;
}

// The colour at (x, y) blurred along x or along y by the radius its distance gives, the distance
// carried: EdgeClampMath::smoothSample().
float4 smooth(uint x, uint y, bool alongX)
{
    const float4 here = readIn(x, y);
    const float r = smoothingRadius(here.w);
    const int taps = smoothingTaps(r);
    if (taps == 0)
        return here;
    const int n = int(alongX ? params.extWidth : params.extHeight);
    const int j = int(alongX ? x : y);
    const int first = max(j - taps, 0);
    const int last = min(j + taps, n - 1);
    precise float3 sum = float3(0.0, 0.0, 0.0);
    precise float total = 0.0;
    for (int i = first; i <= last; ++i) {
        const float w = smoothingWeight(i - j, r);
        const float3 v = alongX ? readIn(uint(i), y).xyz : readIn(x, uint(i)).xyz;
        precise float3 term = w * v;
        sum = sum + term;
        total = total + w;
    }
    precise float3 mean = sum / total;
    return float4(mean, here.w);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgeclamp_smooth_rows(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    writeOut(tid.y * params.extWidth + tid.x, smooth(tid.x, tid.y, true));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgeclamp_smooth_cols(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    writeOut(tid.y * params.extWidth + tid.x, smooth(tid.x, tid.y, false));
}

// The output rect: within the extent with kFlagFill, w * straight + (1 - w) * fill, the straight
// colour where w reaches 1 and the fill where it is 0, times the source's alpha with
// kFlagPremultiplyOutput, and the source's alpha; the source everywhere else.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgeclamp_composite(uint3 tid : SV_DispatchThreadID)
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
    const float4 fill = readIn(uint(ex), uint(ey));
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

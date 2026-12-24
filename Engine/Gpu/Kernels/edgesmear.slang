// EdgeSmear's own steps (Engine/Nodes/Filter/EdgeSmear.cpp), between edgepush.slang's: its seeds and
// seam blur give every pixel of the fill extent the coordinates of its nearest solid edge pixel,
// blurred with the distance, and a colour fill; these kernels write the coordinates, the clean
// plate (the source where it is solid, the colour fill where it is clear, their blend between) and
// its resampling at the coordinates, which edgepush_composite then composites over the source.
//
// Every extent buffer is tightly packed, four floats a pixel from its bottom row, as in
// edgepush.slang. The arithmetic the CPU rounds step by step is `precise`.
//
// EdgeSmearParams mirrors EdgeSmearGpuParams in Engine/Nodes/Filter/EdgeSmear.cpp.

import coordmap;
import resamplecore;
import edgesample;

struct EdgeSmearParams
{
    // The fill extent, the rect of the weights and of every buffer.
    int extX1;
    int extY1;
    uint extWidth;
    uint extHeight;
    // kSmearFlag*.
    uint flags;
    // sample: the first row of the band the dispatch covers.
    uint bandFirstRow;
    // sample: the filter, Resampler::FilterSpec.
    uint filter;
    int lobes;
    float B;
    float C;
    // The source's pixels that exist, the first at srcOffset; none when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // sample: the first column of the band the dispatch covers.
    uint bandFirstCol;
    uint pad1;
    uint pad2;
};

// clean: the source image.
StructuredBuffer<uint> srcBuf;
// The solid weights over the extent, extWidth floats a row.
StructuredBuffer<float> weightBuf;
// resolve: the seeds; clean: the colour fill; sample: the coordinates.
StructuredBuffer<float> inBuf;
// sample: the clean plate.
StructuredBuffer<float> cleanBuf;
// The coordinates, clean plate or smear written.
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgeSmearParams> params;

// Mirrored in Engine/Nodes/Filter/EdgeSmear.cpp.
static const uint kSmearFlagSourcePremultiplied = 1;
// The filter's clamp, where Resampler::filterHonoursClamp() says it acts.
static const uint kSmearFlagClamp = 2;
// The filter samples on the Jacobians of the coordinates.
static const uint kSmearFlagJacobian = 4;

// EdgeFillKit::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

float4 readIn(uint x, uint y)
{
    const uint i = (y * params.extWidth + x) * 4u;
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
    return ((params.flags & kSmearFlagSourcePremultiplied) != 0u && alpha > kAlphaEpsilon) ? (colour / alpha) : colour;
}

// The coordinates of each pixel's seed within the extent, 0 with none, and the distance to it, for
// edgepush.slang's seam blur.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgesmear_resolve(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const float4 c = readIn(tid.x, tid.y);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (c.x >= 0.0) {
        v.x = c.x;
        v.y = c.y;
        const int ddx = int(c.x) - int(tid.x);
        const int ddy = int(c.y) - int(tid.y);
        v.w = sqrt(float(ddx * ddx + ddy * ddy));
    }
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// The clean plate: w * straight + (1 - w) * fill, the straight colour where w reaches 1 and the
// fill where it is 0.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgesmear_clean(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const int x = params.extX1 + int(tid.x);
    const int y = params.extY1 + int(tid.y);
    const float4 fill = readIn(tid.x, tid.y);
    const float w = weightBuf[tid.y * params.extWidth + tid.x];
    const float a = sourceValue(x, y, 3u);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    for (uint c = 0u; c < 3u; ++c) {
        precise float value;
        if (w >= 1.0) {
            value = straightColour(sourceValue(x, y, c), a);
        } else if (w > 0.0) {
            precise float kept = w * straightColour(sourceValue(x, y, c), a);
            precise float filled = (1.0 - w) * fill[c];
            value = kept + filled;
        } else {
            value = fill[c];
        }
        v[c] = value;
    }
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// Resampler::coordJacobians' differences: central inside the line, one-sided at its ends, 0 on a
// line of one pixel.
float difference(float before, float after)
{
    return finiteOrZero(ffAdd(ffMake(after, 0.0), ffNeg(ffMake(before, 0.0))).hi);
}

float centralDifference(float before, float after)
{
    return finiteOrZero(ffHalf(ffAdd(ffMake(after, 0.0), ffNeg(ffMake(before, 0.0)))).hi);
}

// The coordinates of the pixel at (x, y) of the extent, at the centre of the pixel they name.
float2 coordAt(uint x, uint y)
{
    const float4 c = readIn(x, y);
    precise float sx = c.x + 0.5;
    precise float sy = c.y + 0.5;
    return float2(sx, sy);
}

float2 lineDerivative(uint x, uint y, bool alongX)
{
    const uint n = alongX ? params.extWidth : params.extHeight;
    const uint j = alongX ? x : y;
    if (n < 2u)
        return float2(0.0, 0.0);
    const uint lo = (j == 0u) ? 0u : (j - 1u);
    const uint hi = (j == n - 1u) ? j : (j + 1u);
    const float2 before = alongX ? coordAt(lo, y) : coordAt(x, lo);
    const float2 after = alongX ? coordAt(hi, y) : coordAt(x, hi);
    if (j == 0u || j == n - 1u)
        return float2(difference(before.x, after.x), difference(before.y, after.y));
    return float2(centralDifference(before.x, after.x), centralDifference(before.y, after.y));
}

ResampleSource cleanSource()
{
    ResampleSource src;
    src.buf = cleanBuf;
    src.offset = 0u;
    src.stride = params.extWidth * 4u;
    src.x1 = 0;
    src.y1 = 0;
    src.x2 = int(params.extWidth);
    src.y2 = int(params.extHeight);
    src.nComps = 4u;
    src.valid = params.extWidth > 0u && params.extHeight > 0u;
    src.edgeMode = kEdgeStretch;
    return src;
}

// The smear over one band of rows and columns: the clean plate where the pixel is solid, elsewhere the clean
// plate resampled at the pixel's coordinates, clamped to the extent, as
// Resampler::resampleRowFromCoords() samples a coordinate map.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgesmear_sample(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x + params.bandFirstCol;
    const uint y = tid.y + params.bandFirstRow;
    if (x >= params.extWidth || y >= params.extHeight)
        return;
    const uint i = y * params.extWidth + x;
    const float w = weightBuf[i];
    if (w >= 1.0) {
        writeOut(i, float4(cleanBuf[i * 4u], cleanBuf[i * 4u + 1u], cleanBuf[i * 4u + 2u], 0.0));
        return;
    }
    const float2 s = coordAt(x, y);
    float4 J = float4(0.0, 0.0, 0.0, 0.0);
    const bool jacobian = (params.flags & kSmearFlagJacobian) != 0u;
    if (jacobian) {
        const float2 dx = lineDerivative(x, y, true);
        const float2 dy = lineDerivative(x, y, false);
        J = float4(dx.x, dy.x, dx.y, dy.y);
    }
    FilterSpec spec;
    spec.filter = params.filter;
    spec.lobes = params.lobes;
    spec.B = params.B;
    spec.C = params.C;
    const int4 domain = int4(0, 0, int(params.extWidth), int(params.extHeight));
    const float4 v = sampleAt(cleanSource(), s.x, s.y, J, jacobian, spec, (params.flags & kSmearFlagClamp) != 0u, kWrapClamp, kWrapClamp, domain);
    writeOut(i, float4(v.x, v.y, v.z, 0.0));
}

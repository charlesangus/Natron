// EdgeDistort's warp (Engine/Nodes/Filter/EdgeDistort.cpp), recorded by its pass list's GPU recorder
// over the domain, the output grown by the halo, after EdgeFillKit's weights give the matte: the
// matte's blur along the rows then the columns; the displacement, from the blurred matte's slope
// or from the Vector input; the straight plate; and the warp, which samples the plate at each
// output pixel plus its displacement and composites it with the source's alpha.
//
// Every domain buffer is tightly packed from its bottom row: the matte and its blur one float a
// pixel, the displacement two, the plate four. The arithmetic the CPU rounds step by step is
// `precise`, so that nothing is reassociated or fused; parity is still a tolerance, as the device's
// sqrt and the resampler's arithmetic are not the CPU's.
//
// EdgeDistortParams mirrors EdgeDistortGpuParams in Engine/Nodes/Filter/EdgeDistort.cpp.

import coordmap;
import resamplecore;
import edgesample;

struct EdgeDistortParams
{
    // The domain, the rect of every buffer but the source and the output.
    int domX1;
    int domY1;
    uint domWidth;
    uint domHeight;
    // kDistortFlag*.
    uint flags;
    // The blur's radius along each axis: weightBuf holds radiusX + 1 floats for x's offsets 0 to
    // radiusX, then radiusY + 1 for y's.
    uint radiusX;
    uint radiusY;
    // blurx, blury, displace, plate: the first row of the band dispatched, whose rows are
    // tid.y + bandFirstRow.
    uint bandFirstRow;
    // The slope's gain and the displacement's largest length along each axis.
    float gainX;
    float gainY;
    float amountX;
    float amountY;
    // The pixels along x one pixel along y spans, which the displacement's length measures y in.
    float aspect;
    // The filter, Resampler::FilterSpec.
    uint filter;
    int lobes;
    float B;
    float C;
    // The image srcBuf holds, the source or the Vector input; none when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // warp: the rows of the output the dispatch covers, the first at dstOffset.
    int outX1;
    int outY1;
    uint outWidth;
    uint outHeight;
    uint dstOffset;
    uint dstStride;
    uint dstChannels;
    uint pad;
};

// plate, warp: the source; displace with kDistortFlagVector: the Vector input.
StructuredBuffer<uint> srcBuf;
// blurx, blury: the Gaussian's weights along x, then along y.
StructuredBuffer<float> weightBuf;
// blurx: the matte; blury: its blur along the rows; displace: the blurred matte; warp: the
// displacement.
StructuredBuffer<float> inBuf;
// warp: the plate.
StructuredBuffer<float> auxBuf;
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgeDistortParams> params;

// Mirrored in Engine/Nodes/Filter/EdgeDistort.cpp.
static const uint kDistortFlagSourcePremultiplied = 1;
static const uint kDistortFlagPremultiplyOutput = 2;
// The filter's clamp, where Resampler::filterHonoursClamp() says it acts.
static const uint kDistortFlagClamp = 4;
static const uint kDistortFlagJacobian = 8;
static const uint kDistortFlagVector = 16;
static const uint kDistortFlagPassThrough = 32;

// EdgeDistortWarp::kMaxJacobian.
static const float kMaxJacobian = 4.0;

// EdgeFillKit::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

// Component c of srcBuf's image at (x, y), 0 past its pixels.
float sourceValue(int x, int y, uint c)
{
    if (x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2 || c >= params.srcChannels)
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + c]);
}

float straightColour(float colour, float alpha)
{
    return ((params.flags & kDistortFlagSourcePremultiplied) != 0u && alpha > kAlphaEpsilon) ? (colour / alpha) : colour;
}

uint domainIndex(uint x, uint y)
{
    return y * params.domWidth + x;
}

// The rows of the matte blurred, reads clamped to the domain, the taps summed in pairs in the
// CPU's order.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedistort_blurx(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const int x = int(tid.x);
    const int last = int(params.domWidth) - 1;
    const uint row = tid.y * params.domWidth;
    precise float acc = weightBuf[0] * inBuf[row + tid.x];
    for (int k = 1; k <= int(params.radiusX); ++k) {
        precise float pair = inBuf[row + uint(max(x - k, 0))] + inBuf[row + uint(min(x + k, last))];
        precise float term = weightBuf[k] * pair;
        acc = acc + term;
    }
    outBuf[row + tid.x] = acc;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgedistort_blury(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const int y = int(tid.y);
    const int last = int(params.domHeight) - 1;
    const uint weights = params.radiusX + 1u;
    precise float acc = weightBuf[weights] * inBuf[domainIndex(tid.x, tid.y)];
    for (int k = 1; k <= int(params.radiusY); ++k) {
        precise float pair = inBuf[domainIndex(tid.x, uint(max(y - k, 0)))] + inBuf[domainIndex(tid.x, uint(min(y + k, last)))];
        precise float term = weightBuf[weights + uint(k)] * pair;
        acc = acc + term;
    }
    outBuf[domainIndex(tid.x, tid.y)] = acc;
}

// The displacement: each axis's gain times the central difference of the blurred matte, or with
// kDistortFlagVector each axis's amount times the Vector input's first two components; held to a
// length of amountX, y measured in the pixels of x, 0 when not finite.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedistort_displace(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    precise float dx;
    precise float dy;
    if ((params.flags & kDistortFlagVector) != 0u) {
        const int x = params.domX1 + int(tid.x);
        const int y = params.domY1 + int(tid.y);
        const bool hasVector = params.srcChannels >= 2u;
        const float u = hasVector ? sourceValue(x, y, 0u) : 0.0;
        const float v = hasVector ? sourceValue(x, y, 1u) : 0.0;
        dx = params.amountX * u;
        dy = params.amountY * v;
    } else {
        const uint xl = (tid.x == 0u) ? 0u : (tid.x - 1u);
        const uint xr = min(tid.x + 1u, params.domWidth - 1u);
        const uint yb = (tid.y == 0u) ? 0u : (tid.y - 1u);
        const uint ya = min(tid.y + 1u, params.domHeight - 1u);
        precise float gx = (inBuf[domainIndex(xr, tid.y)] - inBuf[domainIndex(xl, tid.y)]) * 0.5;
        precise float gy = (inBuf[domainIndex(tid.x, ya)] - inBuf[domainIndex(tid.x, yb)]) * 0.5;
        dx = params.gainX * gx;
        dy = params.gainY * gy;
    }
    if (!isFiniteF(dx) || !isFiniteF(dy)) {
        dx = 0.0;
        dy = 0.0;
    } else {
        precise float w = dy * params.aspect;
        precise float length2 = dx * dx + w * w;
        precise float limit = params.amountX * params.amountX;
        if (length2 > limit) {
            precise float s = params.amountX / sqrt(length2);
            dx = dx * s;
            dy = dy * s;
        }
    }
    const uint i = domainIndex(tid.x, tid.y) * 2u;
    outBuf[i] = dx;
    outBuf[i + 1u] = dy;
}

// The straight colour of the source over the domain, four floats a pixel.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedistort_plate(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint3 tid = uint3(dispatchId.x, dispatchId.y + params.bandFirstRow, dispatchId.z);
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const int x = params.domX1 + int(tid.x);
    const int y = params.domY1 + int(tid.y);
    const float a = sourceValue(x, y, 3u);
    const uint i = domainIndex(tid.x, tid.y) * 4u;
    for (uint c = 0u; c < 3u; ++c)
        outBuf[i + c] = straightColour(sourceValue(x, y, c), a);
    outBuf[i + 3u] = 0.0;
}

float2 displacementAt(uint x, uint y)
{
    const uint i = domainIndex(x, y) * 2u;
    return float2(inBuf[i], inBuf[i + 1u]);
}

float jacobianEntry(float v)
{
    return clamp(v, -kMaxJacobian, kMaxJacobian);
}

ResampleSource plateSource()
{
    ResampleSource src;
    src.buf = auxBuf;
    src.offset = 0u;
    src.stride = params.domWidth * 4u;
    src.x1 = params.domX1;
    src.y1 = params.domY1;
    src.x2 = params.domX1 + int(params.domWidth);
    src.y2 = params.domY1 + int(params.domHeight);
    src.nComps = 4u;
    src.valid = params.domWidth > 0u && params.domHeight > 0u;
    src.edgeMode = kEdgeBlack;
    return src;
}

// One band of the output: the plate where the displacement is 0, elsewhere the plate sampled at
// the pixel's centre plus its displacement, as Resampler::resampleRowFromCoords() samples a
// coordinate map; then the straight colour, times the source's alpha with kDistortFlagPremultiplyOutput,
// and the source's alpha. With kDistortFlagPassThrough, the source.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedistort_warp(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * params.dstChannels;
    if ((params.flags & kDistortFlagPassThrough) != 0u) {
        for (uint c = 0u; c < params.dstChannels; ++c)
            outBuf[dst + c] = sourceValue(x, y, c);
        return;
    }
    const uint px = uint(x - params.domX1);
    const uint py = uint(y - params.domY1);
    const float2 d = displacementAt(px, py);
    float4 v;
    if (d.x == 0.0 && d.y == 0.0) {
        const uint i = domainIndex(px, py) * 4u;
        v = float4(auxBuf[i], auxBuf[i + 1u], auxBuf[i + 2u], 0.0);
    } else {
        precise float sx = float(x) + 0.5 + d.x;
        precise float sy = float(y) + 0.5 + d.y;
        float4 J = float4(0.0, 0.0, 0.0, 0.0);
        const bool jacobian = (params.flags & kDistortFlagJacobian) != 0u;
        if (jacobian) {
            const uint xl = (px == 0u) ? 0u : (px - 1u);
            const uint xr = min(px + 1u, params.domWidth - 1u);
            const uint yb = (py == 0u) ? 0u : (py - 1u);
            const uint ya = min(py + 1u, params.domHeight - 1u);
            const float2 left = displacementAt(xl, py);
            const float2 right = displacementAt(xr, py);
            const float2 below = displacementAt(px, yb);
            const float2 above = displacementAt(px, ya);
            precise float jxx = 1.0 + (right.x - left.x) * 0.5;
            precise float jxy = (above.x - below.x) * 0.5;
            precise float jyx = (right.y - left.y) * 0.5;
            precise float jyy = 1.0 + (above.y - below.y) * 0.5;
            J = float4(jacobianEntry(jxx), jacobianEntry(jxy), jacobianEntry(jyx), jacobianEntry(jyy));
        }
        FilterSpec spec;
        spec.filter = params.filter;
        spec.lobes = params.lobes;
        spec.B = params.B;
        spec.C = params.C;
        const int4 domain = int4(params.domX1, params.domY1, params.domX1 + int(params.domWidth), params.domY1 + int(params.domHeight));
        v = sampleAt(plateSource(), sx, sy, J, jacobian, spec, (params.flags & kDistortFlagClamp) != 0u, kWrapNone, kWrapNone, domain);
    }
    const float a = sourceValue(x, y, 3u);
    for (uint c = 0u; c < 3u; ++c) {
        precise float out = ((params.flags & kDistortFlagPremultiplyOutput) != 0u) ? (v[c] * a) : v[c];
        outBuf[dst + c] = out;
    }
    outBuf[dst + 3u] = a;
}

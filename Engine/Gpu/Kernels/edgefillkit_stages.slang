import edgefillkit;

// EdgeFillKit's GPU stages, recorded by EdgeFillKit::recordWeightsGpu() and recordEdgeMaskGpu():
// the solid weights over a window, or with an erosion the matte values that
// ierodedilate.slang erodes and edgefillkit_ramp then ramps, and the edge mask. The weights are
// tightly packed, winWidth floats a row from the window's bottom row.
//
// EdgeFillKitParams and EdgeFillKitConstants mirror EdgeFillKitGpuParams and
// EdgeFillKitGpuConstants in Engine/Nodes/Filter/EdgeFillKit.cpp.

struct EdgeFillKitConstants
{
    float threshold;
    float lo;
    float hi;
    float softness;
    float lumaR;
    float lumaG;
    float lumaB;
    // The Matte's pixels (matX1, matY1)-(matX2, matY2), matChannels floats each, from matOffset,
    // rows matStride floats apart.
    int matX1;
    int matY1;
    int matX2;
    int matY2;
    uint matOffset;
    uint matStride;
    uint matChannels;
};

// weight and mask: the source image.
StructuredBuffer<uint> srcBuf;
// weight: the Matte image.
StructuredBuffer<uint> matteBuf;
StructuredBuffer<EdgeFillKitConstants> constBuf;
// weight: written; ramp: ramped in place; mask: read.
RWStructuredBuffer<float> weightBuf;
// mask: outWidth x outHeight pixels at (outX1, outY1), the first at dstOffset.
RWStructuredBuffer<float> outBuf;

struct EdgeFillKitParams
{
    int winX1;
    int winY1;
    uint winWidth;
    uint winHeight;
    // EdgeFillMatteEnum.
    uint matte;
    // kFlag*.
    uint flags;
    // The source's pixels that exist, the first at srcOffset; its alpha is component alphaComp,
    // none when that is negative.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    int alphaComp;
    int outX1;
    int outY1;
    uint outWidth;
    uint outHeight;
    uint dstOffset;
    uint dstStride;
    uint dstChannels;
    // mask: the pixels with a mask, within the window; 0 elsewhere.
    int validX1;
    int validY1;
    int validX2;
    int validY2;
};
[[vk::push_constant]] ConstantBuffer<EdgeFillKitParams> params;

// Mirrored in Engine/Nodes/Filter/EdgeFillKit.cpp.
static const uint kFlagRamp = 1;
static const uint kFlagMatteRead = 2;

float sourceAlpha(int x, int y)
{
    if (params.alphaComp < 0 || x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2)
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + uint(params.alphaComp)]);
}

float matteValue(EdgeFillKitConstants k, int x, int y)
{
    if (x < k.matX1 || y < k.matY1 || x >= k.matX2 || y >= k.matY2)
        return 0.0;
    const uint base = k.matOffset + uint(y - k.matY1) * k.matStride + uint(x - k.matX1) * k.matChannels;
    float4 px = float4(0.0, 0.0, 0.0, 0.0);
    for (uint c = 0u; c < k.matChannels && c < 4u; ++c)
        px[c] = asfloat(matteBuf[base + c]);
    return edgeFillMattePixelValue(edgeFillMatteIsLuminance(params.matte), float3(k.lumaR, k.lumaG, k.lumaB), k.matChannels, px);
}

// EdgeFillKit::weightsRow(), or without kFlagRamp the matte values it ramps.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgefillkit_weight(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.winWidth || tid.y >= params.winHeight)
        return;
    const uint i = tid.y * params.winWidth + tid.x;
    if (params.matte == kEdgeFillMatteNone) {
        weightBuf[i] = 1.0;
        return;
    }
    const bool fromSource = edgeFillMatteReadsSource(params.matte);
    if (!fromSource && (params.flags & kFlagMatteRead) == 0u) {
        weightBuf[i] = 0.0;
        return;
    }
    const int x = params.winX1 + int(tid.x);
    const int y = params.winY1 + int(tid.y);
    const EdgeFillKitConstants k = constBuf[0];
    const float raw = fromSource ? sourceAlpha(x, y) : matteValue(k, x, y);
    const float v = edgeFillOrient(params.matte, raw);
    weightBuf[i] = ((params.flags & kFlagRamp) != 0u) ? edgeFillSolidWeight(v, k.threshold, k.lo, k.hi, k.softness) : v;
}

// The solid weights of the eroded matte values, in place.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgefillkit_ramp(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.winWidth || tid.y >= params.winHeight)
        return;
    const uint i = tid.y * params.winWidth + tid.x;
    const EdgeFillKitConstants k = constBuf[0];
    weightBuf[i] = edgeFillSolidWeight(weightBuf[i], k.threshold, k.lo, k.hi, k.softness);
}

// The edge mask, alpha * (1 - w), into every channel of the output.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgefillkit_mask(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    float mask = 0.0;
    if (x >= params.validX1 && y >= params.validY1 && x < params.validX2 && y < params.validY2) {
        const float w = weightBuf[uint(y - params.winY1) * params.winWidth + uint(x - params.winX1)];
        mask = edgeFillEdgeMask(sourceAlpha(x, y), w);
    }
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * params.dstChannels;
    for (uint c = 0u; c < params.dstChannels; ++c)
        outBuf[dst + c] = mask;
}

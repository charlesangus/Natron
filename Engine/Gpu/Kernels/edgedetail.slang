// EdgeDetail's high pass (Engine/Nodes/Filter/EdgeDetail.cpp), recorded by its pass list's GPU
// recorder: the plate, the straight colour of the Original over the detail domain; the plate's FIR
// Gaussian, Blur's own blurPass (Engine/Gpu/GpuBlur.cpp); then the combine, which adds the amount
// times the plate minus its blur, times the mask, to the Source's straight colour.
//
// The plate and its blur are tightly packed, three floats a pixel of the detail domain from its
// bottom row. The arithmetic the CPU rounds step by step is `precise`, so that nothing is
// reassociated or fused.
//
// EdgeDetailParams mirrors EdgeDetailGpuParams in Engine/Nodes/Filter/EdgeDetail.cpp.

import edgefillkit;

struct EdgeDetailParams
{
    // The detail domain, the rect of the plate and of its blur.
    int domX1;
    int domY1;
    uint domWidth;
    uint domHeight;
    // kDetailFlag*.
    uint flags;
    float amount;
    // The luma of red, green and blue, which kDetailFlagMaskLuminance weighs the mask by.
    float lumaR;
    float lumaG;
    float lumaB;
    // The first row of the band dispatched, whose rows are dispatchId.y + bandFirstRow.
    uint bandFirstRow;
    // plate: the Original; combine: the Source. None when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // combine: the image the mask is read from, none when maskX2 <= maskX1; without
    // kDetailFlagMaskInput the mask is its component maskComp.
    int maskX1;
    int maskY1;
    int maskX2;
    int maskY2;
    uint maskOffset;
    uint maskStride;
    uint maskChannels;
    uint maskComp;
    // combine: the rect written, its first pixel at dstOffset.
    int outX1;
    int outY1;
    uint outWidth;
    uint outHeight;
    uint dstOffset;
    uint dstStride;
    uint dstChannels;
};

StructuredBuffer<float> srcBuf;
StructuredBuffer<float> maskBuf;
StructuredBuffer<float> plateBuf;
StructuredBuffer<float> blurBuf;
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgeDetailParams> params;

// Mirrored in Engine/Nodes/Filter/EdgeDetail.cpp.
static const uint kDetailFlagSourcePremultiplied = 1;
static const uint kDetailFlagOriginalPremultiplied = 2;
static const uint kDetailFlagPremultiplyOutput = 4;
static const uint kDetailFlagPassThrough = 8;
static const uint kDetailFlagHasDetail = 16;
static const uint kDetailFlagMaskInput = 32;
static const uint kDetailFlagMaskLuminance = 64;

// EdgePush::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

bool hasFlag(uint flag)
{
    return (params.flags & flag) != 0u;
}

// Component c of srcBuf's image at (x, y), 0 past its pixels.
float sourceComp(int x, int y, uint c)
{
    if (x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2 || c >= params.srcChannels)
        return 0.0;
    return srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + c];
}

float maskValue(int x, int y, uint c)
{
    if (x < params.maskX1 || y < params.maskY1 || x >= params.maskX2 || y >= params.maskY2 || c >= params.maskChannels)
        return 0.0;
    return maskBuf[params.maskOffset + uint(y - params.maskY1) * params.maskStride + uint(x - params.maskX1) * params.maskChannels + c];
}

float straightColour(float colour, float alpha, bool premultiplied)
{
    return (premultiplied && alpha > kAlphaEpsilon) ? (colour / alpha) : colour;
}

float maskAt(int x, int y)
{
    if (hasFlag(kDetailFlagMaskInput)) {
        const float4 px = float4(maskValue(x, y, 0u), maskValue(x, y, 1u), maskValue(x, y, 2u), maskValue(x, y, 3u));
        return edgeFillMattePixelValue(hasFlag(kDetailFlagMaskLuminance), float3(params.lumaR, params.lumaG, params.lumaB), params.maskChannels, px);
    }
    return maskValue(x, y, params.maskComp);
}

// The Original's straight colour over the detail domain. An image of a single component
// is its alpha, as PassExec::readSourceRow() maps it to four.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedetail_plate(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint tx = dispatchId.x;
    const uint ty = dispatchId.y + params.bandFirstRow;
    if (tx >= params.domWidth || ty >= params.domHeight)
        return;
    const int x = params.domX1 + int(tx);
    const int y = params.domY1 + int(ty);
    const bool single = params.srcChannels == 1u;
    const float a = single ? sourceComp(x, y, 0u) : sourceComp(x, y, 3u);
    const float r = single ? 0.0 : sourceComp(x, y, 0u);
    const float g = single ? 0.0 : sourceComp(x, y, 1u);
    const float b = single ? 0.0 : sourceComp(x, y, 2u);
    const bool premultiplied = hasFlag(kDetailFlagOriginalPremultiplied);
    const uint i = (ty * params.domWidth + tx) * 3u;
    outBuf[i] = straightColour(r, a, premultiplied);
    outBuf[i + 1u] = straightColour(g, a, premultiplied);
    outBuf[i + 2u] = straightColour(b, a, premultiplied);
}

// One colour channel of the combine: the Source's straight colour plus add, times the Source's
// alpha with kDetailFlagPremultiplyOutput.
float composite(float colour, float alpha, float add)
{
    precise float v = straightColour(colour, alpha, hasFlag(kDetailFlagSourcePremultiplied)) + add;
    precise float premultiplied = v * alpha;
    return hasFlag(kDetailFlagPremultiplyOutput) ? premultiplied : v;
}

// The amount times one channel of the detail, times the mask, in the CPU's order.
float scaledDetail(uint i, float m)
{
    precise float d = plateBuf[i] - blurBuf[i];
    precise float scaled = params.amount * d;
    precise float masked = scaled * m;
    return masked;
}

// One band of the output: with kDetailFlagPassThrough the Source's components as they are;
// otherwise each colour channel composited with the detail where the detail domain covers the
// pixel, and the Source's alpha.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgedetail_combine(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint tx = dispatchId.x;
    const uint row = dispatchId.y + params.bandFirstRow;
    if (tx >= params.outWidth || row >= params.outHeight)
        return;
    const int x = params.outX1 + int(tx);
    const int y = params.outY1 + int(row);
    const uint dst = params.dstOffset + row * params.dstStride + tx * params.dstChannels;
    if (hasFlag(kDetailFlagPassThrough)) {
        if (params.dstChannels > 0u)
            outBuf[dst] = sourceComp(x, y, 0u);
        if (params.dstChannels > 1u)
            outBuf[dst + 1u] = sourceComp(x, y, 1u);
        if (params.dstChannels > 2u)
            outBuf[dst + 2u] = sourceComp(x, y, 2u);
        if (params.dstChannels > 3u)
            outBuf[dst + 3u] = sourceComp(x, y, 3u);
        return;
    }
    const float a = sourceComp(x, y, 3u);
    float addR = 0.0;
    float addG = 0.0;
    float addB = 0.0;
    const bool inDomain = x >= params.domX1 && y >= params.domY1 && x < params.domX1 + int(params.domWidth) && y < params.domY1 + int(params.domHeight);
    if (hasFlag(kDetailFlagHasDetail) && inDomain) {
        const float m = maskAt(x, y);
        const uint i = (uint(y - params.domY1) * params.domWidth + uint(x - params.domX1)) * 3u;
        addR = scaledDetail(i, m);
        addG = scaledDetail(i + 1u, m);
        addB = scaledDetail(i + 2u, m);
    }
    outBuf[dst] = composite(sourceComp(x, y, 0u), a, addR);
    outBuf[dst + 1u] = composite(sourceComp(x, y, 1u), a, addG);
    outBuf[dst + 2u] = composite(sourceComp(x, y, 2u), a, addB);
    outBuf[dst + 3u] = a;
}

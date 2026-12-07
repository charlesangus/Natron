// EdgePushVector's fill (Engine/Nodes/Filter/EdgePushVector.cpp), recorded by its pass list's GPU
// recorder over the domain, after EdgeFillKit's weights: the initial colour and coverage, then for
// each iteration the blurs of the coverage, its gradient, the blurs of the gradient and the push,
// each a dispatch of its own; then the fill, which edgepush_composite reads.
//
// The state is four floats a pixel from the bottom row: the colour times the coverage, then the
// coverage. The blurred coverage, the gradient and the blurs' intermediate are two floats a pixel.
// The arithmetic is `precise`, in the CPU's order, so that nothing is reassociated or fused where
// the CPU rounds each operation; the device's division and square root are not correctly rounded,
// so parity with the CPU is a tolerance. Each kernel reads one pixel per tap or per step, so that
// no loop bounded by the parameters fills an array.
//
// EdgePushVectorParams mirrors EdgePushVectorGpuParams in Engine/Nodes/Filter/EdgePushVector.cpp.

import linesampler;

struct EdgePushVectorParams
{
    // The domain, the rect of the weights and of every buffer.
    uint width;
    uint height;
    int extX1;
    int extY1;
    // The source's pixels that exist, the first at srcOffset; none when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // kFlag*.
    uint flags;
    // blur: the axis, the taps from tapOffset, and the component inChannel of the inStride floats
    // a pixel read, nChannels of them.
    uint vertical;
    int radius;
    uint tapOffset;
    uint inStride;
    uint inChannel;
    uint nChannels;
    // push: the segment's length in pixels and its steps.
    float length;
    int steps;
};

// init: the source image.
StructuredBuffer<uint> srcBuf;
// init: the solid weights over the domain.
StructuredBuffer<float> weightBuf;
// blur: the Gaussian taps of both blurs, each from its centre outwards.
StructuredBuffer<float> tapBuf;
// The state, coverage or gradient read.
StructuredBuffer<float> inBuf;
// push: the blurred gradient.
StructuredBuffer<float> auxBuf;
// The state, coverage, gradient or fill written.
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgePushVectorParams> params;

// Mirrored in Engine/Nodes/Filter/EdgePushVector.cpp.
static const uint kFlagSourcePremultiplied = 1;

// EdgeFillKit::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;
// The gradient no longer than which gives no direction.
static const float kGradientEpsilon = 1e-6;

// Component c of the source at (x, y), 0 past its pixels.
float sourceValue(int x, int y, uint c)
{
    if (x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2 || c >= params.srcChannels)
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + c]);
}

float4 readState(uint i)
{
    return float4(inBuf[i * 4u], inBuf[i * 4u + 1u], inBuf[i * 4u + 2u], inBuf[i * 4u + 3u]);
}

void writeState(uint i, float4 v)
{
    outBuf[i * 4u] = v.x;
    outBuf[i * 4u + 1u] = v.y;
    outBuf[i * 4u + 2u] = v.z;
    outBuf[i * 4u + 3u] = v.w;
}

// EdgeFillKit::straightColour().
float straightColour(float colour, float a, bool premultiplied)
{
    precise float straight = (premultiplied && a > kAlphaEpsilon) ? (colour / a) : colour;
    return straight;
}

// The state at (x, y) of the domain, 0 outside it.
float4 stateAt(int x, int y)
{
    if (x < 0 || y < 0 || x >= int(params.width) || y >= int(params.height))
        return float4(0.0, 0.0, 0.0, 0.0);
    return readState(uint(y) * params.width + uint(x));
}

// The colour times the solid weight, and the weight.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepushvector_init(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const uint i = tid.y * params.width + tid.x;
    const int x = params.extX1 + int(tid.x);
    const int y = params.extY1 + int(tid.y);
    const float w = weightBuf[i];
    const float a = sourceValue(x, y, 3u);
    const bool premultiplied = (params.flags & kFlagSourcePremultiplied) != 0u;
    precise float r = w * straightColour(sourceValue(x, y, 0u), a, premultiplied);
    precise float g = w * straightColour(sourceValue(x, y, 1u), a, premultiplied);
    precise float b = w * straightColour(sourceValue(x, y, 2u), a, premultiplied);
    writeState(i, float4(r, g, b, w));
}

// One axis of a Gaussian blur, its reads clamped to the domain, into two floats a pixel.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepushvector_blur(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    precise float acc0 = 0.0;
    precise float acc1 = 0.0;
    for (int k = -params.radius; k <= params.radius; ++k) {
        const int qx = (params.vertical != 0u) ? x : clamp(x + k, 0, int(params.width) - 1);
        const int qy = (params.vertical != 0u) ? clamp(y + k, 0, int(params.height) - 1) : y;
        const uint at = (uint(qy) * params.width + uint(qx)) * params.inStride + params.inChannel;
        const float tap = tapBuf[params.tapOffset + uint(abs(k))];
        acc0 += tap * inBuf[at];
        if (params.nChannels > 1u)
            acc1 += tap * inBuf[at + 1u];
    }
    const uint i = tid.y * params.width + tid.x;
    outBuf[i * 2u] = acc0;
    outBuf[i * 2u + 1u] = acc1;
}

// The central difference of the blurred coverage, its reads clamped to the domain.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepushvector_gradient(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    const int w = int(params.width);
    const int h = int(params.height);
    const float right = inBuf[(uint(y) * params.width + uint(min(x + 1, w - 1))) * 2u];
    const float left = inBuf[(uint(y) * params.width + uint(max(x - 1, 0))) * 2u];
    const float above = inBuf[(uint(min(y + 1, h - 1)) * params.width + uint(x)) * 2u];
    const float below = inBuf[(uint(max(y - 1, 0)) * params.width + uint(x)) * 2u];
    precise float gx = 0.5 * (right - left);
    precise float gy = 0.5 * (above - below);
    const uint i = tid.y * params.width + tid.x;
    outBuf[i * 2u] = gx;
    outBuf[i * 2u + 1u] = gy;
}

// Whether the pixel (ox, oy) from the pushed one is within Length of it. The push never reads a
// farther one, so that it moves the colour no further than Length, as on the CPU.
bool withinLength(int ox, int oy, float lengthSq)
{
    return !(float(ox * ox + oy * oy) > lengthSq);
}

// The push of a pixel that is not solid: the average of the state over the steps along its
// normal, put under its own.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepushvector_push(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const uint i = tid.y * params.width + tid.x;
    const float4 own = readState(i);
    const float a = own.w;
    if (!(a < 1.0)) {
        writeState(i, own);
        return;
    }
    const float gx = auxBuf[i * 2u];
    const float gy = auxBuf[i * 2u + 1u];
    precise float len = sqrt(gx * gx + gy * gy);
    if (!(len > kGradientEpsilon) || isinf(len)) {
        writeState(i, own);
        return;
    }
    precise float dx = params.length * (gx / len);
    precise float dy = params.length * (gy / len);
    // In absolute pixel coordinates, as on the CPU, so that the taps' weights round the same in
    // every domain that holds the pixel.
    const float cx = float(params.extX1 + int(tid.x)) + 0.5;
    const float cy = float(params.extY1 + int(tid.y)) + 0.5;
    precise float lengthSq = params.length * params.length;
    precise float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    for (int s = 0; s < params.steps; ++s) {
        const float t = lineStepPosition(s, params.steps);
        precise float sx = cx + t * dx;
        precise float sy = cy + t * dy;
        const LineTap tap = lineTap(sx, sy);
        const int x0 = tap.corner.x - params.extX1;
        const int y0 = tap.corner.y - params.extY1;
        const int ox = x0 - int(tid.x);
        const int oy = y0 - int(tid.y);
        precise float4 v = float4(0.0, 0.0, 0.0, 0.0);
        if (withinLength(ox, oy, lengthSq))
            v += tap.weights.x * stateAt(x0, y0);
        if (withinLength(ox + 1, oy, lengthSq))
            v += tap.weights.y * stateAt(x0 + 1, y0);
        if (withinLength(ox, oy + 1, lengthSq))
            v += tap.weights.z * stateAt(x0, y0 + 1);
        if (withinLength(ox + 1, oy + 1, lengthSq))
            v += tap.weights.w * stateAt(x0 + 1, y0 + 1);
        acc += v;
    }
    precise float4 pushed = acc / float(params.steps);
    precise float4 grown = own + (1.0 - a) * pushed;
    writeState(i, grown);
}

// The fill, the colour divided by the coverage where there is some, in the layout edgepush.slang's
// readIn() reads.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepushvector_resolve(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const uint i = tid.y * params.width + tid.x;
    const float4 s = readState(i);
    float4 fill = float4(0.0, 0.0, 0.0, s.w);
    if (s.w > kAlphaEpsilon) {
        precise float r = s.x / s.w;
        precise float g = s.y / s.w;
        precise float b = s.z / s.w;
        fill.xyz = float3(r, g, b);
    }
    writeState(i, fill);
}

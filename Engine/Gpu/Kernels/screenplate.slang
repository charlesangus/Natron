import exactdivide;

// The point steps of ScreenPlate::renderOp() in Engine/Nodes/Keyer/ScreenPlate.cpp, statement for
// statement; its blurs and dilate run as blur_lines and morphology dispatches between them. The
// scratch planes are tightly packed over the buffer rect, one or four floats a pixel. Helpers
// return once and select channels without indexed writes: lavapipe miscompiles early returns
// inside inlined helpers and variable-index writes to local vectors.

// The Source and the Inside Mask images.
RWStructuredBuffer<float> sourceBuf;
RWStructuredBuffer<float> insideBuf;
// One float a pixel.
RWStructuredBuffer<float> matteIn;
RWStructuredBuffer<float> matteOut;
// Four floats a pixel.
RWStructuredBuffer<float> colorIn;
RWStructuredBuffer<float> colorOut;
// One float a pixel.
RWStructuredBuffer<float> patchBuf;
// Four floats a pixel.
RWStructuredBuffer<float> spreadBuf;
// Four floats a pixel over the rect of the final dispatch.
RWStructuredBuffer<float> resultBuf;

static const uint kSpFlagGreen = 1;
static const uint kSpFlagSpreads = 2;
// The images' component counts sit in the flags, which keeps the block within the 128 bytes of
// push constants every device offers.
static const uint kSpSourceCompsShift = 8;
static const uint kSpInsideCompsShift = 16;

// ScreenPlateGpuParams in ScreenPlate.cpp mirrors it word for word.
struct ScreenPlateParams
{
    // The pixels a dispatch covers.
    int originX;
    int originY;
    uint width;
    uint height;
    // The scratch planes' rect.
    int bufX1;
    int bufY1;
    uint bufWidth;
    uint flags;
    // Pixel (x, y) of the Source is at sourceOffset + (y - sourceY1) * sourceStride + (x - sourceX1) times its
    // component count, for x in [sourceX1, sourceX2) and y in [sourceY1, sourceY2); it reads zero elsewhere.
    uint sourceOffset;
    uint sourceStride;
    int sourceX1;
    int sourceY1;
    int sourceX2;
    int sourceY2;
    // The Inside Mask, likewise.
    uint insideOffset;
    uint insideStride;
    int insideX1;
    int insideY1;
    int insideX2;
    int insideY2;
    float darksR;
    float darksG;
    float darksB;
    float lightsR;
    float lightsG;
    float lightsB;
    // The blurred step values the erode remaps to 0 and 1.
    float erodeLow;
    float erodeHigh;
    float level;
};

[[vk::push_constant]]
ConstantBuffer<ScreenPlateParams> params;

// kGradeMix.
static const float kSpGradeMix = 0.326;
// kResidueAlpha.
static const float kSpResidueAlpha = 1e-12;

uint spSourceComps()
{
    return (params.flags >> kSpSourceCompsShift) & 0xFF;
}

uint spInsideComps()
{
    return (params.flags >> kSpInsideCompsShift) & 0xFF;
}

bool spInside(int x, int y, int x1, int y1, int x2, int y2)
{
    return (x >= x1) && (x < x2) && (y >= y1) && (y < y2);
}

// readRgbaRow()'s colour: zero outside the image, and an image of one component has none.
float3 spReadSource(int x, int y)
{
    float3 c = float3(0.0, 0.0, 0.0);
    if (spInside(x, y, params.sourceX1, params.sourceY1, params.sourceX2, params.sourceY2) && (spSourceComps() >= 2))
    {
        const uint base = params.sourceOffset + uint(y - params.sourceY1) * params.sourceStride + uint(x - params.sourceX1) * spSourceComps();
        c.x = sourceBuf[base];
        c.y = sourceBuf[base + 1];
        if (spSourceComps() > 2)
            c.z = sourceBuf[base + 2];
    }
    return c;
}

// readRgbaRow()'s alpha: zero outside the image, the only component of a one-component image, and
// zero for two or three components.
float spReadInsideAlpha(int x, int y)
{
    float a = 0.0;
    if (spInside(x, y, params.insideX1, params.insideY1, params.insideX2, params.insideY2))
    {
        const uint base = params.insideOffset + uint(y - params.insideY1) * params.insideStride + uint(x - params.insideX1) * spInsideComps();
        if (spInsideComps() >= 4)
            a = insideBuf[base + 3];
        else if (spInsideComps() == 1)
            a = insideBuf[base];
    }
    return a;
}

// clampUnit(): a NaN reads 0.
float spClampUnit(float v)
{
    return (v > 0.0) ? ((v < 1.0) ? v : 1.0) : 0.0;
}

// std::max(0.f, v): a NaN reads 0.
float spFloor0(float v)
{
    return (0.0 < v) ? v : 0.0;
}

float spGrade(float v, float lights, float darks)
{
    precise float lifted = v * lights + darks;
    const float grade = spFloor0(lifted);
    precise float mixed = (1.0 - kSpGradeMix) * v + kSpGradeMix * grade;
    return spFloor0(mixed);
}

// colorDifferenceAlphaFloat(rgb, rgb, channel, 1, 1): green or blue, against the graded colour
// itself.
float spKeyAlpha(float3 rgb, bool green)
{
    const float screenValue = green ? rgb.y : rgb.z;
    const float complement = green ? rgb.z : rgb.y;
    precise float redTerm = rgb.x * 1.0;
    precise float complementTerm = complement * 1.0;
    precise float minusRed = screenValue - redTerm;
    precise float difference = minusRed - complementTerm;
    float result = 1.0;
    if (!(screenValue <= 0.0) && !(difference <= 0.0))
    {
        const float ratio = divideRounded(difference, difference);
        precise float alpha = 1.0 - ratio;
        result = alpha;
    }
    return result;
}

uint spBufferIndex(int x, int y)
{
    return uint(y - params.bufY1) * params.bufWidth + uint(x - params.bufX1);
}

// The screen matte, 1 minus the key of the graded source and the Inside Mask, into matteOut.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenplate_key(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const float3 px = spReadSource(x, y);
    const float3 graded = float3(spGrade(px.x, params.lightsR, params.darksR), spGrade(px.y, params.lightsG, params.darksG), spGrade(px.z, params.lightsB, params.darksB));
    const float key = spClampUnit(spKeyAlpha(graded, (params.flags & kSpFlagGreen) != 0));
    const float inside = spClampUnit(spReadInsideAlpha(x, y));
    const float held = (key < inside) ? inside : key;
    precise float matte = 1.0 - held;
    matteOut[spBufferIndex(x, y)] = matte;
}

// The erode's remap of the blurred matte from matteIn into matteOut, and the source premultiplied
// by it, with it as alpha, into colorOut.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenplate_remap(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const uint k = spBufferIndex(x, y);
    const float v = matteIn[k];
    precise float offset = v - params.erodeLow;
    precise float range = params.erodeHigh - params.erodeLow;
    const float ramp = divideRounded(offset, range);
    const float e = (v < params.erodeLow) ? 0.0 : ((v > params.erodeHigh) ? 1.0 : ramp);
    matteOut[k] = e;
    const float3 px = spReadSource(x, y);
    precise float3 premultiplied = px * e;
    colorOut[4 * k] = premultiplied.x;
    colorOut[4 * k + 1] = premultiplied.y;
    colorOut[4 * k + 2] = premultiplied.z;
    colorOut[4 * k + 3] = e;
}

// The blurred fill from colorIn unpremultiplied into colorOut, with whether it reached the pixel
// as alpha, and the patch matte, where it did not, into patchBuf.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenplate_unpremult(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const uint k = spBufferIndex(x, y);
    const float a = colorIn[4 * k + 3];
    float3 c = float3(0.0, 0.0, 0.0);
    if (abs(a) > kSpResidueAlpha)
    {
        c = float3(divideRounded(colorIn[4 * k], a), divideRounded(colorIn[4 * k + 1], a), divideRounded(colorIn[4 * k + 2], a));
    }
    const float screenValue = ((params.flags & kSpFlagGreen) != 0) ? c.y : c.z;
    const float reached = (screenValue > 0.0) ? 1.0 : 0.0;
    colorOut[4 * k] = c.x;
    colorOut[4 * k + 1] = c.y;
    colorOut[4 * k + 2] = c.z;
    colorOut[4 * k + 3] = reached;
    precise float patch = 1.0 - reached;
    patchBuf[k] = patch;
}

// The plate over the dispatch's rect into resultBuf: the filled colour from colorIn, the patch
// matte from patchBuf, the blurred spread from spreadBuf when the spread blurs and the eroded
// matte from matteIn as alpha.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenplate_final(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const uint k = spBufferIndex(x, y);
    const uint d = 4 * (tid.y * params.width + tid.x);
    const bool spreads = (params.flags & kSpFlagSpreads) != 0;
    const float3 fill = float3(colorIn[4 * k], colorIn[4 * k + 1], colorIn[4 * k + 2]);
    const float reached = colorIn[4 * k + 3];
    const float p = patchBuf[k];
    precise float uncovered = 1.0 - p;
    precise float alpha = p + reached * uncovered;

    float3 spread = fill;
    if (spreads)
    {
        const float spreadAlpha = spreadBuf[4 * k + 3];
        spread = float3(spreadBuf[4 * k], spreadBuf[4 * k + 1], spreadBuf[4 * k + 2]);
        if (abs(spreadAlpha) > kSpResidueAlpha)
            spread = float3(divideRounded(spread.x, spreadAlpha), divideRounded(spread.y, spreadAlpha), divideRounded(spread.z, spreadAlpha));
    }
    else if (reached != 0.0)
    {
        spread = float3(divideRounded(fill.x, reached), divideRounded(fill.y, reached), divideRounded(fill.z, reached));
    }

    precise float3 blended = spread * p + fill * uncovered;
    float3 v = blended;
    if (alpha != 0.0)
        v = float3(divideRounded(blended.x, alpha), divideRounded(blended.y, alpha), divideRounded(blended.z, alpha));
    precise float3 leveled = v * params.level;
    precise float matte = matteIn[k] * params.level;
    resultBuf[d] = leveled.x;
    resultBuf[d + 1] = leveled.y;
    resultBuf[d + 2] = leveled.z;
    resultBuf[d + 3] = matte;
}

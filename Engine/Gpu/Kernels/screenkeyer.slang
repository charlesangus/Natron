import exactdivide;
import keyfinish;

// ScreenKeyer::renderOp() in Engine/Nodes/Keyer/ScreenKeyer.cpp and the maths of
// Engine/Nodes/Keyer/ScreenKeyerMath.h, statement for statement. The spatial steps of
// computeSpatialMatte() run as blur, morphology and median dispatches between these entries. The
// scratch planes are tightly packed over the buffer rect: three floats a pixel for the key colour,
// one for the others. Helpers return once and select channels without indexed writes: lavapipe
// miscompiles early returns inside inlined helpers and variable-index writes to local vectors.

// The settings, one SkSettings.
RWStructuredBuffer<SkSettings> settingsBuf;
// The Source, Screen, Inside Mask and Outside Mask images.
RWStructuredBuffer<float> sourceBuf;
RWStructuredBuffer<float> screenBuf;
RWStructuredBuffer<float> insideBuf;
RWStructuredBuffer<float> outsideBuf;
// Three floats a pixel.
RWStructuredBuffer<float> keyBuf;
// One float a pixel.
RWStructuredBuffer<float> matteIn;
RWStructuredBuffer<float> matteOut;
RWStructuredBuffer<float> heldBuf;
RWStructuredBuffer<float> planeA;
RWStructuredBuffer<float> planeB;
RWStructuredBuffer<float> planeC;
RWStructuredBuffer<float> planeD;
// Four floats a pixel over the rect of the finish dispatch.
RWStructuredBuffer<float> resultBuf;

static const uint kSkFlagPreblurs = 1;
static const uint kSkFlagRollsBack = 2;
static const uint kSkFlagSpatial = 4;
static const uint kSkFlagRaises = 8;
static const uint kSkFlagFraction = 16;
static const uint kSkFlagHasScreen = 32;
static const uint kSkFlagHasInside = 64;
static const uint kSkFlagHasOutside = 128;
static const uint kSkFlagUnpremultiply = 256;
static const uint kSkFlagDespillUsesAlphaBias = 512;
static const uint kSkFlagSourceHasAlpha = 1024;
// The images' component counts sit in the flags, four bits each, which keeps the block within the
// 128 bytes of push constants every device offers.
static const uint kSkSourceCompsShift = 16;
static const uint kSkScreenCompsShift = 20;
static const uint kSkInsideCompsShift = 24;
static const uint kSkOutsideCompsShift = 28;

static const uint kSkViewSource = 0;
static const uint kSkViewSourceAlpha = 1;
static const uint kSkViewScreenMatte = 2;
static const uint kSkViewInsideMask = 3;
static const uint kSkViewOutsideMask = 4;
static const uint kSkViewCombinedMatte = 5;
static const uint kSkViewStatus = 6;
static const uint kSkViewIntermediateResult = 7;

// FLT_EPSILON.
static const float kSkFltEpsilon = asfloat(0x34000000u);

// ScreenKeyerGpuParams in ScreenKeyer.cpp mirrors it word for word.
struct ScreenKeyerParams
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
    // The Screen, the Inside Mask and the Outside Mask, likewise.
    uint screenOffset;
    uint screenStride;
    int screenX1;
    int screenY1;
    int screenX2;
    int screenY2;
    uint insideOffset;
    uint insideStride;
    int insideX1;
    int insideY1;
    int insideX2;
    int insideY2;
    uint outsideOffset;
    uint outsideStride;
    int outsideX1;
    int outsideY1;
    int outsideX2;
    int outsideY2;
};

[[vk::push_constant]]
ConstantBuffer<ScreenKeyerParams> params;

// ScreenKeyerGpuSettings in ScreenKeyer.cpp mirrors it word for word: scalars only, so that the
// structured buffer's layout has no padding.
struct SkSettings
{
    float screenColorR;
    float screenColorG;
    float screenColorB;
    float screenGain;
    float screenBalance;
    float alphaScaleR;
    float alphaScaleG;
    float alphaScaleB;
    float despillScaleR;
    float despillScaleG;
    float despillScaleB;
    float clipBlack;
    float clipWhite;
    float screenReplaceR;
    float screenReplaceG;
    float screenReplaceB;
    float midtonesAt;
    float shadowGain;
    float midtonesGain;
    float highlightsGain;
    float insideReplaceR;
    float insideReplaceG;
    float insideReplaceB;
    float lumaR;
    float lumaG;
    float lumaB;
    float rollbackFraction;
    float dilateFraction;
    uint view;
    uint screenReplace;
    uint insideComponent;
    uint sourceAlpha;
    uint insideReplace;
    uint outsideComponent;
    // The Source's region the matte is pulled from, its edge repeating beyond it; empty reads zero.
    int regionX1;
    int regionY1;
    int regionX2;
    int regionY2;
};

struct SkView
{
    uint offset;
    uint stride;
    int x1;
    int y1;
    int x2;
    int y2;
    uint comps;
};

bool skFlag(uint flag)
{
    return (params.flags & flag) != 0;
}

uint skComps(uint shift)
{
    return (params.flags >> shift) & 0xF;
}

SkView skSourceView()
{
    SkView v;
    v.offset = params.sourceOffset;
    v.stride = params.sourceStride;
    v.x1 = params.sourceX1;
    v.y1 = params.sourceY1;
    v.x2 = params.sourceX2;
    v.y2 = params.sourceY2;
    v.comps = skComps(kSkSourceCompsShift);
    return v;
}

SkView skScreenView()
{
    SkView v;
    v.offset = params.screenOffset;
    v.stride = params.screenStride;
    v.x1 = params.screenX1;
    v.y1 = params.screenY1;
    v.x2 = params.screenX2;
    v.y2 = params.screenY2;
    v.comps = skComps(kSkScreenCompsShift);
    return v;
}

SkView skInsideView()
{
    SkView v;
    v.offset = params.insideOffset;
    v.stride = params.insideStride;
    v.x1 = params.insideX1;
    v.y1 = params.insideY1;
    v.x2 = params.insideX2;
    v.y2 = params.insideY2;
    v.comps = skComps(kSkInsideCompsShift);
    return v;
}

SkView skOutsideView()
{
    SkView v;
    v.offset = params.outsideOffset;
    v.stride = params.outsideStride;
    v.x1 = params.outsideX1;
    v.y1 = params.outsideY1;
    v.x2 = params.outsideX2;
    v.y2 = params.outsideY2;
    v.comps = skComps(kSkOutsideCompsShift);
    return v;
}

// readRgbaRow(): zero outside the image; one component is alpha only, two or three have no alpha.
float4 skRead(RWStructuredBuffer<float> buffer, SkView v, int x, int y)
{
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    if ((x >= v.x1) && (x < v.x2) && (y >= v.y1) && (y < v.y2))
    {
        const uint base = v.offset + uint(y - v.y1) * v.stride + uint(x - v.x1) * v.comps;
        if (v.comps >= 4)
        {
            c = float4(buffer[base], buffer[base + 1], buffer[base + 2], buffer[base + 3]);
        }
        else if (v.comps == 1)
        {
            c.w = buffer[base];
        }
        else
        {
            c.x = buffer[base];
            c.y = buffer[base + 1];
            if (v.comps > 2)
                c.z = buffer[base + 2];
        }
    }
    return c;
}

bool skRegionEmpty(SkSettings s)
{
    return (s.regionX2 <= s.regionX1) || (s.regionY2 <= s.regionY1);
}

// readClampedRow(): the pixel of the region nearest (x, y), zero when the region is empty.
float4 skReadClamped(RWStructuredBuffer<float> buffer, SkView v, SkSettings s, int x, int y)
{
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    if (!skRegionEmpty(s))
    {
        const int cx = min(max(x, s.regionX1), s.regionX2 - 1);
        const int cy = min(max(y, s.regionY1), s.regionY2 - 1);
        c = skRead(buffer, v, cx, cy);
    }
    return c;
}

uint skBufferIndex(int x, int y)
{
    return uint(y - params.bufY1) * params.bufWidth + uint(x - params.bufX1);
}

// clampUnit(): a NaN reads 0.
float skClampUnit(float v)
{
    return (v > 0.0) ? ((v < 1.0) ? v : 1.0) : 0.0;
}

float3 skLuma(SkSettings s)
{
    return float3(s.lumaR, s.lumaG, s.lumaB);
}

float3 skScreenColor(SkSettings s)
{
    return float3(s.screenColorR, s.screenColorG, s.screenColorB);
}

// screenKeyerPrimaryChannel().
uint skPrimary(float3 screen)
{
    uint p = 0;
    if ((screen.y >= screen.z) && (screen.y >= screen.x))
        p = 1;
    else if (screen.z >= screen.x)
        p = 2;
    return p;
}

// screenKeyerSaturationFloat().
float skSaturation(float3 rgb, uint primary, float balance)
{
    const float a = (primary == 0) ? rgb.y : ((primary == 1) ? rgb.z : rgb.x);
    const float b = (primary == 0) ? rgb.z : ((primary == 1) ? rgb.x : rgb.y);
    const float primaryValue = (primary == 0) ? rgb.x : ((primary == 1) ? rgb.y : rgb.z);
    const float lo = (a < b) ? a : b;
    const float hi = (a < b) ? b : a;
    precise float loTerm = balance * lo;
    precise float oneMinusBalance = 1.0 - balance;
    precise float hiTerm = oneMinusBalance * hi;
    precise float mix = loTerm + hiTerm;
    precise float result = primaryValue - mix;
    return result;
}

// screenKeyerScreenAmountFloat().
float skScreenAmount(float3 fg, float3 screen, float3 biasScale, float balance)
{
    precise float3 fgBiased = fg * biasScale;
    precise float3 screenBiased = screen * biasScale;
    const uint primary = skPrimary(screenBiased);
    const float screenSat = skSaturation(screenBiased, primary, balance);
    float result = 0.0;
    if (!(screenSat <= 0.0))
    {
        const float fgSat = skSaturation(fgBiased, primary, balance);
        if (!(fgSat <= 0.0))
            result = divideRounded(fgSat, screenSat);
    }
    return result;
}

// screenKeyerMatteFloat().
float skMatte(float amount, float gain)
{
    precise float removed = gain * amount;
    precise float keyed = 1.0 - removed;
    const float result = (amount == 0.0) ? 1.0 : keyed;
    return result;
}

// screenKeyerSmoothStepFloat().
float skSmoothStep(float x)
{
    const float t = (x <= 0.0) ? 0.0 : ((x >= 1.0) ? 1.0 : x);
    precise float twice = 2.0 * t;
    precise float ramp = 3.0 - twice;
    precise float squared = t * t;
    precise float result = squared * ramp;
    return result;
}

// screenKeyerTonalGainFloat().
float skTonalGain(float3 source, SkSettings s)
{
    const float y = keyerLuma(source.x, source.y, source.z, skLuma(s));
    float result;
    if (s.midtonesAt <= 0.0)
    {
        result = (y > 0.0) ? s.highlightsGain : s.shadowGain;
    }
    else
    {
        const float r = divideRounded(y, s.midtonesAt);
        if (r <= 1.0)
        {
            precise float weight = 1.0 - skSmoothStep(r);
            precise float spread = s.shadowGain - s.midtonesGain;
            precise float offset = spread * weight;
            precise float gain = s.midtonesGain + offset;
            result = gain;
        }
        else
        {
            precise float above = r - 1.0;
            const float weight = skSmoothStep(above);
            precise float spread = s.highlightsGain - s.midtonesGain;
            precise float offset = spread * weight;
            precise float gain = s.midtonesGain + offset;
            result = gain;
        }
    }
    return result;
}

// The unclipped screen matte of fg against screen, as computeSpatialMatte() and keyPixel() pull it.
float skUnclippedMatte(float3 fg, float3 screen, SkSettings s)
{
    const float amount = skScreenAmount(fg, screen, float3(s.alphaScaleR, s.alphaScaleG, s.alphaScaleB), s.screenBalance);
    const float tonal = skTonalGain(fg, s);
    precise float gain = s.screenGain * tonal;
    return skMatte(amount, gain);
}

// sourceAlphaOf().
float skSourceAlphaOf(float4 fg)
{
    return skFlag(kSkFlagSourceHasAlpha) ? skClampUnit(fg.w) : 0.0;
}

// combineMasks().
KeyerCombined skCombineMasks(SkSettings s, float4 fg, float clipped, float insideMask, float outsideMask)
{
    const float sourceAlpha = skSourceAlphaOf(fg);
    const float normalAlpha = skFlag(kSkFlagSourceHasAlpha) ? sourceAlpha : 1.0;
    const float inside = keyerInsideWithSourceAlpha(s.sourceAlpha, insideMask, sourceAlpha);
    return keyerCombineMasks(clipped, inside, outsideMask, s.sourceAlpha, normalAlpha);
}

// clippedScreenMatte(): the spatial matte when the spatial steps ran.
float skClippedScreenMatte(SkSettings s, float4 fg, float3 screen, float spatialMatte)
{
    float result = spatialMatte;
    if (!skFlag(kSkFlagSpatial))
        result = keyerClipMatte(skUnclippedMatte(fg.xyz, screen, s), s.clipBlack, s.clipWhite);
    return result;
}

// keyPixel().
float4 skKeyPixel(SkSettings s, float4 fg, float3 screen, float spatialMatte, float insideMask, float outsideMask)
{
    const float3 luma = skLuma(s);
    const float fgLuma = keyerLuma(fg.x, fg.y, fg.z, luma);
    const float amount = skScreenAmount(fg.xyz, screen, float3(s.alphaScaleR, s.alphaScaleG, s.alphaScaleB), s.screenBalance);
    const float tonal = skTonalGain(fg.xyz, s);
    precise float gain = s.screenGain * tonal;
    const float matte = skMatte(amount, gain);
    float despillAmount = amount;
    if (!skFlag(kSkFlagDespillUsesAlphaBias))
        despillAmount = skScreenAmount(fg.xyz, screen, float3(s.despillScaleR, s.despillScaleG, s.despillScaleB), s.screenBalance);

    precise float3 spill = despillAmount * screen;
    precise float3 color = fg.xyz - spill;

    const float clipped = skFlag(kSkFlagSpatial) ? spatialMatte : keyerClipMatte(matte, s.clipBlack, s.clipWhite);
    const float held = skClampUnit(matte);
    if (clipped > held)
    {
        precise float diff = clipped - held;
        const float3 added = float3(keyerReplaceAdd(s.screenReplace, fg.x, s.screenReplaceR, fgLuma, diff),
                                    keyerReplaceAdd(s.screenReplace, fg.y, s.screenReplaceG, fgLuma, diff),
                                    keyerReplaceAdd(s.screenReplace, fg.z, s.screenReplaceB, fgLuma, diff));
        precise float3 raised = color + added;
        color = raised;
    }
    else if (clipped < held)
    {
        const float scale = divideRounded(clipped, held);
        precise float3 lowered = color * scale;
        color = lowered;
    }

    const KeyerCombined combined = skCombineMasks(s, fg, clipped, insideMask, outsideMask);
    const float3 insideAdded = float3(keyerReplaceAdd(s.insideReplace, fg.x, s.insideReplaceR, fgLuma, combined.insideDiff),
                                      keyerReplaceAdd(s.insideReplace, fg.y, s.insideReplaceG, fgLuma, combined.insideDiff),
                                      keyerReplaceAdd(s.insideReplace, fg.z, s.insideReplaceB, fgLuma, combined.insideDiff));
    precise float3 replaced = color + insideAdded;
    precise float3 scaled = replaced * combined.colorScale;
    float4 px = float4(scaled, combined.alpha);

    // Image::unPremultDivisorIsUsable(): a NaN alpha divides.
    if (skFlag(kSkFlagUnpremultiply) && !(combined.alpha <= kSkFltEpsilon))
    {
        px.x = divideRounded(px.x, combined.alpha);
        px.y = divideRounded(px.y, combined.alpha);
        px.z = divideRounded(px.z, combined.alpha);
    }
    return px;
}

// viewPixel().
float4 skViewPixel(SkSettings s, float4 fg, float3 screen, float spatialMatte, float insideMask, float outsideMask)
{
    float4 px;
    if (s.view == kSkViewSource)
    {
        px = float4(fg.xyz, skFlag(kSkFlagSourceHasAlpha) ? fg.w : 1.0);
    }
    else if (s.view == kSkViewIntermediateResult)
    {
        px = float4(fg.xyz, skClippedScreenMatte(s, fg, screen, spatialMatte));
    }
    else if (s.view == kSkViewSourceAlpha)
    {
        px = skSourceAlphaOf(fg).xxxx;
    }
    else if (s.view == kSkViewScreenMatte)
    {
        px = skClippedScreenMatte(s, fg, screen, spatialMatte).xxxx;
    }
    else if (s.view == kSkViewInsideMask)
    {
        px = keyerInsideWithSourceAlpha(s.sourceAlpha, insideMask, skSourceAlphaOf(fg)).xxxx;
    }
    else if (s.view == kSkViewOutsideMask)
    {
        px = outsideMask.xxxx;
    }
    else if (s.view == kSkViewCombinedMatte)
    {
        px = skCombineMasks(s, fg, skClippedScreenMatte(s, fg, screen, spatialMatte), insideMask, outsideMask).alpha.xxxx;
    }
    else if (s.view == kSkViewStatus)
    {
        px = keyerStatusGrey(skCombineMasks(s, fg, skClippedScreenMatte(s, fg, screen, spatialMatte), insideMask, outsideMask).alpha).xxxx;
    }
    else
    {
        px = skKeyPixel(s, fg, screen, spatialMatte, insideMask, outsideMask);
    }
    return px;
}

// A mask input's value in [0, 1], 0 without an image.
float skMask(RWStructuredBuffer<float> buffer, SkView v, bool has, uint component, float3 luma, int x, int y)
{
    float result = 0.0;
    if (has)
    {
        const float4 m = skRead(buffer, v, x, y);
        result = skClampUnit(keyerMaskValue(component, m.x, m.y, m.z, m.w, luma));
    }
    return result;
}

// The Source's colour at the region pixel nearest each buffer pixel, into keyBuf, for the preblur.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_key(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const SkSettings s = settingsBuf[0];
    const float4 c = skReadClamped(sourceBuf, skSourceView(), s, x, y);
    const uint k = skBufferIndex(x, y) * 3;
    keyBuf[k] = c.x;
    keyBuf[k + 1] = c.y;
    keyBuf[k + 2] = c.z;
}

// The clipped screen matte into matteOut, pulled from the blurred colour in keyBuf when the preblur
// ran, else from the Source at the nearest region pixel. Rollback also takes the unclipped matte
// held to [0, 1] into heldBuf, and its side of the clip points into planeA.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_matte(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const SkSettings s = settingsBuf[0];
    const uint k = skBufferIndex(x, y);
    float3 fg;
    if (skFlag(kSkFlagPreblurs))
        fg = float3(keyBuf[k * 3], keyBuf[k * 3 + 1], keyBuf[k * 3 + 2]);
    else
        fg = skReadClamped(sourceBuf, skSourceView(), s, x, y).xyz;
    float3 screen = skScreenColor(s);
    if (skFlag(kSkFlagHasScreen))
        screen = skReadClamped(screenBuf, skScreenView(), s, x, y).xyz;
    const float m = skUnclippedMatte(fg, screen, s);
    matteOut[k] = keyerClipMatte(m, s.clipBlack, s.clipWhite);
    if (skFlag(kSkFlagRollsBack))
    {
        heldBuf[k] = skClampUnit(m);
        planeA[k] = (m <= s.clipBlack) ? 0.0 : ((m >= s.clipWhite) ? 1.0 : 0.5);
    }
}

// Rollback from the side planes' maximum (planeA) and minimum (planeB) over the whole radius, and
// over one pixel more (planeC, planeD) when the radius has a fraction.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_rollback(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const SkSettings s = settingsBuf[0];
    const uint k = skBufferIndex(x, y);
    const float weight = (planeA[k] > planeB[k]) ? 1.0 : 0.0;
    float w = weight;
    if (skFlag(kSkFlagFraction))
    {
        const float wider = (planeC[k] > planeD[k]) ? 1.0 : 0.0;
        precise float toWider = wider - w;
        precise float step = toWider * s.rollbackFraction;
        precise float blended = w + step;
        w = blended;
    }
    const float matte = matteIn[k];
    precise float toHeld = heldBuf[k] - matte;
    precise float step = toHeld * w;
    precise float result = matte + step;
    matteOut[k] = result;
}

// The despot: std::max of the matte and its median in planeA for black specks, std::min for white.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_despot(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const uint k = skBufferIndex(x, y);
    const float matte = matteIn[k];
    const float median = planeA[k];
    float result;
    if (skFlag(kSkFlagRaises))
        result = (matte < median) ? median : matte;
    else
        result = (median < matte) ? median : matte;
    matteOut[k] = result;
}

// The dilate's blend by its fraction from the matte over the whole radius (planeA) towards the
// matte over one pixel more (planeB).
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_dilate(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const SkSettings s = settingsBuf[0];
    const uint k = skBufferIndex(x, y);
    const float matte = planeA[k];
    precise float toWider = planeB[k] - matte;
    precise float step = toWider * s.dilateFraction;
    precise float result = matte + step;
    matteOut[k] = result;
}

// The view over the dispatch's rect into resultBuf, reading the spatial matte from matteIn when the
// spatial steps ran.
[shader("compute")]
[numthreads(16, 16, 1)]
void screenkeyer_finish(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.width || tid.y >= params.height)
        return;
    const int x = params.originX + int(tid.x);
    const int y = params.originY + int(tid.y);
    const SkSettings s = settingsBuf[0];
    const float3 luma = skLuma(s);
    const float4 fg = skRead(sourceBuf, skSourceView(), x, y);
    float3 screen = skScreenColor(s);
    if (skFlag(kSkFlagHasScreen))
        screen = skRead(screenBuf, skScreenView(), x, y).xyz;
    const float insideMask = skMask(insideBuf, skInsideView(), skFlag(kSkFlagHasInside), s.insideComponent, luma, x, y);
    const float outsideMask = skMask(outsideBuf, skOutsideView(), skFlag(kSkFlagHasOutside), s.outsideComponent, luma, x, y);
    float spatialMatte = 0.0;
    if (skFlag(kSkFlagSpatial))
        spatialMatte = matteIn[skBufferIndex(x, y)];
    const float4 px = skViewPixel(s, fg, screen, spatialMatte, insideMask, outsideMask);
    const uint base = (tid.y * params.width + tid.x) * 4;
    resultBuf[base] = px.x;
    resultBuf[base + 1] = px.y;
    resultBuf[base + 2] = px.z;
    resultBuf[base + 3] = px.w;
}

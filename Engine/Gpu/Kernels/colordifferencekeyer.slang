import pixelwrap;
import exactdivide;
import keyfinish;

// keyPixel() in Engine/Nodes/Keyer/ColorDifferenceKeyer.cpp per pixel, with
// Engine/Nodes/Keyer/ColorDifferenceMath.h statement for statement, run through the wrap's
// stages. The Screen, Inside Mask and Outside Mask inputs are bound after the parameter block, in
// that order. ColorDifferenceKeyerGpuParams in ColorDifferenceKeyer.cpp mirrors the block's words.
// Helpers return once and index channels by selection: lavapipe miscompiles early returns inside
// inlined helpers and variable-index writes to local vectors.

[[vk::binding(4, 0)]] StructuredBuffer<float> cdScreen;
[[vk::binding(5, 0)]] StructuredBuffer<float> cdInside;
[[vk::binding(6, 0)]] StructuredBuffer<float> cdOutside;

// ColorDifferenceChannelEnum.
static const int kCdChannelRed = 0;
static const int kCdChannelGreen = 1;
static const int kCdChannelBlue = 2;

static const uint kCdScreenTypeBlue = 0;
static const uint kCdScreenTypeGreen = 1;
static const uint kCdScreenTypePick = 2;

static const uint kCdLuminanceMatch = 1;
static const uint kCdLuminanceLevelEnable = 2;
static const uint kCdAutolevels = 4;
static const uint kCdKeepYellow = 8;
static const uint kCdKeepCyan = 16;
static const uint kCdKeepMagenta = 32;
static const uint kCdScreenSubtraction = 64;
static const uint kCdHasScreen = 128;
static const uint kCdHasInside = 256;
static const uint kCdHasOutside = 512;

struct CdView
{
    uint offset;
    uint stride;
    int x1;
    int y1;
    int x2;
    int y2;
    uint comps;
}

struct CdKey
{
    uint screenType;
    uint flags;
    float redWeight;
    float blueGreenWeight;
    float screenRange;
    float luminanceLevel;
    float3 screen;
    float3 luma;
    float3 insideReplaceColor;
    uint insideComponent;
    uint outsideComponent;
    uint insideReplace;
    CdView screenView;
    CdView insideView;
    CdView outsideView;
}

CdView cdLoadView(StructuredBuffer<uint> params, uint i)
{
    CdView v;
    v.offset = params[i];
    v.stride = params[i + 1];
    v.x1 = int(params[i + 2]);
    v.y1 = int(params[i + 3]);
    v.x2 = int(params[i + 4]);
    v.y2 = int(params[i + 5]);
    v.comps = params[i + 6];
    return v;
}

float3 cdParamFloat3(StructuredBuffer<uint> params, uint i)
{
    return float3(wrapParamFloat(params, i), wrapParamFloat(params, i + 1), wrapParamFloat(params, i + 2));
}

// Parameter block, in words: screen type, flags, red weight, blue green weight, screen range,
// luminance level, the screen colour used without a Screen input, the luma weights, the inside
// replace colour (normalised for Soft Color), the inside and outside components, the inside
// replace mode, then the Screen, Inside Mask and Outside Mask views (offset, stride, x1, y1, x2,
// y2, comps).
CdKey cdLoad(StructuredBuffer<uint> params)
{
    CdKey k;
    k.screenType = params[0];
    k.flags = params[1];
    k.redWeight = wrapParamFloat(params, 2);
    k.blueGreenWeight = wrapParamFloat(params, 3);
    k.screenRange = wrapParamFloat(params, 4);
    k.luminanceLevel = wrapParamFloat(params, 5);
    k.screen = cdParamFloat3(params, 6);
    k.luma = cdParamFloat3(params, 9);
    k.insideReplaceColor = cdParamFloat3(params, 12);
    k.insideComponent = params[15];
    k.outsideComponent = params[16];
    k.insideReplace = params[17];
    k.screenView = cdLoadView(params, 18);
    k.insideView = cdLoadView(params, 25);
    k.outsideView = cdLoadView(params, 32);
    return k;
}

float cdChannel(float3 v, int c)
{
    return (c == kCdChannelRed) ? v.x : ((c == kCdChannelGreen) ? v.y : v.z);
}

float3 cdWithChannel(float3 v, int c, float value)
{
    return float3((c == kCdChannelRed) ? value : v.x, (c == kCdChannelGreen) ? value : v.y, (c == kCdChannelBlue) ? value : v.z);
}

// readRgbaRow(): zero outside the view; one component is alpha alone, two or three have no alpha,
// which reads zero.
float4 cdReadView(StructuredBuffer<float> buffer, CdView v, int2 p)
{
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    if (wrapInside(p, v.x1, v.y1, v.x2, v.y2))
    {
        const uint base = v.offset + uint(p.y - v.y1) * v.stride + uint(p.x - v.x1) * v.comps;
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

// clampUnit() in ColorDifferenceKeyer.cpp: a NaN reads 0.
float cdClampUnit(float v)
{
    return (v > 0.0) ? ((v < 1.0) ? v : 1.0) : 0.0;
}

int cdPickScreenChannel(float3 screen)
{
    return (screen.y >= screen.z) ? kCdChannelGreen : kCdChannelBlue;
}

float cdDifference(float3 rgb, int screenChannel, float redWeight, float blueGreenWeight)
{
    const int complement = (kCdChannelGreen + kCdChannelBlue) - screenChannel;
    precise float redTerm = rgb.x * redWeight;
    precise float complementTerm = cdChannel(rgb, complement) * blueGreenWeight;
    precise float minusRed = cdChannel(rgb, screenChannel) - redTerm;
    precise float difference = minusRed - complementTerm;
    return difference;
}

float cdAlpha(float3 fg, float3 screen, int screenChannel, float redWeight, float blueGreenWeight)
{
    float result = 1.0;
    const float fgKey = cdDifference(fg, screenChannel, redWeight, blueGreenWeight);
    const float screenKey = cdDifference(screen, screenChannel, redWeight, blueGreenWeight);
    if (!(cdChannel(screen, screenChannel) <= 0.0) && !(fgKey <= 0.0) && !(screenKey <= 0.0))
    {
        const float ratio = divideRounded(fgKey, screenKey);
        precise float alpha = 1.0 - ratio;
        result = alpha;
    }
    return result;
}

float cdScreenSubtract(float fg, float screen, float alpha)
{
    precise float coverage = 1.0 - alpha;
    precise float spill = coverage * screen;
    precise float subtracted = fg - spill;
    return subtracted;
}

float cdUnitRamp(float x)
{
    precise float t = 2.0 * x - 1.0;
    float result = t;
    if (t <= 0.0)
        result = 0.0;
    else if (t >= 1.0)
        result = 1.0;
    return result;
}

float cdAutolevelScreen(float3 rgb, int screenChannel, bool keepYellow, bool keepCyan, bool keepMagenta)
{
    const int complement = (kCdChannelGreen + kCdChannelBlue) - screenChannel;
    const float s = cdChannel(rgb, screenChannel);
    const float red = rgb.x;
    const float other = cdChannel(rgb, complement);
    const bool partnerIsRed = red > other;
    const float p = partnerIsRed ? red : other;
    const float l = partnerIsRed ? other : red;

    bool keep;
    if (partnerIsRed)
        keep = (screenChannel == kCdChannelBlue) ? keepMagenta : keepYellow;
    else
        keep = keepCyan;

    float result = s;
    if (!((s <= p) || (s <= 0.0)) && !keep)
    {
        precise float chroma = s - l;
        precise float pl = p - l;
        const float hue = divideRounded(pl, chroma);
        const float saturation = divideRounded(chroma, s);
        precise float weight = cdUnitRamp(hue) * cdUnitRamp(saturation);
        precise float excess = s - p;
        precise float limit = weight * excess;
        precise float limited = s - limit;
        result = limited;
    }
    return result;
}

float cdLuminanceMatch(float alpha, float fgLuma, float screenLuma, bool enabled, float screenRange)
{
    float result = alpha;
    if (enabled && !(alpha >= 1.0) && !(screenLuma <= 0.0))
    {
        const float lowest = (alpha < 0.0) ? alpha : 0.0;
        const float brightest = (fgLuma > screenLuma) ? fgLuma : screenLuma;
        precise float allowed = screenRange * brightest;
        if (allowed <= 0.0)
        {
            result = lowest;
        }
        else
        {
            precise float transparency = 1.0 - alpha;
            precise float scaled = transparency * screenLuma;
            const float gained = divideRounded(scaled, allowed);
            precise float matched = 1.0 - gained;
            result = (matched > lowest) ? matched : lowest;
        }
    }
    return result;
}

float cdLuminanceLevel(float alpha, float fgLuma, float screenLuma, bool enabled, float level)
{
    float result = alpha;
    if (enabled && !(alpha >= 1.0) && !(screenLuma <= 0.0) && !(level <= 0.0) && !(fgLuma <= screenLuma))
    {
        precise float above = fgLuma - screenLuma;
        const float excess = divideRounded(above, screenLuma);
        precise float boost = level * excess;
        precise float divisor = 1.0 + boost;
        precise float transparency = 1.0 - alpha;
        const float remaining = divideRounded(transparency, divisor);
        precise float matte = 1.0 - remaining;
        result = matte;
    }
    return result;
}

bool cdFlag(CdKey k, uint bit)
{
    return (k.flags & bit) != 0;
}

float cdFinishChannel(CdKey k, float color, float key, float replaceColor, float fgLuma, KeyerCombined combined)
{
    const float added = keyerReplaceAdd(k.insideReplace, key, replaceColor, fgLuma, combined.insideDiff);
    precise float replaced = color + added;
    precise float scaled = replaced * combined.colorScale;
    return scaled;
}

float cdPremultiplyChannel(CdKey k, float key, float screen, float alpha)
{
    precise float premultiplied = key * alpha;
    return cdFlag(k, kCdScreenSubtraction) ? cdScreenSubtract(key, screen, alpha) : premultiplied;
}

float4 cdKeyPixel(CdKey k, float3 fg, float3 screen, float insideMask, float outsideMask)
{
    int channel = kCdChannelBlue;
    if (k.screenType == kCdScreenTypeGreen)
        channel = kCdChannelGreen;
    else if (k.screenType == kCdScreenTypePick)
        channel = cdPickScreenChannel(screen);

    float3 key = fg;
    if (cdFlag(k, kCdAutolevels))
    {
        const float s = cdAutolevelScreen(fg, channel, cdFlag(k, kCdKeepYellow), cdFlag(k, kCdKeepCyan), cdFlag(k, kCdKeepMagenta));
        key = cdWithChannel(key, channel, s);
    }
    float alpha = cdAlpha(key, screen, channel, k.redWeight, k.blueGreenWeight);
    const float fgLuma = keyerLuma(key.x, key.y, key.z, k.luma);
    const float screenLuma = keyerLuma(screen.x, screen.y, screen.z, k.luma);
    alpha = cdLuminanceMatch(alpha, fgLuma, screenLuma, cdFlag(k, kCdLuminanceMatch), k.screenRange);
    alpha = cdLuminanceLevel(alpha, fgLuma, screenLuma, cdFlag(k, kCdLuminanceLevelEnable), k.luminanceLevel);

    const float3 color = float3(cdPremultiplyChannel(k, key.x, screen.x, alpha), cdPremultiplyChannel(k, key.y, screen.y, alpha),
                                cdPremultiplyChannel(k, key.z, screen.z, alpha));
    const KeyerCombined combined = keyerCombineMasks(alpha, insideMask, outsideMask, kKeyerSourceAlphaIgnore, 1.0);
    float4 o;
    o.x = cdFinishChannel(k, color.x, key.x, k.insideReplaceColor.x, fgLuma, combined);
    o.y = cdFinishChannel(k, color.y, key.y, k.insideReplaceColor.y, fgLuma, combined);
    o.z = cdFinishChannel(k, color.z, key.z, k.insideReplaceColor.z, fgLuma, combined);
    o.w = combined.alpha;
    return o;
}

float cdMask(StructuredBuffer<float> buffer, CdView v, bool present, uint component, float3 luma, int2 p)
{
    float result = 0.0;
    if (present)
    {
        const float4 m = cdReadView(buffer, v, p);
        result = cdClampUnit(keyerMaskValue(component, m.x, m.y, m.z, m.w, luma));
    }
    return result;
}

struct ColorDifferenceKeyerOp : IPixelOp
{
    CdKey k;

    [mutating] void load(StructuredBuffer<uint> params)
    {
        k = cdLoad(params);
    }

    float4 apply(float4 v, int2 xy)
    {
        float3 screen = k.screen;
        if (cdFlag(k, kCdHasScreen))
            screen = cdReadView(cdScreen, k.screenView, xy).xyz;
        const float insideMask = cdMask(cdInside, k.insideView, cdFlag(k, kCdHasInside), k.insideComponent, k.luma, xy);
        const float outsideMask = cdMask(cdOutside, k.outsideView, cdFlag(k, kCdHasOutside), k.outsideComponent, k.luma, xy);
        return cdKeyPixel(k, v.xyz, screen, insideMask, outsideMask);
    }
};

[shader("compute")]
[numthreads(8, 8, 1)]
void colordifferencekeyer_wrapped(uint3 tid : SV_DispatchThreadID)
{
    ColorDifferenceKeyerOp op;
    runWrapped<ColorDifferenceKeyerOp>(op, tid);
}

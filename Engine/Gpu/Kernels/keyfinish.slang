import exactdivide;

// Engine/Nodes/Keyer/KeyerFinish.h statement for statement, one rounding per statement and every
// division rounded once, so that a keyer's CPU and GPU paths finish a matte alike. Each helper
// returns once: lavapipe miscompiles early returns inside inlined helpers. A module with no
// bindings.

// KeyerReplaceMode.
static const uint kKeyerReplaceNone = 0;
static const uint kKeyerReplaceSource = 1;
static const uint kKeyerReplaceHardColor = 2;
static const uint kKeyerReplaceSoftColor = 3;

// KeyerSourceAlphaMode.
static const uint kKeyerSourceAlphaIgnore = 0;
static const uint kKeyerSourceAlphaAddToInside = 1;
static const uint kKeyerSourceAlphaNormal = 2;

// KeyerMaskComponent.
static const uint kKeyerMaskNone = 0;
static const uint kKeyerMaskLuminance = 1;
static const uint kKeyerMaskInvertedLuminance = 2;
static const uint kKeyerMaskAlpha = 3;
static const uint kKeyerMaskInvertedAlpha = 4;

float keyerLuma(float r, float g, float b, float3 weights)
{
    precise float l = weights.x * r + weights.y * g + weights.z * b;
    return l;
}

float keyerClipMatte(float matte, float clipBlack, float clipWhite)
{
    float result;
    if (matte <= clipBlack)
    {
        result = 0.0;
    }
    else if (matte >= clipWhite)
    {
        result = 1.0;
    }
    else
    {
        precise float num = matte - clipBlack;
        precise float den = clipWhite - clipBlack;
        result = divideRounded(num, den);
    }
    return result;
}

float3 keyerSoftReplaceColor(float3 color, float3 weights)
{
    const float l = keyerLuma(color.x, color.y, color.z, weights);
    float3 result = float3(1.0, 1.0, 1.0);
    if (!(l == 0.0))
    {
        result = float3(divideRounded(color.x, l), divideRounded(color.y, l), divideRounded(color.z, l));
    }
    return result;
}

float keyerReplaceAdd(uint mode, float fg, float replaceColor, float fgLuma, float diff)
{
    precise float result = 0.0;
    if (mode == kKeyerReplaceSource)
    {
        precise float added = fg * diff;
        result = added;
    }
    else if (mode == kKeyerReplaceHardColor)
    {
        precise float added = replaceColor * diff;
        result = added;
    }
    else if (mode == kKeyerReplaceSoftColor)
    {
        precise float scaled = replaceColor * diff;
        precise float added = scaled * fgLuma;
        result = added;
    }
    return result;
}

float keyerInsideWithSourceAlpha(uint mode, float insideMask, float sourceAlpha)
{
    float result = insideMask;
    if ((mode == kKeyerSourceAlphaAddToInside) && (sourceAlpha > insideMask))
        result = sourceAlpha;
    return result;
}

struct KeyerCombined
{
    float alpha;
    float insideDiff;
    float colorScale;
}

KeyerCombined keyerCombineMasks(float alpha, float insideMask, float outsideMask, uint sourceAlphaMode, float sourceAlpha)
{
    KeyerCombined r;
    r.insideDiff = 0.0;
    r.colorScale = 1.0;
    precise float a = alpha;
    if ((insideMask > 0.0) && (a < insideMask))
    {
        precise float diff = insideMask - a;
        r.insideDiff = diff;
        a = insideMask;
    }
    precise float capped = 1.0 - outsideMask;
    if ((outsideMask > 0.0) && (a > capped))
    {
        r.colorScale = (a == 0.0) ? 0.0 : divideRounded(capped, a);
        a = capped;
    }
    if (sourceAlphaMode == kKeyerSourceAlphaNormal)
    {
        precise float scaledAlpha = a * sourceAlpha;
        precise float scaledColor = r.colorScale * sourceAlpha;
        a = scaledAlpha;
        r.colorScale = scaledColor;
    }
    r.alpha = a;
    return r;
}

float keyerMaskValue(uint component, float r, float g, float b, float a, float3 weights)
{
    precise float result = 0.0;
    if (component == kKeyerMaskLuminance)
    {
        result = keyerLuma(r, g, b, weights);
    }
    else if (component == kKeyerMaskInvertedLuminance)
    {
        const float l = keyerLuma(r, g, b, weights);
        precise float inverted = 1.0 - l;
        result = inverted;
    }
    else if (component == kKeyerMaskAlpha)
    {
        result = a;
    }
    else if (component == kKeyerMaskInvertedAlpha)
    {
        precise float inverted = 1.0 - a;
        result = inverted;
    }
    return result;
}

float keyerStatusGrey(float alpha)
{
    float result = 0.5;
    if (alpha <= 0.0)
        result = 0.0;
    else if (alpha >= 1.0)
        result = 1.0;
    return result;
}

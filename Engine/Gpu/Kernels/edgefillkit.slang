// The stages of EdgeFillKit (Engine/Nodes/Filter/EdgeFillKit.cpp) every fill node shares: the
// matte value a `matte` option picks, the solid weight it ramps to, and the edge mask. It declares
// no shader parameters, so a fill node's kernel imports it without taking on bindings; the kit's
// own entries are in edgefillkit_stages.slang.
//
// The CPU sums the luminance and ramps the weight in double, the device in float, so the two agree
// to a few ulps rather than bit for bit, and a value within those ulps of a step's threshold may
// land on the other side.

// EdgeFillMatteEnum in Engine/Nodes/Filter/EdgeFillKit.h.
static const uint kEdgeFillMatteNone = 0;
static const uint kEdgeFillMatteSourceAlpha = 1;
static const uint kEdgeFillMatteSourceInvertedAlpha = 2;
static const uint kEdgeFillMatteLuminance = 3;
static const uint kEdgeFillMatteInvertedLuminance = 4;
static const uint kEdgeFillMatteAlpha = 5;
static const uint kEdgeFillMatteInvertedAlpha = 6;

bool edgeFillMatteInverts(uint matte)
{
    return matte == kEdgeFillMatteSourceInvertedAlpha || matte == kEdgeFillMatteInvertedLuminance || matte == kEdgeFillMatteInvertedAlpha;
}

bool edgeFillMatteReadsSource(uint matte)
{
    return matte == kEdgeFillMatteSourceAlpha || matte == kEdgeFillMatteSourceInvertedAlpha;
}

bool edgeFillMatteIsLuminance(uint matte)
{
    return matte == kEdgeFillMatteLuminance || matte == kEdgeFillMatteInvertedLuminance;
}

// A Matte pixel's luminance or alpha, of its first nComps components: the luma of red, green and
// blue from three or more, the first component from fewer; the alpha is the fourth of four, the
// first of one, and 0 for two or three, which carry none.
float edgeFillMattePixelValue(bool luminance, float3 luma, uint nComps, float4 px)
{
    if (luminance) {
        if (nComps < 3u)
            return px.x;
        precise float r = luma.x * px.x;
        precise float g = luma.y * px.y;
        precise float b = luma.z * px.z;
        precise float sum = r + g;
        precise float lum = sum + b;
        return lum;
    }
    if (nComps == 4u)
        return px.w;
    return (nComps == 1u) ? px.x : 0.0;
}

// The matte value before erosion: v, the source's alpha or the Matte's value, inverted where the
// option inverts.
float edgeFillOrient(uint matte, float v)
{
    if (edgeFillMatteInverts(matte)) {
        precise float inv = 1.0 - v;
        return inv;
    }
    return v;
}

// EdgeFillKit::solidWeight(): 0 below lo = threshold - softness / 2, 1 above lo + softness, linear
// between; with a softness of 0 a step that gives 1 at the threshold.
float edgeFillSolidWeight(float value, float threshold, float lo, float softness)
{
    if (!(softness > 0.0))
        return (value >= threshold) ? 1.0 : 0.0;
    precise float d = value - lo;
    precise float t = d / softness;
    if (!(t > 0.0))
        return 0.0;
    return (t >= 1.0) ? 1.0 : t;
}

// EdgeFillKit::edgeMaskRow(): the part of the source's alpha that is not solid.
float edgeFillEdgeMask(float alpha, float weight)
{
    precise float clear = 1.0 - weight;
    precise float mask = alpha * clear;
    return mask;
}

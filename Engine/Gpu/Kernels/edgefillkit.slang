// The stages of EdgeFillKit (Engine/Nodes/Filter/EdgeFillKit.cpp) every fill node shares: the
// matte value a `matte` option picks, the solid weight it ramps to, and the edge mask. It declares
// no shader parameters, so a fill node's kernel imports it without taking on bindings; the kit's
// own entries are in edgefillkit_stages.slang.
//
// The CPU sums the luminance and ramps the weight in float, in the order written here, so that a
// value lands on the same side of a threshold on both.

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

// EdgeFillKit::solidWeight(): 0 up to lo = threshold - softness / 2, 1 from hi = threshold +
// softness / 2, linear between; with a softness of 0 a step that gives 1 at the threshold. The ends
// are compared first so that a value at or beyond one gives exactly 0 or 1; the ramp stays below 1 so
// that a weight of 1 means exactly value >= hi, whatever the division's accuracy.
float edgeFillSolidWeight(float value, float threshold, float lo, float hi, float softness)
{
    if (!(softness > 0.0))
        return (value >= threshold) ? 1.0 : 0.0;
    if (!(value > lo))
        return 0.0;
    if (value >= hi)
        return 1.0;
    precise float d = value - lo;
    precise float t = d / softness;
    return min(t, 0x1.fffffep-1f);
}

// EdgeFillKit::edgeMaskRow(): the part of the source's alpha that is not solid.
float edgeFillEdgeMask(float alpha, float weight)
{
    precise float clear = 1.0 - weight;
    precise float mask = alpha * clear;
    return mask;
}

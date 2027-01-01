import pixelwrap;
import coordmap;
import resamplecore;
import lensmodels;
import edgesample;

// CardProject25D::renderOp per pixel. The wrap's push block carries the Source, sampled and passed
// through for unprocessed channels; the parameter block in wrapAux carries the settings and the
// two lens maps' views, whose pixels are in redistortBuf and undistortBuf; sampleBuf holds one
// projection per shutter sample, with that sample's projection and render lens models, packed by
// LensModelsGpu.h. CardProjectGpuParams and the sample words in
// Engine/Nodes/Transform/CardProject25D.cpp mirror these layouts.

[[vk::binding(4, 0)]] StructuredBuffer<uint> sampleBuf;
[[vk::binding(5, 0)]] StructuredBuffer<float> redistortBuf;
[[vk::binding(6, 0)]] StructuredBuffer<float> undistortBuf;

static const uint kCardClamp = 1;
static const uint kCardJacobian = 4;
static const uint kCardSample = 8;
static const uint kCardOutsideAlpha = 16;
static const uint kCardRedistort = 32;
static const uint kCardUndistort = 64;
static const uint kCardRedistortOffsets = 128;
static const uint kCardUndistortOffsets = 256;
static const uint kCardProjectionLens = 512;
static const uint kCardRenderLens = 1024;

static const uint kCardProjectionLensWord = 48;
static const uint kCardRenderLensWord = kCardProjectionLensWord + kLensModelWords;
static const uint kCardSampleWords = kCardRenderLensWord + kLensModelWords;
static const uint kCardMapWords = 31;
static const uint kCardRedistortWord = 14;
static const uint kCardUndistortWord = kCardRedistortWord + kCardMapWords;
static const uint kCardParWord = kCardUndistortWord + kCardMapWords;

struct CardMap
{
    uint offset;
    uint stride;
    int4 bounds;
    uint comps;
    int componentU;
    int componentV;
    int2 origin;
    int2 size;
    FF offsetU;
    FF offsetV;
    FF gainU;
    FF gainV;
    float2 fullSize;
    FF frameX1;
    FF frameY1;
    FF frameW;
    FF frameH;
}

struct CardParams
{
    FilterSpec spec;
    uint flags;
    uint samples;
    FF outScaleX;
    FF outScaleY;
    FF srcScaleX;
    FF srcScaleY;
    CardMap redistort;
    CardMap undistort;
    FF outPar;
    FF srcPar;
}

FF cardFF(StructuredBuffer<uint> words, uint index)
{
    return ffMake(asfloat(words[index]), asfloat(words[index + 1]));
}

CardMap cardMapLoad(StructuredBuffer<uint> params, uint at)
{
    CardMap m;
    m.offset = params[at];
    m.stride = params[at + 1];
    m.bounds = int4(int(params[at + 2]), int(params[at + 3]), int(params[at + 4]), int(params[at + 5]));
    m.comps = params[at + 6];
    m.componentU = int(params[at + 7]);
    m.componentV = int(params[at + 8]);
    m.origin = int2(int(params[at + 9]), int(params[at + 10]));
    m.size = int2(int(params[at + 11]), int(params[at + 12]));
    m.offsetU = cardFF(params, at + 13);
    m.offsetV = cardFF(params, at + 15);
    m.gainU = cardFF(params, at + 17);
    m.gainV = cardFF(params, at + 19);
    m.fullSize = float2(asfloat(params[at + 21]), asfloat(params[at + 22]));
    m.frameX1 = cardFF(params, at + 23);
    m.frameY1 = cardFF(params, at + 25);
    m.frameW = cardFF(params, at + 27);
    m.frameH = cardFF(params, at + 29);
    return m;
}

CardParams cardLoad(StructuredBuffer<uint> params)
{
    CardParams c;
    c.spec = loadFilterSpec(params, 0, 2);
    c.flags = params[1];
    c.samples = params[5];
    c.outScaleX = cardFF(params, 6);
    c.outScaleY = cardFF(params, 8);
    c.srcScaleX = cardFF(params, 10);
    c.srcScaleY = cardFF(params, 12);
    c.redistort = cardMapLoad(params, kCardRedistortWord);
    c.undistort = cardMapLoad(params, kCardUndistortWord);
    c.outPar = cardFF(params, kCardParWord);
    c.srcPar = cardFF(params, kCardParWord + 2);
    return c;
}

float cardRound(FF a)
{
    precise float v = a.hi + a.lo;
    return v;
}

FF cardAbs(FF a)
{
    return (a.hi < 0.0) ? ffNeg(a) : a;
}

// The raw map pixel (x, y) of component, read under Stretch as the CPU's map rows are; 0 for a
// component that is not read.
float cardMapRaw(CardMap m, bool redistort, int component, int x, int y)
{
    int2 p;
    if (component < 0 || !edgePixel(int2(x, y), m.bounds, kEdgeStretch, p))
        return 0.0;
    const uint index = m.offset + uint(p.y - m.bounds.y) * m.stride + uint(p.x - m.bounds.x) * m.comps + uint(component);
    return redistort ? redistortBuf[index] : undistortBuf[index];
}

// CardProject25DMapField's displacement at field pixel (i, j), in normalized frame units, worked
// in double-float and rounded once as the CPU stores it.
float cardMapComponent(FF raw, FF offset, FF gain, float fullSize, bool offsets, int index, int size)
{
    const FF value = ffMul(ffAdd(raw, ffNeg(offset)), gain);
    if (offsets)
        return cardRound(ffDivF(value, fullSize));
    return cardRound(ffAdd(value, ffNeg(ffDivF(ffMake(float(index) + 0.5, 0.0), float(size)))));
}

float2 cardMapField(CardMap m, bool redistort, bool offsets, int i, int j)
{
    const int x = m.origin.x + i;
    const int y = m.origin.y + j;
    const FF u = ffMake(cardMapRaw(m, redistort, m.componentU, x, y), 0.0);
    const FF v = ffMake(cardMapRaw(m, redistort, m.componentV, x, y), 0.0);
    return float2(cardMapComponent(u, m.offsetU, m.gainU, m.fullSize.x, offsets, i, m.size.x),
                  cardMapComponent(v, m.offsetV, m.gainV, m.fullSize.y, offsets, j, m.size.y));
}

// The field's grid coordinate along an axis of size pixels, held at the edge pixels' centres.
FF cardGrid(FF n, int size)
{
    const FF g = ffAddF(ffMulF(n, float(size)), -0.5);
    if (g.hi < 0.0)
        return ffMake(0.0, 0.0);
    if (ffLess(ffMake(float(size - 1), 0.0), g))
        return ffMake(float(size - 1), 0.0);
    return g;
}

// CardProject25DMapField::apply: a canonical point moved by the map, false where it has no image.
bool cardMapApply(CardMap m, bool redistort, bool offsets, inout FF x, inout FF y)
{
    if (m.size.x <= 0 || m.size.y <= 0 || !(m.frameW.hi > 0.0) || !(m.frameH.hi > 0.0))
        return false;
    const FF nx = ffDiv(ffAdd(x, ffNeg(m.frameX1)), m.frameW);
    const FF ny = ffDiv(ffAdd(y, ffNeg(m.frameY1)), m.frameH);
    if (!isFiniteF(nx.hi) || !isFiniteF(ny.hi))
        return false;
    const FF gx = cardGrid(nx, m.size.x);
    const FF gy = cardGrid(ny, m.size.y);
    const int x0 = int(floor(cardRound(gx)));
    const int y0 = int(floor(cardRound(gy)));
    const int x1 = min(x0 + 1, m.size.x - 1);
    const int y1 = min(y0 + 1, m.size.y - 1);
    const float fx = cardRound(ffAddF(gx, -float(x0)));
    const float fy = cardRound(ffAddF(gy, -float(y0)));
    const float2 a = cardMapField(m, redistort, offsets, x0, y0);
    const float2 b = cardMapField(m, redistort, offsets, x1, y0);
    const float2 e = cardMapField(m, redistort, offsets, x0, y1);
    const float2 f = cardMapField(m, redistort, offsets, x1, y1);
    const float2 d = (a * (1.0 - fx) + b * fx) * (1.0 - fy) + (e * (1.0 - fx) + f * fx) * fy;
    if (!isFiniteF(d.x) || !isFiniteF(d.y))
        return false;
    x = ffAdd(m.frameX1, ffMul(ffAddF(nx, d.x), m.frameW));
    y = ffAdd(m.frameY1, ffMul(ffAddF(ny, d.y), m.frameH));
    return true;
}

// Row r of the 3x3 matrix whose nine double-float entries start at word `at` of the sample.
FF cardRow(uint base, uint at, uint r, FF x, FF y, FF z)
{
    const uint w = base + at + r * 6;
    return ffAdd(ffAdd(ffMul(cardFF(sampleBuf, w), x), ffMul(cardFF(sampleBuf, w + 2), y)), ffMul(cardFF(sampleBuf, w + 4), z));
}

// CardProjectMath::outputToSource for sample s.
bool cardOutputToSource(uint s, FF ox, FF oy, out FF sx, out FF sy)
{
    sx = ffMake(0.0, 0.0);
    sy = ffMake(0.0, 0.0);
    const uint base = s * kCardSampleWords;
    if (sampleBuf[base] == 0u)
        return false;
    const FF one = ffMake(1.0, 0.0);
    const FF cz = cardRow(base, 1, 2, ox, oy, one);
    if (cz.hi == 0.0 || !isFiniteF(cz.hi))
        return false;
    const FF u = ffDiv(cardRow(base, 1, 0, ox, oy, one), cz);
    const FF v = ffDiv(cardRow(base, 1, 1, ox, oy, one), cz);
    if (!isFiniteF(u.hi) || !isFiniteF(v.hi))
        return false;
    if (ffLess(cardFF(sampleBuf, base + 19), cardAbs(u)) || ffLess(cardFF(sampleBuf, base + 21), cardAbs(v)))
        return false;
    const FF renderW = ffAdd(ffAdd(ffMul(cardFF(sampleBuf, base + 23), u), ffMul(cardFF(sampleBuf, base + 25), v)), cardFF(sampleBuf, base + 27));
    if (!(renderW.hi > 0.0))
        return false;
    const FF sz = cardRow(base, 29, 2, u, v, one);
    if (!(sz.hi > 0.0))
        return false;
    sx = ffDiv(cardRow(base, 29, 0, u, v, one), sz);
    sy = ffDiv(cardRow(base, 29, 1, u, v, one), sz);
    return isFiniteF(sx.hi) && isFiniteF(sy.hi);
}

// A canonical point moved by the lens model at word `at` of sampleBuf, over a format whose pixel
// aspect ratio is par; a sample without that lens (first word 0) leaves it in place.
bool cardLensMove(uint at, uint direction, FF par, inout FF x, inout FF y)
{
    bool ok = true;
    if (sampleBuf[at] != 0u)
    {
        const LensSample l = lensMap(lensModelAt(sampleBuf, at), direction, ffDiv(x, par), y);
        ok = l.ok && ffFinite(l.x) && ffFinite(l.y);
        x = ffMul(l.x, par);
        y = l.y;
    }
    return ok;
}

// The Source pixel coordinate under output pixel (x, y) for sample s, NaN where there is none.
// One result at the end rather than early returns: lavapipe miscompiles those once lensMap is
// inlined here.
float2 cardCoord(CardParams c, uint s, int x, int y)
{
    const float nan = asfloat(0x7fc00000u);
    const uint base = s * kCardSampleWords;
    FF ox = ffMul(ffMake(float(x) + 0.5, 0.0), c.outScaleX);
    FF oy = ffMul(ffMake(float(y) + 0.5, 0.0), c.outScaleY);
    bool ok = true;
    if ((c.flags & kCardRenderLens) != 0)
        ok = cardLensMove(base + kCardRenderLensWord, kLensUndistort, c.outPar, ox, oy);
    if (ok && (c.flags & kCardRedistort) != 0)
        ok = cardMapApply(c.redistort, true, (c.flags & kCardRedistortOffsets) != 0, ox, oy);
    FF qx = ffMake(0.0, 0.0);
    FF qy = ffMake(0.0, 0.0);
    if (ok)
        ok = cardOutputToSource(s, ox, oy, qx, qy);
    if (ok && (c.flags & kCardProjectionLens) != 0)
        ok = cardLensMove(base + kCardProjectionLensWord, kLensDistort, c.srcPar, qx, qy);
    if (ok && (c.flags & kCardUndistort) != 0)
        ok = cardMapApply(c.undistort, false, (c.flags & kCardUndistortOffsets) != 0, qx, qy);
    if (!ok)
        return float2(nan, nan);
    return float2(cardRound(ffMul(qx, c.srcScaleX)), cardRound(ffMul(qy, c.srcScaleY)));
}

float cardDifference(float before, float after)
{
    return finiteOrZero(ffHalf(ffAdd(ffMake(after, 0.0), ffNeg(ffMake(before, 0.0)))).hi);
}

ResampleSource cardSource(CardParams c)
{
    ResampleSource src;
    src.buf = wrapSrc;
    src.offset = wrap.srcOffset;
    src.stride = wrap.srcStride;
    src.x1 = wrap.srcX1;
    src.y1 = wrap.srcY1;
    src.x2 = wrap.srcX2;
    src.y2 = wrap.srcY2;
    src.nComps = wrap.nComps;
    src.valid = (c.flags & kCardSample) != 0 && wrap.srcX2 > wrap.srcX1 && wrap.srcY2 > wrap.srcY1;
    src.edgeMode = edgeModeFromFlags(c.flags, kFlagEdgeBlack);
    return src;
}

// The mean over the shutter samples, Outside's opaque alpha where a sample shows no card.
float4 cardPixel(CardParams c, int2 p)
{
    const float4 zero = float4(0.0, 0.0, 0.0, 0.0);
    const bool jacobian = (c.flags & kCardJacobian) != 0;
    const bool clampOn = (c.flags & kCardClamp) != 0;
    const ResampleSource src = cardSource(c);
    // cardCoord has one call site, in a loop over the centre and its four neighbours, with no
    // array the loop indexes: lavapipe compiles the pipeline inside the first submit, and five
    // inlined copies of cardCoord and its two lens models take longer than the device wait.
    const uint taps = (src.valid && jacobian) ? 5u : 1u;
    float4 acc = zero;
    for (uint s = 0; s < c.samples; ++s)
    {
        float2 at = zero.xy;
        float2 l = zero.xy;
        float2 r = zero.xy;
        float2 b = zero.xy;
        float2 a = zero.xy;
        [loop]
        for (uint k = 0; k < taps; ++k)
        {
            const int dx = (k == 1u) ? -1 : ((k == 2u) ? 1 : 0);
            const int dy = (k == 3u) ? -1 : ((k == 4u) ? 1 : 0);
            const float2 q = cardCoord(c, s, p.x + dx, p.y + dy);
            if (k == 0u)
                at = q;
            else if (k == 1u)
                l = q;
            else if (k == 2u)
                r = q;
            else if (k == 3u)
                b = q;
            else
                a = q;
        }
        if (src.valid)
        {
            float4 J = zero;
            if (jacobian)
                J = float4(cardDifference(l.x, r.x), cardDifference(b.x, a.x), cardDifference(l.y, r.y), cardDifference(b.y, a.y));
            float4 v = sampleAt(src, at.x, at.y, J, jacobian, c.spec, clampOn, kWrapNone, kWrapNone, int4(0, 0, 0, 0));
            if (wrap.nComps == 1)
                v = float4(0.0, 0.0, 0.0, v.x);
            acc += v;
        }
        if ((c.flags & kCardOutsideAlpha) != 0 && !isFiniteF(at.x))
            acc.w += 1.0;
    }
    return (c.samples > 0) ? acc / float(c.samples) : zero;
}

struct CardProjectOp : IPixelOp
{
    CardParams c;

    [mutating] void load(StructuredBuffer<uint> params)
    {
        c = cardLoad(params);
    }

    float4 apply(float4 v, int2 xy)
    {
        return cardPixel(c, xy);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cardproject_main(uint3 tid : SV_DispatchThreadID)
{
    CardProjectOp op;
    runWrapped(op, tid);
}

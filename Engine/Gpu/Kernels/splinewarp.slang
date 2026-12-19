import pixelwrap;
import coordmap;
import resamplecore;
import mapremap;
import edgesample;
#ifdef WARP_CHAIN
import lensmodels;
import warpchain;
#endif

// Built twice: with WARP_CHAIN as the splinewarp_chain kernel that samples through a chain, and without
// as splinewarp, which leaves the chain code out so a node with no chain compiles a smaller pipeline.

// SplineWarp::renderOp per pixel, SplineWarpField::getRow() included. The wrap's push block
// carries the Source, the image blended under the mask and mix, the destination and the mask;
// the parameter block in wrapAux carries the settings, the field's window and table layout and
// the geometry of sampleBuf; fieldBuf holds the
// tables SplineWarpField::getGpuTables() builds, after a table of the fields to average with
// motion blur; sampleBuf holds the image sampled: the Source cropped to its format, or the
// cookie mask itself; mapBuf holds the Map's pixels. SplineWarpGpuParams in
// Engine/Nodes/Transform/SplineWarp/SplineWarpGpu.h mirrors the block's words. Under
// kSplineWarpChain the Source is upstream of nodes concatenated into it, and chainBuf holds the
// format crop as kSplineWarpChainCropWords words, flags then the rect as warpchain.slang crops,
// then the chain as InverseWarpChain::packGpu() writes it: each field coordinate, scaled by the
// Map, is cropped and mapped through it, as SplineWarp::renderOp maps a chained plane. Under
// kSplineWarpOutUV or kSplineWarpOutVector the kernel writes a data plane: each pixel's source
// coordinate, unchained, in place of a sample.

[[vk::binding(4, 0)]] StructuredBuffer<uint> fieldBuf;
[[vk::binding(5, 0)]] StructuredBuffer<float> sampleBuf;
[[vk::binding(6, 0)]] StructuredBuffer<float> mapBuf;
[[vk::binding(7, 0)]] StructuredBuffer<uint> chainBuf;

static const uint kSplineWarpClamp = 1;
static const uint kSplineWarpEdgeBlack = 2;
static const uint kSplineWarpJacobian = 4;
static const uint kSplineWarpSample = 8;
static const uint kSplineWarpField = 16;
static const uint kSplineWarpFeathers = 32;
static const uint kSplineWarpMapConnected = 64;
static const uint kSplineWarpMapRead = 128;
static const uint kSplineWarpMapInvert = 256;
static const uint kSplineWarpMapSmooth = 512;
static const uint kSplineWarpMapEdgeBlack = 1024;
static const uint kSplineWarpChain = 2048;
static const uint kSplineWarpChainCropWords = 5;
static const uint kSplineWarpOutUV = 4096;
static const uint kSplineWarpOutVector = 8192;
static const uint kSplineWarpCrop = 16384;
static const uint kSplineWarpCropBlack = 32768;

// Words per grid point and per window column or row in fieldBuf.
static const uint kNodeWords = 8;
static const uint kLineWords = 3;

struct SplineWarpMap
{
    uint offset;
    uint stride;
    int x1;
    int y1;
    int x2;
    int y2;
    uint comps;
    int component;
    float exponent;
}

struct SplineWarpParams
{
    FilterSpec spec;
    uint flags;
    int x1;
    int y1;
    uint width;
    uint height;
    uint nx;
    uint nodes;
    uint columns;
    uint rows;
    uint feathers;
    uint featherStride;
    uint subFrames;
    uint sampleOffset;
    uint sampleStride;
    int sampleX1;
    int sampleY1;
    int sampleX2;
    int sampleY2;
    uint sampleNComps;
    SplineWarpMap map;
    int4 dataDomain;
    int4 crop;
    float2 scale;
}

SplineWarpParams splineWarpLoad(StructuredBuffer<uint> params)
{
    SplineWarpParams s;
    s.spec = loadFilterSpec(params, 0, 29);
    s.flags = params[1];
    s.x1 = int(params[2]);
    s.y1 = int(params[3]);
    s.width = params[4];
    s.height = params[5];
    s.nx = params[6];
    s.nodes = params[7];
    s.columns = params[8];
    s.rows = params[9];
    s.feathers = params[10];
    s.featherStride = params[11];
    s.subFrames = params[12];
    s.sampleOffset = params[13];
    s.sampleStride = params[14];
    s.sampleX1 = int(params[15]);
    s.sampleY1 = int(params[16]);
    s.sampleX2 = int(params[17]);
    s.sampleY2 = int(params[18]);
    s.sampleNComps = params[19];
    s.map.offset = params[20];
    s.map.stride = params[21];
    s.map.x1 = int(params[22]);
    s.map.y1 = int(params[23]);
    s.map.x2 = int(params[24]);
    s.map.y2 = int(params[25]);
    s.map.comps = params[26];
    s.map.component = int(params[27]);
    s.map.exponent = asfloat(params[28]);
    s.dataDomain = int4(int(params[32]), int(params[33]), int(params[34]), int(params[35]));
    s.crop = int4(int(params[36]), int(params[37]), int(params[38]), int(params[39]));
    s.scale = float2(asfloat(params[40]), asfloat(params[41]));
    return s;
}

// Words per entry of the sub-frame table at the start of fieldBuf (setSplineWarpGpuSubFrame()).
static const uint kSubFrameWords = 11;

// s with sub-frame i's field in place of its own.
SplineWarpParams subFrameParams(SplineWarpParams s, uint i)
{
    const uint e = i * kSubFrameWords;
    SplineWarpParams t = s;
    t.flags = (s.flags & ~(kSplineWarpField | kSplineWarpFeathers)) | fieldBuf[e];
    t.x1 = int(fieldBuf[e + 1]);
    t.y1 = int(fieldBuf[e + 2]);
    t.width = fieldBuf[e + 3];
    t.height = fieldBuf[e + 4];
    t.nx = fieldBuf[e + 5];
    t.nodes = fieldBuf[e + 6];
    t.columns = fieldBuf[e + 7];
    t.rows = fieldBuf[e + 8];
    t.feathers = fieldBuf[e + 9];
    t.featherStride = fieldBuf[e + 10];
    return t;
}

FF fieldFF(uint index)
{
    return ffMake(asfloat(fieldBuf[index]), asfloat(fieldBuf[index + 1]));
}

// (1 - f) a + f b, as the CPU's double expression.
FF lerpFF(FF a, FF b, FF f)
{
    return ffAdd(ffMul(a, ffAddF(ffNeg(f), 1.0)), ffMul(b, f));
}

bool insideWindow(SplineWarpParams s, int2 p)
{
    return p.x >= s.x1 && p.y >= s.y1 && p.x - s.x1 < int(s.width) && p.y - s.y1 < int(s.height);
}

bool insideFeather(SplineWarpParams s, int2 p)
{
    const uint col = uint(p.x - s.x1);
    const uint word = fieldBuf[s.feathers + uint(p.y - s.y1) * s.featherStride + col / 32];
    return ((word >> (col % 32)) & 1) != 0;
}

// The source of pixel p in pixels at the render scale and, with the Jacobian flag, its Jacobian
// (Jxx, Jxy, Jyx, Jyy), as SplineWarpField::getRow() gives them. The bilinear lookup runs in
// two-float arithmetic so the coordinate rounds to the float the CPU's double expression rounds to,
// which decides whether the pixel is left in place.
void fieldAt(SplineWarpParams s, int2 p, out FF cx, out FF cy, out float4 J)
{
    cx = ffMake(float(p.x) + 0.5, 0.0);
    cy = ffMake(float(p.y) + 0.5, 0.0);
    J = float4(1.0, 0.0, 0.0, 1.0);
    if ((s.flags & kSplineWarpField) == 0 || !insideWindow(s, p))
        return;
    if ((s.flags & kSplineWarpFeathers) != 0 && !insideFeather(s, p))
        return;
    const uint col = s.columns + uint(p.x - s.x1) * kLineWords;
    const uint row = s.rows + uint(p.y - s.y1) * kLineWords;
    const FF fx = fieldFF(col + 1);
    const FF fy = fieldFF(row + 1);
    const uint a = s.nodes + (fieldBuf[row] * s.nx + fieldBuf[col]) * kNodeWords;
    const uint b = a + kNodeWords;
    const uint c = a + s.nx * kNodeWords;
    const uint d = c + kNodeWords;
    const FF sx = lerpFF(lerpFF(fieldFF(a), fieldFF(b), fx), lerpFF(fieldFF(c), fieldFF(d), fx), fy);
    const FF sy = lerpFF(lerpFF(fieldFF(a + 2), fieldFF(b + 2), fx), lerpFF(fieldFF(c + 2), fieldFF(d + 2), fx), fy);
    cx = sx;
    cy = sy;
    if ((s.flags & kSplineWarpJacobian) == 0)
        return;
    const float u = fx.hi + fx.lo;
    const float v = fy.hi + fy.lo;
    for (uint k = 0; k < 4; ++k)
    {
        const float ja = asfloat(fieldBuf[a + 4 + k]);
        const float jb = asfloat(fieldBuf[b + 4 + k]);
        const float jc = asfloat(fieldBuf[c + 4 + k]);
        const float jd = asfloat(fieldBuf[d + 4 + k]);
        J[k] = (1.0 - v) * ((1.0 - u) * ja + u * jb) + v * ((1.0 - u) * jc + u * jd);
    }
}

// The remapped Map value at p, as MapInput::read() fills the CPU's plane: a black pixel, remapped
// and inverted like any other, when its channel is not read, and off the Map's pixels a black
// pixel under the Map's Black edge mode or its nearest pixel under Stretch.
float splineWarpMapAt(SplineWarpParams s, int2 p)
{
    float raw = 0.0;
    int2 q;
    if ((s.flags & kSplineWarpMapRead) != 0 && s.map.component >= 0
        && edgePixel(p, int4(s.map.x1, s.map.y1, s.map.x2, s.map.y2), edgeModeFromFlags(s.flags, kSplineWarpMapEdgeBlack), q))
        raw = mapBuf[s.map.offset + uint(q.y - s.map.y1) * s.map.stride + uint(q.x - s.map.x1) * s.map.comps + uint(s.map.component)];
    return mapRemap(raw, (s.flags & kSplineWarpMapInvert) != 0, (s.flags & kSplineWarpMapSmooth) != 0, s.map.exponent);
}

// The Map value m at a pixel and its central differences, which every sub-frame shares.
struct SplineWarpMapSample
{
    float m;
    float gx;
    float gy;
    bool scales;
}

// The half-differences are exact before their one rounding to float, so the zero-gradient skip
// agrees with the CPU's; J' then differs from the CPU's double J' only by float rounding.
// Without the Map, or at m = 1 with no gradient, scales is false and the field passes untouched.
SplineWarpMapSample splineWarpMapSample(SplineWarpParams s, int2 p)
{
    SplineWarpMapSample ms;
    ms.m = 1.0;
    ms.gx = 0.0;
    ms.gy = 0.0;
    if ((s.flags & kSplineWarpMapConnected) != 0)
    {
        ms.m = splineWarpMapAt(s, p);
        const float left = splineWarpMapAt(s, int2(p.x - 1, p.y));
        const float right = splineWarpMapAt(s, int2(p.x + 1, p.y));
        const float below = splineWarpMapAt(s, int2(p.x, p.y - 1));
        const float above = splineWarpMapAt(s, int2(p.x, p.y + 1));
        ms.gx = ffHalf(ffAdd(ffMake(right, 0.0), ffMake(-left, 0.0))).hi;
        ms.gy = ffHalf(ffAdd(ffMake(above, 0.0), ffMake(-below, 0.0))).hi;
    }
    ms.scales = !(ms.m == 1.0 && ms.gx == 0.0 && ms.gy == 0.0);
    return ms;
}

// scaleRowByMap() of SplineWarp.cpp for pixel p: s' = c + m (s - c) and
// J' = I + m (J - I) + (s - c) (grad m)^T. The coordinate is formed in two-float arithmetic: from a
// float coordinate it rounds to the float the CPU's double expression does, which decides whether
// the pixel is left in place, and a chained coordinate keeps the precision the CPU's double chain
// keeps. At m = 0 it is the centre exactly.
void scaleByMap(SplineWarpMapSample ms, int2 p, bool jacobian, inout FF sx, inout FF sy, inout float4 J)
{
    if (ms.scales)
    {
        const float cx = float(p.x) + 0.5;
        const float cy = float(p.y) + 0.5;
        const FF dx = ffAddF(sx, -cx);
        const FF dy = ffAddF(sy, -cy);
        if (ms.m == 0.0)
        {
            sx = ffMake(cx, 0.0);
            sy = ffMake(cy, 0.0);
        }
        else
        {
            sx = ffAddF(ffMulF(dx, ms.m), cx);
            sy = ffAddF(ffMulF(dy, ms.m), cy);
        }
        if (jacobian)
        {
            const float ex = dx.hi + dx.lo;
            const float ey = dy.hi + dy.lo;
            J = float4(1.0 + ms.m * (J.x - 1.0) + ex * ms.gx, ms.m * J.y + ex * ms.gy, ms.m * J.z + ey * ms.gx,
                       1.0 + ms.m * (J.w - 1.0) + ey * ms.gy);
        }
    }
}

ResampleSource splineWarpSource(SplineWarpParams s)
{
    ResampleSource src;
    src.buf = sampleBuf;
    src.offset = s.sampleOffset;
    src.stride = s.sampleStride;
    src.x1 = s.sampleX1;
    src.y1 = s.sampleY1;
    src.x2 = s.sampleX2;
    src.y2 = s.sampleY2;
    src.nComps = s.sampleNComps;
    src.valid = (s.flags & kSplineWarpSample) != 0 && s.sampleX2 > s.sampleX1 && s.sampleY2 > s.sampleY1;
    src.edgeMode = edgeModeFromFlags(s.flags, kSplineWarpEdgeBlack);
    return src;
}

// The pixel of sampleBuf at p in channel-bit order, zero outside it.
float4 readSample(SplineWarpParams s, int2 p)
{
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (!wrapInside(p, s.sampleX1, s.sampleY1, s.sampleX2, s.sampleY2))
        return v;
    const uint n = s.sampleNComps;
    const uint base = s.sampleOffset + uint(p.y - s.sampleY1) * s.sampleStride + uint(p.x - s.sampleX1) * n;
    for (uint c = 0; c < n && c < 4; ++c)
        v[wrapChannelBit(n, c)] = sampleBuf[base + c];
    return v;
}

// The sample in channel-bit order, a one-channel pixel being alpha, with the field scaled by the
// Map sample ms.
float4 splineWarpSample(SplineWarpParams s, int2 p, SplineWarpMapSample ms)
{
    const float4 zero = float4(0.0, 0.0, 0.0, 0.0);
    if ((s.flags & kSplineWarpSample) == 0)
        return zero;
    FF cx;
    FF cy;
    float4 J;
    fieldAt(s, p, cx, cy, J);
    const bool jacobian = (s.flags & kSplineWarpJacobian) != 0;
    float2 coord;
#ifdef WARP_CHAIN
    if ((s.flags & kSplineWarpChain) != 0)
    {
        scaleByMap(ms, p, jacobian, cx, cy, J);
        const bool mapped = warpChainCrop(chainBuf, 1, chainBuf[0], cx, cy) && warpChainMap(chainBuf, kSplineWarpChainCropWords, cx, cy, J, jacobian);
        const float nan = asfloat(0x7fc00000u);
        coord = mapped ? float2(ffToFloat(cx), ffToFloat(cy)) : float2(nan, nan);
    }
    else
#endif
    {
        // Rounded to float first, as SplineWarpField::getRow() hands the CPU's Map scaling floats.
        cx = ffMake(cx.hi, 0.0);
        cy = ffMake(cy.hi, 0.0);
        scaleByMap(ms, p, jacobian, cx, cy, J);
        coord = float2(cx.hi, cy.hi);
        if (coord.x == float(p.x) + 0.5 && coord.y == float(p.y) + 0.5)
        {
            // A pixel the warp leaves in place is the Source pixel itself, which a filter would
            // soften with its neighbours.
            return readSample(s, p);
        }
    }
    const float4 v = sampleAt(splineWarpSource(s), coord.x, coord.y, J, jacobian, s.spec, (s.flags & kSplineWarpClamp) != 0, kWrapNone,
                              kWrapNone, int4(0, 0, 0, 0));
    if (s.sampleNComps == 1)
        return float4(0.0, 0.0, 0.0, v.x);
    return v;
}

// SplineWarp::renderOp's data band for one field at p: the source coordinate, the float the
// sampling path forms, clamped into the crop under Stretch and left in place under Black.
float2 splineWarpCoord(SplineWarpParams s, int2 p, SplineWarpMapSample ms)
{
    FF cx;
    FF cy;
    float4 J;
    fieldAt(s, p, cx, cy, J);
    cx = ffMake(cx.hi, 0.0);
    cy = ffMake(cy.hi, 0.0);
    scaleByMap(ms, p, false, cx, cy, J);
    float px = cx.hi;
    float py = cy.hi;
    const bool inside = px >= float(s.crop.x) && px <= float(s.crop.z) && py >= float(s.crop.y) && py <= float(s.crop.w);
    if ((s.flags & kSplineWarpCrop) != 0 && (s.flags & kSplineWarpCropBlack) == 0 && !inside)
    {
        px = min(max(px, float(s.crop.x) + 0.5), float(s.crop.z) - 0.5);
        py = min(max(py, float(s.crop.y) + 0.5), float(s.crop.w) - 0.5);
    }
    return float2(px, py);
}

// The data at p from its coordinate c, averaged over the sub-frames: the UVs as (U, V, 0, A) or
// the vectors as (X, Y, 0, 0), in component order. Under the Black crop A is 1 only where c lies
// in the crop's half-open pixel rect, as the CPU decides it.
float4 splineWarpData(SplineWarpParams s, int2 p, float2 c)
{
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if ((s.flags & kSplineWarpOutUV) != 0)
    {
        const float w = float(s.dataDomain.z - s.dataDomain.x);
        const float h = float(s.dataDomain.w - s.dataDomain.y);
        v.x = (w > 0.0) ? (c.x - float(s.dataDomain.x)) / w : 0.0;
        v.y = (h > 0.0) ? (c.y - float(s.dataDomain.y)) / h : 0.0;
        const bool inside = c.x >= float(s.crop.x) && c.x < float(s.crop.z) && c.y >= float(s.crop.y) && c.y < float(s.crop.w);
        const bool blackCrop = (s.flags & kSplineWarpCrop) != 0 && (s.flags & kSplineWarpCropBlack) != 0;
        v.w = (blackCrop && !inside) ? 0.0 : 1.0;
    }
    else
    {
        v.x = (c.x - (float(p.x) + 0.5)) / s.scale.x;
        v.y = (c.y - (float(p.y) + 0.5)) / s.scale.y;
    }
    return v;
}

struct SplineWarpOp : IPixelOp
{
    SplineWarpParams s;

    [mutating] void load(StructuredBuffer<uint> params)
    {
        s = splineWarpLoad(params);
    }

    float4 apply(float4 v, int2 xy)
    {
        // The Map is read once, at the render time, for every sub-frame.
        const SplineWarpMapSample ms = splineWarpMapSample(s, xy);
        float4 result;
        if ((s.flags & (kSplineWarpOutUV | kSplineWarpOutVector)) != 0)
        {
            float2 c;
            if (s.subFrames == 0)
            {
                c = splineWarpCoord(s, xy, ms);
            }
            else
            {
                // Summed in sub-frame order then divided, as SplineWarp::renderOp does.
                float2 sum = splineWarpCoord(subFrameParams(s, 0), xy, ms);
                for (uint i = 1; i < s.subFrames; ++i)
                    sum += splineWarpCoord(subFrameParams(s, i), xy, ms);
                c = sum / float(s.subFrames);
            }
            result = splineWarpData(s, xy, c);
        }
        else if (s.subFrames == 0)
        {
            result = splineWarpSample(s, xy, ms);
        }
        else
        {
            // Summed in sub-frame order then divided, as SplineWarp::renderOp does.
            float4 sum = splineWarpSample(subFrameParams(s, 0), xy, ms);
            for (uint i = 1; i < s.subFrames; ++i)
                sum += splineWarpSample(subFrameParams(s, i), xy, ms);
            result = sum / float(s.subFrames);
        }
        // A one-channel data layer holds the first value, which the wrap reads from alpha.
        if ((s.flags & (kSplineWarpOutUV | kSplineWarpOutVector)) != 0 && wrap.nComps == 1)
            result = float4(0.0, 0.0, 0.0, result.x);
        return result;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void splinewarp_main(uint3 tid : SV_DispatchThreadID)
{
    SplineWarpOp op;
    runWrapped(op, tid);
}

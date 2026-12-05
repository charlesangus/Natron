// EdgePush's fill (Engine/Nodes/Filter/EdgePush.cpp), recorded by its pass list's GPU recorder over
// the whole fill extent, after EdgeFillKit's weights: the seeds, the solid pixels at the boundary
// of the solid region; the exact nearest seed of every pixel, from the nearest seed within each
// column and then the lower envelope of those along each row (EdgePushMath.h); that seed's
// straight colour and its distance; a blur of the colour by a box whose half-width grows with that
// distance; and the composite of the fill with the source.
//
// The seed and scan kernels run one thread a line, in groups of 64 lines. Every buffer is tightly packed, four floats a
// pixel from its bottom row: a seed is held as its x and y within the extent, -1 for none, and a
// colour as red, green and blue with, from the resolve on, the distance to its seed in the fourth.
// The running totals of a colour are kept to double-float precision: their high parts in the first
// buffer's layout and their low parts, three floats a pixel in four, after it. The blur runs its
// rows then its columns, as the CPU does, each a scan of the line's totals and then a box read from
// them; the arithmetic is `precise` so that nothing is reassociated or fused where the CPU rounds
// each operation. Parity with the CPU is a tolerance, not bit-exact: the device's sqrt is not
// correctly rounded.
//
// EdgePushParams mirrors EdgePushGpuParams in Engine/Nodes/Filter/EdgePush.cpp.

struct EdgePushParams
{
    // The fill extent, the rect of the weights and of every buffer but the output.
    int extX1;
    int extY1;
    uint extWidth;
    uint extHeight;
    // The buffer read, and the one written; for the composite, the output rect's size.
    uint inWidth;
    uint inHeight;
    uint outWidth;
    uint outHeight;
    // The blur's box has half-width seamSpread times the pixel's distance to its seed
    // (EdgePushFill::kSeamSpread).
    float seamSpread;
    uint pad0;
    // kFlag*.
    uint flags;
    // The source's pixels that exist, the first at srcOffset; none when srcX2 <= srcX1.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    uint srcChannels;
    // composite: the output rect at (outX1, outY1), its first pixel at dstOffset.
    int outX1;
    int outY1;
    uint dstOffset;
    uint dstStride;
    uint dstChannels;
    uint pad;
};

// base and composite: the source image.
StructuredBuffer<uint> srcBuf;
// base and composite: the solid weights over the extent, extWidth floats a row.
StructuredBuffer<float> weightBuf;
// The seeds or colours read.
StructuredBuffer<float> inBuf;
// Bound by every kernel and read by none.
RWStructuredBuffer<uint> flagBuf;
// The seeds, colours or output written.
RWStructuredBuffer<float> outBuf;

[[vk::push_constant]] ConstantBuffer<EdgePushParams> params;

// Mirrored in Engine/Nodes/Filter/EdgePush.cpp.
static const uint kFlagSourcePremultiplied = 1;
static const uint kFlagPremultiplyOutput = 2;
// composite: fill the extent, rather than pass the source through.
static const uint kFlagFill = 4;

// EdgePush::kAlphaEpsilon.
static const float kAlphaEpsilon = 1e-6;

float4 readIn(uint x, uint y)
{
    const uint i = (y * params.inWidth + x) * 4u;
    return float4(inBuf[i], inBuf[i + 1u], inBuf[i + 2u], inBuf[i + 3u]);
}

void writeOut(uint i, float4 v)
{
    outBuf[i * 4u] = v.x;
    outBuf[i * 4u + 1u] = v.y;
    outBuf[i * 4u + 2u] = v.z;
    outBuf[i * 4u + 3u] = v.w;
}

// Component c of the source at (x, y), 0 past its pixels.
float sourceValue(int x, int y, uint c)
{
    if (x < params.srcX1 || y < params.srcY1 || x >= params.srcX2 || y >= params.srcY2 || c >= params.srcChannels)
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(y - params.srcY1) * params.srcStride + uint(x - params.srcX1) * params.srcChannels + c]);
}

float straightColour(float colour, float alpha)
{
    return ((params.flags & kFlagSourcePremultiplied) != 0u && alpha > kAlphaEpsilon) ? (colour / alpha) : colour;
}

// Whether the pixel at (x, y) of the extent is a seed: it has weight, and it or one of its eight
// neighbours within the extent has less than full weight.
bool isSeed(int x, int y)
{
    if (!(weightBuf[uint(y) * params.extWidth + uint(x)] > 0.0))
        return false;
    for (int j = max(y - 1, 0); j <= min(y + 1, int(params.extHeight) - 1); ++j) {
        for (int i = max(x - 1, 0); i <= min(x + 1, int(params.extWidth) - 1); ++i) {
            if (weightBuf[uint(j) * params.extWidth + uint(i)] < 1.0)
                return true;
        }
    }
    return false;
}

// The nearest seed within each column, as its y, -1 for none, the lower one when two are equally
// near; the second component is scratch. One thread a column, from the weights.
[shader("compute")]
[numthreads(64, 1, 1)]
void edgepush_seed_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth)
        return;
    const uint x = tid.x;
    int last = -1;
    for (uint y = 0u; y < params.extHeight; ++y) {
        const bool seed = isSeed(int(x), int(y));
        if (seed)
            last = int(y);
        writeOut(y * params.extWidth + x, float4(float(last), seed ? 1.0 : 0.0, 0.0, 0.0));
    }
    int next = -1;
    for (int y = int(params.extHeight) - 1; y >= 0; --y) {
        const uint i = uint(y) * params.extWidth + x;
        if (outBuf[i * 4u + 1u] != 0.0)
            next = y;
        const int lower = int(outBuf[i * 4u]);
        int nearest = lower;
        if (lower < 0)
            nearest = next;
        else if (next >= 0 && (next - y) < (y - lower))
            nearest = next;
        outBuf[i * 4u] = float(nearest);
    }
}

// The exact nearest seed of every pixel of a row, as its x and y, -1 for none: the lower envelope
// of the squared distances of the columns' candidates, as EdgePushMath::nearestInRow() takes it.
// The stack of the envelope is held in the third and fourth components of the row's pixels,
// the candidate's x and the first x it is nearest from, which the results, written to the first
// two, leave alone. One thread a row.
[shader("compute")]
[numthreads(64, 1, 1)]
void edgepush_seed_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extHeight)
        return;
    const uint y = tid.x;
    const int width = int(params.extWidth);
    const uint rowBase = y * params.extWidth;
    int n = 0;
    for (int q = 0; q < width; ++q) {
        const int ys = int(readIn(uint(q), y).x);
        if (ys < 0)
            continue;
        const int gq = ys - int(y);
        const int aq = q * q + gq * gq;
        while (true) {
            if (n == 0) {
                outBuf[rowBase * 4u + 2u] = float(q);
                outBuf[rowBase * 4u + 3u] = 0.0;
                n = 1;
                break;
            }
            const uint top = (rowBase + uint(n - 1)) * 4u;
            const int v = int(outBuf[top + 2u]);
            const int start = int(outBuf[top + 3u]);
            const int yv = int(readIn(uint(v), y).x);
            const int gv = yv - int(y);
            const int av = v * v + gv * gv;
            const int d = aq - av;
            const int c = 2 * (q - v);
            int fl = d / c;
            if ((d % c) < 0)
                fl -= 1;
            const bool equalAtFloor = (d - fl * c) == 0;
            const int first = (equalAtFloor && ys < yv) ? fl : (fl + 1);
            if (first <= start) {
                n -= 1;
                continue;
            }
            if (first < width) {
                const uint at = (rowBase + uint(n)) * 4u;
                outBuf[at + 2u] = float(q);
                outBuf[at + 3u] = float(first);
                n += 1;
            }
            break;
        }
    }
    int k = 0;
    for (int x = 0; x < width; ++x) {
        const uint i = rowBase + uint(x);
        if (n == 0) {
            outBuf[i * 4u] = -1.0;
            outBuf[i * 4u + 1u] = -1.0;
            continue;
        }
        while (k + 1 < n && int(outBuf[(rowBase + uint(k + 1)) * 4u + 3u]) <= x)
            k += 1;
        const int sx = int(outBuf[(rowBase + uint(k)) * 4u + 2u]);
        outBuf[i * 4u] = float(sx);
        outBuf[i * 4u + 1u] = readIn(uint(sx), y).x;
    }
}

// The straight colour of each pixel's seed, black with none, and the distance to it.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_resolve(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const float4 c = readIn(tid.x, tid.y);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (c.x >= 0.0) {
        const int sx = params.extX1 + int(c.x);
        const int sy = params.extY1 + int(c.y);
        const float a = sourceValue(sx, sy, 3u);
        v.x = straightColour(sourceValue(sx, sy, 0u), a);
        v.y = straightColour(sourceValue(sx, sy, 1u), a);
        v.z = straightColour(sourceValue(sx, sy, 2u), a);
        const int ddx = int(c.x) - int(tid.x);
        const int ddy = int(c.y) - int(tid.y);
        v.w = sqrt(float(ddx * ddx + ddy * ddy));
    }
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// The low parts of the running totals, three floats a pixel in four, after the high parts.
uint loIndex(uint x, uint y)
{
    return (params.extWidth * params.extHeight + y * params.extWidth + x) * 4u;
}

float3 readLo(uint x, uint y)
{
    const uint i = loIndex(x, y);
    return float3(inBuf[i], inBuf[i + 1u], inBuf[i + 2u]);
}

// Running totals of the colour along a line, one thread a line: rows, with the thread at y, or
// columns, with the thread at x. Each total is a high and a low part, EdgePushMath's
// CompensatedSum. The distance is carried.
void scanLine(uint line, bool alongX)
{
    const uint n = alongX ? params.extWidth : params.extHeight;
    precise float3 hi = float3(0.0, 0.0, 0.0);
    precise float3 lo = float3(0.0, 0.0, 0.0);
    precise float3 carry = float3(0.0, 0.0, 0.0);
    for (uint k = 0u; k < n; ++k) {
        const uint x = alongX ? k : line;
        const uint y = alongX ? line : k;
        const float4 c = readIn(x, y);
        const float3 v = c.xyz;
        precise float3 t = hi + v;
        precise float3 bx = t - hi;
        precise float3 tb = t - bx;
        precise float3 a1 = hi - tb;
        precise float3 a2 = v - bx;
        precise float3 e = a1 + a2;
        precise float3 l = lo + e;
        precise float3 bl = l - lo;
        precise float3 lb = l - bl;
        precise float3 b1 = lo - lb;
        precise float3 b2 = e - bl;
        precise float3 e2 = b1 + b2;
        carry = carry + e2;
        precise float3 h = t + l;
        precise float3 ht = h - t;
        precise float3 r = l - ht;
        hi = h;
        lo = r;
        precise float3 stored = lo + carry;
        writeOut(y * params.extWidth + x, float4(hi, c.w));
        const uint j = loIndex(x, y);
        outBuf[j] = stored.x;
        outBuf[j + 1u] = stored.y;
        outBuf[j + 2u] = stored.z;
        outBuf[j + 3u] = 0.0;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void edgepush_scan_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extHeight)
        return;
    scanLine(tid.x, true);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void edgepush_scan_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth)
        return;
    scanLine(tid.x, false);
}

// The mean of the values at line positions a to b of the line through (x, y), from their totals:
// the difference of the high parts plus the difference of the low parts.
float3 windowMean(uint x, uint y, bool alongX, int j, int radius)
{
    const int n = int(alongX ? params.extWidth : params.extHeight);
    const int a = max(j - radius, 0);
    const int b = min(j + radius, n - 1);
    const float3 hiUpto = alongX ? readIn(uint(b), y).xyz : readIn(x, uint(b)).xyz;
    const float3 loUpto = alongX ? readLo(uint(b), y) : readLo(x, uint(b));
    float3 hiBelow = float3(0.0, 0.0, 0.0);
    float3 loBelow = float3(0.0, 0.0, 0.0);
    if (a > 0) {
        hiBelow = alongX ? readIn(uint(a - 1), y).xyz : readIn(x, uint(a - 1)).xyz;
        loBelow = alongX ? readLo(uint(a - 1), y) : readLo(x, uint(a - 1));
    }
    precise float3 hiDiff = hiUpto - hiBelow;
    precise float3 loDiff = loUpto - loBelow;
    precise float3 sum = hiDiff + loDiff;
    return sum / float(b - a + 1);
}

// The blur at (x, y) along x or along y, from the running totals.
float4 spread(uint x, uint y, bool alongX)
{
    const int n = int(alongX ? params.extWidth : params.extHeight);
    const int j = int(alongX ? x : y);
    const float dist = readIn(x, y).w;
    const float r = min(params.seamSpread * dist, float(n));
    const int whole = int(r);
    const float fraction = r - float(whole);
    const float3 narrow = windowMean(x, y, alongX, j, whole);
    const float3 wide = windowMean(x, y, alongX, j, whole + 1);
    precise float3 kept = narrow * (1.0 - fraction);
    precise float3 added = wide * fraction;
    precise float3 v = kept + added;
    return float4(v, dist);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_spread_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    writeOut(tid.y * params.extWidth + tid.x, spread(tid.x, tid.y, true));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_spread_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    writeOut(tid.y * params.extWidth + tid.x, spread(tid.x, tid.y, false));
}

// The output rect: within the extent with kFlagFill, w * straight + (1 - w) * fill, the straight
// colour where w reaches 1 and the fill where it is 0, times the source's alpha with
// kFlagPremultiplyOutput, and the source's alpha; the source everywhere else.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_composite(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * params.dstChannels;
    const int ex = x - params.extX1;
    const int ey = y - params.extY1;
    const bool inExtent = ex >= 0 && ey >= 0 && ex < int(params.extWidth) && ey < int(params.extHeight);
    if ((params.flags & kFlagFill) == 0u || !inExtent) {
        for (uint c = 0u; c < params.dstChannels; ++c)
            outBuf[dst + c] = sourceValue(x, y, c);
        return;
    }
    const float4 fill = readIn(uint(ex), uint(ey));
    const float w = weightBuf[uint(ey) * params.extWidth + uint(ex)];
    const float a = sourceValue(x, y, 3u);
    for (uint c = 0u; c < 3u; ++c) {
        precise float v;
        if (w >= 1.0) {
            v = straightColour(sourceValue(x, y, c), a);
        } else if (w > 0.0) {
            precise float kept = w * straightColour(sourceValue(x, y, c), a);
            precise float filled = (1.0 - w) * fill[c];
            v = kept + filled;
        } else {
            v = fill[c];
        }
        precise float out = ((params.flags & kFlagPremultiplyOutput) != 0u) ? (v * a) : v;
        outBuf[dst + c] = out;
    }
    outBuf[dst + 3u] = a;
}

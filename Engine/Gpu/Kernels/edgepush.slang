// EdgePush's fill (Engine/Nodes/Filter/EdgePush.cpp), recorded by its pass list's GPU recorder over
// the whole fill extent, after EdgeFillKit's weights: the seeds, the solid pixels at the boundary
// of the solid region; the nearest seed of every pixel, by jump flooding; that seed's straight
// colour and its distance; a blur of the colour by a box whose half-width grows with that distance;
// and the composite of the fill with the source.
//
// Every buffer is tightly packed, four floats a pixel from its bottom row: a seed is held as its
// x and y within the extent, -1 for none, and a colour as red, green and blue with, from the
// resolve on, the distance to its seed in the fourth. The blur runs its rows then its columns, as
// the CPU does, each a scan of the line's running totals and then a box read from them; the arithmetic is `precise` so that no product
// and sum fuse where the CPU rounds both.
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
    // jump: the distance between the pixels a pixel looks at.
    uint step;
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

// The box of the blur has half-width kSeamSpread times the pixel's distance to its seed
// (kSeamSpread in Engine/Nodes/Filter/EdgePush.cpp).
static const float kSeamSpread = 0.25;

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

// Each pixel's own position if it is a seed, -1 otherwise.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_base(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    float4 v = float4(-1.0, -1.0, 0.0, 0.0);
    if (isSeed(int(tid.x), int(tid.y)))
        v = float4(float(tid.x), float(tid.y), 0.0, 0.0);
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// One pass of the jump flood: each pixel takes the nearest, the lowest index when equally near, of
// the seeds at itself and its eight neighbours step pixels away. The squared distance wraps in 32
// bits as the CPU's does.
[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_jump(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y >= params.extHeight)
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    const int step = int(params.step);
    bool have = false;
    int bx = -1;
    int by = -1;
    uint bd = 0u;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = x + dx * step;
            const int ny = y + dy * step;
            if (nx < 0 || ny < 0 || nx >= int(params.extWidth) || ny >= int(params.extHeight))
                continue;
            const float4 c = readIn(uint(nx), uint(ny));
            if (c.x < 0.0)
                continue;
            const int px = int(c.x);
            const int py = int(c.y);
            const uint ddx = uint(px - x);
            const uint ddy = uint(py - y);
            const uint d = ddx * ddx + ddy * ddy;
            if (!have || d < bd || (d == bd && (py < by || (py == by && px < bx)))) {
                have = true;
                bx = px;
                by = py;
                bd = d;
            }
        }
    }
    writeOut(tid.y * params.extWidth + tid.x, have ? float4(float(bx), float(by), 0.0, 0.0) : float4(-1.0, -1.0, 0.0, 0.0));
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
        const uint ddx = uint(int(c.x)) - tid.x;
        const uint ddy = uint(int(c.y)) - tid.y;
        v.w = sqrt(float(ddx * ddx + ddy * ddy));
    }
    writeOut(tid.y * params.extWidth + tid.x, v);
}

// Running totals of the colour along a line, one thread a line: rows, with the thread at y, or
// columns, with the thread at x. The distance is carried.
void scanLine(uint line, bool alongX)
{
    const uint n = alongX ? params.extWidth : params.extHeight;
    precise float3 total = float3(0.0, 0.0, 0.0);
    for (uint k = 0u; k < n; ++k) {
        const uint x = alongX ? k : line;
        const uint y = alongX ? line : k;
        const float4 c = readIn(x, y);
        total = total + c.xyz;
        writeOut(y * params.extWidth + x, float4(total, c.w));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_scan_rows(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x != 0u || tid.y >= params.extHeight)
        return;
    scanLine(tid.y, true);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void edgepush_scan_cols(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.extWidth || tid.y != 0u)
        return;
    scanLine(tid.x, false);
}

// The mean of the totals read at line positions a to b of the line through (x, y).
float3 windowMean(uint x, uint y, bool alongX, int j, int radius)
{
    const int n = int(alongX ? params.extWidth : params.extHeight);
    const int a = max(j - radius, 0);
    const int b = min(j + radius, n - 1);
    const float3 hi = alongX ? readIn(uint(b), y).xyz : readIn(x, uint(b)).xyz;
    float3 lo = float3(0.0, 0.0, 0.0);
    if (a > 0)
        lo = alongX ? readIn(uint(a - 1), y).xyz : readIn(x, uint(a - 1)).xyz;
    return (hi - lo) / float(b - a + 1);
}

// The blur at (x, y) along x or along y, from the running totals.
float4 spread(uint x, uint y, bool alongX)
{
    const int n = int(alongX ? params.extWidth : params.extHeight);
    const int j = int(alongX ? x : y);
    const float dist = readIn(x, y).w;
    const float r = min(kSeamSpread * dist, float(n));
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

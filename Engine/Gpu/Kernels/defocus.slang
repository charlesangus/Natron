import edgesample;

// Defocus's passes, after the workers of Engine/Nodes/Filter/Defocus.cpp and the gather of
// Engine/Nodes/Filter/BokehKernel.cpp. The work buffer covers the CPU's scratch rect, the domain
// of domWidth x domHeight pixels from (domX1, domY1): the boosted source, `channels` floats per
// pixel at 0; from localOffset, per channel and row, domWidth + 1 block prefixes; from
// totalOffset, per channel and row, nBlocks block totals.
//
// The CPU sums each row in a double prefix table and differences its entries, which a float
// table over a whole row cannot match: the sums would grow with the row. Here a row is cut into
// blocks of kBlock pixels, each summed from its own start, so that a run's sum is a difference of
// two prefixes within a block, or the end of one block, the totals of the blocks in between and
// the start of another. Samples that are not finite read as 0, as on the CPU.
//
// DefocusGpuParams in Engine/Nodes/Filter/Defocus.cpp mirrors DefocusParams.

// load: the source image.
StructuredBuffer<uint> srcBuf;
// The kernel's runs, four uints each: dy, dx0, length and the weight's bits. With kLens, the
// runs of every channel group's kernel in every cell of the output, the cell table from
// cellTable, two uints per kernel, by group, cell row and cell column: the index of its first run's
// first uint and its run count; and from columnMap and rowMap, the cell column of each output
// column and the cell row of each output row, when there are more than one. With kBlend as well,
// a traced lens's: eight uints per kernel, the two and its centre (x, y as float bits, loX, hiX,
// loY, hiY), the cell table holding a ring of cells around the output's; and from columnMap and
// rowMap three uints per output column and row, appendLensBlendMaps()'s.
StructuredBuffer<uint> runBuf;
RWStructuredBuffer<float> workBuf;
// gather: outWidth x outHeight pixels at (outX1, outY1), the first at dstOffset.
RWStructuredBuffer<float> outBuf;

struct DefocusParams
{
    int domX1;
    int domY1;
    uint domWidth;
    uint domHeight;
    uint channels;
    uint nBlocks;
    uint localOffset;
    uint totalOffset;
    uint runCount;
    // kBoost while the highlight boost is on, kEdgeBlackFlag when the source reads 0 past its pixels.
    uint flags;
    float threshold;
    float gain;
    float gamma;
    float rolloff;
    // load: the source pixels that exist, the first at srcOffset; empty when there are none.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    int outX1;
    int outY1;
    uint outWidth;
    uint outHeight;
    uint dstOffset;
    uint dstStride;
    uint cellTable;
    uint columnMap;
    uint rowMap;
    uint cellColumns;
    uint cellRows;
    // With kLens, two bits per channel, its group; from bit 8, the number of groups.
    uint channelGroups;
};
[[vk::push_constant]] ConstantBuffer<DefocusParams> params;

// Mirrored in Engine/Nodes/Filter/Defocus.cpp.
static const uint kBlock = 256;
static const uint kBoost = 1;
static const uint kLens = 2;
static const uint kEdgeBlackFlag = 4;
static const uint kBlend = 8;

bool isFiniteValue(float v)
{
    return !isnan(v) && !isinf(v);
}

uint localIndex(uint c, uint y, uint x)
{
    return params.localOffset + (c * params.domHeight + y) * (params.domWidth + 1) + x;
}

uint totalIndex(uint c, uint y, uint k)
{
    return params.totalOffset + (c * params.domHeight + y) * params.nBlocks + k;
}

// The highlight boost and its inverse, as BokehHighlight in Engine/Nodes/Filter/BokehKernel.h.
float boostShape(float v)
{
    const float norm = (params.threshold > 0.0) ? params.threshold : 1.0;
    const float excess = v - params.threshold;
    const float shaped = (params.gamma != 1.0) ? norm * pow(excess / norm, params.gamma) : excess;
    float added = max(shaped * params.gain - excess, 0.0);
    if (params.rolloff > 0.0 && added > 0.0)
    {
        const float room = params.rolloff - v;
        const float cap = room * (0.25 * (room / (params.rolloff - params.threshold)));
        added = (added <= cap) ? added / (1.0 + added / cap) : cap / (1.0 + cap / added);
    }
    return v + added;
}

float boostValue(float v)
{
    if (!(v > params.threshold))
        return v;
    if (params.gamma == 1.0 && params.rolloff <= 0.0)
        return params.threshold + (v - params.threshold) * params.gain;
    if (params.rolloff > 0.0 && v >= params.rolloff)
        return v;
    return boostShape(v);
}

float unboostValue(float v)
{
    if (params.gamma == 1.0 && params.rolloff <= 0.0)
        return (v > params.threshold) ? params.threshold + (v - params.threshold) / params.gain : v;
    if (!(v > params.threshold) || (params.rolloff > 0.0 && v >= params.rolloff))
        return v;
    if (!(params.rolloff > 0.0))
    {
        const float norm = (params.threshold > 0.0) ? params.threshold : 1.0;
        return min(v, params.threshold + norm * pow((v - params.threshold) / (params.gain * norm), 1.0 / params.gamma));
    }
    float lo = params.threshold;
    float hi = v;
    for (int i = 0; i < 32; ++i)
    {
        const float mid = 0.5 * (lo + hi);
        if (boostValue(mid) < v)
            lo = mid;
        else
            hi = mid;
    }
    return 0.5 * (lo + hi);
}

// boostWorker(): the source with its highlights boosted, read past the source by the edge mode.
[shader("compute")]
[numthreads(8, 8, 1)]
void defocus_load(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const uint n = params.channels;
    const uint dst = (tid.y * params.domWidth + tid.x) * n;
    const int x = params.domX1 + int(tid.x);
    const int y = params.domY1 + int(tid.y);
    int2 at;
    if (!edgePixel(int2(x, y), int4(params.srcX1, params.srcY1, params.srcX2, params.srcY2), edgeModeFromFlags(params.flags, kEdgeBlackFlag), at)) {
        for (uint c = 0; c < n && c < 4; ++c)
            workBuf[dst + c] = 0.0;
        return;
    }
    const uint src = params.srcOffset + uint(at.y - params.srcY1) * params.srcStride + uint(at.x - params.srcX1) * n;
    const bool boost = (params.flags & kBoost) != 0u;
    for (uint c = 0; c < n && c < 4; ++c) {
        const float v = asfloat(srcBuf[src + c]);
        workBuf[dst + c] = boost ? boostValue(v) : v;
    }
}

// Block tid.x of row tid.y: each pixel's prefix from the block's start, and the block's total.
// The last block also writes the prefix at domWidth, 0 when it starts a block of its own.
[shader("compute")]
[numthreads(64, 1, 1)]
void defocus_blocks(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.nBlocks || tid.y >= params.domHeight)
        return;
    const uint n = params.channels;
    const uint y = tid.y;
    const uint x0 = tid.x * kBlock;
    const uint x1 = min(x0 + kBlock, params.domWidth);
    const bool last = (tid.x == params.nBlocks - 1);
    for (uint c = 0; c < n && c < 4; ++c) {
        float sum = 0.0;
        for (uint x = x0; x < x1; ++x) {
            workBuf[localIndex(c, y, x)] = sum;
            const float v = workBuf[(y * params.domWidth + x) * n + c];
            if (isFiniteValue(v))
                sum += v;
        }
        workBuf[totalIndex(c, y, tid.x)] = sum;
        if (last)
            workBuf[localIndex(c, y, params.domWidth)] = ((params.domWidth % kBlock) == 0u) ? 0.0 : sum;
    }
}

// The sum of channel c of row y over columns [a, b), a < b.
float rangeSum(uint c, uint y, uint a, uint b)
{
    const uint ba = a / kBlock;
    const uint bb = b / kBlock;
    if (ba == bb)
        return workBuf[localIndex(c, y, b)] - workBuf[localIndex(c, y, a)];
    float sum = workBuf[totalIndex(c, y, ba)] - workBuf[localIndex(c, y, a)];
    for (uint k = ba + 1; k < bb; ++k)
        sum += workBuf[totalIndex(c, y, k)];
    return sum + workBuf[localIndex(c, y, b)];
}

// Adds to acc, for the channels of mask, the runs of count from runBuf[first] gathered at domain
// pixel (x, y).
void gatherRuns(uint first, uint count, uint mask, int x, int y, inout float acc[4])
{
    const uint n = params.channels;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    const bool stretch = (params.flags & kEdgeBlackFlag) == 0u && w > 0 && h > 0;
    for (uint r = 0; r < count; ++r) {
        const uint run = first + 4 * r;
        const int dy = int(runBuf[run]);
        const int dx0 = int(runBuf[run + 1]);
        const int length = int(runBuf[run + 2]);
        const float weight = asfloat(runBuf[run + 3]);
        int sy = y - dy;
        if (sy < 0 || sy >= h) {
            if (!stretch)
                continue;
            sy = clamp(sy, 0, h - 1);
        }
        // Pixel x sums the source over [x - dx0 - length + 1, x - dx0 + 1).
        const int start = x - dx0 - length + 1;
        const int end = x - dx0 + 1;
        const int a = clamp(start, 0, w);
        const int b = clamp(end, 0, w);
        // Under Stretch a run's part past either end of the row adds that end's pixel per column,
        // read as the block prefixes give it so that a value that is not finite counts as 0.
        const float before = (stretch && start < 0) ? float(min(end, 0) - start) : 0.0;
        const float after = (stretch && end > w) ? float(end - max(start, w)) : 0.0;
        for (uint c = 0; c < n && c < 4; ++c) {
            if ((mask & (1u << c)) == 0u)
                continue;
            if (a < b)
                acc[c] += weight * rangeSum(c, uint(sy), uint(a), uint(b));
            if (before > 0.0)
                acc[c] += weight * (before * rangeSum(c, uint(sy), 0u, 1u));
            if (after > 0.0)
                acc[c] += weight * (after * rangeSum(c, uint(sy), uint(w - 1), uint(w)));
        }
    }
}

// lround(), half away from zero.
int roundHalfAway(float v)
{
    const float r = floor(abs(v) + 0.5);
    return int(v < 0.0 ? -r : r);
}

// lensBlendGatherRow() at output pixel (ox, oy), domain pixel (x, y), for the channels of mask
// with group g's kernels: the four cells around the pixel, each moved by whole pixels to where
// the cells' centres interpolate to, weighted by the bands across the cells' edges.
void blendGatherRuns(uint g, uint mask, uint ox, uint oy, int x, int y, inout float acc[4])
{
    const uint colMap = params.columnMap + 3 * ox;
    const uint rowMap = params.rowMap + 3 * oy;
    const uint i0 = runBuf[colMap];
    const float tx = asfloat(runBuf[colMap + 1]);
    const float bx = asfloat(runBuf[colMap + 2]);
    const uint j0 = runBuf[rowMap];
    const float ty = asfloat(runBuf[rowMap + 1]);
    const float by = asfloat(runBuf[rowMap + 2]);
    uint entries[4];
    float sx = 0.0;
    float sy = 0.0;
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        entries[q] = params.cellTable + 8 * ((g * params.cellRows + j0 + b) * params.cellColumns + i0 + a);
        const float w = (a != 0u ? tx : 1.0 - tx) * (b != 0u ? ty : 1.0 - ty);
        sx += w * asfloat(runBuf[entries[q] + 2]);
        sy += w * asfloat(runBuf[entries[q] + 3]);
    }
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        const float w = (a != 0u ? bx : 1.0 - bx) * (b != 0u ? by : 1.0 - by);
        if (!(w > 0.0))
            continue;
        const uint e = entries[q];
        const int moveX = clamp(roundHalfAway(sx - asfloat(runBuf[e + 2])), int(runBuf[e + 4]), int(runBuf[e + 5]));
        const int moveY = clamp(roundHalfAway(sy - asfloat(runBuf[e + 3])), int(runBuf[e + 6]), int(runBuf[e + 7]));
        float part[4] = { 0.0, 0.0, 0.0, 0.0 };
        gatherRuns(runBuf[e], runBuf[e + 1], mask, x - moveX, y - moveY, part);
        for (uint c = 0; c < 4; ++c)
            acc[c] += w * part[c];
    }
}

// gatherWorker() and lensGatherWorker(), and unboostWorker(): every output pixel, 0 outside the
// domain; with kLens each channel gathers with its group's kernel in the output pixel's cell.
[shader("compute")]
[numthreads(8, 8, 1)]
void defocus_gather(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const int x = params.outX1 + int(tid.x) - params.domX1;
    const int y = params.outY1 + int(tid.y) - params.domY1;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    if (x < 0 || y < 0 || x >= w || y >= h) {
        for (uint c = 0; c < n && c < 4; ++c)
            outBuf[dst + c] = 0.0;
        return;
    }
    float acc[4] = { 0.0, 0.0, 0.0, 0.0 };
    if ((params.flags & kLens) != 0u) {
        const uint col = (params.cellColumns > 1u) ? runBuf[params.columnMap + tid.x] : 0u;
        const uint row = (params.cellRows > 1u) ? runBuf[params.rowMap + tid.y] : 0u;
        const uint groups = params.channelGroups >> 8;
        for (uint g = 0; g < groups; ++g) {
            uint mask = 0u;
            for (uint c = 0; c < n && c < 4; ++c) {
                if (((params.channelGroups >> (2 * c)) & 3u) == g)
                    mask |= 1u << c;
            }
            if (mask == 0u)
                continue;
            if ((params.flags & kBlend) != 0u) {
                blendGatherRuns(g, mask, tid.x, tid.y, x, y, acc);
                continue;
            }
            const uint entry = params.cellTable + 2 * ((g * params.cellRows + row) * params.cellColumns + col);
            gatherRuns(runBuf[entry], runBuf[entry + 1], mask, x, y, acc);
        }
    } else {
        gatherRuns(0, params.runCount, 15u, x, y, acc);
    }
    const bool boost = (params.flags & kBoost) != 0u;
    for (uint c = 0; c < n && c < 4; ++c) {
        const float v = acc[c];
        outBuf[dst + c] = boost ? unboostValue(v) : v;
    }
}

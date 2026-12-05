import edgesample;

// ZDefocus's passes, after the workers of Engine/Nodes/Filter/ZDefocus.cpp and the block-prefix
// gather of Kernels/defocus.slang. The work buffer covers the CPU's scratch rect, the domain of
// domWidth x domHeight pixels from (domX1, domY1):
// - at 0, the boosted source, `channels` floats per pixel;
// - from cocOffset, per pixel, its nearer slice and the weight of the next one;
// - from localOffset, per channel and row, domWidth + 1 block prefixes of the current slice's
//   layer, its weights being channel `channels`;
// - from totalOffset, per channel and row, nBlocks block totals;
// - from accOffset, per output pixel, the layers composited so far and their coverage, one per
//   channel group.
//
// metaBuf holds, as uints, the depth image's valid bounds, the depth-of-field model, the channel
// groups, the slices' circles of confusion and, from runOffset, every slice's kernel runs, four
// uints each: dy, dx0, length and the weight's bits. With kLens, runOffset is instead the slice's
// cell table, two uints per kernel by group, cell row and cell column: the index of its first
// run's first uint and its run count; the cell column of each output column and the cell row of
// each output row are from kMetaColumnMap and kMetaRowMap, when there are more than one, and
// from kMetaSharp, per slice, a bit per group whose kernel leaves its channels sharp. With kBlend
// as well, a traced lens's: eight uints per kernel, the two and its centre (x, y as float bits,
// loX, hiX, loY, hiY), the cell table holding a ring of cells around the output's, and three
// uints per output column and row in the maps, appendLensBlendMaps()'s. The model works in float where the CPU works in double, and the
// slices are laid over each other in order, so that a pixel's result depends on the rounding of
// every layer before it.
//
// ZDefocusGpuParams in Engine/Nodes/Filter/ZDefocus.cpp mirrors ZDefocusParams.

StructuredBuffer<uint> srcBuf;
StructuredBuffer<uint> depthBuf;
StructuredBuffer<uint> metaBuf;
RWStructuredBuffer<float> workBuf;
// composite and finish: outWidth x outHeight pixels at (outX1, outY1), the first at dstOffset.
RWStructuredBuffer<float> outBuf;

struct ZDefocusParams
{
    int domX1;
    int domY1;
    uint domWidth;
    uint domHeight;
    uint channels;
    uint nBlocks;
    uint cocOffset;
    uint localOffset;
    uint totalOffset;
    uint accOffset;
    uint runOffset;
    uint runCount;
    uint slice;
    uint flags;
    float threshold;
    float gain;
    float gamma;
    float rolloff;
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
    uint depthOffset;
    uint depthStride;
};
[[vk::push_constant]] ConstantBuffer<ZDefocusParams> params;

// Mirrored in Engine/Nodes/Filter/ZDefocus.cpp.
static const uint kBlock = 256;
static const uint kBoost = 1;
static const uint kSharp = 2;
static const uint kFirst = 4;
static const uint kInverseDistance = 8;
static const uint kHasDepth = 16;
static const uint kLens = 32;
static const uint kEdgeBlackFlag = 64;
static const uint kSlicesOutput = 128;
static const uint kBlend = 256;
static const uint kDepthAdjust = 512;
// Bits 16 to 23 of flags hold the depth image's component count, bits 24 to 31 the component read.
static const uint kMetaDepthX1 = 0;
static const uint kMetaDepthY1 = 1;
static const uint kMetaDepthX2 = 2;
static const uint kMetaDepthY2 = 3;
static const uint kMetaNear = 4;
static const uint kMetaFar = 5;
static const uint kMetaScale = 6;
static const uint kMetaMinDistance = 7;
static const uint kMetaMaxSize = 8;
static const uint kMetaSnapX = 9;
static const uint kMetaSnapY = 10;
static const uint kMetaSliceCount = 11;
// The largest channel's circle of confusion scale.
static const uint kMetaCocScale = 12;
// Two bits per channel, its group; from bit 8, the number of groups.
static const uint kMetaGroups = 13;
static const uint kMetaCellColumns = 14;
static const uint kMetaCellRows = 15;
static const uint kMetaColumnMap = 16;
static const uint kMetaRowMap = 17;
static const uint kMetaSharp = 18;
// The offset of a debug output's ZDefocusDepthClasses: invalid, first, the slice in focus, the
// number of steps, then their starts and their values.
static const uint kMetaClasses = 19;
// DepthOfField::nearGain() and farGain().
static const uint kMetaNearGain = 20;
static const uint kMetaFarGain = 21;
static const uint kMetaDepthGain = 22;
static const uint kMetaDepthBias = 23;
static const uint kMetaCentres = 24;
// ZDefocusCocClass.
static const uint kCocInfiniteFront = 0;
static const uint kCocFinite = 1;

bool isFiniteValue(float v)
{
    return !isnan(v) && !isinf(v);
}

float metaFloat(uint i)
{
    return asfloat(metaBuf[i]);
}

uint adjustDepthBits(uint bits)
{
    if ((params.flags & kDepthAdjust) == 0u)
        return bits;
    return asuint(asfloat(bits) * metaFloat(kMetaDepthGain) + metaFloat(kMetaDepthBias));
}

uint groupCount()
{
    return metaBuf[kMetaGroups] >> 8;
}

uint groupOf(uint c)
{
    return (metaBuf[kMetaGroups] >> (2 * c)) & 3u;
}

float inverseOf(float distance)
{
    return isinf(distance) ? 0.0 : 1.0 / distance;
}

// The bits of the raw depth at pixel (x, y), read past the depth image by the source's edge mode,
// as readChannelRow() fills it.
uint rawDepthBits(int x, int y)
{
    if ((params.flags & kHasDepth) == 0u)
        return 0u;
    const int x1 = int(metaBuf[kMetaDepthX1]);
    const int y1 = int(metaBuf[kMetaDepthY1]);
    int2 at;
    if (!edgePixel(int2(x, y), int4(x1, y1, int(metaBuf[kMetaDepthX2]), int(metaBuf[kMetaDepthY2])), edgeModeFromFlags(params.flags, kEdgeBlackFlag), at))
        return adjustDepthBits(0u);
    const uint bits = depthBuf[params.depthOffset + uint(at.y - y1) * params.depthStride + uint(at.x - x1) * ((params.flags >> 16) & 255u) + (params.flags >> 24)];
    return adjustDepthBits(bits);
}

float rawDepth(int x, int y)
{
    return asfloat(rawDepthBits(x, y));
}

// ZDefocusDepthClasses::classOf() of the table at metaBuf[kMetaClasses], on the depth's bits so
// that a device flushing denormals classifies it as the CPU does.
uint depthClass(uint bits)
{
    const uint table = metaBuf[kMetaClasses];
    if (bits == 0u || bits >= 0x7f800000u)
        return metaBuf[table];
    const uint count = metaBuf[table + 3u];
    uint value = metaBuf[table + 1u];
    for (uint i = 0; i < count && bits >= metaBuf[table + 4u + i]; ++i)
        value = metaBuf[table + 4u + count + i];
    return value;
}

// depthDistance(): the distance of a raw depth, infinite for one 0 or below or not finite.
float depthDistance(float raw)
{
    const float infinity = asfloat(0x7f800000u);
    if (!isFiniteValue(raw) || !(raw > 0.0))
        return infinity;
    const float distance = ((params.flags & kInverseDistance) != 0u) ? 1.0 / raw : raw;
    return isFiniteValue(distance) ? distance : infinity;
}

// uncappedCircleOfConfusion() at a distance where the CPU's classes find it finite, so without
// its infinite cases, which float rounding may reach at a distance the CPU does not.
float finiteCircleOfConfusion(float distance)
{
    const float nearEdge = metaFloat(kMetaNear);
    const float farEdge = metaFloat(kMetaFar);
    const float scale = metaFloat(kMetaScale);
    if (!(scale > 0.0) || isinf(scale))
        return 0.0;
    if (distance < nearEdge)
        return -(scale * (1.0 / distance - inverseOf(nearEdge)) * metaFloat(kMetaNearGain));
    if (distance > farEdge)
        return scale * (1.0 / farEdge - inverseOf(distance)) * metaFloat(kMetaFarGain);
    return 0.0;
}

// DepthOfField::uncappedCoc(): the signed circle of confusion, in canonical pixels, of a raw
// depth before Max Size.
float uncappedCircleOfConfusion(float raw)
{
    const float infinity = asfloat(0x7f800000u);
    const float distance = depthDistance(raw);
    const float nearEdge = metaFloat(kMetaNear);
    const float farEdge = metaFloat(kMetaFar);
    const float scale = metaFloat(kMetaScale);
    if (scale <= 0.0)
        return 0.0;
    if (distance < nearEdge) {
        if (!(metaFloat(kMetaNearGain) > 0.0))
            return 0.0;
        if (distance < metaFloat(kMetaMinDistance) || isinf(scale))
            return -infinity;
        return -(scale * (1.0 / distance - inverseOf(nearEdge)) * metaFloat(kMetaNearGain));
    }
    if (distance > farEdge) {
        if (!(metaFloat(kMetaFarGain) > 0.0))
            return 0.0;
        if (isinf(scale))
            return infinity;
        return scale * (1.0 / farEdge - inverseOf(distance)) * metaFloat(kMetaFarGain);
    }
    return 0.0;
}

// DepthOfField::coc(): the signed circle of confusion, in canonical pixels, of a raw depth.
float circleOfConfusion(float raw)
{
    const float maxSize = metaFloat(kMetaMaxSize);
    return clamp(uncappedCircleOfConfusion(raw), -maxSize, maxSize);
}

// ZDefocus::pixelCoc(): a kernel of the largest channel's scale that leaves the pixel unchanged is
// no blur. Past Max Size the uncapped circle is returned, which places the pixel among the capped
// slices; it is the capped one otherwise.
float pixelCircleOfConfusion(float raw)
{
    const float uncapped = uncappedCircleOfConfusion(raw);
    const float maxSize = metaFloat(kMetaMaxSize);
    const float coc = clamp(uncapped, -maxSize, maxSize);
    const float cocScale = metaFloat(kMetaCocScale);
    const float size = (cocScale == 1.0) ? abs(coc) : min(abs(coc) * cocScale, max(0.0, maxSize));
    if (!(size * metaFloat(kMetaSnapX) >= 0.5) && !(size * metaFloat(kMetaSnapY) >= 0.5))
        return 0.0;
    const float largest = 3.4028234e38;
    return clamp(uncapped, -largest, largest);
}

// The source at (x, y), read past its pixels by its edge mode.
float sourceValue(int x, int y, uint c)
{
    int2 at;
    if (!edgePixel(int2(x, y), int4(params.srcX1, params.srcY1, params.srcX2, params.srcY2), edgeModeFromFlags(params.flags, kEdgeBlackFlag), at))
        return 0.0;
    return asfloat(srcBuf[params.srcOffset + uint(at.y - params.srcY1) * params.srcStride + uint(at.x - params.srcX1) * params.channels + c]);
}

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

float boost(float v)
{
    return ((params.flags & kBoost) != 0u) ? boostValue(v) : v;
}

float unboost(float v)
{
    return ((params.flags & kBoost) != 0u) ? unboostValue(v) : v;
}

// boostWorker() and the slices of renderOp(): the boosted source, and each pixel's nearer slice
// and the weight of the next one, a tent between the two.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_load(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const uint n = params.channels;
    const uint pixel = tid.y * params.domWidth + tid.x;
    const int x = params.domX1 + int(tid.x);
    const int y = params.domY1 + int(tid.y);
    for (uint c = 0; c < n && c < 4; ++c)
        workBuf[pixel * n + c] = boost(sourceValue(x, y, c));

    const float coc = pixelCircleOfConfusion(rawDepth(x, y));
    const uint count = metaBuf[kMetaSliceCount];
    uint k = 0;
    while (k < count && metaFloat(kMetaCentres + k) <= coc)
        ++k;
    float t = 0.0;
    if (k == 0) {
        k = 0;
    } else if (k >= count) {
        k = count - 1;
    } else {
        --k;
        const float lo = metaFloat(kMetaCentres + k);
        t = (coc - lo) / (metaFloat(kMetaCentres + k + 1) - lo);
    }
    workBuf[params.cocOffset + 2 * pixel] = float(k);
    workBuf[params.cocOffset + 2 * pixel + 1] = t;
}

// The weight of params.slice at domain pixel (x, y).
float sliceWeight(uint x, uint y)
{
    const uint pixel = y * params.domWidth + x;
    const uint s = uint(workBuf[params.cocOffset + 2 * pixel]);
    const float t = workBuf[params.cocOffset + 2 * pixel + 1];
    if (s == params.slice)
        return 1.0 - t;
    if (s + 1 == params.slice)
        return t;
    return 0.0;
}

uint localIndex(uint c, uint y, uint x)
{
    return params.localOffset + (c * params.domHeight + y) * (params.domWidth + 1) + x;
}

uint totalIndex(uint c, uint y, uint k)
{
    return params.totalOffset + (c * params.domHeight + y) * params.nBlocks + k;
}

// prefixWorker(): block tid.x of row tid.y of the slice's layer, the boosted source times the
// slice's weights and, as channel `channels`, the weights. The last block also writes the
// prefix at domWidth, 0 when it starts a block of its own.
[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_blocks(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.nBlocks || tid.y >= params.domHeight)
        return;
    const uint n = params.channels;
    const uint y = tid.y;
    const uint x0 = tid.x * kBlock;
    const uint x1 = min(x0 + kBlock, params.domWidth);
    const bool last = (tid.x == params.nBlocks - 1);
    for (uint c = 0; c <= n && c <= 4; ++c) {
        float sum = 0.0;
        for (uint x = x0; x < x1; ++x) {
            workBuf[localIndex(c, y, x)] = sum;
            const float w = sliceWeight(x, y);
            const float v = (c == n) ? w : w * workBuf[(y * params.domWidth + x) * n + c];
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

// Adds to layer, for the channels of mask, channel `channels` being the weights, the runs of
// count from metaBuf[first] gathered at domain pixel (x, y).
void gatherRuns(uint first, uint count, uint mask, int x, int y, inout float layer[5])
{
    const uint n = params.channels;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    const bool stretch = (params.flags & kEdgeBlackFlag) == 0u && w > 0 && h > 0;
    for (uint r = 0; r < count; ++r) {
        const uint run = first + 4 * r;
        const int dy = int(metaBuf[run]);
        const int dx0 = int(metaBuf[run + 1]);
        const int length = int(metaBuf[run + 2]);
        const float weight = asfloat(metaBuf[run + 3]);
        int sy = y - dy;
        if (sy < 0 || sy >= h) {
            if (!stretch)
                continue;
            sy = clamp(sy, 0, h - 1);
        }
        // Pixel x sums the layer over [x - dx0 - length + 1, x - dx0 + 1).
        const int start = x - dx0 - length + 1;
        const int end = x - dx0 + 1;
        const int a = clamp(start, 0, w);
        const int b = clamp(end, 0, w);
        // Under Stretch a run's part past either end of the row adds that end's pixel per column,
        // read as the block prefixes give it so that a value that is not finite counts as 0.
        const float before = (stretch && start < 0) ? float(min(end, 0) - start) : 0.0;
        const float after = (stretch && end > w) ? float(end - max(start, w)) : 0.0;
        for (uint c = 0; c <= n && c <= 4; ++c) {
            if ((mask & (1u << c)) == 0u)
                continue;
            if (a < b)
                layer[c] += weight * rangeSum(c, uint(sy), uint(a), uint(b));
            if (before > 0.0)
                layer[c] += weight * (before * rangeSum(c, uint(sy), 0u, 1u));
            if (after > 0.0)
                layer[c] += weight * (after * rangeSum(c, uint(sy), uint(w - 1), uint(w)));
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
// with group g's kernels of the slice: the four cells around the pixel, each moved by whole pixels
// to where the cells' centres interpolate to, weighted by the bands across the cells' edges.
void blendGatherRuns(uint g, uint mask, uint ox, uint oy, int x, int y, inout float layer[5])
{
    const uint columns = metaBuf[kMetaCellColumns];
    const uint rows = metaBuf[kMetaCellRows];
    const uint colMap = metaBuf[kMetaColumnMap] + 3 * ox;
    const uint rowMap = metaBuf[kMetaRowMap] + 3 * oy;
    const uint i0 = metaBuf[colMap];
    const float tx = asfloat(metaBuf[colMap + 1]);
    const float bx = asfloat(metaBuf[colMap + 2]);
    const uint j0 = metaBuf[rowMap];
    const float ty = asfloat(metaBuf[rowMap + 1]);
    const float by = asfloat(metaBuf[rowMap + 2]);
    uint entries[4];
    float sx = 0.0;
    float sy = 0.0;
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        entries[q] = params.runOffset + 8 * ((g * rows + j0 + b) * columns + i0 + a);
        const float w = (a != 0u ? tx : 1.0 - tx) * (b != 0u ? ty : 1.0 - ty);
        sx += w * asfloat(metaBuf[entries[q] + 2]);
        sy += w * asfloat(metaBuf[entries[q] + 3]);
    }
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        const float w = (a != 0u ? bx : 1.0 - bx) * (b != 0u ? by : 1.0 - by);
        if (!(w > 0.0))
            continue;
        const uint e = entries[q];
        const int moveX = clamp(roundHalfAway(sx - asfloat(metaBuf[e + 2])), int(metaBuf[e + 4]), int(metaBuf[e + 5]));
        const int moveY = clamp(roundHalfAway(sy - asfloat(metaBuf[e + 3])), int(metaBuf[e + 6]), int(metaBuf[e + 7]));
        float part[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
        gatherRuns(metaBuf[e], metaBuf[e + 1], mask, x - moveX, y - moveY, part);
        for (uint c = 0; c < 5; ++c)
            layer[c] += w * part[c];
    }
}

// compositeWorker() and lensCompositeWorker(): the slice's defocused layer over what the slices
// behind it left, and its coverage over theirs, each channel group's on its own; with kSharp the
// layer is its weighted source, as with kLens is that of each group the slice leaves sharp.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_composite(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint groups = groupCount();
    const uint acc = params.accOffset + (tid.y * params.outWidth + tid.x) * (n + groups);
    const int x = params.outX1 + int(tid.x) - params.domX1;
    const int y = params.outY1 + int(tid.y) - params.domY1;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    float layer[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    float cover[4] = { 0.0, 0.0, 0.0, 0.0 };
    if (x >= 0 && y >= 0 && x < w && y < h) {
        const uint pixel = (uint(y) * params.domWidth + uint(x)) * n;
        if ((params.flags & kSharp) != 0u) {
            const float weight = sliceWeight(uint(x), uint(y));
            for (uint c = 0; c < n && c < 4; ++c) {
                const float v = workBuf[pixel + c];
                layer[c] = (weight > 0.0 && isfinite(v)) ? weight * v : 0.0;
            }
            for (uint g = 0; g < groups && g < 4; ++g)
                cover[g] = weight;
        } else if ((params.flags & kLens) != 0u) {
            const uint columns = metaBuf[kMetaCellColumns];
            const uint rows = metaBuf[kMetaCellRows];
            const uint col = (columns > 1u) ? metaBuf[metaBuf[kMetaColumnMap] + tid.x] : 0u;
            const uint row = (rows > 1u) ? metaBuf[metaBuf[kMetaRowMap] + tid.y] : 0u;
            const uint sharp = metaBuf[metaBuf[kMetaSharp] + params.slice];
            for (uint g = 0; g < groups && g < 4; ++g) {
                uint mask = 0u;
                for (uint c = 0; c < n && c < 4; ++c) {
                    if (groupOf(c) == g)
                        mask |= 1u << c;
                }
                if ((sharp & (1u << g)) != 0u) {
                    const float weight = sliceWeight(uint(x), uint(y));
                    for (uint c = 0; c < n && c < 4; ++c) {
                        if ((mask & (1u << c)) != 0u) {
                            const float v = workBuf[pixel + c];
                            layer[c] = (weight > 0.0 && isfinite(v)) ? weight * v : 0.0;
                        }
                    }
                    cover[g] = weight;
                    continue;
                }
                float part[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
                if ((params.flags & kBlend) != 0u) {
                    blendGatherRuns(g, mask | (1u << n), tid.x, tid.y, x, y, part);
                } else {
                    const uint entry = params.runOffset + 2 * ((g * rows + row) * columns + col);
                    gatherRuns(metaBuf[entry], metaBuf[entry + 1], mask | (1u << n), x, y, part);
                }
                for (uint c = 0; c < n && c < 4; ++c) {
                    if ((mask & (1u << c)) != 0u)
                        layer[c] = part[c];
                }
                cover[g] = part[n];
            }
        } else {
            gatherRuns(params.runOffset, params.runCount, 31u, x, y, layer);
            cover[0] = layer[n];
        }
    }
    const bool first = (params.flags & kFirst) != 0u;
    for (uint c = 0; c < n && c < 4; ++c) {
        const float behind = first ? 0.0 : workBuf[acc + c];
        workBuf[acc + c] = layer[c] + max(0.0, 1.0 - cover[groupOf(c)]) * behind;
    }
    for (uint g = 0; g < groups && g < 4; ++g) {
        const float behind = first ? 0.0 : workBuf[acc + n + g];
        workBuf[acc + n + g] = cover[g] + max(0.0, 1.0 - cover[g]) * behind;
    }
}

// finishWorker(): the composite divided by its channel group's coverage, and unboosted.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_finish(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint acc = params.accOffset + (tid.y * params.outWidth + tid.x) * (n + groupCount());
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    for (uint c = 0; c < n && c < 4; ++c) {
        const float coverage = workBuf[acc + n + groupOf(c)];
        const float v = (coverage > 0.0) ? workBuf[acc + c] / coverage : 0.0;
        outBuf[dst + c] = unboost(v);
    }
}

// focalPlaneWorker(): the source halved, its colour channels' halves lit red in front of the
// focus, green in it and blue behind it; the alpha, or a lone channel, kept.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_focal(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    const float coc = circleOfConfusion(rawDepth(x, y));
    const uint lit = (abs(coc) < 1.0) ? 1u : ((coc < 0.0) ? 0u : 2u);
    for (uint c = 0; c < n && c < 4; ++c) {
        const uint bit = (n == 1u) ? 3u : c;
        const float v = sourceValue(x, y, c);
        outBuf[dst + c] = (bit > 2u) ? v : 0.5 * v + 0.5 * ((bit == lit) ? 1.0 : 0.0);
    }
}

// debugWorker(): the Blur Radius output, or with kSlicesOutput the Slices output, in the colour
// channels; 1 in the alpha or a lone channel.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_debug(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const uint bits = rawDepthBits(params.outX1 + int(tid.x), params.outY1 + int(tid.y));
    const uint depthClassOf = depthClass(bits);
    float rgb[3] = { 1.0, 1.0, 1.0 };
    if ((params.flags & kSlicesOutput) != 0u) {
        // ZDefocus::sliceColour().
        const int d = int(depthClassOf) - int(metaBuf[metaBuf[kMetaClasses] + 2u]);
        if (d != 0) {
            const float3 hues[8] = {
                float3(1.0, 0.0, 0.0),
                float3(1.0, 0.5, 0.0),
                float3(1.0, 1.0, 0.0),
                float3(0.0, 1.0, 0.0),
                float3(0.0, 1.0, 1.0),
                float3(0.0, 0.0, 1.0),
                float3(0.5, 0.0, 1.0),
                float3(1.0, 0.0, 1.0),
            };
            const float3 hue = hues[((d % 8) + 8) % 8];
            rgb[0] = hue.x;
            rgb[1] = hue.y;
            rgb[2] = hue.z;
        }
    } else {
        // ZDefocus::blurRadius().
        const float maxValue = asfloat(0x7f7fffffu);
        const float maxSize = metaFloat(kMetaMaxSize);
        if (depthClassOf == kCocFinite) {
            const float coc = clamp(finiteCircleOfConfusion(depthDistance(asfloat(bits))), -maxValue, maxValue);
            rgb[0] = coc;
            rgb[1] = abs(coc);
            rgb[2] = min(abs(coc), maxSize);
        } else {
            rgb[0] = (depthClassOf == kCocInfiniteFront) ? -maxValue : maxValue;
            rgb[1] = maxValue;
            rgb[2] = maxSize;
        }
    }
    for (uint c = 0; c < n && c < 4; ++c) {
        const uint bit = (n == 1u) ? 3u : c;
        outBuf[dst + c] = (bit > 2u) ? 1.0 : rgb[bit];
    }
}

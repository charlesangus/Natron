import edgesample;

// ZDefocus's passes, after the workers of Engine/Nodes/Filter/ZDefocus.cpp and the block-prefix
// gather of Kernels/defocus.slang. The work buffer covers the CPU's scratch rect, the domain of
// domWidth x domHeight pixels from (domX1, domY1):
// - at 0, kTableFloats per slice: whether any pixel places a sample in it, its kOpens, kCloses and
//   kFills bits, the farthest slice of its occlusion group, and for a group's farthest slice the
//   group's nearest; then from accOffset, per output pixel, the groups composited so far and their
//   coverage, one per channel group; then with kSkipTiles the tiles of kMetaTiles. The recording
//   zeroes all of these before the first pass;
// - from kMetaSlot, the boosted source, `channels` floats per pixel;
// - from sampleOffset, per pixel, kSampleFloats: its own tent between two slices, its circle of
//   confusion, whether it is on a depth edge, and with an edge split its front and back tents and
//   their weights;
// - from kMetaColours under Unmix, per pixel, its front then its back colour, boosted and per unit
//   of their weights;
// - from kMetaFlood with Fill Behind, the jump flood's two buffers of seed indices, then from
//   kMetaFill each pixel's seed and its scale, and from kMetaBox each row's first and last pixel
//   the fill may reach, then the holes' bounds. The seed indices are uints read and written
//   through workBits, kNoSeed for none;
// - from localOffset, per channel and row, domWidth + 1 block prefixes of the current slice's
//   layer, its weights being channel `channels`;
// - from totalOffset, per channel and row, nBlocks block totals;
// - from kMetaGroupAcc, per output pixel, the sums of the open occlusion group's slices.
// Slice indices and the holes' rows and columns are held as floats, exact below 2^24.
//
// metaBuf holds, as uints, the depth image's valid bounds, the depth-of-field model, the channel
// groups, the work buffer's offsets, the slices' circles of confusion and, from runOffset, every
// slice's kernel runs, four uints each: dy, dx0, length and the weight's bits. With kLens,
// runOffset is instead the slice's grid, whose cells grow with a traced lens's blur: its held cell
// columns and rows, the indices of its column and row maps, then from kGridHeaderWords on its cell
// table, two uints per kernel by group, cell row and cell column: the index of its first run's
// first uint and its run count; the column map holds the cell column of each output column and
// the row map the cell row of each output row, read when there are more than one; and from
// kMetaSharp, per slice, a bit per group whose kernel leaves its channels sharp. With kBlend as well, a traced lens's: eight uints per kernel, the two and its
// centre (x, y as float bits, loX, hiX, loY, hiY), the cell table holding a ring of cells around
// the output's, and three uints per output column and row in the maps, appendLensBlendMaps()'s.
// The model works in float where the CPU works in double, but for the edge split's and the fill's
// thresholds, which compare exact differences, and the slices are laid over each other in order,
// so that a pixel's result depends on the rounding of every layer before it.
//
// ZDefocusGpuParams in Engine/Nodes/Filter/ZDefocus.cpp mirrors ZDefocusParams.

StructuredBuffer<uint> srcBuf;
StructuredBuffer<uint> depthBuf;
StructuredBuffer<uint> metaBuf;
RWStructuredBuffer<float> workBuf;
// composite and finish: outWidth x outHeight pixels at (outX1, outY1), the first at dstOffset.
RWStructuredBuffer<float> outBuf;
// workBuf's buffer again, for the pixel indices a float holds exactly only below 2^24.
RWStructuredBuffer<uint> workBits;

struct ZDefocusParams
{
    int domX1;
    int domY1;
    uint domWidth;
    uint domHeight;
    uint channels;
    uint nBlocks;
    uint sampleOffset;
    uint localOffset;
    uint totalOffset;
    uint accOffset;
    // The flood passes' step: its entry in metaBuf.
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
    // The composite's: the first output row of the band it gathers.
    uint dstOffset;
    // The composite's: the first output column of the band it gathers, as it writes no output
    // image and the push constants are at Vulkan's guaranteed 128 bytes.
    uint dstStride;
    uint depthOffset;
    uint depthStride;
};
[[vk::push_constant]] ConstantBuffer<ZDefocusParams> params;

// Mirrored in Engine/Nodes/Filter/ZDefocus.cpp.
static const uint kBlock = 256;
static const uint kBoost = 1;
static const uint kSharp = 2;
static const uint kInverseDistance = 8;
static const uint kHasDepth = 16;
static const uint kLens = 32;
static const uint kEdgeBlackFlag = 64;
static const uint kSlicesOutput = 128;
static const uint kBlend = 256;
static const uint kDepthAdjust = 512;
static const uint kSnap = 1024;
static const uint kUnmix = 2048;
static const uint kFill = 4096;
// The Edge Split output: the split's ends are found but not placed in slices.
static const uint kEdgeSplitOutput = 8192;
// The Defocus Error output: the layers carry only the fill's weight, in the first channel, and the
// classes at kMetaClasses are the Max Size flags.
static const uint kDefocusErrorOutput = 16384;
// The gathers skip the tiles of the domain kMetaTiles marks as reading nothing of the slice.
static const uint kSkipTiles = 32768;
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
// With kSkipTiles, the index of the tiles' header: their side, columns and rows over the domain,
// the work buffer's offsets of the slice's occupied tiles and of its needed tiles per channel
// group, then the index of each slice's reaches, four per slice, one per group: x0, x1, y0 and y1
// as ints, ZDefocusReach's. A tile holds params.slice + 1 when occupied or needed.
static const uint kMetaTiles = 14;
static const uint kGridHeaderWords = 4;
static const uint kMetaSharp = 18;
// The offset of a debug output's ZDefocusDepthClasses: invalid, first, the slice in focus, the
// number of steps, then their starts and their values.
static const uint kMetaClasses = 19;
// DepthOfField::nearGain() and farGain().
static const uint kMetaNearGain = 20;
static const uint kMetaFarGain = 21;
static const uint kMetaDepthGain = 22;
static const uint kMetaDepthBias = 23;
static const uint kMetaSlot = 24;
static const uint kMetaColours = 25;
static const uint kMetaFlood = 26;
static const uint kMetaFill = 27;
static const uint kMetaBox = 28;
static const uint kMetaGroupAcc = 29;
// Per slice k, a row of (count + 31) / 32 uints: bit j of it is whether slice j, nearer, joins the
// occlusion group k opens, groupBounds()'s test in double.
static const uint kMetaJoins = 30;
// Per slice, its signed blur radius in pixels as float bits, ZDefocusState::sliceSigned.
static const uint kMetaSigned = 31;
// The sum of the flood's jumps and its step count, then per step its jump and the sum of the jumps
// after it.
static const uint kMetaFloodSteps = 32;
static const uint kMetaCentres = 33;
// ZDefocusCocClass.
static const uint kCocInfiniteFront = 0;
static const uint kCocFinite = 1;
static const uint kTableFloats = 4;
static const uint kOpens = 1;
static const uint kCloses = 2;
static const uint kFills = 4;
static const uint kSampleFloats = 11;
static const uint kSampleSlice = 0;
static const uint kSampleFrac = 1;
static const uint kSampleCoc = 2;
static const uint kSampleEdge = 3;
static const uint kSampleSplit = 4;
// The front tent's slice and fraction, then the back one's.
static const uint kSampleFrontSlice = 5;
// The front sample's weight, then the back one's.
static const uint kSampleFrontWeight = 9;
// ZDefocusEdgeSplit's and ZDefocusFill's constants.
static const float kEdgeThreshold = 2.0;
static const float kMinShare = 0.02;
static const float kSeedWeight = 0.5;
static const float kMinHole = 1e-3;
static const uint kNoSeed = 0xffffffffu;
static const float kMinParallax = 2.0;
static const float kSlackPixels = 2.0;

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

#if defined(ZDEFOCUS_FLOAT64)
// After the slices' centres and the two parts of their rests, pixelCoc()'s model in double, two
// uints each.
static const uint kModelNear = 0;
static const uint kModelFar = 1;
static const uint kModelScale = 2;
static const uint kModelMinDistance = 3;
static const uint kModelMaxSize = 4;
static const uint kModelNearGain = 5;
static const uint kModelFarGain = 6;
static const uint kModelCocScale = 7;
static const uint kModelRadiusMaxSize = 8;
static const uint kModelScaleX = 9;
static const uint kModelScaleY = 10;
static const uint kModelAspect = 11;
static const uint kModelPixelAspect = 12;
static const uint kModelMaxRadius = 13;

double modelValue(uint i)
{
    const uint at = kMetaCentres + 3u * sliceCount() + 2u * i;
    return asdouble(metaBuf[at], metaBuf[at + 1u]);
}

// ZDefocus::pixelCoc() in double as the CPU evaluates it, so that its float circle is the CPU's.
float exactPixelCircleOfConfusion(float depth)
{
    const double infinity = asdouble(0u, 0x7ff00000u);
    const double one = 1.0;
    double distance = infinity;
    if (isFiniteValue(depth) && depth > 0.0) {
        distance = double(depth);
        if ((params.flags & kInverseDistance) != 0u) {
            precise const double inverse = one / double(depth);
            distance = isinf(inverse) ? infinity : inverse;
        }
    }
    const double nearEdge = modelValue(kModelNear);
    const double farEdge = modelValue(kModelFar);
    const double scale = modelValue(kModelScale);
    double uncapped = 0.0;
    if (!(scale <= 0.0)) {
        if (distance < nearEdge) {
            const double gain = modelValue(kModelNearGain);
            if (!(gain <= 0.0)) {
                if (distance < modelValue(kModelMinDistance) || isinf(scale)) {
                    uncapped = -infinity;
                } else {
                    precise const double nearInverse = isinf(nearEdge) ? 0.0 : one / nearEdge;
                    precise const double inverse = one / distance;
                    precise const double difference = inverse - nearInverse;
                    precise const double scaled = scale * difference;
                    precise const double value = scaled * gain;
                    uncapped = -value;
                }
            }
        } else if (distance > farEdge) {
            const double gain = modelValue(kModelFarGain);
            if (!(gain <= 0.0)) {
                if (isinf(scale)) {
                    uncapped = infinity;
                } else {
                    precise const double farInverse = one / farEdge;
                    precise const double inverse = isinf(distance) ? 0.0 : one / distance;
                    precise const double difference = farInverse - inverse;
                    precise const double scaled = scale * difference;
                    uncapped = scaled * gain;
                }
            }
        }
    }
    const double maxSize = modelValue(kModelMaxSize);
    const double coc = (uncapped < -maxSize) ? -maxSize : ((maxSize < uncapped) ? maxSize : uncapped);
    double size = abs(coc);
    const double cocScale = modelValue(kModelCocScale);
    if (cocScale != 1.0) {
        precise const double scaled = size * cocScale;
        const double radiusMaxSize = modelValue(kModelRadiusMaxSize);
        size = (scaled < radiusMaxSize) ? scaled : radiusMaxSize;
    }
    const double maxRadius = modelValue(kModelMaxRadius);
    precise const double sx = modelValue(kModelScaleX) * size;
    precise const double ax = sx * modelValue(kModelAspect);
    precise const double hx = ax / 2.0;
    precise const double wx = hx / modelValue(kModelPixelAspect);
    precise const double sy = modelValue(kModelScaleY) * size;
    precise const double hy = sy / 2.0;
    const double rx = (wx < maxRadius) ? wx : maxRadius;
    const double ry = (hy < maxRadius) ? hy : maxRadius;
    const bool blursX = !isinf(rx) && !isnan(rx) && rx >= 0.5;
    const bool blursY = !isinf(ry) && !isnan(ry) && ry >= 0.5;
    const double largest = asdouble(0xe0000000u, 0x47efffffu);
    const double result = (uncapped < -largest) ? -largest : ((largest < uncapped) ? largest : uncapped);
    return (blursX || blursY) ? float(result) : 0.0;
}
#endif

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

// The source at domain pixel (x, y), clamped to the domain as the CPU's scratch planes are read,
// unboosted; 0 past the channels.
float4 sourcePixel(int x, int y)
{
    const int cx = params.domX1 + clamp(x, 0, int(params.domWidth) - 1);
    const int cy = params.domY1 + clamp(y, 0, int(params.domHeight) - 1);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < params.channels)
            v[c] = sourceValue(cx, cy, c);
    }
    return v;
}

uint sliceCount()
{
    return metaBuf[kMetaSliceCount];
}

uint tableAt(uint k)
{
    return k * kTableFloats;
}

bool sliceUsed(uint k)
{
    return workBuf[tableAt(k)] != 0.0;
}

uint sliceBits(uint k)
{
    return uint(workBuf[tableAt(k) + 1]);
}

void setSliceBit(uint k, uint bit)
{
    workBuf[tableAt(k) + 1] = float(sliceBits(k) | bit);
}

uint sampleAt(uint pixel)
{
    return params.sampleOffset + pixel * kSampleFloats;
}

// Slice k's circle of confusion, a double on the CPU: its nearest float and the two floats of the
// rest, which hold it exactly.
float3 sliceCentre(uint k)
{
    const uint count = sliceCount();
    return float3(metaFloat(kMetaCentres + k), metaFloat(kMetaCentres + count + k), metaFloat(kMetaCentres + 2u * count + k));
}

// Whether centre c is at or below coc, compared exactly. A float on the other side of c's nearest
// float is on that side of c, which lies within half a float of it.
bool centreAtOrBelow(float3 c, float coc)
{
    return (c.x != coc) ? (c.x < coc) : (c.y <= 0.0);
}

// sum plus v, its rounding errors summed apart: a few floats summed so have the sign of their exact
// sum unless it is within about 2^-48 of the largest of them.
float2 accumulate(float2 sum, float v)
{
    const float2 d = exactDifference(sum.x, -v);
    return float2(d.x, sum.y + d.y);
}

// The place lambda of renderOp(): the slice at or below coc and the weight of the next one, a tent
// between the two, marking the slices it falls in used. The CPU rounds the double fraction to a
// float, so it reaches 1 within 2^-25 of the span below the next slice; that and the slices used
// are decided on the exact differences, the fraction itself being only a weight.
float2 placeCoc(float coc)
{
    const uint count = sliceCount();
    uint k = 0;
    while (k < count && centreAtOrBelow(sliceCentre(k), coc))
        ++k;
    float t = 0.0;
    bool low = true;
    bool high = false;
    if (k >= count) {
        k = count - 1;
    } else if (k > 0) {
        --k;
        const float3 lo = sliceCentre(k);
        const float3 hi = sliceCentre(k + 1);
        high = (lo.x != coc) ? (lo.x < coc) : (lo.y < 0.0);
        const float roundsToOne = 2.98023224e-8;
        const float2 below = exactDifference(coc, lo.x);
        const float2 above = exactDifference(hi.x, coc);
        const float2 span = exactDifference(hi.x, lo.x);
        float2 margin = exactDifference(above.x, span.x * roundsToOne);
        margin = accumulate(margin, above.y);
        margin = accumulate(margin, hi.y);
        margin = accumulate(margin, hi.z);
        margin = accumulate(margin, -span.y * roundsToOne);
        margin = accumulate(margin, -hi.y * roundsToOne);
        margin = accumulate(margin, -hi.z * roundsToOne);
        margin = accumulate(margin, lo.y * roundsToOne);
        margin = accumulate(margin, lo.z * roundsToOne);
        low = margin.x + margin.y > 0.0;
        const float width = span.x + (span.y + ((hi.y - lo.y) + (hi.z - lo.z)));
        const float offset = below.x + (below.y - (lo.y + lo.z));
        if (!high)
            t = 0.0;
        else if (!low)
            t = 1.0;
        else
            t = clamp(offset / width, 1.17549435e-38, 0.99999994);
    }
    if (low)
        workBuf[tableAt(k)] = 1.0;
    if (high && k + 1 < count)
        workBuf[tableAt(k + 1)] = 1.0;
    return float2(float(k), t);
}

// boostWorker() and the slices of renderOp(): the boosted source, each pixel's circle of
// confusion and, without an edge split, its slice.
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
    const uint slot = metaBuf[kMetaSlot] + pixel * n;
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < n)
            workBuf[slot + c] = boost(sourceValue(x, y, c));
    }
#if defined(ZDEFOCUS_FLOAT64)
    const float coc = exactPixelCircleOfConfusion(rawDepth(x, y));
#else
    const float coc = pixelCircleOfConfusion(rawDepth(x, y));
#endif
    const uint s = sampleAt(pixel);
    workBuf[s + kSampleCoc] = coc;
    workBuf[s + kSampleEdge] = 0.0;
    workBuf[s + kSampleSplit] = 0.0;
    if ((params.flags & (kSnap | kUnmix)) == 0u) {
        const float2 placed = placeCoc(coc);
        workBuf[s + kSampleSlice] = placed.x;
        workBuf[s + kSampleFrac] = placed.y;
    }
}

// The CPU's edge split compares circles of confusion in double, which a float difference of two
// circles far apart rounds. These compare the exact differences instead: a float difference and
// its rounding error, of the circles scaled by 1/8 so that one at FLT_MAX does not overflow. Two
// rounded differences that differ order as the exact ones do, rounding being monotonic.
float2 exactDifference(float a, float b)
{
    precise const float nb = -b;
    precise const float s = a + nb;
    precise const float av = s - nb;
    precise const float bv = s - av;
    precise const float e = (a - av) + (nb - bv);
    return float2(s, e);
}

bool exactLessEqual(float2 x, float2 y)
{
    return (x.x != y.x) ? (x.x < y.x) : (x.y <= y.y);
}

float2 exactAbs(float2 d)
{
    return (d.x < 0.0) ? -d : d;
}

float eighth(float v)
{
    return v * 0.125;
}

// The circle of confusion of domain pixel (x, y), clamped to the domain.
float domainCoc(int x, int y)
{
    const int cx = clamp(x, 0, int(params.domWidth) - 1);
    const int cy = clamp(y, 0, int(params.domHeight) - 1);
    return workBuf[sampleAt(uint(cy) * params.domWidth + uint(cx)) + kSampleCoc];
}

// ZDefocusEdgeSplit::range().
float2 cocRange(int x, int y)
{
    float lo = domainCoc(x, y);
    float hi = lo;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const float c = domainCoc(x + dx, y + dy);
            lo = min(lo, c);
            hi = max(hi, c);
        }
    }
    return float2(lo, hi);
}

// ZDefocusEdgeSplit::isEdge(): hi - lo past kEdgeThreshold.
bool isDepthEdge(float2 range)
{
    return !exactLessEqual(exactDifference(eighth(range.y), eighth(range.x)), float2(eighth(kEdgeThreshold), 0.0));
}

// The first pass of splitEdges(): whether each pixel is on a depth edge, and its slice, under Snap
// at the nearer end of its edge's range.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_edges(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    const uint s = sampleAt(tid.y * params.domWidth + tid.x);
    const float own = workBuf[s + kSampleCoc];
    const float2 range = cocRange(x, y);
    const bool edge = isDepthEdge(range);
    float coc = own;
    if (edge && (params.flags & kSnap) != 0u) {
        const float2 below = exactDifference(eighth(own), eighth(range.x));
        const float2 above = exactDifference(eighth(range.y), eighth(own));
        coc = exactLessEqual(below, above) ? range.x : range.y;
    }
    if ((params.flags & kEdgeSplitOutput) == 0u) {
        const float2 placed = placeCoc(coc);
        workBuf[s + kSampleSlice] = placed.x;
        workBuf[s + kSampleFrac] = placed.y;
    }
    workBuf[s + kSampleEdge] = edge ? 1.0 : 0.0;
}

// ZDefocusEdgeSplit::candidate()'s test of a neighbour's circle c against an end of the range:
// within a quarter of the range of it.
bool withinQuarter(float c, float end, float2 range)
{
    const float2 off = exactAbs(exactDifference(eighth(c), eighth(end)));
    return exactLessEqual(off * 4.0, range);
}

// unmixWorker() and the second pass of splitEdges(): each edge pixel with neighbours at both ends
// of its range placed at both, and split from the unboosted source between them, ZDefocusEdgeSplit's
// unmix() and frontColour(); its front and back colours boosted per unit of their weights.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_unmix(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight)
        return;
    const uint n = params.channels;
    const uint pixel = tid.y * params.domWidth + tid.x;
    const uint s = sampleAt(pixel);
    if (workBuf[s + kSampleEdge] == 0.0)
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    const float2 range = cocRange(x, y);
    const float2 span = exactDifference(eighth(range.y), eighth(range.x));
    uint frontMask = 0u;
    uint backMask = 0u;
    for (int pass = 0; pass < 2; ++pass) {
        const int reach = 2 - pass;
        if (frontMask == 0u || backMask == 0u) {
            frontMask = 0u;
            backMask = 0u;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int nx = x + dx;
                    const int ny = y + dy;
                    const bool inside = nx >= 0 && ny >= 0 && nx < w && ny < h;
                    if (!inside || abs(dx) > reach || abs(dy) > reach || (dx == 0 && dy == 0))
                        continue;
                    const uint q = sampleAt(uint(ny) * params.domWidth + uint(nx));
                    // Edge neighbours are themselves mixtures, which would pull both means together.
                    if (pass == 0 && workBuf[q + kSampleEdge] != 0.0)
                        continue;
                    const float c = workBuf[q + kSampleCoc];
                    const uint bit = 1u << uint((dy + 2) * 5 + (dx + 2));
                    if (withinQuarter(c, range.x, span))
                        frontMask |= bit;
                    else if (withinQuarter(range.y, c, span))
                        backMask |= bit;
                }
            }
        }
    }
    if (frontMask != 0u && backMask != 0u) {
        const bool placed = (params.flags & kEdgeSplitOutput) == 0u;
        if (placed) {
            const float2 front = placeCoc(range.x);
            const float2 back = placeCoc(range.y);
            workBuf[s + kSampleFrontSlice] = front.x;
            workBuf[s + kSampleFrontSlice + 1] = front.y;
            workBuf[s + kSampleFrontSlice + 2] = back.x;
            workBuf[s + kSampleFrontSlice + 3] = back.y;
        }

        float4 frontSum = float4(0.0, 0.0, 0.0, 0.0);
        float4 backSum = float4(0.0, 0.0, 0.0, 0.0);
        float frontCount = 0.0;
        float backCount = 0.0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const uint bit = 1u << uint((dy + 2) * 5 + (dx + 2));
                const bool inFront = (frontMask & bit) != 0u;
                if (inFront || (backMask & bit) != 0u) {
                    const float4 v = sourcePixel(x + dx, y + dy);
                    frontSum += inFront ? v : float4(0.0, 0.0, 0.0, 0.0);
                    backSum += inFront ? float4(0.0, 0.0, 0.0, 0.0) : v;
                    frontCount += inFront ? 1.0 : 0.0;
                    backCount += inFront ? 0.0 : 1.0;
                }
            }
        }
        const float4 frontMean = frontSum / frontCount;
        const float4 backMean = backSum / backCount;
        const float4 own = sourcePixel(x, y);

        bool finite = true;
        float backMagnitude = 0.0;
        float dd = 0.0;
        float num = 0.0;
        float magnitude = 1e-12;
        [ForceUnroll]
        for (uint c = 0; c < 4; ++c) {
            if (c < n) {
                finite = finite && isFiniteValue(frontMean[c]) && isFiniteValue(backMean[c]) && isFiniteValue(own[c]);
                backMagnitude = max(backMagnitude, abs(backMean[c]));
                const float d = frontMean[c] - backMean[c];
                dd += d * d;
                num += (own[c] - backMean[c]) * d;
                magnitude += frontMean[c] * frontMean[c] + backMean[c] * backMean[c];
            }
        }
        bool whole = !finite;
        bool proportional = false;
        float frontWeight = 0.0;
        float backWeight = 0.0;
        if (finite) {
            if (backMagnitude < 1e-5) {
                frontWeight = 1.0;
            } else if (dd <= 1e-4 * magnitude) {
                whole = true;
            } else {
                const float a = clamp(num / dd, 0.0, 1.0);
                if (a > 1.0 - kMinShare) {
                    frontWeight = 1.0;
                } else if (a < kMinShare) {
                    backWeight = 1.0;
                } else {
                    float backMax = 0.0;
                    float ownMax = 0.0;
                    [ForceUnroll]
                    for (uint c = 0; c < 4; ++c) {
                        if (c < n) {
                            const float b = own[c] - a * frontMean[c];
                            proportional = proportional || (b < -1e-4 * (abs(own[c]) + 1e-3));
                            backMax = max(backMax, abs(proportional ? (1.0 - a) * own[c] : b));
                            ownMax = max(ownMax, abs(own[c]));
                        }
                    }
                    frontWeight = a;
                    // Nothing left behind: the pixel is a partly covering front sample alone.
                    if (proportional || backMax > 1e-4 * ownMax)
                        backWeight = 1.0 - a;
                }
            }
        }
        workBuf[s + kSampleSplit] = whole ? 0.0 : 1.0;
        workBuf[s + kSampleFrontWeight] = frontWeight;
        workBuf[s + kSampleFrontWeight + 1] = backWeight;
        if (placed && !whole) {
            float4 frontColour = own;
            bool mixed = proportional;
            if (backWeight != 0.0) {
                if (frontWeight == 0.0) {
                    frontColour = float4(0.0, 0.0, 0.0, 0.0);
                } else {
                    [ForceUnroll]
                    for (uint c = 0; c < 4; ++c) {
                        if (c < n) {
                            frontColour[c] = frontWeight * frontMean[c];
                            mixed = mixed || (own[c] - frontColour[c] < -1e-4 * (abs(own[c]) + 1e-3));
                        }
                    }
                    if (mixed)
                        frontColour = frontWeight * own;
                }
            }
            const uint colours = metaBuf[kMetaColours] + pixel * 2 * n;
            [ForceUnroll]
            for (uint c = 0; c < 4; ++c) {
                if (c < n) {
                    const float f = (frontWeight > 0.0) ? frontColour[c] / frontWeight : 0.0;
                    const float b = (backWeight > 0.0) ? (own[c] - frontColour[c]) / backWeight : 0.0;
                    workBuf[colours + c] = boost(f);
                    workBuf[colours + n + c] = boost(b);
                }
            }
        }
    }
}

// ZDefocusState::sliceSigned.
float signedRadius(uint k)
{
    return metaFloat(metaBuf[kMetaSigned] + k);
}

// ZDefocusState::tentRadius().
float tentRadius(uint k, float frac)
{
    return (frac > 0.0 && k + 1 < sliceCount()) ? (1.0 - frac) * signedRadius(k) + frac * signedRadius(k + 1) : signedRadius(k);
}

// Whether slice j joins the occlusion group slice k opened, groupBounds()'s test.
bool joinsGroup(uint k, uint j)
{
    const uint words = (sliceCount() + 31) / 32;
    return ((metaBuf[metaBuf[kMetaJoins] + k * words + j / 32] >> (j % 32)) & 1u) != 0u;
}

// groupBounds() and setUpFill(), over the slices the placement found used: which open and close
// their occlusion group, each one's farthest slice, each group's nearest, and which groups fill
// the holes nearer ones leave, all but the nearest group.
[shader("compute")]
[numthreads(1, 1, 1)]
void zdefocus_groups(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x != 0u)
        return;
    const int count = int(sliceCount());
    int last = -1;
    int first = -1;
    for (int k = count - 1; k >= 0; --k) {
        if (!sliceUsed(uint(k)))
            continue;
        if (last >= 0 && joinsGroup(uint(first), uint(k))) {
            last = k;
            continue;
        }
        if (last >= 0)
            setSliceBit(uint(last), kCloses);
        setSliceBit(uint(k), kOpens);
        first = k;
        last = k;
    }
    if (last >= 0)
        setSliceBit(uint(last), kCloses);
    int opener = -1;
    int nearestUsed = count;
    for (int k = count - 1; k >= 0; --k) {
        if (!sliceUsed(uint(k)))
            continue;
        if ((sliceBits(uint(k)) & kOpens) != 0u)
            opener = k;
        workBuf[tableAt(uint(k)) + 2] = float(opener);
        workBuf[tableAt(uint(opener)) + 3] = float(k);
        nearestUsed = k;
    }
    for (int k = count - 1; k >= 0 && (params.flags & kFill) != 0u; --k) {
        if (sliceUsed(uint(k)) && (sliceBits(uint(k)) & kOpens) != 0u && int(workBuf[tableAt(uint(k)) + 3]) > nearestUsed)
            setSliceBit(uint(k), kFills);
    }
}

// Whether params.slice's weights and colours take the fill of its occlusion group.
bool sliceFills()
{
    if ((params.flags & kFill) == 0u)
        return false;
    const float opener = workBuf[tableAt(params.slice) + 2];
    return opener >= 0.0 && (sliceBits(uint(opener)) & kFills) != 0u;
}

// ZDefocusState::weightAt(): slice k's weight among the samples of domain pixel `pixel`.
float sampleWeight(uint pixel, uint k)
{
    const uint s = sampleAt(pixel);
    float w = 0.0;
    if (workBuf[s + kSampleSplit] != 0.0) {
        [ForceUnroll]
        for (uint side = 0; side < 2; ++side) {
            const float weight = workBuf[s + kSampleFrontWeight + side];
            const uint slice = uint(workBuf[s + kSampleFrontSlice + 2 * side]);
            const float frac = workBuf[s + kSampleFrontSlice + 2 * side + 1];
            if (weight > 0.0) {
                if (slice == k)
                    w += weight * (1.0 - frac);
                if (slice + 1 == k)
                    w += weight * frac;
            }
        }
    } else {
        const uint slice = uint(workBuf[s + kSampleSlice]);
        const float frac = workBuf[s + kSampleFrac];
        if (slice == k)
            w += 1.0 - frac;
        if (slice + 1 == k)
            w += frac;
    }
    return w;
}

// `channels` floats of workBuf from `at`, 0 past them.
float4 workColour(uint at)
{
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < params.channels)
            v[c] = workBuf[at + c];
    }
    return v;
}

// ZDefocusState::layerAt(): slice k's weight times colour among the samples of domain pixel
// `pixel`, every channel.
float4 sampleLayers(uint pixel, uint k)
{
    const uint n = params.channels;
    const uint s = sampleAt(pixel);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (workBuf[s + kSampleSplit] != 0.0) {
        [ForceUnroll]
        for (uint side = 0; side < 2; ++side) {
            const float weight = workBuf[s + kSampleFrontWeight + side];
            const uint slice = uint(workBuf[s + kSampleFrontSlice + 2 * side]);
            const float frac = workBuf[s + kSampleFrontSlice + 2 * side + 1];
            const float lower = weight * (1.0 - frac);
            const float upper = weight * frac;
            const bool adds = weight > 0.0 && ((slice == k && lower > 0.0) || (slice + 1 == k && upper > 0.0));
            if (adds) {
                const float4 colour = workColour(metaBuf[kMetaColours] + pixel * 2 * n + side * n);
                if (slice == k && lower > 0.0)
                    v += lower * colour;
                if (slice + 1 == k && upper > 0.0)
                    v += upper * colour;
            }
        }
    } else {
        const uint slice = uint(workBuf[s + kSampleSlice]);
        const float frac = workBuf[s + kSampleFrac];
        const float lower = 1.0 - frac;
        const bool adds = (slice == k && lower > 0.0) || (slice + 1 == k && frac > 0.0);
        if (adds) {
            const float4 own = workColour(metaBuf[kMetaSlot] + pixel * n);
            if (slice == k && lower > 0.0)
                v += lower * own;
            if (slice + 1 == k && frac > 0.0)
                v += frac * own;
        }
    }
    return v;
}

uint fillSeedAt(uint pixel)
{
    return metaBuf[kMetaFill] + pixel;
}

uint fillScaleAt(uint pixel)
{
    return metaBuf[kMetaFill] + params.domWidth * params.domHeight + pixel;
}

float tileMark()
{
    return float(params.slice + 1u);
}

void markTile(uint x, uint y)
{
    const uint h = metaBuf[kMetaTiles];
    const uint tile = metaBuf[h];
    workBuf[metaBuf[h + 3] + (y / tile) * metaBuf[h + 1] + x / tile] = tileMark();
}

// Whether channel group g's gather at domain pixel (x, y) may read anything of the slice.
bool tileNeeded(uint g, int x, int y)
{
    bool needed = true;
    if ((params.flags & kSkipTiles) != 0u) {
        const uint h = metaBuf[kMetaTiles];
        const uint tile = metaBuf[h];
        const uint columns = metaBuf[h + 1];
        const uint rows = metaBuf[h + 2];
        needed = workBuf[metaBuf[h + 4] + (g * rows + uint(y) / tile) * columns + uint(x) / tile] == tileMark();
    }
    return needed;
}

// ZDefocusState::weightRow(): params.slice's weight at domain pixel (x, y), its own and its fill's.
float sliceWeight(uint x, uint y)
{
    const uint pixel = y * params.domWidth + x;
    float w = sampleWeight(pixel, params.slice);
    if (sliceFills()) {
        const uint seed = workBits[fillSeedAt(pixel)];
        if (seed != kNoSeed)
            w += workBuf[fillScaleAt(pixel)] * sampleWeight(seed, params.slice);
    }
    return w;
}

// ZDefocusState::layerRow(): params.slice's weight times colour at domain pixel (x, y), every
// channel, 0 where it is not finite; for Defocus Error, the fill's weight in the red alone.
float4 sliceLayers(uint x, uint y)
{
    const uint pixel = y * params.domWidth + x;
    const bool error = (params.flags & kDefocusErrorOutput) != 0u;
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (!error)
        v = sampleLayers(pixel, params.slice);
    if (sliceFills()) {
        const uint seed = workBits[fillSeedAt(pixel)];
        if (seed != kNoSeed) {
            const float scale = workBuf[fillScaleAt(pixel)];
            if (!error)
                v += scale * sampleLayers(seed, params.slice);
            else if (params.channels > 1u)
                v.x = scale * sampleWeight(seed, params.slice);
        }
    }
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (!isFiniteValue(v[c]))
            v[c] = 0.0;
    }
    return v;
}

// ZDefocusState::groupCoverage()'s results.
struct GroupCoverage {
    float hole;
    float weight;
    float reach;
    float seedHole;
    float seedWeight;
    float radius;
};

// ZDefocusState::addTent().
void addTent(uint k, float frac, float w, uint nearest, uint farthest, inout float hole, inout float holeRadius, inout float weight)
{
    const float r = tentRadius(k, frac);
    [ForceUnroll]
    for (uint j = 0; j < 2; ++j) {
        const uint kj = k + j;
        const float wj = (j == 0u) ? w * (1.0 - frac) : w * frac;
        if (wj > 0.0 && kj <= farthest) {
            if (kj < nearest) {
                hole += wj;
                holeRadius += wj * r;
            } else {
                weight += wj;
            }
        }
    }
}

// ZDefocusState::groupCoverage() at domain pixel `pixel`, for the occlusion group params.slice
// opens.
GroupCoverage groupCoverage(uint pixel)
{
    const uint farthest = params.slice;
    const uint nearest = uint(workBuf[tableAt(farthest) + 3]);
    const uint s = sampleAt(pixel);
    const bool split = workBuf[s + kSampleSplit] != 0.0;
    const uint slice = uint(workBuf[s + kSampleSlice]);
    const float frac = workBuf[s + kSampleFrac];
    float h = 0.0;
    float hr = 0.0;
    float w = 0.0;
    if (split) {
        [ForceUnroll]
        for (uint side = 0; side < 2; ++side)
            addTent(uint(workBuf[s + kSampleFrontSlice + 2 * side]), workBuf[s + kSampleFrontSlice + 2 * side + 1], workBuf[s + kSampleFrontWeight + side], nearest, farthest, h, hr, w);
    } else {
        addTent(slice, frac, 1.0, nearest, farthest, h, hr, w);
    }
    GroupCoverage result;
    result.hole = min(1.0, h);
    result.weight = w;
    result.reach = (h > 0.0) ? hr / h : 0.0;
    float ownHole = h;
    float ownRadius = 0.0;
    float ownWeight = w;
    if (split) {
        ownHole = 0.0;
        ownWeight = 0.0;
        addTent(slice, frac, 1.0, nearest, farthest, ownHole, ownRadius, ownWeight);
    }
    result.seedHole = min(1.0, ownHole);
    // A split pixel's colours are estimates mixed across its edge, so it never seeds.
    result.seedWeight = split ? 0.0 : ownWeight;
    result.radius = tentRadius(slice, frac);
    return result;
}

// Whether the fill of the occlusion group params.slice opens runs: the slice opens a group that
// takes a fill, so with kFill.
bool fillRuns()
{
    return (params.flags & kFill) != 0u && (sliceBits(params.slice) & kFills) != 0u;
}

uint floodStep(uint field)
{
    return metaBuf[metaBuf[kMetaFloodSteps] + field];
}

uint floodBuffer(uint b)
{
    return metaBuf[kMetaFlood] + b * params.domWidth * params.domHeight;
}

uint boxAt()
{
    return metaBuf[kMetaBox] + 2 * params.domHeight;
}

// Whether domain pixel (x, y) is within margin pixels of the bounds of the group's holes.
bool nearHoles(int x, int y, int margin)
{
    const uint box = boxAt();
    const int x1 = int(workBuf[box]);
    const int y1 = int(workBuf[box + 1]);
    const int x2 = int(workBuf[box + 2]);
    const int y2 = int(workBuf[box + 3]);
    return x1 < x2 && x >= x1 - margin && x < x2 + margin && y >= y1 - margin && y < y2 + margin;
}

// fillHoleWorker()'s holes, as fillRow() takes them: per row of the domain, the first and last
// pixel whose fill amount is past kMinHole, -1 for none.
[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_holes(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domHeight || !fillRuns())
        return;
    const uint y = tid.x;
    float first = -1.0;
    float last = -1.0;
    for (uint x = 0; x < params.domWidth; ++x) {
        const GroupCoverage cover = groupCoverage(y * params.domWidth + x);
        if (min(cover.hole, 1.0 - cover.weight) > kMinHole) {
            if (first < 0.0)
                first = float(x);
            last = float(x);
        }
    }
    workBuf[metaBuf[kMetaBox] + 2 * y] = first;
    workBuf[metaBuf[kMetaBox] + 2 * y + 1] = last;
}

// The bounds of the rows' holes, x1, y1, x2 and y2, empty when there are none: the fill's passes
// run within them and the flood's reach.
[shader("compute")]
[numthreads(1, 1, 1)]
void zdefocus_box(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x != 0u || !fillRuns())
        return;
    float x1 = 0.0;
    float y1 = 0.0;
    float x2 = 0.0;
    float y2 = 0.0;
    bool any = false;
    for (uint y = 0; y < params.domHeight; ++y) {
        const float first = workBuf[metaBuf[kMetaBox] + 2 * y];
        const float last = workBuf[metaBuf[kMetaBox] + 2 * y + 1];
        if (first >= 0.0) {
            x1 = any ? min(x1, first) : first;
            x2 = any ? max(x2, last + 1.0) : last + 1.0;
            y1 = any ? y1 : float(y);
            y2 = float(y) + 1.0;
            any = true;
        }
    }
    const uint box = boxAt();
    workBuf[box] = x1;
    workBuf[box + 1] = y1;
    workBuf[box + 2] = x2;
    workBuf[box + 3] = y2;
}

// ZDefocusFill::seedRow() into the first flood buffer, within the flood's reach of the holes.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_seed(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight || !fillRuns())
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    if (!nearHoles(x, y, int(floodStep(0))))
        return;
    const uint pixel = tid.y * params.domWidth + tid.x;
    bool clear = groupCoverage(pixel).seedWeight >= kSeedWeight;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = x + dx;
            const int ny = y + dy;
            if (clear && nx >= 0 && ny >= 0 && nx < int(params.domWidth) && ny < int(params.domHeight))
                clear = !(groupCoverage(uint(ny) * params.domWidth + uint(nx)).seedHole > kMinHole);
        }
    }
    workBits[floodBuffer(0) + pixel] = clear ? pixel : kNoSeed;
}

// The square of v as a 64-bit (low, high) pair, which needs no shaderInt64.
uint2 square64(uint v)
{
    const uint lo = v & 0xffffu;
    const uint hi = v >> 16;
    const uint cross = lo * hi;
    const uint low = lo * lo;
    const uint mid = cross << 17;
    const uint sum = low + mid;
    return uint2(sum, hi * hi + (cross >> 15) + (sum < low ? 1u : 0u));
}

uint2 add64(uint2 a, uint2 b)
{
    const uint lo = a.x + b.x;
    return uint2(lo, a.y + b.y + (lo < a.x ? 1u : 0u));
}

bool less64(uint2 a, uint2 b)
{
    return a.y < b.y || (a.y == b.y && a.x < b.x);
}

// The squared distance from domain pixel (x, y) to the pixel at index seed, exact as distance2()'s
// int64 on the CPU at any domain width.
uint2 seedDistance(int x, int y, uint seed)
{
    const int dx = int(seed % params.domWidth) - x;
    const int dy = int(seed / params.domWidth) - y;
    return add64(square64(uint(abs(dx))), square64(uint(abs(dy))));
}

// ZDefocusFill::floodRow() for the flood step at params.runOffset, within the reach of the holes
// the steps after it leave.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_flood(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight || !fillRuns())
        return;
    const uint i = params.runOffset;
    const int step = int(floodStep(2 + 2 * i));
    const int x = int(tid.x);
    const int y = int(tid.y);
    if (!nearHoles(x, y, int(floodStep(3 + 2 * i))))
        return;
    const uint from = floodBuffer(i % 2);
    const uint pixel = tid.y * params.domWidth + tid.x;
    uint best = workBits[from + pixel];
    uint2 bestDistance = (best != kNoSeed) ? seedDistance(x, y, best) : uint2(0xffffffffu, 0xffffffffu);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = x + dx * step;
            const int ny = y + dy * step;
            if (nx >= 0 && ny >= 0 && nx < int(params.domWidth) && ny < int(params.domHeight)) {
                const uint seed = workBits[from + uint(ny) * params.domWidth + uint(nx)];
                if (seed != kNoSeed) {
                    const uint2 d = seedDistance(x, y, seed);
                    if (less64(d, bestDistance) || (all(d == bestDistance) && seed < best)) {
                        best = seed;
                        bestDistance = d;
                    }
                }
            }
        }
    }
    workBits[floodBuffer((i + 1) % 2) + pixel] = best;
}

// ZDefocusFill::occlusionReach().
float occlusionReach(float occluderRadius, float seedRadius)
{
    const float parallax = abs(occluderRadius - seedRadius);
    const float occluder = abs(occluderRadius);
    return (parallax >= kMinParallax) ? min(parallax, occluder + min(occluder, abs(seedRadius))) + min(occluder, kSlackPixels) : -1.0;
}

// ZDefocusFill::fillRow(): each domain pixel's seed and scale, -1 and 0 away from the holes.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_fill(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.domWidth || tid.y >= params.domHeight || !fillRuns())
        return;
    const int x = int(tid.x);
    const int y = int(tid.y);
    const uint pixel = tid.y * params.domWidth + tid.x;
    uint seed = kNoSeed;
    float scale = 0.0;
    if (nearHoles(x, y, 0)) {
        const GroupCoverage cover = groupCoverage(pixel);
        const float amount = min(cover.hole, 1.0 - cover.weight);
        const uint s = workBits[floodBuffer(floodStep(1) % 2) + pixel];
        if (amount > kMinHole && s != kNoSeed) {
            const GroupCoverage at = groupCoverage(s);
            const float limit = occlusionReach(cover.reach, at.radius);
            const uint2 d = seedDistance(x, y, s);
            if (at.weight > 0.0 && limit >= 0.0 && float(d.y) * 4294967296.0 + float(d.x) <= limit * limit) {
                seed = s;
                scale = amount / at.weight;
            }
        }
    }
    workBits[fillSeedAt(pixel)] = seed;
    workBuf[fillScaleAt(pixel)] = scale;
}

uint localIndex(uint c, uint y, uint x)
{
    return params.localOffset + (c * params.domHeight + y) * (params.domWidth + 1) + x;
}

uint totalIndex(uint c, uint y, uint k)
{
    return params.totalOffset + (c * params.domHeight + y) * params.nBlocks + k;
}

// prefixWorker(): block tid.x of row tid.y of the slice's layer, its weights times colours and,
// as channel `channels`, its weights. The last block also writes the prefix at domWidth, 0 when it
// starts a block of its own. With kSkipTiles it marks the tiles holding a value other than 0, and
// every tile of the block once a prefix is not finite: a range sum starting past that in the block
// is then not finite either, though it reads no value of its own.
[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_blocks(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.nBlocks || tid.y >= params.domHeight || !sliceUsed(params.slice))
        return;
    const uint n = params.channels;
    const uint y = tid.y;
    const uint x0 = tid.x * kBlock;
    const uint x1 = min(x0 + kBlock, params.domWidth);
    const bool skipping = (params.flags & kSkipTiles) != 0u;
    const uint tile = skipping ? metaBuf[metaBuf[kMetaTiles]] : 1u;
    uint marked = 0xffffffffu;
    bool poisoned = false;
    float4 sums = float4(0.0, 0.0, 0.0, 0.0);
    float weights = 0.0;
    for (uint x = x0; x < x1; ++x) {
        const float4 v = sliceLayers(x, y);
        const float w = sliceWeight(x, y);
        bool holds = !(w == 0.0);
        [ForceUnroll]
        for (uint c = 0; c < 4; ++c) {
            if (c < n) {
                workBuf[localIndex(c, y, x)] = sums[c];
                holds = holds || !(v[c] == 0.0);
            }
        }
        workBuf[localIndex(n, y, x)] = weights;
        sums += v;
        if (isFiniteValue(w))
            weights += w;
        poisoned = poisoned || !isFiniteValue(weights);
        [ForceUnroll]
        for (uint c = 0; c < 4; ++c) {
            if (c < n)
                poisoned = poisoned || !isFiniteValue(sums[c]);
        }
        if (skipping && holds && (x / tile != marked)) {
            markTile(x, y);
            marked = x / tile;
        }
    }
    if (skipping && poisoned && x0 < x1) {
        for (uint t = x0 / tile; t <= (x1 - 1u) / tile; ++t)
            markTile(t * tile, y);
    }
    const bool last = (tid.x == params.nBlocks - 1);
    const bool aligned = (params.domWidth % kBlock) == 0u;
    [ForceUnroll]
    for (uint c = 0; c < 5; ++c) {
        if (c <= n) {
            const float sum = (c == n) ? weights : sums[min(c, 3u)];
            workBuf[totalIndex(c, y, tid.x)] = sum;
            if (last)
                workBuf[localIndex(c, y, params.domWidth)] = aligned ? 0.0 : sum;
        }
    }
}

// The rows or columns lo .. hi of a size-pixel side a gather reads, *a .. *b: past either end it
// reads the end's under Stretch and nothing under Black.
bool readSpan(bool stretch, int lo, int hi, int size, out int a, out int b)
{
    a = stretch ? clamp(lo, 0, size - 1) : max(lo, 0);
    b = stretch ? clamp(hi, 0, size - 1) : min(hi, size - 1);
    return a <= b;
}

// ZDefocus::neededTiles(): tile (tid.x, tid.y) is needed by each channel group whose gather of the
// slice reads any tile zdefocus_blocks marked.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_needed(uint3 tid : SV_DispatchThreadID)
{
    const uint h = metaBuf[kMetaTiles];
    const uint tile = metaBuf[h];
    const uint columns = metaBuf[h + 1];
    const uint rows = metaBuf[h + 2];
    if (tid.x < columns && tid.y < rows && sliceUsed(params.slice)) {
        const uint occupied = metaBuf[h + 3];
        const uint needed = metaBuf[h + 4];
        const float mark = tileMark();
        const bool stretch = (params.flags & kEdgeBlackFlag) == 0u;
        const int w = int(params.domWidth);
        const int ht = int(params.domHeight);
        const uint groups = groupCount();
        for (uint g = 0; g < groups; ++g) {
            const uint r = metaBuf[h + 5] + 4 * (4 * params.slice + g);
            const int rx0 = int(metaBuf[r]);
            const int rx1 = int(metaBuf[r + 1]);
            const int ry0 = int(metaBuf[r + 2]);
            const int ry1 = int(metaBuf[r + 3]);
            int ya = 0;
            int yb = -1;
            int xa = 0;
            int xb = -1;
            const bool reads = rx0 <= rx1 && ry0 <= ry1
                && readSpan(stretch, int(tid.y * tile) + ry0, min(ht, int((tid.y + 1u) * tile)) - 1 + ry1, ht, ya, yb)
                && readSpan(stretch, int(tid.x * tile) + rx0, min(w, int((tid.x + 1u) * tile)) - 1 + rx1, w, xa, xb);
            bool found = false;
            if (reads) {
                for (uint ty = uint(ya) / tile; ty <= uint(yb) / tile && !found; ++ty) {
                    for (uint tx = uint(xa) / tile; tx <= uint(xb) / tile && !found; ++tx)
                        found = workBuf[occupied + ty * columns + tx] == mark;
                }
            }
            if (found)
                workBuf[needed + (g * rows + tid.y) * columns + tid.x] = mark;
        }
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

// v with component i set to x, without indexing a vector by a variable.
float4 withComponent(float4 v, uint i, float x)
{
    return float4((i == 0u) ? x : v.x, (i == 1u) ? x : v.y, (i == 2u) ? x : v.z, (i == 3u) ? x : v.w);
}

float componentOf(float4 v, uint i)
{
    return (i == 0u) ? v.x : ((i == 1u) ? v.y : ((i == 2u) ? v.z : v.w));
}

// The runs' word at `at`: workBits' when the device rounded them into the work buffer, else metaBuf's.
uint runWord(bool inWork, uint at)
{
    return inWork ? workBits[at] : metaBuf[at];
}

// Adds to colours and weight, for the channels of mask, channel `channels` being the weights, the
// runs of count from word first, of workBits when inWork and of metaBuf otherwise, gathered at
// domain pixel (x, y).
void gatherRuns(bool inWork, uint first, uint count, uint mask, int x, int y, inout float4 colours, inout float weights)
{
    const uint n = params.channels;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    const bool stretch = (params.flags & kEdgeBlackFlag) == 0u && w > 0 && h > 0;
    for (uint r = 0; r < count; ++r) {
        const uint run = first + 4 * r;
        const int dy = int(runWord(inWork, run));
        const int dx0 = int(runWord(inWork, run + 1));
        const int length = int(runWord(inWork, run + 2));
        const float weight = asfloat(runWord(inWork, run + 3));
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
            float add = 0.0;
            if ((mask & (1u << c)) != 0u) {
                if (a < b)
                    add += weight * rangeSum(c, uint(sy), uint(a), uint(b));
                if (before > 0.0)
                    add += weight * (before * rangeSum(c, uint(sy), 0u, 1u));
                if (after > 0.0)
                    add += weight * (after * rangeSum(c, uint(sy), uint(w - 1), uint(w)));
            }
            if (c == n)
                weights += add;
            else
                colours = withComponent(colours, c, componentOf(colours, c) + add);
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
void blendGatherRuns(uint g, uint mask, uint ox, uint oy, int x, int y, inout float4 colours, inout float weights)
{
    const uint columns = metaBuf[params.runOffset];
    const uint rows = metaBuf[params.runOffset + 1];
    const uint colMap = metaBuf[params.runOffset + 2] + 3 * ox;
    const uint rowMap = metaBuf[params.runOffset + 3] + 3 * oy;
    const uint i0 = metaBuf[colMap];
    const float tx = asfloat(metaBuf[colMap + 1]);
    const float bx = asfloat(metaBuf[colMap + 2]);
    const uint j0 = metaBuf[rowMap];
    const float ty = asfloat(metaBuf[rowMap + 1]);
    const float by = asfloat(metaBuf[rowMap + 2]);
    uint entries[4];
    float sx = 0.0;
    float sy = 0.0;
    [ForceUnroll]
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        entries[q] = params.runOffset + kGridHeaderWords + 8 * ((g * rows + j0 + b) * columns + i0 + a);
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
        float4 partColours = float4(0.0, 0.0, 0.0, 0.0);
        float partWeights = 0.0;
        gatherRuns(false, metaBuf[e], metaBuf[e + 1], mask, x - moveX, y - moveY, partColours, partWeights);
        colours += w * partColours;
        weights += w * partWeights;
    }
}

// The FFT gather of a traced lens's slices, a block of one cell of one channel group at a time:
// zdefocus_fft_stage lays the layer's planes past the block's output rect by what the kernel's
// piece reads, the weights then the group's channels, as BokehFftKernel::convolvePrefix() reads
// them; zdefocus_fft_kernel lays the piece of the cell's kernel, built into its slot by
// zdefocus_traced.slang, in a plane of the piece's size; zdefocus_fft.slang convolves the planes
// with it in place; then zdefocus_fft_blend adds
// each output pixel's share of the cell, moved as lensBlendGatherRow() moves it, to the slice's
// FFT sums, which zdefocus_composite reads for the groups that gather by FFT. Each entry runs over
// a batch of blocks: metaBuf[params.runCount] is its header of kFftBatchWords uints, then block z's
// record of kFftRecordWords uints, which stage and kernel take from their thread's z and the blend
// takes in order at each pixel of the rect the header gives; with kLens the
// composite's metaBuf[params.runCount] is instead the slice's mask of groups whose gathers add to
// sums, by FFT or by zdefocus_runs_blend, and the next uint the offset of those sums, laid out as
// the composite's.
static const uint kFftGroup = 0;
// The cell's column and row in the grid's held cells.
static const uint kFftCellI = 1;
static const uint kFftCellJ = 2;
// The slot of the grid's held cell (i, j) of the group is at kFftSlots + (j * columns + i) * kFftSlotStride,
// in wrapping uint arithmetic: a build of later rows alone puts kFftSlots before its first slot.
static const uint kFftSlots = 3;
static const uint kFftSlotStride = 4;
// The kernel's piece: its first tap from the kernel's centre, as ints, and its taps at
// kFftPieceWidth and kFftPieceHeight. A kernel past the largest transform is gathered piece by
// piece, each piece's blend adding its share.
static const uint kFftPieceX = 5;
static const uint kFftPieceY = 6;
// The block's output rect in domain pixels, as ints.
static const uint kFftOutX = 7;
static const uint kFftOutY = 8;
static const uint kFftOutWidth = 9;
static const uint kFftOutHeight = 10;
// The planes' row stride, the transform's width.
static const uint kFftNx = 11;
static const uint kFftPlanes = 12;
static const uint kFftPlaneStride = 13;
// The kernel piece's plane, its width in floats a row.
static const uint kFftKernel = 14;
// The output rect, from the output's origin, of the cell's blend, as the band clips it.
static const uint kFftBlendX = 15;
static const uint kFftBlendY = 16;
static const uint kFftBlendWidth = 17;
static const uint kFftBlendHeight = 18;
static const uint kFftSums = 19;
// The cell's entry in workBuf of the traced build's cell mask: a cell it does not mark with the
// slice's mark has no kernel, and no pixel of the slice reads it.
static const uint kFftMask = 20;
static const uint kFftPieceWidth = 21;
static const uint kFftPieceHeight = 22;
// The block's scratch, whose first float zdefocus_fft_kernel sets to the slice's mark while the cell
// is wanted and to 0 otherwise, so that zdefocus_fft.slang's passes skip a block of no kernel.
static const uint kFftGuard = 23;
// The batch's first block of the same cell piece, whose kernel spectrum every block of the piece
// multiplies by; zdefocus_fft_kernel sets the float after the guard to it, and lays the piece only
// for that block.
static const uint kFftKernelSlab = 24;
static const uint kFftRecordWords = 25;
// A batch's header: its blocks, then the output rect, from the output's origin, their blends cover.
static const uint kFftBatchCount = 0;
static const uint kFftBatchX = 1;
static const uint kFftBatchY = 2;
static const uint kFftBatchWidth = 3;
static const uint kFftBatchHeight = 4;
static const uint kFftBatchWords = 5;
// Mirrors ZDefocus.cpp's kGpuFftMaxSlabs.
static const uint kFftMaxSlabs = 64;

static const uint kSlotHeader = 8;

int fftInt(uint r, uint i)
{
    return int(metaBuf[r + i]);
}

bool fftCellWanted(uint r)
{
    return workBuf[metaBuf[r + kFftMask]] == float(params.slice + 1u);
}

// The record of block z of the batch whose header is at metaBuf[params.runCount].
uint fftRecord(uint z)
{
    return params.runCount + kFftBatchWords + z * kFftRecordWords;
}

// The layer channel of the block's plane p: the weights, channel `channels`, then the group's.
uint fftChannel(uint g, uint p)
{
    uint channel = params.channels;
    uint seen = 0u;
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < params.channels && groupOf(c) == g) {
            seen += 1u;
            if (seen == p)
                channel = c;
        }
    }
    return channel;
}

uint fftPlaneCount(uint g)
{
    uint planes = 1u;
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < params.channels && groupOf(c) == g)
            planes += 1u;
    }
    return planes;
}

// Thread (x, y) of the block's input, its output rect widened by what the kernel's piece reads:
// each plane's pixel of the layer, the nearest pixel's past the domain's edges under Stretch and 0
// under Black.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_fft_stage(uint3 tid : SV_DispatchThreadID)
{
    if (tid.z >= metaBuf[params.runCount + kFftBatchCount])
        return;
    const uint r = fftRecord(tid.z);
    const uint pieceWidth = metaBuf[r + kFftPieceWidth];
    const uint pieceHeight = metaBuf[r + kFftPieceHeight];
    const uint width = metaBuf[r + kFftOutWidth] + pieceWidth - 1u;
    const uint height = metaBuf[r + kFftOutHeight] + pieceHeight - 1u;
    if (tid.x >= width || tid.y >= height || !sliceUsed(params.slice) || !fftCellWanted(r))
        return;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    const bool stretch = (params.flags & kEdgeBlackFlag) == 0u && w > 0 && h > 0;
    int sx = fftInt(r, kFftOutX) - (fftInt(r, kFftPieceX) + int(pieceWidth) - 1) + int(tid.x);
    int sy = fftInt(r, kFftOutY) - (fftInt(r, kFftPieceY) + int(pieceHeight) - 1) + int(tid.y);
    const bool inside = sx >= 0 && sy >= 0 && sx < w && sy < h;
    sx = clamp(sx, 0, max(0, w - 1));
    sy = clamp(sy, 0, max(0, h - 1));
    const bool reads = inside || stretch;
    const uint g = metaBuf[r + kFftGroup];
    const uint planes = fftPlaneCount(g);
    const uint at = metaBuf[r + kFftPlanes] + tid.y * metaBuf[r + kFftNx] + tid.x;
    const uint stride = metaBuf[r + kFftPlaneStride];
    for (uint p = 0; p < 5; ++p) {
        if (p < planes)
            workBuf[at + p * stride] = reads ? rangeSum(fftChannel(g, p), uint(sy), uint(sx), uint(sx) + 1u) : 0.0;
    }
}

// Thread (x, y) of the kernel piece's plane: the weight at the piece's first tap plus (x, y) of
// the cell's slot, whose halo the build cropped within the caps, and 0 past it.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_fft_kernel(uint3 tid : SV_DispatchThreadID)
{
    if (tid.z >= metaBuf[params.runCount + kFftBatchCount])
        return;
    const uint r = fftRecord(tid.z);
    const uint kw = metaBuf[r + kFftPieceWidth];
    const bool wanted = fftCellWanted(r);
    const uint kernelSlab = metaBuf[r + kFftKernelSlab];
    if (tid.x == 0u && tid.y == 0u) {
        workBuf[metaBuf[r + kFftGuard]] = wanted ? float(params.slice + 1u) : 0.0;
        workBuf[metaBuf[r + kFftGuard] + 1u] = float(kernelSlab);
    }
    if (tid.x >= kw || tid.y >= metaBuf[r + kFftPieceHeight] || !wanted || kernelSlab != tid.z)
        return;
    const uint columns = metaBuf[params.runOffset];
    const uint slot = metaBuf[r + kFftSlots] + (metaBuf[r + kFftCellJ] * columns + metaBuf[r + kFftCellI]) * metaBuf[r + kFftSlotStride];
    const int hx = int(workBuf[slot]);
    const int hy = int(workBuf[slot + 1]);
    const int dx = fftInt(r, kFftPieceX) + int(tid.x);
    const int dy = fftInt(r, kFftPieceY) + int(tid.y);
    float v = 0.0;
    if (hx >= 0 && hy >= 0 && abs(dx) <= hx && abs(dy) <= hy)
        v = workBuf[slot + kSlotHeader + uint(dy + hy) * uint(2 * hx + 1) + uint(dx + hx)];
    workBuf[metaBuf[r + kFftKernel] + tid.y * kw + tid.x] = v;
}

// Thread (x, y) of the rect the batch's blends cover: for each block in order, blendGatherRuns()'s
// share of its cell at the output pixel, the convolved planes read where the cells' interpolated
// centres move it to, when that lies in the block, added to the slice's FFT sums. The gathers
// reading nothing of the slice add nothing, so that every cell a pixel blends was built.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_fft_blend(uint3 tid : SV_DispatchThreadID)
{
    const uint header = params.runCount;
    if (tid.x >= metaBuf[header + kFftBatchWidth] || tid.y >= metaBuf[header + kFftBatchHeight] || !sliceUsed(params.slice))
        return;
    const uint ox = metaBuf[header + kFftBatchX] + tid.x;
    const uint oy = metaBuf[header + kFftBatchY] + tid.y;
    const int x = params.outX1 + int(ox) - params.domX1;
    const int y = params.outY1 + int(oy) - params.domY1;
    const uint g = metaBuf[fftRecord(0u) + kFftGroup];
    if (ox >= params.outWidth || oy >= params.outHeight || x < 0 || y < 0 || x >= int(params.domWidth) || y >= int(params.domHeight) || !tileNeeded(g, x, y))
        return;
    const uint count = metaBuf[header + kFftBatchCount];
    const uint columns = metaBuf[params.runOffset];
    const uint colMap = metaBuf[params.runOffset + 2] + 3 * ox;
    const uint rowMap = metaBuf[params.runOffset + 3] + 3 * oy;
    const int i0 = int(metaBuf[colMap]);
    const float tx = asfloat(metaBuf[colMap + 1]);
    const float bx = asfloat(metaBuf[colMap + 2]);
    const int j0 = int(metaBuf[rowMap]);
    const float ty = asfloat(metaBuf[rowMap + 1]);
    const float by = asfloat(metaBuf[rowMap + 2]);
    const uint n = params.channels;
    const uint planes = fftPlaneCount(g);
    const uint sums = metaBuf[fftRecord(0u) + kFftSums] + (oy * params.outWidth + ox) * (n + groupCount());
    for (uint z = 0; z < kFftMaxSlabs; ++z) {
        if (z >= count)
            break;
        const uint r = fftRecord(z);
        const uint bx1 = metaBuf[r + kFftBlendX];
        const uint by1 = metaBuf[r + kFftBlendY];
        if (ox < bx1 || oy < by1 || ox - bx1 >= metaBuf[r + kFftBlendWidth] || oy - by1 >= metaBuf[r + kFftBlendHeight] || !fftCellWanted(r))
            continue;
        const int a = fftInt(r, kFftCellI) - i0;
        const int b = fftInt(r, kFftCellJ) - j0;
        const float w = (a == 1 ? bx : 1.0 - bx) * (b == 1 ? by : 1.0 - by);
        if (a < 0 || a > 1 || b < 0 || b > 1 || !(w > 0.0))
            continue;
        const uint slots = metaBuf[r + kFftSlots];
        const uint slotStride = metaBuf[r + kFftSlotStride];
        float sx = 0.0;
        float sy = 0.0;
        [ForceUnroll]
        for (uint q = 0; q < 4; ++q) {
            const uint qa = q & 1u;
            const uint qb = q >> 1;
            const uint slot = slots + ((uint(j0) + qb) * columns + uint(i0) + qa) * slotStride;
            const float qw = (qa != 0u ? tx : 1.0 - tx) * (qb != 0u ? ty : 1.0 - ty);
            sx += qw * workBuf[slot + 2];
            sy += qw * workBuf[slot + 3];
        }
        const uint own = slots + (metaBuf[r + kFftCellJ] * columns + metaBuf[r + kFftCellI]) * slotStride;
        const int moveX = clamp(roundHalfAway(sx - workBuf[own + 2]), int(workBuf[own + 4]), int(workBuf[own + 5]));
        const int moveY = clamp(roundHalfAway(sy - workBuf[own + 3]), int(workBuf[own + 6]), int(workBuf[own + 7]));
        const int u = x - moveX - fftInt(r, kFftOutX);
        const int v = y - moveY - fftInt(r, kFftOutY);
        if (u < 0 || v < 0 || u >= fftInt(r, kFftOutWidth) || v >= fftInt(r, kFftOutHeight))
            continue;
        const uint stride = metaBuf[r + kFftPlaneStride];
        const uint at = metaBuf[r + kFftPlanes] + (uint(v) + metaBuf[r + kFftPieceHeight] - 1u) * metaBuf[r + kFftNx] + uint(u) + metaBuf[r + kFftPieceWidth] - 1u;
        for (uint p = 0; p < 5; ++p) {
            if (p < planes) {
                const uint c = fftChannel(g, p);
                const uint to = sums + ((c == n) ? n + g : c);
                workBuf[to] = workBuf[to] + w * workBuf[at + p * stride];
            }
        }
    }
}

// The run gather of a traced lens's slices whose kernels the device builds and rounds itself:
// zdefocus_traced.slang builds one row band of a group's kernels into their slots,
// zdefocus_round.slang rounds each into its run slot, and zdefocus_runs_blend adds
// blendGatherRuns()'s share of the band's cells at each output pixel to the slice's sums, as
// zdefocus_fft_blend does for the FFT. metaBuf[params.runCount] is the band's record, below; the
// dispatch covers rows from params.dstOffset and columns from params.dstStride of its rect, so
// that a wide gather ends a command buffer between parts.
static const uint kRunsGroup = 0;
// The run slot of the grid's held cell (i, j) is at kRunsSlots + (j * columns + i) * kRunsStride
// of workBits, and its mask entry at kRunsMask + j * columns + i of workBuf, in wrapping uint
// arithmetic as kFftSlots.
static const uint kRunsSlots = 1;
static const uint kRunsStride = 2;
static const uint kRunsMask = 3;
// The held rows whose cells the band adds; the rows either side are built for their centres only.
static const uint kRunsRow0 = 4;
static const uint kRunsRow1 = 5;
// The output rect, from the output's origin, the band's cells' blends cover.
static const uint kRunsX = 6;
static const uint kRunsY = 7;
static const uint kRunsWidth = 8;
static const uint kRunsHeight = 9;
static const uint kRunsSums = 10;
static const uint kRunsRecordWords = 11;
// zdefocus_round.slang's count for a kernel it did not round.
static const uint kRunsNone = 0xFFFFFFFFu;

[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_runs_blend(uint3 tid : SV_DispatchThreadID)
{
    const uint r = params.runCount;
    const uint column = tid.x + params.dstStride;
    const uint row = tid.y + params.dstOffset;
    if (column >= metaBuf[r + kRunsWidth] || row >= metaBuf[r + kRunsHeight] || !sliceUsed(params.slice))
        return;
    const uint ox = metaBuf[r + kRunsX] + column;
    const uint oy = metaBuf[r + kRunsY] + row;
    const int x = params.outX1 + int(ox) - params.domX1;
    const int y = params.outY1 + int(oy) - params.domY1;
    const uint g = metaBuf[r + kRunsGroup];
    if (ox >= params.outWidth || oy >= params.outHeight || x < 0 || y < 0 || x >= int(params.domWidth) || y >= int(params.domHeight) || !tileNeeded(g, x, y))
        return;
    const uint columns = metaBuf[params.runOffset];
    const uint colMap = metaBuf[params.runOffset + 2] + 3 * ox;
    const uint rowMap = metaBuf[params.runOffset + 3] + 3 * oy;
    const uint i0 = metaBuf[colMap];
    const float tx = asfloat(metaBuf[colMap + 1]);
    const float bx = asfloat(metaBuf[colMap + 2]);
    const uint j0 = metaBuf[rowMap];
    const float ty = asfloat(metaBuf[rowMap + 1]);
    const float by = asfloat(metaBuf[rowMap + 2]);
    const uint slots = metaBuf[r + kRunsSlots];
    const uint stride = metaBuf[r + kRunsStride];
    const uint maskBase = metaBuf[r + kRunsMask];
    const uint row0 = metaBuf[r + kRunsRow0];
    const uint row1 = metaBuf[r + kRunsRow1];
    const uint n = params.channels;
    uint mask = 1u << n;
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < n && groupOf(c) == g)
            mask |= 1u << c;
    }
    float sx = 0.0;
    float sy = 0.0;
    [ForceUnroll]
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        const uint e = slots + ((j0 + b) * columns + i0 + a) * stride;
        const float w = (a != 0u ? tx : 1.0 - tx) * (b != 0u ? ty : 1.0 - ty);
        sx += w * asfloat(workBits[e + 2]);
        sy += w * asfloat(workBits[e + 3]);
    }
    // Each cell's share goes straight onto the sums, so that a pixel whose cells two bands hold
    // adds them in the order one band holding all four would.
    const uint sums = metaBuf[r + kRunsSums] + (oy * params.outWidth + ox) * (n + groupCount());
    float4 colours = float4(0.0, 0.0, 0.0, 0.0);
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < n && (mask & (1u << c)) != 0u)
            colours[c] = workBuf[sums + c];
    }
    float weights = workBuf[sums + n + g];
    for (uint q = 0; q < 4; ++q) {
        const uint a = q & 1u;
        const uint b = q >> 1;
        const uint j = j0 + b;
        const float w = (a != 0u ? bx : 1.0 - bx) * (b != 0u ? by : 1.0 - by);
        const uint e = slots + (j * columns + i0 + a) * stride;
        bool adds = j >= row0 && j < row1 && w > 0.0;
        if (adds)
            adds = workBuf[maskBase + j * columns + i0 + a] == float(params.slice + 1u) && workBits[e + 1] != kRunsNone;
        if (adds) {
            const int moveX = clamp(roundHalfAway(sx - asfloat(workBits[e + 2])), int(workBits[e + 4]), int(workBits[e + 5]));
            const int moveY = clamp(roundHalfAway(sy - asfloat(workBits[e + 3])), int(workBits[e + 6]), int(workBits[e + 7]));
            float4 partColours = float4(0.0, 0.0, 0.0, 0.0);
            float partWeights = 0.0;
            gatherRuns(true, workBits[e], workBits[e + 1], mask, x - moveX, y - moveY, partColours, partWeights);
            colours += w * partColours;
            weights += w * partWeights;
        }
    }
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < n && (mask & (1u << c)) != 0u)
            workBuf[sums + c] = colours[c];
    }
    workBuf[sums + n + g] = weights;
}

// compositeWorker() and lensCompositeWorker(): the slice's defocused layer, and its coverage,
// each channel group's on its own, added to its occlusion group; when the group closes, the group
// laid over what the groups behind it left. With kSharp the layer is its weighted colours, as with
// kLens is that of each group the slice leaves sharp. A slice no pixel falls in adds nothing. It
// runs over a band of output rows from dstOffset and columns from dstStride, so that a wide gather
// ends a command buffer between bands.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_composite(uint3 tid : SV_DispatchThreadID)
{
    const uint ox = tid.x + params.dstStride;
    const uint oy = tid.y + params.dstOffset;
    if (ox >= params.outWidth || oy >= params.outHeight || !sliceUsed(params.slice))
        return;
    const uint n = params.channels;
    const uint groups = groupCount();
    const uint outPixel = (oy * params.outWidth + ox) * (n + groups);
    const uint acc = params.accOffset + outPixel;
    const uint sum = metaBuf[kMetaGroupAcc] + outPixel;
    const int x = params.outX1 + int(ox) - params.domX1;
    const int y = params.outY1 + int(oy) - params.domY1;
    const int w = int(params.domWidth);
    const int h = int(params.domHeight);
    float4 colours = float4(0.0, 0.0, 0.0, 0.0);
    float4 cover = float4(0.0, 0.0, 0.0, 0.0);
    if (x >= 0 && y >= 0 && x < w && y < h) {
        const uint sharp = ((params.flags & kLens) != 0u) ? metaBuf[metaBuf[kMetaSharp] + params.slice] : 0u;
        float4 sharpColours = float4(0.0, 0.0, 0.0, 0.0);
        float sharpWeight = 0.0;
        if ((params.flags & kSharp) != 0u || sharp != 0u) {
            sharpColours = sliceLayers(uint(x), uint(y));
            sharpWeight = sliceWeight(uint(x), uint(y));
        }
        if ((params.flags & kSharp) != 0u) {
            colours = sharpColours;
            cover = float4(sharpWeight, sharpWeight, sharpWeight, sharpWeight);
        } else if ((params.flags & kLens) != 0u) {
            const uint columns = metaBuf[params.runOffset];
            const uint rows = metaBuf[params.runOffset + 1];
            const uint col = (columns > 1u) ? metaBuf[metaBuf[params.runOffset + 2] + ox] : 0u;
            const uint row = (rows > 1u) ? metaBuf[metaBuf[params.runOffset + 3] + oy] : 0u;
            const uint fftGroups = (params.runCount != 0u) ? metaBuf[params.runCount] : 0u;
            const uint fftSums = (params.runCount != 0u) ? metaBuf[params.runCount + 1] : 0u;
            for (uint g = 0; g < 4; ++g) {
                uint mask = 0u;
                [ForceUnroll]
                for (uint c = 0; c < 4; ++c) {
                    if (c < n && groupOf(c) == g)
                        mask |= 1u << c;
                }
                float4 partColours = float4(0.0, 0.0, 0.0, 0.0);
                float partWeights = 0.0;
                const bool blurs = g < groups && (sharp & (1u << g)) == 0u;
                // A gather reading none of the slice gives exactly the zeros it starts from.
                bool gathers = false;
                if (blurs)
                    gathers = tileNeeded(g, x, y);
                if (gathers && (fftGroups & (1u << g)) != 0u) {
                    // The blends wrote exactly the sums read here, so zeroing them leaves the
                    // region clear for the next slice that gathers by FFT.
                    const uint sums = fftSums + outPixel;
                    [ForceUnroll]
                    for (uint c = 0; c < 4; ++c) {
                        if ((mask & (1u << c)) != 0u) {
                            partColours[c] = workBuf[sums + c];
                            workBuf[sums + c] = 0.0;
                        }
                    }
                    partWeights = workBuf[sums + n + g];
                    workBuf[sums + n + g] = 0.0;
                } else if (gathers && (params.flags & kBlend) != 0u) {
                    blendGatherRuns(g, mask | (1u << n), ox, oy, x, y, partColours, partWeights);
                } else if (gathers) {
                    const uint entry = params.runOffset + kGridHeaderWords + 2 * ((g * rows + row) * columns + col);
                    gatherRuns(false, metaBuf[entry], metaBuf[entry + 1], mask | (1u << n), x, y, partColours, partWeights);
                }
                [ForceUnroll]
                for (uint c = 0; c < 4; ++c) {
                    if ((mask & (1u << c)) != 0u)
                        colours[c] = blurs ? partColours[c] : sharpColours[c];
                }
                const float groupCover = blurs ? partWeights : sharpWeight;
                if (g < groups)
                    cover = withComponent(cover, g, groupCover);
            }
        } else if (tileNeeded(0u, x, y)) {
            gatherRuns(false, params.runOffset, params.runCount, 31u, x, y, colours, cover.x);
        }
    }
    const uint bits = sliceBits(params.slice);
    const bool opens = (bits & kOpens) != 0u;
    const bool closes = (bits & kCloses) != 0u;
    // addToGroup() and layGroup(): the coverages first, which lay the colours.
    float4 alpha = cover;
    [ForceUnroll]
    for (uint g = 0; g < 4; ++g) {
        if (g < groups && !(opens && closes)) {
            alpha[g] = opens ? cover[g] : workBuf[sum + n + g] + cover[g];
            workBuf[sum + n + g] = alpha[g];
        }
    }
    [ForceUnroll]
    for (uint c = 0; c < 4; ++c) {
        if (c < n) {
            float colour = colours[c];
            if (!(opens && closes)) {
                colour = opens ? colours[c] : workBuf[sum + c] + colours[c];
                workBuf[sum + c] = colour;
            }
            if (closes)
                workBuf[acc + c] = colour + max(0.0, 1.0 - componentOf(alpha, groupOf(c))) * workBuf[acc + c];
        }
    }
    [ForceUnroll]
    for (uint g = 0; g < 4; ++g) {
        if (g < groups && closes)
            workBuf[acc + n + g] = alpha[g] + max(0.0, 1.0 - alpha[g]) * workBuf[acc + n + g];
    }
}

// finishWorker(): the composite divided by its channel group's coverage, and unboosted; for Defocus
// Error, defocusErrorRow().
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_finish(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint acc = params.accOffset + (tid.y * params.outWidth + tid.x) * (n + groupCount());
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const bool error = (params.flags & kDefocusErrorOutput) != 0u;
    const float maxSized = error ? float(depthClass(rawDepthBits(params.outX1 + int(tid.x), params.outY1 + int(tid.y)))) : 0.0;
    for (uint c = 0; c < n && c < 4; ++c) {
        const float coverage = workBuf[acc + n + groupOf(c)];
        const float v = (coverage > 0.0) ? workBuf[acc + c] / coverage : 0.0;
        // defocusErrorRow().
        const uint bit = (n == 1u) ? 3u : c;
        float shown = (bit > 2u) ? 1.0 : 0.0;
        if (bit == 0u)
            shown = min(1.0, max(0.0, v));
        else if (bit == 1u)
            shown = maxSized;
        outBuf[dst + c] = error ? shown : unboost(v);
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

// edgeSplitWorker(): the share of each pixel the edge split places at the front end of its depth
// edge in the colour channels, the front weight of an Unmix split or 1 on a pixel Snap moves to
// the front, 0 where nothing splits; 1 in the alpha or a lone channel.
[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_edge_split(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const int x = params.outX1 + int(tid.x) - params.domX1;
    const int y = params.outY1 + int(tid.y) - params.domY1;
    float front = 0.0;
    if ((params.flags & (kSnap | kUnmix)) != 0u) {
        const uint s = sampleAt(uint(y) * params.domWidth + uint(x));
        if ((params.flags & kUnmix) != 0u) {
            front = (workBuf[s + kSampleSplit] != 0.0) ? workBuf[s + kSampleFrontWeight] : 0.0;
        } else if (workBuf[s + kSampleEdge] != 0.0) {
            const float own = workBuf[s + kSampleCoc];
            const float2 range = cocRange(x, y);
            const float2 below = exactDifference(eighth(own), eighth(range.x));
            const float2 above = exactDifference(eighth(range.y), eighth(own));
            front = exactLessEqual(below, above) ? 1.0 : 0.0;
        }
    }
    for (uint c = 0; c < n && c < 4; ++c) {
        const uint bit = (n == 1u) ? 3u : c;
        outBuf[dst + c] = (bit > 2u) ? 1.0 : front;
    }
}

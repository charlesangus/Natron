import UtilityTypes;

// KernelDeepBinsParams in UtilityKernels.h mirrors this: count rays of a bounce's batch, whose pixels lie in a
// tile tileWidth pixels wide at (tileX, tileY) of a film filmWidth by filmHeight pixels, each of which keeps
// slotCount bins. continues: whether the batch's shading queued continuations in nextRays and nextPaths.
// sampleTag: one more than the index of the pixel sample the batch belongs to. mergeDistance: how far apart, in
// view depth, two fragments may lie and still share a bin.
struct DeepBinsParams
{
    uint count;
    uint bounce;
    uint continues;
    uint tileX;
    uint tileY;
    uint tileWidth;
    uint filmWidth;
    uint filmHeight;
    uint slotCount;
    uint sampleTag;
    float mergeDistance;
    uint padding;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] StructuredBuffer<float> hitSurface;
[[vk::binding(2, 0)]] StructuredBuffer<uint> hitIds;
// What the bounce's shading, lights included, gave each ray: premultiplied, scaled by what its path carries.
[[vk::binding(3, 0)]] StructuredBuffer<float4> colorOut;
// After the camera rays' bounce, each ray's path.
[[vk::binding(4, 0)]] StructuredBuffer<PathState> paths;
[[vk::binding(5, 0)]] StructuredBuffer<float> nextRays;
[[vk::binding(6, 0)]] RWStructuredBuffer<PathState> nextPaths;
// The filter weight of each pixel's sample, by the pixel's index in the tile.
[[vk::binding(7, 0)]] StructuredBuffer<float> weights;
// The frame's camera: its first three rows take a world position to view space.
[[vk::binding(8, 0)]] StructuredBuffer<float4> cameraRows;
// Per film pixel, kHeaderFloats floats then slotCount bins of kBinFloats. Counts and tags are floats too, which
// holds them exactly up to 2^24 and keeps every access an arithmetic one.
[[vk::binding(9, 0)]] RWStructuredBuffer<float> bins;
[[vk::push_constant]] ConstantBuffer<DeepBinsParams> params;

// The header: the weight of every sample of the pixel, misses included, which the bins' weights are shares of, and
// the number of bins in use, kept in front-to-back order of their mean depth.
static const uint kHeaderFloats = 2;
// A bin: the sums over its fragments of weight times depth and of weight; of weight times each premultiplied colour
// channel and times alpha; the tag of the last pixel sample to add to it and the alpha that sample has given it.
static const uint kBinFloats = 8;
static const uint kZSum = 0;
static const uint kWeightSum = 1;
static const uint kColor = 2;
static const uint kAlpha = 5;
static const uint kTag = 6;
static const uint kSampleAlpha = 7;

uint binAt(uint pixelStart, uint slot)
{
    return pixelStart + kHeaderFloats + slot * kBinFloats;
}

float meanDepth(uint at)
{
    return bins[at + kZSum] / bins[at + kWeightSum];
}

void copyBin(uint to, uint from)
{
    for (uint i = 0; i < kBinFloats; ++i)
        bins[to + i] = bins[from + i];
}

void startBin(uint at, float z, float3 color, float alpha, float weight, float tag)
{
    bins[at + kZSum] = weight * z;
    bins[at + kWeightSum] = weight;
    bins[at + kColor] = weight * color.x;
    bins[at + kColor + 1] = weight * color.y;
    bins[at + kColor + 2] = weight * color.z;
    bins[at + kAlpha] = weight * alpha;
    bins[at + kTag] = tag;
    bins[at + kSampleAlpha] = alpha;
}

/**
 * @brief Adds a fragment to a bin. Colour adds, as a merged deep sample's does. Alpha adds too, unless the bin already
 * holds a fragment of the same pixel sample, which it composites over, so that a ray's alpha is never more than one.
 **/
void mergeFragment(uint at, float z, float3 color, float alpha, float weight, float tag)
{
    float added = alpha;

    if (bins[at + kTag] == tag) {
        added = alpha * (1.0 - bins[at + kSampleAlpha]);
        bins[at + kSampleAlpha] += added;
    } else {
        bins[at + kTag] = tag;
        bins[at + kSampleAlpha] = alpha;
    }
    bins[at + kZSum] += weight * z;
    bins[at + kWeightSum] += weight;
    bins[at + kColor] += weight * color.x;
    bins[at + kColor + 1] += weight * color.y;
    bins[at + kColor + 2] += weight * color.z;
    bins[at + kAlpha] += weight * added;
}

/**
 * @brief Merges the bin at back into the one at front, nearer the camera. Where both hold the pixel sample now
 * being added, which weighs weight, its two alphas composite rather than add.
 **/
void mergeBins(uint front, uint back, float tag, float weight)
{
    const bool frontNow = bins[front + kTag] == tag;
    const bool backNow = bins[back + kTag] == tag;
    float alpha = bins[front + kAlpha] + bins[back + kAlpha];

    if (frontNow && backNow) {
        const float a = bins[front + kSampleAlpha];
        const float b = bins[back + kSampleAlpha];

        alpha -= weight * a * b;
        bins[front + kSampleAlpha] = a + b * (1.0 - a);
    } else if (backNow) {
        bins[front + kTag] = tag;
        bins[front + kSampleAlpha] = bins[back + kSampleAlpha];
    }
    bins[front + kZSum] += bins[back + kZSum];
    bins[front + kWeightSum] += bins[back + kWeightSum];
    bins[front + kColor] += bins[back + kColor];
    bins[front + kColor + 1] += bins[back + kColor + 1];
    bins[front + kColor + 2] += bins[back + kColor + 2];
    bins[front + kAlpha] = alpha;
}

/**
 * @brief Puts a fragment into a pixel's bins and returns the bin that holds it afterwards. It joins the bin nearest
 * in depth within mergeDistance; failing that it opens a bin of its own, in depth order; and when none is free the
 * two nearest bins merge, the fragment counting as a bin beside its neighbours, the front pair first when several
 * are as near.
 **/
uint insertFragment(uint pixelStart, float z, float3 color, float alpha, float weight, float tag)
{
    const uint slots = params.slotCount;
    uint used = uint(bins[pixelStart + 1]);
    uint nearest = used;
    float nearestGap = 0.0;
    uint place = used;

    for (uint i = 0; i < used; ++i) {
        const float mean = meanDepth(binAt(pixelStart, i));
        const float gap = abs(mean - z);

        if (gap <= params.mergeDistance && (nearest == used || gap < nearestGap)) {
            nearest = i;
            nearestGap = gap;
        }
        if (place == used && mean > z)
            place = i;
    }
    if (nearest < used) {
        mergeFragment(binAt(pixelStart, nearest), z, color, alpha, weight, tag);

        return nearest;
    }

    if (used == slots) {
        // The gap between the neighbours the fragment would part is not one any more; it makes two of its own.
        const float unset = 3.0e38;
        float closest = unset;
        uint kind = 0;
        uint at = 0;

        for (uint i = 0; i + 1 < used; ++i) {
            if (i + 1 == place)
                continue;

            const float gap = meanDepth(binAt(pixelStart, i + 1)) - meanDepth(binAt(pixelStart, i));

            if (gap < closest) {
                closest = gap;
                kind = 0;
                at = i;
            }
        }
        if (place > 0 && z - meanDepth(binAt(pixelStart, place - 1)) < closest) {
            closest = z - meanDepth(binAt(pixelStart, place - 1));
            kind = 1;
            at = place - 1;
        }
        if (place < used && meanDepth(binAt(pixelStart, place)) - z < closest) {
            closest = meanDepth(binAt(pixelStart, place)) - z;
            kind = 1;
            at = place;
        }
        if (kind == 1) {
            mergeFragment(binAt(pixelStart, at), z, color, alpha, weight, tag);

            return at;
        }

        mergeBins(binAt(pixelStart, at), binAt(pixelStart, at + 1), tag, weight);
        for (uint i = at + 1; i + 1 < used; ++i)
            copyBin(binAt(pixelStart, i), binAt(pixelStart, i + 1));
        --used;
        if (place > at + 1)
            --place;
    }

    for (uint i = used; i > place; --i)
        copyBin(binAt(pixelStart, i), binAt(pixelStart, i - 1));
    startBin(binAt(pixelStart, place), z, color, alpha, weight, tag);
    bins[pixelStart + 1] = float(used + 1);

    return place;
}

// Adds a ray's further light to the bin of the fragment its path ended in. Light does not cover more of the pixel.
void addToBin(uint at, float3 value, float weight)
{
    bins[at + kColor] += weight * value.x;
    bins[at + kColor + 1] += weight * value.y;
    bins[at + kColor + 2] += weight * value.z;
}

/**
 * @brief Records what a bounce's rays found, on the camera's pixels: a fragment, at the view depth of a ray's hit,
 * for every ray still running along its pixel's camera ray, which ShadeSurface chained through the hit or ended at
 * it. A ray that ended is the last fragment of its pixel for the sample, and what the paths that follow it
 * bounce off it adds to its bin as it is found. A ray's own hit adds nothing when it shows nothing, and a ray that
 * missed no fragment.
 **/
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityDeepBins(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count || params.tileWidth == 0)
        return;

    PathState path;

    if (params.bounce == 0) {
        path.throughput = float4(1.0);
        path.counters = uint4(id.x, 0, 0, 0);
    } else {
        path = paths[id.x];
    }

    const uint index = path.counters.x;
    const uint x = params.tileX + index % params.tileWidth;
    const uint y = params.tileY + index / params.tileWidth;

    if (x >= params.filmWidth || y >= params.filmHeight)
        return;

    const float weight = weights[index];

    // A negative lobe of the filter would take light from fragments it never added to, so it counts for none.
    if (!(weight > 0.0))
        return;

    const uint pixelStart = (y * params.filmWidth + x) * (kHeaderFloats + params.slotCount * kBinFloats);
    float4 color = colorOut[id.x];

    if (params.bounce == 0)
        bins[pixelStart] += weight;
    if (any(isnan(color)) || any(isinf(color)))
        color = float4(0.0);

    const uint ended = path.counters.y >> kDeepSlotShift;

    if (ended != 0) {
        if (ended - 1 < uint(bins[pixelStart + 1]))
            addToBin(binAt(pixelStart, ended - 1), color.xyz, weight);
        return;
    }
    if (hitIds[kHitGeometry * params.count + id.x] == kNoHit)
        return;

    const bool live = params.continues != 0 && nextRays[kRayTMax * params.count + id.x] >= 0.0;
    const bool chained = live && (nextPaths[id.x].counters.y & kDeepChainBit) != 0;

    if (chained)
        nextPaths[id.x].counters.y &= ~kDeepChainBit;
    if (chained && color.w == 0.0 && all(color.xyz == float3(0.0)))
        return;

    const float3 origin = float3(rays[kRayOriginX * params.count + id.x], rays[kRayOriginY * params.count + id.x], rays[kRayOriginZ * params.count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * params.count + id.x], rays[kRayDirectionY * params.count + id.x], rays[kRayDirectionZ * params.count + id.x]);
    const float4 hit = float4(origin + hitSurface[kHitT * params.count + id.x] * direction, 1.0);
    const float z = -dot(cameraRows[2], hit);

    if (isnan(z) || isinf(z))
        return;

    const uint slot = insertFragment(pixelStart, z, color.xyz, color.w, weight, float(params.sampleTag));

    if (live && !chained)
        nextPaths[id.x].counters.y |= (slot + 1) << kDeepSlotShift;
}

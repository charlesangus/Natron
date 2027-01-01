import UtilityTypes;
import AovData;

// KernelDeepBinsParams in UtilityKernels.h mirrors this: count rays of a bounce's batch, whose pixels lie in a
// tile tileWidth pixels wide at (tileX, tileY) of a film filmWidth by filmHeight pixels, each of which keeps
// slotCount bins of binBase() + binAovFloats floats. continues: whether the batch's shading queued continuations in nextRays and nextPaths.
// sampleTag: one more than the index of the pixel sample the batch belongs to. mergeDistance: how far apart, in
// view depth, two fragments may lie and still share a bin. aovs, lightGroups, ids, aovRays: what ShadeSurface's
// aovOut holds for each of aovRays camera rays, in its layout. binAovs: the AOVs a bin carries, binAovFloats
// floats after its binBase(), laid out as aovStart() does for one ray with binAovs as the mask, then three floats
// per light group. closestAovs: the bits of those whose value a merged bin takes from its heavier contributor.
// accumulate: nonzero for a batch whose slots are its pixels, where colorTotal holds each pixel's colour and a
// later bounce's colorOut is added to it here. colorFloats: 3, or 0 when the bins keep no colour (opacity only).
// spanFloats: 2 when each bin keeps the view depths its volume fragments span, else 0. segments: for
// utilityDeepVolumeSegments, the records each ray has.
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
    uint aovs;
    uint lightGroups;
    uint ids;
    uint aovRays;
    uint binAovs;
    uint closestAovs;
    uint binAovFloats;
    uint accumulate;
    uint colorFloats;
    uint spanFloats;
    uint segments;
    uint padding0;
    uint padding1;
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
// Per film pixel, kHeaderFloats floats then slotCount bins of binFloats(). Counts and tags are floats too, which
// holds them exactly up to 2^24 and keeps every access an arithmetic one.
[[vk::binding(9, 0)]] RWStructuredBuffer<float> bins;
// The AOVs of the camera ray at each pixel of the tile: the hit the bounce shaded, and what each bounce added to the
// lighting AOVs and the light groups, which this kernel takes into the bins and clears.
[[vk::binding(10, 0)]] RWStructuredBuffer<float> aovOut;
// What every bounce so far gave each pixel, read and written only when params.accumulate is set.
[[vk::binding(11, 0)]] RWStructuredBuffer<float4> colorTotal;
[[vk::push_constant]] ConstantBuffer<DeepBinsParams> params;

// The header: the weight of every sample of the pixel, misses included, which the bins' weights are shares of; the
// number of bins in use, kept in front-to-back order of their mean depth; and the transmittance, through the
// fragments of the pixel's current sample, in front of the latest of them.
static const uint kHeaderFloats = 3;
static const uint kHeaderShown = 2;
// A bin: the sums over its fragments of weight times depth, of weight, and of weight times the alpha the fragment
// shows (its alpha times the transmittance of its sample's fragments in front of it); the tag of the last pixel
// sample to add to it and the alpha that sample's own fragments in it have, composited over one another; then weight
// times each premultiplied colour channel as shown, which an opacity-only frame leaves out (colorFloats is 0). Then
// the AOVs: a weighted sum as shown for every one that is not in closestAovs, premultiplied by the fragment's alpha
// unless it is a lighting AOV, which comes premultiplied like the colour; for those in closestAovs the value of the
// fragment that showed most in the bin. Every sum is a share of the pixel, so bins add, whichever fragments they
// hold, and the shares of all the bins add up to the pixel's flat colour. With spanFloats, the colour is followed by
// the nearest front and farthest back of the volume fragments in the bin, both 0 while it holds none.
static const uint kBaseFloats = 5;
static const uint kZSum = 0;
static const uint kWeightSum = 1;
static const uint kAlpha = 2;
static const uint kTag = 3;
static const uint kSampleAlpha = 4;
static const uint kColor = 5;

uint spanAt()
{
    return kBaseFloats + params.colorFloats;
}

uint binBase()
{
    return kBaseFloats + params.colorFloats + params.spanFloats;
}

bool hasSpan(uint at)
{
    return bins[at + spanAt() + 1] > bins[at + spanAt()];
}

void widenSpan(uint at, float front, float back)
{
    if (params.spanFloats == 0 || !(back > front))
        return;
    if (hasSpan(at)) {
        bins[at + spanAt()] = min(bins[at + spanAt()], front);
        bins[at + spanAt() + 1] = max(bins[at + spanAt() + 1], back);
    } else {
        bins[at + spanAt()] = front;
        bins[at + spanAt() + 1] = back;
    }
}

uint binFloats()
{
    return binBase() + params.binAovFloats;
}

uint binAt(uint pixelStart, uint slot)
{
    return pixelStart + kHeaderFloats + slot * binFloats();
}

float meanDepth(uint at)
{
    return bins[at + kZSum] / bins[at + kWeightSum];
}

void copyBin(uint to, uint from)
{
    for (uint i = 0; i < binFloats(); ++i)
        bins[to + i] = bins[from + i];
}

void setColour(uint at, float3 value)
{
    if (params.colorFloats == 0)
        return;
    bins[at + kColor] = value.x;
    bins[at + kColor + 1] = value.y;
    bins[at + kColor + 2] = value.z;
}

void addColour(uint at, float3 value, float scale)
{
    if (params.colorFloats == 0)
        return;
    bins[at + kColor] += scale * value.x;
    bins[at + kColor + 1] += scale * value.y;
    bins[at + kColor + 2] += scale * value.z;
}

// Where in aovOut the floats of a bin AOV of the camera ray at pixel are.
uint sourceOf(uint aov, uint pixel)
{
    const uint idStart = lightGroupStart(params.aovs, params.lightGroups, params.aovRays);

    if (aov == kAovPrimId)
        return idStart + pixel;
    if (aov == kAovInstanceId)
        return idStart + params.aovRays + pixel;

    return aovStart(params.aovs, aov, params.aovRays) + aovComponents(aov) * pixel;
}

uint lightGroupSource(uint group, uint pixel)
{
    return lightGroupStart(params.aovs, group, params.aovRays) + 3 * pixel;
}

uint lightGroupTarget(uint at, uint group)
{
    return at + binBase() + aovStart(params.binAovs, 32, 1) + 3 * group;
}

// Lighting AOVs and light groups carry the colour's premultiplication already; a data AOV needs the alpha's.
float aovShare(uint aov, float colourShare, float alphaShare)
{
    return ((kLightingAovs >> aov) & 1u) != 0u ? colourShare : alphaShare;
}

void startAovs(uint at, uint pixel, float colourShare, float alphaShare)
{
    for (uint aov = 0; aov < 32; ++aov) {
        if (!aovWanted(params.binAovs, aov))
            continue;

        const uint components = aovComponents(aov);
        const uint to = at + binBase() + aovStart(params.binAovs, aov, 1);
        const uint from = sourceOf(aov, pixel);

        for (uint c = 0; c < components; ++c) {
            // Ids are the bits of an int, which a product would alter.
            if (aovWanted(params.closestAovs, aov))
                bins[to + c] = aovOut[from + c];
            else
                bins[to + c] = aovShare(aov, colourShare, alphaShare) * aovOut[from + c];
        }
    }
    for (uint group = 0; group < params.lightGroups; ++group) {
        for (uint c = 0; c < 3; ++c)
            bins[lightGroupTarget(at, group) + c] = colourShare * aovOut[lightGroupSource(group, pixel) + c];
    }
}

// heavier: the fragment covers more than the bin does, so the AOVs that keep one value take the fragment's.
void addAovs(uint at, uint pixel, float colourShare, float alphaShare, bool heavier)
{
    for (uint aov = 0; aov < 32; ++aov) {
        if (!aovWanted(params.binAovs, aov))
            continue;

        const uint components = aovComponents(aov);
        const uint to = at + binBase() + aovStart(params.binAovs, aov, 1);
        const uint from = sourceOf(aov, pixel);
        const bool closest = aovWanted(params.closestAovs, aov);

        for (uint c = 0; c < components; ++c) {
            if (!closest)
                bins[to + c] += aovShare(aov, colourShare, alphaShare) * aovOut[from + c];
            else if (heavier)
                bins[to + c] = aovOut[from + c];
        }
    }
    for (uint group = 0; group < params.lightGroups; ++group) {
        for (uint c = 0; c < 3; ++c)
            bins[lightGroupTarget(at, group) + c] += colourShare * aovOut[lightGroupSource(group, pixel) + c];
    }
}

void mergeAovs(uint front, uint back, bool heavier)
{
    for (uint aov = 0; aov < 32; ++aov) {
        if (!aovWanted(params.binAovs, aov))
            continue;

        const uint components = aovComponents(aov);
        const uint offset = binBase() + aovStart(params.binAovs, aov, 1);
        const bool closest = aovWanted(params.closestAovs, aov);

        for (uint c = 0; c < components; ++c) {
            if (!closest)
                bins[front + offset + c] += bins[back + offset + c];
            else if (heavier)
                bins[front + offset + c] = bins[back + offset + c];
        }
    }
    for (uint group = 0; group < params.lightGroups; ++group) {
        for (uint c = 0; c < 3; ++c)
            bins[lightGroupTarget(front, group) + c] += bins[lightGroupTarget(back, group) + c];
    }
}

// Takes the lighting AOVs and light groups the shading added for the camera ray at pixel: into the bin at at,
// weighted, when keep is set, and out of aovOut either way so that the next fragment starts from none.
void takeLighting(uint at, uint pixel, float weight, bool keep)
{
    for (uint aov = kAovDiffuse; aov <= kAovShadow; ++aov) {
        if (!aovWanted(params.binAovs, aov))
            continue;

        const uint to = at + binBase() + aovStart(params.binAovs, aov, 1);
        const uint from = sourceOf(aov, pixel);

        for (uint c = 0; c < 3; ++c) {
            if (keep)
                bins[to + c] += weight * aovOut[from + c];
            aovOut[from + c] = 0.0;
        }
    }
    for (uint group = 0; group < params.lightGroups; ++group) {
        for (uint c = 0; c < 3; ++c) {
            if (keep)
                bins[lightGroupTarget(at, group) + c] += weight * aovOut[lightGroupSource(group, pixel) + c];
            aovOut[lightGroupSource(group, pixel) + c] = 0.0;
        }
    }
}

// The transmittance through the fragments the pixel's sample tag has added so far, which all lie in front of the
// next one: each bin the sample reached lets through what its fragments of the sample leave uncovered.
float sampleTransmittance(uint pixelStart, float tag)
{
    const uint used = uint(bins[pixelStart + 1]);
    float shown = 1.0;

    for (uint i = 0; i < used; ++i) {
        const uint at = binAt(pixelStart, i);

        if (bins[at + kTag] == tag)
            shown *= 1.0 - bins[at + kSampleAlpha];
    }

    return max(0.0, shown);
}

// shown: the transmittance of the fragment's sample in front of it, which scales all it adds to the bin.
void startBin(uint at, uint pixel, float z, float3 color, float alpha, float weight, float tag, float shown)
{
    bins[at + kZSum] = weight * z;
    bins[at + kWeightSum] = weight;
    bins[at + kAlpha] = weight * alpha * shown;
    bins[at + kTag] = tag;
    bins[at + kSampleAlpha] = alpha;
    setColour(at, weight * shown * color);
    if (params.spanFloats != 0) {
        bins[at + spanAt()] = 0.0;
        bins[at + spanAt() + 1] = 0.0;
    }
    startAovs(at, pixel, weight * shown, weight * alpha * shown);
}

// A fragment adds what it shows through its sample's fragments in front of it, in this bin or any other, so the bin
// holds the same share of the pixel however the fragments were binned.
void mergeFragment(uint at, uint pixel, float z, float3 color, float alpha, float weight, float tag, float shown)
{
    if (bins[at + kTag] == tag) {
        bins[at + kSampleAlpha] += alpha * (1.0 - bins[at + kSampleAlpha]);
    } else {
        bins[at + kTag] = tag;
        bins[at + kSampleAlpha] = alpha;
    }

    const float added = weight * alpha * shown;

    addAovs(at, pixel, weight * shown, added, added > bins[at + kAlpha]);
    bins[at + kZSum] += weight * z;
    bins[at + kWeightSum] += weight;
    addColour(at, color, weight * shown);
    bins[at + kAlpha] += added;
}

// The bins' shares add. Where both hold the pixel sample now being added, the merged bin covers what either covered
// of it, which keeps the transmittance of the sample's fragments the same.
void mergeBins(uint front, uint back, float tag)
{
    const bool frontNow = bins[front + kTag] == tag;
    const bool backNow = bins[back + kTag] == tag;

    if (frontNow && backNow) {
        const float a = bins[front + kSampleAlpha];
        const float b = bins[back + kSampleAlpha];

        bins[front + kSampleAlpha] = a + b * (1.0 - a);
    } else if (backNow) {
        bins[front + kTag] = tag;
        bins[front + kSampleAlpha] = bins[back + kSampleAlpha];
    }
    mergeAovs(front, back, bins[back + kAlpha] > bins[front + kAlpha]);
    bins[front + kZSum] += bins[back + kZSum];
    bins[front + kWeightSum] += bins[back + kWeightSum];
    if (params.colorFloats != 0) {
        for (uint c = 0; c < 3; ++c)
            bins[front + kColor + c] += bins[back + kColor + c];
    }
    bins[front + kAlpha] += bins[back + kAlpha];
    if (params.spanFloats != 0 && hasSpan(back))
        widenSpan(front, bins[back + spanAt()], bins[back + spanAt() + 1]);
}

/**
 * @brief Puts a fragment into a pixel's bins and returns the bin that holds it afterwards. It joins the bin nearest
 * in depth within mergeDistance; failing that it opens a bin of its own, in depth order; and when none is free the
 * two nearest bins merge, the fragment counting as a bin beside its neighbours, the front pair first when several
 * are as near.
 **/
uint insertFragment(uint pixelStart, uint pixel, float z, float3 color, float alpha, float weight, float tag)
{
    const uint slots = params.slotCount;
    const float shown = sampleTransmittance(pixelStart, tag);

    bins[pixelStart + kHeaderShown] = shown;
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
        mergeFragment(binAt(pixelStart, nearest), pixel, z, color, alpha, weight, tag, shown);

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
            mergeFragment(binAt(pixelStart, at), pixel, z, color, alpha, weight, tag, shown);

            return at;
        }

        mergeBins(binAt(pixelStart, at), binAt(pixelStart, at + 1), tag);
        for (uint i = at + 1; i + 1 < used; ++i)
            copyBin(binAt(pixelStart, i), binAt(pixelStart, i + 1));
        --used;
        if (place > at + 1)
            --place;
    }

    for (uint i = used; i > place; --i)
        copyBin(binAt(pixelStart, i), binAt(pixelStart, i - 1));
    startBin(binAt(pixelStart, place), pixel, z, color, alpha, weight, tag, shown);
    bins[pixelStart + 1] = float(used + 1);

    return place;
}

// Light does not cover more of the pixel, so only the colour and lighting AOVs grow, by what shows of it through
// the fragments in front of the one that ended the sample, its latest.
void addToBin(uint pixelStart, uint at, uint pixel, float3 value, float weight)
{
    weight *= bins[pixelStart + kHeaderShown];
    takeLighting(at, pixel, weight, true);
    addColour(at, value, weight);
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
    if (params.accumulate != 0 && params.bounce > 0)
        colorTotal[id.x] += colorOut[id.x];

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

    const uint pixelStart = (y * params.filmWidth + x) * (kHeaderFloats + params.slotCount * binFloats());
    float4 color = colorOut[id.x];

    if (params.bounce == 0)
        bins[pixelStart] += weight;
    if (any(isnan(color)) || any(isinf(color)))
        color = float4(0.0);

    const uint ended = path.counters.y >> kDeepSlotShift;

    if (ended != 0) {
        if (ended - 1 < uint(bins[pixelStart + 1]))
            addToBin(pixelStart, binAt(pixelStart, ended - 1), index, color.xyz, weight);
        else
            takeLighting(0, index, weight, false);
        return;
    }
    if (hitIds[kHitGeometry * params.count + id.x] == kNoHit)
        return;

    const bool live = params.continues != 0 && nextRays[kRayTMax * params.count + id.x] >= 0.0;
    const bool chained = live && (nextPaths[id.x].counters.y & kDeepChainBit) != 0;

    if (chained)
        nextPaths[id.x].counters.y &= ~kDeepChainBit;
    if (chained && color.w == 0.0 && all(color.xyz == float3(0.0))) {
        takeLighting(0, index, weight, false);
        return;
    }

    const float3 origin = float3(rays[kRayOriginX * params.count + id.x], rays[kRayOriginY * params.count + id.x], rays[kRayOriginZ * params.count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * params.count + id.x], rays[kRayDirectionY * params.count + id.x], rays[kRayDirectionZ * params.count + id.x]);
    const float4 hit = float4(origin + hitSurface[kHitT * params.count + id.x] * direction, 1.0);
    const float z = -dot(cameraRows[2], hit);

    if (isnan(z) || isinf(z)) {
        takeLighting(0, index, weight, false);
        return;
    }

    const uint slot = insertFragment(pixelStart, index, z, color.xyz, color.w, weight, float(params.sampleTag));
    takeLighting(0, index, weight, false);

    if (live && !chained)
        nextPaths[id.x].counters.y |= (slot + 1) << kDeepSlotShift;
}

float viewDepth(float3 origin, float3 direction, float t)
{
    return -dot(cameraRows[2], float4(origin + t * direction, 1.0));
}

/**
 * @brief Records the stretches of volume in front of a tile's count camera rays, before the rays' own hits: a
 * fragment for each, at the view depth of its middle, whose bin keeps the depths of its front and back. The CPU march
 * hands the stretches over in the bindings a bounce's hits take otherwise, front to back: hitIds holds how many each
 * ray has, of segments records a ray, and per record hitSurface holds the ray parameters of its front and back and
 * colorOut its own premultiplied colour and alpha. aovOut holds each record's AOVs, aovRays records of them.
 **/
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityDeepVolumeSegments(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count || params.tileWidth == 0)
        return;

    const uint x = params.tileX + id.x % params.tileWidth;
    const uint y = params.tileY + id.x / params.tileWidth;

    if (x >= params.filmWidth || y >= params.filmHeight)
        return;

    const float weight = weights[id.x];

    if (!(weight > 0.0))
        return;

    const uint pixelStart = (y * params.filmWidth + x) * (kHeaderFloats + params.slotCount * binFloats());
    const float3 origin = float3(rays[kRayOriginX * params.count + id.x], rays[kRayOriginY * params.count + id.x], rays[kRayOriginZ * params.count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * params.count + id.x], rays[kRayDirectionY * params.count + id.x], rays[kRayDirectionZ * params.count + id.x]);
    const uint stretches = min(hitIds[id.x], params.segments);

    for (uint s = 0; s < stretches; ++s) {
        const uint record = id.x * params.segments + s;
        const float4 color = colorOut[record];
        const float front = viewDepth(origin, direction, hitSurface[2 * record]);
        const float back = viewDepth(origin, direction, hitSurface[2 * record + 1]);

        if (any(isnan(color)) || any(isinf(color)) || (color.w <= 0.0 && all(color.xyz == float3(0.0))))
            continue;
        if (isnan(front) || isinf(front) || isnan(back) || isinf(back))
            continue;

        const uint slot = insertFragment(pixelStart, record, 0.5 * (front + back), color.xyz, color.w, weight, float(params.sampleTag));

        widenSpan(binAt(pixelStart, slot), min(front, back), max(front, back));
    }
}

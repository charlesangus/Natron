import UtilityTypes;
import Texture;
import Project3D;
import Surface;
import RasterDraw;
import AnalyticCoverage;

// What one dispatch does, AnalyticResolveParams::mode.
static const uint kResolveBins = 0;
static const uint kResolveSamples = 1;
static const uint kResolvePlan = 2;

// How a plan picks a pixel's shading samples, AnalyticResolveParams::shading.
static const uint kShadeMiddle = 1;
static const uint kShadeEnds = 2;
static const uint kShadeBuckets = 3;

// KernelAnalyticResolveParams in UtilityKernels.h mirrors this. One dispatch covers binCount bins from firstBin on
// of part of one tile: tileWidth by tileHeight pixels, the first of them the pixel tileX columns into the window and
// tileY rows into the batch, which starts at window row batchRow. Their lists are those of RasterAnalytic's tile
// from its texel firstTexel on, the tile's width being tileWidth, and the tile has listTexels texels in all. Each
// bin's hits are a batch as RasterHits writes one, its pixel at its row in the batch times the window's width plus
// its column, and bin firstBin + i's batch starts at value i * sliceStride of arrays holding count values each.
//
// tables is the raster scene's hit tables, as RasterHits reads them. With cutouts non-zero, a hit where the surface
// is absent, as RasterCutout.slang tests it, gives way to the next one behind it; footprint is then a pixel's world
// width on the near plane and on the far one.
//
// mode kResolveBins writes each bin's hits, weighing each its jitter's weight. A bin past the frame's last gives a
// miss that weighs nothing, for a pass of a frame with fewer bins than passes.
//
// mode kResolvePlan writes no hits: it finds which candidate each bin of each pixel sees and picks the pixel's
// shading samples from that, at most planSamples of them, as shading says: kShadeMiddle one for each candidate seen,
// kShadeEnds two, at the first and the last bin seeing it, and kShadeBuckets one for each candidate seen in each of
// buckets equal runs of bins, halving the buckets of a pixel whose samples would not fit until they do. Each sample
// is a bin, which sees its candidate, and the weight of every bin it stands for. The plan holds planSamples samples
// a texel of the tile, two words each, the bin and the weight, in the order of the passes that take their bins; a
// bin of kNoHit ends a texel's samples.
//
// mode kResolveSamples writes the hits of each pixel's sample planSample, with its weight, or a miss weighing
// nothing for a pixel with fewer samples.
struct AnalyticResolveParams
{
    uint2 tables;
    uint count;
    uint sliceStride;
    uint firstBin;
    uint binCount;
    int batchRow;
    int tileX;
    int tileY;
    int tileWidth;
    int tileHeight;
    uint firstTexel;
    uint listTexels;
    uint cutouts;
    float2 footprint;
    uint mode;
    uint shading;
    uint buckets;
    uint planSamples;
    uint planSample;
};

[[vk::binding(0, 0)]] StructuredBuffer<AnalyticFrameTables> frames;
[[vk::binding(1, 0)]] StructuredBuffer<uint> counts;
[[vk::binding(2, 0)]] StructuredBuffer<uint> keys;
[[vk::binding(3, 0)]] StructuredBuffer<uint> masks;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> rays;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> weights;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> hitValues;
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> hitIds;
// Per jitter, the first AnalyticFrame::staticJitters of them, the tile's visibility buffer of the placements that hold
// still, as RasterVisibility draws one: the placement and triangle nearest to the jitter's ray through texel i at
// entry jitter * listTexels + i, two words each, kNoHit where none is. Their triangles have no entries in the lists.
[[vk::binding(8, 0)]] StructuredBuffer<uint> statics;
// RasterCutout.slang's tables, read only with cutouts.
[[vk::binding(9, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(10, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(11, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(12, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(13, 0)]] StructuredBuffer<ProjectionRecord> projections;
// The tile's shading samples, read only in modes kResolvePlan and kResolveSamples.
[[vk::binding(14, 0)]] RWStructuredBuffer<uint> plan;
[[vk::push_constant]] ConstantBuffer<AnalyticResolveParams> params;

uint binJitter(uint bin)
{
    return packedByte(frames[0].binJitters[bin / 4], bin);
}

float binWeight(uint bin)
{
    return frames[0].jitterWeights[binJitter(bin)];
}

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property Float2Table sts { get { return Float2Table(tableAddresses[kTableSts]); } }
property Float4Table texels { get { return Float4Table(tableAddresses[kTableTexels]); } }
property UintTable instanceMotion { get { return UintTable(tableAddresses[kTableInstanceMotion]); } }
property Float4Table motionRows { get { return Float4Table(tableAddresses[kTableMotionRows]); } }

// Candidate i of a texel: its list's entries, then the static placements' nearest triangle. False for an entry
// whose mask lacks the bin or a texel no static placement covers.
bool candidateOf(uint i, uint base, uint stored, uint staticEntry, uint bin, out uint placement, out uint primitive)
{
    if (i < stored) {
        const uint entry = base + i;
        placement = keys[2 * entry];
        primitive = keys[2 * entry + 1];
        return hasBin(uint2(masks[2 * entry], masks[2 * entry + 1]), bin);
    }
    placement = statics[2 * staticEntry];
    primitive = statics[2 * staticEntry + 1];
    return placement != kNoHit;
}

// The ray of one bin through one pixel and what it meets: candidate is the candidate it meets, as candidateOf()
// counts them, kNoHit for none.
struct BinHit
{
    float3 origin;
    float3 direction;
    float tMax;
    float time;
    float t;
    float2 barycentrics;
    uint geometry;
    uint instance;
    uint primitive;
    uint candidate;
};

BinHit missAt(AnalyticFrame frame, int2 pixel, uint bin)
{
    BinHit hit;
    hit.time = binTime(bin, frame.bins);
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY,
              frames[0].jitters[binJitter(bin)], int2(frame.windowWidth, frame.windowHeight), pixel,
              hit.origin, hit.direction, hit.tMax);
    hit.t = 1.0 / 0.0;
    hit.barycentrics = float2(0.0);
    hit.geometry = kNoHit;
    hit.instance = kNoHit;
    hit.primitive = kNoHit;
    hit.candidate = kNoHit;
    return hit;
}

// Of the triangles whose mask holds the bin and the static one, the one the bin's ray meets first at the bin's
// time; with cutouts, the first whose surface is there. Ties go to the earlier candidate, so the order is total and
// each round of the search moves past the hit the round before turned down.
BinHit resolveBin(AnalyticFrame frame, uint listTexel, int2 pixel, uint bin)
{
    BinHit hit = missAt(frame, pixel, bin);
    const uint jitter = min(binJitter(bin), max(frame.staticJitters, 1u) - 1);
    const Uint4Table tables = Uint4Table(params.tables);
    const uint base = listTexel * frame.slots;
    const uint stored = min(counts[listTexel], frame.slots);
    const uint staticEntry = jitter * params.listTexels + listTexel;
    float passedT = -1.0 / 0.0;
    uint passedIndex = 0;
    bool passedAny = false;

    for (uint attempt = 0; attempt <= stored; ++attempt) {
        float bestT = 1.0 / 0.0;
        float2 bestBarycentrics = float2(0.0);
        uint bestIndex = 0;
        uint bestPlacement = kNoHit;
        uint bestPrimitive = kNoHit;
        uint4 bestRecord = uint4(kNoHit);
        for (uint i = 0; i <= stored; ++i) {
            uint drawnPlacement;
            uint drawnPrimitive;
            if (!candidateOf(i, base, stored, staticEntry, bin, drawnPlacement, drawnPrimitive))
                continue;
            const uint4 placement = tables[1 + drawnPlacement];
            float3 corners[3];
            worldCorners(tables, hit.time, placement, drawnPrimitive, corners);

            float hitT;
            float2 hitBarycentrics;
            if (!planeHit(hit.origin, hit.direction, hit.tMax, corners[0], corners[1], corners[2], hitT, hitBarycentrics))
                continue;
            if (passedAny && (hitT < passedT || (hitT == passedT && i <= passedIndex)))
                continue;
            if (hitT < bestT || (hitT == bestT && i < bestIndex)) {
                bestT = hitT;
                bestBarycentrics = hitBarycentrics;
                bestIndex = i;
                bestPlacement = drawnPlacement;
                bestPrimitive = drawnPrimitive;
                bestRecord = placement;
            }
        }
        if (bestPlacement == kNoHit)
            break;
        if (params.cutouts != 0) {
            const GeometryRecord record = geometries[bestRecord.x];
            const MaterialRecord material = materials[record.materialIndex];
            if (mayLeaveHoles(material)) {
                const float footprintWidth = lerp(params.footprint.x, params.footprint.y, bestT / hit.tMax);
                if (surfaceAbsent(colors, triangles, points, instanceTransforms, instanceMotion, motionRows, sts, textureBindings,
                                  images, texels, projections, record, material, bestPlacement, bestPrimitive, bestBarycentrics.x,
                                  bestBarycentrics.y, hit.origin + bestT * hit.direction, hit.direction, footprintWidth, hit.time)) {
                    passedT = bestT;
                    passedIndex = bestIndex;
                    passedAny = true;
                    continue;
                }
            }
        }
        hit.t = bestT;
        hit.barycentrics = bestBarycentrics;
        hit.geometry = bestRecord.x;
        hit.instance = bestPlacement;
        hit.primitive = bestPrimitive;
        hit.candidate = bestIndex;
        break;
    }
    return hit;
}

void writeHit(uint ray, BinHit hit, float weight)
{
    const uint count = params.count;

    weights[ray] = weight;
    rays[kRayOriginX * count + ray] = hit.origin.x;
    rays[kRayOriginY * count + ray] = hit.origin.y;
    rays[kRayOriginZ * count + ray] = hit.origin.z;
    rays[kRayDirectionX * count + ray] = hit.direction.x;
    rays[kRayDirectionY * count + ray] = hit.direction.y;
    rays[kRayDirectionZ * count + ray] = hit.direction.z;
    rays[kRayTMin * count + ray] = 0.0;
    rays[kRayTMax * count + ray] = hit.tMax;
    rays[kRayTime * count + ray] = hit.time;
    hitValues[kHitT * count + ray] = hit.t;
    hitValues[kHitU * count + ray] = hit.barycentrics.x;
    hitValues[kHitV * count + ray] = hit.barycentrics.y;
    hitIds[kHitGeometry * count + ray] = hit.geometry;
    hitIds[kHitInstance * count + ray] = hit.instance;
    hitIds[kHitPrimitive * count + ray] = hit.primitive;
}

// One sample for the bins from first up to end that see group, at the one of them nearest the middle of the first
// and the last, weighing what they all weigh.
void shareMiddle(AnalyticFrame frame, uint seen[kAnalyticMaxBins], uint group, uint first, uint end, inout float share[kAnalyticMaxBins])
{
    uint low = end;
    uint high = first;
    float total = 0.0;

    for (uint b = first; b < end; ++b) {
        if (seen[b] != group)
            continue;
        low = min(low, b);
        high = b;
        total += binWeight(b);
    }
    if (low == end)
        return;

    const float middle = 0.5 * float(low + high);
    uint nearest = low;

    for (uint b = low; b <= high; ++b) {
        if (seen[b] == group && abs(float(b) - middle) < abs(float(nearest) - middle))
            nearest = b;
    }
    share[nearest] = total;
}

// Two samples for the bins that see group, at the first and the last, between which each bin's own weight is
// shared in proportion to how far along it is: the sum two weighted samples give is the linear blend of the two
// ends across the bins.
void shareEnds(AnalyticFrame frame, uint seen[kAnalyticMaxBins], uint group, inout float share[kAnalyticMaxBins])
{
    uint low = frame.bins;
    uint high = 0;

    for (uint b = 0; b < frame.bins; ++b) {
        if (seen[b] == group) {
            low = min(low, b);
            high = b;
        }
    }
    if (low == frame.bins)
        return;
    if (low == high) {
        share[low] = binWeight(low);
        return;
    }

    float atLow = 0.0;
    float atHigh = 0.0;

    for (uint b = low; b <= high; ++b) {
        if (seen[b] != group)
            continue;
        const float along = float(b - low) / float(high - low);
        const float weight = binWeight(b);
        atLow += (1.0 - along) * weight;
        atHigh += along * weight;
    }
    share[low] = atLow;
    share[high] = atHigh;
}

uint passBin(AnalyticFrame frame, uint pass)
{
    return packedByte(frame.passBins[pass / 16][(pass / 4) % 4], pass);
}

void planTexel(AnalyticFrame frame, uint listTexel, int2 pixel)
{
    const uint bins = min(frame.bins, kAnalyticMaxBins);
    uint seen[kAnalyticMaxBins];
    float share[kAnalyticMaxBins];

    for (uint b = 0; b < bins; ++b)
        seen[b] = resolveBin(frame, listTexel, pixel, b).candidate;

    uint buckets = params.shading == kShadeBuckets ? clamp(params.buckets, 1u, bins) : 1u;

    for (;;) {
        for (uint b = 0; b < bins; ++b)
            share[b] = -1.0;
        for (uint b = 0; b < bins; ++b) {
            const uint group = seen[b];
            bool earlier = false;
            for (uint e = 0; e < b && !earlier; ++e)
                earlier = seen[e] == group;
            if (earlier)
                continue;
            // The background shades the same at every bin of a pixel, so one sample serves it.
            if (params.shading == kShadeEnds && group != kNoHit) {
                shareEnds(frame, seen, group, share);
            } else {
                for (uint bucket = 0; bucket < buckets; ++bucket)
                    shareMiddle(frame, seen, group, bucket * bins / buckets, (bucket + 1) * bins / buckets, share);
            }
        }

        uint samples = 0;
        for (uint b = 0; b < bins; ++b)
            samples += share[b] >= 0.0 ? 1u : 0u;
        if (samples <= params.planSamples || buckets <= 1)
            break;
        buckets = (buckets + 1) / 2;
    }

    // In the passes' order, so that a plan with a sample at every bin adds them up as the passes of kResolveBins do.
    const uint base = 2 * listTexel * params.planSamples;
    uint written = 0;

    for (uint pass = 0; pass < bins && written < params.planSamples; ++pass) {
        const uint bin = passBin(frame, pass);
        if (bin >= bins || share[bin] < 0.0)
            continue;
        plan[base + 2 * written] = bin;
        plan[base + 2 * written + 1] = asuint(share[bin]);
        ++written;
    }
    for (; written < params.planSamples; ++written) {
        plan[base + 2 * written] = kNoHit;
        plan[base + 2 * written + 1] = 0;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityRasterAnalyticResolve(uint3 id : SV_DispatchThreadID)
{
    const uint width = uint(params.tileWidth);
    const uint tileTexels = width * uint(params.tileHeight);
    if (id.x >= tileTexels * params.binCount)
        return;
    const AnalyticFrame frame = frames[0].frame;
    const uint texel = id.x % tileTexels;
    const uint slice = id.x / tileTexels;
    const int column = params.tileX + int(texel % width);
    const int row = params.tileY + int(texel / width);
    const int2 pixel = int2(column, params.batchRow + row);
    const uint ray = slice * params.sliceStride + uint(row) * uint(frame.windowWidth) + uint(column);
    const uint listTexel = params.firstTexel + texel;

    if (params.mode == kResolvePlan) {
        planTexel(frame, listTexel, pixel);
        return;
    }
    if (params.mode == kResolveSamples) {
        const uint entry = 2 * (listTexel * params.planSamples + params.planSample);
        const uint bin = params.planSample < params.planSamples ? plan[entry] : kNoHit;
        if (bin >= frame.bins) {
            writeHit(ray, missAt(frame, pixel, 0), 0.0);
            return;
        }
        writeHit(ray, resolveBin(frame, listTexel, pixel, bin), asfloat(plan[entry + 1]));
        return;
    }

    const uint bin = params.firstBin + slice;
    if (bin >= frame.bins) {
        writeHit(ray, missAt(frame, pixel, 0), 0.0);
        return;
    }

    writeHit(ray, resolveBin(frame, listTexel, pixel, bin), binWeight(bin));
}

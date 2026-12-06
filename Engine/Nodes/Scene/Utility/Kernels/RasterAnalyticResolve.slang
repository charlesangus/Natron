import UtilityTypes;
import Texture;
import Project3D;
import Surface;
import RasterDraw;
import AnalyticCoverage;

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
};

[[vk::binding(0, 0)]] StructuredBuffer<AnalyticFrame> frames;
[[vk::binding(1, 0)]] StructuredBuffer<uint> counts;
[[vk::binding(2, 0)]] StructuredBuffer<uint> keys;
[[vk::binding(3, 0)]] StructuredBuffer<uint> masks;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> rays;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> weights;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> hitValues;
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> hitIds;
// Per jitter, the tile's visibility buffer of the placements that hold still, as RasterVisibility draws one: the
// placement and triangle nearest to the jitter's ray through texel i at entry jitter * listTexels + i, two words
// each, kNoHit where none is. Their triangles have no entries in the lists.
[[vk::binding(8, 0)]] StructuredBuffer<uint> statics;
// RasterCutout.slang's tables, read only with cutouts.
[[vk::binding(9, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(10, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(11, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(12, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(13, 0)]] StructuredBuffer<ProjectionRecord> projections;
[[vk::push_constant]] ConstantBuffer<AnalyticResolveParams> params;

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

// Of the triangles whose mask holds the bin and the static one, the one the bin's ray meets first at the bin's
// time; with cutouts, the first whose surface is there. Ties go to the earlier candidate, so the order is total and
// each round of the search moves past the hit the round before turned down.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityRasterAnalyticResolve(uint3 id : SV_DispatchThreadID)
{
    const uint width = uint(params.tileWidth);
    const uint tileTexels = width * uint(params.tileHeight);
    if (id.x >= tileTexels * params.binCount)
        return;
    const AnalyticFrame frame = frames[0];
    const uint texel = id.x % tileTexels;
    const uint slice = id.x / tileTexels;
    const uint bin = params.firstBin + slice;
    const uint jitter = bin % kAnalyticJitters;
    const float time = binTime(bin, frame.bins);
    const int column = params.tileX + int(texel % width);
    const int row = params.tileY + int(texel / width);
    const uint ray = slice * params.sliceStride + uint(row) * uint(frame.windowWidth) + uint(column);
    const uint count = params.count;
    const uint listTexel = params.firstTexel + texel;

    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY,
              analyticJitter(frame, jitter), int2(frame.windowWidth, frame.windowHeight), int2(column, params.batchRow + row),
              origin, direction, tMax);

    weights[ray] = analyticJitterWeight(frame, jitter);
    rays[kRayOriginX * count + ray] = origin.x;
    rays[kRayOriginY * count + ray] = origin.y;
    rays[kRayOriginZ * count + ray] = origin.z;
    rays[kRayDirectionX * count + ray] = direction.x;
    rays[kRayDirectionY * count + ray] = direction.y;
    rays[kRayDirectionZ * count + ray] = direction.z;
    rays[kRayTMin * count + ray] = 0.0;
    rays[kRayTMax * count + ray] = tMax;
    rays[kRayTime * count + ray] = time;

    float t = 1.0 / 0.0;
    float2 barycentrics = float2(0.0);
    uint geometry = kNoHit;
    uint instance = kNoHit;
    uint primitive = kNoHit;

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
            worldCorners(tables, time, placement, drawnPrimitive, corners);

            float hitT;
            float2 hitBarycentrics;
            if (!planeHit(origin, direction, tMax, corners[0], corners[1], corners[2], hitT, hitBarycentrics))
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
                const float footprintWidth = lerp(params.footprint.x, params.footprint.y, bestT / tMax);
                if (surfaceAbsent(colors, triangles, points, instanceTransforms, instanceMotion, motionRows, sts, textureBindings,
                                  images, texels, projections, record, material, bestPlacement, bestPrimitive, bestBarycentrics.x,
                                  bestBarycentrics.y, origin + bestT * direction, direction, footprintWidth, time)) {
                    passedT = bestT;
                    passedIndex = bestIndex;
                    passedAny = true;
                    continue;
                }
            }
        }
        t = bestT;
        barycentrics = bestBarycentrics;
        geometry = bestRecord.x;
        instance = bestPlacement;
        primitive = bestPrimitive;
        break;
    }

    hitValues[kHitT * count + ray] = t;
    hitValues[kHitU * count + ray] = barycentrics.x;
    hitValues[kHitV * count + ray] = barycentrics.y;
    hitIds[kHitGeometry * count + ray] = geometry;
    hitIds[kHitInstance * count + ray] = instance;
    hitIds[kHitPrimitive * count + ray] = primitive;
}

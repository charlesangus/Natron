import UtilityTypes;
import RasterDraw;
import AnalyticCoverage;

// KernelAnalyticResolveParams in UtilityKernels.h mirrors this. One dispatch covers binCount bins from firstBin on
// of one tile: the texels of RasterAnalytic's lists, tileWidth by tileHeight, the first of them the pixel tileX
// columns into the window and tileY rows into the batch, which starts at window row batchRow. Each bin's hits are
// a batch as RasterHits writes one, its pixel at its row in the batch times the window's width plus its column,
// and bin firstBin + i's batch starts at value i * sliceStride of arrays holding count values each.
//
// tables is the raster scene's hit tables, as RasterHits reads them.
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
    uint padding;
};

[[vk::binding(0, 0)]] StructuredBuffer<AnalyticFrame> frames;
[[vk::binding(1, 0)]] StructuredBuffer<uint> counts;
[[vk::binding(2, 0)]] StructuredBuffer<uint> keys;
[[vk::binding(3, 0)]] StructuredBuffer<uint> masks;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> rays;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> weights;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> hitValues;
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::push_constant]] ConstantBuffer<AnalyticResolveParams> params;

// Of the triangles whose mask holds the bin, the one the bin's ray meets first at the bin's time.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityRasterAnalyticResolve(uint3 id : SV_DispatchThreadID)
{
    const uint width = uint(params.tileWidth);
    const uint texels = width * uint(params.tileHeight);
    if (id.x >= texels * params.binCount)
        return;
    const AnalyticFrame frame = frames[0];
    const uint texel = id.x % texels;
    const uint slice = id.x / texels;
    const uint bin = params.firstBin + slice;
    const uint jitter = bin % kAnalyticJitters;
    const float time = binTime(bin, frame.bins);
    const int column = params.tileX + int(texel % width);
    const int row = params.tileY + int(texel / width);
    const uint ray = slice * params.sliceStride + uint(row) * uint(frame.windowWidth) + uint(column);
    const uint count = params.count;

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
    const uint base = texel * frame.slots;
    const uint stored = min(counts[texel], frame.slots);
    for (uint i = 0; i < stored; ++i) {
        const uint entry = base + i;
        if (!hasBin(uint2(masks[2 * entry], masks[2 * entry + 1]), bin))
            continue;
        const uint drawnPlacement = keys[2 * entry];
        const uint drawnPrimitive = keys[2 * entry + 1];
        const uint4 placement = tables[1 + drawnPlacement];
        float3 corners[3];
        worldCorners(tables, time, placement, drawnPrimitive, corners);

        float hitT;
        float2 hitBarycentrics;
        if (planeHit(origin, direction, tMax, corners[0], corners[1], corners[2], hitT, hitBarycentrics) && hitT < t) {
            t = hitT;
            barycentrics = hitBarycentrics;
            geometry = placement.x;
            instance = drawnPlacement;
            primitive = drawnPrimitive;
        }
    }

    hitValues[kHitT * count + ray] = t;
    hitValues[kHitU * count + ray] = barycentrics.x;
    hitValues[kHitV * count + ray] = barycentrics.y;
    hitIds[kHitGeometry * count + ray] = geometry;
    hitIds[kHitInstance * count + ray] = instance;
    hitIds[kHitPrimitive * count + ray] = primitive;
}

import UtilityTypes;
import RasterDraw;

// KernelRasterHitsStochasticParams in UtilityKernels.h mirrors this. RasterHits for a tile RasterStochastic drew
// with frames[0].samples samples a texel, read back as GpuRecordContext::copySamplesToBuffer() lays them out:
// each texel's samples in turn, two words each. The batch's arrays hold count values each, one plane of
// count / samples rays for each sample, its rays ordered as RasterHits orders a pixel's one.
struct RasterHitsStochasticParams
{
    uint count;
    int batchRow;
    int tileX;
    int tileY;
    int tileWidth;
    int tileHeight;
    uint2 tables;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> rays;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> weights;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> hitValues;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::binding(4, 0)]] StructuredBuffer<uint> visibility;
[[vk::binding(5, 0)]] StructuredBuffer<StochasticFrame> frames;
[[vk::push_constant]] ConstantBuffer<RasterHitsStochasticParams> params;

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityRasterHitsStochastic(uint3 id : SV_DispatchThreadID)
{
    const StochasticFrame frame = frames[0];
    const uint samples = max(frame.samples, 1u);
    const uint width = uint(params.tileWidth);
    if (id.x >= width * uint(params.tileHeight) * samples)
        return;
    const uint texel = id.x / samples;
    const uint sample = id.x % samples;
    const int column = params.tileX + int(texel % width);
    const int row = params.tileY + int(texel / width);
    const uint count = params.count;
    const uint ray = sample * (count / samples) + uint(row) * uint(frame.windowWidth) + uint(column);
    const int2 pixel = int2(column, params.batchRow + row);

    float time;
    float2 offset;
    float weight;
    stochasticSample(frame, pixel, sample, time, offset, weight);

    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY, offset,
              int2(frame.windowWidth, frame.windowHeight), pixel, origin, direction, tMax);

    weights[ray] = weight;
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
    const uint drawnPlacement = visibility[2 * id.x];
    const uint drawnPrimitive = visibility[2 * id.x + 1];

    if (drawnPlacement != kNoHit) {
        const Uint4Table tables = Uint4Table(params.tables);
        const uint4 placement = tables[1 + drawnPlacement];
        float3 corners[3];
        worldCorners(tables, time, placement, drawnPrimitive, corners);

        float hitT;
        float2 hitBarycentrics;
        if (planeHit(origin, direction, tMax, corners[0], corners[1], corners[2], hitT, hitBarycentrics)) {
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

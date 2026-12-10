import UtilityTypes;
import Surface;
import RayScene;
import PointHits;

// Sums the colour and the opacity of every additive point that each ray passes through in front of the surface
// it hit. Nothing is committed, so a query reports each point in the ray's range.

// KernelAccumulateParams in GpuTracer.cpp mirrors this. Rays first to end of a batch whose arrays hold stride
// values each. points and pointRecords are as PointHits.slang reads them; pointSegments is zero without any.
struct AccumulateParams
{
    uint2 points;
    uint2 pointRecords;
    uint pointSegments;
    uint pointShape;
    uint stride;
    uint first;
    uint end;
    uint unused;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] StructuredBuffer<float> hitValues;
[[vk::binding(2, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> additiveColor;
[[vk::push_constant]] ConstantBuffer<AccumulateParams> params;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }

float rayValue(uint array, uint ray)
{
    return rays[array * params.stride + ray];
}

// What one placement's points add to a ray.
float4 sumPlacement(uint index, RayDesc world, float time, float nearest)
{
    const PointPlacement placement = pointPlacement(params.pointRecords, index);
    const PointRay local = pointRay(params.pointRecords, placement, world, time);
    float4 sum = float4(0.0);
    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;

    query.TraceRayInline(sceneAt(local.scene), RAY_FLAG_NONE, 0xff, local.ray);
    while (query.Proceed()) {
        if (query.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE)
            continue;

        const uint point = query.CandidatePrimitiveIndex();
        float t;
        float3 normal;
        if (hitPoint(placement, local, point, params.pointShape, world.TMax, t, normal) && t < nearest) {
            const float4 color = surfaceColor(colors, triangles, geometries[placement.geometry], pointIndex(placement, point), 0.0, 0.0);

            sum += float4(color.xyz * color.w, color.w);
        }
    }
    return sum;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityAccumulatePoints(uint3 id : SV_DispatchThreadID)
{
    const uint ray = params.first + id.x;

    if (ray >= params.end)
        return;

    const float nearest = hitValues[kHitT * params.stride + ray];
    const float time = rayValue(kRayTime, ray);
    float4 sum = float4(0.0);
    RayDesc desc;

    desc.Origin = float3(rayValue(kRayOriginX, ray), rayValue(kRayOriginY, ray), rayValue(kRayOriginZ, ray));
    desc.Direction = float3(rayValue(kRayDirectionX, ray), rayValue(kRayDirectionY, ray), rayValue(kRayDirectionZ, ray));
    desc.TMin = max(rayValue(kRayTMin, ray), 0.0);
    desc.TMax = min(rayValue(kRayTMax, ray), nearest);

    if (params.pointSegments != 0 && isTraceable(desc)) {
        uint segment;
        float fraction;
        motionSpan(time, params.pointSegments + 1, segment, fraction);

        RayQuery<RAY_FLAG_FORCE_OPAQUE> query;

        query.TraceRayInline(sceneAt(Uint4Table(params.points)[segment].xy), RAY_FLAG_NONE, 0xff, desc);
        while (query.Proceed()) {
            if (query.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE)
                sum += sumPlacement(query.CandidatePrimitiveIndex(), desc, time, nearest);
        }
    }
    additiveColor[ray] = sum;
}

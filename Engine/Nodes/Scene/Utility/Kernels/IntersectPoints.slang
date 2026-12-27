import UtilityTypes;
import Surface;
import RayScene;
import PointHits;

// Draws the points into the hits a raster pass left its rays: a ray takes the nearest point in front of what it hit.

// KernelAccumulateParams in GpuTracer.cpp mirrors this, as AccumulatePoints.slang's parameters, which it shares.
struct IntersectPointsParams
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
[[vk::binding(1, 0)]] RWStructuredBuffer<float> hitValues;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::push_constant]] ConstantBuffer<IntersectPointsParams> params;

struct NearestPoint
{
    float t;
    float2 normal;
    uint geometry;
    uint instance;
    uint primitive;
};

float rayValue(uint array, uint ray)
{
    return rays[array * params.stride + ray];
}

// Takes the closest hit nearer than nearest.t on one placement's points.
bool hitPlacement(uint index, RayDesc world, float time, inout NearestPoint nearest)
{
    const PointPlacement placement = pointPlacement(params.pointRecords, index);
    const PointRay local = pointRay(params.pointRecords, placement, world, time);
    bool found = false;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;

    query.TraceRayInline(sceneAt(local.scene), RAY_FLAG_NONE, 0xff, local.ray);
    while (query.Proceed()) {
        if (query.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE)
            continue;

        const uint point = query.CandidatePrimitiveIndex();
        float t;
        float3 normal;
        if (hitPoint(placement, local, point, params.pointShape, nearest.t, t, normal) && t < nearest.t) {
            query.CommitProceduralPrimitiveHit(t);
            nearest.t = t;
            nearest.normal = encodePointNormal(normalize(normal));
            nearest.geometry = placement.geometry;
            nearest.instance = placement.slot;
            nearest.primitive = pointIndex(placement, point);
            found = true;
        }
    }
    return found;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityIntersectPoints(uint3 id : SV_DispatchThreadID)
{
    const uint ray = params.first + id.x;

    if (ray >= params.end)
        return;

    const float time = rayValue(kRayTime, ray);
    RayDesc desc;

    desc.Origin = float3(rayValue(kRayOriginX, ray), rayValue(kRayOriginY, ray), rayValue(kRayOriginZ, ray));
    desc.Direction = float3(rayValue(kRayDirectionX, ray), rayValue(kRayDirectionY, ray), rayValue(kRayDirectionZ, ray));
    desc.TMin = max(rayValue(kRayTMin, ray), 0.0);
    desc.TMax = min(rayValue(kRayTMax, ray), hitValues[kHitT * params.stride + ray]);

    NearestPoint nearest;
    bool found = false;

    nearest.t = desc.TMax;
    nearest.normal = float2(0.0);
    nearest.geometry = kNoHit;
    nearest.instance = kNoHit;
    nearest.primitive = kNoHit;
    if (params.pointSegments != 0 && isTraceable(desc)) {
        uint segment;
        float fraction;
        motionSpan(time, params.pointSegments + 1, segment, fraction);

        RayQuery<RAY_FLAG_FORCE_OPAQUE> query;

        query.TraceRayInline(sceneAt(Uint4Table(params.points)[segment].xy), RAY_FLAG_NONE, 0xff, desc);
        while (query.Proceed()) {
            if (query.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE)
                continue;
            if (hitPlacement(query.CandidatePrimitiveIndex(), desc, time, nearest)) {
                query.CommitProceduralPrimitiveHit(nearest.t);
                desc.TMax = nearest.t;
                found = true;
            }
        }
    }

    if (found) {
        hitValues[kHitT * params.stride + ray] = nearest.t;
        hitValues[kHitU * params.stride + ray] = nearest.normal.x;
        hitValues[kHitV * params.stride + ray] = nearest.normal.y;
        hitIds[kHitGeometry * params.stride + ray] = nearest.geometry;
        hitIds[kHitInstance * params.stride + ray] = nearest.instance;
        hitIds[kHitPrimitive * params.stride + ray] = nearest.primitive;
    }
}

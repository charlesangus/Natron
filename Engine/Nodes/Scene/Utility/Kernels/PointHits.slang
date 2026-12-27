module PointHits;

import UtilityTypes;
import Surface;

// The points geometries' placements a ray can hit, traced apart from the triangles. scenes lists, in four words
// per shutter segment, the address of a structure of boxes, one per placement, each bounding the placement's
// points over the segment; a box's primitive index picks the placement's record. A single segment holds still.
//
// A placement's record is two float4 rows of records bit-cast from words, at twice its index. The first holds
// its slot, its dense geometry index, the first of the rows with the addresses of its geometry's structures,
// one per segment the geometry moves through, and the row of its motion header, read as stepAtTime() does. The
// second holds the address of the geometry's points, each a centre and a radius and all of a step's before the
// next one's, then their count and their steps. After the last step come rows bit-cast from words, four points to
// a row: each point's index among the geometry's, as the points that are not drawn are left out.
//
// A geometry's structures hold a box per point, bounding the point over the segment.
public struct PointPlacement
{
    public uint slot;
    public uint geometry;
    public uint sceneRow;
    public uint motionRow;
    public uint2 points;
    public uint count;
    public uint steps;
};

// What tests one placement's candidates: its ray in the geometry's space, and the span of its points' motion.
public struct PointRay
{
    public RayDesc ray;
    public uint2 scene;
    public uint span;
    public float fraction;
};

// Tracer::PointShape
public static const uint kPointShapeSphere = 1;

public PointPlacement pointPlacement(uint2 records, uint index)
{
    const Float4Table rows = Float4Table(records);
    const uint4 head = asuint(rows[2 * index]);
    const uint4 tail = asuint(rows[2 * index + 1]);
    PointPlacement placement;

    placement.slot = head.x;
    placement.geometry = head.y;
    placement.sceneRow = head.z;
    placement.motionRow = head.w;
    placement.points = tail.xy;
    placement.count = tail.z;
    placement.steps = tail.w;
    return placement;
}

public PointRay pointRay(uint2 records, PointPlacement placement, RayDesc world, float time)
{
    const Float4Table rows = Float4Table(records);
    float4 o0, o1, o2, o3, w0, w1, w2, w3;
    PointRay result;

    composeStep(stepAtTime(rows, placement.motionRow, time), o0, o1, o2, o3, w0, w1, w2, w3);
    // An affine map keeps the ray's parameter, so the object-space hit distances are the world's.
    result.ray.Origin = world.Origin.x * w0.xyz + world.Origin.y * w1.xyz + world.Origin.z * w2.xyz + w3.xyz;
    result.ray.Direction = world.Direction.x * w0.xyz + world.Direction.y * w1.xyz + world.Direction.z * w2.xyz;
    result.ray.TMin = world.TMin;
    result.ray.TMax = world.TMax;
    motionSpan(time, placement.steps, result.span, result.fraction);
    result.scene = asuint(rows[placement.sceneRow + result.span]).xy;
    return result;
}

// Whether the ray hits the point within its range and tMax. normal is the sphere's outward one, or faces the
// ray's origin on a disc; neither is of unit length.
public bool hitPoint(PointPlacement placement, PointRay local, uint point, uint shape, float tMax, out float t, out float3 normal)
{
    const Float4Table points = Float4Table(placement.points);
    const uint at = local.span * placement.count + point;
    float4 centre = points[at];

    if (placement.steps > 1)
        centre = lerp(centre, points[at + placement.count], local.fraction);

    const RayDesc ray = local.ray;
    const float3 towards = centre.xyz - ray.Origin;
    const float inverse = 1.0 / dot(ray.Direction, ray.Direction);
    const float middle = dot(towards, ray.Direction) * inverse;
    const float3 across = towards - middle * ray.Direction;
    const float room = centre.w * centre.w - dot(across, across);
    const float reach = shape == kPointShapeSphere ? sqrt(max(room, 0.0) * inverse) : 0.0;

    const float side = middle - reach >= ray.TMin ? -reach : reach;

    t = middle + side;
    // Not t * ray.Direction - towards, in which a small sphere far from the ray's origin is lost to rounding.
    normal = shape == kPointShapeSphere ? side * ray.Direction - across : -ray.Direction;
    return centre.w > 0.0 && room >= 0.0 && t >= ray.TMin && t <= tMax;
}

// The index among its geometry's points of one of a placement's.
public uint pointIndex(PointPlacement placement, uint point)
{
    const uint4 row = asuint(Float4Table(placement.points)[placement.steps * placement.count + point / 4]);
    const uint lane = point % 4;

    return lane < 2 ? (lane == 0 ? row.x : row.y) : (lane == 2 ? row.z : row.w);
}

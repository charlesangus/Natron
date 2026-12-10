module RasterPoint;

import UtilityTypes;
import Surface;
import RasterDraw;

// The points geometries a raster pass draws: Disc and Pixel points only, as a Sphere's outline is cheaper traced.

// Tracer::PointShape
public static const uint kRasterPointDisc = 0;
public static const uint kRasterPointPixel = 2;

// KernelRasterPointsParams in UtilityKernels.h mirrors this. A draw covers the points of instances of one
// geometry from firstPoint on, six vertices each. instances lists a placement in every other word. hitTables is
// GpuTracer::RasterScene::hitTables and origin the window pixel of the attachment's first texel, its column and its
// row in the window.
public struct RasterPointsParams
{
    // As VisibilityParams'.
    public float4 viewProjection0;
    public float4 viewProjection1;
    public float4 viewProjection2;
    public float4 viewProjection3;
    public float2 jitter;
    public float time;
    public uint firstPoint;
    // The attachment's width and height.
    public uint2 size;
    public uint2 instances;
    public uint firstInstance;
    // Non-zero when the texels where the surface is absent are left undrawn.
    public uint cutouts;
    public uint2 unused;
    public uint2 hitTables;
    public int2 origin;
};

public struct RasterPointVarying
{
    public float4 position : SV_Position;
    public nointerpolation uint placement : PLACEMENT;
    public nointerpolation uint point : POINT;
};

public struct RasterPointHit
{
    public bool hit;
    public float t;
    // As a traced point's hit carries its normal.
    public float2 normal;
};

// The ray's crossing of a point that drew a pixel, as PointHits.slang and PointPixels.slang find it. hit is whether
// the ray meets the point within tMax; t lies on the ray even when rounding says that it does not.
public RasterPointHit rasterPointHit(uint shape, float4 centre, InstanceFrame frame, float3 origin, float3 direction, float tMax)
{
    RasterPointHit result;

    if (shape == kRasterPointDisc) {
        const float3 o = origin.x * frame.w0.xyz + origin.y * frame.w1.xyz + origin.z * frame.w2.xyz + frame.w3.xyz;
        const float3 d = direction.x * frame.w0.xyz + direction.y * frame.w1.xyz + direction.z * frame.w2.xyz;
        const float3 towards = centre.xyz - o;
        const float middle = dot(towards, d) / dot(d, d);
        const float3 across = towards - middle * d;

        result.hit = centre.w > 0.0 && centre.w * centre.w - dot(across, across) >= 0.0 && middle >= 0.0 && middle <= tMax;
        result.t = middle;
        result.normal = encodePointNormal(normalize(-d));
    } else {
        const float3 world = transformRow(float4(centre.xyz, 1.0), frame.o0, frame.o1, frame.o2, frame.o3).xyz;
        const float along = dot(world - origin, direction);

        result.hit = along >= 0.0 && along <= tMax;
        result.t = along;
        result.normal = encodePointNormal(float3(dot(frame.o0.xyz, -direction), dot(frame.o1.xyz, -direction), dot(frame.o2.xyz, -direction)));
    }
    result.t = clamp(result.t, 0.0, tMax);
    return result;
}

// The lowest and highest normalized device coordinate that the sphere about a point reaches along one axis.
// centre and w are the clip coordinate and w of the sphere's centre, perObject and wPerObject their rates of
// change over object space.
float2 sphereBounds(float centre, float w, float3 perObject, float3 wPerObject, float radius, float apex)
{
    // The planes through the eye that touch the sphere; the discriminant is expanded so that a small sphere's is
    // not lost to rounding.
    const float middle = centre * w - radius * radius * dot(perObject, wPerObject);
    const float3 slope = w * perObject - centre * wPerObject;
    const float3 twist = cross(perObject, wPerObject);
    const float spread = radius * sqrt(max(dot(slope, slope) - radius * radius * dot(twist, twist), 0.0));
    return float2(middle - spread, middle + spread) / apex;
}

// A corner, of six, of a camera-facing quad over the texels a point may draw into: those the sphere about a disc
// covers, which holds the disc whichever way it faces, or the one texel that holds a pixel point's centre.
public RasterPointVarying rasterPointVertex(RasterPointsParams params, Float4Table points, Float4Table instanceTransforms,
                                            UintTable instanceMotion, Float4Table motionRows, GeometryTable geometries,
                                            uint vertex, uint instance)
{
    const Uint4Table tables = Uint4Table(params.hitTables);
    const uint placement = UintTable(params.instances)[2 * (params.firstInstance + instance)];
    const uint point = params.firstPoint + vertex / 6;
    const uint corner = vertex % 6;
    const bool right = corner == 1 || corner == 2 || corner == 4;
    const bool top = corner == 2 || corner == 4 || corner == 5;
    const GeometryRecord geometry = geometries[tables[1 + placement].x];
    const InstanceFrame frame = instanceFrame(instanceTransforms, instanceMotion, motionRows, placement, params.time);
    const float4 centre = pointAt(points, geometry, point, params.time);
    const float4 world = transformRow(float4(centre.xyz, 1.0), frame.o0, frame.o1, frame.o2, frame.o3);
    const float4 clip = transformRow(world, params.viewProjection0, params.viewProjection1, params.viewProjection2, params.viewProjection3);
    const float2 size = float2(params.size);
    float2 low = float2(0.0);
    float2 high = float2(0.0);

    if (tables[0].z == kRasterPointPixel) {
        const float2 texel = floor((clip.xy / clip.w * 0.5 + 0.5) * size);

        if (clip.w > 0.0 && texel.x >= 0.0 && texel.y >= 0.0 && texel.x < size.x && texel.y < size.y) {
            low = texel / size * 2.0 - 1.0;
            high = (texel + 1.0) / size * 2.0 - 1.0;
        }
    } else if (centre.w > 0.0) {
        const float4 x = transformRow(float4(frame.o0.xyz, 0.0), params.viewProjection0, params.viewProjection1, params.viewProjection2, params.viewProjection3);
        const float4 y = transformRow(float4(frame.o1.xyz, 0.0), params.viewProjection0, params.viewProjection1, params.viewProjection2, params.viewProjection3);
        const float4 z = transformRow(float4(frame.o2.xyz, 0.0), params.viewProjection0, params.viewProjection1, params.viewProjection2, params.viewProjection3);
        const float3 wPerObject = float3(x.w, y.w, z.w);
        const float reach = centre.w * length(wPerObject);

        if (clip.w > reach) {
            // The fragments' rays go through the texels' centres plus jitter, which takes the points back by it.
            const float2 offset = -params.jitter;
            const float apex = clip.w * clip.w - reach * reach;
            const float2 boundsX = sphereBounds(clip.x + offset.x * clip.w, clip.w, float3(x.x, y.x, z.x) + offset.x * wPerObject, wPerObject, centre.w, apex);
            const float2 boundsY = sphereBounds(clip.y + offset.y * clip.w, clip.w, float3(x.y, y.y, z.y) + offset.y * wPerObject, wPerObject, centre.w, apex);
            const float2 texel = 2.0 / size;

            low = clamp(float2(boundsX.x, boundsY.x) - texel, -1.0, 1.0);
            high = clamp(float2(boundsX.y, boundsY.y) + texel, -1.0, 1.0);
        } else if (clip.w > -reach) {
            low = float2(-1.0);
            high = float2(1.0);
        }
    }

    RasterPointVarying o;
    o.position = float4(right ? high.x : low.x, top ? high.y : low.y, 0.5, 1.0);
    o.placement = placement;
    o.point = point;
    return o;
}

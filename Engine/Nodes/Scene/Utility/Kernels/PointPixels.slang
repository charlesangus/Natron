import UtilityTypes;
import Surface;

// Draws Pixel points into camera rays' hits: a ray takes the nearest point whose centre lies in its pixel at
// the ray's time, when it is nearer than the surface the ray already hit. Additive points leave the hits alone:
// a ray sums all of them nearer than its surface. The host bins the points by the
// pixels their centres cross over the shutter, so a ray looks only at its own pixel's candidates.

// KernelPointPixelsParams in UtilityKernels.h mirrors this.
struct PointPixelsParams
{
    // The rays, the screen positions each candidate has, whether the points are additive, unused.
    uint4 counts;
    // The frame's window: x, y, width, height, in pixels.
    int4 window;
    // The tile the rays cover: x, y, width, height.
    int4 tile;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> hitSurface;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::binding(3, 0)]] StructuredBuffer<uint2> tableAddresses;
// Per candidate: its geometry, instance and point, and its first entry in pointScreens.
[[vk::binding(4, 0)]] StructuredBuffer<uint4> pointCandidates;
// Per candidate, its centre in the frame's pixels at each of counts.y times spread evenly over the shutter;
// NaN behind the camera.
[[vk::binding(5, 0)]] StructuredBuffer<float2> pointScreens;
// The candidates of the window's pixel p, by row, are pixelCandidates[pixelOffsets[p]] up to pixelOffsets[p + 1].
[[vk::binding(6, 0)]] StructuredBuffer<uint> pixelOffsets;
[[vk::binding(7, 0)]] StructuredBuffer<uint> pixelCandidates;
[[vk::binding(8, 0)]] StructuredBuffer<PointPixelsParams> params;
// Per ray, what additive points add to its colour and alpha; unused otherwise.
[[vk::binding(9, 0)]] RWStructuredBuffer<float4> additiveColor;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property UintTable instanceMotion { get { return UintTable(tableAddresses[kTableInstanceMotion]); } }
property Float4Table motionRows { get { return Float4Table(tableAddresses[kTableMotionRows]); } }

float2 screenAt(uint first, uint steps, float time)
{
    float2 screen = pointScreens[first];

    if (steps > 1) {
        uint span;
        float fraction;
        motionSpan(time, steps, span, fraction);
        screen = lerp(pointScreens[first + span], pointScreens[first + span + 1], fraction);
    }
    return screen;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityPointPixels(uint3 id : SV_DispatchThreadID)
{
    const PointPixelsParams p = params[0];
    const uint count = p.counts.x;

    if (id.x >= count)
        return;

    const int pixelX = p.tile.x + int(id.x % uint(p.tile.z));
    const int pixelY = p.tile.y + int(id.x / uint(p.tile.z));
    const int column = pixelX - p.window.x;
    const int row = pixelY - p.window.y;

    if (column < 0 || row < 0 || column >= p.window.z || row >= p.window.w)
        return;

    const uint pixel = uint(row) * uint(p.window.z) + uint(column);
    const float3 origin = float3(rays[kRayOriginX * count + id.x], rays[kRayOriginY * count + id.x], rays[kRayOriginZ * count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * count + id.x], rays[kRayDirectionY * count + id.x], rays[kRayDirectionZ * count + id.x]);
    const float tMin = rays[kRayTMin * count + id.x];
    const float tMax = rays[kRayTMax * count + id.x];
    const float time = rays[kRayTime * count + id.x];
    float nearest = hitSurface[kHitT * count + id.x];
    const bool additive = p.counts.z != 0;
    float4 sum = float4(0.0);
    bool found = false;
    uint4 best = uint4(0u);
    float3 facing = float3(0.0, 0.0, 1.0);

    for (uint c = pixelOffsets[pixel]; c < pixelOffsets[pixel + 1]; ++c) {
        const uint4 candidate = pointCandidates[pixelCandidates[c]];
        const float2 screen = screenAt(candidate.w, p.counts.y, time);

        if (floor(screen.x) == float(pixelX) && floor(screen.y) == float(pixelY)) {
            const GeometryRecord geometry = geometries[candidate.x];
            const InstanceFrame frame = instanceFrame(instanceTransforms, instanceMotion, motionRows, candidate.y, time);
            const float3 centre = transformRow(float4(pointAt(points, geometry, candidate.z, time).xyz, 1.0), frame.o0, frame.o1, frame.o2, frame.o3).xyz;
            const float t = dot(centre - origin, direction);

            const bool visible = t >= tMin && t <= tMax && t < nearest;

            if (visible && additive) {
                const float4 color = surfaceColor(colors, triangles, geometry, candidate.z, 0.0, 0.0);

                sum += float4(color.xyz * color.w, color.w);
            } else if (visible) {
                nearest = t;
                found = true;
                best = candidate;
                // Towards the ray, in the instance's object space, as a traced point's hit carries its normal.
                facing = float3(dot(frame.o0.xyz, -direction), dot(frame.o1.xyz, -direction), dot(frame.o2.xyz, -direction));
            }
        }
    }

    if (additive) {
        additiveColor[id.x] = sum;
    } else if (found) {
        const float2 packed = encodePointNormal(facing);

        hitSurface[kHitT * count + id.x] = nearest;
        hitSurface[kHitU * count + id.x] = packed.x;
        hitSurface[kHitV * count + id.x] = packed.y;
        hitIds[kHitGeometry * count + id.x] = best.x;
        hitIds[kHitInstance * count + id.x] = best.y;
        hitIds[kHitPrimitive * count + id.x] = best.z;
    }
}

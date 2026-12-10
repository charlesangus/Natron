import UtilityTypes;
import Texture;
import Project3D;
import Surface;

// Draws Pixel points into camera rays' hits: a ray takes the nearest point whose centre lies in its pixel at
// the ray's time, when it is nearer than the surface the ray already hit. Additive points leave the hits alone:
// a ray sums all of them nearer than its surface. The host bins the points by the
// cells their centres cross over the shutter, so a ray looks only at its own cell's candidates.

// KernelPointPixelsParams in UtilityKernels.h mirrors this.
struct PointPixelsParams
{
    // The rays, the screen positions each candidate has, the kPointPixels flags, and the base-2 logarithm of a
    // cell's size in pixels.
    uint4 counts;
    // The frame's window: x, y, width, height, in pixels.
    int4 window;
    // The tile the rays cover: x, y, width, height.
    int4 tile;
    // As ResolveParams has it.
    float4 pixelFootprint;
};

// PointPixelsParams::counts.z.
static const uint kPointPixelsAdditive = 1;
// Materials may leave holes, where a point is not drawn.
static const uint kPointPixelsHoles = 2;

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> hitSurface;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::binding(3, 0)]] StructuredBuffer<uint2> tableAddresses;
// Per candidate: its geometry, instance and point, and its first entry in pointScreens.
[[vk::binding(4, 0)]] StructuredBuffer<uint4> pointCandidates;
// Per candidate, its centre in the frame's pixels at each of counts.y times spread evenly over the shutter;
// NaN behind the camera.
[[vk::binding(5, 0)]] StructuredBuffer<float2> pointScreens;
// The candidates of the window's cell c, by row, are pixelCandidates[pixelOffsets[c]] up to pixelOffsets[c + 1].
[[vk::binding(6, 0)]] StructuredBuffer<uint> pixelOffsets;
[[vk::binding(7, 0)]] StructuredBuffer<uint> pixelCandidates;
[[vk::binding(8, 0)]] StructuredBuffer<PointPixelsParams> params;
// Per ray, what additive points add to its colour and alpha; unused otherwise.
[[vk::binding(9, 0)]] RWStructuredBuffer<float4> additiveColor;
[[vk::binding(10, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(11, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(12, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(13, 0)]] StructuredBuffer<ProjectionRecord> projections;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property Float2Table sts { get { return Float2Table(tableAddresses[kTableSts]); } }
property TexelTable texels { get { return TexelTable(tableAddresses[kTableTexels]); } }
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

    const uint shift = p.counts.w;
    const uint cell = (uint(row) >> shift) * ((uint(p.window.z - 1) >> shift) + 1) + (uint(column) >> shift);
    const float3 origin = float3(rays[kRayOriginX * count + id.x], rays[kRayOriginY * count + id.x], rays[kRayOriginZ * count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * count + id.x], rays[kRayDirectionY * count + id.x], rays[kRayDirectionZ * count + id.x]);
    const float tMin = rays[kRayTMin * count + id.x];
    const float tMax = rays[kRayTMax * count + id.x];
    const float time = rays[kRayTime * count + id.x];
    float nearest = hitSurface[kHitT * count + id.x];
    const bool additive = (p.counts.z & kPointPixelsAdditive) != 0;
    const bool holes = (p.counts.z & kPointPixelsHoles) != 0;
    float4 sum = float4(0.0);
    bool found = false;
    uint4 best = uint4(0u);
    float2 bestNormal = float2(0.0);

    for (uint c = pixelOffsets[cell]; c < pixelOffsets[cell + 1]; ++c) {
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
                // Towards the ray, in the instance's object space, as a traced point's hit carries its normal.
                const float2 normal = encodePointNormal(float3(dot(frame.o0.xyz, -direction), dot(frame.o1.xyz, -direction), dot(frame.o2.xyz, -direction)));
                const MaterialRecord material = materials[geometry.materialIndex];
                bool drawn = true;

                if (holes && mayLeaveHoles(material))
                    drawn = !surfaceAbsent(colors, triangles, points, instanceTransforms, instanceMotion, motionRows, sts, textureBindings, images,
                                           texels, projections, geometry, material, candidate.y, candidate.z, normal.x, normal.y,
                                           origin + t * direction, direction, lerp(p.pixelFootprint.x, p.pixelFootprint.y, t / tMax), time);
                if (drawn) {
                    nearest = t;
                    found = true;
                    best = candidate;
                    bestNormal = normal;
                }
            }
        }
    }

    if (additive) {
        additiveColor[id.x] = sum;
    } else if (found) {
        hitSurface[kHitT * count + id.x] = nearest;
        hitSurface[kHitU * count + id.x] = bestNormal.x;
        hitSurface[kHitV * count + id.x] = bestNormal.y;
        hitIds[kHitGeometry * count + id.x] = best.x;
        hitIds[kHitInstance * count + id.x] = best.y;
        hitIds[kHitPrimitive * count + id.x] = best.z;
    }
}

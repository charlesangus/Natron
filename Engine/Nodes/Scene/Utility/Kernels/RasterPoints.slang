import UtilityTypes;
import Texture;
import Project3D;
import Surface;
import RasterDraw;
import RasterPoint;

// Draws Disc and Pixel points into the visibility buffer triangles are drawn into, the point's index standing for
// the triangle's.

// KernelCutoutFrame in UtilityKernels.h mirrors this: the pass's camera rays as RasterHits makes them, and
// a pixel's world width on the near plane and on the far plane.
struct CutoutFrame
{
    float3 nearAtCentre;
    float jitterX;
    float3 nearPerX;
    float jitterY;
    float3 nearPerY;
    int windowWidth;
    float3 farAtCentre;
    int windowHeight;
    float3 farPerX;
    uint padding0;
    float3 farPerY;
    uint padding1;
    float4 pixelFootprint;
};

[[vk::binding(0, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(1, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(2, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(3, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(4, 0)]] StructuredBuffer<ProjectionRecord> projections;
[[vk::binding(5, 0)]] StructuredBuffer<CutoutFrame> frames;
[[vk::push_constant]] ConstantBuffer<RasterPointsParams> params;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property Float2Table sts { get { return Float2Table(tableAddresses[kTableSts]); } }
property TexelTable texels { get { return TexelTable(tableAddresses[kTableTexels]); } }
property UintTable instanceMotion { get { return UintTable(tableAddresses[kTableInstanceMotion]); } }
property Float4Table motionRows { get { return Float4Table(tableAddresses[kTableMotionRows]); } }

struct PointFragment
{
    uint2 ids : SV_Target;
    float depth : SV_Depth;
};

[shader("vertex")]
RasterPointVarying rasterPointsVertex(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    return rasterPointVertex(params, points, instanceTransforms, instanceMotion, motionRows, geometries, vertex, instance);
}

// The depth is that of the ray's crossing, as a triangle's is at the texel's centre.
[shader("fragment")]
PointFragment rasterPointsFragment(RasterPointVarying input)
{
    const CutoutFrame frame = frames[0];
    const GeometryRecord geometry = geometries[Uint4Table(params.hitTables)[1 + input.placement].x];
    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY,
              float2(frame.jitterX, frame.jitterY), int2(frame.windowWidth, frame.windowHeight),
              params.origin + int2(input.position.xy), origin, direction, tMax);

    const InstanceFrame placed = instanceFrame(instanceTransforms, instanceMotion, motionRows, input.placement, params.time);
    const RasterPointHit hit = rasterPointHit(Uint4Table(params.hitTables)[0].z, pointAt(points, geometry, input.point, params.time), placed,
                                              origin, direction, tMax);
    bool drawn = hit.hit;

    if (drawn && params.cutouts != 0) {
        const MaterialRecord material = materials[geometry.materialIndex];

        if (mayLeaveHoles(material)) {
            const float width = lerp(frame.pixelFootprint.x, frame.pixelFootprint.y, hit.t / tMax);

            drawn = !surfaceAbsent(colors, triangles, points, instanceTransforms, instanceMotion, motionRows, sts, textureBindings, images,
                                   texels, projections, geometry, material, input.placement, input.point, hit.normal.x, hit.normal.y,
                                   origin + hit.t * direction, direction, width, params.time);
        }
    }
    if (!drawn)
        discard;

    const float4 clip = transformRow(float4(origin + hit.t * direction, 1.0), params.viewProjection0, params.viewProjection1,
                                     params.viewProjection2, params.viewProjection3);
    PointFragment o;
    o.ids = uint2(input.placement, input.point);
    o.depth = clip.z / clip.w;
    return o;
}

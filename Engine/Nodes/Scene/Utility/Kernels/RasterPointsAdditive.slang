import UtilityTypes;
import Surface;
import RasterDraw;
import RasterPoint;

// Sums the colour and the opacity of every additive Disc or Pixel point that each texel's camera ray passes through
// in front of the surface it hit.

// KernelCutoutFrame in UtilityKernels.h mirrors this: the pass's camera rays as RasterHits makes them, then the
// values each of the batch's arrays holds and the window's row its first one is in.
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
    uint count;
    float3 farPerY;
    int batchRow;
    float4 pixelFootprint;
};

[[vk::binding(0, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(1, 0)]] StructuredBuffer<float> hitValues;
[[vk::binding(2, 0)]] StructuredBuffer<CutoutFrame> frames;
[[vk::push_constant]] ConstantBuffer<RasterPointsParams> params;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property UintTable instanceMotion { get { return UintTable(tableAddresses[kTableInstanceMotion]); } }
property Float4Table motionRows { get { return Float4Table(tableAddresses[kTableMotionRows]); } }

[shader("vertex")]
RasterPointVarying additivePointsVertex(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    return rasterPointVertex(params, points, instanceTransforms, instanceMotion, motionRows, geometries, vertex, instance);
}

[shader("fragment")]
float4 additivePointsFragment(RasterPointVarying input) : SV_Target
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
    const int2 pixel = params.origin + int2(input.position.xy);
    const uint at = uint(pixel.y - frame.batchRow) * uint(frame.windowWidth) + uint(pixel.x);

    if (!hit.hit || hit.t >= hitValues[kHitT * frame.count + at])
        discard;

    const float4 color = surfaceColor(colors, triangles, geometry, input.point, 0.0, 0.0);
    return float4(color.xyz * color.w, color.w);
}

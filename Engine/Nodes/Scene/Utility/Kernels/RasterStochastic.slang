import UtilityTypes;
import RasterDraw;

// KernelStochasticParams in UtilityKernels.h mirrors this. One draw covers the instances of one geometry, six
// vertices a triangle, from the raster scene's instances table at firstInstance on; tables is its hit tables, as
// RasterHits reads them. viewProjection is VisibilityParams', without the jitter; origin is the window pixel of
// the attachment's first texel, size the attachment's, and pad how many pixels each hull is widened by.
struct StochasticParams
{
    float4 viewProjection0;
    float4 viewProjection1;
    float4 viewProjection2;
    float4 viewProjection3;
    uint2 instances;
    uint2 tables;
    int2 origin;
    uint firstInstance;
    float pad;
    uint2 size;
};

[[vk::binding(0, 0)]] StructuredBuffer<StochasticFrame> frames;
[[vk::push_constant]] ConstantBuffer<StochasticParams> params;

struct StochasticVarying
{
    float4 position : SV_Position;
    nointerpolation uint placement : PLACEMENT;
    nointerpolation uint primitive : PRIMITIVE;
};

struct StochasticOutput
{
    uint2 ids : SV_Target;
    float depth : SV_Depth;
};

// The two triangles of a hull's box, as corners numbered by their high x and high y bits.
static const uint kHullCorners[6] = { 0, 1, 2, 2, 1, 3 };
// Times sampled per step of the motion. While a step turns by at most a quarter of a circle, a corner's path
// between two of them strays from the chord joining them by under 3% of its length, which the margin covers.
static const uint kHullTimesPerStep = 8;
static const float kHullMargin = 0.03;

// The screen box of the triangle's corners at times spread over the shutter, widened by the pixel filter and the
// bulge of a turn between them. A corner at or before the near plane has no place on the screen, so its hull is
// the whole attachment and the fragments' own ray test decides.
[shader("vertex")]
StochasticVarying stochasticVertex(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const uint triangle = vertex / 6;
    const UintTable instances = UintTable(params.instances);
    const uint drawn = instances[2 * (params.firstInstance + instance)];
    const Uint4Table tables = Uint4Table(params.tables);
    const uint4 placement = tables[1 + drawn];
    const uint pointSteps = tables[placement.z + 1].y;
    const uint transformSteps = asuint(Float4Table(tables[0].xy)[placement.y].x);
    const uint steps = max(max(pointSteps, transformSteps), 1u);
    const uint times = (steps - 1) * kHullTimesPerStep;

    float2 low = float2(1.0e30, 1.0e30);
    float2 high = float2(-1.0e30, -1.0e30);
    bool behind = false;
    for (uint i = 0; i <= times; ++i) {
        float3 corners[3];
        worldCorners(tables, times > 0 ? float(i) / float(times) : 0.5, placement, triangle, corners);
        for (uint c = 0; c < 3; ++c) {
            const float4 clip = transformRow(float4(corners[c], 1.0), params.viewProjection0, params.viewProjection1,
                                             params.viewProjection2, params.viewProjection3);
            if (clip.w <= 0.0 || clip.z < 0.0) {
                behind = true;
            } else {
                const float2 ndc = clip.xy / clip.w;
                low = min(low, ndc);
                high = max(high, ndc);
            }
        }
    }
    if (behind) {
        low = float2(-1.0, -1.0);
        high = float2(1.0, 1.0);
    } else {
        const float2 margin = 2.0 * params.pad / float2(params.size) + (times > 0 ? kHullMargin * (high - low) : float2(0.0, 0.0));
        low = clamp(low - margin, -2.0, 2.0);
        high = clamp(high + margin, -2.0, 2.0);
    }

    const uint corner = kHullCorners[vertex % 6];
    StochasticVarying o;
    o.position = float4((corner & 1) != 0 ? high.x : low.x, (corner & 2) != 0 ? high.y : low.y, 0.0, 1.0);
    o.placement = drawn;
    o.primitive = triangle;
    return o;
}

// Runs for every sample the hull covers, at the sample's own time and ray as stochasticSample() gives them: the
// triangle where it is then, if the ray hits it, at the depth along the ray, so the nearest surface at each
// sample's time wins.
[shader("fragment")]
StochasticOutput stochasticFragment(StochasticVarying input, uint sample : SV_SampleIndex)
{
    const StochasticFrame frame = frames[0];
    const int2 pixel = params.origin + int2(floor(input.position.xy));
    float time;
    float2 offset;
    float weight;
    stochasticSample(frame, pixel, sample, time, offset, weight);

    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY, offset,
              int2(frame.windowWidth, frame.windowHeight), pixel, origin, direction, tMax);

    const Uint4Table tables = Uint4Table(params.tables);
    float3 corners[3];
    worldCorners(tables, time, tables[1 + input.placement], input.primitive, corners);

    float t;
    if (!triangleHit(origin, direction, tMax, corners[0], corners[1], corners[2], t))
        discard;

    StochasticOutput o;
    o.ids = uint2(input.placement, input.primitive);
    o.depth = t / tMax;
    return o;
}

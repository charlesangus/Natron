module RasterDraw;

import UtilityTypes;
import PixelSampling;

// KernelVisibilityParams in UtilityKernels.h mirrors this. One draw covers the instances of one geometry: its
// triangles come from the index buffer the draw binds, and each instance's entry in the instances table, from
// the draw's first instance on, holds the placement a hit reports and the first row of its transform in rows.
//
// A transform's first row holds its step count in x: 0 for an instance that holds still, followed by the four
// rows of its row-vector object-to-world matrix, or two or more, followed by that many steps as stepAtTime()
// reads them. A deforming geometry's points hold pointSteps steps of pointCount points, one after another.
public struct VisibilityParams
{
    // The rows of the row-vector view-projection, into Vulkan's clip space: y runs down the attachment and depth
    // from 0 at the near plane to w at the far one.
    public float4 viewProjection0;
    public float4 viewProjection1;
    public float4 viewProjection2;
    public float4 viewProjection3;
    // The pass's sub-pixel offset in normalized device coordinates, applied after the projection so that it moves
    // every depth alike.
    public float2 jitter;
    // From 0 at the shutter's opening to 1 at its closing, as a ray's time.
    public float time;
    public uint pointCount;
    public uint2 points;
    public uint2 instances;
    public uint2 rows;
    public uint pointSteps;
    public uint unused;
};

public struct VisibilityVarying
{
    public float4 position : SV_Position;
    public nointerpolation uint placement : PLACEMENT;
};

float3 pointAt(FloatTable points, uint index)
{
    return float3(points[3 * index], points[3 * index + 1], points[3 * index + 2]);
}

void objectToWorld(Float4Table rows, uint first, float time, out float4 o0, out float4 o1, out float4 o2, out float4 o3)
{
    if (asuint(rows[first].x) == 0) {
        o0 = rows[first + 1];
        o1 = rows[first + 2];
        o2 = rows[first + 3];
        o3 = rows[first + 4];
    } else {
        float4 w0, w1, w2, w3;
        composeStep(stepAtTime(rows, first, time), o0, o1, o2, o3, w0, w1, w2, w3);
    }
}

public VisibilityVarying visibilityVertexOf(VisibilityParams params, uint vertex, uint instance)
{
    const UintTable instances = UintTable(params.instances);
    const uint placement = instances[2 * instance];
    const uint first = instances[2 * instance + 1];

    const FloatTable points = FloatTable(params.points);
    float3 local;
    if (params.pointSteps > 1) {
        uint span;
        float fraction;
        motionSpan(params.time, params.pointSteps, span, fraction);
        const uint from = span * params.pointCount + vertex;
        local = lerp(pointAt(points, from), pointAt(points, from + params.pointCount), fraction);
    } else {
        local = pointAt(points, vertex);
    }

    float4 o0, o1, o2, o3;
    objectToWorld(Float4Table(params.rows), first, params.time, o0, o1, o2, o3);
    const float4 world = transformRow(float4(local, 1.0), o0, o1, o2, o3);
    float4 clip = transformRow(world, params.viewProjection0, params.viewProjection1, params.viewProjection2,
                               params.viewProjection3);
    clip.xy += params.jitter * clip.w;

    VisibilityVarying o;
    o.position = clip;
    o.placement = placement;
    return o;
}

// The camera ray through a window pixel's centre plus jitter, in pixels, as RayGen's frustumRay() makes it:
// from the near plane to the far one, whose points at the window's centre and steps per unit of normalized
// device coordinates the six vectors give.
public void cameraRay(float3 nearAtCentre, float3 nearPerX, float3 nearPerY, float3 farAtCentre, float3 farPerX, float3 farPerY,
                      float2 jitter, int2 window, int2 pixel, out float3 origin, out float3 direction, out float tMax)
{
    const float ndcX = 2.0 * (float(pixel.x) + 0.5 + jitter.x) / float(window.x) - 1.0;
    const float ndcY = 2.0 * (float(pixel.y) + 0.5 + jitter.y) / float(window.y) - 1.0;
    origin = nearAtCentre + ndcX * nearPerX + ndcY * nearPerY;
    const float3 end = farAtCentre + ndcX * farPerX + ndcY * farPerY;
    const float3 span = end - origin;
    tMax = length(span);
    direction = span / tMax;
}

// The triangle's corners in world space at a time, as visibilityVertexOf() places them. tables is
// GpuTracer::RasterScene::hitTables, in uint4 rows: a header holding the address of the transforms; then one
// row per placement, its dense geometry index, the first row of its transform and the row of its geometry's
// record; then two rows per drawn geometry, the addresses of its points and of its triangles, then its point
// count and point steps.
public void worldCorners(Uint4Table tables, float time, uint4 placement, uint primitive, out float3 corners[3])
{
    const uint4 header = tables[0];
    const uint4 where = tables[placement.z];
    const uint4 counts = tables[placement.z + 1];
    const FloatTable points = FloatTable(where.xy);
    const UintTable triangles = UintTable(where.zw);

    float4 o0, o1, o2, o3;
    objectToWorld(Float4Table(header.xy), placement.y, time, o0, o1, o2, o3);

    uint span = 0;
    float fraction = 0.0;
    if (counts.y > 1)
        motionSpan(time, counts.y, span, fraction);
    for (uint c = 0; c < 3; ++c) {
        const uint index = triangles[3 * primitive + c];
        float3 local;
        if (counts.y > 1) {
            const uint from = span * counts.x + index;
            local = lerp(pointAt(points, from), pointAt(points, from + counts.x), fraction);
        } else {
            local = pointAt(points, index);
        }
        corners[c] = transformRow(float4(local, 1.0), o0, o1, o2, o3).xyz;
    }
}

// The ray's crossing of the triangle's plane, with barycentrics as a ray query reports them. The raster's
// coverage decided that the ray hits this triangle, so a crossing just past an edge by rounding is pulled back
// onto it; only a ray along the plane misses.
public bool planeHit(float3 origin, float3 direction, float tMax, float3 p0, float3 p1, float3 p2, out float t, out float2 barycentrics)
{
    t = 0.0;
    barycentrics = float2(0.0);
    const float3 e1 = p1 - p0;
    const float3 e2 = p2 - p0;
    const float3 pv = cross(direction, e2);
    const float determinant = dot(e1, pv);
    if (determinant == 0.0 || isnan(determinant))
        return false;
    const float inverse = 1.0 / determinant;
    const float3 s = origin - p0;
    const float3 q = cross(s, e1);
    float u = max(dot(s, pv) * inverse, 0.0);
    float v = max(dot(direction, q) * inverse, 0.0);
    const float sum = u + v;
    if (sum > 1.0) {
        u /= sum;
        v /= sum;
    }
    t = clamp(dot(e2, q) * inverse, 0.0, tMax);
    barycentrics = float2(u, v);
    return true;
}

// KernelStochasticFrame in UtilityKernels.h mirrors this: what RasterStochastic's fragments and
// RasterHitsStochastic share to make the same ray for each sample of a pixel. Each of the frame's passes draws
// samples samples a pixel; the six vectors are cameraRay()'s, seed is the frame's sampling seed, and filter
// and filterWidth are the pixel filter's, as KernelPixelFilter numbers them and in pixels.
public struct StochasticFrame
{
    public float3 nearAtCentre;
    public uint seed;
    public float3 nearPerX;
    public uint pass;
    public float3 nearPerY;
    public uint passes;
    public float3 farAtCentre;
    public uint samples;
    public float3 farPerX;
    public uint filter;
    public float3 farPerY;
    public float filterWidth;
    public int windowWidth;
    public int windowHeight;
    public uint padding0;
    public uint padding1;
};

// Vulkan's standard sample positions, used only as a pattern spread evenly over a pixel: the hull covers whole
// pixels, so where the device puts its samples never decides which ray a sample takes.
float2 standardSamplePosition(uint samples, uint index)
{
    static const float2 two[2] = { float2(0.75, 0.75), float2(0.25, 0.25) };
    static const float2 four[4] = { float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875) };
    static const float2 eight[8] = { float2(0.5625, 0.3125), float2(0.4375, 0.6875), float2(0.8125, 0.5625), float2(0.3125, 0.1875),
                                     float2(0.1875, 0.8125), float2(0.0625, 0.4375), float2(0.6875, 0.9375), float2(0.9375, 0.0625) };
    static const float2 sixteen[16] = { float2(0.5625, 0.5625), float2(0.4375, 0.3125), float2(0.3125, 0.625), float2(0.75, 0.4375),
                                        float2(0.1875, 0.375), float2(0.625, 0.8125), float2(0.8125, 0.6875), float2(0.6875, 0.1875),
                                        float2(0.375, 0.875), float2(0.5, 0.0625), float2(0.25, 0.125), float2(0.125, 0.75),
                                        float2(0.0, 0.5), float2(0.9375, 0.25), float2(0.875, 0.9375), float2(0.0625, 0.0) };
    switch (samples) {
    case 2:
        return two[index & 1];
    case 4:
        return four[index & 3];
    case 8:
        return eight[index & 7];
    case 16:
        return sixteen[index & 15];
    default:
        return float2(0.5, 0.5);
    }
}

// The time, sub-pixel offset and filter weight of a window pixel's sample in the frame's pass. Over the passes
// each pixel takes every one of the passes * samples strata of the shutter once, in an order of its own; each
// pass turns the sample pattern by an offset of the pixel's own, so its positions stay spread over the filter.
public void stochasticSample(StochasticFrame frame, int2 pixel, uint sample, out float time, out float2 offset, out float weight)
{
    const uint key = pcgHash((uint(pixel.y) * uint(frame.windowWidth) + uint(pixel.x)) ^ frame.seed);
    const uint total = max(frame.passes * frame.samples, 1u);
    time = (float(permute(frame.pass * frame.samples + sample, total, key)) + 0.5) / float(total);

    const uint turn = pcgHash(key ^ (frame.pass * 0x9e3779b9u));
    const float2 rotation = float2(unitFloat(turn), unitFloat(pcgHash(turn ^ 0x68e31da4u)));
    const float2 position = frac(standardSamplePosition(frame.samples, sample) + rotation);
    offset = (position - 0.5) * frame.filterWidth;
    weight = filterWeight(position.x, frame.filter) * filterWeight(position.y, frame.filter);
}

// Whether the ray hits the triangle between 0 and tMax, at t. Edges count as inside, so the triangles either side
// of one leave no sample between them uncovered.
public bool triangleHit(float3 origin, float3 direction, float tMax, float3 p0, float3 p1, float3 p2, out float t)
{
    t = 0.0;
    const float3 e1 = p1 - p0;
    const float3 e2 = p2 - p0;
    const float3 pv = cross(direction, e2);
    const float determinant = dot(e1, pv);
    if (determinant == 0.0 || isnan(determinant))
        return false;
    const float inverse = 1.0 / determinant;
    const float3 s = origin - p0;
    const float u = dot(s, pv) * inverse;
    if (u < 0.0 || u > 1.0)
        return false;
    const float3 q = cross(s, e1);
    const float v = dot(direction, q) * inverse;
    if (v < 0.0 || u + v > 1.0)
        return false;
    t = dot(e2, q) * inverse;
    return t >= 0.0 && t <= tMax;
}

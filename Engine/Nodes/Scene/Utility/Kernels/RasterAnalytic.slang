import UtilityTypes;
import RasterDraw;
import AnalyticCoverage;

// KernelAnalyticParams in UtilityKernels.h mirrors this. One draw covers the instances of one geometry from the
// instances table's entry firstInstance on, in VisibilityParams' layout, drawing spans hulls a triangle, six
// vertices each: hull h of a draw is span h % spans of triangle h / spans. tables is the raster scene's hit tables,
// as RasterHits reads them. viewProjection is VisibilityParams', without the jitter; origin is the window pixel of
// the attachment's first texel, size the attachment's, and pad how many pixels each hull is widened by, which must
// reach every jitter of a pixel. With movingOnly non-zero, the triangles of placements that hold still draw no hull.
//
// The attachment's texel at column x and row y owns entry y * size.x + x of counts, and slots entries from
// (y * size.x + x) * AnalyticFrame::slots on of keys and masks, two words each: a triangle's placement and
// index in keys, its time mask in masks. Before the draw, counts and masks hold zeros and keys kNoHit.
struct AnalyticParams
{
    float4 viewProjection0;
    float4 viewProjection1;
    float4 viewProjection2;
    float4 viewProjection3;
    uint2 instances;
    uint2 tables;
    int2 origin;
    uint2 size;
    uint firstInstance;
    uint spans;
    float pad;
    uint movingOnly;
};

[[vk::binding(0, 0)]] StructuredBuffer<AnalyticFrameTables> frames;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> counts;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> keys;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> masks;
// The number of texels whose list ran out of slots, then non-zero once a triangle whose hull reaches the near
// plane covered a texel: its rays met the triangle's plane on either side of the camera, so the masks are not to
// be trusted there.
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> overflow;
[[vk::push_constant]] ConstantBuffer<AnalyticParams> params;

struct AnalyticVarying
{
    float4 position : SV_Position;
    nointerpolation uint placement : PLACEMENT;
    nointerpolation uint primitive : PRIMITIVE;
    nointerpolation uint span : SPAN;
    nointerpolation uint behind : BEHIND;
};

static const uint kHullCorners[6] = { 0, 1, 2, 2, 1, 3 };

// The screen box of a triangle's corners at both ends of its span. Between them each corner moves along a line in
// world space, whose projection is a segment, so the box holds the triangle throughout. A corner at or before the
// near plane has no place on the screen, so its hull is the whole attachment.
[shader("vertex")]
AnalyticVarying analyticVertex(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const uint spans = max(params.spans, 1u);
    const uint hull = vertex / 6;
    const uint triangle = hull / spans;
    const uint span = hull % spans;
    const UintTable instances = UintTable(params.instances);
    const uint drawn = instances[2 * (params.firstInstance + instance)];
    const Uint4Table tables = Uint4Table(params.tables);
    const uint4 placement = tables[1 + drawn];

    if (params.movingOnly != 0 && !placementMoves(tables, placement)) {
        AnalyticVarying culled;
        culled.position = float4(0.0, 0.0, -1.0, 1.0);
        culled.placement = drawn;
        culled.primitive = triangle;
        culled.span = span;
        culled.behind = 0;
        return culled;
    }

    float2 low = float2(1.0e30, 1.0e30);
    float2 high = float2(-1.0e30, -1.0e30);
    float nearest = 1.0;
    bool behind = false;
    for (uint end = 0; end < 2; ++end) {
        float3 corners[3];
        worldCorners(tables, float(span + end) / float(spans), placement, triangle, corners);
        for (uint c = 0; c < 3; ++c) {
            const float4 clip = transformRow(float4(corners[c], 1.0), params.viewProjection0, params.viewProjection1,
                                             params.viewProjection2, params.viewProjection3);
            if (clip.w <= 0.0 || clip.z < 0.0) {
                behind = true;
            } else {
                const float2 ndc = clip.xy / clip.w;
                low = min(low, ndc);
                high = max(high, ndc);
                nearest = min(nearest, clip.z / clip.w);
            }
        }
    }
    if (behind) {
        low = float2(-1.0, -1.0);
        high = float2(1.0, 1.0);
        nearest = 0.0;
    } else {
        const float2 margin = 2.0 * params.pad / float2(params.size);
        low = clamp(low - margin, -2.0, 2.0);
        high = clamp(high + margin, -2.0, 2.0);
    }

    const uint corner = kHullCorners[vertex % 6];
    AnalyticVarying o;
    o.position = float4((corner & 1) != 0 ? high.x : low.x, (corner & 2) != 0 ? high.y : low.y, clamp(nearest, 0.0, 1.0), 1.0);
    o.placement = drawn;
    o.primitive = triangle;
    o.span = span;
    o.behind = behind ? 1 : 0;
    return o;
}

// det(a + u b, c + u e, d) as x + y u + z u^2.
float3 edgePolynomial(float3 a, float3 b, float3 c, float3 e, float3 d)
{
    return float3(dot(cross(a, c), d), dot(cross(a, e) + cross(b, c), d), dot(cross(b, e), d));
}

float evaluate(float3 polynomial, float u)
{
    return polynomial.x + u * (polynomial.y + u * polynomial.z);
}

void addRoot(float root, inout float roots[6], inout uint count)
{
    if (root > 0.0 && root < 1.0) {
        roots[count] = root;
        ++count;
    }
}

// The polynomial's roots strictly between 0 and 1. The form avoids cancelling the larger root against the
// discriminant, and with z at or near 0 the root c / q is still the linear one while q / z falls outside.
void addRoots(float3 polynomial, inout float roots[6], inout uint count)
{
    const float discriminant = polynomial.y * polynomial.y - 4.0 * polynomial.z * polynomial.x;
    if (discriminant < 0.0)
        return;
    const float q = -0.5 * (polynomial.y + (polynomial.y < 0.0 ? -1.0 : 1.0) * sqrt(discriminant));
    if (q == 0.0)
        return;
    addRoot(polynomial.x / q, roots, count);
    if (polynomial.z != 0.0)
        addRoot(q / polynomial.z, roots, count);
}

// The ray crosses the triangle where its three edge determinants share a sign; all three at 0 is a triangle seen
// edge on, which covers nothing.
bool insideAt(float3 edge0, float3 edge1, float3 edge2, float u)
{
    const float a = evaluate(edge0, u);
    const float b = evaluate(edge1, u);
    const float c = evaluate(edge2, u);
    return ((a >= 0.0 && b >= 0.0 && c >= 0.0) || (a <= 0.0 && b <= 0.0 && c <= 0.0)) && a + b + c != 0.0;
}

// The bins of the span among ofJitter, those of the ray through the pixel offset by jitter, in which the triangle,
// its corners moving linearly from from to to, covers that ray. Coverage only changes where an edge determinant
// does, so between sorted roots it is constant and one evaluation inside each interval decides it.
uint2 spanMask(AnalyticFrame frame, int2 pixel, float2 jitter, uint2 ofJitter, float3 from[3], float3 to[3], float t0,
               float t1, uint spanFirst, uint spanEnd)
{
    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre, frame.nearPerX, frame.nearPerY, frame.farAtCentre, frame.farPerX, frame.farPerY,
              jitter, int2(frame.windowWidth, frame.windowHeight), pixel, origin, direction, tMax);

    float3 a[3];
    float3 b[3];
    for (uint c = 0; c < 3; ++c) {
        a[c] = from[c] - origin;
        b[c] = to[c] - from[c];
    }
    const float3 edge0 = edgePolynomial(a[0], b[0], a[1], b[1], direction);
    const float3 edge1 = edgePolynomial(a[1], b[1], a[2], b[2], direction);
    const float3 edge2 = edgePolynomial(a[2], b[2], a[0], b[0], direction);

    float roots[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    uint count = 0;
    addRoots(edge0, roots, count);
    addRoots(edge1, roots, count);
    addRoots(edge2, roots, count);
    for (uint i = 1; i < count; ++i) {
        const float root = roots[i];
        uint k = i;
        while (k > 0 && roots[k - 1] > root) {
            roots[k] = roots[k - 1];
            --k;
        }
        roots[k] = root;
    }

    uint2 mask = uint2(0, 0);
    for (uint i = 0; i <= count; ++i) {
        const float low = i == 0 ? 0.0 : roots[i - 1];
        const float high = i == count ? 1.0 : roots[i];
        if (!(high > low) || !insideAt(edge0, edge1, edge2, 0.5 * (low + high)))
            continue;
        const uint first = i == 0 ? spanFirst : max(spanFirst, firstBinAtOrAfter(lerp(t0, t1, low), frame.bins));
        const uint end = i == count ? spanEnd : min(spanEnd, firstBinAtOrAfter(lerp(t0, t1, high), frame.bins));
        mask |= binRange(first, end) & ofJitter;
    }
    return mask;
}

// Adds the mask to the texel's entry for the triangle, or makes one. Two fragments of one triangle racing for the
// same texel can each make an entry; the resolve treats such twins as one. Masks only ever gain bits through
// atomics, so a merge into an entry whose maker has not yet written its own bits loses nothing.
void insert(uint list, uint slots, uint placement, uint primitive, uint2 mask)
{
    const uint base = list * slots;
    const uint seen = min(counts[list], slots);
    for (uint i = 0; i < seen; ++i) {
        const uint entry = base + i;
        if (keys[2 * entry] == placement && keys[2 * entry + 1] == primitive) {
            InterlockedOr(masks[2 * entry], mask.x);
            InterlockedOr(masks[2 * entry + 1], mask.y);
            return;
        }
    }
    uint slot;
    InterlockedAdd(counts[list], 1u, slot);
    if (slot < slots) {
        const uint entry = base + slot;
        keys[2 * entry] = placement;
        keys[2 * entry + 1] = primitive;
        InterlockedOr(masks[2 * entry], mask.x);
        InterlockedOr(masks[2 * entry + 1], mask.y);
    } else if (slot == slots) {
        InterlockedAdd(overflow[0], 1u);
    }
}

[shader("fragment")]
uint2 analyticFragment(AnalyticVarying input) : SV_Target
{
    const AnalyticFrame frame = frames[0].frame;
    const uint spans = max(params.spans, 1u);
    const uint spanFirst = firstBinOfSpan(input.span, spans, frame.bins);
    const uint spanEnd = firstBinOfSpan(input.span + 1, spans, frame.bins);
    if (spanFirst >= spanEnd)
        return uint2(input.placement, input.primitive);

    const int2 texel = int2(floor(input.position.xy));
    const int2 pixel = params.origin + texel;
    const Uint4Table tables = Uint4Table(params.tables);
    const uint4 placement = tables[1 + input.placement];
    const float t0 = float(input.span) / float(spans);
    const float t1 = float(input.span + 1) / float(spans);
    float3 from[3];
    float3 to[3];
    worldCorners(tables, t0, placement, input.primitive, from);
    worldCorners(tables, t1, placement, input.primitive, to);

    const uint2 inSpan = binRange(spanFirst, spanEnd);
    const uint jitterCount = min(frame.jitterCount, kAnalyticMaxJitters);
    uint2 mask = uint2(0, 0);
    for (uint jitter = 0; jitter < jitterCount; ++jitter) {
        const uint2 ofJitter = frames[0].jitterMasks[jitter] & inSpan;
        if (all(ofJitter == uint2(0, 0)))
            continue;
        mask |= spanMask(frame, pixel, frames[0].jitters[jitter], ofJitter, from, to, t0, t1, spanFirst, spanEnd);
    }

    if (any(mask != uint2(0, 0)) && input.behind != 0)
        InterlockedOr(overflow[1], 1u);
    if (any(mask != uint2(0, 0)))
        insert(uint(texel.y) * params.size.x + uint(texel.x), frame.slots, input.placement, input.primitive, mask);
    return uint2(input.placement, input.primitive);
}

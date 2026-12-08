// Lays a batch of dabs, in stroke order, on the texels of a set of atlas pages, as TexelSplat lays
// them: each texel's surface point comes from the surface atlas, is tested against the paint camera's
// depth map, and takes every dab's opacity into the stroke's mask before the blend toward what the
// brush makes of the texel.

// Per page: its paint slot, its surface slot, the tile coordinates of its texel (0, 0), then where
// its dabs begin in paintDabBins and how many there are.
[[vk::binding(0, 0)]] StructuredBuffer<int> paintDabEntries;
// Per texel of a surface slot: triangle + 1 (0 for none) and its three weights' bits.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintDabSurface;
// Per target triangle: its three corners then its normal, in world space.
[[vk::binding(2, 0)]] StructuredBuffer<float> paintDabTriangles;
// Per target triangle: bit 0 when it has st, bit 1 when TexelSplat would lay on it.
[[vk::binding(3, 0)]] StructuredBuffer<uint> paintDabTriangleFlags;
// viewProjection's rows, the view depth column, the eye, the direction toward the camera, then the
// view footprint's width and height.
[[vk::binding(4, 0)]] StructuredBuffer<float> paintDabCamera;
[[vk::binding(5, 0)]] StructuredBuffer<float> paintDabDepth;
// Per dab, 16 floats: centre x, y, internal and external radius, opacity, first stop, stop count,
// whether it lays anything, its surface centre x, y, z and world units per view unit.
[[vk::binding(6, 0)]] StructuredBuffer<float> paintDabDabs;
// (position, opacity) per stop.
[[vk::binding(7, 0)]] StructuredBuffer<float> paintDabStops;
// Per slot: rgba of its 4096 texels, then their touched.
[[vk::binding(8, 0)]] StructuredBuffer<float> paintDabPre;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> paintDabOut;
[[vk::binding(10, 0)]] RWStructuredBuffer<float> paintDabMask;
[[vk::binding(11, 0)]] RWStructuredBuffer<uint> paintDabLaid;
// Per page, the dabs that reach it, in stroke order.
[[vk::binding(12, 0)]] StructuredBuffer<uint> paintDabBins;
// Per paint slot: the rgba of its page's base, read by the Eraser and Reveal modes only.
[[vk::binding(13, 0)]] StructuredBuffer<float> paintDabBase;

// GpuTexelPaint::Mode.
static const uint kPaintDabSolid = 0u;
static const uint kPaintDabEraser = 1u;
static const uint kPaintDabDodge = 2u;
static const uint kPaintDabBurn = 3u;
static const uint kPaintDabReveal = 4u;

// flags: bit 0 Build Up, bit 1 the Surface footprint, bit 2 the perspective camera, bits 3 to 6 the
// painted channels. mode: one of the kPaintDab modes.
struct PaintDabParams
{
    uint dabCount;
    uint pageCount;
    uint flags;
    int mapWidth;
    int mapHeight;
    float red;
    float green;
    float blue;
    float bias;
    uint mode;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] ConstantBuffer<PaintDabParams> paintDab;

float3 paintDabCorner(uint triangle, uint k)
{
    const uint i = 12u * triangle + 3u * k;
    return float3(paintDabTriangles[i], paintDabTriangles[i + 1u], paintDabTriangles[i + 2u]);
}

float4 paintDabCameraRow(uint r)
{
    return float4(paintDabCamera[4u * r], paintDabCamera[4u * r + 1u], paintDabCamera[4u * r + 2u], paintDabCamera[4u * r + 3u]);
}

// The dab's opacity r from its centre, as TexelSplat's dabAlpha() finds it.
float paintDabAlpha(uint d, float r)
{
    const uint base = 16u * d;
    const float internalRadius = paintDabDabs[base + 2u];
    const float externalRadius = paintDabDabs[base + 3u];
    const uint first = uint(paintDabDabs[base + 5u]);
    const uint count = uint(paintDabDabs[base + 6u]);
    float alpha = 0.0;
    if ((r <= externalRadius) && (count == 0u)) {
        alpha = paintDabDabs[base + 4u];
    } else if (r <= externalRadius) {
        const float span = externalRadius - internalRadius;
        float t = (span > 0.0) ? (r - internalRadius) / span : ((r < internalRadius) ? 0.0 : 1.0);
        t = max(0.0, min(1.0, t));
        bool found = false;
        alpha = paintDabStops[2u * (first + count - 1u) + 1u];
        if (t <= paintDabStops[2u * first]) {
            alpha = paintDabStops[2u * first + 1u];
            found = true;
        }
        for (uint i = 1u; i < count; ++i) {
            const uint b = 2u * (first + i);
            if (!found && (t <= paintDabStops[b])) {
                const float aFirst = paintDabStops[b - 2u];
                const float aSecond = paintDabStops[b - 1u];
                const float bFirst = paintDabStops[b];
                const float bSecond = paintDabStops[b + 1u];
                const float w = (bFirst > aFirst) ? (t - aFirst) / (bFirst - aFirst) : 1.0;
                alpha = aSecond + (bSecond - aSecond) * w;
                found = true;
            }
        }
    }
    return alpha;
}

float paintDabBlend(float from, float to, float m, bool on)
{
    return on ? from + (to - from) * m : from;
}

// MergeOps' separable color-dodge and color-burn of a value with itself, as TexelSplat's brushTexel()
// asks mergeRow for them.
float paintDabDodge(float below)
{
    return (below < 1.0) ? below / (1.0 - below) : below;
}

float paintDabBurn(float below)
{
    return (below > 0.0) ? 1.0 - (1.0 - below) / below : below;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_dabs(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint page = tid.y;
    if ((local >= 4096u) || (page >= paintDab.pageCount)) {
        return;
    }
    const uint paintSlot = uint(paintDabEntries[6u * page]);
    const uint surfaceSlot = uint(paintDabEntries[6u * page + 1u]);
    const uint binFirst = uint(paintDabEntries[6u * page + 4u]);
    const uint binCount = uint(paintDabEntries[6u * page + 5u]);
    const uint surface = 4u * (surfaceSlot * 4096u + local);
    const uint owner = paintDabSurface[surface];
    if (owner == 0u) {
        return;
    }
    const uint triangle = owner - 1u;
    if ((paintDabTriangleFlags[triangle] & 2u) == 0u) {
        return;
    }
    const float w0 = asfloat(paintDabSurface[surface + 1u]);
    const float w1 = asfloat(paintDabSurface[surface + 2u]);
    const float w2 = asfloat(paintDabSurface[surface + 3u]);
    const float3 p = paintDabCorner(triangle, 0u) * w0 + paintDabCorner(triangle, 1u) * w1 + paintDabCorner(triangle, 2u) * w2;
    const float3 normal = paintDabCorner(triangle, 3u);

    const bool perspective = (paintDab.flags & 4u) != 0u;
    const float4 clip = p.x * paintDabCameraRow(0u) + p.y * paintDabCameraRow(1u) + p.z * paintDabCameraRow(2u) + paintDabCameraRow(3u);
    const float4 column = paintDabCameraRow(4u);
    const float depth = -(p.x * column.x + p.y * column.y + p.z * column.z + column.w);
    const float3 eye = float3(paintDabCamera[20], paintDabCamera[21], paintDabCamera[22]);
    const float3 toward = float3(paintDabCamera[23], paintDabCamera[24], paintDabCamera[25]);
    const float ndcX = clip.x / clip.w;
    const float ndcY = clip.y / clip.w;
    bool visible = (depth > 0.0) && (dot(normal, perspective ? (eye - p) : toward) > 0.0) && (clip.w > 0.0);
    visible = visible && (ndcX >= -1.0) && (ndcX <= 1.0) && (ndcY >= -1.0) && (ndcY <= 1.0);
    if (!visible) {
        return;
    }
    const int zx = clamp(int(floor((ndcX * 0.5 + 0.5) * float(paintDab.mapWidth))), 0, paintDab.mapWidth - 1);
    const int zy = clamp(int(floor((ndcY * 0.5 + 0.5) * float(paintDab.mapHeight))), 0, paintDab.mapHeight - 1);
    if (paintDabDepth[zx + zy * paintDab.mapWidth] < depth * (1.0 - paintDab.bias)) {
        return;
    }

    const bool surfaceFootprint = (paintDab.flags & 2u) != 0u;
    const bool buildUp = (paintDab.flags & 1u) != 0u;
    const float viewX = (ndcX + 1.0) * 0.5 * paintDabCamera[26];
    const float viewY = (ndcY + 1.0) * 0.5 * paintDabCamera[27];
    const uint texel = paintSlot * 4096u + local;
    float mask = paintDabMask[texel];
    bool hit = false;
    for (uint b = 0u; b < binCount; ++b) {
        const uint d = paintDabBins[binFirst + b];
        const uint base = 16u * d;
        float alpha = 0.0;
        if (paintDabDabs[base + 7u] != 0.0) {
            if (surfaceFootprint) {
                const float3 centre = float3(paintDabDabs[base + 8u], paintDabDabs[base + 9u], paintDabDabs[base + 10u]);
                const float worldPerUnit = paintDabDabs[base + 11u];
                const float r = length(p - centre);
                alpha = (r <= paintDabDabs[base + 3u] * worldPerUnit) ? paintDabAlpha(d, r / worldPerUnit) : 0.0;
            } else {
                alpha = paintDabAlpha(d, length(float2(viewX - paintDabDabs[base], viewY - paintDabDabs[base + 1u])));
            }
        }
        if (alpha > 0.0) {
            mask = buildUp ? alpha + mask * (1.0 - alpha) : max(mask, alpha);
            hit = true;
        }
    }
    if (!hit) {
        return;
    }
    paintDabMask[texel] = mask;
    if (!(mask > 0.0)) {
        return;
    }
    const uint rgba = paintSlot * 20480u + 4u * local;
    const uint touched = paintSlot * 20480u + 16384u + local;
    const float4 below = float4(paintDabPre[rgba], paintDabPre[rgba + 1u], paintDabPre[rgba + 2u], paintDabPre[rgba + 3u]);
    const uint mode = paintDab.mode;
    float4 target = float4(paintDab.red, paintDab.green, paintDab.blue, 1.0);
    if ((mode == kPaintDabEraser) || (mode == kPaintDabReveal)) {
        const uint b = paintSlot * 16384u + 4u * local;
        const float4 base = float4(paintDabBase[b], paintDabBase[b + 1u], paintDabBase[b + 2u], paintDabBase[b + 3u]);
        target = (mode == kPaintDabEraser) ? base : base + below * (1.0 - base.w);
    } else if (mode == kPaintDabDodge) {
        target = float4(paintDabDodge(below.x), paintDabDodge(below.y), paintDabDodge(below.z), paintDabDodge(below.w));
    } else if (mode == kPaintDabBurn) {
        target = float4(paintDabBurn(below.x), paintDabBurn(below.y), paintDabBurn(below.z), paintDabBurn(below.w));
    }
    paintDabOut[rgba] = paintDabBlend(below.x, target.x, mask, (paintDab.flags & 8u) != 0u);
    paintDabOut[rgba + 1u] = paintDabBlend(below.y, target.y, mask, (paintDab.flags & 16u) != 0u);
    paintDabOut[rgba + 2u] = paintDabBlend(below.z, target.z, mask, (paintDab.flags & 32u) != 0u);
    paintDabOut[rgba + 3u] = paintDabBlend(below.w, target.w, mask, (paintDab.flags & 64u) != 0u);
    const float touchedBefore = paintDabPre[touched];
    paintDabOut[touched] = (mode == kPaintDabEraser) ? touchedBefore * (1.0 - mask) : mask + touchedBefore * (1.0 - mask);
    paintDabLaid[texel] = 1u;
}

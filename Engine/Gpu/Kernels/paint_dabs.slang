// Lays a batch of dabs, in stroke order, on the texels of a set of atlas pages, as TexelSplat lays
// them: each texel's surface point comes from the surface atlas, is tested against the paint camera's
// depth map, and takes every dab's opacity into the stroke's mask before the blend toward what the
// brush makes of the texel.

import paintview;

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
// Per paint slot: the rgba of its page's base, read by the Eraser, Reveal and clone-base modes only.
[[vk::binding(13, 0)]] StructuredBuffer<float> paintDabBase;
// What paintview reads, for the modes that look the view up: the hierarchy's nodes here, its
// triangles by leaf at binding 23.
[[vk::binding(14, 0)]] StructuredBuffer<uint> paintDabViewNodes;
[[vk::binding(15, 0)]] StructuredBuffer<float> paintDabViewPoints;
[[vk::binding(16, 0)]] StructuredBuffer<uint> paintDabViewDrawn;
[[vk::binding(17, 0)]] StructuredBuffer<uint> paintDabViewOwners;
[[vk::binding(18, 0)]] StructuredBuffer<float> paintDabSt;
// Per UDIM tile from 1001, its index among the tiles the targets' st reaches, -1 for none.
[[vk::binding(19, 0)]] StructuredBuffer<int> paintDabTileIndex;
// Per page of those tiles, row by row: in the probe pass 1 where a clone reads it; otherwise its
// paint slot + 1, 0 where it has none. With sourceMiss, the marks are followed by the miss word and
// then the slots, from sourceTable on.
[[vk::binding(20, 0)]] RWStructuredBuffer<uint> paintDabSources;
// A through sampler's width x height float rgba image, row 0 at its bottom.
[[vk::binding(21, 0)]] StructuredBuffer<float> paintDabImage;
// Its kind (0 none, 1 an image placed on the paint, 2 one projected from a camera), width and
// height; then from 4 paint space to the image as x = m0 u + m1 v + m2, y = m3 u + m4 v + m5; then
// from 12 the projector's clip x, y and w columns and from 24 the projector view's z column, each
// four floats a world point (x, y, z, 1) is dotted with.
[[vk::binding(22, 0)]] StructuredBuffer<float> paintDabImageParams;
[[vk::binding(23, 0)]] StructuredBuffer<uint> paintDabViewOrder;

// GpuTexelPaint::Mode.
static const uint kPaintDabSolid = 0u;
static const uint kPaintDabEraser = 1u;
static const uint kPaintDabDodge = 2u;
static const uint kPaintDabBurn = 3u;
static const uint kPaintDabReveal = 4u;
static const uint kPaintDabClone = 5u;
static const uint kPaintDabCloneBase = 6u;
static const uint kPaintDabThroughPaint = 7u;
static const uint kPaintDabThroughWorld = 8u;
static const uint kPaintDabBlur = 9u;
static const uint kPaintDabSharpen = 10u;

// In flags: the probe pass, which marks the pages the clone modes read and lays nothing.
static const uint kPaintDabProbe = 128u;

// flags: bit 0 Build Up, bit 1 the Surface footprint, bit 2 the perspective camera, bits 3 to 6 the
// painted channels, then kPaintDabProbe. mode: one of the kPaintDab modes. size: the texels on a
// tile's side, and side its pages'. transform: the rows of the stroke's source transform. nodeCount:
// the nodes of the hierarchy paintview casts the view's rays through. sourceTable: where the slots
// start in paintDabSources. sourceMiss: 0, or 1 + the word the probe sets where it marks a page the
// slots lack, and that keeps the main pass from laying anything.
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
    int size;
    int side;
    float4 transform0;
    float4 transform1;
    float4 transform2;
    uint nodeCount;
    uint sourceTable;
    uint sourceMiss;
    uint pad0;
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

// Where the source transform takes view point (x, y); ok is false where TexelSplat's
// transformPoint() fails.
struct PaintDabSource
{
    bool ok;
    float x;
    float y;
};

PaintDabSource paintDabTransform(float x, float y)
{
    const float w = paintDab.transform2.x * x + paintDab.transform2.y * y + paintDab.transform2.z;
    PaintDabSource o;
    o.x = (paintDab.transform0.x * x + paintDab.transform0.y * y + paintDab.transform0.z) / w;
    o.y = (paintDab.transform1.x * x + paintDab.transform1.y * y + paintDab.transform1.z) / w;
    o.ok = (abs(w) > 0.0) && !isinf(o.x) && !isnan(o.x) && !isinf(o.y) && !isnan(o.y);
    return o;
}

// The view's surface at paint-space (x, y).
PaintViewHit paintDabLookUp(float x, float y)
{
    return paintViewCast(paintDabViewNodes, paintDabViewOrder, paintDab.nodeCount, paintDabCamera, paintDabViewPoints, paintDabViewDrawn,
                         paintDabViewOwners, paintDabSt, paintDabCamera[26], paintDabCamera[27], x, y);
}

// The paintDabSources entry of the page holding texel (x, y) of tile, or of none: -1.
int paintDabSourceEntry(int tile, int x, int y)
{
    const bool known = (tile >= 1001) && (tile <= 11000);
    const int compact = paintDabTileIndex[clamp(tile - 1001, 0, 9999)];
    const int page = (y / 64) * paintDab.side + x / 64;
    return (known && (compact >= 0)) ? compact * paintDab.side * paintDab.side + page : -1;
}

// The paint slot + 1 of the page holding texel (x, y) of tile, 0 for none.
uint paintDabSourceSlot(int tile, int x, int y)
{
    const int entry = paintDabSourceEntry(tile, x, y);
    return (entry >= 0) ? paintDabSources[paintDab.sourceTable + uint(entry)] : 0u;
}

// Texel (x, y) of the page in paint slot + 1 `slot`, from the base or from the paint before the
// stroke.
float4 paintDabSourceTexel(uint slot, int x, int y, bool fromBase)
{
    const uint local = uint(x % 64) + uint(y % 64) * 64u;
    const uint s = (slot > 0u) ? slot - 1u : 0u;
    const uint b = s * 16384u + 4u * local;
    const uint p = s * 20480u + 4u * local;
    return fromBase ? float4(paintDabBase[b], paintDabBase[b + 1u], paintDabBase[b + 2u], paintDabBase[b + 3u])
                    : float4(paintDabPre[p], paintDabPre[p + 1u], paintDabPre[p + 2u], paintDabPre[p + 3u]);
}

// The corners Sampler::bilinear() reads for a hit, clamped to the tile.
struct PaintDabCorners
{
    int x0;
    int x1;
    int y0;
    int y1;
    float wx;
    float wy;
};

PaintDabCorners paintDabCorners(PaintViewHit hit)
{
    const PaintViewBilinear b = paintViewBilinear(hit.tile, hit.st, paintDab.size);
    PaintDabCorners c;
    c.x0 = clamp(b.x0, 0, paintDab.size - 1);
    c.x1 = clamp(b.x0 + 1, 0, paintDab.size - 1);
    c.y0 = clamp(b.y0, 0, paintDab.size - 1);
    c.y1 = clamp(b.y0 + 1, 0, paintDab.size - 1);
    c.wx = b.wx;
    c.wy = b.wy;
    return c;
}

// Marks the page of texel (x, y) of tile as one a clone reads.
void paintDabMarkSource(int tile, int x, int y)
{
    const int entry = paintDabSourceEntry(tile, x, y);
    if (entry >= 0) {
        paintDabSources[uint(entry)] = 1u;
        if ((paintDab.sourceMiss != 0u) && (paintDabSources[paintDab.sourceTable + uint(entry)] == 0u)) {
            paintDabSources[paintDab.sourceMiss - 1u] = 1u;
        }
    }
}

// What Sampler::bilinear() reads at a hit, from the base or the paint before the stroke; found is
// false where a page it reads is not on the device.
struct PaintDabSample
{
    bool found;
    float4 rgba;
};

PaintDabSample paintDabBilinear(PaintViewHit hit, bool fromBase)
{
    const PaintDabCorners c = paintDabCorners(hit);
    const uint s00 = paintDabSourceSlot(hit.tile, c.x0, c.y0);
    const uint s10 = paintDabSourceSlot(hit.tile, c.x1, c.y0);
    const uint s01 = paintDabSourceSlot(hit.tile, c.x0, c.y1);
    const uint s11 = paintDabSourceSlot(hit.tile, c.x1, c.y1);
    float4 rgba = float4(0.0);
    rgba += ((1.0 - c.wx) * (1.0 - c.wy)) * paintDabSourceTexel(s00, c.x0, c.y0, fromBase);
    rgba += (c.wx * (1.0 - c.wy)) * paintDabSourceTexel(s10, c.x1, c.y0, fromBase);
    rgba += ((1.0 - c.wx) * c.wy) * paintDabSourceTexel(s01, c.x0, c.y1, fromBase);
    rgba += (c.wx * c.wy) * paintDabSourceTexel(s11, c.x1, c.y1, fromBase);
    PaintDabSample o;
    o.found = (s00 != 0u) && (s10 != 0u) && (s01 != 0u) && (s11 != 0u);
    o.rgba = rgba;
    return o;
}

float4 paintDabImageTexel(int x, int y)
{
    const uint i = 4u * (uint(y) * uint(paintDabImageParams[1]) + uint(x));
    return float4(paintDabImage[i], paintDabImage[i + 1u], paintDabImage[i + 2u], paintDabImage[i + 3u]);
}

// PaintThrough::sampleBilinear() of the image at (u, v).
float4 paintDabImageBilinear(float u, float v)
{
    const int w = int(paintDabImageParams[1]);
    const int h = int(paintDabImageParams[2]);
    const float fx = clamp(u * float(w) - 0.5, 0.0, float(w - 1));
    const float fy = clamp(v * float(h) - 0.5, 0.0, float(h - 1));
    const int x0 = int(floor(fx));
    const int y0 = int(floor(fy));
    const int x1 = min(x0 + 1, w - 1);
    const int y1 = min(y0 + 1, h - 1);
    const float tx = fx - float(x0);
    const float ty = fy - float(y0);
    const float4 a = paintDabImageTexel(x0, y0) * (1.0 - tx) + paintDabImageTexel(x1, y0) * tx;
    const float4 b = paintDabImageTexel(x0, y1) * (1.0 - tx) + paintDabImageTexel(x1, y1) * tx;
    return a * (1.0 - ty) + b * ty;
}

float paintDabImageDot(uint at, float3 p)
{
    return p.x * paintDabImageParams[at] + p.y * paintDabImageParams[at + 1u] + p.z * paintDabImageParams[at + 2u] + paintDabImageParams[at + 3u];
}

// The camera image's sampleWorld() at world point p.
PaintDabSample paintDabImageWorld(float3 p)
{
    const float px = paintDabImageDot(12u, p);
    const float py = paintDabImageDot(16u, p);
    const float pw = paintDabImageDot(20u, p);
    const float depth = paintDabImageDot(24u, p);
    const float u = px / pw;
    const float v = py / pw;
    PaintDabSample o;
    o.found = (paintDabImageParams[0] == 2.0) && (pw > 0.0) && (depth < 0.0) && (u >= 0.0) && (u <= 1.0) && (v >= 0.0) && (v <= 1.0);
    o.rgba = float4(0.0);
    if (o.found) {
        o.rgba = paintDabImageBilinear(u, v);
    }
    return o;
}

// The image's samplePaint() at paint-space (x, y).
PaintDabSample paintDabImagePaint(float x, float y)
{
    const float kind = paintDabImageParams[0];
    const float u = paintDabImageParams[4] * x + paintDabImageParams[5] * y + paintDabImageParams[6];
    const float v = paintDabImageParams[7] * x + paintDabImageParams[8] * y + paintDabImageParams[9];
    const bool placed = (kind == 1.0) && (u >= 0.0) && (u <= 1.0) && (v >= 0.0) && (v <= 1.0);
    PaintDabSample o;
    o.found = placed;
    o.rgba = float4(0.0);
    if (placed) {
        o.rgba = paintDabImageBilinear(u, v);
    }
    if (kind == 2.0) {
        const PaintViewHit hit = paintDabLookUp(x, y);
        const PaintDabSample projected = paintDabImageWorld(hit.position);
        o.found = hit.onTarget && projected.found;
        o.rgba = projected.rgba;
    }
    return o;
}

float4 paintDabOver(float4 source, float4 below)
{
    return source + below * (1.0 - source.w);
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
    const uint mode = paintDab.mode;
    const bool cloning = (mode == kPaintDabClone) || (mode == kPaintDabCloneBase);
    const PaintDabSource source = paintDabTransform(viewX, viewY);
    if ((paintDab.flags & kPaintDabProbe) != 0u) {
        if (cloning && (mask > 0.0) && source.ok) {
            const PaintViewHit found = paintDabLookUp(source.x, source.y);
            if (found.found) {
                const PaintDabCorners c = paintDabCorners(found);
                paintDabMarkSource(found.tile, c.x0, c.y0);
                paintDabMarkSource(found.tile, c.x1, c.y0);
                paintDabMarkSource(found.tile, c.x0, c.y1);
                paintDabMarkSource(found.tile, c.x1, c.y1);
            }
        }
        return;
    }
    // Laying nothing, so that the pass laid again once the pages are uploaded lays what it would
    // have laid alone.
    if ((paintDab.sourceMiss != 0u) && (paintDabSources[paintDab.sourceMiss - 1u] != 0u)) {
        return;
    }
    paintDabMask[texel] = mask;
    if (!(mask > 0.0)) {
        return;
    }
    // paint_blur lays these, after its probe pass has the pages their Gaussian reads uploaded.
    if ((mode == kPaintDabBlur) || (mode == kPaintDabSharpen)) {
        paintDabLaid[texel] = 2u;
        return;
    }
    const uint rgba = paintSlot * 20480u + 4u * local;
    const float4 below = float4(paintDabPre[rgba], paintDabPre[rgba + 1u], paintDabPre[rgba + 2u], paintDabPre[rgba + 3u]);
    float4 target = float4(paintDab.red, paintDab.green, paintDab.blue, 1.0);
    // Where the source has nothing, as off the surface or behind an occluder, the texel is put back
    // as it was before the stroke and not laid, though its mask grew and an earlier call laid it.
    bool sampled = true;
    if (cloning) {
        const PaintViewHit found = paintDabLookUp(source.x, source.y);
        PaintDabSample copied;
        copied.found = false;
        copied.rgba = float4(0.0);
        if (source.ok && found.found) {
            copied = paintDabBilinear(found, mode == kPaintDabCloneBase);
        }
        sampled = copied.found;
        target = paintDabOver(copied.rgba, below);
    } else if (mode == kPaintDabThroughPaint) {
        PaintDabSample copied;
        copied.found = false;
        copied.rgba = float4(0.0);
        if (source.ok) {
            copied = paintDabImagePaint(source.x, source.y);
        }
        sampled = copied.found;
        target = paintDabOver(copied.rgba, below);
    } else if (mode == kPaintDabThroughWorld) {
        const PaintDabSample revealed = paintDabImageWorld(p);
        sampled = revealed.found;
        target = paintDabOver(revealed.rgba, below);
    }
    const uint touched = paintSlot * 20480u + 16384u + local;
    if (!sampled) {
        paintDabOut[rgba] = below.x;
        paintDabOut[rgba + 1u] = below.y;
        paintDabOut[rgba + 2u] = below.z;
        paintDabOut[rgba + 3u] = below.w;
        paintDabOut[touched] = paintDabPre[touched];
        paintDabLaid[texel] = 0u;
        return;
    }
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

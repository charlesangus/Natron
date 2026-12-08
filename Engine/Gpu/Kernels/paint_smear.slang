// Lays one smear dab on the texels of its pages, as TexelSplat's laySmear() does: each texel the dab
// reaches and the paint camera sees copies what the view shows at its view point moved by the dab's
// shift, read from the paint as the earlier dabs left it. The lay pass holds what the dab lays in a
// scratch buffer, so that none of its texels reads another's new value; the store pass then writes it
// into the paint. The probe pass, run over every dab at once, marks the pages the dabs read.

import paintview;

// Per entry, a page one dab reaches: its paint slot, its surface slot, two unused ints, the dab, then
// an unused int. The entries of a dab are contiguous.
[[vk::binding(0, 0)]] StructuredBuffer<int> paintSmearEntries;
// Per texel of a surface slot: triangle + 1 (0 for none) and its three weights' bits.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintSmearSurface;
// Per target triangle: its three corners then its normal, in world space.
[[vk::binding(2, 0)]] StructuredBuffer<float> paintSmearTriangles;
// Per target triangle: bit 0 when it has st, bit 1 when TexelSplat would lay on it.
[[vk::binding(3, 0)]] StructuredBuffer<uint> paintSmearTriangleFlags;
// As paint_dabs reads it, then what paintview reads.
[[vk::binding(4, 0)]] StructuredBuffer<float> paintSmearCamera;
// The hierarchy paintview casts rays through: its triangles by leaf here, its nodes at binding 10.
[[vk::binding(5, 0)]] StructuredBuffer<uint> paintSmearViewOrder;
// Per dab, 16 floats as paint_dabs reads them, its shift at 12 and 13.
[[vk::binding(6, 0)]] StructuredBuffer<float> paintSmearDabs;
// (position, opacity) per stop.
[[vk::binding(7, 0)]] StructuredBuffer<float> paintSmearStops;
// Per slot: rgba of its 4096 texels, then their touched, as the stroke has laid them so far.
[[vk::binding(8, 0)]] RWStructuredBuffer<float> paintSmearOut;
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> paintSmearLaid;
[[vk::binding(10, 0)]] StructuredBuffer<uint> paintSmearViewNodes;
[[vk::binding(11, 0)]] StructuredBuffer<float> paintSmearViewPoints;
[[vk::binding(12, 0)]] StructuredBuffer<uint> paintSmearViewDrawn;
[[vk::binding(13, 0)]] StructuredBuffer<uint> paintSmearViewOwners;
[[vk::binding(14, 0)]] StructuredBuffer<float> paintSmearSt;
// Per UDIM tile from 1001, its index among the tiles the targets' st reaches, -1 for none.
[[vk::binding(15, 0)]] StructuredBuffer<int> paintSmearTileIndex;
// Per page of those tiles, row by row: in the probe pass 1 where a dab reads it; otherwise its paint
// slot + 1, 0 where it has none.
[[vk::binding(16, 0)]] RWStructuredBuffer<uint> paintSmearSources;
// Per entry of the dab and texel: rgba, touched, then 1 where the texel is laid.
[[vk::binding(17, 0)]] RWStructuredBuffer<float> paintSmearScratch;

static const uint kPaintSmearProbe = 0u;
static const uint kPaintSmearLay = 1u;
static const uint kPaintSmearStore = 2u;
static const uint kPaintSmearScratchFloats = 6u;

// flags: bit 1 the Surface footprint, bit 2 the perspective camera, bits 3 to 6 the painted channels.
// size: the texels on a tile's side, and side its pages'. nodeCount: the hierarchy's nodes.
struct PaintSmearParams
{
    uint firstEntry;
    uint entryCount;
    uint pass;
    uint flags;
    uint nodeCount;
    uint pad0;
    float bias;
    int size;
    int side;
    uint pad1;
    uint pad2;
    uint pad3;
};
[[vk::push_constant]] ConstantBuffer<PaintSmearParams> paintSmear;

float3 paintSmearCorner(uint triangle, uint k)
{
    const uint i = 12u * triangle + 3u * k;
    return float3(paintSmearTriangles[i], paintSmearTriangles[i + 1u], paintSmearTriangles[i + 2u]);
}

float4 paintSmearCameraRow(uint r)
{
    return float4(paintSmearCamera[4u * r], paintSmearCamera[4u * r + 1u], paintSmearCamera[4u * r + 2u], paintSmearCamera[4u * r + 3u]);
}

// The dab's opacity r from its centre, as paint_dabs' paintDabAlpha() finds it.
float paintSmearAlpha(uint d, float r)
{
    const uint base = 16u * d;
    const float internalRadius = paintSmearDabs[base + 2u];
    const float externalRadius = paintSmearDabs[base + 3u];
    const uint first = uint(paintSmearDabs[base + 5u]);
    const uint count = uint(paintSmearDabs[base + 6u]);
    float alpha = 0.0;
    if ((r <= externalRadius) && (count == 0u)) {
        alpha = paintSmearDabs[base + 4u];
    } else if (r <= externalRadius) {
        const float span = externalRadius - internalRadius;
        float t = (span > 0.0) ? (r - internalRadius) / span : ((r < internalRadius) ? 0.0 : 1.0);
        t = max(0.0, min(1.0, t));
        bool found = false;
        alpha = paintSmearStops[2u * (first + count - 1u) + 1u];
        if (t <= paintSmearStops[2u * first]) {
            alpha = paintSmearStops[2u * first + 1u];
            found = true;
        }
        for (uint i = 1u; i < count; ++i) {
            const uint b = 2u * (first + i);
            if (!found && (t <= paintSmearStops[b])) {
                const float aFirst = paintSmearStops[b - 2u];
                const float aSecond = paintSmearStops[b - 1u];
                const float bFirst = paintSmearStops[b];
                const float bSecond = paintSmearStops[b + 1u];
                const float w = (bFirst > aFirst) ? (t - aFirst) / (bFirst - aFirst) : 1.0;
                alpha = aSecond + (bSecond - aSecond) * w;
                found = true;
            }
        }
    }
    return alpha;
}

// The paintSmearSources entry of the page holding texel (x, y) of tile, or of none: -1.
int paintSmearSourceEntry(int tile, int x, int y)
{
    const bool known = (tile >= 1001) && (tile <= 11000);
    const int compact = paintSmearTileIndex[clamp(tile - 1001, 0, 9999)];
    const int page = (y / 64) * paintSmear.side + x / 64;
    return (known && (compact >= 0)) ? compact * paintSmear.side * paintSmear.side + page : -1;
}

uint paintSmearSourceSlot(int tile, int x, int y)
{
    const int entry = paintSmearSourceEntry(tile, x, y);
    return (entry >= 0) ? paintSmearSources[uint(entry)] : 0u;
}

void paintSmearMarkSource(int tile, int x, int y)
{
    const int entry = paintSmearSourceEntry(tile, x, y);
    if (entry >= 0) {
        paintSmearSources[uint(entry)] = 1u;
    }
}

// Texel (x, y) of the page in paint slot + 1 `slot`, as the stroke has laid it so far.
float4 paintSmearTexel(uint slot, int x, int y)
{
    const uint local = uint(x % 64) + uint(y % 64) * 64u;
    const uint s = (slot > 0u) ? slot - 1u : 0u;
    const uint p = s * 20480u + 4u * local;
    return float4(paintSmearOut[p], paintSmearOut[p + 1u], paintSmearOut[p + 2u], paintSmearOut[p + 3u]);
}

// The corners Sampler::bilinear() reads for a hit, clamped to the tile.
struct PaintSmearCorners
{
    int x0;
    int x1;
    int y0;
    int y1;
    float wx;
    float wy;
};

PaintSmearCorners paintSmearCorners(PaintViewHit hit)
{
    const PaintViewBilinear b = paintViewBilinear(hit.tile, hit.st, paintSmear.size);
    PaintSmearCorners c;
    c.x0 = clamp(b.x0, 0, paintSmear.size - 1);
    c.x1 = clamp(b.x0 + 1, 0, paintSmear.size - 1);
    c.y0 = clamp(b.y0, 0, paintSmear.size - 1);
    c.y1 = clamp(b.y0 + 1, 0, paintSmear.size - 1);
    c.wx = b.wx;
    c.wy = b.wy;
    return c;
}

// What Sampler::bilinear() reads at a hit; found is false where a page it reads is not on the device.
struct PaintSmearSample
{
    bool found;
    float4 rgba;
};

PaintSmearSample paintSmearBilinear(PaintViewHit hit)
{
    const PaintSmearCorners c = paintSmearCorners(hit);
    const uint s00 = paintSmearSourceSlot(hit.tile, c.x0, c.y0);
    const uint s10 = paintSmearSourceSlot(hit.tile, c.x1, c.y0);
    const uint s01 = paintSmearSourceSlot(hit.tile, c.x0, c.y1);
    const uint s11 = paintSmearSourceSlot(hit.tile, c.x1, c.y1);
    float4 rgba = float4(0.0);
    rgba += ((1.0 - c.wx) * (1.0 - c.wy)) * paintSmearTexel(s00, c.x0, c.y0);
    rgba += (c.wx * (1.0 - c.wy)) * paintSmearTexel(s10, c.x1, c.y0);
    rgba += ((1.0 - c.wx) * c.wy) * paintSmearTexel(s01, c.x0, c.y1);
    rgba += (c.wx * c.wy) * paintSmearTexel(s11, c.x1, c.y1);
    PaintSmearSample o;
    o.found = (s00 != 0u) && (s10 != 0u) && (s01 != 0u) && (s11 != 0u);
    o.rgba = rgba;
    return o;
}

float paintSmearBlend(float from, float to, float m, bool on)
{
    return on ? from + (to - from) * m : from;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_smear(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    if ((local >= 4096u) || (tid.y >= paintSmear.entryCount)) {
        return;
    }
    const uint entry = paintSmear.firstEntry + tid.y;
    const uint paintSlot = uint(paintSmearEntries[6u * entry]);
    const uint surfaceSlot = uint(paintSmearEntries[6u * entry + 1u]);
    const uint d = uint(paintSmearEntries[6u * entry + 4u]);
    const uint texel = paintSlot * 4096u + local;
    const uint scratch = kPaintSmearScratchFloats * (tid.y * 4096u + local);
    const uint rgba = paintSlot * 20480u + 4u * local;
    const uint touched = paintSlot * 20480u + 16384u + local;

    if (paintSmear.pass == kPaintSmearStore) {
        if (paintSmearScratch[scratch + 5u] != 0.0) {
            paintSmearOut[rgba] = paintSmearScratch[scratch];
            paintSmearOut[rgba + 1u] = paintSmearScratch[scratch + 1u];
            paintSmearOut[rgba + 2u] = paintSmearScratch[scratch + 2u];
            paintSmearOut[rgba + 3u] = paintSmearScratch[scratch + 3u];
            paintSmearOut[touched] = paintSmearScratch[scratch + 4u];
            paintSmearLaid[texel] = 1u;
        }
        return;
    }
    const bool laying = paintSmear.pass == kPaintSmearLay;
    if (laying) {
        paintSmearScratch[scratch + 5u] = 0.0;
    }

    const uint surface = 4u * (surfaceSlot * 4096u + local);
    const uint owner = paintSmearSurface[surface];
    if (owner == 0u) {
        return;
    }
    const uint triangle = owner - 1u;
    if ((paintSmearTriangleFlags[triangle] & 2u) == 0u) {
        return;
    }
    const float w0 = asfloat(paintSmearSurface[surface + 1u]);
    const float w1 = asfloat(paintSmearSurface[surface + 2u]);
    const float w2 = asfloat(paintSmearSurface[surface + 3u]);
    const float3 p = paintSmearCorner(triangle, 0u) * w0 + paintSmearCorner(triangle, 1u) * w1 + paintSmearCorner(triangle, 2u) * w2;
    const float3 normal = paintSmearCorner(triangle, 3u);

    const bool perspective = (paintSmear.flags & 4u) != 0u;
    const float4 clip = p.x * paintSmearCameraRow(0u) + p.y * paintSmearCameraRow(1u) + p.z * paintSmearCameraRow(2u) + paintSmearCameraRow(3u);
    const float4 column = paintSmearCameraRow(4u);
    const float depth = -(p.x * column.x + p.y * column.y + p.z * column.z + column.w);
    const float3 eye = float3(paintSmearCamera[20], paintSmearCamera[21], paintSmearCamera[22]);
    const float3 toward = float3(paintSmearCamera[23], paintSmearCamera[24], paintSmearCamera[25]);
    const float ndcX = clip.x / clip.w;
    const float ndcY = clip.y / clip.w;
    bool visible = (depth > 0.0) && (dot(normal, perspective ? (eye - p) : toward) > 0.0) && (clip.w > 0.0);
    visible = visible && (ndcX >= -1.0) && (ndcX <= 1.0) && (ndcY >= -1.0) && (ndcY <= 1.0);
    if (!visible) {
        return;
    }
    if (!paintViewSeen(paintSmearViewNodes, paintSmearViewOrder, paintSmear.nodeCount, paintSmearCamera, paintSmearViewPoints, paintSmearViewDrawn, p,
                       depth, paintSmear.bias)) {
        return;
    }

    const float viewX = (ndcX + 1.0) * 0.5 * paintSmearCamera[26];
    const float viewY = (ndcY + 1.0) * 0.5 * paintSmearCamera[27];
    const uint base = 16u * d;
    float alpha = 0.0;
    if (paintSmearDabs[base + 7u] != 0.0) {
        if ((paintSmear.flags & 2u) != 0u) {
            const float3 centre = float3(paintSmearDabs[base + 8u], paintSmearDabs[base + 9u], paintSmearDabs[base + 10u]);
            const float worldPerUnit = paintSmearDabs[base + 11u];
            const float r = length(p - centre);
            alpha = (r <= paintSmearDabs[base + 3u] * worldPerUnit) ? paintSmearAlpha(d, r / worldPerUnit) : 0.0;
        } else {
            alpha = paintSmearAlpha(d, length(float2(viewX - paintSmearDabs[base], viewY - paintSmearDabs[base + 1u])));
        }
    }
    if (!(alpha > 0.0)) {
        return;
    }
    const PaintViewHit hit = paintViewCast(paintSmearViewNodes, paintSmearViewOrder, paintSmear.nodeCount, paintSmearCamera, paintSmearViewPoints,
                                           paintSmearViewDrawn, paintSmearViewOwners, paintSmearSt, paintSmearCamera[26], paintSmearCamera[27],
                                           viewX + paintSmearDabs[base + 12u], viewY + paintSmearDabs[base + 13u]);
    if (!hit.found) {
        return;
    }
    if (!laying) {
        const PaintSmearCorners c = paintSmearCorners(hit);
        paintSmearMarkSource(hit.tile, c.x0, c.y0);
        paintSmearMarkSource(hit.tile, c.x1, c.y0);
        paintSmearMarkSource(hit.tile, c.x0, c.y1);
        paintSmearMarkSource(hit.tile, c.x1, c.y1);
        return;
    }
    const PaintSmearSample copied = paintSmearBilinear(hit);
    if (!copied.found) {
        return;
    }
    const float4 below = float4(paintSmearOut[rgba], paintSmearOut[rgba + 1u], paintSmearOut[rgba + 2u], paintSmearOut[rgba + 3u]);
    paintSmearScratch[scratch] = paintSmearBlend(below.x, copied.rgba.x, alpha, (paintSmear.flags & 8u) != 0u);
    paintSmearScratch[scratch + 1u] = paintSmearBlend(below.y, copied.rgba.y, alpha, (paintSmear.flags & 16u) != 0u);
    paintSmearScratch[scratch + 2u] = paintSmearBlend(below.z, copied.rgba.z, alpha, (paintSmear.flags & 32u) != 0u);
    paintSmearScratch[scratch + 3u] = paintSmearBlend(below.w, copied.rgba.w, alpha, (paintSmear.flags & 64u) != 0u);
    paintSmearScratch[scratch + 4u] = alpha + paintSmearOut[touched] * (1.0 - alpha);
    paintSmearScratch[scratch + 5u] = 1.0;
}

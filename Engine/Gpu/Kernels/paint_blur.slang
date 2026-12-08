// Lays the Blur and Sharpen brushes on the texels paint_dabs left pending, as TexelSplat's blurAt()
// makes them: a Gaussian of the paint before the stroke over a grid on the texel's tangent plane,
// each grid point read where it lands on the texel's triangle, or else where short rays find the
// surface around it, through a bounding volume hierarchy of every drawn triangle.
//
// A probe pass marks the pages the grid reads, so that they are uploaded before the main pass.

import paintview;

// Per page: its paint slot, its surface slot, then paint_dabs' entries.
[[vk::binding(0, 0)]] StructuredBuffer<int> paintBlurEntries;
// Per texel of a surface slot: triangle + 1 (0 for none) and its three weights' bits.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintBlurSurface;
// Per target triangle: its three corners then its normal, in world space.
[[vk::binding(2, 0)]] StructuredBuffer<float> paintBlurTriangles;
// paint_dabs' camera; floats 16 to 19 are the view depth column.
[[vk::binding(3, 0)]] StructuredBuffer<float> paintBlurCamera;
// Per slot: rgba of its 4096 texels, then their touched.
[[vk::binding(4, 0)]] StructuredBuffer<float> paintBlurPre;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> paintBlurOut;
[[vk::binding(6, 0)]] StructuredBuffer<float> paintBlurMask;
// 2 where paint_dabs grew the texel's mask in this call and left its blend to this kernel, which
// sets it to 1.
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> paintBlurLaid;
// Every drawn triangle, targets then occluders: the points, three point indices per triangle, and
// per triangle its target triangle + 1 where that has st, 0 otherwise, kPaintViewTarget aside.
[[vk::binding(8, 0)]] StructuredBuffer<float> paintBlurPoints;
[[vk::binding(9, 0)]] StructuredBuffer<uint> paintBlurDrawn;
[[vk::binding(10, 0)]] StructuredBuffer<uint> paintBlurOwners;
[[vk::binding(11, 0)]] StructuredBuffer<float> paintBlurSt;
// Per UDIM tile from 1001, its index among the tiles the targets' st reaches, -1 for none.
[[vk::binding(12, 0)]] StructuredBuffer<int> paintBlurTileIndex;
// Per page of those tiles, row by row: in the probe pass 1 where the grid reads it; otherwise its
// paint slot + 1, 0 where it has none.
[[vk::binding(13, 0)]] RWStructuredBuffer<uint> paintBlurSources;
// Per node in depth-first order, eight words: its box's low and high corners as float bits, the
// node past its subtree, then for a leaf (first << 3) | count of its triangles in paintBlurOrder,
// 0 for an inner node, whose first child follows it.
[[vk::binding(14, 0)]] StructuredBuffer<uint> paintBlurNodes;
// Drawn triangle indices, grouped by leaf.
[[vk::binding(15, 0)]] StructuredBuffer<uint> paintBlurOrder;

static const uint kPaintBlurProbe = 1u;
static const uint kPaintBlurSharpen = 2u;
static const uint kPaintBlurPerspective = 4u;

// flags: kPaintBlurProbe, kPaintBlurSharpen, kPaintBlurPerspective, then the painted channels from
// bit 3. size: the texels on a tile's side, and side its pages'. sigmaScale: the effect's sigma in
// world units per unit of PaintView::worldPerUnit()'s depth factor.
struct PaintBlurParams
{
    uint pageCount;
    uint flags;
    int size;
    int side;
    float sigmaScale;
    uint nodeCount;
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] ConstantBuffer<PaintBlurParams> paintBlur;

float3 paintBlurCorner(uint triangle, uint k)
{
    const uint i = 12u * triangle + 3u * k;
    return float3(paintBlurTriangles[i], paintBlurTriangles[i + 1u], paintBlurTriangles[i + 2u]);
}

float3 paintBlurNodeVector(uint node, uint at)
{
    const uint i = 8u * node + at;
    return float3(asfloat(paintBlurNodes[i]), asfloat(paintBlurNodes[i + 1u]), asfloat(paintBlurNodes[i + 2u]));
}

// Where a ray meets the surface: its st and tile; found only for a target's triangle with st in a
// UDIM tile, as TexelSplat's sampleRay() takes a hit.
struct PaintBlurSpot
{
    bool found;
    float2 st;
    int tile;
};

// The nearest drawn triangle from origin toward `toward`, no farther, as PaintMeshIndex::raycast()
// finds it. A ray of no length finds nothing.
PaintBlurSpot paintBlurCast(float3 origin, float3 toward)
{
    const float3 offset = toward - origin;
    const float reach = length(offset);
    const float3 direction = (reach > 0.0) ? offset / reach : float3(0.0, 0.0, 1.0);
    // Axis-parallel rays would multiply a zero by an infinity in the slab test.
    const float3 safe = float3(abs(direction.x) > 1e-20 ? direction.x : 1e-20, abs(direction.y) > 1e-20 ? direction.y : 1e-20,
                               abs(direction.z) > 1e-20 ? direction.z : 1e-20);
    const float3 inverse = 1.0 / safe;
    bool any = false;
    float best = reach;
    uint bestTriangle = 0u;
    float3 bestWeights = float3(0.0);
    uint node = 0u;
    while ((reach > 0.0) && (node < paintBlur.nodeCount)) {
        const float3 t0 = (paintBlurNodeVector(node, 0u) - origin) * inverse;
        const float3 t1 = (paintBlurNodeVector(node, 3u) - origin) * inverse;
        const float3 near = min(t0, t1);
        const float3 far = max(t0, t1);
        const float enter = max(max(near.x, near.y), max(near.z, 0.0));
        // A little past the far plane, so that rounding never loses a box the ray grazes.
        const float leave = min(min(far.x, far.y), min(far.z, best)) * 1.0000005;
        const bool inside = enter <= leave;
        const uint packed = paintBlurNodes[8u * node + 7u];
        const uint count = packed & 7u;
        if (inside && (count > 0u)) {
            const uint first = packed >> 3;
            for (uint k = 0u; k < count; ++k) {
                const uint triangle = paintBlurOrder[first + k];
                const float3 p0 = paintViewPoint(paintBlurPoints, paintBlurDrawn, triangle, 0u);
                const float3 e1 = paintViewPoint(paintBlurPoints, paintBlurDrawn, triangle, 1u) - p0;
                const float3 e2 = paintViewPoint(paintBlurPoints, paintBlurDrawn, triangle, 2u) - p0;
                const float3 across = cross(direction, e2);
                const float det = dot(e1, across);
                const float3 fromCorner = origin - p0;
                const float3 up = cross(fromCorner, e1);
                const float scale = (det != 0.0) ? 1.0 / det : 0.0;
                const float w1 = dot(fromCorner, across) * scale;
                const float w2 = dot(direction, up) * scale;
                const float w0 = 1.0 - w1 - w2;
                const float t = dot(e2, up) * scale;
                if ((det != 0.0) && (w0 >= 0.0) && (w1 >= 0.0) && (w2 >= 0.0) && (t >= 0.0) && (t <= best)) {
                    any = true;
                    best = t;
                    bestTriangle = triangle;
                    bestWeights = float3(w0, w1, w2);
                }
            }
        }
        node = (inside && (count == 0u)) ? node + 1u : paintBlurNodes[8u * node + 6u];
    }
    const uint owner = any ? (paintBlurOwners[bestTriangle] & ~kPaintViewTarget) : 0u;
    const uint s = 6u * ((owner != 0u) ? owner - 1u : 0u);
    const float3 w = bestWeights;
    PaintBlurSpot spot;
    spot.st = w.x * float2(paintBlurSt[s], paintBlurSt[s + 1u]) + w.y * float2(paintBlurSt[s + 2u], paintBlurSt[s + 3u])
              + w.z * float2(paintBlurSt[s + 4u], paintBlurSt[s + 5u]);
    spot.tile = paintViewTile(spot.st);
    spot.found = (owner != 0u) && (spot.tile >= 1001);
    return spot;
}

// The paintBlurSources entry of the page holding texel (x, y) of tile, or of none: -1.
int paintBlurSourceEntry(int tile, int x, int y)
{
    const bool known = (tile >= 1001) && (tile <= 11000);
    const int compact = paintBlurTileIndex[clamp(tile - 1001, 0, 9999)];
    const int page = (y / 64) * paintBlur.side + x / 64;
    return (known && (compact >= 0)) ? compact * paintBlur.side * paintBlur.side + page : -1;
}

void paintBlurMark(int tile, int x, int y)
{
    const int entry = paintBlurSourceEntry(tile, x, y);
    if (entry >= 0) {
        paintBlurSources[uint(entry)] = 1u;
    }
}

// Texel (x, y) of tile from the paint before the stroke; found is false where its page is not on
// the device.
struct PaintBlurSample
{
    bool found;
    float4 rgba;
};

PaintBlurSample paintBlurTexel(int tile, int x, int y)
{
    const int entry = paintBlurSourceEntry(tile, x, y);
    const uint slot = (entry >= 0) ? paintBlurSources[uint(entry)] : 0u;
    const uint local = uint(x % 64) + uint(y % 64) * 64u;
    const uint p = ((slot > 0u) ? slot - 1u : 0u) * 20480u + 4u * local;
    PaintBlurSample o;
    o.found = slot != 0u;
    o.rgba = float4(paintBlurPre[p], paintBlurPre[p + 1u], paintBlurPre[p + 2u], paintBlurPre[p + 3u]);
    return o;
}

// Sampler::bilinear() at st in tile, the tile's edges clamped; in the probe pass it marks the pages
// it would read instead.
PaintBlurSample paintBlurBilinear(int tile, float2 st, bool probe)
{
    const PaintViewBilinear b = paintViewBilinear(tile, st, paintBlur.size);
    const int x0 = clamp(b.x0, 0, paintBlur.size - 1);
    const int x1 = clamp(b.x0 + 1, 0, paintBlur.size - 1);
    const int y0 = clamp(b.y0, 0, paintBlur.size - 1);
    const int y1 = clamp(b.y0 + 1, 0, paintBlur.size - 1);
    PaintBlurSample o;
    o.found = true;
    o.rgba = float4(0.0);
    if (probe) {
        paintBlurMark(tile, x0, y0);
        paintBlurMark(tile, x1, y0);
        paintBlurMark(tile, x0, y1);
        paintBlurMark(tile, x1, y1);
    } else {
        const PaintBlurSample s00 = paintBlurTexel(tile, x0, y0);
        const PaintBlurSample s10 = paintBlurTexel(tile, x1, y0);
        const PaintBlurSample s01 = paintBlurTexel(tile, x0, y1);
        const PaintBlurSample s11 = paintBlurTexel(tile, x1, y1);
        o.found = s00.found && s10.found && s01.found && s11.found;
        o.rgba = ((1.0 - b.wx) * (1.0 - b.wy)) * s00.rgba + (b.wx * (1.0 - b.wy)) * s10.rgba + ((1.0 - b.wx) * b.wy) * s01.rgba
                 + (b.wx * b.wy) * s11.rgba;
    }
    return o;
}

// The texel's triangle, as TexelSplat's Triangle holds it for coordinates().
struct PaintBlurPlane
{
    float3 corner;
    float3 e1;
    float3 e2;
    float3 normal;
    float g11;
    float g12;
    float g22;
    float det;
    uint triangle;
};

// TexelSplat's sampleSurface(): the paint at offset from position along the triangle's plane, or
// where rays along the plane, down onto the point, or from it back under the texel find the surface.
PaintBlurSample paintBlurAround(PaintBlurPlane plane, float3 position, float3 offset, bool probe)
{
    const float3 target = position + offset;
    const float3 d = (position - plane.corner) + offset;
    const float r1 = dot(plane.e1, d);
    const float r2 = dot(plane.e2, d);
    const float a = (plane.g22 * r1 - plane.g12 * r2) / plane.det;
    const float b = (plane.g11 * r2 - plane.g12 * r1) / plane.det;
    const float kInside = -1e-6;
    const bool onTriangle = (a >= kInside) && (b >= kInside) && (1.0 - a - b >= kInside);
    PaintBlurSpot spot;
    spot.found = false;
    spot.st = float2(0.0);
    spot.tile = 0;
    if (onTriangle) {
        const uint s = 6u * plane.triangle;
        const float2 st0 = float2(paintBlurSt[s], paintBlurSt[s + 1u]);
        spot.st = st0 + a * (float2(paintBlurSt[s + 2u], paintBlurSt[s + 3u]) - st0) + b * (float2(paintBlurSt[s + 4u], paintBlurSt[s + 5u]) - st0);
        spot.tile = paintViewTile(spot.st);
        spot.found = spot.tile >= 1001;
    } else {
        const float reach = length(offset);
        const float3 lift = plane.normal * reach;
        spot = paintBlurCast(position + plane.normal * (reach * 1e-3), target);
        if (!spot.found) {
            spot = paintBlurCast(target + lift, target - lift);
        }
        if (!spot.found) {
            spot = paintBlurCast(target, position - lift);
        }
    }
    PaintBlurSample o;
    o.found = false;
    o.rgba = float4(0.0);
    if (spot.found) {
        o = paintBlurBilinear(spot.tile, spot.st, probe);
    }
    return o;
}

float paintBlurBlend(float from, float to, float m, bool on)
{
    return on ? from + (to - from) * m : from;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_blur(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint page = tid.y;
    if ((local >= 4096u) || (page >= paintBlur.pageCount)) {
        return;
    }
    const uint paintSlot = uint(paintBlurEntries[6u * page]);
    const uint surfaceSlot = uint(paintBlurEntries[6u * page + 1u]);
    const uint texel = paintSlot * 4096u + local;
    if (paintBlurLaid[texel] != 2u) {
        return;
    }
    const bool probe = (paintBlur.flags & kPaintBlurProbe) != 0u;
    const uint surface = 4u * (surfaceSlot * 4096u + local);
    const uint triangle = paintBlurSurface[surface] - 1u;
    const float w0 = asfloat(paintBlurSurface[surface + 1u]);
    const float w1 = asfloat(paintBlurSurface[surface + 2u]);
    const float w2 = asfloat(paintBlurSurface[surface + 3u]);
    PaintBlurPlane plane;
    plane.triangle = triangle;
    plane.corner = paintBlurCorner(triangle, 0u);
    const float3 c1 = paintBlurCorner(triangle, 1u);
    const float3 c2 = paintBlurCorner(triangle, 2u);
    plane.normal = paintBlurCorner(triangle, 3u);
    plane.e1 = c1 - plane.corner;
    plane.e2 = c2 - plane.corner;
    plane.g11 = dot(plane.e1, plane.e1);
    plane.g12 = dot(plane.e1, plane.e2);
    plane.g22 = dot(plane.e2, plane.e2);
    plane.det = plane.g11 * plane.g22 - plane.g12 * plane.g12;
    const float3 p = plane.corner * w0 + c1 * w1 + c2 * w2;

    const uint rgba = paintSlot * 20480u + 4u * local;
    const float4 below = float4(paintBlurPre[rgba], paintBlurPre[rgba + 1u], paintBlurPre[rgba + 2u], paintBlurPre[rgba + 3u]);
    const float4 column = float4(paintBlurCamera[16], paintBlurCamera[17], paintBlurCamera[18], paintBlurCamera[19]);
    const float depth = -(p.x * column.x + p.y * column.y + p.z * column.z + column.w);
    const float sigma = paintBlur.sigmaScale * (((paintBlur.flags & kPaintBlurPerspective) != 0u) ? depth : 1.0);

    float4 blurred = below;
    if (sigma > 0.0) {
        const float3 tangent = normalize(cross(plane.normal, (abs(plane.normal.x) < 0.9) ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0)));
        const float3 bitangent = cross(plane.normal, tangent);
        const float step = sigma * 0.5;
        float4 sum = float4(0.0);
        float total = 0.0;
        // With the grid's step half of sigma, (i i + j j) step^2 <= 9 sigma^2 is i i + j j <= 36
        // exactly, in TexelSplat's doubles as well, and the weight exp(-(i i + j j) / 8).
        for (int j = -6; j <= 6; ++j) {
            for (int i = -6; i <= 6; ++i) {
                const int n = i * i + j * j;
                if (n <= 36) {
                    const float weight = exp(-float(n) * 0.125);
                    PaintBlurSample value;
                    value.found = true;
                    value.rgba = below;
                    if (n != 0) {
                        value = paintBlurAround(plane, p, (float(i) * step) * tangent + (float(j) * step) * bitangent, probe);
                    }
                    if (value.found) {
                        sum += weight * value.rgba;
                        total += weight;
                    }
                }
            }
        }
        blurred = sum / total;
    }
    if (probe) {
        return;
    }
    const float4 target = ((paintBlur.flags & kPaintBlurSharpen) != 0u) ? below + (below - blurred) : blurred;
    const float mask = paintBlurMask[texel];
    paintBlurOut[rgba] = paintBlurBlend(below.x, target.x, mask, (paintBlur.flags & 8u) != 0u);
    paintBlurOut[rgba + 1u] = paintBlurBlend(below.y, target.y, mask, (paintBlur.flags & 16u) != 0u);
    paintBlurOut[rgba + 2u] = paintBlurBlend(below.z, target.z, mask, (paintBlur.flags & 32u) != 0u);
    paintBlurOut[rgba + 3u] = paintBlurBlend(below.w, target.w, mask, (paintBlur.flags & 64u) != 0u);
    const uint touched = paintSlot * 20480u + 16384u + local;
    const float touchedBefore = paintBlurPre[touched];
    paintBlurOut[touched] = mask + touchedBefore * (1.0 - mask);
    paintBlurLaid[texel] = 1u;
}

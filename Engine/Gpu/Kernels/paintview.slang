// What the paint camera sees at a point of its paint space: the device twin of TexelSplat's
// Setup::raycast, for the kernels that sample the paint as the view shows it.
//
// paintViewCast() follows the point's ray through a bounding volume hierarchy of every drawn
// triangle, as PaintMeshIndex::raycast() does through Embree, so that it finds what the CPU finds
// wherever the view holds detail finer than a pixel. paintViewResolve() reads the view map
// paint_view draws instead: per pixel, the drawn triangle nearest the camera + 1 (0 for none) and its
// weights at the pixel's centre. A point between pixel centres takes, of the triangles of the four
// pixels around it, the nearest one its ray passes through, intersected exactly at the point.
// Either way, a point no triangle holds is a miss, as is one an occluder or a target without st
// holds.

// The camera buffer GpuTexelPaint::setCamera() writes, past the floats paint_dabs reads: the ray's
// origin and direction at the view's bottom-left corner, what each moves by across the view's
// width and height, whether it is perspective, then the map's width and height and the region of
// the view it covers: its bottom-left corner and size, in units of the view's width and height, then
// the view depths of the near and far planes. A perspective camera moves the direction and an
// orthographic one the origin, both affine in the point. The ray is at the near plane at 0 for an
// orthographic camera and at 1 for a perspective one, whose direction spans the near depth.
// kPaintViewEye and kPaintViewToward are among paint_dabs' floats: the camera's position, and the
// orthographic camera's direction toward it.
static const uint kPaintViewEye = 20u;
static const uint kPaintViewToward = 23u;
static const uint kPaintViewOrigin = 28u;
static const uint kPaintViewDirection = 31u;
static const uint kPaintViewAcross = 34u;
static const uint kPaintViewUp = 37u;
static const uint kPaintViewPerspective = 40u;
static const uint kPaintViewMapWidth = 41u;
static const uint kPaintViewMapHeight = 42u;
static const uint kPaintViewRegion = 43u;
static const uint kPaintViewNear = 47u;
static const uint kPaintViewFar = 48u;

// Set in an owners entry for a triangle of the targets, with or without st.
static const uint kPaintViewTarget = 0x80000000u;

// How far outside its triangle, in weight, a point may lie and still be on it, so that a point on
// an edge two triangles share lands on one of them.
static const float kPaintViewOnEdge = 1e-5;

struct PaintViewHit
{
    bool found;
    // Whether the point lands on a target's triangle, st or not: what CameraSampler::samplePaint()
    // takes as a hit.
    bool onTarget;
    // Index into the targets' concatenated triangles.
    uint triangle;
    float3 weights;
    float3 position;
    float2 st;
    // SceneRaster::udimTileOf of st.
    int tile;
};

struct PaintViewRay
{
    float3 origin;
    float3 direction;
};

struct PaintViewCandidate
{
    uint drawn;
    float distance;
    float3 weights;
};

float3 paintViewVector(StructuredBuffer<float> camera, uint at)
{
    return float3(camera[at], camera[at + 1u], camera[at + 2u]);
}

// The ray through paint-space (u, v) in [0, 1]^2, (0, 0) at the bottom-left of the view.
PaintViewRay paintViewRay(StructuredBuffer<float> camera, float u, float v)
{
    const float3 shift = u * paintViewVector(camera, kPaintViewAcross) + v * paintViewVector(camera, kPaintViewUp);
    const bool perspective = camera[kPaintViewPerspective] != 0.0;
    PaintViewRay ray;
    ray.origin = paintViewVector(camera, kPaintViewOrigin) + (perspective ? float3(0.0) : shift);
    ray.direction = paintViewVector(camera, kPaintViewDirection) + (perspective ? shift : float3(0.0));
    return ray;
}

float3 paintViewPoint(StructuredBuffer<float> points, StructuredBuffer<uint> drawn, uint triangle, uint k)
{
    const uint p = drawn[3u * triangle + k];
    return float3(points[3u * p], points[3u * p + 1u], points[3u * p + 2u]);
}

// Keeps in best the nearer of it and the triangle of map entry `entry` where the ray passes through
// that triangle.
void paintViewConsider(inout PaintViewCandidate best, StructuredBuffer<float> points, StructuredBuffer<uint> drawn,
                       uint entry, PaintViewRay ray)
{
    if (entry != 0u) {
        const uint triangle = entry - 1u;
        const float3 p0 = paintViewPoint(points, drawn, triangle, 0u);
        const float3 e1 = paintViewPoint(points, drawn, triangle, 1u) - p0;
        const float3 e2 = paintViewPoint(points, drawn, triangle, 2u) - p0;
        const float3 across = cross(ray.direction, e2);
        const float det = dot(e1, across);
        const float3 fromCorner = ray.origin - p0;
        const float3 up = cross(fromCorner, e1);
        const float inverse = (det != 0.0) ? 1.0 / det : 0.0;
        const float w1 = dot(fromCorner, across) * inverse;
        const float w2 = dot(ray.direction, up) * inverse;
        const float w0 = 1.0 - w1 - w2;
        const float distance = dot(e2, up) * inverse;
        const bool through = (det != 0.0) && (min(w0, min(w1, w2)) >= -kPaintViewOnEdge) && (distance > 0.0);
        if (through && ((best.drawn == 0u) || (distance < best.distance))) {
            best.drawn = entry;
            best.distance = distance;
            best.weights = float3(w0, w1, w2);
        }
    }
}

uint paintViewEntry(StructuredBuffer<uint> map, int width, int height, int x, int y)
{
    const int cx = clamp(x, 0, width - 1);
    const int cy = clamp(y, 0, height - 1);
    return map[4u * uint(cx + cy * width)];
}

int paintViewTile(float2 st)
{
    const float tu = floor(st.x);
    const float tv = floor(st.y);
    const bool inside = (tu >= 0.0) && (tu < 10.0) && (tv >= 0.0) && (tv < 1000.0);
    return inside ? 1001 + int(tu) + 10 * int(tv) : 0;
}

// The hit a candidate of the drawn triangles makes: none where onView is false.
PaintViewHit paintViewHitOf(PaintViewCandidate best, bool onView, StructuredBuffer<float> points, StructuredBuffer<uint> drawn,
                            StructuredBuffer<uint> owners, StructuredBuffer<float> st)
{
    uint entry = 0u;
    if (onView && (best.drawn != 0u)) {
        entry = owners[best.drawn - 1u];
    }
    const uint owner = entry & ~kPaintViewTarget;
    const uint triangle = (owner != 0u) ? owner - 1u : 0u;
    const float3 w = best.weights;
    const uint chosen = (best.drawn != 0u) ? best.drawn - 1u : 0u;
    const uint s = 6u * triangle;
    PaintViewHit hit;
    hit.triangle = triangle;
    hit.weights = w;
    // Read only with a hit: without one the buffers may be empty placeholders.
    hit.position = float3(0.0);
    if (best.drawn != 0u) {
        hit.position = w.x * paintViewPoint(points, drawn, chosen, 0u) + w.y * paintViewPoint(points, drawn, chosen, 1u)
                       + w.z * paintViewPoint(points, drawn, chosen, 2u);
    }
    hit.st = float2(0.0);
    if (owner != 0u) {
        hit.st = w.x * float2(st[s], st[s + 1u]) + w.y * float2(st[s + 2u], st[s + 3u]) + w.z * float2(st[s + 4u], st[s + 5u]);
    }
    hit.tile = paintViewTile(hit.st);
    hit.found = (owner != 0u) && (hit.tile >= 1001);
    hit.onTarget = (entry & kPaintViewTarget) != 0u;
    return hit;
}

// The surface at paint-space (x, y) of a view viewWidth x viewHeight, as Setup::raycast() finds it,
// from the view map. map is the view map; camera, points and drawn the buffers the depth map is
// drawn from; owners holds per drawn triangle its target triangle + 1 where that has st, 0
// otherwise, with kPaintViewTarget set for any target's triangle; st the targets' st, six floats
// per triangle. A point off the map's region is a miss.
PaintViewHit paintViewResolve(StructuredBuffer<uint> map, StructuredBuffer<float> camera, StructuredBuffer<float> points,
                              StructuredBuffer<uint> drawn, StructuredBuffer<uint> owners, StructuredBuffer<float> st,
                              float viewWidth, float viewHeight, float x, float y)
{
    const int width = int(camera[kPaintViewMapWidth]);
    const int height = int(camera[kPaintViewMapHeight]);
    const float u = x / viewWidth;
    const float v = y / viewHeight;
    const PaintViewRay ray = paintViewRay(camera, u, v);
    const float mu = (u - camera[kPaintViewRegion]) / camera[kPaintViewRegion + 2u];
    const float mv = (v - camera[kPaintViewRegion + 1u]) / camera[kPaintViewRegion + 3u];
    const int x0 = int(floor(mu * float(width) - 0.5));
    const int y0 = int(floor(mv * float(height) - 0.5));
    PaintViewCandidate best;
    best.drawn = 0u;
    best.distance = 0.0;
    best.weights = float3(0.0);
    paintViewConsider(best, points, drawn, paintViewEntry(map, width, height, x0, y0), ray);
    paintViewConsider(best, points, drawn, paintViewEntry(map, width, height, x0 + 1, y0), ray);
    paintViewConsider(best, points, drawn, paintViewEntry(map, width, height, x0, y0 + 1), ray);
    paintViewConsider(best, points, drawn, paintViewEntry(map, width, height, x0 + 1, y0 + 1), ray);

    const bool onView = (mu >= 0.0) && (mu <= 1.0) && (mv >= 0.0) && (mv <= 1.0);
    return paintViewHitOf(best, onView, points, drawn, owners, st);
}

float3 paintViewNodeVector(StructuredBuffer<uint> nodes, uint node, uint at)
{
    const uint i = 8u * node + at;
    return float3(asfloat(nodes[i]), asfloat(nodes[i + 1u]), asfloat(nodes[i + 2u]));
}

// Where a ray meets triangle (a, b, c), by the Pluecker test Embree's robust scenes run, which
// PaintMeshIndex's scene is: each edge's side is computed from the edge's own two corners relative
// to the ray's origin, so the triangle across a shared edge gets the same value negated and no
// point between them is lost, and the only slack is float epsilon of the edges' sum, far less than
// any fixed weight margin, so a ray grazing an occluder's outer edge misses it as Embree's does.
// Weights and distance are as rtcIntersect1() reports them; either facing is met.
struct PaintViewMeeting
{
    bool met;
    float distance;
    float3 weights;
};

// Embree's stable_triangle_normal(): of the two crosses that give the normal, per axis the one
// whose products cancel less.
float3 paintViewStableNormal(float3 a, float3 b, float3 c)
{
    const float abX = a.z * b.y;
    const float abY = a.x * b.z;
    const float abZ = a.y * b.x;
    const float bcX = b.z * c.y;
    const float bcY = b.x * c.z;
    const float bcZ = b.y * c.x;
    const float3 crossAb = float3(a.y * b.z - abX, a.z * b.x - abY, a.x * b.y - abZ);
    const float3 crossBc = float3(b.y * c.z - bcX, b.z * c.x - bcY, b.x * c.y - bcZ);
    return float3((abs(abX) < abs(bcX)) ? crossAb.x : crossBc.x, (abs(abY) < abs(bcY)) ? crossAb.y : crossBc.y,
                  (abs(abZ) < abs(bcZ)) ? crossAb.z : crossBc.z);
}

PaintViewMeeting paintViewMeet(float3 a, float3 b, float3 c, float3 origin, float3 direction)
{
    const float3 v0 = a - origin;
    const float3 v1 = b - origin;
    const float3 v2 = c - origin;
    const float3 e0 = v2 - v0;
    const float3 e1 = v0 - v1;
    const float3 e2 = v1 - v2;
    const float u = dot(cross(e0, v2 + v0), direction);
    const float v = dot(cross(e1, v0 + v1), direction);
    const float w = dot(cross(e2, v1 + v2), direction);
    const float uvw = u + v + w;
    // std::numeric_limits<float>::epsilon(), Embree's ulp.
    const float eps = 1.1920929e-7 * abs(uvw);
    const bool inside = (min(u, min(v, w)) >= -eps) || (max(u, max(v, w)) <= eps);
    const float3 normal = paintViewStableNormal(e0, e1, e2);
    const float den = 2.0 * dot(normal, direction);
    const float t = 2.0 * dot(v0, normal);
    const float scale = (abs(uvw) < 1e-18) ? 0.0 : 1.0 / uvw;
    const float w1 = min(u * scale, 1.0);
    const float w2 = min(v * scale, 1.0);
    PaintViewMeeting meeting;
    meeting.met = inside && (den != 0.0);
    meeting.distance = (den != 0.0) ? t / den : 0.0;
    meeting.weights = float3(1.0 - w1 - w2, w1, w2);
    return meeting;
}

// The nearest drawn triangle a ray meets from tNear to tFar, in units of its direction, as Embree's
// rtcIntersect1() finds it, through the hierarchy GpuTexelPaint::planHierarchy() builds: per node
// in depth-first order, eight words: its box's low and high corners as float bits, the node past its
// subtree, then for a leaf (first << 3) | count of its triangles in order, 0 for an inner node,
// whose first child follows it. With anyHit the walk ends at the first triangle met, as
// rtcOccluded1() needs no more.
PaintViewCandidate paintViewTrace(StructuredBuffer<uint> nodes, StructuredBuffer<uint> order, uint nodeCount,
                                  StructuredBuffer<float> points, StructuredBuffer<uint> drawn, float3 origin,
                                  float3 direction, float tNear, float tFar, bool anyHit)
{
    // Axis-parallel rays would multiply a zero by an infinity in the slab test.
    const float3 safe = float3(abs(direction.x) > 1e-20 ? direction.x : 1e-20, abs(direction.y) > 1e-20 ? direction.y : 1e-20,
                               abs(direction.z) > 1e-20 ? direction.z : 1e-20);
    const float3 inverse = 1.0 / safe;
    PaintViewCandidate best;
    best.drawn = 0u;
    best.distance = tFar;
    best.weights = float3(0.0);
    bool searching = tFar >= tNear;
    uint node = 0u;
    while (searching && (node < nodeCount)) {
        const float3 t0 = (paintViewNodeVector(nodes, node, 0u) - origin) * inverse;
        const float3 t1 = (paintViewNodeVector(nodes, node, 3u) - origin) * inverse;
        const float3 near = min(t0, t1);
        const float3 far = max(t0, t1);
        const float enter = max(max(near.x, near.y), max(near.z, tNear));
        // A little past the far plane, so that rounding never loses a box the ray grazes.
        const float leave = min(min(far.x, far.y), min(far.z, best.distance)) * 1.0000005;
        const bool inside = enter <= leave;
        const uint packed = nodes[8u * node + 7u];
        const uint count = packed & 7u;
        if (inside && (count > 0u)) {
            const uint first = packed >> 3;
            for (uint k = 0u; k < count; ++k) {
                const uint triangle = order[first + k];
                const PaintViewMeeting meeting = paintViewMeet(paintViewPoint(points, drawn, triangle, 0u), paintViewPoint(points, drawn, triangle, 1u),
                                                               paintViewPoint(points, drawn, triangle, 2u), origin, direction);
                // Of triangles met at one distance, the last walked to is kept.
                if (meeting.met && (meeting.distance >= tNear) && (meeting.distance <= best.distance)) {
                    best.drawn = triangle + 1u;
                    best.distance = meeting.distance;
                    best.weights = meeting.weights;
                }
            }
        }
        node = (inside && (count == 0u)) ? node + 1u : nodes[8u * node + 6u];
        searching = !anyHit || (best.drawn == 0u);
    }
    return best;
}

// The surface at paint-space (x, y) of a view viewWidth x viewHeight, as Setup::raycast() finds it,
// on the view or off it: the nearest drawn triangle from the near plane to the far one, through the
// hierarchy paintViewTrace() walks. The other buffers are as paintViewResolve() reads them.
PaintViewHit paintViewCast(StructuredBuffer<uint> nodes, StructuredBuffer<uint> order, uint nodeCount,
                           StructuredBuffer<float> camera, StructuredBuffer<float> points, StructuredBuffer<uint> drawn,
                           StructuredBuffer<uint> owners, StructuredBuffer<float> st, float viewWidth, float viewHeight, float x,
                           float y)
{
    const PaintViewRay ray = paintViewRay(camera, x / viewWidth, y / viewHeight);
    const bool perspective = camera[kPaintViewPerspective] != 0.0;
    const float nearDepth = camera[kPaintViewNear];
    const float farDepth = camera[kPaintViewFar];
    const float tNear = perspective ? 1.0 : 0.0;
    const float tFar = perspective ? farDepth / nearDepth : farDepth - nearDepth;
    const PaintViewCandidate best = paintViewTrace(nodes, order, nodeCount, points, drawn, ray.origin, ray.direction, tNear, tFar, false);
    return paintViewHitOf(best, true, points, drawn, owners, st);
}

// Whether the camera sees point p, at view depth `depth`, past whatever lies between it and the
// near plane, as PaintMeshIndex::visible() casts its occlusion ray: from p toward the camera, from
// bias of p's distance on. The caller tests p's facing and its place in the window.
bool paintViewSeen(StructuredBuffer<uint> nodes, StructuredBuffer<uint> order, uint nodeCount, StructuredBuffer<float> camera,
                   StructuredBuffer<float> points, StructuredBuffer<uint> drawn, float3 p, float depth, float bias)
{
    const bool perspective = camera[kPaintViewPerspective] != 0.0;
    const float3 eye = float3(camera[kPaintViewEye], camera[kPaintViewEye + 1u], camera[kPaintViewEye + 2u]);
    const float3 toward = float3(camera[kPaintViewToward], camera[kPaintViewToward + 1u], camera[kPaintViewToward + 2u]);
    const float nearDepth = camera[kPaintViewNear];
    const float3 offset = eye - p;
    const float distance = length(offset);
    const float3 direction = (perspective && (distance > 0.0)) ? offset / distance : toward;
    const float tNear = perspective ? distance * bias : depth * bias;
    const float tFar = perspective ? distance * (1.0 - nearDepth / depth) : depth - nearDepth;
    const PaintViewCandidate blocker = paintViewTrace(nodes, order, nodeCount, points, drawn, p, direction, tNear, tFar, true);
    return !(tFar > tNear) || (blocker.drawn == 0u);
}

// Where Sampler::bilinear() reads st in a tile of size texels on a side: the texel of its lower-left
// neighbour and the weights toward the next column and row, which it reads clamped to the tile.
struct PaintViewBilinear
{
    int x0;
    int y0;
    float wx;
    float wy;
};

PaintViewBilinear paintViewBilinear(int tile, float2 st, int size)
{
    const float fx = (st.x - float((tile - 1001) % 10)) * float(size) - 0.5;
    const float fy = (st.y - float((tile - 1001) / 10)) * float(size) - 0.5;
    PaintViewBilinear b;
    b.x0 = int(floor(fx));
    b.y0 = int(floor(fy));
    b.wx = fx - floor(fx);
    b.wy = fy - floor(fy);
    return b;
}

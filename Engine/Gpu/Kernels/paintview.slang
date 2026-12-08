// What the paint camera sees at a point of its paint space, read from the view map paint_view draws:
// the device twin of TexelSplat's Setup::raycast, for the kernels that sample the paint as the view
// shows it.
//
// The map holds, per pixel, the drawn triangle nearest the camera + 1 (0 for none) and its weights
// at the pixel's centre. A point between pixel centres takes, of the triangles of the four pixels
// around it, the nearest one its ray passes through, intersected exactly at the point; a point no
// such triangle holds is a miss, as is one an occluder or a target without st holds.

// The camera buffer GpuTexelPaint::setCamera() writes, past the floats paint_dabs reads: the ray's
// origin and direction at the view's bottom-left corner, what each moves by across the view's
// width and height, whether it is perspective, then the map's width and height and the region of
// the view it covers: its bottom-left corner and size, in units of the view's width and height. A
// perspective camera moves the direction and an orthographic one the origin, both affine in the
// point.
static const uint kPaintViewOrigin = 28u;
static const uint kPaintViewDirection = 31u;
static const uint kPaintViewAcross = 34u;
static const uint kPaintViewUp = 37u;
static const uint kPaintViewPerspective = 40u;
static const uint kPaintViewMapWidth = 41u;
static const uint kPaintViewMapHeight = 42u;
static const uint kPaintViewRegion = 43u;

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

// The surface at paint-space (x, y) of a view viewWidth x viewHeight, as Setup::raycast() finds it.
// map is the view map; camera, points and drawn the buffers the depth map is drawn from; owners holds
// per drawn triangle its target triangle + 1 where that has st, 0 otherwise, with kPaintViewTarget
// set for any target's triangle; st the targets' st, six floats per triangle. A point off the map's
// region is a miss.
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
    const uint entry = (onView && (best.drawn != 0u)) ? owners[best.drawn - 1u] : 0u;
    const uint owner = entry & ~kPaintViewTarget;
    const uint triangle = (owner != 0u) ? owner - 1u : 0u;
    const float3 w = best.weights;
    const uint chosen = (best.drawn != 0u) ? best.drawn - 1u : 0u;
    const uint s = 6u * triangle;
    PaintViewHit hit;
    hit.triangle = triangle;
    hit.weights = w;
    hit.position = w.x * paintViewPoint(points, drawn, chosen, 0u) + w.y * paintViewPoint(points, drawn, chosen, 1u)
                   + w.z * paintViewPoint(points, drawn, chosen, 2u);
    hit.st = w.x * float2(st[s], st[s + 1u]) + w.y * float2(st[s + 2u], st[s + 3u]) + w.z * float2(st[s + 4u], st[s + 5u]);
    hit.tile = paintViewTile(hit.st);
    hit.found = (owner != 0u) && (hit.tile >= 1001);
    hit.onTarget = (entry & kPaintViewTarget) != 0u;
    return hit;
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

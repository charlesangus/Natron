// Which target triangle covers each texel of a region of one UDIM tile, and where on it the texel's
// centre lies, drawn in texture space as SceneRaster::rasterizeTexels() finds texels.

// u, v per corner, six per triangle.
[[vk::binding(0, 0)]] StructuredBuffer<float> paintSurfaceSt;
// Per triangle: bit 0 is set when it has st.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintSurfaceFlags;

// The tile is (tileU, tileV) in st, size texels on a side; the attachment holds its texels
// [x1, x1 + width) x [y1, y1 + height), rows bottom-up.
struct PaintSurfaceParams
{
    int tileU;
    int tileV;
    int size;
    int x1;
    int y1;
    int width;
    int height;
    int pad;
};
[[vk::push_constant]] ConstantBuffer<PaintSurfaceParams> paintSurface;

struct PaintSurfaceVarying
{
    float4 position : SV_Position;
};

// Corner k of the triangle in texels of the region. The tile's offset is taken off in float and the
// scale is a power of two, as rasterizeTexels() computes it, so the result is exact.
float2 paintSurfaceCorner(uint triangle, uint k)
{
    const uint i = 6 * triangle + 2 * k;
    const float tx = (paintSurfaceSt[i] - float(paintSurface.tileU)) * float(paintSurface.size) - float(paintSurface.x1);
    const float ty = (paintSurfaceSt[i + 1] - float(paintSurface.tileV)) * float(paintSurface.size) - float(paintSurface.y1);
    return float2(tx, ty);
}

// How far, in texels, each edge is pushed out before the device rasterises the triangle.
static const float kPaintSurfaceMargin = 0.5;

// Corner k of the triangle with every edge moved kPaintSurfaceMargin outward. The device's rule for
// a centre on an edge is its own and may give it to neither of two triangles by rasterizeTexels()'
// rule, so the device draws past every edge and the fragment test alone decides.
float2 paintSurfaceDilatedCorner(uint triangle, uint k)
{
    const float2 t = paintSurfaceCorner(triangle, k);
    const float2 next = paintSurfaceCorner(triangle, (k + 1u) % 3u);
    const float2 previous = paintSurfaceCorner(triangle, (k + 2u) % 3u);
    const float area = (next.x - t.x) * (previous.y - t.y) - (next.y - t.y) * (previous.x - t.x);
    const float lengthIn = length(t - previous);
    const float lengthOut = length(next - t);
    if ((area == 0.0) || !(lengthIn > 0.0) || !(lengthOut > 0.0)) {
        return t;
    }
    const float sign = (area > 0.0) ? 1.0 : -1.0;
    const float2 normalIn = sign * float2(t.y - previous.y, previous.x - t.x) / lengthIn;
    const float2 normalOut = sign * float2(next.y - t.y, t.x - next.x) / lengthOut;
    // The miter grows without bound as the corner's angle closes; past this the sliver's tip, within
    // the margin of it, may be left to the device's rule.
    const float bend = max(1.0 + dot(normalIn, normalOut), 1e-6);
    return t + kPaintSurfaceMargin * (normalIn + normalOut) / bend;
}

[shader("vertex")]
PaintSurfaceVarying paintSurfaceVertex(uint vertex : SV_VulkanVertexID)
{
    const uint triangle = vertex / 3;
    const float2 t = paintSurfaceDilatedCorner(triangle, vertex - 3 * triangle);
    const bool hasSt = (paintSurfaceFlags[triangle] & 1u) != 0u;
    PaintSurfaceVarying o;
    // A triangle without st collapses to one point outside the view, which covers nothing.
    o.position = hasSt ? float4(t.x / float(paintSurface.width) * 2.0 - 1.0, t.y / float(paintSurface.height) * 2.0 - 1.0, 0.0, 1.0)
                       : float4(-2.0, -2.0, 0.0, 1.0);
    return o;
}

float paintSurfaceEdge(float2 a, float2 b, float px, float py, float sign)
{
    return sign * ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x));
}

bool paintSurfaceOwns(float2 a, float2 b, float sign)
{
    const float dx = sign * (b.x - a.x);
    const float dy = sign * (b.y - a.y);
    return (dy > 0.0) || ((dy == 0.0) && (dx < 0.0));
}

bool paintSurfaceInside(float e, bool owns)
{
    return (e > 0.0) || ((e == 0.0) && owns);
}

// (triangle + 1, then the weights of its corners 0, 1 and 2 as float bits). A texel the device
// covers but rasterizeTexels()' edge rule leaves out is discarded, so that the two differ only where
// a centre lies on an edge within rounding.
[shader("fragment")]
uint4 paintSurfaceFragment(PaintSurfaceVarying input, uint primitive : SV_PrimitiveID) : SV_Target
{
    const float2 t0 = paintSurfaceCorner(primitive, 0);
    const float2 t1 = paintSurfaceCorner(primitive, 1);
    const float2 t2 = paintSurfaceCorner(primitive, 2);
    const float px = input.position.x;
    const float py = input.position.y;
    const float area = (t1.x - t0.x) * (t2.y - t0.y) - (t1.y - t0.y) * (t2.x - t0.x);
    const float sign = (area > 0.0) ? 1.0 : -1.0;
    const float e0 = paintSurfaceEdge(t1, t2, px, py, sign);
    const float e1 = paintSurfaceEdge(t2, t0, px, py, sign);
    const float e2 = paintSurfaceEdge(t0, t1, px, py, sign);
    const bool inside = paintSurfaceInside(e0, paintSurfaceOwns(t1, t2, sign)) && paintSurfaceInside(e1, paintSurfaceOwns(t2, t0, sign))
                        && paintSurfaceInside(e2, paintSurfaceOwns(t0, t1, sign));
    const float sum = e0 + e1 + e2;
    if (!inside || !(sum > 0.0) || (area == 0.0)) {
        discard;
    }
    return uint4(primitive + 1u, asuint(e0 / sum), asuint(e1 / sum), asuint(e2 / sum));
}

// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at 9ce30b0):
// flare/engine/tasks/common/disc.py and flare/engine/tasks/raytrace.py; this port is GPL-3.0-or-later.

// Engine/Gpu/GpuLensFlare.h mirrors GhostJob and TracedRay, and the vertex and triangle numbering must match
// LensFlareGhosts::DiscMesh. The numbering is decoded per thread rather than read from tables because a grid may have
// up to LensFlareGhosts::kMaxDivisions rings.

// One ghost's grid: its two bounces, its DiscMesh and where its vertices and triangles start among every ghost's.
struct GhostJob
{
    int bounce1;
    int bounce2;
    uint divisions;
    uint vertexOffset;
    uint triangleOffset;
    float radius;
    float centreX;
    float centreY;
    float axisX;
    float axisY;
    // DiscMesh::triangleArea of the grid.
    float triangleArea;
    uint reserved;
    // GhostGrid::sourceJacobian: how the ghost's image moves, in mm per radian, as the light turns.
    float jacobianXU;
    float jacobianXV;
    float jacobianYU;
    float jacobianYV;
};

// Optics::TraceResult on the image plane: position, direction, rrel, reflectance and the stop crossing.
struct TracedRay
{
    float x;
    float y;
    float dx;
    float dy;
    float dz;
    float rrel;
    float reflectance;
    float stopX;
    float stopY;
    uint valid;
};

static const float kHalfPi = 1.57079632679489662;

// LensFlareGhosts::insideClearApertures.
static const float kClearApertureTolerance = 1e-5;

// LensFlareGhosts::kOrientationWavelengths: two bits each in a uint.
static const uint kOrientationWavelengths = 16;

bool insideClearApertures(float rrel)
{
    return rrel <= 1.0 + kClearApertureTolerance;
}

// Taylor series to the first term below float precision on [-pi/4, pi/4]; the device's sin and cos may be accurate
// to only 2^-11, which would move a grid vertex on a 20 mm front surface by 0.01 mm.
float sinNear(float x)
{
    const float x2 = x * x;
    return x + x * x2 * (-1.0 / 6.0 + x2 * (1.0 / 120.0 + x2 * (-1.0 / 5040.0 + x2 * (1.0 / 362880.0))));
}

float cosNear(float x)
{
    const float x2 = x * x;
    return 1.0
        + x2 * (-0.5 + x2 * (1.0 / 24.0 + x2 * (-1.0 / 720.0 + x2 * (1.0 / 40320.0 + x2 * (-1.0 / 3628800.0)))));
}

// cos and sin of x from the quadrant and the remainder x - quadrant pi / 2 in [-pi/4, pi/4].
float2 cosSinQuadrant(uint quadrant, float x)
{
    const float c = cosNear(x);
    const float s = sinNear(x);
    switch (quadrant & 3)
    {
    case 0:
        return float2(c, s);
    case 1:
        return float2(-s, c);
    case 2:
        return float2(-c, -s);
    default:
        return float2(s, -c);
    }
}

// (cos, sin) of 2 pi point / count, reduced to the nearest quarter turn in integers so that no rounding of 2 pi
// enters.
float2 unitCircle(uint point, uint count)
{
    const uint quadrant = (8 * point + count) / (2 * count);
    const int remainder = int(4 * point) - int(quadrant * count);
    return cosSinQuadrant(quadrant, float(remainder) / float(count) * kHalfPi);
}

// (cos, sin) of x for |x| up to a few hundred, by Cody and Waite's two-part pi / 2.
float2 cosSin(float x)
{
    const float quadrant = round(x * (1.0 / kHalfPi));
    const float r = (x - quadrant * 1.5703125) - quadrant * 4.83826794897e-4;
    return cosSinQuadrant(uint(int(quadrant)), r);
}

// DiscMesh::vertexIndex.
uint discVertex(int ring, uint point)
{
    if (ring < 0)
    {
        return 0;
    }
    const uint r = uint(ring);
    return 1 + 3 * r * (r + 1) + point % (6 * (r + 1));
}

// The ring (-1 for the centre) and point of DiscMesh vertex v.
void discRingPoint(uint v, out int ring, out uint point)
{
    if (v == 0)
    {
        ring = -1;
        point = 0;
        return;
    }
    const uint u = v - 1;
    // The largest r with 3 r (r + 1) <= u; the float root may be one off either way.
    uint r = uint(max(0.0, (sqrt(9.0 + 12.0 * float(u)) - 3.0) / 6.0));
    if (r > 0 && 3 * r * (r + 1) > u)
    {
        r -= 1;
    }
    else if (3 * (r + 1) * (r + 2) <= u)
    {
        r += 1;
    }
    ring = int(r);
    point = u - 3 * r * (r + 1);
}

// DiscMesh::vertices(radius, divisions)[v], in the grid's unrotated, uncentred frame.
float2 discLocal(uint v, float radius, uint divisions)
{
    int ring;
    uint point;
    discRingPoint(v, ring, point);
    if (ring < 0)
    {
        return float2(0.0, 0.0);
    }
    const float scale = float(ring + 1) / float(divisions);
    return unitCircle(point, 6 * uint(ring + 1)) * (radius * scale);
}

// GhostGrid::position of local vertex v.
float2 gridPosition(GhostJob job, uint v)
{
    const float2 l = discLocal(v, job.radius, job.divisions);
    return float2(job.centreX + job.axisX * l.x - job.axisY * l.y, job.centreY + job.axisY * l.x + job.axisX * l.y);
}

// DiscMesh::triangles(d)[t] for any d whose mesh has triangle t: ring r holds 6 (2r + 1) triangles after the 6 r^2 of
// the rings inside it, in six runs of one corner triangle and r pairs.
uint3 discTriangle(uint t)
{
    uint r = uint(sqrt(float(t) / 6.0));
    if (r > 0 && 6 * r * r > t)
    {
        r -= 1;
    }
    else if (6 * (r + 1) * (r + 1) <= t)
    {
        r += 1;
    }
    const uint j = t - 6 * r * r;
    const uint run = 2 * r + 1;
    const uint sextant = j / run;
    const uint k = j % run;
    const int ring = int(r);
    const int inner = ring - 1;
    if (k == 0)
    {
        const uint point = sextant * (r + 1);
        return uint3(discVertex(inner, sextant * r), discVertex(ring, point + 1), discVertex(ring, point));
    }
    const uint m = (k - 1) / 2;
    const uint point = sextant * (r + 1) + 1 + m;
    const uint innerPoint = sextant * r + m;
    if ((k & 1) != 0)
    {
        return uint3(discVertex(inner, innerPoint), discVertex(inner, innerPoint + 1), discVertex(ring, point));
    }
    return uint3(discVertex(inner, innerPoint + 1), discVertex(ring, point + 1), discVertex(ring, point));
}

// Veltkamp's split: hi carries the top 12 bits of the significand, so products of halves are exact.
void splitHalves(float a, out float hi, out float lo)
{
    precise float t = a * 4097.0;
    precise float h = t - (t - a);
    precise float l = a - h;
    hi = h;
    lo = l;
}

// a * b as a rounded product and its exact error, by Dekker's product, as Vulkan does not require fma() to round once
// (lavapipe does not).
void twoProd(float a, float b, out float hi, out float lo)
{
    precise float p = a * b;
    float ah;
    float al;
    float bh;
    float bl;
    splitHalves(a, ah, al);
    splitHalves(b, bh, bl);
    precise float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    hi = p;
    lo = e;
}

// Twice the signed area of triangle abc. A sliver's two products nearly cancel, so each is taken with its exact
// rounding error and the errors are added back after the products are subtracted.
float doubleArea(float2 a, float2 b, float2 c)
{
    const float p = a.x - b.x;
    const float q = c.y - a.y;
    const float r = a.y - b.y;
    const float s = c.x - a.x;
    float pqHi;
    float pqLo;
    float rsHi;
    float rsLo;
    twoProd(p, q, pqHi, pqLo);
    twoProd(r, s, rsHi, rsLo);
    precise float hi = pqHi - rsHi;
    precise float lo = pqLo - rsLo;
    return hi + lo;
}

// LensFlareGhosts::triangleHealthy.
bool triangleHealthy(float2 a, float2 b, float2 c, float originalArea, float minArea, float minSliver)
{
    const float area = abs(doubleArea(a, b, c)) / 2.0;
    if (!(area > 0.0) || area < minArea * originalArea)
    {
        return false;
    }
    const float2 ab = b - a;
    const float2 bc = c - b;
    const float2 ca = a - c;
    const float squares = dot(ab, ab) + dot(bc, bc) + dot(ca, ca);
    const float quality = squares > 0.0 ? 4.0 * 1.73205080756887729 * area / squares : 0.0;
    return quality >= minSliver;
}

import lensflare_mesh;

// The LensFlare ghost tracer and the statistics its preprocessing sizes grids by: Optics::TraceSystem::traceGhost
// (Engine/Optics/Trace.cpp), Optics::surfaceReflectance (Engine/Optics/Coating.cpp) and
// LensFlareGhosts::measureGhost (Engine/Nodes/Generator/LensFlareGhosts.cpp), which port realflare's raytracing.comp
// and preprocess.comp. Engine/Gpu/GpuLensFlare.h mirrors the structs.
//
// Devices need not have doubles, so the tracer differs from the CPU's in two places. A ray's z is kept relative to the
// vertex of the surface it is about to meet and shifted by the host's double gaps between vertices, so that its
// rounding is that of a sag rather than of a position 100 mm down the barrel; spheres and cylinders are solved in that
// frame through their curvature, by the root formula that does not cancel. Angles are carried as sines and cosines
// from cross and dot products, which keep the small angles that acos rounds away.

// LensSurface::shape: the surface as Optics::TraceSystem::intersect traces it.
static const uint kShapePlane = 0;
static const uint kShapeSphere = 1;
static const uint kShapeCylinderX = 2;
static const uint kShapeCylinderY = 3;
static const uint kShapeEvenAsphere = 4;
static const uint kShapeOddAsphere = 5;

static const uint kCoefficients = 8;

struct LensSurface
{
    uint shape;
    uint isStop;
    float curvature;
    float conic;
    float semiDiameter;
    // From this vertex to the next one, or to the image plane after the last surface.
    float gap;
    float coatingWavelengthNm;
    // 0 for an uncoated surface.
    float coatingIor;
    float coefficients[kCoefficients];
};

struct TraceHeader
{
    uint surfaceCount;
    uint wavelengthCount;
    uint ghostCount;
    uint vertexTotal;
    // Per ghost, for the preprocessing passes, whose grids all have the same divisions.
    uint gridTriangles;
    uint gridVertices;
    uint reserved0;
    uint reserved1;
    float directionX;
    float directionY;
    float directionZ;
    // Where TraceSystem::rayAtFrontSurface's probe starts, and where a ray whose probe missed starts, relative to the
    // first vertex.
    float probeZ;
    float missZ;
    // 1 / fStop, or infinity.
    float stopLimit;
    float reserved2;
    float reserved3;
};

struct TriangleStat
{
    float area;
    float intensity;
    uint kept;
    uint reserved;
};

// LensFlareGhosts::GhostStats.
struct GhostStat
{
    uint hasTriangles;
    uint hasBounds;
    uint triangles;
    uint reserved0;
    float meanIntensity;
    float meanArea;
    float areaVariance;
    float boundsCentreX;
    float boundsCentreY;
    float boundsRadius;
    float reserved1;
    float reserved2;
};

StructuredBuffer<LensSurface> surfaces;
// Surface i's index at wavelength w at (i + 1) * wavelengthCount + w; the first wavelengthCount are the air in front.
StructuredBuffer<float> iors;
StructuredBuffer<float> wavelengths;
StructuredBuffer<TraceHeader> header;
StructuredBuffer<GhostJob> ghosts;
// Wavelength w's ray of vertex v at w * vertexTotal + v.
RWStructuredBuffer<TracedRay> rays;
RWStructuredBuffer<TriangleStat> triangleStats;
RWStructuredBuffer<GhostStat> ghostStats;

// The first thread or group of this dispatch: the host splits passes over the device's group count limit.
struct TracePass
{
    uint base;
};
[[vk::push_constant]] ConstantBuffer<TracePass> pass;

// A root this far behind the ray's origin is rounding on a ray that starts on the surface. Wider than the CPU's
// 1e-9, which is below a float sag's rounding.
static const float kBehindTolerance = 1e-5;
static const int kAsphereIterations = 12;
// The CPU's 1e-7 is below the rounding of a few millimetres of sag; one more Newton step after this tolerance brings
// the hit to the float's own precision.
static const float kAsphereTolerance = 4e-6;
static const float kMinIncidenceSine = 1e-6;

struct Hit
{
    float3 position;
    float3 normal;
    float cosIncidence;
    float sinIncidence;
};

Hit noHit()
{
    Hit h;
    h.position = float3(0.0, 0.0, 0.0);
    h.normal = float3(0.0, 0.0, 1.0);
    h.cosIncidence = 1.0;
    h.sinIncidence = 0.0;
    return h;
}

void faceAgainst(float3 d, inout Hit hit)
{
    if (dot(hit.normal, d) > 0.0)
    {
        hit.normal = -hit.normal;
    }
    hit.cosIncidence = clamp(-dot(d, hit.normal), -1.0, 1.0);
    hit.sinIncidence = min(length(cross(d, hit.normal)), 1.0);
}

bool intersectPlane(float3 o, float3 d, out Hit hit)
{
    hit = noHit();
    if (d.z == 0.0)
    {
        return false;
    }
    const float t = -o.z / d.z;
    if (t < -kBehindTolerance)
    {
        return false;
    }
    hit.position = float3(o.xy + d.xy * t, 0.0);
    hit.normal = float3(0.0, 0.0, 1.0);
    faceAgainst(d, hit);
    return true;
}

// curvature (|m p|^2) - 2 z = 0 with mask m on x and y: the sphere or cylinder through the vertex, multiplied through
// by its curvature. Of the two roots, the first ahead of the ray on the vertex's side of the centre.
bool intersectQuadric(float3 o, float3 d, float curvature, float2 mask, out Hit hit)
{
    hit = noHit();
    const float3 dm = float3(d.xy * mask, d.z);
    const float dd = dot(dm, dm);
    if (dd < 1e-16)
    {
        return false;
    }
    const float3 om = float3(o.xy * mask, o.z);
    const float a = curvature * dd;
    const float b = curvature * dot(om, dm) - dm.z;
    const float c = curvature * dot(om, om) - 2.0 * om.z;
    const float disc = b * b - a * c;
    if (disc < 0.0)
    {
        return false;
    }
    const float q = -(b + (b < 0.0 ? -sqrt(disc) : sqrt(disc)));
    float near = q != 0.0 ? c / q : 0.0;
    float far = a != 0.0 ? q / a : near;
    if (far < near)
    {
        const float swap = near;
        near = far;
        far = swap;
    }
    for (int root = 0; root < 2; ++root)
    {
        const float t = root == 0 ? near : far;
        if (t < -kBehindTolerance)
        {
            continue;
        }
        const float3 p = o + d * t;
        if (curvature * p.z > 1.0)
        {
            continue;
        }
        hit.position = p;
        hit.normal = normalize(float3(curvature * p.x * mask.x, curvature * p.y * mask.y, curvature * p.z - 1.0));
        faceAgainst(d, hit);
        return true;
    }
    return false;
}

float asphereSag(uint s, float r)
{
    const float c = surfaces[s].curvature;
    const float r2 = r * r;
    float sag = 0.0;
    if (c != 0.0)
    {
        const float radicand = max(0.0, 1.0 - (1.0 + surfaces[s].conic) * c * c * r2);
        sag = c * r2 / (1.0 + sqrt(radicand));
    }
    const float x = surfaces[s].shape == kShapeOddAsphere ? r : r2;
    float poly = 0.0;
    for (int i = int(kCoefficients) - 1; i >= 0; --i)
    {
        poly = poly * x + surfaces[s].coefficients[i];
    }
    return sag + poly * x;
}

float asphereSlope(uint s, float r)
{
    const float c = surfaces[s].curvature;
    const float r2 = r * r;
    float slope = 0.0;
    if (c != 0.0)
    {
        const float root = sqrt(max(0.0, 1.0 - (1.0 + surfaces[s].conic) * c * c * r2));
        slope = c * r / max(root, 1e-9);
    }
    const bool odd = surfaces[s].shape == kShapeOddAsphere;
    const float x = odd ? r : r2;
    float poly = 0.0;
    for (int i = int(kCoefficients) - 1; i >= 0; --i)
    {
        poly = poly * x + (odd ? float(i) + 1.0 : 2.0 * float(i) + 2.0) * surfaces[s].coefficients[i];
    }
    return slope + (odd ? poly : poly * r);
}

// Newton's method on z(t) - sag(r(t)) from the vertex plane, as the CPU's intersectAsphere.
bool intersectAsphere(uint s, float3 o, float3 d, out Hit hit)
{
    hit = noHit();
    if (d.z == 0.0)
    {
        return false;
    }
    float t = max(1e-6, -o.z / d.z);
    bool converged = false;
    for (int iteration = 0; iteration < kAsphereIterations; ++iteration)
    {
        const float3 p = o + d * t;
        const float r = length(p.xy);
        const float residual = p.z - asphereSag(s, r);
        const float radiusRate = r > 1e-12 ? dot(p.xy, d.xy) / r : 0.0;
        const float rate = d.z - asphereSlope(s, r) * radiusRate;
        if (abs(residual) < kAsphereTolerance)
        {
            converged = true;
            if (abs(rate) >= 1e-12)
            {
                t = max(1e-6, t - residual / rate);
            }
            break;
        }
        if (abs(rate) < 1e-12)
        {
            break;
        }
        float next = t - residual / rate;
        // Large steps overshoot into the region where the conic is undefined.
        if (abs(next - t) > 10.0)
        {
            next = t + (next > t ? 10.0 : -10.0);
        }
        if (next < 1e-6)
        {
            break;
        }
        t = next;
    }
    const float3 p = o + d * t;
    const float r = length(p.xy);
    if (!converged)
    {
        converged = abs(p.z - asphereSag(s, r)) < kAsphereTolerance;
    }
    if (!converged)
    {
        return false;
    }
    hit.position = p;
    if (r < 1e-12)
    {
        hit.normal = float3(0.0, 0.0, 1.0);
    }
    else
    {
        const float slope = asphereSlope(s, r);
        hit.normal = normalize(float3(-slope * p.x / r, -slope * p.y / r, 1.0));
    }
    faceAgainst(d, hit);
    return true;
}

// o is relative to surface s's vertex.
bool intersectSurface(uint s, float3 o, float3 d, out Hit hit)
{
    const uint shape = surfaces[s].shape;
    if (shape == kShapeEvenAsphere || shape == kShapeOddAsphere)
    {
        return intersectAsphere(s, o, d, hit);
    }
    if (shape == kShapePlane)
    {
        return intersectPlane(o, d, hit);
    }
    const float2 mask = shape == kShapeCylinderX ? float2(0.0, 1.0)
        : (shape == kShapeCylinderY ? float2(1.0, 0.0) : float2(1.0, 1.0));
    return intersectQuadric(o, d, surfaces[s].curvature, mask, hit);
}

// TraceSystem::ior; surface -1 is the air in front of the lens.
float surfaceIor(int surface, uint w)
{
    return iors[uint(surface + 1) * header[0].wavelengthCount + w];
}

// Optics::fresnelAntiReflection from the sines and cosines of theta0.
float fresnelAntiReflection(float s0, float c0, float wavelength, float thickness, float n0, float n1, float n2)
{
    const float s1 = s0 * n0 / n1;
    const float s2 = s0 * n0 / n2;
    // Where the CPU's asin has no real value its result is not finite, which surfaceReflectance turns into 0.
    if (s1 > 1.0 || s2 > 1.0)
    {
        return 0.0;
    }
    const float c1 = sqrt(max(0.0, 1.0 - s1 * s1));
    const float c2 = sqrt(max(0.0, 1.0 - s2 * s2));

    const float sinMinus01 = s0 * c1 - c0 * s1;
    const float sinPlus01 = s0 * c1 + c0 * s1;
    const float cosMinus01 = c0 * c1 + s0 * s1;
    const float cosPlus01 = c0 * c1 - s0 * s1;
    const float sinMinus12 = s1 * c2 - c1 * s2;
    const float sinPlus12 = s1 * c2 + c1 * s2;
    const float cosMinus12 = c1 * c2 + s1 * s2;
    const float cosPlus12 = c1 * c2 - s1 * s2;

    const float rs01 = -sinMinus01 / sinPlus01;
    const float rp01 = sinMinus01 * cosPlus01 / (cosMinus01 * sinPlus01);
    const float ts01 = 2.0 * s1 * c0 / sinPlus01;
    // The CPU follows realflare in multiplying by cos(theta0 - theta1).
    const float tp01 = ts01 * cosMinus01;
    const float rs12 = -sinMinus12 / sinPlus12;
    const float rp12 = sinMinus12 * cosPlus12 / (cosMinus12 * sinPlus12);

    const float ris = ts01 * ts01 * rs12;
    const float rip = tp01 * tp01 * rp12;
    const float relPhase = 4.0 * 3.14159265358979324 / wavelength * n1 * thickness * c1;
    const float phase = cosSin(relPhase).x;

    const float s = rs01 * rs01 + ris * ris + 2.0 * rs01 * ris * phase;
    const float p = rp01 * rp01 + rip * rip + 2.0 * rp01 * rip * phase;
    return (s + p) / 2.0;
}

// Optics::surfaceReflectance with the incidence from hit.
float surfaceReflectance(uint surface, Hit hit, float wavelength, float n1, float n2)
{
    if (n1 == n2)
    {
        return 0.0;
    }
    float s0 = hit.sinIncidence;
    float c0 = hit.cosIncidence;
    if (n1 * s0 > n2)
    {
        return 1.0;
    }
    if (s0 < kMinIncidenceSine)
    {
        s0 = kMinIncidenceSine;
        c0 = 1.0;
    }
    float r;
    const float coatingIor = surfaces[surface].coatingIor;
    if (coatingIor > 0.0)
    {
        const float nc = max(sqrt(n1 * n2), coatingIor);
        const float thickness = surfaces[surface].coatingWavelengthNm / (4.0 * nc);
        r = fresnelAntiReflection(s0, c0, wavelength, thickness, n1, nc, n2);
    }
    else
    {
        const float r0 = (n1 - n2) / (n1 + n2);
        const float base = r0 * r0;
        const float y = 1.0 - c0;
        r = base + (1.0 - base) * (y * y) * (y * y) * y;
    }
    return r > 0.0 && !isinf(r) && !isnan(r) ? r : 0.0;
}

TracedRay missedRay()
{
    TracedRay r;
    r.x = 0.0;
    r.y = 0.0;
    r.dx = 0.0;
    r.dy = 0.0;
    r.dz = 0.0;
    r.rrel = 0.0;
    r.reflectance = 1.0;
    r.stopX = 0.0;
    r.stopY = 0.0;
    r.valid = 0;
    return r;
}

// TraceSystem::trace of a ray at the first vertex's frame along a ghost path.
TracedRay traceGhost(float3 start, float3 direction, uint w, int bounce1, int bounce2)
{
    TracedRay result = missedRay();
    float3 p = start;
    float3 d = normalize(direction);
    const int n = int(header[0].surfaceCount);
    const float wavelength = wavelengths[w];
    int step = 0;
    int delta = 1;
    int i = 0;
    // Each surface is met at most three times on a two-bounce path.
    for (int guard = 0; guard < 3 * n + 3 && i >= 0 && i < n; ++guard)
    {
        const uint s = uint(i);
        Hit hit;
        if (!intersectSurface(s, p, d, hit))
        {
            return result;
        }
        p = hit.position;
        const float semiDiameter = surfaces[s].semiDiameter;
        if (surfaces[s].isStop != 0)
        {
            const float h = semiDiameter > 0.0 ? semiDiameter : 1.0;
            result.stopX = p.x / h;
            result.stopY = p.y / h;
        }
        else if (semiDiameter > 0.0)
        {
            result.rrel = max(result.rrel, length(p.xy) / semiDiameter);
        }
        const float before = surfaceIor(i - 1, w);
        const float after = surfaceIor(i, w);
        const float n1 = delta > 0 ? before : after;
        const float n2 = delta > 0 ? after : before;
        const bool bounce = (step == 0 && i == bounce1) || (step == 1 && i == bounce2);
        if (bounce)
        {
            d = d - hit.normal * (2.0 * dot(hit.normal, d));
            result.reflectance *= surfaceReflectance(s, hit, wavelength, n1, n2);
            ++step;
            delta = -delta;
        }
        else if (n1 != n2)
        {
            const float eta = n1 / n2;
            const float k = 1.0 - eta * eta * hit.sinIncidence * hit.sinIncidence;
            if (k < 0.0)
            {
                return result;
            }
            const float cosi = dot(hit.normal, d);
            d = normalize(d * eta - hit.normal * (eta * cosi + sqrt(k)));
        }
        if (delta > 0)
        {
            p.z -= surfaces[s].gap;
        }
        else if (i > 0)
        {
            p.z += surfaces[s - 1].gap;
        }
        i += delta;
    }
    if (i < n || step < 2)
    {
        return result;
    }
    // p is relative to the image plane now.
    if (d.z == 0.0)
    {
        return result;
    }
    const float t = -p.z / d.z;
    if (t < -kBehindTolerance)
    {
        return result;
    }
    result.x = p.x + d.x * t;
    result.y = p.y + d.y * t;
    result.dx = d.x;
    result.dy = d.y;
    result.dz = d.z;
    result.valid = 1;
    return result;
}

// The ghost whose vertices hold global vertex v: the last with vertexOffset <= v.
uint ghostOfVertex(uint v, uint ghostCount)
{
    uint lo = 0;
    uint hi = ghostCount;
    for (int iteration = 0; iteration < 32 && hi - lo > 1; ++iteration)
    {
        const uint mid = (lo + hi) / 2;
        if (ghosts[mid].vertexOffset <= v)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    return lo;
}

// Traces global vertex base + x of every ghost at wavelength y: the grid vertex's ray from the front surface, as
// LensFlareGhosts::gridRays and TraceSystem::rayAtFrontSurface make it.
[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_trace(uint3 tid : SV_DispatchThreadID)
{
    const uint v = pass.base + tid.x;
    const uint w = tid.y;
    const uint vertexTotal = header[0].vertexTotal;
    if (v >= vertexTotal || w >= header[0].wavelengthCount)
    {
        return;
    }
    const GhostJob job = ghosts[ghostOfVertex(v, header[0].ghostCount)];
    const float2 front = gridPosition(job, v - job.vertexOffset);
    const float3 direction = normalize(float3(header[0].directionX, header[0].directionY, header[0].directionZ));
    Hit probe;
    float3 start;
    if (intersectSurface(0, float3(front, header[0].probeZ), float3(0.0, 0.0, 1.0), probe))
    {
        start = probe.position - direction;
    }
    else
    {
        start = float3(front, header[0].missZ);
    }
    rays[w * vertexTotal + v] = traceGhost(start, direction, w, job.bounce1, job.bounce2);
}

// One triangle of measureGhost's loop: preprocessing triangle base + x, of ghost (base + x) / gridTriangles, from the
// rays of the first wavelength.
[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_preprocess_triangles(uint3 tid : SV_DispatchThreadID)
{
    const uint gt = pass.base + tid.x;
    const uint perGhost = header[0].gridTriangles;
    if (perGhost == 0 || gt >= header[0].ghostCount * perGhost)
    {
        return;
    }
    const GhostJob job = ghosts[gt / perGhost];
    const uint3 corners = discTriangle(gt % perGhost) + job.vertexOffset;
    const TracedRay a = rays[corners.x];
    const TracedRay b = rays[corners.y];
    const TracedRay c = rays[corners.z];
    TriangleStat stat;
    stat.area = 0.0;
    stat.intensity = 0.0;
    stat.kept = 0;
    stat.reserved = 0;
    const bool housed = insideClearApertures(a.rrel) || insideClearApertures(b.rrel) || insideClearApertures(c.rrel);
    if (a.valid != 0 && b.valid != 0 && c.valid != 0 && housed)
    {
        const float area = abs(doubleArea(float2(a.x, a.y), float2(b.x, b.y), float2(c.x, c.y))) / 2.0;
        // LensFlareGhosts::kMinPreprocessTriangleArea.
        if (area >= 1e-6)
        {
            const float reflectance = (a.reflectance + b.reflectance + c.reflectance) / 3.0;
            stat.area = area;
            stat.intensity = reflectance * job.triangleArea / area;
            stat.kept = 1;
        }
    }
    triangleStats[gt] = stat;
}

static const uint kReduceGroup = 256;
groupshared float sharedValues[kReduceGroup];

static const uint kSum = 0;
static const uint kMin = 1;
static const uint kMax = 2;

// The group's sum, minimum or maximum of value, returned to every thread.
float groupReduce(float value, uint lid, uint op)
{
    sharedValues[lid] = value;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = kReduceGroup / 2; stride > 0; stride >>= 1)
    {
        if (lid < stride)
        {
            const float other = sharedValues[lid + stride];
            const float mine = sharedValues[lid];
            sharedValues[lid] = op == kSum ? mine + other : (op == kMin ? min(mine, other) : max(mine, other));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    const float result = sharedValues[0];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

// raysInsideGhost before its stop test is applied.
bool rayInside(TracedRay r)
{
    return r.valid != 0 && !isinf(r.reflectance) && !isnan(r.reflectance) && insideClearApertures(r.rrel);
}

bool rayThroughStop(TracedRay r, float stopLimit)
{
    return max(abs(r.stopX), abs(r.stopY)) <= stopLimit;
}

// measureGhost's statistics of ghost base + group x from its preprocessing triangles and the first wavelength's rays.
[shader("compute")]
[numthreads(256, 1, 1)]
void lensflare_preprocess_reduce(uint3 gid : SV_GroupID, uint lid : SV_GroupIndex)
{
    const uint g = pass.base + gid.x;
    if (g >= header[0].ghostCount)
    {
        return;
    }
    const uint perGhost = header[0].gridTriangles;
    const uint vertices = header[0].gridVertices;
    const float stopLimit = header[0].stopLimit;
    const GhostJob job = ghosts[g];

    float count = 0.0;
    float areaSum = 0.0;
    float intensitySum = 0.0;
    for (uint t = lid; t < perGhost; t += kReduceGroup)
    {
        const TriangleStat s = triangleStats[g * perGhost + t];
        if (s.kept != 0)
        {
            count += 1.0;
            areaSum += s.area;
            intensitySum += s.intensity;
        }
    }
    count = groupReduce(count, lid, kSum);
    areaSum = groupReduce(areaSum, lid, kSum);
    intensitySum = groupReduce(intensitySum, lid, kSum);
    const float meanArea = count > 0.0 ? areaSum / count : 0.0;
    float squares = 0.0;
    for (uint t = lid; t < perGhost; t += kReduceGroup)
    {
        const TriangleStat s = triangleStats[g * perGhost + t];
        if (s.kept != 0)
        {
            squares += (s.area - meanArea) * (s.area - meanArea);
        }
    }
    squares = groupReduce(squares, lid, kSum);

    float anyThroughStop = 0.0;
    for (uint v = lid; v < vertices; v += kReduceGroup)
    {
        const TracedRay r = rays[job.vertexOffset + v];
        if (rayInside(r) && rayThroughStop(r, stopLimit))
        {
            anyThroughStop = 1.0;
        }
    }
    const bool stopTest = groupReduce(anyThroughStop, lid, kMax) > 0.0;
    float insideCount = 0.0;
    float minX = 3.4e38;
    float minY = 3.4e38;
    float maxX = -3.4e38;
    float maxY = -3.4e38;
    for (uint v = lid; v < vertices; v += kReduceGroup)
    {
        const TracedRay r = rays[job.vertexOffset + v];
        if (rayInside(r) && (!stopTest || rayThroughStop(r, stopLimit)))
        {
            const float2 l = discLocal(v, job.radius, job.divisions);
            insideCount += 1.0;
            minX = min(minX, l.x);
            minY = min(minY, l.y);
            maxX = max(maxX, l.x);
            maxY = max(maxY, l.y);
        }
    }
    insideCount = groupReduce(insideCount, lid, kSum);
    minX = groupReduce(minX, lid, kMin);
    minY = groupReduce(minY, lid, kMin);
    maxX = groupReduce(maxX, lid, kMax);
    maxY = groupReduce(maxY, lid, kMax);
    const float2 centre = float2((minX + maxX) / 2.0, (minY + maxY) / 2.0);
    float radius = 0.0;
    for (uint v = lid; v < vertices; v += kReduceGroup)
    {
        const TracedRay r = rays[job.vertexOffset + v];
        if (rayInside(r) && (!stopTest || rayThroughStop(r, stopLimit)))
        {
            radius = max(radius, length(discLocal(v, job.radius, job.divisions) - centre));
        }
    }
    radius = groupReduce(radius, lid, kMax);

    if (lid == 0)
    {
        GhostStat stat;
        stat.hasTriangles = count > 0.0 ? 1 : 0;
        stat.hasBounds = insideCount > 0.0 ? 1 : 0;
        stat.triangles = uint(count);
        stat.reserved0 = 0;
        stat.meanIntensity = count > 0.0 ? intensitySum / count : 0.0;
        stat.meanArea = meanArea;
        stat.areaVariance = count > 0.0 ? squares / count : 0.0;
        stat.boundsCentreX = insideCount > 0.0 ? centre.x : 0.0;
        stat.boundsCentreY = insideCount > 0.0 ? centre.y : 0.0;
        stat.boundsRadius = insideCount > 0.0 ? radius + job.radius / float(job.divisions) : 0.0;
        stat.reserved1 = 0.0;
        stat.reserved2 = 0.0;
        ghostStats[g] = stat;
    }
}

// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at 9ce30b0):
// flare/engine/tasks/shaders/flare.{vert,frag}; this port is GPL-3.0-or-later.

import lensflare_mesh;

// Held to LensFlareRaster::rasteriseGhosts by the parity tests; Engine/Gpu/GpuLensFlare.h mirrors the push block.
// Overlapping ghosts sum through additive RGBA32F blending, so a device that cannot blend float attachments renders
// LensFlare's ghosts on the CPU.

struct PrimHeader
{
    uint ghostCount;
    uint vertexTotal;
    uint triangleTotal;
    uint wavelengthCount;
    uint instanceCount;
    uint reserved;
    float minArea;
    float minSliver;
};

StructuredBuffer<PrimHeader> header;
StructuredBuffer<GhostJob> ghosts;
// Wavelength w's ray of global vertex v at w * vertexTotal + v.
StructuredBuffer<TracedRay> rays;
// Wavelength w's intensity of global triangle t at w * triangleTotal + t.
StructuredBuffer<float> intensities;
StructuredBuffer<uint> kept;
StructuredBuffer<uint> counts;
StructuredBuffer<uint> indices;
// GhostMesh::orientations of global vertex v.
StructuredBuffer<uint> orientations;
// One RGB weight per sample, in xyz.
StructuredBuffer<float4> colours;
// The ghost aperture image, imageWidth x imageHeight, the first row at stop y = -1.
StructuredBuffer<float> ghostImage;

struct RasterPass
{
    // The film map to target pixels, x = mapX.x * mm + mapX.z: each factor split into a float and the float of its
    // remainder.
    float4 mapX;
    float4 mapY;
    // 2 / the target's width and height: clip space spans the target.
    float2 clipScale;
    float stopScale;
    uint subWavelengths;
    // 0 draws without the ghost image.
    uint imageWidth;
    uint imageHeight;
    // The first compacted triangle of a draw.
    uint slotBase;
    // RasterSettings::lightSize, in radians.
    float lightSize;
    // The narrowest a triangle is drawn, in target pixels: one output pixel.
    float minFootprint;
    uint reserved0;
    uint reserved1;
    uint reserved2;
};
[[vk::push_constant]] ConstantBuffer<RasterPass> pass;

// LensFlareRaster's kGuardPixels: past it the CPU's snapped edge functions would overflow, so it drops the triangle.
static const float kGuardPixels = 2097152.0;
static const float kSubpixels = 256.0;

// A value hi + lo carried in two floats. The CPU snaps vertices to 1/256 pixel from double positions; a float
// position is off by up to a sixteenth of that step on a 4K frame, which would move many edges across pixel centres.
// Sums and products are the error-free transformations of Dekker and Knuth, which hold under -fp-mode precise.
struct Wide
{
    float hi;
    float lo;
};

Wide wide(float hi, float lo)
{
    Wide w;
    w.hi = hi;
    w.lo = lo;
    return w;
}

Wide twoSum(float a, float b)
{
    const float s = a + b;
    const float v = s - a;
    return wide(s, (a - (s - v)) + (b - v));
}

Wide quickTwoSum(float a, float b)
{
    const float s = a + b;
    return wide(s, b - (s - a));
}

Wide splitFloat(float a)
{
    const float c = 4097.0 * a;
    const float hi = c - (c - a);
    return wide(hi, a - hi);
}

Wide twoProduct(float a, float b)
{
    const float p = a * b;
    const Wide x = splitFloat(a);
    const Wide y = splitFloat(b);
    return wide(p, ((x.hi * y.hi - p) + x.hi * y.lo + x.lo * y.hi) + x.lo * y.lo);
}

Wide wideMul(Wide a, Wide b)
{
    const Wide p = twoProduct(a.hi, b.hi);
    return quickTwoSum(p.hi, p.lo + (a.hi * b.lo + a.lo * b.hi));
}

Wide wideAdd(Wide a, Wide b)
{
    const Wide s = twoSum(a.hi, b.hi);
    return quickTwoSum(s.hi, s.lo + (a.lo + b.lo));
}

// m / n.
Wide wideRatio(uint m, uint n)
{
    const float q = float(m) / float(n);
    const Wide p = twoProduct(q, float(n));
    return quickTwoSum(q, ((float(m) - p.hi) - p.lo) / float(n));
}

// std::llround of hi + lo: to nearest, halves away from zero.
int roundWide(Wide w)
{
    const float f = floor(w.hi);
    float t = (w.hi - f) + w.lo;
    int n = int(f);
    if (t < 0.0)
    {
        n -= 1;
        t += 1.0;
    }
    else if (t >= 1.0)
    {
        n += 1;
        t -= 1.0;
    }
    if (t > 0.5 || (t == 0.5 && n >= 0))
    {
        n += 1;
    }
    return n;
}

// The last ghost whose vertices or triangles start at or before index, by vertexOffset or triangleOffset.
uint ghostAt(uint index, bool byTriangle)
{
    uint lo = 0;
    uint hi = header[0].ghostCount;
    for (int iteration = 0; iteration < 32 && hi - lo > 1; ++iteration)
    {
        const uint mid = (lo + hi) / 2;
        const uint start = byTriangle ? ghosts[mid].triangleOffset : ghosts[mid].vertexOffset;
        if (start <= index)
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

// Adds the intensities at wavelengths k and next of the kept triangles among count consecutive ones of a triangle
// ring, from start, which may lie before the ring's first and wraps.
void addFaces(uint first, uint ringBase, uint ringSize, int start, uint count, uint k, uint next, inout float2 sum,
              inout uint n)
{
    const uint triangleTotal = header[0].triangleTotal;
    for (uint c = 0; c < count; ++c)
    {
        const uint face = first + ringBase + uint((start + int(c) + int(ringSize)) % int(ringSize));
        if (kept[face] != 0)
        {
            sum += float2(intensities[k * triangleTotal + face], intensities[next * triangleTotal + face]);
            n += 1;
        }
    }
}

// GhostWavelengthMesh::intensity of local vertex v at wavelengths k and next: the mean over its kept triangles. The
// triangles around a vertex are two or three of the ring it bounds from inside and four or three of the ring it
// bounds from outside, consecutive in DiscMesh::triangles() order.
float2 vertexIntensities(GhostJob job, uint v, uint k, uint next)
{
    float2 sum = float2(0.0, 0.0);
    uint n = 0;
    if (v == 0)
    {
        addFaces(job.triangleOffset, 0, 6, 0, 6, k, next, sum, n);
    }
    else
    {
        int ring;
        uint point;
        discRingPoint(v, ring, point);
        const uint q = uint(ring);
        const uint outerRun = 2 * q + 1;
        const uint sextant = point / (q + 1);
        const uint i = point % (q + 1);
        const int j = int(sextant * outerRun);
        if (i == 0)
        {
            addFaces(job.triangleOffset, 6 * q * q, 6 * outerRun, j - 1, 2, k, next, sum, n);
        }
        else
        {
            addFaces(job.triangleOffset, 6 * q * q, 6 * outerRun, j + 2 * int(i) - 2, 3, k, next, sum, n);
        }
        const uint r = q + 1;
        if (r < job.divisions)
        {
            const uint innerRun = 2 * r + 1;
            const uint innerSextant = point / r;
            const uint innerI = point % r;
            const int innerJ = int(innerSextant * innerRun);
            if (innerI == 0)
            {
                addFaces(job.triangleOffset, 6 * r * r, 6 * innerRun, innerJ - 2, 4, k, next, sum, n);
            }
            else
            {
                addFaces(job.triangleOffset, 6 * r * r, 6 * innerRun, innerJ + 2 * int(innerI) - 1, 3, k, next, sum,
                         n);
            }
        }
    }
    return n > 0 ? sum / float(n) : float2(0.0, 0.0);
}

// Sample s blends traced wavelength k with next by step / sub, as LensFlareRaster::sampleWavelengths.
struct Sample
{
    uint k;
    uint next;
    uint step;
    uint sub;
};

Sample decodeSample(uint s)
{
    const uint traced = header[0].wavelengthCount;
    Sample o;
    o.sub = traced > 1 ? max(pass.subWavelengths, 1u) : 1u;
    o.k = s / o.sub;
    o.next = min(o.k + 1, traced - 1);
    o.step = s % o.sub;
    return o;
}

Wide blendPosition(float a, float b, Sample sample)
{
    if (sample.step == 0)
    {
        return wide(a, 0.0);
    }
    return wideAdd(wide(a, 0.0), wideMul(twoSum(b, -a), wideRatio(sample.step, sample.sub)));
}

struct RasterVertex
{
    bool ok;
    // Unsnapped, in target pixels, as pixel + pixelLo.
    float2 pixel;
    float2 pixelLo;
    float2 snapped;
    float intensity;
    float reflectance;
    float rrel;
    float2 stop;
};

// LensFlareRaster's prepareVertices for global vertex v of job, the attributes only when asked for.
RasterVertex evaluateVertex(uint v, GhostJob job, Sample sample, bool attributes)
{
    const uint vertexTotal = header[0].vertexTotal;
    const TracedRay a = rays[sample.k * vertexTotal + v];
    const TracedRay b = rays[sample.next * vertexTotal + v];
    RasterVertex o;
    o.ok = false;
    o.pixel = float2(0.0, 0.0);
    o.pixelLo = float2(0.0, 0.0);
    o.snapped = float2(0.0, 0.0);
    o.intensity = 0.0;
    o.reflectance = 0.0;
    o.rrel = 0.0;
    o.stop = float2(0.0, 0.0);

    const Wide x = wideAdd(wideMul(wide(pass.mapX.x, pass.mapX.y), blendPosition(a.x, b.x, sample)),
                           wide(pass.mapX.z, pass.mapX.w));
    const Wide y = wideAdd(wideMul(wide(pass.mapY.x, pass.mapY.y), blendPosition(a.y, b.y, sample)),
                           wide(pass.mapY.z, pass.mapY.w));
    o.pixel = float2(x.hi, y.hi);
    o.pixelLo = float2(x.lo, y.lo);
    if (!(abs(x.hi) < kGuardPixels) || !(abs(y.hi) < kGuardPixels))
    {
        return o;
    }
    o.ok = true;
    o.snapped = float2(float(roundWide(wide(x.hi * kSubpixels, x.lo * kSubpixels))),
                       float(roundWide(wide(y.hi * kSubpixels, y.lo * kSubpixels))))
        / kSubpixels;
    if (!attributes)
    {
        return o;
    }
    const float blend = float(sample.step) / float(sample.sub);
    const float keep = 1.0 - blend;
    const float2 intensity = vertexIntensities(job, v - job.vertexOffset, sample.k,
                                               sample.step == 0 ? sample.k : sample.next);
    o.intensity = keep * intensity.x + blend * intensity.y;
    o.reflectance = keep * a.reflectance + blend * b.reflectance;
    o.rrel = keep * a.rrel + blend * b.rrel;
    o.stop = keep * float2(a.stopX, a.stopY) + blend * float2(b.stopX, b.stopY);
    return o;
}

struct GhostVarying
{
    float4 position : SV_Position;
    // Intensity, reflectance, rrel, and above 0 in a triangle with a vertex the CPU drops.
    noperspective float4 shading : TEXCOORD0;
    noperspective float2 stop : TEXCOORD1;
    nointerpolation float3 colour : TEXCOORD2;
};

// Every fragment of a triangle with a dropped vertex is clipped away by its depth below the near plane, and the flag
// discards any an implementation keeps on the edge left at depth 0.
GhostVarying hiddenVarying()
{
    GhostVarying o;
    o.position = float4(0.0, 0.0, -1.0, 1.0);
    o.shading = float4(0.0, 0.0, 0.0, 1.0);
    o.stop = float2(0.0, 0.0);
    o.colour = float3(0.0, 0.0, 0.0);
    return o;
}

GhostVarying varyingAt(float2 pixel, RasterVertex v, uint instance)
{
    GhostVarying o;
    o.position = float4(pixel * pass.clipScale - 1.0, 0.0, 1.0);
    o.shading = float4(v.intensity, v.reflectance, v.rrel, 0.0);
    o.stop = v.stop;
    o.colour = colours[instance].xyz;
    return o;
}

// LensFlareRaster's onFold: a corner where healthy triangles of both windings meet at wavelength k or next.
bool onFold(uint3 corners, uint k, uint next)
{
    const uint ws[2] = { k, next };
    for (int i = 0; i < 3; ++i)
    {
        const uint bits = orientations[corners[i]];
        for (int j = 0; j < 2; ++j)
        {
            if (ws[j] < kOrientationWavelengths && ((bits >> (2 * ws[j])) & 3u) == 3u)
            {
                return true;
            }
        }
    }
    return false;
}

float finiteOrZero(float x)
{
    return isnan(x) || isinf(x) ? 0.0 : x;
}

// LensFlareRaster's widen, for corner `corner` of the triangle a, b, c. The footprint is one output pixel, or the
// light disc's extent across the longest edge when wider. A triangle at least that tall across its longest edge is
// left as it is. So is one that triangleHealthy keeps whole while the light disc is no wider than a pixel, and one
// whose widened corner would leave the guard band; each returns false. Otherwise the triangle grows across that
// edge to the footprint about its centroid, and the corner gets its snapped widened position and the even intensity
// that keeps the triangle's light.
bool widenCorner(RasterVertex a, RasterVertex b, RasterVertex c, uint corner, GhostJob job, out float2 snapped,
                 out float intensity)
{
    snapped = float2(0.0, 0.0);
    intensity = 0.0;
    RasterVertex v[3] = { a, b, c };
    int base = 0;
    float longest = -1.0;
    for (int e = 0; e < 3; ++e)
    {
        const RasterVertex from = v[e];
        const RasterVertex to = v[(e + 1) % 3];
        const float2 d = (to.pixel - from.pixel) + (to.pixelLo - from.pixelLo);
        const float squared = dot(d, d);
        if (squared > longest)
        {
            longest = squared;
            base = e;
        }
    }
    const RasterVertex p = v[base];
    const RasterVertex q = v[(base + 1) % 3];
    const RasterVertex r = v[(base + 2) % 3];
    const float len = sqrt(longest);
    if (!(len > 0.0))
    {
        return false;
    }
    const float2 pq = (q.pixel - p.pixel) + (q.pixelLo - p.pixelLo);
    const float2 pr = (r.pixel - p.pixel) + (r.pixelLo - p.pixelLo);
    float2 n = float2(-pq.y, pq.x) / len;
    float height = dot(pr, n);
    if (height < 0.0)
    {
        n = -n;
        height = -height;
    }
    const float size = max(pass.lightSize, 0.0);
    const float sx = pass.mapX.x + pass.mapX.y;
    const float sy = pass.mapY.x + pass.mapY.y;
    const float e0 = finiteOrZero(size * sx * job.jacobianXU);
    const float e1 = finiteOrZero(size * sx * job.jacobianXV);
    const float e2 = finiteOrZero(size * sy * job.jacobianYU);
    const float e3 = finiteOrZero(size * sy * job.jacobianYV);
    const float across = length(float2(e0 * n.x + e2 * n.y, e1 * n.x + e3 * n.y));
    const float footprint = max(pass.minFootprint, 2.0 * across);
    if (!(height < footprint))
    {
        return false;
    }
    if (!(2.0 * across > pass.minFootprint))
    {
        const float2 scale = float2(sx, sy);
        if (triangleHealthy(float2(0.0, 0.0), pq / scale, pr / scale, job.triangleArea, header[0].minArea,
                            header[0].minSliver))
        {
            return false;
        }
    }
    const float grow = footprint - height;
    for (int i = 0; i < 3; ++i)
    {
        const float shift = i == (base + 2) % 3 ? 2.0 * grow / 3.0 : -grow / 3.0;
        const Wide x = wideAdd(wide(v[i].pixel.x, v[i].pixelLo.x), twoProduct(shift, n.x));
        const Wide y = wideAdd(wide(v[i].pixel.y, v[i].pixelLo.y), twoProduct(shift, n.y));
        if (!(abs(x.hi) < kGuardPixels) || !(abs(y.hi) < kGuardPixels))
        {
            return false;
        }
        if (uint(i) == corner)
        {
            snapped = float2(float(roundWide(wide(x.hi * kSubpixels, x.lo * kSubpixels))),
                             float(roundWide(wide(y.hi * kSubpixels, y.lo * kSubpixels))))
                / kSubpixels;
        }
    }
    intensity = job.triangleArea * abs(sx * sy) / (0.5 * len * footprint);
    return true;
}

// Global vertex v of the triangles lensflare_widen_split found never widen; v = vertexTotal stands in for the
// corners of every other triangle and draws nothing.
[shader("vertex")]
GhostVarying lensflareGhostVertex(uint v : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    if (v >= header[0].vertexTotal)
    {
        return hiddenVarying();
    }
    const GhostJob job = ghosts[ghostAt(v, false)];
    const RasterVertex r = evaluateVertex(v, job, decodeSample(instance), true);
    if (!r.ok)
    {
        return hiddenVarying();
    }
    return varyingAt(r.snapped, r, instance);
}

// Corner id % 3 of compacted triangle slotBase + id / 3, for the triangles lensflare_widen_split found may widen.
// Widening a corner needs the other two, so the draw's indices number corners rather than mesh vertices, and
// 3 * triangleTotal stands in for the corners of every other triangle and draws nothing.
[shader("vertex")]
GhostVarying lensflareWidenedVertex(uint id : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const uint slot = pass.slotBase + id / 3;
    const uint corner = id % 3;
    if (slot >= header[0].triangleTotal)
    {
        return hiddenVarying();
    }
    const uint g = ghostAt(slot, true);
    const GhostJob job = ghosts[g];
    if (slot - job.triangleOffset >= counts[g])
    {
        return hiddenVarying();
    }
    const Sample sample = decodeSample(instance);
    const uint3 corners = uint3(indices[3 * slot], indices[3 * slot + 1], indices[3 * slot + 2]);
    const RasterVertex a = evaluateVertex(corners.x, job, sample, corner == 0);
    const RasterVertex b = evaluateVertex(corners.y, job, sample, corner == 1);
    const RasterVertex c = evaluateVertex(corners.z, job, sample, corner == 2);
    if (!a.ok || !b.ok || !c.ok)
    {
        return hiddenVarying();
    }
    RasterVertex own = corner == 0 ? a : (corner == 1 ? b : c);
    if (job.triangleArea > 0.0 && !onFold(corners, sample.k, sample.step == 0 ? sample.k : sample.next))
    {
        float2 snapped;
        float intensity;
        if (widenCorner(a, b, c, corner, job, snapped, intensity))
        {
            own.intensity = intensity;
            return varyingAt(snapped, own, instance);
        }
    }
    return varyingAt(own.snapped, own, instance);
}

// The 18 vertices of compacted triangle slotBase + id / 18: one quad per edge, as two triangles over its corners
// 0, 1, 2 and 2, 1, 3. The quad is the edge pushed half a pixel either way across its major axis, so it covers the
// pixels LensFlareRaster's drawLine plots: one per pixel centre crossed along that axis, the far end excluded.
[shader("vertex")]
GhostVarying lensflareWireVertex(uint id : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const uint slot = pass.slotBase + id / 18;
    const uint corner = id % 18;
    const uint edge = corner / 6;
    const uint c = corner % 6;
    const uint quad = c < 3 ? c : (c == 3 ? 2 : (c == 4 ? 1 : 3));
    if (slot >= header[0].triangleTotal)
    {
        return hiddenVarying();
    }
    const uint g = ghostAt(slot, true);
    const GhostJob job = ghosts[g];
    if (slot - job.triangleOffset >= counts[g])
    {
        return hiddenVarying();
    }
    const Sample sample = decodeSample(instance);
    const bool atEnd = quad >= 2;
    const uint ia = indices[3 * slot + edge];
    const uint ib = indices[3 * slot + (edge + 1) % 3];
    const uint ic = indices[3 * slot + (edge + 2) % 3];
    const RasterVertex a = evaluateVertex(ia, job, sample, !atEnd);
    const RasterVertex b = evaluateVertex(ib, job, sample, atEnd);
    const RasterVertex third = evaluateVertex(ic, job, sample, false);
    if (!a.ok || !b.ok || !third.ok)
    {
        return hiddenVarying();
    }
    const float2 d = b.pixel - a.pixel;
    const float2 across = abs(d.x) >= abs(d.y) ? float2(0.0, 0.5) : float2(0.5, 0.0);
    const float side = (quad & 1) != 0 ? 1.0 : -1.0;
    return varyingAt((atEnd ? b.pixel : a.pixel) + side * across, atEnd ? b : a, instance);
}

// LensFlareRaster's housingFade: smoothstep(1, 0.95, rrel).
float housingFade(float rrel)
{
    const float t = clamp((rrel - 1.0) / (0.95 - 1.0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Optics::sampleApertureAtStop.
float sampleGhostImage(float2 stop)
{
    if (!(abs(stop.x) <= 1.0) || !(abs(stop.y) <= 1.0))
    {
        return 0.0;
    }
    const uint w = pass.imageWidth;
    const uint h = pass.imageHeight;
    const float px = clamp((stop.x + 1.0) * 0.5 * float(w) - 0.5, 0.0, float(w - 1));
    const float py = clamp((stop.y + 1.0) * 0.5 * float(h) - 0.5, 0.0, float(h - 1));
    const uint x0 = uint(px);
    const uint y0 = uint(py);
    const uint x1 = min(x0 + 1, w - 1);
    const uint y1 = min(y0 + 1, h - 1);
    const float fx = px - float(x0);
    const float fy = py - float(y0);
    const float a = ghostImage[y0 * w + x0];
    const float b = ghostImage[y0 * w + x1];
    const float c = ghostImage[y1 * w + x0];
    const float d = ghostImage[y1 * w + x1];
    const float bottom = a + (b - a) * fx;
    const float top = c + (d - c) * fx;
    return bottom + (top - bottom) * fy;
}

[shader("fragment")]
float4 lensflareGhostFragment(GhostVarying input) : SV_Target
{
    if (input.shading.w > 0.0)
    {
        discard;
    }
    const float area = max(input.shading.x, 0.0);
    const float coating = max(input.shading.y, 0.0);
    if (!(area > 0.0) || !(coating > 0.0))
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float value = housingFade(input.shading.z) * area * coating;
    if (!(value > 0.0))
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if (pass.imageWidth > 0 && pass.imageHeight > 0)
    {
        value *= sampleGhostImage(input.stop * pass.stopScale);
    }
    return float4(value * input.colour, 0.0);
}

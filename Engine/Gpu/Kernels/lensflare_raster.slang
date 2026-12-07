import lensflare_mesh;

// The LensFlare ghost raster: LensFlareRaster::rasteriseGhosts (Engine/Nodes/Generator/LensFlareRaster.cpp), which ports
// realflare's flare.vert and flare.frag, drawn by the hardware rasteriser. One instance per sample wavelength; the
// vertex stage pulls the traced rays of lensflare_trace and the triangle weights of lensflare_prim, and the fragment
// stage adds the shaded sample into an RGBA32F attachment with additive blending. Engine/Gpu/GpuLensFlare.h mirrors
// the push block.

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
    // The first compacted triangle of a wireframe draw.
    uint slotBase;
    uint reserved;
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
    // Unsnapped, in target pixels.
    float2 pixel;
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

[shader("vertex")]
GhostVarying lensflareGhostVertex(uint v : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const GhostJob job = ghosts[ghostAt(v, false)];
    const RasterVertex r = evaluateVertex(v, job, decodeSample(instance), true);
    if (!r.ok)
    {
        return hiddenVarying();
    }
    return varyingAt(r.snapped, r, instance);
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

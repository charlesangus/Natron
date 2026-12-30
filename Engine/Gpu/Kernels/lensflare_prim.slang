// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at 9ce30b0):
// flare/engine/tasks/shaders/flare_prim.comp and flare/engine/tasks/shaders/flare_commands.comp; this port is
// GPL-3.0-or-later.

import lensflare_mesh;

// Held to LensFlareGhosts::buildGhostMesh and triangleIntensity by the parity tests; Engine/Gpu/GpuLensFlare.h
// mirrors the structs.

struct PrimHeader
{
    uint ghostCount;
    uint vertexTotal;
    uint triangleTotal;
    uint wavelengthCount;
    // Instances per draw command: the wavelength sub-steps the raster blends.
    uint instanceCount;
    uint reserved;
    // LensFlareGhosts::TriangleSettings.
    float minArea;
    float minSliver;
};

StructuredBuffer<PrimHeader> header;
StructuredBuffer<GhostJob> ghosts;
// Wavelength w's ray of global vertex v at w * vertexTotal + v, as lensflare_trace writes them.
StructuredBuffer<TracedRay> rays;
// Wavelength w's intensity of global triangle t at w * triangleTotal + t.
RWStructuredBuffer<float> intensities;
RWStructuredBuffer<uint> kept;
// Kept triangles per ghost; zero before lensflare_prim_weights.
RWStructuredBuffer<uint> counts;
// Three global vertex indices per kept triangle; ghost g's start at 3 * triangleOffset, in no particular order.
RWStructuredBuffer<uint> indices;
// One VkDrawIndexedIndirectCommand per ghost.
RWStructuredBuffer<uint> commands;
// GhostMesh::orientations of global vertex v; zero before lensflare_prim_weights.
RWStructuredBuffer<uint> orientations;

struct PrimPass
{
    uint base;
};
[[vk::push_constant]] ConstantBuffer<PrimPass> pass;

// The ghost whose triangles hold global triangle t: the last with triangleOffset <= t.
uint ghostOfTriangle(uint t, uint ghostCount)
{
    uint lo = 0;
    uint hi = ghostCount;
    for (int iteration = 0; iteration < 32 && hi - lo > 1; ++iteration)
    {
        const uint mid = (lo + hi) / 2;
        if (ghosts[mid].triangleOffset <= t)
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

// LensFlareGhosts::triangleIntensity.
float triangleIntensity(float2 a, float2 b, float2 c, float originalArea, float minArea, float minSliver)
{
    const float area = abs(doubleArea(a, b, c)) / 2.0;
    const float safeArea = max(area, minArea * originalArea);
    if (!(safeArea > 0.0))
    {
        return 0.0;
    }
    const float intensity = originalArea / safeArea;
    const float2 ab = b - a;
    const float2 bc = c - b;
    const float2 ca = a - c;
    const float squares = dot(ab, ab) + dot(bc, bc) + dot(ca, ca);
    const float quality = squares > 0.0 ? 4.0 * 1.73205080756887729 * area / squares : 0.0;
    const float high = minSliver;
    const float low = clamp(minSliver - 0.5, 0.0, 0.1);
    float fade;
    if (high <= low)
    {
        fade = quality >= high ? 1.0 : 0.0;
    }
    else
    {
        const float t = clamp((quality - low) / (high - low), 0.0, 1.0);
        fade = t * t * (3.0 - 2.0 * t);
    }
    return intensity * fade;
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

// LensFlareGhosts::kOrientationWavelengths: two bits each in a uint.
static const uint kOrientationWavelengths = 16;

bool rayUsable(TracedRay r)
{
    return r.valid != 0 && !isinf(r.reflectance) && !isnan(r.reflectance);
}

// Weighs global triangle base + x at every wavelength and appends it to its ghost's indices when it is kept.
[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_prim_weights(uint3 tid : SV_DispatchThreadID)
{
    const uint gt = pass.base + tid.x;
    const uint triangleTotal = header[0].triangleTotal;
    if (gt >= triangleTotal)
    {
        return;
    }
    const uint vertexTotal = header[0].vertexTotal;
    const uint wavelengthCount = header[0].wavelengthCount;
    const float minArea = header[0].minArea;
    const float minSliver = header[0].minSliver;
    const uint g = ghostOfTriangle(gt, header[0].ghostCount);
    const GhostJob job = ghosts[g];
    const uint3 corners = discTriangle(gt - job.triangleOffset) + job.vertexOffset;

    bool usable = wavelengthCount > 0;
    bool housed = false;
    uint windings = 0;
    for (uint w = 0; w < wavelengthCount; ++w)
    {
        const TracedRay a = rays[w * vertexTotal + corners.x];
        const TracedRay b = rays[w * vertexTotal + corners.y];
        const TracedRay c = rays[w * vertexTotal + corners.z];
        float intensity = 0.0;
        if (usable && rayUsable(a) && rayUsable(b) && rayUsable(c))
        {
            housed = housed || insideClearApertures(a.rrel) || insideClearApertures(b.rrel)
                || insideClearApertures(c.rrel);
            const float2 pa = float2(a.x, a.y);
            const float2 pb = float2(b.x, b.y);
            const float2 pc = float2(c.x, c.y);
            intensity = triangleIntensity(pa, pb, pc, job.triangleArea, minArea, minSliver);
            if (w < kOrientationWavelengths && triangleHealthy(pa, pb, pc, job.triangleArea, minArea, minSliver))
            {
                windings |= (doubleArea(pa, pb, pc) < 0.0 ? 1u : 2u) << (2 * w);
            }
        }
        else
        {
            usable = false;
        }
        intensities[w * triangleTotal + gt] = intensity;
    }

    const bool keep = usable && housed;
    kept[gt] = keep ? 1 : 0;
    if (keep)
    {
        uint slot;
        InterlockedAdd(counts[g], 1, slot);
        const uint first = 3 * (job.triangleOffset + slot);
        indices[first] = corners.x;
        indices[first + 1] = corners.y;
        indices[first + 2] = corners.z;
        if (windings != 0)
        {
            InterlockedOr(orientations[corners.x], windings);
            InterlockedOr(orientations[corners.y], windings);
            InterlockedOr(orientations[corners.z], windings);
        }
    }
}

// The draw command of ghost base + x over its kept triangles.
[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_prim_commands(uint3 tid : SV_DispatchThreadID)
{
    const uint g = pass.base + tid.x;
    if (g >= header[0].ghostCount)
    {
        return;
    }
    const uint first = 5 * g;
    commands[first] = 3 * counts[g];
    commands[first + 1] = header[0].instanceCount;
    commands[first + 2] = 3 * ghosts[g].triangleOffset;
    commands[first + 3] = 0;
    commands[first + 4] = 0;
}

// ParticleRender's draw, after TileDrawer in Engine/Nodes/Particles/ParticleRender.cpp: one thread
// per pixel of a band of tile rows, walking its tile's bin in the order the CPU sorted it, so that
// Over composites in the same order on every run. Each particle's motion blur samples are summed
// before it is composited, as on the CPU.
//
// ParticleRenderGpuParams in Engine/Nodes/Particles/ParticleRender.cpp mirrors ParticleRenderParams,
// and its kGpu* flags and buffer layouts mirror the ones here.

struct ParticleRenderParams
{
    // The drawn area, whose pixel (areaX1, areaY1) is the dispatch's origin and dstOffset.
    int areaX1;
    int areaY1;
    uint width;
    uint height;
    uint tilesX;
    // The tile row whose first pixel row is the dispatch's row 0.
    uint firstTileRow;
    uint dstOffset;
    uint dstStride;
    uint dstComps;
    uint samples;
    uint flags;
    float shutterOpen;
    float shutterClose;
    float secondsPerFrame;
    float scaleX;
    float scaleY;
    float pixelAspect;
};

// kParticleFloats floats per particle: x, y, z, vx, vy, vz, radius, Cd, Alpha and one unused.
[[vk::binding(0, 0)]] StructuredBuffer<float> particles;
// Tile t's particles are indices[offsets[t]] to indices[offsets[t + 1]].
[[vk::binding(1, 0)]] StructuredBuffer<uint> offsets;
[[vk::binding(2, 0)]] StructuredBuffer<uint> indices;
// worldToFrame, row-major for row vectors, worldToDepth, frameWidth and frameHeight.
[[vk::binding(3, 0)]] StructuredBuffer<float> camera;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> dst;
[[vk::push_constant]] ConstantBuffer<ParticleRenderParams> drawParams;

static const uint kTileSize = 64;
static const uint kParticleFloats = 12;
static const uint kGaussian = 1u;
static const uint kAdditive = 2u;
static const uint kCamera = 4u;

float sampleTime(uint s)
{
    if (drawParams.samples <= 1)
        return 0.0;
    return drawParams.shutterOpen + (drawParams.shutterClose - drawParams.shutterOpen) * (float(s) + 0.5) / float(drawParams.samples);
}

// The sample's centre in the pixel space at the render scale; false when it is not drawn.
bool sampleCentre(uint base, float time, out float2 centre)
{
    const float seconds = time * drawParams.secondsPerFrame;
    const float3 p = float3(particles[base], particles[base + 1], particles[base + 2])
                       + float3(particles[base + 3], particles[base + 4], particles[base + 5]) * seconds;
    centre = float2(0.0, 0.0);
    if ((drawParams.flags & kCamera) == 0)
    {
        centre = float2(p.x * drawParams.scaleX, p.y * drawParams.scaleY);
        return true;
    }
    const float depth = p.x * camera[16] + p.y * camera[17] + p.z * camera[18] + camera[19];
    if (!(depth > 0.0))
        return false;
    float clip[4];
    for (uint c = 0; c < 4; ++c)
        clip[c] = p.x * camera[c] + p.y * camera[4 + c] + p.z * camera[8 + c] + camera[12 + c];
    if (!(clip[3] > 0.0))
        return false;
    centre = float2(clip[0] / clip[3] * camera[20] * drawParams.scaleX, clip[1] / clip[3] * camera[21] * drawParams.scaleY);
    return true;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void particlerender(uint3 tid : SV_DispatchThreadID)
{
    const uint row = drawParams.firstTileRow * kTileSize + tid.y;
    if (tid.x >= drawParams.width || row >= drawParams.height)
        return;
    const uint tile = (row / kTileSize) * drawParams.tilesX + tid.x / kTileSize;
    const float px = (float(drawParams.areaX1 + int(tid.x)) + 0.5) * drawParams.pixelAspect;
    const float py = float(drawParams.areaY1 + int(row)) + 0.5;
    const bool gaussian = (drawParams.flags & kGaussian) != 0;
    const bool over = (drawParams.flags & kAdditive) == 0;
    const float weight = 1.0 / float(max(drawParams.samples, 1u));

    float4 result = float4(0.0, 0.0, 0.0, 0.0);
    const uint end = offsets[tile + 1];
    for (uint k = offsets[tile]; k < end; ++k)
    {
        const uint base = indices[k] * kParticleFloats;
        const float radius = particles[base + 6] * drawParams.scaleX;
        const float alpha = particles[base + 10];
        if (!(radius > 0.0) || !(alpha > 0.0))
            continue;
        const float s0 = radius / 3.0;
        const float sigma2 = s0 * s0 + 0.25;
        const float peak = s0 * s0 / sigma2;
        const float support = gaussian ? 3.0 * sqrt(sigma2) : radius + 0.5;
        const float support2 = support * support;

        float coverage = 0.0;
        for (uint s = 0; s < max(drawParams.samples, 1u); ++s)
        {
            float2 centre;
            if (!sampleCentre(base, sampleTime(s), centre))
                continue;
            const float dx = px - centre.x;
            const float dy = py - centre.y;
            const float d2 = dx * dx + dy * dy;
            if (d2 > support2)
                continue;
            if (gaussian)
                coverage += peak * exp(-0.5 * d2 / sigma2) * weight;
            else
                coverage += clamp(radius + 0.5 - sqrt(d2), 0.0, 1.0) * weight;
        }
        if (!(coverage > 0.0))
            continue;
        const float4 src = float4(particles[base + 7] * alpha, particles[base + 8] * alpha, particles[base + 9] * alpha, alpha) * coverage;
        const float keep = over ? 1.0 - src.w : 1.0;
        result = src + result * keep;
    }

    const uint at = drawParams.dstOffset + row * drawParams.dstStride + tid.x * drawParams.dstComps;
    if (drawParams.dstComps == 1)
    {
        dst[at] = result.w;
        return;
    }
    for (uint c = 0; c < drawParams.dstComps && c < 4; ++c)
        dst[at + c] = result[c];
}

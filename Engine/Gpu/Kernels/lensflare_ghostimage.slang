// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at 9ce30b0):
// flare/engine/tasks/ghost.py; this port is GPL-3.0-or-later.

// Held to LensFlareGhostImage::fresnelIntensity and applyFade by the parity tests; Engine/Gpu/GpuLensFlare.h mirrors
// the push block.

// size x size interleaved complex values: the spectrum for the transfer, the inverse transform after it.
RWStructuredBuffer<float2> field;
// The transfer by |frequency index| along x and y, tableWidth per row, computed on the host in double and rounded as
// the CPU rounds it; 0 where the CPU zeroes the bin.
StructuredBuffer<float2> transfer;
// The largest squared magnitude, as its bits: non-negative floats order as their bits do. Zero before the reduction.
RWStructuredBuffer<uint> maximum;
RWStructuredBuffer<float> image;

struct GhostImagePass
{
    uint size;
    uint tableWidth;
    // The fade's margin, 0 for none, and 1 - margin rounded from double.
    float margin;
    float inner;
};
[[vk::push_constant]] ConstantBuffer<GhostImagePass> pass;

static const uint kGroup = 256;
groupshared float largest[kGroup];

// numpy.fft.fftfreq's |index| of sample i.
uint frequencyIndex(uint i, uint n)
{
    return i < (n + 1) / 2 ? i : n - i;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_ghostimage_transfer(uint3 tid : SV_DispatchThreadID)
{
    const uint n = pass.size;
    if (tid.x >= n || tid.y >= n)
    {
        return;
    }
    const float2 h = transfer[frequencyIndex(tid.y, n) * pass.tableWidth + frequencyIndex(tid.x, n)];
    const uint i = tid.y * n + tid.x;
    const float2 z = field[i];
    field[i] = float2(z.x * h.x - z.y * h.y, z.x * h.y + z.y * h.x);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_ghostimage_maximum(uint3 tid : SV_DispatchThreadID, uint local : SV_GroupIndex)
{
    const uint n = pass.size;
    float value = 0.0;
    if (tid.x < n && tid.y < n)
    {
        const float2 z = field[tid.y * n + tid.x];
        value = z.x * z.x + z.y * z.y;
    }
    largest[local] = value;
    GroupMemoryBarrierWithGroupSync();
    for (uint step = kGroup / 2; step > 0; step /= 2)
    {
        if (local < step)
        {
            largest[local] = max(largest[local], largest[local + step]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (local == 0)
    {
        InterlockedMax(maximum[0], asuint(largest[0]));
    }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_ghostimage_normalise(uint3 tid : SV_DispatchThreadID)
{
    const uint n = pass.size;
    if (tid.x >= n || tid.y >= n)
    {
        return;
    }
    const uint i = tid.y * n + tid.x;
    const float2 z = field[i];
    float value = z.x * z.x + z.y * z.y;
    const float peak = asfloat(maximum[0]);
    if (peak > 0.0)
    {
        value /= peak;
    }
    if (pass.margin > 0.0)
    {
        const float centre = float(n) / 2.0;
        const float dist = length(float2(float(tid.x) - centre, float(tid.y) - centre)) / centre;
        value *= clamp(1.0 - (dist - pass.inner) / pass.margin, 0.0, 1.0);
    }
    image[i] = value;
}

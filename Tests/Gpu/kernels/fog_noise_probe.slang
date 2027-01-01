// FogNoise.h evaluated on the device, as Engine/Nodes/Scene/Utility/Kernels/Volume.slang evaluates it.

#define UTILITY_FOG_NOISE_SLANG
#include "FogNoise.h"

struct FogNoiseProbeParams
{
    uint count;
    int octaves;
    float density;
    float amplitude;
    float frequency;
    float offsetX;
    float offsetY;
    float offsetZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> points;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> values;
[[vk::push_constant]] ConstantBuffer<FogNoiseProbeParams> params;

// FogNoise.h's noise, four-octave fBm and density at each point, for the tests to hold against the CPU's values.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityFogNoiseProbe(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;

    if (id >= params.count)
        return;

    const float3 p = points[id].xyz;

    values[id] = float4(utilityFogNoise(p.x, p.y, p.z), utilityFogNoiseFbm(p.x, p.y, p.z, kUtilityFogNoiseMaxOctaves),
                             utilityFogNoiseDensity(params.density, params.amplitude, params.frequency, params.octaves, params.offsetX,
                                                    params.offsetY, params.offsetZ, p.x, p.y, p.z),
                             0.0);
}

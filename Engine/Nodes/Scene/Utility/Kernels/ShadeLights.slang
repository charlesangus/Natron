import UtilityTypes;
import AovData;

// KernelShadeLightsParams in UtilityKernels.h mirrors this: count hits, each with lightBatch shadow rays
// queued light-major by ShadeSurface. aovs, lightGroups and rays: ShadeParams::aovs and the first two of
// ShadeParams::aovLayout, the layout of aovOut.
struct ShadeLightsParams
{
    uint count;
    uint lightBatch;
    uint aovs;
    uint lightGroups;
    uint rays;
    uint padding0;
    uint padding1;
    uint padding2;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float4> colorOut;
[[vk::binding(1, 0)]] StructuredBuffer<float4> shadowContributions;
// 1 where the shadow ray met an occluder, as Tracer::occluded and utilityOccluded write it.
[[vk::binding(2, 0)]] StructuredBuffer<uint> blocked;
// ShadeSurface's shadowLobes and aovOut, read and added to only when the lighting AOVs are bound.
[[vk::binding(3, 0)]] StructuredBuffer<uint4> shadowLobes;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> aovOut;
[[vk::push_constant]] ConstantBuffer<ShadeLightsParams> params;

void addLighting(uint at, float3 value)
{
    aovOut[at] += value.x;
    aovOut[at + 1] += value.y;
    aovOut[at + 2] += value.z;
}

void addLobe(uint aov, uint pixel, float3 value)
{
    if (aovWanted(params.aovs, aov))
        addLighting(aovStart(params.aovs, aov, params.rays) + 3 * pixel, value);
}

/**
 * @brief Splits a shadow ray's light among the lighting AOVs. On a direct path the diffuse lobe keeps
 * its share of what arrives, which per channel is what the occluders let through of the unshadowed
 * light, and the specular lobes the rest; past a bend it all goes to the bend's lobe.
 **/
void splitLight(uint slot, float3 arrived)
{
    const uint4 first = shadowLobes[2 * slot];
    const uint4 second = shadowLobes[2 * slot + 1];
    const float3 unshadowed = asfloat(first.xyz);

    if (!any(unshadowed > float3(0.0)))
        return;

    const uint lobe = first.w & 3u;
    const uint plane = first.w >> 2;
    const uint pixel = second.w;

    addLobe(kAovShadow, pixel, unshadowed - arrived);
    if (lobe == kPathDirect) {
        const float3 passed = select(unshadowed > float3(0.0), arrived / max(unshadowed, float3(1e-30)), float3(0.0));
        const float3 diffuse = asfloat(second.xyz) * passed;

        addLobe(kAovDiffuse, pixel, diffuse);
        addLobe(kAovSpecular, pixel, arrived - diffuse);
    } else {
        addLobe(lobe == kPathReflected ? kAovReflection : kAovRefraction, pixel, arrived);
    }
    if (plane != 0 && plane <= params.lightGroups)
        addLighting(lightGroupStart(params.aovs, plane - 1, params.rays) + 3 * pixel, arrived);
}

// Adds the contributions of the shadow rays nothing blocked. Coverage is ShadeSurface's, so alpha stays.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityShadeLights(uint3 id : SV_DispatchThreadID)
{
    const uint count = params.count;

    if (id.x >= count)
        return;

    const bool splits = (params.aovs & kLightingAovs) != 0 || params.lightGroups != 0;
    float3 sum = float3(0.0);

    for (uint j = 0; j < params.lightBatch; ++j) {
        const uint slot = j * count + id.x;
        const float3 arrived = blocked[slot] == 0 ? shadowContributions[slot].xyz : float3(0.0);

        sum += arrived;
        if (splits)
            splitLight(slot, arrived);
    }

    const float4 color = colorOut[id.x];
    colorOut[id.x] = float4(color.xyz + sum, color.w);
}

// KernelVolumeCompositeParams in UtilityKernels.h mirrors this. state and volumeColor are Volume.slang's, once
// its march ended for every ray of the batch.

struct VolumeCompositeParams
{
    uint count;
    uint padding0;
    uint padding1;
    uint padding2;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float4> color;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> additive;
[[vk::binding(2, 0)]] StructuredBuffer<float4> volumeColor;
[[vk::binding(3, 0)]] StructuredBuffer<uint4> state;
[[vk::push_constant]] ConstantBuffer<VolumeCompositeParams> params;

// The surfaces behind a ray's volumes show through them by its transmittance, the volumes' light added over them.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeComposite(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;

    if (id >= params.count)
        return;

    const float T = asfloat(state[id].x);

    color[id] = color[id] * T;
    additive[id] = additive[id] * T + volumeColor[id];
}


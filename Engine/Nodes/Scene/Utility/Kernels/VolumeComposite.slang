// KernelVolumeCompositeParams in UtilityKernels.h mirrors this. state and volumeColor are Volume.slang's, once
// its march ended for every ray of the batch. state holds two entries per ray.

import UtilityTypes;
import AovData;

struct VolumeCompositeParams
{
    uint count;
    // Non-zero when the march kept the sample that takes each ray past half opacity, for the ids and depth to take.
    uint records;
    // The data AOVs laid out in aovOut, as the shading's params.aovs.
    uint aovs;
    uint padding0;
    // The camera's projection and view depths, as the shading's params take them.
    float4 projection;
    float viewZAtNear;
    float viewZAtFar;
    uint padding1;
    uint padding2;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float4> color;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> additive;
[[vk::binding(2, 0)]] StructuredBuffer<float4> volumeColor;
[[vk::binding(3, 0)]] StructuredBuffer<uint4> state;
// Two per source: its prim id, instance index and object hash, then its material and asset hashes.
[[vk::binding(4, 0)]] StructuredBuffer<uint4> sourceIds;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> depth;
[[vk::binding(6, 0)]] RWStructuredBuffer<int> primId;
[[vk::binding(7, 0)]] RWStructuredBuffer<int> instanceId;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> aovOut;
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> hitIds;
[[vk::push_constant]] ConstantBuffer<VolumeCompositeParams> params;

// Volume.slang's state[i].z: the bits above the ended flag hold one more than the source that took the ray past
// half opacity.
static const uint kStateCrossingShift = 1u;

// windowDepth() in ShadeHit.slang, which brings in the whole of the shading to import.
float windowDepth(float alongRay)
{
    const float viewZ = params.viewZAtNear + alongRay * (params.viewZAtFar - params.viewZAtNear);
    const float clipZ = params.projection.x * viewZ + params.projection.y;
    const float clipW = params.projection.z * viewZ + params.projection.w;

    return 0.5 * clipZ / clipW + 0.5;
}

// The surfaces behind a ray's volumes show through them by its transmittance, the volumes' light added over them.
// Where the volumes take the ray past half opacity, the ids and depth become theirs.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeComposite(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;
    const uint count = params.count;

    if (id >= count)
        return;

    const uint4 st = state[2 * id];
    const float T = asfloat(st.x);
    const float3 tint = asfloat(state[2 * id + 1].xyz);
    const float3 through = T * tint;
    const float mean = T * (tint.x + tint.y + tint.z) * (1.0 / 3.0);

    // Where no source has an absorption colour the tint is 1 and through is T.
    color[id] = float4(color[id].xyz * through, color[id].w * (all(tint == float3(1.0)) ? T : mean));
    additive[id] = float4(additive[id].xyz * through, additive[id].w * (all(tint == float3(1.0)) ? T : mean)) + volumeColor[id];

    const uint crossing = st.z >> kStateCrossingShift;

    if (params.records == 0 || crossing == 0)
        return;

    const uint source = crossing - 1u;
    const uint4 first = sourceIds[2 * source];
    const uint4 second = sourceIds[2 * source + 1];
    const uint hashes[3] = { first.z, second.x, second.y };
    const uint levels[3] = { kAovCryptoObject, kAovCryptoMaterial, kAovCryptoAsset };

    depth[id] = windowDepth(asfloat(st.w));
    primId[id] = asint(first.x);
    instanceId[id] = asint(first.y);
    for (uint level = 0; level < 3; ++level) {
        if (((params.aovs >> levels[level]) & 1u) != 0)
            aovOut[aovStart(params.aovs, levels[level], count) + id] = asfloat(hashes[level]);
    }
    // The film and Cryptomatte take a pixel's planes only where its ray hit something.
    if (hitIds[kHitGeometry * count + id] == kNoHit)
        hitIds[kHitGeometry * count + id] = kVolumeHit;
}

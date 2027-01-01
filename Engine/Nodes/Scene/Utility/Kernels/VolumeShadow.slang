// KernelVolumeShadowParams in UtilityKernels.h mirrors VolumeShadowParams. One thread per node of a shadow grid:
// UtilityVolumeShadow.cpp's utilityVolumeBuildShadowGrid() in float, each node marched toward the light as
// utilityVolumeOpticalDepth() marches it, the same midpoint samples, empty-tile skips and depth limit. A dispatch
// fills cellCount nodes from firstCell on, so that a large grid is many dispatches, each a point at which the frame
// can stop.

#define UTILITY_FOG_NOISE_SLANG
#include "FogNoise.h"

import nanovdbgrid;

struct VolumeShadowParams
{
    uint source;
    uint firstCell;
    uint cellCount;
    uint valueOffset;
    uint nx;
    uint ny;
    uint nz;
    uint distant;
    float4 localToWorld0;
    float4 localToWorld1;
    float4 localToWorld2;
    // The unit direction toward a distant light or the position of another, in world space, and the march step in
    // local units.
    float4 lightStep;
    // The nodes' spacing in local units, and the optical depth past which a node's march stops.
    float4 spacingLimit;
};

[[vk::binding(0, 0)]] StructuredBuffer<float4> sources;
[[vk::binding(1, 0)]] StructuredBuffer<uint4> sourceWords;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> grids;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> shadowValues;
[[vk::push_constant]] ConstantBuffer<VolumeShadowParams> params;

#include "VolumeSampling.slang"

float opticalDepth(uint s, float3 o, float3 d, float distance, float step, float limit)
{
    const uint at = s * kSourceRows;
    const uint4 words = sourceWords[s];
    const float scale = max(0.0, sources[at + kRowAlbedoDensity].w);
    float t0 = 0.0;
    float t1 = distance;

    if (!(scale > 0.0) || !clipToBox(o, d, sources[at + kRowBoundsMinStep].xyz, sources[at + kRowBoundsMaxDensity].xyz, t0, t1))
        return 0.0;

    const float localLength = length(d);
    const bool noisy = (words.z & kSourceNoisy) != 0;

    if (words.x == kNoVolumeGrid && !noisy)
        return scale * max(0.0, sources[at + kRowBoundsMaxDensity].w) * (t1 - t0);
    if (!(localLength > 0.0) || !(step > 0.0))
        return 0.0;

    const float dt = step / localLength;
    float depth = 0.0;
    float t = t0;

    if (words.x == kNoVolumeGrid) {
        while (t < t1 && !(depth > limit)) {
            const float end = min(t + dt, t1);

            if (!(end > t))
                break;

            const float mid = 0.5 * (t + end);

            depth += scale * boxDensityAt(s, o + mid * d) * (end - t);
            t = end;
        }
        return depth;
    }

    pnanovdb_readaccessor_t acc = nanoVdbAccessor(grids, words.x);

    while (t < t1 && !(depth > limit)) {
        const float end = min(t + dt, t1);

        if (!(end > t))
            break;

        const float mid = 0.5 * (t + end);
        const float3 p = o + mid * d;
        float leave;

        if (emptyUntil(acc, o, d, p, leave) && leave > end) {
            t = leave;
            continue;
        }
        depth += scale * max(0.0, trilinear(acc, p)) * (end - t);
        t = end;
    }
    return depth;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeShadowBuild(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.cellCount)
        return;

    const uint cell = params.firstCell + tid.x;
    const uint i = cell % params.nx;
    const uint j = (cell / params.nx) % params.ny;
    const uint k = cell / (params.nx * params.ny);
    const uint at = params.source * kSourceRows;
    const float3 boundsMin = sources[at + kRowBoundsMinStep].xyz;
    const float3 local = boundsMin + float3(float(i), float(j), float(k)) * params.spacingLimit.xyz;
    const uint4 words = sourceWords[params.source];
    float value = 1.0;

    if ((words.z & kSourceAbsent) == 0) {
        const float3 world = float3(dot(params.localToWorld0.xyz, local) + params.localToWorld0.w, dot(params.localToWorld1.xyz, local) + params.localToWorld1.w,
                                    dot(params.localToWorld2.xyz, local) + params.localToWorld2.w);
        float3 direction = params.lightStep.xyz;
        float distance = kInfinity;
        bool marches = true;

        if (params.distant == 0) {
            direction = params.lightStep.xyz - world;
            distance = length(direction);
            marches = distance > 0.0;
            if (marches)
                direction = direction / distance;
        }
        if (marches)
            value = exp(-opticalDepth(params.source, local, affineVector(at + kRowWorldToLocal, direction), distance, params.lightStep.w, params.spacingLimit.w));
    }
    shadowValues[params.valueOffset + cell] = value;
}

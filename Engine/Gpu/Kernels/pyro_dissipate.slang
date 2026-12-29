import pyro_bound;
import sparse_tiles;

// Must evaluate the same float expressions as pyroApplyDissipate() in
// Engine/Geo/Pyro/PyroDissipate.cpp.

static const uint kDissipateThreads = 256u;

// DissipateFlag in PyroDissipate.cpp.
static const uint kDissipate = 1u << 0;
static const uint kControl = 1u << 1;
static const uint kControlStep = 1u << 2;
static const uint kClamp = 1u << 3;
static const uint kSubtract = 1u << 4;
static const uint kTolerance = 1u << 5;
static const uint kMax = 1u << 6;
static const uint kBound = 1u << 7;
static const uint kBoundStep = 1u << 8;

// PyroDissipateParams in PyroDissipate.cpp; 4-byte members only, so the C++ mirror needs no
// padding. Each ramp is offset | (count << 16) into dissipateRamp, count 0 meaning the linear remap.
struct PyroDissipateParams {
    uint count;
    uint groupsX;
    uint stride;
    uint flags;
    float dt;
    float amount;
    float targetX;
    float targetY;
    float targetZ;
    float controlLow;
    float controlInvRange;
    uint controlRamp;
    float clampThreshold;
    float tolerance;
    float maxValue;
    int boundAxis;
    float boundOrigin;
    float boundVoxelSize;
    float boundLow;
    float boundInvRange;
    uint boundRamp;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> dissipateData;
[[vk::binding(1, 0)]] StructuredBuffer<float> dissipateControl;
[[vk::binding(2, 0)]] StructuredBuffer<float> dissipateRamp;
// The tile coordinates, three int per slot; a stand-in buffer unless kBound is set.
[[vk::binding(3, 0)]] StructuredBuffer<int> dissipateCoords;
[[vk::push_constant]] ConstantBuffer<PyroDissipateParams> dissipateParams;

bool dissipateHas(uint bit)
{
    return (dissipateParams.flags & bit) != 0u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_dissipate(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = (gid.y * dissipateParams.groupsX + gid.x) * kDissipateThreads + lid.x;
    if (i < dissipateParams.count) {
        const uint stride = dissipateParams.stride;
        const uint voxel = i / stride;
        const uint c = i - voxel * stride;
        const float target = (c == 0u) ? dissipateParams.targetX : ((c == 1u) ? dissipateParams.targetY : dissipateParams.targetZ);
        float v = dissipateData[i];
        if (dissipateHas(kDissipate)) {
            // The control and coords bindings are stand-ins when unused, so they are read only behind their flags.
            float weight = 1.0;
            if (dissipateHas(kControl))
                weight = pyroBoundRemap(dissipateRamp, dissipateParams.controlRamp, dissipateParams.controlLow,
                                        dissipateParams.controlInvRange, dissipateHas(kControlStep), dissipateControl[voxel]);
            if (dissipateHas(kBound)) {
                const uint slot = voxel / kSparseTileVoxels;
                const uint offset = voxel - slot * kSparseTileVoxels;
                const int3 tile = int3(dissipateCoords[slot * 3u], dissipateCoords[slot * 3u + 1u], dissipateCoords[slot * 3u + 2u]);
                weight *= pyroBoundWeight(dissipateRamp, dissipateParams.boundRamp, dissipateParams.boundOrigin,
                                          dissipateParams.boundVoxelSize, dissipateParams.boundLow, dissipateParams.boundInvRange,
                                          dissipateHas(kBoundStep), pyroBoundVoxelIndex(tile, offset, dissipateParams.boundAxis));
            }
            if (dissipateHas(kSubtract)) {
                const float distance = max(dissipateParams.amount * weight * dissipateParams.dt, 0.0);
                v = (v > target) ? max(v - distance, target) : min(v + distance, target);
            } else {
                const float keep = pow(1.0 - clamp(dissipateParams.amount * weight, 0.0, 1.0), dissipateParams.dt);
                v = target + (v - target) * keep;
            }
        }
        if (dissipateHas(kTolerance) && (abs(v - target) <= dissipateParams.tolerance))
            v = target;
        if (dissipateHas(kMax))
            v = min(v, dissipateParams.maxValue);
        if (dissipateHas(kClamp) && (v < dissipateParams.clampThreshold))
            v = 0.0;
        dissipateData[i] = v;
    }
}

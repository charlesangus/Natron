import sparse_tiles;

// The device pass of pyroApplyDissipate() in Engine/Geo/Pyro/PyroDissipate.cpp, one dispatch per
// listed field. Each thread owns one float of the field, voxel * stride + component, and evaluates
// the same float expressions as the C++.
//
// Bindings: the field, its control (a scalar field), and the control's ramp.

static const uint kDissipateThreads = 256u;

// DissipateFlag in PyroDissipate.cpp.
static const uint kDissipate = 1u << 0;
static const uint kControl = 1u << 1;
static const uint kControlStep = 1u << 2;
static const uint kClamp = 1u << 3;

// PyroDissipateParams in PyroDissipate.cpp; 4-byte members only, so the C++ mirror needs no
// padding. The ramp is offset | (count << 16) into dissipateRamp, count 0 meaning the linear remap.
struct PyroDissipateParams {
    uint count;
    uint groupsX;
    uint stride;
    uint flags;
    float dt;
    float rate;
    float targetX;
    float targetY;
    float targetZ;
    float controlLow;
    float controlInvRange;
    uint controlRamp;
    float clampThreshold;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> dissipateData;
[[vk::binding(1, 0)]] StructuredBuffer<float> dissipateControl;
[[vk::binding(2, 0)]] StructuredBuffer<float> dissipateRamp;
[[vk::push_constant]] ConstantBuffer<PyroDissipateParams> dissipateParams;

bool dissipateHas(uint bit)
{
    return (dissipateParams.flags & bit) != 0u;
}

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp, written with one return because lavapipe
// miscompiles early returns inside inlined helpers.
float dissipateRemap(float value)
{
    const float low = dissipateParams.controlLow;
    const float t = dissipateHas(kControlStep) ? ((value >= low) ? 1.0 : 0.0)
                                               : clamp((value - low) * dissipateParams.controlInvRange, 0.0, 1.0);
    const uint ramp = dissipateParams.controlRamp;
    const uint n = ramp >> 16u;
    const uint offset = ramp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = dissipateRamp[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = dissipateRamp[offset + i0] * (1.0 - f) + dissipateRamp[offset + i0 + 1u] * f;
    }
    return r;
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
        float v = dissipateData[i];
        if (dissipateHas(kDissipate)) {
            // The control binding is a stand-in buffer without a control field, so it is read only behind the flag.
            float weight = 1.0;
            if (dissipateHas(kControl))
                weight = dissipateRemap(dissipateControl[voxel]);
            const float keep = pow(1.0 - clamp(dissipateParams.rate * weight, 0.0, 1.0), dissipateParams.dt);
            const float target = (c == 0u) ? dissipateParams.targetX : ((c == 1u) ? dissipateParams.targetY : dissipateParams.targetZ);
            v = target + (v - target) * keep;
        }
        if (dissipateHas(kClamp) && (v < dissipateParams.clampThreshold))
            v = 0.0;
        dissipateData[i] = v;
    }
}

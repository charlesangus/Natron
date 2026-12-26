import sparse_tiles;

// Must evaluate the same float expressions as pyroApplyCombustion() in
// Engine/Geo/Pyro/PyroCombustion.cpp.

static const uint kCombustionThreads = 256u;

// CombustionFlag in PyroCombustion.cpp.
static const uint kEmitDensity = 1u << 0;
static const uint kDensityAdd = 1u << 1;
static const uint kEmitTemperature = 1u << 2;
static const uint kTemperatureAdd = 1u << 3;
static const uint kBurn = 1u << 4;
static const uint kExpand = 1u << 5;
static const uint kHasFlame = 1u << 6;
static const uint kDensityFlameStep = 1u << 7;
static const uint kTemperatureFlameStep = 1u << 8;
static const uint kExpansionFlameStep = 1u << 9;
static const uint kDensityControl = 1u << 10;
static const uint kTemperatureControl = 1u << 11;
static const uint kExpansionControl = 1u << 12;
static const uint kDensityControlStep = 1u << 13;
static const uint kTemperatureControlStep = 1u << 14;
static const uint kExpansionControlStep = 1u << 15;

// PyroCombustionParams in PyroCombustion.cpp; 4-byte members only, so the C++ mirror needs no
// padding. A ramp is offset | (count << 16) into combustionRamps, count 0 meaning the linear remap.
struct PyroCombustionParams {
    uint tiles;
    uint groupsX;
    uint flags;
    float dt;
    float densityFlameLow;
    float densityFlameInvRange;
    uint densityFlameRamp;
    float densityScale;
    float temperatureFlameLow;
    float temperatureFlameInvRange;
    uint temperatureFlameRamp;
    float temperatureScale;
    float temperaturePull;
    float burn;
    float expansionFlameLow;
    float expansionFlameInvRange;
    uint expansionFlameRamp;
    float expansionRate;
    float densityControlLow;
    float densityControlInvRange;
    uint densityControlRamp;
    float temperatureControlLow;
    float temperatureControlInvRange;
    uint temperatureControlRamp;
    float expansionControlLow;
    float expansionControlInvRange;
    uint expansionControlRamp;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> combustionDensity;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> combustionTemperature;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> combustionFlame;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> combustionDivergence;
[[vk::binding(4, 0)]] StructuredBuffer<float> combustionRamps;
// A control may be the same buffer as one of the bindings above, so each is read before any write.
[[vk::binding(5, 0)]] StructuredBuffer<float> combustionDensityControl;
[[vk::binding(6, 0)]] StructuredBuffer<float> combustionTemperatureControl;
[[vk::binding(7, 0)]] StructuredBuffer<float> combustionExpansionControl;
[[vk::push_constant]] ConstantBuffer<PyroCombustionParams> combustionParams;

bool combustionHas(uint bit)
{
    return (combustionParams.flags & bit) != 0u;
}

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp, written with one return because lavapipe
// miscompiles early returns inside inlined helpers.
float combustionRemap(float value, float low, float invRange, bool step, uint ramp)
{
    const float t = step ? ((value >= low) ? 1.0 : 0.0) : clamp((value - low) * invRange, 0.0, 1.0);
    const uint n = ramp >> 16u;
    const uint offset = ramp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = combustionRamps[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = combustionRamps[offset + i0] * (1.0 - f) + combustionRamps[offset + i0 + 1u] * f;
    }
    return r;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_combustion(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = (gid.y * combustionParams.groupsX + gid.x) * kCombustionThreads + lid.x;
    if (i < combustionParams.tiles * kSparseTileVoxels) {
        const float dt = combustionParams.dt;
        // The flame binding is a stand-in buffer without a flame field, so it is read only behind the flag.
        float flame = 0.0;
        if (combustionHas(kHasFlame))
            flame = combustionFlame[i];
        // A missing control is a stand-in buffer, so each is read only behind its flag.
        float densityWeight = 1.0;
        if (combustionHas(kDensityControl))
            densityWeight = combustionRemap(combustionDensityControl[i], combustionParams.densityControlLow, combustionParams.densityControlInvRange,
                                            combustionHas(kDensityControlStep), combustionParams.densityControlRamp);
        float temperatureWeight = 1.0;
        if (combustionHas(kTemperatureControl))
            temperatureWeight = combustionRemap(combustionTemperatureControl[i], combustionParams.temperatureControlLow, combustionParams.temperatureControlInvRange,
                                                combustionHas(kTemperatureControlStep), combustionParams.temperatureControlRamp);
        float expansionWeight = 1.0;
        if (combustionHas(kExpansionControl))
            expansionWeight = combustionRemap(combustionExpansionControl[i], combustionParams.expansionControlLow, combustionParams.expansionControlInvRange,
                                              combustionHas(kExpansionControlStep), combustionParams.expansionControlRamp);
        if (combustionHas(kExpand)) {
            float divergence = 0.0;
            if (combustionHas(kHasFlame))
                divergence = combustionParams.expansionRate * combustionRemap(flame, combustionParams.expansionFlameLow, combustionParams.expansionFlameInvRange,
                                                                              combustionHas(kExpansionFlameStep), combustionParams.expansionFlameRamp)
                           * expansionWeight;
            combustionDivergence[i] = divergence;
        }
        if (combustionHas(kEmitDensity)) {
            const float e = combustionRemap(flame, combustionParams.densityFlameLow, combustionParams.densityFlameInvRange,
                                            combustionHas(kDensityFlameStep), combustionParams.densityFlameRamp) * combustionParams.densityScale * densityWeight;
            const float d = combustionDensity[i];
            combustionDensity[i] = combustionHas(kDensityAdd) ? d + e * dt : max(d, e);
        }
        if (combustionHas(kEmitTemperature)) {
            const float e = combustionRemap(flame, combustionParams.temperatureFlameLow, combustionParams.temperatureFlameInvRange,
                                            combustionHas(kTemperatureFlameStep), combustionParams.temperatureFlameRamp) * combustionParams.temperatureScale
                            * temperatureWeight;
            const float t = combustionTemperature[i];
            if (combustionHas(kTemperatureAdd))
                combustionTemperature[i] = t + e * dt;
            else if (e > t)
                combustionTemperature[i] = t + (e - t) * combustionParams.temperaturePull;
        }
        if (combustionHas(kBurn))
            combustionFlame[i] = max(0.0, flame - combustionParams.burn);
    }
}

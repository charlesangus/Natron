import sparse_tiles;

// The device passes of Engine/Geo/Pyro/PyroFields.cpp: the voxel-wise field updates, one pass of
// the colour blur and the colour sharpening. Each thread owns one scalar voxel, slot * 512 + its
// offset in the tile, and evaluates the same float expressions as the C++.
//
// Every entry shares one binding list:
//   pyro_fields_pointwise: A density, B temperature, C flame, D Cd, E alpha, In0 the density
//                          control field, In1 the colour control field;
//   pyro_fields_smooth:    In0 -> A, stride floats per voxel;
//   pyro_fields_sharpen:   A the field, In0 its blur.

static const uint kFieldsThreads = 256u;

// PointwiseFlag in PyroFields.cpp.
static const uint kEmitDensity = 1u << 0;
static const uint kDensityAdd = 1u << 1;
static const uint kEmitTemperature = 1u << 2;
static const uint kTemperatureAdd = 1u << 3;
static const uint kBurn = 1u << 4;
static const uint kDissipateDensity = 1u << 5;
static const uint kClampDensity = 1u << 6;
static const uint kCool = 1u << 7;
static const uint kDensityControl = 1u << 8;
static const uint kDissipateColor = 1u << 9;
static const uint kDissipateCd = 1u << 10;
static const uint kColorControl = 1u << 11;
static const uint kDensityFlameStep = 1u << 12;
static const uint kTemperatureFlameStep = 1u << 13;
static const uint kDensityControlStep = 1u << 14;
static const uint kColorControlStep = 1u << 15;

// PyroFieldsParams in PyroFields.cpp; 4-byte members only, so the C++ mirror needs no padding.
// A ramp is offset | (count << 16) into fieldsRamps, count 0 meaning the linear remap.
struct PyroFieldsParams {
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
    float densityRate;
    float clampThreshold;
    float densityControlLow;
    float densityControlInvRange;
    uint densityControlRamp;
    float coolKeep;
    float colorRate;
    float defaultAlpha;
    float defaultR;
    float defaultG;
    float defaultB;
    float colorControlLow;
    float colorControlInvRange;
    uint colorControlRamp;
    uint stride;
    // The smoothing weight beta, or the sharpening amount.
    float filterWeight;
    float filterThreshold;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> fieldsNeighbours;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> fieldsA;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> fieldsB;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> fieldsC;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> fieldsD;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> fieldsE;
[[vk::binding(6, 0)]] StructuredBuffer<float> fieldsIn0;
[[vk::binding(7, 0)]] StructuredBuffer<float> fieldsIn1;
[[vk::binding(8, 0)]] StructuredBuffer<float> fieldsRamps;
[[vk::push_constant]] ConstantBuffer<PyroFieldsParams> fieldsParams;

uint fieldsThread(uint3 gid, uint3 lid)
{
    return (gid.y * fieldsParams.groupsX + gid.x) * kFieldsThreads + lid.x;
}

// pyroRampAt and pyroRemapLinear in PyroControlField.cpp.
float fieldsRemap(float value, float low, float invRange, bool step, uint ramp)
{
    float t;
    if (step) {
        t = (value >= low) ? 1.0 : 0.0;
    } else {
        t = clamp((value - low) * invRange, 0.0, 1.0);
    }
    const uint n = ramp >> 16u;
    if (n == 0u)
        return t;
    const uint offset = ramp & 0xffffu;
    if (n == 1u)
        return fieldsRamps[offset];
    const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
    const uint i0 = min(uint(floor(x)), n - 2u);
    const float f = x - float(i0);
    return fieldsRamps[offset + i0] * (1.0 - f) + fieldsRamps[offset + i0 + 1u] * f;
}

float fieldsKeep(float rate, float weight, float dt)
{
    return pow(1.0 - clamp(rate * weight, 0.0, 1.0), dt);
}

bool fieldsHas(uint bit)
{
    return (fieldsParams.flags & bit) != 0u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_fields_pointwise(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = fieldsThread(gid, lid);
    if (i >= fieldsParams.tiles * kSparseTileVoxels)
        return;
    const float dt = fieldsParams.dt;
    const float densityWeight = fieldsHas(kDensityControl)
        ? fieldsRemap(fieldsIn0[i], fieldsParams.densityControlLow, fieldsParams.densityControlInvRange,
                      fieldsHas(kDensityControlStep), fieldsParams.densityControlRamp)
        : 1.0;
    const float colorWeight = fieldsHas(kColorControl)
        ? fieldsRemap(fieldsIn1[i], fieldsParams.colorControlLow, fieldsParams.colorControlInvRange,
                      fieldsHas(kColorControlStep), fieldsParams.colorControlRamp)
        : 1.0;
    if (fieldsHas(kEmitDensity)) {
        const float e = fieldsRemap(fieldsC[i], fieldsParams.densityFlameLow, fieldsParams.densityFlameInvRange,
                                    fieldsHas(kDensityFlameStep), fieldsParams.densityFlameRamp) * fieldsParams.densityScale;
        const float d = fieldsA[i];
        fieldsA[i] = fieldsHas(kDensityAdd) ? d + e * dt : max(d, e);
    }
    if (fieldsHas(kEmitTemperature)) {
        const float e = fieldsRemap(fieldsC[i], fieldsParams.temperatureFlameLow, fieldsParams.temperatureFlameInvRange,
                                    fieldsHas(kTemperatureFlameStep), fieldsParams.temperatureFlameRamp) * fieldsParams.temperatureScale;
        const float t = fieldsB[i];
        if (fieldsHas(kTemperatureAdd))
            fieldsB[i] = t + e * dt;
        else if (e > t)
            fieldsB[i] = t + (e - t) * fieldsParams.temperaturePull;
    }
    if (fieldsHas(kBurn))
        fieldsC[i] = max(0.0, fieldsC[i] - fieldsParams.burn);
    if (fieldsHas(kDissipateDensity))
        fieldsA[i] = fieldsA[i] * fieldsKeep(fieldsParams.densityRate, densityWeight, dt);
    if (fieldsHas(kClampDensity) && (fieldsA[i] < fieldsParams.clampThreshold))
        fieldsA[i] = 0.0;
    if (fieldsHas(kCool))
        fieldsB[i] = fieldsB[i] * fieldsParams.coolKeep;
    if (fieldsHas(kDissipateColor)) {
        const float keep = fieldsKeep(fieldsParams.colorRate, colorWeight, dt);
        const float da = fieldsParams.defaultAlpha;
        fieldsE[i] = da + (fieldsE[i] - da) * keep;
        if (fieldsHas(kDissipateCd)) {
            const float3 def = float3(fieldsParams.defaultR, fieldsParams.defaultG, fieldsParams.defaultB);
            for (uint c = 0u; c < 3u; ++c)
                fieldsD[i * 3u + c] = def[c] + (fieldsD[i * 3u + c] - def[c]) * keep;
        }
    }
}

// The voxel at local q, each coordinate in [-1, 8], of tile slot; -1 when its tile is inactive.
int fieldsCellAt(uint slot, int3 q)
{
    const int s = fieldsNeighbours[slot * kSparseTileNeighbourCount
                                   + uint(sparseTileNeighbourIndex(q.x >> kSparseTileLog2, q.y >> kSparseTileLog2, q.z >> kSparseTileLog2))];
    if (s < 0)
        return -1;
    return s * int(kSparseTileVoxels) + sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_fields_smooth(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = fieldsThread(gid, lid);
    if (i >= fieldsParams.tiles * kSparseTileVoxels)
        return;
    const uint slot = i / kSparseTileVoxels;
    const int offset = int(i % kSparseTileVoxels);
    const int3 local = int3((offset >> 6) & kSparseTileMask, (offset >> 3) & kSparseTileMask, offset & kSparseTileMask);
    int around[6];
    for (uint a = 0u; a < 3u; ++a) {
        for (uint side = 0u; side < 2u; ++side) {
            int3 q = local;
            q[a] += (side == 1u) ? 1 : -1;
            around[a * 2u + side] = fieldsCellAt(slot, q);
        }
    }
    const uint stride = fieldsParams.stride;
    for (uint c = 0u; c < stride; ++c) {
        const float v = fieldsIn0[i * stride + c];
        float sum = 0.0;
        for (uint k = 0u; k < 6u; ++k) {
            const float w = (around[k] < 0) ? v : fieldsIn0[uint(around[k]) * stride + c];
            sum += w - v;
        }
        fieldsA[i * stride + c] = v + fieldsParams.filterWeight * sum;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_fields_sharpen(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = fieldsThread(gid, lid);
    if (i >= fieldsParams.tiles * kSparseTileVoxels)
        return;
    const uint stride = fieldsParams.stride;
    float length2 = 0.0;
    for (uint c = 0u; c < stride; ++c) {
        const float dev = fieldsA[i * stride + c] - fieldsIn0[i * stride + c];
        length2 += dev * dev;
    }
    if (!(sqrt(length2) > fieldsParams.filterThreshold))
        return;
    for (uint c = 0u; c < stride; ++c) {
        const float x = fieldsA[i * stride + c];
        fieldsA[i * stride + c] = x + fieldsParams.filterWeight * (x - fieldsIn0[i * stride + c]);
    }
}

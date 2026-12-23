import sparse_tiles;

// Sharpening's apply pass: the twin of sharpenCpu in Engine/Geo/Pyro/PyroSharpen.cpp, which records
// a copy of the field, sparse_filter's blur of the copy, then this pass, which adds
// rate * weight * (v - blur(v)) where the deviation is above the threshold.
//
// The helpers here never return early: lavapipe miscompiles early returns inside inlined functions.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kSharpenThreads = 256u;
static const uint kSharpenCellAxis = 3u;

// PyroSharpenParams in PyroSharpen.cpp (48 bytes), read from a storage buffer.
struct PyroSharpenParams {
    float rate;
    float threshold2;
    float latticeScale;
    uint useControl;
    uint controlStep;
    float controlLow;
    float controlInvRange;
    uint controlRamp;
    float controlBackground;
    uint pad0;
    uint pad1;
    uint pad2;
};

// PyroSharpenPush in PyroSharpen.cpp. axis is the face of a velocity component, or kSharpenCellAxis
// on the scalar lattice.
struct PyroSharpenPush {
    uint tiles;
    uint scalarTiles;
    uint groupsX;
    uint stride;
    uint axis;
    uint pad0;
    uint pad1;
    uint pad2;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> sharpenDataCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> sharpenCoords;
[[vk::binding(2, 0)]] StructuredBuffer<int> sharpenNeighbours;
[[vk::binding(3, 0)]] StructuredBuffer<PyroSharpenParams> sharpenParams;
[[vk::binding(4, 0)]] StructuredBuffer<float> sharpenRamp;
[[vk::binding(5, 0)]] StructuredBuffer<float> sharpenControl;
[[vk::binding(6, 0)]] StructuredBuffer<float> sharpenBlurred;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> sharpenData;
[[vk::push_constant]] ConstantBuffer<PyroSharpenPush> sharpenPush;

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp.
float sharpenRemap(PyroSharpenParams prm, float value)
{
    float t;
    if (prm.controlStep != 0u) {
        t = (value >= prm.controlLow) ? 1.0 : 0.0;
    } else {
        t = clamp((value - prm.controlLow) * prm.controlInvRange, 0.0, 1.0);
    }
    const uint n = prm.controlRamp >> 16u;
    const uint offset = prm.controlRamp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = sharpenRamp[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = sharpenRamp[offset + i0] * (1.0 - f) + sharpenRamp[offset + i0 + 1u] * f;
    }
    return r;
}

// controlAt in PyroSharpen.cpp.
float sharpenControlAt(PyroSharpenParams prm, uint voxel)
{
    float value;
    if (sharpenPush.axis == kSharpenCellAxis) {
        value = sharpenControl[voxel];
    } else {
        const uint slot = voxel / kSparseTileVoxels;
        const uint off = voxel % kSparseTileVoxels;
        const int3 tile = int3(sharpenDataCoords[slot * 3u], sharpenDataCoords[slot * 3u + 1u], sharpenDataCoords[slot * 3u + 2u]);
        const int3 q = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
        const float s = prm.latticeScale;
        float3 index = (float3(q) + 0.5) * s - 0.5;
        if (sharpenPush.axis == 0u)
            index.x = index.x - 0.5 * s;
        else if (sharpenPush.axis == 1u)
            index.y = index.y - 0.5 * s;
        else
            index.z = index.z - 0.5 * s;
        const SparseTileLattice lattice = { sharpenCoords, sharpenNeighbours, sharpenPush.scalarTiles };
        const SparseTileChannel channel = { sharpenControl, 1u, 0u, prm.controlBackground };
        value = sparseTileSample(lattice, channel, index, false);
    }
    return value;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_sharpen_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = (gid.y * sharpenPush.groupsX + gid.x) * kSharpenThreads + lid.x;
    if (voxel >= sharpenPush.tiles * kSparseTileVoxels)
        return;
    const PyroSharpenParams prm = sharpenParams[0];
    const uint wide = sharpenPush.stride;
    const uint at = voxel * wide;
    const float d0 = sharpenData[at] - sharpenBlurred[at];
    float d1 = 0.0;
    float d2 = 0.0;
    float length2 = d0 * d0;
    if (wide == 3u) {
        d1 = sharpenData[at + 1u] - sharpenBlurred[at + 1u];
        d2 = sharpenData[at + 2u] - sharpenBlurred[at + 2u];
        length2 = length2 + d1 * d1;
        length2 = length2 + d2 * d2;
    }
    if (length2 > prm.threshold2) {
        float k = prm.rate;
        if (prm.useControl != 0u)
            k = k * sharpenRemap(prm, sharpenControlAt(prm, voxel));
        sharpenData[at] = sharpenData[at] + k * d0;
        if (wide == 3u) {
            sharpenData[at + 1u] = sharpenData[at + 1u] + k * d1;
            sharpenData[at + 2u] = sharpenData[at + 2u] + k * d2;
        }
    }
}

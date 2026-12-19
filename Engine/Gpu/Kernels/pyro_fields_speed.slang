import sparse_tiles;

// The speed field of Engine/Geo/Pyro/PyroFields.cpp's pyroCalculateSpeed: |vel| at each scalar
// voxel centre, each staggered component interpolated on its own face lattice. One thread per
// scalar voxel. Its own file because its bindings differ from pyro_fields.slang's shared list.

static const uint kSpeedThreads = 256u;

// PyroFieldsSpeedParams in PyroFields.cpp.
struct PyroFieldsSpeedParams {
    uint tiles;
    uint velocityTiles;
    uint groupsX;
    // The velocity voxel in scalar voxels.
    float latticeScale;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> speedCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> speedVelocityCoords;
[[vk::binding(2, 0)]] StructuredBuffer<int> speedVelocityNeighbours;
[[vk::binding(3, 0)]] StructuredBuffer<float> speedVx;
[[vk::binding(4, 0)]] StructuredBuffer<float> speedVy;
[[vk::binding(5, 0)]] StructuredBuffer<float> speedVz;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> speedOut;
[[vk::push_constant]] ConstantBuffer<PyroFieldsSpeedParams> speedParams;

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_fields_speed(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = (gid.y * speedParams.groupsX + gid.x) * kSpeedThreads + lid.x;
    if (voxel >= speedParams.tiles * kSparseTileVoxels)
        return;
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(speedCoords[slot * 3u], speedCoords[slot * 3u + 1u], speedCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const float3 q = (float3(ijk) + 0.5) / speedParams.latticeScale - 0.5;
    const SparseTileLattice velocity = { speedVelocityCoords, speedVelocityNeighbours, speedParams.velocityTiles };
    const SparseTileChannel cx = { speedVx, 1u, 0u, speedParams.backgroundX };
    const SparseTileChannel cy = { speedVy, 1u, 0u, speedParams.backgroundY };
    const SparseTileChannel cz = { speedVz, 1u, 0u, speedParams.backgroundZ };
    const float3 v = float3(sparseTileSample(velocity, cx, float3(q.x + 0.5, q.y, q.z), false),
                            sparseTileSample(velocity, cy, float3(q.x, q.y + 0.5, q.z), false),
                            sparseTileSample(velocity, cz, float3(q.x, q.y, q.z + 0.5), false));
    speedOut[voxel] = sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

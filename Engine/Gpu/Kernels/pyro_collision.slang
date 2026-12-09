import sparse_tiles;

// The collision correction of Engine/Geo/Pyro/PyroCollision.cpp: one scalar or vector field set to
// its background in every voxel whose collision distance is negative. One thread per scalar voxel,
// one dispatch per field.

static const uint kCollisionThreads = 256u;

// PyroCollisionCorrectParams in PyroCollision.cpp.
struct PyroCollisionCorrectParams {
    uint tiles;
    uint groupsX;
    // Floats per voxel of the target: 1 for a scalar field, 3 for a vector field.
    uint stride;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> collisionDistance;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> collisionTarget;
[[vk::push_constant]] ConstantBuffer<PyroCollisionCorrectParams> collisionParams;

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_collision_correct(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = (gid.y * collisionParams.groupsX + gid.x) * kCollisionThreads + lid.x;
    if (voxel >= collisionParams.tiles * kSparseTileVoxels)
        return;
    if (!(collisionDistance[voxel] < 0.0))
        return;
    const uint at = voxel * collisionParams.stride;
    collisionTarget[at] = collisionParams.backgroundX;
    if (collisionParams.stride == 3u) {
        collisionTarget[at + 1u] = collisionParams.backgroundY;
        collisionTarget[at + 2u] = collisionParams.backgroundZ;
    }
}

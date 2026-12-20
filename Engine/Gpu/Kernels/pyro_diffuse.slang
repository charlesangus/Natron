import sparse_tiles;

// The plane copies of pyroApplyDiffuseGpu() in Engine/Geo/Pyro/PyroDiffuse.cpp. The implicit solve
// reads and writes one float per voxel, so a vector field's component is copied to a plane before
// its solve and back after it. Each thread owns one voxel.
//
// Bindings: the vector field and the plane.

static const uint kDiffuseThreads = 256u;

// PyroDiffuseParams in PyroDiffuse.cpp; 4-byte members only, so the C++ mirror needs no padding.
struct PyroDiffuseParams {
    uint count;
    uint groupsX;
    uint component;
    uint scatter;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> diffuseVector;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> diffusePlane;
[[vk::push_constant]] ConstantBuffer<PyroDiffuseParams> diffuseParams;

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_diffuse(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = (gid.y * diffuseParams.groupsX + gid.x) * kDiffuseThreads + lid.x;
    if (i < diffuseParams.count) {
        const uint at = i * 3u + diffuseParams.component;
        if (diffuseParams.scatter != 0u)
            diffuseVector[at] = diffusePlane[i];
        else
            diffusePlane[i] = diffuseVector[at];
    }
}

import nanovdbgrid;

// A test entry for nanovdbgrid.slang: per position, three floats of positions, it writes four
// floats of samples: the distance grid's sample, then the velocity grid's, or zeros without one.

static const uint kNanoVdbTestHasVelocity = 1u;

struct NanoVdbTestParams
{
    uint count;
    uint distanceGrid;
    uint velocityGrid;
    uint flags;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> grids;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> positions;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> samples;
[[vk::push_constant]] ConstantBuffer<NanoVdbTestParams> params;

[shader("compute")]
[numthreads(64, 1, 1)]
void nanovdb_test_main(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= params.count)
        return;
    const float3 p = float3(positions[3 * i], positions[3 * i + 1], positions[3 * i + 2]);
    pnanovdb_readaccessor_t distance = nanoVdbAccessor(grids, params.distanceGrid);
    samples[4 * i] = nanoVdbSampleFloat(grids, params.distanceGrid, distance, p);
    float3 v = float3(0.0, 0.0, 0.0);
    if ((params.flags & kNanoVdbTestHasVelocity) != 0u)
    {
        pnanovdb_readaccessor_t velocity = nanoVdbAccessor(grids, params.velocityGrid);
        v = nanoVdbSampleVec3(grids, params.velocityGrid, velocity, p);
    }
    samples[4 * i + 1] = v.x;
    samples[4 * i + 2] = v.y;
    samples[4 * i + 3] = v.z;
}

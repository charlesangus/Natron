import sparse_tiles;

// sparse_tiles.slang's test entry: the samplers at a list of points, for the CPU/GPU parity test
// (Tests/Gpu/SparseTileFieldGpu_Test.cpp).

static const uint kSampleIndex = 0u;
static const uint kSampleWorld = 1u;
static const uint kSampleVelocity = 2u;

// SparseTileSampleParams in the test; scalars only, so the C++ mirror needs no padding.
struct SparseTileSampleParams {
    // kSampleIndex and kSampleWorld write `stride` components of data0 per point; kSampleVelocity
    // writes the three velocity components of data0, data1 and data2.
    uint mode;
    uint tileCount;
    uint stride;
    uint cubic;
    uint count;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    float originX;
    float originY;
    float originZ;
    float voxelSize;
    float velocityVoxelSize;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> sampleCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> sampleNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<float> sampleData0;
[[vk::binding(3, 0)]] StructuredBuffer<float> sampleData1;
[[vk::binding(4, 0)]] StructuredBuffer<float> sampleData2;
// Three floats per point.
[[vk::binding(5, 0)]] StructuredBuffer<float> samplePoints;
// Three floats per point; components past `stride` are left alone.
[[vk::binding(6, 0)]] RWStructuredBuffer<float> sampleOut;
[[vk::push_constant]] ConstantBuffer<SparseTileSampleParams> sampleParams;

[shader("compute")]
[numthreads(64, 1, 1)]
void sparse_tiles_sample(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= sampleParams.count)
        return;
    const float3 p = float3(samplePoints[i * 3u], samplePoints[i * 3u + 1u], samplePoints[i * 3u + 2u]);
    const bool cubic = sampleParams.cubic != 0u;
    SparseTileLattice lattice = { sampleCoords, sampleNeighbours, sampleParams.tileCount };
    SparseTileGeometry g = { sampleParams.originX, sampleParams.originY, sampleParams.originZ, sampleParams.voxelSize,
                             sampleParams.velocityVoxelSize };
    const float3 background = float3(sampleParams.backgroundX, sampleParams.backgroundY, sampleParams.backgroundZ);

    if (sampleParams.mode == kSampleVelocity) {
        const float3 v = sparseTileSampleVelocity(g, lattice, sampleData0, sampleData1, sampleData2, background, p, cubic);
        sampleOut[i * 3u] = v.x;
        sampleOut[i * 3u + 1u] = v.y;
        sampleOut[i * 3u + 2u] = v.z;
        return;
    }
    const float3 index = sampleParams.mode == kSampleWorld ? sparseTileWorldToIndex(g, p) : p;
    for (uint c = 0u; c < sampleParams.stride && c < 3u; ++c) {
        SparseTileChannel channel = { sampleData0, sampleParams.stride, c, background[c] };
        sampleOut[i * 3u + c] = sparseTileSample(lattice, channel, index, cubic);
    }
}

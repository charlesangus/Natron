// The test microsolver steps of Tests/Native/PyroMicrosolverStep_Test.cpp, which mirrors this on the
// CPU: each of count floats of a field array, laid out one 8x8x8 tile after another, gains
// value + slope * c, where c is the voxel's coordinate inside its tile along the axis. A slope makes
// the gain vary across the tile, so a velocity step leaves divergence for the projection.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kMicrosolverTestThreads = 256u;

// PyroMicrosolverTestParams in the test; scalars only, so the C++ mirror needs no padding.
struct PyroMicrosolverTestParams {
    uint count;
    uint groupsX;
    uint axis;
    float value;
    float slope;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<float> microsolverTestData;
[[vk::push_constant]] ConstantBuffer<PyroMicrosolverTestParams> microsolverTest;

[numthreads(256, 1, 1)]
void pyro_microsolver_test_add(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = (gid.y * microsolverTest.groupsX + gid.x) * kMicrosolverTestThreads + lid.x;
    if (i < microsolverTest.count) {
        const uint voxel = i % 512u;
        const uint shift = (2u - microsolverTest.axis) * 3u;
        const float c = float((voxel >> shift) & 7u);
        microsolverTestData[i] = microsolverTestData[i] + (microsolverTest.value + microsolverTest.slope * c);
    }
}

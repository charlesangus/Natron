import cameracolour;
import opendrt;

// opendrt.slang's test entry: odRender() over a list of RGB triples, for the CPU/GPU parity test
// (Tests/Native/OpenDRTGpu_Test.cpp). In grid mode triple i is the pixel (i % gridWidth,
// i / gridWidth), so the tonescale overlay can be checked; otherwise every triple is at (0, 0).

static const uint kOpenDrtSampleList = 0u;
static const uint kOpenDrtSampleGrid = 1u;

struct OpenDrtSampleParams
{
    uint count;
    uint mode;
    uint gridWidth;
    uint pad;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> openDrtSampleIn;
[[vk::binding(1, 0)]] StructuredBuffer<uint> openDrtSampleBaked;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> openDrtSampleOut;
[[vk::push_constant]] ConstantBuffer<OpenDrtSampleParams> openDrtSample;

[shader("compute")]
[numthreads(64, 1, 1)]
void opendrt_sample(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= openDrtSample.count)
        return;
    const ODBaked baked = odLoadBaked(openDrtSampleBaked, 0u);
    int2 xy = int2(0, 0);
    if (openDrtSample.mode == kOpenDrtSampleGrid)
        xy = int2(int(i % openDrtSample.gridWidth), int(i / openDrtSample.gridWidth));
    const float3 rgb = float3(openDrtSampleIn[i * 3u], openDrtSampleIn[i * 3u + 1u], openDrtSampleIn[i * 3u + 2u]);
    const float3 r = odRender(baked, rgb, xy);
    openDrtSampleOut[i * 3u] = r.x;
    openDrtSampleOut[i * 3u + 1u] = r.y;
    openDrtSampleOut[i * 3u + 2u] = r.z;
}

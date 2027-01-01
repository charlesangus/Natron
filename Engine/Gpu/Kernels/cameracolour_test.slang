import cameracolour;

// cameracolour.slang's test entry: a curve, the 3x3 apply or a display encoding over a list of
// values, for the CPU/GPU parity test (Tests/Native/CameraColourGpu_Test.cpp).

static const uint kSampleEncode = 0u;
static const uint kSampleDecode = 1u;
static const uint kSampleMatrix = 2u;
static const uint kSampleDisplay = 3u;

// The curve id (the display encoding id in display mode), the mode, the value count (the triple
// count for the matrix and display modes), then the row-major matrix, whose first entry is the
// power in display mode (48 bytes).
struct CameraColourSampleParams
{
    uint curve;
    uint mode;
    uint count;
    float m[9];
};

[[vk::binding(0, 0)]] StructuredBuffer<float> cameraColourSampleIn;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> cameraColourSampleOut;
[[vk::push_constant]] ConstantBuffer<CameraColourSampleParams> cameraColourSample;

[shader("compute")]
[numthreads(64, 1, 1)]
void cameracolour_sample(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= cameraColourSample.count)
        return;
    const uint mode = cameraColourSample.mode;
    if (mode == kSampleDisplay)
    {
        const uint base = i * 3u;
        const float3 v = float3(cameraColourSampleIn[base], cameraColourSampleIn[base + 1u], cameraColourSampleIn[base + 2u]);
        const float3 o = ccEncodeDisplay(cameraColourSample.curve, v, cameraColourSample.m[0]);
        cameraColourSampleOut[base] = o.x;
        cameraColourSampleOut[base + 1u] = o.y;
        cameraColourSampleOut[base + 2u] = o.z;
        return;
    }
    if (mode == kSampleMatrix)
    {
        CCMat3 m;
        m.r0 = float3(cameraColourSample.m[0], cameraColourSample.m[1], cameraColourSample.m[2]);
        m.r1 = float3(cameraColourSample.m[3], cameraColourSample.m[4], cameraColourSample.m[5]);
        m.r2 = float3(cameraColourSample.m[6], cameraColourSample.m[7], cameraColourSample.m[8]);
        const uint base = i * 3u;
        const float3 v = float3(cameraColourSampleIn[base], cameraColourSampleIn[base + 1u], cameraColourSampleIn[base + 2u]);
        const float3 o = ccApplyMatrix(m, v);
        cameraColourSampleOut[base] = o.x;
        cameraColourSampleOut[base + 1u] = o.y;
        cameraColourSampleOut[base + 2u] = o.z;
        return;
    }
    const float x = cameraColourSampleIn[i];
    cameraColourSampleOut[i] = mode == kSampleDecode ? ccDecode(cameraColourSample.curve, x) : ccEncode(cameraColourSample.curve, x);
}

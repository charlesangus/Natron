import pyro_noise;

// pyro_noise.slang's test entry: one of its evaluations at a list of points, for the CPU/GPU parity
// test (Tests/Native/PyroNoise_Test.cpp). Point i is four floats of pyroNoisePoints at 4 i: x, y, z
// and the time; its result is three floats of pyroNoiseOut at 3 i, zero past what the kind returns.

struct PyroNoiseSampleParams {
    PyroNoiseParams noise;
    uint count;
    // 0 scalar, 1 vector, 2 curl, 3 block vector.
    uint kind;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> pyroNoisePoints;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> pyroNoiseOut;
[[vk::push_constant]] ConstantBuffer<PyroNoiseSampleParams> pyroNoiseSample;

[shader("compute")]
[numthreads(64, 1, 1)]
void pyro_noise_sample(uint3 tid : SV_DispatchThreadID)
{
    uint i = tid.x;
    if (i >= pyroNoiseSample.count) {
        return;
    }
    float3 p = float3(pyroNoisePoints[i * 4u], pyroNoisePoints[i * 4u + 1u], pyroNoisePoints[i * 4u + 2u]);
    float time = pyroNoisePoints[i * 4u + 3u];
    float3 v = float3(0.0f, 0.0f, 0.0f);
    if (pyroNoiseSample.kind == 0u) {
        v.x = pyroNoiseScalar(pyroNoiseSample.noise, p, time);
    } else if (pyroNoiseSample.kind == 1u) {
        v = pyroNoiseVector(pyroNoiseSample.noise, p, time);
    } else if (pyroNoiseSample.kind == 2u) {
        v = pyroNoiseCurl(pyroNoiseSample.noise, p, time);
    } else {
        v = pyroNoiseBlock(pyroNoiseSample.noise, p, time);
    }
    pyroNoiseOut[i * 3u] = v.x;
    pyroNoiseOut[i * 3u + 1u] = v.y;
    pyroNoiseOut[i * 3u + 2u] = v.z;
}

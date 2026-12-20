import noisecore;

// The kernel language's fullnoise() for the GLSL that Engine/Kernel/KernelGpuCodegen.cpp generates:
// slang_add_glsl_functions keeps kernelFullNoise and what it calls, renamed kFullNoise, and drops
// the entry. It bounds its arguments as callFullNoise4 in Engine/Kernel/KernelRunner.cpp does;
// keep the two in step.

// KernelRunner.cpp's kNoiseFieldSeed, kFullNoiseMaxWarpAmount and kFullNoiseMaxSmoothness.
static const uint kKernelNoiseFieldSeed = 0x632BE5ABu;
static const float kKernelNoiseMaxWarpAmount = 1e9f;
static const float kKernelNoiseMaxSmoothness = 1e6f;

// By the exponent bits, so no fast-math assumption about NaN or infinity can fold it away.
bool
kernelNoiseFinite(float v)
{
    return (asuint(v) & 0x7F800000u) != 0x7F800000u;
}

// std::clamp.
int
kernelNoiseClampInt(int v, int lo, int hi)
{
    return v < lo ? lo : (hi < v ? hi : v);
}

float
kernelNoiseBounded(float v, float fallback, float lo, float hi)
{
    float c = v < lo ? lo : (hi < v ? hi : v);
    return kernelNoiseFinite(v) ? c : fallback;
}

// Field `field` of fullnoise() at (x, y, z, w): the float form is field 0, a vector's fields are
// 0, 1 and 2. A single exit, because lavapipe crashes on early returns in inlined helpers.
float
kernelFullNoise(float x, float y, float z, float w, int type, int seed, int fractal, int octaves, float lacunarity,
                float gain, float weightedStrength, int metric, int output, float jitter, float smoothness, int warp,
                float warpAmount, float warpFrequency, uint field)
{
    NoiseParams prm;
    prm.type = kernelNoiseClampInt(type, 0, kNoiseTypeWhite);
    prm.seed = uint(seed) + kKernelNoiseFieldSeed * field;
    prm.fractal = kernelNoiseClampInt(fractal, 0, kNoiseFractalHybrid);
    prm.octaves = kernelNoiseClampInt(octaves, 1, kNoiseMaxOctaves);
    prm.lacunarity = kernelNoiseBounded(lacunarity, 2.0f, -kNoiseMaxFrequency, kNoiseMaxFrequency);
    prm.gain = kernelNoiseBounded(gain, 0.5f, -kNoiseMaxAmplitude, kNoiseMaxAmplitude);
    prm.weightedStrength = kernelNoiseBounded(weightedStrength, 0.0f, 0.0f, 1.0f);
    prm.cellularMetric = kernelNoiseClampInt(metric, 0, kNoiseMetricChebyshev);
    prm.cellularOutput = kernelNoiseClampInt(output, 0, kNoiseCellularSmoothF1);
    prm.jitter = kernelNoiseBounded(jitter, 1.0f, 0.0f, 1.0f);
    prm.smoothness = kernelNoiseBounded(smoothness, 0.1f, 0.0f, kKernelNoiseMaxSmoothness);
    prm.warpType = kernelNoiseClampInt(warp, 0, kNoiseWarpSimplex);
    prm.warpAmount = kernelNoiseBounded(warpAmount, 0.0f, -kKernelNoiseMaxWarpAmount, kKernelNoiseMaxWarpAmount);
    prm.warpFrequency = kernelNoiseBounded(warpFrequency, 1.0f, -kNoiseMaxFrequency, kNoiseMaxFrequency);
    float v = 0.0f;
    if (kernelNoiseFinite(x) && kernelNoiseFinite(y) && kernelNoiseFinite(z) && kernelNoiseFinite(w)) {
        v = noise4(prm, coordFromFloats(x, y, z, w));
    }
    return v;
}

// Every argument comes from the buffer so that slangc cannot specialise kernelFullNoise on a
// constant.
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> kernelNoiseSink;

[shader("compute")]
[numthreads(1, 1, 1)]
void
kernelnoise_glsl(uint3 tid : SV_DispatchThreadID)
{
    float v = kernelFullNoise(asfloat(kernelNoiseSink[0]), asfloat(kernelNoiseSink[1]), asfloat(kernelNoiseSink[2]),
                              asfloat(kernelNoiseSink[3]), int(kernelNoiseSink[4]), int(kernelNoiseSink[5]),
                              int(kernelNoiseSink[6]), int(kernelNoiseSink[7]), asfloat(kernelNoiseSink[8]),
                              asfloat(kernelNoiseSink[9]), asfloat(kernelNoiseSink[10]), int(kernelNoiseSink[11]),
                              int(kernelNoiseSink[12]), asfloat(kernelNoiseSink[13]), asfloat(kernelNoiseSink[14]),
                              int(kernelNoiseSink[15]), asfloat(kernelNoiseSink[16]), asfloat(kernelNoiseSink[17]),
                              kernelNoiseSink[18]);
    kernelNoiseSink[19] = asuint(v);
}

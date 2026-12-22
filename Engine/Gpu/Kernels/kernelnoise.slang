import exactdivide;
import noisecore;

// The kernel language's fullnoise() and curlnoise() for the GLSL that
// Engine/Kernel/KernelGpuCodegen.cpp generates: slang_add_glsl_functions keeps kernelFullNoise,
// kernelCurlNoise and what they call, renamed kFullNoise and kCurlNoise, and drops the entry. They
// bound their arguments as callFullNoise4 and callCurlNoise4 in Engine/Kernel/KernelRunner.cpp do;
// keep them in step.

// KernelRunner.cpp's kNoiseFieldSeed, kFullNoiseMaxWarpAmount and kFullNoiseMaxSmoothness.
static const uint kKernelNoiseFieldSeed = 0x632BE5ABu;
static const float kKernelNoiseMaxWarpAmount = 1e9f;
static const float kKernelNoiseMaxSmoothness = 1e6f;

// KernelRunner.cpp's kCurlStep, and 0.5f / kCurlStep, the central difference's scale.
static const float kKernelCurlStep = 1.0f / 1024.0f;
static const float kKernelCurlScale = 512.0f;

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

// Field `field` of curlnoise() at (x, y, z, w): the curl of three fractal Perlin potentials, each
// derivative a central difference over kKernelCurlStep. Field f is the derivative of potential
// f + 2 along axis f + 1 less that of potential f + 1 along axis f + 2, both modulo 3, each summed
// over the octaves in callCurlNoise4's order so that it rounds as the CPU does. Selects rather than
// an indexed array, and a single exit, because lavapipe crashes on both.
float
kernelCurlNoise(float x, float y, float z, float w, int octaves, float lacunarity, float gain, uint field)
{
    uint fieldA = (field + 2u) % 3u;
    uint axisA = (field + 1u) % 3u;
    uint fieldB = (field + 1u) % 3u;
    uint axisB = (field + 2u) % 3u;
    float ax = axisA == 0u ? kKernelCurlStep : 0.0f;
    float ay = axisA == 1u ? kKernelCurlStep : 0.0f;
    float az = axisA == 2u ? kKernelCurlStep : 0.0f;
    float bx = axisB == 0u ? kKernelCurlStep : 0.0f;
    float by = axisB == 1u ? kKernelCurlStep : 0.0f;
    float bz = axisB == 2u ? kKernelCurlStep : 0.0f;
    float v = 0.0f;
    if (kernelNoiseFinite(x) && kernelNoiseFinite(y) && kernelNoiseFinite(z) && kernelNoiseFinite(w)) {
        NoiseCoord base = coordFromFloats(x, y, z, w);
        int count = kernelNoiseClampInt(octaves, 1, kNoiseMaxOctaves);
        float gainBound = vabs(gain);
        float da = 0.0f;
        float db = 0.0f;
        uint seed = 0u;
        float frequency = 1.0f;
        float amp = 1.0f;
        float bound = 0.0f;
        float boundAmp = 1.0f;
        for (int k = 0; k < count; k++) {
            NoiseCoord q = base;
            if (k > 0) {
                q = coordScale(base, frequency);
            }
            float scale = amp * frequency * kKernelCurlScale;
            uint seedA = kKernelNoiseFieldSeed * fieldA + seed;
            uint seedB = kKernelNoiseFieldSeed * fieldB + seed;
            float hiA = perlin4(seedA, coordOffset(q, ax, ay, az, 0.0f));
            float loA = perlin4(seedA, coordOffset(q, -ax, -ay, -az, 0.0f));
            da += (hiA - loA) * scale;
            float hiB = perlin4(seedB, coordOffset(q, bx, by, bz, 0.0f));
            float loB = perlin4(seedB, coordOffset(q, -bx, -by, -bz, 0.0f));
            db += (hiB - loB) * scale;
            bound += boundAmp;
            boundAmp *= gainBound;
            seed += 1u;
            frequency *= lacunarity;
            amp *= gain;
            if (!(vabs(frequency) <= kNoiseMaxFrequency) || !(boundAmp <= kNoiseMaxAmplitude) || !(vabs(amp * frequency) <= kNoiseMaxAmplitude)) {
                break;
            }
        }
        v = divideRounded(da - db, bound);
    }
    return v;
}

// Every argument comes from the buffer so that slangc cannot specialise kernelFullNoise or
// kernelCurlNoise on a constant.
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
    float curl = kernelCurlNoise(asfloat(kernelNoiseSink[20]), asfloat(kernelNoiseSink[21]), asfloat(kernelNoiseSink[22]),
                                 asfloat(kernelNoiseSink[23]), int(kernelNoiseSink[24]), asfloat(kernelNoiseSink[25]),
                                 asfloat(kernelNoiseSink[26]), kernelNoiseSink[27]);
    kernelNoiseSink[28] = asuint(curl);
}

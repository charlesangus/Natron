// The pyro shaping noise on the GPU: a line-for-line mirror of Engine/Geo/Pyro/PyroNoise.cpp, built
// on noisecore.slang. Keep the two in step, including the order of every floating-point operation,
// and compile with -fp-mode precise, as the C++ fuses nothing. Divisions go through divideRounded
// so a quotient rounds as it does on the CPU.
//
// A module: kernels import it, and it declares no bindings and no entry points.

import exactdivide;
import noisecore;

static const uint kPyroNoiseModeBlock = 1u;
static const int kPyroNoiseStreamStride = 1013;
static const float kPyroNoiseCurlStep = 0.01f;
static const float kPyroNoiseTiny = 1e-6f;
static const float kPyroNoiseCellLimit = 1e9f;
static const float kPyroNoiseHashScale = asfloat(0x33800000u); // 2^-24

// PyroNoiseSettings in PyroNoise.h, field for field (40 bytes).
struct PyroNoiseParams {
    uint mode;
    uint seed;
    int octaves;
    float roughness;
    float lacunarity;
    float pulseLength;
    float scale;
    float blockSize;
    float voxelSize;
    float attenuation;
};

float pyroNoisePositive(float v)
{
    return v > kPyroNoiseTiny ? v : kPyroNoiseTiny;
}

NoiseParams pyroNoiseFractal(PyroNoiseParams prm, int stream)
{
    NoiseParams n;
    n.type = kNoiseTypePerlin;
    n.seed = prm.seed + uint(stream * kPyroNoiseStreamStride);
    n.fractal = kNoiseFractalFBm;
    n.octaves = prm.octaves;
    n.lacunarity = prm.lacunarity;
    n.gain = prm.roughness;
    n.weightedStrength = 0.0f;
    n.cellularMetric = kNoiseMetricEuclidean;
    n.cellularOutput = kNoiseCellularF1;
    n.jitter = 1.0f;
    n.smoothness = 0.1f;
    n.warpType = kNoiseWarpNone;
    n.warpAmount = 0.0f;
    n.warpFrequency = 1.0f;
    return n;
}

float pyroNoiseAt(NoiseParams n, float qx, float qy, float qz, float w)
{
    return noise4(n, coordFromFloats(qx, qy, qz, w));
}

float pyroNoiseScalar(PyroNoiseParams prm, float3 p, float time)
{
    float scale = pyroNoisePositive(prm.scale);
    float w = divideRounded(time, pyroNoisePositive(prm.pulseLength));
    return pyroNoiseAt(pyroNoiseFractal(prm, 0), divideRounded(p.x, scale), divideRounded(p.y, scale), divideRounded(p.z, scale), w);
}

float3 pyroNoiseVector(PyroNoiseParams prm, float3 p, float time)
{
    float scale = pyroNoisePositive(prm.scale);
    float w = divideRounded(time, pyroNoisePositive(prm.pulseLength));
    float qx = divideRounded(p.x, scale);
    float qy = divideRounded(p.y, scale);
    float qz = divideRounded(p.z, scale);
    float3 v;
    v.x = pyroNoiseAt(pyroNoiseFractal(prm, 0), qx, qy, qz, w);
    v.y = pyroNoiseAt(pyroNoiseFractal(prm, 1), qx, qy, qz, w);
    v.z = pyroNoiseAt(pyroNoiseFractal(prm, 2), qx, qy, qz, w);
    return v;
}

// attenuate in PyroNoise.cpp.
float pyroNoiseAttenuate(float p, float attenuation)
{
    float r = p;
    if (attenuation != 1.0f) {
        const float m = pow(abs(p), pyroNoisePositive(attenuation));
        r = (p < 0.0f) ? -m : m;
    }
    return r;
}

float pyroNoiseCurlDifference(NoiseParams n, float hx, float hy, float hz, float lx, float ly, float lz, float w,
                              float attenuation)
{
    float a = pyroNoiseAttenuate(pyroNoiseAt(n, hx, hy, hz, w), attenuation);
    float b = pyroNoiseAttenuate(pyroNoiseAt(n, lx, ly, lz, w), attenuation);
    return divideRounded(a - b, 2.0f * kPyroNoiseCurlStep);
}

// Axes written out: lavapipe crashes on variable-index fills inside loops.
float3 pyroNoiseCurlGradient(NoiseParams n, float qx, float qy, float qz, float w, float attenuation)
{
    const float s = kPyroNoiseCurlStep;
    float3 g;
    g.x = pyroNoiseCurlDifference(n, qx + s, qy, qz, qx - s, qy, qz, w, attenuation);
    g.y = pyroNoiseCurlDifference(n, qx, qy + s, qz, qx, qy - s, qz, w, attenuation);
    g.z = pyroNoiseCurlDifference(n, qx, qy, qz + s, qx, qy, qz - s, w, attenuation);
    return g;
}

float3 pyroNoiseCurl(PyroNoiseParams prm, float3 p, float time)
{
    float scale = pyroNoisePositive(prm.scale);
    float w = divideRounded(time, pyroNoisePositive(prm.pulseLength));
    float qx = divideRounded(p.x, scale);
    float qy = divideRounded(p.y, scale);
    float qz = divideRounded(p.z, scale);
    float3 d0 = pyroNoiseCurlGradient(pyroNoiseFractal(prm, 0), qx, qy, qz, w, prm.attenuation);
    float3 d1 = pyroNoiseCurlGradient(pyroNoiseFractal(prm, 1), qx, qy, qz, w, prm.attenuation);
    float3 d2 = pyroNoiseCurlGradient(pyroNoiseFractal(prm, 2), qx, qy, qz, w, prm.attenuation);
    float3 c;
    c.x = d2.y - d1.z;
    c.y = d0.z - d2.x;
    c.z = d1.x - d0.y;
    return c;
}

float pyroNoiseBlockSize(PyroNoiseParams prm)
{
    float voxel = pyroNoisePositive(prm.voxelSize);
    return prm.blockSize > voxel ? prm.blockSize : voxel;
}

uint pyroNoiseMix(uint h)
{
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return h;
}

int pyroNoiseCell(float v)
{
    float f = floor(v);
    if (!(f > -kPyroNoiseCellLimit)) {
        f = -kPyroNoiseCellLimit;
    }
    if (!(f < kPyroNoiseCellLimit)) {
        f = kPyroNoiseCellLimit;
    }
    return int(f);
}

float pyroNoiseCellValue(uint seed, int stream, int ix, int iy, int iz, int it)
{
    uint h = pyroNoiseMix(seed + uint(stream) * 0x9E3779B9u);
    h = pyroNoiseMix(h ^ uint(ix));
    h = pyroNoiseMix(h ^ uint(iy));
    h = pyroNoiseMix(h ^ uint(iz));
    h = pyroNoiseMix(h ^ uint(it));
    return float(h >> 8u) * kPyroNoiseHashScale * 2.0f - 1.0f;
}

float3 pyroNoiseBlock(PyroNoiseParams prm, float3 p, float time)
{
    float size = pyroNoiseBlockSize(prm);
    int ix = pyroNoiseCell(divideRounded(p.x, size));
    int iy = pyroNoiseCell(divideRounded(p.y, size));
    int iz = pyroNoiseCell(divideRounded(p.z, size));
    int it = pyroNoiseCell(divideRounded(time, pyroNoisePositive(prm.pulseLength)));
    float3 v;
    v.x = pyroNoiseCellValue(prm.seed, 0, ix, iy, iz, it);
    v.y = pyroNoiseCellValue(prm.seed, 1, ix, iy, iz, it);
    v.z = pyroNoiseCellValue(prm.seed, 2, ix, iy, iz, it);
    return v;
}

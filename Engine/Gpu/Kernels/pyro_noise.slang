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

// PyroNoiseSettings in PyroNoise.h, field for field (36 bytes).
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

float3 pyroNoiseCurl(PyroNoiseParams prm, float3 p, float time)
{
    float scale = pyroNoisePositive(prm.scale);
    float w = divideRounded(time, pyroNoisePositive(prm.pulseLength));
    float q[3];
    q[0] = divideRounded(p.x, scale);
    q[1] = divideRounded(p.y, scale);
    q[2] = divideRounded(p.z, scale);
    float d[3][3];
    for (int field = 0; field < 3; field++) {
        NoiseParams n = pyroNoiseFractal(prm, field);
        for (int axis = 0; axis < 3; axis++) {
            float hi[3] = { q[0], q[1], q[2] };
            float lo[3] = { q[0], q[1], q[2] };
            hi[axis] = hi[axis] + kPyroNoiseCurlStep;
            lo[axis] = lo[axis] - kPyroNoiseCurlStep;
            float a = pyroNoiseAt(n, hi[0], hi[1], hi[2], w);
            float b = pyroNoiseAt(n, lo[0], lo[1], lo[2], w);
            d[field][axis] = divideRounded(a - b, 2.0f * kPyroNoiseCurlStep);
        }
    }
    float3 c;
    c.x = d[2][1] - d[1][2];
    c.y = d[0][2] - d[2][0];
    c.z = d[1][0] - d[0][1];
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

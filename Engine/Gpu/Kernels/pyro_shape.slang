import exactdivide;
import pyro_noise;
import sparse_tiles;

// Disturbance, turbulence and shredding on one velocity component: the twin of
// Engine/Geo/Pyro/PyroShape.cpp's pyroApplyShape, which records one dispatch per axis and documents
// the forces. One thread per face of the axis's velocity lattice, writing only its own face.
// Shredding samples neighbouring faces of every component from shapeCopyX/Y/Z, copies taken before
// the first dispatch, so no thread reads a face another one writes. Divisions and roots go through
// exactdivide so they round as on the CPU.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kShapeThreads = 256u;
static const uint kShapeThresholdStep = 1u;
static const uint kShapeThresholdAbove = 2u;
static const int kShapeMaxBlockOctaves = 16;
static const uint kShapeOctaveSeedStride = 0x632BE5ABu;
static const float kShapeMinSpeed = 1e-6f;
static const float kShapeMinAmplitudeSum = 1e-6f;

// PyroShapeForce in PyroShape.cpp (88 bytes).
struct PyroShapeForce {
    PyroNoiseParams noise;
    uint active;
    float amount;
    uint useThreshold;
    uint thresholdMode;
    float thresholdLow;
    float thresholdInvSpan;
    float thresholdBackground;
    uint useControl;
    uint controlStep;
    float controlLow;
    float controlInvRange;
    // offset | (count << 16) into shapeRamps; count 0 is the linear remap.
    uint controlRamp;
    float controlBackground;
};

// PyroShapeParams in PyroShape.cpp (308 bytes), read from a storage buffer.
struct PyroShapeParams {
    float originX;
    float originY;
    float originZ;
    float voxelSize;
    float velocityVoxelSize;
    // The velocity voxel in scalar voxels.
    float latticeScale;
    float dt;
    float time;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    PyroShapeForce disturbance;
    PyroShapeForce turbulence;
    PyroShapeForce shredding;
};

// PyroShapePush in PyroShape.cpp.
struct PyroShapePush {
    uint scalarTiles;
    uint velocityTiles;
    uint groupsX;
    uint axis;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> shapeCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> shapeNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> shapeVelocityCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> shapeVelocityNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<PyroShapeParams> shapeParams;
[[vk::binding(5, 0)]] StructuredBuffer<float> shapeRamps;
[[vk::binding(6, 0)]] StructuredBuffer<float> shapeDisturbanceThreshold;
[[vk::binding(7, 0)]] StructuredBuffer<float> shapeDisturbanceControl;
[[vk::binding(8, 0)]] StructuredBuffer<float> shapeTurbulenceThreshold;
[[vk::binding(9, 0)]] StructuredBuffer<float> shapeTurbulenceControl;
[[vk::binding(10, 0)]] StructuredBuffer<float> shapeShreddingThreshold;
[[vk::binding(11, 0)]] StructuredBuffer<float> shapeShreddingControl;
[[vk::binding(12, 0)]] StructuredBuffer<float> shapeCopyX;
[[vk::binding(13, 0)]] StructuredBuffer<float> shapeCopyY;
[[vk::binding(14, 0)]] StructuredBuffer<float> shapeCopyZ;
[[vk::binding(15, 0)]] RWStructuredBuffer<float> shapeVelocity;
[[vk::push_constant]] ConstantBuffer<PyroShapePush> shapePush;

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp, as pyro_fields.slang's fieldsRemap.
float shapeRemap(float value, float low, float invRange, bool step, uint ramp)
{
    float t;
    if (step) {
        t = (value >= low) ? 1.0 : 0.0;
    } else {
        t = clamp((value - low) * invRange, 0.0, 1.0);
    }
    const uint n = ramp >> 16u;
    if (n == 0u)
        return t;
    const uint offset = ramp & 0xffffu;
    if (n == 1u)
        return shapeRamps[offset];
    const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
    const uint i0 = min(uint(floor(x)), n - 2u);
    const float f = x - float(i0);
    return shapeRamps[offset + i0] * (1.0 - f) + shapeRamps[offset + i0 + 1u] * f;
}

float shapeThreshold(uint mode, float value, float low, float invSpan)
{
    if (mode == kShapeThresholdAbove)
        return (value > low) ? 1.0 : 0.0;
    if (mode == kShapeThresholdStep)
        return (value >= low) ? 1.0 : 0.0;
    return clamp((value - low) * invSpan, 0.0, 1.0);
}

float shapeWeight(PyroShapeForce f, SparseTileLattice lattice, StructuredBuffer<float> threshold,
                  StructuredBuffer<float> control, float3 index)
{
    float w = 1.0;
    if (f.useThreshold != 0u) {
        const SparseTileChannel channel = { threshold, 1u, 0u, f.thresholdBackground };
        w = shapeThreshold(f.thresholdMode, sparseTileSample(lattice, channel, index, false), f.thresholdLow,
                           f.thresholdInvSpan);
    }
    if (f.useControl != 0u) {
        const SparseTileChannel channel = { control, 1u, 0u, f.controlBackground };
        const float c = sparseTileSample(lattice, channel, index, false);
        w = w * shapeRemap(c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }
    return w;
}

// blockLayers in PyroShape.cpp.
float3 shapeBlockLayers(PyroNoiseParams prm, float3 p, float time)
{
    PyroNoiseParams layer = prm;
    const int octaves = clamp(prm.octaves, 1, kShapeMaxBlockOctaves);
    float3 sum = float3(0.0, 0.0, 0.0);
    float total = 0.0;
    float amplitude = 1.0;
    for (int o = 0; o < octaves; ++o) {
        if ((o > 0) && !(layer.blockSize >= pyroNoisePositive(layer.voxelSize)))
            break;
        layer.seed = prm.seed + uint(o) * kShapeOctaveSeedStride;
        const float3 b = pyroNoiseBlock(layer, p, time);
        sum.x = sum.x + b.x * amplitude;
        sum.y = sum.y + b.y * amplitude;
        sum.z = sum.z + b.z * amplitude;
        total = total + amplitude;
        amplitude = amplitude * prm.roughness;
        layer.blockSize = divideRounded(layer.blockSize, prm.lacunarity);
    }
    if (total > kShapeMinAmplitudeSum) {
        sum.x = divideRounded(sum.x, total);
        sum.y = divideRounded(sum.y, total);
        sum.z = divideRounded(sum.z, total);
    }
    return sum;
}

float3 shapeVelocityAt(PyroShapeParams prm, float3 world)
{
    const SparseTileGeometry g = { prm.originX, prm.originY, prm.originZ, prm.voxelSize, prm.velocityVoxelSize };
    const SparseTileLattice velocity = { shapeVelocityCoords, shapeVelocityNeighbours, shapePush.velocityTiles };
    return sparseTileSampleVelocity(g, velocity, shapeCopyX, shapeCopyY, shapeCopyZ,
                                    float3(prm.backgroundX, prm.backgroundY, prm.backgroundZ), world, false);
}

// stretchFactor in PyroShape.cpp.
float shapeStretch(PyroShapeParams prm, PyroShapeForce f, float w, float m, float3 x)
{
    const float3 u = shapeVelocityAt(prm, x);
    const float s = sqrtRounded(u.x * u.x + u.y * u.y + u.z * u.z);
    if (!(s > kShapeMinSpeed))
        return 0.0;
    const float inv = divideRounded(1.0, s);
    const float dx = u.x * inv;
    const float dy = u.y * inv;
    const float dz = u.z * inv;
    const float h = prm.velocityVoxelSize;
    const float3 up = shapeVelocityAt(prm, float3(x.x + dx * h, x.y + dy * h, x.z + dz * h));
    const float3 um = shapeVelocityAt(prm, float3(x.x - dx * h, x.y - dy * h, x.z - dz * h));
    const float along = dx * (up.x - um.x) + dy * (up.y - um.y) + dz * (up.z - um.z);
    const float e = divideRounded(along, 2.0 * h);
    return clamp(f.amount * w * m * abs(e) * prm.dt, -1.0, 1.0);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = (gid.y * shapePush.groupsX + gid.x) * kShapeThreads + lid.x;
    if (voxel >= shapePush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint axis = shapePush.axis;
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(shapeVelocityCoords[slot * 3u], shapeVelocityCoords[slot * 3u + 1u],
                           shapeVelocityCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const float s = prm.latticeScale;
    float3 index = (float3(ijk) + 0.5) * s - 0.5;
    index[axis] -= 0.5 * s;
    float3 q = float3(ijk);
    q[axis] = q[axis] - 0.5;
    const float3 x = float3((prm.originX - 0.5 * prm.voxelSize) + (q.x + 0.5) * prm.velocityVoxelSize,
                            (prm.originY - 0.5 * prm.voxelSize) + (q.y + 0.5) * prm.velocityVoxelSize,
                            (prm.originZ - 0.5 * prm.voxelSize) + (q.z + 0.5) * prm.velocityVoxelSize);
    const float time = prm.time;
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };

    const float v = shapeVelocity[voxel];
    float accel = 0.0;
    float stretch = 0.0;
    if (prm.disturbance.active != 0u) {
        const PyroShapeForce f = prm.disturbance;
        const float w = shapeWeight(f, lattice, shapeDisturbanceThreshold, shapeDisturbanceControl, index);
        if (w != 0.0) {
            float3 n;
            if (f.noise.mode == kPyroNoiseModeBlock)
                n = shapeBlockLayers(f.noise, x, time);
            else
                n = pyroNoiseVector(f.noise, x, time);
            accel = accel + f.amount * w * n[axis];
        }
    }
    if (prm.turbulence.active != 0u) {
        const PyroShapeForce f = prm.turbulence;
        const float w = shapeWeight(f, lattice, shapeTurbulenceThreshold, shapeTurbulenceControl, index);
        if (w != 0.0) {
            const float3 c = pyroNoiseCurl(f.noise, x, time);
            accel = accel + f.amount * w * c[axis];
        }
    }
    if (prm.shredding.active != 0u) {
        const PyroShapeForce f = prm.shredding;
        const float w = shapeWeight(f, lattice, shapeShreddingThreshold, shapeShreddingControl, index);
        if (w != 0.0) {
            float m;
            if (f.noise.mode == kPyroNoiseModeBlock)
                m = shapeBlockLayers(f.noise, x, time).x;
            else
                m = pyroNoiseScalar(f.noise, x, time);
            if (m != 0.0)
                stretch = v * shapeStretch(prm, f, w, m, x);
        }
    }
    float out = v;
    if (accel != 0.0)
        out = out + accel * prm.dt;
    if (stretch != 0.0)
        out = out + stretch;
    shapeVelocity[voxel] = out;
}

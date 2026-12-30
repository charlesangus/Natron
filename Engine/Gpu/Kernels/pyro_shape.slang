import exactdivide;
import pyro_noise;
import sparse_tiles;

// Disturbance, turbulence and shredding on one velocity component: the twin of
// Engine/Geo/Pyro/PyroShape.cpp, which records one dispatch per axis and documents the forces. One
// thread per face of the axis's velocity lattice, writing only its own face. Rotation and shredding
// sample every velocity component at the face from shapeCopyX/Y/Z, copies taken before the first
// dispatch, so no thread reads a face another one writes. pyro_shape_shift writes the shifted
// temperature shredding may take its gradient from, one thread per scalar voxel, reading the
// velocity itself through shapeCopyX/Y/Z and writing shapeGuide. Divisions and roots go through
// exactdivide so they round as on the CPU.
//
// The helpers here never return early: lavapipe miscompiles early returns inside inlined functions.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kShapeThreads = 256u;
static const uint kShapeThresholdStep = 1u;
static const uint kShapeThresholdAbove = 2u;
static const int kShapeMaxBlockOctaves = 16;
static const uint kShapeOctaveSeedStride = 0x632BE5ABu;
static const float kShapeMinGradient = 1e-6f;
static const float kShapeMinAmplitudeSum = 1e-6f;
static const float kShapeMinSpeed = 1e-6f;

// PyroShapeForce in PyroShape.cpp (112 bytes).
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
    uint rotational;
    float squash;
    float stretch;
    float clipGradient;
    // Scalar voxels per unit of velocity the temperature is shifted back by.
    float shift;
};

// PyroShapeParams in PyroShape.cpp (380 bytes), read from a storage buffer.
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
[[vk::binding(16, 0)]] RWStructuredBuffer<float> shapeGuide;
// The temperature shredding takes its gradient from: shapeShreddingThreshold or its shifted copy.
[[vk::binding(17, 0)]] StructuredBuffer<float> shapeShredGradientSource;
[[vk::push_constant]] ConstantBuffer<PyroShapePush> shapePush;

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp.
float shapeRemap(float value, float low, float invRange, bool step, uint ramp)
{
    float t;
    if (step) {
        t = (value >= low) ? 1.0 : 0.0;
    } else {
        t = clamp((value - low) * invRange, 0.0, 1.0);
    }
    const uint n = ramp >> 16u;
    const uint offset = ramp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = shapeRamps[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = shapeRamps[offset + i0] * (1.0 - f) + shapeRamps[offset + i0 + 1u] * f;
    }
    return r;
}

float shapeThreshold(uint mode, float value, float low, float invSpan)
{
    float w = clamp((value - low) * invSpan, 0.0, 1.0);
    if (mode == kShapeThresholdAbove)
        w = (value > low) ? 1.0 : 0.0;
    else if (mode == kShapeThresholdStep)
        w = (value >= low) ? 1.0 : 0.0;
    return w;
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

// SparseTileField::sampleVelocityIndex at velocity index position q.
float3 shapeVelocityAt(PyroShapeParams prm, float3 q)
{
    const SparseTileLattice velocity = { shapeVelocityCoords, shapeVelocityNeighbours, shapePush.velocityTiles };
    const SparseTileChannel cx = { shapeCopyX, 1u, 0u, prm.backgroundX };
    const SparseTileChannel cy = { shapeCopyY, 1u, 0u, prm.backgroundY };
    const SparseTileChannel cz = { shapeCopyZ, 1u, 0u, prm.backgroundZ };
    return float3(sparseTileSample(velocity, cx, float3(q.x + 0.5, q.y, q.z), false),
                  sparseTileSample(velocity, cy, float3(q.x, q.y + 0.5, q.z), false),
                  sparseTileSample(velocity, cz, float3(q.x, q.y, q.z + 0.5), false));
}

float shapeHalfDifference(SparseTileLattice lattice, SparseTileChannel channel, float3 index, float3 step)
{
    return 0.5 * (sparseTileSample(lattice, channel, index + step, false) -
                  sparseTileSample(lattice, channel, index - step, false));
}

// shreddingFactor in PyroShape.cpp: f * c.
float shapeShredFactor(PyroShapeForce f, SparseTileLattice lattice, float3 index)
{
    const SparseTileChannel channel = { shapeShreddingThreshold, 1u, 0u, f.thresholdBackground };
    const float temperature = sparseTileSample(lattice, channel, index, false);
    float s = clamp((temperature - f.thresholdLow) * f.thresholdInvSpan, -1.0, 1.0);
    if (f.thresholdMode == kShapeThresholdStep)
        s = (temperature > f.thresholdLow) ? 1.0 : ((temperature < f.thresholdLow) ? -1.0 : 0.0);
    const float factor = (s < 0.0) ? -s * f.stretch : -s * f.squash;
    float w = 1.0;
    if (f.useControl != 0u) {
        const SparseTileChannel control = { shapeShreddingControl, 1u, 0u, f.controlBackground };
        const float c = sparseTileSample(lattice, control, index, false);
        w = shapeRemap(c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }
    return factor * w;
}

// In field units per world unit.
float3 shapeShredGradient(PyroShapeParams prm, SparseTileLattice lattice, float3 index)
{
    const SparseTileChannel channel = { shapeShredGradientSource, 1u, 0u, prm.shredding.thresholdBackground };
    // Unrolled: lavapipe crashes on variable-index fills inside loops.
    return float3(divideRounded(shapeHalfDifference(lattice, channel, index, float3(1.0, 0.0, 0.0)), prm.voxelSize),
                  divideRounded(shapeHalfDifference(lattice, channel, index, float3(0.0, 1.0, 0.0)), prm.voxelSize),
                  divideRounded(shapeHalfDifference(lattice, channel, index, float3(0.0, 0.0, 1.0)), prm.voxelSize));
}

// FaceShaper::shredding in PyroShape.cpp; shredding is only active with its temperature field bound.
float shapeShred(PyroShapeParams prm, SparseTileLattice lattice, uint axis, float3 index, float3 velocityIndex)
{
    const PyroShapeForce f = prm.shredding;
    const float factor = shapeShredFactor(f, lattice, index);
    float change = 0.0;
    if (factor != 0.0) {
        const float3 g = shapeShredGradient(prm, lattice, index);
        const float len = sqrtRounded(g.x * g.x + g.y * g.y + g.z * g.z);
        if (len > kShapeMinGradient) {
            const float k = clamp(f.amount * factor * min(len, f.clipGradient) * prm.dt, -1.0, 1.0);
            if (k != 0.0) {
                const float inv = divideRounded(1.0, len);
                const float3 n = float3(g.x * inv, g.y * inv, g.z * inv);
                const float3 u = shapeVelocityAt(prm, velocityIndex);
                const float un = u.x * n.x + u.y * n.y + u.z * n.z;
                change = k * un * n[axis];
            }
        }
    }
    return change;
}

float shapeShredMask(PyroShapeParams prm, SparseTileLattice lattice, float3 index)
{
    const float factor = shapeShredFactor(prm.shredding, lattice, index);
    const float3 g = shapeShredGradient(prm, lattice, index);
    const float len = sqrtRounded(g.x * g.x + g.y * g.y + g.z * g.z);
    float mask = 0.0;
    if (len > kShapeMinGradient)
        mask = factor;
    return mask;
}

// FaceShaper::disturbance in PyroShape.cpp.
float shapeDisturb(PyroShapeParams prm, SparseTileLattice lattice, uint axis, float3 index, float3 x, float time)
{
    const PyroShapeForce f = prm.disturbance;
    const float w = shapeWeight(f, lattice, shapeDisturbanceThreshold, shapeDisturbanceControl, index);
    float accel = 0.0;
    if (w != 0.0) {
        float3 n;
        if (f.noise.mode == kPyroNoiseModeBlock)
            n = shapeBlockLayers(f.noise, x, time);
        else
            n = pyroNoiseVector(f.noise, x, time);
        accel = f.amount * w * n[axis];
    }
    return accel;
}

// FaceShaper::rotation in PyroShape.cpp: the new face value.
float shapeRotate(PyroShapeParams prm, SparseTileLattice lattice, uint axis, float3 index, float3 velocityIndex, float3 x,
                  float time, float v)
{
    const PyroShapeForce f = prm.disturbance;
    const float w = shapeWeight(f, lattice, shapeDisturbanceThreshold, shapeDisturbanceControl, index);
    float out = v;
    if (w != 0.0) {
        const float3 u = shapeVelocityAt(prm, velocityIndex);
        const float speed = sqrtRounded(u.x * u.x + u.y * u.y + u.z * u.z);
        if (speed > kShapeMinSpeed) {
            float3 n;
            if (f.noise.mode == kPyroNoiseModeBlock)
                n = shapeBlockLayers(f.noise, x, time);
            else
                n = pyroNoiseVector(f.noise, x, time);
            const float a = f.amount * w * prm.dt;
            const float3 r = float3(u.x + a * n.x, u.y + a * n.y, u.z + a * n.z);
            const float len = sqrtRounded(r.x * r.x + r.y * r.y + r.z * r.z);
            if (len > kShapeMinSpeed) {
                const float inv = divideRounded(1.0, len);
                out = speed * (r[axis] * inv);
            }
        }
    }
    return out;
}

// FaceShaper::turbulence in PyroShape.cpp.
float shapeTurbulence(PyroShapeParams prm, SparseTileLattice lattice, uint axis, float3 index, float3 x, float time)
{
    const PyroShapeForce f = prm.turbulence;
    const float w = shapeWeight(f, lattice, shapeTurbulenceThreshold, shapeTurbulenceControl, index);
    float accel = 0.0;
    if (w != 0.0) {
        const float3 c = pyroNoiseCurl(f.noise, x, time);
        accel = f.amount * w * c[axis];
    }
    return accel;
}

struct ShapeFace {
    float3 index;
    float3 velocity;
    float3 x;
};

ShapeFace shapeFaceOf(PyroShapeParams prm, uint voxel, uint axis)
{
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(shapeVelocityCoords[slot * 3u], shapeVelocityCoords[slot * 3u + 1u],
                           shapeVelocityCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const float s = prm.latticeScale;
    ShapeFace face;
    face.index = (float3(ijk) + 0.5) * s - 0.5;
    face.index[axis] -= 0.5 * s;
    float3 q = float3(ijk);
    q[axis] = q[axis] - 0.5;
    face.velocity = q;
    face.x = float3((prm.originX - 0.5 * prm.voxelSize) + (q.x + 0.5) * prm.velocityVoxelSize,
                    (prm.originY - 0.5 * prm.voxelSize) + (q.y + 0.5) * prm.velocityVoxelSize,
                    (prm.originZ - 0.5 * prm.voxelSize) + (q.z + 0.5) * prm.velocityVoxelSize);
    return face;
}

// FaceShaper::finish in PyroShape.cpp.
float shapeFinish(float v, float accel, float shred, float dt)
{
    float out = v;
    if (accel != 0.0)
        out = out + accel * dt;
    if (shred != 0.0)
        out = out + shred;
    return out;
}

uint shapeThreadIndex(uint3 gid, uint3 lid)
{
    return (gid.y * shapePush.groupsX + gid.x) * kShapeThreads + lid.x;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_disturb(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint axis = shapePush.axis;
    const ShapeFace face = shapeFaceOf(prm, voxel, axis);
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };
    const float v = shapeVelocity[voxel];
    float out = v;
    if ((prm.disturbance.active != 0u) && (prm.disturbance.rotational != 0u)) {
        out = shapeRotate(prm, lattice, axis, face.index, face.velocity, face.x, prm.time, v);
    } else {
        float accel = 0.0;
        if (prm.disturbance.active != 0u)
            accel = accel + shapeDisturb(prm, lattice, axis, face.index, face.x, prm.time);
        out = shapeFinish(v, accel, 0.0, prm.dt);
    }
    shapeVelocity[voxel] = out;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_turbulence(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint axis = shapePush.axis;
    const ShapeFace face = shapeFaceOf(prm, voxel, axis);
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };
    float accel = 0.0;
    if (prm.turbulence.active != 0u)
        accel = accel + shapeTurbulence(prm, lattice, axis, face.index, face.x, prm.time);
    shapeVelocity[voxel] = shapeFinish(shapeVelocity[voxel], accel, 0.0, prm.dt);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_shred(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint axis = shapePush.axis;
    const ShapeFace face = shapeFaceOf(prm, voxel, axis);
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };
    float shred = 0.0;
    if (prm.shredding.active != 0u)
        shred = shapeShred(prm, lattice, axis, face.index, face.velocity);
    shapeVelocity[voxel] = shapeFinish(shapeVelocity[voxel], 0.0, shred, prm.dt);
}

// shiftedTemperature in PyroShape.cpp.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_shift(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.scalarTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(shapeCoords[slot * 3u], shapeCoords[slot * 3u + 1u], shapeCoords[slot * 3u + 2u]);
    const float3 index = float3(tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u)));
    const float3 q = float3(divideRounded(index.x + 0.5, prm.latticeScale) - 0.5,
                            divideRounded(index.y + 0.5, prm.latticeScale) - 0.5,
                            divideRounded(index.z + 0.5, prm.latticeScale) - 0.5);
    const float3 u = shapeVelocityAt(prm, q);
    const float shift = prm.shredding.shift;
    const float3 back = float3(index.x - u.x * shift, index.y - u.y * shift, index.z - u.z * shift);
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };
    const SparseTileChannel channel = { shapeShreddingThreshold, 1u, 0u, prm.shredding.thresholdBackground };
    shapeGuide[voxel] = sparseTileSample(lattice, channel, back, false);
}

// guideMask in PyroShape.cpp.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_shape_guide(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.scalarTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(shapeCoords[slot * 3u], shapeCoords[slot * 3u + 1u], shapeCoords[slot * 3u + 2u]);
    const float3 index = float3(tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u)));
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };
    float mask = 0.0;
    if (prm.disturbance.active != 0u)
        mask = shapeWeight(prm.disturbance, lattice, shapeDisturbanceThreshold, shapeDisturbanceControl, index);
    else if (prm.turbulence.active != 0u)
        mask = shapeWeight(prm.turbulence, lattice, shapeTurbulenceThreshold, shapeTurbulenceControl, index);
    else if (prm.shredding.active != 0u)
        mask = shapeShredMask(prm, lattice, index);
    shapeGuide[voxel] = mask;
}

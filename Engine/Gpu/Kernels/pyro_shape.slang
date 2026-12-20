import exactdivide;
import pyro_noise;
import sparse_tiles;

// Disturbance, turbulence and shredding on one velocity component: the twin of
// Engine/Geo/Pyro/PyroShape.cpp, which records one dispatch per axis and documents the forces.
// pyro_shape_apply runs every active force, as pyroApplyShape; pyro_shape_disturb,
// pyro_shape_turbulence and pyro_shape_shred run one force each, as the passes. One thread per face
// of the axis's velocity lattice, writing only its own face. Shredding samples every velocity
// component at the face from shapeCopyX/Y/Z, copies taken before the first dispatch, so no thread
// reads a face another one writes. pyro_shape_guide writes the mask of the one active force at each
// scalar voxel centre to shapeGuide. Divisions and roots go through exactdivide so they round as on
// the CPU.
//
// Every entry shares one binding layout. The helpers here never return early: lavapipe miscompiles
// early returns inside inlined functions.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kShapeThreads = 256u;
static const uint kShapeThresholdStep = 1u;
static const uint kShapeThresholdAbove = 2u;
static const int kShapeMaxBlockOctaves = 16;
static const uint kShapeOctaveSeedStride = 0x632BE5ABu;
static const float kShapeMinGradient = 1e-6f;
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
[[vk::binding(16, 0)]] RWStructuredBuffer<float> shapeGuide;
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

float3 shapeVelocityAt(PyroShapeParams prm, float3 world)
{
    const SparseTileGeometry g = { prm.originX, prm.originY, prm.originZ, prm.voxelSize, prm.velocityVoxelSize };
    const SparseTileLattice velocity = { shapeVelocityCoords, shapeVelocityNeighbours, shapePush.velocityTiles };
    return sparseTileSampleVelocity(g, velocity, shapeCopyX, shapeCopyY, shapeCopyZ,
                                    float3(prm.backgroundX, prm.backgroundY, prm.backgroundZ), world, false);
}

float shapeHalfDifference(SparseTileLattice lattice, SparseTileChannel channel, float3 index, float3 step)
{
    return 0.5 * (sparseTileSample(lattice, channel, index + step, false) -
                  sparseTileSample(lattice, channel, index - step, false));
}

// The shredding threshold and control weights at scalar index position index: factor is f, 1 - 2t.
struct ShapeShredWeights {
    float factor;
    float control;
};

ShapeShredWeights shapeShredWeights(PyroShapeForce f, SparseTileLattice lattice, float3 index)
{
    const SparseTileChannel channel = { shapeShreddingThreshold, 1u, 0u, f.thresholdBackground };
    const float t = shapeThreshold(f.thresholdMode, sparseTileSample(lattice, channel, index, false), f.thresholdLow,
                                   f.thresholdInvSpan);
    ShapeShredWeights weights;
    weights.factor = 1.0 - 2.0 * t;
    weights.control = 1.0;
    if (f.useControl != 0u) {
        const SparseTileChannel control = { shapeShreddingControl, 1u, 0u, f.controlBackground };
        const float c = sparseTileSample(lattice, control, index, false);
        weights.control = shapeRemap(c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }
    return weights;
}

// The central-difference gradient of the shredding threshold field at index.
float3 shapeShredGradient(PyroShapeForce f, SparseTileLattice lattice, float3 index)
{
    const SparseTileChannel channel = { shapeShreddingThreshold, 1u, 0u, f.thresholdBackground };
    // Unrolled: lavapipe crashes on variable-index fills inside loops.
    return float3(shapeHalfDifference(lattice, channel, index, float3(1.0, 0.0, 0.0)),
                  shapeHalfDifference(lattice, channel, index, float3(0.0, 1.0, 0.0)),
                  shapeHalfDifference(lattice, channel, index, float3(0.0, 0.0, 1.0)));
}

// FaceShaper::shredding in PyroShape.cpp; shredding is only active with its threshold field bound.
float shapeShred(PyroShapeParams prm, SparseTileLattice lattice, uint axis, float3 index, float3 x, float time)
{
    const PyroShapeForce f = prm.shredding;
    const ShapeShredWeights weights = shapeShredWeights(f, lattice, index);
    float change = 0.0;
    if ((weights.factor != 0.0) && (weights.control != 0.0)) {
        float m;
        if (f.noise.mode == kPyroNoiseModeBlock)
            m = shapeBlockLayers(f.noise, x, time).x;
        else
            m = pyroNoiseScalar(f.noise, x, time);
        const float k = clamp(f.amount * weights.factor * (1.0 + m) * weights.control * prm.dt, -1.0, 1.0);
        if (k != 0.0) {
            const float3 g = shapeShredGradient(f, lattice, index);
            const float len = sqrtRounded(g.x * g.x + g.y * g.y + g.z * g.z);
            if (len > kShapeMinGradient) {
                const float inv = divideRounded(1.0, len);
                const float3 n = float3(g.x * inv, g.y * inv, g.z * inv);
                const float3 u = shapeVelocityAt(prm, x);
                const float un = u.x * n.x + u.y * n.y + u.z * n.z;
                change = k * un * n[axis];
            }
        }
    }
    return change;
}

// The mask shredding applies at index: f * c, 0 where the threshold field has no gradient.
float shapeShredMask(PyroShapeParams prm, SparseTileLattice lattice, float3 index)
{
    const PyroShapeForce f = prm.shredding;
    const ShapeShredWeights weights = shapeShredWeights(f, lattice, index);
    const float3 g = shapeShredGradient(f, lattice, index);
    const float len = sqrtRounded(g.x * g.x + g.y * g.y + g.z * g.z);
    float mask = 0.0;
    if (len > kShapeMinGradient)
        mask = weights.factor * weights.control;
    return mask;
}

// FaceShaper::disturbance in PyroShape.cpp: amount * weight * n_axis, 0 where the weight is.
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

// The face a velocity thread updates: its scalar index position and world position.
struct ShapeFace {
    float3 index;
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
void pyro_shape_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = shapeThreadIndex(gid, lid);
    if (voxel >= shapePush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroShapeParams prm = shapeParams[0];
    const uint axis = shapePush.axis;
    const ShapeFace face = shapeFaceOf(prm, voxel, axis);
    const SparseTileLattice lattice = { shapeCoords, shapeNeighbours, shapePush.scalarTiles };

    float accel = 0.0;
    float shred = 0.0;
    if (prm.disturbance.active != 0u)
        accel = accel + shapeDisturb(prm, lattice, axis, face.index, face.x, prm.time);
    if (prm.turbulence.active != 0u)
        accel = accel + shapeTurbulence(prm, lattice, axis, face.index, face.x, prm.time);
    if (prm.shredding.active != 0u)
        shred = shapeShred(prm, lattice, axis, face.index, face.x, prm.time);
    shapeVelocity[voxel] = shapeFinish(shapeVelocity[voxel], accel, shred, prm.dt);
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
    float accel = 0.0;
    if (prm.disturbance.active != 0u)
        accel = accel + shapeDisturb(prm, lattice, axis, face.index, face.x, prm.time);
    shapeVelocity[voxel] = shapeFinish(shapeVelocity[voxel], accel, 0.0, prm.dt);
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
        shred = shapeShred(prm, lattice, axis, face.index, face.x, prm.time);
    shapeVelocity[voxel] = shapeFinish(shapeVelocity[voxel], 0.0, shred, prm.dt);
}

// guideMask in PyroShape.cpp, for whichever single force is active; 0 when none is. One thread per
// scalar voxel.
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

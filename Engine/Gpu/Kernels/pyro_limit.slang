import exactdivide;
import sparse_tiles;

// The speed limit: the twin of Engine/Geo/Pyro/PyroLimit.cpp, which documents it and records
// pyro_limit_factor, a compute barrier, then pyro_limit_apply once per axis. The factor pass reads
// every velocity component and writes one factor per velocity voxel; the apply pass reads only the
// factors, so each axis can scale its component in place. Divisions and roots go through exactdivide
// so they round as on the CPU.
//
// The helpers here never return early: lavapipe miscompiles early returns inside inlined functions.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kLimitThreads = 256u;

// PyroLimitParams in PyroLimit.cpp (64 bytes), read from a storage buffer.
struct PyroLimitParams {
    float maxSpeed;
    float knee;
    float range;
    uint soft;
    float latticeScale;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    uint useControl;
    uint controlStep;
    float controlLow;
    float controlInvRange;
    uint controlRamp;
    float controlBackground;
    uint pad0;
    uint pad1;
};

// PyroLimitPush in PyroLimit.cpp.
struct PyroLimitPush {
    uint scalarTiles;
    uint velocityTiles;
    uint groupsX;
    uint axis;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> limitVelocityCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> limitVelocityNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> limitCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> limitNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<PyroLimitParams> limitParams;
[[vk::binding(5, 0)]] StructuredBuffer<float> limitRamp;
[[vk::binding(6, 0)]] StructuredBuffer<float> limitControl;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> limitVelocityX;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> limitVelocityY;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> limitVelocityZ;
[[vk::binding(10, 0)]] RWStructuredBuffer<float> limitFactors;
[[vk::push_constant]] ConstantBuffer<PyroLimitPush> limitPush;

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp.
float limitRemap(PyroLimitParams prm, float value)
{
    float t;
    if (prm.controlStep != 0u) {
        t = (value >= prm.controlLow) ? 1.0 : 0.0;
    } else {
        t = clamp((value - prm.controlLow) * prm.controlInvRange, 0.0, 1.0);
    }
    const uint n = prm.controlRamp >> 16u;
    const uint offset = prm.controlRamp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = limitRamp[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = limitRamp[offset + i0] * (1.0 - f) + limitRamp[offset + i0 + 1u] * f;
    }
    return r;
}

// velocityAt in PyroLimit.cpp: q lies within one tile of tile, the tile in slot.
int limitAt(int slot, int3 tile, int3 q)
{
    const int3 d = sparseTileOfVoxel(q) - tile;
    const int n = limitVelocityNeighbours[uint(slot) * kSparseTileNeighbourCount + uint(sparseTileNeighbourIndex(d.x, d.y, d.z))];
    int at = -1;
    if (n >= 0)
        at = n * int(kSparseTileVoxels)
            + sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask);
    return at;
}

float limitVelocity(PyroLimitParams prm, uint axis, int at)
{
    float r;
    if (axis == 0u) {
        r = prm.backgroundX;
        if (at >= 0)
            r = limitVelocityX[uint(at)];
    } else if (axis == 1u) {
        r = prm.backgroundY;
        if (at >= 0)
            r = limitVelocityY[uint(at)];
    } else {
        r = prm.backgroundZ;
        if (at >= 0)
            r = limitVelocityZ[uint(at)];
    }
    return r;
}

int3 limitUnit(uint axis)
{
    return int3(axis == 0u ? 1 : 0, axis == 1u ? 1 : 0, axis == 2u ? 1 : 0);
}

struct LimitVoxel {
    int slot;
    int3 tile;
    int3 ijk;
};

LimitVoxel limitVoxelOf(uint voxel)
{
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    LimitVoxel v;
    v.slot = int(slot);
    v.tile = int3(limitVelocityCoords[slot * 3u], limitVelocityCoords[slot * 3u + 1u], limitVelocityCoords[slot * 3u + 2u]);
    v.ijk = v.tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    return v;
}

// limitFactor in PyroLimit.cpp.
float limitFactor(PyroLimitParams prm, float3 scaled, float3 fixed)
{
    const float3 c = float3(scaled.x + fixed.x, scaled.y + fixed.y, scaled.z + fixed.z);
    float speed2 = c.x * c.x;
    speed2 = speed2 + c.y * c.y;
    speed2 = speed2 + c.z * c.z;
    const float speed = sqrtRounded(speed2);
    bool limited = false;
    float target = speed;
    if (prm.soft != 0u) {
        if (speed > prm.knee) {
            const float over = speed - prm.knee;
            target = prm.knee + prm.range * divideRounded(over, prm.range + over);
            limited = true;
        }
    } else if (speed > prm.maxSpeed) {
        target = prm.maxSpeed;
        limited = true;
    }
    float fixed2 = fixed.x * fixed.x;
    fixed2 = fixed2 + fixed.y * fixed.y;
    fixed2 = fixed2 + fixed.z * fixed.z;
    float f = 1.0;
    if (limited) {
        if (fixed2 == 0.0) {
            f = divideRounded(target, speed);
        } else {
            const float room = target * target - fixed2;
            f = 0.0;
            if (room > 0.0) {
                float cross = scaled.x * fixed.x;
                cross = cross + scaled.y * fixed.y;
                cross = cross + scaled.z * fixed.z;
                float scaled2 = scaled.x * scaled.x;
                scaled2 = scaled2 + scaled.y * scaled.y;
                scaled2 = scaled2 + scaled.z * scaled.z;
                const float root = cross + sqrtRounded(cross * cross + scaled2 * room);
                if (root > 0.0)
                    f = min(divideRounded(room, root), 1.0);
            }
        }
    }
    return f;
}

// One axis of a centre's speed bound in limitFactor's split: x from the faces the step scales, y
// from a background face.
float2 limitAxisBound(PyroLimitParams prm, uint axis, uint voxel, LimitVoxel v)
{
    const int hi = limitAt(v.slot, v.tile, v.ijk + limitUnit(axis));
    const float lower = abs(limitVelocity(prm, axis, int(voxel)));
    const float upper = abs(limitVelocity(prm, axis, hi));
    float2 r = float2(0.5 * (lower + upper), 0.0);
    if (hi < 0)
        r = float2(0.5 * lower, 0.5 * upper);
    return r;
}

uint limitThreadIndex(uint3 gid, uint3 lid)
{
    return (gid.y * limitPush.groupsX + gid.x) * kLimitThreads + lid.x;
}

// The factor loop of pyroApplySpeedLimit in PyroLimit.cpp.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_limit_factor(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = limitThreadIndex(gid, lid);
    if (voxel >= limitPush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroLimitParams prm = limitParams[0];
    const LimitVoxel v = limitVoxelOf(voxel);
    const float2 bx = limitAxisBound(prm, 0u, voxel, v);
    const float2 by = limitAxisBound(prm, 1u, voxel, v);
    const float2 bz = limitAxisBound(prm, 2u, voxel, v);
    float f = limitFactor(prm, float3(bx.x, by.x, bz.x), float3(bx.y, by.y, bz.y));
    if (prm.useControl != 0u) {
        const SparseTileLattice lattice = { limitCoords, limitNeighbours, limitPush.scalarTiles };
        const SparseTileChannel channel = { limitControl, 1u, 0u, prm.controlBackground };
        const float3 index = (float3(v.ijk) + 0.5) * prm.latticeScale - 0.5;
        const float w = limitRemap(prm, sparseTileSample(lattice, channel, index, false));
        f = 1.0 - w * (1.0 - f);
    }
    limitFactors[voxel] = f;
}

// The apply loop of pyroApplySpeedLimit in PyroLimit.cpp, on the face of limitPush.axis.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_limit_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = limitThreadIndex(gid, lid);
    if (voxel >= limitPush.velocityTiles * kSparseTileVoxels)
        return;
    const LimitVoxel v = limitVoxelOf(voxel);
    const uint axis = limitPush.axis;
    float g = limitFactors[voxel];
    const int below = limitAt(v.slot, v.tile, v.ijk - limitUnit(axis));
    if (below >= 0)
        g = min(g, limitFactors[uint(below)]);
    if (g < 1.0) {
        if (axis == 0u)
            limitVelocityX[voxel] = limitVelocityX[voxel] * g;
        else if (axis == 1u)
            limitVelocityY[voxel] = limitVelocityY[voxel] * g;
        else
            limitVelocityZ[voxel] = limitVelocityZ[voxel] * g;
    }
}

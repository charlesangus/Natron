import exactdivide;
import sparse_tiles;

// Vortex confinement: the twin of Engine/Geo/Pyro/PyroVortex.cpp, which documents the force and
// records pyro_vortex_curl, a compute barrier, then pyro_vortex_force once per axis. The curl pass
// writes k * w and |w| per velocity voxel into four planes; the force pass reads only those, so each
// axis can update its velocity component in place. Divisions and roots go through exactdivide so
// they round as on the CPU.
//
// The helpers here never return early: lavapipe miscompiles early returns inside inlined functions.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kVortexThreads = 256u;
static const float kVortexMinGradient = 1e-6f;

// PyroVortexParams in PyroVortex.cpp (64 bytes), read from a storage buffer.
struct PyroVortexParams {
    float scale;
    float invTwoH;
    float dt;
    float latticeScale;
    float invLatticeScale;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    uint force;
    uint useControl;
    uint controlStep;
    float controlLow;
    float controlInvRange;
    uint controlRamp;
    float controlBackground;
    uint pad;
};

// PyroVortexPush in PyroVortex.cpp.
struct PyroVortexPush {
    uint scalarTiles;
    uint velocityTiles;
    uint groupsX;
    uint axis;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> vortexVelocityCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> vortexVelocityNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> vortexCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> vortexNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<PyroVortexParams> vortexParams;
[[vk::binding(5, 0)]] StructuredBuffer<float> vortexRamp;
[[vk::binding(6, 0)]] StructuredBuffer<float> vortexControl;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> vortexVelocityX;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> vortexVelocityY;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> vortexVelocityZ;
[[vk::binding(10, 0)]] RWStructuredBuffer<float> vortexCurlX;
[[vk::binding(11, 0)]] RWStructuredBuffer<float> vortexCurlY;
[[vk::binding(12, 0)]] RWStructuredBuffer<float> vortexCurlZ;
[[vk::binding(13, 0)]] RWStructuredBuffer<float> vortexCurlMagnitude;
[[vk::binding(14, 0)]] RWStructuredBuffer<float> vortexGuide;
[[vk::push_constant]] ConstantBuffer<PyroVortexPush> vortexPush;

// pyroRemapLinear and pyroRampAt in PyroControlField.cpp.
float vortexRemap(PyroVortexParams prm, float value)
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
        r = vortexRamp[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = vortexRamp[offset + i0] * (1.0 - f) + vortexRamp[offset + i0 + 1u] * f;
    }
    return r;
}

// VelocityLattice::at in PyroVortex.cpp: q lies within one tile of tile, the tile in slot.
int vortexAt(int slot, int3 tile, int3 q)
{
    const int3 d = sparseTileOfVoxel(q) - tile;
    const int n = vortexVelocityNeighbours[uint(slot) * kSparseTileNeighbourCount + uint(sparseTileNeighbourIndex(d.x, d.y, d.z))];
    int at = -1;
    if (n >= 0)
        at = n * int(kSparseTileVoxels)
            + sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask);
    return at;
}

float vortexVelocity(PyroVortexParams prm, int slot, int3 tile, uint axis, int3 q)
{
    const int at = vortexAt(slot, tile, q);
    float r;
    if (axis == 0u) {
        r = prm.backgroundX;
        if (at >= 0)
            r = vortexVelocityX[uint(at)];
    } else if (axis == 1u) {
        r = prm.backgroundY;
        if (at >= 0)
            r = vortexVelocityY[uint(at)];
    } else {
        r = prm.backgroundZ;
        if (at >= 0)
            r = vortexVelocityZ[uint(at)];
    }
    return r;
}

int3 vortexUnit(uint axis)
{
    return int3(axis == 0u ? 1 : 0, axis == 1u ? 1 : 0, axis == 2u ? 1 : 0);
}

float vortexCentred(PyroVortexParams prm, int slot, int3 tile, uint axis, int3 q)
{
    return 0.5 * (vortexVelocity(prm, slot, tile, axis, q) + vortexVelocity(prm, slot, tile, axis, q + vortexUnit(axis)));
}

float vortexMagnitude(int slot, int3 tile, int3 q)
{
    const int at = vortexAt(slot, tile, q);
    float r = 0.0;
    if (at >= 0)
        r = vortexCurlMagnitude[uint(at)];
    return r;
}

// forceAt in PyroVortex.cpp: (N x k w)[axis] at velocity voxel centre p.
float vortexForceAt(int slot, int3 tile, uint axis, int3 p)
{
    const int3 ex = int3(1, 0, 0);
    const int3 ey = int3(0, 1, 0);
    const int3 ez = int3(0, 0, 1);
    const float gx = vortexMagnitude(slot, tile, p + ex) - vortexMagnitude(slot, tile, p - ex);
    const float gy = vortexMagnitude(slot, tile, p + ey) - vortexMagnitude(slot, tile, p - ey);
    const float gz = vortexMagnitude(slot, tile, p + ez) - vortexMagnitude(slot, tile, p - ez);
    const float length = sqrtRounded(gx * gx + gy * gy + gz * gz);
    const int at = vortexAt(slot, tile, p);
    float f = 0.0;
    if (length > kVortexMinGradient && at >= 0) {
        const float nx = divideRounded(gx, length);
        const float ny = divideRounded(gy, length);
        const float nz = divideRounded(gz, length);
        const float wx = vortexCurlX[uint(at)];
        const float wy = vortexCurlY[uint(at)];
        const float wz = vortexCurlZ[uint(at)];
        if (axis == 0u)
            f = ny * wz - nz * wy;
        else if (axis == 1u)
            f = nz * wx - nx * wz;
        else
            f = nx * wy - ny * wx;
    }
    return f;
}

struct VortexVoxel {
    int slot;
    int3 tile;
    int3 ijk;
};

VortexVoxel vortexVoxelOf(StructuredBuffer<int> coords, uint voxel)
{
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    VortexVoxel v;
    v.slot = int(slot);
    v.tile = int3(coords[slot * 3u], coords[slot * 3u + 1u], coords[slot * 3u + 2u]);
    v.ijk = v.tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    return v;
}

uint vortexThreadIndex(uint3 gid, uint3 lid)
{
    return (gid.y * vortexPush.groupsX + gid.x) * kVortexThreads + lid.x;
}

// computeCurl in PyroVortex.cpp.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_vortex_curl(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = vortexThreadIndex(gid, lid);
    if (voxel >= vortexPush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroVortexParams prm = vortexParams[0];
    const VortexVoxel v = vortexVoxelOf(vortexVelocityCoords, voxel);
    const int s = v.slot;
    const int3 t = v.tile;
    const int3 q = v.ijk;
    const int3 ex = int3(1, 0, 0);
    const int3 ey = int3(0, 1, 0);
    const int3 ez = int3(0, 0, 1);
    const float wx = ((vortexCentred(prm, s, t, 2u, q + ey) - vortexCentred(prm, s, t, 2u, q - ey))
                      - (vortexCentred(prm, s, t, 1u, q + ez) - vortexCentred(prm, s, t, 1u, q - ez))) * prm.invTwoH;
    const float wy = ((vortexCentred(prm, s, t, 0u, q + ez) - vortexCentred(prm, s, t, 0u, q - ez))
                      - (vortexCentred(prm, s, t, 2u, q + ex) - vortexCentred(prm, s, t, 2u, q - ex))) * prm.invTwoH;
    const float wz = ((vortexCentred(prm, s, t, 1u, q + ex) - vortexCentred(prm, s, t, 1u, q - ex))
                      - (vortexCentred(prm, s, t, 0u, q + ey) - vortexCentred(prm, s, t, 0u, q - ey))) * prm.invTwoH;
    float weight = 1.0;
    if (prm.useControl != 0u) {
        const SparseTileLattice lattice = { vortexCoords, vortexNeighbours, vortexPush.scalarTiles };
        const SparseTileChannel channel = { vortexControl, 1u, 0u, prm.controlBackground };
        const float3 index = (float3(q) + 0.5) * prm.latticeScale - 0.5;
        weight = vortexRemap(prm, sparseTileSample(lattice, channel, index, false));
    }
    const float scaled = prm.scale * weight;
    vortexCurlX[voxel] = scaled * wx;
    vortexCurlY[voxel] = scaled * wy;
    vortexCurlZ[voxel] = scaled * wz;
    vortexCurlMagnitude[voxel] = sqrtRounded(wx * wx + wy * wy + wz * wz);
}

// applyForce in PyroVortex.cpp, on the face of vortexPush.axis.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_vortex_force(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = vortexThreadIndex(gid, lid);
    if (voxel >= vortexPush.velocityTiles * kSparseTileVoxels)
        return;
    const PyroVortexParams prm = vortexParams[0];
    const VortexVoxel v = vortexVoxelOf(vortexVelocityCoords, voxel);
    const uint axis = vortexPush.axis;
    const float below = vortexForceAt(v.slot, v.tile, axis, v.ijk - vortexUnit(axis));
    const float here = vortexForceAt(v.slot, v.tile, axis, v.ijk);
    const float change = prm.dt * (0.5 * (below + here));
    if (axis == 0u)
        vortexVelocityX[voxel] = vortexVelocityX[voxel] + change;
    else if (axis == 1u)
        vortexVelocityY[voxel] = vortexVelocityY[voxel] + change;
    else
        vortexVelocityZ[voxel] = vortexVelocityZ[voxel] + change;
}

// writeGuide in PyroVortex.cpp: |w| of the velocity voxel holding each scalar voxel centre.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_vortex_guide(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = vortexThreadIndex(gid, lid);
    if (voxel >= vortexPush.scalarTiles * kSparseTileVoxels)
        return;
    const PyroVortexParams prm = vortexParams[0];
    const VortexVoxel v = vortexVoxelOf(vortexCoords, voxel);
    const float3 at = floor((float3(v.ijk) + 0.5) * prm.invLatticeScale);
    const int3 q = int3(int(at.x), int(at.y), int(at.z));
    const SparseTileLattice velocity = { vortexVelocityCoords, vortexVelocityNeighbours, vortexPush.velocityTiles };
    const int slot = sparseTileSlotOf(velocity, sparseTileOfVoxel(q));
    float g = 0.0;
    if (slot >= 0)
        g = vortexCurlMagnitude[uint(slot) * kSparseTileVoxels
                                + uint(sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask))];
    vortexGuide[voxel] = g;
}

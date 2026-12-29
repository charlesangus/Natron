// The device passes of PyroProject.cpp: the advection-reflection of the removed velocity and the
// hourglass filter's strength, Laplacian and update. Each thread owns one velocity voxel, slot * 512
// + its offset in the tile, so every pass covers all velocity tiles; pyro_project_strength_guide
// alone runs over the scalar voxels.
//
// Every entry shares one binding list. pyroFaceMasks holds per velocity voxel bit a when its lower
// a-face is in the domain and kProjectFluidBit when the voxel is a fluid cell, as PyroProject.cpp
// builds them.

import sparse_tiles;

static const uint kProjectThreads = 256u;
static const uint kProjectFluidBit = 8u;
static const float kProjectMinSpeed = 1e-6;

// pyro_project_reflect's modes.
static const uint kReflectRemoved = 0u;
static const uint kReflectAdd = 1u;

struct PyroProjectParams {
    uint tiles;
    uint groupsX;
    uint axis;
    uint mode;
    // Float offset of the axis's plane in pyroAux, for pyro_project_reflect.
    uint offset;
    uint scaleByDivergence;
    uint relativeDivergence;
    float factor;
    float invVoxelSize;
    float divergenceScale;
    uint scalarTiles;
    float invLatticeScale;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> pyroNeighbours;
[[vk::binding(1, 0)]] StructuredBuffer<uint> pyroFaceMasks;
[[vk::binding(2, 0)]] StructuredBuffer<float> pyroIn;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> pyroOut;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> pyroAux;
[[vk::binding(5, 0)]] StructuredBuffer<int> pyroScalarCoords;
[[vk::binding(6, 0)]] StructuredBuffer<int> pyroVelocityCoords;
[[vk::push_constant]] ConstantBuffer<PyroProjectParams> pyroParams;

uint projectThread(uint3 gid, uint3 lid)
{
    return (gid.y * pyroParams.groupsX + gid.x) * kProjectThreads + lid.x;
}

int3 projectLocal(uint cell)
{
    const int offset = int(cell & (kSparseTileVoxels - 1u));
    return int3((offset >> 6) & kSparseTileMask, (offset >> 3) & kSparseTileMask, offset & kSparseTileMask);
}

// The velocity voxel at local q, each coordinate in [-1, 8], of tile slot; -1 when its tile is inactive.
int projectCellAt(uint slot, int3 q)
{
    const int s = pyroNeighbours[slot * kSparseTileNeighbourCount
                                 + uint(sparseTileNeighbourIndex(q.x >> kSparseTileLog2, q.y >> kSparseTileLog2, q.z >> kSparseTileLog2))];
    if (s < 0) {
        return -1;
    }
    return s * int(kSparseTileVoxels) + sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask);
}

int3 projectUnit(uint axis)
{
    return int3(axis == 0u ? 1 : 0, axis == 1u ? 1 : 0, axis == 2u ? 1 : 0);
}

// mode kReflectRemoved: aux = factor (out - aux), aux holding the velocity before the projection.
// mode kReflectAdd: out += aux, and aux takes the projected velocity out held, which carries the
// reflected one through the second half step.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_project_reflect(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint cell = projectThread(gid, lid);
    if (cell >= pyroParams.tiles * kSparseTileVoxels) {
        return;
    }
    const uint a = pyroParams.offset + cell;
    if (pyroParams.mode == kReflectRemoved) {
        pyroAux[a] = pyroParams.factor * (pyroOut[cell] - pyroAux[a]);
    } else {
        const float projected = pyroOut[cell];
        pyroOut[cell] = projected + pyroAux[a];
        pyroAux[a] = projected;
    }
}

// out = the filter strength of each fluid cell, 0 elsewhere; pyroIn holds the three velocity planes.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_project_strength(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint cells = pyroParams.tiles * kSparseTileVoxels;
    const uint cell = projectThread(gid, lid);
    if (cell >= cells) {
        return;
    }
    if ((pyroFaceMasks[cell] & kProjectFluidBit) == 0u) {
        pyroOut[cell] = 0.0;
        return;
    }
    if (pyroParams.scaleByDivergence == 0u) {
        pyroOut[cell] = 1.0;
        return;
    }
    const uint slot = cell / kSparseTileVoxels;
    const int3 p = projectLocal(cell);
    float div = 0.0;
    float speed2 = 0.0;
    for (uint a = 0u; a < 3u; ++a) {
        const float lo = pyroIn[a * cells + cell];
        const float hi = pyroIn[a * cells + uint(projectCellAt(slot, p + projectUnit(a)))];
        div += hi - lo;
        const float mid = 0.5 * (lo + hi);
        speed2 += mid * mid;
    }
    const float q = pyroParams.relativeDivergence != 0u ? abs(div) / max(sqrt(speed2), kProjectMinSpeed)
                                                        : abs(div) * pyroParams.invVoxelSize;
    pyroOut[cell] = min(1.0, pyroParams.divergenceScale * q);
}

// writeStrengthGuide in PyroProject.cpp: one thread per scalar voxel, out = factor times the strength
// pyroIn holds for the velocity voxel holding the voxel's centre, 0 outside the velocity tiles.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_project_strength_guide(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = projectThread(gid, lid);
    if (voxel >= pyroParams.scalarTiles * kSparseTileVoxels) {
        return;
    }
    const uint slot = voxel / kSparseTileVoxels;
    const int3 tile = int3(pyroScalarCoords[slot * 3u], pyroScalarCoords[slot * 3u + 1u], pyroScalarCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + projectLocal(voxel);
    const float3 at = floor((float3(ijk) + 0.5) * pyroParams.invLatticeScale);
    const int3 q = int3(int(at.x), int(at.y), int(at.z));
    const SparseTileLattice velocity = { pyroVelocityCoords, pyroNeighbours, pyroParams.tiles };
    const int v = sparseTileSlotOf(velocity, sparseTileOfVoxel(q));
    float g = 0.0;
    if (v >= 0) {
        g = pyroParams.factor * pyroIn[uint(v) * kSparseTileVoxels + uint(sparseTileVoxelOffset(q.x & kSparseTileMask, q.y & kSparseTileMask, q.z & kSparseTileMask))];
    }
    pyroOut[voxel] = g;
}

// aux = the Laplacian of pyroIn over the face lattice of the axis, linking only domain faces.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_project_laplacian(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint cell = projectThread(gid, lid);
    if (cell >= pyroParams.tiles * kSparseTileVoxels) {
        return;
    }
    const uint bit = 1u << pyroParams.axis;
    if ((pyroFaceMasks[cell] & bit) == 0u) {
        pyroAux[cell] = 0.0;
        return;
    }
    const uint slot = cell / kSparseTileVoxels;
    const int3 p = projectLocal(cell);
    const float self = pyroIn[cell];
    float sum = 0.0;
    for (uint b = 0u; b < 3u; ++b) {
        for (int d = -1; d <= 1; d += 2) {
            const int n = projectCellAt(slot, p + d * projectUnit(b));
            if (n >= 0 && (pyroFaceMasks[uint(n)] & bit) != 0u) {
                sum += pyroIn[uint(n)] - self;
            }
        }
    }
    pyroAux[cell] = sum;
}

// out -= factor * s * aux on the axis's domain faces, s the larger strength of the face's cells,
// read from pyroIn.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_project_hourglass(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint cell = projectThread(gid, lid);
    if (cell >= pyroParams.tiles * kSparseTileVoxels) {
        return;
    }
    if ((pyroFaceMasks[cell] & (1u << pyroParams.axis)) == 0u) {
        return;
    }
    const uint slot = cell / kSparseTileVoxels;
    const int below = projectCellAt(slot, projectLocal(cell) - projectUnit(pyroParams.axis));
    const float s = max(pyroIn[cell], below >= 0 ? pyroIn[uint(below)] : 0.0);
    pyroOut[cell] = pyroOut[cell] - pyroParams.factor * s * pyroAux[cell];
}

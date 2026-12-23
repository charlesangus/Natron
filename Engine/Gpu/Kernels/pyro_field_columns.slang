import sparse_tiles;

// The passes around a field kernel's generated shader, the twin of the CPU binding in
// Engine/Geo/Pyro/PyroFieldKernel.cpp, which PyroFieldKernelGpu.cpp records chunk by chunk:
// pyro_field_gather fills the columns of the chunk's voxels, the generated shader runs on them,
// pyro_field_scatter writes the stored columns back, the velocity as what the run added to it,
// and once every chunk is scattered pyro_field_spread adds those deltas to the velocity faces.
//
// Column c of chunk voxel e is word c * stride + e of fieldColumns. A column index of
// kNoColumn has no column.
//
// The helpers here never return early, and no loop's bound or array index comes from the push
// constants: lavapipe miscompiles both.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kFieldThreads = 256u;
static const uint kNoColumn = 0xffffffffu;

// The gather modes.
static const uint kGatherZero = 0u;
static const uint kGatherField = 1u;
static const uint kGatherVelocity = 2u;
static const uint kGatherPosition = 3u;
static const uint kGatherIndex = 4u;

// The scatter modes.
static const uint kScatterField = 0u;
static const uint kScatterVelocity = 1u;

// The flag bit set when lanes whose stored velocity is bit for bit what was gathered add nothing.
static const uint kSkipUnchanged = 1u;

// PyroFieldColumnsPush in PyroFieldKernelGpu.cpp; 4-byte members only, so the C++ mirror needs no
// padding.
struct PyroFieldColumnsPush {
    // The chunk's first voxel, its first slot times kSparseTileVoxels.
    uint first;
    uint count;
    uint stride;
    uint groupsX;
    uint mode;
    uint flags;
    uint column0;
    uint column1;
    uint column2;
    // The columns holding the velocity as gathered.
    uint shadow0;
    uint shadow1;
    uint shadow2;
    // 1 for a scalar field, 3 for a vector field.
    uint components;
    uint scalarTiles;
    uint velocityTiles;
    uint axis;
    float originX;
    float originY;
    float originZ;
    float voxelSize;
    // The velocity voxel in scalar voxels, and its inverse.
    float latticeScale;
    float invLatticeScale;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> fieldCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> fieldNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> fieldVelocityCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> fieldVelocityNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<float> fieldVelocityX;
[[vk::binding(5, 0)]] StructuredBuffer<float> fieldVelocityY;
[[vk::binding(6, 0)]] StructuredBuffer<float> fieldVelocityZ;
// The field gathered or scattered; the velocity component spread onto.
[[vk::binding(7, 0)]] RWStructuredBuffer<float> fieldData;
[[vk::binding(8, 0)]] RWStructuredBuffer<uint> fieldColumns;
// Non-zero once an element of the generated shader ran past its jump budget.
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> fieldStatus;
// What the run added to the velocity at each voxel centre, one plane per component.
[[vk::binding(10, 0)]] RWStructuredBuffer<float> fieldDeltaX;
[[vk::binding(11, 0)]] RWStructuredBuffer<float> fieldDeltaY;
[[vk::binding(12, 0)]] RWStructuredBuffer<float> fieldDeltaZ;
[[vk::push_constant]] ConstantBuffer<PyroFieldColumnsPush> fieldPush;

uint fieldThread(uint3 gid, uint3 lid)
{
    return (gid.y * fieldPush.groupsX + gid.x) * kFieldThreads + lid.x;
}

// The index of a voxel given by its slot on a lattice and its offset in the tile.
int3 fieldVoxel(StructuredBuffer<int> coords, uint slot, uint offset)
{
    const uint at = slot * 3u;
    const int3 tile = int3(coords[at], coords[at + 1u], coords[at + 2u]);
    return tile * kSparseTileDim + int3(int(offset >> 6u), int((offset >> 3u) & 7u), int(offset & 7u));
}

void fieldPut(uint column, uint e, uint word)
{
    if (column != kNoColumn)
        fieldColumns[column * fieldPush.stride + e] = word;
}

uint fieldWord(uint column, uint e)
{
    return fieldColumns[column * fieldPush.stride + e];
}

// FieldWorker::read() of the velocity: the MAC velocity at the centre of scalar voxel ijk, in the
// velocity lattice's index space so that the origin cancels as it does in double on the CPU.
float3 fieldCentreVelocity(int3 ijk)
{
    const SparseTileLattice lattice = { fieldVelocityCoords, fieldVelocityNeighbours, fieldPush.velocityTiles };
    const SparseTileChannel cx = { fieldVelocityX, 1u, 0u, fieldPush.backgroundX };
    const SparseTileChannel cy = { fieldVelocityY, 1u, 0u, fieldPush.backgroundY };
    const SparseTileChannel cz = { fieldVelocityZ, 1u, 0u, fieldPush.backgroundZ };
    const float3 q = (float3(ijk) + 0.5) * fieldPush.invLatticeScale - 0.5;
    return float3(sparseTileSample(lattice, cx, float3(q.x + 0.5, q.y, q.z), false),
                  sparseTileSample(lattice, cy, float3(q.x, q.y + 0.5, q.z), false),
                  sparseTileSample(lattice, cz, float3(q.x, q.y, q.z + 0.5), false));
}

int fieldAxisOf(int3 v)
{
    int r = v.x;
    if (fieldPush.axis == 1u)
        r = v.y;
    else if (fieldPush.axis == 2u)
        r = v.z;
    return r;
}

float fieldReadDelta(uint at)
{
    float d = fieldDeltaX[at];
    if (fieldPush.axis == 1u)
        d = fieldDeltaY[at];
    else if (fieldPush.axis == 2u)
        d = fieldDeltaZ[at];
    return d;
}

void fieldWriteDelta(uint at, float3 d)
{
    fieldDeltaX[at] = d.x;
    fieldDeltaY[at] = d.y;
    fieldDeltaZ[at] = d.z;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_field_gather(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint e = fieldThread(gid, lid);
    if (e < fieldPush.count) {
        const uint voxel = fieldPush.first + e;
        const uint mode = fieldPush.mode;
        if (mode == kGatherZero) {
            fieldPut(fieldPush.column0, e, 0u);
            fieldPut(fieldPush.column1, e, 0u);
            fieldPut(fieldPush.column2, e, 0u);
        } else if (mode == kGatherField) {
            const uint at = voxel * fieldPush.components;
            fieldPut(fieldPush.column0, e, asuint(fieldData[at]));
            if (fieldPush.components == 3u) {
                fieldPut(fieldPush.column1, e, asuint(fieldData[at + 1u]));
                fieldPut(fieldPush.column2, e, asuint(fieldData[at + 2u]));
            }
        } else if (mode == kGatherVelocity) {
            const int3 ijk = fieldVoxel(fieldCoords, voxel / kSparseTileVoxels, voxel % kSparseTileVoxels);
            const float3 v = fieldCentreVelocity(ijk);
            fieldPut(fieldPush.column0, e, asuint(v.x));
            fieldPut(fieldPush.column1, e, asuint(v.y));
            fieldPut(fieldPush.column2, e, asuint(v.z));
            fieldPut(fieldPush.shadow0, e, asuint(v.x));
            fieldPut(fieldPush.shadow1, e, asuint(v.y));
            fieldPut(fieldPush.shadow2, e, asuint(v.z));
        } else if (mode == kGatherPosition) {
            const int3 ijk = fieldVoxel(fieldCoords, voxel / kSparseTileVoxels, voxel % kSparseTileVoxels);
            const float3 p = float3(fieldPush.originX, fieldPush.originY, fieldPush.originZ) + float3(ijk) * fieldPush.voxelSize;
            fieldPut(fieldPush.column0, e, asuint(p.x));
            fieldPut(fieldPush.column1, e, asuint(p.y));
            fieldPut(fieldPush.column2, e, asuint(p.z));
        } else if (mode == kGatherIndex) {
            const int i = fieldAxisOf(fieldVoxel(fieldCoords, voxel / kSparseTileVoxels, voxel % kSparseTileVoxels));
            fieldPut(fieldPush.column0, e, asuint(i));
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_field_scatter(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint e = fieldThread(gid, lid);
    if (e < fieldPush.count && fieldStatus[0] == 0u) {
        const uint voxel = fieldPush.first + e;
        if (fieldPush.mode == kScatterField) {
            const uint at = voxel * fieldPush.components;
            fieldData[at] = asfloat(fieldWord(fieldPush.column0, e));
            if (fieldPush.components == 3u) {
                fieldData[at + 1u] = asfloat(fieldWord(fieldPush.column1, e));
                fieldData[at + 2u] = asfloat(fieldWord(fieldPush.column2, e));
            }
        } else if (fieldPush.mode == kScatterVelocity) {
            const uint3 now = uint3(fieldWord(fieldPush.column0, e), fieldWord(fieldPush.column1, e), fieldWord(fieldPush.column2, e));
            const uint3 was = uint3(fieldWord(fieldPush.shadow0, e), fieldWord(fieldPush.shadow1, e), fieldWord(fieldPush.shadow2, e));
            float3 delta = float3(0.0, 0.0, 0.0);
            if ((fieldPush.flags & kSkipUnchanged) == 0u || any(now != was))
                delta = asfloat(now) - asfloat(was);
            fieldWriteDelta(voxel, delta);
        }
    }
}

// FieldRun::spreadVelocity(): each face of component axis takes the trilinear interpolation of the
// deltas of the active voxels around it, renormalized over them.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_field_spread(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = fieldThread(gid, lid);
    if (i < fieldPush.velocityTiles * kSparseTileVoxels && fieldStatus[0] == 0u) {
        const int3 face = fieldVoxel(fieldVelocityCoords, i / kSparseTileVoxels, i % kSparseTileVoxels);
        float3 q = float3(face);
        if (fieldPush.axis == 0u)
            q.x -= 0.5;
        else if (fieldPush.axis == 1u)
            q.y -= 0.5;
        else
            q.z -= 0.5;
        const float3 index = (q + 0.5) * fieldPush.latticeScale - 0.5;
        const float3 fl = floor(index);
        const float3 frac = index - fl;
        const float3 tile = floor(fl / float(kSparseTileDim));
        if (abs(tile.x) <= kSparseTileStencilTileLimit && abs(tile.y) <= kSparseTileStencilTileLimit
            && abs(tile.z) <= kSparseTileStencilTileLimit && fieldPush.scalarTiles > 0u) {
            const SparseTileLattice lattice = { fieldCoords, fieldNeighbours, fieldPush.scalarTiles };
            const int3 baseTile = int3(int(tile.x), int(tile.y), int(tile.z));
            const int3 base = int3(fl - tile * float(kSparseTileDim));
            const SparseTileStencil s = sparseTileStencil(lattice, baseTile, base, 2);
            float sum = 0.0;
            float weights = 0.0;
            for (int dx = 0; dx < 2; ++dx) {
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dz = 0; dz < 2; ++dz) {
                        const float w = ((dx != 0) ? frac.x : 1.0 - frac.x) * ((dy != 0) ? frac.y : 1.0 - frac.y)
                            * ((dz != 0) ? frac.z : 1.0 - frac.z);
                        const int3 local = base + int3(dx, dy, dz);
                        const int3 d = sparseTileOfVoxel(local);
                        const int slot = s.slots[d.x * 4 + d.y * 2 + d.z];
                        if (w > 0.0 && slot >= 0) {
                            const uint at = uint(slot) * kSparseTileVoxels
                                + uint(sparseTileVoxelOffset(local.x & kSparseTileMask, local.y & kSparseTileMask, local.z & kSparseTileMask));
                            sum += w * fieldReadDelta(at);
                            weights += w;
                        }
                    }
                }
            }
            if (weights > 0.0)
                fieldData[i] = fieldData[i] + sum / weights;
        }
    }
}

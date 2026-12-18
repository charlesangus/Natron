import sparse_tiles;

// The device passes of Engine/Geo/Sparse/SparseTileFilter.cpp, evaluating the same float
// expressions in the same order as the C++:
//   sparse_filter_pass:    one 1D blur pass along an axis, filterSrc -> filterDst, one thread per
//                          voxel component;
//   sparse_filter_sharpen: filterDst the field, filterSrc its blur, one thread per voxel.
// Both bind the lattice the data lives on: the scalar lattice or the velocity lattice.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kFilterThreads = 256u;
static const int kFilterNoHop = 0x7fffffff;
// kSparseTileCoordMin and kSparseTileCoordMax in SparseTileField.h.
static const int kFilterTileMin = -268435456;
static const int kFilterTileMax = 268435455;

// SparseFilterPush in SparseTileFilter.cpp (48 bytes).
struct SparseFilterPush {
    uint tiles;
    uint groupsX;
    uint stride;
    uint axis;
    int taps;
    uint weightOffset;
    float background0;
    float background1;
    float background2;
    float amount;
    // The threshold squared, so neither side takes a root.
    float threshold2;
    uint pad;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> filterCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> filterNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<float> filterWeights;
[[vk::binding(3, 0)]] StructuredBuffer<float> filterSrc;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> filterDst;
[[vk::push_constant]] ConstantBuffer<SparseFilterPush> filterPush;

uint filterThread(uint3 gid, uint3 lid)
{
    return (gid.y * filterPush.groupsX + gid.x) * kFilterThreads + lid.x;
}

// tileSlot in SparseTileFilter.cpp: the slot of the tile hop tiles along the axis from the
// voxel's own, -1 when it is inactive or past the representable tiles. A single return, as
// lavapipe miscompiles early returns from inlined helpers.
int filterTileSlot(SparseTileLattice lattice, int slot, int3 tile, int3 along, int hop)
{
    int found = -1;
    if (hop >= -1 && hop <= 1) {
        const int3 step = along * hop;
        found = sparseTileNeighbour(lattice, slot, step.x, step.y, step.z);
    } else {
        const int at = tile.x * along.x + tile.y * along.y + tile.z * along.z + hop;
        if (at >= kFilterTileMin && at <= kFilterTileMax)
            found = sparseTileSlotOf(lattice, tile + along * hop);
    }
    return found;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void sparse_filter_pass(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = filterThread(gid, lid);
    const uint stride = filterPush.stride;
    if (i >= filterPush.tiles * kSparseTileVoxels * stride)
        return;
    const uint c = i % stride;
    const uint voxel = i / stride;
    const uint slot = voxel / kSparseTileVoxels;
    const int offset = int(voxel % kSparseTileVoxels);
    const int3 local = int3((offset >> 6) & kSparseTileMask, (offset >> 3) & kSparseTileMask, offset & kSparseTileMask);
    const uint axis = filterPush.axis;
    const int3 along = int3((axis == 0u) ? 1 : 0, (axis == 1u) ? 1 : 0, (axis == 2u) ? 1 : 0);
    const int base = local.x * along.x + local.y * along.y + local.z * along.z;
    const int3 across = local - along * base;
    const SparseTileLattice lattice = { filterCoords, filterNeighbours, filterPush.tiles };
    const int3 tile = sparseTileCoordOf(lattice, slot);
    const float background = (c == 0u) ? filterPush.background0 : ((c == 1u) ? filterPush.background1 : filterPush.background2);
    const int n = filterPush.taps;

    float sum = 0.0;
    int lastHop = kFilterNoHop;
    int current = -1;
    for (int d = -n; d <= n; ++d) {
        const int t = base + d;
        const int hop = t >> kSparseTileLog2;
        if (hop != lastHop) {
            current = filterTileSlot(lattice, int(slot), tile, along, hop);
            lastHop = hop;
        }
        float v = background;
        if (current >= 0) {
            const int3 q = across + along * (t & kSparseTileMask);
            v = filterSrc[(uint(current) * kSparseTileVoxels + uint(sparseTileVoxelOffset(q.x, q.y, q.z))) * stride + c];
        }
        sum = sum + filterWeights[filterPush.weightOffset + uint(d + n)] * v;
    }
    filterDst[i] = sum;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void sparse_filter_sharpen(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = filterThread(gid, lid);
    if (i >= filterPush.tiles * kSparseTileVoxels)
        return;
    const bool vector = filterPush.stride == 3u;
    const uint at = i * filterPush.stride;
    const float d0 = filterDst[at] - filterSrc[at];
    float d1 = 0.0;
    float d2 = 0.0;
    float length2 = d0 * d0;
    if (vector) {
        d1 = filterDst[at + 1u] - filterSrc[at + 1u];
        d2 = filterDst[at + 2u] - filterSrc[at + 2u];
        length2 = length2 + d1 * d1;
        length2 = length2 + d2 * d2;
    }
    if (!(length2 > filterPush.threshold2))
        return;
    filterDst[at] = filterDst[at] + filterPush.amount * d0;
    if (vector) {
        filterDst[at + 1u] = filterDst[at + 1u] + filterPush.amount * d1;
        filterDst[at + 2u] = filterDst[at + 2u] + filterPush.amount * d2;
    }
}

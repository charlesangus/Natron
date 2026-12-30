// A SparseTileField on the device: the twin of Engine/Geo/Sparse/SparseTileField.{h,cpp}, so that
// a kernel reads and samples the same values the CPU does. The samplers mirror sampleLattice()
// operation for operation, in float where the CPU works in double.
//
// Layout, as SparseTileFieldGpu uploads it:
// - coords: three int per slot, the tile coordinates sorted ascending by (x, y, z);
// - neighbours: 27 int per slot, indexed by sparseTileNeighbourIndex(), -1 for an inactive tile;
// - a scalar field: 512 floats per slot; a vector field: 512 interleaved xyz triples per slot;
// - velocity: three planar component arrays of 512 floats per slot of the velocity lattice, which
//   has its own coords and neighbours.
// Inside a slot, voxel (x, y, z) of the tile is at sparseTileVoxelOffset(x, y, z).
//
// A module: kernels import it, and it declares no bindings of its own.

static const int kSparseTileLog2 = 3;
static const int kSparseTileDim = 8;
static const int kSparseTileMask = 7;
static const uint kSparseTileVoxels = 512u;
static const uint kSparseTileNeighbourCount = 27u;
// kStencilTileLimit in SparseTileField.cpp: a cell in a tile further out reads no representable
// tile, since a stencil reaches at most one tile either side of its cell's tile.
static const float kSparseTileStencilTileLimit = 268435488.0;

// One tile lattice: the scalar lattice or the velocity lattice.
struct SparseTileLattice
{
    StructuredBuffer<int> coords;
    StructuredBuffer<int> neighbours;
    uint tileCount;
};

// One component of a field on a lattice: stride 1 and component 0 for a scalar field or a velocity
// component, stride 3 and component 0 to 2 for a vector field.
struct SparseTileChannel
{
    StructuredBuffer<float> data;
    uint stride;
    uint component;
    float background;
};

// SparseTileGpuGeometry in SparseTileFieldGpu.h. origin is the centre of index voxel (0, 0, 0).
struct SparseTileGeometry
{
    float originX;
    float originY;
    float originZ;
    float voxelSize;
    float velocityVoxelSize;
};

int sparseTileVoxelOffset(int x, int y, int z)
{
    return (x << 6) | (y << 3) | z;
}

int sparseTileNeighbourIndex(int dx, int dy, int dz)
{
    return (dx + 1) * 9 + (dy + 1) * 3 + (dz + 1);
}

int3 sparseTileOfVoxel(int3 ijk)
{
    return int3(ijk.x >> kSparseTileLog2, ijk.y >> kSparseTileLog2, ijk.z >> kSparseTileLog2);
}

int3 sparseTileCoordOf(SparseTileLattice lattice, uint slot)
{
    const uint at = slot * 3u;
    return int3(lattice.coords[at], lattice.coords[at + 1u], lattice.coords[at + 2u]);
}

bool sparseTileCoordLess(int3 a, int3 b)
{
    if (a.x != b.x)
        return a.x < b.x;
    if (a.y != b.y)
        return a.y < b.y;
    return a.z < b.z;
}

// The slot of tile c, or -1 when it is inactive: a binary search of the sorted coordinates.
int sparseTileSlotOf(SparseTileLattice lattice, int3 c)
{
    uint lo = 0u;
    uint hi = lattice.tileCount;
    while (lo < hi) {
        const uint mid = lo + (hi - lo) / 2u;
        if (sparseTileCoordLess(sparseTileCoordOf(lattice, mid), c))
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (lo < lattice.tileCount && all(sparseTileCoordOf(lattice, lo) == c))
        return int(lo);
    return -1;
}

int sparseTileNeighbour(SparseTileLattice lattice, int slot, int dx, int dy, int dz)
{
    return lattice.neighbours[uint(slot) * kSparseTileNeighbourCount + uint(sparseTileNeighbourIndex(dx, dy, dz))];
}

float sparseTileRead(SparseTileChannel channel, int slot, int3 ijk)
{
    const uint at = uint(slot) * kSparseTileVoxels
        + uint(sparseTileVoxelOffset(ijk.x & kSparseTileMask, ijk.y & kSparseTileMask, ijk.z & kSparseTileMask));
    return channel.data[at * channel.stride + channel.component];
}

// The stored value of voxel ijk, the background outside the active tiles.
float sparseTileValue(SparseTileLattice lattice, SparseTileChannel channel, int3 ijk)
{
    const int slot = sparseTileSlotOf(lattice, sparseTileOfVoxel(ijk));
    if (slot < 0)
        return channel.background;
    return sparseTileRead(channel, slot, ijk);
}

float sparseTileLerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

// Fritsch-Carlson, as monotoneCubic() in SparseTileField.cpp: slopes that disagree in sign with
// the central secant are zeroed, then both are scaled onto the circle d1^2 + d2^2 = 9 delta^2 when
// outside it, which keeps the curve inside [f1, f2].
float sparseTileMonotoneCubic(float f0, float f1, float f2, float f3, float t)
{
    const float delta = f2 - f1;
    float d1 = (f2 - f0) * 0.5;
    float d2 = (f3 - f1) * 0.5;
    if (d1 * delta <= 0.0)
        d1 = 0.0;
    if (d2 * delta <= 0.0)
        d2 = 0.0;
    const float norm2 = d1 * d1 + d2 * d2;
    const float limit2 = 9.0 * delta * delta;
    if (norm2 > limit2) {
        const float scale = 3.0 * abs(delta) / sqrt(norm2);
        d1 *= scale;
        d2 *= scale;
    }
    const float a3 = d1 + d2 - 2.0 * delta;
    const float a2 = 3.0 * delta - 2.0 * d1 - d2;
    return ((a3 * t + a2) * t + d1) * t + f1;
}

// The stencil's tiles: slot [dx * 4 + dy * 2 + dz] is the tile (dx, dy, dz) past baseTile, the
// tile of the first tap, -1 where the stencil does not reach or the tile is inactive. Taps are
// addressed by their offset from baseTile's lower corner, in [0, 16) per axis, so no voxel index is
// formed and positions near the int32 voxel limits need no special case.
struct SparseTileStencil
{
    int3 baseTile;
    int slots[8];
};

SparseTileStencil sparseTileStencil(SparseTileLattice lattice, int3 baseTile, int3 local, int taps)
{
    SparseTileStencil s;
    s.baseTile = baseTile;
    const bool spillX = local.x + taps > kSparseTileDim;
    const bool spillY = local.y + taps > kSparseTileDim;
    const bool spillZ = local.z + taps > kSparseTileDim;
    const int baseSlot = sparseTileSlotOf(lattice, s.baseTile);
    for (int dx = 0; dx < 2; ++dx) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dz = 0; dz < 2; ++dz) {
                int slot;
                if ((dx != 0 && !spillX) || (dy != 0 && !spillY) || (dz != 0 && !spillZ))
                    slot = -1;
                else if (baseSlot >= 0)
                    slot = sparseTileNeighbour(lattice, baseSlot, dx, dy, dz);
                else
                    slot = sparseTileSlotOf(lattice, s.baseTile + int3(dx, dy, dz));
                s.slots[dx * 4 + dy * 2 + dz] = slot;
            }
        }
    }
    return s;
}

float sparseTileTap(SparseTileStencil s, SparseTileChannel channel, int3 ijk)
{
    const int3 d = sparseTileOfVoxel(ijk);
    const int slot = s.slots[d.x * 4 + d.y * 2 + d.z];
    if (slot < 0)
        return channel.background;
    return sparseTileRead(channel, slot, ijk);
}

// Interpolates the channel at a continuous index-space position, voxel centres on integers: the
// trilinear or the monotone cubic sampler of SparseTileField. Stencil taps outside the active tiles
// read the background.
float sparseTileSample(SparseTileLattice lattice, SparseTileChannel channel, float3 index, bool cubic)
{
    if (lattice.tileCount == 0u)
        return channel.background;

    const int taps = cubic ? 4 : 2;
    const float3 fl = floor(index);
    const float3 tile = floor(fl / float(kSparseTileDim));
    if (!(abs(tile.x) <= kSparseTileStencilTileLimit) || !(abs(tile.y) <= kSparseTileStencilTileLimit)
        || !(abs(tile.z) <= kSparseTileStencilTileLimit))
        return channel.background;
    int3 baseTile = int3(int(tile.x), int(tile.y), int(tile.z));
    int3 base = int3(fl - tile * float(kSparseTileDim)) - (cubic ? int3(1, 1, 1) : int3(0, 0, 0));
    for (int a = 0; a < 3; ++a) {
        if (base[a] < 0) {
            base[a] += kSparseTileDim;
            baseTile[a] -= 1;
        }
    }
    const float3 t = index - fl;
    const SparseTileStencil s = sparseTileStencil(lattice, baseTile, base, taps);

    if (!cubic) {
        float yz[2];
        for (int x = 0; x < 2; ++x) {
            const int i = base.x + x;
            const float v00 = sparseTileTap(s, channel, int3(i, base.y, base.z));
            const float v01 = sparseTileTap(s, channel, int3(i, base.y, base.z + 1));
            const float v10 = sparseTileTap(s, channel, int3(i, base.y + 1, base.z));
            const float v11 = sparseTileTap(s, channel, int3(i, base.y + 1, base.z + 1));
            yz[x] = sparseTileLerp(sparseTileLerp(v00, v01, t.z), sparseTileLerp(v10, v11, t.z), t.y);
        }
        return sparseTileLerp(yz[0], yz[1], t.x);
    }

    float yz[4];
    for (int x = 0; x < 4; ++x) {
        float z[4];
        for (int y = 0; y < 4; ++y) {
            const int3 at = int3(base.x + x, base.y + y, base.z);
            z[y] = sparseTileMonotoneCubic(sparseTileTap(s, channel, at),
                                           sparseTileTap(s, channel, at + int3(0, 0, 1)),
                                           sparseTileTap(s, channel, at + int3(0, 0, 2)),
                                           sparseTileTap(s, channel, at + int3(0, 0, 3)),
                                           t.z);
        }
        yz[x] = sparseTileMonotoneCubic(z[0], z[1], z[2], z[3], t.y);
    }
    return sparseTileMonotoneCubic(yz[0], yz[1], yz[2], yz[3], t.x);
}

float3 sparseTileOrigin(SparseTileGeometry g)
{
    return float3(g.originX, g.originY, g.originZ);
}

float3 sparseTileWorldToIndex(SparseTileGeometry g, float3 world)
{
    return (world - sparseTileOrigin(g)) / g.voxelSize;
}

float3 sparseTileIndexToWorld(SparseTileGeometry g, float3 index)
{
    return sparseTileOrigin(g) + index * g.voxelSize;
}

// Continuous velocity voxel index, voxel centres on integers.
float3 sparseTileWorldToVelocityIndex(SparseTileGeometry g, float3 world)
{
    return (world - sparseTileOrigin(g) + 0.5 * g.voxelSize) / g.velocityVoxelSize - 0.5;
}

float3 sparseTileVelocityIndexToWorld(SparseTileGeometry g, float3 index)
{
    return sparseTileOrigin(g) - 0.5 * g.voxelSize + (index + 0.5) * g.velocityVoxelSize;
}

// The world-space sampler of a scalar or vector component.
float sparseTileSampleWorld(SparseTileGeometry g, SparseTileLattice lattice, SparseTileChannel channel, float3 world,
                            bool cubic)
{
    return sparseTileSample(lattice, channel, sparseTileWorldToIndex(g, world), cubic);
}

// The MAC velocity at a world position: each component interpolated on its own face lattice, the
// a-component of velocity voxel v sitting on the voxel's lower a-face.
float3 sparseTileSampleVelocity(SparseTileGeometry g, SparseTileLattice velocity, StructuredBuffer<float> vx,
                                StructuredBuffer<float> vy, StructuredBuffer<float> vz, float3 background, float3 world,
                                bool cubic)
{
    const float3 q = sparseTileWorldToVelocityIndex(g, world);
    SparseTileChannel cx = { vx, 1u, 0u, background.x };
    SparseTileChannel cy = { vy, 1u, 0u, background.y };
    SparseTileChannel cz = { vz, 1u, 0u, background.z };
    return float3(sparseTileSample(velocity, cx, float3(q.x + 0.5, q.y, q.z), cubic),
                  sparseTileSample(velocity, cy, float3(q.x, q.y + 0.5, q.z), cubic),
                  sparseTileSample(velocity, cz, float3(q.x, q.y, q.z + 0.5), cubic));
}

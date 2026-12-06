// NanoVDB grids in a word buffer, as Engine/Geo/NanoVdbUpload.cpp packs them: each grid starts at a
// byte offset, a multiple of 32, of one RWStructuredBuffer<uint>. They are read through PNanoVDB
// and sampled as openvdb::tools::BoxSampler samples the OpenVDB grids they were converted from:
// the same eight voxel values, background and tile values included, interpolated in the same
// order, so a sample differs from the CPU's only by the float world-to-index transform.
//
// Lavapipe inlines every function and compiles a kernel the first time it runs, inside the
// submit's timeout, so a sample here is kept small: each level of the tree walk is written once
// and the eight corners are read in a loop, where PNanoVDB's accessor repeats its lower walk
// three times per lookup and an unrolled sample repeats that eight times.

#define PNANOVDB_HLSL
#define PNANOVDB_BUF_HLSL_RW
#include "/home/bosley/git/Natron/.worktrees/m409/libs/nanovdb/nanovdb/PNanoVDB.h"

pnanovdb_grid_handle_t nanoVdbGrid(uint byteOffset)
{
    pnanovdb_grid_handle_t grid;
    grid.address.byte_offset = byteOffset;
    return grid;
}

// The grid's index-space position of world, by the float copy of its affine map.
float3 nanoVdbWorldToIndex(RWStructuredBuffer<uint> buf, uint grid, float3 world)
{
    return pnanovdb_grid_world_to_indexf(buf, nanoVdbGrid(grid), world);
}

// BoxSampler's lerp: (b - a) * w is rounded before a is added, never fused.
float nanoVdbLerp(float a, float b, float w)
{
    const float t = (b - a) * w;
    return a + t;
}

float3 nanoVdbLerp3(float3 a, float3 b, float w)
{
    return float3(nanoVdbLerp(a.x, b.x, w), nanoVdbLerp(a.y, b.y, w), nanoVdbLerp(a.z, b.z, w));
}

// A read accessor of the grid at byte offset grid. Kept across samples of one grid, it starts the
// next lookup at the deepest node it shares with the last, as PNanoVDB's accessor does.
pnanovdb_readaccessor_t nanoVdbAccessor(RWStructuredBuffer<uint> buf, uint grid)
{
    pnanovdb_readaccessor_t acc;
    pnanovdb_readaccessor_init(acc, pnanovdb_tree_get_root(buf, pnanovdb_grid_get_tree(buf, nanoVdbGrid(grid))));
    return acc;
}

// pnanovdb_readaccessor_get_value_address(): the same address and the same accessor updates.
[noinline]
pnanovdb_address_t nanoVdbValueAddress(pnanovdb_grid_type_t type, RWStructuredBuffer<uint> buf, inout pnanovdb_readaccessor_t acc, int3 ijk)
{
    const int dirty = pnanovdb_readaccessor_computedirty(acc, ijk);
    uint level = 3u;
    if (pnanovdb_readaccessor_iscached0(acc, dirty))
        level = 0u;
    else if (pnanovdb_readaccessor_iscached1(acc, dirty))
        level = 1u;
    else if (pnanovdb_readaccessor_iscached2(acc, dirty))
        level = 2u;
    if (level == 3u)
    {
        const pnanovdb_root_tile_handle_t tile = pnanovdb_root_find_tile(type, buf, acc.root, ijk);
        if (pnanovdb_address_is_null(tile.address))
            return pnanovdb_address_offset(acc.root.address, PNANOVDB_GRID_TYPE_GET(type, root_off_background));
        if (pnanovdb_int64_is_zero(pnanovdb_root_tile_get_child(buf, tile)))
            return pnanovdb_address_offset(tile.address, PNANOVDB_GRID_TYPE_GET(type, root_tile_off_value));
        acc.upper = pnanovdb_root_get_child(type, buf, acc.root, tile);
        acc.key = ijk;
        level = 2u;
    }
    if (level == 2u)
    {
        const uint n = pnanovdb_upper_coord_to_offset(ijk);
        if (!pnanovdb_upper_get_child_mask(buf, acc.upper, n))
            return pnanovdb_upper_get_table_address(type, buf, acc.upper, n);
        acc.lower = pnanovdb_upper_get_child(type, buf, acc.upper, n);
        acc.key = ijk;
        level = 1u;
    }
    if (level == 1u)
    {
        const uint n = pnanovdb_lower_coord_to_offset(ijk);
        if (!pnanovdb_lower_get_child_mask(buf, acc.lower, n))
            return pnanovdb_lower_get_table_address(type, buf, acc.lower, n);
        acc.leaf = pnanovdb_lower_get_child(type, buf, acc.lower, n);
        acc.key = ijk;
    }
    return pnanovdb_leaf_get_table_address(type, buf, acc.leaf, pnanovdb_leaf_coord_to_offset(ijk));
}

// The corner c, bits zyx, of the voxel cube at ijk.
int3 nanoVdbCorner(int3 ijk, uint c)
{
    return ijk + int3(int((c >> 2u) & 1u), int((c >> 1u) & 1u), int(c & 1u));
}

// The float grid through its accessor acc, trilinearly interpolated at index-space position xyz.
float nanoVdbSampleFloatIndex(RWStructuredBuffer<uint> buf, inout pnanovdb_readaccessor_t acc, float3 xyz)
{
    const float3 lo = floor(xyz);
    const float3 uvw = xyz - lo;
    const int3 ijk = int3(lo);
    float v[8];
    [loop]
    for (uint c = 0u; c < 8u; ++c)
        v[c] = pnanovdb_read_float(buf, nanoVdbValueAddress(PNANOVDB_GRID_TYPE_FLOAT, buf, acc, nanoVdbCorner(ijk, c)));
    return nanoVdbLerp(nanoVdbLerp(nanoVdbLerp(v[0], v[1], uvw.z), nanoVdbLerp(v[2], v[3], uvw.z), uvw.y),
                       nanoVdbLerp(nanoVdbLerp(v[4], v[5], uvw.z), nanoVdbLerp(v[6], v[7], uvw.z), uvw.y),
                       uvw.x);
}

// The vector grid through its accessor acc, trilinearly interpolated at index-space position xyz.
float3 nanoVdbSampleVec3Index(RWStructuredBuffer<uint> buf, inout pnanovdb_readaccessor_t acc, float3 xyz)
{
    const float3 lo = floor(xyz);
    const float3 uvw = xyz - lo;
    const int3 ijk = int3(lo);
    float3 v[8];
    [loop]
    for (uint c = 0u; c < 8u; ++c)
        v[c] = pnanovdb_read_vec3(buf, nanoVdbValueAddress(PNANOVDB_GRID_TYPE_VEC3F, buf, acc, nanoVdbCorner(ijk, c)));
    return nanoVdbLerp3(nanoVdbLerp3(nanoVdbLerp3(v[0], v[1], uvw.z), nanoVdbLerp3(v[2], v[3], uvw.z), uvw.y),
                        nanoVdbLerp3(nanoVdbLerp3(v[4], v[5], uvw.z), nanoVdbLerp3(v[6], v[7], uvw.z), uvw.y),
                        uvw.x);
}

// geoSdfFieldDistance(): the distance grid at byte offset grid, through its accessor acc, at world
// position world.
float nanoVdbSampleFloat(RWStructuredBuffer<uint> buf, uint grid, inout pnanovdb_readaccessor_t acc, float3 world)
{
    return nanoVdbSampleFloatIndex(buf, acc, nanoVdbWorldToIndex(buf, grid, world));
}

// The surface velocity grid at byte offset grid, through its accessor acc, at world position
// world, as GeoSdfCollide's VelocityReader reads it.
float3 nanoVdbSampleVec3(RWStructuredBuffer<uint> buf, uint grid, inout pnanovdb_readaccessor_t acc, float3 world)
{
    return nanoVdbSampleVec3Index(buf, acc, nanoVdbWorldToIndex(buf, grid, world));
}

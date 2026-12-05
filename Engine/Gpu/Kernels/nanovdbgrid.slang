// NanoVDB grids in a word buffer, as Engine/Geo/NanoVdbUpload.cpp packs them: each grid starts at a
// byte offset, a multiple of 32, of one RWStructuredBuffer<uint>. They are read through PNanoVDB
// and sampled as openvdb::tools::BoxSampler samples the OpenVDB grids they were converted from:
// the same eight voxel values, background and tile values included, interpolated in the same
// order, so a sample differs from the CPU's only by the float world-to-index transform.

#define PNANOVDB_HLSL
#define PNANOVDB_BUF_HLSL_RW
#include "../../../libs/nanovdb/nanovdb/PNanoVDB.h"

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

pnanovdb_readaccessor_t nanoVdbAccessor(RWStructuredBuffer<uint> buf, uint grid)
{
    pnanovdb_readaccessor_t acc;
    pnanovdb_readaccessor_init(acc, pnanovdb_tree_get_root(buf, pnanovdb_grid_get_tree(buf, nanoVdbGrid(grid))));
    return acc;
}

float nanoVdbFloatAt(RWStructuredBuffer<uint> buf, inout pnanovdb_readaccessor_t acc, int3 ijk)
{
    return pnanovdb_read_float(buf, pnanovdb_readaccessor_get_value_address(PNANOVDB_GRID_TYPE_FLOAT, buf, acc, ijk));
}

float3 nanoVdbVec3At(RWStructuredBuffer<uint> buf, inout pnanovdb_readaccessor_t acc, int3 ijk)
{
    return pnanovdb_read_vec3(buf, pnanovdb_readaccessor_get_value_address(PNANOVDB_GRID_TYPE_VEC3F, buf, acc, ijk));
}

// The float grid at its byte offset grid, trilinearly interpolated at index-space position xyz.
float nanoVdbSampleFloatIndex(RWStructuredBuffer<uint> buf, uint grid, float3 xyz)
{
    const float3 lo = floor(xyz);
    const float3 uvw = xyz - lo;
    const int3 ijk = int3(lo);
    pnanovdb_readaccessor_t acc = nanoVdbAccessor(buf, grid);
    const float v000 = nanoVdbFloatAt(buf, acc, ijk);
    const float v001 = nanoVdbFloatAt(buf, acc, ijk + int3(0, 0, 1));
    const float v011 = nanoVdbFloatAt(buf, acc, ijk + int3(0, 1, 1));
    const float v010 = nanoVdbFloatAt(buf, acc, ijk + int3(0, 1, 0));
    const float v100 = nanoVdbFloatAt(buf, acc, ijk + int3(1, 0, 0));
    const float v101 = nanoVdbFloatAt(buf, acc, ijk + int3(1, 0, 1));
    const float v111 = nanoVdbFloatAt(buf, acc, ijk + int3(1, 1, 1));
    const float v110 = nanoVdbFloatAt(buf, acc, ijk + int3(1, 1, 0));
    return nanoVdbLerp(nanoVdbLerp(nanoVdbLerp(v000, v001, uvw.z), nanoVdbLerp(v010, v011, uvw.z), uvw.y),
                       nanoVdbLerp(nanoVdbLerp(v100, v101, uvw.z), nanoVdbLerp(v110, v111, uvw.z), uvw.y),
                       uvw.x);
}

// The vector grid at its byte offset grid, trilinearly interpolated at index-space position xyz.
float3 nanoVdbSampleVec3Index(RWStructuredBuffer<uint> buf, uint grid, float3 xyz)
{
    const float3 lo = floor(xyz);
    const float3 uvw = xyz - lo;
    const int3 ijk = int3(lo);
    pnanovdb_readaccessor_t acc = nanoVdbAccessor(buf, grid);
    const float3 v000 = nanoVdbVec3At(buf, acc, ijk);
    const float3 v001 = nanoVdbVec3At(buf, acc, ijk + int3(0, 0, 1));
    const float3 v011 = nanoVdbVec3At(buf, acc, ijk + int3(0, 1, 1));
    const float3 v010 = nanoVdbVec3At(buf, acc, ijk + int3(0, 1, 0));
    const float3 v100 = nanoVdbVec3At(buf, acc, ijk + int3(1, 0, 0));
    const float3 v101 = nanoVdbVec3At(buf, acc, ijk + int3(1, 0, 1));
    const float3 v111 = nanoVdbVec3At(buf, acc, ijk + int3(1, 1, 1));
    const float3 v110 = nanoVdbVec3At(buf, acc, ijk + int3(1, 1, 0));
    return nanoVdbLerp3(nanoVdbLerp3(nanoVdbLerp3(v000, v001, uvw.z), nanoVdbLerp3(v010, v011, uvw.z), uvw.y),
                        nanoVdbLerp3(nanoVdbLerp3(v100, v101, uvw.z), nanoVdbLerp3(v110, v111, uvw.z), uvw.y),
                        uvw.x);
}

// geoSdfFieldDistance(): the distance grid at world position world.
float nanoVdbSampleFloat(RWStructuredBuffer<uint> buf, uint grid, float3 world)
{
    return nanoVdbSampleFloatIndex(buf, grid, nanoVdbWorldToIndex(buf, grid, world));
}

// The surface velocity grid at world position world, as GeoSdfCollide's VelocityReader reads it.
float3 nanoVdbSampleVec3(RWStructuredBuffer<uint> buf, uint grid, float3 world)
{
    return nanoVdbSampleVec3Index(buf, grid, nanoVdbWorldToIndex(buf, grid, world));
}

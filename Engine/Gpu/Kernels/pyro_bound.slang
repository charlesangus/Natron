// The bound control weight on the GPU: a mirror of pyroBoundWeight() and pyroVoxelIndexAlongAxis()
// in Engine/Geo/Pyro/PyroControlField.cpp, evaluating the same float expressions. Compile importers
// with -fp-mode precise, as the C++ fuses nothing. Every function has one return because lavapipe
// miscompiles early returns inside inlined helpers.
//
// A module: kernels import it, and it declares no bindings and no entry points.

import sparse_tiles;

// The index along `axis` of voxel `offset` of the tile at `tile`.
int pyroBoundVoxelIndex(int3 tile, uint offset, int axis)
{
    const int3 local = int3(int(offset >> 6u), int((offset >> 3u) & 7u), int(offset & 7u));
    const int3 ijk = tile * kSparseTileDim + local;
    const int index = (axis == 0) ? ijk.x : ((axis == 1) ? ijk.y : ijk.z);
    return index;
}

// pyroRemapLinear() then pyroRampAt(); the ramp is offset | (count << 16) into `samples`, count 0
// meaning the linear remap.
float pyroBoundRemap(StructuredBuffer<float> samples, uint ramp, float low, float invRange, bool isStep, float value)
{
    const float t = isStep ? ((value >= low) ? 1.0 : 0.0) : clamp((value - low) * invRange, 0.0, 1.0);
    const uint n = ramp >> 16u;
    const uint offset = ramp & 0xffffu;
    float r = t;
    if (n == 1u) {
        r = samples[offset];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = samples[offset + i0] * (1.0 - f) + samples[offset + i0 + 1u] * f;
    }
    return r;
}

// The centre coordinate origin + index * voxelSize, as sparseTileIndexToWorld() computes it on one axis.
float pyroBoundWeight(StructuredBuffer<float> samples, uint ramp, float origin, float voxelSize, float low, float invRange,
                      bool isStep, int voxelIndex)
{
    const float coordinate = origin + float(voxelIndex) * voxelSize;
    return pyroBoundRemap(samples, ramp, low, invRange, isStep, coordinate);
}

// pyroBoundWeightAtIndex(): as pyroBoundWeight() at a fractional index, such as that of a velocity face.
float pyroBoundWeightAtIndex(StructuredBuffer<float> samples, uint ramp, float origin, float voxelSize, float low,
                             float invRange, bool isStep, float index)
{
    const float coordinate = origin + index * voxelSize;
    return pyroBoundRemap(samples, ramp, low, invRange, isStep, coordinate);
}

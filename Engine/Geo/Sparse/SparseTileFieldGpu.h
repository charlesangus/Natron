/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Engine_Geo_Sparse_SparseTileFieldGpu_h
#define Engine_Geo_Sparse_SparseTileFieldGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include <cstdint>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Gpu/GpuBufferPool.h"

namespace gpu {
class GpuRecordContext;
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief sparse_tiles.slang's SparseTileGeometry, for a kernel's push constants. The origin is
 * rounded to float, so a kernel far from the origin should work in index space.
 **/
struct SparseTileGpuGeometry {
    float originX = 0.f;
    float originY = 0.f;
    float originZ = 0.f;
    float voxelSize = 1.f;
    float velocityVoxelSize = 1.f;
};

static_assert(sizeof(SparseTileGpuGeometry) == 5 * sizeof(float), "pushed as five floats");

/**
 * @brief A device copy of a SparseTileField, in buffers from the runtime's pool, laid out as
 * sparse_tiles.slang reads it: every array of the CPU field byte for byte, the tile coordinates as
 * packed int32 triples and the neighbour table as 27 int32 per slot, for the scalar lattice and for
 * the velocity lattice. A lattice without tiles still gets bindable buffers, so kernels bind the
 * same set whatever the active set holds.
 **/
class SparseTileFieldGpu {
public:
    SparseTileFieldGpu() = default;

    SparseTileFieldGpu(const SparseTileFieldGpu&) = delete;

    SparseTileFieldGpu& operator=(const SparseTileFieldGpu&) = delete;

    /** @brief The device bytes upload() needs for @p field, before the pool rounds them up. */
    static std::uint64_t deviceBytes(const SparseTileField& field);

    /**
     * @brief Whether @p status refused a field for lack of device memory: the pool's budget, the
     * device's memory, or one array past the largest buffer a kernel may bind. The caller runs the
     * step on the CPU instead.
     **/
    static bool isOutOfDeviceMemory(const gpu::GpuStatus& status);

    /**
     * @brief Replaces the device copy with @p field's topology and every field's values and waits
     * for the transfers. A field that does not fit fails with VK_ERROR_OUT_OF_DEVICE_MEMORY (see
     * isOutOfDeviceMemory()); on any failure the object is left empty.
     **/
    gpu::GpuStatus upload(gpu::GpuRuntime& runtime,
                          const SparseTileField& field);

    /**
     * @brief Copies every field's device values back into @p field, which must hold the topology
     * and the fields of the last upload(): a field whose active set was assigned since, even to
     * the same tiles, is refused. Waits for the transfers.
     **/
    gpu::GpuStatus download(gpu::GpuRuntime& runtime,
                            SparseTileField& field) const;

    /** @brief Returns every buffer to the pool. */
    void release();

    bool isUploaded() const { return static_cast<bool>(_coords); }

    std::uint32_t tileCount() const { return _tileCount; }

    std::uint32_t velocityTileCount() const { return _velocityTileCount; }

    int scalarFieldCount() const { return static_cast<int>(_scalars.size()); }

    int vectorFieldCount() const { return static_cast<int>(_vectors.size()); }

    int staggeredFieldCount() const { return static_cast<int>(_staggered.size() / 3); }

    const SparseTileGpuGeometry& geometry() const { return _geometry; }

    // The buffers, valid while isUploaded(). Kernels may write the field arrays in place.

    gpu::GpuBuffer& coords() const { return _coords.buffer(); }

    gpu::GpuBuffer& neighbours() const { return _neighbours.buffer(); }

    gpu::GpuBuffer& velocityCoords() const { return _velocityCoords.buffer(); }

    gpu::GpuBuffer& velocityNeighbours() const { return _velocityNeighbours.buffer(); }

    gpu::GpuBuffer& scalarData(int field) const { return _scalars[static_cast<std::size_t>(field)].buffer(); }

    gpu::GpuBuffer& vectorData(int field) const { return _vectors[static_cast<std::size_t>(field)].buffer(); }

    gpu::GpuBuffer& velocityData(int axis) const { return _velocity[static_cast<std::size_t>(axis)].buffer(); }

    gpu::GpuBuffer& staggeredData(int field,
                                  int axis) const
    {
        return _staggered[static_cast<std::size_t>(field) * 3 + static_cast<std::size_t>(axis)].buffer();
    }

private:
    std::uint32_t _tileCount = 0;
    std::uint32_t _velocityTileCount = 0;
    std::uint64_t _topologyIdentity = 0;
    std::uint64_t _velocityTopologyIdentity = 0;
    SparseTileGpuGeometry _geometry;
    gpu::GpuBufferHandle _coords;
    gpu::GpuBufferHandle _neighbours;
    gpu::GpuBufferHandle _velocityCoords;
    gpu::GpuBufferHandle _velocityNeighbours;
    std::vector<gpu::GpuBufferHandle> _scalars;
    std::vector<gpu::GpuBufferHandle> _vectors;
    gpu::GpuBufferHandle _velocity[3];
    // Three component buffers per staggered field, field after field.
    std::vector<gpu::GpuBufferHandle> _staggered;
};

/**
 * @brief Records the compaction of @p count uint32 flags: the index of every non-zero flag, in
 * ascending order, into the start of @p indices, and how many there are into the first word of
 * @p activeCount. indices must hold @p count words; count must be below 2^31. Writes earlier
 * dispatches made to @p flags are ordered before it, and its results before later dispatches. Takes
 * a scratch buffer of about count words from the context.
 **/
gpu::GpuStatus sparseTileCompact(gpu::GpuRecordContext& ctx,
                                 const gpu::GpuBuffer& flags,
                                 std::uint32_t count,
                                 const gpu::GpuBuffer& indices,
                                 const gpu::GpuBuffer& activeCount);

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Geo_Sparse_SparseTileFieldGpu_h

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

#ifndef Engine_Geo_NanoVdbUpload_h
#define Engine_Geo_NanoVdbUpload_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoVDB.h"

namespace gpu {
class GpuBuffer;
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

enum NanoVdbGridTypeEnum {
    eNanoVdbGridFloat = 0,
    eNanoVdbGridVec3f,
};

/**
 * @brief A NanoVDB copy of an OpenVDB grid of floats or float vectors, its whole buffer as 32-bit
 * words. Every value is the source's, inactive voxels, tiles and the background included, and its
 * affine map is the source's linear transform, so nanovdbgrid.slang samples it as
 * openvdb::tools::BoxSampler samples the source. The words start on NanoVDB's 32-byte alignment,
 * so the CPU can read them in place as a nanovdb::NanoGrid. Immutable.
 **/
class NanoVdbGrid {
public:
    NanoVdbGrid(NanoVdbGridTypeEnum type,
                const std::vector<std::uint32_t>& words);
    // Copies bytes bytes from data, zero-padded to a whole word.
    NanoVdbGrid(NanoVdbGridTypeEnum type,
                const void* data,
                std::size_t bytes);

    NanoVdbGrid(const NanoVdbGrid&) = delete;
    NanoVdbGrid& operator=(const NanoVdbGrid&) = delete;

    NanoVdbGridTypeEnum type() const { return _type; }

    std::span<const std::uint32_t> words() const { return std::span<const std::uint32_t>(_words.get(), _count); }

    std::size_t byteSize() const { return _count * sizeof(std::uint32_t); }

private:
    struct AlignedDelete {
        void operator()(std::uint32_t* words) const;
    };

    void allocate(std::size_t count);

    NanoVdbGridTypeEnum _type;
    std::unique_ptr<std::uint32_t[], AlignedDelete> _words;
    std::size_t _count = 0;
};

/**
 * @brief The NanoVDB copy of @p grid, an openvdb::FloatGrid or openvdb::Vec3SGrid, or a float
 * copy of an openvdb::DoubleGrid or openvdb::HalfGrid. Null with @p error set for another value
 * type or a transform that is not linear, which NanoVDB's affine map cannot hold.
 **/
std::shared_ptr<const NanoVdbGrid> nanoVdbConvert(const GeoVDBGridBaseConstPtr& grid,
                                                  std::string* error);

/**
 * @brief NanoVDB grids in one device word buffer, each at a byte offset that is a multiple of 32:
 * the layout nanovdbgrid.slang reads, a grid named by its offset. The grids stay held, so the
 * offsets stay theirs. Drop it before the runtime is recreated.
 **/
class NanoVdbDeviceGrids {
public:
    // The offset of a null grid; nothing is uploaded for it.
    static constexpr std::uint32_t kNoGrid = 0xffffffffu;

    ~NanoVdbDeviceGrids();

    NanoVdbDeviceGrids(const NanoVdbDeviceGrids&) = delete;
    NanoVdbDeviceGrids& operator=(const NanoVdbDeviceGrids&) = delete;

    /**
     * @brief Uploads @p grids, in order, and waits for the upload. Null with @p error set when the
     * device has no room or the grids together exceed a storage buffer or 32-bit byte addressing.
     **/
    static std::unique_ptr<NanoVdbDeviceGrids> upload(gpu::GpuRuntime& runtime,
                                                      std::span<const std::shared_ptr<const NanoVdbGrid>> grids,
                                                      std::string* error);

    /** @brief Whether this holds exactly @p grids, in order: an upload of them can be reused. */
    bool holds(std::span<const std::shared_ptr<const NanoVdbGrid>> grids) const;

    gpu::GpuBuffer* buffer() const;

    /** @brief The byte offset of grid @p index of the upload, or kNoGrid for a null one. */
    std::uint32_t offset(std::size_t index) const;

private:
    struct Impl;

    NanoVdbDeviceGrids();

    std::unique_ptr<Impl> _imp;
};

/**
 * @brief Uploads of NanoVDB grids kept from one recording to the next, so grids that stay the
 * same, as those of a still collider do, are uploaded once. Keeps the kCapacity most recently
 * used. Every cache lets go of a runtime's uploads when that runtime is lost or torn down.
 * Thread-safe.
 **/
class NanoVdbDeviceGridCache {
public:
    static constexpr std::size_t kCapacity = 8;

    NanoVdbDeviceGridCache();
    ~NanoVdbDeviceGridCache();

    NanoVdbDeviceGridCache(const NanoVdbDeviceGridCache&) = delete;
    NanoVdbDeviceGridCache& operator=(const NanoVdbDeviceGridCache&) = delete;

    /**
     * @brief The upload of @p grids, in order, on @p runtime: the kept one, or a new one, kept.
     * Null with @p error set when NanoVdbDeviceGrids::upload() fails. A recording that uses it
     * must hold it, since the cache may drop it at any time.
     **/
    std::shared_ptr<NanoVdbDeviceGrids> find(gpu::GpuRuntime& runtime,
                                             std::span<const std::shared_ptr<const NanoVdbGrid>> grids,
                                             std::string* error);

    void clear();

    /** @brief The uploads find() has made. */
    std::uint64_t uploadCount() const;

    struct Shared;

private:
    std::shared_ptr<Shared> _shared;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_NanoVdbUpload_h

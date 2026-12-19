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

#ifndef Engine_Geo_Pyro_PyroSideInputCache_h
#define Engine_Geo_Pyro_PyroSideInputCache_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * The geometry a microsolver reads besides the simulation, such as force volumes or control
 * fields: an input of a microsolver node, which PyroSolver evaluates at the frame it solves, under
 * its own render context, and converts onto the simulation's tiles. A static input is evaluated,
 * converted and uploaded once however many frames and substeps read it.
 */

/**
 * @brief A side input's detail at one frame and its VDB primitives on a simulation's tiles. Shared
 * by the steps of a frame; immutable but for the device copy, which is made on first use.
 **/
class PyroSideInputTiles {
public:
    PyroSideInputTiles(GeoDetailConstPtr detail,
                       SparseTileField field);

    PyroSideInputTiles(const PyroSideInputTiles&) = delete;
    PyroSideInputTiles& operator=(const PyroSideInputTiles&) = delete;

    /** @brief The evaluated detail; null for an input that is not connected. */
    const GeoDetailConstPtr& detail() const { return _detail; }

    /** @brief As pyroSideInputToTiles() made it. */
    const SparseTileField& field() const { return _field; }

    /** @brief The bytes the host tiles hold. */
    std::size_t hostBytes() const;

#ifdef NATRON_HAVE_GPU
    /**
     * @brief The upload of field(), made by the first call and kept until this object goes; on
     * failure, which a later call retries, @p device is left null. MT-safe.
     **/
    gpu::GpuStatus device(gpu::GpuRuntime& runtime,
                          const SparseTileFieldGpu** device) const;

    /** @brief How many uploads device() made. */
    int uploadCount() const;
#endif

private:
    GeoDetailConstPtr _detail;
    SparseTileField _field;
#ifdef NATRON_HAVE_GPU
    mutable std::mutex _deviceMutex;
    mutable SparseTileFieldGpu _device;
    mutable int _uploads = 0;
#endif
};

using PyroSideInputTilesConstPtr = std::shared_ptr<const PyroSideInputTiles>;

/**
 * @brief Converts the VDB primitives of @p detail onto @p like's lattice and active tiles, in the
 * same slots: a Float grid becomes a scalar field and a Vec3f grid a vector field, named after the
 * primitive, with the grid's background; the first primitive of a name wins and other primitives
 * are left out. Values outside @p like's tiles are dropped. False with @p error set when a grid
 * cannot be read onto the lattice.
 **/
bool pyroSideInputToTiles(const GeoDetail& detail,
                          const SparseTileField& like,
                          SparseTileField* out,
                          std::string* error) WARN_UNUSED_RETURN;

enum class PyroSideInputStatus {
    eOk,
    eAborted,
    eFailed,
};

/**
 * @brief Side inputs as converted for one simulation. An entry is found again by the input's
 * content hash, the frame when the input varies over time, the view, the render context the input
 * reads, and the lattice and topology identity of the field it was converted for. MT-safe.
 *
 * Memory stays bounded: trim() drops what was not asked for since the last trim(), and past
 * maxEntries the least recently used entry goes. An entry's host tiles and device buffers free
 * when the cache drops it and no step holds it any longer; the GPU runtime's buffer pool must
 * outlive the cache.
 **/
class PyroSideInputCache {
public:
    explicit PyroSideInputCache(std::size_t maxEntries = 64);
    ~PyroSideInputCache();

    PyroSideInputCache(const PyroSideInputCache&) = delete;
    PyroSideInputCache& operator=(const PyroSideInputCache&) = delete;

    /**
     * @brief @p input's detail at @p frame and its tiles on @p like, from the cache or else
     * evaluated with evaluateGeometry() under @p context, the solver's render context, and
     * converted. @p byPassCache also skips this cache and replaces its entry. A null or
     * non-geometry @p input gives tiles with a null detail and no fields. On failure @p tiles is
     * null, with @p error set unless the evaluation was aborted.
     **/
    PyroSideInputStatus get(const EffectInstancePtr& input,
                            double frame,
                            ViewIdx view,
                            bool byPassCache,
                            const RenderContextPtr& context,
                            const SparseTileField& like,
                            PyroSideInputTilesConstPtr* tiles,
                            std::string* error);

    /** @brief Drops every entry get() has not returned since the previous trim(). */
    void trim();

    void clear();

    std::size_t entryCount() const;

    /** @brief How many details get() converted to tiles since the cache was made. */
    std::uint64_t conversionCount() const;

private:
    struct Key {
        U64 contentHash = 0;
        bool timeVarying = false;
        double frame = 0.;
        int view = 0;
        U64 contextKey = 0;
        double voxelSize = 0.;
        std::array<double, 3> origin = { 0., 0., 0. };
        double velocityVoxelScale = 0.;
        std::uint64_t topology = 0;

        bool operator==(const Key& other) const = default;
    };

    struct Entry {
        Key key;
        PyroSideInputTilesConstPtr tiles;
        std::uint64_t lastUse = 0;
        bool usedSinceTrim = false;
    };

    void insertLocked(const Key& key,
                      const PyroSideInputTilesConstPtr& tiles);

    const std::size_t _maxEntries;
    mutable std::mutex _mutex;
    std::vector<Entry> _entries;
    std::uint64_t _clock = 0;
    std::uint64_t _conversions = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroSideInputCache_h

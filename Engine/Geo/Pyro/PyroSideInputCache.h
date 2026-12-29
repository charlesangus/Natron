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
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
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
 * by the steps of a frame; immutable but for the device copies, which are made on first use.
 **/
class PyroSideInputTiles {
public:
    PyroSideInputTiles(GeoDetailConstPtr detail,
                       SparseTileField field);
    ~PyroSideInputTiles();

    PyroSideInputTiles(const PyroSideInputTiles&) = delete;
    PyroSideInputTiles& operator=(const PyroSideInputTiles&) = delete;

    /** @brief The evaluated detail; null for an input that is not connected. */
    const GeoDetailConstPtr& detail() const { return _detail; }

    /** @brief As pyroSideInputToTiles() made it. */
    const SparseTileField& field() const { return _field; }

    /** @brief The host bytes held: the tiles, and the detail as GeoDetail::getSizeInBytes() counts it. */
    std::uint64_t hostBytes() const { return _hostBytes; }

    /** @brief The device bytes the uploads made so far hold. MT-safe. */
    std::uint64_t deviceBytes() const { return _deviceBytes.load(std::memory_order_relaxed); }

#ifdef NATRON_HAVE_GPU
    /**
     * @brief The upload of field() to @p runtime's device as it is now, made by the first call for
     * that runtime and generation and kept until this object goes. A failed upload leaves @p device
     * null and is not remembered, so each call that finds no upload makes one. Each runtime passed
     * here must outlive this object, which holds no reference to it.
     * MT-safe.
     **/
    gpu::GpuStatus device(gpu::GpuRuntime& runtime,
                          const SparseTileFieldGpu** device) const;

    /** @brief How many uploads device() made. */
    int uploadCount() const;
#endif

private:
    GeoDetailConstPtr _detail;
    SparseTileField _field;
    std::uint64_t _hostBytes = 0;
    mutable std::atomic<std::uint64_t> _deviceBytes { 0 };
#ifdef NATRON_HAVE_GPU
    struct DeviceCopy {
        const gpu::GpuRuntime* runtime = nullptr;
        std::uint64_t generation = 0;
        std::unique_ptr<SparseTileFieldGpu> device;
    };

    mutable std::mutex _deviceMutex;
    mutable std::vector<DeviceCopy> _devices;
    mutable int _uploads = 0;
#endif
};

using PyroSideInputTilesConstPtr = std::shared_ptr<const PyroSideInputTiles>;

enum class PyroSideInputStatus {
    eOk,
    eAborted,
    eFailed,
};

/**
 * @brief Converts the VDB primitives of @p detail onto @p like's lattice and active tiles, in the
 * same slots: a Float grid becomes a scalar field and a Vec3f grid a vector field, named after the
 * primitive, with the grid's background; the first primitive of a name wins and other primitives
 * are left out. Values outside @p like's tiles are dropped. eFailed with @p error set when a grid
 * cannot be read onto the lattice; eAborted, leaving @p out alone, once @p aborted, polled on the
 * calling thread before each grid, returns true.
 **/
PyroSideInputStatus pyroSideInputToTiles(const GeoDetail& detail,
                                         const SparseTileField& like,
                                         SparseTileField* out,
                                         std::string* error,
                                         const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

/** @brief The default host budget of a PyroSideInputCache: a quarter of the machine's RAM. */
std::uint64_t pyroSideInputDefaultHostBytes();

struct PyroSideInputCacheLimits {
    std::size_t maxEntries = 64;
    std::uint64_t maxHostBytes = pyroSideInputDefaultHostBytes();
    // Unbounded by default: the GPU buffer pool's own budget refuses uploads past it, and the step
    // then solves on the CPU.
    std::uint64_t maxDeviceBytes = std::numeric_limits<std::uint64_t>::max();
};

/**
 * @brief Side inputs as converted for one simulation. An entry is found again by the input's
 * content hash, the frame when the input varies over time, the view, the render context the input
 * reads, and the lattice and topology identity of the field it was converted for. MT-safe.
 *
 * Memory stays bounded: trim() drops what was not asked for since the last trim(), and past any of
 * the limits the least recently used entries go, though never the one just asked for, so an input
 * larger than the budget still converts. An entry's host tiles and device buffers free when the
 * cache drops it and no step holds it any longer.
 *
 * Callers asking for a key another caller is converting wait for that conversion rather than
 * converting it again, and share its result or failure; an abort of that caller makes the waiters
 * convert it themselves.
 **/
class PyroSideInputCache {
public:
    explicit PyroSideInputCache(const PyroSideInputCacheLimits& limits = PyroSideInputCacheLimits());
    ~PyroSideInputCache();

    PyroSideInputCache(const PyroSideInputCache&) = delete;
    PyroSideInputCache& operator=(const PyroSideInputCache&) = delete;

    /**
     * @brief @p input's detail at @p frame and its tiles on @p like, from the cache or else
     * evaluated with evaluateGeometry() under @p context, the solver's render context, and
     * converted. @p byPassCache also skips this cache and replaces its entry. A null or
     * non-geometry @p input gives tiles with a null detail and no fields. On failure @p tiles is
     * null, with @p error set unless the evaluation was aborted. @p aborted, when set, is polled
     * while waiting for another caller's conversion of the same key and while converting, and
     * gives eAborted once it returns true; an aborted conversion is not kept.
     **/
    PyroSideInputStatus get(const EffectInstancePtr& input,
                            double frame,
                            ViewIdx view,
                            bool byPassCache,
                            const RenderContextPtr& context,
                            const SparseTileField& like,
                            PyroSideInputTilesConstPtr* tiles,
                            std::string* error,
                            const std::function<bool()>& aborted = std::function<bool()>());

    /** @brief Drops every entry get() has not returned since the previous trim(). */
    void trim();

    void clear();

    std::size_t entryCount() const;

    /** @brief The host bytes of the entries kept. */
    std::uint64_t hostBytes() const;

    /** @brief The device bytes of the entries kept. */
    std::uint64_t deviceBytes() const;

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

    struct Pending;
    using PendingPtr = std::shared_ptr<Pending>;

    PyroSideInputStatus convert(const EffectInstancePtr& input,
                                const NodePtr& node,
                                double frame,
                                ViewIdx view,
                                bool byPassCache,
                                const RenderContextPtr& context,
                                const SparseTileField& like,
                                PyroSideInputTilesConstPtr* tiles,
                                std::string* error,
                                const std::function<bool()>& aborted);

    void insert(const Key& key,
                const PyroSideInputTilesConstPtr& tiles);

    void insertLocked(const Key& key,
                      const PyroSideInputTilesConstPtr& tiles,
                      std::vector<PyroSideInputTilesConstPtr>* evicted);

    /** @brief Moves the least recently used entries but @p keep into @p evicted until within the limits. */
    void evictLocked(const Key& keep,
                     std::vector<PyroSideInputTilesConstPtr>* evicted);

    void resolve(const Key& key,
                 const PendingPtr& pending,
                 PyroSideInputStatus status,
                 const PyroSideInputTilesConstPtr& tiles,
                 const std::string& error);

    const PyroSideInputCacheLimits _limits;
    mutable std::mutex _mutex;
    std::vector<Entry> _entries;
    std::vector<std::pair<Key, PendingPtr>> _pending;
    std::uint64_t _clock = 0;
    std::uint64_t _conversions = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroSideInputCache_h

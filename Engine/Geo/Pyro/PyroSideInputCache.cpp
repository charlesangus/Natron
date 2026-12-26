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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PyroSideInputCache.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include <openvdb/openvdb.h>

#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

PyroSideInputTiles::PyroSideInputTiles(GeoDetailConstPtr detail,
                                       SparseTileField field)
    : _detail(std::move(detail))
    , _field(std::move(field))
{
    const std::uint64_t voxels = (std::uint64_t)_field.tileCount() * kSparseTileVoxels;
    const std::uint64_t floats = voxels * (std::uint64_t)_field.scalarFieldCount() + voxels * 3 * (std::uint64_t)_field.vectorFieldCount()
        + (std::uint64_t)_field.velocityTileCount() * kSparseTileVoxels * 3;
    _hostBytes = sizeof(float) * floats + (_detail ? (std::uint64_t)_detail->getSizeInBytes() : 0);
}

PyroSideInputTiles::~PyroSideInputTiles() = default;

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroSideInputTiles::device(gpu::GpuRuntime& runtime,
                           const SparseTileFieldGpu** device) const
{
    *device = nullptr;
    const std::uint64_t generation = runtime.generation();
    std::lock_guard<std::mutex> lock(_deviceMutex);
    for (const DeviceCopy& copy : _devices) {
        if ((copy.runtime == &runtime) && (copy.generation == generation)) {
            *device = copy.device.get();

            return gpu::GpuStatus();
        }
    }
    // A copy is never replaced while this object lives: a step on another thread may be recording
    // with it.
    DeviceCopy copy;
    copy.runtime = &runtime;
    copy.generation = generation;
    copy.device = std::make_unique<SparseTileFieldGpu>();
    const gpu::GpuStatus status = copy.device->upload(runtime, _field);
    if (!status) {
        return status;
    }
    ++_uploads;
    _deviceBytes.fetch_add(SparseTileFieldGpu::deviceBytes(_field), std::memory_order_relaxed);
    *device = copy.device.get();
    _devices.push_back(std::move(copy));

    return gpu::GpuStatus();
}

int
PyroSideInputTiles::uploadCount() const
{
    std::lock_guard<std::mutex> lock(_deviceMutex);

    return _uploads;
}
#endif

PyroSideInputStatus
pyroSideInputToTiles(const GeoDetail& detail,
                     const SparseTileField& like,
                     SparseTileField* out,
                     std::string* error,
                     const std::function<bool()>& aborted)
{
    SparseTileField values(like.voxelSize(), like.origin(), like.velocityVoxelScale());
    const std::vector<SparseTileCoord>& tiles = like.topology().coords();
    values.setActiveTiles(tiles);
    std::set<std::string> seen;
    bool ok = true;
    bool stopped = false;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!ok || stopped || (detail.primitiveType(prim) != eGeoPrimitiveVDB)) {
            return;
        }
        if (aborted && aborted()) {
            stopped = true;

            return;
        }
        const std::string name(geoVDBName(detail, prim));
        if (!seen.insert(name).second) {
            return;
        }
        const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(detail, prim);
        if (const openvdb::FloatGrid::ConstPtr scalar = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid)) {
            const int field = values.addScalarField(name, scalar->background());
            ok = sparseTileImportScalar(values, field, grid, error);
        } else if (const openvdb::Vec3fGrid::ConstPtr vector = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
            const openvdb::Vec3f b = vector->background();
            const int field = values.addVectorField(name, { b.x(), b.y(), b.z() });
            ok = sparseTileImportVector(values, field, grid, error);
        } else {
            return;
        }
        // Importing grows the active set to the grid's tiles; going back to the simulation's
        // tiles after each grid keeps one grid's spill in memory at a time, and the slots
        // matching the simulation's lets a kernel index both by the same slot.
        if (ok && (values.tileCount() != tiles.size())) {
            values.setActiveTiles(tiles);
        }
    });
    if (stopped) {
        return PyroSideInputStatus::eAborted;
    }
    if (!ok) {
        return PyroSideInputStatus::eFailed;
    }
    *out = std::move(values);

    return PyroSideInputStatus::eOk;
}

std::uint64_t
pyroSideInputDefaultHostBytes()
{
    const std::uint64_t ram = getSystemTotalRAM();

    return (ram > 0) ? (ram / 4) : std::numeric_limits<std::uint64_t>::max();
}

struct PyroSideInputCache::Pending {
    std::mutex mutex;
    std::condition_variable done;
    bool resolved = false;
    PyroSideInputStatus status = PyroSideInputStatus::eFailed;
    PyroSideInputTilesConstPtr tiles;
    std::string error;
    std::thread::id owner = std::this_thread::get_id();
};

PyroSideInputCache::PyroSideInputCache(const PyroSideInputCacheLimits& limits)
    : _limits(limits)
{
}

PyroSideInputCache::~PyroSideInputCache() = default;

PyroSideInputStatus
PyroSideInputCache::get(const EffectInstancePtr& input,
                        double frame,
                        ViewIdx view,
                        bool byPassCache,
                        const RenderContextPtr& context,
                        const SparseTileField& like,
                        PyroSideInputTilesConstPtr* tiles,
                        std::string* error,
                        const std::function<bool()>& aborted)
{
    tiles->reset();
    const NodePtr node = input ? input->getNode() : NodePtr();
    if (!node || !input->producesGeometryData()) {
        *tiles = std::make_shared<const PyroSideInputTiles>(GeoDetailConstPtr(), SparseTileField(like.voxelSize(), like.origin(), like.velocityVoxelScale()));

        return PyroSideInputStatus::eOk;
    }

    Key key;
    key.contentHash = node->getContentHash();
    key.timeVarying = input->isFrameVaryingOrAnimated_Recursive();
    key.frame = key.timeVarying ? frame : 0.;
    key.view = (int)view;
    key.contextKey = restrictContextToNode(context, node, nullptr);
    key.voxelSize = like.voxelSize();
    key.origin = like.origin();
    key.velocityVoxelScale = like.velocityVoxelScale();
    key.topology = like.topology().identity();

    if (byPassCache) {
        const PyroSideInputStatus status = convert(input, node, frame, view, true, context, like, tiles, error, aborted);
        if (status == PyroSideInputStatus::eOk) {
            insert(key, *tiles);
        }

        return status;
    }

    for (;;) {
        PendingPtr pending;
        bool mine = false;
        // Device copies grow after an entry goes in, so a hit checks the limits again; what it
        // drops is freed once the lock is released.
        std::vector<PyroSideInputTilesConstPtr> evicted;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (Entry& e : _entries) {
                if (e.key == key) {
                    e.lastUse = ++_clock;
                    e.usedSinceTrim = true;
                    *tiles = e.tiles;
                    evictLocked(key, &evicted);

                    return PyroSideInputStatus::eOk;
                }
            }
            for (const std::pair<Key, PendingPtr>& p : _pending) {
                if (p.first == key) {
                    pending = p.second;
                    break;
                }
            }
            // The conversion's owner reaching its own key again would wait on itself forever.
            if (pending && (pending->owner == std::this_thread::get_id())) {
                pending.reset();
            } else if (!pending) {
                pending = std::make_shared<Pending>();
                _pending.emplace_back(key, pending);
                mine = true;
            }
        }
        if (!pending) {
            const PyroSideInputStatus status = convert(input, node, frame, view, false, context, like, tiles, error, aborted);
            if (status == PyroSideInputStatus::eOk) {
                insert(key, *tiles);
            }

            return status;
        }

        if (mine) {
            PyroSideInputStatus status = PyroSideInputStatus::eFailed;
            std::string convertError;
            try {
                status = convert(input, node, frame, view, false, context, like, tiles, &convertError, aborted);
            } catch (...) {
                resolve(key, pending, PyroSideInputStatus::eFailed, PyroSideInputTilesConstPtr(), node->getScriptName_mt_safe() + ": side input conversion failed");
                throw;
            }
            resolve(key, pending, status, *tiles, convertError);
            if (error && (status == PyroSideInputStatus::eFailed)) {
                *error = convertError;
            }

            return status;
        }

        PyroSideInputStatus status = PyroSideInputStatus::eFailed;
        {
            std::unique_lock<std::mutex> lock(pending->mutex);
            while (!pending->resolved) {
                if (aborted && aborted()) {
                    return PyroSideInputStatus::eAborted;
                }
                pending->done.wait_for(lock, std::chrono::milliseconds(10));
            }
            status = pending->status;
            if (status == PyroSideInputStatus::eOk) {
                *tiles = pending->tiles;
            } else if ((status == PyroSideInputStatus::eFailed) && error) {
                *error = pending->error;
            }
        }
        // The converting caller's abort says nothing about this one, which tries again.
        if (status != PyroSideInputStatus::eAborted) {
            return status;
        }
    }
}

void
PyroSideInputCache::resolve(const Key& key,
                            const PendingPtr& pending,
                            PyroSideInputStatus status,
                            const PyroSideInputTilesConstPtr& tiles,
                            const std::string& error)
{
    std::vector<PyroSideInputTilesConstPtr> evicted;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _pending.erase(std::remove_if(_pending.begin(), _pending.end(), [&pending](const std::pair<Key, PendingPtr>& p) {
                           return p.second == pending;
                       }),
                       _pending.end());
        if ((status == PyroSideInputStatus::eOk) && tiles) {
            insertLocked(key, tiles, &evicted);
        }
    }
    {
        std::lock_guard<std::mutex> lock(pending->mutex);
        pending->resolved = true;
        pending->status = status;
        pending->tiles = tiles;
        pending->error = error;
    }
    pending->done.notify_all();
}

PyroSideInputStatus
PyroSideInputCache::convert(const EffectInstancePtr& input,
                            const NodePtr& node,
                            double frame,
                            ViewIdx view,
                            bool byPassCache,
                            const RenderContextPtr& context,
                            const SparseTileField& like,
                            PyroSideInputTilesConstPtr* tiles,
                            std::string* error,
                            const std::function<bool()>& aborted)
{
    tiles->reset();
    if (aborted && aborted()) {
        return PyroSideInputStatus::eAborted;
    }
    // Evaluated and converted without the lock: the input's own render may solve another
    // simulation that reads this cache.
    GeoDetailConstPtr detail;
    std::string inputError;
    const EffectInstance::RenderRoIRetCode code = input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, view, byPassCache, context), &detail, &inputError);
    if (code == EffectInstance::eRenderRoIRetCodeAborted) {
        return PyroSideInputStatus::eAborted;
    }
    if (code != EffectInstance::eRenderRoIRetCodeOk) {
        if (error) {
            *error = inputError.empty() ? (node->getScriptName_mt_safe() + ": geometry evaluation failed") : inputError;
        }

        return PyroSideInputStatus::eFailed;
    }

    SparseTileField field(like.voxelSize(), like.origin(), like.velocityVoxelScale());
    if (detail) {
        std::string convertError;
        PyroSideInputStatus converted = PyroSideInputStatus::eFailed;
        try {
            converted = pyroSideInputToTiles(*detail, like, &field, &convertError, aborted);
        } catch (const std::exception& e) {
            convertError = e.what();
        }
        if (converted == PyroSideInputStatus::eAborted) {
            return converted;
        }
        if (converted != PyroSideInputStatus::eOk) {
            if (error) {
                *error = node->getScriptName_mt_safe() + ": " + convertError;
            }

            return PyroSideInputStatus::eFailed;
        }
    }
    *tiles = std::make_shared<const PyroSideInputTiles>(detail, std::move(field));
    std::lock_guard<std::mutex> lock(_mutex);
    ++_conversions;

    return PyroSideInputStatus::eOk;
}

void
PyroSideInputCache::insert(const Key& key,
                           const PyroSideInputTilesConstPtr& tiles)
{
    // Freed once the lock is released: dropping device buffers takes the GPU pool's lock.
    std::vector<PyroSideInputTilesConstPtr> evicted;
    std::lock_guard<std::mutex> lock(_mutex);
    insertLocked(key, tiles, &evicted);
}

void
PyroSideInputCache::insertLocked(const Key& key,
                                 const PyroSideInputTilesConstPtr& tiles,
                                 std::vector<PyroSideInputTilesConstPtr>* evicted)
{
    bool found = false;
    for (Entry& e : _entries) {
        if (e.key == key) {
            evicted->push_back(std::move(e.tiles));
            e.tiles = tiles;
            e.lastUse = ++_clock;
            e.usedSinceTrim = true;
            found = true;
            break;
        }
    }
    if (!found) {
        Entry e;
        e.key = key;
        e.tiles = tiles;
        e.lastUse = ++_clock;
        e.usedSinceTrim = true;
        _entries.push_back(std::move(e));
    }
    evictLocked(key, evicted);
}

void
PyroSideInputCache::evictLocked(const Key& keep,
                                std::vector<PyroSideInputTilesConstPtr>* evicted)
{
    for (;;) {
        std::uint64_t host = 0;
        std::uint64_t device = 0;
        for (const Entry& e : _entries) {
            host += e.tiles->hostBytes();
            device += e.tiles->deviceBytes();
        }
        if ((_entries.size() <= _limits.maxEntries) && (host <= _limits.maxHostBytes) && (device <= _limits.maxDeviceBytes)) {
            return;
        }
        std::vector<Entry>::iterator oldest = _entries.end();
        for (std::vector<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if (!(it->key == keep) && ((oldest == _entries.end()) || (it->lastUse < oldest->lastUse))) {
                oldest = it;
            }
        }
        if (oldest == _entries.end()) {
            return;
        }
        evicted->push_back(std::move(oldest->tiles));
        _entries.erase(oldest);
    }
}

void
PyroSideInputCache::trim()
{
    // Freed once the lock is released: dropping device buffers takes the GPU pool's lock.
    std::vector<PyroSideInputTilesConstPtr> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        std::vector<Entry> kept;
        for (Entry& e : _entries) {
            if (e.usedSinceTrim) {
                e.usedSinceTrim = false;
                kept.push_back(std::move(e));
            } else {
                dropped.push_back(std::move(e.tiles));
            }
        }
        _entries = std::move(kept);
    }
}

void
PyroSideInputCache::clear()
{
    std::vector<Entry> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        dropped.swap(_entries);
    }
}

std::size_t
PyroSideInputCache::entryCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.size();
}

std::uint64_t
PyroSideInputCache::hostBytes() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::uint64_t bytes = 0;
    for (const Entry& e : _entries) {
        bytes += e.tiles->hostBytes();
    }

    return bytes;
}

std::uint64_t
PyroSideInputCache::deviceBytes() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::uint64_t bytes = 0;
    for (const Entry& e : _entries) {
        bytes += e.tiles->deviceBytes();
    }

    return bytes;
}

std::uint64_t
PyroSideInputCache::conversionCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _conversions;
}

NATRON_NAMESPACE_EXIT

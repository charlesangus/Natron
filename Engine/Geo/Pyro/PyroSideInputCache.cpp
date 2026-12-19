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
#include <exception>
#include <set>
#include <string>
#include <utility>

#include <openvdb/openvdb.h>

#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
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
}

std::size_t
PyroSideInputTiles::hostBytes() const
{
    const std::size_t voxels = _field.tileCount() * 512;

    return sizeof(float) * (voxels * (std::size_t)_field.scalarFieldCount() + voxels * 3 * (std::size_t)_field.vectorFieldCount() + _field.velocityTileCount() * 512 * 3);
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroSideInputTiles::device(gpu::GpuRuntime& runtime,
                           const SparseTileFieldGpu** device) const
{
    *device = nullptr;
    std::lock_guard<std::mutex> lock(_deviceMutex);
    if (!_device.isUploaded()) {
        const gpu::GpuStatus status = _device.upload(runtime, _field);
        if (!status) {
            return status;
        }
        ++_uploads;
    }
    *device = &_device;

    return gpu::GpuStatus();
}

int
PyroSideInputTiles::uploadCount() const
{
    std::lock_guard<std::mutex> lock(_deviceMutex);

    return _uploads;
}
#endif

bool
pyroSideInputToTiles(const GeoDetail& detail,
                     const SparseTileField& like,
                     SparseTileField* out,
                     std::string* error)
{
    SparseTileField values(like.voxelSize(), like.origin(), like.velocityVoxelScale());
    const std::vector<SparseTileCoord>& tiles = like.topology().coords();
    values.setActiveTiles(tiles);
    std::set<std::string> seen;
    bool ok = true;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!ok || (detail.primitiveType(prim) != eGeoPrimitiveVDB)) {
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
    if (!ok) {
        return false;
    }
    *out = std::move(values);

    return true;
}

PyroSideInputCache::PyroSideInputCache(std::size_t maxEntries)
    : _maxEntries(std::max<std::size_t>(maxEntries, 1))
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
                        std::string* error)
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

    if (!byPassCache) {
        std::lock_guard<std::mutex> lock(_mutex);
        for (Entry& e : _entries) {
            if (e.key == key) {
                e.lastUse = ++_clock;
                e.usedSinceTrim = true;
                *tiles = e.tiles;

                return PyroSideInputStatus::eOk;
            }
        }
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
        bool converted = false;
        try {
            converted = pyroSideInputToTiles(*detail, like, &field, &convertError);
        } catch (const std::exception& e) {
            convertError = e.what();
        }
        if (!converted) {
            if (error) {
                *error = node->getScriptName_mt_safe() + ": " + convertError;
            }

            return PyroSideInputStatus::eFailed;
        }
    }
    const PyroSideInputTilesConstPtr made = std::make_shared<const PyroSideInputTiles>(detail, std::move(field));

    std::lock_guard<std::mutex> lock(_mutex);
    ++_conversions;
    insertLocked(key, made);
    *tiles = made;

    return PyroSideInputStatus::eOk;
}

void
PyroSideInputCache::insertLocked(const Key& key,
                                 const PyroSideInputTilesConstPtr& tiles)
{
    for (Entry& e : _entries) {
        if (e.key == key) {
            e.tiles = tiles;
            e.lastUse = ++_clock;
            e.usedSinceTrim = true;

            return;
        }
    }
    if (_entries.size() >= _maxEntries) {
        const std::vector<Entry>::iterator oldest = std::min_element(_entries.begin(), _entries.end(), [](const Entry& a, const Entry& b) {
            return a.lastUse < b.lastUse;
        });
        _entries.erase(oldest);
    }
    Entry e;
    e.key = key;
    e.tiles = tiles;
    e.lastUse = ++_clock;
    e.usedSinceTrim = true;
    _entries.push_back(std::move(e));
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
PyroSideInputCache::conversionCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _conversions;
}

NATRON_NAMESPACE_EXIT

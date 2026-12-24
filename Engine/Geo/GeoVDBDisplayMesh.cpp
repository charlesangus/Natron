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

#include "GeoVDBDisplayMesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "Engine/Geo/GeoOpenVDBTools.h"

NATRON_NAMESPACE_ENTER

namespace {

const std::size_t kPolygonsBetweenAbortChecks = 1 << 16;

bool
isAborted(const GeoVDBAbortFunc& aborted)
{
    return aborted && aborted();
}

template <typename GridT>
bool
meshSurface(const GridT& grid,
            double adaptivity,
            GeoVDBDisplayMesh* mesh,
            const GeoVDBAbortFunc& aborted)
{
    if (isAborted(aborted)) {
        return false;
    }
    openvdb::tools::VolumeToMesh mesher(0., adaptivity);
    mesher(grid);
    if (isAborted(aborted)) {
        return false;
    }
    const std::size_t pointCount = mesher.pointListSize();
    if (pointCount > std::size_t(std::numeric_limits<int>::max())) {
        return false;
    }
    GeoVDBDisplayMesh out;
    out.points.resize(pointCount * 3);
    for (std::size_t i = 0; i < pointCount; ++i) {
        const openvdb::Vec3s& p = mesher.pointList()[i];
        for (int c = 0; c < 3; ++c) {
            out.points[i * 3 + std::size_t(c)] = p[c];
        }
    }
    std::size_t polygons = 0;
    // volumeToMesh winds its polygons clockwise seen from outside.
    const auto addPolygon = [&](const auto& polygon, int size) {
        out.faceVertexCounts.push_back(size);
        for (int k = 0; k < size; ++k) {
            out.faceVertexIndices.push_back(int(polygon[(size - k) % size]));
        }
    };
    // Reserved once from the totals: a reserve per pool would reallocate on every one, copying quadratically.
    std::size_t faceTotal = 0, cornerTotal = 0;
    for (std::size_t n = 0; n < mesher.polygonPoolListSize(); ++n) {
        const openvdb::tools::PolygonPool& pool = mesher.polygonPoolList()[n];
        faceTotal += pool.numQuads() + pool.numTriangles();
        cornerTotal += pool.numQuads() * 4 + pool.numTriangles() * 3;
    }
    out.faceVertexCounts.reserve(faceTotal);
    out.faceVertexIndices.reserve(cornerTotal);
    for (std::size_t n = 0; n < mesher.polygonPoolListSize(); ++n) {
        const openvdb::tools::PolygonPool& pool = mesher.polygonPoolList()[n];
        for (std::size_t q = 0; q < pool.numQuads(); ++q) {
            addPolygon(pool.quad(q), 4);
        }
        for (std::size_t t = 0; t < pool.numTriangles(); ++t) {
            addPolygon(pool.triangle(t), 3);
        }
        polygons += pool.numQuads() + pool.numTriangles();
        if ((polygons >= kPolygonsBetweenAbortChecks) && isAborted(aborted)) {
            return false;
        }
    }

    std::vector<double> normals(pointCount * 3, 0.);
    std::size_t corner = 0;
    for (std::size_t f = 0; f < out.faceVertexCounts.size(); ++f) {
        const int size = out.faceVertexCounts[f];
        const float* p0 = &out.points[std::size_t(out.faceVertexIndices[corner]) * 3];
        double n[3] = { 0., 0., 0. };
        for (int k = 1; k + 1 < size; ++k) {
            const float* a = &out.points[std::size_t(out.faceVertexIndices[corner + std::size_t(k)]) * 3];
            const float* b = &out.points[std::size_t(out.faceVertexIndices[corner + std::size_t(k) + 1]) * 3];
            const double u[3] = { double(a[0]) - p0[0], double(a[1]) - p0[1], double(a[2]) - p0[2] };
            const double v[3] = { double(b[0]) - p0[0], double(b[1]) - p0[1], double(b[2]) - p0[2] };
            n[0] += u[1] * v[2] - u[2] * v[1];
            n[1] += u[2] * v[0] - u[0] * v[2];
            n[2] += u[0] * v[1] - u[1] * v[0];
        }
        for (int k = 0; k < size; ++k) {
            const std::size_t point = std::size_t(out.faceVertexIndices[corner + std::size_t(k)]);
            for (int c = 0; c < 3; ++c) {
                normals[point * 3 + std::size_t(c)] += n[c];
            }
        }
        corner += std::size_t(size);
        if (((f + 1) % kPolygonsBetweenAbortChecks == 0) && isAborted(aborted)) {
            return false;
        }
    }
    out.normals.resize(pointCount * 3);
    for (std::size_t i = 0; i < pointCount; ++i) {
        const double* n = &normals[i * 3];
        const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int c = 0; c < 3; ++c) {
            out.normals[i * 3 + std::size_t(c)] = (length > 0.) ? float(n[c] / length) : 0.f;
        }
    }
    if (pointCount > 0) {
        for (int c = 0; c < 3; ++c) {
            out.bounds.min[std::size_t(c)] = out.bounds.max[std::size_t(c)] = out.points[std::size_t(c)];
        }
        for (std::size_t i = 1; i < pointCount; ++i) {
            for (int c = 0; c < 3; ++c) {
                const double v = out.points[i * 3 + std::size_t(c)];
                out.bounds.min[std::size_t(c)] = std::min(out.bounds.min[std::size_t(c)], v);
                out.bounds.max[std::size_t(c)] = std::max(out.bounds.max[std::size_t(c)], v);
            }
        }
    }
    *mesh = std::move(out);

    return true;
} // meshSurface

} // namespace

std::size_t
GeoVDBDisplayMesh::getSizeInBytes() const
{
    return sizeof(*this) + (points.capacity() + normals.capacity()) * sizeof(float)
        + (faceVertexCounts.capacity() + faceVertexIndices.capacity()) * sizeof(int);
}

bool
geoVDBDisplaysAsSurface(const openvdb::GridBase& grid)
{
    return (grid.getGridClass() == openvdb::GRID_LEVEL_SET) && (grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>());
}

bool
geoVDBIsFogVolume(const openvdb::GridBase& grid)
{
    return grid.getGridClass() == openvdb::GRID_FOG_VOLUME;
}

double
geoVDBVoxelSize(const openvdb::GridBase& grid)
{
    return grid.voxelSize()[0];
}

long long
geoVDBActiveVoxelCount(const openvdb::GridBase& grid)
{
    return static_cast<long long>(grid.activeVoxelCount());
}

bool
geoVDBVolumeDisplaysAsSurface(const GeoDetail& detail,
                              const std::vector<std::size_t>& primitives)
{
    bool surface = false;
    for (std::size_t offset : primitives) {
        const GeoVDBGridConstPtr& grid = geoVDB(detail, GeoOffset(offset));
        if (!grid || !grid->grid()) {
            continue;
        }
        if (geoVDBIsFogVolume(*grid->grid())) {
            return false;
        }
        surface = surface || geoVDBDisplaysAsSurface(*grid->grid());
    }

    return surface;
}

double
geoVDBDisplayAdaptivity(double adaptivity)
{
    return std::isfinite(adaptivity) ? std::clamp(adaptivity, 0., 1.) : kGeoVDBDisplayAdaptivity;
}

bool
geoMeshVDBForDisplay(const openvdb::GridBase& grid,
                     double adaptivity,
                     GeoVDBDisplayMesh* mesh,
                     const GeoVDBAbortFunc& aborted)
{
    *mesh = GeoVDBDisplayMesh();
    const double a = geoVDBDisplayAdaptivity(adaptivity);
    if (grid.getGridClass() != openvdb::GRID_LEVEL_SET) {
        return false;
    }
    if (const openvdb::FloatGrid* g = dynamic_cast<const openvdb::FloatGrid*>(&grid)) {
        return meshSurface(*g, a, mesh, aborted);
    }
    if (const openvdb::DoubleGrid* g = dynamic_cast<const openvdb::DoubleGrid*>(&grid)) {
        return meshSurface(*g, a, mesh, aborted);
    }

    return false;
}

GeoVDBDisplayMeshKey::GeoVDBDisplayMeshKey(const GeoVDBGrid& grid,
                                           double adaptivity)
    : hash(grid.contentHash())
    , adaptivity(std::lround(adaptivity * 1e4))
{
}

std::size_t
GeoVDBDisplayMeshKey::Hash::operator()(const GeoVDBDisplayMeshKey& key) const
{
    return std::size_t(key.hash ^ (U64(key.adaptivity) * 0x9e3779b97f4a7c15ULL));
}

GeoVDBDisplayMeshCache::GeoVDBDisplayMeshCache(std::size_t budgetBytes)
    : _budget(budgetBytes)
{
}

GeoVDBDisplayMeshConstPtr
GeoVDBDisplayMeshCache::find(const GeoVDBDisplayMeshKey& key)
{
    std::lock_guard<std::mutex> lock(_mutex);
    const auto it = _index.find(key);
    if (it == _index.end()) {
        return GeoVDBDisplayMeshConstPtr();
    }
    _entries.splice(_entries.begin(), _entries, it->second);

    return it->second->second;
}

GeoVDBDisplayMeshConstPtr
GeoVDBDisplayMeshCache::peek(const GeoVDBDisplayMeshKey& key) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const auto it = _index.find(key);

    return (it == _index.end()) ? GeoVDBDisplayMeshConstPtr() : it->second->second;
}

void
GeoVDBDisplayMeshCache::insert(const GeoVDBDisplayMeshKey& key,
                               GeoVDBDisplayMeshConstPtr mesh)
{
    if (!mesh) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    const auto found = _index.find(key);
    if (found != _index.end()) {
        _bytes -= found->second->second->getSizeInBytes();
        _entries.erase(found->second);
        _index.erase(found);
    }
    _bytes += mesh->getSizeInBytes();
    _entries.emplace_front(key, std::move(mesh));
    _index.emplace(key, _entries.begin());
    while ((_bytes > _budget) && (_entries.size() > 1)) {
        _bytes -= _entries.back().second->getSizeInBytes();
        _index.erase(_entries.back().first);
        _entries.pop_back();
    }
}

std::size_t
GeoVDBDisplayMeshCache::getSizeInBytes() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _bytes;
}

std::size_t
GeoVDBDisplayMeshCache::count() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.size();
}

GeoVDBDisplayMesher::GeoVDBDisplayMesher(std::size_t budgetBytes)
    : _cache(budgetBytes)
{
    _thread = std::thread([this]() { run(); });
}

GeoVDBDisplayMesher::~GeoVDBDisplayMesher()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _quit = true;
        _queue.clear();
    }
    _abort = true;
    _wake.notify_all();
    if (_thread.joinable()) {
        _thread.join();
    }
}

GeoVDBDisplayMeshConstPtr
GeoVDBDisplayMesher::find(const GeoVDBGrid& grid,
                          double adaptivity)
{
    return _cache.find(GeoVDBDisplayMeshKey(grid, adaptivity));
}

GeoVDBDisplayMeshConstPtr
GeoVDBDisplayMesher::peek(const GeoVDBGrid& grid,
                          double adaptivity) const
{
    return _cache.peek(GeoVDBDisplayMeshKey(grid, adaptivity));
}

void
GeoVDBDisplayMesher::request(const std::vector<Request>& requests)
{
    std::deque<std::pair<GeoVDBDisplayMeshKey, Request>> queue;
    for (const Request& r : requests) {
        if (!r.grid || !r.grid->grid() || !geoVDBDisplaysAsSurface(*r.grid->grid())) {
            continue;
        }
        const GeoVDBDisplayMeshKey key(*r.grid, r.adaptivity);
        const bool queued = std::any_of(queue.begin(), queue.end(), [&key](const std::pair<GeoVDBDisplayMeshKey, Request>& q) { return q.first == key; });
        if (!queued && !_cache.find(key)) {
            queue.emplace_back(key, r);
        }
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_quit) {
            return;
        }
        if (_busy) {
            const auto it = std::find_if(queue.begin(), queue.end(), [this](const std::pair<GeoVDBDisplayMeshKey, Request>& q) { return q.first == _current; });
            if (it != queue.end()) {
                queue.erase(it);
                // An earlier request that left the key out may have set the abort the worker has not taken yet.
                _abort = false;
            } else {
                _abort = true;
            }
        }
        _queue.swap(queue);
    }
    _wake.notify_all();
}

void
GeoVDBDisplayMesher::setListener(const std::function<void()>& listener)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _listener = listener;
}

void
GeoVDBDisplayMesher::setStartHook(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _startHook = hook;
}

void
GeoVDBDisplayMesher::setAbortHook(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _abortHook = hook;
}

bool
GeoVDBDisplayMesher::isIdle() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return !_busy && _queue.empty();
}

U64
GeoVDBDisplayMesher::getLandedCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _landed;
}

void
GeoVDBDisplayMesher::run()
{
    for (;;) {
        std::pair<GeoVDBDisplayMeshKey, Request> job;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _busy = false;
            _wake.wait(lock, [this]() { return _quit || !_queue.empty(); });
            if (_quit) {
                return;
            }
            job = std::move(_queue.front());
            _queue.pop_front();
            _busy = true;
            _current = job.first;
            _abort = false;
        }
        std::function<void()> startHook;
        {
            std::lock_guard<std::mutex> lock(_listenerMutex);
            startHook = _startHook;
        }
        if (startHook) {
            startHook();
        }
        std::shared_ptr<GeoVDBDisplayMesh> mesh = std::make_shared<GeoVDBDisplayMesh>();
        bool abortTaken = false;
        const bool meshed = geoMeshVDBForDisplay(*job.second.grid->grid(), job.second.adaptivity, mesh.get(), [this, &abortTaken]() {
            if (_abort.load()) {
                abortTaken = true;
            }

            return abortTaken;
        });
        if (!meshed && abortTaken) {
            std::function<void()> abortHook;
            {
                std::lock_guard<std::mutex> lock(_listenerMutex);
                abortHook = _abortHook;
            }
            if (abortHook) {
                abortHook();
            }
            std::lock_guard<std::mutex> lock(_mutex);
            // A request since the abort named this mesh again and dropped it from the queue as the one in progress.
            if (!_quit && !_abort.load()) {
                _queue.push_front(std::move(job));
                continue;
            }
        }
        // The grid can be the last reference to a large tree: it goes before the next wait.
        job.second.grid.reset();
        if (!meshed) {
            continue;
        }
        _cache.insert(job.first, std::move(mesh));
        {
            std::lock_guard<std::mutex> lock(_mutex);
            ++_landed;
        }
        std::lock_guard<std::mutex> lock(_listenerMutex);
        if (_listener) {
            _listener();
        }
    }
}

NATRON_NAMESPACE_EXIT

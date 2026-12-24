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

#ifndef Engine_Geo_GeoVDBDisplayMesh_h
#define Engine_Geo_GeoVDBDisplayMesh_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_ENTER

// The adaptivity a 3D view meshes an SDF with unless the user sets another: none, so the view shows what VDB Convert makes.
inline constexpr double kGeoVDBDisplayAdaptivity = 0.;
// The default memory the meshes cached for one view may take.
inline constexpr std::size_t kGeoVDBDisplayMeshBudget = std::size_t(512) << 20;

/**
 * @brief The isosurface a 3D view draws for an SDF: triangles and quads wound counter-clockwise
 * seen from outside, in the grid's world space, with an area-weighted normal per point.
 **/
struct GeoVDBDisplayMesh {
    // xyz per point.
    std::vector<float> points;
    std::vector<float> normals;
    std::vector<int> faceVertexCounts;
    std::vector<int> faceVertexIndices;
    // Of the points; zero when there are none.
    GeoBounds bounds;

    std::size_t getSizeInBytes() const;
};

typedef std::shared_ptr<const GeoVDBDisplayMesh> GeoVDBDisplayMeshConstPtr;

/** @brief Whether a 3D view draws @p grid as a surface: a float or double level set. */
bool geoVDBDisplaysAsSurface(const openvdb::GridBase& grid);

bool geoVDBIsFogVolume(const openvdb::GridBase& grid);

/** @brief The size of @p grid's voxels along the first axis. */
double geoVDBVoxelSize(const openvdb::GridBase& grid);

/** @brief The number of active voxels of @p grid. */
long long geoVDBActiveVoxelCount(const openvdb::GridBase& grid);

/**
 * @brief Whether a 3D view draws the volume made of the VDB @p primitives of @p detail as an
 * isosurface rather than as a volume: some grid displays as a surface and none is a fog volume,
 * since a fog grid is what a volume is drawn from.
 **/
bool geoVDBVolumeDisplaysAsSurface(const GeoDetail& detail,
                                   const std::vector<std::size_t>& primitives);

/** @brief @p adaptivity clamped to [0, 1], the default when it is not finite. */
double geoVDBDisplayAdaptivity(double adaptivity);

/**
 * @brief Meshes the zero isosurface of @p grid at @p adaptivity into @p mesh. False, with @p mesh
 * left empty, when the grid is not displayed as a surface, when its mesh has more points than an
 * int indexes, or when @p aborted says so; it is asked before and after the isosurface is
 * extracted and while the mesh is assembled, not during the extraction itself.
 **/
bool geoMeshVDBForDisplay(const openvdb::GridBase& grid,
                          double adaptivity,
                          GeoVDBDisplayMesh* mesh,
                          const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

/** @brief A grid's content hash and the adaptivity its mesh was made at, to a ten-thousandth. */
struct GeoVDBDisplayMeshKey {
    U64 hash = 0;
    long adaptivity = 0;

    GeoVDBDisplayMeshKey() = default;
    GeoVDBDisplayMeshKey(const GeoVDBGrid& grid,
                         double adaptivity);

    bool operator==(const GeoVDBDisplayMeshKey&) const = default;

    struct Hash {
        std::size_t operator()(const GeoVDBDisplayMeshKey& key) const;
    };
};

/**
 * @brief Meshes by key, least recently used dropped first once their total size passes the
 * budget; the mesh inserted last always stays, however large. Thread-safe.
 **/
class GeoVDBDisplayMeshCache {
public:
    explicit GeoVDBDisplayMeshCache(std::size_t budgetBytes = kGeoVDBDisplayMeshBudget);

    GeoVDBDisplayMeshCache(const GeoVDBDisplayMeshCache&) = delete;
    GeoVDBDisplayMeshCache& operator=(const GeoVDBDisplayMeshCache&) = delete;

    /** @brief Null when absent; a hit becomes the most recently used. */
    GeoVDBDisplayMeshConstPtr find(const GeoVDBDisplayMeshKey& key);

    /** @brief As find(), leaving the order of use as it was. */
    GeoVDBDisplayMeshConstPtr peek(const GeoVDBDisplayMeshKey& key) const;

    void insert(const GeoVDBDisplayMeshKey& key,
                GeoVDBDisplayMeshConstPtr mesh);

    std::size_t getSizeInBytes() const;
    std::size_t count() const;

private:
    typedef std::list<std::pair<GeoVDBDisplayMeshKey, GeoVDBDisplayMeshConstPtr>> Entries;

    mutable std::mutex _mutex;
    std::size_t _budget;
    std::size_t _bytes = 0;
    // Most recently used first.
    Entries _entries;
    std::unordered_map<GeoVDBDisplayMeshKey, Entries::iterator, GeoVDBDisplayMeshKey::Hash> _index;
};

/**
 * @brief Meshes SDFs for a 3D view on a thread of its own, into a cache of its own. Each
 * request() replaces the work queued before it and aborts the mesh in progress unless the new
 * requests include it, so only what the view shows now is meshed. A mesh aborted is not cached.
 * The listener is called on that thread after each mesh lands in the cache. Thread-safe.
 **/
class GeoVDBDisplayMesher {
public:
    struct Request {
        GeoVDBGridConstPtr grid;
        // As geoVDBDisplayAdaptivity() gives it.
        double adaptivity = kGeoVDBDisplayAdaptivity;
    };

    explicit GeoVDBDisplayMesher(std::size_t budgetBytes = kGeoVDBDisplayMeshBudget);
    // Aborts the mesh in progress and waits for its thread.
    ~GeoVDBDisplayMesher();

    GeoVDBDisplayMesher(const GeoVDBDisplayMesher&) = delete;
    GeoVDBDisplayMesher& operator=(const GeoVDBDisplayMesher&) = delete;

    /** @brief The cached mesh of @p grid at @p adaptivity, null when it is not cached. */
    GeoVDBDisplayMeshConstPtr find(const GeoVDBGrid& grid,
                                   double adaptivity);

    /** @brief As find(), leaving the cache's order of use as it was. */
    GeoVDBDisplayMeshConstPtr peek(const GeoVDBGrid& grid,
                                   double adaptivity) const;

    void request(const std::vector<Request>& requests);

    void setListener(const std::function<void()>& listener);

    /** @brief Called on the mesh thread as each mesh starts, once it can be aborted; for tests. */
    void setStartHook(const std::function<void()>& hook);

    /** @brief Called on the mesh thread when a mesh has taken an abort, before the next request is looked at; for tests. */
    void setAbortHook(const std::function<void()>& hook);

    /** @brief No mesh queued or in progress. */
    bool isIdle() const;

    /** @brief How many meshes have landed in the cache. */
    U64 getLandedCount() const;

    GeoVDBDisplayMeshCache& cache()
    {
        return _cache;
    }

private:
    void run();

    GeoVDBDisplayMeshCache _cache;
    mutable std::mutex _mutex;
    std::condition_variable _wake;
    // Under _mutex.
    std::deque<std::pair<GeoVDBDisplayMeshKey, Request>> _queue;
    bool _busy = false;
    GeoVDBDisplayMeshKey _current;
    bool _quit = false;
    U64 _landed = 0;
    std::atomic<bool> _abort { false };
    std::mutex _listenerMutex;
    std::function<void()> _listener;
    std::function<void()> _startHook;
    std::function<void()> _abortHook;
    std::thread _thread;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoVDBDisplayMesh_h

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

#include "GeoParticleVolume.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <utility>

NATRON_NAMESPACE_ENTER

namespace {
// Abort is polled once every 65536 grid values: a mask of the value number.
constexpr std::size_t kAbortCheckValues = 65535;

// Enough for every grid of a few volume emitters at once, so they do not evict each other.
constexpr std::size_t kCacheEntries = 16;

double
jacobianVolume(const openvdb::math::Transform& transform,
               const openvdb::Vec3d& index)
{
    const openvdb::Vec3d o = transform.indexToWorld(index);
    const openvdb::Vec3d x = transform.indexToWorld(index + openvdb::Vec3d(1., 0., 0.)) - o;
    const openvdb::Vec3d y = transform.indexToWorld(index + openvdb::Vec3d(0., 1., 0.)) - o;
    const openvdb::Vec3d z = transform.indexToWorld(index + openvdb::Vec3d(0., 0., 1.)) - o;

    return std::fabs(x.dot(y.cross(z)));
}

struct CacheKey {
    U64 hash = 0;
    GeoParticleVolumeModeEnum mode = eGeoParticleVolumeInsideSdf;

    bool operator==(const CacheKey& other) const
    {
        return (hash == other.hash) && (mode == other.mode);
    }
};

struct Cache {
    std::mutex mutex;
    // Most recently used first.
    std::list<std::pair<CacheKey, std::shared_ptr<const GeoParticleVolumeTable>>> entries;
};

Cache&
cache()
{
    static Cache instance;

    return instance;
}

std::shared_ptr<const GeoParticleVolumeTable>
findCached(const CacheKey& key)
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);
    for (auto it = c.entries.begin(); it != c.entries.end(); ++it) {
        if (it->first == key) {
            c.entries.splice(c.entries.begin(), c.entries, it);

            return c.entries.front().second;
        }
    }

    return std::shared_ptr<const GeoParticleVolumeTable>();
}

std::shared_ptr<const GeoParticleVolumeTable>
insertCached(const CacheKey& key,
             const std::shared_ptr<const GeoParticleVolumeTable>& table)
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);
    // Another thread may have built the same table meanwhile: every caller then shares its copy.
    for (auto it = c.entries.begin(); it != c.entries.end(); ++it) {
        if (it->first == key) {
            c.entries.splice(c.entries.begin(), c.entries, it);

            return c.entries.front().second;
        }
    }
    c.entries.emplace_front(key, table);
    while (c.entries.size() > kCacheEntries) {
        c.entries.pop_back();
    }

    return table;
}

double
totalVolumeOf(const GeoParticleVolumeTable& table,
              GeoParticleVolumeModeEnum mode,
              double densityScale)
{
    const double total = table.total();
    if (mode != eGeoParticleVolumeFogDensity) {
        return total;
    }
    const double scaled = total * densityScale;

    return (scaled > 0.) && std::isfinite(scaled) ? scaled : 0.;
}

std::shared_ptr<const GeoParticleVolumeTable>
buildTable(const openvdb::FloatGrid& grid,
           GeoParticleVolumeModeEnum mode,
           const std::function<bool()>& aborted,
           bool* stopped)
{
    auto table = std::make_shared<GeoParticleVolumeTable>();
    table->transform = openvdb::math::Transform::ConstPtr(grid.transform().copy());
    const openvdb::math::Transform& transform = *table->transform;
    const bool linear = transform.isLinear();
    const double linearVoxelVolume = linear ? jacobianVolume(transform, openvdb::Vec3d(0., 0., 0.)) : 0.;
    const bool fog = mode == eGeoParticleVolumeFogDensity;

    double running = 0.;
    std::size_t visited = 0;
    const auto add = [&](const openvdb::CoordBBox& bbox,
                         double value) {
        const openvdb::Coord dim = bbox.dim();
        const double voxels = (double)dim.x() * (double)dim.y() * (double)dim.z();
        double voxelVolume = linearVoxelVolume;
        if (!linear) {
            const openvdb::Coord& lo = bbox.min();
            const openvdb::Vec3d centre((double)lo.x() + 0.5 * (double)(dim.x() - 1),
                                        (double)lo.y() + 0.5 * (double)(dim.y() - 1),
                                        (double)lo.z() + 0.5 * (double)(dim.z() - 1));
            voxelVolume = jacobianVolume(transform, centre);
        }
        const double weight = voxels * voxelVolume * (fog ? value : 1.);
        if (!(weight > 0.) || !std::isfinite(weight)) {
            return;
        }
        running += weight;
        GeoParticleVolumeTable::Box box;
        box.min = { bbox.min().x(), bbox.min().y(), bbox.min().z() };
        box.dim = std::max(dim.x(), std::max(dim.y(), dim.z()));
        table->cumulative.push_back(running);
        table->boxes.push_back(box);
    };
    const auto stop = [&]() {
        return aborted && ((visited++ & kAbortCheckValues) == 0) && aborted();
    };

    openvdb::CoordBBox bbox;
    if (fog) {
        for (openvdb::FloatGrid::ValueOnCIter it = grid.cbeginValueOn(); it; ++it) {
            if (stop()) {
                *stopped = true;

                return std::shared_ptr<const GeoParticleVolumeTable>();
            }
            const float value = *it;
            if (!(value > 0.f)) {
                continue;
            }
            it.getBoundingBox(bbox);
            add(bbox, (double)value);
        }
    } else {
        for (openvdb::FloatGrid::ValueAllCIter it = grid.cbeginValueAll(); it; ++it) {
            if (stop()) {
                *stopped = true;

                return std::shared_ptr<const GeoParticleVolumeTable>();
            }
            if (!(*it < 0.f)) {
                continue;
            }
            it.getBoundingBox(bbox);
            add(bbox, 1.);
        }
    }
    table->cumulative.shrink_to_fit();
    table->boxes.shrink_to_fit();

    return table;
} // buildTable
} // anonymous namespace

namespace GeoParticleVolume {
GeoParticleVolumeCdf
build(const openvdb::FloatGrid& grid,
      GeoParticleVolumeModeEnum mode,
      double densityScale,
      const std::function<bool()>& aborted,
      bool* stopped)
{
    bool localStopped = false;
    bool& halted = stopped ? *stopped : localStopped;
    halted = false;

    GeoParticleVolumeCdf cdf;
    const std::shared_ptr<const GeoParticleVolumeTable> table = buildTable(grid, mode, aborted, &halted);
    if (halted || !table) {
        return cdf;
    }
    cdf.table = table;
    cdf.totalVolume = totalVolumeOf(*table, mode, densityScale);

    return cdf;
}

bool
cached(const GeoVDBGrid& grid,
       GeoParticleVolumeModeEnum mode,
       double densityScale,
       GeoParticleVolumeCdf* cdf,
       const std::function<bool()>& aborted)
{
    *cdf = GeoParticleVolumeCdf();
    const openvdb::FloatGrid::ConstPtr floats = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid.grid());
    if (!floats || !grid.computeHashes(aborted)) {
        return false;
    }
    CacheKey key;
    key.hash = grid.contentHash();
    key.mode = mode;

    std::shared_ptr<const GeoParticleVolumeTable> table = findCached(key);
    if (!table) {
        bool stopped = false;
        table = buildTable(*floats, mode, aborted, &stopped);
        if (stopped || !table) {
            return false;
        }
        table = insertCached(key, table);
    }
    cdf->table = table;
    cdf->totalVolume = totalVolumeOf(*table, mode, densityScale);

    return true;
}

std::array<double, 3>
position(const GeoParticleVolumeCdf& cdf,
         double fraction,
         const std::array<double, 3>& jitter)
{
    if (!cdf.table || cdf.table->boxes.empty()) {
        return { 0., 0., 0. };
    }
    const GeoParticleVolumeTable& table = *cdf.table;
    const double target = std::clamp(fraction, 0., 1.) * table.total();
    const std::size_t found = (std::size_t)(std::upper_bound(table.cumulative.begin(), table.cumulative.end(), target) - table.cumulative.begin());
    const GeoParticleVolumeTable::Box& box = table.boxes[std::min(found, table.boxes.size() - 1)];
    // Voxel centres sit on integer index coordinates, so a box starts half a voxel below its first.
    openvdb::Vec3d index;
    for (int c = 0; c < 3; ++c) {
        index[c] = (double)box.min[c] - 0.5 + jitter[c] * (double)box.dim;
    }
    const openvdb::Vec3d world = table.transform->indexToWorld(index);

    return { world.x(), world.y(), world.z() };
}

std::array<double, 3>
sample(const GeoParticleVolumeCdf& cdf,
       const GeoParticleRandom& random,
       std::uint64_t particle,
       std::uint64_t firstDimension)
{
    return position(cdf, random(particle, firstDimension),
                    { random(particle, firstDimension + 1), random(particle, firstDimension + 2), random(particle, firstDimension + 3) });
}

void
clearCache()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);
    c.entries.clear();
}

std::size_t
cacheSize()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);

    return c.entries.size();
}
} // namespace GeoParticleVolume

NATRON_NAMESPACE_EXIT

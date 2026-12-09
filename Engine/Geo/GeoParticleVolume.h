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

#ifndef Engine_Geo_GeoParticleVolume_h
#define Engine_Geo_GeoParticleVolume_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoParticleCdf.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_ENTER

/** @brief Which part of a float grid particles are born in. */
enum GeoParticleVolumeModeEnum {
    // Every voxel and tile, active or not, whose value is below zero.
    eGeoParticleVolumeInsideSdf = 0,
    // Every active voxel and tile, weighted by its value where above zero.
    eGeoParticleVolumeFogDensity,
};

/**
 * @brief The index-space boxes of one grid a volume emitter picks from, with their fixed-point
 * pick. Immutable once built, so shared by any number of threads and emitters.
 **/
struct GeoParticleVolumeTable {
    struct Box {
        // The voxel at the box's lowest corner; the box spans dim voxels along each axis.
        std::array<std::int32_t, 3> min { 0, 0, 0 };
        std::int32_t dim = 1;
    };

    GeoParticleCdf cdf;
    std::vector<Box> boxes;
    openvdb::math::Transform::ConstPtr transform;
    // The sum of the boxes' weights, in world units cubed (times density for fog).
    double weight = 0.;

    double total() const
    {
        return weight;
    }
};

/**
 * @brief The birth distribution of one grid. totalVolume is in world units cubed: the interior's
 * volume for an SDF, the volume times density times the density scale for fog.
 **/
struct GeoParticleVolumeCdf {
    // Null when nothing in the grid can take a birth.
    std::shared_ptr<const GeoParticleVolumeTable> table;
    double totalVolume = 0.;

    bool empty() const
    {
        return !table || table->cdf.empty() || !(table->total() > 0.) || !(totalVolume > 0.);
    }
};

namespace GeoParticleVolume {
/**
 * @brief The distribution of @p grid in @p mode. Inside SDF weights each box by its voxel count
 * times the transform's voxel volume; Fog Density also by max(value, 0) times @p densityScale.
 * A non-linear transform has each box's voxel volume measured at the box's centre. Returns an
 * empty distribution, with *stopped set, as soon as @p aborted returns true.
 **/
GeoParticleVolumeCdf build(const openvdb::FloatGrid& grid,
                           GeoParticleVolumeModeEnum mode,
                           double densityScale,
                           const std::function<bool()>& aborted = std::function<bool()>(),
                           bool* stopped = nullptr);

/**
 * @brief build() through a process-wide cache keyed by @p grid's content hash and @p mode; the
 * density scale only scales totalVolume, so changing it reuses the cached table. False, caching
 * nothing, when @p grid does not hold an openvdb::FloatGrid or when aborted.
 **/
bool cached(const GeoVDBGrid& grid,
            GeoParticleVolumeModeEnum mode,
            double densityScale,
            GeoParticleVolumeCdf* cdf,
            const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The world position in the box the uniform 64-bit number @p uniform picks, jittered
 * uniformly inside it by @p jitter, each in [0, 1). The origin for an empty @p cdf.
 **/
std::array<double, 3> position(const GeoParticleVolumeCdf& cdf,
                               std::uint64_t uniform,
                               const std::array<double, 3>& jitter);

/**
 * @brief position() with the pick (GeoParticleRandom::bits()) and the jitter drawn from @p random
 * for @p particle, in the four dimensions from @p firstDimension on.
 **/
std::array<double, 3> sample(const GeoParticleVolumeCdf& cdf,
                             const GeoParticleRandom& random,
                             std::uint64_t particle,
                             std::uint64_t firstDimension = 0);

/** @brief Empties the cache. */
void clearCache();

/** @brief How many tables the cache holds. */
std::size_t cacheSize();
} // namespace GeoParticleVolume

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoParticleVolume_h

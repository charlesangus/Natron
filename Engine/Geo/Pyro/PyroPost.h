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

#ifndef Engine_Geo_Pyro_PyroPost_h
#define Engine_Geo_Pyro_PyroPost_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * The post-process of a pyro output: prepares named VDB grids for storage and rendering. Float
 * and vector (Vec3s) grids are processed; every other grid passes through untouched.
 **/

// The grid metadata Compute Min/Max Values writes: the smallest and largest value of a float grid
// or length of a vector grid, background included, as double metadata.
inline constexpr const char* kPyroPostMinMeta = "pyroMin";
inline constexpr const char* kPyroPostMaxMeta = "pyroMax";

/**
 * Steps run in this order: combine same-named grids, merge vector components, add wind, fold
 * flame into density, cull, resample, convert to half precision, compute min and max.
 **/
struct PyroPostParams {
    // Adds windDirection (normalised) times windSpeed to the active voxels of the Vec3s grid named velocityVolume.
    bool addWind = false;
    std::string velocityVolume = "vel";
    std::array<double, 3> windDirection { 1., 0., 0. };
    double windSpeed = 1.;

    bool computeMinMax = false;

    // Grids sharing a name become one: the larger value where they overlap.
    bool combineVolumes = false;

    // Values are rounded to half precision and the grid is marked to be stored as half floats.
    bool use16BitFloat = false;

    // Deactivates voxels outside the active region of the grid named cullMaskVolume whose value
    // there is at least cullThreshold. Without a mask grid it deactivates, in each grid, the
    // voxels whose value, or vector length, is below cullThreshold.
    bool cullVolume = false;
    std::string cullMaskVolume = "density";
    double cullThreshold = 0.001;

    // Grids matching this name pattern (a scalar grid "vel.x" matches as "vel" too) are resampled
    // to voxels voxelSizeScale times as large.
    std::string resampleVolumes = "*";
    double voxelSizeScale = 1.;

    // Where above 0, the density grid takes the larger of itself and the flame grid times this.
    double flameDensity = 0.;

    // Names whose ".x", ".y" and ".z" float grids are merged into one Vec3s grid of that name.
    std::string vectorVdbs = "vel";
    std::string densityVolume = "density";
    std::string flameVolume = "flame";
};

/** @brief A named grid, and the index of the input it came from (-1 for one the post-process made). */
struct PyroPostGrid {
    std::string name;
    GeoVDBGridBaseConstPtr grid;
    int source = -1;
    // Set once the grid is a copy this post-process may edit.
    bool owned = false;
};

/**
 * @brief Post-processes @p grids in place. Anything skipped is named in @p notes. Returns false
 * with @p error set when @p aborted asks to stop ("aborted").
 **/
bool pyroPostProcess(std::vector<PyroPostGrid>* grids,
                     const PyroPostParams& params,
                     std::vector<std::string>* notes,
                     std::string* error,
                     const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

/**
 * @brief pyroPostProcess() over the VDB primitives of @p builder: a primitive whose grid changed
 * takes the new one, one merged into another is deleted, and a grid the post-process made is
 * appended.
 **/
bool pyroPostProcessDetail(GeoDetailBuilder& builder,
                           const PyroPostParams& params,
                           std::vector<std::string>* notes,
                           std::string* error,
                           const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroPost_h

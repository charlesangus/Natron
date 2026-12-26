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

#ifndef Engine_Geo_VolumeGuides_h
#define Engine_Geo_VolumeGuides_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <span>
#include <string>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

inline constexpr const char* kVolumeGuideValueAttrib = "guideValue";
inline constexpr const char* kVolumeGuideGridAttrib = "guideGrid";

enum class VolumeGuideMode {
    ePlane = 0,
    ePoints,
    eVectors,
    eBounds,
};

enum class VolumeGuideAxis {
    eX = 0,
    eY,
    eZ,
};

typedef std::array<float, 3> VolumeGuideColor;

struct VolumeGuideSettings {
    VolumeGuideMode mode = VolumeGuideMode::ePlane;
    VolumeGuideAxis planeAxis = VolumeGuideAxis::eZ;
    double planeOffset = 0.5;
    std::array<double, 2> range = { 0., 1. };
    // Evenly spaced from the low end of the range to the high end; empty for volumeGuideDefaultRamp().
    std::vector<VolumeGuideColor> colorRamp;
    /**
     * When on, Plane, Points and Vectors sample the grid trilinearly at the centres of a lattice of
     * divisions cells (world X, Y, Z) spread over the world bounds of the active voxels, instead of
     * one sample per voxel; a sample outside the active voxels is skipped. Plane uses the
     * divisions of its two in-plane axes and faces the world axis Plane Axis names. Points are
     * half a cell across and a vector at the top of the range is one cell long, the cell's
     * smallest side. Bounds ignores it.
     */
    bool overrideDivisions = false;
    std::array<int, 3> divisions = { 40, 40, 40 };
};

struct VolumeGuideGrid {
    GeoVDBGridBaseConstPtr grid;
    std::string name;
};

/** @brief Blue, cyan, green, yellow, red. */
const std::vector<VolumeGuideColor>& volumeGuideDefaultRamp();

/** @brief @p ramp at @p t, clamped to [0, 1]; the default ramp when @p ramp is empty. */
VolumeGuideColor volumeGuideColor(const std::vector<VolumeGuideColor>& ramp,
                                  double t);

/** @brief Where @p value falls in @p range, clamped to [0, 1]; with both ends equal, 1 from the low end up. */
double volumeGuideRampPosition(double value,
                               const std::array<double, 2>& range);

/**
 * @brief Where a level set's @p value falls on the ramp: 0.5 on the surface, 0 at minus
 * @p background and below, 1 at plus it and above. With a background that is not positive, only
 * the sign counts.
 **/
double volumeGuideLevelSetPosition(double value,
                                   double background);

/**
 * @brief Appends one guide per grid of @p grids, in order, to @p builder. The first guide drawn
 * stays where its grid is; each later one is moved along X to start a gap past the end of the one
 * before, so that guides of grids sharing a space do not cover each other. A null or empty grid
 * draws nothing and says nothing; a grid the mode cannot draw adds a line to @p notes. Returns how
 * many guides were drawn; once @p aborted returns true, stops and returns 0 with nothing appended.
 **/
int volumeAppendGuides(GeoDetailBuilder& builder,
                       std::span<const VolumeGuideGrid> grids,
                       const VolumeGuideSettings& settings,
                       std::vector<std::string>* notes,
                       const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

/** @brief The VDB primitives of @p detail whose names match @p pattern (geoNameMatchesPattern()), in primitive order. */
std::vector<VolumeGuideGrid> volumeGuideGridsOf(const GeoDetail& detail,
                                                const std::string& pattern);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_VolumeGuides_h

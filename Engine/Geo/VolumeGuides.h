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

/*
 * Volume guides: geometry drawn from VDB grids so the 3D view can show what they hold. Every guide
 * point carries its colour in the point attribute Cd, the raw value it stands for in
 * kVolumeGuideValueAttrib and the name of its grid in kVolumeGuideGridAttrib; guide primitives
 * carry that name in the primitive attribute kGeoNameAttr too.
 *
 *   - Plane: a slice through the grid's active voxels, one quad per voxel of the slice, each with
 *     its own four points and the colour of the voxel's value. Inactive voxels inside the slice
 *     are drawn too, so a level set's interior shows its negative background.
 *   - Points: a point per active voxel at its centre, pscale half a voxel.
 *   - Vectors: for vector grids, a two-point polyline per active voxel from its centre along the
 *     vector, one voxel long at the top of the range and shorter below it.
 *   - Bounds: the box around the active voxels, six open polylines over eight points: two closed
 *     loops and the four edges joining them.
 *
 * Scalar values map through the range onto the colour ramp; vector values by their length. Level
 * sets map their band, minus the background to plus it, onto the ramp instead, so the surface
 * sits at its middle and the sign picks the half.
 */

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
    // The plane's normal, along the grid's index axes.
    VolumeGuideAxis planeAxis = VolumeGuideAxis::eZ;
    // Where the plane crosses the active voxels along planeAxis: 0 the first layer, 1 the last.
    double planeOffset = 0.5;
    std::array<double, 2> range = { 0., 1. };
    // Evenly spaced from the low end of the range to the high end; empty for volumeGuideDefaultRamp().
    std::vector<VolumeGuideColor> colorRamp;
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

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

#ifndef Engine_Geo_Pyro_PyroRasterize_h
#define Engine_Geo_Pyro_PyroRasterize_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <string_view>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * The profile of the sphere each point is splatted with. Box and Gaussian have the point's
 * radius; Cubic Spline ignores it and spreads each point over the 4x4x4 voxels around it with the
 * separable cubic B-spline, whose weights sum to one, so it defines values at voxel centres.
 **/
enum PyroRasterizeFilterEnum {
    ePyroRasterizeFilterBox = 0,
    ePyroRasterizeFilterGaussian,
    ePyroRasterizeFilterCubicSpline,
};

/**
 * How the points overlapping a voxel combine into its value. w is a point's filter weight there
 * and c its coverage.
 **/
enum PyroRasterizeMethodEnum {
    // sum(c w a) / sum(c w).
    ePyroRasterizeMethodWeightedAverage = 0,
    // The weighted average times min(1, sum(c w)), fading out where the points thin out.
    ePyroRasterizeMethodCoveredAverage,
    // sum(w a).
    ePyroRasterizeMethodAccumulated,
    // The value of one overlapping point, picked with probability proportional to c w by a hash
    // of the voxel and the point, so the pick does not depend on threads or point order.
    ePyroRasterizeMethodStochastic,
    // The largest value of the overlapping points, per component.
    ePyroRasterizeMethodMaximum,
};

struct PyroRasterizeRule {
    // Volume names, as geoNameMatchesPattern() reads them.
    std::string attributes = "*";
    PyroRasterizeMethodEnum method = ePyroRasterizeMethodWeightedAverage;
};

struct PyroRasterizeParams {
    // Group pattern read as points (geoSelectGroupAs()), so a primitive group selects its
    // points; blank selects every point.
    std::string group;
    // Point attribute names; each match that is a float of one or three components becomes a volume.
    std::string attributes = "density";
    // When the points have this string attribute, a point only feeds the volumes whose names match
    // its value read as a name pattern.
    bool useSourceAttribute = false;
    std::string sourceAttribute = "name";
    // Float volumes matching it are fog volumes; the others are of unknown class, which the viewer
    // does not draw as fog.
    std::string visibleVolumes = "density";
    PyroRasterizeFilterEnum filter = ePyroRasterizeFilterGaussian;
    double voxelSize = 0.1;
    // A point's radius is |pscale| (1 without one) times this.
    double particleScale = 1.;
    // Box and Gaussian radii are widened to at least this many voxels, keeping each point's total.
    double minimumFilterSize = 1.;
    // Each point with v is splatted blurSamples times along v over the shutter interval, sharing
    // its weight equally. The interval, in frames, runs from shutter * (shutterOffset - 1) / 2 to
    // shutter * (shutterOffset + 1) / 2; v is in units per second.
    bool velocityBlur = false;
    double shutter = 0.5;
    double shutterOffset = 0.;
    int blurSamples = 5;
    double framesPerSecond = 24.;
    // c is this attribute's first component (1 without it) times coverageScale. Its own volume,
    // when Attributes asks for it, stamps the attribute times coverageScale and is always
    // Accumulated whatever the rules say.
    std::string coverageAttribute = "density";
    double coverageScale = 1.;
    // Makes Covered Average, not Weighted Average, the method of volumes no rule names.
    bool normalizeByClampedCoverage = false;
    // The first rule whose pattern matches a volume picks its method.
    std::vector<PyroRasterizeRule> rules;
};

/**
 * @brief The integral of a filter of @p radius over space for a weight of one at its centre: for
 * Cubic Spline, whose support is two voxels, that of a point spread over voxels of radius / 2.
 **/
double pyroRasterizeFilterVolume(PyroRasterizeFilterEnum filter,
                                 double radius);

/** @brief The method the volume named @p name is stamped with. */
PyroRasterizeMethodEnum pyroRasterizeMethodFor(const PyroRasterizeParams& params,
                                               std::string_view name);

/**
 * @brief Splats the selected live points of @p source into one grid per matching attribute, in
 * name order: FloatGrid for one component, Vec3fGrid for three (v with the velocity vector
 * type), each on a linear transform of the voxel size with voxel centres on multiples of it. A
 * Box or Gaussian point adds c times its filter volume at its own radius, spread over the widened
 * filter; with the coverage volume's accumulation, a large point of coverage 1 reads 1 inside.
 * Voxels a point's filter touches are active. Work is split per 8^3 leaf and every voxel sums its
 * points in point order, so the result is the same for any thread count. @p aborted is asked on
 * the calling thread between batches of points and of leaves; once it says so, nothing is
 * returned and the call fails with @p error "aborted". False with @p error set for a voxel size
 * that is not positive and finite or a malformed group.
 **/
bool pyroRasterize(const GeoDetail& source,
                   const PyroRasterizeParams& params,
                   GeoVDBConvertResult* result,
                   std::string* error,
                   const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroRasterize_h

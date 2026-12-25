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

#ifndef Engine_Nodes_Geometry_VolumeFilterOps_h
#define Engine_Nodes_Geometry_VolumeFilterOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>

#include "Engine/Geo/Sparse/SparseTileFilter.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"

#define kVolumeFilterParamFilterType "filterType"
#define kVolumeFilterParamRadius "radius"
#define kVolumeFilterParamRadiusUnits "radiusUnits"
#define kVolumeFilterParamIterations "iterations"
#define kVolumeFilterParamAmount "amount"
#define kVolumeFilterParamThreshold "threshold"

NATRON_NAMESPACE_ENTER

enum VolumeFilterRadiusUnitsEnum {
    eVolumeFilterRadiusUnitsVoxels = 0,
    eVolumeFilterRadiusUnitsWorld,
};

/** @brief What VolumeBlur and VolumeSharpen share: the grids, the blur and the alpha mask. */
struct VolumeFilterParams {
    // Globs over VDB primitive names, ^ excluding.
    std::string group = "*";
    SparseTileFilterKernel kernel = SparseTileFilterKernel::eGaussian;
    double radius = 1.;
    VolumeFilterRadiusUnitsEnum radiusUnits = eVolumeFilterRadiusUnitsVoxels;
    int iterations = 1;
    // The first VDB of the mask input matching alphaMask blends the result with the input per voxel.
    bool useAlphaMask = false;
    std::string alphaMask = "*";
    bool invertAlphaMask = false;
    double minMaskCutoff = 0.;
    double maxMaskCutoff = 1.;
};

struct VolumeSharpenParams {
    VolumeFilterParams filter;
    double amount = 1.;
    double threshold = 0.;
};

/** @brief How volumeFilterApply runs. */
struct VolumeFilterExec {
    // Asked on the calling thread only, between grids and while one filters; true stops the work.
    std::function<bool()> aborted;
};

/**
 * @brief Blurs, or with @p sharpen set sharpens, each float, double, Vec3f or Vec3d grid that
 * params.group selects in @p builder, each a new grid under the same name with the metadata,
 * class and transform of the old. Only active values are filtered; inactive voxels read as the
 * background and keep their values. The input's active voxels stay active; a blur also activates
 * the voxels it carries values into. A zero radius, zero iterations or, sharpening, a zero amount
 * leaves every grid as it is. SDFs, other value types and grids with no active voxels are left as
 * they are, the first two with a note in @p notes (may be null). False with @p error set for bad
 * settings or an empty mask range, and with @p error "aborted" when exec.aborted stops it. A
 * failure or an abort replaces no grid.
 **/
bool volumeFilterApply(GeoDetailBuilder& builder,
                       const VolumeFilterParams& params,
                       const VolumeSharpenParams* sharpen,
                       const GeoDetail* mask,
                       VDBNotes* notes,
                       std::string* error,
                       const VolumeFilterExec& exec = VolumeFilterExec());

std::string volumeFilterTr(const char* text);

/** @brief The knobs behind VolumeFilterParams, created in two runs so a node's own sit between. */
struct VolumeFilterKnobs {
    KnobStringWPtr group;
    KnobBoolWPtr useAlphaMask;
    KnobStringWPtr alphaMask;
    KnobChoiceWPtr filterType;
    KnobDoubleWPtr radius;
    KnobChoiceWPtr radiusUnits;
    KnobIntWPtr iterations;
    KnobBoolWPtr invertAlphaMask;
    KnobDoubleWPtr minMaskCutoff;
    KnobDoubleWPtr maxMaskCutoff;

    void createFilter(KnobHolder* holder,
                      const KnobPagePtr& page,
                      const std::string& groupToolTip,
                      const std::string& radiusToolTip,
                      const std::string& iterationsToolTip);

    void createMask(KnobHolder* holder,
                    const KnobPagePtr& page);

    void updateVisibility() const;

    bool drivesVisibility(const KnobI* k) const;

    VolumeFilterParams read(double time,
                            ViewSpec view) const;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VolumeFilterOps_h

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

#ifndef Engine_Nodes_Geometry_VDBSdfOps_h
#define Engine_Nodes_Geometry_VDBSdfOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <QtCore/QCoreApplication>

#include "Engine/Geo/GeoOpenVDBLevelSetTools.h"

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

#define kVDBSdfParamGroup "group"
#define kVDBSdfParamUseAlphaMask "useAlphaMask"
#define kVDBSdfParamAlphaMask "alphaMask"
#define kVDBSdfParamAssumeUniformScaling "assumeUniformScaling"
#define kVDBSdfParamInvertAlphaMask "invertAlphaMask"
#define kVDBSdfParamMinMaskCutoff "minMaskCutoff"
#define kVDBSdfParamMaxMaskCutoff "maxMaskCutoff"
#define kVDBSdfParamTrim "trim"

NATRON_NAMESPACE_ENTER

struct VDBSelected {
    GeoOffset primitive;
    std::string name;
    GeoVDBGridBaseConstPtr grid;
};

/** @brief The VDB primitives of @p detail whose names match @p group, in primitive order. */
inline std::vector<VDBSelected>
vdbSelect(const GeoDetail& detail,
          const std::string& group)
{
    std::vector<VDBSelected> selected;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        std::string name(geoVDBName(detail, prim));
        if (geoNameMatchesPattern(group, name)) {
            selected.push_back(VDBSelected { prim, std::move(name), geoVDBGrid(detail, prim) });
        }
    });

    return selected;
}

/**
 * @brief What an op leaves for the node to show: warnings, and the info line for grids a glob
 * picked up that the op does not take, which is routine (the attribute grids beside an SDF) where
 * one named exactly in the group was meant to be edited.
 **/
struct VDBNotes {
    std::vector<std::string> warnings;
    std::vector<std::string> info;

    void warn(const std::string& text)
    {
        warnings.push_back(text);
    }

    void skipped(const std::string& group,
                 const std::string& name,
                 const std::string& text)
    {
        std::istringstream tokens(group);
        std::string token;
        while (tokens >> token) {
            if (token == name) {
                warnings.push_back(text);

                return;
            }
        }
        info.push_back(text);
    }
};

inline bool
vdbFail(std::string* error,
        const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

enum VDBSdfTrimEnum {
    eVDBSdfTrimNone = 0,
    eVDBSdfTrimInterior,
    eVDBSdfTrimExterior,
    eVDBSdfTrimAll,
};

/** @brief The grid selection, alpha mask and trimming the level set filters share. */
struct VDBSdfFilterParams {
    // Globs over VDB primitive names, ^ excluding.
    std::string group = "*";
    // The first VDB of the mask input matching alphaMask scales the filter's speed per voxel.
    bool useAlphaMask = false;
    std::string alphaMask = "*";
    bool invertAlphaMask = false;
    double minMaskCutoff = 0.;
    double maxMaskCutoff = 1.;
    bool assumeUniformScaling = false;
    VDBSdfTrimEnum trim = eVDBSdfTrimAll;
};

/**
 * @brief A filtered deep copy of @p source, a level set of GridT. @p filter is called once with
 * the openvdb::tools::LevelSetFilter over the copy, the alpha mask (or null) and the voxel size.
 **/
template <typename GridT, typename Fn>
typename GridT::Ptr
vdbFilterSdf(const openvdb::GridBase& source,
             const VDBSdfFilterParams& params,
             const openvdb::FloatGrid* mask,
             const Fn& filter)
{
    typename GridT::Ptr grid = openvdb::gridPtrCast<GridT>(source.deepCopyGrid());
    // LevelSetTracker refuses voxels that are not cubes even though it only reads their x size,
    // so with Assume Uniform Scaling the grid is filtered under a cubic transform and given its
    // own back.
    openvdb::math::Transform::Ptr original;
    if (!grid->hasUniformVoxels()) {
        original = grid->transformPtr();
        grid->setTransform(openvdb::math::Transform::createLinearTransform(original->voxelSize()[0]));
    }
    {
        openvdb::tools::LevelSetFilter<GridT> f(*grid);
        f.setTrimming(openvdb::tools::lstrack::TrimMode(int(params.trim)));
        if (mask) {
            f.setMaskRange(float(params.minMaskCutoff), float(params.maxMaskCutoff));
            f.invertMask(params.invertAlphaMask);
        }
        filter(f, mask, double(grid->voxelSize()[0]));
    }
    if (original) {
        grid->setTransform(original);
    }

    return grid;
}

/**
 * @brief Replaces each level set of float or double values that params.group selects in
 * @p builder by its copy run through @p filter (see vdbFilterSdf()). Other grids are left with a
 * note; @p notes may be null. False with @p error set for an empty mask range.
 **/
template <typename Fn>
bool
vdbFilterSdfs(GeoDetailBuilder& builder,
              const VDBSdfFilterParams& params,
              const GeoDetail* maskDetail,
              VDBNotes* notes,
              std::string* error,
              const Fn& filter)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    openvdb::FloatGrid::ConstPtr mask;
    if (params.useAlphaMask) {
        if (!(params.minMaskCutoff < params.maxMaskCutoff)) {
            return vdbFail(error, "Min Mask Cutoff must be below Max Mask Cutoff.");
        }
        const GeoVDBGridBaseConstPtr found = maskDetail ? geoFindVDB(*maskDetail, params.alphaMask) : GeoVDBGridBaseConstPtr();
        const bool scalar = found
            && (found->isType<openvdb::FloatGrid>() || found->isType<openvdb::DoubleGrid>() || found->isType<openvdb::Int32Grid>()
                || found->isType<openvdb::Int64Grid>() || found->isType<openvdb::BoolGrid>());
        if (scalar) {
            std::string why;
            const GeoVDBGridBaseConstPtr asFloat = found->isType<openvdb::FloatGrid>() ? found : geoVDBConvertValues(found, eGeoVDBValueTypeFloat, eGeoVDBPrecision32, &why);
            mask = asFloat ? openvdb::gridConstPtrCast<openvdb::FloatGrid>(asFloat) : openvdb::FloatGrid::ConstPtr();
        }
        if (found && !scalar) {
            notes->warn("The Alpha Mask VDB " + geoVDBGridName(*found) + " holds " + found->valueType()
                        + " values, not one number per voxel, so the grids were filtered everywhere.");
        } else if (!mask) {
            notes->warn("No VDB on the Mask input that Alpha Mask matches holds numbers, so the grids were filtered "
                        "everywhere.");
        }
    }

    for (const VDBSelected& s : vdbSelect(builder.detail(), params.group)) {
        const bool isFloat = s.grid->isType<openvdb::FloatGrid>();
        if ((!isFloat && !s.grid->isType<openvdb::DoubleGrid>()) || (s.grid->getGridClass() != openvdb::GRID_LEVEL_SET)) {
            notes->skipped(params.group, s.name, s.name + " is not an SDF of float or double values, so it was left as it is.");
            continue;
        }
        if (!s.grid->hasUniformVoxels() && !params.assumeUniformScaling) {
            notes->skipped(params.group, s.name, s.name + " has voxels that are not cubes, so it was left as it is; "
                                                          "Assume Uniform Scaling filters it as if they were.");
            continue;
        }
        if (isFloat) {
            geoReplaceVDBGrid(builder, s.primitive, vdbFilterSdf<openvdb::FloatGrid>(*s.grid, params, mask.get(), filter));
        } else {
            geoReplaceVDBGrid(builder, s.primitive, vdbFilterSdf<openvdb::DoubleGrid>(*s.grid, params, mask.get(), filter));
        }
    }

    return true;
}

inline std::string
vdbSdfTr(const char* text)
{
    return QCoreApplication::translate("VDBSdfFilter", text).toStdString();
}

/** @brief The knobs behind VDBSdfFilterParams, created in three runs so a node's own sit between. */
struct VDBSdfFilterKnobs {
    KnobStringWPtr group;
    KnobBoolWPtr useAlphaMask;
    KnobStringWPtr alphaMask;
    KnobBoolWPtr assumeUniformScaling;
    KnobBoolWPtr invertAlphaMask;
    KnobDoubleWPtr minMaskCutoff;
    KnobDoubleWPtr maxMaskCutoff;
    KnobChoiceWPtr trim;

    void createSelection(KnobHolder* holder,
                         const KnobPagePtr& page,
                         const std::string& groupToolTip)
    {
        const VDBSdfFilterParams defaults;
        group = geoAddStringKnob(holder, page, vdbSdfTr("Group"), kVDBSdfParamGroup, groupToolTip, defaults.group);
        useAlphaMask = geoAddBoolKnob(holder, page, vdbSdfTr("Use Alpha Mask"), kVDBSdfParamUseAlphaMask,
                                      vdbSdfTr("Scale how far the filter moves the surface by a VDB on the Mask input, "
                                               "read as 0 to 1 between Min Mask Cutoff and Max Mask Cutoff."),
                                      defaults.useAlphaMask);
        alphaMask = geoAddStringKnob(holder, page, vdbSdfTr("Alpha Mask"), kVDBSdfParamAlphaMask,
                                     vdbSdfTr("The VDB of the Mask input, by name pattern, that masks the filter; the "
                                              "first that matches is used. It may have other voxels than the grids."),
                                     defaults.alphaMask);
    }

    void createUniformScaling(KnobHolder* holder,
                              const KnobPagePtr& page)
    {
        assumeUniformScaling = geoAddBoolKnob(holder, page, vdbSdfTr("Assume Uniform Scaling"), kVDBSdfParamAssumeUniformScaling,
                                              vdbSdfTr("Filter grids whose voxels are not cubes as if they were, taking "
                                                       "their size along x. Without it such grids are left as they are."),
                                              VDBSdfFilterParams().assumeUniformScaling);
    }

    void createMaskAndTrim(KnobHolder* holder,
                           const KnobPagePtr& page)
    {
        const VDBSdfFilterParams defaults;
        invertAlphaMask = geoAddBoolKnob(holder, page, vdbSdfTr("Invert Alpha Mask"), kVDBSdfParamInvertAlphaMask,
                                         vdbSdfTr("Filter where the mask is low instead of where it is high."),
                                         defaults.invertAlphaMask);
        minMaskCutoff = geoAddDoubleKnob(holder, page, vdbSdfTr("Min Mask Cutoff"), kVDBSdfParamMinMaskCutoff,
                                         vdbSdfTr("Mask values at or below this leave the surface where it is."),
                                         defaults.minMaskCutoff, std::numeric_limits<double>::lowest(), 1.);
        minMaskCutoff.lock()->setDisplayMinimum(0.);
        maxMaskCutoff = geoAddDoubleKnob(holder, page, vdbSdfTr("Max Mask Cutoff"), kVDBSdfParamMaxMaskCutoff,
                                         vdbSdfTr("Mask values at or above this filter fully; values between the "
                                                  "cutoffs ease in smoothly."),
                                         defaults.maxMaskCutoff, std::numeric_limits<double>::lowest(), 1.);
        maxMaskCutoff.lock()->setDisplayMinimum(0.);
        std::vector<ChoiceOption> modes;
        modes.push_back(ChoiceOption("none", vdbSdfTr("None"), vdbSdfTr("Keep every voxel the filter leaves.")));
        modes.push_back(ChoiceOption("interior", vdbSdfTr("Interior"),
                                     vdbSdfTr("Voxels inside the surface beyond the narrow band take the background.")));
        modes.push_back(ChoiceOption("exterior", vdbSdfTr("Exterior"),
                                     vdbSdfTr("Voxels outside the surface beyond the narrow band take the background.")));
        modes.push_back(ChoiceOption("all", vdbSdfTr("All"),
                                     vdbSdfTr("Every voxel beyond the narrow band takes the background.")));
        trim = geoAddChoiceKnob(holder, page, vdbSdfTr("Trim"), kVDBSdfParamTrim,
                                vdbSdfTr("Which voxels beyond the narrow band are reset to the background. Trimming "
                                         "saves memory and turns a dense SDF into a narrow band one."),
                                modes, int(defaults.trim));
    }

    void updateVisibility() const
    {
        const KnobBoolPtr masked = useAlphaMask.lock();
        const bool on = masked && masked->getValue();
        geoSetKnobVisible(alphaMask, on);
        geoSetKnobVisible(invertAlphaMask, on);
        geoSetKnobVisible(minMaskCutoff, on);
        geoSetKnobVisible(maxMaskCutoff, on);
    }

    bool drivesVisibility(const KnobI* k) const
    {
        const KnobBoolPtr masked = useAlphaMask.lock();

        return masked && (k == masked.get());
    }

    VDBSdfFilterParams read(double time,
                            ViewSpec view) const
    {
        VDBSdfFilterParams p;
        p.group = geoKnobValueAt<std::string>(group, p.group, time, view);
        p.useAlphaMask = geoKnobValueAt<bool>(useAlphaMask, p.useAlphaMask, time, view);
        p.alphaMask = geoKnobValueAt<std::string>(alphaMask, p.alphaMask, time, view);
        p.assumeUniformScaling = geoKnobValueAt<bool>(assumeUniformScaling, p.assumeUniformScaling, time, view);
        p.invertAlphaMask = geoKnobValueAt<bool>(invertAlphaMask, p.invertAlphaMask, time, view);
        p.minMaskCutoff = geoKnobValueAt<double>(minMaskCutoff, p.minMaskCutoff, time, view);
        p.maxMaskCutoff = geoKnobValueAt<double>(maxMaskCutoff, p.maxMaskCutoff, time, view);
        const int t = geoKnobValueAt<int>(trim, int(p.trim), time, view);
        if ((t >= eVDBSdfTrimNone) && (t <= eVDBSdfTrimAll)) {
            p.trim = VDBSdfTrimEnum(t);
        }

        return p;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBSdfOps_h

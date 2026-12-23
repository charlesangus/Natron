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

#ifndef Engine_Nodes_Geometry_VDBActivate_h
#define Engine_Nodes_Geometry_VDBActivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBACTIVATE "VDBActivate"

#define kVDBActivateParamGroup "group"
#define kVDBActivateParamRegion "region"
#define kVDBActivateParamRegionOperation "regionOperation"
#define kVDBActivateParamBoundsMin "boundsMin"
#define kVDBActivateParamBoundsMax "boundsMax"
#define kVDBActivateParamReferenceVDB "referenceVDB"
#define kVDBActivateParamCull "cull"
#define kVDBActivateParamCullThreshold "cullThreshold"
#define kVDBActivateParamDeactivateBackground "deactivateBackground"
#define kVDBActivateParamBackgroundTolerance "backgroundTolerance"
#define kVDBActivateParamPrune "prune"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBActivateInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
    InputSpec { .label = "Reference", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

enum VDBActivateRegionEnum {
    eVDBActivateRegionNone = 0,
    eVDBActivateRegionBounds,
    eVDBActivateRegionReference,
};

enum VDBActivateRegionOperationEnum {
    // Voxels in the region become active; the others keep their state.
    eVDBActivateRegionOperationActivate = 0,
    // Voxels outside the region become inactive.
    eVDBActivateRegionOperationClip,
    // The active voxels become exactly the region.
    eVDBActivateRegionOperationActivateAndClip,
};

/** @brief Runs in this order: the region, the cull, the background deactivation, the prune. */
struct VDBActivateParams {
    // Globs over VDB primitive names, ^ excluding.
    std::string group = "*";
    VDBActivateRegionEnum region = eVDBActivateRegionNone;
    VDBActivateRegionOperationEnum regionOperation = eVDBActivateRegionOperationActivate;
    // Bounds region: a world-space box; a voxel is in it when its centre is.
    std::array<double, 3> boundsMin { -1., -1., -1. };
    std::array<double, 3> boundsMax { 1., 1., 1. };
    // Reference region: the active voxels of the first VDB of the reference input that matches.
    std::string referenceVDB = "*";
    // Active voxels whose value, or vector length, is below cullThreshold become inactive and take
    // the background. SDFs and bool grids are left out.
    bool cull = false;
    double cullThreshold = 0.001;
    // Active voxels within backgroundTolerance of the background become inactive.
    bool deactivateBackground = false;
    double backgroundTolerance = 0.;
    // Inactive regions collapse into background tiles (inside and outside tiles for an SDF).
    bool prune = true;
};

class VDBActivate
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBACTIVATE,
        .label = "VDBActivate",
        .description = "Change which voxels of the VDB primitives of the input are active: activate or clip them to "
                       "a box or to the active voxels of a VDB on the Reference input, deactivate those below a "
                       "threshold or at the background, and prune what is inactive. Other geometry, and VDB "
                       "primitives the group leaves out, pass through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBActivateInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBActivate(node);
    }

    explicit VDBActivate(NodePtr node);

    virtual ~VDBActivate();

    /**
     * @brief Changes the active voxels of the VDB primitives of @p builder that params.group
     * selects, keeping their names. @p reference is the detail whose VDB matching
     * params.referenceVDB gives the region in reference mode; it may be null otherwise. Grids of a
     * value type it cannot edit, and SDFs and bool grids for the cull, are left with a note in
     * @p notes, which may be null. False with @p error set for bounds that are empty on an axis or
     * reference mode without a matching reference VDB.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBActivateParams& params,
                      const GeoDetail* reference,
                      VDBNotes* notes,
                      std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();

    VDBActivateParams readParams(double time,
                                 ViewSpec view) const;

    KnobStringWPtr _group;
    KnobChoiceWPtr _region;
    KnobChoiceWPtr _regionOperation;
    KnobDoubleWPtr _boundsMin;
    KnobDoubleWPtr _boundsMax;
    KnobStringWPtr _referenceVDB;
    KnobBoolWPtr _cull;
    KnobDoubleWPtr _cullThreshold;
    KnobBoolWPtr _deactivateBackground;
    KnobDoubleWPtr _backgroundTolerance;
    KnobBoolWPtr _prune;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBActivate_h

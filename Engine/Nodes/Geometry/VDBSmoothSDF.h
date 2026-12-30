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

#ifndef Engine_Nodes_Geometry_VDBSmoothSDF_h
#define Engine_Nodes_Geometry_VDBSmoothSDF_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBSMOOTHSDF "VDBSmoothSDF"

#define kVDBSmoothSDFParamOperation "operation"
#define kVDBSmoothSDFParamFilterVoxelRadius "filterVoxelRadius"
#define kVDBSmoothSDFParamIterations "iterations"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBSmoothSDFInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
    InputSpec { .label = "Mask", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

enum VDBSmoothSDFOperationEnum {
    eVDBSmoothSDFOperationMean = 0,
    eVDBSmoothSDFOperationGaussian,
    eVDBSmoothSDFOperationMedian,
    eVDBSmoothSDFOperationMeanCurvature,
    eVDBSmoothSDFOperationLaplacian,
};

struct VDBSmoothSDFParams {
    VDBSdfFilterParams filter;
    VDBSmoothSDFOperationEnum operation = eVDBSmoothSDFOperationMean;
    // Voxels; the mean, gaussian and median filters read a cube twice this plus one wide.
    int filterVoxelRadius = 1;
    int iterations = 1;
};

class VDBSmoothSDF
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBSMOOTHSDF,
        .label = "VDBSmoothSDF",
        .description = "Smooth the signed distance fields among the VDB primitives of the input by moving their "
                       "surface: a mean, gaussian or median filter of the distances, or a flow along the normals "
                       "driven by the curvature, which flattens bumps and keeps flat regions. The fields stay "
                       "valid distances. A VDB on the Mask input can limit where it acts. Other geometry, and VDB "
                       "primitives the group leaves out, pass through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBSmoothSDF.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBSmoothSDFInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBSmoothSDF(node);
    }

    explicit VDBSmoothSDF(NodePtr node);

    virtual ~VDBSmoothSDF();

    /**
     * @brief Smooths the level sets of @p builder that params.filter.group selects, each a new copy
     * under the same name. @p mask is the detail holding the alpha mask VDB; it may be null. Grids
     * that cannot be smoothed are left with a note in @p notes. False with @p error set for a radius
     * below 1, negative iterations or an empty mask range.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBSmoothSDFParams& params,
                      const GeoDetail* mask,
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

    VDBSmoothSDFParams readParams(double time,
                                  ViewSpec view) const;

    VDBSdfFilterKnobs _filter;
    KnobChoiceWPtr _operation;
    KnobIntWPtr _filterVoxelRadius;
    KnobIntWPtr _iterations;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBSmoothSDF_h

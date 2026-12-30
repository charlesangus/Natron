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

#ifndef Engine_Nodes_Geometry_VDBAnalysis_h
#define Engine_Nodes_Geometry_VDBAnalysis_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBANALYSIS "VDBAnalysis"

#define kVDBAnalysisParamGroup "group"
#define kVDBAnalysisParamOperator "operator"
#define kVDBAnalysisParamMaskVdb "maskVDB"
#define kVDBAnalysisParamOutputName "outputName"
#define kVDBAnalysisParamCustomName "customName"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBAnalysisInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
    InputSpec { .label = "Mask", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

enum VDBAnalysisOperatorEnum {
    eVDBAnalysisOperatorGradient = 0,
    eVDBAnalysisOperatorCurvature,
    eVDBAnalysisOperatorLaplacian,
    eVDBAnalysisOperatorClosestPoint,
    eVDBAnalysisOperatorDivergence,
    eVDBAnalysisOperatorCurl,
    eVDBAnalysisOperatorMagnitude,
    eVDBAnalysisOperatorNormalize,
    eVDBAnalysisOperatorMinMax,
};

enum VDBAnalysisOutputNameEnum {
    eVDBAnalysisOutputNameKeep = 0,
    eVDBAnalysisOutputNameAppend,
    eVDBAnalysisOutputNameCustom,
};

struct VDBAnalysisParams {
    std::string group = "*";
    VDBAnalysisOperatorEnum op = eVDBAnalysisOperatorGradient;
    // Picks the VDB of the mask input whose active voxels bound where the result is computed;
    // empty takes the first one.
    std::string maskVdb;
    VDBAnalysisOutputNameEnum outputName = eVDBAnalysisOutputNameKeep;
    std::string customName;
};

class VDBAnalysis
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBANALYSIS,
        .label = "VDBAnalysis",
        .description = "Compute a differential property of VDB primitives: the gradient, mean curvature, "
                       "Laplacian or closest surface point of a scalar grid, or the divergence, curl, length or "
                       "normalised direction of a vector grid. Each result is a new grid that replaces its source "
                       "or is added beside it under a new name. Min Max instead records the range of each grid's "
                       "values on its primitive, for range controls to use. A mask input bounds where it is computed.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBAnalysis.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBAnalysisInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBAnalysis(node);
    }

    explicit VDBAnalysis(NodePtr node);

    virtual ~VDBAnalysis();

    /**
     * @brief Analyses the VDB primitives of @p builder that params.group selects, within the
     * active voxels of the VDB of @p mask that params.maskVdb picks when @p mask is not null.
     * Grids of the wrong value type for the operator are left with a note in @p notes, which may
     * be null.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBAnalysisParams& params,
                      const GeoDetail* mask,
                      VDBNotes* notes,
                      std::string* error);

    /**
     * @brief The name of the primitive attribute Min Max writes for a grid named @p gridName with
     * @p suffix ("_min" or "_max"): the grid name made a valid attribute name, "volume" when empty.
     **/
    static std::string minMaxAttributeName(const std::string& gridName,
                                           const char* suffix);

    /** @brief The suffix Append Operation Name adds for @p op, such as "_gradient"; empty for Min Max. */
    static const char* operatorSuffix(VDBAnalysisOperatorEnum op);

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

    VDBAnalysisParams readParams(double time,
                                 ViewSpec view) const;

    KnobStringWPtr _group;
    KnobChoiceWPtr _operator;
    KnobStringWPtr _maskVdb;
    KnobChoiceWPtr _outputName;
    KnobStringWPtr _customName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBAnalysis_h

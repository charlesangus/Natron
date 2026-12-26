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

#ifndef Engine_Nodes_Geometry_VDBCombine_h
#define Engine_Nodes_Geometry_VDBCombine_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBCOMBINE "VDBCombine"

#define kVDBCombineParamGroupA "groupA"
#define kVDBCombineParamGroupB "groupB"
#define kVDBCombineParamFlattenBIntoA "flattenBIntoA"
#define kVDBCombineParamCombinePairs "combinePairs"
#define kVDBCombineParamOperation "operation"
#define kVDBCombineParamAMultiplier "aMultiplier"
#define kVDBCombineParamBMultiplier "bMultiplier"
#define kVDBCombineParamResample "resample"
#define kVDBCombineParamInterpolation "interpolation"
#define kVDBCombineParamPruneDegenerateTiles "pruneDegenerateTiles"
#define kVDBCombineParamDeactivateBackground "deactivateBackground"
#define kVDBCombineParamDeactivateTolerance "deactivateTolerance"
#define kVDBCombineParamPrune "prune"
#define kVDBCombineParamPruneTolerance "pruneTolerance"
#define kVDBCombineParamSignedFloodFill "signedFloodFill"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBCombineInputs[] = {
    InputSpec { .label = "A", .kind = eDataKindGeometry, .role = InputRole::Source },
    InputSpec { .label = "B", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

enum VDBCombineOperationEnum {
    eVDBCombineOperationCopyA = 0,
    eVDBCombineOperationCopyB,
    eVDBCombineOperationInvertA,
    eVDBCombineOperationAdd,
    eVDBCombineOperationSubtract,
    eVDBCombineOperationMultiply,
    eVDBCombineOperationDivide,
    eVDBCombineOperationMaximum,
    eVDBCombineOperationMinimum,
    // (1 - A) * B
    eVDBCombineOperationBlendOneMinusAB,
    // A + (1 - A) * B
    eVDBCombineOperationBlendAPlusOneMinusAB,
    eVDBCombineOperationSdfUnion,
    eVDBCombineOperationSdfIntersection,
    eVDBCombineOperationSdfDifference,
    eVDBCombineOperationReplace,
    eVDBCombineOperationActivityUnion,
    eVDBCombineOperationActivityIntersection,
    eVDBCombineOperationActivityDifference,
};

enum VDBCombineResampleEnum {
    eVDBCombineResampleOff = 0,
    eVDBCombineResampleBToMatchA,
    eVDBCombineResampleAToMatchB,
    eVDBCombineResampleHigherToMatchLower,
    eVDBCombineResampleLowerToMatchHigher,
};

struct VDBCombineParams {
    // Globs over VDB primitive names, ^ excluding: the grids of the A input that are combined, and
    // those of the B input (of the A input when B is not connected) combined into them.
    std::string groupA = "*";
    std::string groupB = "*";
    // Every B grid in turn into the first A grid.
    bool flattenBIntoA = false;
    // Each A grid with the B grid of the same name; otherwise each with the first B grid.
    bool combinePairs = true;
    VDBCombineOperationEnum operation = eVDBCombineOperationSdfUnion;
    double aMultiplier = 1.;
    double bMultiplier = 1.;
    VDBCombineResampleEnum resample = eVDBCombineResampleBToMatchA;
    GeoVDBInterpolationEnum interpolation = eGeoVDBInterpolationLinear;
    // SDF union, intersection and difference turn tiles where the two surfaces cancel inactive.
    bool pruneDegenerateTiles = false;
    bool deactivateBackground = false;
    double deactivateTolerance = 0.;
    bool prune = true;
    double pruneTolerance = 0.;
    bool signedFloodFill = false;
};

class VDBCombine
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBCOMBINE,
        .label = "VDBCombine",
        .description = "Combine the VDB primitives of the A input with those of the B input voxel by voxel: "
                       "arithmetic, blends for fog volumes, the union, intersection or difference of signed "
                       "distance fields, or their active voxels. A grid on other voxels than the one it joins is "
                       "resampled first. The result replaces the A grid under its name; other geometry passes "
                       "through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBCombine.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBCombineInputs,
        // The result replaces A's grid, so B is the operand, not the main stream it would be on a merge.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBCombine(node);
    }

    explicit VDBCombine(NodePtr node);

    virtual ~VDBCombine();

    /**
     * @brief Combines the VDB primitives of @p builder that params.groupA selects with those of
     * @p b that params.groupB selects, replacing each A grid by the result. With @p b null, the B
     * grids come from @p builder too, leaving out the A grids, and those combined are deleted.
     * Pairs that cannot be combined are left with a note in @p notes, which may be null. False with
     * @p error set when OpenVDB refuses an operation, such as an SDF operation on grids that are
     * not SDFs.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBCombineParams& params,
                      const GeoDetail* b,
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

    VDBCombineParams readParams(double time,
                                ViewSpec view) const;

    KnobStringWPtr _groupA;
    KnobStringWPtr _groupB;
    KnobBoolWPtr _flattenBIntoA;
    KnobBoolWPtr _combinePairs;
    KnobChoiceWPtr _operation;
    KnobDoubleWPtr _aMultiplier;
    KnobDoubleWPtr _bMultiplier;
    KnobChoiceWPtr _resample;
    KnobChoiceWPtr _interpolation;
    KnobBoolWPtr _pruneDegenerateTiles;
    KnobBoolWPtr _deactivateBackground;
    KnobDoubleWPtr _deactivateTolerance;
    KnobBoolWPtr _prune;
    KnobDoubleWPtr _pruneTolerance;
    KnobBoolWPtr _signedFloodFill;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBCombine_h

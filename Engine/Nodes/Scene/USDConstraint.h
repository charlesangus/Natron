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

#ifndef Engine_Nodes_Scene_USDConstraint_h
#define Engine_Nodes_Scene_USDConstraint_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCONSTRAINT "USDConstraint"

#define kUSDConstraintInputScene 0
#define kUSDConstraintInputTarget 1

#define kUSDConstraintParamType "type"
#define kUSDConstraintParamPrimPattern "primPattern"
#define kUSDConstraintParamTargetSource "targetSource"
#define kUSDConstraintParamTargetPrim "targetPrim"
#define kUSDConstraintParamHideTarget "hideTarget"
#define kUSDConstraintParamPosition "position"
#define kUSDConstraintParamRotation "rotation"
#define kUSDConstraintParamScale "scale"
#define kUSDConstraintParamShear "shear"
#define kUSDConstraintParamMaintainOffset "maintainOffset"
#define kUSDConstraintParamReferenceFrame "referenceFrame"
#define kUSDConstraintParamTargetOffset "targetOffset"
#define kUSDConstraintParamRelativeOffset "relativeOffset"
#define kUSDConstraintParamOffsetMethod "offsetMethod"
#define kUSDConstraintParamOffsetFrame "offsetFrame"
#define kUSDConstraintParamIntegerFrames "integerFrames"
#define kUSDConstraintParamOffsetTime "offsetTime"
#define kUSDConstraintParamTargetPosition "targetPosition"
#define kUSDConstraintParamLookAtAxis "lookAtAxis"
#define kUSDConstraintParamLookUpAxis "lookUpAxis"
#define kUSDConstraintParamUpVectorMode "upVectorMode"
#define kUSDConstraintParamUpVector "upVector"
#define kUSDConstraintParamUpSource "upSource"
#define kUSDConstraintParamUpPrim "upPrim"
#define kUSDConstraintParamTwist "twist"
#define kUSDConstraintParamParametrization "parametrization"
#define kUSDConstraintParamDistanceAttribute "distanceAttribute"
#define kUSDConstraintParamPathPosition "pathPosition"
#define kUSDConstraintParamLookAtMode "lookAtMode"
#define kUSDConstraintParamDirectionAttribute "directionAttribute"
#define kUSDConstraintParamLookAtSource "lookAtSource"
#define kUSDConstraintParamLookAtPrim "lookAtPrim"
#define kUSDConstraintParamLookUpMode "lookUpMode"
#define kUSDConstraintParamUpAttribute "upAttribute"
#define kUSDConstraintParamRoll "roll"

NATRON_NAMESPACE_ENTER

/**
 * @brief Keeps the xformable prims a pattern names attached to a target prim. Each match's world
 * matrix is computed from the input stage at every sample frame and authored as one
 * xformOp:transform:<node name> op behind !resetXformStack!, so the matrix is the prim's world
 * transform whatever its parents do. The target comes from the Scene input or the Target input,
 * whose world space is taken to be the Scene input's. A missing target leaves the scene as it is
 * and sets a node warning.
 **/
class USDConstraint
    : public NativeEffectBase {
public:
    enum TypeEnum {
        eTypeParent = 0,
        eTypeAim,
        eTypeFollowPath
    };

    enum TargetSourceEnum {
        eTargetSourceFirstInput = 0,
        eTargetSourceSecondInput,
        eTargetSourcePosition
    };

    enum InputSourceEnum {
        eInputSourceFirstInput = 0,
        eInputSourceSecondInput
    };

    enum OffsetMethodEnum {
        eOffsetMethodByFrame = 0,
        eOffsetMethodByTime
    };

    enum UpVectorModeEnum {
        eUpVectorModeXAxis = 0,
        eUpVectorModeYAxis,
        eUpVectorModeZAxis,
        eUpVectorModeFromPrimitive,
        eUpVectorModeCustom
    };

    enum ParametrizationEnum {
        eParametrizationNormalizedDistance = 0,
        eParametrizationNormalizedKnots,
        eParametrizationDistanceFromStart,
        eParametrizationDistanceFromEnd,
        eParametrizationDistancePointAttribute
    };

    enum LookAtModeEnum {
        eLookAtModeNone = 0,
        eLookAtModeAlongPath,
        eLookAtModeDirectionAttribute,
        eLookAtModeFromPrimitive
    };

    enum LookUpModeEnum {
        eLookUpModeUpAttribute = 0,
        eLookUpModeAlongPath,
        eLookUpModeXAxis,
        eLookUpModeYAxis,
        eLookUpModeZAxis,
        eLookUpModeFromPrimitive,
        eLookUpModeCustom
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Target", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCONSTRAINT,
        .label = "USDConstraint",
        .description = "Keep the prims a pattern selects (a USD path expression) attached to a target prim at every frame. "
                       "Parent makes them follow the target as if parented to it, Aim turns them to look at it, Follow "
                       "Path moves them along a curve. The target comes from the Scene input or the Target input. The "
                       "result replaces each prim's transform with its world transform, so a USDEditTransform in Append "
                       "mode after this node offsets the prims in their constrained space.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDConstraintParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDConstraint(node);
    }

    explicit USDConstraint(NodePtr node);

    virtual ~USDConstraint();

    // The xformOp:transform:... name the node authors where the prim has no op of that name yet.
    std::string getBaseOpName() const;

    TypeEnum getType() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    // Its layer holds xform ops on prims that already exist and nothing else.
    virtual bool mayAuthorRenderSettingsScope() const OVERRIDE FINAL
    {
        return false;
    }

    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Shows the knobs the chosen Type and modes use and hides the others.
    void refreshKnobVisibility();

    // The Parent and Aim types: both read world transforms per sample frame and author one matrix op.
    StatusEnum renderConstraint(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage);

    struct Knobs;
    std::unique_ptr<Knobs> _knobs;
    PrimPatternCache _patternMatches;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDConstraint_h

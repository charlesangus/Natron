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

#ifndef Engine_Nodes_Scene_USDRetimeInstances_h
#define Engine_Nodes_Scene_USDRetimeInstances_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDRETIMEINSTANCES "USDRetimeInstances"

#define kUSDRetimeInstancesParamType "type"
#define kUSDRetimeInstancesParamInstances "instances"
#define kUSDRetimeInstancesParamRetimeUsing "retimeUsing"
#define kUSDRetimeInstancesParamInstanceValues "instanceValues"
#define kUSDRetimeInstancesParamRetimeMethod "retimeMethod"
#define kUSDRetimeInstancesParamMatchById "matchByID"
#define kUSDRetimeInstancesParamGroup "group"
#define kUSDRetimeInstancesParamRetimePrototypes "retimePrototypes"
#define kUSDRetimeInstancesParamRetimeTransforms "retimeTransforms"
#define kUSDRetimeInstancesParamRetimePrimvars "retimePrimvars"
#define kUSDRetimeInstancesParamOnlyAffectRetimed "onlyAffectRetimed"
#define kUSDRetimeInstancesParamEvaluationFrame "evaluationFrame"
#define kUSDRetimeInstancesParamQuantize "quantize"
#define kUSDRetimeInstancesParamUseFrameOffset "useFrameOffset"
#define kUSDRetimeInstancesParamFrameOffsetAttribute "frameOffsetAttribute"
#define kUSDRetimeInstancesParamFrameOffsetPrimvar "frameOffsetPrimvar"
#define kUSDRetimeInstancesParamGlobalFrameOffset "globalFrameOffset"
#define kUSDRetimeInstancesParamFrameOffsetVariations "frameOffsetVariations"
#define kUSDRetimeInstancesParamFrameOffsetMin "frameOffsetMin"
#define kUSDRetimeInstancesParamFrameOffsetMax "frameOffsetMax"
#define kUSDRetimeInstancesParamFrameOffsetSeed "frameOffsetSeed"
#define kUSDRetimeInstancesParamFrameOffsetDistribution "frameOffsetDistribution"
#define kUSDRetimeInstancesParamUseTimeScale "useTimeScale"
#define kUSDRetimeInstancesParamTimeScaleAttribute "timeScaleAttribute"
#define kUSDRetimeInstancesParamTimeScalePrimvar "timeScalePrimvar"
#define kUSDRetimeInstancesParamTimeScaleVariations "timeScaleVariations"
#define kUSDRetimeInstancesParamTimeScaleMin "timeScaleMin"
#define kUSDRetimeInstancesParamTimeScaleMax "timeScaleMax"
#define kUSDRetimeInstancesParamTimeScaleSeed "timeScaleSeed"
#define kUSDRetimeInstancesParamTimeScaleDistribution "timeScaleDistribution"
#define kUSDRetimeInstancesParamGlobalTimeScale "globalTimeScale"
#define kUSDRetimeInstancesParamExplicitFrameAttribute "explicitFrameAttribute"
#define kUSDRetimeInstancesParamExplicitFramePrimvar "explicitFramePrimvar"

NATRON_NAMESPACE_ENTER

/**
 * @brief Gives single instances their own timing. A point instancer has no time of its own per
 * instance, so each distinct frame offset and time scale gets a retimed prototype: a reference to
 * the prototype with a layer offset, under <instancer>/RetimedPrototypes, which the instances are
 * pointed at through protoIndices. Native instances get the layer offset on their own references.
 * Instance transforms and primvars can be resampled at each instance's retimed time too.
 **/
class USDRetimeInstances
    : public NativeEffectBase {
public:
    enum TypeEnum {
        eTypePointInstancer = 0,
        eTypeNativeInstances
    };

    enum RetimeUsingEnum {
        eRetimeUsingInternal = 0,
        eRetimeUsingExternalGeometry,
        eRetimeUsingPrimitiveProperties,
        eRetimeUsingRandomValues
    };

    enum RetimeMethodEnum {
        eRetimeMethodFrameOffsetAndTimeScale = 0,
        eRetimeMethodExplicitFrame
    };

    enum DistributionEnum {
        eDistributionUniform = 0,
        eDistributionNormal
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "External Geometry", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDRETIMEINSTANCES,
        .label = "USDRetimeInstances",
        .description = "Offset and scale the timing of the animation of single instances, so that copies of one animated "
                       "asset, such as plants in the wind, do not move in step. Each distinct timing gets a retimed copy of "
                       "the prototype, so a few distinct offsets keep the scene light. The timings come from a table, from "
                       "points of a geometry input, from primvars of the instancer, or from seeded random values.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/Retime.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDRetimeInstancesParamInstances,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRetimeInstances(node);
    }

    explicit USDRetimeInstances(NodePtr node);

    virtual ~USDRetimeInstances();

    // How many times the instances were read from a stage, for tests.
    U64 getReadCount() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshEnabledKnobs();

    // What was last read of the inputs; defined in USDRetimeInstances.cpp.
    struct ReadCache;

    PrimSelector _instances;
    KnobChoiceWPtr _type;
    KnobChoiceWPtr _retimeUsing;
    KnobStringWPtr _instanceValues;
    KnobChoiceWPtr _retimeMethod;
    KnobBoolWPtr _matchById;
    KnobStringWPtr _group;
    KnobBoolWPtr _retimePrototypes;
    KnobBoolWPtr _retimeTransforms;
    KnobBoolWPtr _retimePrimvars;
    KnobBoolWPtr _onlyAffectRetimed;
    KnobDoubleWPtr _evaluationFrame;
    KnobDoubleWPtr _quantize;
    KnobBoolWPtr _useFrameOffset;
    KnobStringWPtr _frameOffsetAttribute;
    KnobStringWPtr _frameOffsetPrimvar;
    KnobDoubleWPtr _globalFrameOffset;
    KnobIntWPtr _frameOffsetVariations;
    KnobDoubleWPtr _frameOffsetMin;
    KnobDoubleWPtr _frameOffsetMax;
    KnobIntWPtr _frameOffsetSeed;
    KnobChoiceWPtr _frameOffsetDistribution;
    KnobBoolWPtr _useTimeScale;
    KnobStringWPtr _timeScaleAttribute;
    KnobStringWPtr _timeScalePrimvar;
    KnobIntWPtr _timeScaleVariations;
    KnobDoubleWPtr _timeScaleMin;
    KnobDoubleWPtr _timeScaleMax;
    KnobIntWPtr _timeScaleSeed;
    KnobChoiceWPtr _timeScaleDistribution;
    KnobDoubleWPtr _globalTimeScale;
    KnobStringWPtr _explicitFrameAttribute;
    KnobStringWPtr _explicitFramePrimvar;
    PrimPatternCache _matches;
    std::unique_ptr<ReadCache> _readCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRetimeInstances_h

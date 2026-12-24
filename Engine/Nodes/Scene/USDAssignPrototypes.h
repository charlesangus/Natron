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

#ifndef Engine_Nodes_Scene_USDAssignPrototypes_h
#define Engine_Nodes_Scene_USDAssignPrototypes_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDASSIGNPROTOTYPES "USDAssignPrototypes"

#define kUSDAssignPrototypesParamType "type"
#define kUSDAssignPrototypesParamInstancerPath "instancerPath"
#define kUSDAssignPrototypesParamPrototypeIndex "prototypeIndex"
#define kUSDAssignPrototypesParamInstances "instances"
#define kUSDAssignPrototypesParamReplaceWith "replaceWith"
#define kUSDAssignPrototypesParamNewPrototypeIndex "newPrototypeIndex"
#define kUSDAssignPrototypesParamSource "source"
#define kUSDAssignPrototypesParamReferenceFile "referenceFile"
#define kUSDAssignPrototypesParamPrimitivePath "primitivePath"
#define kUSDAssignPrototypesParamPrototypeName "prototypeName"
#define kUSDAssignPrototypesParamFrameOffset "frameOffset"
#define kUSDAssignPrototypesParamTimeScale "timeScale"
#define kUSDAssignPrototypesParamModifySourcePrimitive "modifySourcePrimitive"

NATRON_NAMESPACE_ENTER

/**
 * @brief Switches point instances, or native instances, to another prototype. Point instances are
 * every instance of one prototype of the instancers Instancer Path names, or the instances an
 * InstanceSelector entry names; their protoIndices are rewritten in the node's layer, time-sampled
 * at the input's own sample times in the project's frame range when the input's vary. Native
 * instances are instanceable prims, whose references the node replaces.
 *
 * The replacement is an existing prototype, by index, or a new one: a reference to a prim of the
 * scene, to the single root prim of the Prototype Source input, or to a prim of a file, with Frame
 * Offset and Time Scale as its layer offset. A new prototype of a point instancer is defined at
 * <instancer>/Prototypes/<Prototype Name> and appended to its prototypes, unless one of them
 * already references the same prim with the same offset, which is then used instead. A prototype
 * of the Prototype Source input is always new.
 **/
class USDAssignPrototypes
    : public NativeEffectBase {
public:
    enum TypeEnum {
        eTypeByPrototype = 0,
        eTypeByInstance,
        eTypeNativeInstances
    };

    enum ReplaceWithEnum {
        eReplaceWithExistingPrototype = 0,
        eReplaceWithPrimitives
    };

    enum SourceEnum {
        eSourceFirstInput = 0,
        eSourceSecondInput,
        eSourceReferenceFile
    };

    enum ModifySourcePrimitiveEnum {
        eModifySourcePrimitiveDoNotModify = 0,
        eModifySourcePrimitiveHide
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Prototype Source", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDASSIGNPROTOTYPES,
        .label = "USDAssignPrototypes",
        .description = "Switch point instances, or native instances, to another prototype. Choose every instance of one "
                       "prototype of a point instancer, single instances such as /World/inst<2 4>, or instanceable prims. "
                       "The new prototype is one the instancer already has, or a reference to a prim of the scene, of the "
                       "Prototype Source input or of a USD file, which can be offset and scaled in time.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDAssignPrototypes.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDAssignPrototypesParamInstances,
        .primPathKnobTakesPattern = true,
        // Prototype Source only supplies a prototype; Scene is the stage that is edited.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDAssignPrototypes(node);
    }

    explicit USDAssignPrototypes(NodePtr node);

    virtual ~USDAssignPrototypes();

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

    virtual SceneEvaluationContext getSceneInputContext(int inputNb,
                                                        const SceneEvaluationContext& ctx,
                                                        double time,
                                                        ViewIdx view) const OVERRIDE FINAL;

    virtual void mapSceneInputReach(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const OVERRIDE FINAL;

    // Whether the Prototype Source input is read at time and view.
    bool readsSecondInput(double time,
                          ViewIdx view) const;

    void refreshEnabledKnobs();

    // What was last read of the input; defined in USDAssignPrototypes.cpp.
    struct ReadCache;

    KnobChoiceWPtr _type;
    PrimSelector _instancerPath;
    KnobIntWPtr _prototypeIndex;
    PrimSelector _instances;
    KnobChoiceWPtr _replaceWith;
    KnobIntWPtr _newPrototypeIndex;
    KnobChoiceWPtr _source;
    KnobFileWPtr _referenceFile;
    KnobStringWPtr _primitivePath;
    KnobStringWPtr _prototypeName;
    KnobDoubleWPtr _frameOffset;
    KnobDoubleWPtr _timeScale;
    KnobChoiceWPtr _modifySourcePrimitive;
    PrimPatternCache _instancerMatches;
    PrimPatternCache _instanceMatches;
    std::unique_ptr<ReadCache> _readCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDAssignPrototypes_h

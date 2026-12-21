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

#ifndef Engine_Nodes_Scene_USDExtractInstances_h
#define Engine_Nodes_Scene_USDExtractInstances_h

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

#define PLUGINID_NATRON_USDEXTRACTINSTANCES "USDExtractInstances"

#define kUSDExtractInstancesParamType "type"
#define kUSDExtractInstancesParamInstances "instances"
#define kUSDExtractInstancesParamPrimPath "primPath"
#define kUSDExtractInstancesParamPrimName "primName"
#define kUSDExtractInstancesParamFlattenHierarchy "flattenHierarchy"
#define kUSDExtractInstancesParamPrototype "prototype"
#define kUSDExtractInstancesParamPrototypePrim "prototypePrim"
#define kUSDExtractInstancesParamModifySource "modifySource"
#define kUSDExtractInstancesParamMakeInstanceable "makeInstanceable"
#define kUSDExtractInstancesParamBindMaterials "bindMaterials"
#define kUSDExtractInstancesParamDeactivateExtractedInstancers "deactivateExtractedInstancers"
#define kUSDExtractInstancesParamScalarPrimvars "scalarPrimvars"
#define kUSDExtractInstancesParamSourceMode "sourceMode"
#define kUSDExtractInstancesParamFreezeExtraction "freezeExtraction"
#define kUSDExtractInstancesParamFrame "frame"

NATRON_NAMESPACE_ENTER

/**
 * @brief Turns instances of its input scene into prims of their own that later nodes can edit: each
 * is a reference to its instance's prototype, or to one existing prim, placed where the instance is,
 * and the instance itself is removed. Point instances are named by InstanceSelector entries; an
 * instancer that a plain path or pattern selects gives all of its instances. Native instances are
 * named by a PrimSelector pattern. A selection that finds no instance leaves the scene as it is and
 * sets a node warning.
 **/
class USDExtractInstances
    : public NativeEffectBase {
public:
    enum TypeEnum {
        eTypePointInstancer = 0,
        eTypeNativeInstances
    };

    enum PrototypeEnum {
        ePrototypeFromInstances = 0,
        ePrototypeFromExistingPrimitives
    };

    enum ModifySourceEnum {
        eModifySourceDoNotModify = 0,
        eModifySourceHide
    };

    enum SourceModeEnum {
        eSourceModeHide = 0,
        eSourceModeDeactivate
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDEXTRACTINSTANCES,
        .label = "USDExtractInstances",
        .description = "Turn single instances into prims that can be edited on their own. Each extracted prim references the "
                       "prototype of its instance and sits where the instance was, and the instance is hidden or deactivated. "
                       "Name point instances by the path of their instancer and their index, such as /World/inst[3], "
                       "/World/inst[0 2-5] or /World/inst[*], and native instances by their own paths. A prim of your choice "
                       "can take the place of the instances instead.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDExtractInstances.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDExtractInstancesParamInstances,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDExtractInstances(node);
    }

    explicit USDExtractInstances(NodePtr node);

    virtual ~USDExtractInstances();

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

    // What was last read of the instances; defined in USDExtractInstances.cpp.
    struct ReadCache;

    PrimSelector _instances;
    KnobChoiceWPtr _type;
    KnobStringWPtr _primPath;
    KnobStringWPtr _primName;
    KnobBoolWPtr _flattenHierarchy;
    KnobChoiceWPtr _prototype;
    KnobStringWPtr _prototypePrim;
    KnobChoiceWPtr _modifySource;
    KnobBoolWPtr _makeInstanceable;
    KnobBoolWPtr _bindMaterials;
    KnobBoolWPtr _deactivateExtractedInstancers;
    KnobBoolWPtr _scalarPrimvars;
    KnobChoiceWPtr _sourceMode;
    KnobBoolWPtr _freezeExtraction;
    KnobDoubleWPtr _frame;
    PrimPatternCache _matches;
    std::unique_ptr<ReadCache> _readCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDExtractInstances_h

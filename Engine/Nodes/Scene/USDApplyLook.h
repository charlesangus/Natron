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

#ifndef Engine_Nodes_Scene_USDApplyLook_h
#define Engine_Nodes_Scene_USDApplyLook_h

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

#define PLUGINID_NATRON_USDAPPLYLOOK "USDApplyLook"

#define kUSDApplyLookParamFile "file"
#define kUSDApplyLookParamReload "reload"
#define kUSDApplyLookParamMode "mode"
#define kUSDApplyLookParamSourceRoot "sourceRoot"
#define kUSDApplyLookParamPrimPattern "primPattern"
#define kUSDApplyLookParamMatchBy "matchBy"

#define kUSDApplyLookInputScene 0
#define kUSDApplyLookInputLook 1

NATRON_NAMESPACE_ENTER

/**
 * @brief Applies a look, a layer of materials and bindings such as USDBakeLook makes, to the input
 * scene. The look is the Look input's layers below any USDLayerBreak flattened into one, else the
 * File. Layer mode copies the look into the node's own layer once per prim the pattern matches,
 * every path under the source root moved to that prim (SceneLook::remapLook); Sublayer mode
 * stacks the look unchanged, so it only binds where the scene has the look's own paths;
 * Reference mode prepends a reference to the look's source root on every matched prim, a file as
 * itself and a Look input through a layer holding its stack, which is weaker than the prim's own
 * opinions and works on instanceable prims. In the first two the look's opinions sit at the
 * node's place in the stack. The node then checks the result
 * (SceneLook::checkLook) and warns about the prims the look binds that are missing, inside
 * instances, or bound to another material by a stronger opinion.
 **/
class USDApplyLook
    : public NativeEffectBase {
public:
    enum ModeEnum {
        eModeLayer = 0,
        eModeSublayer,
        eModeReference
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Look", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDAPPLYLOOK,
        .label = "USDApplyLook",
        .description = "Apply a look, the materials and bindings a USDBakeLook gathered, to the input scene: from the "
                       "Look input or a file. Layer mode moves the look from its source root onto every prim the pattern "
                       "matches; Sublayer mode stacks it unchanged, for a scene with the look's own paths; Reference mode "
                       "references it on the matched prims, which suits instanceable ones.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDApplyLook.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDApplyLook(node);
    }

    explicit USDApplyLook(NodePtr node);

    virtual ~USDApplyLook();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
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

    ModeEnum getMode() const;
    void refreshKnobsEnabled();
    void reloadFile();

    KnobFileWPtr _file;
    KnobButtonWPtr _reload;
    KnobChoiceWPtr _mode;
    KnobStringWPtr _sourceRoot;
    PrimSelector _primPattern;
    PrimPatternCache _patternMatches;
    KnobChoiceWPtr _matchBy;

    // The look last read, and what applying it found; defined with USD in the source file.
    struct Memo;
    std::unique_ptr<Memo> _memo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDApplyLook_h

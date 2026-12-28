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

#ifndef Engine_Nodes_Scene_USDConfigureStage_h
#define Engine_Nodes_Scene_USDConfigureStage_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/SceneLoadSet.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDCONFIGURESTAGE "USDConfigureStage"

#define kUSDConfigureStageParamPopulateMode "populateMode"
#define kUSDConfigureStageParamPopulatePaths "populatePaths"
#define kUSDConfigureStageParamRemovePopulatePaths "removePopulatePaths"
#define kUSDConfigureStageParamLoadMode "loadMode"
#define kUSDConfigureStageParamLoadRules "loadRules"
#define kUSDConfigureStageParamRemoveLoadPaths "removeLoadPaths"
#define kUSDConfigureStageParamMuteMode "muteMode"
#define kUSDConfigureStageParamMutePaths "mutePaths"
#define kUSDConfigureStageParamUnmutePaths "unmutePaths"
#define kUSDConfigureStageParamVariantFallbacks "variantFallbacks"

NATRON_NAMESPACE_ENTER

/**
 * @brief Sets the stage configuration its output scene carries: the prims populated, the payloads
 * loaded, the file layers muted and the variant selection fallbacks. Every stage composing the
 * scene downstream, a render's, a USDWrite's, a node's or a viewer's, applies it. The node authors
 * no prims; the fallback selections are also authored on a layer of its own, so that a written
 * layer stack keeps them.
 **/
class USDConfigureStage
    : public NativeEffectBase {
public:
    // The entries of the Populate Mode, Load Mode and Mute Mode menus, in order.
    enum ModeEnum {
        eModeDontChange = 0,
        eModeAddAndRemove,
        eModeSet,
        // Populate All, Load All or Unmute All.
        eModeClear
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCONFIGURESTAGE,
        .label = "USDConfigureStage",
        .description = "Choose what every stage composing the scene downstream holds: the prims populated, the payloads "
                       "loaded, the file layers muted and the variant selections to fall back on. Renders, writes, "
                       "nodes downstream and viewers all compose with it.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDConfigureStage.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDConfigureStage(node);
    }

    explicit USDConfigureStage(NodePtr node);

    virtual ~USDConfigureStage();

    /**
     * @brief Sets every section to Set with what masks holds, the population, mutes and fallbacks,
     * and the load rules to rules (none loading every payload: Load All). Main thread.
     **/
    void setFromLoadSet(const SceneLoadSet& loadSet);

    /**
     * @brief The configuration the knobs make of input, the input scene's (null for none). Null
     * when that includes everything. *warnings, when given, gets what the knobs ask for
     * that cannot be done, and *error what makes them invalid, in which case the input comes back.
     **/
    SceneLoadSetPtr configure(const SceneLoadSetPtr& input,
                              std::vector<std::string>* warnings,
                              std::string* error) const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobChoiceWPtr _populateMode;
    KnobStringWPtr _populatePaths;
    KnobStringWPtr _removePopulatePaths;
    KnobChoiceWPtr _loadMode;
    KnobRowTableWPtr _loadRules;
    KnobStringWPtr _removeLoadPaths;
    KnobChoiceWPtr _muteMode;
    KnobStringWPtr _mutePaths;
    KnobStringWPtr _unmutePaths;
    KnobRowTableWPtr _variantFallbacks;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDConfigureStage_h

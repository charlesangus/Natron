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

#ifndef Engine_Nodes_Scene_USDBakeLook_h
#define Engine_Nodes_Scene_USDBakeLook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDBAKELOOK "USDBakeLook"

#define kUSDBakeLookParamRootPrim "rootPrim"
#define kUSDBakeLookParamMaterialsLocation "materialsLocation"
#define kUSDBakeLookParamMaterialsScope "materialsScope"
#define kUSDBakeLookParamIncludeUnboundMaterials "includeUnboundMaterials"

NATRON_NAMESPACE_ENTER

/**
 * @brief Gathers the look of its input scene under a root prim, its materials with their shader
 * networks and every binding, into a layer of its own appended to the scene (SceneLook::bakeLook).
 * The scene composes as before. It marks nothing upstream as context: with a USDLayerBreak before
 * it, a USDWrite that strips breaks writes a file holding only the look; without one the node
 * warns that the write will include the upstream stage.
 **/
class USDBakeLook
    : public NativeEffectBase {
public:
    enum MaterialsLocationEnum {
        eMaterialsLocationUnderRoot = 0,
        eMaterialsLocationKeepPaths
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDBAKELOOK,
        .label = "USDBakeLook",
        .description = "Gather the materials and bindings under a root prim of the input scene into a layer of their own. "
                       "Put a USDLayerBreak before it so that a USDWrite writes a file holding only the look.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDBakeLook.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDBakeLook(node);
    }

    explicit USDBakeLook(NodePtr node);

    virtual ~USDBakeLook();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshKnobsEnabled();

    KnobStringWPtr _rootPrim;
    KnobChoiceWPtr _materialsLocation;
    KnobStringWPtr _materialsScope;
    KnobBoolWPtr _includeUnboundMaterials;

    struct Findings {
        std::string unloadedPayloads;
        std::string others;
    };

    // What the bake of one input, load set and settings found, by a digest of them: a memoized layer is not
    // authored again, so its findings are kept to show the warning on every evaluation.
    std::mutex _findingsMutex;
    std::map<U64, Findings> _findings;
    // The unloaded payloads the last viewer evaluation found. A write loads everything and would
    // otherwise clear the line while the viewer still shows the partial bake.
    std::string _viewerUnloadedPayloads;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDBakeLook_h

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

#ifndef Engine_Nodes_Scene_USDGeometryLight_h
#define Engine_Nodes_Scene_USDGeometryLight_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLightKnobs.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDGEOMETRYLIGHT "USDGeometryLight"

#define kUSDGeometryLightParamPrimPattern "primPattern"
#define kUSDGeometryLightParamMaterialSyncMode "materialSyncMode"

NATRON_NAMESPACE_ENTER

/**
 * @brief Turns the meshes and volumes a pattern matches into lights: MeshLightAPI on a mesh,
 * VolumeLightAPI on a volume, with the light inputs USDLight has (SceneLightKnobs) and the
 * Material Sync Mode, which sets how the light and the bound material's emission combine. Other
 * matched prims are left as they are, with a warning, and their descendants are not searched.
 * Filters are resolved on the input stage. With a Light Group, each match also gets the group as
 * the Cycles emission primvar.
 **/
class USDGeometryLight
    : public NativeEffectBase {
public:
    enum MaterialSyncModeEnum {
        eMaterialSyncModeMaterialGlowTintsLight = 0,
        eMaterialSyncModeIndependent,
        eMaterialSyncModeNoMaterialResponse
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDGEOMETRYLIGHT,
        .label = "USDGeometryLight",
        .description = "Turn the meshes and volumes a pattern matches into lights (MeshLightAPI, VolumeLightAPI), with every "
                       "input of USDLight's light and a Material Sync Mode that sets how the light and the bound material's "
                       "emission combine. Other prims the pattern matches are left as they are, with a warning. "
                       "Animated knobs are written as time samples.",
        .grouping = PLUGIN_GROUP_USD_LIGHTS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDGeometryLight.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDGeometryLight(node);
    }

    explicit USDGeometryLight(NodePtr node);

    virtual ~USDGeometryLight();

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

    // The token of the Material Sync Mode knob's value, as UsdLux spells it.
    std::string getMaterialSyncMode() const;

    PrimSelector _primPattern;
    KnobChoiceWPtr _materialSyncMode;
    SceneLightKnobs _light;
    PrimPatternCache _matches;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDGeometryLight_h

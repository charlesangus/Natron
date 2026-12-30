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

#ifndef Engine_Nodes_Scene_USDRenderGeometrySettings_h
#define Engine_Nodes_Scene_USDRenderGeometrySettings_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/AuthoredKnobSet.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

#define PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS "USDRenderGeometrySettings"

#define kUSDRenderGeometrySettingsParamPrimPattern "primPattern"
#define kUSDRenderGeometrySettingsParamHoldout "holdout"

// The scope the holdout variant of the default material is defined in, for prims bound to none. It
// goes under the stage's default prim, so that a reference to the default prim takes it along.
#define kUSDRenderGeometrySettingsHoldoutScope "HoldoutMaterials"
#define kUSDRenderGeometrySettingsDefaultHoldout "defaultMaterial_holdout"
// Appended to a material's name to name its holdout variant, a sibling of it.
#define kUSDRenderGeometrySettingsHoldoutSuffix "_holdout"
// The material config the MoonRay material filter turns into a camera-ray cutout.
#define kUSDRenderGeometrySettingsHoldoutConfig "config:moonray:holdout"

NATRON_NAMESPACE_ENTER

struct GeometrySetting;

/**
 * @brief Authors per-prim renderer settings (ray visibility, holdout, shadow catcher, motion blur,
 * subdivision and the like) as constant primvars on the prims a pattern matches, which their
 * descendants inherit. Each knob writes one primvar per renderer that has a mapping for it, and only
 * while its Authored toggle is on.
 *
 * MoonRay has no holdout attribute on geometry. Holdout therefore also binds each gprim at or under
 * a matched prim to a variant of its material that specializes it and carries the material config
 * moonray:holdout, which the MoonRay material filter turns into a ray switch that cuts out camera rays.
 **/
class USDRenderGeometrySettings
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS,
        .label = "USDRenderGeometrySettings",
        .description = "Apply per-object renderer settings (MoonRay, Cycles) to the prims a pattern matches: ray "
                       "visibility, holdout, shadow catcher, motion blur and subdivision. Descendants of a matched prim "
                       "inherit the settings. Storm ignores them.",
        .grouping = PLUGIN_GROUP_USD_RENDER,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDRenderGeometrySettings.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRenderGeometrySettings(node);
    }

    explicit USDRenderGeometrySettings(NodePtr node);

    virtual ~USDRenderGeometrySettings();

private:
    struct Entry {
        const GeometrySetting* setting = nullptr;
        KnobIWPtr value;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    PrimSelector _primPattern;
    PrimPatternCache _matches;
    AuthoredKnobSet _authored;
    std::vector<Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRenderGeometrySettings_h

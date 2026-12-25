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

#ifndef Engine_Nodes_Scene_USDMaterialSettings_h
#define Engine_Nodes_Scene_USDMaterialSettings_h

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

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDMATERIALSETTINGS "USDMaterialSettings"

#define kUSDMaterialSettingsParamMaterialPattern "materialPattern"
#define kUSDMaterialSettingsParamMoonRay "moonRay"
#define kUSDMaterialSettingsParamCycles "cycles"

NATRON_NAMESPACE_ENTER

struct MaterialSetting;

/**
 * @brief Authors renderer material settings as config:<renderer>:<key> overs on the materials a
 * pattern matches, one knob per entry of the MaterialSettings tables. A setting is authored only
 * while its Authored toggle is on, so the input scene's own value stays otherwise.
 **/
class USDMaterialSettings
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDMATERIALSETTINGS,
        .label = "USDMaterialSettings",
        .description = "Apply renderer-specific material settings (MoonRay, Cycles) to the materials a pattern matches. "
                       "On MoonRay layer and mix materials the settings reach every material underneath.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDMaterialSettings.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDMaterialSettings(node);
    }

    explicit USDMaterialSettings(NodePtr node);

    virtual ~USDMaterialSettings();

private:
    struct Entry {
        const MaterialSetting* setting = nullptr;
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

    void createGroup(const KnobPagePtr& page,
                     const char* name,
                     const QString& label,
                     const QString& hint,
                     const std::vector<MaterialSetting>& settings);

    PrimSelector _materialPattern;
    PrimPatternCache _matches;
    AuthoredKnobSet _authored;
    std::vector<Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDMaterialSettings_h

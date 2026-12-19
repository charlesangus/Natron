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

#ifndef Engine_Nodes_Scene_Shaders_MaterialSettings_h
#define Engine_Nodes_Scene_Shaders_MaterialSettings_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

enum class MaterialSettingType {
    Bool,
    Int,
    Float,
    String,
    // One of choices. Cycles reads an enum setting as the choice's name (a token), MoonRay as its
    // value (an int).
    Enum,
};

struct MaterialSettingChoice {
    // The name the renderer's manifest gives the choice.
    std::string name;
    std::string label;
    int value = 0;
};

/**
 * @brief One setting of a material as a whole, as opposed to one of its shaders' parameters:
 * authored on the Material prim as config:<configKey>.
 **/
struct MaterialSetting {
    // kShaderTargetCycles or kShaderTargetMoonRay.
    std::string renderer;
    // The renderer's own name for it: a Cycles Shader socket or a MoonRay material attribute.
    std::string key;
    // <renderer>:<key>, the key of the material network's config.
    std::string configKey;
    // The camelCase script name of a knob holding it, and that name in readable form.
    std::string scriptName;
    std::string label;
    std::string hint;
    MaterialSettingType type = MaterialSettingType::Bool;
    // The default of a Bool (0 or 1), Int or Float setting.
    double defaultValue = 0.;
    std::string defaultText;
    std::vector<MaterialSettingChoice> choices;
    // The index in choices of an Enum setting's default.
    int defaultChoice = 0;
    // Values below the minimum read as it; the display range only bounds a slider.
    bool hasMinimum = false;
    double minimum = 0.;
    bool hasDisplayMinimum = false;
    double displayMinimum = 0.;
    bool hasDisplayMaximum = false;
    double displayMaximum = 1.;
    // MoonRay only: the attribute is on DwaBaseMaterial and some other material classes but not
    // on every one, so the class a setting reaches must be checked for it. False means every
    // MoonRay material class has it.
    bool dwaBaseOnly = false;
};

namespace MaterialSettings {
/**
 * @brief The Cycles material settings, with the values and defaults of Cycles' Shader node, in
 * knob order.
 **/
const std::vector<MaterialSetting>& cycles();

/**
 * @brief The MoonRay material attributes, with the types, defaults and enums of
 * DwaBaseMaterial, in knob order.
 **/
const std::vector<MaterialSetting>& moonray();
} // namespace MaterialSettings

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MaterialSettings_h

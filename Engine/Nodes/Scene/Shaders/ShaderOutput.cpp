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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "ShaderOutput.h"

#include <map>

#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct TerminalType {
    const char* type;
    PortTypeClass typeClass;
};

// What each terminal takes, in the renderer's own type names. MoonRay's material outputs are
// interfaces whose class is Closure, so any material connects to its surface terminal. Terminals
// are not varying, so a texture, which only feeds varying ports, is refused.
TerminalType
terminalType(const ShaderTerminal& terminal)
{
    const bool cycles = (terminal.target == kShaderTargetCycles);

    if (terminal.target == kShaderTargetPreview) {
        return TerminalType { "terminal", PortTypeClass::Closure };
    }
    if (terminal.target == kShaderTargetMaterialX) {
        const char* type = "surfaceshader";
        if (terminal.output == "displacement") {
            type = "displacementshader";
        } else if (terminal.output == "volume") {
            type = "volumeshader";
        }
        const std::map<std::string, PortTypeClass>::const_iterator found = mtlxPortTypeTable().find(type);

        return TerminalType { type, (found == mtlxPortTypeTable().end()) ? PortTypeClass::Custom : found->second };
    }
    if (terminal.output == "displacement") {
        return cycles ? TerminalType { "vector", PortTypeClass::Vector3 } : TerminalType { "Displacement", PortTypeClass::Displacement };
    }
    if (terminal.output == "volume") {
        return cycles ? TerminalType { "closure", PortTypeClass::Closure } : TerminalType { "Volume", PortTypeClass::Custom };
    }

    return cycles ? TerminalType { "closure", PortTypeClass::Closure } : TerminalType { "Material", PortTypeClass::Closure };
}

std::string
terminalLabel(const ShaderTerminal& terminal)
{
    std::string renderer = "MoonRay";

    if (terminal.target == kShaderTargetCycles) {
        renderer = "Cycles";
    } else if (terminal.target == kShaderTargetPreview) {
        renderer = "Preview";
    } else if (terminal.target == kShaderTargetMaterialX) {
        renderer = "MaterialX";
    }

    return renderer + " " + shaderLabelFromScriptName(terminal.output);
}

NetworkKnobKind
knobKind(MaterialSettingType type)
{
    switch (type) {
    case MaterialSettingType::Bool:
        return NetworkKnobKind::Bool;
    case MaterialSettingType::Int:
        return NetworkKnobKind::Int;
    case MaterialSettingType::Float:
        return NetworkKnobKind::Double;
    case MaterialSettingType::String:
        return NetworkKnobKind::String;
    case MaterialSettingType::Enum:
        return NetworkKnobKind::Choice;
    }

    return NetworkKnobKind::None;
}

// The Cycles settings of a material as knobs of the Output node named after each setting, on the
// Cycles page.
std::vector<NetworkAttribute>
cyclesSettings()
{
    std::vector<NetworkAttribute> ret;

    for (const MaterialSetting& setting : MaterialSettings::cycles()) {
        NetworkAttribute attribute;
        attribute.name = std::string(kShaderTargetCycles) + "_" + setting.key;
        attribute.label = shaderLabelFromScriptName(attribute.name);
        attribute.hint = setting.hint;
        attribute.page = "Cycles";
        attribute.knob = knobKind(setting.type);
        attribute.targets = { kShaderTargetCycles };
        if (setting.type == MaterialSettingType::Enum) {
            for (const MaterialSettingChoice& option : setting.choices) {
                NetworkChoice networkChoice;
                networkChoice.id = option.name;
                networkChoice.label = option.label;
                networkChoice.value = option.name;
                attribute.choices.push_back(networkChoice);
            }
            attribute.defaultChoice = setting.defaultChoice;
        } else if (setting.type == MaterialSettingType::String) {
            attribute.defaultText = setting.defaultText;
        } else {
            attribute.defaults = { setting.defaultValue };
        }
        attribute.hasMinimum = setting.hasMinimum;
        attribute.minimum = setting.minimum;
        attribute.hasDisplayMinimum = setting.hasDisplayMinimum;
        attribute.displayMinimum = setting.displayMinimum;
        attribute.hasDisplayMaximum = setting.hasDisplayMaximum;
        attribute.displayMaximum = setting.displayMaximum;
        ret.push_back(attribute);
    }

    return ret;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

const std::vector<ShaderSetting>&
shaderOutputSettings()
{
    static const std::vector<ShaderSetting> settings = [] {
        std::vector<ShaderSetting> ret;
        for (const MaterialSetting& setting : MaterialSettings::cycles()) {
            ret.push_back(ShaderSetting { std::string(kShaderTargetCycles) + "_" + setting.key, kShaderTargetCycles, setting.configKey });
        }

        return ret;
    }();

    return settings;
}

const std::vector<ShaderTerminal>&
shaderOutputTerminals()
{
    static const std::vector<ShaderTerminal> terminals = {
        { "cycles_surface", kShaderTargetCycles, "surface" },
        { "cycles_displacement", kShaderTargetCycles, "displacement" },
        { "cycles_volume", kShaderTargetCycles, "volume" },
        { "moonray_surface", kShaderTargetMoonRay, "surface" },
        { "moonray_displacement", kShaderTargetMoonRay, "displacement" },
        { "moonray_volume", kShaderTargetMoonRay, "volume" },
        { "mtlx_surface", kShaderTargetMaterialX, "surface" },
        { "mtlx_displacement", kShaderTargetMaterialX, "displacement" },
        { "mtlx_volume", kShaderTargetMaterialX, "volume" },
        { "preview_surface", kShaderTargetPreview, "surface" },
    };

    return terminals;
}

NetworkNodeLayout
shaderOutputLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_NATRON_SHADEROUTPUT;
    layout.label = "Output";
    layout.description = "The material a builder makes: each renderer reads its surface, displacement "
                         "and volume from the shader connected to that terminal. A terminal with "
                         "nothing connected leaves that output off the material. The Preview Surface "
                         "terminal takes a USD Preview Surface network, which the viewport and any "
                         "renderer without a network of its own draw; left empty, the builder "
                         "makes one from its Cycles or MoonRay surface. The MaterialX terminals "
                         "take a MaterialX network, which Storm reads as it is and a renderer "
                         "without a network of its own translates. The knobs are settings of "
                         "the material as a whole, such as how its displacement is applied.";
    layout.grouping = "Shader";
    layout.targets = { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetMaterialX, kShaderTargetPreview };
    layout.builderResult = true;
    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        const TerminalType type = terminalType(terminal);
        NetworkAttribute attribute;
        attribute.name = terminal.port;
        attribute.label = terminalLabel(terminal);
        attribute.hint = "The shader the " + attribute.label + " output reads.";
        attribute.linkable = true;
        attribute.portOnly = true;
        attribute.port.attribute = terminal.port;
        attribute.port.type = type.type;
        attribute.port.typeClass = type.typeClass;
        attribute.targets = { terminal.target };
        layout.attributes.push_back(attribute);
        layout.defaultPorts.push_back(terminal.port);
    }
    for (const NetworkAttribute& setting : cyclesSettings()) {
        layout.attributes.push_back(setting);
    }
    layout.pages = { "Cycles" };
    layout.searchAliases = { "output", "material", "terminal" };

    return layout;
}

void
registerShaderOutputPlugin()
{
    static bool done = false;

    if (done) {
        return;
    }
    done = true;
    const NetworkNodeLayout* layout = NetworkNode::addLayout(shaderOutputLayout());
    if (layout) {
        (void)NetworkNode::registerPlugin(*layout);
    }
}

NATRON_NAMESPACE_EXIT

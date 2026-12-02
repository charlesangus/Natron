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

#include "Engine/Nodes/Network/PortDescriptor.h"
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
    const std::string renderer = (terminal.target == kShaderTargetCycles) ? "Cycles" : (terminal.target == kShaderTargetPreview) ? "Preview"
                                                                                                                                 : "MoonRay";

    return renderer + " " + shaderLabelFromScriptName(terminal.output);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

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
                         "makes one from its Cycles or MoonRay surface.";
    layout.grouping = "Shader";
    layout.targets = { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetPreview };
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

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

NetworkChoice
choice(const std::string& id,
       const std::string& label)
{
    NetworkChoice ret;

    ret.id = id;
    ret.label = label;
    ret.value = id;

    return ret;
}

// One Cycles material setting: a knob of the Output node named after the setting, on the Cycles
// page.
NetworkAttribute
cyclesSetting(const std::string& setting,
              NetworkKnobKind knob,
              const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = std::string(kShaderTargetCycles) + "_" + setting;
    attribute.label = shaderLabelFromScriptName(attribute.name);
    attribute.hint = hint;
    attribute.page = "Cycles";
    attribute.knob = knob;
    attribute.targets = { kShaderTargetCycles };

    return attribute;
}

// The Cycles settings of a material, with the values and defaults of the Cycles Shader's own.
std::vector<NetworkAttribute>
cyclesSettings()
{
    std::vector<NetworkAttribute> ret;

    NetworkAttribute displacement = cyclesSetting("displacement_method", NetworkKnobKind::Choice,
                                                  "How the Cycles Displacement terminal moves the surface. Bump only shades as if "
                                                  "displaced, True moves the geometry's vertices, so the mesh needs vertices dense "
                                                  "enough to show it, and Both moves them and bumps the detail between them.");
    displacement.choices = { choice("bump", "Bump"), choice("true", "True"), choice("both", "Both") };
    ret.push_back(displacement);

    NetworkAttribute emission = cyclesSetting("emission_sampling_method", NetworkKnobKind::Choice,
                                              "Which sides of an emissive surface Cycles samples as a light. Auto picks from "
                                              "the emission, None treats the surface as a plain emitter that lights the scene "
                                              "only where rays happen to hit it.");
    emission.choices = { choice("none", "None"), choice("auto", "Auto"), choice("front", "Front"), choice("back", "Back"), choice("front_back", "Front Back") };
    emission.defaultChoice = 1;
    ret.push_back(emission);

    NetworkAttribute shadow = cyclesSetting("use_transparent_shadow", NetworkKnobKind::Bool,
                                            "Shadow rays pass through the surface where it is transparent. Off, the "
                                            "surface casts a full shadow whatever its transparency.");
    shadow.defaults = { 1. };
    ret.push_back(shadow);

    NetworkAttribute bump = cyclesSetting("use_bump_map_correction", NetworkKnobKind::Bool,
                                          "Corrects the shading normals a bump map gives at grazing angles, where they "
                                          "would face away from the camera and turn black.");
    bump.defaults = { 1. };
    ret.push_back(bump);

    NetworkAttribute volumeSampling = cyclesSetting("volume_sampling_method", NetworkKnobKind::Choice,
                                                    "How Cycles picks the points it shades along a ray through the volume. "
                                                    "Distance suits dense volumes, Equiangular volumes lit by nearby small "
                                                    "lights, and Multiple Importance mixes the two.");
    volumeSampling.choices = { choice("distance", "Distance"), choice("equiangular", "Equiangular"), choice("multiple_importance", "Multiple Importance") };
    volumeSampling.defaultChoice = 2;
    ret.push_back(volumeSampling);

    NetworkAttribute interpolation = cyclesSetting("volume_interpolation_method", NetworkKnobKind::Choice,
                                                   "How the volume's grids are read between their voxels: Linear, or Cubic, "
                                                   "which is smoother and slower.");
    interpolation.choices = { choice("linear", "Linear"), choice("cubic", "Cubic") };
    ret.push_back(interpolation);

    NetworkAttribute stepRate = cyclesSetting("volume_step_rate", NetworkKnobKind::Double,
                                              "Scales the distance between the steps Cycles takes through a volume whose "
                                              "density varies. Lower is more accurate and slower.");
    stepRate.defaults = { 1. };
    // Cycles divides the volume into steps of this times the voxel size and does not clamp it.
    stepRate.hasMinimum = true;
    stepRate.minimum = 0.01;
    stepRate.hasDisplayMinimum = true;
    stepRate.displayMinimum = 0.01;
    stepRate.hasDisplayMaximum = true;
    stepRate.displayMaximum = 10.;
    ret.push_back(stepRate);

    NetworkAttribute passId = cyclesSetting("pass_id", NetworkKnobKind::Int,
                                            "The material's index, which the material index pass writes for every pixel the "
                                            "material covers.");
    passId.defaults = { 0. };
    passId.hasDisplayMinimum = true;
    passId.displayMinimum = 0.;
    passId.hasDisplayMaximum = true;
    passId.displayMaximum = 100.;
    ret.push_back(passId);

    return ret;
} // cyclesSettings

NATRON_NAMESPACE_ANONYMOUS_EXIT

const std::vector<ShaderSetting>&
shaderOutputSettings()
{
    static const std::vector<ShaderSetting> settings = [] {
        std::vector<ShaderSetting> ret;
        const std::string prefix = std::string(kShaderTargetCycles) + "_";
        for (const NetworkAttribute& attribute : cyclesSettings()) {
            ret.push_back(ShaderSetting { attribute.name, kShaderTargetCycles, std::string(kShaderTargetCycles) + ":" + attribute.name.substr(prefix.size()) });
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

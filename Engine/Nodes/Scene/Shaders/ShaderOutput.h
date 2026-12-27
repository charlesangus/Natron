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

#ifndef Engine_Nodes_Scene_Shaders_ShaderOutput_h
#define Engine_Nodes_Scene_Shaders_ShaderOutput_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"

#define PLUGINID_NATRON_SHADEROUTPUT "ShaderOutput"

NATRON_NAMESPACE_ENTER

/**
 * @brief One terminal of the shader Output node: the material output a renderer reads, and the
 * port of the Output node that feeds it.
 **/
struct ShaderTerminal {
    // The port's name, which is also the Output node's input label.
    std::string port;
    std::string target;
    // The material output: "surface", "displacement" or "volume".
    std::string output;
};

/**
 * @brief The Output node's terminals, in port order: surface, displacement and volume for Cycles,
 * MoonRay and MaterialX, then the preview surface.
 **/
const std::vector<ShaderTerminal>& shaderOutputTerminals();

/**
 * @brief A setting of the material itself, as opposed to one of its shaders: an Output node
 * knob, authored on the material as config:<key> when it differs from its default.
 **/
struct ShaderSetting {
    // The Output node attribute holding it.
    std::string attribute;
    std::string target;
    // The key the renderer reads it under in the material network's config.
    std::string key;
};

// The material settings each renderer reads, in the order of their knobs.
const std::vector<ShaderSetting>& shaderOutputSettings();

/**
 * @brief The layout of the Output node a material builder reads its material from: one port per
 * terminal, each taking its renderer's nodes only, a knob per material setting, and no outputs.
 **/
NetworkNodeLayout shaderOutputLayout();

// Adds the Output node's layout and registers its plug-in. Main thread, at startup.
void registerShaderOutputPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderOutput_h

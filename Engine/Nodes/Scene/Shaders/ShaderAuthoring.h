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

#ifndef Engine_Nodes_Scene_Shaders_ShaderAuthoring_h
#define Engine_Nodes_Scene_Shaders_ShaderAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

struct NetworkAttribute;
struct SceneLayerEdit;

namespace ShaderAuthoring {
/**
 * @brief The value type an input of attribute is authored with: from its knob, or for a port
 * alone from its type. Invalid for a knob whose values are not authored (curves and ramps).
 **/
PXR_NS::SdfValueTypeName inputValueType(const NetworkAttribute& attribute);

// The value type of an output or port of the target's type name type, Token for a closure or object.
PXR_NS::SdfValueTypeName portValueType(const std::string& type);

/**
 * @brief Authors the shader network the material Output node result reads into stage: a
 * UsdShadeMaterial at materialPath, under it one UsdShadeShader per shader node a terminal reaches,
 * at <materialPath>/<renderer>/<node script name>, with its info:id, the inputs whose knob is
 * animated or differs from its default, the connections between them and the material's
 * render-context outputs. Animated knobs are sampled per edit. A null result authors a material
 * with no outputs.
 *
 * Appends to *warnings, once each, what is left out: the branch of a node that is not a shader,
 * such as a missing plug-in's placeholder, values that cannot be authored, and the absence of any
 * terminal. With a null stage nothing is authored and only the warnings are gathered; edit may
 * then be null too. Returns false with *errorMessage set when authoring fails.
 **/
bool authorShaderNetwork(const NodePtr& result,
                         const PXR_NS::UsdStageRefPtr& stage,
                         const PXR_NS::SdfPath& materialPath,
                         const SceneLayerEdit* edit,
                         std::vector<std::string>* warnings,
                         std::string* errorMessage);
} // namespace ShaderAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderAuthoring_h

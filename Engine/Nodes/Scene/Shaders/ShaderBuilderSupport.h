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

#ifndef Engine_Nodes_Scene_Shaders_ShaderBuilderSupport_h
#define Engine_Nodes_Scene_Shaders_ShaderBuilderSupport_h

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
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"

NATRON_NAMESPACE_ENTER

class ContentHasher;
class NetworkBuilder;

// What the scene nodes that hold a shader network share: USDMaterialBuilder and USDEditMaterial.
namespace ShaderBuilderSupport {
/**
 * @brief The images fed to the Image inputs of builder, by identity and hash without rendering
 * them, each keyed by the Input that brings it in. Inputs of another kind, and polymorphic inputs
 * fed geometry, are skipped. *facts receives whether each Image input is connected and what it
 * reads, so that an upstream image edit re-authors the builder's layer and no other.
 **/
void gatherInputTextures(const NetworkBuilder& builder,
                         ShaderAuthoring::InputTextures* textures,
                         ContentHasher* facts);

/**
 * @brief Marks metadata frame varying when builder, or a node inside it that its result reads,
 * has an animated knob. The nodes inside are no inputs, so the default leaves their animation out.
 **/
void addNetworkFrameVarying(const NetworkBuilder& builder,
                            NodeMetadata& metadata);

// Appends a warning for each of textures that shows the missing-texture colour at time.
void appendLiveTextureWarnings(const ShaderAuthoring::InputTextures& textures,
                               double time,
                               std::vector<std::string>* warnings);

// Shows warnings on builder as one warning, one per line, or clears its messages when there are none.
void showWarnings(NetworkBuilder& builder,
                  const std::vector<std::string>& warnings);

// showWarnings() of warnings and those of appendLiveTextureWarnings(), read and shown through
// SceneNodeAuthoring::showLiveTextureWarnings().
void showWarningsWithLiveTextures(NetworkBuilder& builder,
                                  const std::vector<std::string>& warnings,
                                  const ShaderAuthoring::InputTextures& textures,
                                  double time);
} // namespace ShaderBuilderSupport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderBuilderSupport_h

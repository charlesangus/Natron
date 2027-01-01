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

#ifndef Engine_Nodes_Scene_Shaders_ShaderViewAuthoring_h
#define Engine_Nodes_Scene_Shaders_ShaderViewAuthoring_h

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

namespace ShaderView {
enum RendererEnum {
    eRendererStorm = 0,
    eRendererCycles,
    eRendererMoonRay,
};

enum ViewKindEnum {
    // A value, shown exactly as the wrapper's emission with no lights.
    eViewKindUnlit = 0,
    // A BSDF, EDF or surface, shown under the scene's lights.
    eViewKindLit,
    // Nothing a renderer can draw (a string, a file name, a volume, ...): shown black with message.
    eViewKindNoPicture,
};

struct NodeView {
    ViewKindEnum kind = eViewKindNoPicture;
    // The renderer that draws the material: a native node's own, else the one asked for.
    RendererEnum renderer = eRendererStorm;
    // The shader target the material's outputs are authored for.
    std::string target;
    // The type of the viewed output, in its target's own type names.
    std::string type;
    // The viewed output's name; for the Output node, its terminal port.
    std::string output;
    /**
     * @brief The renderer floors emission at 0: the value is the render of the material authored
     * with negated false less that of the material authored with negated true.
     **/
    bool negativePass = false;
    // Why there is no picture, for eViewKindNoPicture.
    std::string message;
};

/**
 * @brief Authors into stage a UsdShadeMaterial at materialPath that shows output of node, its
 * first for an empty name, and sets *view to how to draw it.
 *
 * node is a shader, a Parameter or the Output node of a builder's graph. Only what output reads
 * is authored, as authorShaderNetwork() authors it, whether or not a terminal reaches node.
 * A native node is drawn by its own renderer and renderer is ignored; a MaterialX node or a
 * Parameter is drawn by renderer, a Parameter through MaterialX.
 *
 * A value (float, colour, vector and the like) is wrapped in the target's emission: a float as
 * grey, a two-component vector as red and green with blue 0. Where the renderer floors emission
 * at 0, view->negativePass is set and negated authors the value times -1. A BSDF or an EDF gets
 * the target's plain surface; a surface connects directly. For the Output node, output names a
 * surface terminal port, the first connected for an empty name, whose surface is authored with
 * its target's displacement.
 *
 * A node inside shader Groups is authored inside the NodeGraph of each, at any depth, so that
 * what reaches the Groups' inputs from outside, or their panel values, is what it reads. A Group
 * is viewed through its outputs, one view per output. With a null stage nothing is authored and only *view and the warnings are
 * set. Returns false with *errorMessage set when authoring fails.
 **/
bool authorNodeView(const NodePtr& node,
                    const std::string& output,
                    RendererEnum renderer,
                    bool negated,
                    const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& materialPath,
                    const SceneLayerEdit* edit,
                    const ShaderAuthoring::InputTextures& textures,
                    NodeView* view,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage,
                    ShaderAuthoring::InputTextures* recorded = NULL);
} // namespace ShaderView

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderViewAuthoring_h

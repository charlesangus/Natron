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

#ifndef Engine_Nodes_Scene_Shaders_PreviewTranslation_h
#define Engine_Nodes_Scene_Shaders_PreviewTranslation_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <map>
#include <string>
#include <vector>

#include <QByteArray>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

namespace PreviewTranslation {
/**
 * @brief How one UsdPreviewSurface input gets its value from a surface shader: the knob of the
 * shader's attribute from, multiplied by the knob of scaleBy when set, or the constant value
 * when from is empty. A from attribute fed by a texture the map knows reads that texture.
 **/
struct InputRule {
    std::string input;
    std::string from;
    std::string scaleBy;
    std::vector<double> value;
};

/**
 * @brief A texture node a mapped input can follow: the image input that holds its file, and for
 * each of its outputs the UsdUVTexture output that stands for it: "rgb", "r", "g", "b" or "a".
 **/
struct TextureRule {
    std::string file;
    std::map<std::string, std::string> outputs;
};

// What the map holds for one renderer's shaders, by shader ID (info:id).
struct RendererMap {
    std::map<std::string, std::vector<InputRule>> surfaces;
    // Shaders that combine others, and the port of the branch the preview follows.
    std::map<std::string, std::string> layered;
    std::map<std::string, TextureRule> textures;
};

/**
 * @brief The table that translates surface shaders into UsdPreviewSurface, keyed by target, and
 * the flat diffuse colour of a surface it cannot translate.
 **/
struct PreviewMap {
    std::vector<double> unmappedColor;
    std::map<std::string, RendererMap> renderers;
};

/**
 * @brief Reads a preview map (Engine/Nodes/Scene/Shaders/manifest/preview_map.json). False, with
 * *error set, when the document is malformed or sets an input UsdPreviewSurface does not have.
 * Names of shaders and attributes are not checked here: tools/shaders/check_manifest.py checks
 * them against the manifests.
 **/
bool parsePreviewMap(const QByteArray& json,
                     PreviewMap* map,
                     std::string* error);

// The built-in map, read once from the build's resources. Empty, with a warning, when unreadable.
const PreviewMap& builtinPreviewMap();

/**
 * @brief The target whose surface network the preview translates: Cycles when it has a network,
 * else MoonRay when it has one, else empty. Which renderer draws the scene does not change it.
 **/
std::string selectSource(const std::vector<std::string>& authoredTargets);

// The targets whose surface terminal of the Output node result has a shader connected.
std::vector<std::string> authoredSurfaceTargets(const NodePtr& result);

/**
 * @brief Authors the UsdPreviewSurface translation of the surface network of target that the
 * Output node result reads, under <materialPath>/preview, on the material's universal
 * outputs:surface.
 *
 * The surface shader, past any Dots and the first branch of a layered shader (which warns), is
 * looked up in map. Each mapped input is authored from its knob, sampled per frame of edit when
 * it is animated; an attribute fed by a texture the map knows becomes a UsdUVTexture reading
 * the texture's file, or the natron:// image of the builder Input in textures that feeds it, and
 * an alpha output on opacity reads the texture's alpha. An attribute a shader Parameter feeds
 * takes the Parameter's value, unless the material refuses that connection
 * (ShaderAuthoring::parameterFeeds()). Any other connection is left out and the knob's value used. A shader the map does not know gives a flat colour and a warning naming it.
 *
 * Nothing is authored when target's surface terminal is empty. With a null stage only the
 * warnings are gathered. Appends each warning to *warnings once. Returns false with
 * *errorMessage set when authoring fails.
 **/
bool authorPreview(const NodePtr& result,
                   const std::string& target,
                   const PreviewMap& map,
                   const PXR_NS::UsdStageRefPtr& stage,
                   const PXR_NS::SdfPath& materialPath,
                   const SceneLayerEdit* edit,
                   const ShaderAuthoring::InputTextures& textures,
                   std::vector<std::string>* warnings,
                   std::string* errorMessage,
                   ShaderAuthoring::InputTextures* recorded = NULL);

/**
 * @brief Authors the material the Output node result reads, as ShaderAuthoring::authorShaderNetwork
 * does, and, unless the preview surface terminal has a network of its own, the automatic preview
 * translated from the surface selectSource picks. An Input's image both networks read is recorded
 * in edit once. Arguments and return as authorShaderNetwork's.
 **/
bool authorMaterial(const NodePtr& result,
                    const PreviewMap& map,
                    const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& materialPath,
                    const SceneLayerEdit* edit,
                    const ShaderAuthoring::InputTextures& textures,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage,
                    const ShaderAuthoring::InputVolumes* volumes = NULL);
} // namespace PreviewTranslation

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_PreviewTranslation_h

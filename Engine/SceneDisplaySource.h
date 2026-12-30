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

#ifndef NATRON_ENGINE_SCENEDISPLAYSOURCE_H
#define NATRON_ENGINE_SCENEDISPLAYSOURCE_H

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

class ScenePayload;
class SceneLoadSet;

/**
 * @brief How an image node's own output is shown on the meshes of the scene it displays.
 **/
struct OutputBinding {
    struct Texture {
        // The layer of the node's output that is read.
        std::string imageLayer;
        // The UsdPreviewSurface input it feeds: diffuseColor, roughness, metallic, normal or
        // emissiveColor.
        std::string surfaceInput;
    };

    // The USD path pattern expression of the meshes the output is bound to.
    std::string primPattern;
    std::string uvPrimvar;
    /**
     * When set, the output is bound to the polygons with `uv` this group selects, read as
     * primitives by geoSelectGroupAs(), in the viewer geometry layers of the scene shown, through
     * st, and primPattern and uvPrimvar are ignored. Blank selects every polygon.
     **/
    std::optional<std::string> primitiveGroup;
    std::vector<Texture> textures;
};

/**
 * @brief The 3D source an image node offers the viewer in place of its image.
 **/
struct SceneDisplaySource {
    // The input to show, of Scene or Geometry kind. A Geometry input is shown as the viewer shows
    // geometry, so its binding must set primitiveGroup.
    int sceneInput = 0;
    /**
     * The camera the node renders through on the scene its scene input gives, composed with the
     * payloads of the load set only: none is loaded for it. Empty for none, or when a payload left
     * unloaded could hold the camera the render looks through. Null when the node renders through
     * no camera. Callable on any thread, after the node is gone too.
     **/
    std::function<std::string(const ScenePayload& scene, const std::shared_ptr<const SceneLoadSet>& loadSet)> camera;
    std::optional<OutputBinding> bindOutput;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_SCENEDISPLAYSOURCE_H

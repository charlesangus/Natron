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

#ifndef Engine_Nodes_Scene_Shaders_MaterialEditAuthoring_h
#define Engine_Nodes_Scene_Shaders_MaterialEditAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"

NATRON_NAMESPACE_ENTER

class ContentHasher;

/**
 * @brief What a material editor writes back over the material it loaded: the differences between
 * the nodes it holds now and the MaterialNetworkLoader baseline they were loaded with, each at the
 * stage property the node was read from. Gathering reads the nodes and the composed input stage
 * once; authoring reads only the gathered edits, so their facts key the layer.
 **/
namespace MaterialEditAuthoring {

// One input whose value is not the loaded one.
struct ValueEdit {
    // The shader, nodegraph or material holding the input.
    PXR_NS::SdfPath prim;
    // With "inputs:".
    PXR_NS::TfToken name;
    // The input's type on the composed stage, else as loaded.
    PXR_NS::SdfValueTypeName type;
    bool animated = false;
    // Of type; set when not animated.
    PXR_NS::VtValue value;
    // By frame, of type; set when animated.
    std::vector<std::pair<double, PXR_NS::VtValue>> samples;
};

// One input or output whose connections are not the loaded ones.
struct LinkEdit {
    PXR_NS::SdfPath prim;
    // With "inputs:" or "outputs:".
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName type;
    // The whole explicit list, so no weaker opinion merges in; empty to break the link.
    PXR_NS::SdfPathVector sources;
};

// One image file input fed by an Input of the builder, authored as that image's live texture.
struct ImageEdit {
    PXR_NS::SdfPath prim;
    // With "inputs:".
    PXR_NS::TfToken name;
    LiveTextureSource source;
};

struct MaterialEdits {
    std::vector<ValueEdit> values;
    std::vector<ImageEdit> images;
    std::vector<LinkEdit> links;
    // Loaded prims whose node is gone, none under another.
    std::vector<PXR_NS::SdfPath> deactivated;
    // The prims of added nodes, as root prim specs to copy; null when there are none.
    PXR_NS::SdfLayerRefPtr added;
    // The exported text of the layer above, which keys the cache.
    std::string addedText;
    // What could not be written back, once each.
    std::vector<std::string> warnings;

    bool isEmpty() const
    {
        return values.empty() && images.empty() && links.empty() && deactivated.empty() && !added;
    }

    // Whether any edit is time-sampled, so the layer depends on the frame range.
    bool isAnimated() const;

    // Every edit, in order, as authorEdits() writes it.
    void appendFacts(ContentHasher* facts) const;
};

/**
 * @brief The edits of the nodes of builder, a network builder holding a loaded material, against
 * baseline, its loaded record. A loaded node knows its source: shaders their prim, a Parameter its
 * material input and a Group's input, also the panel control aliasing its value, its NodeGraph
 * input. When two nodes claim one prim, as a pasted copy does, the one of the loaded name keeps it
 * and the other counts as added. A connected input holds no value of its own. A knob is measured
 * against the loaded value, not its default, so a value set back to its default is an edit when the
 * stage held another; one set back to its loaded value is none. Where the stage held time samples,
 * a knob is unedited while its keys stand at the sample times with the loaded values.
 *
 * The links of loaded shaders, Groups, Group outputs and of the Output node's terminals are
 * measured against the loaded sources: a changed one replaces the connection list, a broken one
 * empties it and writes the knob's value. Added shaders and Groups a link reaches are authored in
 * full under the material, or under the NodeGraph of the loaded Group holding them, each named
 * apart from the prims composed holds there. A terminal of another renderer than MaterialX is
 * authored only while connected, as such networks are never loaded. A loaded prim whose node is
 * gone is deactivated. Edits of prims no longer on composed are skipped with a warning.
 *
 * Types are read from composed, the stage the material was loaded from as it composes now;
 * sampling gives the frames edited animated knobs are sampled at. An image file input fed by
 * one of textures' Inputs is an image edit. Linear in the number of nodes and inputs.
 **/
MaterialEdits gatherEdits(const NodePtr& builder,
                          const MaterialNetworkLoader::MaterialBaseline& baseline,
                          const PXR_NS::UsdStageRefPtr& composed,
                          const SceneLayerEdit& sampling,
                          const ShaderAuthoring::InputTextures& textures = ShaderAuthoring::InputTextures());

/**
 * @brief Authors edits into stage, opened on edit.layer: the added prims, then overs at the
 * edited prims, the samples at edit's time codes. Image edits record their live textures in edit. Returns false with *errorMessage set when USD refuses one.
 **/
bool authorEdits(const MaterialEdits& edits,
                 const PXR_NS::UsdStageRefPtr& stage,
                 const SceneLayerEdit& edit,
                 std::string* errorMessage);
} // namespace MaterialEditAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MaterialEditAuthoring_h

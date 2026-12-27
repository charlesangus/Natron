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

struct MaterialEdits {
    std::vector<ValueEdit> values;
    // What could not be written back, once each.
    std::vector<std::string> warnings;

    bool isEmpty() const
    {
        return values.empty();
    }

    // Whether any edit is time-sampled, so the layer depends on the frame range.
    bool isAnimated() const;

    // Every edit, in order, as authorEdits() writes it.
    void appendFacts(ContentHasher* facts) const;
};

/**
 * @brief The edits of the nodes of builder, a network builder holding a loaded material, against
 * baseline, its loaded record. Only nodes that know their source are compared: shaders by their
 * prim, a Parameter by its material input and a Group's input, also the panel control aliasing its
 * value, by its NodeGraph input. A connected input holds no value of its own and is skipped. A
 * knob is measured against the loaded value, not its default, so a value set back to its default
 * is an edit when the stage held another; one set back to its loaded value is none. Where the
 * stage held time samples, a knob is unedited while its keys stand at the sample times with the
 * loaded values. Types are read from composed, the stage the material was loaded from as it
 * composes now; sampling gives the frames edited animated knobs are sampled at. Linear in the
 * number of nodes and inputs.
 **/
MaterialEdits gatherEdits(const NodePtr& builder,
                          const MaterialNetworkLoader::MaterialBaseline& baseline,
                          const PXR_NS::UsdStageRefPtr& composed,
                          const SceneLayerEdit& sampling);

/**
 * @brief Authors edits into stage, opened on edit.layer, as overs at their prims, the samples at
 * edit's time codes. Returns false with *errorMessage set when USD refuses one.
 **/
bool authorEdits(const MaterialEdits& edits,
                 const PXR_NS::UsdStageRefPtr& stage,
                 const SceneLayerEdit& edit,
                 std::string* errorMessage);
} // namespace MaterialEditAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MaterialEditAuthoring_h

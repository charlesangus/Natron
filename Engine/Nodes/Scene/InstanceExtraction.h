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

#ifndef Engine_Nodes_Scene_InstanceExtraction_h
#define Engine_Nodes_Scene_InstanceExtraction_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/InstanceAuthoring.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Turning instances of point instancers into prims of their own, each a reference to its
 * instance's prototype placed where the instance is. readPointInstances() reads the input and
 * authorExtraction() writes the layer, so that what was read can be remembered and keyed on its
 * digest between the two.
 **/
namespace InstanceExtraction {
struct Settings {
    // Where the extracted prims go.
    PXR_NS::SdfPath primPath;
    // What an extracted prim's name starts with, before _<index>. Empty for "instance".
    std::string primName;
    // Puts the extracted prims right under primPath instead of under a prim named after their instancer.
    bool flatten = false;
    InstanceAuthoring::RemovalModeEnum removal = InstanceAuthoring::eRemovalHide;
};

struct Prototype {
    PXR_NS::SdfPath path;
    // Its type, or its lack of one, takes no transform.
    bool needsXformType = false;
    // Its copies are made editable again.
    bool instanceable = false;
};

struct ExtractedPrim {
    PXR_NS::SdfPath path;
    // In Extraction::prototypes.
    std::size_t prototype = 0;
    PXR_NS::GfMatrix4d transform;
    // transform is to the world and not to the parent.
    bool resetsXformStack = false;
};

// What to author for the extracted instances. It holds nothing of the stage it was read from.
struct Extraction {
    // The prims to define above the extracted ones, each after its parent.
    std::vector<PXR_NS::SdfPath> xforms;
    std::vector<Prototype> prototypes;
    // With none, nothing is authored.
    std::vector<ExtractedPrim> prims;
    std::vector<InstanceAuthoring::Removal> removals;
    // What to tell the user, one sentence each.
    std::vector<std::string> warnings;
    // The prims the above was read from, some of which can be missing.
    std::vector<std::string> readPaths;
    // Of all authorExtraction() depends on besides the edit.
    U64 digest = 0;
};

/**
 * @brief Reads from stage what extracting the instances entries select takes, at frame. entries
 * name each instancer at most once. frameToTime gives stage's time code at a frame.
 *
 * Instances that are not drawn, being hidden, inactive or without a loaded prototype, are left out
 * with a warning.
 *
 * Returns false with *errorMessage set when an entry selects from something else than a point
 * instancer that can be extracted from, when two prims would share a path and when nothing can be
 * placed at settings.primPath; and with it empty when aborted turned true. readPaths holds in either
 * case what was read by then.
 **/
bool readPointInstances(const PXR_NS::UsdStageRefPtr& stage,
                        const std::vector<InstanceSelector::Entry>& entries,
                        const Settings& settings,
                        double frame,
                        const std::function<double(double)>& frameToTime,
                        const std::function<bool()>& aborted,
                        Extraction* extraction,
                        std::string* errorMessage);

/**
 * @brief Authors extraction on edit.layer, which holds nothing at the extracted paths. Returns
 * false with *errorMessage empty when aborted turned true.
 **/
bool authorExtraction(const SceneLayerEdit& edit,
                      const Extraction& extraction,
                      const std::function<bool()>& aborted,
                      std::string* errorMessage);
} // namespace InstanceExtraction

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_InstanceExtraction_h

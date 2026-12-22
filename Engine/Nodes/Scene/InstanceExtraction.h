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
#include <cstdint>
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
 * @brief Turning instances into prims of their own, each a reference to what its instance draws, or
 * to a prim that replaces it, placed where the instance is. readPointInstances() and
 * readNativeInstances() read the input and authorExtraction() writes the layer, so that what was
 * read can be remembered and keyed on its digest between the two.
 **/
namespace InstanceExtraction {
struct Settings {
    // Where the extracted prims go.
    PXR_NS::SdfPath primPath;
    // What an extracted prim's name starts with, before _<index>. Empty for "instance", or for the
    // name of a native instance on its own.
    std::string primName;
    // What every extracted prim references. Empty for what its instance draws.
    PXR_NS::SdfPath prototypePrim;
    // Hides prototypePrim, but not its copies.
    bool hidesPrototypePrim = false;
    // Puts the extracted prims right under primPath instead of under a prim named after their instancer.
    bool flatten = false;
    InstanceAuthoring::RemovalModeEnum removal = InstanceAuthoring::eRemovalHide;
    bool makeInstanceable = false;
    // Binds the material the source resolves to where the prototype binds none itself.
    bool bindMaterials = false;
    // Deactivates the instancers that keep no instance.
    bool deactivateExtracted = false;
    // Whether a primvar with one value per instance and no authored element size gives each prim a
    // single value and not an array of one. One that a schema defines as an array stays an array.
    bool scalarPrimvars = true;
};

// An attribute an instancer hands to its extracted prims: a primvar, or the indices of one.
struct CarriedAttribute {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
    // On indices, which take no metadata of their own.
    bool isIndices = false;
    // 0 when none is authored.
    int elementSize = 0;
    PXR_NS::TfToken colorSpace;
    // How many elements of the values each instance has, or 0 to give every prim whole values.
    std::size_t perInstance = 0;
    // A prim gets a single value and not an array.
    bool scalar = false;
    // One value, or one for each of Extraction::frames. Equal neighbours share their storage.
    std::vector<PXR_NS::VtValue> values;
};

struct MaterialBinding {
    PXR_NS::TfToken relationship;
    PXR_NS::SdfPath material;
    // Empty when none is authored.
    PXR_NS::TfToken strength;
};

// What the prims extracted from one instancer or native instance reference, and what each is given.
struct Prototype {
    PXR_NS::SdfPath path;
    // The extraction deactivates it, which its copies must not follow.
    bool staysActive = false;
    // Its type, or its lack of one, takes no transform.
    bool needsXformType = false;
    bool instanceable = false;
    // Empty to leave the copies' purpose alone.
    PXR_NS::TfToken purpose;
    std::vector<MaterialBinding> materials;
    // In Extraction::carried.
    std::vector<std::size_t> carried;
    // Indices of the prototype's own primvars, which would apply to the values that replace those.
    std::vector<PXR_NS::TfToken> blockedIndices;
};

struct ExtractedPrim {
    PXR_NS::SdfPath path;
    // In Extraction::prototypes.
    std::size_t prototype = 0;
    PXR_NS::GfMatrix4d transform;
    // The transform at each of Extraction::frames, when it is not the same at all of them. While
    // the instance does not exist, it stays where it last was.
    std::vector<PXR_NS::GfMatrix4d> transforms;
    // The transform is to the world and not to the parent.
    bool resetsXformStack = false;
    // Whether the prim is drawn: empty to leave that alone, one value, or one for each of
    // Extraction::frames.
    std::vector<bool> visible;
    // The position of the instance in its instancer's arrays.
    std::int64_t element = 0;
    // That position at each of Extraction::frames, when it changes: -1 where there is no instance.
    std::vector<std::int64_t> elements;
};

// What to author for the extracted instances. It holds nothing of the stage it was read from.
struct Extraction {
    // The prims to define above the extracted ones, each after its parent.
    std::vector<PXR_NS::SdfPath> xforms;
    std::vector<Prototype> prototypes;
    std::vector<CarriedAttribute> carried;
    // The project frames of the time samples. Empty when everything is authored as defaults.
    std::vector<double> frames;
    // With none, nothing is authored.
    std::vector<ExtractedPrim> prims;
    std::vector<InstanceAuthoring::Removal> removals;
    std::vector<PXR_NS::SdfPath> hidden;
    std::vector<PXR_NS::SdfPath> deactivated;
    bool makesInstanceable = false;
    // What to tell the user, one sentence each.
    std::vector<std::string> warnings;
    // The prims the above was read from, some of which can be missing.
    std::vector<std::string> readPaths;
    // Of all authorExtraction() depends on besides the edit.
    U64 digest = 0;
};

/**
 * @brief Reads from stage what extracting the instances entries select takes. entries name each
 * instancer at most once. frameToTime gives stage's time code at a frame.
 *
 * With several frames, what varies between them is sampled at each, and the rest is read at the
 * first. With only one, everything is read there and authored as defaults.
 *
 * Indices are looked up at the first frame and the instances then followed by id. <*> is every
 * instance any of frames has. An extracted prim is numbered with the index of its instance at the
 * first frame; an instance born later takes the next number, since the indices of the dead are used
 * again. The prim is invisible wherever its instance does not exist or is not drawn.
 *
 * Instances never drawn, being hidden, inactive or without a loaded prototype, are left out with a
 * warning.
 *
 * Returns false with *errorMessage set when an entry selects from something else than a point
 * instancer that can be extracted from, when two prims would share a path, when nothing can be
 * placed at settings.primPath and when settings.prototypePrim cannot be used; and with it empty when aborted turned true. readPaths holds in either
 * case what was read by then.
 **/
bool readPointInstances(const PXR_NS::UsdStageRefPtr& stage,
                        const std::vector<InstanceSelector::Entry>& entries,
                        const Settings& settings,
                        const std::vector<double>& frames,
                        const std::function<double(double)>& frameToTime,
                        const std::function<bool()>& aborted,
                        Extraction* extraction,
                        std::string* errorMessage);

/**
 * @brief Reads from stage what extracting the native instances at paths, each of them once, takes.
 * The rest is as for readPointInstances(). The prims go right under settings.primPath, whatever
 * settings.flatten is, and those with a settings.primName are numbered in the order of the paths.
 *
 * What is no instance, and instances that are never drawn on their own, are left out with a warning.
 * An instance inside another one that is not extracted too is an error, since USD
 * ignores edits to it.
 **/
bool readNativeInstances(const PXR_NS::UsdStageRefPtr& stage,
                         const std::vector<PXR_NS::SdfPath>& paths,
                         const Settings& settings,
                         const std::vector<double>& frames,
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

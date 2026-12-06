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

#ifndef Engine_Nodes_Scene_SceneLook_h
#define Engine_Nodes_Scene_SceneLook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

#define kLookDefaultMaterialsScope "mtl"

/**
 * @brief Where a baked look puts the materials outside its root that something under the root
 * binds.
 **/
enum LookMaterialsLocationEnum {
    // Under <root>/<materialsScope>/<leaf>, so the look is self-contained under its root.
    eLookMaterialsLocationUnderRoot = 0,
    // At their own paths, outside the root.
    eLookMaterialsLocationKeepPaths
};

/**
 * @brief What SceneLook::bakeLook() gathers.
 **/
struct LookBakeOptions {
    // An absolute prim path; the absolute root path takes the whole stage.
    PXR_NS::SdfPath root;
    LookMaterialsLocationEnum materialsLocation = eLookMaterialsLocationUnderRoot;
    // The child of root that materials from outside it land under (Under Root only). A single
    // identifier.
    std::string materialsScope = kLookDefaultMaterialsScope;
    // Whether materials under root that nothing under root binds are baked too.
    bool includeUnboundMaterials = true;
};

/**
 * @brief A binding whose target is not a material on the stage.
 **/
struct LookUnresolvedMaterial {
    // The binding relationship's path.
    PXR_NS::SdfPath binding;
    // What it names as its material; empty when it names nothing a binding can use.
    PXR_NS::SdfPath material;
};

/**
 * @brief A material moved under the root whose leaf name was already taken there.
 **/
struct LookCollision {
    // The source path of the material that took the leaf first, or the stage's own prim at it.
    PXR_NS::SdfPath occupant;
    // The source path of the material that had to be renamed.
    PXR_NS::SdfPath source;
    // Where source was baked instead, <leaf>_<n>.
    PXR_NS::SdfPath bakedAs;
};

/**
 * @brief A material baked at a path other than its own.
 **/
struct LookMovedMaterial {
    PXR_NS::SdfPath source;
    PXR_NS::SdfPath baked;
};

/**
 * @brief What SceneLook::bakeLook() found while gathering, for its caller to warn about.
 **/
struct LookReport {
    // Every baked material subtree root, at its path in the look, in path order.
    std::vector<PXR_NS::SdfPath> materials;
    std::vector<LookMovedMaterial> movedMaterials;
    // Binding relationships on instance proxies. They are baked, but an opinion at an instance
    // proxy's path is ignored when the look composes over an instanced prim.
    std::vector<PXR_NS::SdfPath> instanceProxyBindings;
    std::vector<LookUnresolvedMaterial> unresolvedMaterials;
    // Collections a collection binding or another baked collection names that the stage does
    // not hold.
    std::vector<PXR_NS::SdfPath> unresolvedCollections;
    std::vector<LookCollision> collisions;
};

/**
 * @brief Gathering an asset's look, its materials and bindings, into a layer of its own, and
 * applying such a layer elsewhere.
 **/
namespace SceneLook {
/**
 * @brief Authors into look what stage composes of the look under options.root.
 *
 * Every UsdShadeMaterial subtree under the root (only those something under the root binds
 * unless options.includeUnboundMaterials), and every material outside the root that something
 * under the root binds, are authored as def specs copied from the composed stage: type, applied
 * API schemas, authored metadata, property defaults and time samples, connections and
 * relationship targets. Relative asset paths in their values are anchored to the layer that
 * authored them, so they no longer depend on where the look is written.
 *
 * Every material:binding* relationship of any purpose on a prim under the root (instance proxies
 * and GeomSubsets included), with its bindMaterialAs strength, the collections the collection
 * bindings name (and the collections those include), the MaterialBindingAPI and CollectionAPI:<n>
 * schemas and the order of the collection bindings are authored on over specs.
 *
 * Paths into moved materials are rewritten wherever the look holds them. defaultPrim is set when
 * the root is a root prim. No Natron custom data is written. Returns false with *errorMessage set
 * when the root is not a prim of stage or the options are invalid; look is then left partly
 * authored.
 **/
bool bakeLookInto(const PXR_NS::UsdStageRefPtr& stage,
                  const LookBakeOptions& options,
                  const PXR_NS::SdfLayerHandle& look,
                  LookReport* report,
                  std::string* errorMessage);

/**
 * @brief bakeLookInto() a new anonymous layer with stage's time codes per second. Null with
 * *errorMessage set on failure.
 **/
PXR_NS::SdfLayerRefPtr bakeLook(const PXR_NS::UsdStageRefPtr& stage,
                                const LookBakeOptions& options,
                                LookReport* report,
                                std::string* errorMessage);
} // namespace SceneLook

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLook_h

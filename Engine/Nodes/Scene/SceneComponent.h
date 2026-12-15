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

#ifndef Engine_Nodes_Scene_SceneComponent_h
#define Engine_Nodes_Scene_SceneComponent_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

// The root prim every part of a component authors under, which the assembly grafts onto the
// component's root.
#define kComponentWorkingRoot "ASSET"
#define kComponentClassScope "__class__"
#define kComponentGeometryScope "geo"
#define kComponentMaterialScope "mtl"
#define kComponentGeometryVariantSet "geo"
#define kComponentMaterialVariantSet "mtl"

/**
 * @brief How SceneComponent::copyComposedRoots() copies.
 **/
struct ComponentCopyOptions {
    // Authors an empty kind over every copied prim whose kind is a model kind, so that nothing
    // below the component's root claims to be a model.
    bool clearModelKinds = false;
    // Polled while copying; when it returns true the copy stops and fails.
    std::function<bool()> aborted;
};

/**
 * @brief What SceneComponent::copyComposedRoots() found while copying, for its caller to warn
 * about.
 **/
struct ComponentCopyReport {
    // Where each copied root prim landed, in the stage's order.
    std::vector<PXR_NS::SdfPath> roots;
    // Instances on the stage, at their source paths: copied as plain prims, their instancing lost.
    std::vector<PXR_NS::SdfPath> instances;
    // Prims whose payloads the stage has not loaded, at their source paths: nothing below them is
    // copied.
    std::vector<PXR_NS::SdfPath> unloadedPayloads;
    // Prims whose model kind the copy cleared, at their source paths.
    std::vector<PXR_NS::SdfPath> clearedKinds;
};

/**
 * @brief The non-context entries of a stack sorted by the component part they author, each list
 * weakest first.
 **/
struct ComponentPartEntries {
    std::vector<SceneLayerEntry> geometry;
    std::vector<SceneLayerEntry> material;
    // The entries tagged with no part.
    std::vector<SceneLayerEntry> extra;
};

/**
 * @brief One flattened layer per component part, each authoring the part under
 * /kComponentWorkingRoot. Null for a part no entry authors.
 **/
struct ComponentParts {
    PXR_NS::SdfLayerRefPtr geometry;
    PXR_NS::SdfLayerRefPtr material;
    PXR_NS::SdfLayerRefPtr extra;
};

/**
 * @brief What SceneComponent::assembleComponent() authors, and what validateComponent() checks
 * the defaults against.
 **/
struct ComponentOptions {
    // The component's root prim name.
    std::string name;
    // Empty takes name.
    std::string assetName;
    // Empty takes "./<name>.usd".
    std::string assetIdentifier;
    // Not authored when empty.
    std::string assetVersion;
    // The root inherits from /kComponentClassScope/<name>.
    bool classInherits = true;
    bool instanceable = false;
    // Variant set and the variant selected in it by default, on the root and in each part that
    // has the set.
    std::vector<std::pair<std::string, std::string>> defaultVariants;
    // The frames the extents hint covers, both included.
    double firstFrame = 0.;
    double lastFrame = 0.;
    // Polled while computing the extents hint; when it returns true the assembly fails.
    std::function<bool()> aborted;
};

/**
 * @brief A component's layers, all anonymous. top holds the root prim and a payload arc to
 * payload, whose /kComponentWorkingRoot references extra, mtl and geo, strongest first. extra is
 * null when nothing authors extra edits. Arcs name the layers by identifier: whatever holds top
 * must hold the others too.
 **/
struct ComponentLayers {
    PXR_NS::SdfLayerRefPtr top;
    PXR_NS::SdfLayerRefPtr payload;
    PXR_NS::SdfLayerRefPtr geo;
    PXR_NS::SdfLayerRefPtr mtl;
    PXR_NS::SdfLayerRefPtr extra;
};

/**
 * @brief A problem SceneComponent::validateComponent() found. An error stops the component from
 * being published; a warning does not.
 **/
struct ComponentFinding {
    bool error = false;
    QString message;
};

/**
 * @brief Building a USD component, its root prim with kind component over a payload of geometry
 * and material layers, from tagged scene layers.
 **/
namespace SceneComponent {
/**
 * @brief Authors into layer, under scope, what stage composes for each of its root prims that is
 * active, defined and not abstract: /<root> lands at <scope>/<root>, as def specs copied from the
 * composed stage (see SceneLook::bakeLookInto()), with every path under a copied root that the
 * copy holds moved with it. Instances are copied through their instance proxies. A prim whose
 * payload the stage has not loaded is copied without what lies below it; open the stage with
 * every payload loaded to copy them. scope and its missing ancestors are created as typeless
 * defs. The samples keep the stage's time codes; layer takes the stage's time codes per second
 * unless it authors its own. Returns false with *errorMessage set when scope is not an absolute
 * prim path, USD refuses a spec or options.aborted returned true; layer is then left partly
 * authored.
 **/
bool copyComposedRoots(const PXR_NS::UsdStageRefPtr& stage,
                       const PXR_NS::SdfPath& scope,
                       const PXR_NS::SdfLayerHandle& layer,
                       const ComponentCopyOptions& options,
                       ComponentCopyReport* report,
                       std::string* errorMessage);

/**
 * @brief Authors into layer the variant name of variant set set on prim as a copy of the spec at
 * srcPath in src: its fields, children and properties, its own variant sets included, with paths
 * under srcPath moved to prim. The variant set is added to prim, which is created with the
 * specifier and type of the spec at srcPath when layer lacks it. An existing variant of that name
 * is replaced. Returns false with *errorMessage set when set or name is not a valid variant
 * identifier, prim is not an absolute prim path, src holds nothing at srcPath or USD refuses the
 * copy.
 **/
bool authorVariant(const PXR_NS::SdfLayerHandle& layer,
                   const PXR_NS::SdfPath& prim,
                   const std::string& set,
                   const std::string& name,
                   const PXR_NS::SdfLayerHandle& src,
                   const PXR_NS::SdfPath& srcPath,
                   std::string* errorMessage);

/**
 * @brief The layers of entries, weakest first, flattened into one anonymous layer, their
 * variant sets kept. Asset paths into anonymous layers are kept as they are, so whatever holds the
 * result must hold the entries' dependencies too. Null when no entry has a layer or USD cannot
 * compose them.
 **/
PXR_NS::SdfLayerRefPtr flattenEntries(const std::vector<SceneLayerEntry>& entries);

/**
 * @brief entries, weakest first, without their context entries, sorted by component part.
 **/
ComponentPartEntries sortEntries(const std::vector<SceneLayerEntry>& entries);

/**
 * @brief flattenEntries() of each part of entries.
 **/
ComponentParts flattenParts(const ComponentPartEntries& entries);

/**
 * @brief Assembles a component from parts under options: top defines /<name>, an Xform of kind
 * component with assetInfo name, identifier and version, an inherits arc to the class prim
 * /kComponentClassScope/<name> when options.classInherits, the default variant selections,
 * instanceable when options.instanceable, a payload arc to payload's default prim and the
 * extentsHint of what the payload brings in over [options.firstFrame, options.lastFrame].
 * payload's /kComponentWorkingRoot prepends references to extra, mtl and geo, strongest first.
 * Each part is a copy of its layer in parts with only /kComponentWorkingRoot kept, the default
 * variant selections of the sets it has and /kComponentWorkingRoot as default prim; mtl is empty
 * when parts has no material. Every layer has a default prim. Returns layers with a null top and
 * *errorMessage set when name is not a valid prim name, parts has no geometry, USD refuses an
 * edit or options.aborted returned true.
 **/
ComponentLayers assembleComponent(const ComponentParts& parts,
                                  const ComponentOptions& options,
                                  std::string* errorMessage);

/**
 * @brief The problems publishing parts, flattened from entries, under options would have, errors
 * first: no geometry part; a variant set or variant name of an entry, or of a default selection,
 * that is not a valid identifier; two entries of one part authoring the same variant of the same
 * set (naming both their nodes); a default selection naming a variant that no part has. Warnings:
 * root prims of a part other than /kComponentWorkingRoot, which are left out; prims below
 * /kComponentWorkingRoot whose kind is a model kind, as composed under the default selections.
 **/
std::vector<ComponentFinding> validateComponent(const ComponentPartEntries& entries,
                                                const ComponentParts& parts,
                                                const ComponentOptions& options);
} // namespace SceneComponent

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneComponent_h

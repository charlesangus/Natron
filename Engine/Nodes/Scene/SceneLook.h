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

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

#define kLookDefaultMaterialsScope "mtl"
// How many paths of one kind a report lists; the report counts all of them.
#define kLookMaxPathsNamed 3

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
    // Whether prims only overs author are walked too, as in a baked look read back, which is all
    // overs but for its materials.
    bool includeOvers = false;
    // Polled while baking; when it returns true the bake stops and fails.
    std::function<bool()> aborted;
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
    // Prims under the root whose payloads the stage has not loaded: nothing below them is baked.
    std::vector<PXR_NS::SdfPath> unloadedPayloads;
};

/**
 * @brief How a look's prims under its source root find the prims they land on under a target.
 **/
enum LookMatchEnum {
    // At the same path relative to the target.
    eLookMatchPath = 0,
    // At the prims under the target with the same name (SceneLook::matchByName()).
    eLookMatchName
};

/**
 * @brief Where a look's source root lands: one copy of its subtree per target.
 **/
struct LookMapping {
    PXR_NS::SdfPath sourceRoot;
    // Empty means the look is applied unchanged, at the source root (checkLook() only).
    PXR_NS::SdfPathVector targets;
    // The scope the look's shading prims under sourceRoot land in once for every target, each
    // directly under it by its own name (see materialCollisions()). Empty copies them under each
    // target at their paths relative to sourceRoot.
    PXR_NS::SdfPath materialsScope;
    LookMatchEnum matchBy = eLookMatchPath;
    // By name: for each target, the prims each look prim that matchByName() resolved lands on, by
    // the look prim's path. A look prim it holds no entry for, or an empty one, lands nowhere.
    std::map<PXR_NS::SdfPath, std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>> named;
};

/**
 * @brief A look prim that matches several prims by name under one target.
 **/
struct LookNameAmbiguity {
    PXR_NS::SdfPath lookPrim;
    PXR_NS::SdfPath target;
    PXR_NS::SdfPathVector matches;
};

/**
 * @brief A prim that several look prims match by name.
 **/
struct LookNameShare {
    PXR_NS::SdfPath prim;
    // In path order. The prim takes the first one's bindings only: matchByName() leaves it out of
    // the others' matches in LookMapping::named.
    PXR_NS::SdfPathVector lookPrims;
};

/**
 * @brief A look prim that matches nothing by name under a target.
 **/
struct LookNameMiss {
    PXR_NS::SdfPath lookPrim;
    PXR_NS::SdfPath target;
};

/**
 * @brief What SceneLook::matchByName() found. The lists hold the first kLookMaxPathsNamed findings;
 * the counts hold all of them.
 **/
struct LookNameReport {
    std::vector<LookNameAmbiguity> ambiguous;
    std::size_t ambiguousCount = 0;
    std::vector<LookNameShare> shared;
    std::size_t sharedCount = 0;
    std::vector<LookNameMiss> unmatched;
    std::size_t unmatchedCount = 0;
    // Look prims that match nothing under a target holding unloaded payloads, where they may match
    // once those load; not in unmatched.
    std::vector<LookNameMiss> unsearched;
    std::size_t unsearchedCount = 0;
    // Prims under the targets whose payloads are not loaded, which were not searched below.
    std::size_t unloadedCount = 0;
    bool aborted = false;
};

/**
 * @brief What SceneLook::remapLook() found while copying, for its caller to warn about.
 **/
struct LookRemapReport {
    // Top-level prims outside the source root that were copied once, at their own paths.
    std::vector<PXR_NS::SdfPath> outsidePrims;
    // Those of outsidePrims that out already defined; their specs were replaced.
    std::vector<PXR_NS::SdfPath> existingOutsidePrims;
};

/**
 * @brief A binding that a stronger opinion on the composed stage resolves to another material.
 **/
struct LookOverriddenBinding {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken purpose;
    // The material the look binds, at its remapped path.
    PXR_NS::SdfPath authored;
    // What UsdShadeMaterialBindingAPI::ComputeBoundMaterial() resolves instead; empty when none.
    PXR_NS::SdfPath resolved;
};

/**
 * @brief What SceneLook::checkLook() found on the stage the look is applied to. The lists hold
 * the first kLookMaxPathsNamed findings in path order; the counts hold all of them.
 **/
struct LookCheckReport {
    // Prims the look binds that the stage does not define.
    std::vector<PXR_NS::SdfPath> missingPrims;
    std::size_t missingCount = 0;
    std::vector<LookOverriddenBinding> overriddenBindings;
    std::size_t overriddenCount = 0;
    // Prims the look binds that sit inside an instance, where USD ignores the binding.
    std::vector<PXR_NS::SdfPath> instanceBlockedPrims;
    std::size_t instanceBlockedCount = 0;
    // Prims the look binds below a payload the stage has not loaded, which are not checked.
    std::size_t unloadedCount = 0;
    // The look's collections that a collection binding names and that select their members by a
    // membership expression, whose members are not checked. In path order, at the look's paths.
    std::vector<PXR_NS::SdfPath> expressionCollections;
    // The check stopped early because LookCheckOptions::aborted returned true.
    bool aborted = false;
};

/**
 * @brief How SceneLook::checkLook() reads the stage.
 **/
struct LookCheckOptions {
    // The look arrives through a reference on each target rather than as opinions at the bound
    // prims' own paths, so a bound prim inside an instance does get the look; only a target that
    // is itself inside an instance, where the reference is ignored, is blocked.
    bool viaReference = false;
    // Polled while checking; when it returns true the check stops with the report's aborted set.
    std::function<bool()> aborted;
};

/**
 * @brief Gathering an asset's look, its materials and bindings, into a layer of its own, and
 * applying such a layer elsewhere.
 **/
namespace SceneLook {
/**
 * @brief The first kLookMaxPathsNamed of paths, comma-separated, followed by how many more there
 * are of total.
 **/
QString namePaths(const std::vector<PXR_NS::SdfPath>& paths, std::size_t total);

// A binding purpose as a report names it: "all purposes" for the empty one.
QString purposeName(const PXR_NS::TfToken& purpose);

// One readable line per kind of problem report holds; empty when it holds none.
QStringList describeCheck(const LookCheckReport& report);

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
 * Paths into moved materials are rewritten wherever the look holds them, membership expressions
 * included. defaultPrim is set when the root is a root prim. No Natron custom data is written.
 *
 * A prim whose payload stage has not loaded is not looked into: its own bindings are baked, what
 * lies below it is not, and it is listed in report->unloadedPayloads.
 *
 * Returns false with *errorMessage set when the root is not a prim of stage, the options are
 * invalid or options.aborted returned true; look is then left partly authored.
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

/**
 * @brief Authors into out the look remapped from sourceRoot to every target: each target gets
 * its own copy of the subtree under sourceRoot, with every path under sourceRoot in relationship
 * targets, connections, collection includes and excludes, membership expressions and other
 * path-valued fields moved to the target. Prims outside sourceRoot (materials kept at their own
 * paths) are copied once, at their own paths, with the ancestors the look defines for them; an
 * out prim that already defines one of them is reported and its spec replaced. The properties of
 * the ancestors of sourceRoot are not copied (see collectionsOutsideRoot()). Parents of the
 * targets are created as over specs. Time samples are scaled from look's time codes per second
 * to out's, as a sublayer's would be. Returns false with *errorMessage set when sourceRoot or a
 * target is not a prim path, the look holds nothing at sourceRoot, targets overlap, USD refuses
 * a copy, or aborted returned true; out is then left partly authored. look and out must be
 * different layers.
 **/
bool remapLook(const PXR_NS::SdfLayerHandle& look,
               const PXR_NS::SdfPath& sourceRoot,
               const PXR_NS::SdfPathVector& targets,
               const PXR_NS::SdfLayerHandle& out,
               LookRemapReport* report,
               std::string* errorMessage,
               const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief remapLook() under mapping. The look's shading prims under the source root are its
 * Material, NodeGraph and Shader subtrees there that no other such subtree holds. With
 * mapping.materialsScope set, they are copied once, each directly under materialsScope as
 * materialCollisions() names it, every path into them points there, and no target's copy keeps
 * them; materialsScope is defined as a Scope when out does not hold it. By name, nothing is copied per target but, for every look prim under the
 * source root that holds properties or applied API schemas, those, on an over at each prim
 * mapping.named gives it under the target (the source root itself landing on the target); paths
 * into look prims point at the prims they land on, a collection's includes and excludes listing
 * every one of them. The shading prims then land under each target as by path, with the parents
 * between the target and them typeless unless the look makes them Scopes, unless materialsScope is
 * set. Fails too when a target lies inside a shading prim's place in materialsScope.
 **/
bool remapLook(const PXR_NS::SdfLayerHandle& look,
               const LookMapping& mapping,
               const PXR_NS::SdfLayerHandle& out,
               LookRemapReport* report,
               std::string* errorMessage,
               const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Where remapLook() puts the look's shading prims under mapping.materialsScope: each
 * directly under it by its name, those directly under the source root's own child named like
 * materialsScope first, then the rest in path order. One whose name an earlier one took lands as
 * <name>_<n> and is returned, in that order. Empty without a materialsScope.
 **/
std::vector<LookCollision> materialCollisions(const PXR_NS::SdfLayerHandle& look,
                                              const LookMapping& mapping);

/**
 * @brief Fills mapping->named for mapping->matchBy eLookMatchName: for every target, each look
 * prim under the source root that holds properties or applied API schemas, or that a collection of
 * such a prim includes or excludes, lands on the prims stage defines under the target (not the
 * target itself) with its name. A match that is a GeomSubset must sit directly under a prim the look
 * prim's parent matches by name, or under the target when that parent is the source root. Shading
 * prims (see remapLook()) are not matched. Prims below payloads the stage has not loaded are not
 * searched, and a look prim matching nothing under a target that holds such payloads is reported
 * as unsearched rather than unmatched. A prim several look prims match is kept in the first one's
 * matches only, in path order. Returns the matches that are ambiguous, shared, missing or
 * unsearched; with report->aborted set when aborted returned true.
 **/
LookNameReport matchByName(const PXR_NS::UsdStageRefPtr& stage,
                           const PXR_NS::SdfLayerHandle& look,
                           LookMapping* mapping,
                           const std::function<bool()>& aborted = std::function<bool()>());

// One readable line per kind of finding report holds; empty when it holds none.
QStringList describeNameMatches(const LookNameReport& report);

/**
 * @brief The collections that the look's collection bindings under sourceRoot name and that lie
 * outside it, in path order. A remapped copy leaves their paths unchanged, so the scene must hold
 * them; a reference to sourceRoot drops them.
 **/
std::vector<PXR_NS::SdfPath> collectionsOutsideRoot(const PXR_NS::SdfLayerHandle& look,
                                                    const PXR_NS::SdfPath& sourceRoot);

/**
 * @brief Checks a stage that holds the look applied under mapping. For every prim under
 * mapping.sourceRoot that look binds (any purpose present in the look), at every target, at the
 * path it lands on (by name, at every prim mapping.named gives it, none when it matched nothing,
 * which matchByName() reports), with its materials where mapping.materialsScope puts them: a prim
 * the stage does not define is missing, unless it lies below a payload the stage has not loaded,
 * where it is only counted; a prim inside an instance is blocked (see
 * LookCheckOptions::viaReference); and a prim whose resolved material for the purpose differs
 * from the one the look binds is overridden. A collection binding's members, its includes less
 * its excludes as the look holds them, are checked like direct bindings; a collection selecting
 * by membership expression is listed instead.
 **/
LookCheckReport checkLook(const PXR_NS::UsdStageRefPtr& stage,
                          const PXR_NS::SdfLayerHandle& look,
                          const LookMapping& mapping,
                          const LookCheckOptions& options = LookCheckOptions());
} // namespace SceneLook

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLook_h

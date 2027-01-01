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

#ifndef Engine_Nodes_Scene_SceneOps_h
#define Engine_Nodes_Scene_SceneOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/ScenePrimElements.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace SceneProjectionCameras {
struct Unresolved;
}

/**
 * @brief What a scene node's authoring function is handed: the fresh layer to author its edits
 * into, the payload it reads from (its input's), and the project time settings animated knobs
 * sample over. Knobs that are not animated author defaults; animated ones author time samples at
 * every frame of [firstFrame, lastFrame]. The layer is sealed against edits once authoring
 * returns.
 **/
struct SceneLayerEdit {
    PXR_NS::SdfLayerRefPtr layer;
    ScenePayload upstream;
    double firstFrame = 0.;
    double lastFrame = 0.;
    double framesPerSecond = 24.;
    // The project's scene units, which the layer authors as its stage metadata.
    SceneMetadata::UpAxisEnum upAxis = SceneMetadata::eUpAxisY;
    double metersPerUnit = 1.;
    // The project's shared materials root prim name, empty when off.
    std::string materialsScope;
    // Links out of their root that layer composes from the layers it sublayers, which the scan of
    // layer itself does not reach: an author sublayering a file records the file's here.
    SceneLinkIndex* sublayerLinks = nullptr;
    // The live textures the author authors (SceneNodeAuthoring::recordLiveTexture), kept with the
    // layer. Null where a layer cannot record any.
    LiveTextureSourceList* liveTextures = nullptr;
    // The in-memory VDB grids the author's maps name (VdbMapStore), kept with the layer. Null where
    // a layer cannot name any.
    std::vector<std::shared_ptr<const GeoVDBGrid>>* vdbGrids = nullptr;
    // Set by an author whose layer leaves values for the stage that renders it to resolve
    // (SceneProjectionCameras). Null where a layer cannot.
    bool* deferredProjections = nullptr;
    // What layer composes from outside the stack, such as the stack layer of another input it
    // references (createStackLayer()): the author sets it, and the layer's entry holds it.
    std::shared_ptr<const SceneLayerDependencies>* dependencies = nullptr;
    // The metadata of layer the user set explicitly, which its entry holds. Null where a layer
    // cannot hold any.
    std::shared_ptr<const SceneLayerRegionSettings>* explicitMetadata = nullptr;
    // The node authoring the layer, which its entry records. Null for a layer no node owns.
    NodeWPtr author;
    std::string authorName;
};

/**
 * @brief What SceneOps::reparentRoots grafts, and where. Every root prim of every input is
 * re-parented under destinationPath, inputs weakest first: where two inputs graft a root under the
 * same name, they compose with the later input stronger, as in USDMerge, unless autoRename gives
 * the later one the first free "_<n>" suffix.
 **/
struct SceneReparentArgs {
    std::vector<ScenePayload> inputs;
    // An absolute prim path, such as /Transform1 or /set/props/Transform1.
    std::string destinationPath;
    // The schema type names the destination and its missing ancestors are defined with (Xform,
    // Scope). Empty defines them typeless.
    std::string destinationType;
    std::string ancestorType;
    bool autoRename = false;
    // A root prim name, such as the project's materials scope, that every input defining it keeps
    // at its own path, /<name>, instead of grafting it: never renamed, and the relationships and
    // connections into it re-pointed there. Inputs sharing it compose, the later one stronger.
    // Empty grafts every root.
    std::string passThroughRoot;
    // Each input's explicit metadata (getExplicitMetadata()) stays explicit in the result, but for
    // the default prim and the render settings prim, whose paths the graft moves. Off for a graft
    // that goes into another scene, which its inputs' metadata does not concern.
    bool keepExplicitMetadata = false;
    // Optional: authors the destination's own opinions, such as its transform, into a layer of its
    // own, memoized on overridesKey. It may only author "over" specs, so an edit of it changes
    // properties without resyncing the grafted subtree. Handed no upstream: the key cannot see it.
    SceneLayerMemo::AuthorFunc authorOverrides;
    SceneLayerMemo::Key overridesKey;
    // Names the authored layers, for debugging.
    std::string layerTag;
    // The node grafting, which every entry of the result records as its author.
    NodePtr author;
    // The context each input was evaluated on, index for index with inputs, whose load set its
    // roots and links are read with and whose reach gathers where loads change those reads.
    // Empty: SceneEvaluationContext::current() for every input.
    std::vector<SceneEvaluationContext> inputContexts;
};

/**
 * @brief Where one input root prim landed. The seam for code that follows a graft, such as
 * re-targeting relationships that point from one root into another, which a reference alone
 * cannot carry.
 **/
struct SceneRootGraft {
    std::size_t inputIndex = 0;
    std::string sourcePath;
    std::string graftedPath;
    // Whether the root is the args' passThroughRoot, left at its own path.
    bool passedThrough = false;
    // Whether, passed through, it holds a UsdGeomGprim, which a materials scope should not.
    bool holdsGprim = false;
};

/**
 * @brief A relationship target or attribute connection a graft could not carry: it lies under no
 * prim its input grafts, so no grafted path stands for it. The grafted property is authored
 * without it.
 **/
struct SceneUnmappedLink {
    std::size_t inputIndex = 0;
    // The property as grafted.
    std::string propertyPath;
    // The target as the input names it.
    std::string targetPath;
};

/**
 * @brief One prim SceneOps::graftPrims grafts: sourcePath of input inputIndex, referenced at
 * graftedPath with layerOffset applied to its time samples. The offset is in the time codes of
 * the layer authoring the reference, the graft layer, whose rate the result's stage sets.
 **/
struct SceneGraftPrim {
    std::size_t inputIndex = 0;
    PXR_NS::SdfPath sourcePath;
    PXR_NS::SdfPath graftedPath;
    PXR_NS::SdfLayerOffset layerOffset;
};

/**
 * @brief What SceneOps::graftPrims grafts, and onto what.
 **/
struct SceneGraftPrimsArgs {
    std::vector<ScenePayload> inputs;
    // Applied input by input, weakest first; within an input, two grafts at one path compose.
    std::vector<SceneGraftPrim> grafts;
    // The scene the graft layers are stacked on, empty for a payload of their own. It defines the
    // grafted paths' ancestors: the graft layers author only "over" specs above each graft.
    ScenePayload base;
    // A root prim name, such as the project's materials scope, that an input keeps at its own
    // path, /<name>, when a grafted relationship or connection points into it, the links
    // re-pointed there. Empty passes nothing through.
    std::string passThroughRoot;
    // Pass passThroughRoot through, when an input defines it, even where no grafted prim links
    // into it: for a caller that authors targets there itself.
    bool passThroughForced = false;
    // Whether each graft layer authors its input's stage metadata, so the result's follows the
    // strongest input. Off keeps base's, each graft layer authoring base's timeCodesPerSecond: a
    // reference scales its input's time samples from the input's rate to the graft layer's on its
    // own, so a graft's layer offset is in base's time codes.
    bool carryInputMetadata = false;
    // Names the authored layers, for debugging.
    std::string layerTag;
    // The node grafting, which every graft layer's entry records as its author.
    NodePtr author;
    // The context each input was evaluated on, index for index with inputs. Empty:
    // SceneEvaluationContext::current() for every input.
    std::vector<SceneEvaluationContext> inputContexts;
    // Authors the relationship targets and connections that lie under no grafted prim of their
    // input as the input names them, rather than leaving them out, and leaves them out of
    // unmappedLinks: for grafted prims whose links point at prims the scene around them defines.
    bool keepUnmappedTargets = false;
};

/**
 * @brief A relationship or attribute connection whose targets a list of moves changes, as it reads
 * after the moves: the property at its moved path, and its whole target list, each target moved.
 **/
struct SceneMoveRetarget {
    PXR_NS::SdfPath property;
    bool isConnection = false;
    bool custom = false;
    PXR_NS::SdfVariability variability = PXR_NS::SdfVariabilityVarying;
    PXR_NS::SdfValueTypeName typeName;
    std::vector<PXR_NS::SdfPath> targets;
};

/**
 * @brief What SceneOps::authorMetricsCorrection converts a source scene from and to, and which of
 * the two aspects it converts.
 **/
struct SceneMetricsCorrection {
    SceneMetadata::UpAxisEnum fromUpAxis = SceneMetadata::eUpAxisY;
    double fromMetersPerUnit = 0.01;
    SceneMetadata::UpAxisEnum toUpAxis = SceneMetadata::eUpAxisY;
    double toMetersPerUnit = 1.;
    bool correctUpAxis = false;
    bool correctUnits = false;
    // Maps the source stage's times to the target layer's, for the time samples it rescales.
    PXR_NS::SdfLayerOffset sourceToLayer;
};

class SceneStage;

/**
 * @brief The thin interface scene nodes use to author layers, stack them into payloads and
 * compose them. It is deliberately not an abstraction over USD's semantics: nodes author with
 * the Sdf and Usd APIs directly.
 **/
namespace SceneOps {
/**
 * @brief Whether OpenUSD found the plugInfo.json files of the libraries Natron links, which USD
 * looks for in usd/ beside libusd_plug.so. Without them USD's first lookup of a type they declare
 * (the usda file format, behind every anonymous layer) is a fatal error that aborts the process,
 * so every scene entry point checks this before calling into USD. Returns false with
 * *errorMessage set when any is missing. Checked once per process.
 **/
bool checkUsdRuntime(std::string* errorMessage);

/**
 * @brief An empty anonymous layer for one node's edits. The tag only shows up in the layer's
 * identifier, for debugging.
 **/
PXR_NS::SdfLayerRefPtr createNodeLayer(const std::string& tag);

/**
 * @brief The payload made of base's layers with layer on top as the strongest. layerHash must
 * identify layer's content: equal hashes over equal bases are taken to mean equal stacks.
 * The metadata a layer authors on its pseudo-root overrides base's. The entry's link index is
 * findLayerLinks() of layer.
 **/
ScenePayload appendLayer(const ScenePayload& base,
                         const PXR_NS::SdfLayerRefPtr& layer,
                         U64 layerHash,
                         const NodePtr& author = NodePtr());

/**
 * @brief The properties layer authors whose relationship targets or attribute connections lie
 * outside the root prim the property sits under: an Sdf-level scan of layer's specs alone, not of
 * what it sublayers or references.
 **/
SceneLinkIndex findLayerLinks(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief Whether a and b hold the same specs with the same fields and values: what a stage
 * composing one would compose from the other. Reads every spec of both, nothing they sublayer
 * or reference; false when either is null.
 **/
bool sameLayerContent(const PXR_NS::SdfLayerHandle& a,
                      const PXR_NS::SdfLayerHandle& b);

/**
 * @brief findLayerLinks() over layer's layer stack: layer and every layer it sublayers,
 * recursively, each once.
 **/
SceneLinkIndex findLayerStackLinks(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief The union of the link indexes of payload's layers.
 **/
SceneLinkIndex getLinks(const ScenePayload& payload);

/**
 * @brief What a USDConfigureStage upstream set payload's composed stage to populate, load, mute
 * and fall back on, null when no node configured it. A stage composing payload applies it under
 * what its borrower asks for (SceneLoadSet::configure()). Appending to payload keeps it.
 **/
SceneLoadSetPtr getStageConfig(const ScenePayload& payload);

/**
 * @brief payload configured by config, null or a set including everything for no configuration.
 * Its layers, open regions, draw rules and geometry are kept; the stack and content hashes move.
 **/
ScenePayload withStageConfig(const ScenePayload& payload,
                             const SceneLoadSetPtr& config);

/**
 * @brief appendLayer() for an entry taken from another payload, keeping what it depends on alive
 * in the stack it returns too. Code that restacks layers goes through here, so a graft layer
 * never loses the wrapper it references. An entry without a region goes into base's innermost
 * open region, and the regions open on base stay open on the result.
 **/
ScenePayload appendEntry(const ScenePayload& base,
                         const SceneLayerEntry& entry);

/**
 * @brief Grafts every input's root prims under args.destinationPath, the layers authored and
 * memoized in memo. Sets *output to a payload of its own, not stacked on any input: the structure
 * layer defining the destination and its ancestors, the overrides layer when args has an author
 * for it, then one graft layer per input with root prims, in input order. A graft layer defines
 * <destination>/<name> for each root of its input, each internally referencing that root in an
 * anonymous wrapper layer that sublayers the input's stack and carries its metadata. The payload
 * holds the wrappers and input stacks itself, so it composes for as long as it is held, past the
 * memo's next authoring and past the memo itself.
 *
 * Root prims are the defined, non-abstract children of the input's composed pseudo-root, read
 * through SceneQueryPool. An input with none, an empty one included, contributes no layer. Graft
 * layers carry their input's timeCodesPerSecond, upAxis and metersPerUnit, so its time samples
 * keep their timing and the result's metadata follows the strongest input, as a merge's does; a
 * default prim is not carried, as the input's roots are no longer roots.
 *
 * A reference to a root drops the relationship targets and attribute connections that lie
 * outside it. For each property of a grafted root that the input's link index lists and whose
 * composed targets leave its root, the graft layer authors an explicit target list at the
 * property's grafted path, each target moved to where its root was grafted from the same input.
 * Targets under no root of that input are left out and listed in unmappedLinks, when given.
 *
 * A root named args.passThroughRoot is defined at its own path instead, referencing the same
 * root of the wrapper, and maps to itself, so links into it from grafted roots are re-pointed
 * there; it may be the destination itself.
 *
 * When grafts is given, it receives where each input root landed. Returns false with
 * *errorMessage set, keeping memo's layers, when the destination is not an absolute prim path, an
 * input root other than a passed-through one is the destination itself, or authoring fails.
 **/
bool reparentRoots(const SceneReparentArgs& args,
                   SceneGraftMemo* memo,
                   ScenePayload* output,
                   std::vector<SceneRootGraft>* grafts,
                   std::vector<SceneUnmappedLink>* unmappedLinks,
                   std::string* errorMessage);

/**
 * @brief Grafts the prims args.grafts lists, the layers memoized in memo per evaluation context as
 * reparentRoots() memoizes its own. Sets *output to args.base with one graft layer per input that
 * grafts a prim, in input order. A graft layer defines each graftedPath with an internal reference
 * to its sourcePath, carrying its layer offset, in the input's stack layer (createStackLayer()).
 * The payload holds the stack layers and input stacks itself.
 *
 * A graft whose source the input's stage, composed on its context's load set, does not define is
 * skipped and left out of grafts; the stage's reach over each source is added to the context's.
 *
 * A reference drops the relationship targets and attribute connections that leave its source.
 * For each property under a grafted source with such a target, the graft layer authors an explicit
 * target list at the property's grafted path: a target under the property's own source moves with
 * it, one under another prim the same input grafts moves to where that prim landed (the deepest
 * grafted source holding it wins), and one under
 * /<passThroughRoot> stays there, that root then grafted at its own path. The rest are left out
 * and listed in unmappedLinks, when given, unless args.keepUnmappedTargets authors them unchanged.
 *
 * When grafts is given, it receives where each grafted prim landed, as SceneRootGraft entries.
 * Returns false with *errorMessage set when a graft names an input that args lacks, a source or
 * grafted path is not an absolute prim path or is /, or authoring fails.
 **/
bool graftPrims(const SceneGraftPrimsArgs& args,
                SceneGraftMemo* memo,
                ScenePayload* output,
                std::vector<SceneRootGraft>* grafts,
                std::vector<SceneUnmappedLink>* unmappedLinks,
                std::string* errorMessage);

/**
 * @brief Whether moving source to target on stage, composed from payload, can be authored as a
 * relocate (authorRelocates()). It can when source is neither / nor a root prim, target is an
 * absolute prim path off source's subtree, no layer of payload's stack (getLayers() and their
 * sublayers) holds a spec at source or in a variant at its path, so the prim comes only through a
 * reference or payload arc, and the prim is defined and neither an instance proxy nor a prototype
 * or inside one. Sets *reason, when given, to why not.
 **/
bool canRelocate(const ScenePayload& payload,
                 const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::SdfPath& source,
                 const PXR_NS::SdfPath& target,
                 std::string* reason);

/**
 * @brief The identifiers of the layers of payload's local stack: getLayers() and every layer they
 * sublayer, as far as they are open, plus stage's own root stack. An arc authored in one of them
 * can be overridden by a layer stacked on payload; any other arc comes from a layer a reference,
 * payload or file read brought in.
 **/
std::set<std::string> getLocalStackIdentifiers(const ScenePayload& payload,
                                               const PXR_NS::UsdStageRefPtr& stage);

/**
 * @brief Authors relocates, each a (source, target) pair canRelocate() accepts, as layer's
 * relocates metadata, replacing any it holds. Every layer of a stack contributes its relocates to
 * the stack's composition, and a reference to the stack through createStackLayer() keeps them.
 **/
void authorRelocates(const PXR_NS::SdfLayerRefPtr& layer,
                     const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& relocates);

/**
 * @brief The load set an input of a graft under destinationPath is read with, for an output
 * evaluated on loadSet: what loadSet includes under destinationPath/<C> for the input root C,
 * under /<passThroughRoot> for that root, and destinationPath's rule for every other root. With
 * autoRename, the rules under destinationPath/<stem>_<n> count for the root <stem> as well, both
 * names kept, since the names a graft gives are known only once it has read its inputs. Never
 * includes less than the graft's output needs; null (everything) for a null set or an invalid
 * destination. The masks of loadSet that name no prim are kept; its population mask is not, so the
 * input populates every prim.
 **/
SceneLoadSetPtr mapGraftLoadSet(const SceneLoadSetPtr& loadSet,
                                const std::string& destinationPath,
                                const std::string& passThroughRoot,
                                bool autoRename);

/**
 * @brief Sets *out to the reach in, gathered on the paths of input inputIndex of the graft memo
 * holds for SceneEvaluationContext::current(), as paths of the graft's output: a path under a
 * grafted root moves under the child it was grafted as, one under passThroughRoot stays, and "/"
 * or a path under a root the graft did not graft becomes destinationPath and /<passThroughRoot>,
 * where such a root lands once loaded.
 **/
void mapGraftReach(SceneGraftMemo* memo,
                   std::size_t inputIndex,
                   const std::string& destinationPath,
                   const std::string& passThroughRoot,
                   const std::vector<std::string>& in,
                   std::vector<std::string>* out);

/**
 * @brief For a graftPrims() whose prims all land under destinationPath, the load set input
 * inputIndex is read with, for an output evaluated on loadSet in the context contextId: what
 * loadSet includes at and under each prim the last graft of memo for that context and input put
 * there, at and under its source, and destinationPath's rule for the rest of the input. Null
 * (everything) for a null set, an invalid destination, or a set naming rules under
 * destinationPath that no prim that graft put there accounts for, as before the first graft. The
 * masks of loadSet that name no prim are kept; its population mask is not.
 **/
SceneLoadSetPtr mapGraftPrimsLoadSet(SceneGraftMemo* memo,
                                     U64 contextId,
                                     std::size_t inputIndex,
                                     const SceneLoadSetPtr& loadSet,
                                     const std::string& destinationPath);

/**
 * @brief Sets *out to the reach in, gathered on the paths of input inputIndex of the graftPrims()
 * memo holds for SceneEvaluationContext::current(), as paths of its output, for prims grafted
 * under destinationPath: a path at or under a grafted source moves with it, and any other path
 * becomes destinationPath, where a prim found there once loaded would land.
 **/
void mapGraftPrimsReach(SceneGraftMemo* memo,
                        std::size_t inputIndex,
                        const std::string& destinationPath,
                        const std::vector<std::string>& in,
                        std::vector<std::string>* out);

/**
 * @brief The load set the input of a scene applying moves, each a (source, target) pair as
 * mapMovedPath() takes them, is read with, for an output evaluated on loadSet: what loadSet
 * includes under a move's target, under its source instead, and the rest as it is. Null stays null.
 * The masks of loadSet that name no prim are kept; its population mask is not.
 **/
SceneLoadSetPtr mapMovesLoadSet(const SceneLoadSetPtr& loadSet,
                                const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves);

/**
 * @brief Sets *out to the reach in, on the paths of the input of a scene applying moves, ordered
 * as mapMovedPath() takes them, as paths of its output: a path at or under a move's source moves
 * under its target, an ancestor of a source stays and adds the target, the rest stays.
 **/
void mapMovesReach(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                   const std::vector<std::string>& in,
                   std::vector<std::string>* out);

/**
 * @brief Where path, a prim or property path of a scene, lands after moves, each a (source,
 * target) pair moving the source prim and its subtree to the target path. The moves apply in
 * order, each to the path the ones before it left, so a nested move must come after the move of
 * its ancestor and name its source by the path that move gave it: /a to /x/a, then /x/a/b to /y/b
 * takes /a/b/c to /y/b/c.
 **/
PXR_NS::SdfPath mapMovedPath(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                             const PXR_NS::SdfPath& path);

/**
 * @brief Where outputPath, a path of a scene after moves, was in the scene before them: the
 * inverse of mapMovedPath(), undoing the moves in reverse order. Empty for a path a move vacated,
 * at or under the source of a move no later move puts back.
 **/
PXR_NS::SdfPath mapMovedPathToInput(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                                    const PXR_NS::SdfPath& outputPath);

/**
 * @brief Sets *retargets to the links of stage that moves, ordered as mapMovedPath() takes them,
 * change: a target under a move's source, from a property outside it, which the move would leave
 * dangling; and a target outside a move's source from a property under it, which the reference
 * standing for the move does not carry. Each is listed whole, with its property and targets as
 * mapMovedPath() moves them. Reads every prim of stage.
 *
 * relocated, when not empty, has one entry per move, true for a move authored as a USD relocate.
 * USD remaps every target across a relocate, wherever its property lies, so a relocate alone
 * lists nothing: a property is listed only when another move changes one of its targets.
 **/
void gatherMoveRetargets(const PXR_NS::UsdStageRefPtr& stage,
                         const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                         std::vector<SceneMoveRetarget>* retargets,
                         const std::vector<bool>& relocated = std::vector<bool>());

/**
 * @brief Authors moves, ordered as mapMovedPath() takes them, into layer by reference: each
 * target is defined with an internal reference to its source, which is deactivated, and
 * retargets, as gatherMoveRetargets() lists them, are authored as explicit target lists. The
 * reference composes the source from the whole layer stack, layer's deactivation of it included,
 * so a target stays inactive unless reactivateTargets authors it active. A target's missing
 * ancestors get "over" specs; defining them is the caller's. Returns false with *errorMessage set
 * when a spec cannot be authored.
 **/
bool authorMoves(const PXR_NS::SdfLayerRefPtr& layer,
                 const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                 const std::vector<SceneMoveRetarget>& retargets,
                 bool reactivateTargets,
                 std::string* errorMessage);

/**
 * @brief The load set the scene a reference or payload arc at targetPath points into, at
 * sourcePath, is read with, for an output evaluated on loadSet: what loadSet includes under
 * targetPath, under sourcePath instead, and nothing off sourcePath's chain. UsdStage decides the
 * payloads of the arc's ancestral opinions, those above sourcePath, by targetPath's own rule, so
 * sourcePath's ancestors load exactly when targetPath's own payload does. Null stays null. The
 * masks of loadSet that name no prim are kept; its population mask is not.
 **/
SceneLoadSetPtr mapReferenceLoadSet(const SceneLoadSetPtr& loadSet,
                                    const std::string& targetPath,
                                    const std::string& sourcePath);

/**
 * @brief Sets *out to the reach in, on the paths of the scene a reference at targetPath points
 * into at sourcePath, as output paths: a path at or under sourcePath moves under targetPath, an
 * ancestor of it becomes targetPath, and the rest, which the output does not show, is dropped.
 * An empty sourcePath, not known, maps every path to targetPath.
 **/
void mapReferenceReach(const std::string& targetPath,
                       const std::string& sourcePath,
                       const std::vector<std::string>& in,
                       std::vector<std::string>* out);

/**
 * @brief An anonymous, read-only layer sublayering input's stack, strongest first, and carrying
 * the stage metadata its layers author: a layer of one node's stack can reference or load as a
 * payload a prim of another input's composed scene through it, every layer of that input
 * included. Whatever holds a layer referencing it must hold it and input too
 * (SceneLayerEdit::dependencies), as nothing else keeps an anonymous layer alive. Null when input
 * is empty or the layer cannot be created.
 **/
PXR_NS::SdfLayerRefPtr createStackLayer(const ScenePayload& input,
                                        const std::string& tag);

/**
 * @brief The payload's layers, weakest first.
 **/
std::vector<SceneLayerEntry> getLayers(const ScenePayload& payload);

/**
 * @brief The stack the delegates that draw the stage itself show for payload: payload's layers
 * with the geometry layer's own layers appended after them, then the overs of the payload's
 * material assignment (GeoMaterialAssignment::overs). Without @p openLayer the geometry layer is
 * closed and adds none, nor do the overs, which the scene index serving the geometry serves as
 * bindings instead. The result carries no geometry and no assignment. *layerStaged tells whether
 * the geometry layer added any layer; @p error and @p layerStaged may be null.
 **/
ScenePayload withGeometryLayer(const ScenePayload& payload,
                               bool openLayer,
                               bool* layerStaged,
                               std::string* error);

/**
 * @brief payload's stack with every entry flagged as context (SceneLayerEntry::context): the same
 * layers, composing the same stage with the same metadata, under another stack hash, and no
 * region left open.
 **/
ScenePayload markContext(const ScenePayload& payload);

/**
 * @brief payload with the component part of its top entry, the layer its node emitted, set to
 * part: the same layers and metadata, regions left open as they were, under another stack hash.
 * payload itself when it has no layer or the entry already carries part.
 **/
ScenePayload tagComponentPart(const ScenePayload& payload,
                              const SceneComponentPart& part);

/**
 * @brief True when an entry of payload is flagged as context.
 **/
bool hasContext(const ScenePayload& payload);

/**
 * @brief payload's stack without its context entries, the others in order, keeping payload's
 * metadata: the edits after a break, composed under the stage metadata of the whole scene. Empty
 * when every entry is context.
 **/
ScenePayload stripContext(const ScenePayload& payload);

/**
 * @brief payload's stack without the entries drop returns true for, the others in order, keeping
 * payload's metadata, with no region left open. Empty when drop takes every entry.
 **/
ScenePayload stripEntries(const ScenePayload& payload,
                          const std::function<bool(const SceneLayerEntry&)>& drop);

/**
 * @brief The regions open on payload, outermost first: appendEntry() puts an entry that has none
 * into the innermost.
 **/
std::vector<SceneLayerRegionPtr> getOpenRegions(const ScenePayload& payload);

// The innermost region open on payload, null when none is.
SceneLayerRegionPtr getInnermostOpenRegion(const ScenePayload& payload);

/**
 * @brief The region of each of payload's entries, weakest first, null for an entry outside every
 * region.
 **/
std::vector<SceneLayerRegionPtr> regionsOf(const ScenePayload& payload);

// True when region is ancestor or nested in it.
bool isRegionWithin(const SceneLayerRegion* region,
                    const SceneLayerRegion* ancestor);

// How many of payload's entries lie in region or a region nested in it.
std::size_t countRegionEntries(const ScenePayload& payload,
                               const SceneLayerRegion* region);

/**
 * @brief Whether layer lives only in this session: anonymous, or a geometry layer GeoToUSD
 * serves. Nothing outside the session can open such a layer, so an export writes its content
 * rather than a link to it.
 **/
bool isSessionLayer(const PXR_NS::SdfLayerHandle& layer);

// isSessionLayer() for a layer identifier or an authored asset path, which need not be open.
bool isSessionLayerIdentifier(const std::string& identifier);

/**
 * @brief True when entry's layer is a file or sublayers one, as a USDRead's does: a boundary
 * claimPreceding() stops at, since flattening layers on both sides of a file into one would change
 * their strength against it.
 **/
bool isFileEntry(const SceneLayerEntry& entry);

/**
 * @brief payload with a new region, authored by node, open inside its innermost one: the entries
 * appended next go into it. The layers are unchanged.
 **/
ScenePayload openRegion(const ScenePayload& payload,
                        const std::string& node,
                        const SceneLayerRegionSettings& settings);

// payload with its innermost region closed; payload itself when none is open.
ScenePayload closeRegion(const ScenePayload& payload);

// payload with no region open, as a merge, a break or a re-parenting node leaves it.
ScenePayload closeAllRegions(const ScenePayload& payload);

/**
 * @brief payload with settings merged into its innermost open region (stronger), the entries
 * already in it and the regions nested in it moved to the region replacing it. payload itself
 * when no region is open.
 **/
ScenePayload setOpenRegionSettings(const ScenePayload& payload,
                                   const SceneLayerRegionSettings& settings);

/**
 * @brief The indices, weakest first, of the entries a USDConfigureLayer gathering the preceding
 * layers claims: walking down from the strongest, every entry of the innermost open region (or of
 * none) until a boundary: a file entry, a context entry, or an entry of another region. Below a
 * merge's strongest layer the walk goes on through every input, skipping the entries sealed
 * behind a boundary of their own input.
 **/
std::vector<std::size_t> getPrecedingRun(const ScenePayload& payload);

/**
 * @brief payload with getPrecedingRun()'s entries moved into a new region, authored by node,
 * nested in the innermost open region. payload itself when the run is empty.
 **/
ScenePayload claimPreceding(const ScenePayload& payload,
                            const std::string& node,
                            const SceneLayerRegionSettings& settings);

/**
 * @brief Parses one custom data row into datum: a namespaced identifier name, type one of
 * KnobLayerCustomData::typeNames(), and text read by it. Array items are separated by whitespace;
 * a String Array item may be quoted to hold spaces. Float is a double and Integer an int. False,
 * with error saying what is wrong, when the row does not parse.
 **/
bool parseCustomDatum(const std::string& name,
                      const std::string& type,
                      const std::string& text,
                      SceneLayerCustomDatum* datum,
                      std::string* error);

/**
 * @brief A digest of what in the payload decides which prims its stage composes and what a prim
 * pattern or a binding walk reads of them: prim paths and order, specifiers, types, applied
 * schemas, kinds, activation, instancing, variant selections, material binding and collection
 * properties, and the stage metadata. Attribute values, transforms included, are left out: two stacks that
 * differ only in those digest equal. A layer that composes anything from outside itself
 * (references, payloads, sublayers, inherits, specializes, variant sets), authors a field the
 * digest does not know or is too large to walk counts by its hash instead. Each layer's part is
 * remembered by layer and hash. 0 only for the empty payload.
 **/
U64 getStructureDigest(const ScenePayload& payload);

/**
 * @brief Every live texture the payload's layers record, those of the stacks they compose from
 * (a grafted material's) included, each layer's once.
 **/
LiveTextureSourceList getLiveTextures(const ScenePayload& payload);

/**
 * @brief True when a layer of the payload, or of the stacks they compose from, leaves projection
 * cameras for the stage that composes it to resolve (SceneProjectionCameras::resolve).
 **/
bool hasDeferredProjections(const ScenePayload& payload);

/**
 * @brief The stage-level metadata layer authors on its pseudo-root, over weaker for whatever it
 * does not author.
 **/
SceneMetadata readLayerMetadata(const PXR_NS::SdfLayerRefPtr& layer,
                                const SceneMetadata& weaker);

/**
 * @brief The layer metadata USDConfigureLayer nodes set explicitly in payload's stack, the stronger
 * node winning field by field, and custom data and expression variables by name; empty when none
 * did. The save path, the node and the colour fields are never set. Its up axis, metres per unit,
 * time codes per second, default prim and render settings path are payload's own
 * (ScenePayload::getMetadata()), whatever the layers above author. The last two are those of a node
 * downstream that authors its own over an explicit one.
 **/
const SceneLayerRegionSettings& getExplicitMetadata(const ScenePayload& payload);

/**
 * @brief The expression variables of settings as the dictionary a layer holds them in.
 **/
PXR_NS::VtDictionary getExpressionVariables(const SceneLayerRegionSettings& settings);

/**
 * @brief The identifiers of payload's layers in the order a root layer sublayers them, strongest
 * at index 0: the stack's order reversed.
 **/
std::vector<std::string> getSubLayerPaths(const ScenePayload& payload);

/**
 * @brief Writes metadata onto root's pseudo-root, as the stage-level metadata of the stage root
 * is the root layer of. When applied is given, only the fields that differ from it are written,
 * so a stage on root hears of nothing that did not change. An empty defaultPrim clears it.
 **/
void writeRootMetadata(const PXR_NS::SdfLayerRefPtr& root,
                       const SceneMetadata& metadata,
                       const SceneMetadata* applied);

/**
 * @brief Makes variables the expression variables of root, clearing them when there are none. USD
 * reads a stage's from its root layer alone, so a payload's explicit ones (getExplicitMetadata())
 * take effect only once written there.
 **/
void writeRootExpressionVariables(const PXR_NS::SdfLayerRefPtr& root,
                                  const PXR_NS::VtDictionary& variables);

/**
 * @brief Opens a stage on root with no session layer, its payloads loaded as load says. Every stage
 * Natron composes is opened here, so getStageOpenCount() counts them all.
 **/
PXR_NS::UsdStageRefPtr openStage(const PXR_NS::SdfLayerRefPtr& root,
                                 PXR_NS::UsdStage::InitialLoadSet load = PXR_NS::UsdStage::LoadAll);

/**
 * @brief How many stages openStage() has opened in this process.
 **/
U64 getStageOpenCount();

/**
 * @brief Composes payload into a new stage: an anonymous root layer carrying the payload's
 * metadata and sublayering its layers, strongest first. Each call opens a new stage, so it is
 * for one-off uses (tests, writing a file); consumers that follow a changing stack keep a
 * SceneStage, and nodes reading their upstream borrow one from SceneQueryPool. The lens maps of
 * the projections it resolves go to projectionLensMaps, and those it cannot resolve to
 * unresolvedProjections, when given (SceneProjectionCameras::resolve()). The maps of
 * lenses no thread has loaded yet go to pendingLensMaps, their projections being unresolved:
 * loadProjectionLensMaps() before composing leaves none.
 **/
PXR_NS::UsdStageRefPtr compose(const ScenePayload& payload,
                               LiveTextureSourceList* projectionLensMaps = nullptr,
                               std::vector<SceneProjectionCameras::Unresolved>* unresolvedProjections = nullptr,
                               std::vector<SceneLensMaps::Request>* pendingLensMaps = nullptr);

/**
 * @brief Loads, on the calling thread, the maps payload's projections need of lenses that have
 * no model, for the next compose() to resolve them. Waits for as long as a live map takes to
 * render, so it must be called without a SceneWriteBarrier::ReadScope; does nothing on the main
 * thread. Stops when aborted returns true, and then returns false: the projections of the maps
 * it did not reach stay unresolved. A map that cannot be loaded is compose()'s to report.
 **/
bool loadProjectionLensMaps(const ScenePayload& payload,
                            const std::function<bool()>& aborted) WARN_UNUSED_RETURN;

/**
 * @brief The payload asset paths layer authors anywhere in its prims and variants, as authored.
 **/
std::set<std::string> getAuthoredPayloadAssets(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief The file layers layer composes: layer itself when it is backed by a file, then every
 * layer its sublayers and references name, recursively, each once. Asset paths resolve relative
 * to the layer naming them. Files that cannot be opened are skipped, without posting errors to
 * the caller's TfErrorMark, and their anchored asset paths are appended to *missingPaths when it
 * is given, each once. Opens the layers not yet open, and the returned references keep them open.
 * Payload arcs are never opened, so a stage's unloaded payloads stay unread: their anchored asset
 * paths are appended to *payloadPaths when it is given, each once, and what they bring in is not
 * followed. The lens map files those layers name, at any time and in any variant, are appended to
 * *lensMapPaths when it is given, each once, as the resolver finds them; none is opened.
 **/
std::vector<PXR_NS::SdfLayerRefPtr> getFileLayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                                                        std::vector<std::string>* missingPaths = nullptr,
                                                        std::vector<std::string>* payloadPaths = nullptr,
                                                        std::vector<std::string>* lensMapPaths = nullptr);

/**
 * @brief The file layers already open that layer brings in through sublayers, references and
 * payloads, layer's own first, recursively. Opens nothing, so a Reload reaches the payloads a
 * stage has loaded and leaves the others closed.
 **/
std::vector<PXR_NS::SdfLayerRefPtr> getOpenFileLayers(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief Reloads the file layers among layers in place (SdfLayer::ReloadLayers: only those whose
 * file changed since it was read), so every stage composing them, live ones included, sees the
 * files' current content. Anonymous layers are skipped: reloading one clears it. Runs inside
 * SceneWriteBarrier::runExclusive, so it fails when the calling thread holds a ReadScope.
 * Returns false with *errorMessage set when the barrier refuses the write or a layer fails to
 * reload.
 **/
bool reloadFileLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                      std::string* errorMessage);

/**
 * @brief reloadFileLayers() for the main thread, which it does not block while the viewers'
 * renders stop (SceneWriteBarrier::runExclusiveAsync()). done is called on the main thread once
 * the layers are reloaded, with whether they all were and the error otherwise; before returning
 * when nothing had to stop. Requests made while one waits are reloaded together, in one change
 * block. Off the main thread it blocks, as reloadFileLayers() does.
 **/
void requestFileLayerReload(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                            const std::function<void(bool ok, const std::string& errorMessage)>& done);

/**
 * @brief How many times reloadFileLayers() has reloaded layers in this process. A reload can
 * change what any open file layer sublayers, references or loads as a payload, so a
 * getFileLayerClosure() result taken at one count may be stale at a later one.
 **/
std::uint64_t getFileLayerReloadCount();

/**
 * @brief Whether layer may be a closed scene's copy of a file that changed on disk since: true
 * while SceneTeardown has something pending, for a file layer whose file is no longer the one
 * FileStampRegistry recorded for it. Such a layer must be neither read nor reloaded: it goes once
 * the teardown is done, and the next FindOrOpen() reads the file. A file whose identity was never
 * recorded is taken as read now, so this misses a stale layer only a stage's composition opened.
 * Stats the file when something is pending, so not for the main thread.
 **/
bool isStalePendingLayer(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief layers without those isStalePendingLayer() is true of: what a reload that found its
 * layers by path may reload.
 **/
std::vector<PXR_NS::SdfLayerRefPtr> withoutStalePendingLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& layers);

/**
 * @brief The timecode of payload's composed stage at frame of a project running at
 * framesPerSecond: the same instant in seconds, frame x the stage's time codes per second /
 * framesPerSecond. Identical to frame when the rates match.
 **/
double frameToTimeCode(const ScenePayload& payload,
                       double frame,
                       double framesPerSecond);

/**
 * @brief Parses text as the USD path expression a prim selector holds (SdfPathExpression): paths
 * whose names may hold glob wildcards (/World/*, /World/B?x), // for any depth (/World//*,
 * //*Light*), predicates in braces ({isa:Mesh}, {purpose:proxy}: ScenePredicates::library()),
 * and the set operators: whitespace or + for union, & for intersection, - for difference, ~ for
 * complement, with parentheses. Blank text is the empty expression, which selects nothing.
 * Collection references are accepted in two forms: <path>.collection:<name>, the collection name on
 * the prim at path, and %name, the collection name on the first prim of the stage, in stage order,
 * that has one. They are kept as USD expression references (%<path>:<name> and %:<name>), which only
 * a stage resolves (resolvePrimExpressionReferences()); a reference names a single identifier, so a
 * namespaced collection name cannot be referenced. Returns false with *errorMessage naming the
 * failure when text does not parse or holds a relative path.
 **/
bool parsePrimExpression(const std::string& text,
                         PXR_NS::SdfPathExpression* expression,
                         std::string* errorMessage);

/**
 * @brief expression (parsePrimExpression()) with every collection reference replaced by what the
 * collection holds on stage: an expression-mode collection by its membership expression, its own
 * references resolved in turn, and a relationships-mode collection by the paths its membership
 * query includes and excludes. A reference to a collection the stage does not have, or one that
 * takes part in a cycle of references, matches nothing and adds a warning naming it to *warnings
 * when warnings is set. Without a stage every reference matches nothing.
 **/
PXR_NS::SdfPathExpression resolvePrimExpressionReferences(const PXR_NS::UsdStageRefPtr& stage,
                                                          const PXR_NS::SdfPathExpression& expression,
                                                          std::vector<std::string>* warnings);

/**
 * @brief The prims of stage that expression (parsePrimExpression()) selects, in depth-first stage
 * order. Only active, loaded, defined, non-abstract prims are visited, so a prim under an inactive one
 * never matches. Returns false with *errorMessage set, and *paths empty, when expression does not
 * parse or names a predicate ScenePredicates::library() lacks; blank text selects nothing. With
 * traverseInstanceProxies, prims inside native instances are visited and can match too. Collection
 * references resolve on stage (resolvePrimExpressionReferences()), their warnings added to
 * *warnings when warnings is set.
 **/
bool selectPrims(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& expression,
                 std::vector<PXR_NS::SdfPath>* paths,
                 std::string* errorMessage,
                 bool traverseInstanceProxies = false,
                 std::vector<std::string>* warnings = nullptr);

/**
 * @brief selectPrims() visiting the prims @p predicate accepts instead, for callers that also
 * select prims the default traversal hides, such as inactive ones.
 **/
bool selectPrimsWithPredicate(const PXR_NS::UsdStageRefPtr& stage,
                              const std::string& expression,
                              std::vector<PXR_NS::SdfPath>* paths,
                              std::string* errorMessage,
                              const PXR_NS::Usd_PrimFlagsPredicate& predicate,
                              std::vector<std::string>* warnings = nullptr);

/**
 * @brief selectPrims() that polls cancelled as it walks and gives up as soon as it turns true,
 * returning false with *paths and *errorMessage empty.
 **/
bool selectPrims(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& expression,
                 std::vector<PXR_NS::SdfPath>* paths,
                 std::string* errorMessage,
                 const std::function<bool()>& cancelled);

/**
 * @brief Whether matchDrawRules() needs a stage for rules: false when every rule names plain paths
 * only and walks nothing below them, so loads cannot change what they match.
 **/
bool drawRulesNeedStage(const SceneDrawRules& rules);

/**
 * @brief The graph policy rules ask for on stage, in their order (sceneAddDrawRuleMatch()). A
 * pattern matches the active, defined, non-abstract prims stage has composed, an unloaded payload's
 * own prim included; plain paths are taken without a stage, whether they exist or not. A rule
 * that matches nothing, or whose pattern does not parse, adds nothing and is no error. stage may
 * be null. Polls cancelled as it walks; returns false with *policy empty once it turns true.
 **/
bool matchDrawRules(const PXR_NS::UsdStageRefPtr& stage,
                    const SceneDrawRules& rules,
                    SceneDrawStates::PolicyStates* policy,
                    const std::function<bool()>& cancelled);

// One prim a draw rule's pattern matched, and the rows the rule sets at and below it, in order.
struct SceneDrawRuleMatch {
    std::string path;
    std::vector<std::pair<std::string, SceneDrawStateEnum>> rows;
};

// For each rule, in the rules' order, its matches in path order.
typedef std::vector<std::vector<SceneDrawRuleMatch>> SceneDrawRuleMatches;

/**
 * @brief matchDrawRules() stopping short of the policy: what each rule matched, which
 * rematchDrawRulesUnder() can bring up to date after loads, and getDrawRulePolicy() turns into the
 * policy. Returns false with *matches empty once cancelled turns true.
 **/
bool matchDrawRules(const PXR_NS::UsdStageRefPtr& stage,
                    const SceneDrawRules& rules,
                    SceneDrawRuleMatches* matches,
                    const std::function<bool()>& cancelled);

/**
 * @brief Brings *matches, made by matchDrawRules() for rules on stage, up to date with the prims
 * now at and below roots, which loads or unloads changed: only those subtrees are walked, and a
 * match outside them keeps its rows unless its walk reaches into one. A rule whose pattern
 * references a collection is matched again over the whole stage, since a load can change which
 * collection the reference names and what it holds. Returns false, leaving
 * *matches unusable, once cancelled turns true.
 **/
bool rematchDrawRulesUnder(const PXR_NS::UsdStageRefPtr& stage,
                           const SceneDrawRules& rules,
                           const std::vector<std::string>& roots,
                           SceneDrawRuleMatches* matches,
                           const std::function<bool()>& cancelled);

// The graph policy matches make for rules, as matchDrawRules() returns it.
void getDrawRulePolicy(const SceneDrawRules& rules,
                       const SceneDrawRuleMatches& matches,
                       SceneDrawStates::PolicyStates* policy);

// The stage load rules loadSet stands for: every payload for a null one.
PXR_NS::UsdStageLoadRules getLoadRules(const SceneLoadSet* loadSet);

// rules as a load set, without the rules that change nothing.
SceneLoadSetPtr makeLoadSet(const PXR_NS::UsdStageLoadRules& rules);

// The population mask loadSet stands for: every prim for a null set or one with no mask. Paths
// that are not absolute prim paths are left out.
PXR_NS::UsdStagePopulationMask toPopulationMask(const SceneLoadSet* loadSet);

// The identifiers of the layers loadSet mutes, none for a null set.
std::vector<std::string> toMuteList(const SceneLoadSet* loadSet);

/**
 * @brief The identifiers of the non-anonymous layers stage composes, as muting matches them, sorted
 * and without repeats. Its session layer is left out, as are the layers it mutes, which it no
 * longer composes. When owners is given it gets, for each, the fully qualified name of the node
 * getLayerOwner() records as its author, or an empty string.
 **/
std::vector<std::string> getMutableLayers(const PXR_NS::UsdStageRefPtr& stage,
                                          std::vector<std::string>* owners = nullptr);

/**
 * @brief The names of the variant sets on stage's populated, loaded, active and defined prims,
 * sorted and without repeats. Stops, returning what it found, once cancelled turns true.
 **/
std::vector<std::string> getVariantSetNames(const PXR_NS::UsdStageRefPtr& stage,
                                            const std::function<bool()>& cancelled = std::function<bool()>());

/**
 * @brief Whether layer holds only variant fallback selections: a stage's own fallback layer, or a
 * node layer markFallbackLayer() tagged. Its selections are no authored opinion to
 * applyVariantFallbacks() and USDConfigureStage, so a later fallback replaces or withdraws them.
 **/
bool isFallbackLayer(const PXR_NS::SdfLayerHandle& layer);

/**
 * @brief Tags layer so isFallbackLayer() holds for it, a written copy included.
 **/
void markFallbackLayer(const PXR_NS::SdfLayerHandle& layer);

// The variant selections applyVariantFallbacks() authored, by prim and variant set.
typedef std::map<PXR_NS::SdfPath, std::map<std::string, std::string>> VariantFallbackSelections;

/**
 * @brief Makes layer, a layer stage composes stronger than any other opinion it reads, select for
 * each prim at or below roots the first variant of fallbacks that the prim's variant set has, for
 * each set the prim has no selection for in the rest of its composition, isFallbackLayer() layers
 * left out. Only populated, loaded,
 * active and defined prims count, and instance proxies do not. *authored holds what earlier calls
 * authored there: a selection that another opinion now makes, that is no longer wanted, or whose
 * prim left the stage is withdrawn, and what the call authors is added. A selection that brings in
 * prims with variant sets of their own walks those too. Returns whether layer changed.
 **/
bool applyVariantFallbacks(const PXR_NS::UsdStageRefPtr& stage,
                           const PXR_NS::SdfLayerRefPtr& layer,
                           const SceneLoadSet::VariantFallbacks& fallbacks,
                           const PXR_NS::SdfPathVector& roots,
                           VariantFallbackSelections* authored);

/**
 * @brief prefixes (PrimSelector::Reach::prefixes), each replaced by the outermost prim above it
 * on stage that carries a payload: loading or unloading that payload adds or removes what lies
 * at the prefix, whatever else is loaded. Paths already present are not repeated.
 **/
std::vector<std::string> getLoadReach(const PXR_NS::UsdStageRefPtr& stage,
                                      const std::vector<std::string>& prefixes);

/**
 * @brief Whether what a pattern reaching below prefixes selects can differ between stages loading
 * the payloads of from and of to, null standing for every payload. prefixes come from
 * getLoadReach() on a stage composed with from, so that a payload above a prefix counts.
 **/
bool loadChangeReaches(const SceneLoadSet* from,
                       const SceneLoadSet* to,
                       const std::vector<std::string>& prefixes);

/**
 * @brief Makes the payloads stage includes those of loadSet (every one for a null set) with
 * LoadAndUnload(), which recomposes only the prims whose inclusion changes. Rules on paths the
 * stage cannot load yet, with no prim at or above them but the root, are left out. Returns
 * whether anything was loaded or unloaded.
 *
 * stop is asked before each LoadAndUnload() call; when it answers true the remaining calls are
 * skipped and *stopped (when given) is set.
 **/
bool applyLoadSet(const PXR_NS::UsdStageRefPtr& stage,
                  const SceneLoadSet* loadSet,
                  const std::function<bool()>& stop = std::function<bool()>(),
                  bool* stopped = nullptr);

/**
 * @brief How many payloads stage leaves unloaded at or below the prims of paths, counting a
 * nested payload only once the one above it is loaded. A path with no prim counts the unloaded
 * payload above it, if there is one.
 **/
std::size_t countUnloadedPayloads(const PXR_NS::UsdStageRefPtr& stage,
                                  const std::vector<std::string>& paths);

/**
 * @brief A prim selection evaluated on a private stage that loads every payload, so it reaches
 * what an evaluator has left unloaded, for previews only: what it finds never feeds an
 * evaluation, and no other stage is touched. The search runs on a thread of its own and stops
 * as soon as it is cancelled, or stopWhen() turns true, even in the middle of a payload file.
 **/
class UnloadedSearch {
public:
    enum StatusEnum {
        eStatusRunning,
        eStatusDone,
        eStatusCancelled,
        eStatusFailed
    };

    // Searches scene for the prims expression selects.
    static std::shared_ptr<UnloadedSearch> start(const ScenePayload& scene,
                                                 const std::string& expression,
                                                 const std::function<bool()>& stopWhen = std::function<bool()>());

    // Searches what effect's input inputNb evaluates to, as a render sees it.
    static std::shared_ptr<UnloadedSearch> start(const EffectInstancePtr& effect,
                                                 int inputNb,
                                                 const std::string& expression,
                                                 const std::function<bool()>& stopWhen = std::function<bool()>());

    // Cancels the search and waits for its thread.
    ~UnloadedSearch();

    void cancel();

    StatusEnum getStatus() const;

    // Waits for the search to end, at most timeoutMs when it is not negative. Returns whether it has.
    bool wait(double timeoutMs = -1.) const;

    // The selected prims, in depth-first stage order, once the status is eStatusDone.
    std::vector<std::string> getMatches() const;

    // Why the search failed, for eStatusFailed.
    std::string getError() const;

    struct State;

private:
    UnloadedSearch();

    std::shared_ptr<State> _state;
    std::thread _thread;
};

/**
 * @brief The rotation about X, in degrees, that turns correction's from up axis into its to up
 * axis: +90 for Y to Z, -90 for Z to Y, 0 when the axes match or correctUpAxis is off.
 **/
double getMetricsCorrectionAngle(const SceneMetricsCorrection& correction);

/**
 * @brief The uniform scale fromMetersPerUnit / toMetersPerUnit, or 1 when the two are equal
 * within UsdGeomLinearUnitsAre()'s tolerance or correctUnits is off.
 **/
double getMetricsCorrectionScale(const SceneMetricsCorrection& correction);

/**
 * @brief Authors into layer the "over"s that convert source, a composed stage that layer is
 * stronger than, from correction's metrics to its target ones, without reparenting anything.
 *
 * The topmost xformable prims under source's defined, non-abstract roots (the root itself, or the
 * first xformables under a Scope or a typeless prim), and every xformable below them whose op
 * stack resets, each get xformOp:rotateX:upAxisCorrection and/or xformOp:scale:unitsCorrection
 * prepended to their composed xformOpOrder, after a leading !resetXformStack!. A name the prim
 * already has takes the first free "_<n>" suffix. Under a scale, every camera's lengths the
 * transform does not reach (clippingRange, focusDistance, the focal length and apertures, the
 * clipping planes' distances) are rescaled, its default and every time sample. Authors nothing
 * when neither aspect converts anything. Returns the number of prims given corrective ops.
 **/
std::size_t authorMetricsCorrection(const PXR_NS::SdfLayerRefPtr& layer,
                                    const PXR_NS::UsdStageRefPtr& source,
                                    const SceneMetricsCorrection& correction);

/**
 * @brief Records the node that authored the layers of payload, its top layer alone when topOnly,
 * for authoringNodeOf(). Holds neither the layers nor the node; a layer re-recorded keeps its
 * latest owner. MT-safe.
 **/
void setLayerOwner(const ScenePayload& payload,
                   const NodePtr& owner,
                   bool topOnly);

// Records owner as layer's author, for a layer holding content one of owner's layers authored.
void setLayerOwner(const PXR_NS::SdfLayerHandle& layer,
                   const NodePtr& owner);

// The node recorded as layer's author, or null.
NodePtr getLayerOwner(const PXR_NS::SdfLayerHandle& layer);

/**
 * @brief The prims owner's own layers in payload hold specs for, sorted and without repeats: a
 * property's spec counts for its prim. Reads the layers, not any stage, so the cost follows what
 * the node authored. Empty when no layer of payload is recorded as owner's.
 **/
std::vector<std::string> getAuthoredPrimPaths(const ScenePayload& payload,
                                              const NodePtr& owner);

/**
 * @brief The layers of payload recorded as owner's, in payload order. Empty when none is.
 **/
std::vector<PXR_NS::SdfLayerRefPtr> getOwnedLayers(const ScenePayload& payload,
                                                   const NodePtr& owner);

/**
 * @brief layers as USDA, one after the other, each under a comment naming its identifier. Reads
 * the layers only, whatever their size.
 **/
std::string exportLayersText(const std::vector<PXR_NS::SdfLayerRefPtr>& layers);

/**
 * @brief A new in-memory stage holding prim's composed definition at its path: specifier, type,
 * and the metadata that is not a composition arc. Its properties are added by
 * flattenPropertyInto(), so a caller can release the stage lock between them. Null when prim is
 * invalid. Caller holds the stage lock.
 **/
PXR_NS::UsdStageRefPtr beginPrimDefinition(const PXR_NS::UsdPrim& prim);

/**
 * @brief Copies property's composed opinion onto the prim of definition at the same path.
 * Caller holds the lock of property's stage.
 **/
void flattenPropertyInto(const PXR_NS::UsdStageRefPtr& definition,
                         const PXR_NS::UsdProperty& property);

// definition as USDA. Needs no stage lock.
std::string exportDefinitionText(const PXR_NS::UsdStageRefPtr& definition);

/**
 * @brief The stage time codes diffPrim() compares animated values at. With a range, both its ends
 * and the sample times either side authors within it are added to timeCodes. With no range and no
 * time codes, only default values are compared.
 **/
struct SceneDiffTimes {
    bool hasRange = false;
    double firstTimeCode = 0.;
    double lastTimeCode = 0.;
    std::vector<double> timeCodes;
};

/**
 * @brief How prim B differs from prim A, as diffPrim() finds it.
 **/
struct ScenePrimDiff {
    enum Kind {
        eAdded,
        eRemoved,
        eChanged
    };

    struct Entry {
        // A property name, or empty for the prim itself.
        std::string name;
        Kind kind = eChanged;
        // Empty when the whole prim or property is added or removed. Otherwise what differs:
        // "typeName", "specifier" or "active" of the prim, "propertyType" when one side's property
        // is an attribute and the other's a relationship, "default", "timeSamples", "targets",
        // "connections", or a metadata key of the prim or the property (such as "kind" or
        // "interpolation"). Added and removed metadata are authored on one side only. diffStages()
        // adds "primOrder" when the order of the prim's children differs.
        std::string field;
        // For "timeSamples", the earliest compared time code at which the values differ.
        double timeCode = 0.;
    };

    bool presentA = false;
    bool presentB = false;
    // Prim entries first, then property entries by name, each field once.
    std::vector<Entry> entries;
};

/**
 * @brief Compares the composed prim at pathB of stageB with the one at pathA of stageA: presence,
 * type, specifier, active, metadata, and each property (schema properties included) by type,
 * default value, values at times, relationship targets, attribute connections and metadata.
 * Composition arcs are compared through the values they compose, not as fields. "apiSchemas" is
 * reported only when the applied schemas differ, not when the same ones are authored in another
 * list-op form. A prim on one side only gives one added or removed entry and nothing about its
 * properties. A null stage holds no prim. Values are compared with VtValue equality, exactly: no
 * tolerance for floating values, and a NaN never equals itself. With compareAttributeValues
 * false, attributes are compared by type, connections and metadata only, never giving "default"
 * or "timeSamples", and times is unused. Fails, leaving diff empty, when a path is not a prim
 * path. Never loads a payload. Caller holds both stages' locks.
 **/
bool diffPrim(const PXR_NS::UsdStageRefPtr& stageA,
              const std::string& pathA,
              const PXR_NS::UsdStageRefPtr& stageB,
              const std::string& pathB,
              const SceneDiffTimes& times,
              ScenePrimDiff* diff,
              bool compareAttributeValues = true);

/**
 * @brief How a Layer stage differs from a Base stage, as diffStages() finds it: A is Base and B
 * is Layer in each prim's diff.
 **/
struct SceneStageDiff {
    struct Prim {
        // The prim's path, or "/" for the pseudo-root, whose only entry is "primOrder".
        std::string path;
        ScenePrimDiff diff;
    };

    // The stage metadata that differs, of "upAxis", "metersPerUnit", "timeCodesPerSecond",
    // "defaultPrim" and "renderSettingsPrimPath".
    std::vector<std::string> stageFields;
    // The prims with entries, parents before their children. A prim on one side only is listed
    // alone, without its descendants.
    std::vector<Prim> prims;

    bool empty() const
    {
        return stageFields.empty() && prims.empty();
    }
};

/**
 * @brief Compares the composed Layer stage with the composed Base stage, prim by prim with
 * diffPrim(), walking both together from the pseudo-root, instance proxies included: each prim's
 * children in Layer's order, then the ones only Base has. Differs from diffPrim() in that:
 * - A prim inactive on one side and absent on the other is no difference, since a removal is
 *   written as a deactivation; the children of a prim inactive in Layer are not compared.
 * - Instancing is compared through what the instance proxies hold, so the "instanceable" field is
 *   left out. Instances of the same pair of prototypes are compared once.
 * - A "primOrder" entry is added on a prim (or "/") when Layer's children are not in the order
 *   Base's are followed by the ones only Layer has. Prims inactive on one side and absent on the
 *   other are left out of that order.
 * Calls aborted, when set, once per prim, and returns false as soon as it returns true. Fails when
 * a stage is null. Never loads a payload. Caller holds both stages' locks.
 **/
bool diffStages(const PXR_NS::UsdStageRefPtr& base,
                const PXR_NS::UsdStageRefPtr& layer,
                const SceneDiffTimes& times,
                const std::function<bool()>& aborted,
                SceneStageDiff* diff);

/**
 * @brief Authors on layer the opinions that, laid over base as its strongest layer, reproduce
 * layerStage where diff (from diffStages(base, layerStage, times, ...)) finds them different:
 * - a prim only in Layer as a def subtree with its type, metadata, authored properties and
 *   children flattened from Layer's composed prims, instance proxies included;
 * - a prim only in Base as an over with active = false;
 * - an attribute only in Base as a value block, a relationship only in Base as an explicit empty
 *   target list, unless Base authors no opinion on it;
 * - changed fields from Layer: the default when it differs, and the values at the compared times
 *   (as diffPrim() picks them, or every authored sample time when times compare defaults only)
 *   when either side is animated; targets and connections as explicit lists; applied API
 *   schemas as an explicit list; "primOrder" as Layer's full order of children;
 * - instanceable = false on every Base instance a written prim lies in, with a warning naming it;
 * - the differing stage metadata, from Layer.
 * Appends a warning "<field> on <path> cannot be removed by a layer" for metadata only Base
 * authors (and dictionary keys only Base has), a type name or def specifier Layer lacks, and a
 * property that is an attribute on one side and a relationship on the other. Stage metadata only
 * applies when layer is the stage's root layer. Calls aborted, when set, once per prim written,
 * and returns false as soon as it returns true, leaving layer partly written. Fails when a stage or
 * layer is null. Caller holds both stages' locks.
 **/
bool authorDelta(const PXR_NS::UsdStageRefPtr& base,
                 const PXR_NS::UsdStageRefPtr& layerStage,
                 const SceneStageDiff& diff,
                 const SceneDiffTimes& times,
                 const PXR_NS::SdfLayerRefPtr& layer,
                 std::vector<std::string>* warnings,
                 const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The node whose layer holds the opinion attribute resolves to at time: the strongest spec
 * with a default value, time samples or a spline. Null when no recorded layer holds it, a file
 * read in by a node or a schema fallback; *layerIdentifier is then that spec's layer, or empty
 * for a fallback.
 **/
NodePtr authoringNodeOf(const PXR_NS::UsdAttribute& attribute,
                        PXR_NS::UsdTimeCode time,
                        std::string* layerIdentifier);

/**
 * @brief One arc of a prim's composition, strongest first, as the inspector shows it.
 **/
struct ScenePrimArc {
    enum Type {
        eRoot,
        eInherit,
        eVariant,
        eRelocate,
        eReference,
        ePayload,
        eSpecialize
    };

    Type type = eRoot;
    int depth = 0;
    bool ancestral = false;
    bool implicit = false;
    // False for an authored payload that is not loaded, which has no target in the prim index.
    bool loaded = true;
    // Variant arcs carry the selection, as in /Asset{shadingVariant=red}.
    std::string targetPath;
    std::string targetLayer;
    std::string introducingLayer;
    // Null for a file or an anonymous layer no node recorded.
    NodePtr targetOwner;
    NodePtr introducingOwner;
};

struct ScenePrimComposition {
    std::vector<ScenePrimArc> arcs;
    // Set for a prototype or an instance proxy, which have no prim index of their own to walk.
    std::string prototypePath;
    bool isPrototype = false;
    bool isInstanceProxy = false;
};

/**
 * @brief The arcs composing prim: its prim index in strength order, then the payloads authored on
 * it that are not loaded. Constructs a UsdPrimCompositionQuery, which recomputes the arcs every
 * time, so call it for the selected prim only. Caller holds the stage lock.
 **/
ScenePrimComposition getPrimComposition(const PXR_NS::UsdPrim& prim);

/**
 * @brief One spec contributing an opinion to a prim or to one of its properties.
 **/
struct SceneOpinion {
    // The node that authored the spec's layer, or null for a file or an unrecorded layer.
    NodePtr owner;
    std::string layerIdentifier;
    // "def Xform" for a prim spec, empty for a property spec.
    std::string primDescription;
    // Null for a prim spec. Lets readOpinionValue() read the value under a later lock.
    PXR_NS::SdfPropertySpecHandle propertySpec;
    // Set by readOpinionValue(): the default value of an attribute spec, or the target paths of a
    // relationship spec; empty when the spec holds neither.
    PXR_NS::VtValue value;
    std::size_t numTimeSamples = 0;
    bool hasSpline = false;
    double layerOffset = 0.;
    double layerScale = 1.;
};

/**
 * @brief The specs composing prim, strongest first, each with the node that authored its layer.
 * Caller holds the stage lock.
 **/
std::vector<SceneOpinion> getPrimOpinions(const PXR_NS::UsdPrim& prim);

/**
 * @brief The specs composing the property of prim named name, strongest first, as of time, without
 * their values, which can hold millions of elements: see readOpinionValue(). Empty when the prim
 * has no such property. Caller holds the stage lock.
 **/
std::vector<SceneOpinion> getPropertyOpinions(const PXR_NS::UsdPrim& prim,
                                              const PXR_NS::TfToken& name,
                                              PXR_NS::UsdTimeCode time);

/**
 * @brief Fills opinion's value from its property spec, doing nothing for a prim spec or a spec gone
 * since it was listed. One spec per call, so that a caller can release the stage lock between
 * them. Caller holds the stage lock.
 **/
void readOpinionValue(SceneOpinion* opinion);

/**
 * @brief value as text, at most maxLength bytes of it, stopping there rather than formatting the
 * rest and cutting it, so that the cost follows maxLength whatever the value's size. Sets *cut if
 * the text stops short of the value's end. Also stops once *cancelled is set. A VtValue shares its
 * data by reference counts, so this needs no stage lock.
 **/
std::string valueText(const PXR_NS::VtValue& value,
                      std::size_t maxLength = std::numeric_limits<std::size_t>::max(),
                      const std::atomic<bool>* cancelled = nullptr,
                      bool* cut = nullptr);

// The file of a layer identifier, without its arguments, or empty for an anonymous layer.
std::string layerFileOf(const std::string& layerIdentifier);

struct SceneAuthor {
    // Null for a file or an unrecorded layer.
    NodePtr node;
    std::string layerIdentifier;
    bool schemaFallback = false;
};

enum SceneValueSource {
    eSceneValueSourceNone,
    eSceneValueSourceFallback,
    eSceneValueSourceDefault,
    eSceneValueSourceTimeSamples,
    eSceneValueSourceValueClips,
    eSceneValueSourceSpline,
    eSceneValueSourceComputed
};

struct ScenePrimAttribute {
    std::string typeName;
    PXR_NS::VtValue value;
    SceneValueSource source = eSceneValueSourceNone;
    SceneAuthor author;
    // An authored None, as a default or as a time sample, which hides every weaker opinion. A
    // schema fallback can still give the value.
    bool blocked = false;
};

enum SceneComputedValue {
    eSceneComputedWorldTransform,
    eSceneComputedLocalTransform,
    eSceneComputedVisibility,
    eSceneComputedPurpose,
    eSceneComputedMaterialAllPurposes,
    eSceneComputedMaterialPreview
};

struct SceneComputedBounds {
    // Empty when the prim holds no geometry.
    PXR_NS::GfRange3d world;
    PXR_NS::GfRange3d local;
    // Left out what sits below payloads that are not loaded.
    bool loadedPrimsOnly = false;
};

struct SceneTimeSample {
    double frame = 0.;
    double timeCode = 0.;
    PXR_NS::VtValue value;
    SceneValueSource source = eSceneValueSourceNone;
};

struct SceneLayerStackRow {
    int depth = 0;
    // A row heading one arc's layer stack, which names no layer itself.
    bool isArc = false;
    ScenePrimArc::Type arcType = ScenePrimArc::eRoot;
    std::string arcTarget;
    std::string layerIdentifier;
    NodePtr owner;
    double offset = 0.;
    double scale = 1.;
    bool holdsSpec = false;
};

struct ScenePrimRelationship {
    std::vector<std::string> targets;
    SceneAuthor author;
};

struct ScenePrimMetadata {
    struct Field {
        std::string key;
        PXR_NS::VtValue value;
        SceneAuthor author;
    };

    std::vector<Field> fields;
    // The prototype of an instance or of an instance proxy's prim.
    std::string prototypePath;
    bool isPrototype = false;
};

/*
 * The reads below address a prim by path, so a caller needs no pxr call to make them. Each is one
 * short read for one row: an attribute can hold millions of points and the main thread may be
 * waiting for the lock, so a caller takes the lock once per row. Caller holds the stage lock. A
 * path naming no prim, or a name it does not have, reads as empty or false.
 */
std::vector<std::string> getAttributeNames(const SceneStage& stage,
                                           const std::string& primPath);

bool readAttribute(const SceneStage& stage,
                   const std::string& primPath,
                   const std::string& name,
                   double frame,
                   double framesPerSecond,
                   ScenePrimAttribute* attribute);

std::vector<std::string> getRelationshipNames(const SceneStage& stage,
                                              const std::string& primPath);

/**
 * @brief What USD derives for the prim at primPath rather than reads from an attribute: its
 * transforms, its inherited visibility and purpose, and the material bound to it. The value is a
 * GfMatrix4d, a TfToken, or the material's path as a string (empty when none is bound). Returns
 * false for a value the prim cannot have: transforms need an xformable prim, the rest an imageable
 * one. Bounds are computeBounds()'s.
 **/
bool readComputed(const SceneStage& stage,
                  const std::string& primPath,
                  double frame,
                  double framesPerSecond,
                  SceneComputedValue which,
                  ScenePrimAttribute* attribute);

// Whether computeBounds() can find geometry for the prim at primPath, without computing anything.
bool mayHaveBounds(const SceneStage& stage,
                   const std::string& primPath);

/**
 * @brief The bounds of the prim at primPath over the default and render purposes, in world space
 * and in its own space, at timeCode. Never loads a payload. A bound walks every prim below, so a
 * caller runs this on a stage no one waits for, such as a SceneQueryPool lease, rather than under
 * a viewer's lock. Polls cancelled between subtrees and returns false once it is set; leaves the
 * ranges empty for a prim that is not xformable or holds no geometry.
 **/
bool computeBounds(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& primPath,
                   double timeCode,
                   const std::function<bool()>& cancelled,
                   SceneComputedBounds* bounds);

/**
 * @brief Splits a GfMatrix4d value into translate, rotate (XYZ, in degrees) and scale, each a
 * GfVec3d. False when value holds no matrix. A singular matrix, such as one scaled to zero on an
 * axis, has no rotation to extract: rotate and scale are then left empty.
 **/
bool decomposeTransform(const PXR_NS::VtValue& value,
                        PXR_NS::VtValue* translate,
                        PXR_NS::VtValue* rotate,
                        PXR_NS::VtValue* scale);

// The stage time codes of the attribute's samples, value clips included, earliest first.
std::vector<double> getTimeSampleCodes(const SceneStage& stage,
                                       const std::string& primPath,
                                       const std::string& name);

// The samples at timeCodes, which a caller passes a slice at a time so each read stays short.
bool readTimeSamples(const SceneStage& stage,
                     const std::string& primPath,
                     const std::string& name,
                     const std::vector<double>& timeCodes,
                     double framesPerSecond,
                     std::vector<SceneTimeSample>* samples);

bool readRelationship(const SceneStage& stage,
                      const std::string& primPath,
                      const std::string& name,
                      ScenePrimRelationship* relationship);

bool readMetadata(const SceneStage& stage,
                  const std::string& primPath,
                  ScenePrimMetadata* metadata);

bool readPropertyMetadata(const SceneStage& stage,
                          const std::string& primPath,
                          const std::string& name,
                          ScenePrimMetadata* metadata);

bool getPrimComposition(const SceneStage& stage,
                        const std::string& primPath,
                        ScenePrimComposition* composition);

/**
 * @brief The stage's layer stack as rows of a tree, strongest first: the session layer, then the
 * root layer, each followed by the sublayers nested under it, as composition used them (muted
 * layers left out). A layer holding a spec for the prim at primPath is marked; primPath may be
 * empty.
 **/
void getStageLayerStackRows(const PXR_NS::UsdStageRefPtr& stage,
                            const std::string& primPath,
                            std::vector<SceneLayerStackRow>* rows);

void getStageLayerStackRows(const SceneStage& stage,
                            const std::string& primPath,
                            std::vector<SceneLayerStackRow>* rows);

/**
 * @brief The layers each arc of the prim at primPath brings in, strongest first: per arc a header
 * row and then that arc's layer stack, an arc whose layer stack an earlier one already listed left
 * out. An instance proxy's arcs are its prototype's. Runs one composition query, which a caller
 * should not repeat per arc.
 **/
void getArcLayerStackRows(const PXR_NS::UsdStageRefPtr& stage,
                          const std::string& primPath,
                          std::vector<SceneLayerStackRow>* rows);

void getArcLayerStackRows(const SceneStage& stage,
                          const std::string& primPath,
                          std::vector<SceneLayerStackRow>* rows);

bool getPrimOpinions(const SceneStage& stage,
                     const std::string& primPath,
                     std::vector<SceneOpinion>* opinions);

std::vector<SceneOpinion> getPropertyOpinions(const SceneStage& stage,
                                              const std::string& primPath,
                                              const std::string& name,
                                              double frame,
                                              double framesPerSecond);

// beginPrimDefinition(), with the names of the properties to flatten into it. Null if no such prim.
PXR_NS::UsdStageRefPtr beginPrimDefinition(const SceneStage& stage,
                                           const std::string& primPath,
                                           std::vector<std::string>* propertyNames);

void flattenPropertyInto(const PXR_NS::UsdStageRefPtr& definition,
                         const SceneStage& stage,
                         const std::string& primPath,
                         const std::string& name);

/**
 * @brief The element data of the prim at primPath, at frame as readAttribute() reads it. Runs a
 * ScenePrimElementsRead through readStage, one step per call, so the stage lock is held for one
 * attribute's Get at a time. Stops as Cancelled when readStage refuses a step or once *cancelled is
 * set. A prim in a payload that is not loaded reads as NotLoaded and is never loaded.
 **/
ScenePrimElements readPrimElements(const ScenePrimElementsStageReader& readStage,
                                   const std::string& primPath,
                                   double frame,
                                   double framesPerSecond,
                                   const std::atomic<bool>* cancelled = nullptr);

// One address per layer, to tell whether two reads got the same layers.
std::vector<const void*> getLayerIdentities(const std::vector<PXR_NS::SdfLayerRefPtr>& layers);

// Whether prim is a light: it has UsdLuxLightAPI, which mesh lights take through MeshLightAPI.
bool isLight(const PXR_NS::UsdPrim& prim);

// The entries of a node's model kind menu, in the order kindChoices() lists them.
enum KindChoiceEnum {
    eKindChoiceNone = 0,
    eKindChoiceAssembly,
    eKindChoiceGroup,
    eKindChoiceComponent,
    eKindChoiceSubcomponent
};

// The model kind menu entries, by KindChoiceEnum: None, then the kinds from the top of the model hierarchy down.
std::vector<ChoiceOption> kindChoices();

// The kind KindChoiceEnum choice stands for; empty for None or a value out of range.
PXR_NS::TfToken kindChoiceToken(int choice);

// The entries of a node's parent prim type menu, in the order parentTypeChoices() lists them.
enum ParentTypeChoiceEnum {
    eParentTypeChoiceXform = 0,
    eParentTypeChoiceScope,
    eParentTypeChoiceNone
};

std::vector<ChoiceOption> parentTypeChoices();

// The schema type name ParentTypeChoiceEnum choice stands for; empty for None, a typeless prim.
std::string parentTypeName(int choice);

// A parent prim a node authors, and how.
struct AuthoredParent {
    PXR_NS::SdfPath path;
    PXR_NS::SdfSpecifier specifier = PXR_NS::SdfSpecifierDef;
    std::string typeName;
    PXR_NS::TfToken kind;
};

// Authors each of parents into layer, in order. False with *error set when USD cannot author one.
bool authorParents(const PXR_NS::SdfLayerRefPtr& layer,
                   const std::vector<AuthoredParent>& parents,
                   std::string* error);
} // namespace SceneOps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneOps_h

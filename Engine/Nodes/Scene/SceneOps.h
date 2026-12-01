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

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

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
    // Set by an author whose layer leaves values for the stage that renders it to resolve
    // (SceneProjectionCameras). Null where a layer cannot.
    bool* deferredProjections = nullptr;
    // What layer composes from outside the stack, such as the stack layer of another input it
    // references (createStackLayer()): the author sets it, and the layer's entry holds it.
    std::shared_ptr<const SceneLayerDependencies>* dependencies = nullptr;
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
    // Optional: authors the destination's own opinions, such as its transform, into a layer of its
    // own, memoized on overridesKey. It may only author "over" specs, so an edit of it changes
    // properties without resyncing the grafted subtree. Handed no upstream: the key cannot see it.
    SceneLayerMemo::AuthorFunc authorOverrides;
    SceneLayerMemo::Key overridesKey;
    // Names the authored layers, for debugging.
    std::string layerTag;
    // The node grafting, which every entry of the result records as its author.
    NodePtr author;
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
 * root prim its input grafts, so no grafted path stands for it. The grafted property is authored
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
 * @brief findLayerLinks() over layer's layer stack: layer and every layer it sublayers,
 * recursively, each once.
 **/
SceneLinkIndex findLayerStackLinks(const PXR_NS::SdfLayerRefPtr& layer);

/**
 * @brief The union of the link indexes of payload's layers.
 **/
SceneLinkIndex getLinks(const ScenePayload& payload);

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
 * @brief payload's stack with every entry flagged as context (SceneLayerEntry::context): the same
 * layers, composing the same stage with the same metadata, under another stack hash, and no
 * region left open.
 **/
ScenePayload markContext(const ScenePayload& payload);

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
 * @brief Opens a stage on root with no session layer and every payload loaded. Every stage Natron
 * composes is opened here, so getStageOpenCount() counts them all.
 **/
PXR_NS::UsdStageRefPtr openStage(const PXR_NS::SdfLayerRefPtr& root);

/**
 * @brief How many stages openStage() has opened in this process.
 **/
U64 getStageOpenCount();

/**
 * @brief Composes payload into a new stage: an anonymous root layer carrying the payload's
 * metadata and sublayering its layers, strongest first. Each call opens a new stage, so it is
 * for one-off uses (tests, writing a file); consumers that follow a changing stack keep a
 * SceneStage, and nodes reading their upstream borrow one from SceneQueryPool.
 **/
PXR_NS::UsdStageRefPtr compose(const ScenePayload& payload);

/**
 * @brief The file layers layer composes: layer itself when it is backed by a file, then every
 * layer its sublayers, references and payloads name, recursively, each once. Asset paths resolve
 * relative to the layer naming them. Files that cannot be opened are skipped, without posting
 * errors to the caller's TfErrorMark, and their anchored asset paths are appended to
 * *missingPaths when it is given, each once. Opens the layers not yet open, and the returned
 * references keep them open.
 **/
std::vector<PXR_NS::SdfLayerRefPtr> getFileLayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                                                        std::vector<std::string>* missingPaths = nullptr);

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
 * //*Light*), predicates in braces ({isa:Mesh}), and the set operators: whitespace or + for union,
 * & for intersection, - for difference, ~ for complement, with parentheses. Blank text is the empty
 * expression, which selects nothing. Returns false with *errorMessage naming the failure when
 * text does not parse, holds a relative path, or references a collection (%name), which a node's
 * selector has nothing to resolve against.
 **/
bool parsePrimExpression(const std::string& text,
                         PXR_NS::SdfPathExpression* expression,
                         std::string* errorMessage);

/**
 * @brief The prims of stage that expression (parsePrimExpression()) selects, in depth-first stage
 * order. Only active, loaded, defined, non-abstract prims are visited, so a prim under an inactive one
 * never matches. Returns false with *errorMessage set, and *paths empty, when expression does not
 * parse; blank text selects nothing. With traverseInstanceProxies, prims inside native instances
 * are visited and can match too.
 **/
bool selectPrims(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& expression,
                 std::vector<PXR_NS::SdfPath>* paths,
                 std::string* errorMessage,
                 bool traverseInstanceProxies = false);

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

// The node recorded as layer's author, or null.
NodePtr getLayerOwner(const PXR_NS::SdfLayerHandle& layer);

/**
 * @brief The node whose layer holds the opinion attribute resolves to at time: the strongest spec
 * with a default value, time samples or a spline. Null when no recorded layer holds it, a file
 * read in by a node or a schema fallback; *layerIdentifier is then that spec's layer, or empty
 * for a fallback.
 **/
NodePtr authoringNodeOf(const PXR_NS::UsdAttribute& attribute,
                        PXR_NS::UsdTimeCode time,
                        std::string* layerIdentifier);
} // namespace SceneOps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneOps_h

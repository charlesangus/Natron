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

#ifndef Engine_Nodes_Scene_SceneNodeAuthoring_h
#define Engine_Nodes_Scene_SceneNodeAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#define kLiveTextureConsumerKey "natronLiveTextureConsumer"
#define kLiveTextureInputKey "natronLiveTextureInput"

NATRON_NAMESPACE_ENTER

class ContentHasher;

/**
 * @brief What a USDProject3D projection in Geometry space asks of the prims bound to it:
 * see SceneNodeAuthoring::readGeometryProjection().
 **/
struct SceneGeometryProjection {
    // The constant matrix primvar its shader reads each prim's placement from. Empty when the
    // material is not such a projection.
    std::string framePrimvar;
    // The vertex primvar its shader projects from, for prims whose points move. Empty unless it
    // holds its camera.
    std::string referencePrimvar;
    // Whether it holds its camera, and at which project frame.
    bool held = false;
    double holdFrame = 0.;
};

/**
 * @brief A prim's points as a held projection takes them: see SceneNodeAuthoring::readReferencePoints().
 **/
struct SceneReferencePoints {
    enum StatusEnum {
        // Its points neither move nor are skinned: the frame primvar places it.
        eStatusStill,
        // points holds its world-space points at the hold.
        eStatusRead,
        // Its points cannot apply over the frame range, so it stays rigid.
        eStatusTopologyChanges,
        eStatusCannotSkin
    };

    StatusEnum status = eStatusStill;
    PXR_NS::VtVec3fArray points;
};

/**
 * @brief What SceneNodeAuthoring::readReferencePoints() shares across the prims of one stage. The
 * time codes are the hold's and the project frame range's.
 **/
struct SceneReferenceContext {
    double holdTime = 0.;
    double firstTime = 0.;
    double lastTime = 0.;
    PXR_NS::UsdSkelCache skinning;
    // Populating walks the whole skeleton root, so it must not repeat for each prim under one.
    PXR_NS::SdfPathSet populatedRoots;
};

/**
 * @brief What a geometry node's Material input adds to its scene: see
 * SceneNodeAuthoring::graftMaterialInput().
 **/
struct SceneMaterialGraft {
    // The input's root prims grafted under the geometry prim, for the geometry node to stack its
    // own layer on. Empty when the input is.
    ScenePayload payload;
    // Where the input's first material landed, which the geometry binds itself to. Empty when the
    // input holds no material.
    std::string materialPath;
    // That material's placement, for the geometry to author on itself (authorProjectionFrame()).
    SceneGeometryProjection projection;
    // A hash of what the geometry's layer reads of payload: its metadata, materialPath and the
    // projection's fields. A
    // geometry node keys its layer on it (SceneLayerMemo::Key::eUpstreamReadFacts).
    U64 factsDigest = 0;
    std::vector<SceneUnmappedLink> unmappedLinks;
};

/**
 * @brief What a light's Filter inputs add to its scene: see
 * SceneNodeAuthoring::graftLightFilterInputs().
 **/
struct SceneLightFilterGraft {
    // The inputs' light filters grafted under the light prim, for the light to stack its own
    // layer on. Empty when no input holds a light filter.
    ScenePayload payload;
    // Where each input's UsdLuxLightFilter prims landed: inputs in order, each depth first, a
    // filter nested in another one where that one landed.
    std::vector<std::string> filterPaths;
    // The connected inputs that hold no light filter and were left out, by input index.
    std::vector<std::size_t> leftOutInputs;
    // A hash of what the light's layer reads of payload: its metadata and filterPaths. A light
    // keys its layer on it (SceneLayerMemo::Key::eUpstreamReadFacts).
    U64 factsDigest = 0;
};

/**
 * @brief What the scene nodes that author prims from knobs share: a stage to author their layer
 * through with the Usd API, and the time policy for knob values. A knob that is not animated
 * authors the attribute's default; an animated one (keyframes or an expression in any dimension)
 * authors a time sample at every frame of the project range, at the timecode of the same instant.
 **/
namespace SceneNodeAuthoring {
/**
 * @brief The time codes per second of the node's layer: the upstream stage's, so the layer's
 * samples need no rate conversion, or the project frame rate for a node with no scene input, so
 * frame f is timecode f.
 **/
double getTimeCodesPerSecond(const SceneLayerEdit& edit);

/**
 * @brief The project's meters per unit, which the node's layer authors.
 **/
double getMetersPerUnit(const SceneLayerEdit& edit);

/**
 * @brief Appends to h what getTimeCodesPerSecond() and openLayerStage() read of upstream: whether there is one, and its stage metadata. A node that keys its layer on the
 * upstream facts it reads (SceneLayerMemo::Key::eUpstreamReadFacts) hashes these with its own.
 **/
/**
 * @brief The file or frame pattern knob names, as an asset path to author: project variables
 * expanded, and anchored, a path still relative made absolute against the working directory. A
 * node's layer is anonymous, with no directory a relative asset path could resolve against; USDWrite
 * makes the paths relative to the file it writes when asked. Empty when the knob is.
 **/
std::string getAnchoredFilePath(const KnobFilePtr& knob);

/**
 * @brief path as an asset path to author in an anonymous layer: a relative path made absolute
 * against directory, any other path, URI or empty path left as it is.
 **/
std::string anchorAssetPath(const std::string& path,
                            const std::string& directory);

/**
 * @brief The live texture of layer of the image the node connected to consumer's input inputNb
 * renders: the node, its content hash and whether it varies over time, without rendering it, over
 * the project's frame range. False when nothing is connected. A node keys its layer on these (appendLiveTextureSource) and
 * authors them through recordLiveTexture().
 *
 * With udimError not null, the source's tiles are read from the connected image's
 * kNatronMetadataKeyUdimTiles metadata: a static image's at the consumer's current time held to
 * the frame range, a varying image's at every frame of the range. A varying image is a UDIM set
 * when any frame declares tiles; its frameTiles then hold each frame's, and its
 * missingTilesWarning names the frames without. With no tiles, a declaration that does not parse
 * leaves the source a single texture and sets udimError to the reason, empty otherwise. With
 * udimError null, tiles are not read and the source is always a single texture.
 *
 * An empty input whose source was deleted (recordDeletedTextureSource) has a source too, with a null
 * node and content hash 0, which no rendered image's URI has: it fails to render as any texture whose
 * node is gone does, so every renderer shows it as missing and the consumer warns, naming the node.
 **/
bool getLiveTextureSource(const EffectInstance& consumer,
                          int inputNb,
                          const std::string& layer,
                          LiveTextureSource* source,
                          std::string* udimError = nullptr);

/**
 * @brief The live texture of layer of the image sourceEffect renders itself, read as
 * getLiveTextureSource() reads the node connected to an input, for consumer: its frame range,
 * time variation, content hash and UDIM tiles. False when sourceEffect has no node.
 **/
bool getOwnLiveTextureSource(const EffectInstance& sourceEffect,
                             const EffectInstance& consumer,
                             const std::string& layer,
                             LiveTextureSource* source,
                             std::string* udimError = nullptr);

/**
 * @brief Why source, from getLiveTextureSource(), shows kLiveTextureMissingColour at time, or empty
 * when nothing says it does. A deleted source is known from the source alone, so its consumer warns
 * however its texture was last rendered, even when no render has failed since the store was emptied.
 **/
std::string getLiveTextureFailure(const LiveTextureSource& source,
                                  double time);

/**
 * @brief The knob of a node with live textures that remembers which inputs lost their source to a
 * deletion: only a deletion leaves them magenta, while an input never connected or disconnected on
 * purpose keeps the material's own colour, and the empty input looks the same in all of them. It
 * persists so a reopened project shows the same, and it is hashed so the node's layer follows it.
 **/
void createDeletedTextureSourcesKnob(KnobHolder* holder,
                                     const KnobPagePtr& page);

// For a node's EffectInstance::onInputSourceDeleted().
void recordDeletedTextureSource(const EffectInstance& consumer,
                                int inputNb,
                                const std::string& sourceName);

// For a node's EffectInstance::onInputChanged(): connecting the input replaces what it lost.
void forgetDeletedTextureSourceIfConnected(const EffectInstance& consumer,
                                           int inputNb);

// What a layer authoring source reads of it.
void appendLiveTextureSource(const LiveTextureSource& source,
                             ContentHasher* h);

/**
 * @brief Whether the image source reads is a texture paint's output, in either output mode, whose
 * colour is already multiplied by its alpha: Paint Only by the stroke coverage, Over Base by the
 * composite's alpha, which with no base is the stroke coverage too. A consumer whose shader does
 * not multiply the colour by the alpha itself sets LiveTextureSource::premultiplied from it, so
 * that the store serves the colour as rendered.
 **/
bool isPremultipliedPaintSource(const LiveTextureSource& source);

/**
 * @brief Names on the texture prim the consumer and input source comes through: one image fed to
 * several nodes gives their textures the same URI, and layers composed into one stage are copies,
 * so nothing else tells which node's texture a prim is.
 **/
bool markLiveTexture(const PXR_NS::UsdPrim& texture,
                     const LiveTextureSource& source);

// What markLiveTexture() named on texture; false when it named nothing.
bool readLiveTextureMark(const PXR_NS::UsdPrim& texture,
                         std::string* consumerName,
                         int* inputNb);

/**
 * @brief Records source as authored in edit's layer, over edit's frames, and returns it as
 * recorded: its getUri(frame) is what the layer authors at frame, and its getWindow(frame) where
 * that texture lies over the image, found without rendering. A varying UDIM source's
 * getTiles(frame) is the set its image declares at frame, which can differ between frames.
 **/
LiveTextureSource recordLiveTexture(const SceneLayerEdit& edit,
                                    const LiveTextureSource& source);

/**
 * @brief What a consumer of source says of its live texture at time, on every evaluation: the
 * store's reason it could not be rendered, a UDIM set's failed tiles showing magenta, the tiles
 * above what USD reads and the frames without tiles. time is held to the source's frames, as its
 * URIs are. A consumer's LiveTextureStore::prepare() warns once, and an
 * evaluation clears its messages, so the consumer repeats these.
 **/
std::vector<std::string> getLiveTextureWarnings(const LiveTextureSource& source,
                                                double time);

// True when the window of recorded changes over the frames it was recorded for.
bool liveTextureWindowVaries(const LiveTextureSource& recorded);

/**
 * @brief Connects the texture coordinates st of a texture showing recorded to coordinates, through
 * a UsdTransform2d defined at transformPath that takes 0 to 1 over the image's format to the
 * texture's whole window, time-sampled when the window changes over edit's frames. Coordinates
 * outside 0 to 1 then read the overscan, and the texture's wrap mode applies beyond it.
 **/
bool connectLiveTextureCoordinates(const PXR_NS::UsdStageRefPtr& stage,
                                   const SceneLayerEdit& edit,
                                   const PXR_NS::SdfPath& transformPath,
                                   const LiveTextureSource& recorded,
                                   const PXR_NS::UsdShadeOutput& coordinates,
                                   const PXR_NS::UsdShadeInput& st);

/**
 * @brief Connects the opacity of the UsdPreviewSurface surface to the alpha of the UsdUVTexture
 * texture, in the "presence" opacity mode: the whole shaded colour, emission and specular included,
 * is scaled by the alpha, as a premultiplied image composited over what is behind it. Storm then
 * draws the surface in its translucent pass.
 **/
bool connectOpacityToAlpha(PXR_NS::UsdShadeShader surface,
                           PXR_NS::UsdShadeShader texture);

/**
 * @brief Authors the inputs of the UsdPreviewSurface surface that leave only its emission showing,
 * and creates its emissiveColor input for the caller to feed.
 **/
bool authorUnlitSurfaceInputs(PXR_NS::UsdShadeShader surface,
                              PXR_NS::UsdShadeInput* emissive);

void appendUpstreamMetadata(const ScenePayload& upstream,
                            ContentHasher* h);

/**
 * @brief Authors edit.layer's stage metadata: its time codes per second, and the project's upAxis
 * and metersPerUnit from edit.
 **/
void authorLayerMetadata(const SceneLayerEdit& edit);

/**
 * @brief Authors edit.layer's stage metadata as authorLayerMetadata() does, then every field
 * settings holds over it. The up axis and metres per unit settings does not hold stay upstream's,
 * and the project's only on an empty upstream. The save path and the colour fields are not
 * authored: they concern the files a write makes. The fields authored from settings are recorded in
 * edit.explicitMetadata, so the layers of the nodes downstream do not override them.
 **/
void authorExplicitLayerMetadata(const SceneLayerEdit& edit,
                                 const SceneLayerRegionSettings& settings);

/**
 * @brief authorLayerMetadata(), then opens a stage on edit.layer alone, so the node can author
 * through the Usd schema API with edit.layer as the edit target.
 **/
PXR_NS::UsdStageRefPtr openLayerStage(const SceneLayerEdit& edit,
                                      std::string* errorMessage);

/**
 * @brief The absolute prim path the knob names. Returns false with *errorMessage set if it is
 * not one.
 **/
bool getPrimPath(const KnobStringPtr& knob,
                 PXR_NS::SdfPath* path,
                 std::string* errorMessage);

// getPrimPath() with the knob read at time and view.
bool getPrimPath(const KnobStringPtr& knob,
                 double time,
                 ViewIdx view,
                 PXR_NS::SdfPath* path,
                 std::string* errorMessage);

/**
 * @brief The prims expression names, for a relationship's targets. A union of plain paths is taken as
 * given, since the targets usually come from nodes merged downstream; any other pattern is matched
 * against stage, the node's own, and sets *matchedOnStage. Blank names nothing. Returns false with
 * *errorMessage set when expression does not parse.
 **/
bool resolveRelationshipTargets(const PXR_NS::UsdStageRefPtr& stage,
                                const std::string& expression,
                                std::vector<PXR_NS::SdfPath>* targets,
                                bool* matchedOnStage,
                                std::string* errorMessage);

// Whether any dimension of knob has keyframes or an expression.
bool isAnimated(const KnobIPtr& knob);

// The frames animated knobs are sampled at: every whole frame of the project range.
std::vector<double> getSampleFrames(const SceneLayerEdit& edit);

// The timecode of the node's layer at frame.
PXR_NS::UsdTimeCode frameToTimeCode(const SceneLayerEdit& edit,
                                    double frame);

/**
 * @brief Authors attribute from valueAt(frame): its default when animated is false, else a
 * time sample at every frame of getSampleFrames().
 **/
template <typename VALUE_AT>
bool
authorValue(const PXR_NS::UsdAttribute& attribute,
            const SceneLayerEdit& edit,
            bool animated,
            const VALUE_AT& valueAt)
{
    if (!attribute) {
        return false;
    }
    if (!animated) {
        return attribute.Set(valueAt(edit.firstFrame));
    }
    const std::vector<double> frames = getSampleFrames(edit);
    for (double frame : frames) {
        if (!attribute.Set(valueAt(frame), frameToTimeCode(edit, frame))) {
            return false;
        }
    }

    return true;
}

/**
 * @brief For a geometry node's optional Material input: grafts every root prim of material under
 * the geometry prim at primPath through SceneOps::reparentRoots, memoized in memo, so the material
 * lives and moves with the geometry and each geometry node holds its own copy. The graft defines
 * primPath and its missing ancestors typeless: the geometry's own layer, stacked on
 * graft->payload, gives them their types and binds the prim with authorMaterialBinding().
 * graft->materialPath is the grafted path of material's first UsdShadeMaterial, depth first.
 * materialContext is the context material was evaluated on (getMaterialInputContext()).
 * Every graft entry records author as its author. Returns false with *errorMessage set when
 * primPath is not an absolute prim path, a root of material is at primPath itself, or authoring
 * fails.
 **/
bool graftMaterialInput(const ScenePayload& material,
                        const SceneEvaluationContext& materialContext,
                        const std::string& primPath,
                        const std::string& layerTag,
                        const NodePtr& author,
                        SceneGraftMemo* memo,
                        SceneMaterialGraft* graft,
                        std::string* errorMessage);

/**
 * @brief The context the material input of graftMaterialInput() is evaluated on, for an output
 * evaluated on ctx, and the reach that input gathers as output paths, for the geometry at primPath.
 **/
SceneEvaluationContext getMaterialInputContext(const SceneEvaluationContext& ctx,
                                               const std::string& primPath);
void mapMaterialInputReach(SceneGraftMemo* memo,
                           const std::string& primPath,
                           const std::vector<std::string>& in,
                           std::vector<std::string>* out);

/**
 * @brief For a light's Filter inputs: grafts each UsdLuxLightFilter prim of the inputs, and
 * nothing else of them, as a child of the light prim at primPath keeping its name, through
 * SceneOps::graftPrims, memoized in memo, so each filter lives and moves with the light and each
 * light holds its own copy. A filter nested in another one comes with it. A name an earlier
 * filter took gets the first free "_<n>" suffix. A relationship target or connection of a filter
 * under another filter grafted from the same input moves to where that one landed; any other one
 * leaving the filter (its filterLink includes and excludes, a projector) is authored as the input
 * names it. A filter an earlier input holds at the same path on the same stack, one node
 * connected to two inputs say, is neither grafted nor listed again. An input holding no light
 * filter is listed in graft->leftOutInputs; an empty input is skipped without being listed. graft->filterPaths
 * are the grafted paths of the light filters found, as the light's light:filters relationship
 * lists them. inputContexts are the contexts the inputs were evaluated on
 * (getLightFilterInputContext()), index for index with inputs. Every graft entry records author as
 * its author. Returns false with *errorMessage set when primPath is not an absolute prim path, or
 * an input cannot be composed or authoring fails.
 **/
bool graftLightFilterInputs(const std::vector<ScenePayload>& inputs,
                            const std::vector<SceneEvaluationContext>& inputContexts,
                            const std::string& primPath,
                            const std::string& layerTag,
                            const NodePtr& author,
                            SceneGraftMemo* memo,
                            SceneLightFilterGraft* graft,
                            std::string* errorMessage);

/**
 * @brief The context Filter input inputIndex of graftLightFilterInputs() is evaluated on, for an
 * output evaluated on ctx, and the reach it gathers as output paths, for the light at primPath,
 * both following where the last graft of memo put that input's filters.
 **/
SceneEvaluationContext getLightFilterInputContext(SceneGraftMemo* memo,
                                                  std::size_t inputIndex,
                                                  const SceneEvaluationContext& ctx,
                                                  const std::string& primPath);
void mapLightFilterInputReach(SceneGraftMemo* memo,
                              std::size_t inputIndex,
                              const std::string& primPath,
                              const std::vector<std::string>& in,
                              std::vector<std::string>* out);

/**
 * @brief Whether shader is a USDProject3D projection: its glslfx source is the projection shader.
 **/
bool isProjectionShader(const PXR_NS::UsdShadeShader& shader);

/**
 * @brief Reads material as a USDProject3D projection in Geometry space. Returns false, leaving
 * *projection empty, for any other material.
 **/
bool readGeometryProjection(const PXR_NS::UsdPrim& material,
                            SceneGeometryProjection* projection);

/**
 * @brief Authors projection's frame primvar on prim, its local to world transform as the node
 * places it, frameAt(frame) at a project frame: once at the projection's hold frame when it holds
 * its camera, else as a default or, when animated, at every frame of getSampleFrames(), with
 * the columns Cycles reads (SceneProjectionCameras::frameColumnPrimvar()) and the parts MoonRay
 * reads (SceneProjectionCameras::moonRayFramePrimvar()) beside it. Does nothing when projection
 * is empty.
 **/
bool authorProjectionFrame(const PXR_NS::UsdPrim& prim,
                           const SceneLayerEdit& edit,
                           const SceneGeometryProjection& projection,
                           bool animated,
                           const std::function<PXR_NS::GfMatrix4d(double)>& frameAt);

/**
 * @brief Reads prim's points as a projection held at context.holdTime takes them: its world-space
 * points there, skinned when it is bound to a skeleton. xforms is a cache at the hold. A prim whose
 * points neither move nor are skinned, or that is no UsdGeomPointBased, reads as still.
 **/
SceneReferencePoints readReferencePoints(const PXR_NS::UsdPrim& prim,
                                         SceneReferenceContext* context,
                                         PXR_NS::UsdGeomXformCache* xforms);

/**
 * @brief Authors points on prim as projection's reference primvar.
 **/
bool authorReferencePoints(const PXR_NS::UsdPrim& prim,
                           const SceneGeometryProjection& projection,
                           const PXR_NS::VtVec3fArray& points);

/**
 * @brief Binds prim to the material at materialPath (material:binding, with
 * UsdShadeMaterialBindingAPI applied). Does nothing when materialPath is empty. A purpose of
 * full or preview binds material:binding:<purpose>; an empty or allPurpose one binds
 * material:binding. A non-empty strength (UsdShadeTokens->strongerThanDescendants or
 * weakerThanDescendants) is authored as the binding's bindMaterialAs.
 **/
bool authorMaterialBinding(const PXR_NS::UsdPrim& prim,
                           const std::string& materialPath,
                           std::string* errorMessage,
                           const PXR_NS::TfToken& purpose = PXR_NS::TfToken(),
                           const PXR_NS::TfToken& strength = PXR_NS::TfToken());

/**
 * @brief For a node assigning one shared material: grafts every root prim of material under the
 * scope root /<scope> (typed Scope) through SceneOps::reparentRoots, memoized in memo, a root named
 * like the scope passed through rather than nested. graft->materialPath is the grafted path of
 * material's first UsdShadeMaterial, depth first. materialContext is the context material was
 * evaluated on (getSharedMaterialContext()). Returns false with *errorMessage set when scope is
 * empty or authoring fails.
 **/
bool graftSharedMaterial(const ScenePayload& material,
                         const SceneEvaluationContext& materialContext,
                         const std::string& scope,
                         const std::string& layerTag,
                         const NodePtr& author,
                         SceneGraftMemo* memo,
                         SceneMaterialGraft* graft,
                         std::string* errorMessage);

/**
 * @brief The context the material input of graftSharedMaterial() is evaluated on, for an output
 * evaluated on ctx, and the reach that input gathers as output paths, for scope.
 **/
SceneEvaluationContext getSharedMaterialContext(const SceneEvaluationContext& ctx,
                                                const std::string& scope);
void mapSharedMaterialReach(SceneGraftMemo* memo,
                            const std::string& scope,
                            const std::vector<std::string>& in,
                            std::vector<std::string>* out);

/**
 * @brief Sets *mapped to the context target evaluates on when consumer evaluates on ctx: ctx is
 * mapped through each node between them by getSceneInputContext(), and the sets of several routes
 * are united. Its id is the one target's evaluation on the first route stores its result under.
 * *ownSet, when given, is set to whether the united set differs from that route's, in which case
 * an evaluation on it needs an id of its own. False, leaving *mapped alone, when no scene input
 * chain leads from consumer to target.
 **/
bool mapContextDownToNode(const EffectInstance* consumer,
                          const EffectInstance* target,
                          const SceneEvaluationContext& ctx,
                          double time,
                          ViewIdx view,
                          SceneEvaluationContext* mapped,
                          bool* ownSet = nullptr);

/**
 * @brief The context of the viewer showing effect, for work on effect's scene done outside an
 * evaluation, mapped down to effect's own paths: of the viewers whose scene input reaches effect,
 * the most recently active, else the first. *viewerContext, when given, is set to that viewer's
 * own context, unmapped, and *ownSet to mapContextDownToNode()'s. False, leaving them alone, when
 * no viewer's scene input reaches effect. Main thread.
 **/
bool getShowingViewerContext(EffectInstance* effect,
                             SceneEvaluationContext* context,
                             SceneEvaluationContext* viewerContext = nullptr,
                             bool* ownSet = nullptr);

/**
 * @brief Evaluates input at time on context into *scene for a menu refresh running as job, and
 * borrows its stage into *lease with context's load set. False when job is cancelled, input is
 * gone or the scene is empty or does not compose. Off the main thread, the reference to input
 * it takes is released on the main thread (releaseOnMainThread()).
 **/
bool borrowMenuScene(const EffectInstanceWPtr& input,
                     double time,
                     const SceneEvaluationContext& context,
                     const SceneMenuJob& job,
                     ScenePayload* scene,
                     SceneQueryPool::Lease* lease);

/**
 * @brief Releases *effect, on the main thread when called off it: a worker that dropped an
 * effect's last reference would destroy its node there.
 **/
void releaseOnMainThread(std::shared_ptr<const EffectInstance>* effect);

// Holds an effect for a scope that may end on a worker, and releases it with releaseOnMainThread().
class EffectReleasedOnMainThread {
public:
    explicit EffectReleasedOnMainThread(EffectInstancePtr effect)
        : _effect(std::move(effect))
    {
    }

    ~EffectReleasedOnMainThread()
    {
        std::shared_ptr<const EffectInstance> effect = std::move(_effect);
        releaseOnMainThread(&effect);
    }

    EffectReleasedOnMainThread(const EffectReleasedOnMainThread&) = delete;
    EffectReleasedOnMainThread& operator=(const EffectReleasedOnMainThread&) = delete;

    const EffectInstancePtr& get() const
    {
        return _effect;
    }

private:
    EffectInstancePtr _effect;
};

/**
 * @brief How many unloaded payloads a menu listing what the whole of stage holds did not search:
 * 0 when context loads everything.
 **/
std::size_t countMenuUnsearched(const PXR_NS::UsdStageRefPtr& stage,
                                const SceneEvaluationContext& context);

/**
 * @brief The context a camera input that is read but not composed into the output is evaluated
 * on: only the payloads on the way to cameraPath, whatever ctx loads, so that no load of the
 * output reaches it. ctx itself when cameraPath is not an absolute prim path, as when the first
 * camera of the input is looked for.
 **/
SceneEvaluationContext getCameraInputContext(const SceneEvaluationContext& ctx,
                                             const std::string& cameraPath);

/**
 * @brief The context a camera menu searches a camera input on: what the viewer's ctx loads,
 * so the cameras the viewer loaded are listed, and the payloads on the way to cameraPath, so
 * the chosen camera is. ctx itself when cameraPath is not an absolute prim path.
 **/
SceneEvaluationContext getCameraMenuContext(const SceneEvaluationContext& ctx,
                                            const std::string& cameraPath);

/**
 * @brief One UsdCollectionAPI collection authorCollection() writes on a prim.
 **/
struct SceneCollectionSpec {
    // The instance name, collection:<name>; a namespaced identifier such as render:shadowCasters.
    std::string name;
    // UsdTokens->explicitOnly, expandPrims or expandPrimsAndProperties; empty for expandPrims.
    PXR_NS::TfToken expansionRule;
    std::vector<PXR_NS::SdfPath> includes;
    std::vector<PXR_NS::SdfPath> excludes;
    // Off leaves whatever excludes relationship the prim already composes untouched.
    bool writeExcludes = true;
    bool includeRoot = false;
    // Off leaves includeRoot unauthored.
    bool writeIncludeRoot = true;
    // In expression mode the collection is membershipExpression alone: includes, excludes and
    // includeRoot are cleared.
    bool expressionMode = false;
    std::string membershipExpression;
    // Outside expression mode, blocks a membershipExpression the prim composes, which USD would
    // otherwise use whenever the relationships and includeRoot leave the rule map empty.
    bool blockExpression = false;
    // Authors the mode, relationship or expression as expressionMode says: see
    // overrideCollectionMode().
    bool writeMode = false;
};

/**
 * @brief Sets spec->writeMode to whether collection:<spec->name> on prim, a prim of the scene the
 * collection is authored over, has a mode under which USD would ignore what spec authors. Without
 * one USD infers the mode from what else is authored: the expression counts only when the
 * relationships and includeRoot give no rule. Call it once spec's name and expressionMode are set.
 * prim may be invalid.
 **/
void overrideCollectionMode(const PXR_NS::UsdPrim& prim,
                            SceneCollectionSpec* spec);

/**
 * @brief Applies UsdCollectionAPI collection:<spec.name> on prim and authors its membership
 * there, replacing what a weaker layer gives it: the expansion rule, includes, excludes and
 * includeRoot, or in expression mode the membershipExpression with includes and excludes set to
 * no target and includeRoot off. A mode from a weaker layer stays unless spec.writeMode is set.
 * Returns false with *errorMessage set, and nothing authored, when
 * the name is not a valid namespaced identifier or the expression does not parse (USD's message);
 * false with *errorMessage set when authoring fails.
 **/
bool authorCollection(const PXR_NS::UsdPrim& prim,
                      const SceneCollectionSpec& spec,
                      std::string* errorMessage);

/**
 * @brief One collection-based material binding authorCollectionBinding() writes on a root prim.
 **/
struct SceneCollectionBinding {
    // The prims the collection includes, its expansion rule expandPrims taking their descendants.
    std::vector<PXR_NS::SdfPath> includes;
    // Prims under the includes the collection leaves out, with their descendants.
    std::vector<PXR_NS::SdfPath> excludes;
    std::string materialPath;
    // Names both the collection (collection:<name>) and the binding; a single identifier.
    std::string bindingName;
    // UsdShadeTokens->allPurpose, full or preview.
    PXR_NS::TfToken purpose;
    // UsdShadeTokens->strongerThanDescendants or weakerThanDescendants.
    PXR_NS::TfToken strength;
    // The root's collection-binding properties already composed, strongest first: see
    // getCollectionBindingNames().
    std::vector<PXR_NS::TfToken> existingBindings;
};

/**
 * @brief The collection-based material binding properties of prim, in native property order,
 * which is their binding strength, strongest first, across every purpose.
 **/
std::vector<PXR_NS::TfToken> getCollectionBindingNames(const PXR_NS::UsdPrim& prim);

/**
 * @brief Binds binding.materialPath to the prims binding.includes names, on root: applies
 * UsdCollectionAPI collection:<name> including them (expandPrims) and excluding binding.excludes,
 * and UsdShadeMaterialBindingAPI,
 * authors material:binding:collection[:<purpose>]:<name> = [collection, material] with
 * bindMaterialAs = binding.strength, and writes root's propertyOrder with that binding first, then
 * binding.existingBindings, so it is the strongest collection binding on root. Returns false with
 * *errorMessage set when the binding name is not an identifier or authoring fails.
 **/
bool authorCollectionBinding(const PXR_NS::UsdPrim& root,
                             const SceneCollectionBinding& binding,
                             std::string* errorMessage);

/**
 * @brief One material binding relationship findMaterialBindings() found targeting a material.
 **/
struct SceneMaterialBindingRef {
    // material:binding[:<purpose>] or material:binding:collection[:<purpose>]:<name>, on the prim
    // that holds it.
    PXR_NS::UsdRelationship relationship;
    // The material it binds, one of the paths searched for.
    PXR_NS::SdfPath materialPath;
    // The collection a collection binding binds; empty for a direct binding.
    PXR_NS::SdfPath collectionPath;
    // UsdShadeTokens->allPurpose, full, preview or another purpose.
    PXR_NS::TfToken purpose;
    // For a binding on an instance proxy, the outermost native instance it lies in; else empty.
    PXR_NS::SdfPath instancePath;
};

// What findMaterialBindings() found.
struct SceneMaterialBindings {
    // The bindings an edit can retarget (retargetMaterialBindings()), in stage traversal order.
    std::vector<SceneMaterialBindingRef> bindings;
    // The bindings on instance proxies, which no edit can author: each names its instance.
    std::vector<SceneMaterialBindingRef> instanceBindings;
};

/**
 * @brief Every direct and collection-based material binding on stage, of every purpose
 * (UsdShadeMaterialBindingAPI::GetMaterialPurposes()), on prims of any type, that targets one of
 * oldMaterials other than newMaterial, so a binding already on the new material is left alone.
 * Walks the composed stage once, instance proxies included; a binding inside a payload the
 * stage left unloaded is not seen.
 **/
void findMaterialBindings(const PXR_NS::UsdStageRefPtr& stage,
                          const PXR_NS::SdfPathSet& oldMaterials,
                          const PXR_NS::SdfPath& newMaterial,
                          SceneMaterialBindings* found);

/**
 * @brief The path of the material bound to prim, as UsdShadeMaterialBindingAPI::ComputeBoundMaterial()
 * resolves it (a binding on an ancestor counts) for allPurpose, else for full, else for preview,
 * so a prim bound for one purpose only still names its material. Empty when none is.
 **/
std::string getBoundMaterialPath(const PXR_NS::UsdPrim& prim);

/**
 * @brief Points each of bindings (SceneMaterialBindings::bindings) at newMaterial: authors its
 * relationship's targets as an explicit list in the stage's current edit target, the material
 * target replaced and a collection binding's collection target kept in its place. The bindings'
 * bindMaterialAs is not authored, so the strength composed from weaker layers holds. Returns
 * false with *errorMessage set when newMaterial is not an absolute prim path, a binding is on an
 * instance proxy, or authoring fails.
 **/
bool retargetMaterialBindings(const std::vector<SceneMaterialBindingRef>& bindings,
                              const PXR_NS::SdfPath& newMaterial,
                              std::string* errorMessage);

/**
 * @brief Authors knobs as xformable's op stack: xformOp:translate, xformOp:rotate<order> and
 * xformOp:scale, as the prim's whole op order.
 **/
bool authorTransform(const SceneTransformKnobs& knobs,
                     const PXR_NS::UsdGeomXformable& xformable,
                     const SceneLayerEdit& edit,
                     std::string* errorMessage);

/**
 * @brief The transform that scales by scale, turns by rotate (degrees, in the rotate order) and
 * moves by translate, about pivot: in column-vector notation T(translate) T(pivot) R S
 * T(-pivot). Returned as a Gf matrix, which multiplies row vectors, so it is the transpose of
 * that product.
 **/
PXR_NS::GfMatrix4d composeTransformMatrix(const PXR_NS::GfVec3d& translate,
                                          const PXR_NS::GfVec3d& rotate,
                                          const PXR_NS::GfVec3d& scale,
                                          const PXR_NS::GfVec3d& pivot,
                                          SceneRotateOrderEnum rotateOrder);

// Whether any of knobs, or pivot, is animated.
bool isTransformAnimated(const SceneTransformKnobs& knobs,
                         const KnobDoublePtr& pivot);

/**
 * @brief composeTransformMatrix() of the knobs' values at frame, scale multiplied by uniform
 * scale, about pivot. The identity when a knob is gone.
 **/
PXR_NS::GfMatrix4d getTransformMatrixAt(const SceneTransformKnobs& knobs,
                                        const KnobDoublePtr& pivot,
                                        double frame);

// The axis (0 for X, 1 for Y, 2 for Z) rotateOrder turns about at position (0 first, 2 last).
int getRotateOrderAxis(SceneRotateOrderEnum rotateOrder, int position);

// The rotation part of composeTransformMatrix(), as a Gf (row-vector) matrix.
PXR_NS::GfMatrix4d composeRotationMatrix(const PXR_NS::GfVec3d& rotate,
                                         SceneRotateOrderEnum rotateOrder);

/**
 * @brief The rotate values (degrees, indexed by axis) that composeRotationMatrix() turns into
 * rotation in rotateOrder. rotation's upper 3x3 must be a rotation. Of the equivalent values,
 * the ones closest to hint are returned, so that a value edited a little at a time does not jump.
 **/
PXR_NS::GfVec3d decomposeRotationMatrix(const PXR_NS::GfMatrix4d& rotation,
                                        SceneRotateOrderEnum rotateOrder,
                                        const PXR_NS::GfVec3d& hint);

// What matchPattern() found.
struct PatternMatches {
    std::vector<PXR_NS::SdfPath> paths;
    /**
     * In an evaluation that leaves payloads unloaded, when nothing matched: how many unloaded
     * payloads lie where the pattern could match and were not searched.
     **/
    std::size_t unsearched = 0;
    // What resolving the pattern's collection references warned about, such as a missing collection.
    std::vector<std::string> warnings;
};

// Whether a prim the pattern selects is one the node acts on.
typedef std::function<bool(const PXR_NS::UsdPrim& prim)> PatternFilter;

/**
 * @brief The prims pattern selects on upstream composed with context's load set that filter (if
 * set) keeps, in SceneOps::selectPrims() order. A union of plain prim paths in an evaluation that leaves payloads unloaded
 * is not searched for: a path matches when its prim exists, or when the prim above it that
 * exists is an unloaded payload and there is no filter, so a render loading that payload
 * finds the node's edit on it. filterKey stands for what filter keeps, so cache, which
 * remembers the matches per context, can tell when they still hold: for the same upstream,
 * pattern and filterKey, and a load set equal to the remembered one or changed only where the
 * pattern cannot reach, they are taken without a query. A stage is borrowed into *lease, with
 * context's load set, when there is none yet and one is needed; a caller reading the stage
 * afterwards borrows it the same way when *lease is still empty. The pattern's reach goes to
 * context's reach, when set. With traverseInstanceProxies, prims inside native instances are
 * searched and can match too (SceneOps::selectPrims()). A non-zero structureDigest
 * (SceneOps::getStructureDigest() of upstream) lets matches found on another stack with the same
 * digest hold too; only for a filter that reads nothing the digest leaves out, and never for a
 * pattern with a collection reference, since the digest leaves collections out. Returns false with
 * *errorMessage set when pattern does not parse or the stage does not compose.
 **/
bool matchPattern(PrimPatternCache* cache,
                  const ScenePayload& upstream,
                  const std::string& pattern,
                  const SceneEvaluationContext& context,
                  U64 filterKey,
                  const PatternFilter& filter,
                  SceneQueryPool::Lease* lease,
                  PatternMatches* matches,
                  std::string* errorMessage,
                  bool traverseInstanceProxies = false,
                  U64 structureDigest = 0);

/**
 * @brief The warning a node gives when pattern matches nothing, saying how many unloaded
 * branches were not searched when there are some. consequence finishes the sentence, such as
 * "the scene is passed through unchanged"; the matches' warnings follow, one a line.
 **/
std::string describeNoMatch(const std::string& pattern,
                            const PatternMatches& matches,
                            const std::string& consequence);

/**
 * @brief The matches' warnings, one a line, such as a missing or circular collection reference.
 * A node shows them even when the rest of its pattern matches, where describeNoMatch() is not
 * called. Empty when there are none.
 **/
std::string describeReferenceWarnings(const PatternMatches& matches);

/**
 * @brief The op name to author on prim: base, or base_2, base_3, ... if prim has an attribute of
 * that name already.
 **/
std::string getFreeOpName(const PXR_NS::UsdPrim& prim,
                          const std::string& base);

/**
 * @brief The materials a shared-material graft (graftSharedMaterial()) moved under /<scope> that
 * pattern names by the path they had in their own node: for each plain path of a pattern that is
 * a union of plain paths, the material at /<scope><path>, or when there is none, the materials
 * under /<scope> named like the path's last element. Empty when pattern is anything else, when
 * scope is empty or names no prim, or when stage is null.
 **/
std::vector<PXR_NS::SdfPath> findGraftedMaterials(const PXR_NS::UsdStageRefPtr& stage,
                                                  const std::string& pattern,
                                                  const std::string& scope);

/**
 * @brief A sentence naming grafted (findGraftedMaterials()) as what the user may have meant,
 * starting with a space so it can follow another warning; empty when grafted is.
 **/
std::string describeGraftedMaterials(const std::vector<PXR_NS::SdfPath>& grafted,
                                     const std::string& scope);

/**
 * @brief describeNoMatch() for a node whose pattern selects materials, followed by
 * describeGraftedMaterials() of the materials on upstream that pattern names by their path before
 * a graft into effect's project materials scope. Borrows the stage into *lease, with context's
 * load set, when that is needed and *lease is still empty.
 **/
std::string describeNoMaterialMatch(const EffectInstance* effect,
                                    const ScenePayload& upstream,
                                    const SceneEvaluationContext& context,
                                    SceneQueryPool::Lease* lease,
                                    const std::string& pattern,
                                    const PatternMatches& matches,
                                    const std::string& consequence);

} // namespace SceneNodeAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneNodeAuthoring_h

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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoToUSD.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoSdfData.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {

// Time-keyed layers kept open per node: scrubbing back to a recent frame finds its layer as left.
const std::size_t kMaxTimeKeyedLayers = 8;

std::atomic<U64> nextInstanceId { 1 };

std::mutex frameGatheredHookMutex;
std::function<void(double)> frameGatheredHookStorage;

std::function<void(double)>
frameGatheredHook()
{
    std::lock_guard<std::mutex> lock(frameGatheredHookMutex);

    return frameGatheredHookStorage;
}

const char*
packedModeArgument(GeoUsdPackedModeEnum mode)
{
    switch (mode) {
    case eGeoUsdPackedNativeInstances:
        return "native";
    case eGeoUsdPackedUnpack:
        return "unpack";
    case eGeoUsdPackedCreateXforms:
        return "xforms";
    case eGeoUsdPackedPointInstancer:
    default:
        return "instancer";
    }
}

std::string
hexKey(U64 value)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)value);

    return std::string(buffer);
}

// The view a layer is keyed on, or -1 for one layer shared by every view: upstream nodes can make
// different geometry per view only when the project has several.
int
layerView(const EffectInstance& node,
          ViewIdx view)
{
    const AppInstancePtr app = node.getApp();
    const bool several = app && app->getProject() && (app->getProject()->getProjectViewsCount() > 1);

    return several ? int(view) : -1;
}

// The frame's bit pattern, so that subframes that print alike still get layers of their own.
std::string
frameKey(double frame)
{
    // -0 and 0 are one frame with two bit patterns.
    if (frame == 0.) {
        frame = 0.;
    }
    U64 bits = 0;
    static_assert(sizeof(bits) == sizeof(frame), "a frame is a 64-bit double");
    std::memcpy(&bits, &frame, sizeof(bits));

    return hexKey(bits);
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints, eGeoSelectionClassPrimitives }, eGeoSelectionClassPrimitives };

bool
isEmptyDetail(const GeoDetailConstPtr& detail)
{
    return !detail || ((detail->pointCount() == 0) && (detail->primitiveCount() == 0));
}

// USD has no time-varying prim existence, and a frame without a sample holds its neighbour's
// values: a prim some frames lack is made invisible on those frames, and shown on the others
// where its own frame authors no visibility.
bool
authorFrameVisibility(const PXR_NS::SdfLayerHandle& layer,
                      const std::vector<std::unique_ptr<const GeoUsdConvert>>& converts,
                      const std::vector<double>& timeCodes,
                      std::string* errorMessage)
{
    if (!layer || (converts.size() < 2) || (converts.size() != timeCodes.size())) {
        return true;
    }
    std::vector<std::set<PXR_NS::SdfPath>> present(converts.size());
    std::set<PXR_NS::SdfPath> all;
    for (std::size_t i = 0; i < converts.size(); ++i) {
        if (!converts[i]) {
            continue;
        }
        for (std::size_t p = 0; p < converts[i]->partitionCount(); ++p) {
            // An over edits a prim the input holds on every frame: hiding it would hide the input's.
            if (converts[i]->isPartitionOverlay(p)) {
                continue;
            }
            const PXR_NS::SdfPath& path = converts[i]->partitionPath(p);
            present[i].insert(path);
            all.insert(path);
        }
    }
    for (const PXR_NS::SdfPath& path : all) {
        bool everywhere = true;
        for (const std::set<PXR_NS::SdfPath>& frame : present) {
            if (!frame.count(path)) {
                everywhere = false;
                break;
            }
        }
        if (everywhere) {
            continue;
        }
        const PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
        if (!prim) {
            continue;
        }
        const PXR_NS::SdfPath attribute = path.AppendProperty(PXR_NS::UsdGeomTokens->visibility);
        if (!layer->GetAttributeAtPath(attribute) && !PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->visibility.GetString(), PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityVarying)) {
            *errorMessage = GeoToUSD::tr("USD could not author the visibility of %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
        for (std::size_t i = 0; i < converts.size(); ++i) {
            if (!present[i].count(path)) {
                layer->SetTimeSample(attribute, timeCodes[i], PXR_NS::VtValue(PXR_NS::UsdGeomTokens->invisible));
            } else if (!layer->QueryTimeSample(attribute, timeCodes[i])) {
                layer->SetTimeSample(attribute, timeCodes[i], PXR_NS::VtValue(PXR_NS::UsdGeomTokens->inherited));
            }
        }
    }

    return true;
} // authorFrameVisibility

// One detail and the input scene it is converted against, at one time.
struct Gathered {
    double frame = 0.;
    GeoDetailConstPtr detail;
    GeoUsdInputSceneConstPtr inputScene;
    // With Load As Reference: the Scene input's prims on the way to the prefix, which the
    // geometry is converted without.
    GeoUsdInputSceneConstPtr referenceScene;
    std::vector<std::string> missing;
};

struct NodeSettings {
    std::string group;
    std::optional<GeoSelectionClassEnum> groupType;
    GeoUsdConvertOptions options;
    bool copy = false;
    bool timeSamples = false;
    int authorTimeSamples = 0;
    bool reference = false;
    GeoToUSD::ReferenceTypeEnum referenceType = GeoToUSD::eReferenceTypeWeakerPayload;
    GeoToUSD::ReferencePrimitiveEnum referencePrimitive = GeoToUSD::eReferencePrimitiveAutomatic;
    PXR_NS::SdfPath referencePrimitivePath;
    bool makeInstanceable = false;
    PXR_NS::TfToken parentPrimitiveKind;
};

U64
inputSceneHash(const GeoUsdInputSceneConstPtr& scene)
{
    return scene ? scene->hash : 0;
}

// The paths the detail names that only an input prim gives a meaning to and that prim is missing:
// packed USD sources, and, with Define, absolute paths outside the root read from USD, which move
// under it.
std::vector<std::string>
missingSources(const GeoUsdDetailPaths& paths,
               const GeoUsdConvertOptions& options,
               const GeoUsdInputSceneConstPtr& scene)
{
    std::vector<std::string> missing;
    // Without a Scene input, sources edited in place are overridden wherever the result is composed.
    if (!scene && options.placeAtSource && (options.mode == eGeoUsdModeEditSourcePrims)) {
        return missing;
    }
    for (const PXR_NS::SdfPath& path : paths.sourcePaths) {
        if (!scene || !scene->find(path)) {
            missing.push_back(path.GetString());
        }
    }
    if (options.otherPrimitives != eGeoUsdOtherDefine) {
        return missing;
    }
    const PXR_NS::SdfPath root = (options.rootPath.IsAbsolutePath() && options.rootPath.IsPrimPath()) ? options.rootPath : PXR_NS::SdfPath("/geo");
    for (std::size_t i = 0; i < paths.paths.size(); ++i) {
        GeoUsdPlacementEnum placement = eGeoUsdPlacedAsRequested;
        geoUsdPlacedPath(paths.paths[i], root, scene.get(), paths.pathsFromUsd[i] != 0, &placement);
        if (placement == eGeoUsdPlacedSourceGone) {
            missing.push_back(paths.paths[i].GetString());
        }
    }

    return missing;
}
} // anonymous namespace

struct GeoToUSD::Implementation {
    // The detail a natrongeo key serves, shared with the provider registered for it.
    struct Slot {
        std::mutex mutex;
        GeoDetailConstPtr detail;
    };

    struct Entry {
        std::shared_ptr<Slot> slot;
        std::string identifier;
        PXR_NS::SdfLayerRefPtr layer;
        // What the open layer last converted.
        U64 detailHash = 0;
        U64 sceneHash = 0;
        bool timeKeyed = false;
        U64 lastUse = 0;
        // settingsKey() of what a time-keyed entry was served with.
        std::string settings;
    };

    const std::string instanceKey;
    std::mutex stateMutex;
    std::map<std::string, Entry> entries;
    U64 useCount = 0;
    // What the sampler samples a time-keyed key with, by settingsKey(); kept for the entries and
    // for the settings served last, whose layers a scene can hold after their entries are pruned.
    std::map<std::string, NodeSettings> sampledSettings;
    std::string lastSampledSettings;
    bool samplerSet = false;
    // Held across a refresh, never inside a ReadScope, so a reader never waits on it.
    std::mutex refreshMutex;

    Implementation()
        : instanceKey("geotousd" + std::to_string(nextInstanceId.fetch_add(1)))
    {
    }

    ~Implementation()
    {
        for (const std::pair<const std::string, Entry>& entry : entries) {
            GeoLayers::removeProvider(entry.first);
        }
        GeoLayers::removeSamplers(instanceKey);
    }

    bool readSettings(GeoToUSD* node,
                      NodeSettings* settings,
                      std::string* errorMessage) const;

    /**
     * The part of the detail at frame the group selects and the Scene input captured where the detail names prims. inputScene,
     * when given, is the Scene input's payload, evaluated by a caller already reading scenes;
     * otherwise the input is evaluated here on inputContext, under a ReadScope released on
     * return. The capture loads inputContext's payloads and those on the way to the named
     * prims. Any thread of the render cancel was built for.
     **/
    RenderRoIRetCode gather(GeoToUSD* node,
                            double frame,
                            ViewIdx view,
                            const ScenePayload* inputScene,
                            const SceneEvaluationContext& inputContext,
                            const NodeSettings& settings,
                            RenderCancellation& cancel,
                            Gathered* out,
                            std::string* errorMessage) const;

    /**
     * gather() for every frame of frames on the pool, skipping the index alreadyGathered. given,
     * when not null, is the Scene input's payload at givenTime, which frames at that time use;
     * reading tells whether the calling thread holds a ReadScope the helpers share.
     **/
    void gatherFrames(GeoToUSD* node,
                      const std::vector<double>& frames,
                      ViewIdx view,
                      const ScenePayload* given,
                      double givenTime,
                      const SceneEvaluationContext& inputContext,
                      const NodeSettings& settings,
                      bool reading,
                      RenderCancellation& cancel,
                      int alreadyGathered,
                      std::vector<Gathered>* gathered,
                      std::vector<RenderRoIRetCode>* codes,
                      std::vector<std::string>* errors) const;

    /**
     * Converts every gathered frame that has geometry, agreeing across the frames on what each
     * writes so their time samples compose. False when cancelled.
     **/
    bool convertFrames(const NodeSettings& settings,
                       const std::vector<Gathered>& gathered,
                       RenderCancellation& cancel,
                       std::vector<std::unique_ptr<const GeoUsdConvert>>* converts,
                       std::vector<PXR_NS::SdfPath>* matrixTransforms,
                       std::vector<PXR_NS::SdfPath>* partialSubsets) const;

    /**
     * An anonymous layer with node's geometry at every frame of frames, authored at the time
     * code of the same index, as the GeoLayers sampler of a time-keyed layer serves it. Null when
     * aborted returns true, or with *errorMessage set when it fails. Must not be called inside a
     * ReadScope.
     **/
    PXR_NS::SdfLayerRefPtr sampleLayer(GeoToUSD* node,
                                       const NodeSettings& settings,
                                       const std::vector<double>& frames,
                                       const std::vector<double>& timeCodes,
                                       ViewIdx view,
                                       const std::function<bool()>& aborted,
                                       std::string* errorMessage) const;

    // The conversion options and whether the layer is referenced, as a key.
    std::string settingsKey(const NodeSettings& settings) const;

    // The natrongeo key: the node, settingsKey(), the frame when timeKeyed, in which case it is a
    // GeoLayers::sampledKey() of the node, and the view unless it is negative (layerView()).
    std::string layerKey(const NodeSettings& settings,
                         bool timeKeyed,
                         double frame,
                         int view) const;

    /**
     * Serves gathered as the natrongeo layer under key and sets *layer to it. *current is false
     * when the layer was open already and still converts something older: it is brought up to
     * date only when mayRefresh, which a caller holding a ReadScope must not pass.
     **/
    bool serve(GeoToUSD* node,
               const std::string& key,
               const NodeSettings& settings,
               bool timeKeyed,
               const Gathered& gathered,
               bool mayRefresh,
               PXR_NS::SdfLayerRefPtr* layer,
               bool* current,
               std::string* errorMessage);

    /**
     * Lets a writer sample what layer holds, geometry copied over the project range, over the
     * range it writes; withMetadata tells whether layer holds the layer metadata too. Replaces the
     * layer set before.
     **/
    void setLayerSampler(GeoToUSD* node,
                         const PXR_NS::SdfLayerRefPtr& layer,
                         const NodeSettings& settings,
                         bool withMetadata);

    // The settings a time-keyed key named name by GeoLayers::sampledKey() was served with.
    bool sampledSettingsOf(const std::string& name,
                           NodeSettings* settings);

    // Drops the least recently used time-keyed entries beyond the limit. stateMutex held.
    void prune()
    {
        std::vector<std::pair<U64, std::string>> timeKeyed;
        for (const std::pair<const std::string, Entry>& entry : entries) {
            if (entry.second.timeKeyed) {
                timeKeyed.emplace_back(entry.second.lastUse, entry.first);
            }
        }
        if (timeKeyed.size() <= kMaxTimeKeyedLayers) {
            return;
        }
        std::sort(timeKeyed.begin(), timeKeyed.end());
        for (std::size_t i = 0; i + kMaxTimeKeyedLayers < timeKeyed.size(); ++i) {
            GeoLayers::removeProvider(timeKeyed[i].second);
            entries.erase(timeKeyed[i].second);
        }
        std::set<std::string> kept;
        kept.insert(lastSampledSettings);
        for (const std::pair<const std::string, Entry>& entry : entries) {
            kept.insert(entry.second.settings);
        }
        for (std::map<std::string, NodeSettings>::iterator it = sampledSettings.begin(); it != sampledSettings.end();) {
            if (kept.count(it->first)) {
                ++it;
            } else {
                it = sampledSettings.erase(it);
            }
        }
    }
};

GeoToUSD::GeoToUSD(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
    setPreparesSceneSources(true);
}

GeoToUSD::~GeoToUSD()
{
    setPreparesSceneSources(false);
}

const NodeSpec*
GeoToUSD::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoToUSD::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group.declare(this, page, kGeoToUSDParamGroup, kGeoToUSDParamGroupType, kGroupRules,
                   tr("The part of the geometry to put on the scene: the selected primitives and the points they use, and "
                      "selected points no primitive uses. Prims keep the paths they have without a group."));

    KnobStringPtr pathAttributes = createKnob<KnobString>(tr("Path Attributes"));
    pathAttributes->setName(kGeoToUSDParamPathAttributes);
    pathAttributes->setHintToolTip(tr("The string attributes that name the prim each primitive becomes, separated by "
                                      "commas or spaces. A primitive takes the first one with a value; loose points "
                                      "read the point attributes of these names. Characters a prim name cannot hold "
                                      "become _.")
                                       .toStdString());
    pathAttributes->setDefaultValue("path,name");
    pathAttributes->setAnimationEnabled(false);
    page->addKnob(pathAttributes);
    _pathAttributes = pathAttributes;

    KnobStringPtr pathPrefix = createKnob<KnobString>(tr("Path Prefix"));
    pathPrefix->setName(kGeoToUSDParamPathPrefix);
    pathPrefix->setHintToolTip(tr("The prim relative paths are resolved against, and that geometry without a path "
                                  "goes under as mesh_0, curves_0, points_0 and so on. With Load As Reference, the "
                                  "prim that holds the reference. Defaults to the node's name, and follows a "
                                  "rename until it is edited.")
                                   .toStdString());
    pathPrefix->setDefaultValue(getSceneNodeDefaultPrimPath(this, PLUGINID_NATRON_GEOTOUSD));
    pathPrefix->setAnimationEnabled(false);
    page->addKnob(pathPrefix);
    _pathPrefix = pathPrefix;

    KnobBoolPtr prefixAbsolute = createKnob<KnobBool>(tr("Prefix Absolute Paths"));
    prefixAbsolute->setName(kGeoToUSDParamPrefixAbsolutePaths);
    prefixAbsolute->setHintToolTip(tr("On, absolute paths go under Path Prefix as well: /a/b becomes <prefix>/a/b. "
                                      "Off, they stay where they say.")
                                       .toStdString());
    prefixAbsolute->setDefaultValue(false);
    prefixAbsolute->setAnimationEnabled(false);
    page->addKnob(prefixAbsolute);
    _prefixAbsolutePaths = prefixAbsolute;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kGeoToUSDParamMode);
    mode->setHintToolTip(tr("What meshes, curves and points read with USDToGeo become when they are back at the "
                            "prim they were read from. Either way their points and normals go back into that "
                            "prim's own space, so its transforms and the prims above it keep their opinions.")
                             .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("editSourcePrims", tr("Edit Source Prims").toStdString(),
                                       tr("An over of the prim each was read from, holding only what was edited when "
                                          "the Scene input holds that prim. The prims above are plain overs, so the "
                                          "scene keeps its own transforms for them; with no Scene input, the result is "
                                          "meant to be composed over the scene the geometry was read from. Geometry not "
                                          "read from USD is written as it is, and is placed by the prims it lands under. "
                                          "Other Primitives applies to the rest.")
                                           .toStdString()));
        options.push_back(ChoiceOption("createPrims", tr("Create Prims").toStdString(),
                                       tr("Other Primitives applies to all of them. With no Scene input, each carries "
                                          "the world transform of the prim it was read from, so the result stands on "
                                          "its own.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue(0);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobBoolPtr deactivateRemoved = createKnob<KnobBool>(tr("Deactivate Removed Primitives"));
    deactivateRemoved->setName(kGeoToUSDParamDeactivateRemovedPrimitives);
    deactivateRemoved->setHintToolTip(tr("Deactivates each prim USDToGeo read that no geometry goes back to any more: "
                                         "geometry deleted after the read, or all of it moved to other paths. Only in "
                                         "Edit Source Prims mode, and only for prims the Scene input holds; with no Scene "
                                         "input, for every prim read.")
                                          .toStdString());
    deactivateRemoved->setDefaultValue(true);
    deactivateRemoved->setAnimationEnabled(false);
    page->addKnob(deactivateRemoved);
    _deactivateRemovedPrimitives = deactivateRemoved;

    KnobBoolPtr blockRemoved = createKnob<KnobBool>(tr("Block Removed Attributes"));
    blockRemoved->setName(kGeoToUSDParamBlockRemovedAttributes);
    blockRemoved->setHintToolTip(tr("Blocks each attribute USDToGeo read that the geometry no longer has, on the "
                                    "prims it came from, so that the scene's own value stops showing through: "
                                    "deleting normals then deletes them from the scene. An attribute still found "
                                    "on any class, or left out by Attributes, is not blocked. Only in Edit Source "
                                    "Prims mode, and only on prims the Scene input holds that author the attribute "
                                    "themselves; with no Scene input, nothing is blocked.")
                                     .toStdString());
    blockRemoved->setDefaultValue(true);
    blockRemoved->setAnimationEnabled(false);
    page->addKnob(blockRemoved);
    _blockRemovedAttributes = blockRemoved;

    KnobChoicePtr otherPrimitives = createKnob<KnobChoice>(tr("Other Primitives"));
    otherPrimitives->setName(kGeoToUSDParamOtherPrimitives);
    otherPrimitives->setHintToolTip(tr("What meshes, curves and points become, apart from those Mode makes overs of "
                                       "their source prims. Packed geometry is always defined.")
                                        .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("define", tr("Define").toStdString(),
                                       tr("A def for each prim: on a path the Scene input holds, it redefines the "
                                          "prim with this geometry's type and properties.")
                                           .toStdString()));
        options.push_back(ChoiceOption("overlay", tr("Overlay").toStdString(),
                                       tr("An over for each prim, with the full geometry. It only edits a prim the "
                                          "Scene input holds; an over with nothing below it is not drawn.")
                                           .toStdString()));
        options.push_back(ChoiceOption("overlayTransforms", tr("Overlay Transforms").toStdString(),
                                       tr("An over for each prim that holds only its transform. Meshes, curves and "
                                          "points have none of their own, so this keeps the Scene input's transform.")
                                           .toStdString()));
        otherPrimitives->populateChoices(options);
    }
    otherPrimitives->setDefaultValue(0);
    otherPrimitives->setAnimationEnabled(false);
    page->addKnob(otherPrimitives);
    _otherPrimitives = otherPrimitives;

    KnobGroupPtr hierarchy = createKnob<KnobGroup>(tr("Primitives And Hierarchy"));
    hierarchy->setName("primitivesAndHierarchy");
    hierarchy->setHintToolTip(tr("What packed geometry becomes, and the prims, kinds and transforms written above the geometry's own prims.").toStdString());
    hierarchy->setDefaultValue(false);
    page->addKnob(hierarchy);

    KnobBoolPtr leafOnly = createKnob<KnobBool>(tr("Define Only Leaf Primitives"));
    leafOnly->setName(kGeoToUSDParamDefineOnlyLeafPrimitives);
    leafOnly->setHintToolTip(tr("On, the prims above the geometry's own prims are overs, so they define nothing the "
                                "Scene input does not already hold. Off, the ones the Scene input lacks are defined "
                                "with Parent Primitive Type.")
                                 .toStdString());
    leafOnly->setDefaultValue(false);
    leafOnly->setAnimationEnabled(false);
    hierarchy->addKnob(leafOnly);
    _defineOnlyLeafPrimitives = leafOnly;

    KnobChoicePtr packedUsd = createKnob<KnobChoice>(tr("Packed USD Primitives"));
    packedUsd->setName(kGeoToUSDParamPackedUsdPrimitives);
    packedUsd->setHintToolTip(tr("What packed USD primitives, which stand for a prim USDToGeo read without its "
                                 "geometry, become.")
                                  .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("ignore", tr("Ignore").toStdString(),
                                       tr("Nothing: the prims they stand for keep their transforms.").toStdString()));
        options.push_back(ChoiceOption("overlayTransforms", tr("Overlay Transforms").toStdString(),
                                       tr("An over of the prim each one stands for, holding its transform.").toStdString()));
        options.push_back(ChoiceOption("overlayTransformsAndAttributes", tr("Overlay Transforms And Attributes").toStdString(),
                                       tr("An over of the prim each one stands for, holding its transform and its "
                                          "primitive and point attributes as constant primvars.")
                                           .toStdString()));
        packedUsd->populateChoices(options);
    }
    packedUsd->setDefaultValue(1);
    packedUsd->setAnimationEnabled(false);
    hierarchy->addKnob(packedUsd);
    _packedUsdPrimitives = packedUsd;

    KnobChoicePtr packed = createKnob<KnobChoice>(tr("Packed Primitives"));
    packed->setName(kGeoToUSDParamPackedPrimitives);
    packed->setHintToolTip(tr("What packed geometry primitives become.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("xforms", tr("Create Xforms").toStdString(),
                                       tr("One Xform per packed primitive, holding its transform and a copy of its "
                                          "geometry.")
                                           .toStdString()));
        options.push_back(ChoiceOption("native", tr("Native Instances").toStdString(),
                                       tr("One instanceable prim per packed primitive, referencing a shared prototype.").toStdString()));
        options.push_back(ChoiceOption("instancer", tr("Point Instancer").toStdString(),
                                       tr("One point instancer per path, with one prototype per embedded geometry.").toStdString()));
        options.push_back(ChoiceOption("unpack", tr("Unpack").toStdString(),
                                       tr("The embedded geometry, copied and transformed per packed primitive.").toStdString()));
        packed->populateChoices(options);
    }
    packed->setDefaultValue((int)ePackedPrimitivesPointInstancer);
    packed->setAnimationEnabled(false);
    hierarchy->addKnob(packed);
    _packedPrimitives = packed;

    KnobChoicePtr parentType = createKnob<KnobChoice>(tr("Parent Primitive Type"));
    parentType->setName(kGeoToUSDParamParentPrimitiveType);
    parentType->setHintToolTip(tr("The type of the prims defined above the geometry's own prims where the Scene "
                                  "input has none, Path Prefix included.")
                                   .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("Xform", tr("Xform").toStdString(), std::string()));
        options.push_back(ChoiceOption("Scope", tr("Scope").toStdString(), std::string()));
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Typeless prims.").toStdString()));
        parentType->populateChoices(options);
    }
    parentType->setDefaultValue(0);
    parentType->setAnimationEnabled(false);
    hierarchy->addKnob(parentType);
    _parentPrimitiveType = parentType;

    KnobChoicePtr kinds = createKnob<KnobChoice>(tr("Kind Authoring"));
    kinds->setName(kGeoToUSDParamKindAuthoring);
    kinds->setHintToolTip(tr("The model kinds given to the prims defined above the geometry's own prims, so that "
                             "the scene's model hierarchy reaches them. Prims the Scene input holds keep theirs.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("component", tr("One Component").toStdString(),
                                       tr("The topmost defined prim is a component.").toStdString()));
        options.push_back(ChoiceOption("nested", tr("Nested Groups And Components").toStdString(),
                                       tr("The lowest defined prims are components, the ones above them groups.").toStdString()));
        options.push_back(ChoiceOption("assembly", tr("Nested Assembly, Groups, And Components").toStdString(),
                                       tr("As Nested Groups And Components, with the topmost prim an assembly.").toStdString()));
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("No kinds.").toStdString()));
        kinds->populateChoices(options);
    }
    kinds->setDefaultValue(0);
    kinds->setAnimationEnabled(false);
    hierarchy->addKnob(kinds);
    _kindAuthoring = kinds;

    KnobBoolPtr adjust = createKnob<KnobBool>(tr("Adjust Transforms For Input Hierarchy"));
    adjust->setName(kGeoToUSDParamAdjustTransformsForInputHierarchy);
    adjust->setHintToolTip(tr("Create Prims mode only. On, geometry keeps its world position under the Scene "
                              "input's transformed prims: their world transform is undone in the points and "
                              "transforms written. Geometry back at the prim USDToGeo read it from always goes "
                              "back into that prim's space. Off, other geometry is written as it is, and moves "
                              "with the prims above it, as it always does in Edit Source Prims mode.")
                               .toStdString());
    adjust->setDefaultValue(true);
    adjust->setAnimationEnabled(false);
    hierarchy->addKnob(adjust);
    _adjustTransformsForInputHierarchy = adjust;

    KnobBoolPtr commonApi = createKnob<KnobBool>(tr("Use Xform Common API"));
    commonApi->setName(kGeoToUSDParamUseXformCommonAPI);
    commonApi->setHintToolTip(tr("On, transforms are written as separate translate, rotateXYZ and scale operations, which "
                                 "tools that edit transforms by component expect. A transform with shear cannot be written "
                                 "that way and stays a matrix, with a warning. Off, each transform is one matrix.")
                                  .toStdString());
    commonApi->setDefaultValue(false);
    commonApi->setAnimationEnabled(false);
    hierarchy->addKnob(commonApi);
    _useXformCommonAPI = commonApi;

    KnobGroupPtr reference = createKnob<KnobGroup>(tr("Reference"));
    reference->setName("reference");
    reference->setHintToolTip(tr("Putting the geometry's layer on the Path Prefix prim as a reference or payload instead of a sublayer.").toStdString());
    reference->setDefaultValue(false);
    page->addKnob(reference);

    KnobBoolPtr asReference = createKnob<KnobBool>(tr("Load As Reference"));
    asReference->setName(kGeoToUSDParamLoadAsReference);
    asReference->setHintToolTip(tr("On, the geometry's layer is put on the Path Prefix prim as a reference or "
                                   "payload instead of a sublayer, so it can be loaded and unloaded or instanced. "
                                   "The geometry is then converted on its own, without the Scene input.")
                                    .toStdString());
    asReference->setDefaultValue(false);
    asReference->setAnimationEnabled(false);
    reference->addKnob(asReference);
    _loadAsReference = asReference;

    KnobChoicePtr referenceType = createKnob<KnobChoice>(tr("Reference Type"));
    referenceType->setName(kGeoToUSDParamReferenceType);
    referenceType->setHintToolTip(tr("The arc that brings in the geometry's layer, and whether it is weaker or "
                                     "stronger than the arcs the prim already has.")
                                      .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("weakerPayload", tr("Weaker Payload").toStdString(), std::string()));
        options.push_back(ChoiceOption("strongerPayload", tr("Stronger Payload").toStdString(), std::string()));
        options.push_back(ChoiceOption("weakerReference", tr("Weaker Reference").toStdString(), std::string()));
        options.push_back(ChoiceOption("strongerReference", tr("Stronger Reference").toStdString(), std::string()));
        referenceType->populateChoices(options);
    }
    referenceType->setDefaultValue((int)eReferenceTypeWeakerPayload);
    referenceType->setAnimationEnabled(false);
    reference->addKnob(referenceType);
    _referenceType = referenceType;

    KnobChoicePtr referencePrim = createKnob<KnobChoice>(tr("Reference Primitive"));
    referencePrim->setName(kGeoToUSDParamReferencePrimitive);
    referencePrim->setHintToolTip(tr("The prim of the geometry's layer that is referenced.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("automatic", tr("Automatic").toStdString(),
                                       tr("The Path Prefix prim, else the layer's first root Xform, else its first root prim.").toStdString()));
        options.push_back(ChoiceOption("default", tr("Default").toStdString(),
                                       tr("The layer's default prim, which Set Default Primitive gives it. Without "
                                          "one, this references nothing until one is set downstream.")
                                           .toStdString()));
        options.push_back(ChoiceOption("specific", tr("Specific").toStdString(),
                                       tr("The prim Reference Primitive Path names.").toStdString()));
        referencePrim->populateChoices(options);
    }
    referencePrim->setDefaultValue((int)eReferencePrimitiveAutomatic);
    referencePrim->setAnimationEnabled(false);
    reference->addKnob(referencePrim);
    _referencePrimitive = referencePrim;

    KnobStringPtr referencePath = createKnob<KnobString>(tr("Reference Primitive Path"));
    referencePath->setName(kGeoToUSDParamReferencePrimitivePath);
    referencePath->setHintToolTip(tr("With Reference Primitive Specific: the prim of the geometry's layer to reference.").toStdString());
    referencePath->setAnimationEnabled(false);
    reference->addKnob(referencePath);
    _referencePrimitivePath = referencePath;

    KnobBoolPtr instanceable = createKnob<KnobBool>(tr("Make Instanceable"));
    instanceable->setName(kGeoToUSDParamMakeInstanceable);
    instanceable->setHintToolTip(tr("Marks the Path Prefix prim instanceable, so prims referencing the same geometry "
                                    "share it.")
                                     .toStdString());
    instanceable->setDefaultValue(false);
    instanceable->setAnimationEnabled(false);
    reference->addKnob(instanceable);
    _makeInstanceable = instanceable;

    KnobChoicePtr parentKind = createKnob<KnobChoice>(tr("Parent Primitive Kind"));
    parentKind->setName(kGeoToUSDParamParentPrimitiveKind);
    parentKind->setHintToolTip(tr("With Load As Reference, the kind of the prims created above the Path Prefix prim, "
                                  "where the Scene input lacks them.")
                                   .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("No kind.").toStdString()));
        options.push_back(ChoiceOption("component", tr("Component").toStdString(), std::string()));
        options.push_back(ChoiceOption("group", tr("Group").toStdString(), std::string()));
        options.push_back(ChoiceOption("assembly", tr("Assembly").toStdString(), std::string()));
        options.push_back(ChoiceOption("subcomponent", tr("Subcomponent").toStdString(), std::string()));
        parentKind->populateChoices(options);
    }
    parentKind->setDefaultValue(0);
    parentKind->setAnimationEnabled(false);
    reference->addKnob(parentKind);
    _parentPrimitiveKind = parentKind;

    KnobGroupPtr layer = createKnob<KnobGroup>(tr("Layer And Time Samples"));
    layer->setName("layerAndTimeSamples");
    layer->setHintToolTip(tr("How the geometry's layer is built, and which of its values are time sampled.").toStdString());
    layer->setDefaultValue(false);
    page->addKnob(layer);

    KnobChoicePtr layerStyle = createKnob<KnobChoice>(tr("Layer Style"));
    layerStyle->setName(kGeoToUSDParamLayerStyle);
    layerStyle->setHintToolTip(tr("How the geometry reaches the scene when it is not loaded as a reference.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("sublayer", tr("Sublayer").toStdString(),
                                       tr("The geometry is served as it is, converted only where the scene reads it, "
                                          "and edits reach the scene without rebuilding it.")
                                           .toStdString()));
        options.push_back(ChoiceOption("copy", tr("Copy Into Node Layer").toStdString(),
                                       tr("The whole geometry is converted and copied into the node's layer: slower, "
                                          "and every change copies it again.")
                                           .toStdString()));
        layerStyle->populateChoices(options);
    }
    layerStyle->setDefaultValue((int)eLayerStyleSublayer);
    layerStyle->setAnimationEnabled(false);
    layer->addKnob(layerStyle);
    _layerStyle = layerStyle;

    KnobBoolPtr defaultPrim = createKnob<KnobBool>(tr("Set Default Primitive"));
    defaultPrim->setName(kGeoToUSDParamSetDefaultPrimitive);
    defaultPrim->setHintToolTip(tr("On, the geometry's layer names the first prim of the Path Prefix as its default prim, so a "
                                   "reference to the layer that names no prim brings in that one.")
                                    .toStdString());
    defaultPrim->setDefaultValue(false);
    defaultPrim->setAnimationEnabled(false);
    layer->addKnob(defaultPrim);
    _setDefaultPrimitive = defaultPrim;

    KnobChoicePtr samples = createKnob<KnobChoice>(tr("Author Time Samples"));
    samples->setName(kGeoToUSDParamAuthorTimeSamples);
    samples->setHintToolTip(tr("With Layer Style Copy Into Node Layer: whether the geometry is evaluated at every frame "
                               "of the project range and each value authored as a time sample. Otherwise the layer "
                               "holds the current frame only.")
                                .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("ifTimeDependent", tr("If Time Dependent").toStdString(),
                                       tr("Time samples are authored when the geometry varies with time.").toStdString()));
        options.push_back(ChoiceOption("ifNotExcluded", tr("If Not Specifically Excluded").toStdString(),
                                       tr("Time samples are authored whether or not the geometry varies with time.").toStdString()));
        options.push_back(ChoiceOption("never", tr("Never").toStdString(),
                                       tr("The layer holds the current frame only.").toStdString()));
        samples->populateChoices(options);
    }
    samples->setDefaultValue((int)eAuthorTimeSamplesIfTimeDependent);
    samples->setAnimationEnabled(false);
    layer->addKnob(samples);
    _authorTimeSamples = samples;

    KnobChoicePtr topology = createKnob<KnobChoice>(tr("Topology Attributes"));
    topology->setName(kGeoToUSDParamTopologyAttributes);
    topology->setHintToolTip(tr("How the face and curve vertex counts and the face vertex indices are authored.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("animated", tr("Animated").toStdString(),
                                       tr("Authored with the other values, as time samples when Author Time Samples applies.").toStdString()));
        options.push_back(ChoiceOption("static", tr("Static").toStdString(),
                                       tr("Authored once, as a default, from the first frame, while the points are still time sampled.").toStdString()));
        options.push_back(ChoiceOption("none", tr("None").toStdString(),
                                       tr("Not authored: the prim keeps the topology the Scene input gives it. The node warns "
                                          "where that topology differs from the geometry's.")
                                           .toStdString()));
        topology->populateChoices(options);
    }
    topology->setDefaultValue((int)eGeoUsdTopologyAnimated);
    topology->setAnimationEnabled(false);
    layer->addKnob(topology);
    _topologyAttributes = topology;

    KnobGroupPtr geometryOptions = createKnob<KnobGroup>(tr("Geometry Options"));
    geometryOptions->setName("geometryOptions");
    geometryOptions->setHintToolTip(tr("Subdivision, vertex order and widths of the meshes, curves and points written.").toStdString());
    geometryOptions->setDefaultValue(false);
    page->addKnob(geometryOptions);

    KnobBoolPtr subdivision = createKnob<KnobBool>(tr("Treat Polygons As Subdivision Surfaces"));
    subdivision->setName(kGeoToUSDParamPolygonsAsSubdivision);
    subdivision->setHintToolTip(tr("On, polygon meshes are written with the Catmull-Clark subdivision scheme, so renderers "
                                   "smooth them. A mesh the input scene already gives another subdivision scheme keeps it. "
                                   "Off, they are written as plain polygons.")
                                    .toStdString());
    subdivision->setDefaultValue(false);
    subdivision->setAnimationEnabled(false);
    geometryOptions->addKnob(subdivision);
    _polygonsAsSubdivision = subdivision;

    KnobStringPtr subdivisionGroup = createKnob<KnobString>(tr("Subdivision Group"));
    subdivisionGroup->setName(kGeoToUSDParamSubdivisionGroup);
    subdivisionGroup->setHintToolTip(tr("With Treat Polygons As Subdivision Surfaces: the primitive groups whose polygons are "
                                        "subdivided; empty subdivides every polygon. Where a prim holds both, its subdivided "
                                        "and plain polygons become two prims, with a warning. Names are separated by spaces "
                                        "and may hold * and ? globs.")
                                         .toStdString());
    subdivisionGroup->setAnimationEnabled(false);
    geometryOptions->addKnob(subdivisionGroup);
    _subdivisionGroup = subdivisionGroup;

    KnobBoolPtr reverse = createKnob<KnobBool>(tr("Reverse Polygon Vertex Ordering"));
    reverse->setName(kGeoToUSDParamReversePolygons);
    reverse->setHintToolTip(tr("On, the vertices of each polygon are written in reverse order and the mesh is marked "
                               "left-handed, so the faces still point the same way. Tools that read the vertex order "
                               "without the orientation see the faces flipped.")
                                .toStdString());
    reverse->setDefaultValue(false);
    reverse->setAnimationEnabled(false);
    geometryOptions->addKnob(reverse);
    _reversePolygons = reverse;

    KnobBoolPtr missingWidths = createKnob<KnobBool>(tr("Set Missing Widths"));
    missingWidths->setName(kGeoToUSDParamSetMissingWidths);
    missingWidths->setHintToolTip(tr("On, points and curves with no pscale attribute are given Default Point Width as their "
                                     "width. Off, they have no widths, and take whatever width the renderer falls back to.")
                                      .toStdString());
    missingWidths->setDefaultValue(true);
    missingWidths->setAnimationEnabled(false);
    geometryOptions->addKnob(missingWidths);
    _setMissingWidths = missingWidths;

    KnobDoublePtr pointWidth = createKnob<KnobDouble>(tr("Default Point Width"));
    pointWidth->setName(kGeoToUSDParamDefaultPointWidth);
    pointWidth->setHintToolTip(tr("The width of points and curves that have no pscale attribute. USD's own fallback is 1.0, "
                                  "which draws each point, or each curve, a unit wide.")
                                   .toStdString());
    pointWidth->setDefaultValue(0.01);
    pointWidth->setDisplayMinimum(0.);
    pointWidth->setDisplayMaximum(1.);
    pointWidth->setAnimationEnabled(false);
    geometryOptions->addKnob(pointWidth);
    _defaultPointWidth = pointWidth;

    const auto patternKnob = [&](const KnobGroupPtr& parent, const QString& label, const char* name, const char* defaultValue, const QString& tip, KnobStringWPtr* out) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(tip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent->addKnob(knob);
        *out = knob;
    };
    const QString patternRules = tr("Names are separated by spaces and may hold * and ? globs; a name starting with ^ removes "
                                    "what the names before it matched.");
    KnobGroupPtr attributeTypes = createKnob<KnobGroup>(tr("Attribute Types"));
    attributeTypes->setName("attributeTypes");
    attributeTypes->setHintToolTip(tr("Which geometry attributes become USD properties, and as what kind of property.").toStdString());
    attributeTypes->setDefaultValue(false);
    page->addKnob(attributeTypes);

    patternKnob(attributeTypes, tr("Attributes"), kGeoToUSDParamAttributes, "*",
                tr("The geometry attributes that become USD properties. %1 A pattern that leaves out P leaves the points "
                   "unauthored, which suits an overlay that only edits attributes.")
                    .arg(patternRules),
                &_attributes);
    patternKnob(attributeTypes, tr("Indexed Attributes"), kGeoToUSDParamIndexedAttributes, "",
                tr("The attributes written as indexed primvars: each distinct value once, and an index per element. %1")
                    .arg(patternRules),
                &_indexedAttributes);
    patternKnob(attributeTypes, tr("Boolean Attributes"), kGeoToUSDParamBooleanAttributes, "",
                tr("The single-component numeric attributes written as booleans: non-zero is true. %1").arg(patternRules),
                &_booleanAttributes);
    patternKnob(attributeTypes, tr("Asset Path Attributes"), kGeoToUSDParamAssetPathAttributes, "",
                tr("The string attributes written as asset paths. %1").arg(patternRules),
                &_assetPathAttributes);
    patternKnob(attributeTypes, tr("Relationship Attributes"), kGeoToUSDParamRelationshipAttributes, "",
                tr("The string attributes whose values are absolute prim paths, written as a relationship of the same name "
                   "that targets each distinct path. Relationships are not time sampled. %1")
                    .arg(patternRules),
                &_relationshipAttributes);
    patternKnob(attributeTypes, tr("Set Default Value Attributes"), kGeoToUSDParamSetDefaultValueAttributes, "",
                tr("The attributes written once, as a default taken from the first frame, instead of as time samples. %1")
                    .arg(patternRules),
                &_setDefaultValueAttributes);
    patternKnob(attributeTypes, tr("Constant Attributes"), kGeoToUSDParamConstantAttributes, "",
                tr("The point, vertex and primitive attributes written as one constant value per prim, taken from its "
                   "first element. %1")
                    .arg(patternRules),
                &_constantAttributes);
    patternKnob(attributeTypes, tr("Single Value Attributes"), kGeoToUSDParamSingleValueAttributes, "",
                tr("The attributes written as one constant value per prim, taken from its first element, and authored "
                   "as a single value rather than as an array of one. %1")
                    .arg(patternRules),
                &_singleValueAttributes);
    patternKnob(attributeTypes, tr("USD Custom Attributes"), kGeoToUSDParamCustomAttributes, "",
                tr("The attributes written as custom attributes, without the primvars: namespace or an interpolation, "
                   "and with no special handling of N, uv, Cd or pscale. %1")
                    .arg(patternRules),
                &_customAttributes);

    KnobBoolPtr uvToSt = createKnob<KnobBool>(tr("Translate UV To ST"));
    uvToSt->setName(kGeoToUSDParamTranslateUvToSt);
    uvToSt->setHintToolTip(tr("On, the uv attribute is written as the texture coordinates primvars:st that USD shaders read. "
                              "Off, it is written as primvars:uv like any other attribute.")
                               .toStdString());
    uvToSt->setDefaultValue(true);
    uvToSt->setAnimationEnabled(false);
    attributeTypes->addKnob(uvToSt);
    _translateUvToSt = uvToSt;

    KnobGroupPtr subsetsAndMaterials = createKnob<KnobGroup>(tr("Subsets And Materials"));
    subsetsAndMaterials->setName("subsetsAndMaterials");
    subsetsAndMaterials->setHintToolTip(tr("The face subsets written on meshes, and the materials bound to the prims.").toStdString());
    subsetsAndMaterials->setDefaultValue(false);
    page->addKnob(subsetsAndMaterials);

    patternKnob(subsetsAndMaterials, tr("Subset Attributes"), kGeoToUSDParamSubsetAttributes, "",
                tr("The primitive string or integer attributes that split each mesh into face subsets: one subset per "
                   "distinct value, named after it, in a family named after the attribute. Faces with an empty string "
                   "belong to none. %1")
                    .arg(patternRules),
                &_subsetAttributes);

    KnobBoolPtr prefixSubsets = createKnob<KnobBool>(tr("Prefix Subsets"));
    prefixSubsets->setName(kGeoToUSDParamPrefixSubsets);
    prefixSubsets->setHintToolTip(tr("On, the subsets made from string attribute values are named attribute_value instead of "
                                     "value. Subsets made from integer values always carry the prefix, since a name cannot "
                                     "start with a digit.")
                                      .toStdString());
    prefixSubsets->setDefaultValue(false);
    prefixSubsets->setAnimationEnabled(false);
    subsetsAndMaterials->addKnob(prefixSubsets);
    _prefixSubsets = prefixSubsets;

    patternKnob(subsetsAndMaterials, tr("Subset Groups"), kGeoToUSDParamSubsetGroups, "*",
                tr("The primitive groups written as face subsets of the meshes that hold their primitives. %1").arg(patternRules),
                &_subsetGroups);

    KnobBoolPtr bindMaterials = createKnob<KnobBool>(tr("Bind Materials"));
    bindMaterials->setName(kGeoToUSDParamBindMaterials);
    bindMaterials->setHintToolTip(tr("On, the primitive string attribute usdmaterialpath binds the material it names to the prim, "
                                     "or to a face subset for each material when the primitives of one prim name different ones. "
                                     "A path that is not a Material takes that prim's own binding. A path to a prim the Scene input "
                                     "lacks is bound anyway, with a warning. usdmaterialreffile and usdmaterialrefprim author a "
                                     "Material that references that file and prim beneath the prim, and bind it. "
                                     "Prims with none of these keep the binding the Scene input gives them.")
                                      .toStdString());
    bindMaterials->setDefaultValue(true);
    bindMaterials->setAnimationEnabled(false);
    subsetsAndMaterials->addKnob(bindMaterials);
    _bindMaterials = bindMaterials;

    updateKnobsEnabled();
}

void
GeoToUSD::updateKnobsEnabled()
{
    const KnobBoolPtr asReference = _loadAsReference.lock();
    const KnobChoicePtr layerStyle = _layerStyle.lock();
    const KnobChoicePtr referencePrim = _referencePrimitive.lock();
    const bool reference = asReference && asReference->getValue();
    const bool copy = !reference && layerStyle && (layerStyle->getValue() == (int)eLayerStyleCopyIntoNodeLayer);
    const bool specific = referencePrim && (referencePrim->getValue() == (int)eReferencePrimitiveSpecific);
    const auto enable = [](const auto& weak, bool enabled) {
        if (const auto knob = weak.lock()) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    enable(_referenceType, reference);
    enable(_referencePrimitive, reference);
    enable(_referencePrimitivePath, reference && specific);
    enable(_makeInstanceable, reference);
    enable(_parentPrimitiveKind, reference);
    // A referenced layer is converted without the Scene input and served, never copied.
    enable(_layerStyle, !reference);
    enable(_mode, !reference);
    const KnobChoicePtr mode = _mode.lock();
    enable(_deactivateRemovedPrimitives, !reference && (!mode || mode->getValue() == 0));
    enable(_blockRemovedAttributes, !reference && (!mode || mode->getValue() == 0));
    enable(_adjustTransformsForInputHierarchy, !reference && mode && (mode->getValue() == 1));
    enable(_authorTimeSamples, copy);
    const KnobBoolPtr missingWidths = _setMissingWidths.lock();
    enable(_defaultPointWidth, !missingWidths || missingWidths->getValue());
    const KnobBoolPtr subdivision = _polygonsAsSubdivision.lock();
    enable(_subdivisionGroup, subdivision && subdivision->getValue());
}

void
GeoToUSD::onKnobsLoaded()
{
    updateKnobsEnabled();
}

void
GeoToUSD::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_pathPrefix.lock(), getSceneNodeDefaultPrimPath(this, PLUGINID_NATRON_GEOTOUSD));
}

bool
GeoToUSD::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobI* watched[] = { _loadAsReference.lock().get(), _layerStyle.lock().get(), _referencePrimitive.lock().get(),
                               _setMissingWidths.lock().get(), _polygonsAsSubdivision.lock().get(), _mode.lock().get() };
    if (k && (std::find(std::begin(watched), std::end(watched), k) != std::end(watched))) {
        updateKnobsEnabled();

        return true;
    }

    return false;
}

bool
GeoToUSD::Implementation::readSettings(GeoToUSD* node,
                                       NodeSettings* settings,
                                       std::string* errorMessage) const
{
    const KnobStringPtr root = node->_pathPrefix.lock();
    const std::string rootText = root ? root->getValue() : getSceneNodeDefaultPrimPath(node, PLUGINID_NATRON_GEOTOUSD);
    const PXR_NS::SdfPath rootPath = PXR_NS::SdfPath::IsValidPathString(rootText) ? PXR_NS::SdfPath(rootText) : PXR_NS::SdfPath();
    if (rootPath.IsEmpty() || !rootPath.IsAbsolutePath() || !rootPath.IsPrimPath()) {
        *errorMessage = tr("Path Prefix \"%1\" is not an absolute prim path.").arg(QString::fromStdString(rootText)).toStdString();

        return false;
    }
    GeoUsdConvertOptions& options = settings->options;
    options.rootPath = rootPath;
    options.placeAtSource = true;

    if (const KnobStringPtr group = node->_group.groupKnob()) {
        settings->group = group->getValue();
    }
    GeoSelectionClassEnum groupType = eGeoSelectionClassPrimitives;
    const KnobChoicePtr typeKnob = node->_group.typeKnob();
    if (typeKnob && geoSelectionClassFromId(typeKnob->getEntry(typeKnob->getValue()).id, &groupType)) {
        settings->groupType = groupType;
    }

    options.pathAttributes.clear();
    if (const KnobStringPtr names = node->_pathAttributes.lock()) {
        const std::string text = names->getValue();
        std::size_t begin = 0;
        while (begin < text.size()) {
            const std::size_t end = std::min(text.find_first_of(", \t", begin), text.size());
            if (end > begin) {
                options.pathAttributes.push_back(text.substr(begin, end - begin));
            }
            begin = end + 1;
        }
    }
    const auto patternValue = [](const KnobStringWPtr& weak, const char* fallback) {
        const KnobStringPtr knob = weak.lock();

        return knob ? knob->getValue() : std::string(fallback);
    };
    options.attributes = patternValue(node->_attributes, "*");
    options.indexedAttributes = patternValue(node->_indexedAttributes, "");
    options.booleanAttributes = patternValue(node->_booleanAttributes, "");
    options.assetPathAttributes = patternValue(node->_assetPathAttributes, "");
    options.relationshipAttributes = patternValue(node->_relationshipAttributes, "");
    options.setDefaultValueAttributes = patternValue(node->_setDefaultValueAttributes, "");
    options.constantAttributes = patternValue(node->_constantAttributes, "");
    options.singleValueAttributes = patternValue(node->_singleValueAttributes, "");
    options.subsetAttributes = patternValue(node->_subsetAttributes, "");
    options.subsetGroups = patternValue(node->_subsetGroups, "*");
    options.customAttributes = patternValue(node->_customAttributes, "");
    options.subdivisionGroup = patternValue(node->_subdivisionGroup, "");
    const auto boolValue = [](const KnobBoolWPtr& weak, bool fallback) {
        const KnobBoolPtr knob = weak.lock();

        return knob ? knob->getValue() : fallback;
    };
    const auto choiceValue = [](const KnobChoiceWPtr& weak, int fallback) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValue() : fallback;
    };
    options.prefixAbsolutePaths = boolValue(node->_prefixAbsolutePaths, false);
    options.bindMaterials = boolValue(node->_bindMaterials, true);
    options.useXformCommonAPI = boolValue(node->_useXformCommonAPI, false);
    options.polygonsAsSubdivision = boolValue(node->_polygonsAsSubdivision, false);
    options.reversePolygons = boolValue(node->_reversePolygons, false);
    options.setMissingWidths = boolValue(node->_setMissingWidths, true);
    options.setDefaultPrim = boolValue(node->_setDefaultPrimitive, false);
    options.prefixSubsets = boolValue(node->_prefixSubsets, false);
    options.translateUvToSt = boolValue(node->_translateUvToSt, true);
    options.mode = (choiceValue(node->_mode, 0) == 1) ? eGeoUsdModeCreatePrims : eGeoUsdModeEditSourcePrims;
    // A group leaves the geometry outside it out of the conversion without removing it.
    options.deactivateRemovedPrimitives = boolValue(node->_deactivateRemovedPrimitives, true) && isBlank(settings->group);
    options.blockRemovedAttributes = boolValue(node->_blockRemovedAttributes, true);
    switch (choiceValue(node->_otherPrimitives, 0)) {
    case 1:
        options.otherPrimitives = eGeoUsdOtherOverlay;
        break;
    case 2:
        options.otherPrimitives = eGeoUsdOtherOverlayTransforms;
        break;
    default:
        options.otherPrimitives = eGeoUsdOtherDefine;
        break;
    }
    options.defineOnlyLeafPrimitives = boolValue(node->_defineOnlyLeafPrimitives, false);
    switch (choiceValue(node->_packedUsdPrimitives, 1)) {
    case 0:
        options.packedUsdPrimitives = eGeoUsdPackedUsdIgnore;
        break;
    case 2:
        options.packedUsdPrimitives = eGeoUsdPackedUsdOverlayTransformsAndAttributes;
        break;
    default:
        options.packedUsdPrimitives = eGeoUsdPackedUsdOverlayTransforms;
        break;
    }
    switch (choiceValue(node->_packedPrimitives, (int)ePackedPrimitivesPointInstancer)) {
    case ePackedPrimitivesCreateXforms:
        options.packedMode = eGeoUsdPackedCreateXforms;
        break;
    case ePackedPrimitivesNativeInstances:
        options.packedMode = eGeoUsdPackedNativeInstances;
        break;
    case ePackedPrimitivesUnpack:
        options.packedMode = eGeoUsdPackedUnpack;
        break;
    case ePackedPrimitivesPointInstancer:
    default:
        options.packedMode = eGeoUsdPackedPointInstancer;
        break;
    }
    switch (choiceValue(node->_parentPrimitiveType, 0)) {
    case 1:
        options.parentPrimitiveType = PXR_NS::TfToken("Scope");
        break;
    case 2:
        options.parentPrimitiveType = PXR_NS::TfToken();
        break;
    default:
        options.parentPrimitiveType = PXR_NS::TfToken("Xform");
        break;
    }
    switch (choiceValue(node->_kindAuthoring, 0)) {
    case 1:
        options.kindAuthoring = eGeoUsdKindNestedGroupsAndComponents;
        break;
    case 2:
        options.kindAuthoring = eGeoUsdKindNestedAssemblyGroupsAndComponents;
        break;
    case 3:
        options.kindAuthoring = eGeoUsdKindNone;
        break;
    default:
        options.kindAuthoring = eGeoUsdKindOneComponent;
        break;
    }

    const KnobDoublePtr width = node->_defaultPointWidth.lock();
    if (width) {
        options.defaultPointWidth = width->getValue();
    }

    settings->reference = boolValue(node->_loadAsReference, false);
    // A referenced layer is converted on its own, so nothing above the prefix moves it, and it
    // defines what it holds rather than overriding prims that are not in it.
    options.adjustTransformsForInputHierarchy = !settings->reference && boolValue(node->_adjustTransformsForInputHierarchy, true);
    if (settings->reference) {
        options.mode = eGeoUsdModeCreatePrims;
    }
    settings->copy = !settings->reference && (choiceValue(node->_layerStyle, (int)eLayerStyleSublayer) == (int)eLayerStyleCopyIntoNodeLayer);
    settings->authorTimeSamples = choiceValue(node->_authorTimeSamples, (int)eAuthorTimeSamplesIfTimeDependent);
    settings->timeSamples = settings->copy && (settings->authorTimeSamples == (int)eAuthorTimeSamplesIfNotExcluded);
    switch (choiceValue(node->_topologyAttributes, (int)eGeoUsdTopologyAnimated)) {
    case (int)eGeoUsdTopologyStatic:
        options.topology = eGeoUsdTopologyStatic;
        break;
    case (int)eGeoUsdTopologyNone:
        options.topology = eGeoUsdTopologyNone;
        break;
    default:
        options.topology = eGeoUsdTopologyAnimated;
        break;
    }
    if (settings->reference) {
        const int type = choiceValue(node->_referenceType, (int)eReferenceTypeWeakerPayload);
        settings->referenceType = ((type >= 0) && (type <= (int)eReferenceTypeStrongerReference)) ? (ReferenceTypeEnum)type : eReferenceTypeWeakerPayload;
        const int prim = choiceValue(node->_referencePrimitive, (int)eReferencePrimitiveAutomatic);
        settings->referencePrimitive = ((prim >= 0) && (prim <= (int)eReferencePrimitiveSpecific)) ? (ReferencePrimitiveEnum)prim : eReferencePrimitiveAutomatic;
        if (settings->referencePrimitive == eReferencePrimitiveSpecific) {
            const KnobStringPtr path = node->_referencePrimitivePath.lock();
            const std::string text = path ? path->getValue() : std::string();
            settings->referencePrimitivePath = PXR_NS::SdfPath::IsValidPathString(text) ? PXR_NS::SdfPath(text) : PXR_NS::SdfPath();
            if (!settings->referencePrimitivePath.IsAbsolutePath() || !settings->referencePrimitivePath.IsPrimPath()) {
                *errorMessage = tr("Reference Primitive Path \"%1\" is not an absolute prim path.").arg(QString::fromStdString(text)).toStdString();

                return false;
            }
        }
        settings->makeInstanceable = boolValue(node->_makeInstanceable, false);
        const char* const kinds[] = { "", "component", "group", "assembly", "subcomponent" };
        const int kind = choiceValue(node->_parentPrimitiveKind, 0);
        settings->parentPrimitiveKind = PXR_NS::TfToken(((kind >= 0) && (kind < 5)) ? kinds[kind] : "");
    }

    return true;
}

EffectInstance::RenderRoIRetCode
GeoToUSD::Implementation::gather(GeoToUSD* node,
                                 double frame,
                                 ViewIdx view,
                                 const ScenePayload* inputScene,
                                 const SceneEvaluationContext& inputContext,
                                 const NodeSettings& settings,
                                 RenderCancellation& cancel,
                                 Gathered* out,
                                 std::string* errorMessage) const
{
    const GeoUsdConvertOptions& options = settings.options;
    out->frame = frame;
    const EffectInstancePtr geometry = node->getInput(kGeoToUSDInputGeometry);
    if (geometry && geometry->producesGeometryData()) {
        const RenderRoIRetCode code = geometry->evaluateGeometry(EvaluateGeometryArgs(frame, view), &out->detail, errorMessage);
        if (code != eRenderRoIRetCodeOk) {
            return code;
        }
    }
    if (!out->detail) {
        out->detail = std::make_shared<const GeoDetail>();
    }
    if (cancel.check()) {
        return eRenderRoIRetCodeAborted;
    }
    if (!selectGeometry(out->detail, settings.group, settings.groupType, &out->detail, errorMessage)) {
        return eRenderRoIRetCodeFailed;
    }
    if (cancel.check()) {
        return eRenderRoIRetCodeAborted;
    }

    // A referenced layer is converted without the Scene input, which only tells what is on
    // the way to the prefix.
    const GeoUsdDetailPaths paths = settings.reference ? GeoUsdDetailPaths() : geoUsdDetailPaths(*out->detail, options);
    const EffectInstancePtr sceneInput = node->getInput(kGeoToUSDInputScene);
    if ((!settings.reference && paths.paths.empty()) || !sceneInput || !sceneInput->producesSceneData()) {
        if (!settings.reference) {
            out->missing = missingSources(paths, options, out->inputScene);
        }

        return eRenderRoIRetCodeOk;
    }

    std::optional<SceneWriteBarrier::ReadScope> read;
    ScenePayload evaluated;
    if (!inputScene) {
        read.emplace();
        const RenderRoIRetCode code = sceneInput->evaluateScene(EvaluateSceneArgs(frame, view, inputContext), &evaluated, errorMessage);
        if (code != eRenderRoIRetCodeOk) {
            return code;
        }
        inputScene = &evaluated;
    }
    if (!inputScene->isEmpty()) {
        std::vector<std::string> named;
        named.reserve(paths.paths.size() + paths.sourcePaths.size());
        for (const PXR_NS::SdfPath& path : paths.paths) {
            named.push_back(path.GetString());
        }
        for (const PXR_NS::SdfPath& path : paths.sourcePaths) {
            named.push_back(path.GetString());
        }
        for (const PXR_NS::SdfPath& path : paths.materialTargets) {
            named.push_back(path.GetString());
        }
        for (const PXR_NS::SdfPath& path : paths.readPrims) {
            named.push_back(path.GetString());
        }
        if (settings.reference) {
            named.push_back(options.rootPath.GetString());
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(*inputScene, SceneLoadSet::withPaths(inputContext.loadSet, named), errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the Scene input.").toStdString();
            }

            return eRenderRoIRetCodeFailed;
        }
        const AppInstancePtr app = node->getApp();
        const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
        const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(*inputScene, frame, fps));
        if (settings.reference) {
            out->referenceScene = geoUsdCaptureInputScene(stage, time, std::vector<PXR_NS::SdfPath>(), std::vector<PXR_NS::SdfPath> { options.rootPath });
        } else {
            std::vector<PXR_NS::SdfPath> transformOnly = paths.sourcePaths;
            transformOnly.insert(transformOnly.end(), paths.readPrims.begin(), paths.readPrims.end());
            out->inputScene = geoUsdCaptureInputScene(stage, time, paths.paths, transformOnly, paths.materialTargets, paths.siblingParents, paths.removedAttributes);
        }
    }
    if (!settings.reference) {
        out->missing = missingSources(paths, options, out->inputScene);
    }

    return cancel.check() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeOk;
} // GeoToUSD::Implementation::gather

void
GeoToUSD::Implementation::gatherFrames(GeoToUSD* node,
                                       const std::vector<double>& frames,
                                       ViewIdx view,
                                       const ScenePayload* given,
                                       double givenTime,
                                       const SceneEvaluationContext& inputContext,
                                       const NodeSettings& settings,
                                       bool reading,
                                       RenderCancellation& cancel,
                                       int alreadyGathered,
                                       std::vector<Gathered>* gathered,
                                       std::vector<RenderRoIRetCode>* codes,
                                       std::vector<std::string>* errors) const
{
    const std::function<void(double)> hook = frameGatheredHook();
    std::atomic<bool> failed(false);
    const auto gatherFrame = [&](int i) {
        if (i == alreadyGathered || failed.load(std::memory_order_relaxed)) {
            return;
        }
        SceneWriteBarrier::SharedReadScope shared(reading);
        // The Scene input's payload is evaluated at givenTime; other frames evaluate their own.
        const ScenePayload* input = (given && (frames[i] == givenTime)) ? given : nullptr;
        (*codes)[i] = gather(node, frames[i], view, input, inputContext, settings, cancel, &(*gathered)[i], &(*errors)[i]);
        if ((*codes)[i] != eRenderRoIRetCodeOk) {
            failed = true;
        } else if (hook) {
            hook(frames[i]);
        }
    };
    // An upstream expression a helper evaluates needs the GIL, which a script evaluating this
    // node may hold while it waits for the helpers.
    std::optional<PythonUnlockedWhileWaiting> unlocked;
    if (frames.size() > 1) {
        unlocked.emplace();
    }
    parallelForCancellable((int)frames.size(), appPTR ? appPTR->getNCPUsAvailableForEffect() : 1, cancel, gatherFrame);
}

bool
GeoToUSD::Implementation::convertFrames(const NodeSettings& settings,
                                        const std::vector<Gathered>& gathered,
                                        RenderCancellation& cancel,
                                        std::vector<std::unique_ptr<const GeoUsdConvert>>* converts,
                                        std::vector<PXR_NS::SdfPath>* matrixTransforms,
                                        std::vector<PXR_NS::SdfPath>* partialSubsets) const
{
    const int threads = appPTR ? appPTR->getNCPUsAvailableForEffect() : 1;
    converts->clear();
    converts->resize(gathered.size());
    parallelForCancellable((int)gathered.size(), threads, cancel, [&](int i) {
        if (isEmptyDetail(gathered[i].detail)) {
            return;
        }
        GeoUsdConvertOptions options = settings.options;
        options.inputScene = gathered[i].inputScene;
        options.aborted = [&cancel]() { return cancel.check(); };
        (*converts)[i].reset(new GeoUsdConvert(gathered[i].detail, options));
    });
    if (cancel.check()) {
        return false;
    }
    std::vector<const GeoUsdConvert*> frameConverts;
    const auto collectFrameConverts = [&]() {
        frameConverts.clear();
        for (const std::unique_ptr<const GeoUsdConvert>& convert : *converts) {
            frameConverts.push_back(convert.get());
        }
    };
    // A frame that leaves out a value matching the input would show the samples other frames
    // write, so a value written on any frame is written on every frame.
    collectFrameConverts();
    const std::vector<PXR_NS::SdfPath> keptValues = geoUsdRangeKeptValues(frameConverts);
    if (!keptValues.empty()) {
        parallelForCancellable((int)gathered.size(), threads, cancel, [&](int i) {
            if (!(*converts)[i] || ((*converts)[i]->keptValues() == keptValues)) {
                return;
            }
            GeoUsdConvertOptions options = settings.options;
            options.inputScene = gathered[i].inputScene;
            options.keptValues = keptValues;
            options.aborted = [&cancel]() { return cancel.check(); };
            (*converts)[i].reset(new GeoUsdConvert(gathered[i].detail, options));
        });
        if (cancel.check()) {
            return false;
        }
    }
    // The time samples of one prim share one xformOpOrder, so a transform that shears on any
    // frame is a matrix on every frame.
    collectFrameConverts();
    *matrixTransforms = geoUsdRangeMatrixTransforms(frameConverts);
    if (!matrixTransforms->empty()) {
        parallelForCancellable((int)gathered.size(), threads, cancel, [&](int i) {
            if (!(*converts)[i] || ((*converts)[i]->matrixTransforms() == *matrixTransforms)) {
                return;
            }
            GeoUsdConvertOptions options = settings.options;
            options.inputScene = gathered[i].inputScene;
            options.keptValues = keptValues;
            options.matrixTransforms = *matrixTransforms;
            options.aborted = [&cancel]() { return cancel.check(); };
            (*converts)[i].reset(new GeoUsdConvert(gathered[i].detail, options));
        });
        if (cancel.check()) {
            return false;
        }
    }
    std::map<PXR_NS::SdfPath, std::size_t> subsetFrames;
    std::size_t convertedFrames = 0;
    for (const std::unique_ptr<const GeoUsdConvert>& convert : *converts) {
        if (convert) {
            ++convertedFrames;
            for (const PXR_NS::SdfPath& path : convert->attributeSubsetPaths()) {
                ++subsetFrames[path];
            }
        }
    }
    partialSubsets->clear();
    for (const std::pair<const PXR_NS::SdfPath, std::size_t>& subset : subsetFrames) {
        if (subset.second < convertedFrames) {
            partialSubsets->push_back(subset.first);
        }
    }

    return true;
} // GeoToUSD::Implementation::convertFrames

PXR_NS::SdfLayerRefPtr
GeoToUSD::Implementation::sampleLayer(GeoToUSD* node,
                                      const NodeSettings& settings,
                                      const std::vector<double>& frames,
                                      const std::vector<double>& timeCodes,
                                      ViewIdx view,
                                      const std::function<bool()>& aborted,
                                      std::string* errorMessage) const
{
    if (frames.empty() || (frames.size() != timeCodes.size())) {
        *errorMessage = tr("The geometry was asked for at no frame.").toStdString();

        return PXR_NS::SdfLayerRefPtr();
    }
    RenderCancellation cancel(aborted);
    std::vector<Gathered> gathered(frames.size());
    std::vector<RenderRoIRetCode> codes(frames.size(), eRenderRoIRetCodeOk);
    std::vector<std::string> errors(frames.size());
    // A writer evaluates with the default context, every payload loaded.
    const SceneEvaluationContext inputContext = node->getSceneInputContext_public(kGeoToUSDInputScene, SceneEvaluationContext(), frames.front(), view);
    gatherFrames(node, frames, view, nullptr, 0., inputContext, settings, false, cancel, -1, &gathered, &codes, &errors);
    if (cancel.check()) {
        return PXR_NS::SdfLayerRefPtr();
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (codes[i] != eRenderRoIRetCodeOk) {
            *errorMessage = errors[i];
            if (errorMessage->empty()) {
                *errorMessage = tr("The geometry could not be evaluated at frame %1.").arg(frames[i]).toStdString();
            }

            return PXR_NS::SdfLayerRefPtr();
        }
    }
    const GeoVDBAbortFunc volumeAborted = [&cancel]() { return cancel.check(); };
    for (const Gathered& g : gathered) {
        if (!isEmptyDetail(g.detail) && !geoUsdEnsureVolumeFiles(*g.detail, settings.options, volumeAborted)) {
            return PXR_NS::SdfLayerRefPtr();
        }
    }
    std::vector<std::unique_ptr<const GeoUsdConvert>> converts;
    std::vector<PXR_NS::SdfPath> matrixTransforms;
    std::vector<PXR_NS::SdfPath> partialSubsets;
    if (!convertFrames(settings, gathered, cancel, &converts, &matrixTransforms, &partialSubsets)) {
        return PXR_NS::SdfLayerRefPtr();
    }
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("geotousd-samples");
    for (std::size_t i = 0; i < converts.size(); ++i) {
        if (converts[i] && !converts[i]->author(layer, PXR_NS::UsdTimeCode(timeCodes[i]), errorMessage)) {
            return PXR_NS::SdfLayerRefPtr();
        }
    }
    if (!authorFrameVisibility(layer, converts, timeCodes, errorMessage)) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return layer;
} // GeoToUSD::Implementation::sampleLayer

std::string
GeoToUSD::Implementation::settingsKey(const NodeSettings& settings) const
{
    // Every option is in the key: a layer is built once with the options registered for it.
    const GeoUsdConvertOptions& options = settings.options;
    ContentHasher h;
    h.appendString(options.rootPath.GetString());
    h.appendI64((std::int64_t)options.pathAttributes.size());
    for (const std::string& name : options.pathAttributes) {
        h.appendString(name);
    }
    h.appendBool(options.prefixAbsolutePaths);
    h.appendI64((std::int64_t)options.packedMode);
    h.appendI64((std::int64_t)options.otherPrimitives);
    h.appendBool(options.defineOnlyLeafPrimitives);
    h.appendI64((std::int64_t)options.mode);
    h.appendBool(options.deactivateRemovedPrimitives);
    h.appendBool(options.blockRemovedAttributes);
    h.appendI64((std::int64_t)options.packedUsdPrimitives);
    h.appendString(options.parentPrimitiveType.GetString());
    h.appendI64((std::int64_t)options.kindAuthoring);
    h.appendBool(options.adjustTransformsForInputHierarchy);
    h.appendDouble(options.defaultPointWidth);
    h.appendI64((std::int64_t)options.topology);
    h.appendBool(options.bindMaterials);
    h.appendString(options.attributes);
    h.appendString(options.indexedAttributes);
    h.appendString(options.booleanAttributes);
    h.appendString(options.assetPathAttributes);
    h.appendString(options.relationshipAttributes);
    h.appendString(options.setDefaultValueAttributes);
    h.appendBool(options.useXformCommonAPI);
    h.appendBool(options.polygonsAsSubdivision);
    h.appendString(options.subdivisionGroup);
    h.appendBool(options.reversePolygons);
    h.appendBool(options.setMissingWidths);
    h.appendBool(options.setDefaultPrim);
    h.appendString(options.constantAttributes);
    h.appendString(options.singleValueAttributes);
    h.appendString(options.subsetAttributes);
    h.appendBool(options.prefixSubsets);
    h.appendString(options.subsetGroups);
    h.appendString(options.customAttributes);
    h.appendBool(options.translateUvToSt);
    h.appendBool(settings.reference);

    return hexKey(h.finalize());
}

std::string
GeoToUSD::Implementation::layerKey(const NodeSettings& settings,
                                   bool timeKeyed,
                                   double frame,
                                   int view) const
{
    std::string name = settingsKey(settings);
    if (timeKeyed) {
        name += "-f" + frameKey(frame);
    }
    if (view >= 0) {
        name += "-v" + std::to_string(view);
    }

    return timeKeyed ? GeoLayers::sampledKey(instanceKey, name) : instanceKey + "-" + name;
}

bool
GeoToUSD::Implementation::sampledSettingsOf(const std::string& name,
                                            NodeSettings* settings)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    const std::map<std::string, NodeSettings>::const_iterator found = sampledSettings.find(name.substr(0, name.find('-')));
    if (found == sampledSettings.end()) {
        return false;
    }
    *settings = found->second;

    return true;
}

void
GeoToUSD::Implementation::setLayerSampler(GeoToUSD* node,
                                          const PXR_NS::SdfLayerRefPtr& layer,
                                          const NodeSettings& settings,
                                          bool withMetadata)
{
    std::vector<std::pair<PXR_NS::TfToken, PXR_NS::VtValue>> metadata;
    if (withMetadata) {
        const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
        for (const PXR_NS::TfToken& field : layer->ListFields(root)) {
            if ((field != PXR_NS::SdfChildrenKeys->PrimChildren) && (field != PXR_NS::SdfFieldKeys->SubLayers) && (field != PXR_NS::SdfFieldKeys->SubLayerOffsets)) {
                metadata.emplace_back(field, layer->GetField(root, field));
            }
        }
    }
    const std::weak_ptr<EffectInstance> weakNode = node->shared_from_this();
    GeoLayers::setLayerSampler(instanceKey, layer->GetIdentifier(), [weakNode, settings, metadata](const std::string& /*name*/, const std::vector<double>& frames, const std::vector<double>& timeCodes, int view, const std::function<bool()>& aborted, std::string* error) {
        const EffectInstancePtr effect = weakNode.lock();
        GeoToUSD* geo = dynamic_cast<GeoToUSD*>(effect.get());
        if (!geo) {
            *error = tr("The node serving the geometry is gone.").toStdString();

            return PXR_NS::SdfLayerRefPtr();
        }
        const PXR_NS::SdfLayerRefPtr sampled = geo->_imp->sampleLayer(geo, settings, frames, timeCodes, ViewIdx(view), aborted, error);
        if (sampled) {
            const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
            for (const std::pair<PXR_NS::TfToken, PXR_NS::VtValue>& field : metadata) {
                if (!sampled->HasField(root, field.first)) {
                    sampled->SetField(root, field.first, field.second);
                }
            }
        }

        return sampled;
    });
}

bool
GeoToUSD::Implementation::serve(GeoToUSD* node,
                                const std::string& key,
                                const NodeSettings& settings,
                                bool timeKeyed,
                                const Gathered& gathered,
                                bool mayRefresh,
                                PXR_NS::SdfLayerRefPtr* layer,
                                bool* current,
                                std::string* errorMessage)
{
    const GeoUsdConvertOptions& options = settings.options;
    const std::string identifier = GeoLayers::identifier(key, options.rootPath.GetString(), packedModeArgument(options.packedMode));
    const U64 detailHash = gathered.detail->contentHash();
    const U64 sceneHash = inputSceneHash(gathered.inputScene);
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        Entry& entry = entries[key];
        entry.timeKeyed = timeKeyed;
        entry.lastUse = ++useCount;
        if (!entry.slot) {
            entry.slot = std::make_shared<Slot>();
            GeoLayers::setConvertOptions(key, options);
            const std::weak_ptr<Slot> weakSlot = entry.slot;
            GeoLayers::setProvider(key, [weakSlot]() {
                const std::shared_ptr<Slot> slot = weakSlot.lock();
                if (!slot) {
                    return GeoDetailConstPtr();
                }
                std::lock_guard<std::mutex> slotLock(slot->mutex);

                return slot->detail;
            });
        }
        {
            std::lock_guard<std::mutex> slotLock(entry.slot->mutex);
            entry.slot->detail = gathered.detail;
        }
        const GeoUsdInputSceneConstPtr served = GeoLayers::currentInputScene(key);
        if ((!served != !gathered.inputScene) || (inputSceneHash(served) != sceneHash)) {
            GeoLayers::setInputScene(key, gathered.inputScene);
        }
        // A time-keyed layer holds one frame; a writer asks the sampler for the frames it writes.
        // The settings are replaced on every serve: the key leaves out some, such as the group,
        // that change what the layer holds.
        if (timeKeyed) {
            entry.settings = settingsKey(settings);
            sampledSettings[entry.settings] = settings;
            lastSampledSettings = entry.settings;
            if (!samplerSet) {
                samplerSet = true;
                const std::weak_ptr<EffectInstance> weakNode = node->shared_from_this();
                GeoLayers::setSampler(instanceKey, [weakNode](const std::string& name, const std::vector<double>& frames, const std::vector<double>& timeCodes, int view, const std::function<bool()>& aborted, std::string* error) {
                    const EffectInstancePtr effect = weakNode.lock();
                    GeoToUSD* geo = dynamic_cast<GeoToUSD*>(effect.get());
                    if (!geo) {
                        *error = tr("The node serving the geometry is gone.").toStdString();

                        return PXR_NS::SdfLayerRefPtr();
                    }
                    NodeSettings sampled;
                    if (!geo->_imp->sampledSettingsOf(name, &sampled)) {
                        *error = tr("The node serving the geometry has changed its settings since the scene was evaluated.").toStdString();

                        return PXR_NS::SdfLayerRefPtr();
                    }

                    return geo->_imp->sampleLayer(geo, sampled, frames, timeCodes, ViewIdx(view), aborted, error);
                });
            }
        }

        if (!entry.layer) {
            entry.identifier = identifier;
            // Open already when a payload outlived this node's entry: what it converts is unknown.
            entry.layer = PXR_NS::SdfLayer::Find(identifier);
            if (!entry.layer) {
                entry.layer = PXR_NS::SdfLayer::FindOrOpen(identifier);
                if (!entry.layer) {
                    *errorMessage = tr("USD could not open the geometry layer %1.").arg(QString::fromStdString(identifier)).toStdString();
                    entries.erase(key);
                    GeoLayers::removeProvider(key);

                    return false;
                }
                entry.detailHash = detailHash;
                entry.sceneHash = sceneHash;
                *current = true;
            } else {
                *current = false;
            }
        } else {
            *current = (entry.detailHash == detailHash) && (entry.sceneHash == sceneHash);
        }
        *layer = entry.layer;
        prune();
    }
    if (*current || !mayRefresh) {
        return true;
    }

    std::lock_guard<std::mutex> refreshLock(refreshMutex);
    bool refreshed = false;
    std::string refreshError;
    U64 servedDetailHash = 0;
    U64 servedSceneHash = 0;
    const bool ran = SceneWriteBarrier::runExclusive([&]() {
        refreshed = GeoLayers::refresh(identifier, &refreshError);
        const GeoDetailConstPtr served = GeoLayers::currentDetail(key);
        servedDetailHash = served ? served->contentHash() : 0;
        servedSceneHash = inputSceneHash(GeoLayers::currentInputScene(key));
    },
                                                     errorMessage);
    if (!ran) {
        return false;
    }
    if (!refreshed) {
        *errorMessage = refreshError;

        return false;
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        std::map<std::string, Entry>::iterator found = entries.find(key);
        if (found != entries.end()) {
            found->second.detailHash = servedDetailHash;
            found->second.sceneHash = servedSceneHash;
        }
    }
    *current = (servedDetailHash == detailHash) && (servedSceneHash == sceneHash);

    return true;
} // GeoToUSD::Implementation::serve

EffectInstance::RenderRoIRetCode
GeoToUSD::prepareSceneSources(const EvaluateSceneArgs& args,
                              std::string* /*errorMessage*/)
{
    const NodePtr node = getNode();
    NodeSettings settings;
    std::string error;
    if (!node || node->isNodeDisabled() || !_imp->readSettings(this, &settings, &error)) {
        return eRenderRoIRetCodeOk;
    }

    RenderCancellation cancel(this);
    const GeoVDBAbortFunc aborted = [&cancel]() { return cancel.check(); };
    // Every evaluation, a memoized one too, marks its volume files used and puts back those the
    // disk cache dropped, so the layer never names a file that is gone.
    if (settings.copy) {
        const EffectInstancePtr geometry = getInput(kGeoToUSDInputGeometry);
        GeoDetailConstPtr detail;
        std::string ignored;
        if (geometry && geometry->producesGeometryData() && (geometry->evaluateGeometry(EvaluateGeometryArgs(args.time, args.view), &detail, &ignored) == eRenderRoIRetCodeOk) && detail
            && selectGeometry(detail, settings.group, settings.groupType, &detail, &ignored) && !geoUsdEnsureVolumeFiles(*detail, settings.options, aborted)) {
            return eRenderRoIRetCodeAborted;
        }

        return cancel.check() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeOk;
    }

    Gathered gathered;
    const RenderRoIRetCode code = _imp->gather(this, args.time, args.view, nullptr, getSceneInputContext_public(kGeoToUSDInputScene, args.context, args.time, args.view), settings, cancel, &gathered, &error);
    if (code == eRenderRoIRetCodeAborted) {
        return code;
    }
    // renderScene() reports what failed here, and copies a layer this could not refresh.
    if ((code != eRenderRoIRetCodeOk) || isEmptyDetail(gathered.detail)) {
        return eRenderRoIRetCodeOk;
    }
    if (!geoUsdEnsureVolumeFiles(*gathered.detail, settings.options, aborted)) {
        return eRenderRoIRetCodeAborted;
    }
    const bool timeKeyed = isFrameVaryingOrAnimated_Recursive();
    PXR_NS::SdfLayerRefPtr layer;
    bool current = false;
    (void)_imp->serve(this, _imp->layerKey(settings, timeKeyed, args.time, layerView(*this, args.view)), settings, timeKeyed, gathered, true, &layer, &current, &error);

    return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeOk;
}

bool
GeoToUSD::selectGeometry(const GeoDetailConstPtr& detail,
                         const std::string& group,
                         std::optional<GeoSelectionClassEnum> groupType,
                         GeoDetailConstPtr* selected,
                         std::string* error)
{
    *selected = detail;
    if (!detail) {
        return true;
    }
    const GeoDetail& d = *detail;
    GeoGroupSelection selection;
    if (!geoResolveGroupSelection(d, group, groupType, kGroupRules, &selection, error)) {
        return false;
    }
    if (selection.everything()) {
        return true;
    }

    const GeoElementMask primitives = selection.primitives(d);
    GeoElementMask points = geoPromotePrimitivesToPoints(d, primitives);
    // A selected point of a primitive that is dropped would otherwise come out as a loose point.
    const GeoElementMask picked = selection.points(d);
    GeoElementMask used(d.elementOffsetSize(eGeoAttribClassPoint), 0);
    d.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const GeoOffset p = d.vertexPoint(v);
        if ((p >= 0) && (std::size_t(p) < used.size())) {
            used[std::size_t(p)] = 1;
        }
    });
    points.resize(std::max(points.size(), picked.size()), 0);
    for (std::size_t p = 0; p < picked.size() && p < used.size(); ++p) {
        if (picked[p] && !used[p]) {
            points[p] = 1;
        }
    }

    const auto dropped = [](const GeoIndexMap& map, const GeoElementMask& kept) {
        std::vector<GeoOffset> offsets;
        map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            if ((std::size_t(offset) >= kept.size()) || !kept[std::size_t(offset)]) {
                offsets.push_back(offset);
            }
        });

        return offsets;
    };
    const std::vector<GeoOffset> droppedPrimitives = dropped(d.primitiveMap(), primitives);
    const std::vector<GeoOffset> droppedPoints = dropped(d.pointMap(), points);
    if (droppedPrimitives.empty() && droppedPoints.empty()) {
        return true;
    }
    GeoDetailBuilder builder(d);
    if (!droppedPrimitives.empty()) {
        builder.deletePrimitives(droppedPrimitives, false);
    }
    if (!droppedPoints.empty()) {
        builder.deletePoints(droppedPoints, eGeoPointDeleteKeepReferenced);
    }
    *selected = std::make_shared<const GeoDetail>(builder.finish());

    return true;
} // GeoToUSD::selectGeometry

void
GeoToUSD::setFrameGatheredHookForTests(const std::function<void(double frame)>& hook)
{
    std::lock_guard<std::mutex> lock(frameGatheredHookMutex);
    frameGatheredHookStorage = hook;
}

StatusEnum
GeoToUSD::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* errorMessage)
{
    NodeSettings settings;
    if (!_imp->readSettings(this, &settings, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const ScenePayload upstream = args.getInputScene(kGeoToUSDInputScene);

    const auto sampleFrames = [&]() {
        const AppInstancePtr app = getApp();
        double first = args.time;
        double last = args.time;
        if (app && app->getProject()) {
            app->getProject()->getFrameRange(&first, &last);
        }
        SceneLayerEdit range;
        range.firstFrame = first;
        range.lastFrame = last;

        return SceneNodeAuthoring::getSampleFrames(range);
    };
    std::vector<double> frames;
    if (settings.timeSamples) {
        frames = sampleFrames();
    } else {
        frames.push_back(args.time);
    }

    std::vector<Gathered> gathered;
    std::vector<RenderRoIRetCode> codes;
    std::vector<std::string> errors;
    RenderCancellation cancel(this);
    // This render's evaluation holds a ReadScope that the helpers read under.
    const bool reading = SceneWriteBarrier::isReadingOnThisThread();
    const SceneEvaluationContext& inputContext = args.getInputContext(kGeoToUSDInputScene);
    const auto gatherFrames = [&](int alreadyGathered) {
        _imp->gatherFrames(this, frames, args.view, &upstream, args.time, inputContext, settings, reading, cancel, alreadyGathered, &gathered, &codes, &errors);
    };
    gathered.assign(frames.size(), Gathered());
    codes.assign(frames.size(), eRenderRoIRetCodeOk);
    errors.assign(frames.size(), std::string());
    gatherFrames(-1);
    // Whether the geometry varies with time is only known once its nodes have rendered.
    if (!cancel.check() && settings.copy && (settings.authorTimeSamples == (int)eAuthorTimeSamplesIfTimeDependent) && !settings.timeSamples && (codes.front() == eRenderRoIRetCodeOk) && isFrameVaryingOrAnimated_Recursive()) {
        settings.timeSamples = true;
        Gathered current = std::move(gathered.front());
        frames = sampleFrames();
        gathered.assign(frames.size(), Gathered());
        codes.assign(frames.size(), eRenderRoIRetCodeOk);
        errors.assign(frames.size(), std::string());
        const auto at = std::find(frames.begin(), frames.end(), args.time);
        int reused = -1;
        if (at != frames.end()) {
            reused = int(at - frames.begin());
            gathered[std::size_t(reused)] = std::move(current);
        }
        gatherFrames(reused);
    }
    if (cancel.check()) {
        return eStatusFailed;
    }
    std::vector<std::string> missing;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (codes[i] != eRenderRoIRetCodeOk) {
            if (codes[i] == eRenderRoIRetCodeFailed) {
                *errorMessage = errors[i];
                if (errorMessage->empty()) {
                    *errorMessage = tr("The geometry could not be evaluated.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);
            }

            return eStatusFailed;
        }
    }
    {
        const GeoVDBAbortFunc aborted = [&cancel]() { return cancel.check(); };
        for (const Gathered& g : gathered) {
            if (!isEmptyDetail(g.detail) && !geoUsdEnsureVolumeFiles(*g.detail, settings.options, aborted)) {
                return eStatusFailed;
            }
        }
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        for (const std::string& path : gathered[i].missing) {
            if (std::find(missing.begin(), missing.end(), path) == missing.end()) {
                missing.push_back(path);
            }
        }
    }

    // After the gather: rendering the geometry can tell its nodes that it does not vary after all.
    const bool timeKeyed = isFrameVaryingOrAnimated_Recursive();
    bool copy = settings.copy;
    PXR_NS::SdfLayerRefPtr geoLayer;
    std::string identifier;
    if (!copy && !isEmptyDetail(gathered.front().detail)) {
        bool current = false;
        if (!_imp->serve(this, _imp->layerKey(settings, timeKeyed, args.time, layerView(*this, args.view)), settings, timeKeyed, gathered.front(), false, &geoLayer, &current, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (current) {
            identifier = geoLayer->GetIdentifier();
        } else {
            // Opened by an evaluation that skipped the refresh (one called while a scene was
            // being read): this evaluation copies rather than serve a stale layer.
            copy = true;
            geoLayer = PXR_NS::SdfLayerRefPtr();
        }
    }
    // A reference needs a layer to point at: a stale served layer is replaced by a copy in an
    // anonymous layer of its own.
    const bool referenceCopy = settings.reference && copy && !isEmptyDetail(gathered.front().detail);

    std::vector<std::unique_ptr<const GeoUsdConvert>> converts;
    std::vector<PXR_NS::SdfPath> matrixTransforms;
    // The attribute subsets some frames of the range lack: their indices hold over those frames.
    std::vector<PXR_NS::SdfPath> partialSubsets;
    std::vector<std::string> sheared;
    std::vector<std::string> volumeNotes;
    std::vector<std::string> volumeFailures;
    const auto noteSheared = [&](const GeoUsdConvert& convert) {
        for (const PXR_NS::SdfPath& path : convert.shearedInstances()) {
            if (std::find(sheared.begin(), sheared.end(), path.GetString()) == sheared.end()) {
                sheared.push_back(path.GetString());
            }
        }
        for (const std::string& note : convert.volumeNotes()) {
            if (std::find(volumeNotes.begin(), volumeNotes.end(), note) == volumeNotes.end()) {
                volumeNotes.push_back(note);
            }
        }
        for (const std::string& failure : convert.volumeWriteFailures()) {
            if (std::find(volumeFailures.begin(), volumeFailures.end(), failure) == volumeFailures.end()) {
                volumeFailures.push_back(failure);
            }
        }
    };
    if (copy) {
        if (!_imp->convertFrames(settings, gathered, cancel, &converts, &matrixTransforms, &partialSubsets)) {
            return eStatusFailed;
        }
        for (const std::unique_ptr<const GeoUsdConvert>& convert : converts) {
            if (convert) {
                noteSheared(*convert);
            }
        }
    }
    const std::shared_ptr<const GeoUsdConvert> served = geoLayer ? geoLayerConvert(geoLayer) : std::shared_ptr<const GeoUsdConvert>();
    if (served) {
        noteSheared(*served);
        if (settings.options.useXformCommonAPI) {
            matrixTransforms = served->matrixTransforms();
        }
    }
    const GeoUsdConvert* reported = served.get();
    for (std::size_t i = 0; !reported && (i < converts.size()); ++i) {
        if (converts[i] && (gathered[i].frame == args.time)) {
            reported = converts[i].get();
        }
    }
    if (!reported && !converts.empty()) {
        reported = converts.front().get();
    }
    if (referenceCopy && converts.front()) {
        geoLayer = PXR_NS::SdfLayer::CreateAnonymous("geotousd");
        if (!converts.front()->author(geoLayer, PXR_NS::UsdTimeCode::Default(), errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }

    ContentHasher facts;
    facts.appendBool(copy);
    facts.appendI64((std::int64_t)settings.options.topology);
    facts.appendBool(settings.options.bindMaterials);
    facts.appendString(settings.options.attributes);
    facts.appendString(settings.options.indexedAttributes);
    facts.appendString(settings.options.booleanAttributes);
    facts.appendString(settings.options.assetPathAttributes);
    facts.appendString(settings.options.relationshipAttributes);
    facts.appendString(settings.options.setDefaultValueAttributes);
    facts.appendBool(settings.options.useXformCommonAPI);
    facts.appendBool(settings.options.polygonsAsSubdivision);
    facts.appendString(settings.options.subdivisionGroup);
    facts.appendBool(settings.options.reversePolygons);
    facts.appendBool(settings.options.setMissingWidths);
    facts.appendDouble(settings.options.defaultPointWidth);
    facts.appendBool(settings.options.setDefaultPrim);
    facts.appendString(settings.options.constantAttributes);
    facts.appendString(settings.options.singleValueAttributes);
    facts.appendString(settings.options.subsetAttributes);
    facts.appendBool(settings.options.prefixSubsets);
    facts.appendString(settings.options.subsetGroups);
    facts.appendString(settings.options.customAttributes);
    facts.appendBool(settings.options.translateUvToSt);
    facts.appendString(identifier);
    facts.appendBool(settings.reference);
    if (settings.reference) {
        facts.appendI64((std::int64_t)settings.referenceType);
        facts.appendI64((std::int64_t)settings.referencePrimitive);
        facts.appendString(settings.referencePrimitivePath.GetString());
        facts.appendBool(settings.makeInstanceable);
        facts.appendString(settings.parentPrimitiveKind.GetString());
        facts.appendString(settings.options.parentPrimitiveType.GetString());
        facts.appendString(settings.options.rootPath.GetString());
        facts.appendU64(gathered.front().referenceScene ? gathered.front().referenceScene->hash : 0);
    }
    if (copy) {
        for (const Gathered& g : gathered) {
            facts.appendDouble(g.frame);
            facts.appendU64(g.detail->contentHash());
            facts.appendU64(inputSceneHash(g.inputScene));
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = settings.timeSamples;

    // Outside the author callback, which the scene-layer memo skips when nothing changed.
    std::string referenceWarning;
    if (settings.reference && geoLayer && (settings.referencePrimitive == eReferencePrimitiveDefault) && !geoLayer->HasDefaultPrim()) {
        referenceWarning = tr("Reference Primitive is Default, but the geometry's layer has no default prim, so the "
                              "reference brings nothing in.")
                               .toStdString();
    }
    const auto authorReference = [&](const SceneLayerEdit& edit) {
        const PXR_NS::SdfPath& prefix = settings.options.rootPath;
        const GeoUsdInputScene* scene = gathered.front().referenceScene.get();
        PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, prefix);
        if (!prim) {
            return false;
        }
        for (PXR_NS::SdfPath at = prefix; at != PXR_NS::SdfPath::AbsoluteRootPath(); at = at.GetParentPath()) {
            if (scene && scene->find(at)) {
                continue;
            }
            PXR_NS::SdfPrimSpecHandle spec = edit.layer->GetPrimAtPath(at);
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
            if (at != prefix) {
                if (!settings.options.parentPrimitiveType.IsEmpty()) {
                    spec->SetTypeName(settings.options.parentPrimitiveType.GetString());
                }
                if (!settings.parentPrimitiveKind.IsEmpty()) {
                    spec->SetKind(settings.parentPrimitiveKind);
                }
            }
        }
        if (settings.makeInstanceable) {
            prim->SetInstanceable(true);
        }
        PXR_NS::SdfPath target;
        switch (settings.referencePrimitive) {
        case eReferencePrimitiveSpecific:
            target = settings.referencePrimitivePath;
            break;
        case eReferencePrimitiveDefault:
            break;
        case eReferencePrimitiveAutomatic: {
            // The geometry is converted under the prefix, so the prefix prim is the branch to
            // bring in; a root prim of a nested prefix would nest it a second time below itself.
            if (geoLayer->GetPrimAtPath(prefix)) {
                target = prefix;
                break;
            }
            for (const PXR_NS::SdfPrimSpecHandle& root : geoLayer->GetRootPrims()) {
                if (target.IsEmpty()) {
                    target = root->GetPath();
                }
                if (root->GetTypeName() == PXR_NS::TfToken("Xform")) {
                    target = root->GetPath();
                    break;
                }
            }
            break;
        }
        }
        const std::string asset = geoLayer->GetIdentifier();
        const bool stronger = (settings.referenceType == eReferenceTypeStrongerPayload) || (settings.referenceType == eReferenceTypeStrongerReference);
        if ((settings.referenceType == eReferenceTypeWeakerPayload) || (settings.referenceType == eReferenceTypeStrongerPayload)) {
            const PXR_NS::SdfPayload payload(asset, target);
            if (stronger) {
                prim->GetPayloadList().Prepend(payload);
            } else {
                prim->GetPayloadList().Append(payload);
            }
        } else {
            const PXR_NS::SdfReference reference(asset, target);
            if (stronger) {
                prim->GetReferenceList().Prepend(reference);
            } else {
                prim->GetReferenceList().Append(reference);
            }
        }
        if (edit.dependencies) {
            std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
            dependencies->layers.push_back(geoLayer);
            *edit.dependencies = dependencies;
        }

        return true;
    };
    const auto author = [&](const SceneLayerEdit& edit, std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        if (settings.reference) {
            if (geoLayer && !authorReference(edit)) {
                *error = tr("The prim %1 could not be authored.").arg(QString::fromStdString(settings.options.rootPath.GetString())).toStdString();

                return false;
            }

            return true;
        }
        if (!copy) {
            if (geoLayer) {
                edit.layer->InsertSubLayerPath(identifier);
                if (edit.dependencies) {
                    std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
                    dependencies->layers.push_back(geoLayer);
                    *edit.dependencies = dependencies;
                }
            }

            return true;
        }
        std::vector<double> timeCodes;
        for (std::size_t i = 0; i < gathered.size(); ++i) {
            const PXR_NS::UsdTimeCode time = settings.timeSamples ? SceneNodeAuthoring::frameToTimeCode(edit, gathered[i].frame) : PXR_NS::UsdTimeCode::Default();
            timeCodes.push_back(time.GetValue());
            if (converts[i] && !converts[i]->author(edit.layer, time, error)) {
                return false;
            }
        }

        return !settings.timeSamples || authorFrameVisibility(edit.layer, converts, timeCodes, error);
    };
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    // Copied geometry holds the frames of the project range, or one frame of a time-keyed layer
    // too stale to serve; a writer asks the sampler for the frames it writes.
    if (copy && (settings.timeSamples || (!settings.copy && timeKeyed))) {
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(*outputScene);
        if (!layers.empty() && layers.back().layer) {
            if (!settings.reference) {
                _imp->setLayerSampler(this, layers.back().layer, settings, true);
            } else if (layers.back().dependencies && !layers.back().dependencies->layers.empty() && layers.back().dependencies->layers.front()) {
                // A memoized layer references the copy it was authored with, not this render's.
                _imp->setLayerSampler(this, layers.back().dependencies->layers.front(), settings, false);
            }
        }
    }

    const std::vector<PXR_NS::SdfPath> noPaths;
    const std::vector<PXR_NS::SdfPath>& overlaysWithoutPrim = reported ? reported->overlaysWithoutPrim() : noPaths;
    const std::vector<PXR_NS::SdfPath>& droppedTopology = reported ? reported->droppedTopology() : noPaths;
    const bool warn = !missing.empty() || !sheared.empty() || !matrixTransforms.empty() || !partialSubsets.empty() || !overlaysWithoutPrim.empty() || !referenceWarning.empty() || !droppedTopology.empty() || !volumeFailures.empty();
    QString message;
    const auto section = [&](const QString& heading) {
        if (!message.isEmpty()) {
            message += QString::fromUtf8("\n");
        }
        message += heading;
    };
    if (reported && (reported->partitionCount() > 0)) {
        // Where the geometry went, so a path or mode mistake shows without inspecting the stage.
        const std::size_t kListed = 20;
        const std::size_t count = reported->partitionCount();
        section(tr("Prims written:"));
        for (std::size_t i = 0; (i < count) && (i < kListed); ++i) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(reported->partitionPath(i).GetString()) + QString::fromUtf8("  ") + (reported->isPartitionOverlay(i) ? tr("overlaid") : tr("defined"));
        }
        if (count > kListed) {
            message += QString::fromUtf8("\n  ") + tr("and %1 more").arg((qulonglong)(count - kListed));
        }
    }
    if (reported && !reported->newGeometryPlacements().empty()) {
        // Unsourced geometry follows the frame of the root it lands under, so say which one each got.
        section(tr("Geometry not read from USD:"));
        for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& placed : reported->newGeometryPlacements()) {
            const QString where = placed.second.IsEmpty() ? tr("in world space")
                                                          : tr("in the frame of %1").arg(QString::fromStdString(placed.second.GetString()));
            message += QString::fromUtf8("\n  ") + QString::fromStdString(placed.first.GetString()) + QString::fromUtf8("  ") + where;
        }
    }
    if (reported && !reported->deactivatedPrims().empty()) {
        section(tr("Read from these prims, but no geometry goes back to them, so they are deactivated:"));
        for (const PXR_NS::SdfPath& path : reported->deactivatedPrims()) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path.GetString());
        }
    }
    if (!overlaysWithoutPrim.empty()) {
        section(tr("Overlaid, but not in the Scene input, so not drawn:"));
        for (const PXR_NS::SdfPath& path : overlaysWithoutPrim) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path.GetString());
        }
    }
    if (!droppedTopology.empty()) {
        section(tr("Topology Attributes is None, but the topology differs from the Scene input's, so its counts no "
                   "longer match these points:"));
        for (const PXR_NS::SdfPath& path : droppedTopology) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path.GetString());
        }
    }
    if (!missing.empty()) {
        if (settings.options.otherPrimitives == eGeoUsdOtherDefine) {
            section(tr("Not in the Scene input, so not overridden (geometry read from these paths goes under "
                       "the Path Prefix):"));
        } else {
            section(tr("Not in the Scene input, so not overridden:"));
        }
        for (const std::string& path : missing) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path);
        }
    }
    if (!sheared.empty()) {
        section(tr("Sheared packed geometry, written as native instances because a point instancer cannot hold "
                   "shear:"));
        for (const std::string& path : sheared) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path);
        }
    }
    if (!matrixTransforms.empty()) {
        section(tr("Use Xform Common API is on, but these transforms shear on at least one frame, so they are written "
                   "as matrices on every frame:"));
        const std::size_t kListed = 20;
        for (std::size_t i = 0; (i < matrixTransforms.size()) && (i < kListed); ++i) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(matrixTransforms[i].GetString());
        }
        if (matrixTransforms.size() > kListed) {
            message += QString::fromUtf8("\n  ") + tr("and %1 more").arg((qulonglong)(matrixTransforms.size() - kListed));
        }
    }
    if (!partialSubsets.empty()) {
        section(tr("Subset Attributes values differ between frames. These subsets are missing on some frames, where "
                   "they keep faces from another frame:"));
        for (const PXR_NS::SdfPath& path : partialSubsets) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(path.GetString());
        }
    }
    if (!referenceWarning.empty()) {
        section(QString::fromStdString(referenceWarning));
    }
    for (const std::vector<std::string>* notes : { &volumeFailures, &volumeNotes }) {
        for (const std::string& note : *notes) {
            section(QString::fromStdString(note));
        }
    }
    if (message.isEmpty()) {
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (warn) {
        setPersistentMessage(eMessageTypeWarning, message.toStdString());
    } else if (const NodePtr node = getNode()) {
        node->setQuietInfoMessage(message.toStdString());
    }

    return eStatusOK;
} // GeoToUSD::renderScene

NATRON_NAMESPACE_EXIT

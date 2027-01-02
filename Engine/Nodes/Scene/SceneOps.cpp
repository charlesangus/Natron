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

#include "SceneOps.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <ostream>
#include <set>
#include <streambuf>
#include <string>
#include <unordered_map>
#include <vector>

#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/usd/sdf/layerTree.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/payload.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usdGeom/boundable.h>
#include <pxr/usd/usdGeom/modelAPI.h>

#include <QCoreApplication>
#include <QThread>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneComposedCopy.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/ScenePredicates.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"

NATRON_NAMESPACE_ENTER

namespace {
thread_local U64 s_layersAuthoredOnThread = 0;

// A property under one of an input's roots whose composed targets leave that root.
struct InputLink {
    PXR_NS::SdfPath property;
    std::vector<PXR_NS::SdfPath> targets;
    bool isConnection = false;
    bool custom = false;
    PXR_NS::SdfVariability variability = PXR_NS::SdfVariabilityUniform;
    PXR_NS::SdfValueTypeName typeName;
};

// A prim of an input a graft layer references, and the path it references it at.
struct GraftEntry {
    PXR_NS::SdfPath source;
    PXR_NS::SdfPath grafted;
    PXR_NS::SdfLayerOffset offset;
    bool passedThrough = false;
};

// One input of a re-parenting node, as last grafted.
struct GraftSlot {
    ScenePayload input;
    // Whether the reads below are of the input's roots (reparentRoots()), or of the prims of
    // requestedSources (graftPrims()), of which foundSources are defined.
    bool readsRoots = true;
    std::vector<PXR_NS::SdfPath> requestedSources;
    std::vector<PXR_NS::SdfPath> foundSources;
    // graftPrims(): whether a link points into the passThroughRoot the input defines.
    bool passThroughLinked = false;
    // graftPrims(): whether the passThroughRoot passes through even when no link points into it.
    bool passThroughForced = false;
    // The input's root prim names, in the composed stage's order.
    std::vector<std::string> rootNames;
    // The properties under the read prims whose composed targets leave them: for roots, those of
    // the link index.
    std::vector<InputLink> links;
    // What the graft layer references, in authoring order.
    std::vector<GraftEntry> grafts;
    // Whether the graft layer authors the input's stage metadata.
    bool carryMetadata = true;
    // The timeCodesPerSecond a graft layer not carrying its input's metadata authors, the
    // consumer's, or 0 for none.
    double timeCodesPerSecond = 0.;
    // Sublayers input's stack; created once the input has roots.
    PXR_NS::SdfLayerRefPtr wrapper;
    std::string destinationPath;
    // The root left at its own path rather than grafted, empty for none.
    std::string passThroughRoot;
    // Whether the input's passThroughRoot holds a UsdGeomGprim; checked when the input has it.
    bool passThroughHoldsGprim = false;
    // The name each root is grafted under, index for index with rootNames; a passed-through
    // root keeps its own.
    std::vector<std::string> childNames;
    // graftPrims(): SceneGraftPrimsArgs::keepUnmappedTargets.
    bool keepUnmappedTargets = false;
    // Null layer for an input without roots.
    SceneLayerEntry graft;
    // The load set rootNames, links and passThroughHoldsGprim were read on.
    SceneLoadSetPtr loadSet;
    // Where a load set change can change the reads of rootNames and links, and of
    // passThroughHoldsGprim, given to every evaluation reusing them.
    std::vector<std::string> readReach;
    std::vector<std::string> passThroughReach;
};

// Evaluation contexts a node keeps a layer for at once: the renders' and a few viewers'.
const std::size_t kSceneLayerMemoSlots = 4;

// What reparentRoots() last grafted for one evaluation context.
struct GraftContext {
    U64 context = 0;
    // The inputs of the context's last successful reparentRoots(), in input order.
    std::vector<GraftSlot> slots;
    ScenePayload output;
};
} // anonymous namespace

struct SceneGraftMemo::State {
    std::mutex mutex;
    std::string structurePath;
    std::string structureDestinationType;
    std::string structureAncestorType;
    SceneLayerEntry structure;
    SceneLayerMemo overrides;
    // Most recently used first, at most kSceneLayerMemoSlots.
    std::list<GraftContext> contexts;
    U64 graftLayerAuthorCount = 0;
    U64 inputReadCount = 0;

    struct MaterialSlot {
        ScenePayload material;
        SceneLoadSetPtr loadSet;
        U64 graftsKey = 0;
        SceneGraftMemo::FoundMaterial found;
    };
    // Most recently used first, at most kSceneLayerMemoSlots.
    std::list<MaterialSlot> materials;
    U64 materialSearchCount = 0;

    struct LightFilterSlot {
        ScenePayload input;
        SceneLoadSetPtr loadSet;
        SceneGraftMemo::FoundLightFilters found;
    };
    // Most recently used first, at most kSceneLayerMemoSlots for each input of the graft.
    std::list<LightFilterSlot> lightFilters;
    U64 lightFilterSearchCount = 0;

    GraftContext* find(U64 context)
    {
        for (GraftContext& entry : contexts) {
            if (entry.context == context) {
                return &entry;
            }
        }

        return nullptr;
    }

    // The entry of context, moved first, or a new one there, evicting the least recently used.
    GraftContext& use(U64 context)
    {
        for (std::list<GraftContext>::iterator it = contexts.begin(); it != contexts.end(); ++it) {
            if (it->context == context) {
                contexts.splice(contexts.begin(), contexts, it);

                return contexts.front();
            }
        }
        contexts.push_front(GraftContext());
        contexts.front().context = context;
        if (contexts.size() > kSceneLayerMemoSlots) {
            contexts.pop_back();
        }

        return contexts.front();
    }
};

namespace {
// The root prim path lies under, or the empty path when it lies under none.
PXR_NS::SdfPath
rootPrimOf(const PXR_NS::SdfPath& path)
{
    PXR_NS::SdfPath prim = path.StripAllVariantSelections().GetPrimPath();

    if (!prim.IsAbsolutePath()) {
        return PXR_NS::SdfPath();
    }
    while (prim.IsPrimPath() && !prim.IsRootPrimPath()) {
        prim = prim.GetParentPath();
    }

    return prim.IsRootPrimPath() ? prim : PXR_NS::SdfPath();
}

bool
leavesRoot(const PXR_NS::SdfPath& property,
           const std::vector<PXR_NS::SdfPath>& targets)
{
    const PXR_NS::SdfPath root = rootPrimOf(property);

    for (const PXR_NS::SdfPath& target : targets) {
        if (root.IsEmpty() || (rootPrimOf(target) != root)) {
            return true;
        }
    }

    return false;
}

void
appendLayerLinks(const PXR_NS::SdfLayerRefPtr& layer,
                 SceneLinkIndex* links)
{
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&layer, links](const PXR_NS::SdfPath& path) {
        if (!path.IsPrimPropertyPath()) {
            return;
        }
        PXR_NS::SdfPathListOp listOp;
        if (!layer->HasField(path, PXR_NS::SdfFieldKeys->TargetPaths, &listOp) && !layer->HasField(path, PXR_NS::SdfFieldKeys->ConnectionPaths, &listOp)) {
            return;
        }
        const PXR_NS::SdfPath property = path.StripAllVariantSelections();
        std::vector<PXR_NS::SdfPath> targets = listOp.GetAppliedItems();
        for (PXR_NS::SdfPath& target : targets) {
            target = target.MakeAbsolutePath(property.GetPrimPath());
        }
        if (leavesRoot(property, targets)) {
            links->push_back(property);
        }
    });
}

void
sortLinks(SceneLinkIndex* links)
{
    std::sort(links->begin(), links->end());
    links->erase(std::unique(links->begin(), links->end()), links->end());
}

std::shared_ptr<const SceneLinkIndex>
shareLinks(SceneLinkIndex links)
{
    if (links.empty()) {
        return std::shared_ptr<const SceneLinkIndex>();
    }
    sortLinks(&links);

    return std::make_shared<const SceneLinkIndex>(std::move(links));
}
} // anonymous namespace

namespace SceneOps {
bool
checkUsdRuntime(std::string* errorMessage)
{
    static const std::string missing = []() {
        // A no-op once AppManager has registered them; reached first only by code running without it.
        SceneCaches::registerLiveTextures(nullptr);
        std::string names;
        PXR_NS::PlugRegistry& registry = PXR_NS::PlugRegistry::GetInstance();
        for (const char* name : { "ar", "sdf", "sdr", "usd", "usdGeom", "usdLux", "usdShade" }) {
            if (!registry.GetPluginWithName(name)) {
                names += names.empty() ? name : (std::string(", ") + name);
            }
        }

        return names;
    }();

    if (missing.empty()) {
        return true;
    }
    if (errorMessage) {
        static const char* const hint = ". The plugInfo.json files belong in the usd directory beside the OpenUSD libraries; "
                                        "run with TF_DEBUG=PLUG_INFO_SEARCH to see where OpenUSD looked.";
        *errorMessage = "OpenUSD is not usable: it found no plug-in registration for " + missing + hint;
    }

    return false;
}

PXR_NS::SdfLayerRefPtr
createNodeLayer(const std::string& tag)
{
    return PXR_NS::SdfLayer::CreateAnonymous(tag);
}

ScenePayload
appendLayer(const ScenePayload& base,
            const PXR_NS::SdfLayerRefPtr& layer,
            U64 layerHash,
            const NodePtr& author)
{
    SceneLayerEntry entry;

    entry.layer = layer;
    entry.hash = layerHash;
    if (author) {
        entry.author = author;
        entry.authorName = author->getFullyQualifiedName();
    }
    entry.links = shareLinks(findLayerLinks(layer));

    return appendEntry(base, entry);
}

SceneLinkIndex
findLayerLinks(const PXR_NS::SdfLayerRefPtr& layer)
{
    SceneLinkIndex links;

    if (layer) {
        appendLayerLinks(layer, &links);
    }
    sortLinks(&links);

    return links;
}

bool
sameLayerContent(const PXR_NS::SdfLayerHandle& a,
                 const PXR_NS::SdfLayerHandle& b)
{
    if (!a || !b) {
        return false;
    }
    if (a == b) {
        return true;
    }
    bool same = true;
    std::size_t specs = 0;
    a->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&a, &b, &same, &specs](const PXR_NS::SdfPath& path) {
        if (!same) {
            return;
        }
        ++specs;
        if (a->GetSpecType(path) != b->GetSpecType(path)) {
            same = false;

            return;
        }
        std::vector<PXR_NS::TfToken> fields = a->ListFields(path);
        std::vector<PXR_NS::TfToken> otherFields = b->ListFields(path);
        if (fields.size() != otherFields.size()) {
            same = false;

            return;
        }
        std::sort(fields.begin(), fields.end());
        std::sort(otherFields.begin(), otherFields.end());
        if (fields != otherFields) {
            same = false;

            return;
        }
        for (const PXR_NS::TfToken& field : fields) {
            if (a->GetField(path, field) != b->GetField(path, field)) {
                same = false;

                return;
            }
        }
    });
    if (!same) {
        return false;
    }
    std::size_t otherSpecs = 0;
    b->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&otherSpecs](const PXR_NS::SdfPath& /*path*/) {
        ++otherSpecs;
    });

    return specs == otherSpecs;
} // sameLayerContent

SceneLinkIndex
findLayerStackLinks(const PXR_NS::SdfLayerRefPtr& layer)
{
    SceneLinkIndex links;

    if (!layer) {
        return links;
    }
    std::set<std::string> visited;
    std::vector<PXR_NS::SdfLayerRefPtr> pending(1, layer);
    PXR_NS::TfErrorMark mark;
    while (!pending.empty()) {
        const PXR_NS::SdfLayerRefPtr current = pending.back();
        pending.pop_back();
        if (!visited.insert(current->GetIdentifier()).second) {
            continue;
        }
        appendLayerLinks(current, &links);
        for (const std::string& subLayerPath : current->GetSubLayerPaths()) {
            const PXR_NS::SdfLayerRefPtr subLayer = PXR_NS::SdfLayer::FindOrOpenRelativeToLayer(current, subLayerPath);
            if (subLayer) {
                pending.push_back(subLayer);
            }
        }
    }
    // A missing sublayer is the stage's error to report when it composes.
    mark.Clear();
    sortLinks(&links);

    return links;
}

namespace {
    // payload's strongest link, null for a payload without layers.
    const ScenePayloadImpl*
    topLink(const ScenePayload& payload)
    {
        const ScenePayloadImpl* link = payload.getImpl().get();

        return (link && (link->numLayers != 0)) ? link : nullptr;
    }

    U64
    foldOpenRegions(U64 closedStackHash,
                    const std::vector<SceneLayerRegionPtr>& openRegions)
    {
        if (openRegions.empty()) {
            return closedStackHash;
        }
        ContentHasher h;
        h.appendU64(closedStackHash);
        h.appendString("open");
        for (const SceneLayerRegionPtr& region : openRegions) {
            h.appendU64(region->id);
        }
        const U64 hash = h.finalize();

        // 0 stands for the empty stack with no region open.
        return (hash == 0) ? 1 : hash;
    }

    U64
    foldStageConfig(U64 hash,
                    const SceneLoadSetPtr& config)
    {
        if (!config) {
            return hash;
        }
        ContentHasher h;
        h.appendU64(hash);
        h.appendString("stageConfig");
        h.appendU64(config->getHash());
        const U64 folded = h.finalize();

        return (folded == 0) ? 1 : folded;
    }

    // Sets imp's hashes from its layer hashes, stage configuration and open regions.
    void
    foldHashes(ScenePayloadImpl* imp)
    {
        imp->closedStackHash = foldStageConfig(imp->layersStackHash, imp->stageConfig);
        imp->contentHash = foldStageConfig(imp->layersContentHash, imp->stageConfig);
        imp->stackHash = foldOpenRegions(imp->closedStackHash, imp->openRegions);
    }

    const SceneLoadSetPtr&
    stageConfigOf(const ScenePayload& payload)
    {
        static const SceneLoadSetPtr none;

        return payload.getImpl() ? payload.getImpl()->stageConfig : none;
    }

    // The stack hash payload would have without a stage configuration.
    U64
    layersStackHashOf(const ScenePayload& payload)
    {
        const ScenePayloadImpl* imp = payload.getImpl().get();

        return imp ? foldOpenRegions(imp->layersStackHash, imp->openRegions) : 0;
    }

    U64
    layersContentHashOf(const ScenePayload& payload)
    {
        return payload.getImpl() ? payload.getImpl()->layersContentHash : 0;
    }

    const std::shared_ptr<const SceneLayerRegionSettings>&
    explicitMetadataOf(const ScenePayload& payload)
    {
        static const std::shared_ptr<const SceneLayerRegionSettings> none;

        return payload.getImpl() ? payload.getImpl()->explicitMetadata : none;
    }

    std::shared_ptr<const SceneLayerRegionSettings>
    mergeExplicitMetadata(const std::shared_ptr<const SceneLayerRegionSettings>& weaker,
                          const std::shared_ptr<const SceneLayerRegionSettings>& stronger)
    {
        if (!weaker || !stronger) {
            return stronger ? stronger : weaker;
        }
        std::shared_ptr<SceneLayerRegionSettings> merged = std::make_shared<SceneLayerRegionSettings>(*weaker);
        merged->mergeFrom(*stronger);

        return merged;
    }

    bool
    sameExplicitMetadata(const std::shared_ptr<const SceneLayerRegionSettings>& a,
                         const std::shared_ptr<const SceneLayerRegionSettings>& b)
    {
        return (a == b) || (a && b && (a->hash() == b->hash()));
    }

    // Appends entry as it is, its region untouched, the result's open regions openRegions.
    ScenePayload
    appendRaw(const ScenePayload& base,
              const SceneLayerEntry& entry,
              const std::vector<SceneLayerRegionPtr>& openRegions)
    {
        const PXR_NS::SdfLayerRefPtr& layer = entry.layer;
        const U64 layerHash = entry.hash;

        if (!layer) {
            return base;
        }

        std::shared_ptr<ScenePayloadImpl> imp = std::make_shared<ScenePayloadImpl>();
        // A payload without layers is never the base of another link: the walks down a stack would
        // meet its missing layer.
        imp->base = base.isEmpty() ? std::shared_ptr<const ScenePayloadImpl>() : base.getImpl();
        imp->top = entry;
        imp->numLayers = base.getNumLayers() + 1;

        ContentHasher content;
        content.appendU64(layersContentHashOf(base));
        content.appendU64(layerHash);
        imp->layersContentHash = content.finalize();
        // 0 stands for the empty stack.
        if (imp->layersContentHash == 0) {
            imp->layersContentHash = 1;
        }

        ContentHasher h;
        h.appendU64(layersStackHashOf(base));
        h.appendU64(layerHash);
        // Each only when set, so a stack without breaks or regions hashes as it would without them.
        if (entry.context) {
            h.appendString("context");
        }
        if (entry.componentPart.part != SceneComponentPart::eComponentPartNone) {
            h.appendString("componentPart");
            h.appendU64(static_cast<U64>(entry.componentPart.part));
            h.appendString(entry.componentPart.variantSet);
            h.appendString(entry.componentPart.variantName);
        }
        if (entry.region) {
            h.appendString("region");
            h.appendU64(entry.region->id);
        }
        if (entry.sealed) {
            h.appendString("sealed");
        }
        if (entry.mergeTop) {
            h.appendString("mergeTop");
        }
        if (entry.overExplicitDefaultPrim) {
            h.appendString("overExplicitDefaultPrim");
        }
        if (entry.overExplicitRenderSettings) {
            h.appendString("overExplicitRenderSettings");
        }
        imp->layersStackHash = h.finalize();
        // 0 stands for the empty stack.
        if (imp->layersStackHash == 0) {
            imp->layersStackHash = 1;
        }
        imp->openRegions = openRegions;
        imp->stageConfig = stageConfigOf(base);
        foldHashes(imp.get());

        imp->metadata = readLayerMetadata(layer, base.getMetadata());
        imp->explicitMetadata = mergeExplicitMetadata(explicitMetadataOf(base), entry.explicitMetadata);
        const SceneLayerRegionSettings& below = getExplicitMetadata(base);
        const bool replacesDefaultPrim = entry.overExplicitDefaultPrim && below.defaultPrim && layer->HasDefaultPrim();
        const bool replacesRenderSettings = entry.overExplicitRenderSettings && below.renderSettingsPrimPath
            && layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdRenderTokens->renderSettingsPrimPath);
        if (replacesDefaultPrim || replacesRenderSettings) {
            std::shared_ptr<SceneLayerRegionSettings> replaced = std::make_shared<SceneLayerRegionSettings>(*imp->explicitMetadata);
            if (replacesDefaultPrim) {
                replaced->defaultPrim = imp->metadata.defaultPrim;
            }
            if (replacesRenderSettings) {
                replaced->renderSettingsPrimPath = imp->metadata.renderSettingsPrimPath;
            }
            imp->explicitMetadata = replaced;
        }
        if (imp->explicitMetadata) {
            const SceneLayerRegionSettings& settings = *imp->explicitMetadata;
            imp->metadata.upAxis = settings.upAxis.value_or(imp->metadata.upAxis);
            if (settings.metersPerUnit && (*settings.metersPerUnit > 0.)) {
                imp->metadata.metersPerUnit = *settings.metersPerUnit;
            }
            imp->metadata.timeCodesPerSecond = settings.timeCodesPerSecond.value_or(imp->metadata.timeCodesPerSecond);
            imp->metadata.defaultPrim = settings.defaultPrim.value_or(imp->metadata.defaultPrim);
            imp->metadata.renderSettingsPrimPath = settings.renderSettingsPrimPath.value_or(imp->metadata.renderSettingsPrimPath);
        }

        return ScenePayload(imp);
    }

    const std::vector<SceneLayerRegionPtr>&
    openRegionsOf(const ScenePayload& payload)
    {
        static const std::vector<SceneLayerRegionPtr> none;

        return payload.getImpl() ? payload.getImpl()->openRegions : none;
    }

    // payload's layers with openRegions open on it.
    ScenePayload
    withOpenRegions(const ScenePayload& payload,
                    const std::vector<SceneLayerRegionPtr>& openRegions)
    {
        if (openRegionsOf(payload) == openRegions) {
            return payload;
        }
        if (payload.isEmpty() && openRegions.empty() && !stageConfigOf(payload)) {
            return ScenePayload();
        }
        std::shared_ptr<ScenePayloadImpl> imp = payload.getImpl() ? std::make_shared<ScenePayloadImpl>(*payload.getImpl()) : std::make_shared<ScenePayloadImpl>();
        imp->openRegions = openRegions;
        foldHashes(imp.get());

        return ScenePayload(imp);
    }

    // payload's layers and open regions configured by config.
    ScenePayload
    withStageConfigRaw(const ScenePayload& payload,
                       const SceneLoadSetPtr& config)
    {
        const SceneLoadSetPtr& current = stageConfigOf(payload);
        if ((current == config) || (current && config && (*current == *config))) {
            return payload;
        }
        if (!payload.getImpl() && !config) {
            return payload;
        }
        std::shared_ptr<ScenePayloadImpl> imp = payload.getImpl() ? std::make_shared<ScenePayloadImpl>(*payload.getImpl()) : std::make_shared<ScenePayloadImpl>();
        imp->stageConfig = config;
        foldHashes(imp.get());
        ScenePayload result(imp);
        if (!payload.getDrawRules().empty()) {
            result = result.withDrawRules(payload.getDrawRules());
        }
        if (payload.getGeometry()) {
            result = result.withGeometry(payload.getGeometry());
        }
        if (payload.getGeometryBinding()) {
            result = result.withGeometryBinding(payload.getGeometryBinding());
        }

        return result;
    }

    // payload's links, weakest first.
    std::vector<const ScenePayloadImpl*>
    getStackLinks(const ScenePayload& payload)
    {
        std::vector<const ScenePayloadImpl*> links;

        links.reserve(payload.getNumLayers());
        for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
            links.push_back(link);
        }
        std::reverse(links.begin(), links.end());

        return links;
    }

    // The payload of payload's count weakest layers, as it was when the next was appended.
    ScenePayload
    stackPrefix(const ScenePayload& payload,
                std::size_t count)
    {
        std::shared_ptr<const ScenePayloadImpl> link = payload.isEmpty() ? std::shared_ptr<const ScenePayloadImpl>() : payload.getImpl();

        while (link && (link->numLayers > count)) {
            link = link->base;
        }

        return ScenePayload(link);
    }

    /**
     * @brief payload's stack rebuilt from its first entry retag changes: retag maps each region to the
     * one replacing it, and applies to the entries and to the regions open on each link. Links below
     * the first changed entry are shared.
     **/
    ScenePayload
    restack(const ScenePayload& payload,
            const std::function<SceneLayerRegionPtr(const SceneLayerRegionPtr&)>& retag)
    {
        const std::vector<const ScenePayloadImpl*> links = getStackLinks(payload);
        const auto retagAll = [&retag](const std::vector<SceneLayerRegionPtr>& regions) {
            std::vector<SceneLayerRegionPtr> result;
            result.reserve(regions.size());
            for (const SceneLayerRegionPtr& region : regions) {
                result.push_back(retag(region));
            }

            return result;
        };
        std::size_t first = 0;
        while ((first < links.size()) && (retag(links[first]->top.region) == links[first]->top.region)
               && (retagAll(links[first]->openRegions) == links[first]->openRegions)) {
            ++first;
        }
        ScenePayload result = stackPrefix(payload, first);
        for (std::size_t i = first; i < links.size(); ++i) {
            SceneLayerEntry entry = links[i]->top;
            entry.region = retag(entry.region);
            result = appendRaw(result, entry, retagAll(links[i]->openRegions));
        }

        return withStageConfigRaw(withOpenRegions(result, retagAll(openRegionsOf(payload))), stageConfigOf(payload));
    }

    U64
    regionId(const std::string& kind,
             const std::string& node,
             U64 seed,
             const SceneLayerRegionPtr& parent,
             const SceneLayerRegionSettings& settings)
    {
        ContentHasher h;

        h.appendString(kind);
        h.appendString(node);
        h.appendU64(seed);
        h.appendU64(parent ? parent->id : 0);
        h.appendU64(settings.hash());
        const U64 id = h.finalize();

        return (id == 0) ? 1 : id;
    }

    SceneLayerRegionPtr
    makeRegion(U64 id,
               const std::string& node,
               const SceneLayerRegionPtr& parent,
               const SceneLayerRegionSettings& settings,
               bool gathers)
    {
        std::shared_ptr<SceneLayerRegion> region = std::make_shared<SceneLayerRegion>();

        region->id = id;
        region->node = node;
        region->parent = parent;
        region->settings = settings;
        region->gathers = gathers;

        return region;
    }

    bool
    layerReadsFile(const PXR_NS::SdfLayerHandle& layer,
                   int depth)
    {
        if (!isSessionLayer(layer)) {
            return true;
        }
        // Anonymous layers sublayer each other only as a stack's wrappers do, a few levels deep.
        if (depth > 64) {
            return false;
        }
        for (const std::string& path : layer->GetSubLayerPaths()) {
            if (!isSessionLayerIdentifier(path)) {
                return true;
            }
            const PXR_NS::SdfLayerHandle sublayer = PXR_NS::SdfLayer::Find(path);
            if (sublayer && layerReadsFile(sublayer, depth + 1)) {
                return true;
            }
        }

        return false;
    }
} // anonymous namespace

SceneLinkIndex
getLinks(const ScenePayload& payload)
{
    SceneLinkIndex links;

    for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
        if (link->top.links) {
            links.insert(links.end(), link->top.links->begin(), link->top.links->end());
        }
    }
    sortLinks(&links);

    return links;
}

ScenePayload
appendEntry(const ScenePayload& base,
            const SceneLayerEntry& entry)
{
    const std::vector<SceneLayerRegionPtr>& openRegions = openRegionsOf(base);

    if (entry.region || openRegions.empty()) {
        return appendRaw(base, entry, openRegions);
    }
    SceneLayerEntry tagged = entry;
    tagged.region = openRegions.back();

    return appendRaw(base, tagged, openRegions);
}

SceneLoadSetPtr
getStageConfig(const ScenePayload& payload)
{
    return stageConfigOf(payload);
}

ScenePayload
withStageConfig(const ScenePayload& payload,
                const SceneLoadSetPtr& config)
{
    return withStageConfigRaw(payload, (config && config->includesEverything()) ? SceneLoadSetPtr() : config);
}

std::vector<SceneLayerEntry>
getLayers(const ScenePayload& payload)
{
    std::vector<SceneLayerEntry> layers;

    layers.reserve(payload.getNumLayers());
    for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
        layers.push_back(link->top);
    }
    std::reverse(layers.begin(), layers.end());

    return layers;
}

ScenePayload
withGeometryLayer(const ScenePayload& payload,
                  bool openLayer,
                  bool* layerStaged,
                  std::string* error)
{
    const std::shared_ptr<GeoViewerLayer>& geometry = payload.getGeometry();
    const std::shared_ptr<const GeoMaterialAssignment>& binding = payload.getGeometryBinding();
    ScenePayload base = payload.withGeometry(std::shared_ptr<GeoViewerLayer>()).withGeometryBinding(std::shared_ptr<const GeoMaterialAssignment>());
    ScenePayload geometryLayer;
    if (geometry) {
        if (!openLayer) {
            geometry->closeLayer();
        } else if (!geometry->openLayer(&geometryLayer, error)) {
            geometryLayer = ScenePayload();
            if (error && error->empty()) {
                *error = "The viewer could not open its geometry layer.";
            }
        }
    }
    for (const SceneLayerEntry& entry : getLayers(geometryLayer)) {
        base = appendEntry(base, entry);
    }
    if (openLayer && binding && binding->overs) {
        base = appendEntry(base, *binding->overs);
    }
    if (layerStaged) {
        *layerStaged = !geometryLayer.isEmpty();
    }

    return base;
}

ScenePayload
markContext(const ScenePayload& payload)
{
    ScenePayload result;

    for (SceneLayerEntry entry : getLayers(payload)) {
        entry.context = true;
        result = appendRaw(result, entry, std::vector<SceneLayerRegionPtr>());
    }

    return withStageConfigRaw(result, stageConfigOf(payload));
}

ScenePayload
tagComponentPart(const ScenePayload& payload,
                 const SceneComponentPart& part)
{
    const std::vector<const ScenePayloadImpl*> links = getStackLinks(payload);

    if (links.empty() || !links.back()->top.layer || (links.back()->top.componentPart == part)) {
        return payload;
    }
    SceneLayerEntry entry = links.back()->top;
    entry.componentPart = part;
    ScenePayload result = appendRaw(stackPrefix(payload, links.size() - 1), entry, links.back()->openRegions);
    std::shared_ptr<ScenePayloadImpl> imp = std::make_shared<ScenePayloadImpl>(*result.getImpl());
    imp->metadata = payload.getMetadata();
    imp->stageConfig = stageConfigOf(payload);
    foldHashes(imp.get());

    return ScenePayload(imp);
}

bool
hasContext(const ScenePayload& payload)
{
    for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
        if (link->top.context) {
            return true;
        }
    }

    return false;
}

ScenePayload
stripContext(const ScenePayload& payload)
{
    return stripEntries(payload, [](const SceneLayerEntry& entry) {
        return entry.context;
    });
}

ScenePayload
stripEntries(const ScenePayload& payload,
             const std::function<bool(const SceneLayerEntry&)>& drop)
{
    ScenePayload result;

    for (const SceneLayerEntry& entry : getLayers(payload)) {
        if (!drop(entry)) {
            result = appendRaw(result, entry, std::vector<SceneLayerRegionPtr>());
        }
    }
    if (result.isEmpty()) {
        return withStageConfigRaw(result, stageConfigOf(payload));
    }
    std::shared_ptr<ScenePayloadImpl> imp = std::make_shared<ScenePayloadImpl>(*result.getImpl());
    imp->metadata = payload.getMetadata();
    imp->explicitMetadata = explicitMetadataOf(payload);
    imp->stageConfig = stageConfigOf(payload);
    foldHashes(imp.get());

    return ScenePayload(imp);
}

std::vector<SceneLayerRegionPtr>
getOpenRegions(const ScenePayload& payload)
{
    return openRegionsOf(payload);
}

SceneLayerRegionPtr
getInnermostOpenRegion(const ScenePayload& payload)
{
    const std::vector<SceneLayerRegionPtr>& openRegions = openRegionsOf(payload);

    return openRegions.empty() ? SceneLayerRegionPtr() : openRegions.back();
}

std::vector<SceneLayerRegionPtr>
regionsOf(const ScenePayload& payload)
{
    std::vector<SceneLayerRegionPtr> regions;

    for (const SceneLayerEntry& entry : getLayers(payload)) {
        regions.push_back(entry.region);
    }

    return regions;
}

bool
isRegionWithin(const SceneLayerRegion* region,
               const SceneLayerRegion* ancestor)
{
    for (; region; region = region->parent.get()) {
        if (region == ancestor) {
            return true;
        }
    }

    return false;
}

std::size_t
countRegionEntries(const ScenePayload& payload,
                   const SceneLayerRegion* region)
{
    std::size_t count = 0;

    for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
        if (isRegionWithin(link->top.region.get(), region)) {
            ++count;
        }
    }

    return count;
}

bool
isSessionLayer(const PXR_NS::SdfLayerHandle& layer)
{
    return layer && (layer->IsAnonymous() || GeoLayers::isLayerIdentifier(layer->GetIdentifier()));
}

bool
isSessionLayerIdentifier(const std::string& identifier)
{
    return PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(identifier) || GeoLayers::isLayerIdentifier(identifier);
}

bool
isFileEntry(const SceneLayerEntry& entry)
{
    return entry.layer && layerReadsFile(entry.layer, 0);
}

ScenePayload
openRegion(const ScenePayload& payload,
           const std::string& node,
           const SceneLayerRegionSettings& settings)
{
    std::vector<SceneLayerRegionPtr> openRegions = openRegionsOf(payload);
    const SceneLayerRegionPtr parent = openRegions.empty() ? SceneLayerRegionPtr() : openRegions.back();

    openRegions.push_back(makeRegion(regionId("open", node, payload.getStackHash(), parent, settings), node, parent, settings, false));

    return withOpenRegions(payload, openRegions);
}

ScenePayload
closeRegion(const ScenePayload& payload)
{
    std::vector<SceneLayerRegionPtr> openRegions = openRegionsOf(payload);

    if (openRegions.empty()) {
        return payload;
    }
    openRegions.pop_back();

    return withOpenRegions(payload, openRegions);
}

ScenePayload
closeAllRegions(const ScenePayload& payload)
{
    return withOpenRegions(payload, std::vector<SceneLayerRegionPtr>());
}

ScenePayload
setOpenRegionSettings(const ScenePayload& payload,
                      const SceneLayerRegionSettings& settings)
{
    const SceneLayerRegionPtr innermost = getInnermostOpenRegion(payload);

    if (!innermost) {
        return payload;
    }
    SceneLayerRegionSettings merged = innermost->settings;
    merged.mergeFrom(settings);
    ContentHasher h;
    h.appendU64(innermost->id);
    h.appendString("settings");
    h.appendU64(merged.hash());
    std::map<const SceneLayerRegion*, SceneLayerRegionPtr> replaced;
    replaced[innermost.get()] = makeRegion(h.finalize(), innermost->node, innermost->parent, merged, innermost->gathers);

    // The regions nested in the one replaced move under its replacement.
    std::function<SceneLayerRegionPtr(const SceneLayerRegionPtr&)> retag = [&replaced, &retag](const SceneLayerRegionPtr& region) -> SceneLayerRegionPtr {
        if (!region) {
            return region;
        }
        const std::map<const SceneLayerRegion*, SceneLayerRegionPtr>::const_iterator found = replaced.find(region.get());
        if (found != replaced.end()) {
            return found->second;
        }
        const SceneLayerRegionPtr parent = retag(region->parent);
        SceneLayerRegionPtr result = region;
        if (parent != region->parent) {
            ContentHasher moved;
            moved.appendU64(region->id);
            moved.appendString("parent");
            moved.appendU64(parent->id);
            result = makeRegion(moved.finalize(), region->node, parent, region->settings, region->gathers);
        }
        replaced[region.get()] = result;

        return result;
    };

    return restack(payload, retag);
}

std::vector<std::size_t>
getPrecedingRun(const ScenePayload& payload)
{
    const SceneLayerRegion* open = getInnermostOpenRegion(payload).get();
    const std::vector<const ScenePayloadImpl*> links = getStackLinks(payload);
    std::vector<std::size_t> run;
    // Below a merge's strongest layer, each input's run is told by the entries' sealed flags.
    bool belowMerge = false;

    for (std::size_t i = links.size(); i-- > 0;) {
        const SceneLayerEntry& entry = links[i]->top;
        const bool claimable = !entry.context && !entry.sealed && (entry.region.get() == open) && !isFileEntry(entry);
        if (!belowMerge) {
            if (entry.mergeTop) {
                belowMerge = true;
            } else if (!claimable) {
                break;
            }
        }
        if (claimable) {
            run.push_back(i);
        }
    }
    std::reverse(run.begin(), run.end());

    return run;
}

ScenePayload
claimPreceding(const ScenePayload& payload,
               const std::string& node,
               const SceneLayerRegionSettings& settings)
{
    const std::vector<std::size_t> run = getPrecedingRun(payload);

    if (run.empty()) {
        return payload;
    }
    const SceneLayerRegionPtr parent = getInnermostOpenRegion(payload);
    const SceneLayerRegionPtr region = makeRegion(regionId("claim", node, payload.getStackHash(), parent, settings), node, parent, settings, true);
    const std::vector<const ScenePayloadImpl*> links = getStackLinks(payload);
    const std::set<std::size_t> claimed(run.begin(), run.end());

    ScenePayload result = stackPrefix(payload, run.front());
    for (std::size_t i = run.front(); i < links.size(); ++i) {
        SceneLayerEntry entry = links[i]->top;
        if (claimed.count(i) != 0) {
            entry.region = region;
            // The claimed region is now the boundary; a later run must not reach past it into the merge.
            entry.mergeTop = false;
        }
        result = appendRaw(result, entry, links[i]->openRegions);
    }

    return withStageConfigRaw(withOpenRegions(result, openRegionsOf(payload)), stageConfigOf(payload));
}

namespace {
    // Whitespace-separated items; with quotes, a quoted item may hold spaces and a backslash
    // escapes the next character.
    bool
    splitItems(const std::string& text,
               bool quotes,
               std::vector<std::string>* items,
               std::string* error)
    {
        std::size_t i = 0;
        while (i < text.size()) {
            if (std::isspace((unsigned char)text[i])) {
                ++i;
                continue;
            }
            std::string item;
            if (quotes && ((text[i] == '"') || (text[i] == '\''))) {
                const char quote = text[i++];
                bool closed = false;
                while (i < text.size()) {
                    const char c = text[i++];
                    if ((c == '\\') && (i < text.size())) {
                        item.push_back(text[i++]);
                    } else if (c == quote) {
                        closed = true;
                        break;
                    } else {
                        item.push_back(c);
                    }
                }
                if (!closed) {
                    *error = "a quote is not closed.";

                    return false;
                }
                if ((i < text.size()) && !std::isspace((unsigned char)text[i])) {
                    *error = "a closing quote is not followed by a space.";

                    return false;
                }
            } else {
                while ((i < text.size()) && !std::isspace((unsigned char)text[i])) {
                    item.push_back(text[i++]);
                }
            }
            items->push_back(item);
        }

        return true;
    }

    std::string
    trimmed(const std::string& text)
    {
        std::size_t first = 0;
        std::size_t last = text.size();
        while ((first < last) && std::isspace((unsigned char)text[first])) {
            ++first;
        }
        while ((last > first) && std::isspace((unsigned char)text[last - 1])) {
            --last;
        }

        return text.substr(first, last - first);
    }
} // anon namespace

bool
parseCustomDatum(const std::string& name,
                 const std::string& type,
                 const std::string& text,
                 SceneLayerCustomDatum* datum,
                 std::string* error)
{
    datum->name = trimmed(name);
    datum->type = trimmed(type);
    datum->text = text;
    datum->value = PXR_NS::VtValue();
    if (datum->name.empty()) {
        *error = "the name is empty.";

        return false;
    }
    if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(datum->name)) {
        *error = "the name " + datum->name + " is not an identifier: use letters, digits and underscores, and colons to nest.";

        return false;
    }
    const std::string value = trimmed(text);
    if ((datum->type == "String") || (datum->type == "Token")) {
        datum->value = (datum->type == "String") ? PXR_NS::VtValue(text) : PXR_NS::VtValue(PXR_NS::TfToken(value));

        return true;
    }
    if ((datum->type == "String Array") || (datum->type == "Token Array")) {
        std::vector<std::string> items;
        if (!splitItems(text, datum->type == "String Array", &items, error)) {
            return false;
        }
        if (datum->type == "String Array") {
            datum->value = PXR_NS::VtValue(PXR_NS::VtStringArray(items.begin(), items.end()));
        } else {
            PXR_NS::VtTokenArray tokens;
            for (const std::string& item : items) {
                tokens.push_back(PXR_NS::TfToken(item));
            }
            datum->value = PXR_NS::VtValue(tokens);
        }

        return true;
    }
    if (datum->type == "Float") {
        char* end = NULL;
        errno = 0;
        const double number = value.empty() ? 0. : std::strtod(value.c_str(), &end);
        if (value.empty() || (end != value.c_str() + value.size()) || (errno == ERANGE)) {
            *error = "\"" + value + "\" is not a number.";

            return false;
        }
        datum->value = PXR_NS::VtValue(number);

        return true;
    }
    if (datum->type == "Integer") {
        char* end = NULL;
        errno = 0;
        const long long number = value.empty() ? 0 : std::strtoll(value.c_str(), &end, 10);
        if (value.empty() || (end != value.c_str() + value.size()) || (errno == ERANGE)
            || (number < std::numeric_limits<int>::min()) || (number > std::numeric_limits<int>::max())) {
            *error = "\"" + value + "\" is not an integer.";

            return false;
        }
        datum->value = PXR_NS::VtValue((int)number);

        return true;
    }
    if (datum->type == "Boolean") {
        std::string lower = value;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if ((lower == "true") || (lower == "1") || (lower == "yes") || (lower == "on")) {
            datum->value = PXR_NS::VtValue(true);
        } else if ((lower == "false") || (lower == "0") || (lower == "no") || (lower == "off")) {
            datum->value = PXR_NS::VtValue(false);
        } else {
            *error = "\"" + value + "\" is not true or false.";

            return false;
        }

        return true;
    }
    *error = "the type " + datum->type + " is not one of String, String Array, Token, Token Array, Float, Integer and Boolean.";

    return false;
} // parseCustomDatum

namespace {
    // Past this many prims and properties a layer is digested by its hash alone.
    const std::size_t kStructureWalkBudget = 100000;
    const std::size_t kStructureDigestSlots = 64;

    bool
    isStructureNeutralRootField(const std::string& field)
    {
        static const std::set<std::string> neutral = {
            "timeCodesPerSecond", "framesPerSecond", "startTimeCode", "endTimeCode", "upAxis", "metersPerUnit",
            "documentation", "comment", "customLayerData", "renderSettingsPrimPath", "owner", "sessionOwner",
            "colorConfiguration", "colorManagementSystem"
        };

        return neutral.count(field) > 0;
    }

    bool
    isStructureNeutralPrimField(const std::string& field)
    {
        static const std::set<std::string> neutral = {
            "properties", "documentation", "comment", "customData", "assetInfo", "hidden", "displayName",
            "displayGroupOrder", "propertyOrder"
        };

        return neutral.count(field) > 0;
    }

    // A value of the kinds the structure fields hold, as text; false for any other kind.
    bool
    appendStructureValue(const PXR_NS::VtValue& value,
                         ContentHasher* hasher)
    {
        if (value.IsHolding<PXR_NS::TfToken>()) {
            hasher->appendString(value.UncheckedGet<PXR_NS::TfToken>().GetString());
        } else if (value.IsHolding<std::string>()) {
            hasher->appendString(value.UncheckedGet<std::string>());
        } else if (value.IsHolding<bool>()) {
            hasher->appendBool(value.UncheckedGet<bool>());
        } else if (value.IsHolding<PXR_NS::SdfSpecifier>()) {
            hasher->appendU64((U64)value.UncheckedGet<PXR_NS::SdfSpecifier>());
        } else if (value.IsHolding<PXR_NS::SdfVariability>()) {
            hasher->appendU64((U64)value.UncheckedGet<PXR_NS::SdfVariability>());
        } else if (value.IsHolding<PXR_NS::TfTokenVector>()) {
            const PXR_NS::TfTokenVector& tokens = value.UncheckedGet<PXR_NS::TfTokenVector>();
            hasher->appendU64(tokens.size());
            for (const PXR_NS::TfToken& token : tokens) {
                hasher->appendString(token.GetString());
            }
        } else if (value.IsHolding<PXR_NS::SdfTokenListOp>()) {
            hasher->appendString(PXR_NS::TfStringify(value.UncheckedGet<PXR_NS::SdfTokenListOp>()));
        } else if (value.IsHolding<PXR_NS::SdfPathListOp>()) {
            hasher->appendString(PXR_NS::TfStringify(value.UncheckedGet<PXR_NS::SdfPathListOp>()));
        } else if (value.IsHolding<PXR_NS::SdfVariantSelectionMap>()) {
            const PXR_NS::SdfVariantSelectionMap& selections = value.UncheckedGet<PXR_NS::SdfVariantSelectionMap>();
            hasher->appendU64(selections.size());
            for (const std::pair<const std::string, std::string>& selection : selections) {
                hasher->appendString(selection.first);
                hasher->appendString(selection.second);
            }
        } else {
            return false;
        }

        return true;
    }

    /**
     * The material binding and collection properties of the spec at path, every field of them:
     * a collection's membership decides which prims a collection binding reaches. False when one
     * holds a value of a kind appendStructureValue() does not read.
     **/
    bool
    appendBindingProperties(const PXR_NS::SdfLayerRefPtr& layer,
                            const PXR_NS::SdfPath& path,
                            std::size_t* budget,
                            ContentHasher* hasher)
    {
        static const std::string bindingPrefix("material:binding");
        static const std::string collectionPrefix("collection:");
        PXR_NS::TfTokenVector names;

        if (!layer->HasField(path, PXR_NS::SdfChildrenKeys->PropertyChildren, &names)) {
            return true;
        }
        if (names.size() >= *budget) {
            return false;
        }
        *budget -= names.size();
        for (const PXR_NS::TfToken& name : names) {
            const std::string& text = name.GetString();
            if ((text.compare(0, bindingPrefix.size(), bindingPrefix) != 0) && (text.compare(0, collectionPrefix.size(), collectionPrefix) != 0)) {
                continue;
            }
            const PXR_NS::SdfPath property = path.AppendProperty(name);
            hasher->appendString(property.GetString());
            for (const PXR_NS::TfToken& field : layer->ListFields(property)) {
                hasher->appendString(field.GetString());
                if (!appendStructureValue(layer->GetField(property, field), hasher)) {
                    return false;
                }
            }
        }

        return true;
    }

    /**
     * What of the prim spec at path and below can change which prims a stage composes, their
     * types, schemas, kinds, activation, instancing and material bindings: every prim field but
     * the neutral ones. False when the spec holds a field that could compose more than the layer
     * (an arc, a variant set) or one it does not know, or the walk runs out of budget.
     **/
    bool
    appendPrimStructure(const PXR_NS::SdfLayerRefPtr& layer,
                        const PXR_NS::SdfPath& path,
                        std::size_t* budget,
                        ContentHasher* hasher)
    {
        if (*budget == 0) {
            return false;
        }
        --*budget;
        static const std::set<std::string> structural = {
            "specifier", "typeName", "active", "kind", "instanceable", "apiSchemas", "variantSelection", "primOrder",
            "primChildren", "defaultPrim"
        };
        const bool root = path.IsAbsoluteRootPath();
        hasher->appendString(path.GetString());
        for (const PXR_NS::TfToken& field : layer->ListFields(path)) {
            const std::string& name = field.GetString();
            if (root ? isStructureNeutralRootField(name) : isStructureNeutralPrimField(name)) {
                continue;
            }
            if (!structural.count(name)) {
                return false;
            }
            hasher->appendString(name);
            if (!appendStructureValue(layer->GetField(path, field), hasher)) {
                return false;
            }
        }
        if (!root && !appendBindingProperties(layer, path, budget, hasher)) {
            return false;
        }
        PXR_NS::TfTokenVector children;
        if (layer->HasField(path, PXR_NS::SdfChildrenKeys->PrimChildren, &children)) {
            for (const PXR_NS::TfToken& child : children) {
                if (!appendPrimStructure(layer, path.AppendChild(child), budget, hasher)) {
                    return false;
                }
            }
        }

        return true;
    }

    U64
    getLayerStructureDigest(const SceneLayerEntry& entry)
    {
        struct Slot {
            const PXR_NS::SdfLayer* layer = nullptr;
            U64 hash = 0;
            U64 digest = 0;
        };
        static std::mutex mutex;
        static std::list<Slot> slots;

        const PXR_NS::SdfLayer* raw = get_pointer(entry.layer);
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (std::list<Slot>::iterator it = slots.begin(); it != slots.end(); ++it) {
                if ((it->layer == raw) && (it->hash == entry.hash)) {
                    slots.splice(slots.begin(), slots, it);

                    return slots.front().digest;
                }
            }
        }
        ContentHasher structure;
        bool walked = false;
        if (entry.layer && !entry.dependencies) {
            std::size_t budget = kStructureWalkBudget;
            structure.appendString("structure");
            walked = appendPrimStructure(entry.layer, PXR_NS::SdfPath::AbsoluteRootPath(), &budget, &structure);
        }
        Slot slot;
        slot.layer = raw;
        slot.hash = entry.hash;
        if (walked) {
            slot.digest = structure.finalize();
        } else {
            ContentHasher identity;
            identity.appendString("layer");
            identity.appendU64(entry.hash);
            slot.digest = identity.finalize();
        }
        std::lock_guard<std::mutex> lock(mutex);
        slots.push_front(slot);
        if (slots.size() > kStructureDigestSlots) {
            slots.pop_back();
        }

        return slot.digest;
    }
} // anonymous namespace

U64
getStructureDigest(const ScenePayload& payload)
{
    if (payload.isEmpty()) {
        return 0;
    }
    ContentHasher hasher;
    const SceneMetadata& metadata = payload.getMetadata();
    hasher.appendU64((U64)metadata.upAxis);
    hasher.appendDouble(metadata.metersPerUnit);
    hasher.appendString(metadata.defaultPrim);
    hasher.appendDouble(metadata.timeCodesPerSecond);
    hasher.appendString(metadata.renderSettingsPrimPath);
    const std::vector<SceneLayerCustomDatum>& variables = getExplicitMetadata(payload).expressionVariables;
    hasher.appendU64(variables.size());
    for (const SceneLayerCustomDatum& variable : variables) {
        hasher.appendString(variable.name);
        hasher.appendString(variable.type);
        hasher.appendString(variable.text);
    }
    hasher.appendU64(payload.getNumLayers());
    for (const ScenePayloadImpl* link = payload.getImpl().get(); link; link = link->base.get()) {
        hasher.appendU64(getLayerStructureDigest(link->top));
    }
    const U64 digest = hasher.finalize();

    return digest ? digest : 1;
}

namespace {
    void
    collectLiveTextures(const ScenePayloadImpl* link,
                        std::set<const ScenePayloadImpl*>* visited,
                        std::set<const LiveTextureSourceList*>* seen,
                        LiveTextureSourceList* sources)
    {
        // A link already visited was reached with everything below it.
        for (; link && visited->insert(link).second; link = link->base.get()) {
            const SceneLayerEntry& entry = link->top;
            if (entry.liveTextures && seen->insert(entry.liveTextures.get()).second) {
                sources->insert(sources->end(), entry.liveTextures->begin(), entry.liveTextures->end());
            }
            if (entry.dependencies) {
                for (const ScenePayload& stack : entry.dependencies->stacks) {
                    collectLiveTextures(topLink(stack), visited, seen, sources);
                }
            }
        }
    }
} // anonymous namespace

LiveTextureSourceList
getLiveTextures(const ScenePayload& payload)
{
    LiveTextureSourceList sources;
    std::set<const ScenePayloadImpl*> visited;
    std::set<const LiveTextureSourceList*> seen;

    collectLiveTextures(topLink(payload), &visited, &seen, &sources);

    return sources;
}

namespace {
    bool
    findDeferredProjections(const ScenePayloadImpl* link,
                            std::set<const ScenePayloadImpl*>* visited)
    {
        for (; link && visited->insert(link).second; link = link->base.get()) {
            if (link->top.deferredProjections) {
                return true;
            }
            if (link->top.dependencies) {
                for (const ScenePayload& stack : link->top.dependencies->stacks) {
                    if (findDeferredProjections(topLink(stack), visited)) {
                        return true;
                    }
                }
            }
        }

        return false;
    }
} // anonymous namespace

bool
hasDeferredProjections(const ScenePayload& payload)
{
    std::set<const ScenePayloadImpl*> visited;

    return findDeferredProjections(topLink(payload), &visited);
}

SceneMetadata
readLayerMetadata(const PXR_NS::SdfLayerRefPtr& layer,
                  const SceneMetadata& weaker)
{
    SceneMetadata metadata = weaker;

    if (!layer) {
        return metadata;
    }

    const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
    PXR_NS::TfToken upAxis;
    if (layer->HasField(root, PXR_NS::UsdGeomTokens->upAxis, &upAxis)) {
        if (upAxis == PXR_NS::UsdGeomTokens->z) {
            metadata.upAxis = SceneMetadata::eUpAxisZ;
        } else if (upAxis == PXR_NS::UsdGeomTokens->y) {
            metadata.upAxis = SceneMetadata::eUpAxisY;
        }
    }
    double metersPerUnit = 0.;
    if (layer->HasField(root, PXR_NS::UsdGeomTokens->metersPerUnit, &metersPerUnit) && (metersPerUnit > 0.)) {
        metadata.metersPerUnit = metersPerUnit;
    }
    if (layer->HasDefaultPrim()) {
        metadata.defaultPrim = layer->GetDefaultPrim().GetString();
    }
    if (layer->HasTimeCodesPerSecond()) {
        metadata.timeCodesPerSecond = layer->GetTimeCodesPerSecond();
    }
    std::string renderSettingsPrimPath;
    if (layer->HasField(root, PXR_NS::UsdRenderTokens->renderSettingsPrimPath, &renderSettingsPrimPath)) {
        metadata.renderSettingsPrimPath = renderSettingsPrimPath;
    }

    return metadata;
}

const SceneLayerRegionSettings&
getExplicitMetadata(const ScenePayload& payload)
{
    static const SceneLayerRegionSettings none;
    const std::shared_ptr<const SceneLayerRegionSettings>& settings = explicitMetadataOf(payload);

    return settings ? *settings : none;
}

PXR_NS::VtDictionary
getExpressionVariables(const SceneLayerRegionSettings& settings)
{
    PXR_NS::VtDictionary variables;

    for (const SceneLayerCustomDatum& datum : settings.expressionVariables) {
        variables[datum.name] = datum.value;
    }

    return variables;
}

std::vector<std::string>
getSubLayerPaths(const ScenePayload& payload)
{
    std::vector<std::string> subLayerPaths;

    subLayerPaths.reserve(payload.getNumLayers());
    for (const ScenePayloadImpl* link = topLink(payload); link; link = link->base.get()) {
        subLayerPaths.push_back(link->top.layer->GetIdentifier());
    }

    return subLayerPaths;
}

void
writeRootMetadata(const PXR_NS::SdfLayerRefPtr& root,
                  const SceneMetadata& metadata,
                  const SceneMetadata* applied)
{
    if (!root) {
        return;
    }

    // upAxis and metersPerUnit are plug-in metadata (UsdGeom's plugInfo.json), and the stage
    // scene index resyncs the whole stage when plug-in metadata changes on / (OpenUSD v26.08
    // usdImaging/stageSceneIndex.cpp, _OnUsdObjectsChanged), so unchanged fields are not
    // rewritten. Writing a field its current value sends no notice either, but skipping it costs
    // nothing.
    const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();
    if (!applied || (applied->upAxis != metadata.upAxis)) {
        root->SetField(rootPath, PXR_NS::UsdGeomTokens->upAxis,
                       (metadata.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
    }
    if (!applied || (applied->metersPerUnit != metadata.metersPerUnit)) {
        root->SetField(rootPath, PXR_NS::UsdGeomTokens->metersPerUnit, metadata.metersPerUnit);
    }
    if (!applied || (applied->defaultPrim != metadata.defaultPrim)) {
        if (metadata.defaultPrim.empty()) {
            root->ClearDefaultPrim();
        } else {
            root->SetDefaultPrim(PXR_NS::TfToken(metadata.defaultPrim));
        }
    }
    if (!applied || (applied->timeCodesPerSecond != metadata.timeCodesPerSecond)) {
        root->SetTimeCodesPerSecond(metadata.timeCodesPerSecond);
    }
    if (!applied || (applied->renderSettingsPrimPath != metadata.renderSettingsPrimPath)) {
        if (metadata.renderSettingsPrimPath.empty()) {
            root->EraseField(rootPath, PXR_NS::UsdRenderTokens->renderSettingsPrimPath);
        } else {
            root->SetField(rootPath, PXR_NS::UsdRenderTokens->renderSettingsPrimPath, metadata.renderSettingsPrimPath);
        }
    }
}

void
writeRootExpressionVariables(const PXR_NS::SdfLayerRefPtr& root,
                             const PXR_NS::VtDictionary& variables)
{
    if (!root) {
        return;
    }
    if (variables.empty()) {
        root->ClearExpressionVariables();
    } else {
        root->SetExpressionVariables(variables);
    }
}

namespace {
    std::atomic<U64> stageOpenCount(0);
}

PXR_NS::UsdStageRefPtr
openStage(const PXR_NS::SdfLayerRefPtr& root,
          PXR_NS::UsdStage::InitialLoadSet load)
{
    if (!root) {
        return PXR_NS::UsdStageRefPtr();
    }
    ++stageOpenCount;

    // The session layer is passed explicitly as null: the Open overload without one creates an
    // anonymous session layer (stage.h). Nothing edits these stages but their owner, through the
    // root layer.
    return PXR_NS::UsdStage::Open(root, PXR_NS::SdfLayerHandle(), load);
}

U64
getStageOpenCount()
{
    return stageOpenCount.load();
}

namespace {
    // stage, opened on a root of its own, populating, loading, muting and falling back on what
    // config sets.
    PXR_NS::UsdStageRefPtr
    configureComposed(const PXR_NS::UsdStageRefPtr& stage,
                      const SceneLoadSetPtr& config)
    {
        if (!stage || !config) {
            return stage;
        }
        if (config->hasPopulationMask()) {
            stage->SetPopulationMask(toPopulationMask(config.get()));
        }
        if (!config->getMutedLayers().empty()) {
            stage->MuteAndUnmuteLayers(toMuteList(config.get()), std::vector<std::string>());
        }
        applyLoadSet(stage, config.get());
        if (!config->getVariantFallbacks().empty()) {
            const PXR_NS::SdfLayerRefPtr fallbacks = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-fallbacks");
            if (fallbacks) {
                stage->GetRootLayer()->InsertSubLayerPath(fallbacks->GetIdentifier(), 0);
                VariantFallbackSelections authored;
                applyVariantFallbacks(stage, fallbacks, config->getVariantFallbacks(), PXR_NS::SdfPathVector(1, PXR_NS::SdfPath::AbsoluteRootPath()), &authored);
            }
        }

        return stage;
    }

    PXR_NS::UsdStageRefPtr composeConfigured(const ScenePayload& payload,
                                             const SceneLoadSetPtr& config,
                                             LiveTextureSourceList* projectionLensMaps,
                                             std::vector<SceneProjectionCameras::Unresolved>* unresolvedProjections,
                                             std::vector<SceneLensMaps::Request>* pendingLensMaps);
} // anonymous namespace

PXR_NS::UsdStageRefPtr
compose(const ScenePayload& payload,
        LiveTextureSourceList* projectionLensMaps,
        std::vector<SceneProjectionCameras::Unresolved>* unresolvedProjections,
        std::vector<SceneLensMaps::Request>* pendingLensMaps)
{
    if (!checkUsdRuntime(nullptr)) {
        return PXR_NS::UsdStageRefPtr();
    }

    return composeConfigured(payload, getStageConfig(payload), projectionLensMaps, unresolvedProjections, pendingLensMaps);
}

bool
loadProjectionLensMaps(const ScenePayload& payload,
                       const std::function<bool()>& aborted)
{
    if (!hasDeferredProjections(payload) || (QCoreApplication::instance() && (QThread::currentThread() == QCoreApplication::instance()->thread()))) {
        return true;
    }
    std::vector<SceneLensMaps::Request> pending;
    {
        SceneWriteBarrier::ReadScope read;
        (void)compose(payload, nullptr, nullptr, &pending);
    }

    return SceneLensMapBake::loadMaps(pending, aborted);
}

namespace {
    PXR_NS::UsdStageRefPtr
    composeConfigured(const ScenePayload& payload,
                      const SceneLoadSetPtr& config,
                      LiveTextureSourceList* projectionLensMaps,
                      std::vector<SceneProjectionCameras::Unresolved>* unresolvedProjections,
                      std::vector<SceneLensMaps::Request>* pendingLensMaps)
    {
        // Payloads the configuration leaves out are never read.
        const PXR_NS::UsdStage::InitialLoadSet load = (config && !config->getEntries().empty()) ? PXR_NS::UsdStage::LoadNone : PXR_NS::UsdStage::LoadAll;

        PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-root");

        if (!root) {
            return PXR_NS::UsdStageRefPtr();
        }
        root->SetSubLayerPaths(getSubLayerPaths(payload));
        writeRootMetadata(root, payload.getMetadata(), nullptr);
        writeRootExpressionVariables(root, getExpressionVariables(getExplicitMetadata(payload)));
        PXR_NS::UsdStageRefPtr stage = configureComposed(openStage(root, load), config);
        if (!stage || !hasDeferredProjections(payload)) {
            return stage;
        }
        // Resolved into a root no stage listens to yet, then composed once more, rather than edited
        // into the open stage one recomposition per value.
        PXR_NS::SdfLayerRefPtr resolved = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-root");
        if (!resolved) {
            return stage;
        }
        resolved->SetSubLayerPaths(getSubLayerPaths(payload));
        writeRootMetadata(resolved, payload.getMetadata(), nullptr);
        writeRootExpressionVariables(resolved, getExpressionVariables(getExplicitMetadata(payload)));
        SceneProjectionCameras::resolve(stage, resolved, unresolvedProjections, projectionLensMaps, 0, getLiveTextures(payload), pendingLensMaps);
        stage = PXR_NS::UsdStageRefPtr();

        return configureComposed(openStage(resolved, load), config);
    }
} // anonymous namespace

namespace {
    void
    collectLensMaps(const PXR_NS::SdfPrimSpecHandle& spec,
                    std::set<std::string>* maps)
    {
        const PXR_NS::SdfPath prim = spec->GetPath();
        if (prim.IsAbsoluteRootPath()) {
            return;
        }
        static const PXR_NS::TfToken names[] = { PXR_NS::TfToken(kSceneLensAttrUndistortMap), PXR_NS::TfToken(kSceneLensAttrRedistortMap) };
        const PXR_NS::SdfLayerHandle layer = spec->GetLayer();
        for (const PXR_NS::TfToken& name : names) {
            const PXR_NS::SdfPath attribute = prim.AppendProperty(name);
            if (!layer->HasSpec(attribute)) {
                continue;
            }
            PXR_NS::VtValue value = layer->GetField(attribute, PXR_NS::SdfFieldKeys->Default);
            if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
                maps->insert(value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath());
            }
            for (double time : layer->ListTimeSamplesForPath(attribute)) {
                if (layer->QueryTimeSample(attribute, time, &value) && value.IsHolding<PXR_NS::SdfAssetPath>()) {
                    maps->insert(value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath());
                }
            }
        }
    }

    // maps may be null. One walk for both: it visits every prim of the layer.
    void
    collectAuthoredAssets(const PXR_NS::SdfPrimSpecHandle& spec,
                          std::set<std::string>* assets,
                          std::set<std::string>* maps)
    {
        if (maps) {
            collectLensMaps(spec, maps);
        }
        for (const PXR_NS::SdfPayload& payload : spec->GetFieldAs<PXR_NS::SdfPayloadListOp>(PXR_NS::SdfFieldKeys->Payload).GetAppliedItems()) {
            assets->insert(payload.GetAssetPath());
        }
        for (const PXR_NS::SdfPrimSpecHandle& child : spec->GetNameChildren()) {
            collectAuthoredAssets(child, assets, maps);
        }
        for (const auto& variantSet : spec->GetVariantSets()) {
            const PXR_NS::SdfVariantSetSpecHandle set = variantSet.second;
            for (const PXR_NS::SdfVariantSpecHandle& variant : set->GetVariantList()) {
                collectAuthoredAssets(variant->GetPrimSpec(), assets, maps);
            }
        }
    }
} // anonymous namespace

std::set<std::string>
getAuthoredPayloadAssets(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::set<std::string> assets;

    if (layer) {
        collectAuthoredAssets(layer->GetPseudoRoot(), &assets, nullptr);
    }

    return assets;
}

std::vector<PXR_NS::SdfLayerRefPtr>
getFileLayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                    std::vector<std::string>* missingPaths,
                    std::vector<std::string>* payloadPaths,
                    std::vector<std::string>* lensMapPaths)
{
    std::vector<PXR_NS::SdfLayerRefPtr> closure;

    if (!layer) {
        return closure;
    }

    // GetCompositionAssetDependencies lists one layer's own sublayer, reference and payload asset
    // paths, without recursing (sdf/layer.h), so the walk recurses itself. It does not say which
    // is which, so the layer's payloads are subtracted: an asset both referenced and payloaded
    // goes unopened here, and the stage composing the reference opens it.
    std::set<std::string> visited;
    std::set<std::string> missing;
    std::set<std::string> payloads;
    std::set<std::string> lensMaps;
    std::vector<PXR_NS::SdfLayerRefPtr> pending(1, layer);
    PXR_NS::TfErrorMark mark;
    while (!pending.empty()) {
        const PXR_NS::SdfLayerRefPtr current = pending.back();
        pending.pop_back();
        if (!visited.insert(current->GetIdentifier()).second) {
            continue;
        }
        if (!isSessionLayer(current)) {
            closure.push_back(current);
        }
        std::set<std::string> authoredPayloads;
        std::set<std::string> authoredMaps;
        collectAuthoredAssets(current->GetPseudoRoot(), &authoredPayloads, lensMapPaths ? &authoredMaps : nullptr);
        for (const std::string& map : authoredMaps) {
            if (map.empty() || SceneLensMaps::isLiveUri(map)) {
                continue;
            }
            const std::string anchored = PXR_NS::SdfComputeAssetPathRelativeToLayer(current, map);
            // The path a stage reads the map at, which is the one its loads are stamped under.
            const std::string resolved = PXR_NS::ArGetResolver().Resolve(anchored).GetPathString();
            const std::string& path = resolved.empty() ? anchored : resolved;
            if (!path.empty() && lensMaps.insert(path).second) {
                lensMapPaths->push_back(path);
            }
        }
        for (const std::string& assetPath : current->GetCompositionAssetDependencies()) {
            if (assetPath.empty()) {
                continue;
            }
            if (authoredPayloads.count(assetPath)) {
                const std::string anchored = PXR_NS::SdfComputeAssetPathRelativeToLayer(current, assetPath);
                if (payloadPaths && !anchored.empty() && payloads.insert(anchored).second) {
                    payloadPaths->push_back(anchored);
                }
                continue;
            }
            // Resolves assetPath against current's location; FindOrOpenRelativeToLayer needs a
            // valid anchor, which current is.
            const PXR_NS::SdfLayerRefPtr dependency = PXR_NS::SdfLayer::FindOrOpenRelativeToLayer(current, assetPath);
            if (dependency) {
                pending.push_back(dependency);
            } else if (missingPaths) {
                const std::string anchored = PXR_NS::SdfComputeAssetPathRelativeToLayer(current, assetPath);
                if (!anchored.empty() && missing.insert(anchored).second) {
                    missingPaths->push_back(anchored);
                }
            }
        }
    }
    // A missing or unreadable dependency is the stage's error to report when it composes, not
    // this walk's.
    mark.Clear();

    return closure;
}

std::vector<PXR_NS::SdfLayerRefPtr>
getOpenFileLayers(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfLayerRefPtr> open;

    if (!layer) {
        return open;
    }
    std::set<std::string> visited;
    std::vector<PXR_NS::SdfLayerRefPtr> pending(1, layer);
    while (!pending.empty()) {
        const PXR_NS::SdfLayerRefPtr current = pending.back();
        pending.pop_back();
        if (!visited.insert(current->GetIdentifier()).second) {
            continue;
        }
        if (!current->IsAnonymous()) {
            open.push_back(current);
        }
        for (const std::string& assetPath : current->GetCompositionAssetDependencies()) {
            if (assetPath.empty()) {
                continue;
            }
            const PXR_NS::SdfLayerHandle dependency = PXR_NS::SdfLayer::FindRelativeToLayer(current, assetPath);
            if (dependency) {
                pending.push_back(PXR_NS::SdfLayerRefPtr(dependency));
            }
        }
    }

    return open;
}

namespace {
    std::atomic<std::uint64_t> fileLayerReloadCount(0);

    const char* const kReloadFailed = "Some USD files could not be read again.";

    // Inside a barrier write.
    bool
    reloadInWrite(const std::set<PXR_NS::SdfLayerHandle>& fileLayers)
    {
        // Only layers whose file changed since they were read reload (force = false compares
        // modification times, sdf/layer.h). All of them in one call: ReloadLayers wraps the
        // reloads in one change block (OpenUSD v26.08 sdf/layer.cpp), so each stage recomposes
        // once.
        //
        // SdfLayer::Reload opens its own change block too (sdf/layer.cpp, _Reload), and the usdMtlx
        // format reads a file by composing it on an in-memory UsdStage: inside any change block that
        // stage never sees the prims it defines, DefinePrim fails and the layer comes back empty. So
        // the .mtlx layers are read into fresh anonymous layers outside every block, then their
        // content is transferred in. That re-read is unconditional: no modification-time check.
        std::set<PXR_NS::SdfLayerHandle> others;
        bool reloaded = true;
        for (const PXR_NS::SdfLayerHandle& layer : fileLayers) {
            if (layer && layer->GetFileFormat() && (layer->GetFileFormat()->GetFormatId() == "mtlx")) {
                layer->UpdateAssetInfo();
                const PXR_NS::SdfLayerRefPtr fresh = PXR_NS::SdfLayer::OpenAsAnonymous(layer->GetResolvedPath().GetPathString());
                if (fresh) {
                    layer->TransferContent(fresh);
                } else {
                    reloaded = false;
                }
            } else {
                others.insert(layer);
            }
        }
        if (!others.empty()) {
            reloaded = PXR_NS::SdfLayer::ReloadLayers(others, false) && reloaded;
        }
        // Counted even when some layers failed: the others may have reloaded.
        fileLayerReloadCount.fetch_add(1);

        return reloaded;
    }

    std::vector<PXR_NS::SdfLayerRefPtr>
    fileLayersOf(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
    {
        std::vector<PXR_NS::SdfLayerRefPtr> fileLayers;
        for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
            // UsdStage::Reload documents that reloading an anonymous layer clears its content.
            if (layer && !layer->IsAnonymous()) {
                fileLayers.push_back(layer);
            }
        }

        return fileLayers;
    }

    // The layers asked for by the requests waiting for one write, and that write's outcome.
    struct PendingReload {
        std::vector<PXR_NS::SdfLayerRefPtr> layers;
        // 1 reloaded, 0 some failed, -1 not run.
        std::shared_ptr<int> outcome;
    };

    std::mutex pendingReloadMutex;
    PendingReload pendingReload;
} // anonymous namespace

bool
reloadFileLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                 std::string* errorMessage)
{
    const std::vector<PXR_NS::SdfLayerRefPtr> kept = fileLayersOf(layers);
    if (kept.empty()) {
        return true;
    }
    const std::set<PXR_NS::SdfLayerHandle> fileLayers(kept.begin(), kept.end());

    bool reloaded = true;
    if (!SceneWriteBarrier::runExclusive([&fileLayers, &reloaded]() { reloaded = reloadInWrite(fileLayers); },
                                         errorMessage)) {
        return false;
    }
    if (!reloaded && errorMessage) {
        *errorMessage = kReloadFailed;
    }

    return reloaded;
}

void
requestFileLayerReload(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                       const std::function<void(bool ok, const std::string& errorMessage)>& done)
{
    const std::vector<PXR_NS::SdfLayerRefPtr> kept = fileLayersOf(layers);
    if (kept.empty()) {
        if (done) {
            done(true, std::string());
        }

        return;
    }
    std::shared_ptr<int> outcome;
    {
        std::lock_guard<std::mutex> lock(pendingReloadMutex);
        if (!pendingReload.outcome) {
            pendingReload.outcome = std::make_shared<int>(-1);
        }
        pendingReload.layers.insert(pendingReload.layers.end(), kept.begin(), kept.end());
        outcome = pendingReload.outcome;
    }
    // The first write of a batch reloads every request's layers; the others find none left.
    const auto write = []() {
        PendingReload batch;
        {
            std::lock_guard<std::mutex> lock(pendingReloadMutex);
            std::swap(batch, pendingReload);
        }
        if (batch.layers.empty() || !batch.outcome) {
            return;
        }
        const std::set<PXR_NS::SdfLayerHandle> fileLayers(batch.layers.begin(), batch.layers.end());
        *batch.outcome = reloadInWrite(fileLayers) ? 1 : 0;
    };
    SceneWriteBarrier::runExclusiveAsync(write, [outcome, done](bool ok, const std::string& errorMessage) {
        if (!done) {
            return;
        }
        if (!ok) {
            done(false, errorMessage);
        } else if (*outcome == 0) {
            done(false, kReloadFailed);
        } else {
            done(true, std::string());
        }
    });
} // requestFileLayerReload

std::uint64_t
getFileLayerReloadCount()
{
    return fileLayerReloadCount.load();
}

bool
isStalePendingLayer(const PXR_NS::SdfLayerRefPtr& layer)
{
    if (!layer || layer->IsAnonymous() || (SceneTeardown::getPendingCount() == 0)) {
        return false;
    }
    const std::string path = layer->GetRealPath();
    if (path.empty()) {
        return false;
    }

    return !FileStampRegistry::instance().matchesDisk(path);
}

std::vector<PXR_NS::SdfLayerRefPtr>
withoutStalePendingLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    std::vector<PXR_NS::SdfLayerRefPtr> kept;
    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        if (!isStalePendingLayer(layer)) {
            kept.push_back(layer);
        }
    }

    return kept;
}

double
frameToTimeCode(const ScenePayload& payload,
                double frame,
                double framesPerSecond)
{
    if (framesPerSecond <= 0.) {
        return frame;
    }

    return frame * payload.getMetadata().timeCodesPerSecond / framesPerSecond;
}

namespace {
    bool
    isIdentifierStart(char c)
    {
        return std::isalpha((unsigned char)c) || (c == '_');
    }

    bool
    isIdentifierChar(char c)
    {
        return std::isalnum((unsigned char)c) || (c == '_');
    }

    // Where an atom of a path expression can begin: what a reference may follow.
    bool
    isAtomBoundary(const std::string& text,
                   std::size_t position)
    {
        if (position == 0) {
            return true;
        }
        const char c = text[position - 1];

        return std::isspace((unsigned char)c) || (c == '+') || (c == '&') || (c == '-') || (c == '~') || (c == '(');
    }

    /**
     * @brief text with each reference written as USD's grammar has it: %name becomes %:name, and
     * /path.collection:name becomes %/path:name. Returns false with *errorMessage set when a
     * reference names a namespaced collection, which USD's grammar cannot reference.
     **/
    bool
    rewriteCollectionReferences(const std::string& text,
                                std::string* rewritten,
                                std::string* errorMessage)
    {
        static const std::string kCollectionSuffix(".collection:");
        const auto namespacedError = [&text, errorMessage](const std::string& name) {
            *errorMessage = "\"" + text + "\" references the collection \"" + name + "\", whose name has namespaces; a collection reference names a single identifier.";

            return false;
        };

        rewritten->clear();
        std::size_t i = 0;
        while (i < text.size()) {
            const char c = text[i];
            if ((c == '%') && ((i + 1) < text.size()) && isIdentifierStart(text[i + 1])) {
                std::size_t end = i + 1;
                while ((end < text.size()) && (isIdentifierChar(text[end]) || (text[end] == ':'))) {
                    ++end;
                }
                const std::string name = text.substr(i + 1, end - i - 1);
                if (name == "_") {
                    rewritten->append("%_");
                } else if (name.find(':') != std::string::npos) {
                    return namespacedError(name);
                } else {
                    rewritten->append("%:" + name);
                }
                i = end;
                continue;
            }
            if ((c == '/') && isAtomBoundary(text, i)) {
                std::size_t end = i;
                while ((end < text.size()) && (isIdentifierChar(text[end]) || (text[end] == '/'))) {
                    ++end;
                }
                if ((end > i + 1) && (text[end - 1] != '/') && (text.compare(end, kCollectionSuffix.size(), kCollectionSuffix) == 0)) {
                    std::size_t nameEnd = end + kCollectionSuffix.size();
                    while ((nameEnd < text.size()) && (isIdentifierChar(text[nameEnd]) || (text[nameEnd] == ':'))) {
                        ++nameEnd;
                    }
                    const std::string name = text.substr(end + kCollectionSuffix.size(), nameEnd - end - kCollectionSuffix.size());
                    if (!name.empty() && isIdentifierStart(name[0])) {
                        if (name.find(':') != std::string::npos) {
                            return namespacedError(name);
                        }
                        rewritten->append("%" + text.substr(i, end - i) + ":" + name);
                        i = nameEnd;
                        continue;
                    }
                }
                rewritten->append(text, i, end - i);
                i = end;
                continue;
            }
            rewritten->push_back(c);
            ++i;
        }

        return true;
    } // rewriteCollectionReferences
} // anonymous namespace

bool
parsePrimExpression(const std::string& text,
                    PXR_NS::SdfPathExpression* expression,
                    std::string* errorMessage)
{
    *expression = PXR_NS::SdfPathExpression();
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        return true;
    }
    std::string usdText = text;
    if ((text.find('%') != std::string::npos) || (text.find(".collection:") != std::string::npos)) {
        if (!rewriteCollectionReferences(text, &usdText, errorMessage)) {
            return false;
        }
    }
    PXR_NS::SdfPathExpression parsed;
    {
        PXR_NS::TfErrorMark mark;
        parsed = PXR_NS::SdfPathExpression(usdText);
        mark.Clear();
    }
    if (!parsed.GetParseError().empty()) {
        *errorMessage = "\"" + text + "\" is not a valid prim selection: " + parsed.GetParseError();

        return false;
    }
    if (!parsed.IsAbsolute()) {
        *errorMessage = "\"" + text + "\" holds a relative path; prim selections name absolute paths such as /World/Geo or //*Light*.";

        return false;
    }
    *expression = parsed;

    return true;
}

namespace {
    /**
     * Where %name references find their collection on each stage, so that resolving a pattern
     * does not walk the whole stage per reference. A collection exists through its prim's applied
     * schemas, and what Traverse() visits through activation, loading and definition: all of
     * them resync the prim, so only a resync forgets a stage's names. One listener for every
     * stage, never destroyed: TfNotice::Revoke() does not wait for a delivery already running on
     * the writing thread, so a listener freed with its stage could be called after it is gone.
     **/
    class CollectionNameIndex
        : public PXR_NS::TfWeakBase {
    public:
        static CollectionNameIndex& instance()
        {
            static CollectionNameIndex* index = new CollectionNameIndex();

            return *index;
        }

        // The first collection named name in stage->Traverse() order.
        PXR_NS::UsdCollectionAPI find(const PXR_NS::UsdStageRefPtr& stage,
                                      const PXR_NS::TfToken& name)
        {
            const PXR_NS::UsdStage* raw = get_pointer(stage);
            // A pass that does not return saw the stage resync during its search.
            for (;;) {
                bool watched = false;
                bool known = false;
                PXR_NS::SdfPath path;
                U64 serial = 0;
                std::vector<PXR_NS::TfNotice::Key> revoked;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    sweep(&revoked);
                    const auto found = _stages.find(raw);
                    if (found != _stages.end()) {
                        watched = true;
                        serial = found->second.serial;
                        const auto named = found->second.names.find(name);
                        if (named != found->second.names.end()) {
                            known = true;
                            path = named->second;
                        }
                    }
                }
                revoke(&revoked);
                if (known) {
                    return path.IsEmpty() ? PXR_NS::UsdCollectionAPI() : PXR_NS::UsdCollectionAPI(stage->GetPrimAtPath(path), name);
                }
                if (!watched) {
                    watch(stage);
                    continue;
                }
                for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
                    if (PXR_NS::UsdCollectionAPI(prim, name)) {
                        path = prim.GetPath();
                        break;
                    }
                }
                std::lock_guard<std::mutex> lock(_mutex);
                const auto found = _stages.find(raw);
                if ((found == _stages.end()) || (found->second.serial != serial)) {
                    continue;
                }
                found->second.names[name] = path;

                return path.IsEmpty() ? PXR_NS::UsdCollectionAPI() : PXR_NS::UsdCollectionAPI(stage->GetPrimAtPath(path), name);
            }
        }

    private:
        struct StageRecord {
            PXR_NS::UsdStagePtr stage;
            PXR_NS::TfNotice::Key key;
            // Changes on every resync, so a search that spans one is not kept.
            U64 serial = 0;
            // The prim holding each name's collection, the empty path for none.
            std::map<PXR_NS::TfToken, PXR_NS::SdfPath> names;
        };

        static void revoke(std::vector<PXR_NS::TfNotice::Key>* keys)
        {
            for (PXR_NS::TfNotice::Key& key : *keys) {
                PXR_NS::TfNotice::Revoke(key);
            }
        }

        // The listener is registered before the stage's record exists, so no resync can land
        // between a search reading the record's serial and the listener seeing it.
        void watch(const PXR_NS::UsdStageRefPtr& stage)
        {
            const PXR_NS::UsdStage* raw = get_pointer(stage);
            PXR_NS::TfNotice::Key noticeKey = PXR_NS::TfNotice::Register(PXR_NS::TfCreateWeakPtr(this), &CollectionNameIndex::changed, PXR_NS::UsdStagePtr(stage));
            std::vector<PXR_NS::TfNotice::Key> revoked;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                sweep(&revoked);
                if (_stages.find(raw) == _stages.end()) {
                    StageRecord record;
                    record.stage = PXR_NS::UsdStagePtr(stage);
                    record.key = noticeKey;
                    record.serial = ++_serial;
                    _stages.emplace(raw, std::move(record));
                } else {
                    revoked.push_back(noticeKey);
                }
            }
            revoke(&revoked);
        }

        void sweep(std::vector<PXR_NS::TfNotice::Key>* revoked)
        {
            for (auto it = _stages.begin(); it != _stages.end();) {
                if (it->second.stage) {
                    ++it;
                    continue;
                }
                revoked->push_back(it->second.key);
                it = _stages.erase(it);
            }
        }

        void changed(const PXR_NS::UsdNotice::ObjectsChanged& notice)
        {
            if (notice.GetResyncedPaths().empty()) {
                return;
            }
            std::lock_guard<std::mutex> lock(_mutex);
            const auto found = _stages.find(PXR_NS::get_pointer(notice.GetStage()));
            if (found == _stages.end()) {
                return;
            }
            found->second.serial = ++_serial;
            found->second.names.clear();
        }

        std::mutex _mutex;
        std::map<const PXR_NS::UsdStage*, StageRecord> _stages;
        U64 _serial = 0;
    };

    // Resolves the collection references of prim expressions on one stage.
    class CollectionReferenceResolver {
    public:
        CollectionReferenceResolver(const PXR_NS::UsdStageRefPtr& stage,
                                    std::vector<std::string>* warnings)
            : _stage(stage)
            , _warnings(warnings)
        {
        }

        // expression with its references resolved; owner holds the collection expression comes from, if any.
        PXR_NS::SdfPathExpression resolve(const PXR_NS::SdfPathExpression& expression,
                                          const PXR_NS::UsdPrim& owner)
        {
            auto resolveOne = [this, &owner](const PXR_NS::SdfPathExpression::ExpressionReference& ref) {
                return resolveReference(ref, owner);
            };
            return expression.ResolveReferences(resolveOne);
        }

    private:
        void warn(const std::string& text)
        {
            if (_warnings && (std::find(_warnings->begin(), _warnings->end(), text) == _warnings->end())) {
                _warnings->push_back(text);
            }
        }

        std::string describeChain(const PXR_NS::SdfPath& closing) const
        {
            std::string chain;
            for (const PXR_NS::SdfPath& path : _visiting) {
                chain += path.GetString() + ", ";
            }

            return chain + closing.GetString();
        }

        void warnCycle(const PXR_NS::SdfPath& closing)
        {
            warn("Found circular dependency involving the following collections: [" + describeChain(closing) + "]; the reference matches nothing.");
        }

        PXR_NS::SdfPathExpression resolveReference(const PXR_NS::SdfPathExpression::ExpressionReference& ref,
                                                   const PXR_NS::UsdPrim& owner)
        {
            if ((ref == PXR_NS::SdfPathExpression::ExpressionReference::Weaker()) || ref.name.empty() || !_stage) {
                return PXR_NS::SdfPathExpression::Nothing();
            }
            const PXR_NS::TfToken name(ref.name);
            PXR_NS::UsdCollectionAPI collection;
            std::string label;
            if (ref.path.IsEmpty()) {
                collection = owner ? PXR_NS::UsdCollectionAPI(owner, name) : CollectionNameIndex::instance().find(_stage, name);
                label = owner ? (owner.GetPath().GetString() + ".collection:" + ref.name) : ("%" + ref.name);
            } else {
                const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(ref.path);
                if (prim) {
                    collection = PXR_NS::UsdCollectionAPI(prim, name);
                }
                label = ref.path.GetString() + ".collection:" + ref.name;
            }
            if (!collection) {
                warn("No collection " + label + " is on the stage; the reference matches nothing.");

                return PXR_NS::SdfPathExpression::Nothing();
            }

            return resolveCollection(collection);
        }

        // Whether collection, on top of _visiting, includes a collection already in the chain.
        bool findIncludeCycle(const PXR_NS::UsdCollectionAPI& collection)
        {
            PXR_NS::SdfPathVector includes;
            collection.GetIncludesRel().GetTargets(&includes);
            for (const PXR_NS::SdfPath& path : includes) {
                PXR_NS::TfToken name;
                if (!PXR_NS::UsdCollectionAPI::IsCollectionAPIPath(path, &name)) {
                    continue;
                }
                if (std::find(_visiting.begin(), _visiting.end(), path) != _visiting.end()) {
                    warnCycle(path);

                    return true;
                }
                const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(path.GetPrimPath());
                if (!prim) {
                    continue;
                }
                _visiting.push_back(path);
                const bool cycle = findIncludeCycle(PXR_NS::UsdCollectionAPI(prim, name));
                _visiting.pop_back();
                if (cycle) {
                    return true;
                }
            }

            return false;
        }

        // Whether collection decides membership by its relationships rather than its expression.
        static bool usesRelationships(const PXR_NS::UsdCollectionAPI& collection)
        {
            PXR_NS::TfToken mode;
            collection.GetModeAttr().Get(&mode);
            if (mode == PXR_NS::UsdTokens->expression) {
                return false;
            }
            if (mode == PXR_NS::UsdTokens->relationship) {
                return true;
            }
            PXR_NS::SdfPathVector includes;
            PXR_NS::SdfPathVector excludes;
            collection.GetIncludesRel().GetTargets(&includes);
            collection.GetExcludesRel().GetTargets(&excludes);
            if (!includes.empty() || !excludes.empty()) {
                return true;
            }
            bool includeRoot = false;
            collection.GetIncludeRootAttr().Get(&includeRoot);
            PXR_NS::TfToken rule;
            collection.GetExpansionRuleAttr().Get(&rule);

            return includeRoot && (rule != PXR_NS::UsdTokens->explicitOnly);
        }

        PXR_NS::SdfPathExpression resolveCollection(const PXR_NS::UsdCollectionAPI& collection)
        {
            const PXR_NS::SdfPath collectionPath = collection.GetCollectionPath();
            if (std::find(_visiting.begin(), _visiting.end(), collectionPath) != _visiting.end()) {
                warnCycle(collectionPath);

                return PXR_NS::SdfPathExpression::Nothing();
            }
            _visiting.push_back(collectionPath);
            PXR_NS::SdfPathExpression result = PXR_NS::SdfPathExpression::Nothing();
            if (usesRelationships(collection)) {
                // USD warns on its own about the include cycles its query skips; finding them
                // first keeps the warning on the node.
                if (!findIncludeCycle(collection)) {
                    const PXR_NS::UsdCollectionMembershipQuery query = collection.ComputeMembershipQuery();
                    result = PXR_NS::UsdComputePathExpressionFromCollectionMembershipQueryRuleMap(query.GetAsPathExpansionRuleMap());
                }
            } else {
                PXR_NS::SdfPathExpression membership;
                if (collection.GetMembershipExpressionAttr().Get(&membership) && !membership.IsEmpty()) {
                    result = resolve(membership.MakeAbsolute(collection.GetPrim().GetPath()), collection.GetPrim());
                }
            }
            _visiting.pop_back();

            return result;
        }

        PXR_NS::UsdStageRefPtr _stage;
        std::vector<std::string>* _warnings;
        // The collections being resolved, outermost first.
        std::vector<PXR_NS::SdfPath> _visiting;
    };

    /**
     * @brief Links parsed, the parse of expression, on stage, its collection references resolved
     * there first. Returns false with *errorMessage set when a predicate does not link.
     **/
    bool
    linkOnStage(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::SdfPathExpression& parsed,
                const std::string& expression,
                ScenePredicates::PathEval* eval,
                std::string* errorMessage,
                std::vector<std::string>* warnings)
    {
        const PXR_NS::SdfPathExpression resolved = parsed.ContainsExpressionReferences() ? resolvePrimExpressionReferences(stage, parsed, warnings) : parsed;
        std::string linkError;
        if (!ScenePredicates::link(resolved, ScenePredicates::library(), eval, &linkError)) {
            *errorMessage = "\"" + expression + "\" can't be evaluated: " + linkError;

            return false;
        }

        return true;
    }
} // anonymous namespace

PXR_NS::SdfPathExpression
resolvePrimExpressionReferences(const PXR_NS::UsdStageRefPtr& stage,
                                const PXR_NS::SdfPathExpression& expression,
                                std::vector<std::string>* warnings)
{
    if (!expression.ContainsExpressionReferences()) {
        return expression;
    }
    CollectionReferenceResolver resolver(stage, warnings);

    return resolver.resolve(expression, PXR_NS::UsdPrim());
}

namespace {
    // Prims visited between two polls of a selection's cancel function.
    const std::size_t kSelectCancelPollPrims = 1024;

    bool
    selectPrimsImpl(const PXR_NS::UsdStageRefPtr& stage,
                    const std::string& expression,
                    std::vector<PXR_NS::SdfPath>* paths,
                    std::string* errorMessage,
                    const std::function<bool()>& cancelled,
                    const PXR_NS::Usd_PrimFlagsPredicate& predicate = PXR_NS::UsdPrimDefaultPredicate,
                    std::vector<std::string>* warnings = nullptr)
    {
        paths->clear();
        PXR_NS::SdfPathExpression parsed;
        if (!parsePrimExpression(expression, &parsed, errorMessage)) {
            return false;
        }
        if (!stage || parsed.IsEmpty()) {
            return true;
        }
        ScenePredicates::PathEval eval;
        if (!linkOnStage(stage, parsed, expression, &eval, errorMessage, warnings)) {
            return false;
        }
        ScenePredicates::Searcher searcher = eval.MakeIncrementalSearcher(ScenePredicates::PrimOfPath { PXR_NS::UsdStageWeakPtr(stage) });
        PXR_NS::UsdPrimRange range = stage->Traverse(predicate);
        std::size_t visited = 0;
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            if (cancelled && ((++visited % kSelectCancelPollPrims) == 0) && cancelled()) {
                paths->clear();

                return false;
            }
            const PXR_NS::SdfPredicateFunctionResult result = searcher.Next(it->GetPath());
            if (result.GetValue()) {
                paths->push_back(it->GetPath());
            } else if (result.IsConstant()) {
                // Nothing below can match: a literal path such as /World/Box costs its depth, not
                // the stage's size.
                it.PruneChildren();
            }
        }

        return true;
    }
} // anonymous namespace

bool
selectPrims(const PXR_NS::UsdStageRefPtr& stage,
            const std::string& expression,
            std::vector<PXR_NS::SdfPath>* paths,
            std::string* errorMessage,
            bool traverseInstanceProxies,
            std::vector<std::string>* warnings)
{
    return selectPrimsImpl(stage,
                           expression,
                           paths,
                           errorMessage,
                           std::function<bool()>(),
                           traverseInstanceProxies ? PXR_NS::UsdTraverseInstanceProxies() : PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimDefaultPredicate),
                           warnings);
}

bool
selectPrimsWithPredicate(const PXR_NS::UsdStageRefPtr& stage,
                         const std::string& expression,
                         std::vector<PXR_NS::SdfPath>* paths,
                         std::string* errorMessage,
                         const PXR_NS::Usd_PrimFlagsPredicate& predicate,
                         std::vector<std::string>* warnings)
{
    return selectPrimsImpl(stage, expression, paths, errorMessage, std::function<bool()>(), predicate, warnings);
}

bool
selectPrims(const PXR_NS::UsdStageRefPtr& stage,
            const std::string& expression,
            std::vector<PXR_NS::SdfPath>* paths,
            std::string* errorMessage,
            const std::function<bool()>& cancelled)
{
    return selectPrimsImpl(stage, expression, paths, errorMessage, cancelled);
}

namespace {
    // Unlike a node's selection, a viewer's rules match an unloaded payload's own prim: it is
    // what the viewer draws a box for.
    const PXR_NS::Usd_PrimFlagsPredicate&
    drawRulePredicate()
    {
        static const PXR_NS::Usd_PrimFlagsPredicate predicate = PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract;

        return predicate;
    }

    // Whether path is root or below it.
    bool
    isAtOrBelowPath(const std::string& path,
                    const std::string& root)
    {
        if (root == "/") {
            return true;
        }

        return (path.size() >= root.size()) && (path.compare(0, root.size(), root) == 0) && ((path.size() == root.size()) || (path[root.size()] == '/'));
    }

    // Whether path is at or below one of roots, which are sorted with PathLess and none below another.
    bool
    isUnderAny(const std::string& path,
               const std::vector<std::string>& roots)
    {
        // Each root's subtree follows it in that order, so only the last root not after path can hold it.
        std::vector<std::string>::const_iterator it = std::upper_bound(roots.begin(), roots.end(), path, SceneDrawStates::PathLess());

        return (it != roots.begin()) && isAtOrBelowPath(path, *(it - 1));
    }

    // Whether one of roots, sorted as for isUnderAny(), is strictly below path.
    bool
    hasRootBelow(const std::string& path,
                 const std::vector<std::string>& roots)
    {
        std::vector<std::string>::const_iterator it = std::upper_bound(roots.begin(), roots.end(), path, SceneDrawStates::PathLess());

        return (it != roots.end()) && isAtOrBelowPath(*it, path);
    }

    struct DrawRuleWalk {
        const SceneDrawRule& rule;
        PXR_NS::TfToken kind;
        const std::function<bool()>& cancelled;
        // The layers of the stage's own layer stack that are the rule's and that are not; both
        // empty when the rule keeps to no layers.
        std::vector<PXR_NS::SdfLayerHandle> ownLayers;
        std::vector<PXR_NS::SdfLayerHandle> otherLayers;
        std::set<const PXR_NS::SdfLayer*> otherLayerSet;
        std::vector<std::pair<std::string, SceneDrawStateEnum>>* rows = nullptr;
        std::size_t visited = 0;
        bool stopped = false;

        DrawRuleWalk(const SceneDrawRule& rule,
                     const PXR_NS::UsdStageRefPtr& stage,
                     const std::function<bool()>& cancelled)
            : rule(rule)
            , kind(rule.toKind)
            , cancelled(cancelled)
        {
            if (rule.layers.empty() || !stage) {
                return;
            }
            const std::set<std::string> own(rule.layers.begin(), rule.layers.end());
            for (const PXR_NS::SdfLayerHandle& layer : stage->GetLayerStack(true)) {
                if (!layer) {
                    continue;
                }
                if (own.find(layer->GetIdentifier()) == own.end()) {
                    otherLayers.push_back(layer);
                    otherLayerSet.insert(PXR_NS::get_pointer(layer));
                } else {
                    ownLayers.push_back(layer);
                }
            }
            if (otherLayers.empty()) {
                ownLayers.clear();
            }
        }

        bool walks() const
        {
            return (rule.levels > 0) || !rule.toKind.empty();
        }

        bool poll()
        {
            if (!stopped && cancelled && ((++visited % kSelectCancelPollPrims) == 0) && cancelled()) {
                stopped = true;
            }

            return !stopped;
        }

        // Whether only the other layers of the stage's own stack author prim: a node other than the
        // rule's added it, so its draw is not the rule's to set. A spec through a reference or a
        // payload is in none of them, and keeps the prim.
        bool addedElsewhere(const PXR_NS::UsdPrim& prim) const
        {
            if (otherLayers.empty()) {
                return false;
            }
            const PXR_NS::SdfPath& path = prim.GetPath();
            for (const PXR_NS::SdfLayerHandle& layer : ownLayers) {
                if (layer->HasSpec(path)) {
                    return false;
                }
            }
            bool other = false;
            for (const PXR_NS::SdfLayerHandle& layer : otherLayers) {
                if (layer->HasSpec(path)) {
                    other = true;
                    break;
                }
            }
            if (!other) {
                return false;
            }
            // Composing the prim's stack is costly, so only a prim another layer authors gets it,
            // to find whether a reference or a payload authors it too.
            for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
                if (spec && (otherLayerSet.find(PXR_NS::get_pointer(spec->GetLayer())) == otherLayerSet.end())) {
                    return false;
                }
            }

            return true;
        }

        void add(const PXR_NS::UsdPrim& prim,
                 SceneDrawStateEnum state)
        {
            rows->emplace_back(prim.GetPath().GetString(), state);
        }

        void levels(const PXR_NS::UsdPrim& prim,
                    int depth)
        {
            if (!poll()) {
                return;
            }
            if ((depth >= rule.levels) || isUnloadedPayload(prim)) {
                add(prim, rule.state);

                return;
            }
            add(prim, eSceneDrawStatePassThrough);
            for (const PXR_NS::UsdPrim& child : prim.GetFilteredChildren(drawRulePredicate())) {
                if (!addedElsewhere(child)) {
                    levels(child, depth + 1);
                }
            }
        }

        // Whether prim or a prim below it took the rule's state.
        bool toKind(const PXR_NS::UsdPrim& prim)
        {
            if (!poll()) {
                return false;
            }
            PXR_NS::TfToken primKind;
            if ((PXR_NS::UsdModelAPI(prim).GetKind(&primKind) && PXR_NS::KindRegistry::IsA(primKind, kind)) || isUnloadedPayload(prim)) {
                add(prim, rule.state);

                return true;
            }
            bool reached = false;
            for (const PXR_NS::UsdPrim& child : prim.GetFilteredChildren(drawRulePredicate())) {
                if (!addedElsewhere(child)) {
                    reached = toKind(child) || reached;
                }
            }
            if (reached) {
                // After the prims below: Pass Through blocks nothing, so it switches none of them.
                add(prim, eSceneDrawStatePassThrough);
            }

            return reached;
        }

        // Fills match's rows. False once cancelled.
        bool match(const PXR_NS::UsdStageRefPtr& stage,
                   SceneDrawRuleMatch* match)
        {
            match->rows.clear();
            if (!walks()) {
                match->rows.emplace_back(match->path, rule.state);

                return true;
            }
            if (!stage) {
                return true;
            }
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(match->path));
            if (!prim || !prim.IsActive() || !prim.IsDefined() || prim.IsAbstract()) {
                return true;
            }
            rows = &match->rows;
            if (rule.toKind.empty()) {
                levels(prim, 0);
            } else {
                toKind(prim);
            }
            rows = nullptr;

            return !stopped;
        }
    };

    void
    getLiteralPaths(const PrimSelector::Reach& reach,
                    std::vector<std::string>* paths)
    {
        for (const std::string& literal : reach.literals) {
            if (PXR_NS::SdfPath::IsValidPathString(literal) && PXR_NS::SdfPath(literal).IsAbsoluteRootOrPrimPath()) {
                paths->push_back(literal);
            }
        }
    }

    /**
     * @brief selectPrimsImpl() over the subtrees at roots only, sorted as for isUnderAny(). The
     * ancestors of each root go through the search first, as a whole traversal would take them,
     * since a pattern can match below a prim only because of what is above it.
     **/
    bool
    selectPrimsUnder(const PXR_NS::UsdStageRefPtr& stage,
                     const std::string& expression,
                     const std::vector<std::string>& roots,
                     std::vector<std::string>* paths,
                     const std::function<bool()>& cancelled)
    {
        PXR_NS::SdfPathExpression parsed;
        std::string error;
        if (!stage || !parsePrimExpression(expression, &parsed, &error) || parsed.IsEmpty()) {
            return true;
        }
        ScenePredicates::PathEval eval;
        if (!linkOnStage(stage, parsed, expression, &eval, &error, nullptr)) {
            return true;
        }
        const PXR_NS::Usd_PrimFlagsPredicate& predicate = drawRulePredicate();
        std::size_t visited = 0;
        for (const std::string& root : roots) {
            const PXR_NS::SdfPath rootPath(root);
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(rootPath);
            if (!prim || !predicate(prim)) {
                continue;
            }
            ScenePredicates::Searcher searcher = eval.MakeIncrementalSearcher(ScenePredicates::PrimOfPath { PXR_NS::UsdStageWeakPtr(stage) });
            bool pruned = false;
            for (const PXR_NS::SdfPath& ancestor : rootPath.GetPrefixes()) {
                if (ancestor == rootPath) {
                    break;
                }
                // A whole traversal never reaches below a prim the predicate leaves out.
                const PXR_NS::UsdPrim above = stage->GetPrimAtPath(ancestor);
                if (!above || !predicate(above)) {
                    pruned = true;
                    break;
                }
                const PXR_NS::SdfPredicateFunctionResult result = searcher.Next(ancestor);
                if (!result.GetValue() && result.IsConstant()) {
                    pruned = true;
                    break;
                }
            }
            if (pruned) {
                continue;
            }
            PXR_NS::UsdPrimRange range(prim, predicate);
            for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
                if (cancelled && ((++visited % kSelectCancelPollPrims) == 0) && cancelled()) {
                    return false;
                }
                const PXR_NS::SdfPredicateFunctionResult result = searcher.Next(it->GetPath());
                if (result.GetValue()) {
                    paths->push_back(it->GetPath().GetString());
                } else if (result.IsConstant()) {
                    it.PruneChildren();
                }
            }
        }

        return true;
    }

    void
    sortMatches(std::vector<SceneDrawRuleMatch>* matches)
    {
        const SceneDrawStates::PathLess less;
        std::sort(matches->begin(), matches->end(), [&less](const SceneDrawRuleMatch& a, const SceneDrawRuleMatch& b) { return less(a.path, b.path); });
    }

    // Matches rule, whose reach is reach, over the whole stage. Returns false when cancelled.
    bool
    matchDrawRule(const PXR_NS::UsdStageRefPtr& stage,
                  const SceneDrawRule& rule,
                  const PrimSelector::Reach& reach,
                  std::vector<SceneDrawRuleMatch>* ruleMatches,
                  const std::function<bool()>& cancelled)
    {
        ruleMatches->clear();
        std::vector<std::string> paths;
        if (reach.literalOnly) {
            getLiteralPaths(reach, &paths);
        } else if (stage) {
            std::vector<PXR_NS::SdfPath> selected;
            std::string error;
            if (!selectPrimsImpl(stage, rule.pattern, &selected, &error, cancelled, drawRulePredicate())) {
                return !(cancelled && cancelled());
            }
            paths.reserve(selected.size());
            for (const PXR_NS::SdfPath& path : selected) {
                paths.push_back(path.GetString());
            }
        }
        DrawRuleWalk walk(rule, stage, cancelled);
        ruleMatches->resize(paths.size());
        for (std::size_t j = 0; j < paths.size(); ++j) {
            (*ruleMatches)[j].path = paths[j];
            if (!walk.match(stage, &(*ruleMatches)[j])) {
                return false;
            }
        }
        sortMatches(ruleMatches);

        return true;
    }
} // anonymous namespace

bool
drawRulesNeedStage(const SceneDrawRules& rules)
{
    for (const SceneDrawRule& rule : rules) {
        if ((rule.levels > 0) || !rule.toKind.empty()) {
            return true;
        }
        PrimSelector::Reach reach;
        std::string error;
        if (PrimSelector::getReach(rule.pattern, &reach, &error) && !reach.literalOnly) {
            return true;
        }
    }

    return false;
}

bool
matchDrawRules(const PXR_NS::UsdStageRefPtr& stage,
               const SceneDrawRules& rules,
               SceneDrawRuleMatches* matches,
               const std::function<bool()>& cancelled)
{
    matches->assign(rules.size(), std::vector<SceneDrawRuleMatch>());
    for (std::size_t i = 0; i < rules.size(); ++i) {
        const SceneDrawRule& rule = rules[i];
        PrimSelector::Reach reach;
        std::string error;
        if (PrimSelector::isBlank(rule.pattern) || !PrimSelector::getReach(rule.pattern, &reach, &error)) {
            // The node that set the rule reports its own bad pattern.
            continue;
        }
        if (!matchDrawRule(stage, rule, reach, &(*matches)[i], cancelled)) {
            matches->clear();

            return false;
        }
    }

    return true;
} // matchDrawRules

bool
rematchDrawRulesUnder(const PXR_NS::UsdStageRefPtr& stage,
                      const SceneDrawRules& rules,
                      const std::vector<std::string>& roots,
                      SceneDrawRuleMatches* matches,
                      const std::function<bool()>& cancelled)
{
    if (matches->size() != rules.size()) {
        return matchDrawRules(stage, rules, matches, cancelled);
    }
    std::vector<std::string> covering;
    {
        // A changed load below a payload changes what the outermost payload above it composes.
        std::vector<std::string> sorted = getLoadReach(stage, roots);
        std::sort(sorted.begin(), sorted.end(), SceneDrawStates::PathLess());
        for (const std::string& root : sorted) {
            if (covering.empty() || !isAtOrBelowPath(root, covering.back())) {
                covering.push_back(root);
            }
        }
    }
    if (covering.empty()) {
        return true;
    }
    for (std::size_t i = 0; i < rules.size(); ++i) {
        const SceneDrawRule& rule = rules[i];
        PrimSelector::Reach reach;
        std::string error;
        if (PrimSelector::isBlank(rule.pattern) || !PrimSelector::getReach(rule.pattern, &reach, &error)) {
            continue;
        }
        if (reach.references) {
            // A load can bring in, or change, the collection a reference names, which moves its
            // matches anywhere on the stage, not only under the loads.
            if (!matchDrawRule(stage, rule, reach, &(*matches)[i], cancelled)) {
                return false;
            }
            continue;
        }
        DrawRuleWalk walk(rule, stage, cancelled);
        if (reach.literalOnly && !walk.walks()) {
            // Plain paths, as they are, whatever the stage holds.
            continue;
        }
        std::vector<SceneDrawRuleMatch>& ruleMatches = (*matches)[i];
        std::vector<SceneDrawRuleMatch> next;
        std::vector<std::string> redo;
        next.reserve(ruleMatches.size());
        for (SceneDrawRuleMatch& match : ruleMatches) {
            const bool under = isUnderAny(match.path, covering);
            if (under && !reach.literalOnly) {
                // Selected again below, with what the subtree holds now.
                continue;
            }
            if (under || (walk.walks() && hasRootBelow(match.path, covering))) {
                redo.push_back(match.path);
            } else {
                next.push_back(std::move(match));
            }
        }
        if (!reach.literalOnly && !selectPrimsUnder(stage, rule.pattern, covering, &redo, cancelled)) {
            return false;
        }
        for (const std::string& path : redo) {
            next.emplace_back();
            next.back().path = path;
            if (!walk.match(stage, &next.back())) {
                return false;
            }
        }
        sortMatches(&next);
        ruleMatches.swap(next);
    }

    return true;
} // rematchDrawRulesUnder

void
getDrawRulePolicy(const SceneDrawRules& rules,
                  const SceneDrawRuleMatches& matches,
                  SceneDrawStates::PolicyStates* policy)
{
    policy->clear();
    for (std::size_t i = 0; (i < rules.size()) && (i < matches.size()); ++i) {
        for (const SceneDrawRuleMatch& match : matches[i]) {
            for (const std::pair<std::string, SceneDrawStateEnum>& row : match.rows) {
                sceneAddDrawRuleMatch(row.first, row.second, rules[i].origin, policy);
            }
        }
    }
}

bool
matchDrawRules(const PXR_NS::UsdStageRefPtr& stage,
               const SceneDrawRules& rules,
               SceneDrawStates::PolicyStates* policy,
               const std::function<bool()>& cancelled)
{
    SceneDrawRuleMatches matches;
    if (!matchDrawRules(stage, rules, &matches, cancelled)) {
        policy->clear();

        return false;
    }
    getDrawRulePolicy(rules, matches, policy);

    return true;
}

PXR_NS::UsdStageLoadRules
getLoadRules(const SceneLoadSet* loadSet)
{
    PXR_NS::UsdStageLoadRules rules;

    if (!loadSet) {
        return rules;
    }
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>> entries;
    entries.reserve(loadSet->getEntries().size());
    for (const SceneLoadSet::Entry& entry : loadSet->getEntries()) {
        const PXR_NS::SdfPath path(entry.path);
        if (!path.IsAbsoluteRootOrPrimPath()) {
            continue;
        }
        PXR_NS::UsdStageLoadRules::Rule rule = PXR_NS::UsdStageLoadRules::AllRule;
        if (entry.rule == SceneLoadSet::eRuleOnly) {
            rule = PXR_NS::UsdStageLoadRules::OnlyRule;
        } else if (entry.rule == SceneLoadSet::eRuleNone) {
            rule = PXR_NS::UsdStageLoadRules::NoneRule;
        }
        entries.emplace_back(path, rule);
    }
    // USD loads the ancestors of every path a rule loads, so an OnlyRule above another loading
    // rule says nothing for its own path; and UsdStageLoadRules::Minimize() drops any rule
    // nested under an OnlyRule as redundant, which would unload the inner path. Where the rule
    // inherited from above excludes the siblings anyway, such an OnlyRule is dropped; under an
    // AllRule or no rule it is what keeps the rest of its subtree unloaded, so it becomes a
    // NoneRule, which does the same and which Minimize() leaves the inner rules under.
    std::sort(entries.begin(), entries.end(), [](const std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>& a, const std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>& b) {
        return a.first < b.first;
    });
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>> kept;
    kept.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        bool implied = false;
        bool inheritsExclusion = false;
        for (std::size_t j = i; j > 0; --j) {
            if (entries[i].first.HasPrefix(entries[j - 1].first)) {
                inheritsExclusion = (entries[j - 1].second != PXR_NS::UsdStageLoadRules::AllRule);
                break;
            }
        }
        bool loadsBelow = false;
        if (entries[i].second == PXR_NS::UsdStageLoadRules::OnlyRule) {
            // Sorted, so the paths below entries[i] follow it.
            for (std::size_t j = i + 1; (j < entries.size()) && entries[j].first.HasPrefix(entries[i].first); ++j) {
                if (entries[j].second != PXR_NS::UsdStageLoadRules::NoneRule) {
                    loadsBelow = true;
                    break;
                }
            }
        }
        implied = loadsBelow && inheritsExclusion;
        if (!implied) {
            kept.push_back(entries[i]);
            if (loadsBelow) {
                kept.back().second = PXR_NS::UsdStageLoadRules::NoneRule;
            }
        }
    }
    rules.SetRules(std::move(kept));

    return rules;
}

SceneLoadSetPtr
makeLoadSet(const PXR_NS::UsdStageLoadRules& rules)
{
    PXR_NS::UsdStageLoadRules minimal = rules;
    minimal.Minimize();
    std::vector<SceneLoadSet::Entry> entries;
    entries.reserve(minimal.GetRules().size());
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>& rule : minimal.GetRules()) {
        SceneLoadSet::RuleEnum value = SceneLoadSet::eRuleAll;
        if (rule.second == PXR_NS::UsdStageLoadRules::OnlyRule) {
            value = SceneLoadSet::eRuleOnly;
        } else if (rule.second == PXR_NS::UsdStageLoadRules::NoneRule) {
            value = SceneLoadSet::eRuleNone;
        }
        entries.push_back(SceneLoadSet::Entry { rule.first.GetString(), value });
    }

    return std::make_shared<const SceneLoadSet>(entries);
}

namespace {
    // Whether LoadAndUnload() takes path on stage: USD reports an error for a path with no prim at or
    // above it but the root, and for one at or under an inactive prim or a prototype.
    bool
    canLoadAt(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& path)
    {
        if (path.IsAbsoluteRootPath()) {
            return true;
        }
        PXR_NS::SdfPath at = path;
        PXR_NS::UsdPrim prim;
        while (!at.IsAbsoluteRootPath() && !(prim = stage->GetPrimAtPath(at))) {
            at = at.GetParentPath();
        }

        return prim && prim.IsActive() && !prim.IsInPrototype() && !prim.IsPrototype();
    }

    // The paths of paths that no other of them is an ancestor of.
    PXR_NS::SdfPathSet
    getOutermost(const PXR_NS::SdfPathSet& paths)
    {
        PXR_NS::SdfPathSet outermost;

        for (const PXR_NS::SdfPath& path : paths) {
            // Sorted, so an ancestor comes before the paths below it.
            if (outermost.empty() || !path.HasPrefix(*outermost.rbegin())) {
                outermost.insert(path);
            }
        }

        return outermost;
    }
} // anonymous namespace

std::vector<std::string>
getLoadReach(const PXR_NS::UsdStageRefPtr& stage,
             const std::vector<std::string>& prefixes)
{
    std::vector<std::string> reach;

    for (const std::string& text : prefixes) {
        const PXR_NS::SdfPath prefix(text);
        PXR_NS::SdfPath widened = prefix;
        if (stage && prefix.IsPrimPath()) {
            // The range climbs from the parent, so the last payload it meets is the outermost.
            for (const PXR_NS::SdfPath& ancestor : prefix.GetParentPath().GetAncestorsRange()) {
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(ancestor);
                if (prim && prim.HasAuthoredPayloads()) {
                    widened = ancestor;
                }
            }
        }
        const std::string path = widened.IsEmpty() ? text : widened.GetString();
        if (std::find(reach.begin(), reach.end(), path) == reach.end()) {
            reach.push_back(path);
        }
    }

    return reach;
} // getLoadReach

bool
loadChangeReaches(const SceneLoadSet* from,
                  const SceneLoadSet* to,
                  const std::vector<std::string>& prefixes)
{
    if (prefixes.empty()) {
        return false;
    }
    // A changed rule changes the effective rule of its own path, of what lies below it and of
    // its ancestors. An ancestor's own payload is the only thing of an ancestor that loads, and
    // getLoadReach() has already widened every prefix to the outermost payload above it. A
    // population path that differs populates its ancestors as well, so it reaches them the same way.
    std::vector<std::string> changedPaths = SceneLoadSet::getChangedPaths(from, to);
    const std::vector<std::string> maskChanges = SceneLoadSet::getMaskChangedPaths(from, to);
    changedPaths.insert(changedPaths.end(), maskChanges.begin(), maskChanges.end());
    for (const std::string& path : changedPaths) {
        const PXR_NS::SdfPath changed(path);
        for (const std::string& prefix : prefixes) {
            const PXR_NS::SdfPath reach(prefix);
            if (changed.HasPrefix(reach) || reach.HasPrefix(changed)) {
                return true;
            }
        }
    }

    return false;
} // loadChangeReaches

bool
applyLoadSet(const PXR_NS::UsdStageRefPtr& stage,
             const SceneLoadSet* loadSet,
             const std::function<bool()>& stop,
             bool* stopped)
{
    if (stopped) {
        *stopped = false;
    }
    // Each call is a unit that leaves the stage consistent; a stop only ever falls between them.
    const auto shouldStop = [&stop, stopped]() {
        if (stop && stop()) {
            if (stopped) {
                *stopped = true;
            }

            return true;
        }

        return false;
    };
    if (!stage) {
        return false;
    }
    const PXR_NS::UsdStageLoadRules target = getLoadRules(loadSet);
    PXR_NS::UsdStageLoadRules current = stage->GetLoadRules();
    PXR_NS::UsdStageLoadRules minimalTarget = target;
    current.Minimize();
    minimalTarget.Minimize();
    if (current == minimalTarget) {
        return false;
    }

    // What is loaded now and the target leaves out goes first, which reads no file.
    PXR_NS::SdfPathSet unloads;
    for (const PXR_NS::SdfPath& loaded : stage->GetLoadSet()) {
        if (!target.IsLoaded(loaded)) {
            unloads.insert(loaded);
        }
    }
    unloads = getOutermost(unloads);
    bool edited = false;
    if (!unloads.empty()) {
        if (shouldStop()) {
            return edited;
        }
        stage->LoadAndUnload(PXR_NS::SdfPathSet(), unloads, PXR_NS::UsdLoadWithDescendants);
        edited = true;
    }

    // Then the target's own rules, the outer ones first: an inner rule only has a prim to apply
    // to once the payload above it is in. Each LoadAndUnload() call composes the payloads it
    // loads before the next call can restrict them, so a subtree that loads in full except for
    // a rule below it is never loaded with descendants: it loads without them and its children
    // are visited one depth further down, each loading in full unless a rule lies below it too.
    PXR_NS::SdfPathSet ruled;
    PXR_NS::SdfPathSet allRules, onlyRules;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>& rule : minimalTarget.GetRules()) {
        ruled.insert(rule.first);
        if (rule.second == PXR_NS::UsdStageLoadRules::AllRule) {
            allRules.insert(rule.first);
        } else if (rule.second == PXR_NS::UsdStageLoadRules::OnlyRule) {
            onlyRules.insert(rule.first);
        }
    }
    const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
    if (ruled.find(root) == ruled.end()) {
        allRules.insert(root);
    }
    const auto hasRuleBelow = [&ruled](const PXR_NS::SdfPath& path) {
        // Sorted, so the paths below path follow it.
        const PXR_NS::SdfPathSet::const_iterator next = ruled.upper_bound(path);

        return (next != ruled.end()) && next->HasPrefix(path);
    };
    std::map<std::size_t, std::pair<PXR_NS::SdfPathSet, PXR_NS::SdfPathSet>> byDepth;
    for (const PXR_NS::SdfPath& path : allRules) {
        byDepth[path.GetPathElementCount()].first.insert(path);
    }
    for (const PXR_NS::SdfPath& path : onlyRules) {
        byDepth[path.GetPathElementCount()].second.insert(path);
    }
    // Inserting deeper keys while iterating is safe: std::map iterators stay valid and the
    // iteration reaches the new keys in order.
    for (std::pair<const std::size_t, std::pair<PXR_NS::SdfPathSet, PXR_NS::SdfPathSet>>& depth : byDepth) {
        const auto loadable = [&stage](PXR_NS::SdfPathSet* paths) {
            for (PXR_NS::SdfPathSet::iterator it = paths->begin(); it != paths->end();) {
                it = canLoadAt(stage, *it) ? std::next(it) : paths->erase(it);
            }
        };
        loadable(&depth.second.first);
        loadable(&depth.second.second);
        PXR_NS::SdfPathSet whole, carved;
        for (const PXR_NS::SdfPath& path : depth.second.first) {
            // An instance has no children of its own to visit; its prototype loads as a whole.
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            const bool instance = prim && prim.IsInstance();
            ((hasRuleBelow(path) && !instance) ? carved : whole).insert(path);
        }
        PXR_NS::SdfPathSet alone = depth.second.second;
        for (const PXR_NS::SdfPath& path : carved) {
            if (!path.IsAbsoluteRootPath()) {
                alone.insert(path);
            }
        }
        if (!whole.empty()) {
            if (shouldStop()) {
                return edited;
            }
            stage->LoadAndUnload(whole, PXR_NS::SdfPathSet(), PXR_NS::UsdLoadWithDescendants);
            edited = true;
        }
        if (!alone.empty()) {
            if (shouldStop()) {
                return edited;
            }
            stage->LoadAndUnload(alone, PXR_NS::SdfPathSet(), PXR_NS::UsdLoadWithoutDescendants);
            edited = true;
        }
        for (const PXR_NS::SdfPath& path : carved) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim) {
                continue;
            }
            for (const PXR_NS::UsdPrim& child : prim.GetAllChildren()) {
                // A child with a rule of its own is already queued under that rule.
                if (ruled.find(child.GetPath()) == ruled.end()) {
                    byDepth[depth.first + 1].first.insert(child.GetPath());
                }
            }
        }
    }
    PXR_NS::SdfPathSet reloaded;
    for (const PXR_NS::SdfPath& loaded : stage->GetLoadSet()) {
        if (!target.IsLoaded(loaded)) {
            reloaded.insert(loaded);
        }
    }
    reloaded = getOutermost(reloaded);
    if (!reloaded.empty()) {
        if (shouldStop()) {
            return edited;
        }
        stage->LoadAndUnload(PXR_NS::SdfPathSet(), reloaded, PXR_NS::UsdLoadWithDescendants);
        edited = true;
    }

    return edited;
} // applyLoadSet

std::size_t
countUnloadedPayloads(const PXR_NS::UsdStageRefPtr& stage,
                      const std::vector<std::string>& paths)
{
    if (!stage) {
        return 0;
    }
    PXR_NS::SdfPathSet roots;
    for (const std::string& text : paths) {
        const PXR_NS::SdfPath path(text);
        if (path.IsAbsoluteRootOrPrimPath()) {
            roots.insert(path);
        }
    }
    PXR_NS::SdfPathSet counted;
    for (const PXR_NS::SdfPath& root : getOutermost(roots)) {
        PXR_NS::SdfPath at = root;
        PXR_NS::UsdPrim prim;
        while (!(prim = stage->GetPrimAtPath(at)) && !at.IsAbsoluteRootPath()) {
            at = at.GetParentPath();
        }
        if (!prim || !prim.IsActive()) {
            continue;
        }
        if (at != root) {
            // The path lies inside a payload not loaded, or names no prim at all.
            if (isUnloadedPayload(prim)) {
                counted.insert(at);
            }
            continue;
        }
        // The predicate leaves IsLoaded out, or the walk would not see what it counts.
        const PXR_NS::UsdPrimRange range(prim, PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract);
        for (PXR_NS::UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
            if (isUnloadedPayload(*it)) {
                counted.insert(it->GetPath());
                it.PruneChildren();
            }
        }
    }

    return counted.size();
} // countUnloadedPayloads

double
getMetricsCorrectionAngle(const SceneMetricsCorrection& correction)
{
    if (!correction.correctUpAxis || (correction.fromUpAxis == correction.toUpAxis)) {
        return 0.;
    }

    return (correction.toUpAxis == SceneMetadata::eUpAxisZ) ? 90. : -90.;
}

double
getMetricsCorrectionScale(const SceneMetricsCorrection& correction)
{
    if (!correction.correctUnits || (correction.fromMetersPerUnit <= 0.) || (correction.toMetersPerUnit <= 0.)
        || PXR_NS::UsdGeomLinearUnitsAre(correction.fromMetersPerUnit, correction.toMetersPerUnit)) {
        return 1.;
    }

    return correction.fromMetersPerUnit / correction.toMetersPerUnit;
}

namespace {
    // name, or name with the first "_<n>" suffix that neither prim nor order has.
    PXR_NS::TfToken
    getFreeCorrectionOpName(const PXR_NS::UsdPrim& prim,
                            const PXR_NS::VtTokenArray& order,
                            const std::string& name)
    {
        const auto isFree = [&prim, &order](const PXR_NS::TfToken& candidate) {
            return !prim.HasAttribute(candidate) && (std::find(order.begin(), order.end(), candidate) == order.end());
        };
        PXR_NS::TfToken candidate(name);
        for (int i = 2; !isFree(candidate); ++i) {
            candidate = PXR_NS::TfToken(name + "_" + std::to_string(i));
        }

        return candidate;
    }

    PXR_NS::SdfAttributeSpecHandle
    getAttributeSpec(const PXR_NS::SdfLayerRefPtr& layer,
                     const PXR_NS::SdfPath& primPath,
                     const PXR_NS::TfToken& name,
                     const PXR_NS::SdfValueTypeName& typeName,
                     PXR_NS::SdfVariability variability)
    {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(layer, primPath);
        if (!prim) {
            return PXR_NS::SdfAttributeSpecHandle();
        }
        PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(primPath.AppendProperty(name));

        return spec ? spec : PXR_NS::SdfAttributeSpec::New(prim, name.GetString(), typeName, variability);
    }

    // Authors attr's value in layer scaled by scale, its default when it authors one and every
    // time sample, the sample times mapped by sourceToLayer.
    template <typename T, typename SCALE>
    void
    rescaleAttribute(const PXR_NS::SdfLayerRefPtr& layer,
                     const PXR_NS::UsdAttribute& attr,
                     const PXR_NS::SdfLayerOffset& sourceToLayer,
                     const SCALE& scale)
    {
        if (!attr || !attr.HasAuthoredValue()) {
            return;
        }
        const PXR_NS::SdfAttributeSpecHandle spec = getAttributeSpec(layer, attr.GetPrim().GetPath(), attr.GetName(), attr.GetTypeName(), attr.GetVariability());
        if (!spec) {
            return;
        }
        T value;
        if ((attr.GetResolveInfo(PXR_NS::UsdTimeCode::Default()).GetSource() == PXR_NS::UsdResolveInfoSourceDefault) && attr.Get(&value, PXR_NS::UsdTimeCode::Default())) {
            spec->SetDefaultValue(PXR_NS::VtValue(scale(value)));
        }
        std::vector<double> times;
        attr.GetTimeSamples(&times);
        for (double time : times) {
            if (attr.Get(&value, time)) {
                layer->SetTimeSample(spec->GetPath(), sourceToLayer * time, scale(value));
            }
        }
    }

    void
    rescaleCamera(const PXR_NS::SdfLayerRefPtr& layer,
                  const PXR_NS::UsdGeomCamera& camera,
                  const PXR_NS::SdfLayerOffset& sourceToLayer,
                  double scale)
    {
        const float s = (float)scale;
        const auto scaleFloat = [s](float v) { return v * s; };

        rescaleAttribute<PXR_NS::GfVec2f>(layer, camera.GetClippingRangeAttr(), sourceToLayer, [s](const PXR_NS::GfVec2f& v) { return v * s; });
        // A clipping plane (a, b, c, d) in camera space keeps its normal; its distance scales.
        rescaleAttribute<PXR_NS::VtVec4fArray>(layer, camera.GetClippingPlanesAttr(), sourceToLayer, [s](const PXR_NS::VtVec4fArray& planes) {
            PXR_NS::VtVec4fArray scaled(planes);
            for (PXR_NS::GfVec4f& plane : scaled) {
                plane[3] *= s;
            }

            return scaled;
        });
        // Lens lengths are tenths of a scene unit: scaling them keeps the lens the same physical
        // size, and the field of view, which only their ratios set, unchanged.
        for (const PXR_NS::UsdAttribute& attr : { camera.GetFocusDistanceAttr(), camera.GetFocalLengthAttr(), camera.GetHorizontalApertureAttr(),
                                                  camera.GetVerticalApertureAttr(), camera.GetHorizontalApertureOffsetAttr(), camera.GetVerticalApertureOffsetAttr() }) {
            rescaleAttribute<float>(layer, attr, sourceToLayer, scaleFloat);
        }
    }
} // anonymous namespace

std::size_t
authorMetricsCorrection(const PXR_NS::SdfLayerRefPtr& layer,
                        const PXR_NS::UsdStageRefPtr& source,
                        const SceneMetricsCorrection& correction)
{
    const double angle = getMetricsCorrectionAngle(correction);
    const double scale = getMetricsCorrectionScale(correction);

    if (!layer || !source || ((angle == 0.) && (scale == 1.))) {
        return 0;
    }

    // A prim is corrected when no xformable ancestor carries the correction to it: it is the
    // topmost xformable on its branch, or its op stack resets and so ignores its ancestors'.
    std::vector<PXR_NS::UsdPrim> targets;
    std::vector<PXR_NS::UsdPrim> cameras;
    {
        int xformableAncestors = 0;
        PXR_NS::UsdPrimRange range = PXR_NS::UsdPrimRange::PreAndPostVisit(source->GetPseudoRoot());
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            const PXR_NS::UsdPrim& prim = *it;
            const bool xformable = prim.IsA<PXR_NS::UsdGeomXformable>();
            if (it.IsPostVisit()) {
                if (xformable) {
                    --xformableAncestors;
                }
                continue;
            }
            if (xformable) {
                if ((xformableAncestors == 0) || PXR_NS::UsdGeomXformable(prim).GetResetXformStack()) {
                    targets.push_back(prim);
                }
                ++xformableAncestors;
            }
            if ((scale != 1.) && prim.IsA<PXR_NS::UsdGeomCamera>()) {
                cameras.push_back(prim);
            }
        }
    }

    PXR_NS::SdfChangeBlock block;
    for (const PXR_NS::UsdPrim& prim : targets) {
        PXR_NS::VtTokenArray order;
        PXR_NS::UsdGeomXformable(prim).GetXformOpOrderAttr().Get(&order);
        const bool resets = !order.empty() && (order[0] == PXR_NS::UsdGeomXformOpTypes->resetXformStack);

        PXR_NS::VtTokenArray corrected;
        if (resets) {
            corrected.push_back(order[0]);
        }
        if (angle != 0.) {
            const PXR_NS::TfToken name = getFreeCorrectionOpName(prim, order, "xformOp:rotateX:upAxisCorrection");
            const PXR_NS::SdfAttributeSpecHandle op = getAttributeSpec(layer, prim.GetPath(), name, PXR_NS::SdfValueTypeNames->Double, PXR_NS::SdfVariabilityVarying);
            if (op) {
                op->SetDefaultValue(PXR_NS::VtValue(angle));
                corrected.push_back(name);
            }
        }
        if (scale != 1.) {
            const PXR_NS::TfToken name = getFreeCorrectionOpName(prim, order, "xformOp:scale:unitsCorrection");
            const PXR_NS::SdfAttributeSpecHandle op = getAttributeSpec(layer, prim.GetPath(), name, PXR_NS::SdfValueTypeNames->Double3, PXR_NS::SdfVariabilityVarying);
            if (op) {
                op->SetDefaultValue(PXR_NS::VtValue(PXR_NS::GfVec3d(scale)));
                corrected.push_back(name);
            }
        }
        for (std::size_t i = resets ? 1 : 0; i < order.size(); ++i) {
            corrected.push_back(order[i]);
        }
        const PXR_NS::SdfAttributeSpecHandle orderSpec = getAttributeSpec(layer, prim.GetPath(), PXR_NS::UsdGeomTokens->xformOpOrder,
                                                                          PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform);
        if (orderSpec) {
            orderSpec->SetDefaultValue(PXR_NS::VtValue(corrected));
        }
    }
    for (const PXR_NS::UsdPrim& prim : cameras) {
        rescaleCamera(layer, PXR_NS::UsdGeomCamera(prim), correction.sourceToLayer, scale);
    }

    return targets.size();
} // authorMetricsCorrection

namespace {
    struct LayerOwner {
        // Expired once the layer is gone, so an entry outliving its layer never answers for
        // another layer allocated at the same address.
        PXR_NS::SdfLayerHandle layer;
        NodeWPtr owner;
    };

    struct LayerOwnerRegistry {
        std::mutex mutex;
        std::unordered_map<const PXR_NS::SdfLayer*, LayerOwner> owners;
        std::size_t sweepAt = 1024;
    };

    LayerOwnerRegistry&
    layerOwnerRegistry()
    {
        static LayerOwnerRegistry registry;

        return registry;
    }

    void
    recordLayerOwner(LayerOwnerRegistry& registry,
                     const PXR_NS::SdfLayerHandle& layer,
                     const NodePtr& owner)
    {
        if (!layer) {
            return;
        }
        LayerOwner& entry = registry.owners[PXR_NS::get_pointer(layer)];
        entry.layer = layer;
        entry.owner = owner;
        if (registry.owners.size() >= registry.sweepAt) {
            for (auto it = registry.owners.begin(); it != registry.owners.end();) {
                if (!it->second.layer || it->second.owner.expired()) {
                    it = registry.owners.erase(it);
                } else {
                    ++it;
                }
            }
            registry.sweepAt = std::max<std::size_t>(1024, registry.owners.size() * 2);
        }
    }
} // anonymous namespace

void
setLayerOwner(const ScenePayload& payload,
              const NodePtr& owner,
              bool topOnly)
{
    if (payload.isEmpty() || !owner) {
        return;
    }
    LayerOwnerRegistry& registry = layerOwnerRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    if (topOnly) {
        const std::shared_ptr<const ScenePayloadImpl>& impl = payload.getImpl();
        if (impl) {
            recordLayerOwner(registry, impl->top.layer, owner);
        }

        return;
    }
    for (const SceneLayerEntry& entry : getLayers(payload)) {
        recordLayerOwner(registry, entry.layer, owner);
    }
}

void
setLayerOwner(const PXR_NS::SdfLayerHandle& layer,
              const NodePtr& owner)
{
    if (!layer || !owner) {
        return;
    }
    LayerOwnerRegistry& registry = layerOwnerRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    recordLayerOwner(registry, layer, owner);
}

NodePtr
getLayerOwner(const PXR_NS::SdfLayerHandle& layer)
{
    if (!layer) {
        return NodePtr();
    }
    LayerOwnerRegistry& registry = layerOwnerRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto found = registry.owners.find(PXR_NS::get_pointer(layer));

    if ((found == registry.owners.end()) || (found->second.layer != layer)) {
        return NodePtr();
    }

    return found->second.owner.lock();
}

std::vector<std::string>
getAuthoredPrimPaths(const ScenePayload& payload,
                     const NodePtr& owner)
{
    std::set<PXR_NS::SdfPath> paths;

    if (!owner) {
        return std::vector<std::string>();
    }
    for (const SceneLayerEntry& entry : getLayers(payload)) {
        if (!entry.layer || (getLayerOwner(entry.layer) != owner)) {
            continue;
        }
        entry.layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&paths](const PXR_NS::SdfPath& path) {
            const PXR_NS::SdfPath primPath = path.GetPrimPath().StripAllVariantSelections();
            if (!primPath.IsEmpty() && (primPath != PXR_NS::SdfPath::AbsoluteRootPath())) {
                paths.insert(primPath);
            }
        });
    }
    std::vector<std::string> result;

    result.reserve(paths.size());
    for (const PXR_NS::SdfPath& path : paths) {
        result.push_back(path.GetString());
    }

    return result;
}

std::vector<PXR_NS::SdfLayerRefPtr>
getOwnedLayers(const ScenePayload& payload,
               const NodePtr& owner)
{
    std::vector<PXR_NS::SdfLayerRefPtr> layers;

    if (!owner) {
        return layers;
    }
    for (const SceneLayerEntry& entry : getLayers(payload)) {
        if (entry.layer && (getLayerOwner(entry.layer) == owner)) {
            layers.push_back(entry.layer);
        }
    }

    return layers;
}

std::string
exportLayersText(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    std::string text;

    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        std::string layerText;

        if (!layer->ExportToString(&layerText)) {
            continue;
        }
        if (!text.empty()) {
            text += "\n";
        }
        text += "# Layer: " + layer->GetIdentifier() + "\n" + layerText;
    }

    return text;
}

namespace {
    // The prim fields that hold composition arcs, ordering or the prim's identity rather than
    // values: a composed definition takes none of them.
    const std::set<PXR_NS::TfToken>&
    arcFieldKeys()
    {
        static const std::set<PXR_NS::TfToken> fields = {
            PXR_NS::SdfFieldKeys->Specifier,
            PXR_NS::SdfFieldKeys->TypeName,
            PXR_NS::SdfFieldKeys->References,
            PXR_NS::SdfFieldKeys->Payload,
            PXR_NS::SdfFieldKeys->InheritPaths,
            PXR_NS::SdfFieldKeys->Specializes,
            PXR_NS::SdfFieldKeys->VariantSetNames,
            PXR_NS::SdfFieldKeys->VariantSelection,
            PXR_NS::SdfFieldKeys->PrimOrder,
            PXR_NS::SdfFieldKeys->PropertyOrder,
        };

        return fields;
    }
} // anonymous namespace

PXR_NS::UsdStageRefPtr
beginPrimDefinition(const PXR_NS::UsdPrim& prim)
{
    if (!prim) {
        return PXR_NS::UsdStageRefPtr();
    }
    const PXR_NS::UsdStageRefPtr definition = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdPrim copy;

    switch (prim.GetSpecifier()) {
    case PXR_NS::SdfSpecifierClass:
        copy = definition->CreateClassPrim(prim.GetPath());
        break;
    case PXR_NS::SdfSpecifierOver:
        copy = definition->OverridePrim(prim.GetPath());
        break;
    default:
        copy = definition->DefinePrim(prim.GetPath(), prim.GetTypeName());
        break;
    }
    if (!copy) {
        return definition;
    }
    const std::set<PXR_NS::TfToken>& arcFields = arcFieldKeys();
    for (const auto& field : prim.GetAllAuthoredMetadata()) {
        if (arcFields.find(field.first) == arcFields.end()) {
            copy.SetMetadata(field.first, field.second);
        }
    }

    return definition;
}

void
flattenPropertyInto(const PXR_NS::UsdStageRefPtr& definition,
                    const PXR_NS::UsdProperty& property)
{
    if (!definition || !property) {
        return;
    }
    const PXR_NS::UsdPrim target = definition->GetPrimAtPath(property.GetPrimPath());

    if (target) {
        property.FlattenTo(target);
    }
}

std::string
exportDefinitionText(const PXR_NS::UsdStageRefPtr& definition)
{
    std::string text;

    if (definition) {
        definition->GetRootLayer()->ExportToString(&text);
    }

    return text;
}

namespace {
    void
    addDiffEntry(ScenePrimDiff* diff,
                 const std::string& name,
                 ScenePrimDiff::Kind kind,
                 const std::string& field,
                 double timeCode = 0.)
    {
        ScenePrimDiff::Entry entry;

        entry.name = name;
        entry.kind = kind;
        entry.field = field;
        entry.timeCode = timeCode;
        diff->entries.push_back(std::move(entry));
    }

    // Compares the metadata either side authors by composed value, so a field authored on one side
    // to what the other side's fallback gives is no difference.
    void
    diffMetadata(const PXR_NS::UsdObject& a,
                 const PXR_NS::UsdObject& b,
                 const std::string& name,
                 const std::set<PXR_NS::TfToken>& skipped,
                 ScenePrimDiff* diff)
    {
        const PXR_NS::UsdMetadataValueMap authoredA = a.GetAllAuthoredMetadata();
        const PXR_NS::UsdMetadataValueMap authoredB = b.GetAllAuthoredMetadata();
        std::set<std::string> keys;

        for (const auto& item : authoredA) {
            keys.insert(item.first.GetString());
        }
        for (const auto& item : authoredB) {
            keys.insert(item.first.GetString());
        }
        for (const std::string& key : keys) {
            const PXR_NS::TfToken token(key);

            if (skipped.find(token) != skipped.end()) {
                continue;
            }
            PXR_NS::VtValue valueA;
            PXR_NS::VtValue valueB;
            a.GetMetadata(token, &valueA);
            b.GetMetadata(token, &valueB);
            if (valueA == valueB) {
                continue;
            }
            const bool inA = (authoredA.find(token) != authoredA.end());
            const bool inB = (authoredB.find(token) != authoredB.end());
            const ScenePrimDiff::Kind kind = (inA && inB) ? ScenePrimDiff::eChanged : (inB ? ScenePrimDiff::eAdded : ScenePrimDiff::eRemoved);
            addDiffEntry(diff, name, kind, key);
        }
    }

    bool
    resolvesOverTime(const PXR_NS::UsdAttribute& attribute)
    {
        switch (attribute.GetResolveInfo().GetSource()) {
        case PXR_NS::UsdResolveInfoSourceNone:
        case PXR_NS::UsdResolveInfoSourceFallback:
        case PXR_NS::UsdResolveInfoSourceDefault:
            return false;
        default:
            return true;
        }
    }

    std::vector<double>
    diffTimeCodes(const PXR_NS::UsdAttribute& a,
                  const PXR_NS::UsdAttribute& b,
                  const SceneDiffTimes& times)
    {
        std::vector<double> timeCodes = times.timeCodes;

        if (times.hasRange) {
            timeCodes.push_back(times.firstTimeCode);
            timeCodes.push_back(times.lastTimeCode);
            const PXR_NS::GfInterval interval(times.firstTimeCode, times.lastTimeCode);
            std::vector<double> authored;
            a.GetTimeSamplesInInterval(interval, &authored);
            timeCodes.insert(timeCodes.end(), authored.begin(), authored.end());
            authored.clear();
            b.GetTimeSamplesInInterval(interval, &authored);
            timeCodes.insert(timeCodes.end(), authored.begin(), authored.end());
        }
        std::sort(timeCodes.begin(), timeCodes.end());
        timeCodes.erase(std::unique(timeCodes.begin(), timeCodes.end()), timeCodes.end());

        return timeCodes;
    }

    void
    diffAttributeValues(const PXR_NS::UsdAttribute& a,
                        const PXR_NS::UsdAttribute& b,
                        const std::string& name,
                        const SceneDiffTimes& times,
                        ScenePrimDiff* diff)
    {
        PXR_NS::VtValue defaultA;
        PXR_NS::VtValue defaultB;
        a.Get(&defaultA, PXR_NS::UsdTimeCode::Default());
        b.Get(&defaultB, PXR_NS::UsdTimeCode::Default());
        if (defaultA != defaultB) {
            addDiffEntry(diff, name, ScenePrimDiff::eChanged, "default");
        }
        // Where neither side resolves to samples, every time reads the default compared above.
        if (resolvesOverTime(a) || resolvesOverTime(b)) {
            std::vector<double> timeCodes = diffTimeCodes(a, b, times);
            // A value that cannot vary reads the same at every time, so one time tells.
            if ((timeCodes.size() > 1) && !a.ValueMightBeTimeVarying() && !b.ValueMightBeTimeVarying()) {
                timeCodes.resize(1);
            }
            for (double timeCode : timeCodes) {
                PXR_NS::VtValue valueA;
                PXR_NS::VtValue valueB;
                a.Get(&valueA, PXR_NS::UsdTimeCode(timeCode));
                b.Get(&valueB, PXR_NS::UsdTimeCode(timeCode));
                if (valueA != valueB) {
                    addDiffEntry(diff, name, ScenePrimDiff::eChanged, "timeSamples", timeCode);
                    break;
                }
            }
        }
    }

    void
    diffAttribute(const PXR_NS::UsdAttribute& a,
                  const PXR_NS::UsdAttribute& b,
                  const std::string& name,
                  const SceneDiffTimes& times,
                  bool compareValues,
                  ScenePrimDiff* diff)
    {
        if (a.GetTypeName() != b.GetTypeName()) {
            addDiffEntry(diff, name, ScenePrimDiff::eChanged, "typeName");
        }
        if (compareValues) {
            diffAttributeValues(a, b, name, times, diff);
        }
        PXR_NS::SdfPathVector connectionsA;
        PXR_NS::SdfPathVector connectionsB;
        a.GetConnections(&connectionsA);
        b.GetConnections(&connectionsB);
        if (connectionsA != connectionsB) {
            addDiffEntry(diff, name, ScenePrimDiff::eChanged, "connections");
        }
    }

    const std::set<PXR_NS::TfToken>&
    primDiffSkippedFields()
    {
        static const std::set<PXR_NS::TfToken> fields = [] {
            std::set<PXR_NS::TfToken> skipped = arcFieldKeys();
            skipped.insert(PXR_NS::SdfFieldKeys->Active);

            return skipped;
        }();

        return fields;
    }

    const std::set<PXR_NS::TfToken>&
    propertyDiffSkippedFields()
    {
        static const std::set<PXR_NS::TfToken> fields = {
            PXR_NS::SdfFieldKeys->TypeName,
            PXR_NS::SdfFieldKeys->Default,
            PXR_NS::SdfFieldKeys->TimeSamples,
            PXR_NS::SdfFieldKeys->TargetPaths,
            PXR_NS::SdfFieldKeys->ConnectionPaths,
        };

        return fields;
    }

    PXR_NS::UsdPrim
    diffPrimAt(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& path)
    {
        return stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
    }
} // anonymous namespace

bool
diffPrim(const PXR_NS::UsdStageRefPtr& stageA,
         const std::string& pathA,
         const PXR_NS::UsdStageRefPtr& stageB,
         const std::string& pathB,
         const SceneDiffTimes& times,
         ScenePrimDiff* diff,
         bool compareAttributeValues)
{
    *diff = ScenePrimDiff();
    if (!PXR_NS::SdfPath::IsValidPathString(pathA) || !PXR_NS::SdfPath::IsValidPathString(pathB)) {
        return false;
    }
    const PXR_NS::SdfPath primPathA(pathA);
    const PXR_NS::SdfPath primPathB(pathB);

    if (!primPathA.IsAbsolutePath() || !primPathA.IsPrimPath() || !primPathB.IsAbsolutePath() || !primPathB.IsPrimPath()) {
        return false;
    }
    const PXR_NS::UsdPrim a = diffPrimAt(stageA, primPathA);
    const PXR_NS::UsdPrim b = diffPrimAt(stageB, primPathB);

    diff->presentA = bool(a);
    diff->presentB = bool(b);
    if (!a || !b) {
        if (a || b) {
            addDiffEntry(diff, std::string(), b ? ScenePrimDiff::eAdded : ScenePrimDiff::eRemoved, std::string());
        }

        return true;
    }
    if ((get_pointer(stageA) == get_pointer(stageB)) && (primPathA == primPathB)) {
        return true;
    }
    if (a.GetTypeName() != b.GetTypeName()) {
        addDiffEntry(diff, std::string(), ScenePrimDiff::eChanged, "typeName");
    }
    if (a.GetSpecifier() != b.GetSpecifier()) {
        addDiffEntry(diff, std::string(), ScenePrimDiff::eChanged, "specifier");
    }
    if (a.IsActive() != b.IsActive()) {
        addDiffEntry(diff, std::string(), ScenePrimDiff::eChanged, "active");
    }
    diffMetadata(a, b, std::string(), primDiffSkippedFields(), diff);
    // The composed apiSchemas value keeps the list-op form each side authored, so the same
    // schemas prepended on one side and listed explicitly on the other would compare unequal.
    if (a.GetAppliedSchemas() == b.GetAppliedSchemas()) {
        const std::string& apiSchemas = PXR_NS::UsdTokens->apiSchemas.GetString();
        const auto sameSchemas = [&apiSchemas](const ScenePrimDiff::Entry& entry) {
            return entry.name.empty() && (entry.field == apiSchemas);
        };
        diff->entries.erase(std::remove_if(diff->entries.begin(), diff->entries.end(), sameSchemas), diff->entries.end());
    }

    std::set<std::string> names;
    for (const PXR_NS::TfToken& name : a.GetPropertyNames()) {
        names.insert(name.GetString());
    }
    for (const PXR_NS::TfToken& name : b.GetPropertyNames()) {
        names.insert(name.GetString());
    }
    for (const std::string& name : names) {
        const PXR_NS::TfToken token(name);
        const PXR_NS::UsdProperty propertyA = a.GetProperty(token);
        const PXR_NS::UsdProperty propertyB = b.GetProperty(token);

        if (!propertyA.IsDefined() || !propertyB.IsDefined()) {
            if (propertyA.IsDefined() || propertyB.IsDefined()) {
                addDiffEntry(diff, name, propertyB.IsDefined() ? ScenePrimDiff::eAdded : ScenePrimDiff::eRemoved, std::string());
            }
            continue;
        }
        const PXR_NS::UsdAttribute attributeA = propertyA.As<PXR_NS::UsdAttribute>();
        const PXR_NS::UsdAttribute attributeB = propertyB.As<PXR_NS::UsdAttribute>();

        if (bool(attributeA) != bool(attributeB)) {
            addDiffEntry(diff, name, ScenePrimDiff::eChanged, "propertyType");
            continue;
        }
        if (attributeA) {
            diffAttribute(attributeA, attributeB, name, times, compareAttributeValues, diff);
        } else {
            PXR_NS::SdfPathVector targetsA;
            PXR_NS::SdfPathVector targetsB;
            propertyA.As<PXR_NS::UsdRelationship>().GetTargets(&targetsA);
            propertyB.As<PXR_NS::UsdRelationship>().GetTargets(&targetsB);
            if (targetsA != targetsB) {
                addDiffEntry(diff, name, ScenePrimDiff::eChanged, "targets");
            }
        }
        diffMetadata(propertyA, propertyB, name, propertyDiffSkippedFields(), diff);
    }

    return true;
}

namespace {
    const PXR_NS::Usd_PrimFlagsPredicate&
    diffWalkPredicate()
    {
        static const PXR_NS::Usd_PrimFlagsPredicate predicate = PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimAllPrimsPredicate);

        return predicate;
    }

    std::vector<PXR_NS::UsdPrim>
    diffChildren(const PXR_NS::UsdPrim& prim)
    {
        std::vector<PXR_NS::UsdPrim> children;

        if (prim) {
            for (const PXR_NS::UsdPrim& child : prim.GetFilteredChildren(diffWalkPredicate())) {
                children.push_back(child);
            }
        }

        return children;
    }

    std::vector<PXR_NS::TfToken>
    diffChildNames(const PXR_NS::UsdPrim& prim)
    {
        std::vector<PXR_NS::TfToken> names;

        for (const PXR_NS::UsdPrim& child : diffChildren(prim)) {
            names.push_back(child.GetName());
        }

        return names;
    }

    void
    dropInstancingEntries(ScenePrimDiff* diff)
    {
        const std::string& instanceable = PXR_NS::SdfFieldKeys->Instanceable.GetString();
        const auto dropped = [&instanceable](const ScenePrimDiff::Entry& entry) {
            return entry.name.empty() && (entry.field == instanceable);
        };

        diff->entries.erase(std::remove_if(diff->entries.begin(), diff->entries.end(), dropped), diff->entries.end());
    }

    void
    addPrimOrderEntry(SceneStageDiff* diff,
                      const std::string& path)
    {
        if (diff->prims.empty() || (diff->prims.back().path != path)) {
            SceneStageDiff::Prim prim;

            prim.path = path;
            prim.diff.presentA = true;
            prim.diff.presentB = true;
            diff->prims.push_back(std::move(prim));
        }
        std::vector<ScenePrimDiff::Entry>& entries = diff->prims.back().diff.entries;
        ScenePrimDiff::Entry entry;

        entry.kind = ScenePrimDiff::eChanged;
        entry.field = "primOrder";
        const auto isProperty = [](const ScenePrimDiff::Entry& other) {
            return !other.name.empty();
        };

        entries.insert(std::find_if(entries.begin(), entries.end(), isProperty), std::move(entry));
    }

    struct StageDiffWalk {
        PXR_NS::UsdStageRefPtr base;
        PXR_NS::UsdStageRefPtr layer;
        const SceneDiffTimes* times = nullptr;
        const std::function<bool()>* aborted = nullptr;
        SceneStageDiff* diff = nullptr;
        // Whether anything differs under the instances of a Base prototype and a Layer prototype.
        std::map<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>, bool> prototypesDiffer;
        bool stopped = false;
    };

    void
    walkStages(StageDiffWalk& walk,
               const PXR_NS::UsdPrim& base,
               const PXR_NS::UsdPrim& layer,
               const PXR_NS::SdfPath& path)
    {
        if (*walk.aborted && (*walk.aborted)()) {
            walk.stopped = true;

            return;
        }
        const std::string pathString = path.GetString();

        if (!path.IsAbsoluteRootPath()) {
            SceneStageDiff::Prim prim;

            prim.path = pathString;
            diffPrim(walk.base, pathString, walk.layer, pathString, *walk.times, &prim.diff);
            dropInstancingEntries(&prim.diff);
            if (!prim.diff.entries.empty()) {
                walk.diff->prims.push_back(std::move(prim));
            }
            if (!base || !layer || !layer.IsActive()) {
                return;
            }
        }
        std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath> prototypes;
        const bool instances = base.IsInstance() && layer.IsInstance();
        if (instances) {
            prototypes = std::make_pair(base.GetPrototype().GetPath(), layer.GetPrototype().GetPath());
            const auto found = walk.prototypesDiffer.find(prototypes);
            if ((found != walk.prototypesDiffer.end()) && !found->second) {
                return;
            }
        }
        const std::size_t before = walk.diff->prims.size();
        std::map<PXR_NS::TfToken, PXR_NS::UsdPrim> baseByName;
        std::map<PXR_NS::TfToken, PXR_NS::UsdPrim> layerByName;
        const std::vector<PXR_NS::UsdPrim> baseChildren = diffChildren(base);
        const std::vector<PXR_NS::UsdPrim> layerChildren = diffChildren(layer);

        for (const PXR_NS::UsdPrim& child : baseChildren) {
            baseByName.emplace(child.GetName(), child);
        }
        for (const PXR_NS::UsdPrim& child : layerChildren) {
            layerByName.emplace(child.GetName(), child);
        }
        std::vector<PXR_NS::TfToken> layerOrder;
        std::vector<PXR_NS::TfToken> baseOrder;
        for (const PXR_NS::UsdPrim& child : layerChildren) {
            if (child.IsActive() || (baseByName.count(child.GetName()) != 0)) {
                layerOrder.push_back(child.GetName());
            }
        }
        for (const PXR_NS::UsdPrim& child : baseChildren) {
            if (child.IsActive() || (layerByName.count(child.GetName()) != 0)) {
                baseOrder.push_back(child.GetName());
            }
        }
        const std::set<PXR_NS::TfToken> inLayer(layerOrder.begin(), layerOrder.end());
        const std::set<PXR_NS::TfToken> inBase(baseOrder.begin(), baseOrder.end());

        // Composition lists a prim's children from the weakest layer up, each stronger layer
        // appending the names it adds, so a delta over Base gives this order without a primOrder.
        std::vector<PXR_NS::TfToken> composedOrder;
        for (const PXR_NS::TfToken& name : baseOrder) {
            if (inLayer.count(name) != 0) {
                composedOrder.push_back(name);
            }
        }
        for (const PXR_NS::TfToken& name : layerOrder) {
            if (inBase.count(name) == 0) {
                composedOrder.push_back(name);
            }
        }
        const bool reordered = (composedOrder != layerOrder);
        if (reordered) {
            addPrimOrderEntry(walk.diff, pathString);
        }
        for (const PXR_NS::TfToken& name : layerOrder) {
            const auto found = baseByName.find(name);
            walkStages(walk, (found != baseByName.end()) ? found->second : PXR_NS::UsdPrim(), layerByName[name], path.AppendChild(name));
            if (walk.stopped) {
                return;
            }
        }
        for (const PXR_NS::TfToken& name : baseOrder) {
            if (inLayer.count(name) == 0) {
                walkStages(walk, baseByName[name], PXR_NS::UsdPrim(), path.AppendChild(name));
                if (walk.stopped) {
                    return;
                }
            }
        }
        if (instances) {
            walk.prototypesDiffer[prototypes] = reordered || (walk.diff->prims.size() != before);
        }
    } // walkStages

    std::vector<std::string>
    differingStageFields(const SceneMetadata& base,
                         const SceneMetadata& layer)
    {
        std::vector<std::string> fields;

        if (base.upAxis != layer.upAxis) {
            fields.push_back(PXR_NS::UsdGeomTokens->upAxis.GetString());
        }
        if (base.metersPerUnit != layer.metersPerUnit) {
            fields.push_back(PXR_NS::UsdGeomTokens->metersPerUnit.GetString());
        }
        if (base.timeCodesPerSecond != layer.timeCodesPerSecond) {
            fields.push_back(PXR_NS::SdfFieldKeys->TimeCodesPerSecond.GetString());
        }
        if (base.defaultPrim != layer.defaultPrim) {
            fields.push_back(PXR_NS::SdfFieldKeys->DefaultPrim.GetString());
        }
        if (base.renderSettingsPrimPath != layer.renderSettingsPrimPath) {
            fields.push_back(PXR_NS::UsdRenderTokens->renderSettingsPrimPath.GetString());
        }

        return fields;
    }
} // anonymous namespace

bool
diffStages(const PXR_NS::UsdStageRefPtr& base,
           const PXR_NS::UsdStageRefPtr& layer,
           const SceneDiffTimes& times,
           const std::function<bool()>& aborted,
           SceneStageDiff* diff)
{
    *diff = SceneStageDiff();
    if (!base || !layer) {
        return false;
    }
    if (get_pointer(base) == get_pointer(layer)) {
        return true;
    }
    diff->stageFields = differingStageFields(readLayerMetadata(PXR_NS::SdfLayerRefPtr(base->GetRootLayer()), SceneMetadata()),
                                             readLayerMetadata(PXR_NS::SdfLayerRefPtr(layer->GetRootLayer()), SceneMetadata()));

    StageDiffWalk walk;
    walk.base = base;
    walk.layer = layer;
    walk.times = &times;
    walk.aborted = &aborted;
    walk.diff = diff;
    walkStages(walk, base->GetPseudoRoot(), layer->GetPseudoRoot(), PXR_NS::SdfPath::AbsoluteRootPath());

    return !walk.stopped;
}

namespace {
    std::string
    cannotRemoveWarning(const std::string& field,
                        const std::string& path)
    {
        return field + " on " + path + " cannot be removed by a layer";
    }

    struct DeltaWriter {
        PXR_NS::UsdStageRefPtr base;
        PXR_NS::UsdStageRefPtr layerStage;
        const SceneDiffTimes* times = nullptr;
        PXR_NS::SdfLayerRefPtr layer;
        std::vector<std::string>* warnings = nullptr;
        const std::function<bool()>* aborted = nullptr;
        std::set<PXR_NS::SdfPath> deinstanced;

        void warn(const std::string& warning) const
        {
            if (warnings) {
                warnings->push_back(warning);
            }
        }

        bool stop() const
        {
            return *aborted && (*aborted)();
        }
    };

    // Opinions under an instance are ignored while it stays one, since its descendants come from
    // the prototype, which the instance's own layer stack does not author.
    void
    deinstanceAround(DeltaWriter& writer,
                     const PXR_NS::SdfPath& path,
                     bool includeSelf)
    {
        const PXR_NS::SdfPath start = includeSelf ? path : path.GetParentPath();
        const PXR_NS::UsdPrim startPrim = writer.base->GetPrimAtPath(start);

        if (!startPrim || (!startPrim.IsInstance() && !startPrim.IsInstanceProxy())) {
            return;
        }
        std::vector<PXR_NS::SdfPath> instances;
        for (PXR_NS::SdfPath ancestor = start; ancestor.IsPrimPath(); ancestor = ancestor.GetParentPath()) {
            const PXR_NS::UsdPrim prim = writer.base->GetPrimAtPath(ancestor);
            if (prim && prim.IsInstance() && (writer.deinstanced.count(ancestor) == 0)) {
                instances.push_back(ancestor);
            }
        }
        for (auto it = instances.rbegin(); it != instances.rend(); ++it) {
            writer.deinstanced.insert(*it);
            const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(writer.layer, *it);
            if (spec) {
                spec->SetInstanceable(false);
                writer.warn("Instance " + it->GetString() + " is written as a plain prim, since prims inside it differ");
            } else {
                writer.warn(it->GetString() + " cannot be written to the layer");
            }
        }
    }

    bool
    writeSubtree(DeltaWriter& writer,
                 ComposedCopy::Copier& copier,
                 const PXR_NS::UsdPrim& root)
    {
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root, diffWalkPredicate())) {
            if (writer.stop()) {
                return false;
            }
            if (!copier.copyPrim(prim, prim.GetPath())) {
                writer.warn(copier.failedPath().GetString() + " cannot be written to the layer");
                continue;
            }
            if (prim.GetSpecifier() != PXR_NS::SdfSpecifierDef) {
                const PXR_NS::SdfPrimSpecHandle spec = writer.layer->GetPrimAtPath(prim.GetPath());
                if (spec) {
                    spec->SetSpecifier(prim.GetSpecifier());
                }
            }
        }

        return true;
    }

    // The specs of object's opinions, strongest first.
    std::vector<PXR_NS::SdfSpecHandle>
    opinionStack(const PXR_NS::UsdObject& object)
    {
        std::vector<PXR_NS::SdfSpecHandle> stack;

        if (object.Is<PXR_NS::UsdPrim>()) {
            for (const PXR_NS::SdfPrimSpecHandle& spec : object.As<PXR_NS::UsdPrim>().GetPrimStack()) {
                stack.push_back(spec);
            }
        } else if (object.Is<PXR_NS::UsdProperty>()) {
            for (const PXR_NS::SdfPropertySpecHandle& spec : object.As<PXR_NS::UsdProperty>().GetPropertyStack()) {
                stack.push_back(spec);
            }
        }

        return stack;
    }

    /**
     * @brief value, found at keyPath inside the composed metadata of key, with its relative asset
     * paths made absolute against the layer of the strongest opinion holding it. Each entry of a
     * dictionary is anchored on its own, since the entries merge from different layers.
     **/
    PXR_NS::VtValue
    anchorMetadata(const PXR_NS::VtValue& value,
                   const PXR_NS::TfToken& key,
                   const std::vector<PXR_NS::SdfSpecHandle>& stack,
                   std::vector<std::string>* keyPath)
    {
        if (value.IsHolding<PXR_NS::VtDictionary>()) {
            PXR_NS::VtDictionary dictionary = value.UncheckedGet<PXR_NS::VtDictionary>();
            for (auto& item : dictionary) {
                keyPath->push_back(item.first);
                item.second = anchorMetadata(item.second, key, stack, keyPath);
                keyPath->pop_back();
            }

            return PXR_NS::VtValue(dictionary);
        }
        if (!value.IsHolding<PXR_NS::SdfAssetPath>() && !value.IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>()) {
            return value;
        }
        for (const PXR_NS::SdfSpecHandle& spec : stack) {
            if (!spec || !spec->HasInfo(key)) {
                continue;
            }
            PXR_NS::VtValue opinion = spec->GetInfo(key);
            bool found = true;
            for (const std::string& entry : *keyPath) {
                if (!opinion.IsHolding<PXR_NS::VtDictionary>()) {
                    found = false;
                    break;
                }
                const PXR_NS::VtDictionary& dictionary = opinion.UncheckedGet<PXR_NS::VtDictionary>();
                const auto inner = dictionary.find(entry);
                if (inner == dictionary.end()) {
                    found = false;
                    break;
                }
                PXR_NS::VtValue next = inner->second;
                opinion.Swap(next);
            }
            if (found) {
                return ComposedCopy::anchorAssets(value, spec->GetLayer());
            }
        }

        return value;
    }

    // Writes Layer's metadata value for key, warning about dictionary keys only Base has, since a
    // dictionary opinion merges with the weaker ones rather than replacing them.
    void
    writeMetadata(DeltaWriter& writer,
                  const PXR_NS::UsdObject& base,
                  const PXR_NS::UsdObject& layer,
                  const PXR_NS::TfToken& key,
                  const PXR_NS::SdfSpecHandle& spec,
                  const std::string& label)
    {
        if (!spec->GetSchema().IsValidFieldForSpec(key, spec->GetSpecType())) {
            return;
        }
        PXR_NS::VtValue value;
        if (!layer.GetMetadata(key, &value)) {
            return;
        }
        std::vector<std::string> keyPath;
        spec->SetInfo(key, anchorMetadata(value, key, opinionStack(layer), &keyPath));

        PXR_NS::VtValue baseValue;
        if (base && base.GetMetadata(key, &baseValue) && baseValue.IsHolding<PXR_NS::VtDictionary>() && value.IsHolding<PXR_NS::VtDictionary>()) {
            const PXR_NS::VtDictionary& layerDictionary = value.UncheckedGet<PXR_NS::VtDictionary>();
            for (const auto& item : baseValue.UncheckedGet<PXR_NS::VtDictionary>()) {
                if (layerDictionary.find(item.first) == layerDictionary.end()) {
                    writer.warn(cannotRemoveWarning(key.GetString() + ":" + item.first, label));
                }
            }
        }
    }

    void
    winningAnchors(const PXR_NS::UsdAttribute& attribute,
                   PXR_NS::SdfLayerHandle* defaultAnchor,
                   PXR_NS::SdfLayerHandle* samplesAnchor)
    {
        for (const PXR_NS::SdfPropertySpecHandle& opinion : attribute.GetPropertyStack()) {
            if (!*defaultAnchor && opinion->HasDefaultValue()) {
                *defaultAnchor = opinion->GetLayer();
            }
            if (!*samplesAnchor && (opinion->GetLayer()->GetNumTimeSamplesForPath(opinion->GetPath()) > 0)) {
                *samplesAnchor = opinion->GetLayer();
            }
        }
    }

    // A default in a stronger layer hides the time samples of weaker ones, so an animated side
    // always gets samples written alongside any default.
    void
    writeAttributeValues(DeltaWriter& writer,
                         const PXR_NS::UsdAttribute& base,
                         const PXR_NS::UsdAttribute& layer,
                         const PXR_NS::SdfAttributeSpecHandle& spec,
                         bool writeDefault)
    {
        PXR_NS::SdfLayerHandle defaultAnchor;
        PXR_NS::SdfLayerHandle samplesAnchor;

        winningAnchors(layer, &defaultAnchor, &samplesAnchor);
        if (writeDefault) {
            PXR_NS::VtValue value;
            spec->SetDefaultValue(layer.Get(&value, PXR_NS::UsdTimeCode::Default()) ? ComposedCopy::anchorAssets(value, defaultAnchor) : PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
        }
        if (!resolvesOverTime(base) && !resolvesOverTime(layer)) {
            return;
        }
        std::vector<double> timeCodes = diffTimeCodes(base, layer, *writer.times);
        if (timeCodes.empty()) {
            std::vector<double> authored;
            base.GetTimeSamples(&authored);
            timeCodes = authored;
            authored.clear();
            layer.GetTimeSamples(&authored);
            timeCodes.insert(timeCodes.end(), authored.begin(), authored.end());
            std::sort(timeCodes.begin(), timeCodes.end());
            timeCodes.erase(std::unique(timeCodes.begin(), timeCodes.end()), timeCodes.end());
        }
        if (!samplesAnchor) {
            samplesAnchor = defaultAnchor;
        }
        for (double timeCode : timeCodes) {
            PXR_NS::VtValue value;
            writer.layer->SetTimeSample(spec->GetPath(), timeCode, layer.Get(&value, PXR_NS::UsdTimeCode(timeCode)) ? ComposedCopy::anchorAssets(value, samplesAnchor) : PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
        }
    }

    PXR_NS::SdfAttributeSpecHandle
    attributeSpecFor(DeltaWriter& writer,
                     const PXR_NS::SdfPrimSpecHandle& primSpec,
                     const PXR_NS::UsdAttribute& attribute)
    {
        const PXR_NS::SdfAttributeSpecHandle existing = writer.layer->GetAttributeAtPath(primSpec->GetPath().AppendProperty(attribute.GetName()));

        if (existing) {
            return existing;
        }

        return PXR_NS::SdfAttributeSpec::New(primSpec, attribute.GetName().GetString(), attribute.GetTypeName(), attribute.GetVariability(), attribute.IsCustom());
    }

    PXR_NS::SdfRelationshipSpecHandle
    relationshipSpecFor(DeltaWriter& writer,
                        const PXR_NS::SdfPrimSpecHandle& primSpec,
                        const PXR_NS::UsdRelationship& relationship)
    {
        const PXR_NS::SdfRelationshipSpecHandle existing = writer.layer->GetRelationshipAtPath(primSpec->GetPath().AppendProperty(relationship.GetName()));

        if (existing) {
            return existing;
        }

        return PXR_NS::SdfRelationshipSpec::New(primSpec, relationship.GetName().GetString(), relationship.IsCustom());
    }

    bool
    isPropertyMetadataWritten(const std::string& field)
    {
        static const std::set<std::string> handled = {
            "",
            "default",
            "timeSamples",
            "typeName",
            "targets",
            "connections",
            "propertyType",
            "custom",
            "variability",
        };

        return handled.count(field) == 0;
    }

    void
    writeProperty(DeltaWriter& writer,
                  ComposedCopy::Copier& copier,
                  const PXR_NS::SdfPrimSpecHandle& primSpec,
                  const PXR_NS::UsdPrim& basePrim,
                  const PXR_NS::UsdPrim& layerPrim,
                  const std::string& name,
                  const std::vector<const ScenePrimDiff::Entry*>& entries)
    {
        const PXR_NS::TfToken token(name);
        const PXR_NS::UsdProperty base = basePrim.GetProperty(token);
        const PXR_NS::UsdProperty layer = layerPrim.GetProperty(token);
        const std::string label = primSpec->GetPath().AppendProperty(token).GetString();
        std::set<std::string> fields;

        for (const ScenePrimDiff::Entry* entry : entries) {
            if (entry->field.empty()) {
                if (entry->kind == ScenePrimDiff::eAdded) {
                    // A property only a type's schema gives already composes from the written type.
                    if (layer.IsAuthored() && !copier.copyProperty(layer, primSpec)) {
                        writer.warn(copier.failedPath().GetString() + " cannot be written to the layer");
                    }
                } else if (base.IsAuthored()) {
                    if (base.Is<PXR_NS::UsdAttribute>()) {
                        const PXR_NS::SdfAttributeSpecHandle spec = attributeSpecFor(writer, primSpec, base.As<PXR_NS::UsdAttribute>());
                        if (spec) {
                            spec->SetDefaultValue(PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
                        }
                    } else {
                        const PXR_NS::SdfRelationshipSpecHandle spec = relationshipSpecFor(writer, primSpec, base.As<PXR_NS::UsdRelationship>());
                        if (spec) {
                            spec->GetTargetPathList().ClearEditsAndMakeExplicit();
                        }
                    }
                }

                return;
            }
            fields.insert(entry->field);
            if ((entry->kind == ScenePrimDiff::eRemoved) && isPropertyMetadataWritten(entry->field)) {
                writer.warn(cannotRemoveWarning(entry->field, label));
            }
        }
        if (fields.count("propertyType") != 0) {
            writer.warn("propertyType on " + label + " cannot be changed by a layer");

            return;
        }
        PXR_NS::SdfSpecHandle spec;
        if (layer.Is<PXR_NS::UsdAttribute>()) {
            const PXR_NS::UsdAttribute attribute = layer.As<PXR_NS::UsdAttribute>();
            const PXR_NS::SdfAttributeSpecHandle attributeSpec = attributeSpecFor(writer, primSpec, attribute);
            if (!attributeSpec) {
                writer.warn(label + " cannot be written to the layer");

                return;
            }
            const bool typeChanged = (fields.count("typeName") != 0);
            if (typeChanged || (fields.count("default") != 0) || (fields.count("timeSamples") != 0)) {
                writeAttributeValues(writer, base.As<PXR_NS::UsdAttribute>(), attribute, attributeSpec, typeChanged || (fields.count("default") != 0));
            }
            if (fields.count("connections") != 0) {
                PXR_NS::SdfPathVector sources;
                attribute.GetConnections(&sources);
                attributeSpec->GetConnectionPathList().ClearEditsAndMakeExplicit();
                attributeSpec->GetConnectionPathList().GetExplicitItems() = sources;
            }
            spec = attributeSpec;
        } else {
            const PXR_NS::UsdRelationship relationship = layer.As<PXR_NS::UsdRelationship>();
            const PXR_NS::SdfRelationshipSpecHandle relationshipSpec = relationshipSpecFor(writer, primSpec, relationship);
            if (!relationshipSpec) {
                writer.warn(label + " cannot be written to the layer");

                return;
            }
            if (fields.count("targets") != 0) {
                PXR_NS::SdfPathVector targets;
                relationship.GetTargets(&targets);
                relationshipSpec->GetTargetPathList().ClearEditsAndMakeExplicit();
                relationshipSpec->GetTargetPathList().GetExplicitItems() = targets;
            }
            spec = relationshipSpec;
        }
        for (const ScenePrimDiff::Entry* entry : entries) {
            if ((entry->kind != ScenePrimDiff::eRemoved) && isPropertyMetadataWritten(entry->field)) {
                writeMetadata(writer, base, layer, PXR_NS::TfToken(entry->field), spec, label);
            }
        }
    } // writeProperty

    void
    writeChangedPrim(DeltaWriter& writer,
                     ComposedCopy::Copier& copier,
                     const PXR_NS::SdfPath& path,
                     const ScenePrimDiff& diff)
    {
        const PXR_NS::UsdPrim basePrim = writer.base->GetPrimAtPath(path);
        const PXR_NS::UsdPrim layerPrim = writer.layerStage->GetPrimAtPath(path);
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(writer.layer, path);
        const std::string label = path.GetString();

        if (!basePrim || !layerPrim || !spec) {
            writer.warn(label + " cannot be written to the layer");

            return;
        }
        std::map<std::string, std::vector<const ScenePrimDiff::Entry*>> properties;
        for (const ScenePrimDiff::Entry& entry : diff.entries) {
            if (!entry.name.empty()) {
                properties[entry.name].push_back(&entry);
                continue;
            }
            if (entry.field == "typeName") {
                if (layerPrim.GetTypeName().IsEmpty()) {
                    writer.warn(cannotRemoveWarning(entry.field, label));
                } else {
                    spec->SetTypeName(layerPrim.GetTypeName().GetString());
                }
            } else if (entry.field == "specifier") {
                if (layerPrim.GetSpecifier() == PXR_NS::SdfSpecifierOver) {
                    writer.warn(cannotRemoveWarning(entry.field, label));
                } else {
                    spec->SetSpecifier(layerPrim.GetSpecifier());
                }
            } else if (entry.field == "active") {
                spec->SetActive(layerPrim.IsActive());
            } else if (entry.field == "primOrder") {
                spec->SetNameChildrenOrder(diffChildNames(layerPrim));
            } else if (entry.field == PXR_NS::UsdTokens->apiSchemas.GetString()) {
                PXR_NS::SdfTokenListOp schemas;
                schemas.SetExplicitItems(layerPrim.GetAppliedSchemas());
                spec->SetInfo(PXR_NS::UsdTokens->apiSchemas, PXR_NS::VtValue(schemas));
            } else if (entry.kind == ScenePrimDiff::eRemoved) {
                writer.warn(cannotRemoveWarning(entry.field, label));
            } else {
                writeMetadata(writer, basePrim, layerPrim, PXR_NS::TfToken(entry.field), spec, label);
            }
        }
        for (const auto& property : properties) {
            writeProperty(writer, copier, spec, basePrim, layerPrim, property.first, property.second);
        }
    } // writeChangedPrim
} // anonymous namespace

bool
authorDelta(const PXR_NS::UsdStageRefPtr& base,
            const PXR_NS::UsdStageRefPtr& layerStage,
            const SceneStageDiff& diff,
            const SceneDiffTimes& times,
            const PXR_NS::SdfLayerRefPtr& layer,
            std::vector<std::string>* warnings,
            const std::function<bool()>& aborted)
{
    if (!base || !layerStage || !layer) {
        return false;
    }
    DeltaWriter writer;
    writer.base = base;
    writer.layerStage = layerStage;
    writer.times = &times;
    writer.layer = layer;
    writer.warnings = warnings;
    writer.aborted = &aborted;

    // The delta's opinions are expressed in Layer's units, so a reader needs its up axis and
    // meters per unit even when Base's match.
    const SceneMetadata layerMetadata = readLayerMetadata(PXR_NS::SdfLayerRefPtr(layerStage->GetRootLayer()), SceneMetadata());
    if (!diff.stageFields.empty()) {
        const SceneMetadata baseMetadata = readLayerMetadata(PXR_NS::SdfLayerRefPtr(base->GetRootLayer()), SceneMetadata());
        writeRootMetadata(layer, layerMetadata, &baseMetadata);
    }
    const PXR_NS::SdfPath& rootPath = PXR_NS::SdfPath::AbsoluteRootPath();
    layer->SetField(rootPath, PXR_NS::UsdGeomTokens->upAxis,
                    (layerMetadata.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
    layer->SetField(rootPath, PXR_NS::UsdGeomTokens->metersPerUnit, layerMetadata.metersPerUnit);

    ComposedCopy::Copier copier(layer);
    PXR_NS::SdfChangeBlock changeBlock;
    for (const SceneStageDiff::Prim& prim : diff.prims) {
        if (writer.stop()) {
            return false;
        }
        const PXR_NS::SdfPath path(prim.path);
        if (path.IsAbsoluteRootPath()) {
            layer->SetRootPrimOrder(diffChildNames(layerStage->GetPseudoRoot()));
            continue;
        }
        if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
            continue;
        }
        const bool reordered = std::any_of(prim.diff.entries.begin(), prim.diff.entries.end(), [](const ScenePrimDiff::Entry& entry) {
            return entry.name.empty() && (entry.field == "primOrder");
        });
        deinstanceAround(writer, path, reordered);
        if (prim.diff.presentB && !prim.diff.presentA) {
            if (!writeSubtree(writer, copier, layerStage->GetPrimAtPath(path))) {
                return false;
            }
        } else if (prim.diff.presentA && !prim.diff.presentB) {
            const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, path);
            if (spec) {
                spec->SetActive(false);
            } else {
                writer.warn(prim.path + " cannot be written to the layer");
            }
        } else if (prim.diff.presentA && prim.diff.presentB) {
            writeChangedPrim(writer, copier, path, prim.diff);
        }
    }

    return true;
} // authorDelta

NodePtr
authoringNodeOf(const PXR_NS::UsdAttribute& attribute,
                PXR_NS::UsdTimeCode time,
                std::string* layerIdentifier)
{
    if (layerIdentifier) {
        layerIdentifier->clear();
    }
    if (!attribute) {
        return NodePtr();
    }
    for (const PXR_NS::SdfPropertySpecHandle& spec : attribute.GetPropertyStack(time)) {
        if (!spec) {
            continue;
        }
        const PXR_NS::SdfLayerHandle layer = spec->GetLayer();
        const PXR_NS::SdfAttributeSpecHandle attributeSpec = PXR_NS::TfDynamic_cast<PXR_NS::SdfAttributeSpecHandle>(spec);
        const bool holdsValue = spec->HasDefaultValue() || (layer && (layer->GetNumTimeSamplesForPath(spec->GetPath()) > 0)) || (attributeSpec && attributeSpec->HasSpline());
        if (!holdsValue) {
            continue;
        }
        if (layerIdentifier && layer) {
            *layerIdentifier = layer->GetIdentifier();
        }

        return getLayerOwner(layer);
    }

    return NodePtr();
}

namespace {
    ScenePrimArc::Type
    arcTypeOf(PXR_NS::PcpArcType type)
    {
        switch (type) {
        case PXR_NS::PcpArcTypeInherit:
            return ScenePrimArc::eInherit;
        case PXR_NS::PcpArcTypeVariant:
            return ScenePrimArc::eVariant;
        case PXR_NS::PcpArcTypeRelocate:
            return ScenePrimArc::eRelocate;
        case PXR_NS::PcpArcTypeReference:
            return ScenePrimArc::eReference;
        case PXR_NS::PcpArcTypePayload:
            return ScenePrimArc::ePayload;
        case PXR_NS::PcpArcTypeSpecialize:
            return ScenePrimArc::eSpecialize;
        default:
            break;
        }

        return ScenePrimArc::eRoot;
    }

    std::string
    identifierOf(const PXR_NS::SdfLayerHandle& layer)
    {
        return layer ? layer->GetIdentifier() : std::string();
    }

    // The query's target layer is the root of the target's layer stack. In a node graph that root
    // is the stage's composed root or a graft's wrapper, which only sublayer the nodes' layers and
    // belong to no node, so the layer to name is the strongest that holds the target's spec.
    PXR_NS::SdfLayerHandle
    targetSpecLayerOf(const PXR_NS::UsdPrimCompositionQueryArc& arc)
    {
        const PXR_NS::PcpNodeRef node = arc.GetTargetNode();

        for (const PXR_NS::SdfLayerRefPtr& layer : node.GetLayerStack()->GetLayers()) {
            if (layer->HasSpec(node.GetPath())) {
                return layer;
            }
        }

        return arc.GetTargetLayer();
    }
} // anonymous namespace

ScenePrimComposition
getPrimComposition(const PXR_NS::UsdPrim& prim)
{
    ScenePrimComposition composition;

    if (!prim) {
        return composition;
    }
    if (prim.IsPrototype()) {
        composition.isPrototype = true;

        return composition;
    }
    if (prim.IsInstanceProxy()) {
        composition.isInstanceProxy = true;
        composition.prototypePath = prim.GetPrimInPrototype().GetPath().GetString();

        return composition;
    }
    PXR_NS::UsdPrimCompositionQuery query(prim);
    for (const PXR_NS::UsdPrimCompositionQueryArc& queried : query.GetCompositionArcs()) {
        ScenePrimArc arc;
        arc.type = arcTypeOf(queried.GetArcType());
        for (PXR_NS::PcpNodeRef node = queried.GetTargetNode().GetParentNode(); node; node = node.GetParentNode()) {
            ++arc.depth;
        }
        arc.ancestral = queried.IsAncestral();
        arc.implicit = queried.IsImplicit();
        arc.targetPath = queried.GetTargetPrimPath().GetString();
        const PXR_NS::SdfLayerHandle target = targetSpecLayerOf(queried);
        arc.targetLayer = identifierOf(target);
        arc.targetOwner = getLayerOwner(target);
        if (arc.type != ScenePrimArc::eRoot) {
            const PXR_NS::SdfLayerHandle introducing = queried.GetIntroducingLayer();
            arc.introducingLayer = identifierOf(introducing);
            arc.introducingOwner = getLayerOwner(introducing);
        }
        composition.arcs.push_back(std::move(arc));
    }
    if (isUnloadedPayload(prim)) {
        PXR_NS::SdfLayerHandle introducing;
        for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
            if (spec && spec->HasField(PXR_NS::SdfFieldKeys->Payload)) {
                introducing = spec->GetLayer();
                break;
            }
        }
        PXR_NS::VtValue value;
        prim.GetMetadata(PXR_NS::SdfFieldKeys->Payload, &value);
        if (value.IsHolding<PXR_NS::SdfPayloadListOp>()) {
            for (const PXR_NS::SdfPayload& payload : value.UncheckedGet<PXR_NS::SdfPayloadListOp>().GetAppliedItems()) {
                ScenePrimArc arc;
                arc.type = ScenePrimArc::ePayload;
                arc.depth = 1;
                arc.loaded = false;
                arc.targetPath = payload.GetPrimPath().GetString();
                arc.targetLayer = payload.GetAssetPath();
                arc.introducingLayer = identifierOf(introducing);
                arc.introducingOwner = getLayerOwner(introducing);
                composition.arcs.push_back(std::move(arc));
            }
        }
    }

    return composition;
}

namespace {
    SceneOpinion
    opinionOf(const PXR_NS::SdfLayerHandle& layer,
              const PXR_NS::SdfLayerOffset& offset)
    {
        SceneOpinion opinion;

        opinion.owner = getLayerOwner(layer);
        opinion.layerIdentifier = identifierOf(layer);
        opinion.layerOffset = offset.GetOffset();
        opinion.layerScale = offset.GetScale();

        return opinion;
    }
} // anonymous namespace

std::vector<SceneOpinion>
getPrimOpinions(const PXR_NS::UsdPrim& prim)
{
    std::vector<SceneOpinion> opinions;

    if (!prim) {
        return opinions;
    }
    for (const auto& entry : prim.GetPrimStackWithLayerOffsets()) {
        const PXR_NS::SdfPrimSpecHandle& spec = entry.first;
        if (!spec) {
            continue;
        }
        SceneOpinion opinion = opinionOf(spec->GetLayer(), entry.second);
        switch (spec->GetSpecifier()) {
        case PXR_NS::SdfSpecifierDef:
            opinion.primDescription = "def";
            break;
        case PXR_NS::SdfSpecifierOver:
            opinion.primDescription = "over";
            break;
        default:
            opinion.primDescription = "class";
            break;
        }
        if (!spec->GetTypeName().IsEmpty()) {
            opinion.primDescription += " " + spec->GetTypeName().GetString();
        }
        opinions.push_back(std::move(opinion));
    }

    return opinions;
}

std::vector<SceneOpinion>
getPropertyOpinions(const PXR_NS::UsdPrim& prim,
                    const PXR_NS::TfToken& name,
                    PXR_NS::UsdTimeCode time)
{
    std::vector<SceneOpinion> opinions;

    if (!prim) {
        return opinions;
    }
    const PXR_NS::UsdProperty property = prim.GetProperty(name);
    if (!property) {
        return opinions;
    }
    for (const auto& entry : property.GetPropertyStackWithLayerOffsets(time)) {
        const PXR_NS::SdfPropertySpecHandle& spec = entry.first;
        if (!spec) {
            continue;
        }
        const PXR_NS::SdfLayerHandle layer = spec->GetLayer();
        SceneOpinion opinion = opinionOf(layer, entry.second);
        opinion.propertySpec = spec;
        if (layer) {
            opinion.numTimeSamples = layer->GetNumTimeSamplesForPath(spec->GetPath());
        }
        const PXR_NS::SdfAttributeSpecHandle attributeSpec = PXR_NS::TfDynamic_cast<PXR_NS::SdfAttributeSpecHandle>(spec);
        opinion.hasSpline = attributeSpec && attributeSpec->HasSpline();
        opinions.push_back(std::move(opinion));
    }

    return opinions;
}

void
readOpinionValue(SceneOpinion* opinion)
{
    const PXR_NS::SdfPropertySpecHandle& spec = opinion->propertySpec;

    if (!spec) {
        return;
    }
    if (spec->HasDefaultValue()) {
        opinion->value = spec->GetDefaultValue();
    } else if (spec->HasField(PXR_NS::SdfFieldKeys->TargetPaths)) {
        opinion->value = spec->GetField(PXR_NS::SdfFieldKeys->TargetPaths);
    }
}

namespace {
    struct ValueTextStopped {
    };

    // Throwing is the only way out of a value's stream operator, which otherwise goes on formatting
    // every element of an array after the stream has failed.
    class BoundedTextBuffer
        : public std::streambuf {
    public:
        BoundedTextBuffer(std::size_t maxLength,
                          const std::atomic<bool>* cancelled)
            : _maxLength(maxLength)
            , _cancelled(cancelled)
        {
        }

        std::string text;
        bool cut = false;

    protected:
        int_type overflow(int_type c) override
        {
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                const char asChar = traits_type::to_char_type(c);
                xsputn(&asChar, 1);
            }

            return traits_type::not_eof(c);
        }

        std::streamsize xsputn(const char* s,
                               std::streamsize n) override
        {
            if (_cancelled && *_cancelled) {
                throw ValueTextStopped();
            }
            const std::size_t room = _maxLength - text.size();
            if (room >= (std::size_t)n) {
                text.append(s, (std::size_t)n);

                return n;
            }
            text.append(s, room);
            cut = true;
            throw ValueTextStopped();
        }

    private:
        std::size_t _maxLength;
        const std::atomic<bool>* _cancelled;
    };

    PXR_NS::UsdPrim
    primAt(const SceneStage& stage,
           const std::string& primPath)
    {
        if (!stage.getStage() || !PXR_NS::SdfPath::IsValidPathString(primPath)) {
            return PXR_NS::UsdPrim();
        }

        return stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath(primPath));
    }

    SceneAuthor
    authorOfLayer(const PXR_NS::SdfLayerHandle& layer,
                  bool schemaFallback)
    {
        SceneAuthor author;

        author.node = getLayerOwner(layer);
        author.layerIdentifier = identifierOf(layer);
        author.schemaFallback = !layer && schemaFallback;

        return author;
    }

    SceneValueSource
    valueSourceOf(PXR_NS::UsdResolveInfoSource source)
    {
        switch (source) {
        case PXR_NS::UsdResolveInfoSourceFallback:
            return eSceneValueSourceFallback;
        case PXR_NS::UsdResolveInfoSourceDefault:
            return eSceneValueSourceDefault;
        case PXR_NS::UsdResolveInfoSourceTimeSamples:
            return eSceneValueSourceTimeSamples;
        case PXR_NS::UsdResolveInfoSourceValueClips:
            return eSceneValueSourceValueClips;
        case PXR_NS::UsdResolveInfoSourceSpline:
            return eSceneValueSourceSpline;
        case PXR_NS::UsdResolveInfoSourceNone:
            break;
        }

        return eSceneValueSourceNone;
    }

    // The strongest spec authoring targets, else the strongest declaring the relationship.
    PXR_NS::SdfLayerHandle
    targetsLayer(const PXR_NS::UsdRelationship& relationship)
    {
        PXR_NS::SdfLayerHandle declaring;

        for (const PXR_NS::SdfPropertySpecHandle& spec : relationship.GetPropertyStack()) {
            if (!spec) {
                continue;
            }
            if (spec->HasField(PXR_NS::SdfFieldKeys->TargetPaths)) {
                return spec->GetLayer();
            }
            if (!declaring) {
                declaring = spec->GetLayer();
            }
        }

        return declaring;
    }

    // A prim's specifier composes to its strongest non-over, whichever layer last wrote an over.
    PXR_NS::SdfLayerHandle
    metadataLayer(const PXR_NS::SdfPrimSpecHandleVector& stack,
                  const PXR_NS::TfToken& key)
    {
        const bool isSpecifier = (key == PXR_NS::SdfFieldKeys->Specifier);
        PXR_NS::SdfLayerHandle strongest;

        for (const PXR_NS::SdfPrimSpecHandle& spec : stack) {
            if (!spec || !spec->HasField(key)) {
                continue;
            }
            if (!strongest) {
                strongest = spec->GetLayer();
            }
            if (!isSpecifier || (spec->GetSpecifier() != PXR_NS::SdfSpecifierOver)) {
                return spec->GetLayer();
            }
        }

        return strongest;
    }
} // anonymous namespace

std::string
valueText(const PXR_NS::VtValue& value,
          std::size_t maxLength,
          const std::atomic<bool>* cancelled,
          bool* cut)
{
    if (cut) {
        *cut = false;
    }
    if (value.IsEmpty()) {
        return std::string();
    }
    BoundedTextBuffer buffer(maxLength, cancelled);
    std::ostream stream(&buffer);

    // Without this the stream swallows the buffer's exception and the operator carries on.
    stream.exceptions(std::ios::badbit);
    try {
        stream << value;
    } catch (const ValueTextStopped&) {
    } catch (const std::exception&) {
    }
    if (buffer.cut) {
        // The cut may split a UTF-8 sequence, which would not convert to text.
        while (!buffer.text.empty() && ((buffer.text.back() & 0xC0) == 0x80)) {
            buffer.text.pop_back();
        }
        if (!buffer.text.empty() && (buffer.text.back() & 0x80)) {
            buffer.text.pop_back();
        }
    }
    if (cut) {
        *cut = buffer.cut;
    }

    return std::move(buffer.text);
}

std::string
layerFileOf(const std::string& layerIdentifier)
{
    if (layerIdentifier.empty() || PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(layerIdentifier)) {
        return std::string();
    }

    return PXR_NS::SdfLayer::SplitIdentifier(layerIdentifier).first;
}

std::vector<std::string>
getAttributeNames(const SceneStage& stage,
                  const std::string& primPath)
{
    std::vector<std::string> names;

    if (const PXR_NS::UsdPrim prim = primAt(stage, primPath)) {
        for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
            names.push_back(attribute.GetName().GetString());
        }
    }

    return names;
}

bool
readAttribute(const SceneStage& stage,
              const std::string& primPath,
              const std::string& name,
              double frame,
              double framesPerSecond,
              ScenePrimAttribute* attribute)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);
    const PXR_NS::UsdAttribute usdAttribute = prim ? prim.GetAttribute(PXR_NS::TfToken(name)) : PXR_NS::UsdAttribute();

    if (!usdAttribute.IsDefined()) {
        return false;
    }
    const PXR_NS::UsdTimeCode time(frameToTimeCode(stage.getPayload(), frame, framesPerSecond));

    const PXR_NS::UsdResolveInfo resolveInfo = usdAttribute.GetResolveInfo(time);

    attribute->typeName = usdAttribute.GetTypeName().GetAsToken().GetString();
    usdAttribute.Get(&attribute->value, time);
    attribute->source = valueSourceOf(resolveInfo.GetSource());
    // ValueIsBlocked() sees only a blocked default; a block among the samples resolves to them,
    // with no value at the times it covers.
    attribute->blocked = resolveInfo.ValueIsBlocked()
        || (attribute->value.IsEmpty() && ((attribute->source == eSceneValueSourceTimeSamples) || (attribute->source == eSceneValueSourceValueClips)));
    attribute->author.node = authoringNodeOf(usdAttribute, time, &attribute->author.layerIdentifier);
    attribute->author.schemaFallback = (attribute->source == eSceneValueSourceFallback);

    return true;
}

namespace {
    PXR_NS::TfTokenVector
    boundPurposes()
    {
        return { PXR_NS::UsdGeomTokens->default_, PXR_NS::UsdGeomTokens->render };
    }

    double
    timeCodeToFrame(const ScenePayload& payload,
                    double timeCode,
                    double framesPerSecond)
    {
        const double timeCodesPerSecond = payload.getMetadata().timeCodesPerSecond;

        if ((framesPerSecond <= 0.) || (timeCodesPerSecond <= 0.)) {
            return timeCode;
        }

        return timeCode * framesPerSecond / timeCodesPerSecond;
    }
} // anonymous namespace

bool
readComputed(const SceneStage& stage,
             const std::string& primPath,
             double frame,
             double framesPerSecond,
             SceneComputedValue which,
             ScenePrimAttribute* attribute)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim) {
        return false;
    }
    const PXR_NS::UsdTimeCode time(frameToTimeCode(stage.getPayload(), frame, framesPerSecond));
    const bool xformable = prim.IsA<PXR_NS::UsdGeomXformable>();
    const bool imageable = prim.IsA<PXR_NS::UsdGeomImageable>();

    *attribute = ScenePrimAttribute();
    attribute->source = eSceneValueSourceComputed;
    switch (which) {
    case eSceneComputedWorldTransform: {
        if (!xformable) {
            return false;
        }
        PXR_NS::UsdGeomXformCache cache(time);
        attribute->typeName = "matrix4d";
        attribute->value = PXR_NS::VtValue(cache.GetLocalToWorldTransform(prim));

        return true;
    }
    case eSceneComputedLocalTransform: {
        if (!xformable) {
            return false;
        }
        PXR_NS::UsdGeomXformCache cache(time);
        bool resetsXformStack = false;
        attribute->typeName = "matrix4d";
        attribute->value = PXR_NS::VtValue(cache.GetLocalTransformation(prim, &resetsXformStack));

        return true;
    }
    case eSceneComputedVisibility:
        if (!imageable) {
            return false;
        }
        attribute->typeName = "token";
        attribute->value = PXR_NS::VtValue(PXR_NS::UsdGeomImageable(prim).ComputeVisibility(time));

        return true;
    case eSceneComputedPurpose:
        if (!imageable) {
            return false;
        }
        attribute->typeName = "token";
        attribute->value = PXR_NS::VtValue(PXR_NS::UsdGeomImageable(prim).ComputePurpose());

        return true;
    case eSceneComputedMaterialAllPurposes:
    case eSceneComputedMaterialPreview: {
        if (!imageable) {
            return false;
        }
        const PXR_NS::TfToken purpose = (which == eSceneComputedMaterialPreview) ? PXR_NS::UsdShadeTokens->preview : PXR_NS::UsdShadeTokens->allPurpose;
        PXR_NS::UsdRelationship binding;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose, &binding);
        attribute->typeName = "string";
        attribute->value = PXR_NS::VtValue(material ? material.GetPath().GetString() : std::string());
        if (material && binding) {
            attribute->author = authorOfLayer(targetsLayer(binding), false);
        }

        return true;
    }
    }

    return false;
}

bool
mayHaveBounds(const SceneStage& stage,
              const std::string& primPath)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim || !prim.IsA<PXR_NS::UsdGeomXformable>()) {
        return false;
    }
    if (prim.IsA<PXR_NS::UsdGeomBoundable>() || isUnloadedPayload(prim) || PXR_NS::UsdGeomModelAPI(prim).GetExtentsHintAttr().HasAuthoredValue()) {
        return true;
    }
    const auto children = prim.GetFilteredChildren(PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimDefaultPredicate));

    return children.begin() != children.end();
}

namespace {
    // The bound cache keeps what it completed, so computing the subtrees one at a time first lets
    // a cancel land between them, and the prim's own bound then only sums them.
    const int kBoundWarmDepth = 2;
    const int kBoundWarmCalls = 4096;

    bool
    warmBounds(PXR_NS::UsdGeomBBoxCache* cache,
               const PXR_NS::UsdPrim& prim,
               int depth,
               int* calls,
               const std::function<bool()>& cancelled)
    {
        if (depth > 0) {
            for (const PXR_NS::UsdPrim& child : prim.GetFilteredChildren(PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimDefaultPredicate))) {
                if (cancelled()) {
                    return false;
                }
                if (*calls >= kBoundWarmCalls) {
                    break;
                }
                if (!warmBounds(cache, child, depth - 1, calls, cancelled)) {
                    return false;
                }
            }
        }
        if (cancelled()) {
            return false;
        }
        ++*calls;
        cache->ComputeUntransformedBound(prim);

        return true;
    }

    const std::size_t kPayloadWalkPollEvery = 1024;

    // Load rules alone cannot tell, as they name paths whether or not a payload sits there. Each
    // prototype is walked once rather than through every instance proxy of it.
    bool
    findUnloadedPayloadBelow(const PXR_NS::UsdPrim& prim,
                             const std::function<bool()>& cancelled,
                             bool* found)
    {
        *found = false;
        if (prim.GetStage()->GetLoadRules().IsLoadedWithAllDescendants(prim.GetPath())) {
            return true;
        }
        const PXR_NS::Usd_PrimFlagsPredicate predicate = PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract;
        std::vector<PXR_NS::UsdPrim> roots { prim.IsInstanceProxy() ? prim.GetPrimInPrototype() : prim };
        std::set<PXR_NS::SdfPath> prototypes;
        std::size_t visited = 0;

        while (!roots.empty()) {
            const PXR_NS::UsdPrim root = roots.back();
            roots.pop_back();
            for (const PXR_NS::UsdPrim& below : PXR_NS::UsdPrimRange(root, predicate)) {
                if (((++visited % kPayloadWalkPollEvery) == 0) && cancelled()) {
                    return false;
                }
                if (isUnloadedPayload(below)) {
                    *found = true;

                    return true;
                }
                if (below.IsInstance()) {
                    const PXR_NS::UsdPrim prototype = below.GetPrototype();
                    if (prototype && prototypes.insert(prototype.GetPath()).second) {
                        roots.push_back(prototype);
                    }
                }
            }
        }

        return true;
    }
} // anonymous namespace

bool
computeBounds(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& primPath,
              double timeCode,
              const std::function<bool()>& cancelled,
              SceneComputedBounds* bounds)
{
    *bounds = SceneComputedBounds();
    const PXR_NS::UsdPrim prim = (stage && PXR_NS::SdfPath::IsValidPathString(primPath)) ? stage->GetPrimAtPath(PXR_NS::SdfPath(primPath)) : PXR_NS::UsdPrim();

    if (!prim || !prim.IsA<PXR_NS::UsdGeomXformable>()) {
        return !cancelled();
    }
    PXR_NS::UsdGeomBBoxCache cache(PXR_NS::UsdTimeCode(timeCode), boundPurposes(), /*useExtentsHint*/ true);
    int calls = 0;

    if (!warmBounds(&cache, prim, kBoundWarmDepth, &calls, cancelled)) {
        return false;
    }
    const PXR_NS::GfRange3d local = cache.ComputeUntransformedBound(prim).ComputeAlignedRange();
    if (local.IsEmpty()) {
        return !cancelled();
    }
    if (cancelled()) {
        return false;
    }
    const PXR_NS::GfRange3d world = cache.ComputeWorldBound(prim).ComputeAlignedRange();
    if (!findUnloadedPayloadBelow(prim, cancelled, &bounds->loadedPrimsOnly)) {
        return false;
    }
    bounds->local = local;
    bounds->world = world;

    return true;
}

bool
decomposeTransform(const PXR_NS::VtValue& value,
                   PXR_NS::VtValue* translate,
                   PXR_NS::VtValue* rotate,
                   PXR_NS::VtValue* scale)
{
    if (!value.IsHolding<PXR_NS::GfMatrix4d>()) {
        return false;
    }
    const PXR_NS::GfMatrix4d& matrix = value.UncheckedGet<PXR_NS::GfMatrix4d>();
    // M = r * s * r^T * u * t: u is the rotation, r * s * r^T the stretch, whose diagonal is the
    // scale once the shear it also holds is dropped.
    PXR_NS::GfMatrix4d r, u, p;
    PXR_NS::GfVec3d s, t;

    *translate = PXR_NS::VtValue(matrix.ExtractTranslation());
    if (!matrix.Factor(&r, &s, &u, &t, &p)) {
        *rotate = PXR_NS::VtValue();
        *scale = PXR_NS::VtValue();

        return true;
    }
    const PXR_NS::GfMatrix4d stretch = r * PXR_NS::GfMatrix4d(1.).SetScale(s) * r.GetTranspose();
    // Decompose() takes the axis applied last first, and XYZ applies X first.
    const PXR_NS::GfVec3d angles = u.ExtractRotation().Decompose(PXR_NS::GfVec3d::ZAxis(), PXR_NS::GfVec3d::YAxis(), PXR_NS::GfVec3d::XAxis());

    *rotate = PXR_NS::VtValue(PXR_NS::GfVec3d(angles[2], angles[1], angles[0]));
    *scale = PXR_NS::VtValue(PXR_NS::GfVec3d(stretch[0][0], stretch[1][1], stretch[2][2]));

    return true;
}

std::vector<double>
getTimeSampleCodes(const SceneStage& stage,
                   const std::string& primPath,
                   const std::string& name)
{
    std::vector<double> timeCodes;
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);
    const PXR_NS::UsdAttribute usdAttribute = prim ? prim.GetAttribute(PXR_NS::TfToken(name)) : PXR_NS::UsdAttribute();

    if (usdAttribute.IsDefined()) {
        usdAttribute.GetTimeSamples(&timeCodes);
    }

    return timeCodes;
}

bool
readTimeSamples(const SceneStage& stage,
                const std::string& primPath,
                const std::string& name,
                const std::vector<double>& timeCodes,
                double framesPerSecond,
                std::vector<SceneTimeSample>* samples)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);
    const PXR_NS::UsdAttribute usdAttribute = prim ? prim.GetAttribute(PXR_NS::TfToken(name)) : PXR_NS::UsdAttribute();

    if (!usdAttribute.IsDefined()) {
        return false;
    }
    samples->reserve(samples->size() + timeCodes.size());
    for (double timeCode : timeCodes) {
        const PXR_NS::UsdTimeCode time(timeCode);
        SceneTimeSample sample;
        sample.timeCode = timeCode;
        sample.frame = timeCodeToFrame(stage.getPayload(), timeCode, framesPerSecond);
        usdAttribute.Get(&sample.value, time);
        sample.source = valueSourceOf(usdAttribute.GetResolveInfo(time).GetSource());
        samples->push_back(std::move(sample));
    }

    return true;
}

std::vector<std::string>
getRelationshipNames(const SceneStage& stage,
                     const std::string& primPath)
{
    std::vector<std::string> names;

    if (const PXR_NS::UsdPrim prim = primAt(stage, primPath)) {
        for (const PXR_NS::UsdRelationship& relationship : prim.GetRelationships()) {
            names.push_back(relationship.GetName().GetString());
        }
    }

    return names;
}

bool
readRelationship(const SceneStage& stage,
                 const std::string& primPath,
                 const std::string& name,
                 ScenePrimRelationship* relationship)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);
    const PXR_NS::UsdRelationship usdRelationship = prim ? prim.GetRelationship(PXR_NS::TfToken(name)) : PXR_NS::UsdRelationship();

    if (!usdRelationship.IsDefined()) {
        return false;
    }
    PXR_NS::SdfPathVector targets;
    usdRelationship.GetTargets(&targets);
    for (const PXR_NS::SdfPath& target : targets) {
        relationship->targets.push_back(target.GetString());
    }
    relationship->author = authorOfLayer(targetsLayer(usdRelationship), true);

    return true;
}

bool
readMetadata(const SceneStage& stage,
             const std::string& primPath,
             ScenePrimMetadata* metadata)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim) {
        return false;
    }
    const PXR_NS::UsdMetadataValueMap all = prim.GetAllMetadata();
    const PXR_NS::SdfPrimSpecHandleVector stack = prim.GetPrimStack();
    // A prototype has no prim index, so its empty stack says nothing of who authored its metadata.
    const bool schemaFallback = !prim.IsPrototype();

    metadata->fields.reserve(all.size());
    for (const auto& item : all) {
        metadata->fields.push_back({ item.first.GetString(), item.second, authorOfLayer(metadataLayer(stack, item.first), schemaFallback) });
    }
    metadata->isPrototype = prim.IsPrototype();
    if (prim.IsInstance()) {
        metadata->prototypePath = prim.GetPrototype().GetPath().GetString();
    } else if (prim.IsInstanceProxy()) {
        metadata->prototypePath = prim.GetPrimInPrototype().GetPath().GetString();
    }

    return true;
}

bool
readPropertyMetadata(const SceneStage& stage,
                     const std::string& primPath,
                     const std::string& name,
                     ScenePrimMetadata* metadata)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);
    const PXR_NS::UsdProperty property = prim ? prim.GetProperty(PXR_NS::TfToken(name)) : PXR_NS::UsdProperty();

    if (!property.IsDefined()) {
        return false;
    }
    const PXR_NS::UsdMetadataValueMap all = property.GetAllMetadata();
    const PXR_NS::SdfPropertySpecHandleVector stack = property.GetPropertyStack();

    metadata->fields.reserve(all.size());
    for (const auto& item : all) {
        PXR_NS::SdfLayerHandle layer;
        for (const PXR_NS::SdfPropertySpecHandle& spec : stack) {
            if (spec && spec->HasField(item.first)) {
                layer = spec->GetLayer();
                break;
            }
        }
        metadata->fields.push_back({ item.first.GetString(), item.second, authorOfLayer(layer, true) });
    }

    return true;
}

bool
getPrimComposition(const SceneStage& stage,
                   const std::string& primPath,
                   ScenePrimComposition* composition)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim) {
        return false;
    }
    *composition = getPrimComposition(prim);

    return true;
}

bool
getPrimOpinions(const SceneStage& stage,
                const std::string& primPath,
                std::vector<SceneOpinion>* opinions)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim) {
        return false;
    }
    *opinions = getPrimOpinions(prim);

    return true;
}

std::vector<SceneOpinion>
getPropertyOpinions(const SceneStage& stage,
                    const std::string& primPath,
                    const std::string& name,
                    double frame,
                    double framesPerSecond)
{
    const PXR_NS::UsdTimeCode time(frameToTimeCode(stage.getPayload(), frame, framesPerSecond));

    return getPropertyOpinions(primAt(stage, primPath), PXR_NS::TfToken(name), time);
}

PXR_NS::UsdStageRefPtr
beginPrimDefinition(const SceneStage& stage,
                    const std::string& primPath,
                    std::vector<std::string>* propertyNames)
{
    const PXR_NS::UsdPrim prim = primAt(stage, primPath);

    if (!prim) {
        return PXR_NS::UsdStageRefPtr();
    }
    for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
        propertyNames->push_back(property.GetName().GetString());
    }

    return beginPrimDefinition(prim);
}

ScenePrimElements
readPrimElements(const ScenePrimElementsStageReader& readStage,
                 const std::string& primPath,
                 double frame,
                 double framesPerSecond,
                 const std::atomic<bool>* cancelled)
{
    ScenePrimElementsRead read(primPath, frame, framesPerSecond);
    ScenePrimElements result;
    bool more = true;

    while (more) {
        if (cancelled && cancelled->load()) {
            result.status = eScenePrimElementsStatusCancelled;

            return result;
        }
        if (!readStage([&](const SceneStage* stage) { more = read.step(stage); })) {
            result.status = eScenePrimElementsStatusCancelled;

            return result;
        }
    }
    result.status = read.getStatus();
    result.source = read.takeSource();

    return result;
}

void
flattenPropertyInto(const PXR_NS::UsdStageRefPtr& definition,
                    const SceneStage& stage,
                    const std::string& primPath,
                    const std::string& name)
{
    if (const PXR_NS::UsdPrim prim = primAt(stage, primPath)) {
        flattenPropertyInto(definition, prim.GetProperty(PXR_NS::TfToken(name)));
    }
}

namespace {
    // The composed tree rather than the authored sublayer paths: it leaves muted layers out,
    // resolves expression variables, and carries the offsets composition applied.
    void
    appendLayerTreeRows(const PXR_NS::SdfLayerTreeHandle& tree,
                        const PXR_NS::SdfLayerOffset& offset,
                        int depth,
                        const PXR_NS::SdfPath& specPath,
                        std::vector<SceneLayerStackRow>* rows)
    {
        if (!tree) {
            return;
        }
        const PXR_NS::SdfLayerHandle& layer = tree->GetLayer();
        const PXR_NS::SdfLayerOffset layerOffset = offset * tree->GetOffset();
        SceneLayerStackRow row;

        row.depth = depth;
        row.layerIdentifier = layer ? layer->GetIdentifier() : std::string();
        row.owner = getLayerOwner(layer);
        row.offset = layerOffset.GetOffset();
        row.scale = layerOffset.GetScale();
        row.holdsSpec = layer && !specPath.IsEmpty() && layer->HasSpec(specPath);
        rows->push_back(std::move(row));
        for (const PXR_NS::SdfLayerTreeHandle& child : tree->GetChildTrees()) {
            appendLayerTreeRows(child, offset, depth + 1, specPath, rows);
        }
    }

    void
    appendLayerStackRows(const PXR_NS::PcpLayerStackPtr& layerStack,
                         const PXR_NS::SdfLayerOffset& offset,
                         int depth,
                         const PXR_NS::SdfPath& specPath,
                         std::vector<SceneLayerStackRow>* rows)
    {
        if (layerStack) {
            appendLayerTreeRows(layerStack->GetSessionLayerTree(), offset, depth, specPath, rows);
            appendLayerTreeRows(layerStack->GetLayerTree(), offset, depth, specPath, rows);
        }
    }

    PXR_NS::UsdPrim
    layerStackPrim(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& primPath)
    {
        if (!stage || !PXR_NS::SdfPath::IsValidPathString(primPath)) {
            return PXR_NS::UsdPrim();
        }

        return stage->GetPrimAtPath(PXR_NS::SdfPath(primPath));
    }
} // anonymous namespace

void
getStageLayerStackRows(const PXR_NS::UsdStageRefPtr& stage,
                       const std::string& primPath,
                       std::vector<SceneLayerStackRow>* rows)
{
    if (!stage) {
        return;
    }
    const PXR_NS::UsdPrim prim = layerStackPrim(stage, primPath);
    const PXR_NS::SdfPath specPath = (prim && !prim.IsPseudoRoot()) ? prim.GetPath() : PXR_NS::SdfPath();
    // Every prim's root node, the pseudo-root's included, sits in the stage's own layer stack.
    const PXR_NS::PcpNodeRef root = stage->GetPseudoRoot().GetPrimIndex().GetRootNode();

    if (root) {
        appendLayerStackRows(root.GetLayerStack(), PXR_NS::SdfLayerOffset(), 0, specPath, rows);
    }
}

void
getArcLayerStackRows(const PXR_NS::UsdStageRefPtr& stage,
                     const std::string& primPath,
                     std::vector<SceneLayerStackRow>* rows)
{
    const PXR_NS::UsdPrim prim = layerStackPrim(stage, primPath);

    if (!prim || prim.IsPseudoRoot() || prim.IsPrototype()) {
        return;
    }
    const PXR_NS::UsdPrim composed = prim.IsInstanceProxy() ? prim.GetPrimInPrototype() : prim;
    PXR_NS::UsdPrimCompositionQuery query(composed);
    std::set<const void*> listed;

    for (const PXR_NS::UsdPrimCompositionQueryArc& arc : query.GetCompositionArcs()) {
        const PXR_NS::PcpNodeRef node = arc.GetTargetNode();
        const PXR_NS::PcpLayerStackPtr layerStack = node.GetLayerStack();
        if (!layerStack || !listed.insert(get_pointer(layerStack)).second || (arc.GetArcType() == PXR_NS::PcpArcTypeRoot)) {
            continue;
        }
        SceneLayerStackRow header;
        header.isArc = true;
        header.arcType = arcTypeOf(arc.GetArcType());
        header.arcTarget = arc.GetTargetPrimPath().GetString();
        const PXR_NS::SdfLayerOffset offset = node.GetMapToRoot().Evaluate().GetTimeOffset();
        header.offset = offset.GetOffset();
        header.scale = offset.GetScale();
        rows->push_back(std::move(header));
        appendLayerStackRows(layerStack, offset, 1, node.GetPath(), rows);
    }
}

void
getStageLayerStackRows(const SceneStage& stage,
                       const std::string& primPath,
                       std::vector<SceneLayerStackRow>* rows)
{
    getStageLayerStackRows(stage.getStage(), primPath, rows);
}

void
getArcLayerStackRows(const SceneStage& stage,
                     const std::string& primPath,
                     std::vector<SceneLayerStackRow>* rows)
{
    getArcLayerStackRows(stage.getStage(), primPath, rows);
}

std::vector<const void*>
getLayerIdentities(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    std::vector<const void*> identities;

    identities.reserve(layers.size());
    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        identities.push_back(get_pointer(layer));
    }

    return identities;
}

namespace {
    bool
    sameLoadSet(const SceneLoadSetPtr& a,
                const SceneLoadSetPtr& b)
    {
        const bool aEverything = !a || a->includesEverything();
        const bool bEverything = !b || b->includesEverything();

        if (aEverything || bEverything) {
            return aEverything == bEverything;
        }

        return *a == *b;
    }

    bool
    sameLinks(const std::vector<InputLink>& a,
              const std::vector<InputLink>& b)
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if ((a[i].property != b[i].property) || (a[i].targets != b[i].targets) || (a[i].isConnection != b[i].isConnection) || (a[i].custom != b[i].custom) || (a[i].variability != b[i].variability) || (a[i].typeName != b[i].typeName)) {
                return false;
            }
        }

        return true;
    }

    // The defined, non-abstract root prims of input's stage composed with loadSet, and the
    // properties under them its link index lists whose composed targets leave their root. Pure
    // overs define nothing to graft, and classes stay where the input's inherits expect them.
    // Adds to *reach the paths whose loading can change what was read.
    bool
    readInput(const ScenePayload& input,
              const SceneLoadSetPtr& loadSet,
              std::vector<std::string>* names,
              std::vector<InputLink>* links,
              std::vector<std::string>* reach,
              std::string* errorMessage)
    {
        if (input.isEmpty()) {
            return true;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, loadSet, errorMessage);
        if (!lease.isValid()) {
            return false;
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        for (const PXR_NS::UsdPrim& root : stage->GetPseudoRoot().GetAllChildren()) {
            if (root.IsDefined() && !root.IsAbstract()) {
                names->push_back(root.GetName().GetString());
            } else if (!root.IsDefined() && isUnloadedPayload(root)) {
                // An over's specifier can come from its payload, which may define it.
                reach->push_back(root.GetPath().GetString());
            }
        }

        const std::set<std::string> roots(names->begin(), names->end());
        // A payload on the way to a link's prim can hold the prim or opinions on its targets; the
        // link is read only as far as the load set includes them.
        std::vector<std::string> linkPrims;
        for (const PXR_NS::SdfPath& property : getLinks(input)) {
            const PXR_NS::SdfPath root = rootPrimOf(property);
            if (root.IsEmpty() || !roots.count(root.GetName())) {
                continue;
            }
            linkPrims.push_back(property.GetPrimPath().GetString());
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(property.GetPrimPath());
            if (!prim) {
                continue;
            }
            InputLink link;
            link.property = property;
            const PXR_NS::UsdProperty composed = prim.GetProperty(property.GetNameToken());
            if (composed.Is<PXR_NS::UsdRelationship>()) {
                const PXR_NS::UsdRelationship relationship = composed.As<PXR_NS::UsdRelationship>();
                relationship.GetTargets(&link.targets);
                link.custom = relationship.IsCustom();
            } else if (composed.Is<PXR_NS::UsdAttribute>()) {
                const PXR_NS::UsdAttribute attribute = composed.As<PXR_NS::UsdAttribute>();
                attribute.GetConnections(&link.targets);
                link.isConnection = true;
                link.custom = attribute.IsCustom();
                link.variability = attribute.GetVariability();
                link.typeName = attribute.GetTypeName();
            } else {
                continue;
            }
            if (leavesRoot(property, link.targets)) {
                links->push_back(link);
            }
        }
        const std::vector<std::string> linkReach = getLoadReach(stage, linkPrims);
        reach->insert(reach->end(), linkReach.begin(), linkReach.end());

        return true;
    }

    bool
    isPassedThrough(const GraftSlot& slot,
                    std::size_t rootIndex)
    {
        return !slot.passThroughRoot.empty() && (slot.rootNames[rootIndex] == slot.passThroughRoot);
    }

    PXR_NS::SdfPath
    graftedRootOf(const GraftSlot& slot,
                  const PXR_NS::SdfPath& destination,
                  std::size_t rootIndex)
    {
        if (isPassedThrough(slot, rootIndex)) {
            return PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(slot.rootNames[rootIndex]));
        }

        return destination.AppendChild(PXR_NS::TfToken(slot.childNames[rootIndex]));
    }

    // Whether the root prim name of input's stage composed with loadSet is or holds a gprim.
    // Adds the root to *reach: loading or unloading a payload under it can change the answer.
    bool
    rootHoldsGprim(const ScenePayload& input,
                   const SceneLoadSetPtr& loadSet,
                   const std::string& name,
                   bool* holdsGprim,
                   std::vector<std::string>* reach,
                   std::string* errorMessage)
    {
        *holdsGprim = false;
        reach->push_back("/" + name);
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, loadSet, errorMessage);
        if (!lease.isValid()) {
            return false;
        }
        const PXR_NS::UsdPrim root = lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(name)));
        if (!root) {
            return true;
        }
        if (root.IsA<PXR_NS::UsdGeomGprim>()) {
            *holdsGprim = true;

            return true;
        }
        for (const PXR_NS::UsdPrim& prim : root.GetDescendants()) {
            if (prim.IsA<PXR_NS::UsdGeomGprim>()) {
                *holdsGprim = true;
                break;
            }
        }

        return true;
    }

    // The deepest of slot's grafts whose source holds path, the first of them on a tie; null when
    // none does.
    const GraftEntry*
    graftHolding(const GraftSlot& slot,
                 const PXR_NS::SdfPath& path)
    {
        const GraftEntry* found = NULL;

        for (const GraftEntry& graft : slot.grafts) {
            if (path.HasPrefix(graft.source) && (!found || (graft.source.GetPathElementCount() > found->source.GetPathElementCount()))) {
                found = &graft;
            }
        }

        return found;
    }

    // Where target lies in the grafted copy of owner, the graft holding the property pointing at
    // it: inside owner's source it moves with owner, elsewhere with the graft holding it. The empty
    // path when no graft of slot holds it.
    PXR_NS::SdfPath
    graftedTargetOf(const GraftSlot& slot,
                    const GraftEntry& owner,
                    const PXR_NS::SdfPath& target)
    {
        if (target.HasPrefix(owner.source)) {
            return target.ReplacePrefix(owner.source, owner.grafted);
        }
        const GraftEntry* holding = graftHolding(slot, target);

        return holding ? target.ReplacePrefix(holding->source, holding->grafted) : PXR_NS::SdfPath();
    }

    bool
    leavesGraft(const GraftEntry& graft,
                const std::vector<PXR_NS::SdfPath>& targets)
    {
        for (const PXR_NS::SdfPath& target : targets) {
            if (!target.HasPrefix(graft.source)) {
                return true;
            }
        }

        return false;
    }

    bool
    sameGrafts(const std::vector<GraftEntry>& a,
               const std::vector<GraftEntry>& b)
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if ((a[i].source != b[i].source) || (a[i].grafted != b[i].grafted) || (a[i].offset != b[i].offset) || (a[i].passedThrough != b[i].passedThrough)) {
                return false;
            }
        }

        return true;
    }

    // Copies onto layer the stage metadata input's layers author, each field from the strongest
    // layer authoring it, unless a USDConfigureLayer set it. Fields no layer authors stay
    // unauthored, so a layer stack composing layer falls back for them as it would for input's own
    // layers: an unauthored timeCodesPerSecond takes the composing stack's rate, and an unauthored
    // upAxis does not override a stronger one merged in later.
    void
    carryAuthoredMetadata(const ScenePayload& input,
                          const PXR_NS::SdfLayerRefPtr& layer)
    {
        const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
        bool hasUpAxis = false;
        bool hasMetersPerUnit = false;
        bool hasTimeCodesPerSecond = false;
        const std::vector<SceneLayerEntry> layers = getLayers(input);

        for (std::vector<SceneLayerEntry>::const_reverse_iterator it = layers.rbegin(); it != layers.rend(); ++it) {
            const PXR_NS::SdfLayerRefPtr& source = it->layer;
            PXR_NS::VtValue value;
            if (!hasUpAxis && source->HasField(root, PXR_NS::UsdGeomTokens->upAxis, &value)) {
                layer->SetField(root, PXR_NS::UsdGeomTokens->upAxis, value);
                hasUpAxis = true;
            }
            if (!hasMetersPerUnit && source->HasField(root, PXR_NS::UsdGeomTokens->metersPerUnit, &value)) {
                layer->SetField(root, PXR_NS::UsdGeomTokens->metersPerUnit, value);
                hasMetersPerUnit = true;
            }
            if (!hasTimeCodesPerSecond && source->HasTimeCodesPerSecond()) {
                layer->SetTimeCodesPerSecond(source->GetTimeCodesPerSecond());
                hasTimeCodesPerSecond = true;
            }
        }
        const SceneLayerRegionSettings& settings = getExplicitMetadata(input);
        if (settings.upAxis) {
            layer->SetField(root, PXR_NS::UsdGeomTokens->upAxis, (*settings.upAxis == SceneMetadata::eUpAxisZ) ? PXR_NS::UsdGeomTokens->z : PXR_NS::UsdGeomTokens->y);
        }
        if (settings.metersPerUnit && (*settings.metersPerUnit > 0.)) {
            layer->SetField(root, PXR_NS::UsdGeomTokens->metersPerUnit, *settings.metersPerUnit);
        }
        if (settings.timeCodesPerSecond) {
            layer->SetTimeCodesPerSecond(*settings.timeCodesPerSecond);
        }
    }

    // settings without the fields naming a prim, null when nothing else is set.
    std::shared_ptr<const SceneLayerRegionSettings>
    withoutPrimPaths(const SceneLayerRegionSettings& settings)
    {
        std::shared_ptr<SceneLayerRegionSettings> result = std::make_shared<SceneLayerRegionSettings>(settings);

        result->defaultPrim.reset();
        result->renderSettingsPrimPath.reset();
        if (result->isEmpty()) {
            result.reset();
        }

        return result;
    }

    // The root layer of the layer stack a graft layer references: it sublayers input's stack,
    // strongest first, as a stage composing input on its own would.
    PXR_NS::SdfLayerRefPtr
    createWrapper(const ScenePayload& input,
                  const std::string& tag)
    {
        PXR_NS::SdfLayerRefPtr wrapper = PXR_NS::SdfLayer::CreateAnonymous(tag + "-wrapper");

        if (!wrapper) {
            return wrapper;
        }
        wrapper->SetSubLayerPaths(getSubLayerPaths(input));
        carryAuthoredMetadata(input, wrapper);
        writeRootExpressionVariables(wrapper, getExpressionVariables(getExplicitMetadata(input)));
        wrapper->SetPermissionToEdit(false);

        return wrapper;
    }

    PXR_NS::SdfLayerRefPtr
    authorStructureLayer(const PXR_NS::SdfPath& destination,
                         const std::string& destinationType,
                         const std::string& ancestorType,
                         const std::string& tag)
    {
        PXR_NS::SdfLayerRefPtr layer = createNodeLayer(tag + "-structure");

        if (!layer) {
            return layer;
        }
        for (const PXR_NS::SdfPath& prefix : destination.GetPrefixes()) {
            const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, prefix);
            if (!spec) {
                return PXR_NS::SdfLayerRefPtr();
            }
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
            const std::string& typeName = (prefix == destination) ? destinationType : ancestorType;
            if (!typeName.empty()) {
                spec->SetTypeName(typeName);
            }
        }
        layer->SetPermissionToEdit(false);

        return layer;
    }

    // Defines each graft's path in slot, referencing its source in slot's wrapper. Everything above
    // the grafts is an "over": the structure layer or the base defines it, and an over sent or
    // withdrawn with this layer changes no prim's definition, so swapping this layer resyncs only
    // the grafted prims.
    PXR_NS::SdfLayerRefPtr
    authorGraftLayer(const GraftSlot& slot,
                     const std::string& tag)
    {
        PXR_NS::SdfLayerRefPtr layer = createNodeLayer(tag + "-graft");

        if (!layer) {
            return layer;
        }
        // Graft layers sit in the consumer's stack, which scales each one's time samples by its
        // timeCodesPerSecond against the stage's; carrying the input's keeps the wrapper's samples
        // at the rate they were authored for.
        if (slot.carryMetadata) {
            carryAuthoredMetadata(slot.input, layer);
        } else if (slot.timeCodesPerSecond > 0.) {
            // Unauthored, the layer would take USD's fallback of 24, and the consumer's stack would
            // scale its references' offsets by the consumer's rate over that.
            layer->SetTimeCodesPerSecond(slot.timeCodesPerSecond);
        }
        const std::string& wrapperIdentifier = slot.wrapper->GetIdentifier();
        for (const GraftEntry& graft : slot.grafts) {
            const PXR_NS::SdfPrimSpecHandle child = PXR_NS::SdfCreatePrimInLayer(layer, graft.grafted);
            if (!child) {
                return PXR_NS::SdfLayerRefPtr();
            }
            child->SetSpecifier(PXR_NS::SdfSpecifierDef);
            child->GetReferenceList().Prepend(PXR_NS::SdfReference(wrapperIdentifier, graft.source, graft.offset));
        }
        // The reference drops the targets that leave its source; an explicit list here, stronger
        // than the reference, stands in for its whole list.
        for (const InputLink& link : slot.links) {
            for (const GraftEntry& graft : slot.grafts) {
                if (!link.property.HasPrefix(graft.source) || !leavesGraft(graft, link.targets)) {
                    continue;
                }
                const PXR_NS::SdfPath property = link.property.ReplacePrefix(graft.source, graft.grafted);
                const PXR_NS::SdfPrimSpecHandle owner = PXR_NS::SdfCreatePrimInLayer(layer, property.GetPrimPath());
                if (!owner) {
                    return PXR_NS::SdfLayerRefPtr();
                }
                std::vector<PXR_NS::SdfPath> targets;
                for (const PXR_NS::SdfPath& target : link.targets) {
                    const PXR_NS::SdfPath grafted = graftedTargetOf(slot, graft, target);
                    if (!grafted.IsEmpty()) {
                        targets.push_back(grafted);
                    } else if (slot.keepUnmappedTargets) {
                        targets.push_back(target);
                    }
                }
                if (link.isConnection) {
                    if (!layer->GetAttributeAtPath(property) && !PXR_NS::SdfAttributeSpec::New(owner, property.GetName(), link.typeName, link.variability, link.custom)) {
                        return PXR_NS::SdfLayerRefPtr();
                    }
                    layer->SetField(property, PXR_NS::SdfFieldKeys->ConnectionPaths, PXR_NS::SdfPathListOp::CreateExplicit(targets));
                } else {
                    if (!layer->GetRelationshipAtPath(property) && !PXR_NS::SdfRelationshipSpec::New(owner, property.GetName(), link.custom)) {
                        return PXR_NS::SdfLayerRefPtr();
                    }
                    layer->SetField(property, PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfPathListOp::CreateExplicit(targets));
                }
            }
        }
        layer->SetPermissionToEdit(false);

        return layer;
    }

    // Whether layer authors nothing but "over" prim specs.
    bool
    authorsOnlyOvers(const PXR_NS::SdfLayerRefPtr& layer)
    {
        bool onlyOvers = true;

        layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&layer, &onlyOvers](const PXR_NS::SdfPath& path) {
            if (onlyOvers && path.IsPrimPath()) {
                const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(path);
                onlyOvers = !spec || (spec->GetSpecifier() == PXR_NS::SdfSpecifierOver);
            }
        });

        return onlyOvers;
    }

    // Whether slot's reads are of the prims probe reads.
    bool
    sameRead(const GraftSlot& slot,
             const GraftSlot& probe)
    {
        if (slot.readsRoots != probe.readsRoots) {
            return false;
        }

        return slot.readsRoots || ((slot.requestedSources == probe.requestedSources) && (slot.passThroughRoot == probe.passThroughRoot) && (slot.passThroughForced == probe.passThroughForced));
    }

    // The first slot for input not yet consumed whose reads were made on *loadSet, when set, of
    // the prims read reads, when set, and whose graft layer is one for graft's grafts, names, links
    // and metadata, when set. With consumed, marks it consumed, so two inputs connected to the same
    // stack each keep a slot of their own.
    const GraftSlot*
    findSlot(const std::vector<GraftSlot>& slots,
             std::vector<bool>* consumed,
             const ScenePayload& input,
             const SceneLoadSetPtr* loadSet,
             const GraftSlot* read,
             const GraftSlot* graft)
    {
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const GraftSlot& slot = slots[i];
            if ((consumed && (*consumed)[i]) || !slot.input.isSameStack(input)) {
                continue;
            }
            if (loadSet && !sameLoadSet(slot.loadSet, *loadSet)) {
                continue;
            }
            if (read && !sameRead(slot, *read)) {
                continue;
            }
            if (graft && (!slot.graft.layer || (slot.destinationPath != graft->destinationPath) || (slot.passThroughRoot != graft->passThroughRoot) || (slot.keepUnmappedTargets != graft->keepUnmappedTargets) || (slot.childNames != graft->childNames) || (slot.carryMetadata != graft->carryMetadata) || (slot.timeCodesPerSecond != graft->timeCodesPerSecond) || !sameGrafts(slot.grafts, graft->grafts) || !sameLinks(slot.links, graft->links))) {
                continue;
            }
            if (consumed) {
                (*consumed)[i] = true;
            }

            return &slot;
        }

        return NULL;
    }

    // findSlot() in the slots of context, then, without consuming, in those of the other
    // contexts: what another evaluation read or authored for the same stack is the same.
    const GraftSlot*
    findSlotShared(const SceneGraftMemo::State& state,
                   const GraftContext* context,
                   std::vector<bool>* consumed,
                   const ScenePayload& input,
                   const SceneLoadSetPtr* loadSet,
                   const GraftSlot* read,
                   const GraftSlot* graft)
    {
        if (context) {
            if (const GraftSlot* found = findSlot(context->slots, consumed, input, loadSet, read, graft)) {
                return found;
            }
        }
        for (const GraftContext& other : state.contexts) {
            if (&other == context) {
                continue;
            }
            if (const GraftSlot* found = findSlot(other.slots, NULL, input, loadSet, read, graft)) {
                return found;
            }
        }

        return NULL;
    }

    // Takes from state, or authors, the graft layer of each of slots with grafts. Counts the layers
    // authored in *authored.
    bool
    authorGraftLayers(SceneGraftMemo::State& state,
                      const GraftContext* memoized,
                      std::vector<GraftSlot>* slots,
                      const std::string& tag,
                      const std::string& failure,
                      U64* authored,
                      std::string* errorMessage)
    {
        std::vector<bool> consumed(memoized ? memoized->slots.size() : 0, false);

        for (GraftSlot& slot : *slots) {
            if (slot.grafts.empty()) {
                continue;
            }
            if (const GraftSlot* previous = findSlotShared(state, memoized, &consumed, slot.input, NULL, NULL, &slot)) {
                slot.wrapper = previous->wrapper;
                slot.graft = previous->graft;
                continue;
            }
            if (!slot.wrapper) {
                slot.wrapper = createWrapper(slot.input, tag);
            }
            PXR_NS::SdfLayerRefPtr layer = slot.wrapper ? authorGraftLayer(slot, tag) : PXR_NS::SdfLayerRefPtr();
            if (!layer) {
                if (errorMessage) {
                    *errorMessage = failure;
                }

                return false;
            }
            ++*authored;
            ++s_layersAuthoredOnThread;

            std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
            dependencies->layers.push_back(slot.wrapper);
            dependencies->stacks.push_back(slot.input);

            ContentHasher h;
            h.appendString("graft");
            h.appendU64(slot.input.getStackHash());
            h.appendString(slot.destinationPath);
            h.appendString(slot.passThroughRoot);
            h.appendBool(slot.keepUnmappedTargets);
            h.appendBool(slot.carryMetadata);
            h.appendDouble(slot.timeCodesPerSecond);
            h.appendU64(slot.grafts.size());
            for (const GraftEntry& graft : slot.grafts) {
                h.appendString(graft.source.GetString());
                h.appendString(graft.grafted.GetString());
                h.appendDouble(graft.offset.GetOffset());
                h.appendDouble(graft.offset.GetScale());
                h.appendBool(graft.passedThrough);
            }
            // The links read depend on the load set: two evaluations reading different ones author
            // different layers on the same stack.
            h.appendU64(slot.links.size());
            for (const InputLink& link : slot.links) {
                h.appendString(link.property.GetString());
                h.appendU64(link.targets.size());
                for (const PXR_NS::SdfPath& target : link.targets) {
                    h.appendString(target.GetString());
                }
            }
            slot.graft.layer = layer;
            slot.graft.hash = h.finalize();
            slot.graft.dependencies = dependencies;
        }

        return true;
    }

    // base with the graft layer of each of slots that has one, attributed to author.
    ScenePayload
    appendGraftLayers(const ScenePayload& base,
                      const std::vector<GraftSlot>& slots,
                      const NodePtr& author,
                      bool keepExplicitMetadata)
    {
        const std::string authorName = author ? author->getFullyQualifiedName() : std::string();
        ScenePayload result = base;

        for (const GraftSlot& slot : slots) {
            if (slot.graft.layer) {
                SceneLayerEntry graft = slot.graft;
                graft.author = author;
                graft.authorName = authorName;
                if (keepExplicitMetadata) {
                    graft.explicitMetadata = withoutPrimPaths(getExplicitMetadata(slot.input));
                }
                result = appendEntry(result, graft);
            }
        }

        return result;
    }

    // Commits slots and result as what context last grafted, taking another context's output for
    // the same stack, adds each input's reach to the context it was read on, and fills grafts and
    // unmappedLinks, when given. Returns the output committed.
    ScenePayload
    commitGrafts(SceneGraftMemo::State& state,
                 const SceneEvaluationContext& context,
                 const std::vector<SceneEvaluationContext>& inputContexts,
                 std::vector<GraftSlot>* slots,
                 ScenePayload result,
                 U64 graftLayersAuthored,
                 const std::vector<std::vector<std::string>>& reaches,
                 std::vector<SceneRootGraft>* grafts,
                 std::vector<SceneUnmappedLink>* unmappedLinks)
    {
        for (const GraftContext& other : state.contexts) {
            if (result.isSameStack(other.output)) {
                result = other.output;
                break;
            }
        }
        GraftContext& committed = state.use(context.id);
        committed.slots.swap(*slots);
        committed.output = result;
        state.graftLayerAuthorCount += graftLayersAuthored;
        for (std::size_t i = 0; i < reaches.size(); ++i) {
            const SceneEvaluationContext& inputContext = (i < inputContexts.size()) ? inputContexts[i] : context;
            if (inputContext.reach && !reaches[i].empty()) {
                inputContext.reach->add(reaches[i]);
            }
        }

        if (grafts) {
            grafts->clear();
            for (std::size_t i = 0; i < committed.slots.size(); ++i) {
                const GraftSlot& slot = committed.slots[i];
                for (const GraftEntry& entry : slot.grafts) {
                    SceneRootGraft graft;
                    graft.inputIndex = i;
                    graft.sourcePath = entry.source.GetString();
                    graft.graftedPath = entry.grafted.GetString();
                    graft.passedThrough = entry.passedThrough;
                    graft.holdsGprim = entry.passedThrough && slot.passThroughHoldsGprim;
                    grafts->push_back(graft);
                }
            }
        }
        if (unmappedLinks) {
            unmappedLinks->clear();
            for (std::size_t i = 0; i < committed.slots.size(); ++i) {
                const GraftSlot& slot = committed.slots[i];
                if (slot.keepUnmappedTargets) {
                    continue;
                }
                for (const InputLink& link : slot.links) {
                    for (const GraftEntry& owner : slot.grafts) {
                        if (!link.property.HasPrefix(owner.source) || !leavesGraft(owner, link.targets)) {
                            continue;
                        }
                        for (const PXR_NS::SdfPath& target : link.targets) {
                            if (graftedTargetOf(slot, owner, target).IsEmpty()) {
                                SceneUnmappedLink unmapped;
                                unmapped.inputIndex = i;
                                unmapped.propertyPath = link.property.ReplacePrefix(owner.source, owner.grafted).GetString();
                                unmapped.targetPath = target.GetString();
                                unmappedLinks->push_back(unmapped);
                            }
                        }
                    }
                }
            }
        }

        return result;
    }
} // anonymous namespace

bool
reparentRoots(const SceneReparentArgs& args,
              SceneGraftMemo* memo,
              ScenePayload* output,
              std::vector<SceneRootGraft>* grafts,
              std::vector<SceneUnmappedLink>* unmappedLinks,
              std::string* errorMessage)
{
    if (!memo || !output) {
        return false;
    }
    if (!checkUsdRuntime(errorMessage)) {
        return false;
    }
    if (!PXR_NS::SdfPath::IsValidPathString(args.destinationPath)) {
        if (errorMessage) {
            *errorMessage = "\"" + args.destinationPath + "\" is not a valid prim path.";
        }

        return false;
    }
    const PXR_NS::SdfPath destination(args.destinationPath);
    if (!destination.IsAbsolutePath() || !destination.IsPrimPath()) {
        if (errorMessage) {
            *errorMessage = "\"" + args.destinationPath + "\" is not an absolute prim path.";
        }

        return false;
    }

    // Reading the inputs' stages and layers: no layer reload may run meanwhile. Taken before the
    // memo's mutex, so a thread waiting on the mutex holds no write off.
    SceneWriteBarrier::ReadScope read;
    SceneGraftMemo::State& state = memo->getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    const SceneEvaluationContext& context = SceneEvaluationContext::current();
    const GraftContext* memoized = state.find(context.id);
    const std::size_t memoizedSlots = memoized ? memoized->slots.size() : 0;

    // An input seen on the same load set keeps its root names and links, and one seen at all its
    // wrapper: the same stack composes the same.
    std::vector<GraftSlot> slots(args.inputs.size());
    std::vector<bool> readConsumed(memoizedSlots, false);
    // Where loads change each input's reads, on the paths of the context it was read on.
    std::vector<std::vector<std::string>> reaches(args.inputs.size());
    for (std::size_t i = 0; i < args.inputs.size(); ++i) {
        GraftSlot& slot = slots[i];
        const SceneEvaluationContext& inputContext = (i < args.inputContexts.size()) ? args.inputContexts[i] : context;
        slot.input = args.inputs[i];
        slot.destinationPath = args.destinationPath;
        slot.passThroughRoot = args.passThroughRoot;
        slot.loadSet = inputContext.loadSet;
        bool gprimChecked = false;
        if (const GraftSlot* previous = findSlotShared(state, memoized, &readConsumed, slot.input, &inputContext.loadSet, &slot, NULL)) {
            slot.rootNames = previous->rootNames;
            slot.links = previous->links;
            slot.wrapper = previous->wrapper;
            slot.readReach = previous->readReach;
            if (previous->passThroughRoot == slot.passThroughRoot) {
                slot.passThroughHoldsGprim = previous->passThroughHoldsGprim;
                slot.passThroughReach = previous->passThroughReach;
                gprimChecked = true;
            }
        } else {
            if (const GraftSlot* other = findSlotShared(state, memoized, NULL, slot.input, NULL, NULL, NULL)) {
                slot.wrapper = other->wrapper;
            }
            if (!readInput(slot.input, inputContext.loadSet, &slot.rootNames, &slot.links, &slot.readReach, errorMessage)) {
                return false;
            }
            ++state.inputReadCount;
        }
        if (!gprimChecked && !slot.passThroughRoot.empty() && (std::find(slot.rootNames.begin(), slot.rootNames.end(), slot.passThroughRoot) != slot.rootNames.end()) && !rootHoldsGprim(slot.input, inputContext.loadSet, slot.passThroughRoot, &slot.passThroughHoldsGprim, &slot.passThroughReach, errorMessage)) {
            return false;
        }
        reaches[i].insert(reaches[i].end(), slot.readReach.begin(), slot.readReach.end());
        reaches[i].insert(reaches[i].end(), slot.passThroughReach.begin(), slot.passThroughReach.end());
        if (destination.IsRootPrimPath()) {
            for (const std::string& root : slot.rootNames) {
                if ((root == destination.GetName()) && (root != slot.passThroughRoot)) {
                    if (errorMessage) {
                        *errorMessage = "Input " + std::to_string(i + 1) + " has a root prim at " + args.destinationPath + ", the path its roots are grafted under: it would be grafted inside itself.";
                    }

                    return false;
                }
            }
        }
    }

    // Names in input order: with autoRename, a root whose name an earlier input took gets the
    // first "_<n>" suffix free of every name taken so far and of its own input's root names. A
    // passed-through root is never renamed: every input's composes at its own path.
    std::set<std::string> taken;
    for (GraftSlot& slot : slots) {
        const std::set<std::string> own(slot.rootNames.begin(), slot.rootNames.end());
        for (const std::string& root : slot.rootNames) {
            std::string name = root;
            if (root == slot.passThroughRoot) {
                slot.childNames.push_back(name);
                continue;
            }
            if (args.autoRename && taken.count(name)) {
                for (U64 n = 1;; ++n) {
                    const std::string candidate = root + "_" + std::to_string(n);
                    if (!taken.count(candidate) && !own.count(candidate)) {
                        name = candidate;
                        break;
                    }
                }
            }
            slot.childNames.push_back(name);
            taken.insert(name);
        }
        for (std::size_t i = 0; i < slot.rootNames.size(); ++i) {
            GraftEntry graft;
            graft.source = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(slot.rootNames[i]));
            graft.grafted = graftedRootOf(slot, destination, i);
            graft.passedThrough = isPassedThrough(slot, i);
            slot.grafts.push_back(graft);
        }
    }

    SceneLayerEntry structure = state.structure;
    const bool structureChanged = !structure.layer || (state.structurePath != args.destinationPath) || (state.structureDestinationType != args.destinationType) || (state.structureAncestorType != args.ancestorType);
    if (structureChanged) {
        structure = SceneLayerEntry();
        structure.layer = authorStructureLayer(destination, args.destinationType, args.ancestorType, args.layerTag);
        if (!structure.layer) {
            if (errorMessage) {
                *errorMessage = "Could not author the prim " + args.destinationPath + ".";
            }

            return false;
        }
        ++s_layersAuthoredOnThread;
        ContentHasher h;
        h.appendString("structure");
        h.appendString(args.destinationPath);
        h.appendString(args.destinationType);
        h.appendString(args.ancestorType);
        structure.hash = h.finalize();
    }

    U64 graftLayersAuthored = 0;
    if (!authorGraftLayers(state, memoized, &slots, args.layerTag, "Could not author the grafts under " + args.destinationPath + ".", &graftLayersAuthored, errorMessage)) {
        return false;
    }

    // Last, as the overrides memo commits what it authors: everything that can fail before it has.
    SceneLayerEntry overrides;
    if (args.authorOverrides) {
        SceneLayerMemo::Key key = args.overridesKey;
        key.upstreamRead = SceneLayerMemo::Key::eUpstreamReadNothing;
        const SceneLayerMemo::AuthorFunc& author = args.authorOverrides;
        const SceneLayerMemo::AuthorFunc checkedAuthor = [&author, &args](const SceneLayerEdit& edit,
                                                                          std::string* authorError) {
            if (!author(edit, authorError)) {
                return false;
            }
            // A def or class here would make every swap of this layer resync the whole graft.
            if (!authorsOnlyOvers(edit.layer)) {
                if (authorError) {
                    *authorError = "The overrides of " + args.destinationPath + " may only author \"over\" prims.";
                }

                return false;
            }

            return true;
        };
        ScenePayload produced;
        if (!state.overrides.produce(key, ScenePayload(), args.layerTag + "-overrides", checkedAuthor, &produced, errorMessage)) {
            return false;
        }
        overrides = produced.getImpl()->top;
    }

    const std::string authorName = args.author ? args.author->getFullyQualifiedName() : std::string();
    const auto attributed = [&args, &authorName](SceneLayerEntry entry) {
        entry.author = args.author;
        entry.authorName = authorName;

        return entry;
    };
    // A payload of its own: the inputs are reached only through the graft layers' references.
    ScenePayload base = appendEntry(ScenePayload(), attributed(structure));
    if (overrides.layer) {
        base = appendEntry(base, attributed(overrides));
    }
    const ScenePayload result = appendGraftLayers(base, slots, args.author, args.keepExplicitMetadata);

    state.structurePath = args.destinationPath;
    state.structureDestinationType = args.destinationType;
    state.structureAncestorType = args.ancestorType;
    state.structure = structure;
    // memoized is not read past here: commitGrafts() may move or evict entries.
    *output = commitGrafts(state, context, args.inputContexts, &slots, result, graftLayersAuthored, reaches, grafts, unmappedLinks);

    return true;
} // reparentRoots

namespace {
    // Adds to *links the properties at or under prim, the source of a graft, with a relationship
    // target or attribute connection out of source, each listed once.
    void
    collectGraftLinks(const PXR_NS::UsdPrim& prim,
                      const PXR_NS::SdfPath& source,
                      std::map<PXR_NS::SdfPath, InputLink>* links)
    {
        for (const PXR_NS::UsdPrim& descendant : PXR_NS::UsdPrimRange(prim)) {
            for (const PXR_NS::UsdProperty& property : descendant.GetAuthoredProperties()) {
                if (links->count(property.GetPath())) {
                    continue;
                }
                InputLink link;
                link.property = property.GetPath();
                if (property.Is<PXR_NS::UsdRelationship>()) {
                    const PXR_NS::UsdRelationship relationship = property.As<PXR_NS::UsdRelationship>();
                    relationship.GetTargets(&link.targets);
                    link.custom = relationship.IsCustom();
                } else if (property.Is<PXR_NS::UsdAttribute>()) {
                    const PXR_NS::UsdAttribute attribute = property.As<PXR_NS::UsdAttribute>();
                    if (!attribute.HasAuthoredConnections()) {
                        continue;
                    }
                    attribute.GetConnections(&link.targets);
                    link.isConnection = true;
                    link.custom = attribute.IsCustom();
                    link.variability = attribute.GetVariability();
                    link.typeName = attribute.GetTypeName();
                } else {
                    continue;
                }
                GraftEntry graft;
                graft.source = source;
                if (leavesGraft(graft, link.targets)) {
                    (*links)[link.property] = link;
                }
            }
        }
    }

    // Reads slot's requestedSources on its input's stage composed with its load set: which are
    // defined, the links out of them, and whether one points into the passThroughRoot the input
    // defines, under no defined source, which then passes through with its own links. Pure overs
    // and classes define nothing to graft, as for roots.
    bool
    readGraftSources(GraftSlot* slot,
                     std::string* errorMessage)
    {
        if (slot->input.isEmpty()) {
            return true;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(slot->input, slot->loadSet, errorMessage);
        if (!lease.isValid()) {
            return false;
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        std::map<PXR_NS::SdfPath, InputLink> links;
        std::vector<std::string> reachPrefixes;
        for (const PXR_NS::SdfPath& source : slot->requestedSources) {
            reachPrefixes.push_back(source.GetString());
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(source);
            if (!prim || !prim.IsDefined() || prim.IsAbstract()) {
                continue;
            }
            slot->foundSources.push_back(source);
            collectGraftLinks(prim, source, &links);
        }
        if (!slot->passThroughRoot.empty()) {
            const PXR_NS::SdfPath root = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(slot->passThroughRoot));
            const PXR_NS::UsdPrim rootPrim = stage->GetPrimAtPath(root);
            if (rootPrim && rootPrim.IsDefined() && !rootPrim.IsAbstract()) {
                slot->passThroughLinked = slot->passThroughForced;
                for (const std::pair<const PXR_NS::SdfPath, InputLink>& link : links) {
                    for (const PXR_NS::SdfPath& target : link.second.targets) {
                        const bool grafted = std::any_of(slot->foundSources.begin(), slot->foundSources.end(), [&target](const PXR_NS::SdfPath& source) { return target.HasPrefix(source); });
                        if (target.HasPrefix(root) && !grafted) {
                            slot->passThroughLinked = true;
                        }
                    }
                }
            }
            if (slot->passThroughLinked) {
                collectGraftLinks(rootPrim, root, &links);
                if (!rootHoldsGprim(slot->input, slot->loadSet, slot->passThroughRoot, &slot->passThroughHoldsGprim, &slot->passThroughReach, errorMessage)) {
                    return false;
                }
            }
        }
        for (std::pair<const PXR_NS::SdfPath, InputLink>& link : links) {
            slot->links.push_back(std::move(link.second));
        }
        slot->readReach = getLoadReach(stage, reachPrefixes);

        return true;
    }

    // Whether path can be grafted from or at: an absolute prim path without variant selections,
    // which / is not.
    bool
    isGraftPath(const PXR_NS::SdfPath& path)
    {
        return path.IsAbsolutePath() && path.IsPrimPath() && !path.ContainsPrimVariantSelection();
    }
} // anonymous namespace

bool
graftPrims(const SceneGraftPrimsArgs& args,
           SceneGraftMemo* memo,
           ScenePayload* output,
           std::vector<SceneRootGraft>* grafts,
           std::vector<SceneUnmappedLink>* unmappedLinks,
           std::string* errorMessage)
{
    if (!memo || !output) {
        return false;
    }
    if (!checkUsdRuntime(errorMessage)) {
        return false;
    }
    for (const SceneGraftPrim& graft : args.grafts) {
        std::string problem;
        if (graft.inputIndex >= args.inputs.size()) {
            problem = "The graft of " + graft.sourcePath.GetString() + " names input " + std::to_string(graft.inputIndex + 1) + ", which there is not.";
        } else if (!isGraftPath(graft.sourcePath)) {
            problem = "\"" + graft.sourcePath.GetString() + "\" is not an absolute prim path to graft from.";
        } else if (!isGraftPath(graft.graftedPath)) {
            problem = "\"" + graft.graftedPath.GetString() + "\" is not an absolute prim path to graft at.";
        }
        if (!problem.empty()) {
            if (errorMessage) {
                *errorMessage = problem;
            }

            return false;
        }
    }

    // Reading the inputs' stages and layers: no layer reload may run meanwhile. Taken before the
    // memo's mutex, so a thread waiting on the mutex holds no write off.
    SceneWriteBarrier::ReadScope read;
    SceneGraftMemo::State& state = memo->getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    const SceneEvaluationContext& context = SceneEvaluationContext::current();
    const GraftContext* memoized = state.find(context.id);

    std::vector<GraftSlot> slots(args.inputs.size());
    std::vector<bool> readConsumed(memoized ? memoized->slots.size() : 0, false);
    std::vector<std::vector<std::string>> reaches(args.inputs.size());
    for (std::size_t i = 0; i < args.inputs.size(); ++i) {
        GraftSlot& slot = slots[i];
        const SceneEvaluationContext& inputContext = (i < args.inputContexts.size()) ? args.inputContexts[i] : context;
        slot.input = args.inputs[i];
        slot.readsRoots = false;
        slot.carryMetadata = args.carryInputMetadata;
        slot.timeCodesPerSecond = args.carryInputMetadata ? 0. : args.base.getMetadata().timeCodesPerSecond;
        slot.passThroughRoot = args.passThroughRoot;
        slot.passThroughForced = args.passThroughForced;
        slot.keepUnmappedTargets = args.keepUnmappedTargets;
        slot.loadSet = inputContext.loadSet;
        for (const SceneGraftPrim& graft : args.grafts) {
            if (graft.inputIndex == i) {
                slot.requestedSources.push_back(graft.sourcePath);
            }
        }
        std::sort(slot.requestedSources.begin(), slot.requestedSources.end());
        slot.requestedSources.erase(std::unique(slot.requestedSources.begin(), slot.requestedSources.end()), slot.requestedSources.end());
        if (slot.requestedSources.empty()) {
            continue;
        }
        if (const GraftSlot* previous = findSlotShared(state, memoized, &readConsumed, slot.input, &inputContext.loadSet, &slot, NULL)) {
            slot.foundSources = previous->foundSources;
            slot.passThroughLinked = previous->passThroughLinked;
            slot.passThroughHoldsGprim = previous->passThroughHoldsGprim;
            slot.links = previous->links;
            slot.wrapper = previous->wrapper;
            slot.readReach = previous->readReach;
            slot.passThroughReach = previous->passThroughReach;
        } else {
            if (const GraftSlot* other = findSlotShared(state, memoized, NULL, slot.input, NULL, NULL, NULL)) {
                slot.wrapper = other->wrapper;
            }
            if (!readGraftSources(&slot, errorMessage)) {
                return false;
            }
            ++state.inputReadCount;
        }
        reaches[i].insert(reaches[i].end(), slot.readReach.begin(), slot.readReach.end());
        reaches[i].insert(reaches[i].end(), slot.passThroughReach.begin(), slot.passThroughReach.end());
        for (const SceneGraftPrim& graft : args.grafts) {
            if ((graft.inputIndex == i) && std::binary_search(slot.foundSources.begin(), slot.foundSources.end(), graft.sourcePath)) {
                GraftEntry entry;
                entry.source = graft.sourcePath;
                entry.grafted = graft.graftedPath;
                entry.offset = graft.layerOffset;
                slot.grafts.push_back(entry);
            }
        }
        if (slot.passThroughLinked) {
            GraftEntry entry;
            entry.source = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(slot.passThroughRoot));
            entry.grafted = entry.source;
            entry.passedThrough = true;
            slot.grafts.push_back(entry);
        }
    }

    U64 graftLayersAuthored = 0;
    if (!authorGraftLayers(state, memoized, &slots, args.layerTag, "Could not author the grafted prims.", &graftLayersAuthored, errorMessage)) {
        return false;
    }
    const ScenePayload result = appendGraftLayers(args.base, slots, args.author, false);
    // memoized is not read past here: commitGrafts() may move or evict entries.
    *output = commitGrafts(state, context, args.inputContexts, &slots, result, graftLayersAuthored, reaches, grafts, unmappedLinks);

    return true;
} // graftPrims

namespace {
    // Adds layer and every layer it sublayers, as far as they are open, to *layers.
    void
    collectStackLayers(const PXR_NS::SdfLayerHandle& layer,
                       std::set<const PXR_NS::SdfLayer*>* layers)
    {
        // Handles are compared through their pointers: TfWeakPtr's operator== recurses under C++20.
        if (!layer || !layers->insert(PXR_NS::get_pointer(layer)).second) {
            return;
        }
        for (const std::string& subLayerPath : layer->GetSubLayerPaths()) {
            collectStackLayers(PXR_NS::SdfLayer::FindRelativeToLayer(layer, subLayerPath), layers);
        }
    }

    std::set<const PXR_NS::SdfLayer*>
    localStackLayers(const ScenePayload& payload,
                     const PXR_NS::UsdStageRefPtr& stage)
    {
        std::set<const PXR_NS::SdfLayer*> local;
        for (const SceneLayerEntry& entry : getLayers(payload)) {
            collectStackLayers(entry.layer, &local);
        }
        if (stage) {
            for (const PXR_NS::SdfLayerHandle& layer : stage->GetLayerStack(false)) {
                collectStackLayers(layer, &local);
            }
        }

        return local;
    }
} // anonymous namespace

std::set<std::string>
getLocalStackIdentifiers(const ScenePayload& payload,
                         const PXR_NS::UsdStageRefPtr& stage)
{
    std::set<std::string> identifiers;
    for (const PXR_NS::SdfLayer* layer : localStackLayers(payload, stage)) {
        identifiers.insert(layer->GetIdentifier());
    }

    return identifiers;
}

bool
canRelocate(const ScenePayload& payload,
            const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::SdfPath& source,
            const PXR_NS::SdfPath& target,
            std::string* reason)
{
    const auto refuse = [reason](const std::string& why) {
        if (reason) {
            *reason = why;
        }

        return false;
    };
    const std::string sourceText = source.GetString();

    if (!stage) {
        return refuse("There is no scene to relocate " + sourceText + " in.");
    }
    if (source.IsAbsoluteRootPath()) {
        return refuse("The pseudo-root / cannot be relocated.");
    }
    if (!isGraftPath(source)) {
        return refuse("\"" + sourceText + "\" is not an absolute prim path.");
    }
    if (source.IsRootPrimPath()) {
        return refuse(sourceText + " is a root prim, which USD cannot relocate.");
    }
    if (!isGraftPath(target)) {
        return refuse("\"" + target.GetString() + "\" is not an absolute prim path to relocate " + sourceText + " to.");
    }
    if (target.HasPrefix(source)) {
        return refuse(sourceText + " cannot be relocated to " + target.GetString() + ", at or under itself.");
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(source);
    if (!prim || !prim.IsDefined()) {
        return refuse("There is no prim at " + sourceText + " to relocate.");
    }
    if (prim.IsInstanceProxy()) {
        return refuse(sourceText + " is inside an instance, which USD cannot relocate.");
    }
    if (prim.IsPrototype() || prim.IsInPrototype()) {
        return refuse(sourceText + " is an instance prototype, which USD cannot relocate.");
    }

    // USD ignores every opinion the local stack holds at or below a relocate's source, so a prim it
    // defines or overrides there, a sublayered file's included, would lose them. A layer holding a
    // spec below the source holds one at it too, since Sdf keeps every spec's parent.
    const std::set<const PXR_NS::SdfLayer*> local = localStackLayers(payload, stage);
    for (const PXR_NS::SdfLayer* layer : local) {
        if (layer->HasSpec(source)) {
            return refuse(sourceText + " has opinions in the scene's own layers (" + layer->GetDisplayName() + "), not only through a reference or payload, so it cannot be relocated.");
        }
    }
    // A variant of an ancestor authored in the local stack holds opinions at the source's path too.
    for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        if (spec && local.count(PXR_NS::get_pointer(spec->GetLayer())) && (spec->GetPath().StripAllVariantSelections() == source)) {
            return refuse(sourceText + " has opinions in a variant of the scene's own layers (" + spec->GetLayer()->GetDisplayName() + "), not only through a reference or payload, so it cannot be relocated.");
        }
    }

    return true;
} // canRelocate

void
authorRelocates(const PXR_NS::SdfLayerRefPtr& layer,
                const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& relocates)
{
    if (!layer) {
        return;
    }
    layer->SetRelocates(PXR_NS::SdfRelocates(relocates.begin(), relocates.end()));
}

namespace {
    // path as the absolute root or an absolute prim path; the empty path when it is neither.
    PXR_NS::SdfPath
    loadSetPath(const std::string& path)
    {
        if (!PXR_NS::SdfPath::IsValidPathString(path)) {
            return PXR_NS::SdfPath();
        }
        const PXR_NS::SdfPath parsed(path);

        return (parsed.IsAbsoluteRootPath() || (parsed.IsAbsolutePath() && parsed.IsPrimPath())) ? parsed : PXR_NS::SdfPath();
    }

    // Whether every entry of loadSet is a valid path loadSetPath() accepts.
    bool
    hasValidPaths(const SceneLoadSet& loadSet)
    {
        for (const SceneLoadSet::Entry& entry : loadSet.getEntries()) {
            if (loadSetPath(entry.path).IsEmpty()) {
                return false;
            }
        }

        return true;
    }

    // The rules of loadSet strictly below from, moved below to.
    void
    appendMovedBelow(const SceneLoadSet& loadSet,
                     const PXR_NS::SdfPath& from,
                     const PXR_NS::SdfPath& to,
                     std::vector<SceneLoadSet::Entry>* entries)
    {
        for (const SceneLoadSet::Entry& entry : loadSet.getEntries()) {
            const PXR_NS::SdfPath path(entry.path);
            if ((path != from) && path.HasPrefix(from)) {
                entries->push_back(SceneLoadSet::Entry { path.ReplacePrefix(from, to).GetString(), entry.rule });
            }
        }
    }

    // What loadSet includes at and below from, at and below to.
    void
    appendMovedSubtree(const SceneLoadSet& loadSet,
                       const PXR_NS::SdfPath& from,
                       const PXR_NS::SdfPath& to,
                       std::vector<SceneLoadSet::Entry>* entries)
    {
        entries->push_back(SceneLoadSet::Entry { to.GetString(), loadSet.getRuleAt(from.GetString()) });
        appendMovedBelow(loadSet, from, to, entries);
    }

    // entries as a load set, null when it includes everything. Redundant entries are dropped so
    // that a mapped set equals, and hashes as, the same set written directly.
    SceneLoadSetPtr
    makeMappedLoadSet(const std::vector<SceneLoadSet::Entry>& entries)
    {
        return SceneLoadSet::minimal(entries);
    }

    // mapped, rules of loadSet moved onto an input's paths, with the masks of loadSet that name no
    // prim. The population mask is not moved with them: the input populates every prim, which
    // composes more than the output shows but loads no payload the rules leave out.
    SceneLoadSetPtr
    withPathFreeMasks(const SceneLoadSetPtr& mapped,
                      const SceneLoadSetPtr& loadSet)
    {
        if (!loadSet || (mapped == loadSet)) {
            return mapped;
        }
        SceneLoadSet::Masks masks = loadSet->getMasks();
        masks.populationMasked = false;
        masks.populationPaths.clear();

        return SceneLoadSet::withMasks(mapped, masks);
    }

    void
    addOnce(const std::string& path,
            std::vector<std::string>* out)
    {
        if (std::find(out->begin(), out->end(), path) == out->end()) {
            out->push_back(path);
        }
    }

    // The root name autoRename would have given the suffix of name to, empty when name has none.
    std::string
    getRenamedStem(const std::string& name)
    {
        const std::string::size_type underscore = name.rfind('_');

        if ((underscore == std::string::npos) || (underscore == 0) || (underscore + 1 == name.size()) || (name[underscore + 1] == '0')) {
            return std::string();
        }
        for (std::string::size_type i = underscore + 1; i < name.size(); ++i) {
            if ((name[i] < '0') || (name[i] > '9')) {
                return std::string();
            }
        }

        return name.substr(0, underscore);
    }
} // anonymous namespace

static SceneLoadSetPtr
mapGraftRules(const SceneLoadSetPtr& loadSet,
              const std::string& destinationPath,
              const std::string& passThroughRoot,
              bool autoRename)
{
    if (!loadSet || loadSet->getEntries().empty()) {
        return SceneLoadSetPtr();
    }
    const PXR_NS::SdfPath destination = loadSetPath(destinationPath);
    if (destination.IsEmpty() || destination.IsAbsoluteRootPath() || !hasValidPaths(*loadSet)) {
        return SceneLoadSetPtr();
    }
    // The destination prim is the graft's own: nothing loads at it, and what lies above it holds
    // no input prim. Its rule for what lies below is every root's that no rule under it names.
    const SceneLoadSet::RuleEnum destinationRule = (loadSet->getRuleAt(destinationPath) == SceneLoadSet::eRuleAll) ? SceneLoadSet::eRuleAll : SceneLoadSet::eRuleNone;
    const SceneLoadSet::Entry closed { std::string("/"), SceneLoadSet::eRuleNone };

    // The children of the destination that rules name, by the input root each can be grafted from.
    std::map<std::string, std::set<std::string>> childrenByRoot;
    const std::size_t childDepth = destination.GetPathElementCount() + 1;
    for (const SceneLoadSet::Entry& entry : loadSet->getEntries()) {
        const PXR_NS::SdfPath path(entry.path);
        if ((path.GetPathElementCount() < childDepth) || !path.HasPrefix(destination)) {
            continue;
        }
        const std::string child = path.GetPrefixes()[childDepth - 1].GetName();
        childrenByRoot[child].insert(child);
        const std::string stem = autoRename ? getRenamedStem(child) : std::string();
        if (!stem.empty()) {
            childrenByRoot[stem].insert(child);
        }
    }
    childrenByRoot.erase(passThroughRoot);

    std::vector<SceneLoadSet::Entry> entries(1, SceneLoadSet::Entry { std::string("/"), destinationRule });
    for (const std::pair<const std::string, std::set<std::string>>& root : childrenByRoot) {
        const PXR_NS::SdfPath rootPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(root.first));
        std::vector<SceneLoadSetPtr> candidates;
        for (const std::string& child : root.second) {
            std::vector<SceneLoadSet::Entry> candidate(1, closed);
            appendMovedSubtree(*loadSet, destination.AppendChild(PXR_NS::TfToken(child)), rootPath, &candidate);
            candidates.push_back(std::make_shared<const SceneLoadSet>(candidate));
        }
        if (autoRename) {
            // The root may as well have landed under a suffix no rule names.
            candidates.push_back(std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry> { closed, SceneLoadSet::Entry { rootPath.GetString(), destinationRule } }));
        }
        SceneLoadSetPtr united = candidates.front();
        for (std::size_t i = 1; i < candidates.size(); ++i) {
            united = SceneLoadSet::unite(united, candidates[i]);
        }
        if (!united) {
            return SceneLoadSetPtr();
        }
        entries.push_back(SceneLoadSet::Entry { rootPath.GetString(), united->getRuleAt(rootPath.GetString()) });
        appendMovedBelow(*united, rootPath, rootPath, &entries);
    }
    if (!passThroughRoot.empty() && PXR_NS::SdfPath::IsValidIdentifier(passThroughRoot)) {
        const PXR_NS::SdfPath passed = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(passThroughRoot));
        appendMovedSubtree(*loadSet, passed, passed, &entries);
    }

    return makeMappedLoadSet(entries);
} // mapGraftRules

SceneLoadSetPtr
mapGraftLoadSet(const SceneLoadSetPtr& loadSet,
                const std::string& destinationPath,
                const std::string& passThroughRoot,
                bool autoRename)
{
    return withPathFreeMasks(mapGraftRules(loadSet, destinationPath, passThroughRoot, autoRename), loadSet);
}

void
mapGraftReach(SceneGraftMemo* memo,
              std::size_t inputIndex,
              const std::string& destinationPath,
              const std::string& passThroughRoot,
              const std::vector<std::string>& in,
              std::vector<std::string>* out)
{
    out->clear();
    if (in.empty()) {
        return;
    }
    const PXR_NS::SdfPath destination = loadSetPath(destinationPath);
    if (destination.IsEmpty() || destination.IsAbsoluteRootPath()) {
        out->push_back("/");

        return;
    }
    std::vector<std::string> rootNames;
    std::vector<std::string> childNames;
    if (memo) {
        SceneGraftMemo::State& state = memo->getState();
        std::lock_guard<std::mutex> lock(state.mutex);
        const GraftContext* grafted = state.find(SceneEvaluationContext::current().id);
        if (grafted && (inputIndex < grafted->slots.size()) && (grafted->slots[inputIndex].destinationPath == destinationPath)) {
            rootNames = grafted->slots[inputIndex].rootNames;
            childNames = grafted->slots[inputIndex].childNames;
        }
    }

    for (const std::string& prefix : in) {
        const PXR_NS::SdfPath path = loadSetPath(prefix);
        if (path.IsEmpty()) {
            addOnce("/", out);
            continue;
        }
        if (!path.IsAbsoluteRootPath()) {
            const PXR_NS::SdfPath root = path.GetPrefixes().front();
            const std::string name = root.GetName();
            if (name == passThroughRoot) {
                addOnce(prefix, out);
                continue;
            }
            const std::vector<std::string>::const_iterator found = std::find(rootNames.begin(), rootNames.end(), name);
            if (found != rootNames.end()) {
                const PXR_NS::TfToken child(childNames[found - rootNames.begin()]);
                addOnce(path.ReplacePrefix(root, destination.AppendChild(child)).GetString(), out);
                continue;
            }
        }
        addOnce(destinationPath, out);
        if (!passThroughRoot.empty()) {
            addOnce("/" + passThroughRoot, out);
        }
    }
} // mapGraftReach

namespace {
    // The prims the last graftPrims() of memo for context put in for input inputIndex, passed
    // through roots left out.
    std::vector<GraftEntry>
    getLastPrimGrafts(SceneGraftMemo* memo,
                      U64 context,
                      std::size_t inputIndex)
    {
        std::vector<GraftEntry> grafts;
        if (!memo) {
            return grafts;
        }
        SceneGraftMemo::State& state = memo->getState();
        std::lock_guard<std::mutex> lock(state.mutex);
        const GraftContext* grafted = state.find(context);
        if (!grafted || (inputIndex >= grafted->slots.size()) || grafted->slots[inputIndex].readsRoots) {
            return grafts;
        }
        for (const GraftEntry& entry : grafted->slots[inputIndex].grafts) {
            if (!entry.passedThrough) {
                grafts.push_back(entry);
            }
        }

        return grafts;
    }
} // anonymous namespace

static SceneLoadSetPtr
mapGraftPrimsRules(SceneGraftMemo* memo,
                   U64 contextId,
                   std::size_t inputIndex,
                   const SceneLoadSetPtr& loadSet,
                   const std::string& destinationPath)
{
    if (!loadSet || loadSet->getEntries().empty()) {
        return SceneLoadSetPtr();
    }
    const PXR_NS::SdfPath destination = loadSetPath(destinationPath);
    if (destination.IsEmpty() || destination.IsAbsoluteRootPath() || !hasValidPaths(*loadSet)) {
        return SceneLoadSetPtr();
    }
    const std::vector<GraftEntry> grafts = getLastPrimGrafts(memo, contextId, inputIndex);
    for (const SceneLoadSet::Entry& entry : loadSet->getEntries()) {
        const PXR_NS::SdfPath path(entry.path);
        if ((path == destination) || !path.HasPrefix(destination)) {
            continue;
        }
        const bool accounted = std::any_of(grafts.begin(), grafts.end(), [&path](const GraftEntry& graft) {
            return path.HasPrefix(graft.grafted);
        });
        // The rule may be for a prim of this input that lands there once read.
        if (!accounted) {
            return SceneLoadSetPtr();
        }
    }
    const SceneLoadSet::RuleEnum destinationRule = (loadSet->getRuleAt(destinationPath) == SceneLoadSet::eRuleAll) ? SceneLoadSet::eRuleAll : SceneLoadSet::eRuleNone;
    std::vector<SceneLoadSet::Entry> entries(1, SceneLoadSet::Entry { std::string("/"), destinationRule });
    for (const GraftEntry& graft : grafts) {
        appendMovedSubtree(*loadSet, graft.grafted, graft.source, &entries);
    }

    return makeMappedLoadSet(entries);
} // mapGraftPrimsRules

SceneLoadSetPtr
mapGraftPrimsLoadSet(SceneGraftMemo* memo,
                     U64 contextId,
                     std::size_t inputIndex,
                     const SceneLoadSetPtr& loadSet,
                     const std::string& destinationPath)
{
    return withPathFreeMasks(mapGraftPrimsRules(memo, contextId, inputIndex, loadSet, destinationPath), loadSet);
}

void
mapGraftPrimsReach(SceneGraftMemo* memo,
                   std::size_t inputIndex,
                   const std::string& destinationPath,
                   const std::vector<std::string>& in,
                   std::vector<std::string>* out)
{
    out->clear();
    if (in.empty()) {
        return;
    }
    const PXR_NS::SdfPath destination = loadSetPath(destinationPath);
    if (destination.IsEmpty() || destination.IsAbsoluteRootPath()) {
        out->push_back("/");

        return;
    }
    const std::vector<GraftEntry> grafts = getLastPrimGrafts(memo, SceneEvaluationContext::current().id, inputIndex);
    for (const std::string& prefix : in) {
        const PXR_NS::SdfPath path = loadSetPath(prefix);
        const std::vector<GraftEntry>::const_iterator holding = path.IsEmpty() ? grafts.end() : std::find_if(grafts.begin(), grafts.end(), [&path](const GraftEntry& graft) {
            return path.HasPrefix(graft.source);
        });
        if (holding != grafts.end()) {
            addOnce(path.ReplacePrefix(holding->source, holding->grafted).GetString(), out);
        } else {
            addOnce(destinationPath, out);
        }
    }
} // mapGraftPrimsReach

namespace {
    // loadSet, which an output with source moved to target is evaluated on, as the input is read
    // with; null for a set that includes everything or paths that are not prim paths.
    SceneLoadSetPtr
    mapMoveLoadSet(const SceneLoadSetPtr& loadSet,
                   const PXR_NS::SdfPath& source,
                   const PXR_NS::SdfPath& target)
    {
        if (source.IsEmpty() || source.IsAbsoluteRootPath() || target.IsEmpty() || target.IsAbsoluteRootPath()) {
            return SceneLoadSetPtr();
        }

        // The source is deactivated where it was: only its moved copy loads.
        std::vector<SceneLoadSet::Entry> entries;
        for (const SceneLoadSet::Entry& entry : loadSet->getEntries()) {
            const PXR_NS::SdfPath path(entry.path);
            if (!path.HasPrefix(source) && !path.HasPrefix(target)) {
                entries.push_back(entry);
            }
        }
        appendMovedSubtree(*loadSet, target, source, &entries);

        return makeMappedLoadSet(entries);
    }

    void
    mapMoveReach(const PXR_NS::SdfPath& source,
                 const PXR_NS::SdfPath& target,
                 const std::vector<std::string>& in,
                 std::vector<std::string>* out)
    {
        for (const std::string& prefix : in) {
            const PXR_NS::SdfPath path = loadSetPath(prefix);
            if (path.IsEmpty() || source.IsEmpty() || target.IsEmpty()) {
                addOnce("/", out);
            } else if (path.HasPrefix(source)) {
                addOnce(path.ReplacePrefix(source, target).GetString(), out);
            } else if (source.HasPrefix(path)) {
                addOnce(prefix, out);
                addOnce(target.GetString(), out);
            } else {
                addOnce(prefix, out);
            }
        }
    }
} // anonymous namespace

static SceneLoadSetPtr
mapMovesRules(const SceneLoadSetPtr& loadSet,
              const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves)
{
    if (!loadSet || loadSet->getEntries().empty() || !hasValidPaths(*loadSet)) {
        return SceneLoadSetPtr();
    }

    SceneLoadSetPtr mapped = loadSet;
    for (std::size_t i = moves.size(); (i > 0) && mapped; --i) {
        mapped = mapMoveLoadSet(mapped, moves[i - 1].first, moves[i - 1].second);
    }

    return mapped;
}

SceneLoadSetPtr
mapMovesLoadSet(const SceneLoadSetPtr& loadSet,
                const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves)
{
    return withPathFreeMasks(mapMovesRules(loadSet, moves), loadSet);
}

void
mapMovesReach(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
              const std::vector<std::string>& in,
              std::vector<std::string>* out)
{
    std::vector<std::string> current = in;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
        std::vector<std::string> next;
        mapMoveReach(move.first, move.second, current, &next);
        current.swap(next);
    }
    *out = current;
}

PXR_NS::SdfPath
mapMovedPath(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
             const PXR_NS::SdfPath& path)
{
    PXR_NS::SdfPath moved = path;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
        if (moved.HasPrefix(move.first)) {
            moved = moved.ReplacePrefix(move.first, move.second);
        }
    }

    return moved;
}

PXR_NS::SdfPath
mapMovedPathToInput(const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                    const PXR_NS::SdfPath& outputPath)
{
    PXR_NS::SdfPath path = outputPath;
    for (std::size_t i = moves.size(); i > 0; --i) {
        const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move = moves[i - 1];
        if (path.HasPrefix(move.second)) {
            path = path.ReplacePrefix(move.second, move.first);
        } else if (path.HasPrefix(move.first)) {
            return PXR_NS::SdfPath();
        }
    }

    return path;
}

void
gatherMoveRetargets(const PXR_NS::UsdStageRefPtr& stage,
                    const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
                    std::vector<SceneMoveRetarget>* retargets,
                    const std::vector<bool>& relocated)
{
    retargets->clear();
    if (!stage || moves.empty()) {
        return;
    }
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
            SceneMoveRetarget retarget;
            if (property.Is<PXR_NS::UsdRelationship>()) {
                const PXR_NS::UsdRelationship relationship = property.As<PXR_NS::UsdRelationship>();
                relationship.GetTargets(&retarget.targets);
                retarget.custom = relationship.IsCustom();
            } else if (property.Is<PXR_NS::UsdAttribute>()) {
                const PXR_NS::UsdAttribute attribute = property.As<PXR_NS::UsdAttribute>();
                if (!attribute.HasAuthoredConnections()) {
                    continue;
                }
                attribute.GetConnections(&retarget.targets);
                retarget.isConnection = true;
                retarget.custom = attribute.IsCustom();
                retarget.variability = attribute.GetVariability();
                retarget.typeName = attribute.GetTypeName();
            } else {
                continue;
            }
            // Move by move, as the references compose them: one carries the targets under its
            // source for a property under it and drops the rest, and none re-points a property
            // outside it. A relocate re-points them all itself.
            PXR_NS::SdfPath propertyPath = property.GetPath();
            bool changes = false;
            for (std::size_t m = 0; m < moves.size(); ++m) {
                const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move = moves[m];
                const bool inside = propertyPath.HasPrefix(move.first);
                const bool relocate = (m < relocated.size()) && relocated[m];
                for (PXR_NS::SdfPath& target : retarget.targets) {
                    if (target.HasPrefix(move.first)) {
                        target = target.ReplacePrefix(move.first, move.second);
                        changes = changes || (!inside && !relocate);
                    } else {
                        changes = changes || (inside && !relocate);
                    }
                }
                if (inside) {
                    propertyPath = propertyPath.ReplacePrefix(move.first, move.second);
                }
            }
            if (changes) {
                retarget.property = propertyPath;
                retargets->push_back(retarget);
            }
        }
    }
} // gatherMoveRetargets

bool
authorMoves(const PXR_NS::SdfLayerRefPtr& layer,
            const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& moves,
            const std::vector<SceneMoveRetarget>& retargets,
            bool reactivateTargets,
            std::string* errorMessage)
{
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
        const PXR_NS::SdfPrimSpecHandle targetSpec = PXR_NS::SdfCreatePrimInLayer(layer, move.second);
        const PXR_NS::SdfPrimSpecHandle sourceSpec = PXR_NS::SdfCreatePrimInLayer(layer, move.first);
        if (!targetSpec || !sourceSpec) {
            *errorMessage = EffectInstance::tr("USD could not author the move of %1 to %2.").arg(QString::fromStdString(move.first.GetString()), QString::fromStdString(move.second.GetString())).toStdString();

            return false;
        }
        targetSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        targetSpec->GetReferenceList().Prepend(PXR_NS::SdfReference(std::string(), move.first));
        if (reactivateTargets) {
            targetSpec->SetActive(true);
        }
        sourceSpec->SetActive(false);
    }
    // An explicit list, stronger than the reference, stands in for the property's whole list.
    for (const SceneMoveRetarget& retarget : retargets) {
        const PXR_NS::SdfPrimSpecHandle owner = PXR_NS::SdfCreatePrimInLayer(layer, retarget.property.GetPrimPath());
        const std::string name = retarget.property.GetName();
        bool authored = false;
        if (owner && retarget.isConnection) {
            authored = layer->GetAttributeAtPath(retarget.property) || PXR_NS::SdfAttributeSpec::New(owner, name, retarget.typeName, retarget.variability, retarget.custom);
            if (authored) {
                layer->SetField(retarget.property, PXR_NS::SdfFieldKeys->ConnectionPaths, PXR_NS::SdfPathListOp::CreateExplicit(retarget.targets));
            }
        } else if (owner) {
            authored = layer->GetRelationshipAtPath(retarget.property) || PXR_NS::SdfRelationshipSpec::New(owner, name, retarget.custom);
            if (authored) {
                layer->SetField(retarget.property, PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfPathListOp::CreateExplicit(retarget.targets));
            }
        }
        if (!authored) {
            *errorMessage = EffectInstance::tr("USD could not retarget %1.").arg(QString::fromStdString(retarget.property.GetString())).toStdString();

            return false;
        }
    }

    return true;
} // authorMoves

static SceneLoadSetPtr
mapReferenceRules(const SceneLoadSetPtr& loadSet,
                  const std::string& targetPath,
                  const std::string& sourcePath)
{
    if (!loadSet || loadSet->getEntries().empty()) {
        return SceneLoadSetPtr();
    }
    const PXR_NS::SdfPath target = loadSetPath(targetPath);
    const PXR_NS::SdfPath source = loadSetPath(sourcePath);
    if (target.IsEmpty() || target.IsAbsoluteRootPath() || source.IsEmpty() || source.IsAbsoluteRootPath() || !hasValidPaths(*loadSet)) {
        return SceneLoadSetPtr();
    }

    std::vector<SceneLoadSet::Entry> entries(1, SceneLoadSet::Entry { std::string("/"), SceneLoadSet::eRuleNone });
    if (loadSet->getRuleAt(targetPath) != SceneLoadSet::eRuleNone) {
        for (PXR_NS::SdfPath ancestor = source.GetParentPath(); !ancestor.IsAbsoluteRootPath(); ancestor = ancestor.GetParentPath()) {
            entries.push_back(SceneLoadSet::Entry { ancestor.GetString(), SceneLoadSet::eRuleOnly });
        }
    }
    appendMovedSubtree(*loadSet, target, source, &entries);

    return makeMappedLoadSet(entries);
}

SceneLoadSetPtr
mapReferenceLoadSet(const SceneLoadSetPtr& loadSet,
                    const std::string& targetPath,
                    const std::string& sourcePath)
{
    return withPathFreeMasks(mapReferenceRules(loadSet, targetPath, sourcePath), loadSet);
}

void
mapReferenceReach(const std::string& targetPath,
                  const std::string& sourcePath,
                  const std::vector<std::string>& in,
                  std::vector<std::string>* out)
{
    out->clear();
    const PXR_NS::SdfPath source = sourcePath.empty() ? PXR_NS::SdfPath() : loadSetPath(sourcePath);
    for (const std::string& prefix : in) {
        const PXR_NS::SdfPath path = loadSetPath(prefix);
        if (source.IsEmpty() || path.IsEmpty()) {
            addOnce(targetPath, out);
        } else if (path.HasPrefix(source)) {
            addOnce(path.ReplacePrefix(source, PXR_NS::SdfPath(targetPath)).GetString(), out);
        } else if (source.HasPrefix(path)) {
            addOnce(targetPath, out);
        }
    }
}

PXR_NS::SdfLayerRefPtr
createStackLayer(const ScenePayload& input,
                 const std::string& tag)
{
    if (input.isEmpty()) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return createWrapper(input, tag);
}

struct UnloadedSearch::State {
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    StatusEnum status = eStatusRunning;
    std::vector<std::string> matches;
    std::string error;
    std::atomic<bool> cancelled { false };
    std::function<bool()> stopWhen;

    bool shouldStop() const
    {
        return cancelled.load() || (stopWhen && stopWhen());
    }

    void finish(StatusEnum result,
                const std::vector<PXR_NS::SdfPath>& found,
                const std::string& message)
    {
        std::lock_guard<std::mutex> lock(mutex);
        status = result;
        matches.clear();
        for (const PXR_NS::SdfPath& path : found) {
            matches.push_back(path.GetString());
        }
        error = message;
        changed.notify_all();
    }

    void search(const ScenePayload& scene,
                const std::string& expression)
    {
        std::string errorMessage;
        PXR_NS::SdfPathExpression parsed;
        if (!checkUsdRuntime(&errorMessage) || !parsePrimExpression(expression, &parsed, &errorMessage)) {
            finish(eStatusFailed, std::vector<PXR_NS::SdfPath>(), errorMessage);

            return;
        }
        if (scene.isEmpty() || parsed.IsEmpty()) {
            finish(shouldStop() ? eStatusCancelled : eStatusDone, std::vector<PXR_NS::SdfPath>(), std::string());

            return;
        }
        // Held across the file reads too, as a query stage's lease is: the layers it composes
        // must not be reloaded under it.
        SceneWriteBarrier::ReadScope read;
        // Composed with no payload first, so that every payload file opens where the load can
        // give up on it.
        SceneStage stage(PXR_NS::UsdStage::LoadNone);
        if (!stage.isValid()) {
            finish(eStatusFailed, std::vector<PXR_NS::SdfPath>(), "Could not open a USD stage.");

            return;
        }
        stage.sync(scene);
        stage.requestLoad(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath::AbsoluteRootPath()), true);
        const SceneStage::LockedSection unlocked = [](const std::function<void()>& section) { section(); };
        const std::function<bool()> stop = [this]() { return shouldStop(); };
        while (stage.hasPendingLoads() && !shouldStop()) {
            stage.serviceLoads(unlocked, unlocked, stop);
        }
        std::vector<PXR_NS::SdfPath> found;
        if (shouldStop() || !selectPrims(stage.getStage(), expression, &found, &errorMessage, stop)) {
            if (errorMessage.empty()) {
                finish(eStatusCancelled, std::vector<PXR_NS::SdfPath>(), std::string());
            } else {
                finish(eStatusFailed, std::vector<PXR_NS::SdfPath>(), errorMessage);
            }

            return;
        }
        finish(eStatusDone, found, std::string());
    } // search
};

UnloadedSearch::UnloadedSearch()
    : _state(std::make_shared<State>())
{
}

UnloadedSearch::~UnloadedSearch()
{
    cancel();
    if (_thread.joinable()) {
        _thread.join();
    }
}

std::shared_ptr<UnloadedSearch>
UnloadedSearch::start(const ScenePayload& scene,
                      const std::string& expression,
                      const std::function<bool()>& stopWhen)
{
    std::shared_ptr<UnloadedSearch> search(new UnloadedSearch);
    search->_state->stopWhen = stopWhen;
    const std::shared_ptr<State> state = search->_state;
    search->_thread = std::thread([state, scene, expression]() { state->search(scene, expression); });

    return search;
}

std::shared_ptr<UnloadedSearch>
UnloadedSearch::start(const EffectInstancePtr& effect,
                      int inputNb,
                      const std::string& expression,
                      const std::function<bool()>& stopWhen)
{
    std::shared_ptr<UnloadedSearch> search(new UnloadedSearch);
    search->_state->stopWhen = stopWhen;
    const std::shared_ptr<State> state = search->_state;
    const EffectInstancePtr input = effect ? effect->getInput(inputNb) : EffectInstancePtr();
    const double time = effect ? effect->getCurrentTime() : 0.;
    search->_thread = std::thread([state, input, time, expression]() {
        ScenePayload scene;
        std::string error;
        // As a render sees it: the input's own pattern nodes match every payload too.
        if (input && input->producesSceneData()
            && (input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), &scene, &error) != EffectInstance::eRenderRoIRetCodeOk)) {
            state->finish(eStatusFailed, std::vector<PXR_NS::SdfPath>(), error);

            return;
        }
        state->search(scene, expression);
    });

    return search;
}

void
UnloadedSearch::cancel()
{
    _state->cancelled = true;
}

UnloadedSearch::StatusEnum
UnloadedSearch::getStatus() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->status;
}

bool
UnloadedSearch::wait(double timeoutMs) const
{
    std::unique_lock<std::mutex> lock(_state->mutex);
    const auto ended = [this]() { return _state->status != eStatusRunning; };
    if (timeoutMs < 0.) {
        _state->changed.wait(lock, ended);

        return true;
    }

    return _state->changed.wait_for(lock, std::chrono::duration<double, std::milli>(timeoutMs), ended);
}

std::vector<std::string>
UnloadedSearch::getMatches() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->matches;
}

std::string
UnloadedSearch::getError() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->error;
}

} // namespace SceneOps

namespace {
// entry, whose layer a node just authored or reuses, on top of the node's input.
ScenePayload
appendAuthored(const ScenePayload& upstream,
               SceneLayerEntry entry)
{
    const SceneLayerRegionSettings& below = SceneOps::getExplicitMetadata(upstream);

    entry.overExplicitDefaultPrim = below.defaultPrim.has_value();
    entry.overExplicitRenderSettings = below.renderSettingsPrimPath.has_value();

    return SceneOps::appendEntry(upstream, entry);
}
} // anon namespace

struct SceneLayerMemo::Implementation {
    struct Slot {
        U64 context = 0;
        U64 layerHash = 0;
        ScenePayload output;
    };

    std::mutex mutex;
    // Most recently used first.
    std::list<Slot> slots;
    U64 authorCount = 0;
    NodeWPtr owner;
    U64 lineage = 0;

    // The slot of context, moved first, or a new one there, evicting the least recently used.
    Slot& use(U64 context)
    {
        for (std::list<Slot>::iterator it = slots.begin(); it != slots.end(); ++it) {
            if (it->context == context) {
                slots.splice(slots.begin(), slots, it);

                return slots.front();
            }
        }
        slots.push_front(Slot());
        slots.front().context = context;
        if (slots.size() > kSceneLayerMemoSlots) {
            slots.pop_back();
        }

        return slots.front();
    }

    // The entry context's evaluations last produced, else the most recent of any context's.
    const SceneLayerEntry* previousEntry(U64 context) const
    {
        const SceneLayerEntry* found = nullptr;
        for (const Slot& slot : slots) {
            const std::shared_ptr<const ScenePayloadImpl>& impl = slot.output.getImpl();
            if (!impl || !impl->top.layer) {
                continue;
            }
            if (slot.context == context) {
                return &impl->top;
            }
            if (!found) {
                found = &impl->top;
            }
        }

        return found;
    }
};

SceneLayerMemo::SceneLayerMemo()
    : _imp(new Implementation)
{
}

SceneLayerMemo::~SceneLayerMemo()
{
}

bool
SceneLayerMemo::produce(const Key& key,
                        const ScenePayload& upstream,
                        const std::string& layerTag,
                        const AuthorFunc& author,
                        ScenePayload* output,
                        std::string* errorMessage,
                        const KeyCheckFunc& keyStillValid)
{
    ContentHasher h;
    h.appendU64(key.nodeDigest);
    h.appendI64((std::int64_t)key.upstreamRead);
    switch (key.upstreamRead) {
    case Key::eUpstreamReadWholeStack:
        h.appendU64(upstream.getContentHash());
        break;
    case Key::eUpstreamReadFacts:
        h.appendU64(key.factsDigest);
        break;
    case Key::eUpstreamReadNothing:
        break;
    }
    h.appendBool(key.readsFrameRange);
    if (key.readsFrameRange) {
        h.appendDouble(key.firstFrame);
        h.appendDouble(key.lastFrame);
    }
    // Always: time codes are authored per second of the project rate.
    h.appendDouble(key.framesPerSecond);
    h.appendI64((std::int64_t)key.upAxis);
    h.appendDouble(key.metersPerUnit);
    h.appendString(key.materialsScope);
    const U64 layerHash = h.finalize();

    if (!SceneOps::checkUsdRuntime(errorMessage)) {
        return false;
    }

    // Authoring reads the upstream layers and opens files: no layer reload may run meanwhile.
    // Taken before the memo's mutex, so a thread waiting on the mutex holds no write off.
    SceneWriteBarrier::ReadScope read;
    // Held while authoring: two threads evaluating the same node author one layer, not two.
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const U64 context = SceneEvaluationContext::current().id;
    const Implementation::Slot* memoized = nullptr;
    for (const Implementation::Slot& slot : _imp->slots) {
        if (slot.layerHash != layerHash) {
            continue;
        }
        // Another context's layer for the same key is the same layer: it is shared, not authored again.
        if (!memoized || (slot.context == context)) {
            memoized = &slot;
        }
    }
    if (memoized) {
        // An upstream re-authored to the same content hashes the same but holds other layers:
        // the memoized layer goes on top of the stack actually handed in. The same layers can
        // also come back with other context flags, which only the stack hash tells apart.
        // Nor do the regions a layer goes into show in what it reads.
        const ScenePayload found = memoized->output;
        const ScenePayload memoizedBase(found.getImpl()->base);
        const std::vector<SceneLayerRegionPtr>& openRegions = upstream.getImpl() ? upstream.getImpl()->openRegions : std::vector<SceneLayerRegionPtr>();
        const SceneLayerRegionPtr region = openRegions.empty() ? SceneLayerRegionPtr() : openRegions.back();
        Implementation::Slot& slot = _imp->use(context);
        slot.layerHash = layerHash;
        if (memoizedBase.isSameStack(upstream) && (memoizedBase.getStackHash() == upstream.getStackHash())
            && (found.getImpl()->top.region == region)) {
            slot.output = found;
        } else {
            SceneLayerEntry top = found.getImpl()->top;
            top.region.reset();
            slot.output = appendAuthored(upstream, top);
        }
        *output = slot.output;

        return true;
    }

    const utilityProfile::Span authorTimed("layer_author", [&layerTag]() { return layerTag; });
    SceneLayerEdit edit;
    edit.layer = SceneOps::createNodeLayer(layerTag);
    // A node that reads nothing upstream is not handed it, so it cannot read what its key misses.
    if (key.upstreamRead != Key::eUpstreamReadNothing) {
        edit.upstream = upstream;
    }
    edit.firstFrame = key.firstFrame;
    edit.lastFrame = key.lastFrame;
    edit.framesPerSecond = key.framesPerSecond;
    edit.upAxis = key.upAxis;
    edit.metersPerUnit = key.metersPerUnit;
    edit.materialsScope = key.materialsScope;
    if (const NodePtr owner = _imp->owner.lock()) {
        edit.author = owner;
        edit.authorName = owner->getFullyQualifiedName();
    }
    SceneLinkIndex sublayerLinks;
    edit.sublayerLinks = &sublayerLinks;
    LiveTextureSourceList liveTextures;
    edit.liveTextures = &liveTextures;
    std::vector<std::shared_ptr<const GeoVDBGrid>> vdbGrids;
    edit.vdbGrids = &vdbGrids;
    bool deferredProjections = false;
    edit.deferredProjections = &deferredProjections;
    std::shared_ptr<const SceneLayerDependencies> dependencies;
    edit.dependencies = &dependencies;
    std::shared_ptr<const SceneLayerRegionSettings> explicitMetadata;
    edit.explicitMetadata = &explicitMetadata;
    if (!edit.layer) {
        if (errorMessage) {
            *errorMessage = "Could not create a layer for " + layerTag;
        }

        return false;
    }

    std::string authorError;
    if (!author || !author(edit, &authorError)) {
        if (errorMessage) {
            *errorMessage = authorError.empty() ? ("Could not author the layer of " + layerTag) : authorError;
        }

        return false;
    }
    ++_imp->authorCount;
    ++s_layersAuthoredOnThread;
    edit.layer->SetPermissionToEdit(false);

    SceneLayerEntry entry;
    entry.layer = edit.layer;
    entry.hash = layerHash;
    SceneLinkIndex links = SceneOps::findLayerLinks(edit.layer);
    links.insert(links.end(), sublayerLinks.begin(), sublayerLinks.end());
    entry.links = shareLinks(std::move(links));
    if (!liveTextures.empty()) {
        entry.liveTextures = std::make_shared<const LiveTextureSourceList>(std::move(liveTextures));
    }
    if (!vdbGrids.empty()) {
        entry.vdbGrids = std::make_shared<const std::vector<std::shared_ptr<const GeoVDBGrid>>>(std::move(vdbGrids));
    }
    entry.deferredProjections = deferredProjections;
    entry.dependencies = dependencies;
    entry.explicitMetadata = explicitMetadata;
    // Everything else the entry carries derives from the layer's content, and the previous layer
    // needs the anonymous layers its own references name kept alive, not the new ones. The explicit
    // metadata does not: a value set explicitly may equal the one authored without it. Nor may one
    // layer stand for both, as stacks compare by their layers.
    const SceneLayerEntry* previous = _imp->previousEntry(context);
    if (previous && SceneOps::sameExplicitMetadata(previous->explicitMetadata, explicitMetadata) && SceneOps::sameLayerContent(previous->layer, edit.layer)) {
        entry = *previous;
        entry.hash = layerHash;
        // Where the layer sits in the stack is not content: appendEntry() places it afresh.
        entry.context = false;
        entry.componentPart = SceneComponentPart();
        entry.region.reset();
        entry.sealed = false;
        entry.mergeTop = false;
    }
    entry.author = edit.author;
    entry.authorName = edit.authorName;
    entry.lineage = _imp->lineage;
    if (keyStillValid && !keyStillValid(key)) {
        // The layer is not what key describes, so it must not hash like one authored under it:
        // stack hashes key what downstream caches hold.
        static std::atomic<U64> unmemoized(0);
        ContentHasher u;
        u.appendU64(layerHash);
        u.appendString("unmemoized");
        u.appendU64(++unmemoized);
        entry.hash = u.finalize();
        *output = appendAuthored(upstream, entry);
        SceneOps::setLayerOwner(*output, _imp->owner.lock(), true);

        return true;
    }
    Implementation::Slot& slot = _imp->use(context);
    slot.output = appendAuthored(upstream, entry);
    slot.layerHash = layerHash;
    *output = slot.output;
    SceneOps::setLayerOwner(slot.output, _imp->owner.lock(), true);

    return true;
} // SceneLayerMemo::produce

void
SceneLayerMemo::invalidate()
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    _imp->slots.clear();
}

void
SceneLayerMemo::setOwner(const NodePtr& owner)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    _imp->owner = owner;
}

void
SceneLayerMemo::setLineage(bool lineage)
{
    static std::atomic<U64> lastLineage(0);
    std::lock_guard<std::mutex> lock(_imp->mutex);

    if (!lineage) {
        _imp->lineage = 0;
    } else if (_imp->lineage == 0) {
        _imp->lineage = ++lastLineage;
    }
}

U64
SceneLayerMemo::getAuthorCount() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->authorCount;
}

U64
SceneLayerMemo::getLayersAuthoredOnThread()
{
    return s_layersAuthoredOnThread;
}

SceneGraftMemo::SceneGraftMemo()
    : _state(new State)
{
}

SceneGraftMemo::~SceneGraftMemo()
{
}

void
SceneGraftMemo::invalidate()
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    _state->structure = SceneLayerEntry();
    _state->structurePath.clear();
    _state->overrides.invalidate();
    _state->contexts.clear();
    _state->materials.clear();
    _state->lightFilters.clear();
}

void
SceneGraftMemo::forgetGrafts(U64 context)
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    _state->contexts.remove_if([context](const GraftContext& entry) { return entry.context == context; });
}

U64
SceneGraftMemo::getGraftLayerAuthorCount() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->graftLayerAuthorCount;
}

U64
SceneGraftMemo::getInputReadCount() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->inputReadCount;
}

bool
SceneGraftMemo::findMaterial(const ScenePayload& material,
                             const SceneLoadSetPtr& loadSet,
                             U64 graftsKey,
                             FoundMaterial* found) const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    for (std::list<State::MaterialSlot>::iterator it = _state->materials.begin(); it != _state->materials.end(); ++it) {
        if ((it->graftsKey == graftsKey) && it->material.isSameStack(material) && (it->material.getStackHash() == material.getStackHash()) && SceneOps::sameLoadSet(it->loadSet, loadSet)) {
            _state->materials.splice(_state->materials.begin(), _state->materials, it);
            *found = _state->materials.front().found;

            return true;
        }
    }

    return false;
}

void
SceneGraftMemo::rememberMaterial(const ScenePayload& material,
                                 const SceneLoadSetPtr& loadSet,
                                 U64 graftsKey,
                                 const FoundMaterial& found)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::MaterialSlot slot;

    slot.material = material;
    slot.loadSet = loadSet;
    slot.graftsKey = graftsKey;
    slot.found = found;
    _state->materials.push_front(slot);
    if (_state->materials.size() > kSceneLayerMemoSlots) {
        _state->materials.pop_back();
    }
    ++_state->materialSearchCount;
}

U64
SceneGraftMemo::getMaterialSearchCount() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->materialSearchCount;
}

bool
SceneGraftMemo::findLightFilters(const ScenePayload& input,
                                 const SceneLoadSetPtr& loadSet,
                                 FoundLightFilters* found) const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    for (std::list<State::LightFilterSlot>::iterator it = _state->lightFilters.begin(); it != _state->lightFilters.end(); ++it) {
        if (it->input.isSameStack(input) && (it->input.getStackHash() == input.getStackHash()) && SceneOps::sameLoadSet(it->loadSet, loadSet)) {
            _state->lightFilters.splice(_state->lightFilters.begin(), _state->lightFilters, it);
            *found = _state->lightFilters.front().found;

            return true;
        }
    }

    return false;
}

void
SceneGraftMemo::rememberLightFilters(const ScenePayload& input,
                                     const SceneLoadSetPtr& loadSet,
                                     std::size_t inputCount,
                                     const FoundLightFilters& found)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::LightFilterSlot slot;

    slot.input = input;
    slot.loadSet = loadSet;
    slot.found = found;
    _state->lightFilters.push_front(slot);
    // A light graft searches each of its inputs, for each evaluation context.
    while (_state->lightFilters.size() > std::max<std::size_t>(inputCount, 1) * kSceneLayerMemoSlots) {
        _state->lightFilters.pop_back();
    }
    ++_state->lightFilterSearchCount;
}

U64
SceneGraftMemo::getLightFilterSearchCount() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->lightFilterSearchCount;
}

SceneGraftMemo::State&
SceneGraftMemo::getState()
{
    return *_state;
}

namespace SceneOps {
bool
isLight(const PXR_NS::UsdPrim& prim)
{
    return prim && prim.HasAPI<PXR_NS::UsdLuxLightAPI>();
}

std::vector<ChoiceOption>
kindChoices()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", EffectInstance::tr("None").toStdString(), ""));
    options.push_back(ChoiceOption("assembly", EffectInstance::tr("Assembly").toStdString(), ""));
    options.push_back(ChoiceOption("group", EffectInstance::tr("Group").toStdString(), ""));
    options.push_back(ChoiceOption("component", EffectInstance::tr("Component").toStdString(), ""));
    options.push_back(ChoiceOption("subcomponent", EffectInstance::tr("Subcomponent").toStdString(), ""));

    return options;
}

PXR_NS::TfToken
kindChoiceToken(int choice)
{
    switch (choice) {
    case eKindChoiceAssembly:
        return PXR_NS::KindTokens->assembly;
    case eKindChoiceGroup:
        return PXR_NS::KindTokens->group;
    case eKindChoiceComponent:
        return PXR_NS::KindTokens->component;
    case eKindChoiceSubcomponent:
        return PXR_NS::KindTokens->subcomponent;
    default:
        return PXR_NS::TfToken();
    }
}

std::vector<ChoiceOption>
parentTypeChoices()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("Xform", "Xform", ""));
    options.push_back(ChoiceOption("Scope", "Scope", ""));
    options.push_back(ChoiceOption("none", EffectInstance::tr("None").toStdString(), EffectInstance::tr("Typeless prims.").toStdString()));

    return options;
}

std::string
parentTypeName(int choice)
{
    switch (choice) {
    case eParentTypeChoiceXform:
        return "Xform";
    case eParentTypeChoiceScope:
        return "Scope";
    default:
        return std::string();
    }
}

bool
authorParents(const PXR_NS::SdfLayerRefPtr& layer,
              const std::vector<AuthoredParent>& parents,
              std::string* error)
{
    for (const AuthoredParent& parent : parents) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, parent.path);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the parent %1.").arg(QString::fromStdString(parent.path.GetString())).toStdString();

            return false;
        }
        spec->SetSpecifier(parent.specifier);
        if (!parent.typeName.empty()) {
            spec->SetTypeName(parent.typeName);
        }
        if (!parent.kind.IsEmpty()) {
            spec->SetKind(parent.kind);
        }
    }

    return true;
}
} // namespace SceneOps

NATRON_NAMESPACE_EXIT

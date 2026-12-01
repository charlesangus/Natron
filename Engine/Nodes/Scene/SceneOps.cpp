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
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "Engine/ContentHasher.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"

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

// One input of a re-parenting node, as last grafted.
struct GraftSlot {
    ScenePayload input;
    // The input's root prim names, in the composed stage's order.
    std::vector<std::string> rootNames;
    // The properties of its link index that its stage composes with targets out of their root.
    std::vector<InputLink> links;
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
    // Null layer for an input without roots.
    SceneLayerEntry graft;
};
} // anonymous namespace

struct SceneGraftMemo::State {
    std::mutex mutex;
    std::string structurePath;
    std::string structureDestinationType;
    std::string structureAncestorType;
    SceneLayerEntry structure;
    SceneLayerMemo overrides;
    // The inputs of the last successful reparentRoots(), in input order.
    std::vector<GraftSlot> slots;
    ScenePayload output;
    U64 graftLayerAuthorCount = 0;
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
        content.appendU64(base.getContentHash());
        content.appendU64(layerHash);
        imp->contentHash = content.finalize();
        // 0 stands for the empty stack.
        if (imp->contentHash == 0) {
            imp->contentHash = 1;
        }

        ContentHasher h;
        h.appendU64(base.getStackHash());
        h.appendU64(layerHash);
        // Each only when set, so a stack without breaks or regions hashes as it would without them.
        if (entry.context) {
            h.appendString("context");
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
        imp->closedStackHash = h.finalize();
        // 0 stands for the empty stack.
        if (imp->closedStackHash == 0) {
            imp->closedStackHash = 1;
        }
        imp->openRegions = openRegions;
        imp->stackHash = foldOpenRegions(imp->closedStackHash, openRegions);

        imp->metadata = readLayerMetadata(layer, base.getMetadata());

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
        if (payload.isEmpty() && openRegions.empty()) {
            return ScenePayload();
        }
        std::shared_ptr<ScenePayloadImpl> imp = payload.isEmpty() ? std::make_shared<ScenePayloadImpl>() : std::make_shared<ScenePayloadImpl>(*payload.getImpl());
        imp->openRegions = openRegions;
        imp->stackHash = foldOpenRegions(imp->closedStackHash, openRegions);

        return ScenePayload(imp);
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

        return withOpenRegions(result, retagAll(openRegionsOf(payload)));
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
        if (!layer->IsAnonymous()) {
            return true;
        }
        // Anonymous layers sublayer each other only as a stack's wrappers do, a few levels deep.
        if (depth > 64) {
            return false;
        }
        for (const std::string& path : layer->GetSubLayerPaths()) {
            if (!PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(path)) {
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
markContext(const ScenePayload& payload)
{
    ScenePayload result;

    for (SceneLayerEntry entry : getLayers(payload)) {
        entry.context = true;
        result = appendRaw(result, entry, std::vector<SceneLayerRegionPtr>());
    }

    return result;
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
    ScenePayload result;

    for (const SceneLayerEntry& entry : getLayers(payload)) {
        if (!entry.context) {
            result = appendRaw(result, entry, std::vector<SceneLayerRegionPtr>());
        }
    }
    if (result.isEmpty()) {
        return result;
    }
    std::shared_ptr<ScenePayloadImpl> imp = std::make_shared<ScenePayloadImpl>(*result.getImpl());
    imp->metadata = payload.getMetadata();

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

    return withOpenRegions(result, openRegionsOf(payload));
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

namespace {
    std::atomic<U64> stageOpenCount(0);
}

PXR_NS::UsdStageRefPtr
openStage(const PXR_NS::SdfLayerRefPtr& root)
{
    if (!root) {
        return PXR_NS::UsdStageRefPtr();
    }
    ++stageOpenCount;

    // The session layer is passed explicitly as null: the Open overload without one creates an
    // anonymous session layer (stage.h). Nothing edits these stages but their owner, through the
    // root layer.
    return PXR_NS::UsdStage::Open(root, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
}

U64
getStageOpenCount()
{
    return stageOpenCount.load();
}

PXR_NS::UsdStageRefPtr
compose(const ScenePayload& payload)
{
    if (!checkUsdRuntime(nullptr)) {
        return PXR_NS::UsdStageRefPtr();
    }

    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-root");

    if (!root) {
        return PXR_NS::UsdStageRefPtr();
    }
    root->SetSubLayerPaths(getSubLayerPaths(payload));
    writeRootMetadata(root, payload.getMetadata(), nullptr);
    PXR_NS::UsdStageRefPtr stage = openStage(root);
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
    SceneProjectionCameras::resolve(stage, resolved, nullptr);
    stage = PXR_NS::UsdStageRefPtr();

    return openStage(resolved);
}

std::vector<PXR_NS::SdfLayerRefPtr>
getFileLayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                    std::vector<std::string>* missingPaths)
{
    std::vector<PXR_NS::SdfLayerRefPtr> closure;

    if (!layer) {
        return closure;
    }

    // GetCompositionAssetDependencies lists one layer's own sublayer, reference and payload asset
    // paths, without recursing (sdf/layer.h), so the walk recurses itself.
    std::set<std::string> visited;
    std::set<std::string> missing;
    std::vector<PXR_NS::SdfLayerRefPtr> pending(1, layer);
    PXR_NS::TfErrorMark mark;
    while (!pending.empty()) {
        const PXR_NS::SdfLayerRefPtr current = pending.back();
        pending.pop_back();
        if (!visited.insert(current->GetIdentifier()).second) {
            continue;
        }
        if (!current->IsAnonymous()) {
            closure.push_back(current);
        }
        for (const std::string& assetPath : current->GetCompositionAssetDependencies()) {
            if (assetPath.empty()) {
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
        const bool reloaded = PXR_NS::SdfLayer::ReloadLayers(fileLayers, false);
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

bool
parsePrimExpression(const std::string& text,
                    PXR_NS::SdfPathExpression* expression,
                    std::string* errorMessage)
{
    *expression = PXR_NS::SdfPathExpression();
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        return true;
    }
    PXR_NS::SdfPathExpression parsed;
    {
        PXR_NS::TfErrorMark mark;
        parsed = PXR_NS::SdfPathExpression(text);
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
    if (parsed.ContainsExpressionReferences()) {
        *errorMessage = "\"" + text + "\" references a collection (%), which a prim selection cannot resolve.";

        return false;
    }
    *expression = parsed;

    return true;
}

bool
selectPrims(const PXR_NS::UsdStageRefPtr& stage,
            const std::string& expression,
            std::vector<PXR_NS::SdfPath>* paths,
            std::string* errorMessage,
            bool traverseInstanceProxies)
{
    paths->clear();
    PXR_NS::SdfPathExpression parsed;
    if (!parsePrimExpression(expression, &parsed, errorMessage)) {
        return false;
    }
    if (!stage || parsed.IsEmpty()) {
        return true;
    }
    const PXR_NS::UsdObjectCollectionExpressionEvaluator evaluator(stage, parsed);
    PXR_NS::UsdObjectCollectionExpressionEvaluator::IncrementalSearcher searcher = evaluator.MakeIncrementalSearcher();
    PXR_NS::UsdPrimRange range = traverseInstanceProxies ? stage->Traverse(PXR_NS::UsdTraverseInstanceProxies()) : stage->Traverse();
    for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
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
    // The defined, non-abstract root prims of input's composed stage, and the properties under
    // them its link index lists whose composed targets leave their root. Pure overs define nothing
    // to graft, and classes stay where the input's inherits expect them.
    bool
    readInput(const ScenePayload& input,
              std::vector<std::string>* names,
              std::vector<InputLink>* links,
              std::string* errorMessage)
    {
        if (input.isEmpty()) {
            return true;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, errorMessage);
        if (!lease.isValid()) {
            return false;
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        for (const PXR_NS::UsdPrim& root : stage->GetPseudoRoot().GetFilteredChildren(PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract)) {
            names->push_back(root.GetName().GetString());
        }

        const std::set<std::string> roots(names->begin(), names->end());
        for (const PXR_NS::SdfPath& property : getLinks(input)) {
            const PXR_NS::SdfPath root = rootPrimOf(property);
            if (root.IsEmpty() || !roots.count(root.GetName())) {
                continue;
            }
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

    bool
    rootHoldsGprim(const ScenePayload& input,
                   const std::string& name,
                   bool* holdsGprim,
                   std::string* errorMessage)
    {
        *holdsGprim = false;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, errorMessage);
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

    // Where path lies once slot's roots are grafted under destination; the empty path when it lies
    // under none of them.
    PXR_NS::SdfPath
    graftedPathOf(const GraftSlot& slot,
                  const PXR_NS::SdfPath& destination,
                  const PXR_NS::SdfPath& path)
    {
        const PXR_NS::SdfPath root = rootPrimOf(path);

        if (root.IsEmpty()) {
            return root;
        }
        for (std::size_t i = 0; i < slot.rootNames.size(); ++i) {
            if (slot.rootNames[i] == root.GetName()) {
                return path.ReplacePrefix(root, graftedRootOf(slot, destination, i));
            }
        }

        return PXR_NS::SdfPath();
    }

    // Copies onto layer the stage metadata input's layers author, each field from the strongest
    // layer authoring it. Fields no layer authors stay unauthored, so a layer stack composing layer
    // falls back for them as it would for input's own layers: an unauthored timeCodesPerSecond
    // takes the composing stack's rate, and an unauthored upAxis does not override a stronger one
    // merged in later.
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

    // Defines destination/<child name> for each of slot's roots, or /<root> for a passed-through
    // one, referencing the root in slot's wrapper. Everything above the children is an "over": the
    // structure layer defines it, and an over sent or withdrawn with this layer changes no prim's
    // definition, so swapping this layer resyncs only the grafted roots.
    PXR_NS::SdfLayerRefPtr
    authorGraftLayer(const GraftSlot& slot,
                     const PXR_NS::SdfPath& destination,
                     const std::string& tag)
    {
        PXR_NS::SdfLayerRefPtr layer = createNodeLayer(tag + "-graft");

        if (!layer) {
            return layer;
        }
        // Graft layers sit in the consumer's stack, which scales each one's time samples by its
        // timeCodesPerSecond against the stage's; carrying the input's keeps the wrapper's samples
        // at the rate they were authored for.
        carryAuthoredMetadata(slot.input, layer);
        const std::string& wrapperIdentifier = slot.wrapper->GetIdentifier();
        for (std::size_t i = 0; i < slot.rootNames.size(); ++i) {
            const PXR_NS::SdfPrimSpecHandle child = PXR_NS::SdfCreatePrimInLayer(layer, graftedRootOf(slot, destination, i));
            if (!child) {
                return PXR_NS::SdfLayerRefPtr();
            }
            child->SetSpecifier(PXR_NS::SdfSpecifierDef);
            child->GetReferenceList().Prepend(PXR_NS::SdfReference(wrapperIdentifier, PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(slot.rootNames[i]))));
        }
        // The reference drops the targets that leave the root; an explicit list here, stronger
        // than the reference, stands in for its whole list.
        for (const InputLink& link : slot.links) {
            const PXR_NS::SdfPath property = graftedPathOf(slot, destination, link.property);
            const PXR_NS::SdfPrimSpecHandle owner = property.IsEmpty() ? PXR_NS::SdfPrimSpecHandle() : PXR_NS::SdfCreatePrimInLayer(layer, property.GetPrimPath());
            if (!owner) {
                return PXR_NS::SdfLayerRefPtr();
            }
            std::vector<PXR_NS::SdfPath> targets;
            for (const PXR_NS::SdfPath& target : link.targets) {
                const PXR_NS::SdfPath grafted = graftedPathOf(slot, destination, target);
                if (!grafted.IsEmpty()) {
                    targets.push_back(grafted);
                }
            }
            if (link.isConnection) {
                if (!PXR_NS::SdfAttributeSpec::New(owner, property.GetName(), link.typeName, link.variability, link.custom)) {
                    return PXR_NS::SdfLayerRefPtr();
                }
                layer->SetField(property, PXR_NS::SdfFieldKeys->ConnectionPaths, PXR_NS::SdfPathListOp::CreateExplicit(targets));
            } else {
                if (!PXR_NS::SdfRelationshipSpec::New(owner, property.GetName(), link.custom)) {
                    return PXR_NS::SdfLayerRefPtr();
                }
                layer->SetField(property, PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfPathListOp::CreateExplicit(targets));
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

    // The first slot not yet consumed that matches, which it marks consumed, so two inputs
    // connected to the same stack each keep a slot of their own.
    const GraftSlot*
    findSlot(const std::vector<GraftSlot>& slots,
             std::vector<bool>* consumed,
             const ScenePayload& input,
             const std::string* destinationPath,
             const std::string* passThroughRoot,
             const std::vector<std::string>* childNames)
    {
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const GraftSlot& slot = slots[i];
            if ((*consumed)[i] || !slot.input.isSameStack(input)) {
                continue;
            }
            if (destinationPath && ((slot.destinationPath != *destinationPath) || !slot.graft.layer)) {
                continue;
            }
            if (passThroughRoot && (slot.passThroughRoot != *passThroughRoot)) {
                continue;
            }
            if (childNames && (slot.childNames != *childNames)) {
                continue;
            }
            (*consumed)[i] = true;

            return &slot;
        }

        return NULL;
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

    // An input seen last time keeps its root names and wrapper: the same stack composes the same.
    std::vector<GraftSlot> slots(args.inputs.size());
    std::vector<bool> readConsumed(state.slots.size(), false);
    for (std::size_t i = 0; i < args.inputs.size(); ++i) {
        GraftSlot& slot = slots[i];
        slot.input = args.inputs[i];
        slot.destinationPath = args.destinationPath;
        slot.passThroughRoot = args.passThroughRoot;
        bool gprimChecked = false;
        if (const GraftSlot* previous = findSlot(state.slots, &readConsumed, slot.input, NULL, NULL, NULL)) {
            slot.rootNames = previous->rootNames;
            slot.links = previous->links;
            slot.wrapper = previous->wrapper;
            if (previous->passThroughRoot == slot.passThroughRoot) {
                slot.passThroughHoldsGprim = previous->passThroughHoldsGprim;
                gprimChecked = true;
            }
        } else if (!readInput(slot.input, &slot.rootNames, &slot.links, errorMessage)) {
            return false;
        }
        if (!gprimChecked && !slot.passThroughRoot.empty() && (std::find(slot.rootNames.begin(), slot.rootNames.end(), slot.passThroughRoot) != slot.rootNames.end()) && !rootHoldsGprim(slot.input, slot.passThroughRoot, &slot.passThroughHoldsGprim, errorMessage)) {
            return false;
        }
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
    std::vector<bool> graftConsumed(state.slots.size(), false);
    for (GraftSlot& slot : slots) {
        if (slot.rootNames.empty()) {
            continue;
        }
        if (const GraftSlot* previous = findSlot(state.slots, &graftConsumed, slot.input, &slot.destinationPath, &slot.passThroughRoot, &slot.childNames)) {
            slot.wrapper = previous->wrapper;
            slot.graft = previous->graft;
            continue;
        }
        if (!slot.wrapper) {
            slot.wrapper = createWrapper(slot.input, args.layerTag);
        }
        PXR_NS::SdfLayerRefPtr layer = slot.wrapper ? authorGraftLayer(slot, destination, args.layerTag) : PXR_NS::SdfLayerRefPtr();
        if (!layer) {
            if (errorMessage) {
                *errorMessage = "Could not author the grafts under " + args.destinationPath + ".";
            }

            return false;
        }
        ++graftLayersAuthored;
        ++s_layersAuthoredOnThread;

        std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
        dependencies->layers.push_back(slot.wrapper);
        dependencies->stacks.push_back(slot.input);

        ContentHasher h;
        h.appendString("graft");
        h.appendU64(slot.input.getStackHash());
        h.appendString(slot.destinationPath);
        h.appendString(slot.passThroughRoot);
        for (std::size_t i = 0; i < slot.rootNames.size(); ++i) {
            h.appendString(slot.rootNames[i]);
            h.appendString(slot.childNames[i]);
        }
        slot.graft.layer = layer;
        slot.graft.hash = h.finalize();
        slot.graft.dependencies = dependencies;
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
    ScenePayload result = appendEntry(ScenePayload(), attributed(structure));
    if (overrides.layer) {
        result = appendEntry(result, attributed(overrides));
    }
    for (const GraftSlot& slot : slots) {
        if (slot.graft.layer) {
            result = appendEntry(result, attributed(slot.graft));
        }
    }
    if (result.isSameStack(state.output)) {
        result = state.output;
    }

    state.structurePath = args.destinationPath;
    state.structureDestinationType = args.destinationType;
    state.structureAncestorType = args.ancestorType;
    state.structure = structure;
    state.slots.swap(slots);
    state.output = result;
    state.graftLayerAuthorCount += graftLayersAuthored;

    if (grafts) {
        grafts->clear();
        for (std::size_t i = 0; i < state.slots.size(); ++i) {
            const GraftSlot& slot = state.slots[i];
            for (std::size_t j = 0; j < slot.rootNames.size(); ++j) {
                SceneRootGraft graft;
                graft.inputIndex = i;
                graft.sourcePath = "/" + slot.rootNames[j];
                graft.graftedPath = graftedRootOf(slot, destination, j).GetString();
                graft.passedThrough = isPassedThrough(slot, j);
                graft.holdsGprim = graft.passedThrough && slot.passThroughHoldsGprim;
                grafts->push_back(graft);
            }
        }
    }
    if (unmappedLinks) {
        unmappedLinks->clear();
        for (std::size_t i = 0; i < state.slots.size(); ++i) {
            const GraftSlot& slot = state.slots[i];
            for (const InputLink& link : slot.links) {
                for (const PXR_NS::SdfPath& target : link.targets) {
                    if (graftedPathOf(slot, destination, target).IsEmpty()) {
                        SceneUnmappedLink unmapped;
                        unmapped.inputIndex = i;
                        unmapped.propertyPath = graftedPathOf(slot, destination, link.property).GetString();
                        unmapped.targetPath = target.GetString();
                        unmappedLinks->push_back(unmapped);
                    }
                }
            }
        }
    }
    *output = result;

    return true;
} // reparentRoots

PXR_NS::SdfLayerRefPtr
createStackLayer(const ScenePayload& input,
                 const std::string& tag)
{
    if (input.isEmpty()) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return createWrapper(input, tag);
}

} // namespace SceneOps

struct SceneLayerMemo::Implementation {
    std::mutex mutex;
    bool valid = false;
    U64 layerHash = 0;
    ScenePayload output;
    U64 authorCount = 0;
    NodeWPtr owner;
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
    if (_imp->valid && (_imp->layerHash == layerHash)) {
        // An upstream re-authored to the same content hashes the same but holds other layers:
        // the memoized layer goes on top of the stack actually handed in. The same layers can
        // also come back with other context flags, which only the stack hash tells apart.
        // Nor do the regions a layer goes into show in what it reads.
        const ScenePayload memoizedBase(_imp->output.getImpl()->base);
        const std::vector<SceneLayerRegionPtr>& openRegions = upstream.getImpl() ? upstream.getImpl()->openRegions : std::vector<SceneLayerRegionPtr>();
        const SceneLayerRegionPtr region = openRegions.empty() ? SceneLayerRegionPtr() : openRegions.back();
        if (!memoizedBase.isSameStack(upstream) || (memoizedBase.getStackHash() != upstream.getStackHash())
            || (_imp->output.getImpl()->top.region != region)) {
            SceneLayerEntry top = _imp->output.getImpl()->top;
            top.region.reset();
            _imp->output = SceneOps::appendEntry(upstream, top);
        }
        *output = _imp->output;

        return true;
    }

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
    bool deferredProjections = false;
    edit.deferredProjections = &deferredProjections;
    std::shared_ptr<const SceneLayerDependencies> dependencies;
    edit.dependencies = &dependencies;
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
    entry.deferredProjections = deferredProjections;
    entry.dependencies = dependencies;
    entry.author = edit.author;
    entry.authorName = edit.authorName;
    if (keyStillValid && !keyStillValid(key)) {
        // The layer is not what key describes, so it must not hash like one authored under it:
        // stack hashes key what downstream caches hold.
        static std::atomic<U64> unmemoized(0);
        ContentHasher u;
        u.appendU64(layerHash);
        u.appendString("unmemoized");
        u.appendU64(++unmemoized);
        entry.hash = u.finalize();
        *output = SceneOps::appendEntry(upstream, entry);
        SceneOps::setLayerOwner(*output, _imp->owner.lock(), true);

        return true;
    }
    _imp->output = SceneOps::appendEntry(upstream, entry);
    _imp->layerHash = layerHash;
    _imp->valid = true;
    *output = _imp->output;
    SceneOps::setLayerOwner(_imp->output, _imp->owner.lock(), true);

    return true;
} // SceneLayerMemo::produce

void
SceneLayerMemo::invalidate()
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    _imp->valid = false;
    _imp->output = ScenePayload();
}

void
SceneLayerMemo::setOwner(const NodePtr& owner)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    _imp->owner = owner;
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
    _state->slots.clear();
    _state->output = ScenePayload();
}

U64
SceneGraftMemo::getGraftLayerAuthorCount() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);

    return _state->graftLayerAuthorCount;
}

SceneGraftMemo::State&
SceneGraftMemo::getState()
{
    return *_state;
}

NATRON_NAMESPACE_EXIT

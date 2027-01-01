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

#include "SceneStage.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include <pxr/base/tf/errorMark.h>
#include <pxr/usd/sdf/layerUtils.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/payload.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointInstancer.h>

#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
sameConfig(const SceneLoadSetPtr& a,
           const SceneLoadSetPtr& b)
{
    return (a == b) || (a && b && (*a == *b));
}

// rules, a set makeLoadSet() made, with masks; rules itself when there are none, so a stage with
// no masks still reports a set and not everything's null. A null rules loads every payload, and
// with masks it is still masked.
SceneLoadSetPtr
withStageMasks(const SceneLoadSetPtr& rules,
               const SceneLoadSet::Masks& masks)
{
    if (masks.isEmpty()) {
        return rules;
    }

    return SceneLoadSet::withMasks(rules, masks);
}

PXR_NS::SdfPayloadVector
getAuthoredPayloads(const PXR_NS::SdfPrimSpecHandle& spec)
{
    return spec->GetFieldAs<PXR_NS::SdfPayloadListOp>(PXR_NS::SdfFieldKeys->Payload).GetAppliedItems();
}

// Opens asset and the sublayers and references it needs to compose, holding each in held. A nested
// payload stays closed unless nested is set: its prim comes up unloaded unless it is asked for.
// Returns the error opening asset itself gave; one of its dependencies failing is the stage's to
// report when it composes. outcomes keeps each asset's result, so that assets are read once a batch.
// An asset that is, or needs, a closed scene's stale layer goes in deferred, and that layer in
// retired rather than held.
std::string
openPayloadClosure(const std::string& asset,
                   bool nested,
                   std::map<std::string, std::string>* outcomes,
                   std::vector<PXR_NS::SdfLayerRefPtr>* held,
                   std::set<std::string>* deferred,
                   std::vector<PXR_NS::SdfLayerRefPtr>* retired,
                   const std::function<bool()>& abandoned)
{
    const std::map<std::string, std::string>::const_iterator known = outcomes->find(asset);
    if (known != outcomes->end()) {
        return known->second;
    }
    if (abandoned && abandoned()) {
        return std::string();
    }
    PXR_NS::TfErrorMark mark;
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(asset);
    if (!layer) {
        std::string error;
        for (PXR_NS::TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
            error += (error.empty() ? "" : "; ") + it->GetCommentary();
        }
        mark.Clear();
        if (error.empty()) {
            error = "Could not open " + asset + ".";
        }
        (*outcomes)[asset] = error;

        return error;
    }
    (*outcomes)[asset] = std::string();
    if (SceneOps::isStalePendingLayer(layer)) {
        deferred->insert(asset);
        retired->push_back(layer);
        mark.Clear();

        return std::string();
    }
    held->push_back(layer);

    const std::set<std::string> closedPayloads = nested ? std::set<std::string>() : SceneOps::getAuthoredPayloadAssets(layer);
    for (const std::string& dependency : layer->GetCompositionAssetDependencies()) {
        if (!dependency.empty() && !closedPayloads.count(dependency)) {
            const std::string dependencyAsset = PXR_NS::SdfComputeAssetPathRelativeToLayer(layer, dependency);
            openPayloadClosure(dependencyAsset, nested, outcomes, held, deferred, retired, abandoned);
            if (deferred->count(dependencyAsset) != 0) {
                deferred->insert(asset);
            }
        }
    }
    mark.Clear();

    return std::string();
}

using PathAssets = std::map<PXR_NS::SdfPath, std::vector<std::string>>;

// The files of a load batch and what opening them gave. Touches no stage, so that a thread the
// stage's owner stopped waiting for can finish with it.
struct OpenedBatch {
    PathAssets ownLoads;
    PathAssets descendantLoads;
    std::map<std::string, std::string> outcomes;
    std::vector<PXR_NS::SdfLayerRefPtr> held;
    std::map<PXR_NS::SdfPath, std::string> failures;
    PXR_NS::SdfPathSet ownPaths;
    PXR_NS::SdfPathSet descendantPaths;
    std::set<std::string> deferredAssets;
    std::vector<PXR_NS::SdfLayerRefPtr> retired;
    std::vector<std::pair<std::string, PXR_NS::SdfLayerHandle>> stale;
    // The loads that would compose a closed scene's stale layer, neither committed nor failed.
    PXR_NS::SdfPathSet deferredPaths;

    void open(const std::function<bool()>& abandoned)
    {
        // Descendant loads first: an asset is read once a batch, and they open its nested payloads.
        openAll(descendantLoads, true, &descendantPaths, abandoned);
        openAll(ownLoads, false, &ownPaths, abandoned);
        if (!retired.empty()) {
            for (const PXR_NS::SdfLayerRefPtr& layer : retired) {
                stale.push_back(std::make_pair(layer->GetRealPath(), PXR_NS::SdfLayerHandle(layer)));
            }
            // Ours may be the last reference, and destroying a layer takes as long as reading it.
            SceneTeardown::release(std::move(retired));
            retired.clear();
        }
    }

private:
    void openAll(const PathAssets& loads,
                 bool nested,
                 PXR_NS::SdfPathSet* paths,
                 const std::function<bool()>& abandoned)
    {
        for (const std::pair<const PXR_NS::SdfPath, std::vector<std::string>>& load : loads) {
            if (abandoned && abandoned()) {
                return;
            }
            std::string error;
            bool deferred = false;
            for (const std::string& asset : load.second) {
                const std::string assetError = openPayloadClosure(asset, nested, &outcomes, &held, &deferredAssets, &retired, abandoned);
                if (!assetError.empty()) {
                    error += (error.empty() ? "" : "; ") + assetError;
                }
                deferred = deferred || (deferredAssets.count(asset) != 0);
            }
            if (deferred) {
                deferredPaths.insert(load.first);
            } else if (error.empty()) {
                paths->insert(load.first);
            } else {
                failures[load.first] = error;
            }
        }
    }
};

struct OpeningBatch {
    OpenedBatch batch;
    std::mutex mutex;
    std::condition_variable doneChanged;
    bool done = false;
    std::atomic<bool> abandoned { false };
};

// The threads opening load batches. Joined at exit, so that one whose caller stopped waiting does
// not read a file into a registry that static destruction is taking down.
class OpenThreads {
public:
    static OpenThreads& instance()
    {
        static OpenThreads threads;

        return threads;
    }

    void start(const std::function<void()>& job)
    {
        std::lock_guard<std::mutex> lock(_mutex);

        for (std::list<Entry>::iterator it = _threads.begin(); it != _threads.end();) {
            if (it->done->load()) {
                it->thread.join();
                it = _threads.erase(it);
            } else {
                ++it;
            }
        }
        const std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
        Entry entry;
        entry.done = done;
        entry.thread = std::thread([job, done]() {
            job();
            *done = true;
        });
        _threads.push_back(std::move(entry));
    }

    ~OpenThreads()
    {
        for (Entry& entry : _threads) {
            entry.thread.join();
        }
    }

private:
    struct Entry {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    std::mutex _mutex;
    std::list<Entry> _threads;
};

const std::chrono::milliseconds kCancelPollInterval(10);
const std::size_t kCancelPollPrims = 1024;

// The payload assets of prim, whichever layer of its composition authors them, anchored to it.
std::vector<std::string>
getPayloadAssets(const PXR_NS::UsdPrim& prim)
{
    std::vector<std::string> assets;

    for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        for (const PXR_NS::SdfPayload& payload : getAuthoredPayloads(spec)) {
            // An internal payload has no asset: it is in a layer the stage already holds.
            if (!payload.GetAssetPath().empty()) {
                assets.push_back(PXR_NS::SdfComputeAssetPathRelativeToLayer(spec->GetLayer(), payload.GetAssetPath()));
            }
        }
    }

    return assets;
}
// Deep enough for any real nesting of instances, short of a prototype that instances itself.
constexpr int kMaxFaceCountNesting = 16;
constexpr std::size_t kFaceCountPollPrims = 4096;

U64
facesUnder(const PXR_NS::UsdPrim& root,
           std::map<PXR_NS::SdfPath, U64>* prototypes,
           const std::function<bool()>& cancelled,
           int nesting);

U64
prototypeFaces(const PXR_NS::UsdPrim& prototype,
               std::map<PXR_NS::SdfPath, U64>* prototypes,
               const std::function<bool()>& cancelled,
               int nesting)
{
    if (!prototype || (nesting >= kMaxFaceCountNesting)) {
        return 0;
    }
    const std::map<PXR_NS::SdfPath, U64>::const_iterator found = prototypes->find(prototype.GetPath());
    if (found != prototypes->end()) {
        return found->second;
    }
    const U64 faces = facesUnder(prototype, prototypes, cancelled, nesting + 1);
    if (!(cancelled && cancelled())) {
        (*prototypes)[prototype.GetPath()] = faces;
    }

    return faces;
}

U64
facesUnder(const PXR_NS::UsdPrim& root,
           std::map<PXR_NS::SdfPath, U64>* prototypes,
           const std::function<bool()>& cancelled,
           int nesting)
{
    U64 faces = 0;
    std::size_t visited = 0;
    const PXR_NS::UsdPrimRange range(root, PXR_NS::UsdPrimDefaultPredicate);

    for (PXR_NS::UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
        if (((++visited % kFaceCountPollPrims) == 0) && cancelled && cancelled()) {
            return faces;
        }
        const PXR_NS::UsdPrim& prim = *it;
        if (prim.IsInstance()) {
            faces += prototypeFaces(prim.GetPrototype(), prototypes, cancelled, nesting);
            continue;
        }
        if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
            faces += PXR_NS::UsdGeomMesh(prim).GetFaceCount();
            continue;
        }
        if (!prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
            continue;
        }
        const PXR_NS::UsdGeomPointInstancer instancer(prim);
        PXR_NS::VtIntArray indices;
        PXR_NS::SdfPathVector targets;
        instancer.GetProtoIndicesAttr().Get(&indices);
        instancer.GetPrototypesRel().GetForwardedTargets(&targets);
        std::vector<U64> instances(targets.size(), 0);
        for (const int index : indices) {
            if ((index >= 0) && (std::size_t(index) < instances.size())) {
                ++instances[index];
            }
        }
        for (std::size_t k = 0; k < targets.size(); ++k) {
            if (instances[k] != 0) {
                faces += instances[k] * prototypeFaces(prim.GetStage()->GetPrimAtPath(targets[k]), prototypes, cancelled, nesting);
            }
        }
        // Its prototypes draw only as its instances.
        it.PruneChildren();
    }

    return faces;
}

// What loading an instance with its descendants brings in.
struct PrototypePayloads {
    std::size_t payloads = 0;
    std::vector<std::string> assets;
};

/*
 * Instances sharing a prototype share the load state of every payload below them, so one walk of
 * the prototype answers for all of them. Cancelled, it returns null and caches nothing.
 */
const PrototypePayloads*
getPrototypePayloads(const PXR_NS::UsdPrim& prototype,
                     std::map<PXR_NS::SdfPath, PrototypePayloads>* prototypes,
                     const std::function<bool()>& poll,
                     int nesting)
{
    static const PrototypePayloads none;

    if (!prototype || (nesting >= kMaxFaceCountNesting)) {
        return &none;
    }
    const std::map<PXR_NS::SdfPath, PrototypePayloads>::const_iterator found = prototypes->find(prototype.GetPath());
    if (found != prototypes->end()) {
        return &found->second;
    }
    PrototypePayloads below;
    std::set<std::string> assets;
    const PXR_NS::UsdPrimRange range(prototype, PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract);
    for (PXR_NS::UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
        if (poll()) {
            return nullptr;
        }
        if (isUnloadedPayload(*it)) {
            ++below.payloads;
            const std::vector<std::string> own = getPayloadAssets(*it);
            assets.insert(own.begin(), own.end());
            // Its children do not compose until it is loaded.
            it.PruneChildren();
        } else if (it->IsInstance()) {
            const PrototypePayloads* nested = getPrototypePayloads(it->GetPrototype(), prototypes, poll, nesting + 1);
            if (!nested) {
                return nullptr;
            }
            below.payloads += nested->payloads;
            assets.insert(nested->assets.begin(), nested->assets.end());
            it.PruneChildren();
        }
    }
    below.assets.assign(assets.begin(), assets.end());

    PrototypePayloads& cached = (*prototypes)[prototype.GetPath()];
    cached = std::move(below);

    return &cached;
}

void
appendPrimPaths(const PXR_NS::SdfPrimSpecHandle& parent,
                std::vector<PXR_NS::SdfPath>* paths)
{
    for (const PXR_NS::SdfPrimSpecHandle& child : parent->GetNameChildren()) {
        paths->push_back(child->GetPath());
        appendPrimPaths(child, paths);
    }
}

// Whether the two layers author prim specs at the same paths, in the same order.
bool
samePrimSpecs(const PXR_NS::SdfLayerHandle& a,
              const PXR_NS::SdfLayerHandle& b)
{
    std::vector<PXR_NS::SdfPath> inA;
    std::vector<PXR_NS::SdfPath> inB;
    appendPrimPaths(a->GetPseudoRoot(), &inA);
    appendPrimPaths(b->GetPseudoRoot(), &inB);

    return inA == inB;
}
} // anonymous namespace

// What the callback SceneTeardown runs once idle shares with the stage.
struct SceneStage::DeferredLoadsWake {
    std::mutex mutex;
    std::function<void()> wake;
    // The stale layers' files, whose stamps are dropped once nothing holds the layer, so that the
    // file as read again is not taken for stale.
    std::vector<std::pair<std::string, PXR_NS::SdfLayerHandle>> stale;
    // Whether a callback is registered, and whether one has run since the loads were put off.
    std::atomic<bool> waiting { false };
    std::atomic<bool> ready { false };
};

namespace {

// One listener for every stage, never destroyed: TfNotice::Revoke() does not wait for a delivery
// already running on the writing thread, so a per-stage listener could be freed under it. A late
// delivery finds its stage gone from the map and counts nothing.
class OutsideEditsListener
    : public PXR_NS::TfWeakBase {
public:
    static OutsideEditsListener& instance()
    {
        static OutsideEditsListener* listener = new OutsideEditsListener();

        return *listener;
    }

    PXR_NS::TfNotice::Key add(const PXR_NS::UsdStageRefPtr& stage,
                              const std::shared_ptr<std::atomic<U64>>& count)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _counts[get_pointer(stage)] = count;
        }

        return PXR_NS::TfNotice::Register(PXR_NS::TfCreateWeakPtr(this), &OutsideEditsListener::changed, PXR_NS::UsdStageWeakPtr(stage));
    }

    void remove(const PXR_NS::UsdStage* stage,
                PXR_NS::TfNotice::Key& key)
    {
        PXR_NS::TfNotice::Revoke(key);
        std::lock_guard<std::mutex> lock(_mutex);
        _counts.erase(stage);
    }

private:
    void changed(const PXR_NS::UsdNotice::ObjectsChanged& notice)
    {
        if (!SceneWriteBarrier::isWritingOnThisThread()) {
            return;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _counts.find(get_pointer(notice.GetStage()));
        if (found != _counts.end()) {
            ++*found->second;
        }
    }

    std::mutex _mutex;
    std::map<const PXR_NS::UsdStage*, std::shared_ptr<std::atomic<U64>>> _counts;
};

} // namespace

// Counts the changes of the stage a SceneWriteBarrier write makes, on the writing thread: those
// are edits of shared layers, which the owner's own syncs and loads never are.
class SceneStage::OutsideEdits {
public:
    explicit OutsideEdits(const PXR_NS::UsdStageRefPtr& stage)
        : _stage(get_pointer(stage))
        , _count(std::make_shared<std::atomic<U64>>(0))
    {
        _key = OutsideEditsListener::instance().add(stage, _count);
    }

    ~OutsideEdits()
    {
        OutsideEditsListener::instance().remove(_stage, _key);
    }

    OutsideEdits(const OutsideEdits&) = delete;
    OutsideEdits& operator=(const OutsideEdits&) = delete;

    U64 getCount() const
    {
        return _count->load();
    }

private:
    const PXR_NS::UsdStage* _stage;
    std::shared_ptr<std::atomic<U64>> _count;
    PXR_NS::TfNotice::Key _key;
};

SceneStage::SceneStage(PXR_NS::UsdStage::InitialLoadSet load)
    : _loadSetDriven(load == PXR_NS::UsdStage::LoadAll)
    , _deferredWake(std::make_shared<DeferredLoadsWake>())
{
    if (!SceneOps::checkUsdRuntime(nullptr)) {
        return;
    }
    _root = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-root");
    _projections = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-projections");
    if (!_root || !_projections) {
        return;
    }
    _root->SetSubLayerPaths(std::vector<std::string>(1, _projections->GetIdentifier()));
    // The root carries every metadata field from the start, so later syncs only rewrite the
    // fields that change.
    SceneOps::writeRootMetadata(_root, _metadata, nullptr);
    _stage = SceneOps::openStage(_root, load);
    if (_stage) {
        _outsideEdits.reset(new OutsideEdits(_stage));
    }
}

SceneStage::~SceneStage()
{
}

bool
SceneStage::isValid() const
{
    return bool(_stage);
}

const PXR_NS::UsdStageRefPtr&
SceneStage::getStage() const
{
    return _stage;
}

const ScenePayload&
SceneStage::getPayload() const
{
    return _payload;
}

bool
SceneStage::needsProjectionSync() const
{
    if (!_pendingLensMaps.empty()) {
        return true;
    }

    return (_forgottenLensFailures != SceneLensMapBake::getForgottenFailures())
        && std::any_of(_unresolvedProjections.begin(), _unresolvedProjections.end(), [](const SceneProjectionCameras::Unresolved& projection) { return !projection.lensError.empty(); });
}

bool
SceneStage::isSyncedTo(const ScenePayload& payload) const
{
    return _stage && !needsProjectionSync() && (payload.getMetadata() == _metadata)
        && (SceneOps::getExpressionVariables(SceneOps::getExplicitMetadata(payload)) == _expressionVariables)
        && (SceneOps::getSubLayerPaths(payload) == _subLayerPaths) && sameConfig(SceneOps::getStageConfig(payload), _config);
}

bool
SceneStage::sync(const ScenePayload& payload,
                 const std::function<bool()>& stop,
                 bool* stopped)
{
    if (stopped) {
        *stopped = false;
    }
    const utilityProfile::Scope timed(utilityProfile::Stage::SceneStageSync);
    if (!_stage) {
        return false;
    }

    std::vector<std::string> subLayerPaths = SceneOps::getSubLayerPaths(payload);
    const bool stackChanged = (subLayerPaths != _subLayerPaths);
    const SceneMetadata& metadata = payload.getMetadata();
    const bool metadataChanged = (metadata != _metadata);
    const PXR_NS::VtDictionary expressionVariables = SceneOps::getExpressionVariables(SceneOps::getExplicitMetadata(payload));
    const bool variablesChanged = (expressionVariables != _expressionVariables);
    const SceneLoadSetPtr config = SceneOps::getStageConfig(payload);
    const bool configChanged = !sameConfig(config, _config);

    if (!stackChanged && !metadataChanged && !variablesChanged) {
        // Same layers, possibly through another payload object: keep the new one, which holds
        // the same layers.
        _payload = payload;
        const bool projectionsStale = needsProjectionSync();
        if (!configChanged && !projectionsStale) {
            return false;
        }
        bool edited = false;
        if (configChanged) {
            _config = config;
            applyConfig();
            edited = true;
        }
        if (projectionsStale) {
            const U64 digest = _projectionsDigest;
            syncProjections();
            edited = edited || (_projectionsDigest != digest);
        }
        if (!edited) {
            return false;
        }
        ++_editCount;

        return true;
    }

    std::vector<std::string> composedSubLayerPaths;
    std::vector<LineageLayer> lineageLayers;
    // Each lineage layer to fill, by its index in lineageLayers, and the layer to fill it from.
    std::vector<std::pair<std::size_t, PXR_NS::SdfLayerRefPtr>> transfers;
    if (stackChanged) {
        // A lineage's new layer swapped in as a sublayer resyncs every property it authors
        // (UsdNotice::ObjectsChanged resynced paths), and Pcp rebuilds the root's layer stack.
        // TransferContent into the layer already composed diffs the two layers' data instead:
        // only the fields whose values changed are noticed, as changed info, and identical
        // content sends no notice at all.
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
        composedSubLayerPaths.reserve(layers.size());
        lineageLayers.reserve(_lineageLayers.size());
        for (std::vector<SceneLayerEntry>::const_reverse_iterator it = layers.rbegin(); it != layers.rend(); ++it) {
            const U64 lineage = it->lineage;
            const auto sameLineage = [lineage](const LineageLayer& other) {
                return other.lineage == lineage;
            };
            if (!lineage || !it->layer || (std::find_if(lineageLayers.begin(), lineageLayers.end(), sameLineage) != lineageLayers.end())) {
                composedSubLayerPaths.push_back(it->layer ? it->layer->GetIdentifier() : std::string());
                continue;
            }
            std::vector<LineageLayer>::const_iterator kept = std::find_if(_lineageLayers.begin(), _lineageLayers.end(), sameLineage);
            // A transfer that adds or removes prims reaches Hydra as resyncs of those prims alone,
            // and a prim that represents its descendants, such as a material, is then only dirtied:
            // a Cycles material dirtied that way after its shaders change kept rendering the
            // MaterialX fallback until it was resynced. A new layer resyncs everything it authors,
            // as a layer outside a lineage does; value edits still go through the transfer.
            if ((kept != _lineageLayers.end()) && (kept->source != it->layer) && !samePrimSpecs(kept->layer, it->layer)) {
                kept = _lineageLayers.end();
            }
            LineageLayer composed;
            if (kept != _lineageLayers.end()) {
                composed = *kept;
            } else {
                composed.lineage = lineage;
                composed.layer = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-lineage");
                if (!composed.layer) {
                    composedSubLayerPaths.push_back(it->layer->GetIdentifier());
                    continue;
                }
            }
            composedSubLayerPaths.push_back(composed.layer->GetIdentifier());
            if (composed.source != it->layer) {
                transfers.push_back(std::make_pair(lineageLayers.size(), it->layer));
            }
            lineageLayers.push_back(composed);
        }
    }

    // Not inside the change block: stopping partway through the transfers would leave lineage
    // layers shared with other stages half-filled.
    if (stop && stop()) {
        if (stopped) {
            *stopped = true;
        }

        return false;
    }

    {
        // One change block: the stage recomposes once, after every edit, and its notices name
        // only the paths whose opinions changed. SetSubLayerPaths replaces the list; USD diffs
        // the old and new layer stacks itself when it processes the change.
        PXR_NS::SdfChangeBlock block;
        for (const std::pair<std::size_t, PXR_NS::SdfLayerRefPtr>& transfer : transfers) {
            LineageLayer& composed = lineageLayers[transfer.first];
            composed.layer->TransferContent(transfer.second);
            composed.source = transfer.second;
            SceneOps::setLayerOwner(composed.layer, SceneOps::getLayerOwner(transfer.second));
        }
        if (stackChanged && (composedSubLayerPaths != _composedSubLayerPaths)) {
            _root->SetSubLayerPaths(getRootSubLayers(composedSubLayerPaths));
        }
        if (metadataChanged) {
            SceneOps::writeRootMetadata(_root, metadata, &_metadata);
        }
        if (variablesChanged) {
            SceneOps::writeRootExpressionVariables(_root, expressionVariables);
        }
    }
    if (stackChanged) {
        _composedSubLayerPaths.swap(composedSubLayerPaths);
        _lineageLayers.swap(lineageLayers);
    }

    // The old payload goes only now: the stage has let go of layers no longer sublayered.
    _payload = payload;
    _subLayerPaths.swap(subLayerPaths);
    _metadata = metadata;
    _expressionVariables = expressionVariables;
    syncProjections();
    if (configChanged) {
        _config = config;
        applyConfig();
    }
    refreshFallbacks(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath::AbsoluteRootPath()));
    ++_editCount;
    {
        // Held loads of prims the new stack no longer composes would keep loading reported stopped.
        std::lock_guard<std::mutex> lock(_loadMutex);
        for (std::map<PXR_NS::SdfPath, PendingLoadEnum>::iterator it = _heldLoads.begin(); it != _heldLoads.end();) {
            if (_stage->GetPrimAtPath(it->first)) {
                ++it;
            } else {
                _heldExclusions.erase(it->first);
                _loadOrigins.erase(it->first);
                it = _heldLoads.erase(it);
            }
        }
        for (std::map<PXR_NS::SdfPath, KindRequest>::iterator it = _heldKindRequests.begin(); it != _heldKindRequests.end();) {
            it = _stage->GetPrimAtPath(it->first) ? std::next(it) : _heldKindRequests.erase(it);
        }
    }

    return true;
}

void
SceneStage::syncProjections()
{
    _unresolvedProjections.clear();
    _projectionLensMaps.clear();
    _pendingLensMaps.clear();
    _forgottenLensFailures = SceneLensMapBake::getForgottenFailures();
    const bool deferred = SceneOps::hasDeferredProjections(_payload);
    if (!deferred && (_projectionsDigest == 0)) {
        return;
    }
    // Resolved apart and swapped in whole: the stage hears of one change, and of none when the
    // digest of what would be authored is the one it has.
    PXR_NS::SdfLayerRefPtr resolved = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-projections");
    if (!resolved) {
        return;
    }
    const U64 digest = deferred ? SceneProjectionCameras::resolve(_stage, resolved, &_unresolvedProjections, &_projectionLensMaps, _projectionsDigest, SceneOps::getLiveTextures(_payload), &_pendingLensMaps) : 0;
    if (digest == _projectionsDigest) {
        return;
    }
    _projections->TransferContent(resolved);
    _projectionsDigest = digest;
}

const std::vector<SceneProjectionCameras::Unresolved>&
SceneStage::getUnresolvedProjections() const
{
    return _unresolvedProjections;
}

const LiveTextureSourceList&
SceneStage::getProjectionLensMaps() const
{
    return _projectionLensMaps;
}

const std::vector<SceneLensMaps::Request>&
SceneStage::getPendingLensMaps() const
{
    return _pendingLensMaps;
}

std::size_t
SceneStage::getCommonBaseLength(const ScenePayload& payload) const
{
    const std::vector<SceneLayerEntry> applied = SceneOps::getLayers(_payload);
    const std::vector<SceneLayerEntry> wanted = SceneOps::getLayers(payload);
    std::size_t n = 0;

    while ((n < applied.size()) && (n < wanted.size()) && (applied[n].layer == wanted[n].layer)) {
        ++n;
    }

    return n;
}

U64
SceneStage::getEditCount() const
{
    return _editCount + (_outsideEdits ? _outsideEdits->getCount() : 0);
}

void
SceneStage::noteLayerEdit()
{
    ++_editCount;
}

bool
SceneStage::setPreviewTransforms(const std::vector<std::pair<std::string, PXR_NS::GfMatrix4d>>& deltas,
                                 double timeCode)
{
    if (!_stage) {
        return false;
    }
    std::vector<std::string> requested;
    requested.reserve(deltas.size());
    for (const std::pair<std::string, PXR_NS::GfMatrix4d>& delta : deltas) {
        requested.push_back(delta.first);
    }
    const bool samePrims = !_preview.empty() && (requested == _previewRequested);
    if (!samePrims) {
        clearPreviewTransforms();

        // Read everything before the first write, so the stage is not recomposed in between.
        static const PXR_NS::TfToken kOpName("xformOp:transform:natronPreview");
        std::vector<PreviewPrim> prims;
        std::vector<PXR_NS::VtTokenArray> orders;
        PXR_NS::UsdGeomXformCache xforms((PXR_NS::UsdTimeCode(timeCode)));
        for (const std::pair<std::string, PXR_NS::GfMatrix4d>& delta : deltas) {
            if (!PXR_NS::SdfPath::IsValidPathString(delta.first)) {
                continue;
            }
            const PXR_NS::SdfPath path(delta.first);
            if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
                continue;
            }
            const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(path);
            const PXR_NS::UsdGeomXformable xformable(prim);
            if (!xformable || prim.IsInstanceProxy() || prim.IsInPrototype()) {
                continue;
            }
            PXR_NS::VtTokenArray baseOrder;
            xformable.GetXformOpOrderAttr().Get(&baseOrder);
            PreviewPrim preview;
            preview.path = path;
            preview.resetsXformStack = !baseOrder.empty() && (baseOrder[0] == PXR_NS::UsdGeomXformOpTypes->resetXformStack);
            preview.parentToWorld = xforms.GetParentToWorldTransform(prim);
            preview.worldToParent = preview.parentToWorld.GetInverse();
            PXR_NS::VtTokenArray order;
            if (preview.resetsXformStack) {
                order.push_back(PXR_NS::UsdGeomXformOpTypes->resetXformStack);
            }
            order.push_back(kOpName);
            for (std::size_t i = preview.resetsXformStack ? 1 : 0; i < baseOrder.size(); ++i) {
                order.push_back(baseOrder[i]);
            }
            prims.push_back(preview);
            orders.push_back(order);
        }
        if (prims.empty()) {
            return false;
        }
        _previewRequested = requested;
        PXR_NS::SdfChangeBlock block;
        for (std::size_t i = 0; i < prims.size(); ++i) {
            const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(_root, prims[i].path);
            if (!spec) {
                continue;
            }
            PXR_NS::SdfAttributeSpecHandle orderSpec = PXR_NS::SdfAttributeSpec::New(spec, PXR_NS::UsdGeomTokens->xformOpOrder.GetString(), PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform);
            prims[i].op = PXR_NS::SdfAttributeSpec::New(spec, kOpName.GetString(), PXR_NS::SdfValueTypeNames->Matrix4d);
            if (!orderSpec || !prims[i].op) {
                continue;
            }
            orderSpec->SetDefaultValue(PXR_NS::VtValue(orders[i]));
            _preview.push_back(prims[i]);
        }
    }

    ++_previewGeneration;
    _previewDeltas = deltas;
    _previewTimeCode = timeCode;
    PXR_NS::SdfChangeBlock block;
    for (PreviewPrim& preview : _preview) {
        for (const std::pair<std::string, PXR_NS::GfMatrix4d>& delta : deltas) {
            if (delta.first != preview.path.GetString()) {
                continue;
            }
            // The op goes outside the prim's own ops: W * delta = local * op * parentToWorld.
            const PXR_NS::GfMatrix4d op = preview.resetsXformStack ? delta.second : preview.parentToWorld * delta.second * preview.worldToParent;
            if (preview.op) {
                preview.op->SetDefaultValue(PXR_NS::VtValue(op));
            }
            break;
        }
    }

    return !_preview.empty();
} // SceneStage::setPreviewTransforms

void
SceneStage::clearPreviewTransforms()
{
    _previewRequested.clear();
    _previewDeltas.clear();
    _previewTimeCode = 0.;
    if (_preview.empty() || !_root) {
        _preview.clear();

        return;
    }
    _preview.clear();
    ++_previewGeneration;
    _root->SetRootPrims(PXR_NS::SdfPrimSpecHandleVector());
}

bool
SceneStage::hasPreviewTransforms() const
{
    return !_preview.empty();
}

U64
SceneStage::getPreviewGeneration() const
{
    return _previewGeneration;
}

void
SceneStage::requestLoad(const PXR_NS::SdfPathVector& paths,
                        bool withDescendants,
                        const PXR_NS::SdfPathVector& excluded)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    for (const PXR_NS::SdfPath& path : paths) {
        if (path.IsAbsoluteRootOrPrimPath()) {
            bool again = false;
            for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& held : _heldLoads) {
                const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator origin = _loadOrigins.find(held.first);
                if ((held.first.HasPrefix(path)) || ((origin != _loadOrigins.end()) && origin->second.HasPrefix(path))) {
                    again = true;
                    break;
                }
            }
            if (again) {
                _overriddenLoads.insert(path);
            } else {
                _overriddenLoads.erase(path);
            }
            _deferredLoads.erase(path);
            _deferredExclusions.erase(path);
            _loadOrigins.erase(path);
            _heldLoads.erase(path);
            _heldExclusions.erase(path);
            _pendingLoads[path] = withDescendants ? ePendingLoadWithDescendants : ePendingLoadOwn;
            if (withDescendants && !excluded.empty()) {
                _pendingExclusions[path] = PXR_NS::SdfPathSet(excluded.begin(), excluded.end());
            } else {
                _pendingExclusions.erase(path);
            }
            _loadFailures.erase(path);
        }
    }
    // The admission decides again with what the request changes.
    releaseHeldLoadsLocked();
}

void
SceneStage::requestUnload(const PXR_NS::SdfPathVector& paths)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    for (const PXR_NS::SdfPath& path : paths) {
        if (path.IsAbsoluteRootOrPrimPath()) {
            _deferredLoads.erase(path);
            _deferredExclusions.erase(path);
            _loadOrigins.erase(path);
            _heldLoads.erase(path);
            _heldExclusions.erase(path);
            _overriddenLoads.erase(path);
            _pendingLoads[path] = ePendingUnload;
            _pendingExclusions.erase(path);
            _loadFailures.erase(path);
        }
    }
}

void
SceneStage::requestLoadToKind(const PXR_NS::SdfPathVector& roots,
                              const PXR_NS::TfToken& kind)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    for (const PXR_NS::SdfPath& root : roots) {
        if (root.IsAbsoluteRootOrPrimPath() && !kind.IsEmpty()) {
            KindRequest& request = _kindRequests[root];
            request = KindRequest();
            request.kind = kind;
            request.overridden = (_heldKindRequests.erase(root) != 0);
        }
    }
    // The admission decides again with what the request changes.
    releaseHeldLoadsLocked();
}

void
SceneStage::requestUnloadBelowKind(const PXR_NS::SdfPathVector& roots,
                                   const PXR_NS::TfToken& kind)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    for (const PXR_NS::SdfPath& root : roots) {
        if (root.IsAbsoluteRootOrPrimPath() && !kind.IsEmpty()) {
            KindRequest& request = _kindRequests[root];
            request = KindRequest();
            request.kind = kind;
            request.unload = true;
            _heldKindRequests.erase(root);
        }
    }
}

void
SceneStage::cancelPendingLoads()
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    _pendingLoads.clear();
    _pendingExclusions.clear();
    _kindRequests.clear();
    _heldKindRequests.clear();
    _deferredLoads.clear();
    _deferredExclusions.clear();
    _loadOrigins.clear();
    _heldLoads.clear();
    _heldExclusions.clear();
    _overriddenLoads.clear();
    if (_servicingLoads) {
        _allCancelledWhileServicing = true;
    }
}

void
SceneStage::cancelPendingLoads(const PXR_NS::SdfPathVector& paths)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    for (const PXR_NS::SdfPath& path : paths) {
        const std::map<PXR_NS::SdfPath, PendingLoadEnum>::iterator found = _pendingLoads.find(path);
        if ((found != _pendingLoads.end()) && (found->second != ePendingUnload)) {
            _pendingLoads.erase(found);
            _pendingExclusions.erase(path);
        }
        _deferredLoads.erase(path);
        _deferredExclusions.erase(path);
        _overriddenLoads.erase(path);
        const std::map<PXR_NS::SdfPath, KindRequest>::iterator kindFound = _kindRequests.find(path);
        if ((kindFound != _kindRequests.end()) && !kindFound->second.unload) {
            _kindRequests.erase(kindFound);
        }
        _heldKindRequests.erase(path);
        if (_servicingLoads) {
            _cancelledWhileServicing.insert(path);
        }
    }
    const PXR_NS::SdfPathSet cancelled(paths.begin(), paths.end());
    for (std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::iterator it = _loadOrigins.begin(); it != _loadOrigins.end();) {
        if (cancelled.count(it->second) == 0) {
            ++it;
            continue;
        }
        _pendingLoads.erase(it->first);
        _pendingExclusions.erase(it->first);
        _heldLoads.erase(it->first);
        _heldExclusions.erase(it->first);
        it = _loadOrigins.erase(it);
    }
}

void
SceneStage::setLoadChunk(std::size_t payloads)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    _loadChunk = payloads;
}

void
SceneStage::setLoadAdmission(const std::function<bool(bool overridden)>& admit)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    _loadAdmission = admit;
}

void
SceneStage::releaseHeldLoads()
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    releaseHeldLoadsLocked();
}

void
SceneStage::releaseHeldLoadsLocked()
{
    for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& load : _heldLoads) {
        if (!_pendingLoads.insert(load).second) {
            continue;
        }
        const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet>::const_iterator excluded = _heldExclusions.find(load.first);
        if (excluded != _heldExclusions.end()) {
            _pendingExclusions[load.first] = excluded->second;
        }
    }
    _heldLoads.clear();
    _heldExclusions.clear();
    _kindRequests.insert(_heldKindRequests.begin(), _heldKindRequests.end());
    _heldKindRequests.clear();
}

bool
SceneStage::hasHeldLoads() const
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    return !_heldLoads.empty() || !_heldKindRequests.empty();
}

void
SceneStage::takeCommittedLoads(PXR_NS::SdfPathVector* loaded,
                               PXR_NS::SdfPathVector* unloaded)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    loaded->clear();
    unloaded->clear();
    loaded->swap(_committedLoads);
    unloaded->swap(_committedUnloads);
}

void
SceneStage::getCommittedLoads(PXR_NS::SdfPathVector* paths) const
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    *paths = _committedLoads;
    paths->insert(paths->end(), _committedUnloads.begin(), _committedUnloads.end());
}

bool
SceneStage::hasPendingLoads() const
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    return _masksPending || !_pendingLoads.empty() || !_kindRequests.empty() || (!_deferredLoads.empty() && _deferredWake->ready);
}

bool
SceneStage::hasOutstandingLoads() const
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    return _masksPending || !_pendingLoads.empty() || !_kindRequests.empty() || !_deferredLoads.empty() || _servicingLoads;
}

void
SceneStage::requestMasks(const SceneLoadSet::Masks& masks)
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    _pendingMasks = SceneLoadSet::Masks::normalized(masks);
    _masksPending = true;
}

bool
SceneStage::hasPendingMasks() const
{
    std::lock_guard<std::mutex> lock(_loadMutex);

    return _masksPending;
}

void
SceneStage::setLoadsWake(const std::function<void()>& wake)
{
    std::lock_guard<std::mutex> lock(_deferredWake->mutex);

    _deferredWake->wake = wake;
}

void
SceneStage::takeReadyDeferredLoads()
{
    if (_deferredLoads.empty() || !_deferredWake->ready.exchange(false)) {
        return;
    }
    for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& load : _deferredLoads) {
        if (!_pendingLoads.insert(load).second) {
            continue;
        }
        const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet>::const_iterator excluded = _deferredExclusions.find(load.first);
        if (excluded != _deferredExclusions.end()) {
            _pendingExclusions[load.first] = excluded->second;
        }
    }
    _deferredLoads.clear();
    _deferredExclusions.clear();
}

bool
SceneStage::serviceLoads(const LockedSection& readLocked,
                         const LockedSection& writeLocked,
                         const std::function<bool()>& cancelled)
{
    return serviceLoads(readLocked, writeLocked, cancelled, LoadPreparer());
}

bool
SceneStage::serviceLoads(const LockedSection& readLocked,
                         const LockedSection& writeLocked,
                         const std::function<bool()>& cancelled,
                         const LoadPreparer& prepare)
{
    std::map<PXR_NS::SdfPath, PendingLoadEnum> batch;
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet> exclusions;
    // The request each request of the batch came from, itself for one made with requestLoad().
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> origins;
    std::map<PXR_NS::SdfPath, KindRequest> kindRequests;
    std::size_t chunk = 0;
    std::function<bool(bool overridden)> admit;
    bool followUpsPending = false;
    bool overriddenPending = false;
    {
        std::lock_guard<std::mutex> lock(_loadMutex);
        admit = _loadAdmission;
        PXR_NS::SdfPathSet stillOverridden;
        for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& origin : _loadOrigins) {
            const bool overridden = _overriddenLoads.count(origin.second) != 0;
            if (overridden) {
                stillOverridden.insert(origin.second);
            }
            if (_pendingLoads.count(origin.first) != 0) {
                (overridden ? overriddenPending : followUpsPending) = true;
            }
        }
        for (const std::pair<const PXR_NS::SdfPath, KindRequest>& request : _kindRequests) {
            if (request.second.followUp && !request.second.unload) {
                (request.second.overridden ? overriddenPending : followUpsPending) = true;
            }
        }
        // An override lasts as long as loads of its request remain.
        for (const PXR_NS::SdfPath& path : _overriddenLoads) {
            if (_pendingLoads.count(path) != 0) {
                stillOverridden.insert(path);
            }
        }
        _overriddenLoads.swap(stillOverridden);
    }
    {
        // Loads taken with the masks would be walked and found on the stage before them.
        SceneLoadSet::Masks masks;
        bool masksTaken = false;
        {
            std::lock_guard<std::mutex> lock(_loadMutex);
            if (_masksPending) {
                masks = _pendingMasks;
                _masksPending = false;
                masksTaken = true;
            }
        }
        if (masksTaken) {
            return serviceMasks(masks, readLocked, writeLocked, cancelled, prepare);
        }
    }
    const bool admitted = !followUpsPending || !admit || admit(false);
    const bool overriddenAdmitted = !overriddenPending || !admit || admit(true);
    {
        std::lock_guard<std::mutex> lock(_loadMutex);
        takeReadyDeferredLoads();
        if (!admitted || !overriddenAdmitted) {
            for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& origin : _loadOrigins) {
                const std::map<PXR_NS::SdfPath, PendingLoadEnum>::iterator pending = _pendingLoads.find(origin.first);
                if (pending == _pendingLoads.end()) {
                    continue;
                }
                if ((_overriddenLoads.count(origin.second) != 0) ? overriddenAdmitted : admitted) {
                    continue;
                }
                _heldLoads[origin.first] = pending->second;
                _pendingLoads.erase(pending);
                const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet>::iterator excluded = _pendingExclusions.find(origin.first);
                if (excluded != _pendingExclusions.end()) {
                    _heldExclusions[origin.first] = std::move(excluded->second);
                    _pendingExclusions.erase(excluded);
                }
            }
            for (std::map<PXR_NS::SdfPath, KindRequest>::iterator it = _kindRequests.begin(); it != _kindRequests.end();) {
                const KindRequest& request = it->second;
                if (!request.followUp || request.unload || (request.overridden ? overriddenAdmitted : admitted)) {
                    ++it;
                    continue;
                }
                _heldKindRequests[it->first] = request;
                it = _kindRequests.erase(it);
            }
        }
        if (_pendingLoads.empty() && _kindRequests.empty()) {
            return false;
        }
        batch.swap(_pendingLoads);
        exclusions.swap(_pendingExclusions);
        for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& request : batch) {
            const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::iterator origin = _loadOrigins.find(request.first);
            if (origin == _loadOrigins.end()) {
                origins[request.first] = request.first;
            } else {
                origins[request.first] = origin->second;
                _loadOrigins.erase(origin);
            }
        }
        chunk = _loadChunk;
        kindRequests.swap(_kindRequests);
        _cancelledWhileServicing.clear();
        _allCancelledWhileServicing = false;
        _servicingLoads = true;
    }
    struct ServicingScope {
        SceneStage* stage;

        ~ServicingScope()
        {
            std::lock_guard<std::mutex> lock(stage->_loadMutex);
            stage->_servicingLoads = false;
            stage->_cancelledWhileServicing.clear();
        }
    } servicingScope { this };
    if (!_stage) {
        return true;
    }
    const auto isCancelled = [&cancelled]() { return cancelled && cancelled(); };

    // Shared with the thread that opens the files, which may outlive this call.
    const std::shared_ptr<OpeningBatch> opening = std::make_shared<OpeningBatch>();
    OpenedBatch& opened = opening->batch;
    // The payloads a descendant load names are the unloaded ones found below its path, not the path
    // itself: it is how one whose file does not open stays out of the batch.
    PXR_NS::SdfPathSet unloads;
    struct SplitLoad {
        // The request whose walk found the payload.
        PXR_NS::SdfPath request;
        PXR_NS::SdfPathSet excluded;
    };
    // The payloads loaded on their own for having an excluded subtree, with the exclusions below
    // each, which a request for their descendants takes once they are loaded.
    std::map<PXR_NS::SdfPath, SplitLoad> splitLoads;
    // The request whose walk found each payload a load with descendants names.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> foundBy;
    // The payloads found past the chunk, asked for with their descendants once the walk is done.
    std::map<PXR_NS::SdfPath, SplitLoad> pastChunk;
    // The instances loaded with their descendants for the payloads of their prototype, whose
    // assets are those payloads' and not their own.
    PXR_NS::SdfPathSet instanceLoads;
    std::size_t taken = 0;
    const auto originOf = [&origins](const PXR_NS::SdfPath& request) {
        const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator found = origins.find(request);

        return (found != origins.end()) ? found->second : request;
    };
    // The root of the kind request whose walk found each payload it loads, which walks again once
    // they are loaded.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> kindLoads;
    // The kind requests whose walks found more than the chunk had room for.
    PXR_NS::SdfPathSet kindMore;
    // The kind requests as they were taken, put back as they were if the batch is.
    const std::map<PXR_NS::SdfPath, KindRequest> takenKindRequests = kindRequests;
    U64 composition = 0;
    bool walkCancelled = false;
    PXR_NS::UsdStageLoadRules rules;
    readLocked([&]() {
        composition = _editCount;
        rules = _stage->GetLoadRules();
        std::size_t visited = 0;
        const std::function<bool()> poll = [&visited, &isCancelled]() { return ((++visited % kCancelPollPrims) == 0) && isCancelled(); };
        std::map<PXR_NS::SdfPath, PrototypePayloads> prototypes;
        // The prototypes whose nested payloads this batch has charged to the chunk.
        PXR_NS::SdfPathSet charged;
        for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& request : batch) {
            const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(request.first);
            if (!prim) {
                continue;
            }
            switch (request.second) {
            case ePendingUnload:
                unloads.insert(request.first);
                break;
            case ePendingLoadOwn:
                if (isUnloadedPayload(prim)) {
                    opened.ownLoads[request.first] = getPayloadAssets(prim);
                    ++taken;
                }
                break;
            case ePendingLoadWithDescendants: {
                const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet>::const_iterator excludedFound = exclusions.find(request.first);
                const PXR_NS::SdfPathSet noExclusions;
                const PXR_NS::SdfPathSet& excluded = (excludedFound != exclusions.end()) ? excludedFound->second : noExclusions;
                // SdfPath order puts a path's descendants right after it.
                const auto excludedBelow = [&excluded](const PXR_NS::SdfPath& path) {
                    PXR_NS::SdfPathSet below;
                    for (PXR_NS::SdfPathSet::const_iterator candidate = excluded.upper_bound(path); (candidate != excluded.end()) && candidate->HasPrefix(path); ++candidate) {
                        below.insert(*candidate);
                    }

                    return below;
                };
                // The predicate leaves IsLoaded out, or the walk would not see what it looks for. It
                // goes into an instance only for the exclusions below it, which take loading its
                // nested payloads at their instance proxy paths, one instance at a time.
                const PXR_NS::UsdPrimRange range(prim, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract));
                for (PXR_NS::UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
                    if (poll()) {
                        walkCancelled = true;

                        return;
                    }
                    const PXR_NS::SdfPath& path = it->GetPath();
                    if (!excluded.empty() && (excluded.count(path) != 0)) {
                        it.PruneChildren();
                        continue;
                    }
                    if (isUnloadedPayload(*it)) {
                        PXR_NS::SdfPathSet below = excludedBelow(path);
                        foundBy[path] = request.first;
                        if (chunk != 0) {
                            if (taken < chunk) {
                                ++taken;
                                opened.ownLoads[path] = getPayloadAssets(*it);
                                splitLoads[path] = SplitLoad { request.first, std::move(below) };
                            } else {
                                pastChunk[path] = SplitLoad { request.first, std::move(below) };
                            }
                        } else if (below.empty()) {
                            opened.descendantLoads[path] = getPayloadAssets(*it);
                        } else {
                            // Loading its nested payloads would load the excluded ones too.
                            opened.ownLoads[path] = getPayloadAssets(*it);
                            splitLoads[path] = SplitLoad { request.first, std::move(below) };
                        }
                        // Its children do not compose until it is loaded.
                        it.PruneChildren();
                    } else if (it->IsInstance()) {
                        const PXR_NS::UsdPrim prototype = it->GetPrototype();
                        const PrototypePayloads* nested = getPrototypePayloads(prototype, &prototypes, poll, 0);
                        if (!nested) {
                            walkCancelled = true;

                            return;
                        }
                        if ((nested->payloads != 0) && !excludedBelow(path).empty()) {
                            continue;
                        }
                        it.PruneChildren();
                        if (nested->payloads == 0) {
                            continue;
                        }
                        /*
                         * Loaded at its root with its descendants, an instance's relative load rules
                         * are those of every other instance so loaded, which then share one
                         * prototype. The files a prototype's payloads open are read once a batch,
                         * so its first instance charges them to the chunk and the others of the
                         * batch come with it, recomposed and instanced again in one commit.
                         */
                        foundBy[path] = request.first;
                        const bool first = (charged.count(prototype.GetPath()) == 0);
                        if (first && (chunk != 0) && (taken >= chunk)) {
                            pastChunk[path] = SplitLoad { request.first, PXR_NS::SdfPathSet() };
                            continue;
                        }
                        if (first) {
                            charged.insert(prototype.GetPath());
                            taken += nested->payloads;
                        }
                        opened.descendantLoads[path] = nested->assets;
                        instanceLoads.insert(path);
                    }
                }
                break;
            }
            }
        }
        for (std::pair<const PXR_NS::SdfPath, KindRequest>& request : kindRequests) {
            const SceneKindWalkResult walk = walkToKind(_stage, PXR_NS::SdfPathVector(1, request.first), request.second.kind, isCancelled);
            if (walk.cancelled) {
                walkCancelled = true;

                return;
            }
            if (request.second.unload) {
                for (const PXR_NS::SdfPath& match : walk.matches) {
                    for (const PXR_NS::SdfPath& payload : payloadsBelow(_stage->GetPrimAtPath(match))) {
                        if (_stage->GetPrimAtPath(payload).IsLoaded()) {
                            unloads.insert(payload);
                        }
                    }
                }
                continue;
            }
            PXR_NS::SdfPathVector found = walk.unloadedPassThrough;
            for (const PXR_NS::SdfPath& match : walk.matches) {
                if (isUnloadedPayload(_stage->GetPrimAtPath(match))) {
                    found.push_back(match);
                }
            }
            for (const PXR_NS::SdfPath& path : found) {
                if ((request.second.asked.count(path) != 0) || (opened.descendantLoads.count(path) != 0)) {
                    continue;
                }
                const bool taking = (opened.ownLoads.count(path) == 0);
                if (taking && (chunk != 0) && (taken >= chunk)) {
                    kindMore.insert(request.first);
                    continue;
                }
                request.second.asked.insert(path);
                kindLoads[path] = request.first;
                if (taking) {
                    opened.ownLoads[path] = getPayloadAssets(_stage->GetPrimAtPath(path));
                    ++taken;
                }
            }
        }
    });
    if (walkCancelled) {
        return true;
    }
    if (!pastChunk.empty()) {
        std::lock_guard<std::mutex> lock(_loadMutex);
        if (!_allCancelledWhileServicing) {
            for (std::pair<const PXR_NS::SdfPath, SplitLoad>& past : pastChunk) {
                const PXR_NS::SdfPath origin = originOf(past.second.request);
                if ((_cancelledWhileServicing.count(origin) != 0) || (_cancelledWhileServicing.count(past.second.request) != 0) || (_pendingLoads.count(past.first) != 0)) {
                    continue;
                }
                _pendingLoads[past.first] = ePendingLoadWithDescendants;
                if (past.second.excluded.empty()) {
                    _pendingExclusions.erase(past.first);
                } else {
                    _pendingExclusions[past.first] = std::move(past.second.excluded);
                }
                _loadOrigins[past.first] = origin;
            }
        }
    }

    if (!cancelled) {
        opened.open(std::function<bool()>());
    } else {
        if (cancelled()) {
            return true;
        }
        OpenThreads::instance().start([opening]() {
            OpeningBatch* state = opening.get();
            state->batch.open([state]() { return state->abandoned.load(); });
            std::lock_guard<std::mutex> lock(state->mutex);
            state->done = true;
            state->doneChanged.notify_all();
        });
        std::unique_lock<std::mutex> lock(opening->mutex);
        while (!opening->doneChanged.wait_for(lock, kCancelPollInterval, [&opening]() { return opening->done; })) {
            if (cancelled()) {
                // The file being read finishes on the opening thread, which then lets go of the batch.
                opening->abandoned = true;

                return true;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(_loadMutex);
        for (const std::pair<const PXR_NS::SdfPath, std::vector<std::string>>& load : opened.descendantLoads) {
            _loadFailures.erase(load.first);
        }
        _loadFailures.insert(opened.failures.begin(), opened.failures.end());
    }
    if (!opened.deferredPaths.empty()) {
        {
            std::lock_guard<std::mutex> lock(_loadMutex);
            if (!_allCancelledWhileServicing) {
                for (const PXR_NS::SdfPath& path : opened.deferredPaths) {
                    const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator found = foundBy.find(path);
                    const PXR_NS::SdfPath& request = (found != foundBy.end()) ? found->second : path;
                    // A cancel of the payload or of the request that found it, or a newer request
                    // for the payload, says otherwise.
                    if ((_cancelledWhileServicing.count(path) != 0) || (_cancelledWhileServicing.count(request) != 0) || (_pendingLoads.count(path) != 0)) {
                        continue;
                    }
                    const std::map<PXR_NS::SdfPath, SplitLoad>::const_iterator split = splitLoads.find(path);
                    if (split != splitLoads.end()) {
                        _deferredLoads[path] = ePendingLoadWithDescendants;
                        _deferredExclusions[path] = split->second.excluded;
                    } else {
                        _deferredLoads[path] = (found != foundBy.end()) ? ePendingLoadWithDescendants : ePendingLoadOwn;
                        _deferredExclusions.erase(path);
                    }
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(_deferredWake->mutex);
            _deferredWake->stale.insert(_deferredWake->stale.end(), opened.stale.begin(), opened.stale.end());
        }
        if (!_deferredWake->waiting.exchange(true)) {
            const std::shared_ptr<DeferredLoadsWake> state = _deferredWake;
            SceneTeardown::notifyWhenIdle([state]() {
                std::function<void()> wake;
                std::vector<std::pair<std::string, PXR_NS::SdfLayerHandle>> stale;
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    wake = state->wake;
                    stale.swap(state->stale);
                }
                FileStampRegistry& stamps = FileStampRegistry::instance();
                for (const std::pair<std::string, PXR_NS::SdfLayerHandle>& file : stale) {
                    // A layer something still holds keeps its stamp, so the stamp names what it holds.
                    if (!file.second) {
                        stamps.invalidate(file.first);
                    }
                }
                state->waiting = false;
                state->ready = true;
                if (wake) {
                    wake();
                }
            });
        }
    }
    // Puts back the kind requests with more to walk: those this batch loaded for when loaded is
    // true, and those the chunk left payloads of. A cancel of one or a newer one at its root says
    // otherwise.
    const auto putBackKindRequests = [&](bool loaded) {
        std::lock_guard<std::mutex> lock(_loadMutex);
        if (_allCancelledWhileServicing) {
            return;
        }
        PXR_NS::SdfPathSet roots = kindMore;
        if (loaded) {
            for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& load : kindLoads) {
                roots.insert(load.second);
            }
        }
        for (const PXR_NS::SdfPath& root : roots) {
            const std::map<PXR_NS::SdfPath, KindRequest>::const_iterator request = kindRequests.find(root);
            if ((request == kindRequests.end()) || (_cancelledWhileServicing.count(root) != 0)) {
                continue;
            }
            KindRequest again = request->second;
            if (loaded && std::any_of(kindLoads.begin(), kindLoads.end(), [&root](const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& load) { return load.second == root; })) {
                again.followUp = true;
            }
            _kindRequests.insert(std::make_pair(root, again));
        }
    };
    PXR_NS::SdfPathSet& ownPaths = opened.ownPaths;
    PXR_NS::SdfPathSet& descendantPaths = opened.descendantPaths;
    if (ownPaths.empty() && descendantPaths.empty() && unloads.empty() && !isCancelled()) {
        putBackKindRequests(false);
    }
    if ((ownPaths.empty() && descendantPaths.empty() && unloads.empty()) || isCancelled()) {
        return true;
    }

    std::function<void()> commit;
    U64 prepared = 0;
    if (prepare) {
        rules.LoadAndUnload(descendantPaths, unloads, PXR_NS::UsdLoadWithDescendants);
        rules.LoadAndUnload(ownPaths, PXR_NS::SdfPathSet(), PXR_NS::UsdLoadWithoutDescendants);
        SceneLoadSet::Masks masks;
        SceneLoadSetPtr capped;
        readLocked([&]() {
            prepared = _editCount;
            masks = _masks;
            capped = capToConfig(SceneOps::makeLoadSet(rules));
        });
        commit = prepare(withStageMasks(capped, masks));
        if (isCancelled()) {
            return true;
        }
    }

    bool requeue = false;
    writeLocked([&]() {
        if (commit && (_editCount != prepared)) {
            requeue = true;

            return;
        }
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        if (commit) {
            commit();
        }
        // A sync while the files were opening may have taken a prim away, or composed another
        // payload at its path, which was not asked for there and whose files are not open.
        const bool recomposed = (_editCount != composition);
        std::map<PXR_NS::SdfPath, PrototypePayloads> composedPrototypes;
        const std::function<bool()> never = []() { return false; };
        const auto composedAssets = [&](const PXR_NS::UsdPrim& prim, const PXR_NS::SdfPath& path) {
            if (instanceLoads.count(path) == 0) {
                return getPayloadAssets(prim);
            }

            return prim.IsInstance() ? getPrototypePayloads(prim.GetPrototype(), &composedPrototypes, never, 0)->assets : std::vector<std::string>();
        };
        const auto keepComposed = [this, recomposed, &composedAssets](PXR_NS::SdfPathSet* paths, const PathAssets* assets) {
            for (PXR_NS::SdfPathSet::iterator it = paths->begin(); it != paths->end();) {
                const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(*it);
                bool keep = bool(prim);
                if (keep && recomposed && assets) {
                    const PathAssets::const_iterator found = assets->find(*it);
                    keep = (found != assets->end()) && (composedAssets(prim, *it) == found->second);
                }
                it = keep ? std::next(it) : paths->erase(it);
            }
        };
        keepComposed(&ownPaths, &opened.ownLoads);
        keepComposed(&descendantPaths, &opened.descendantLoads);
        keepComposed(&unloads, nullptr);
        if (!descendantPaths.empty() || !unloads.empty()) {
            _stage->LoadAndUnload(descendantPaths, unloads, PXR_NS::UsdLoadWithDescendants);
            ++_loadEditCount;
        }
        if (!ownPaths.empty()) {
            _stage->LoadAndUnload(ownPaths, PXR_NS::SdfPathSet(), PXR_NS::UsdLoadWithoutDescendants);
            ++_loadEditCount;
        }
        applyConfigCeiling();
        // A payload loaded may select a variant a fallback selected before, or bring in variant
        // sets with no selection.
        PXR_NS::SdfPathVector changedLoads(descendantPaths.begin(), descendantPaths.end());
        changedLoads.insert(changedLoads.end(), ownPaths.begin(), ownPaths.end());
        changedLoads.insert(changedLoads.end(), unloads.begin(), unloads.end());
        refreshFallbacks(changedLoads);
        _lastLoadHoldMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    });
    if (!requeue) {
        std::lock_guard<std::mutex> lock(_loadMutex);
        _committedLoads.insert(_committedLoads.end(), descendantPaths.begin(), descendantPaths.end());
        _committedLoads.insert(_committedLoads.end(), ownPaths.begin(), ownPaths.end());
        _committedUnloads.insert(_committedUnloads.end(), unloads.begin(), unloads.end());
    }
    if (requeue) {
        std::lock_guard<std::mutex> lock(_loadMutex);
        if (!_allCancelledWhileServicing) {
            for (const std::pair<const PXR_NS::SdfPath, PendingLoadEnum>& request : batch) {
                // A cancel since the batch was taken withdrew the request; requeueing would revive it.
                if ((request.second != ePendingUnload) && (_cancelledWhileServicing.count(request.first) != 0)) {
                    continue;
                }
                // A request made meanwhile for one of the paths is the newer one.
                if (!_pendingLoads.insert(request).second) {
                    continue;
                }
                const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet>::const_iterator excluded = exclusions.find(request.first);
                if (excluded != exclusions.end()) {
                    _pendingExclusions[request.first] = excluded->second;
                }
                const PXR_NS::SdfPath origin = originOf(request.first);
                if (origin != request.first) {
                    _loadOrigins[request.first] = origin;
                }
            }
            for (const std::pair<const PXR_NS::SdfPath, KindRequest>& request : takenKindRequests) {
                if (request.second.unload || (_cancelledWhileServicing.count(request.first) == 0)) {
                    _kindRequests.insert(request);
                }
            }
        }
    } else {
        putBackKindRequests(true);
    }
    if (!requeue && !splitLoads.empty()) {
        std::lock_guard<std::mutex> lock(_loadMutex);
        if (!_allCancelledWhileServicing) {
            for (std::pair<const PXR_NS::SdfPath, SplitLoad>& split : splitLoads) {
                // A load that failed or went, a cancel of the payload or of the request that found it,
                // or a newer request for either, says otherwise. A newer request for the one that
                // found it walks again, past the payload now loaded, with its own exclusions.
                const PXR_NS::SdfPath origin = originOf(split.second.request);
                if ((ownPaths.count(split.first) == 0) || (_cancelledWhileServicing.count(split.first) != 0) || (_cancelledWhileServicing.count(split.second.request) != 0)
                    || (_cancelledWhileServicing.count(origin) != 0) || (_pendingLoads.count(split.first) != 0) || (_pendingLoads.count(split.second.request) != 0)) {
                    continue;
                }
                _pendingLoads[split.first] = ePendingLoadWithDescendants;
                if (split.second.excluded.empty()) {
                    _pendingExclusions.erase(split.first);
                } else {
                    _pendingExclusions[split.first] = std::move(split.second.excluded);
                }
                if (origin != split.first) {
                    _loadOrigins[split.first] = origin;
                }
            }
        }
    }

    return true;
} // SceneStage::serviceLoads

bool
SceneStage::serviceMasks(const SceneLoadSet::Masks& masks,
                         const LockedSection& readLocked,
                         const LockedSection& writeLocked,
                         const std::function<bool()>& cancelled,
                         const LoadPreparer& prepare)
{
    {
        std::lock_guard<std::mutex> lock(_loadMutex);
        _servicingLoads = true;
    }
    struct ServicingScope {
        SceneStage* stage;

        ~ServicingScope()
        {
            std::lock_guard<std::mutex> lock(stage->_loadMutex);
            stage->_servicingLoads = false;
        }
    } servicingScope { this };
    if (!_stage) {
        return true;
    }
    // Put back unless a newer request came meanwhile, which then stands for these masks.
    const auto putBack = [this, &masks]() {
        std::lock_guard<std::mutex> lock(_loadMutex);
        if (!_masksPending) {
            _pendingMasks = masks;
            _masksPending = true;
        }
    };
    const auto superseded = [this]() {
        std::lock_guard<std::mutex> lock(_loadMutex);

        return _masksPending;
    };
    std::function<void()> commit;
    U64 prepared = 0;
    if (prepare) {
        SceneLoadSetPtr rules;
        SceneLoadSet::Masks configured;
        readLocked([&]() {
            prepared = _editCount;
            rules = SceneOps::makeLoadSet(_stage->GetLoadRules());
            configured = SceneLoadSet::configureMasks(_config ? _config->getMasks() : SceneLoadSet::Masks(), masks);
        });
        commit = prepare(withStageMasks(rules, configured));
        if (cancelled && cancelled()) {
            putBack();

            return true;
        }
    }
    if (superseded()) {
        return true;
    }
    bool requeue = false;
    writeLocked([&]() {
        if (commit && (_editCount != prepared)) {
            requeue = true;

            return;
        }
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        applyMasks(masks);
        if (commit) {
            commit();
        }
        _lastLoadHoldMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    });
    if (requeue) {
        putBack();
    }

    return true;
} // SceneStage::serviceMasks

SceneLoadSetPtr
SceneStage::getLoadSet() const
{
    return _stage ? withStageMasks(SceneOps::makeLoadSet(_stage->GetLoadRules()), _masks) : SceneLoadSetPtr();
}

bool
SceneStage::applyLoadSet(const SceneLoadSetPtr& requested,
                         const std::function<bool()>& stop,
                         bool* stopped)
{
    _appliedLoadSet = requested;
    _loadSetDriven = true;
    if (stopped) {
        *stopped = false;
    }
    if (!_stage) {
        return false;
    }
    bool rewalk = false;
    bool edited = setMasks(requested ? requested->getMasks() : SceneLoadSet::Masks(), &rewalk);
    const SceneLoadSetPtr loadSet = SceneLoadSet::configure(_config, requested);
    const SceneLoadSetPtr before = (rewalk || _masks.variantFallbacks.empty()) ? SceneLoadSetPtr() : SceneOps::makeLoadSet(_stage->GetLoadRules());
    bool wasStopped = false;
    const bool loadsEdited = SceneOps::applyLoadSet(_stage, loadSet.get(), stop, &wasStopped);
    edited = edited || loadsEdited;
    if (wasStopped) {
        // Some of the load edits are in and some are not: the stage holds neither set.
        _appliedLoadSet = getLoadSet();
        if (stopped) {
            *stopped = true;
        }
    } else {
        PXR_NS::SdfPathVector roots;
        if (rewalk) {
            roots.push_back(PXR_NS::SdfPath::AbsoluteRootPath());
        } else if (loadsEdited && before) {
            for (const std::string& path : SceneLoadSet::getChangedPaths(before.get(), loadSet.get())) {
                if (PXR_NS::SdfPath::IsValidPathString(path)) {
                    roots.push_back(PXR_NS::SdfPath(path));
                }
            }
        }
        edited = refreshFallbacks(roots) || edited;
    }
    if (!edited) {
        return false;
    }
    ++_loadSetApplyCount;
    ++_loadEditCount;

    return true;
}

bool
SceneStage::applyMasks(const SceneLoadSet::Masks& masks)
{
    if (!_stage) {
        return false;
    }
    bool rewalk = false;
    bool edited = setMasks(masks, &rewalk);
    if (rewalk) {
        edited = refreshFallbacks(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath::AbsoluteRootPath())) || edited;
    }
    if (!edited) {
        return false;
    }
    ++_loadSetApplyCount;
    ++_loadEditCount;

    return true;
}

const SceneLoadSet::Masks&
SceneStage::getMasks() const
{
    return _masks;
}

bool
SceneStage::setMasks(const SceneLoadSet::Masks& masks,
                     bool* rewalk)
{
    _requestedMasks = SceneLoadSet::Masks::normalized(masks);
    const SceneLoadSet::Masks target = SceneLoadSet::configureMasks(_config ? _config->getMasks() : SceneLoadSet::Masks(), _requestedMasks);
    bool edited = false;
    if ((target.populationMasked != _masks.populationMasked) || (target.populationPaths != _masks.populationPaths)) {
        const SceneLoadSet masked(std::vector<SceneLoadSet::Entry>(), target);
        _stage->SetPopulationMask(SceneOps::toPopulationMask(&masked));
        edited = true;
    }
    if (target.mutedLayers != _masks.mutedLayers) {
        std::vector<std::string> mute;
        std::vector<std::string> unmute;
        std::set_difference(target.mutedLayers.begin(), target.mutedLayers.end(), _masks.mutedLayers.begin(), _masks.mutedLayers.end(), std::back_inserter(mute));
        std::set_difference(_masks.mutedLayers.begin(), _masks.mutedLayers.end(), target.mutedLayers.begin(), target.mutedLayers.end(), std::back_inserter(unmute));
        _stage->MuteAndUnmuteLayers(mute, unmute);
        edited = true;
    }
    // A prim populated or a layer unmuted may bring in variant sets, and one taken away leaves
    // selections behind.
    *rewalk = (target.variantFallbacks != _masks.variantFallbacks) || (edited && !(target.variantFallbacks.empty() && _fallbackSelections.empty()));
    _masks = target;

    return edited;
}

bool
SceneStage::applyConfig()
{
    if (!_stage) {
        return false;
    }
    if (_loadSetDriven) {
        return applyLoadSet(_appliedLoadSet);
    }
    bool rewalk = false;
    bool edited = setMasks(_requestedMasks, &rewalk);
    if (applyConfigCeiling()) {
        edited = true;
        rewalk = rewalk || !_masks.variantFallbacks.empty() || !_fallbackSelections.empty();
    }
    if (rewalk) {
        edited = refreshFallbacks(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath::AbsoluteRootPath())) || edited;
    }
    if (edited) {
        ++_loadSetApplyCount;
        ++_loadEditCount;
    }

    return edited;
}

SceneLoadSetPtr
SceneStage::capToConfig(const SceneLoadSetPtr& rules) const
{
    if (_loadSetDriven || !_config || _config->getEntries().empty()) {
        return rules;
    }

    return SceneLoadSet::configure(SceneLoadSet::minimal(_config->getEntries()), rules);
}

bool
SceneStage::applyConfigCeiling()
{
    if (!_stage || _loadSetDriven || !_config || _config->getEntries().empty()) {
        return false;
    }
    const SceneLoadSetPtr loaded = SceneOps::makeLoadSet(_stage->GetLoadRules());
    const SceneLoadSetPtr capped = capToConfig(loaded);
    // A null set would load every payload; the cap only ever takes payloads away.
    if (!capped || (loaded && (*capped == *loaded))) {
        return false;
    }

    return SceneOps::applyLoadSet(_stage, capped.get());
}

bool
SceneStage::refreshFallbacks(const PXR_NS::SdfPathVector& roots)
{
    if (roots.empty() || !_stage || (_masks.variantFallbacks.empty() && _fallbackSelections.empty())) {
        return false;
    }
    if (!_fallbacks) {
        _fallbacks = PXR_NS::SdfLayer::CreateAnonymous("natron-scene-fallbacks");
        if (!_fallbacks) {
            return false;
        }
        _root->SetSubLayerPaths(getRootSubLayers(_composedSubLayerPaths));
    }

    return SceneOps::applyVariantFallbacks(_stage, _fallbacks, _masks.variantFallbacks, roots, &_fallbackSelections);
}

std::vector<std::string>
SceneStage::getRootSubLayers(const std::vector<std::string>& composed) const
{
    std::vector<std::string> subLayers;
    subLayers.reserve(composed.size() + 2);
    if (_fallbacks) {
        subLayers.push_back(_fallbacks->GetIdentifier());
    }
    subLayers.push_back(_projections->GetIdentifier());
    subLayers.insert(subLayers.end(), composed.begin(), composed.end());

    return subLayers;
}

const SceneLoadSetPtr&
SceneStage::getAppliedLoadSet() const
{
    return _appliedLoadSet;
}

std::vector<SceneStage::LoadFailure>
SceneStage::getLoadFailures() const
{
    std::lock_guard<std::mutex> lock(_loadMutex);
    std::vector<LoadFailure> failures;

    failures.reserve(_loadFailures.size());
    for (const std::pair<const PXR_NS::SdfPath, std::string>& failure : _loadFailures) {
        failures.push_back(LoadFailure { failure.first, failure.second });
    }

    return failures;
}

U64
SceneStage::getLoadEditCount() const
{
    return _loadEditCount;
}

U64
SceneStage::getLoadSetApplyCount() const
{
    return _loadSetApplyCount;
}

double
SceneStage::getLastLoadHoldMs() const
{
    return _lastLoadHoldMs;
}

SceneStageSnapshot
SceneStage::getSnapshot() const
{
    SceneStageSnapshot snapshot;
    snapshot.payload = _payload;
    snapshot.loadSet = getLoadSet();
    if (!_preview.empty()) {
        snapshot.previewDeltas = _previewDeltas;
        snapshot.previewTimeCode = _previewTimeCode;
    }

    return snapshot;
}

bool
SceneStage::syncTo(const SceneStageSnapshot& snapshot)
{
    if (!_stage) {
        return false;
    }
    bool edited = sync(snapshot.payload);
    // After the sync: the rules apply to the prims it composes.
    const SceneLoadSetPtr& applied = getAppliedLoadSet();
    const bool sameLoadSet = applied && snapshot.loadSet && ((applied == snapshot.loadSet) || (*applied == *snapshot.loadSet));
    if (!sameLoadSet && applyLoadSet(snapshot.loadSet)) {
        edited = true;
    }
    if (snapshot.previewDeltas.empty()) {
        if (!_preview.empty()) {
            clearPreviewTransforms();
            edited = true;
        }

        return edited;
    }
    const bool same = (snapshot.previewDeltas == _previewDeltas) && (snapshot.previewTimeCode == _previewTimeCode);
    if (!same || _preview.empty()) {
        const bool had = !_preview.empty();
        if (setPreviewTransforms(snapshot.previewDeltas, snapshot.previewTimeCode) || had) {
            edited = true;
        }
    }

    return edited;
}

U64
sceneFacesUnder(const PXR_NS::UsdPrim& root,
                std::map<PXR_NS::SdfPath, U64>* prototypes,
                const std::function<bool()>& cancelled)
{
    return root ? facesUnder(root, prototypes, cancelled, 0) : 0;
}

NATRON_NAMESPACE_EXIT

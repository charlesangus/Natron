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

#ifndef Engine_Nodes_Scene_SceneStage_h
#define Engine_Nodes_Scene_SceneStage_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a SceneStage composes, taken from one to make another compose the same: the payload
 * last synced, the payloads it includes and the drag preview set over it. Copying it shares the
 * payload's layers, it does not copy them.
 **/
struct SceneStageSnapshot {
    ScenePayload payload;
    // getLoadSet() of the stage; null for every payload.
    SceneLoadSetPtr loadSet;
    // The deltas and time code of the last setPreviewTransforms(), none while nothing is previewed.
    std::vector<std::pair<std::string, PXR_NS::GfMatrix4d>> previewDeltas;
    double previewTimeCode = 0.;
};

/**
 * @brief A long-lived stage that follows a changing layer stack. It owns a private anonymous root
 * layer and one stage opened on it for its whole life; sync() points the root's sublayers at a
 * payload's layers and writes the payload's stage metadata onto the root, inside one change
 * block. USD then notifies the stage only of what the change touched: swapping one node's layer
 * resyncs the paths that layer and the one it replaces author, not the whole stage, and consumers
 * of the stage (a Hydra engine, a bbox cache) update incrementally instead of starting over.
 *
 * The node layers themselves are never edited; the root layer is the only thing sync() writes,
 * and nothing else can reach it. The stage holds the layers it sublayers, and so does the payload
 * kept from the last sync().
 *
 * Not thread-safe: a stage must not be read while it is being edited (OpenUSD's threading model
 * is many readers or one writer per stage), so the owner serializes sync() with every read of
 * getStage(), including Hydra renders of it. The exceptions are the requests for payload loads and
 * what reports on them, which any thread may call at any time.
 **/
class SceneStage {
public:
    // Opens the stage on an empty root, with the payloads of whatever it later composes loaded as
    // load says. isValid() is false when OpenUSD is unusable.
    explicit SceneStage(PXR_NS::UsdStage::InitialLoadSet load = PXR_NS::UsdStage::LoadAll);

    ~SceneStage();

    bool isValid() const;

    // The stage, the same object for the SceneStage's whole life.
    const PXR_NS::UsdStageRefPtr& getStage() const;

    // The payload last synced, the empty one before any sync.
    const ScenePayload& getPayload() const;

    /**
     * @brief Makes the stage compose payload's layers and metadata. Returns true if anything was
     * edited; syncing the stack already applied edits nothing and sends no notice, unless maps of
     * getPendingLensMaps() have been loaded since, or a lens's failure forgotten.
     *
     * stop is asked once, before the stage is edited; when it answers true nothing is edited, the
     * payload stays the one last synced, and *stopped (when given) is set.
     **/
    bool sync(const ScenePayload& payload,
              const std::function<bool()>& stop = std::function<bool()>(),
              bool* stopped = nullptr);

    /**
     * @brief Whether sync(payload) would edit nothing: the stage composes payload's layers,
     * metadata and stage configuration already, and no lens is to be resolved again. Takes no
     * lock of the stage's and edits nothing.
     **/
    bool isSyncedTo(const ScenePayload& payload) const;

    /**
     * @brief How many of payload's layers, from the weakest up, are the ones already applied, by
     * identity. A sync to a payload sharing a longer base touches less.
     **/
    std::size_t getCommonBaseLength(const ScenePayload& payload) const;

    /**
     * @brief How many sync() calls edited the stage, plus the noteLayerEdit() calls, plus the
     * SceneWriteBarrier writes that changed what it composes: a layer of the payload refreshed in
     * place keeps the stack as it is, so a sync to the same payload edits nothing.
     **/
    U64 getEditCount() const;

    /**
     * @brief Counts an edit the owner made in place to a layer of the payload that no other stage
     * composes, under the same lock as sync(), so readers of getEditCount() see the stage moved.
     **/
    void noteLayerEdit();

    // The projections of the payload whose camera the stage lacks, as last synced.
    const std::vector<SceneProjectionCameras::Unresolved>& getUnresolvedProjections() const;

    // The lens maps of the projections the stage resolved, as last synced, for its readers to prepare.
    const LiveTextureSourceList& getProjectionLensMaps() const;

    // The maps no thread had loaded at the last sync, whose projections stay unresolved. A reader
    // that may wait loads them (SceneLensMapBake::loadMaps()) off the main thread, holding no lock
    // of the stage's, and syncs the same payload again.
    const std::vector<SceneLensMaps::Request>& getPendingLensMaps() const;

    /**
     * @brief Draws each prim of deltas moved in the world by its matrix (a Gf matrix, so the
     * prim's world transform W becomes W * delta), until clearPreviewTransforms(): an op on the
     * root layer goes first in the prim's op order. The parent transforms and op orders are read
     * by the first call after a clear; a later call with the same prims only changes the matrices,
     * and one with other prims starts over. Prims that are not xformable, or are instance proxies,
     * are left as they are. Returns whether any prim is previewed. sync() keeps the preview.
     **/
    bool setPreviewTransforms(const std::vector<std::pair<std::string, PXR_NS::GfMatrix4d>>& deltas,
                              double timeCode);

    void clearPreviewTransforms();

    bool hasPreviewTransforms() const;

    // Moves whenever the preview changes what the stage composes, which getEditCount() does not count.
    U64 getPreviewGeneration() const;

    /**
     * @brief Asks for the payloads of paths to load, each prim's own or also those below it, on the
     * next serviceLoads(). Never touches the stage. A later request for a path replaces an earlier
     * one not yet serviced. A load with descendants leaves out the subtrees at excluded: a payload
     * above one of them loads on its own, and its descendants are asked for again once it has.
     **/
    void requestLoad(const PXR_NS::SdfPathVector& paths,
                     bool withDescendants,
                     const PXR_NS::SdfPathVector& excluded = PXR_NS::SdfPathVector());

    void requestUnload(const PXR_NS::SdfPathVector& paths);

    /**
     * @brief Asks for the payloads under each of roots to load down to and including the prims of
     * kind, as walkToKind() finds them, and no further: a root of kind loads and the walk goes on to
     * the nearest prims of kind below it. Never touches the stage. Each serviceLoads()
     * walks again and loads what it finds unloaded on its own, without descendants, since a
     * payload's kinds are known only once it composes; the request ends after a walk that finds
     * nothing it has not already asked for, so a payload that fails to load is not asked for twice.
     * A later kind request at a root replaces an earlier one, and cancelPendingLoads() ends it.
     * With a load chunk a walk asks for at most that many payloads, the rest waiting for the next
     * walk, and every walk after the first that loaded something is a follow-up the admission may
     * hold, as a chunked load's are.
     **/
    void requestLoadToKind(const PXR_NS::SdfPathVector& roots, const PXR_NS::TfToken& kind);

    /**
     * @brief Asks for the top-most payloads below each prim of kind under roots, as walkToKind()
     * finds them on the next serviceLoads(), to unload. The prims of kind stay loaded. A root of kind
     * is walked through, as requestLoadToKind() walks it: the nearest prims of kind strictly below
     * it stay loaded, and a root with none below it unloads nothing.
     **/
    void requestUnloadBelowKind(const PXR_NS::SdfPathVector& roots, const PXR_NS::TfToken& kind);

    /**
     * @brief Asks for masks to replace the stage's on the next serviceLoads(), which applies them
     * in a batch of their own, before any pending load, as applyMasks() does. Never touches the
     * stage. A later request replaces an earlier one not yet serviced, and a batch preparing
     * masks commits nothing once a newer request comes. The cancels leave it pending, as it loads
     * nothing.
     **/
    void requestMasks(const SceneLoadSet::Masks& masks);

    // Whether requestMasks() asked for masks no serviceLoads() has applied yet.
    bool hasPendingMasks() const;

    /**
     * @brief Drops the requests no serviceLoads() has taken yet. A batch being serviced commits what
     * it has opened but puts none of its requests back and asks for none of its follow-up loads.
     **/
    void cancelPendingLoads();

    /**
     * @brief Drops the load requests at paths no serviceLoads() has taken yet; unloads stay. A batch
     * being serviced puts back none of these paths' requests, and asks for no follow-up load of a
     * payload at one of them or of a request made at one of them. Other paths are left alone.
     **/
    void cancelPendingLoads(const PXR_NS::SdfPathVector& paths);

    // Counts a load put off for a closed scene's stale layer only once SceneTeardown is idle, and a
    // kind request until a walk of it finds nothing more to load.
    bool hasPendingLoads() const;

    /**
     * @brief Sets what is called, on the main thread, when loads put off for a closed scene's stale
     * layer become pending again: SceneTeardown has gone idle. Whoever waits on hasPendingLoads()
     * wakes on it. MT-safe.
     **/
    void setLoadsWake(const std::function<void()>& wake);

    // Whether a request is still waiting or in a serviceLoads() that has not returned. Held loads
    // do not count.
    bool hasOutstandingLoads() const;

    /**
     * @brief Makes loads with descendants come in a chunk at a time: a serviceLoads() loads at most
     * payloads of the unloaded payloads its requests find, each on its own, and asks for the
     * descendants of each, and for the payloads past the chunk, as follow-up loads that later calls
     * take. Between chunks the stage is drawn and the loads can be cancelled or held. A follow-up
     * load belongs to the request it came from: cancelling that path cancels it. 0, the default,
     * loads every payload a batch finds with its descendants at once.
     **/
    void setLoadChunk(std::size_t payloads);

    /**
     * @brief Asked, with no lock held, before a serviceLoads() takes follow-up loads: while it returns
     * false they are held instead, and only loads asked for with requestLoad() are serviced. A
     * requestLoad() or releaseHeldLoads() makes the held loads pending again, and a cancel drops
     * them as it drops pending ones. The argument is true for the follow-ups of a request made
     * again while some of its loads were held, which asks to go past what held them.
     **/
    void setLoadAdmission(const std::function<bool(bool overridden)>& admit);

    void releaseHeldLoads();

    bool hasHeldLoads() const;

    /**
     * @brief The paths whose loads and unloads serviceLoads() committed since the last call, which
     * forgets them. A path loaded on its own holds no payload below it that is loaded yet.
     **/
    void takeCommittedLoads(PXR_NS::SdfPathVector* loaded,
                            PXR_NS::SdfPathVector* unloaded);

    // The paths takeCommittedLoads() would take, loads and unloads together, left for it to take.
    void getCommittedLoads(PXR_NS::SdfPathVector* paths) const;

    // Runs its argument with the owner's lock held, shared with other readers or exclusively.
    using LockedSection = std::function<void(const std::function<void()>&)>;

    /**
     * @brief Services every request pending: finds the payload layers under readLocked, opens them
     * with no lock held, then commits the batch under writeLocked with the layers already in the
     * registry, so that the lock is not held across file reads. A descendant load opens the nested
     * payloads its files author too, every variant's, so that its commit reads no file either.
     * Requests made meanwhile wait for the next call. Returns whether there was anything to service.
     *
     * Without cancelled the files open on the caller's thread. With it they open on a thread of
     * their own, and the call returns, committing nothing, as soon as cancelled() turns true, even
     * in the middle of a file: that thread finishes the file against state of its own.
     *
     * A sync while the files open may compose other payloads at the paths requested: a path is
     * committed only if its prim still names the payload files that were opened for it. USD takes
     * one load policy per LoadAndUnload, so a batch mixing own and descendant loads commits in two
     * calls. A prim whose payload file does not open stays unloaded and is reported by
     * getLoadFailures().
     *
     * A payload whose file, or a file it needs, is still open in a closed scene's layer that
     * SceneTeardown has yet to destroy, and has changed on disk since, stays unloaded and is asked
     * for again once SceneTeardown is idle: composing it would reuse that layer.
     **/
    bool serviceLoads(const LockedSection& readLocked,
                      const LockedSection& writeLocked,
                      const std::function<bool()>& cancelled = std::function<bool()>());

    /**
     * @brief What a batch commits along with its loads. Called once the batch's files are open,
     * with no lock held, with the load set the stage has once the batch commits. The function it
     * returns runs under writeLocked before the loads, in the same step, so a listener never sees
     * the loads without it; an empty one commits the loads alone. If the stage is synced again
     * after the call, the batch is put back to be serviced again rather than commit what was
     * prepared for a stack no longer applied.
     **/
    using LoadPreparer = std::function<std::function<void()>(const SceneLoadSetPtr& loadSet)>;

    bool serviceLoads(const LockedSection& readLocked,
                      const LockedSection& writeLocked,
                      const std::function<bool()>& cancelled,
                      const LoadPreparer& prepare);

    /**
     * @brief The payloads the stage includes, as a load set, with the masks it applies. Reads the
     * stage, so it is serialized as any read of getStage() is.
     **/
    SceneLoadSetPtr getLoadSet() const;

    /**
     * @brief Makes the stage include the payloads of loadSet, every one for a null set, with no
     * load request involved, and apply its masks, both within the payload's stage configuration
     * (SceneLoadSet::configure()). Returns whether anything was loaded, unloaded, populated, muted
     * or selected. For stages nothing requests loads on, such as query stages.
     *
     * stop is asked between the load edits; when it answers true the rest is left unapplied,
     * *stopped (when given) is set, and getAppliedLoadSet() is the load set the stage holds.
     **/
    bool applyLoadSet(const SceneLoadSetPtr& loadSet,
                      const std::function<bool()>& stop = std::function<bool()>(),
                      bool* stopped = nullptr);

    /**
     * @brief Makes the stage populate only the prims of masks' population mask, mute its layers
     * and select its variant fallbacks, leaving the payloads it includes as they are. Returns
     * whether the stage changed. Edits the stage, so it is serialized as any sync() is.
     **/
    bool applyMasks(const SceneLoadSet::Masks& masks);

    // The masks the stage applies, the stage configuration's combined with those asked for.
    const SceneLoadSet::Masks& getMasks() const;

    // The set the last applyLoadSet() was asked for, or the one the stage held when it was
    // stopped; null before any.
    const SceneLoadSetPtr& getAppliedLoadSet() const;

    struct LoadFailure {
        PXR_NS::SdfPath prim;
        std::string error;
    };

    // The prims whose last load failed. Asking again clears a prim's failure.
    std::vector<LoadFailure> getLoadFailures() const;

    // How many LoadAndUnload calls edited the stage. getEditCount() does not count them.
    U64 getLoadEditCount() const;

    // How many of the load edits applyLoadSet() made, which, unlike those of serviceLoads(), leave
    // no paths for takeCommittedLoads().
    U64 getLoadSetApplyCount() const;

    // How long the last serviced batch held writeLocked.
    double getLastLoadHoldMs() const;

    SceneStageSnapshot getSnapshot() const;

    /**
     * @brief Makes the stage compose what snapshot holds: sync() of its payload, its load set
     * applied, then its preview set or cleared. Returns true if anything was edited. A stage opened
     * with LoadNone reads no payload file the snapshot's set leaves out. Another stage composing the same
     * layers shares the write domain of the layers read from files (SceneWriteBarrier).
     **/
    bool syncTo(const SceneStageSnapshot& snapshot);

private:
    class OutsideEdits;

    // serviceLoads() for the masks a request left pending, taken as masks.
    bool serviceMasks(const SceneLoadSet::Masks& masks,
                      const LockedSection& readLocked,
                      const LockedSection& writeLocked,
                      const std::function<bool()>& cancelled,
                      const LoadPreparer& prepare);

    // Sets the population mask and mutes of masks combined with the stage configuration's and
    // keeps them for the fallbacks, without selecting any. *rewalk is set when every prim needs
    // its fallbacks selected again.
    bool setMasks(const SceneLoadSet::Masks& masks,
                  bool* rewalk);

    // Applies _config, just changed, under what the stage was asked for. Returns whether the
    // stage changed.
    bool applyConfig();

    // Unloads what the payloads loaded on request include outside those _config loads. Returns
    // whether anything was unloaded.
    bool applyConfigCeiling();

    // rules, the payloads requests loaded, within those _config loads.
    SceneLoadSetPtr capToConfig(const SceneLoadSetPtr& rules) const;

    // Selects the variant fallbacks of the prims at or below roots again. Returns whether any
    // selection changed.
    bool refreshFallbacks(const PXR_NS::SdfPathVector& roots);

    // What _root sublayers: the fallback selections, the projections, then composed.
    std::vector<std::string> getRootSubLayers(const std::vector<std::string>& composed) const;

    void syncProjections();

    // Whether a lens may resolve on the same stack: its map loaded since, or its failure forgotten.
    bool needsProjectionSync() const;

    // Under _loadMutex: moves the loads put off for a stale layer back to the pending ones once
    // SceneTeardown has gone idle. A newer request for a path wins.
    void takeReadyDeferredLoads();
    // Under _loadMutex.
    void releaseHeldLoadsLocked();

    enum PendingLoadEnum {
        ePendingLoadOwn,
        ePendingLoadWithDescendants,
        ePendingUnload
    };

    struct KindRequest {
        PXR_NS::TfToken kind;
        bool unload = false;
        // The payloads the request has asked for already.
        PXR_NS::SdfPathSet asked;
        // Whether a walk of it has loaded something, which makes the next walk a follow-up.
        bool followUp = false;
        // Made again while held: its follow-ups ask to go past what held them.
        bool overridden = false;
    };

    struct PreviewPrim {
        PXR_NS::SdfPath path;
        PXR_NS::GfMatrix4d parentToWorld;
        PXR_NS::GfMatrix4d worldToParent;
        bool resetsXformStack = false;
        PXR_NS::SdfAttributeSpecHandle op;
    };

    PXR_NS::SdfLayerRefPtr _root;
    // The strongest sublayer: the projection cameras the payload leaves for the stage to resolve.
    PXR_NS::SdfLayerRefPtr _projections;
    // Of what resolve() last authored into _projections, 0 for nothing.
    U64 _projectionsDigest = 0;
    // Stronger than _projections once a variant fallback is first set, and kept from then on:
    // the selections refreshFallbacks() authored. Not the session layer, which the stage has none
    // of, nor _root, whose prims clearPreviewTransforms() wipes.
    PXR_NS::SdfLayerRefPtr _fallbacks;
    std::map<PXR_NS::SdfPath, std::map<std::string, std::string>> _fallbackSelections;
    SceneLoadSet::Masks _masks;
    // The masks asked for, which _masks combines with _config's.
    SceneLoadSet::Masks _requestedMasks;
    // The payload's stage configuration (SceneOps::getStageConfig()), null for none.
    SceneLoadSetPtr _config;
    // Whether the payloads the stage includes follow a load set, the initial one or applyLoadSet()'s,
    // rather than load requests: a load set is applied anew under a new configuration, while the
    // requested loads can only be cut down to it.
    bool _loadSetDriven = true;
    std::vector<SceneProjectionCameras::Unresolved> _unresolvedProjections;
    LiveTextureSourceList _projectionLensMaps;
    std::vector<SceneLensMaps::Request> _pendingLensMaps;
    // SceneLensMapBake::getForgottenFailures() when the projections were last resolved.
    U64 _forgottenLensFailures = 0;
    // The layer a lineage (SceneLayerEntry::lineage) is composed through, and the payload's
    // layer whose content it holds.
    struct LineageLayer {
        U64 lineage = 0;
        PXR_NS::SdfLayerRefPtr layer;
        PXR_NS::SdfLayerRefPtr source;
    };

    PXR_NS::UsdStageRefPtr _stage;
    ScenePayload _payload;
    // The payload's layers' identifiers, strongest first.
    std::vector<std::string> _subLayerPaths;
    // What _root sublayers after _projections: _subLayerPaths with each lineage's layer swapped for
    // its LineageLayer.
    std::vector<std::string> _composedSubLayerPaths;
    std::vector<LineageLayer> _lineageLayers;
    SceneMetadata _metadata;
    PXR_NS::VtDictionary _expressionVariables;
    U64 _editCount = 0;
    // After _stage, so that it stops listening before the stage goes.
    std::unique_ptr<OutsideEdits> _outsideEdits;
    std::vector<PreviewPrim> _preview;
    std::vector<std::string> _previewRequested;
    U64 _previewGeneration = 0;

    // Guards the pending requests and the failures, and is never held across a stage operation.
    mutable std::mutex _loadMutex;
    std::map<PXR_NS::SdfPath, PendingLoadEnum> _pendingLoads;
    // The excluded subtrees of the pending loads with descendants that have any.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet> _pendingExclusions;
    // The load requests cancelled since the batch being serviced was taken, so that the batch does
    // not ask again for them; a cancel of every request sets the flag instead.
    PXR_NS::SdfPathSet _cancelledWhileServicing;
    bool _allCancelledWhileServicing = false;
    std::map<PXR_NS::SdfPath, KindRequest> _kindRequests;
    // The load kind requests the admission refused a follow-up walk, by root.
    std::map<PXR_NS::SdfPath, KindRequest> _heldKindRequests;
    std::map<PXR_NS::SdfPath, std::string> _loadFailures;
    bool _servicingLoads = false;
    bool _masksPending = false;
    SceneLoadSet::Masks _pendingMasks;
    // The loads put off for a stale layer, until SceneTeardown is idle.
    std::map<PXR_NS::SdfPath, PendingLoadEnum> _deferredLoads;
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet> _deferredExclusions;
    // The request each follow-up load came from, by the follow-up's path, pending or held.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> _loadOrigins;
    std::map<PXR_NS::SdfPath, PendingLoadEnum> _heldLoads;
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPathSet> _heldExclusions;
    std::function<bool(bool overridden)> _loadAdmission;
    // The requests made again while some of their follow-up loads were held.
    PXR_NS::SdfPathSet _overriddenLoads;
    std::size_t _loadChunk = 0;
    PXR_NS::SdfPathVector _committedLoads;
    PXR_NS::SdfPathVector _committedUnloads;
    struct DeferredLoadsWake;
    // Shared with the callback SceneTeardown runs once idle, which may outlive the stage.
    std::shared_ptr<DeferredLoadsWake> _deferredWake;
    std::atomic<U64> _loadEditCount { 0 };
    std::atomic<U64> _loadSetApplyCount { 0 };
    std::atomic<double> _lastLoadHoldMs { 0. };
    SceneLoadSetPtr _appliedLoadSet;
    std::vector<std::pair<std::string, PXR_NS::GfMatrix4d>> _previewDeltas;
    double _previewTimeCode = 0.;
};

/**
 * @brief The faces of the meshes at and below root as the stage composes them, loaded and active:
 * a native instance counts its prototype's and a point instancer each of its prototypes' once per
 * instance. Prototypes counts each prototype's faces by path, across calls on the same composition.
 * Stops early, with what it counted so far, once cancelled() turns true.
 **/
U64 sceneFacesUnder(const PXR_NS::UsdPrim& root,
                    std::map<PXR_NS::SdfPath, U64>* prototypes,
                    const std::function<bool()>& cancelled = std::function<bool()>());

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneStage_h

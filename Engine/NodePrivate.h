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

#ifndef NATRON_ENGINE_NODE_PRIVATE_H
#define NATRON_ENGINE_NODE_PRIVATE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Node.h"
#include "Timer.h" // gettimeofday()

#include "Engine/CacheRetention.h"
#include "Engine/EffectInstance.h"

#include <atomic>
#include <mutex>
#include <shared_mutex>

#include <QWaitCondition>
#include <QReadWriteLock>
#include <QMutex>

#include "Engine/Hash64.h"
#include "Engine/RenderContext.h"

#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

/*The output node was connected from inputNumber to this...*/
typedef std::multimap<NodeWPtr, int32_t, std::owner_less<NodeWPtr>> DeactivatedState;
typedef std::list<Node::KnobLink> KnobLinkList;
typedef std::vector<NodeWPtr> InputsV;

class MaskSelector
{
public:

    KnobBoolWPtr enabled;
    KnobChannelSelectWPtr channel;

    MaskSelector()
        : enabled()
        , channel()
    {
    }

    MaskSelector(const MaskSelector& other)
    {
        *this = other;
    }

    void operator=(const MaskSelector& other)
    {
        enabled = other.enabled;
        channel = other.channel;
    }
};

/**
 * @brief Where a layer/channel knob's list comes from: the present layers of one input
 * (kPreferredInput resolves to Node::getPreferredInput() at call time) or the project
 * registry. A property of the node kind, never persisted.
 **/
struct LayerKnobSource {
    static const int kPreferredInput = -2;

    // A weak back-reference to the knob this entry describes: the map this struct lives in
    // (Node::Implementation::layerKnobSources) is keyed by raw KnobI* for constant-time lookup
    // from an already-held KnobIPtr, but Node::getReferencedLayerIDs() must also walk every
    // entry without one, so it needs a way back to a lockable pointer.
    KnobIWPtr knob;

    int inputNb;
    LayerKnobSpec::RoleEnum role;

    // Set by Node::retargetLayerKnob() and Node::setLayerKnobDrivenByContainer(): the knob's
    // layer follows a container node's selection (RotoPaint's internal per-item and
    // global-merge nodes), so it is not an independent reference to the project layer registry.
    bool drivenByContainer;

    std::list<ImageLayerDesc> extraLayers;

    LayerKnobSource()
        : knob()
        , inputNb(kPreferredInput)
        , role(LayerKnobSpec::eRoleInputBound)
        , drivenByContainer(false)
        , extraLayers()
    {
    }

    LayerKnobSource(const KnobIPtr& knob_,
                    int inputNb_,
                    LayerKnobSpec::RoleEnum role_)
        : knob(knob_)
        , inputNb(inputNb_)
        , role(role_)
        , drivenByContainer(false)
        , extraLayers()
    {
    }
};

struct PyPlugInfo
{
    std::string pluginPythonModule; // the absolute filename of the python script

    //Set to true when the user has edited a PyPlug
    bool isPyPlug;
    std::string pyPlugID; //< if this is a pyplug, this is the ID of the Plug-in. This is because the plugin handle will be the one of the Group
    std::string pyPlugLabel;
    std::string pyPlugDesc;
    std::string pyPlugIconFilePath;
    std::list<std::string> pyPlugGrouping;
    int pyPlugVersion;

    PyPlugInfo()
    : isPyPlug(false)
    , pyPlugVersion(0)
    {

    }
};

struct FormatKnob
{
    KnobIntWPtr size;
    KnobDoubleWPtr par;
    KnobChoiceWPtr formatChoice;
};

// Weak, because the effect owns its knobs: a strong reference here would keep a knob alive past
// its effect, destroying it with no holder.
struct TransformInteractWeakKnobs {
    KnobDoubleWPtr translate;
    KnobDoubleWPtr rotate;
    KnobDoubleWPtr scale;
    KnobDoubleWPtr skewX;
    KnobDoubleWPtr skewY;
    KnobDoubleWPtr center;
};

struct Node::Implementation
{
    Q_DECLARE_TR_FUNCTIONS(Node)

public:
    Implementation(Node* publicInterface,
                   const AppInstancePtr& app_,
                   const NodeCollectionPtr& collection,
                   Plugin* plugin_)
        : _publicInterface(publicInterface)
        , group(collection)
        , precomp()
        , app(app_)
        , isPartOfProject(true)
        , knobsInitialized(false)
        , restoringKnobs(false)
        , inputsInitialized(false)
        , outputsMutex()
        , outputs()
        , guiOutputs()
        , inputsMutex()
        , inputs()
        , guiInputs()
        , effect()
        , hostedEffect(nullptr)
        , inputsComponents()
        , outputComponents()
        , inputsLabelsMutex()
        , inputLabels()
        , scriptName()
        , cacheID()
        , cacheIDClaimed(false)
        , nodeId()
        , deactivatedState()
        , activatedMutex()
        , activated(true)
        , plugin(plugin_)
        , pyPluginInfoMutex()
        , pyPlugInfo()
        , computingPreview(false)
        , previewThreadQuit(false)
        , computingPreviewMutex()
        , pluginInstanceMemoryUsed(0)
        , memoryUsedMutex()
        , mustQuitPreview(0)
        , mustQuitPreviewMutex()
        , mustQuitPreviewCond()
        , renderInstancesSharedMutex()
        , contentHashMutex()
        , contentHash(0)
        , baseContentHash(0)
        , nodeLinksMutex()
        , nodeLinks()
        , nodeSettingsPage()
        , nodeLabelKnob()
        , previewEnabledKnob()
        , templateDisplayKnob()
        , disableNodeKnob()
        , infoPage()
        , nodeInfos()
        , refreshInfoButton()
        , useFullScaleImagesWhenRenderScaleUnsupported()
        , forceCaching()
        , executionKnob()
        , hideInputs()
        , beforeFrameRender()
        , beforeRender()
        , afterFrameRender()
        , afterRender()
        , maskSelectors()
        , layerKnob()
        , layerKnobSpec()
        , layerKnobSources()
        , curveContext()
        , rotoContext()
        , trackContext()
        , imagesBeingRenderedMutex()
        , imagesBeingRenderedCond()
        , imagesBeingRendered()
        , supportedDepths()
        , isMultiInstance(false)
        , multiInstanceParent()
        , childrenMutex()
        , children()
        , multiInstanceParentName()
        , keyframesDisplayedOnTimeline(false)
        , lastRenderStartedMutex()
        , lastRenderStartedSlotCallTime()
        , renderStartedCounter(0)
        , executionCounts()
        , inputExecutionCounts(nullptr)
        , inputExecutionCountBlocks()
        , freshOutputStamps()
        , nodeIsDequeuing(false)
        , actionsQueued(false)
        , renderStartsHeldByEdits(0)
        , rendersLetThroughDequeue(0)
        , nodeIsDequeuingMutex()
        , nodeIsDequeuingCond()
        , nodeIsRendering(0)
        , renderHolders()
        , nodeIsRenderingMutex()
        , persistentMessage()
        , persistentMessageType(0)
        , persistentMessageMutex()
        , persistentMessageFromChannelSelector(false)
        , persistentMessageRenderSequence(0)
        , channelSelectorResolvedSequence(0)
        , dataKindConflictMessage()
        , contextCountWarningMessage()
        , contextCountWarningSequence(0)
        , guiPointer()
        , layoutMutex()
        , posX(0.)
        , posY(0.)
        , sizeW(0.)
        , sizeH(0.)
        , hasSizeSet(false)
        , userColorSet(false)
        , userColor { 0., 0., 0. }
        , overlayColorSet(false)
        , overlayColor { 0., 0., 0. }
        , knobGuiHeights()
        , nativeOverlays()
        , transformInteracts()
        , nodeCreated(false)
        , activationPending(false)
        , wasCreatedSilently(false)
        , paintStroke()
        , pluginsPropMutex()
        , pluginSafety(eRenderSafetyInstanceSafe)
        , currentThreadSafety(eRenderSafetyInstanceSafe)
        , currentSupportTiles(false)
        , currentSupportOpenGLRender(ePluginOpenGLRenderSupportNone)
        , currentSupportSequentialRender(eSequentialPreferenceNotSequential)
        , currentCanTransform(false)
        , currentCanInverseWarp(false)
        , draftModeUsed(false)
        , mustComputeInputRelatedData(true)
        , inputEditStamp(0)
        , inputRelatedDataRefreshedAt(0)
        , upstreamInputEditStamp(0)
        , upstreamInputEditStampEpoch(0)
        , upstreamInputEditStampComputing(false)
        , duringPaintStrokeCreation(false)
        , lastStrokeMovementMutex()
        , strokeBitmapCleared(false)
        , isBeingDestroyedMutex()
        , isBeingDestroyed(false)
        , inputModifiedRecursion(0)
        , inputsModified()
        , refreshIdentityStateRequestsCount(0)
        , isRefreshingInputRelatedData(false)
        , streamWarnings()
        , requiresGLFinishBeforeRender(false)
        , pluginOwnsChannelMask(false)
        , effectiveDataKindMutex()
        , effectiveDataKindCacheSet(false)
        , effectiveDataKindCache(eDataKindPolymorphic)
        , effectiveDataKindCacheAmbiguous(false)
        , effectiveDataKindCacheEpoch(0)
        , downstreamDataKindRequirements()
        , downstreamDataKindRequirementsEpoch(0)
    {
        ///Initialize timers
        gettimeofday(&lastRenderStartedSlotCallTime, 0);
    }

    void abortPreview_non_blocking();

    void abortPreview_blocking(bool allowPreviewRenders);

    bool checkForExitPreview();

    void setComputingPreview(bool v)
    {
        QMutexLocker l(&computingPreviewMutex);

        computingPreview = v;
    }

    void storeKnobLinksRecursive(const Serialization::GroupKnobSerialization& group,
                                 const std::map<std::string, std::string>& oldNewScriptNamesMapping);

    void restoreKnobLinksRecursive(const NodesList & allNodes,
                                   const KnobGroupPtr& group,
                                   const std::map<std::string, std::string>& oldNewScriptNamesMapping,
                                   bool throwOnFailure);

    void runOnNodeCreatedCB(bool userEdited);

    void runOnNodeDeleteCB();

    /**
     * @brief The output effect's render engine, or null when the effect is not an output or its
     * load threw before the engine was made.
     **/
    RenderEnginePtr renderEngine() const;

    void runOnNodeCreatedCBInternal(const std::string& cb, bool userEdited);

    void runOnNodeDeleteCBInternal(const std::string& cb);


    void appendChild(const NodePtr& child);

    void runInputChangedCallback(int index, const std::string& script);

    void onMaskSelectorChanged(int inputNb, const MaskSelector& selector);

    void notifyLayerReferencesChanged();

    /**
     * @brief Takes the lock render starts on this node take and reports whether a render already
     * holds it. An input edit decided and applied under the returned lock therefore either lands
     * before any render that could see it, or goes to the gui inputs for the renders to end. Hold
     * it only while writing the input arrays: nothing called under it may emit or call out.
     **/
    std::unique_lock<QMutex> lockRenderStarts(bool* rendering);

    /**
     * @brief lockRenderStarts() for an edit of the outputs, which an output whose input edit was
     * queued makes on this node whether or not a render holds this node too. Only a render holding
     * this node dequeues it, so the edit is queued only then: otherwise nothing would ever commit
     * it and the walks downstream, which read the committed outputs, would miss it for good.
     **/
    std::unique_lock<QMutex> lockOutputEditStarts(bool* queued);

    Node* _publicInterface;
    NodeCollectionWPtr group;
    PrecompNodeWPtr precomp;
    AppInstanceWPtr app; // pointer to the app: needed to access the application's default-project's format
    bool isPartOfProject;
    // Whether the reader's renders here may set or add the project format: false on a live
    // session peer that only replays the edits that made the reader or set its file.
    std::atomic<bool> setsProjectFormatFromReads { true };
    bool knobsInitialized;
    // Main thread only: set while fromSerialization() restores the knobs.
    bool restoringKnobs;
    bool inputsInitialized;
    mutable QMutex outputsMutex;
    NodesWList outputs, guiOutputs;
    // Under outputsMutex. Never cleared, so that a node still listing this one as an input after
    // the edges were dropped (a queued disconnect, a deactivated output) is not missed.
    bool everConnectedAsInput = false;
    mutable QMutex inputsMutex; //< protects guiInputs so the serialization thread can access them

    ///The  inputs are the ones used while rendering and guiInputs the ones used by the gui whenever
    ///the node is currently rendering. Once the render is finished, inputs are refreshed automatically to the value of
    ///guiInputs
    InputsV inputs, guiInputs;

    //to the inputs in a thread-safe manner.
    EffectInstancePtr effect;  //< the effect hosted by this node
    // Guards only the pointer: hashes are computed on worker threads while destroyNode() takes the
    // effect away. effectTeardownMutex cannot serve, as it is held across waits on render threads
    // that hash this node.
    mutable QMutex effectPointerMutex;

    EffectInstancePtr effectForWorker() const
    {
        QMutexLocker l(&effectPointerMutex);

        return effect;
    }

    void publishEffect(const EffectInstancePtr& newEffect)
    {
        QMutexLocker l(&effectPointerMutex);

        effect = newEffect;
    }

    ///The accepted components in input and in output of the plug-in
    ///These two are also protected by inputsMutex
    std::vector<std::list<ImageLayerDesc>> inputsComponents;
    std::list<ImageLayerDesc> outputComponents;
    mutable QMutex nameMutex;
    mutable QMutex inputsLabelsMutex;
    std::vector<std::string> inputLabels; // inputs name, protected by inputsLabelsMutex
    std::vector<std::string> inputHints; // protected by inputsLabelsMutex
    std::vector<bool> inputsVisibility; // protected by inputsMutex
    std::string scriptName; // node name internally and as visible to python

    // A UUID, not the script name: the caches are shared by every project in the process.
    std::string cacheID;
    bool cacheIDClaimed; // protected by nameMutex
    std::string nodeId; // protected by nameMutex
    std::string originTemplate; // protected by nameMutex, see Node::getOriginTemplate()
    std::string originNode; // protected by nameMutex
    DeactivatedState deactivatedState;
    // The node's Python object while it is deactivated, put back as is when it is activated again:
    // declaring it anew would make an object for every one of its parameters.
    PyObject* deactivatedPythonObject = nullptr; // main thread, owned reference
    std::string deactivatedPythonObjectName; // the fully qualified name it hung under
    // Set while a PythonDeclarationBatch is left to declare this created node's Python variable.
    bool pythonDeclarationDeferred = false; // main thread
    mutable QMutex activatedMutex;
    bool activated;
    Plugin* plugin; //< the plugin which stores the function to instantiate the effect
    mutable QMutex pyPluginInfoMutex;
    PyPlugInfo pyPlugInfo;
    bool computingPreview;
    bool previewThreadQuit;
    mutable QMutex computingPreviewMutex;
    size_t pluginInstanceMemoryUsed; //< global count on all EffectInstance's of the memory they use.
    QMutex memoryUsedMutex; //< protects _pluginInstanceMemoryUsed
    int mustQuitPreview;
    QMutex mustQuitPreviewMutex;
    QWaitCondition mustQuitPreviewCond;
    QMutex renderInstancesSharedMutex; //< see eRenderSafetyInstanceSafe in EffectInstance::renderRoI
    //only 1 clone can render at any time
    mutable QReadWriteLock contentHashMutex; //< protects contentHash, baseContentHash and hashNamespaces
    U64 contentHash; //< 0 until first computed
    U64 baseContentHash; //< contentHash without hashNamespaces folded; 0 until first computed
    HashNamespacesConstPtr hashNamespaces;

    // The hashes are recomputed lazily. Any thread marks the node by moving hashDirtyGeneration; a
    // recompute records the generation and the global hash epoch it started from, so an edit
    // landing during it leaves the node dirty. The node is dirty while either differs.
    std::atomic<U64> hashDirtyGeneration { 1 };
    std::atomic<U64> hashCleanGeneration { 0 };
    std::atomic<U64> hashCleanEpoch { 0 };
    // Set while a mark of this node waits for its dependents to be marked too.
    std::atomic<bool> hashDirtyQueued { false };
    const CacheRetentionSignalsPtr retentionSignals = std::make_shared<CacheRetentionSignals>();
    U64 hashFlushVisit = 0; //< the flush pass that last reached the node; only read and written under the flush mutex
    U64 hashFlushRootVisit = 0; //< the flush pass that last walked from the node's own mark; same locking
    U64 hashFlushLeafVisit = 0; //< the flush pass that last marked the node as a leaf; same locking
    U64 hashFlushDeferredVisit = 0; //< the flush pass whose leaf mark of the node left a walk from it owed to a later reach; same locking
    QMutex hashRecomputeMutex; //< serializes recomputes of this node; no other node's is taken under it

    // Read by every downstream walk, so the flag spares the lock when there are none.
    std::atomic<bool> hasOffGraphViewers { false };
    mutable std::mutex offGraphViewersMutex; //< protects offGraphViewers; no other lock is taken under it
    std::vector<NodeWPtr> offGraphViewers;

    mutable std::shared_mutex contextReadsMutex; //< protects the two below; no other lock is taken under it
    mutable U64 contextReadsGeneration = 0; //< the read-sets generation contextReads was computed at
    mutable RenderContextReadSetConstPtr contextReads;

    mutable std::mutex pathVariableFilesMutex; //< protects the two below; no other lock is taken under it
    mutable U64 pathVariableFilesGeneration = 0;
    mutable std::shared_ptr<const std::vector<KnobFileWPtr>> pathVariableFiles;

    mutable std::mutex keyOverlaysMutex; //< protects the two below; no other lock is taken under it
    mutable U64 keyOverlaysGeneration = 0;
    mutable Node::KeyOverlaysPtr keyOverlays;

    // The knob part of the content hash, memoized against the effect's knobs content generation.
    // Knobs that read another knob or a file are kept as live entries and hashed on every use.
    struct KnobsDigestEntry {
        std::string name;
        // Weak: the node outlives its effect, and a knob kept alive past its holder would still be
        // reached through expression rechecks with no effect to resolve against.
        KnobIWPtr liveKnob; //< null when hash below is memoized
        U64 hash;
        std::string hashNamespace; //< empty for a knob of the content hash
    };
    mutable QMutex overlayImageFrameMutex;
    OverlayImageFrameConstPtr overlayImageFrame;
    std::uint64_t overlayImageGeneration = 0;
    // Shared with the tokens, which can outlive the node.
    std::shared_ptr<std::atomic<int>> overlayImagePassesPending = std::make_shared<std::atomic<int>>(0);

    mutable QMutex knobsDigestMutex; //< protects the knobsDigest* fields
    mutable bool knobsDigestValid = false;
    mutable U64 knobsDigestGeneration = 0;
    mutable std::vector<KnobsDigestEntry> knobsDigestEntries; //< sorted by name
    mutable bool knobsDigestHasLiveEntries = false;
    mutable U64 knobsDigest = 0; //< valid when there are no live entries
    mutable bool knobsDigestHasExpression = false;
    mutable bool knobsDigestHasAnimation = false;
    mutable QMutex metadataReadersMutex; //< protects metadataReaders
    std::list<std::pair<KnobIWPtr, int>> metadataReaders;
    // One queued refresh serves every change made before it runs, so a burst of hash changes on a
    // render thread posts a single event.
    std::atomic<bool> metadataReadersRefreshRequested { false };
    std::atomic<U64> metadataRevision { 0 };
    mutable QMutex hashedMetadataSourcesMutex; //< protects the two fields below
    mutable U64 hashedMetadataSourcesGeneration = 0; //< 0 until filled, see KnobHelper::getHashedMetadataSourcesGeneration()
    mutable std::vector<NodeWPtr> hashedMetadataSources;
    mutable QMutex nodeLinksMutex; //< protects nodeLinks
    KnobLinkList nodeLinks; //< these point to the parents of the params links

    KnobPageWPtr nodeSettingsPage;
    KnobStringWPtr nodeLabelKnob;
    KnobBoolWPtr previewEnabledKnob;
    KnobBoolWPtr templateDisplayKnob;
    // Set while the group writes the knob itself, so the knob-changed handler neither clears the group again nor
    // renders the viewers the writer renders once.
    std::atomic<bool> templateDisplayApplying { false };
    KnobBoolWPtr disableNodeKnob;
    KnobIntWPtr lifeTimeKnob;
    KnobBoolWPtr enableLifeTimeKnob;
    KnobStringWPtr knobChangedCallback;
    KnobStringWPtr inputChangedCallback;
    KnobStringWPtr nodeCreatedCallback;
    KnobStringWPtr nodeRemovalCallback;
    KnobPageWPtr infoPage;
    KnobStringWPtr nodeInfos;
    KnobButtonWPtr refreshInfoButton;
    KnobBoolWPtr useFullScaleImagesWhenRenderScaleUnsupported;
    KnobBoolWPtr forceCaching;
    KnobChoiceWPtr executionKnob;
    mutable std::mutex forcedGpuFallbackMutex;
    std::string forcedGpuPlacementFallback;
    std::string forcedGpuRuntimeFallback;
    KnobBoolWPtr hideInputs;
    KnobStringWPtr beforeFrameRender;
    KnobStringWPtr beforeRender;
    KnobStringWPtr afterFrameRender;
    KnobStringWPtr afterRender;
    KnobDoubleWPtr mixWithSource;
    KnobButtonWPtr renderButton; //< render button for writers
    FormatKnob pluginFormatKnobs;
    std::map<int, MaskSelector> maskSelectors;
    KnobChannelSelectWPtr unPremultBySelector;
    KnobIWPtr layerKnob;
    LayerKnobSpec layerKnobSpec;
    std::map<const KnobI*, LayerKnobSource> layerKnobSources;
    RotoCurveContextPtr curveContext; //< valid when the node hosts Roto curves, see EffectInstance::getCurveContextKind()
    RotoContextPtr rotoContext; //< the same object as curveContext when that is a paint context, NULL otherwise
    TrackerContextPtr trackContext;
    mutable QMutex imagesBeingRenderedMutex;
    QWaitCondition imagesBeingRenderedCond;
    std::list<ImagePtr> imagesBeingRendered; ///< a list of all the images being rendered simultaneously
    std::list<ImageBitDepthEnum> supportedDepths;

    ///True when several effect instances are represented under the same node.
    bool isMultiInstance;
    NodeWPtr multiInstanceParent;
    mutable QMutex childrenMutex;
    NodesWList children;

    ///the name of the parent at the time this node was created
    std::string multiInstanceParentName;
    bool keyframesDisplayedOnTimeline;

    ///This is to avoid the slots connected to the main-thread to be called too much
    QMutex lastRenderStartedMutex; //< protects lastRenderStartedSlotCallTime & renderStartedCounter
    timeval lastRenderStartedSlotCallTime;
    int renderStartedCounter;
    std::atomic<int> executionCounts[2];

    struct InputExecutionCounts {
        explicit InputExecutionCounts(int n)
            : size(n)
            , counts(new std::atomic<int>[n]())
        {
        }

        const int size;
        const std::unique_ptr<std::atomic<int>[]> counts;
    };

    // Render threads read the counts with no lock, so a node gaining inputs publishes a larger block rather than
    // resizing one a reader may hold; the replaced blocks live as long as the node. Grown on the main thread only.
    std::atomic<InputExecutionCounts*> inputExecutionCounts;
    std::vector<std::unique_ptr<InputExecutionCounts>> inputExecutionCountBlocks;

    // Each holds the key of a (frame, time, view) the node's output was computed for (see
    // FrameRenderContext::noteFreshOutput()). Two keys sharing a slot overwrite each other, which can only miss a
    // fresh output, never invent one.
    static constexpr std::size_t kFreshOutputSlots = 8;
    std::atomic<std::uint64_t> freshOutputStamps[kFreshOutputSlots];

    ///True when the node is dequeuing the connectionQueue and no render should be started 'til it is empty
    bool nodeIsDequeuing;
    // An edit waits in a queue for the renders holding the node to end; protected by nodeIsDequeuingMutex
    bool actionsQueued;
    // Main-thread edits holding back render starts on other threads; protected by nodeIsDequeuingMutex
    int renderStartsHeldByEdits;
    // Above zero while a render started from a callback of the dequeue in progress runs: the dequeue
    // cannot end before that render does, so its threads do not wait for it. Protected by
    // nodeIsDequeuingMutex
    int rendersLetThroughDequeue;
    QMutex nodeIsDequeuingMutex;
    QWaitCondition nodeIsDequeuingCond;

    ///Counter counting how many parallel renders are active on the node
    int nodeIsRendering;
    // One entry per render counted in nodeIsRendering: the render passed to setNodeIsRendering(), by
    // address to find it again and weakly to ask whether it was aborted. Protected by
    // nodeIsRenderingMutex
    std::list<std::pair<const AbortableRenderInfo*, AbortableRenderInfoWPtr>> renderHolders;
    mutable QMutex nodeIsRenderingMutex;
    QString persistentMessage;
    int persistentMessageType;
    mutable QMutex persistentMessageMutex;

    // Whether persistentMessage was posted by Node::setChannelSelectorMessage(). Guarded by
    // persistentMessageMutex.
    bool persistentMessageFromChannelSelector;

    // The AbortableRenderInfo sequence number of the render that posted the channel-selector
    // message, 0 when it was posted outside a render. Guarded by persistentMessageMutex.
    U64 persistentMessageRenderSequence;

    // Renders created at or before this sequence number are older than the latest verdict that
    // the selected channels are present, so their failures are stale and are not posted.
    // Guarded by persistentMessageMutex.
    U64 channelSelectorResolvedSequence;

    // The text Node::refreshDataKindConflictMessage() last posted into persistentMessage, so it
    // can tell a stale diagnostic of its own from an unrelated message that has since replaced it.
    // Guarded by persistentMessageMutex.
    QString dataKindConflictMessage;

    // The text Node::setContextCountWarning() last posted into persistentMessage, empty when it
    // took it back, and the render sequence it was logged for. Guarded by persistentMessageMutex.
    QString contextCountWarningMessage;
    U64 contextCountWarningSequence;
    NodeGuiIWPtr guiPointer;

    // Node-graph layout, kept here so a headless session and a save off the main thread see it.
    // The GUI mirrors its own drags and resizes into these through the Node::setLayoutFromGui* calls.
    mutable QMutex layoutMutex;
    double posX, posY;
    double sizeW, sizeH;
    bool hasSizeSet;
    bool userColorSet;
    double userColor[3];
    bool overlayColorSet;
    double overlayColor[3];
    std::map<std::string, int> knobGuiHeights;
    std::list<HostOverlayKnobsPtr> nativeOverlays;
    std::list<TransformInteractWeakKnobs> transformInteracts;
    bool nodeCreated;
    // Set while load() has not yet announced the node to its group, which then does not track it.
    bool activationPending;
    bool wasCreatedSilently;
    RotoDrawableItemWPtr paintStroke;

    // These are dynamic props
    mutable QMutex pluginsPropMutex;
    RenderSafetyEnum pluginSafety, currentThreadSafety;
    bool currentSupportTiles;
    PluginOpenGLRenderSupport currentSupportOpenGLRender;
    SequentialPreferenceEnum currentSupportSequentialRender;
    bool currentCanTransform;
    bool currentCanInverseWarp;
    bool draftModeUsed, mustComputeInputRelatedData;
    // Main thread only. An edit of this node (its inputs, or the metadata it derives from them)
    // leaves every node below it dirty: a node is dirty while an edit stamp upstream of it is
    // later than its last refresh. The newest stamp upstream is memoized until an edit or a
    // connection upstream drops it, or a graph change the memos cannot tell the reach of drops all.
    U64 inputEditStamp, inputRelatedDataRefreshedAt;
    mutable U64 upstreamInputEditStamp, upstreamInputEditStampEpoch;
    mutable bool upstreamInputEditStampComputing;
    bool duringPaintStrokeCreation; // protected by lastStrokeMovementMutex
    mutable QMutex lastStrokeMovementMutex;
    bool strokeBitmapCleared;

    mutable QMutex isBeingDestroyedMutex;
    bool isBeingDestroyed;
    // The app whose fetches are held off since destroyNode began, until the node has left the graph.
    const AppInstance* teardownApp = nullptr;
    NodeRenderWatcherPtr renderWatcher;
    // Held by the blocking quit/abort while they use the effect, which may run on any watcher thread
    // listing this node, and while the effect is detached: the effect cannot be freed under them.
    QMutex effectTeardownMutex;
    // effect's pointer, for threads that only compare it: they must not read the shared_ptr that
    // teardown swaps out, and taking effectTeardownMutex could wait on a render they are part of.
    std::atomic<const EffectInstance*> hostedEffect;
    /*
       Used to block render emitions while modifying nodes links
       MT-safe: only accessed/used on main thread
     */
    int inputModifiedRecursion;
    std::set<int> inputsModified;

    //For readers, this is the name of the views in the file
    std::vector<std::string> createdViews;

    //To concatenate calls to refreshIdentityState, accessed only on main-thread
    int refreshIdentityStateRequestsCount;
    int isRefreshingInputRelatedData; // only used by the main thread
    std::map<Node::StreamWarningEnum, QString> streamWarnings;

    // Some plug-ins (mainly Hitfilm Ignite detected for now) use their own OpenGL context that is sharing resources with our OpenGL contexT.
    // as a result if we don't call glFinish() before calling the render action, the plug-in context might use textures that were not finished yet.
    bool requiresGLFinishBeforeRender;

    // True for plug-ins whose R/G/B/A quad is not a per-channel mask (DenoiseSharpen collapses
    // R/G/B into one flag, ClipTest ORs the selection into a zebra decision): adoptChannelQuad()
    // leaves their quad alone instead of forcing it.
    bool pluginOwnsChannelMask;

    // Cache for Node::getEffectiveOutputDataKind(): only ever populated for nodes whose
    // declared output kind is eDataKindPolymorphic, since a non-polymorphic node's kind is a
    // constant-time lookup that needs no caching. Invalidated by Node::onInputChanged().
    mutable QMutex effectiveDataKindMutex;
    mutable bool effectiveDataKindCacheSet;
    mutable DataKindEnum effectiveDataKindCache;
    mutable bool effectiveDataKindCacheAmbiguous;
    // The data-kind cache epoch the cache above was stored under (see Node.cpp).
    mutable U64 effectiveDataKindCacheEpoch;

    // What Node::collectDownstreamDataKindRequirement() turns each starting constraint into. Without
    // it every node of a chain re-walks everything below it, so resolving a chain after an edit
    // costs the square of its length. Guarded by effectiveDataKindMutex and dropped with the cache
    // above.
    struct DownstreamDataKindRequirement {
        DataKindEnum fromKind;
        bool fromAmbiguous;
        DataKindEnum kind;
        bool ambiguous;
    };
    mutable std::vector<DownstreamDataKindRequirement> downstreamDataKindRequirements;
    mutable U64 downstreamDataKindRequirementsEpoch;

    // Node::recordGeometryOutput(): held weakly so the summary never keeps an evicted detail alive.
    mutable std::mutex geometrySummaryMutex;
    std::weak_ptr<const GeoDetail> summarisedDetail;
    GeoGroupSummaryConstPtr geometrySummary;
};


NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_NODE_PRIVATE_H

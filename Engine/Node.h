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

#ifndef NATRON_ENGINE_NODE_H
#define NATRON_ENGINE_NODE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <bitset>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
#include <QMetaType>
#include <QObject>
CLANG_DIAG_ON(deprecated)
#include <QMutex>

#include "Engine/AppManager.h"
#include "Engine/CacheEntryHolder.h"
#include "Engine/EffectInstance.h" // for LayerKnobSpec::RoleEnum
#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Markdown.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"
#include "Global/KeySymbols.h"

#include "Serialization/SerializationFwd.h"

#define NATRON_PARAMETER_PAGE_NAME_EXTRA "Node"
#define NATRON_PARAMETER_PAGE_NAME_INFO "Info"


#define kDisableNodeKnobName "disableNode"
#define kLifeTimeNodeKnobName "nodeLifeTime"
#define kEnableLifeTimeNodeKnobName "enableNodeLifeTime"
#define kUserLabelKnobName "label"
#define kEnableMaskKnobName "enableMask"
#define kEnableInputKnobName "enableInput"
#define kMaskChannelKnobName "maskChannel"

// The host-owned "(Un)premult by" channel selector, and the plug-in-declared bool and choice
// it stands in for (openfx-misc's ofxsPremultDescribeParams()), which it switches off.
#define kUnPremultByKnobName "hostUnPremultBy"
#define kUnPremultByKnobLabel "(Un)premult by"
#define kUnPremultByPluginKnobName "unPremultBy"
#define kUnPremultByChannelPluginKnobName "unPremultByChannel"
#define kInputChannelKnobName "inputChannel"
#define kEnablePreviewKnobName "enablePreview"
#define kTemplateDisplayKnobName "templateDisplay"
#define kNodeParamChannelSet "channels"
#define kNodeParamChannelSetLabel "Channels"
#define kNodeParamLayerSelect "layer"
#define kNodeParamLayerSelectLabel "Layer"
#define kNodeParamLayerSeparator "layerSeparator"

#define kOfxMaskInvertParamName "maskInvert"
#define kOfxMixParamName "mix"

#define kReadOIIOAvailableViewsKnobName "availableViews"
#define kWriteParamViews "views"

NATRON_NAMESPACE_ENTER

/**
 * @brief The content of the knobs given a hash namespace (KnobI::setHashNamespace()), on a node
 * and everything upstream of it. Those knobs stay out of the knobs' digest; the content hash folds
 * the whole table instead, except on an effect that consumes it
 * (EffectInstance::consumesHashNamespaces()), as USDRender folds only the namespaces of the
 * renderer it renders with. An edit to one then re-keys every node but those.
 *
 * Scopes are render settings prims, by path. An entry merges the digests of every node that
 * authors the namespace on that prim, from upstream down.
 **/
struct HashNamespaces {
    struct Scope {
        std::map<std::string, U64> digests; //< by namespace
        std::string defaultRenderer; //< the renderer the strongest node names, empty if none
        bool settled = false; //< when uncertain, whether a node over all of it named the renderer
    };

    std::map<std::string, Scope> scopes; //< by path
    std::string active; //< the scope the strongest node makes the stage's active one, empty if none
    // The stage may hold render settings the table does not track (a file's), or inputs disagree
    // on a renderer or the active prim: only the settled scopes and active prim are known.
    bool uncertain = false;
    bool activeSettled = false; //< when uncertain, whether a node over all of it made active the active prim

    // Whatever its path or authoring node, a render settings prim's opinions come from the nodes
    // that may author them (EffectInstance::mayAuthorRenderSettingsScope()): a digest of those
    // nodes' content, including their namespaced knobs, and of how they are connected, from
    // upstream down. Equal digests mean equal opinions, at every time when not time varying,
    // so a summary of the settings is keyed on it without evaluating the stage. Left out of
    // appendAll(): it only folds content the base hashes already hold.
    U64 settingsScope = 0;
    bool settingsScopeTimeVarying = false; //< a node in it is animated, has a lifetime or reads files
    // A node in it has expressions, which may read anything, so the digest does not settle it.
    bool settingsScopeUncertain = false;

    // Every scope, namespace and renderer.
    void appendAll(ContentHasher& h) const;
    // Marks the table uncertain and nothing in it settled.
    void unsettle();
};

typedef std::shared_ptr<const HashNamespaces> HashNamespacesConstPtr;

/**
 * @brief The knobs one transform interact drives, each null where the node passed none.
 **/
struct TransformInteractKnobs {
    KnobDoublePtr translate;
    KnobDoublePtr rotate;
    KnobDoublePtr scale;
    KnobDoublePtr skewX;
    KnobDoublePtr skewY;
    KnobDoublePtr center;

    bool isEmpty() const;
    bool contains(const KnobI* knob) const;
};

class Node
    : public QObject
    , public std::enable_shared_from_this<Node>
    , public CacheEntryHolder
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    struct Implementation;

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>
    Node(const AppInstancePtr& app,
         const NodeCollectionPtr& group,
         Plugin* plugin);

public:
    virtual ~Node();

    NodeCollectionPtr getGroup() const;

    /**
     * @brief Returns true if this node is a "user" node. For internal invisible node, this would return false.
     * If this function returns false, the node will not be serialized.
     **/
    bool isPartOfProject() const;

    bool setsProjectFormatFromReads() const;

    const Plugin* getPlugin() const;

    /**
     * @brief Used internally when instantiating a Python template, we first make a group and then pass a pointer
     * to the real plugin.
     **/
    void switchInternalPlugin(Plugin* plugin);

    void setPrecompNode(const PrecompNodePtr& precomp);
    PrecompNodePtr isPartOfPrecomp() const;

    /**
     * @brief Creates the EffectInstance that will be embedded into this node and set it up.
     * This function also loads all parameters. Node connections will not be setup in this method.
     **/
    void load(const CreateNodeArgs& args);

    void initNodeScriptName(const Serialization::NodeSerialization* serialization, const QString& fixedName);

    ///Set values for Knobs given their serialization
    void setValuesFromSerialization(const CreateNodeArgs& args);

    ///to be called once all nodes have been loaded from the project or right away after the load() function.
    ///this is so the child of a multi-instance can retrieve the pointer to it's main instance
    void fetchParentMultiInstancePointer();

    /// Creates the curve context EffectInstance::getCurveContextKind() asks for, if any
    void createRotoContextConditionnally();

    void createTrackerContextConditionnally();

    ///function called by EffectInstance to create a knob
    template <class K>
    std::shared_ptr<K> createKnob(const std::string &description,
                                    int dimension = 1,
                                    bool declaredByPlugin = true)
    {
        return appPTR->getKnobFactory().createKnob<K>(getEffectInstance(), description, dimension, declaredByPlugin);
    }

    /// This cannot be done in fromSerialization as to call this all the nodes in the project must have
    /// been loaded first.
    void storeKnobsLinks(const Serialization::NodeSerialization& serialization,
                         const std::map<std::string, std::string>& oldNewScriptNamesMapping);

    // Once all nodes are created, we can restore the links that were previously saved by storeKnobsLinks()
    void restoreKnobsLinks(const NodesList & allNodes,
                           const std::map<std::string, std::string>& oldNewScriptNamesMapping,
                           bool throwOnFailure);

    void restoreUserKnobs(const Serialization::NodeSerialization& serialization);

    /**
     * @brief Fills serialization with everything a project file saves for this node and, for a
     * group or a multi-instance node, the nodes it holds. The node's own input connections are
     * left out unless serializeInputs is set.
     **/
    void toSerialization(Serialization::NodeSerialization* serialization,
                         bool serializeInputs = true) const;

    /**
     * @brief Restores the knobs, roto and tracker data and user knobs saved in serialization
     * onto this already created node.
     **/
    void fromSerialization(const Serialization::NodeSerialization& serialization,
                           bool updateKnobGui = false);

    /**
     * @brief Whether fromSerialization() is restoring the knobs, so a value change comes from the
     * saved state rather than an edit. Main thread only.
     **/
    bool isRestoringKnobs() const;

    enum PresetApplyModeEnum {
        // A preset file. Knobs it leaves out are reset. The label, the sublabel, the disable
        // switch, a reader's or writer's file paths, the roto shapes and tracks and the node's
        // own user knobs are not the preset's: they keep their value, animation, expressions
        // and links whatever the preset holds for them.
        ePresetApplyModePreset,

        // A toSerialization() snapshot of this node. A knob it leaves out was at its default
        // when it was taken, which makes every one of them a reset, roto shapes and tracks included.
        ePresetApplyModeSnapshot
    };

    /**
     * @brief Makes this node match a sparse serialization, where fromSerialization() only
     * writes what serialization holds over the node's current state. Every persistent plug-in
     * knob loses its expression, links and animation, and the ones absent from serialization
     * return to their defaults (with the exceptions of mode). Expressions and links in
     * serialization are restored against the project's nodes. The node's own user knobs are
     * kept; the ones serialization creates are appended to createdUserKnobs, for undo to remove
     * with deleteUserKnobs().
     **/
    void applyPresetSerialization(const Serialization::NodeSerialization& serialization,
                                  PresetApplyModeEnum mode,
                                  std::list<KnobIPtr>* createdUserKnobs);

    /**
     * @brief Deletes those of knobs that are still user knobs of this node and rebuilds the
     * user pages of its settings panel.
     **/
    void deleteUserKnobs(const std::list<KnobIWPtr>& knobs);

    void setPagesOrder(const std::list<std::string>& pages);

    std::list<std::string> getPagesOrder() const;

    bool isNodeCreated() const;

    bool isGLFinishRequiredBeforeRender() const;

    void refreshAcceptedBitDepths();

    /**
     * @brief Quits any processing on going on this node, this call is non blocking
     **/
    void quitAnyProcessing_non_blocking();
    void quitAnyProcessing_blocking(bool allowThreadsToRestart);

    /**
     * @brief Returns true if all processing threads controlled by this node have quit
     **/
    bool areAllProcessingThreadsQuit() const;

    /* @brief Similar to quitAnyProcessing except that the threads aren't destroyed
     * This is called when a node is deleted by the user
     */
    void abortAnyProcessing_non_blocking();

    /*Never call this yourself. This is needed by OfxEffectInstance so the pointer to the live instance
     * is set earlier.
     */
    void setEffect(const EffectInstancePtr& liveInstance);

    EffectInstancePtr getEffectInstance() const;

    /**
     * @brief getEffectiveOutputDataKind(), or empty if the node has no effect yet or its kind is
     * ambiguous. A pass-through such as a Dot or a Group reports the kind flowing through it.
     **/
    std::optional<DataKindEnum> getOutputDataKindIfKnown() const;

    /**
     * @brief Whether effect is this node's effect, or whether it still has one, without racing the
     * teardown that detaches it. A node kept alive past its teardown no longer has one.
     **/
    bool hostsEffect(const EffectInstance* effect) const;
    bool hasEffectAttached() const;

    /**
     * @brief Returns true if the node is a multi-instance node, that is, holding several other nodes.
     * e.g: the Tracker node.
     **/
    bool isMultiInstance() const;

    NodePtr getParentMultiInstance() const;

    ///Accessed by the serialization thread, but mt safe since never changed
    std::string getParentMultiInstanceName() const;

    void getChildrenMultiInstance(NodesList* children) const;

    /**
     * @brief The key the node's cached results are stored under: its content hash, so nodes in
     * the same state share their cache entries whatever their name, age or project. A hash
     * marked dirty is recomputed first, after the dirty hashes it folds in. MT-safe.
     **/
    U64 getHashValue() const;

    /**
     * @brief Hash of what the node renders: plug-in identity, render-affecting knob values,
     * inputs' content hashes and the project's render settings. Equal state gives an equal
     * hash whatever the node's name or age. Recomputed first if it is dirty. MT-safe.
     **/
    U64 getContentHash() const;

    /**
     * @brief The content hash as last computed, dirty or not: reading it recomputes nothing.
     **/
    U64 getStoredContentHash() const;

    /**
     * @brief The stored content hash without the HashNamespaces folded in, which is what a
     * downstream node folds of its inputs: their namespaces reach it through its own table instead,
     * so an effect consuming them sees only the ones it folds itself.
     **/
    U64 getStoredBaseContentHash() const;

    /**
     * @brief The content hash with each connected input folded in as inputHash gives it instead of
     * by its stored hash, so a caller can ask what the node's hash would be over other input
     * hashes. Refreshes the dirty hashes first; inputHash runs with hash recomputation suspended,
     * so the hashes it reads are the stored ones. MT-safe.
     **/
    U64 computeContentHashOverInputs(const std::function<U64(const Node&)>& inputHash) const;

    /**
     * @brief Digest of the render-hashed knobs by name, memoized until the effect's knobs content
     * generation moves. hasExpression is set if any knob, hashed or not, has an expression.
     * Scene nodes key their memoized layer on it (SceneLayerMemo): unlike the content hash, it
     * does not move when an input changes. hasLiveOrAnimated, when given, is set if a hashed knob
     * is animated or reads another knob or a file.
     **/
    U64 getKnobsContentDigest(bool* hasExpression,
                              bool* hasLiveOrAnimated = nullptr) const;

    /**
     * @brief Digest of the knobs with a hash namespace, which getKnobsContentDigest() leaves out,
     * by namespace. Empty when the node has none.
     **/
    std::map<std::string, U64> getKnobsNamespaceDigests() const;

    /**
     * @brief The node's and its inputs' namespaced knobs as of the last content hash computation
     * (see HashNamespaces). Null before the first, when the node outputs no scene and no input
     * has a table, or when the effect consumes them (EffectInstance::consumesHashNamespaces()).
     **/
    HashNamespacesConstPtr getHashNamespaces() const;

    /**
     * @brief Sets hash to the content hash and returns true if it is up to date, and returns false
     * if it is dirty: unlike getHashValue(), it never recomputes, so a caller that only looks at a
     * node does not make an edit rehash it.
     **/
    bool getHashValueIfUpToDate(U64* hash) const;

    /**
     * @brief Whether this thread is inside a hash computation, where a hash read gets the stored
     * hash and never recomputes.
     **/
    static bool isHashComputeInProgress();

    /**
     * @brief A count that moves whenever the hash is marked dirty, by an edit of this node or of
     * anything it folds in, after applying the marks queued so far. A result derived from what
     * the hash covers may be stored under the hash only if this count, read before the hash,
     * is the same afterwards: a hash read once cannot tell that an input changed and changed back
     * during the derivation. MT-safe.
     **/
    U64 getHashMarkCount() const;

    /**
     * @brief Marks the hash for a recompute on its next read, and with it the hashes of every
     * node that folds this one in. Callable from any thread, under any lock: the nodes downstream
     * are marked before the next hash read on any thread.
     **/
    void markHashDirty();

    /**
     * @brief Marks every node's hash dirty, for changes to state all of them fold in, such as
     * the project's render settings. Lock-free.
     **/
    static void invalidateAllHashes(const char* reason = "invalidateAllHashes",
                                    const KnobI* knob = 0);

    /**
     * @brief Called with every move of a hash mark count: a node's own mark (`node` the node
     * marked), a mark reaching it from upstream, or a move of the count all nodes share (`node`
     * null). `knob` is the knob whose change marked, when known, and is only valid during the
     * call. Calls are serialized, from whichever thread marks; the trace must not mark. An empty
     * function removes it. For tests.
     **/
    typedef std::function<void(const Node* node, const char* reason, const KnobI* knob)> HashMarkTrace;
    static void setHashMarkTraceForTesting(const HashMarkTrace& trace);

    /**
     * @brief Keeps a callback of observeHashMarks() registered. Destroy it on the main thread, in
     * the callback itself if need be: the callback does not run again once this returns, even if
     * a delivery is already posted.
     **/
    class HashMarkObserver {
    public:
        ~HashMarkObserver();

        HashMarkObserver(const HashMarkObserver&) = delete;
        HashMarkObserver& operator=(const HashMarkObserver&) = delete;

    private:
        friend class Node;

        typedef std::shared_ptr<const std::function<void()>> CallbackPtr;

        explicit HashMarkObserver(const CallbackPtr& callback);

        CallbackPtr _callback;
    };

    /**
     * @brief Calls callback on the main thread, from its event loop, after any hash of the process
     * is marked dirty, however many marks came since the last call. Main thread only: returns null
     * elsewhere, without a QCoreApplication, or for an empty callback.
     *
     * It hears every mark rather than those of chosen nodes because an edit marks only the edited
     * node: the nodes downstream are marked by the next hash read, which may never come. The
     * callback compares the hashes of the nodes it cares about, and those reads mark what the edit
     * reaches. The same goes for invalidateAllHashes(): it moves an epoch that every hash read
     * checks, so no node has to be walked to be told.
     *
     * - Marking: any thread, under any lock. A mark sets a flag and, if it was clear, posts one
     *   event; the only lock is Qt's own, on the event queue. Without an observer it only loads
     *   an atomic flag.
     * - No mark is lost: a mark is complete, down to its place in the queue of nodes to walk from,
     *   before it sets the flag, and a delivery clears the flag before it calls back. A mark
     *   that finds the flag set is therefore seen by the hash reads of the delivery to come, and
     *   any other posts a new one. A delivery may find nothing changed.
     * - Registering: read the hashes to compare with after this returns. A mark that found no
     *   observer is seen by those reads.
     * - Removal and node destruction: a mark touches neither observers nor callbacks, only a
     *   relay that is never destroyed, and the event names no node. The callback must hold its
     *   nodes weakly, or otherwise know that they are alive.
     * - Without a running event loop, as while a background render blocks the main thread, a
     *   single event waits, however many marks come. A caller that cannot wait compares the hashes
     *   itself.
     *
     * A callback that marks is called again, so it must not mark every time. One that runs a
     * nested event loop may be re-entered.
     **/
    static std::unique_ptr<HashMarkObserver> observeHashMarks(const std::function<void()>& callback);

    /**
     * @brief Called by every input edit, and by the dequeue that applies queued ones, once it has
     * decided whether to queue (`queued`: a render holds the node) and before it applies, with
     * render starts on `node` locked out: the hook must not start a render on that node or wait
     * for one to start. An empty function removes it. For tests.
     **/
    typedef std::function<void(const Node* node, bool queued)> InputEditHook;
    static void setInputEditHookForTesting(const InputEditHook& hook);

    /**
     * @brief Marks the hash dirty and recomputes it now. Returns true if it changed.
     **/
    bool refreshHashNow();

    /**
     * @brief Called by the effect when the content of knob may have changed; see
     * KnobHolder::onKnobContentChanged().
     **/
    void onKnobContentChanged(const KnobI* knob);

    /**
     * @brief The render context variables this node's output can depend on: what its own
     * knobs' read sources and getExtraContextReads() name, and the same for every node it
     * reads, through inputs and through expressions and links, less, for an input, the variables
     * the effect sets on it under every context (see
     * EffectInstance::getOverriddenContextVariables()). Nodes reading each other in a cycle get the
     * least sets satisfying this for each of them. Memoized until the next
     * invalidateRenderContextReads(), which every hash mark raises. MT-safe.
     **/
    RenderContextReadSetConstPtr getUpstreamContextReadSet() const;

    /**
     * @brief The file knobs whose value spells a project variable (see
     * KnobFile::spellsPathVariables()) of this node and of every node its read-set folds in (see
     * getContextReadSuccessors()), whose files a render under a context setting that variable
     * reads at another path. Memoized until the next invalidateRenderContextReads(). MT-safe.
     **/
    std::shared_ptr<const std::vector<KnobFileWPtr>> getUpstreamPathVariableFiles() const;

    /**
     * @brief An input whose effect gives it a context to key by (see
     * EffectInstance::getInputContextForKey()).
     **/
    struct KeyOverlay {
        NodeWPtr node;
        int inputNb = -1;
    };
    typedef std::shared_ptr<const std::vector<KeyOverlay>> KeyOverlaysPtr;

    /**
     * @brief The nearest inputs, of this node and of the nodes its read-set folds in (see
     * getContextReadSuccessors()), whose effect gives a context to key by, nothing beyond them
     * being walked. Each is kept only when the effect sets a project variable there that the input
     * reads and a file path upstream of the input spells a project variable, or when the input has
     * such inputs of its own: the files read at another path than the project's then key this
     * node's output. The members of a cycle share one list. Memoized until the next
     * invalidateRenderContextReads(). MT-safe.
     **/
    KeyOverlaysPtr getUpstreamKeyOverlays() const;

    /**
     * @brief Context variables the node reads that no knob source reports. Defaults to the
     * effect's EffectInstance::getExtraContextReads().
     **/
    virtual RenderContextReadSet getExtraContextReads() const;

    /**
     * @brief True unless the knobs were last seen without any expression. Cheap.
     **/
    bool mayHaveKnobExpressions() const;

    /**
     * @brief Registers knob's expression at dimension as reading this node's output metadata:
     * this node's hash dependents then include the knob's node, and a change of this node's
     * metadata refreshes the expression. Registered by KnobI::addMetadataDependency().
     **/
    void addMetadataReader(const KnobIPtr& knob, int dimension);
    void removeMetadataReader(const KnobI* knob, int dimension);

    /**
     * @brief The live expression knobs, with their dimension, that read this node's metadata.
     **/
    void getMetadataReaders(std::list<std::pair<KnobIPtr, int>>* readers) const;

    /**
     * @brief True if knob's metadata reads fold into this node's hash: a viewer's knobs all, any
     * other node's render-hashed ones.
     **/
    bool knobMetadataReadsFoldIntoHash(const KnobI& knob) const;

    /**
     * @brief True if this node's hash folds, directly or through other nodes' hashes, node's hash
     * or the content hash of knob's dimension. Either target may be null.
     **/
    bool hashDependsOn(const Node* node, const KnobI* knob, int dimension) const;

    /**
     * @brief Called when this node's hash moved, which its output metadata may follow. Drops the
     * readers' cached expression results and moves the content hashes of those on other nodes
     * now, and has the main thread evaluate them as changed. Callable from any thread.
     **/
    void onMetadataMayHaveChanged();

    /**
     * @brief Called when this node's output metadata was invalidated or refreshed under the same
     * hash. As onMetadataMayHaveChanged(), but moves the metadata revision first, so that the
     * content hashes of all the readers, this node's knobs included, move with it. Every node
     * downstream, whose hash does not move either, has its cached metadata dropped and its
     * revision and readers moved the same way.
     **/
    void onMetadataChangedUnderSameHash();

    /**
     * @brief Moved by onMetadataChangedUnderSameHash() on this node or on one upstream of it; the
     * content hash of an expression reading
     * this node's metadata folds it. Zero until then.
     **/
    U64 getMetadataRevision() const;

    /**
     * @brief True when the project frame range is part of this node's content hash: the effect
     * reads it, or an expression on one of its render-hashed knobs can.
     **/
    bool dependsOnProjectFrameRange() const;

    virtual std::string getCacheID() const OVERRIDE FINAL;

    /**
     * @brief Takes the cache ID saved with the node unless a live node of any project holds it.
     **/
    void adoptSerializedCacheID(const std::string& cacheID);

    /**
     * @brief The node's persistent ID: 32 lowercase hex characters, made when the node is created
     * and kept by saving and loading its project. A paste, a duplicate or an import makes a new
     * node, with a new ID. Unlike the cache ID it is unique within one project only, and
     * opening a project twice gives both copies the same IDs.
     **/
    std::string getNodeId() const;

    static bool isValidNodeId(const std::string& id);

    /**
     * @brief While its project loads, gives the node the ID saved with it. An ID that another
     * node of the project holds, or a malformed one, is not taken: the node keeps the ID it was
     * created with and the project gets a load warning. Does nothing outside a project load.
     **/
    void restoreSerializedNodeId(const std::string& id);

    /**
     * @brief Gives the node the ID id, at any time. Refused, leaving the node's ID as it was and
     * saying why in refusal, when id is malformed or another node of the project holds it.
     **/
    bool adoptNodeId(const std::string& id, QString* refusal);

    /**
     * @brief The template import the node came from, by its key in the project's template list,
     * and the ID of the node in that template; both empty for a node the artist made. Saved with
     * the project and the clipboard, never with a preset. MT-safe.
     **/
    std::string getOriginTemplate() const;
    std::string getOriginNode() const;
    void setOrigin(const std::string& templateKey, const std::string& templateNodeId);

    /**
     * @brief Takes the origin saved with the node. A project load always does; a paste or a
     * duplicate does only when no other active node of the project has that origin, so the copy of
     * a template node is the artist's own node and the template keeps merging into the original.
     * A node pasted from another shot keeps its origin, so a merge given that template's base
     * still finds it.
     **/
    void restoreSerializedOrigin(const std::string& templateKey, const std::string& templateNodeId);

    /**
     * @brief Exchanges the persistent IDs and origins of a and b, which must belong to the same
     * project. Group from selection and ungroup make copies of the nodes they move, and the copies
     * take over the originals' identities so a template merge still finds them.
     **/
    static void swapIdentity(const NodePtr& a, const NodePtr& b);

private:
    static bool claimCacheID(const std::string& cacheID);
    static void releaseCacheID(const std::string& cacheID);

    void releaseOwnCacheID();

public:
    /**
     * @brief Forwarded to the live effect instance
     **/
    void beginEditKnobs();

    /**
     * @brief Forwarded to the live effect instance
     **/
    const std::vector<KnobIPtr> & getKnobs() const;

    /**
     * @brief When frozen is true all the knobs of this effect read-only so the user can't interact with it.
     * @brief This function will be called on all input nodes as well
     **/
    void setKnobsFrozen(bool frozen);


    /*Returns in viewers the list of all the viewers connected to this node*/
    void hasViewersConnected(std::list<ViewerInstance* >* viewers) const;

    /**
     * @brief Registers a viewer node that shows what this node outputs without being downstream of
     * it, as one previewing it. Walks downstream of this node (hasViewersConnected(), the render
     * and abort walks of an edit) reach it as if it were an output, and marking this node's hash
     * dirty marks it. Held weakly; adding one twice adds it once. MT-safe.
     **/
    void addOffGraphViewer(const NodePtr& viewer);
    void removeOffGraphViewer(const Node* viewer);

    /**
     * @brief Appends the live viewers addOffGraphViewer() registered. MT-safe.
     **/
    void appendOffGraphViewers(std::vector<NodePtr>* viewers) const;

    /**
     * @brief False when no walk downstream of this node can reach a viewer: it is not one, and no
     * viewer of the process has an input.
     **/
    bool couldReachConnectedViewer() const WARN_UNUSED_RETURN;

    /**
     * @brief The viewers hasViewersConnected() finds from any of the nodes, each once, in one walk
     * of what is downstream of them all.
     **/
    static void getViewersDownstreamOf(const std::list<NodePtr>& nodes, std::list<ViewerInstance*>* viewers);

    void hasOutputNodesConnected(std::list<OutputEffectInstance* >* writers) const;

    /**
     * @brief Forwarded to the live effect instance
     **/
    int getMajorVersion() const;

    /**
     * @brief Forwarded to the live effect instance
     **/
    int getMinorVersion() const;


    /**
     * @brief Forwarded to the live effect instance
     **/
    bool isInputNode() const;

    /**
     * @brief Forwarded to the live effect instance
     **/
    bool isOutputNode() const;

    /**
     * @brief An output node that feeds nothing: a node created with it selected goes above it
     * rather than below.
     **/
    bool isTerminalOutputNode() const;

    /**
     * @brief Forwarded to the live effect instance
     **/
    bool isOpenFXNode() const;

    /**
     * @brief Returns true if the node is either a roto  node
     **/
    bool isRotoNode() const;

    /**
     * @brief Returns true if this node is a tracker
     **/
    bool isTrackerNodePlugin() const;

    bool isPointTrackerNode() const;

    /**
     * @brief Returns true if this node is a backdrop
     **/
    bool isBackdropNode() const;

    /**
     * @brief Returns true if the node is a rotopaint node
     **/
    bool isRotoPaintingNode() const;

    ViewerInstance* isEffectViewer() const;
    NodeGroup* isEffectGroup() const;

    // isEffectGroup() for a group that NodeGroup::isPassThrough(), null for any other node.
    NodeGroup* isPassThroughGroup() const;

    /**
     * @brief Returns a pointer to the rotoscoping context if the node is in the paint context, otherwise NULL.
     **/
    RotoContextPtr getRotoContext() const;

    /**
     * @brief Returns the context holding the node's Roto curves, paint or geometry-only, otherwise NULL.
     **/
    RotoCurveContextPtr getCurveContext() const;
    TrackerContextPtr getTrackerContext() const;

    U64 getRotoAge() const;

    /**
     * @brief Forwarded to the live effect instance
     **/
    int getNInputs() const;

    /**
     * @brief Returns the data kind (image, deep, scene) effectively produced by this node's output.
     * A node with a concrete (non-polymorphic) declared kind always returns that kind. A polymorphic
     * node's kind comes from its own resolution policy: NativeEffectBase subclasses may supply one,
     * and every other node uses the engine default, resolveStructuralOutputDataKind() below.
     * A node the graph constrains to two different concrete kinds at once is ambiguous: it returns
     * eDataKindPolymorphic and sets *isAmbiguous, so a caller that only wants a value to display
     * reads "no single kind" and has no error to handle, while the connection checks can still
     * refuse to feed an ambiguous producer into an input declaring a concrete kind.
     * The result is cached per node and invalidated automatically on connection changes.
     **/
    DataKindEnum getEffectiveOutputDataKind(bool* isAmbiguous = 0) const WARN_UNUSED_RETURN;

    /**
     * @brief The engine's default data-kind resolution policy, exposed so that
     * NativeEffectBase::resolveOutputDataKind() can delegate to it. Resolves bidirectionally from
     * the current topology alone: the kinds reaching the node's polymorphic-declared inputs, and
     * the kinds its consumers require of it. Nothing about it depends on the order the edges were
     * made, so it survives a save/load round trip unchanged.
     **/
    DataKindEnum resolveStructuralOutputDataKind(bool* isAmbiguous) const WARN_UNUSED_RETURN;

    /**
     * @brief Invalidates the cached result of getEffectiveOutputDataKind() for this node and for
     * every node whose own resolution could depend on it. Resolution is bidirectional, so that is
     * both directions: consumers and inputs alike. Everything derived from the kinds of the nodes
     * it reaches is then brought back up to date: their data-kind diagnostic, and the
     * dataKindChanged() signal the GUI redraws its edges from.
     *
     * Inside an InputEditBatch on the main thread every cached kind is dropped at once instead,
     * and the diagnostics and signals are brought up to date at the end of the outermost batch,
     * once for each node reached from any node invalidated in it.
     **/
    void invalidateEffectiveOutputDataKindCache();

    /**
     * @brief The number of nodes the walks of invalidateEffectiveOutputDataKindCache() have visited
     * since startup. For tests.
     **/
    static U64 getDataKindInvalidationVisitCount();

    /**
     * @brief Recomputes this node's data-kind diagnostic: an eMessageTypeError persistent message
     * naming every connected input carrying a kind the node cannot handle, or no message at all
     * when every current input is acceptable. An edge that becomes invalid after it was made is
     * never disconnected, so this error state is how the user is told, and clearing it when they
     * fix the graph is the other half of that. Unrelated persistent messages are left alone.
     **/
    void refreshDataKindConflictMessage();

    /**
     * @brief Posts message as a persistent warning for a render whose request pass reached more
     * contexts than a frame should. renderSequence is the AbortableRenderInfo::getRenderSequence()
     * of the render, 0 outside one. Returns whether the render should log it: true the first time
     * a render posts it, so one render logs it once whatever number of frames it renders.
     **/
    bool setContextCountWarning(const QString& message, U64 renderSequence);

    /**
     * @brief Takes back the warning setContextCountWarning() posted, if it is still the
     * node's persistent message; any other message is left alone.
     **/
    void clearContextCountWarning();

    /**
     * @brief Returns true if the given input supports the given components. If inputNb equals -1
     * then this function will check whether the effect can produce the given components.
     **/
    bool isSupportedComponent(int inputNb, const ImageLayerDesc& comp) const;

    /**
     * @brief Returns the most appropriate components that can be supported by the inputNb.
     * If inputNb equals -1 then this function will check the output components.
     **/
    ImageLayerDesc findClosestSupportedComponents(int inputNb, const ImageLayerDesc& comp) const;
    static ImageLayerDesc findClosestInList(const ImageLayerDesc& comp,
                                            const std::list<ImageLayerDesc>& components,
                                            bool multiPlanar);

    ImageBitDepthEnum getBestSupportedBitDepth() const;
    bool isSupportedBitDepth(ImageBitDepthEnum depth) const;
    ImageBitDepthEnum getClosestSupportedBitDepth(ImageBitDepthEnum depth);

    /**
     * @brief Returns the components and index of the channel to use to produce the mask.
     * None = -1
     * R = 0
     * G = 1
     * B = 2
     * A = 3
     **/
    int getMaskChannel(int inputNb, const std::list<ImageLayerDesc>& availableLayers, ImageLayerDesc* comps) const;

    int isMaskChannelKnob(const KnobI* knob) const;

    /**
     * @brief The channel the colour family's node-level "(Un)premult by" divides the plug-in's
     * source by and multiplies its result back by, as an index into *comps, or -1 for none.
     * The layer is one of availableLayers; a selection the input no longer carries resolves to
     * none, i.e. no (un)premult, rather than to a different layer.
     **/
    int getUnPremultChannel(const std::list<ImageLayerDesc>& availableLayers, ImageLayerDesc* comps) const;

    KnobChannelSelectPtr getUnPremultBySelector() const;

    /**
     * @brief Sets an OpenFX plug-in's hidden "interactive" and "hidpi" style params from the
     * global Interactive Updates setting and the screen's device pixel ratio.
     **/
    void refreshHostDrivenOverlayParams();

    /**
     * @brief The index, within plane, of the "(Un)premult by" divisor channel when the divisor
     * is plane's own (the classic "unpremult by its own alpha"), or -1 when the divisor belongs
     * to another layer and so is not one of plane's channels. That channel is the divisor, not
     * something to divide, so it is left alone. Colour layouts are matched by channel, so an
     * rgba.R divisor fetched as RGBA skips nothing in an alpha-only plane.
     **/
    static int getUnPremultSkipChannel(const ImageLayerDesc& plane, const ImageLayerDesc& divisorLayer, int divisorChannel);

    /**
     * @brief Returns whether masking is enabled or not
     **/
    bool isMaskEnabled(int inputNb) const;

    /**
     * @brief The switch that turns input inputNb's mask on and off, or null when it has none.
     **/
    KnobBoolPtr getMaskEnabledKnob(int inputNb) const;

    /**
     * @brief For every mask input that is connected, enabled and not set to None, and for the
     * "(Un)premult by" selector over a connected source, checks that the KnobChannelSelect value
     * resolves against that input's present layers, then defers to the effect's own
     * EffectInstance::checkExtraChannelsPresent() for any channel wiring the effect owns
     * itself (e.g. Shuffle's mapping). Returns false on the first miss and fills *message,
     * leaving a disconnected input or a None selection silent. Layers are read at the given
     * time and view, those of the render being checked.
     **/
    bool checkSelectedChannelsPresent(double time, ViewIdx view, std::string* message) const;

    /**
     * @brief Same, at the timeline's current frame and view 0, for a check made outside any render.
     **/
    bool checkSelectedChannelsPresent(std::string* message) const;

    /**
     * @brief Returns a pointer to the input Node at index 'index'
     * or NULL if it couldn't find such node.
     * MT-safe
     * This function uses thread-local storage because several render thread can be rendering concurrently
     * and we want the rendering of a frame to have a "snap-shot" of the tree throughout the rendering of the
     * frame.
     *
     * DO NOT CALL THIS ON THE SERIALIZATION THREAD, INSTEAD PREFER USING getInputNames()
     **/
    NodePtr getInput(int index) const;

    /**
     * @brief Returns the input as seen on the gui. This is not necessarily the same as the value returned by getInput.
     **/
    NodePtr getGuiInput(int index) const;

    /**
     * @brief Same as getInput except that it doesn't do group redirections for Inputs/Outputs
     **/
    NodePtr getRealInput(int index) const;

    NodePtr getRealGuiInput(int index) const;

private:

    NodePtr getInputInternal(bool useGuiInput, bool useGroupRedirections, int index) const;

public:

    /**
     * @brief Returns the input index of the node if it is an input of this node, -1 otherwise.
     **/
    int getInputIndex(const Node* node) const;

    /**
     * @brief Returns true if the node is currently executing the onInputChanged handler.
     **/
    bool duringInputChangedAction() const;

    /**
     *@brief Returns the inputs of the node as the Gui just set them.
     * The vector might be different from what getInputs_other_thread() could return.
     * This can only be called by the main thread.
     **/
    const std::vector<NodeWPtr> & getInputs() const WARN_UNUSED_RETURN;
    const std::vector<NodeWPtr> & getGuiInputs() const WARN_UNUSED_RETURN;
    std::vector<NodeWPtr> getInputs_copy() const WARN_UNUSED_RETURN;

    /**
     * @brief Returns the input index of the node n if it exists,
     * -1 otherwise.
     **/
    int inputIndex(const NodePtr& n) const;

    const std::vector<std::string> & getInputLabels() const;
    std::string getInputLabel(int inputNb) const;

    std::string getInputHint(int inputNb) const;

    void setInputLabel(int inputNb, const std::string& label);

    void setInputHint(int inputNb, const std::string& hint);

    bool isInputVisible(int inputNb) const;

    void setInputVisible(int inputNb, bool visible);

    int getInputNumberFromLabel(const std::string& inputLabel) const;

    bool refreshMaskEnabledNess(int inputNb);

    /**
     * @brief The port input inputNb connects, for a network node. A classic node, and an input out
     * of range, have none.
     **/
    std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const;

    /**
     * @brief The named outputs of a network node, in order; empty for a classic node.
     **/
    std::vector<OutputPortDescriptor> getOutputPorts() const;

    /**
     * @brief Whether nothing can read the node: a network node without outputs whose knobs cannot
     * add one. Unlike isOutputNode(), it says nothing of whether the node renders.
     **/
    bool hasNoOutputs() const;

    bool isInputOnlyAlpha(int inputNb) const;

    bool isInputConnected(int inputNb) const;

    bool hasOutputConnected() const;

    bool hasInputConnected() const;

    /**
     * @brief Like hasInputConnected(), also counting an input queued to connect while the node
     * renders. False before the inputs are initialized.
     **/
    bool hasInputOrQueuedInputConnected() const;

    bool hasOverlay() const;

    bool hasMandatoryInputDisconnected() const;

    bool hasAllInputsConnected() const;

    /**
     * @brief This is used by the auto-connection algorithm.
     * When connecting nodes together this function helps determine
     * on which input it should connect a new node.
     * It returns the first non optional empty input or the first optional
     * empty input if they are all optionals, or -1 if nothing matches the 2 first conditions..
     * if all inputs are connected.
     **/
    virtual int getPreferredInputForConnection()  const;

    /**
     * @brief Same as above, preferring inputs that take upstreamKind: first those declaring it (or
     * polymorphic), then those accepting it through an adapter, then the kind-blind choice. Inputs
     * in excludedInputs count as taken, for a caller planning several connections before making
     * any of them.
     **/
    virtual int getPreferredInputForConnection(const std::optional<DataKindEnum>& upstreamKind,
                                               const std::vector<int>& excludedInputs = std::vector<int>()) const;
    virtual int getPreferredInput() const;

    NodePtr getPreferredInputNode() const;

    /**
     * @brief The disabledInput a native node's NodeSpec names, or -1 when it names none.
     **/
    int getDeclaredDisabledInput() const;

    /**
     * @brief The input a disabled node passes through: getDeclaredDisabledInput() when it names
     * one, otherwise getPreferredInput().
     **/
    int getDisabledInput() const;

    /**
     * @brief The node connected to getDisabledInput(), resolved as getPreferredInputNode() does
     * when the NodeSpec names no disabledInput.
     **/
    NodePtr getDisabledInputNode() const;

    void setRenderThreadSafety(RenderSafetyEnum safety);
    RenderSafetyEnum getCurrentRenderThreadSafety() const;
    void revertToPluginThreadSafety();

    void setCurrentOpenGLRenderSupport(PluginOpenGLRenderSupport support);
    PluginOpenGLRenderSupport getCurrentOpenGLRenderSupport() const;

    void setCurrentSequentialRenderSupport(SequentialPreferenceEnum support);
    SequentialPreferenceEnum getCurrentSequentialRenderSupport() const;

    void setCurrentCanTransform(bool support);
    bool getCurrentCanTransform() const;

    void setCurrentCanInverseWarp(bool support);
    bool getCurrentCanInverseWarp() const;

    void setCurrentSupportTiles(bool support);
    bool getCurrentSupportTiles() const;

    void refreshDynamicProperties();

    bool isRenderScaleSupportEnabledForPlugin() const;

    bool isMultiThreadingSupportEnabledForPlugin() const;

    //////////////////////ROTO-PAINT related functionalities//////////////////////
    //////////////////////////////////////////////////////////////////////////////

    void prepareForNextPaintStrokeRender();

    //Used by nodes below the rotopaint tree to optimize the RoI
    void setLastPaintStrokeDataNoRotopaint();
    void invalidateLastPaintStrokeDataNoRotopaint();

    void getPaintStrokeRoD(double time, RectD* bbox) const;
    RectD getPaintStrokeRoD_duringPainting() const;

    bool isLastPaintStrokeBitmapCleared() const;
    void clearLastPaintStrokeRoD();
    void getLastPaintStrokePoints(double time,
                                  unsigned int mipmapLevel,
                                  std::list<std::list<std::pair<Point, double> > >* strokes,
                                  int* strokeIndex) const;
    ImagePtr getOrRenderLastStrokeImage(unsigned int mipmapLevel,
                                        double par,
                                        const ImageLayerDesc& components,
                                        ImageBitDepthEnum depth) const;

    void setWhileCreatingPaintStroke(bool creating);
    bool isDuringPaintStrokeCreation() const;
    ////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////////////////////////////////////////////////////////////

private:
    int getPreferredInputInternal(bool connected,
                                  const std::function<bool(int)>& accepts) const;
    int getPreferredInputInternal(bool connected,
                                  const std::optional<DataKindEnum>& upstreamKind,
                                  const std::vector<int>& excludedInputs) const;
    bool inputAcceptsKindViaAdapter(int inputNb,
                                    DataKindEnum kind) const;

public:


    /**
     * @brief Returns in 'outputs' a map of all nodes connected to this node
     * where the value of the map is the input index from which these outputs
     * are connected to this node.
     **/
    void getOutputsConnectedToThisNode(std::map<NodePtr, int>* outputs);

    const NodesWList & getOutputs() const;
    const NodesWList & getGuiOutputs() const;
    void getOutputs_mt_safe(NodesWList& outputs) const;

    /**
     * @brief Same as above but enters into subgroups, and goes on from a builder's result node to
     * the builder, which makes its result from that node without an output leading to it.
     **/
    void getOutputsWithGroupRedirection(NodesList& outputs) const;

    /**
     * @brief Same as getOutputsWithGroupRedirection(), appended to outputs.
     **/
    void appendOutputsWithGroupRedirection(std::vector<NodePtr>* outputs) const;

    /**
     * @brief appendOutputsWithGroupRedirection() stopping after one redirection: a group appends
     * the nodes its GroupInputs feed, a GroupOutput the outputs of its group, a precomp's output
     * node those of the precomp; any other node its own outputs. The nodes appended may redirect
     * again.
     **/
    void appendOutputsThroughOneRedirection(std::vector<NodePtr>* outputs) const;

    /**
     * @brief Whether this node is the output node of the precomp it is part of.
     **/
    bool isPrecompOutputNode() const;

    /**
     * @brief The builder whose result node this is (see NetworkBuilder::getResultNode()); null for
     * any other node.
     **/
    NodePtr getBuilderOfResultNode() const;

    /**
     * @brief Walks the body of a loop running from begins up to tail, closed by end: the nodes the
     * inputs of tail reach going up that the outputs of any of begins reach going down without
     * passing end. With digest, sets it to tail's hash with each of begins standing for one fixed
     * tag and each body node hashed in the same way from its inputs, so that it covers the body
     * without folding in a hash that folds one of begins' own. Nested in such a walk, the
     * enclosing walk's nodes are hashed the same way. With outsideSources, appends the nodes
     * outside the body feeding it.
     **/
    static void walkLoopBody(const std::vector<NodePtr>& begins,
                             const NodePtr& tail,
                             const NodePtr& end,
                             U64* digest,
                             std::vector<NodePtr>* outsideSources);

    /**
     * @brief Each input name is appended to the vector, in the same order
     * as they are in the internal inputs vector. Disconnected inputs are
     * represented as empty strings.
     **/
    void getInputNames(std::map<std::string, std::string> & inputNames) const;

    enum CanConnectInputReturnValue {
        eCanConnectInput_ok = 0,
        eCanConnectInput_indexOutOfRange,
        eCanConnectInput_inputAlreadyConnected,
        eCanConnectInput_givenNodeNotConnectable,
        eCanConnectInput_groupHasNoOutput,
        eCanConnectInput_graphCycles,
        eCanConnectInput_differentPars,
        eCanConnectInput_differentFPS,
        eCanConnectInput_multiResNotSupported,
        eCanConnectInput_incompatibleDataKind,
        // The downstream node has network ports, and NetworkPorts::checkInputConnection() refuses the connection.
        eCanConnectInput_incompatiblePorts,
        // A Link takes only an Anchor, and a Link or Local Link only a node of its own graph level.
        eCanConnectInput_linkRefused,
        // EffectInstance::refusesInputNode() refuses the node feeding the input.
        eCanConnectInput_refusedNode,
    };

    /**
     * @brief Returns true if a connection is possible for the given input number of the current node
     * to the given input. If the return value is eCanConnectInput_incompatibleDataKind and
     * conflictingNode is non-NULL, it is set to the node whose declared data kind requirement
     * conflicts with the connection (which may be a node other than input, if the conflict is only
     * revealed further downstream through a chain of polymorphic pass-through nodes).
     **/
    Node::CanConnectInputReturnValue canConnectInput(const NodePtr& input, int inputNumber, NodePtr* conflictingNode = 0) const;

    /**
     * @brief True for an input the user may not rewire: a Link's or Local Link's input 0 follows the
     * node it names, so only the anchor commands change it, through the engine's connect calls.
     **/
    bool isInputLocked(int inputNumber) const;

    /**
     * @brief EffectInstance::refusesInputNode() for input inputNumber and the node input passes
     * on through Dots. *reason, if given, receives why when it is refused.
     **/
    bool refusesInputNode(const NodePtr& input, int inputNumber, std::string* reason = nullptr) const;

    /**
     * @brief The data-kind half of canConnectInput(), factored out so it can also be applied to an
     * edge that already exists (e.g. one just restored from a project) rather than only to a
     * prospective one. Returns eCanConnectInput_incompatibleDataKind (with the same conflictingNode
     * semantics as canConnectInput()) or eCanConnectInput_ok.
     **/
    Node::CanConnectInputReturnValue checkDataKindCompatibility(const NodePtr& input, int inputNumber, NodePtr* conflictingNode = 0) const;

    /**
     * @brief Returns true if what input produces cannot be accepted by this node's declared input
     * kind at inputNumber -- the half of checkDataKindCompatibility() that judges a single edge on
     * its own, without simulating what the connection would mean further downstream. This is what
     * an already-restored graph is judged by: it names the node that is holding an input it cannot
     * handle, which is the node that must show the error. When the input is refused through
     * EffectInstance::inputRefusesDataKind(), *reason receives the effect's explanation.
     **/
    bool isInputDataKindUnacceptable(const NodePtr& input, int inputNumber, std::string* reason = 0) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether input, whose kind nothing yet fixes, is able to carry kind out of its own
     * output: false when it is a polymorphic node that refuses kind at one of its inputs, with
     * the reason in *reason.
     **/
    bool upstreamCanCarryKind(const NodePtr& input, DataKindEnum kind, std::string* reason) const WARN_UNUSED_RETURN;

    /** @brief Adds the node parent to the input inputNumber of the
     * node. Returns true if it succeeded, false otherwise.
     * When returning false, this means an input was already
     * connected for this inputNumber. It should be removed
     * beforehand.
     */
    virtual bool connectInput(const NodePtr& input, int inputNumber);

    bool connectInputBase(const NodePtr& input,
                          int inputNumber)
    {
        return Node::connectInput(input, inputNumber);
    }

    /** @brief Removes the node connected to the input inputNumber of the
     * node. Returns the inputNumber if it could remove it, otherwise returns
       -1.
     */
    virtual int disconnectInput(int inputNumber);

    /** @brief Removes the node input of the
     * node inputs. Returns the inputNumber if it could remove it, otherwise returns
       -1.*/
    virtual int disconnectInput(Node* input);

    /**
     * @brief Same as:
       disconnectInput(inputNumber);
       connectInput(input,inputNumber);
     * Except that it is atomic
     **/
    bool replaceInput(const NodePtr& input, int inputNumber);

    void setNodeGuiPointer(const NodeGuiIPtr& gui);

    NodeGuiIPtr getNodeGui() const;

    bool isSettingsPanelVisible() const;

    /**
     * @brief Called by the node's GUI whenever its own settings panel is shown or hidden. An edit
     * refreshes the dirty input-related data of the nodes registered visible, and of those whose
     * panel visibility follows another node's, without walking the graph to find them.
     **/
    void noteSettingsPanelVisibility(bool visible);

    bool isSettingsPanelMinimized() const;

private:
    // queueWhileRendering false applies the edit to the real inputs even while a render holds the node.
    bool replaceInputInternal(const NodePtr& input, int inputNumber, bool queueWhileRendering);

    /**
     * @brief Does what abortViewerRendersForEdit() does on the effect. Returns true with
     * viewersDownstream holding what hasViewersConnected() would, found in the same walk, or false
     * when that walk could not be shared and viewersDownstream is untouched.
     **/
    bool abortViewerRendersForInputEdit(std::list<ViewerInstance*>* viewersDownstream);

    /**
     * @brief For a removal of this node, called before its edges go: aborts the cooks stale after
     * it as an edit of it does, the renders of the writers below it, and the renders of the viewers
     * below it or showing the body of a loop block below it, keeping a playback to restart. Appends
     * to viewersToRestart the viewers whose render it stopped.
     **/
    void abortRendersForRemoval(std::vector<NodeWPtr>* viewersToRestart);

public:
    /**
     * @brief For an edit of this node made while it renders, calls
     * EffectInstance::abortCooksStaleAfterEdit() on it and on every node downstream of it, each
     * once. Does nothing when the node does not render: the edit then applies at once and moves
     * the hashes downstream. The walks of a removal batch share what they visited.
     **/
    void abortCooksStaleAfterEditDownstream();

    /**
     * @brief Does what abortCooksStaleAfterEditDownstream() does and appends to outputs what
     * hasOutputNodesConnected() would, in one walk. Returns false, doing nothing, for a group, a
     * paint tree's node or within a removal batch, as those walk from other nodes or share what
     * they visited with other walks.
     **/
    bool abortCooksStaleAfterEditFindingOutputs(std::list<OutputEffectInstance*>* outputs);

private:
    int disconnectInputInternal(Node* input, bool queueWhileRendering);

    /**
     * @brief Forgets input wherever it is a real or GUI input, at once even while rendering, so no
     * slot names it once its effect is destroyed. False when none did.
     **/
    bool dropInputsFromDeactivated(const Node* input);

    bool isSettingsPanelVisibleInternal(std::set<const Node*>& recursionList) const;

public:

    bool isUserSelected() const;

    bool shouldCacheOutput(bool isFrameVaryingOrAnimated, double time, ViewIdx view, int visitsCount) const;

    const CacheRetentionSignalsPtr& getRetentionSignals() const;

    /**
     * @brief Set the position of the node on the nodegraph. It is stored on the node and, in a
     * GUI session, forwarded to the node's GUI. getPosition() returns the stored value.
     **/
    void setPosition(double x, double y);
    void getPosition(double *x, double *y) const;

    void setSize(double w, double h);
    void getSize(double* w, double* h) const;

    /**
     * @brief Whether the size was ever set, on the node or by its GUI. A node never sized has no
     * layout size to save.
     **/
    bool hasSize() const;

    /**
     * @brief Forgets the size set on the node, so that it has none to save again. A GUI keeps the
     * size it shows.
     **/
    void clearSize();

    /**
     * @brief Get the colour of the node as it appears on the nodegraph: the user colour
     * if one was set, otherwise the plug-in category colour. Ignored in background mode,
     * since there is then no nodegraph to display it on.
     **/
    bool getColor(double* r, double *g, double* b) const;
    void setColor(double r, double g, double b);
    bool hasUserColor() const;
    void getUserColor(double* r, double* g, double* b) const;
    void resetColor();

    /**
     * @brief Set the suggested overlay colour, stored on the node and forwarded to the GUI.
     **/
    void setOverlayColor(double r, double g, double b);
    bool hasOverlayColor() const;

    /**
     * @brief The overlay colour held by the node itself, without asking its GUI. Meaningful when
     * hasOverlayColor() is true.
     **/
    void getStoredOverlayColor(double* r, double* g, double* b) const;

    /**
     * @brief Store-only counterparts of the setters above, for the node's GUI to mirror its own
     * changes into. They never call back into the GUI.
     **/
    void setLayoutFromGuiPosition(double x, double y);
    void setLayoutFromGuiSize(double w, double h);
    void setLayoutFromGuiUserColor(bool hasColor, double r, double g, double b);
    void setLayoutFromGuiOverlayColor(bool hasColor, double r, double g, double b);

    /**
     * @brief The height in pixels the user gave a knob's editor in the settings panel, by knob
     * script name, saved with the node. Zero means the knob sizes itself.
     **/
    int getKnobGuiHeight(const std::string& knobName) const;
    void setKnobGuiHeight(const std::string& knobName, int height);
    std::map<std::string, int> getKnobGuiHeights() const;
    void setKnobGuiHeights(const std::map<std::string, int>& heights);

    std::string getKnobChangedCallback() const;
    std::string getInputChangedCallback() const;

    /**
     * @brief This is used exclusively by nodes in the underlying graph of the implementation of the RotoPaint.
     * Do not use that anywhere else.
     **/
    void attachRotoItem(const RotoDrawableItemPtr& stroke);
    RotoDrawableItemPtr getAttachedRotoItem() const;

protected:

    void runInputChangedCallback(int index);

private:

    /**
     * @brief Adds an output to this node.
     **/
    void connectOutput(bool useGuiValues, const NodePtr& output);

    /** @brief Removes the node output of the
     * node outputs. Returns the outputNumber if it could remove it,
       otherwise returns -1.*/
    int disconnectOutput(bool useGuiValues, const Node* output);

public:

    /**
     * @brief Switches the 2 first inputs that are not a mask, if and only if they have compatible components/bitdepths
     **/
    void switchInput0And1();
    /*============================*/

    /**
     * @brief Forwarded to the live effect instance
     **/
    std::string getPluginID() const;


    /**
     * @brief Forwarded to the live effect instance
     **/
    std::string getPluginLabel() const;

    /**
     * @brief Returns the path to where the resources are stored for this plug-in
     **/
    std::string getPluginResourcesPath() const;

    void getPluginGrouping(std::list<std::string>* grouping) const;

    /**
     * @brief Resolves the NodeCategoryEnum used to colour this node in the node graph.
     * Backdrop is not a category (it keeps its own Settings::getDefaultBackdropColor()):
     * callers must check isBackdropNode() before calling this.
     **/
    NodeCategoryEnum getNodeCategory() const WARN_UNUSED_RETURN;

    /**
     * @brief The domain half of getNodeCategory(): Deep, Native 3D, USD 3D or VDB, from the
     * plugin grouping already split into its components. Returns false for any other grouping.
     **/
    static bool domainCategoryFromGrouping(const std::list<std::string>& grouping,
                                           NodeCategoryEnum* category) WARN_UNUSED_RETURN;

    /**
     * @brief The table + keyword heuristic half of getNodeCategory(): maps a plugin's major
     * grouping and label to a category, for plugins that are not a Reader/Writer/Generator
     * and whose grouping is not a domain category. Keywords match whole words of the label.
     **/
    static NodeCategoryEnum categoryFromGroupingAndLabel(const std::string& majorGrouping,
                                                         const std::string& label) WARN_UNUSED_RETURN;

    /**
     * @brief Like getNodeCategory(), but from a Plugin alone, for a menu entry before any node
     * of it exists. Generators can't be detected without an instance, so they fall back to the
     * grouping heuristic instead of the Generator category.
     **/
    static NodeCategoryEnum categoryForPlugin(const Plugin& plugin) WARN_UNUSED_RETURN;

    /**
     * @brief Forwarded to the live effect instance
     **/
    std::string getPluginDescription() const;

    /**
     * @brief Returns the absolute file-path to the plug-in icon.
     **/
    std::string getPluginIconFilePath() const;

    // These functions are gone in Natron 2.2
    std::string getPyPlugID() const;
    std::string getPyPlugLabel() const;
    std::string getPyPlugDescription() const;
    void getPyPlugGrouping(std::list<std::string>* grouping) const;
    std::string getPyPlugIconFilePath() const;
    int getPyPlugMajorVersion() const;

    /*============================*/
    AppInstancePtr getApp() const;

    /* @brief Make this node inactive. It will appear
       as if it was removed from the graph editor
       but the object still lives to allow
       undo/redo operations.
       @param outputsToDisconnect A list of the outputs whose inputs must be disconnected
       @param disconnectAll If set to true the parameter outputsToDisconnect is ignored and all outputs' inputs are disconnected
       @param reconnect If set to true Natron will attempt to re-connect disconnected output to an input of this node
       @param hideGui When true, the node gui will be notified so it gets hidden
     */
    /**
     * @brief The input whose source a delete with reconnection connects this node's readers to,
     * or -1 when it disconnects them: the one connected input that is not optional, or the one
     * connected optional input when none that is not optional is connected.
     **/
    int getInputReconnectedOnDelete() const;

    void deactivate(const std::list<NodePtr> & outputsToDisconnect = std::list<NodePtr>(),
                    bool disconnectAll = true,
                    bool reconnect = true,
                    bool hideGui = true,
                    bool triggerRender = true,
                    bool unslaveKnobs = true);


    /* @brief Make this node active. It will appear
       again on the node graph.
       WARNING: this function can only be called
       after a call to deactivate() has been made.
     *
     * @param outputsToRestore Only the outputs specified that were previously connected to the node prior to the call to
     * deactivate() will be reconnected as output to this node.
     * @param restoreAll If true, the parameter outputsToRestore will be ignored.
     */
    void activate(const std::list<NodePtr> & outputsToRestore = std::list<NodePtr>(),
                  bool restoreAll = true,
                  bool triggerRender = true);

    /**
     * @brief Calls deactivate() and then remove the node from the project. The object will be destroyed
     * when the caller releases the reference to this Node
     * @param autoReconnect If set to true, outputs connected to this node will try to connect to the input of this node automatically.
     **/
    void destroyNode(bool blockingDestroy, bool autoReconnect);

    /**
     * @brief Tells the outputs deactivate() just disconnected from this node that it was deleted,
     * through EffectInstance::onInputSourceDeleted(). Deactivating is not deleting: undoing a node's
     * creation or moving it into a group deactivate it too, so the caller says which this is.
     **/
    void notifyOutputsOfDeletion();

private:

    void doDestroyNodeInternalEnd(bool autoReconnect);

    /**
     * @brief Whether destroying this node leaves the rest of its graph running, as against a
     * teardown of its app, its project or a group around it, whose renders are quit rather than
     * restarted. A node destroyed from its own destructor has no owner left for a render to
     * restart around.
     **/
    bool destroyLeavesGraphRunning() const;

public:


    /**
     * @brief Forwarded to the live effect instance
     **/
    KnobIPtr getKnobByName(const std::string & name) const;

    /*@brief The derived class should query this to abort any long process
       in the engine function.*/
    bool aborted() const;

    bool makePreviewByDefault() const;

    void togglePreview();

    bool isPreviewEnabled() const;

    /**
     * @brief Whether this node's geometry is drawn as the template wireframe behind the viewed geometry.
     * False for a node without the knob, which only geometry nodes have. MT-safe.
     **/
    bool isTemplateDisplayEnabled() const;

    bool hasTemplateDisplayKnob() const;

    /**
     * @brief Writes the template flag on this node alone, without clearing the flag on the rest of its group.
     * Does nothing on a node without the knob. NodeCollection::setTemplateNode() is the call that keeps one
     * flagged node per group. With @p renderViewers false the caller renders the group's geometry viewers
     * itself, once after all its writes. Returns whether the flag changed.
     **/
    bool setTemplateDisplayValue(bool enabled, bool renderViewers = true);

    // Renders the viewers of this node's group that show geometry, since the flag is hash-exempt and no edit reaches them.
    void renderGeometryViewersOfGroup();

private:
    // Clears the template flag restored on this node when another node of its group already holds it.
    void yieldRestoredTemplateFlag();

public:
    /**
     * @brief Makes a small 8bits preview image of size width x height of format ARGB32.
     * Pre-condition:
     *  - buf has been allocated for the correct amount of memory needed to fill the buffer.
     * Post-condition:
     *  - buf must not be freed or overflown.
     * It will serve as a preview on the node's graphical user interface.
     * This function is called directly by the GUI to display the preview.
     * In order to notify the GUI that you want to refresh the preview, just
     * call refreshPreviewImage(time).
     *
     * The width and height might be modified by the function, so their value can
     * be queried at the end of the function
     **/
    bool makePreviewImage(SequenceTime time, int *width, int *height, unsigned int* buf);

    /**
     * @brief Returns true if the node is currently rendering a preview image.
     **/
    bool isRenderingPreview() const;


    /**
     * @brief Returns true if the node is active for use in the graph editor. MT-safe
     **/
    bool isActivated() const;

    /**
     * @brief Whether destroyNode() started on the node, after which its effect may be gone while
     * work that holds the node, such as a scene worker's job, still runs. MT-safe
     **/
    bool isBeingDestroyed() const;

    /**
     * @brief Use this function to post a transient message to the user. It will be displayed using
     * a dialog. The message can be of 4 types...
     * INFORMATION_MESSAGE : you just want to inform the user about something.
     * eMessageTypeWarning : you want to inform the user that something important happened.
     * eMessageTypeError : you want to inform the user an error occurred.
     * eMessageTypeQuestion : you want to ask the user about something.
     * The function will return true always except for a message of type eMessageTypeQuestion, in which
     * case the function may return false if the user pressed the 'No' button.
     * @param content The message you want to pass.
     **/
    bool message(MessageTypeEnum type, const std::string & content) const;

    /**
     * @brief Use this function to post a persistent message to the user. The message can be of 3 types...
     * eMessageTypeInfo : stored quietly on the node for the user to read, with no dialog and no
     * warning or error marking in the node graph or on a viewer.
     * eMessageTypeWarning : you want to inform the user that something important happened. It is
     * displayed on the node's graphical interface and on any connected viewer.
     * eMessageTypeError : you want to inform the user an error occurred. It is displayed like a warning.
     * A later message of any kind, or a clear, replaces the stored one.
     * @param content The message you want to pass.
     **/
    void setPersistentMessage(MessageTypeEnum type, const std::string & content);

    /**
     * @brief Shorthand for setPersistentMessage(eMessageTypeInfo, content).
     **/
    void setQuietInfoMessage(const std::string& content);

    /**
     * @brief Whether a message forwarded from a hidden inner node replaces what its group holds.
     * An information message never displaces the group's own error or warning, whose badge the
     * user would otherwise lose to a note the inner node's later clear does not remove.
     **/
    static bool forwardedMessageReplacesHeld(MessageTypeEnum forwarded, bool groupHasMessage, int groupType);

    /**
     * @brief Clears any message posted previously by setPersistentMessage.
     * This function will also be called on all inputs
     **/
    void clearPersistentMessage(bool recurse);

    /**
     * @brief Clears the persistent message only if its text is still content; any other message
     * is left alone. The check and the clear are atomic. Returns whether it cleared.
     **/
    bool clearPersistentMessageIfEquals(const std::string& content);

    /**
     * @brief Posts the error message of a failed checkSelectedChannelsPresent(), recording
     * with it that the channel-selector check owns it, so that clearChannelSelectorMessage()
     * can later take it back. Any other message posted since drops that ownership.
     * renderSequence is the AbortableRenderInfo::getRenderSequence() of the failing render, or
     * 0 outside a render. A render older than the latest clear is stale and posts nothing.
     **/
    void setChannelSelectorMessage(const std::string& content, U64 renderSequence = 0);

    /**
     * @brief What a render whose channel check failed does: setChannelSelectorMessage() with the
     * render's sequence number, unless the render was aborted or superseded by a newer request
     * (AbortableRenderInfo::isSuperseded()). That is decided atomically with the post, so a
     * render superseded before refreshChannelSelectorMessageAtTime() looks at the message
     * never posts after it.
     **/
    void setChannelSelectorMessageFromRender(const std::string& content, const AbortableRenderInfoPtr& render);

    /**
     * @brief Clears the persistent message only if it is still the one setChannelSelectorMessage()
     * posted; any other message is left alone. The check and the clear are atomic. Every render
     * created before this call counts as older than it.
     **/
    void clearChannelSelectorMessage();

    /**
     * @brief What a render does once it delivered its image, its channel check having passed:
     * clears the channel-selector message like clearChannelSelectorMessage(), but only if the
     * render was not aborted and is newer (a larger renderSequence) than the render that posted
     * the message. A render finishing late for a frame the user has left must not retire the
     * error of the frame now shown.
     **/
    void clearChannelSelectorMessageFromRender(U64 renderSequence, bool renderAborted);

    /**
     * @brief Clears the channel-selector message if the check now passes at the given time in
     * every one of the given views, the views being displayed. A viewer showing a cached frame
     * renders nothing, so moving the timeline back to a frame that renders must retire the
     * error without waiting for a render.
     **/
    void refreshChannelSelectorMessageAtTime(double time, const std::list<ViewIdx>& views);

    void refreshChannelSelectorMessageAtTime(double time, ViewIdx view);

    /**
     * @brief Appends every node, in any app, whose persistent message the channel-selector
     * check currently owns.
     **/
    static void getNodesOwningChannelSelectorMessage(NodesList* nodes);

    /**
     * @brief Clears the persistent message before a preview render, except a channel-selector
     * error, which stays until a render or check that passes retires it, and a project-load
     * warning, which no render can retire.
     **/
    void clearPersistentMessageForPreview();

private:
    void postPersistentMessage(MessageTypeEnum type, const std::string& content, bool fromChannelSelector, U64 renderSequence, const AbortableRenderInfo* render);

    // Returns whether the stored message changed.
    bool storePersistentMessage(MessageTypeEnum type, const std::string& content, bool fromChannelSelector, U64 renderSequence, const AbortableRenderInfo* render);

    // Sets persistentMessageFromChannelSelector and keeps getNodesOwningChannelSelectorMessage()
    // in step with it. The caller holds persistentMessageMutex.
    void setChannelSelectorOwnership(bool owned);

    void clearPersistentMessageRecursive(std::list<Node*>& markedNodes);

    void clearPersistentMessageInternal();

    // Empties the message and resets its type, render sequence and channel-selector ownership, so
    // a reader that checks only the type does not see a message that is gone. Returns whether
    // there was text. The caller holds persistentMessageMutex.
    bool resetPersistentMessage();

public:


    void purgeAllInstancesCaches();

    bool notifyRenderingStarted();

    void notifyRenderingEnded();

    int getIsNodeRenderingCounter() const;

    enum ExecutionDeviceEnum {
        eExecutionDeviceCpu = 0,
        eExecutionDeviceGpu = 1
    };

    /**
     * @brief Records that this node's effect really ran count times on the device, whatever the render took from a
     * store or a cache. Safe from any render thread; emits executionCountChanged() when the count leaves zero.
     **/
    void noteExecution(ExecutionDeviceEnum device, int count = 1);

    /**
     * @brief The executions on the device since the last call to this for it, which is then reset, so a render shorter
     * than a reader's interval is still seen once. Whoever reads the counts owns them: two readers share the executions.
     **/
    int takeExecutionCount(ExecutionDeviceEnum device);

    /**
     * @brief Records that this node read input inputNb's output while the input's pixels were computed for the render
     * rather than taken from a cache. Safe from any render thread; emits inputExecutionCountChanged() when the count of
     * the input leaves zero.
     **/
    void noteInputExecution(int inputNb);

    /**
     * @brief Like takeExecutionCount(), for the reads noteInputExecution() recorded on input inputNb.
     **/
    int takeInputExecutionCount(int inputNb);

    /**
     * @brief Records key, made by FrameRenderContext from a frame, a time and a view, as one this node's output was
     * computed for. Lock free, safe from any render thread.
     **/
    void stampFreshOutput(std::uint64_t key) const;

    /**
     * @brief Whether stampFreshOutput() recorded key and no other key took its place since. Lock free.
     **/
    bool hasFreshOutputStamp(std::uint64_t key) const;

    /**
     * @brief forwarded to the live instance
     **/
    void setOutputFilesForWriter(const std::string & pattern);


    ///called by EffectInstance
    void registerPluginMemory(size_t nBytes);

    ///called by EffectInstance
    void unregisterPluginMemory(size_t nBytes);

    //see eRenderSafetyInstanceSafe in EffectInstance::renderRoI
    //only 1 clone can render at any time
    QMutex & getRenderInstancesSharedMutex();

    void refreshPreviewsRecursivelyDownstream(double time);

    void refreshPreviewsRecursivelyUpstream(double time);

public:
    void onKnobSlaved(const KnobIPtr& slave, const KnobIPtr& master, int dimension, bool isSlave, bool isExpression);

    /**
     * @brief Tells this node and the Groups enclosing it that the curveNet() reads of one of its
     * knobs changed, so that the lines drawn for them are rebuilt.
     **/
    void onKnobCurveNetReadsChanged();

    /**
     * @brief Makes this node a Linked Node of other, which must be of the same plug-in: each knob declared
     * by the plug-in or by the user, except buttons, pages, groups and separators, is linked two-way to the
     * knob of the same name on other. Knobs of other that are already linked keep their groups, which
     * this node joins. Refused for viewers and multi-instance nodes.
     **/
    bool linkAllKnobsTo(const NodePtr& other);

    /**
     * @brief False for the plug-ins whose nodes cannot be Linked Nodes (viewers).
     **/
    static bool canPluginBeLinkedNode(const std::string& pluginID);

    /**
     * @brief False for the nodes linkAllKnobsTo() refuses: viewers, multi-instance nodes and their instances.
     **/
    bool canBeLinkedNode() const;

    /**
     * @brief Unlinks every knob of this node from its link groups that are not permanent. If unlinkedKnobs is
     * given, the knobs that were unlinked are appended to it, for relinkKnobs() to undo.
     **/
    bool unlinkAllKnobs(KnobsVec* unlinkedKnobs = 0);

    /**
     * @brief Makes each of the given knobs of this node rejoin the link groups it left, discarding its own
     * value, animation and expression for theirs.
     **/
    bool relinkKnobs(const KnobsVec& knobs);

    /**
     * @brief True if a knob of this node is linked to an active node through linkAllKnobsTo().
     **/
    bool isLinkedNode() const;

    /**
     * @brief The active nodes with a knob linked to a knob of this node through linkAllKnobsTo().
     **/
    void getLinkedNodes(NodesList* nodes) const;

    /**
     * @brief The active nodes with a knob linked to a knob of this node, however the link was made.
     **/
    void getKnobLinkedNodes(NodesList* nodes) const;

    /**
     * @brief Emits linksChanged() on this node, on every node it shares a link group with and on the
     * nodes in alsoNotify, such as the ones it shared a group with before a change.
     **/
    void emitLinksChanged(const NodesList& alsoNotify);

private:
    void collectLinkedNodes(bool nodeLinksOnly, bool activeOnly, NodesList* nodes) const;

public:
    /**
     * @brief Attempts to lock an image for render. If it successfully obtained the lock,
     * the thread can continue and render normally. If another thread is currently
     * rendering that image, this function will wait until the image is available for render again.
     * This is used internally by EffectInstance::renderRoI
     **/
    void lock(const ImagePtr& entry);
    bool tryLock(const ImagePtr& entry);
    void unlock(const ImagePtr& entry);

    void beginInputEdition();

    /**
     * @brief Closes one input edition level. True when it was the outermost and inputs had changed.
     **/
    bool endInputEdition(bool triggerRender);

    void onInputChanged(int inputNb, bool isInputA = true);

    bool onEffectKnobValueChanged(KnobI* what, ValueChangedReasonEnum reason);

    /**
     * @brief Whether the node is disabled at the timeline's current frame. For the UI only:
     * anything that renders, or answers an action for a render, must use isNodeDisabled(time).
     **/
    bool isNodeDisabled() const;

    /**
     * @brief Whether the node is disabled at `time`, which makes it pass its preferred input through.
     **/
    bool isNodeDisabled(double time) const;

    /**
     * @brief Whether the node is disabled whatever the time: its Disable (or its container's) is
     * on and neither animated nor driven by an expression. A lifetime range never makes this
     * true on its own, since the node is enabled inside that range.
     **/
    bool isNodeDisabledAtAllTimes() const;

    void setNodeDisabled(bool disabled);

    KnobBoolPtr getDisabledKnob() const;

    bool isLifetimeActivated(int *firstFrame, int *lastFrame) const;

    std::string getNodeExtraLabel() const;

    /**
     * @brief Show keyframe markers on the timeline. The timeline's gui refreshes once on the next
     * pass of the event loop however many nodes change, so emitSignal has no effect.
     * Calling this function without calling hideKeyframesFromTimeline() has no effect.
     **/
    void showKeyframesOnTimeline(bool emitSignal);

    /**
     * @brief Hide keyframe markers on the timeline. The timeline's gui refreshes once on the next
     * pass of the event loop however many nodes change, so emitSignal has no effect.
     * Calling this function without calling showKeyframesOnTimeline() has no effect.
     **/
    void hideKeyframesFromTimeline(bool emitSignal);

    bool areKeyframesVisibleOnTimeline() const;

    /**
     * @brief The given label is appended in the node's label but will not be editable
     * by the user from the settings panel.
     * If a custom data tag is found, it will replace any custom data.
     **/
    void replaceCustomDataInlabel(const QString & data);

    /**
     * @brief Shows the effect's getSublabel() in the node's label, on the main thread.
     **/
    void refreshSublabel();

    /**
     * @brief The text shown in parentheses after the node's name: the
     * kNatronOfxParamStringSublabelName knob's value if the node has one, otherwise the
     * effect's getSublabel().
     **/
    std::string getSublabel() const;

private:
    void showSublabel(const QString& sublabel);

    void restoreSublabel();

public:

    /**
     * @brief Returns whether this node or one of its inputs (recursively) is marked as
     * eSequentialPreferenceOnlySequential
     *
     * @param nodeName If the return value is true, this will be set to the name of the node
     * which is sequential.
     *
     **/
    bool hasSequentialOnlyNodeUpstream(std::string & nodeName) const;


    /**
     * @brief Updates the sub label knob: e.g for the Merge node it corresponds to the
     * operation name currently used and visible on the node
     **/
    void updateEffectLabelKnob(const QString & name);

    /**
     * @brief Returns true if an effect should be able to connect this node.
     **/
    bool canOthersConnectToThisNode() const;

    /**
     * @brief Clears any pointer referring to the last rendered image
     **/
    void clearLastRenderedImage();

    enum KnobLinkKindEnum {
        // A dimension of slave reads master in its expression.
        eKnobLinkKindExpression = 0,

        // A dimension of slave is slaved one-way to master by slaveTo(), which only a node's own internals do.
        eKnobLinkKindSlave,

        // A dimension of slave shares a link group with a dimension of master.
        eKnobLinkKindLinkGroup,

        // A dimension of slave reads the curves of the curve node masterNode through curveNet(),
        // as KnobHelper::getCurveNetReads() lists them. master is null.
        eKnobLinkKindCurveNetRead
    };

    struct KnobLink
    {
        ///The knob being slaved
        KnobIWPtr slave;
        KnobIWPtr master;

        ///The master node to which the knob is slaved to
        NodeWPtr masterNode;

        ///The dimension being slaved, -1 if irrelevant
        int dimension;

        KnobLinkKindEnum kind;
    };

    /**
     * @brief The expression and slaveTo() links of this node's knobs, followed by a link of kind
     * eKnobLinkKindLinkGroup for each dimension of a knob of this node linked to a knob of an active node,
     * then one of kind eKnobLinkKindCurveNetRead for each curve node a dimension's expression reads.
     **/
    void getKnobsLinks(std::list<KnobLink> & links) const;

    /*Initialises inputs*/
    void initializeInputs();

    /**
     * @brief Rearranges the connected inputs: slot i takes what slot sourceSlots[i] held, and is
     * left empty for an index of -1 or out of range. The number of slots becomes
     * sourceSlots.size(). A group calls it when its input connectors are inserted, removed or
     * reordered, so each connection stays with the connector it was made to. The caller calls
     * initializeInputs() afterwards. Main thread only.
     **/
    void reorderInputSlots(const std::vector<int>& sourceSlots);

    /**
     * @brief Forwarded to the live effect instance
     **/
    void initializeKnobs(bool loadingSerialization);

    void findPluginFormatKnobs();

    /**
     * @brief Called with every detail this node's geometry evaluation returns outside a loop
     * iteration or solver step: summarises it for
     * getLastGeometrySummary() unless it is the detail summarised last. Thread-safe.
     **/
    void recordGeometryOutput(const GeoDetailConstPtr& detail);

    /**
     * @brief The group summary of the detail this node last output, or null when it has output
     * none yet. Never evaluates anything, so the GUI may call it at any time.
     **/
    GeoGroupSummaryConstPtr getLastGeometrySummary() const;

private:
    // Declares on the native node's geometry group knob which input and group type knob it reads.
    void declareGeoGroupHint();

    void initializeDefaultKnobs(bool loadingSerialization);
    void moveNodePageAfterBuilderPages();

    void findPluginFormatKnobs(const KnobsVec & knobs, bool loadingSerialization);

    void findRightClickMenuKnob(const KnobsVec& knobs);

    void createNodePage(const KnobPagePtr& settingsPage);

    void createInfoPage();

    void createHostMixKnob(const KnobPagePtr& mainPage);

    void createUnPremultSelector(const KnobPagePtr& mainPage);

    void adoptHostDrivenOverlayParams();

    std::vector<KnobIPtr> moveClampKnobsToFooter(const KnobPagePtr& mainPage);

    void createFooterSeparator(const KnobPagePtr& mainPage, const std::vector<KnobIPtr>& footerKnobs);

    void createMaskSelectors(const std::vector<std::pair<bool, bool> >& hasMaskChannelSelector,
                             const std::vector<std::string>& inputLabels,
                             const KnobPagePtr& mainPage,
                             bool addNewLineOnLastMask,
                             KnobIPtr* lastKnobCreated);

    KnobPagePtr getOrCreateMainPage();

    void createLabelKnob(const KnobPagePtr& settingsPage, const std::string& label);

    void createLayerKnob(const LayerKnobSpec& spec, const KnobPagePtr& mainPage);

    void adoptChannelQuad();

    void refreshGeneratorOutputComponentsKnob();

public:
    void onSetSupportRenderScaleMaybeSet(int support);

    bool useScaleOneImagesWhenRenderScaleSupportIsDisabled() const;

    /**
     * @brief Fills keyframes with all different keyframes time that all parameters of this
     * node have. Some keyframes might appear several times. When accept is set, only the knobs it
     * accepts contribute.
     **/
    void getAllKnobsKeyframes(std::list<SequenceTime>* keyframes,
                              const std::function<bool(const KnobIPtr&)>& accept = std::function<bool(const KnobIPtr&)>());

    bool hasAnimatedKnob() const;

    /**
     * @brief Marks this node and its inputs as rendering. With started, the render is marked as
     * started (AbortableRenderInfo::markStarted()) at each node before the node counts it.
     **/
    void setNodeIsRendering(std::list<NodeWPtr>& nodes,
                            const AbortableRenderInfoPtr& started = AbortableRenderInfoPtr());
    /** @brief startedBy: the render given to setNodeIsRendering(), NULL if none was. */
    void unsetNodeIsRendering(const AbortableRenderInfo* startedBy = NULL);

    /**
     * @brief Returns true if the parallel render args thread-storage is set
     **/
    bool isNodeRendering() const;

    /**
     * @brief The number of renders that hold the node, each counted once however many times it
     * reads the node.
     **/
    int getNRendersHoldingNode() const;

    /**
     * @brief True while renders hold the node and each was given to setNodeIsRendering() with an
     * AbortableRenderInfo that is now aborted. False when none holds it.
     **/
    bool areAllRendersHoldingNodeAborted() const;

    /**
     * @brief For a render started on the main thread from a callback of this node's
     * dequeueActions(), which cannot return before the render ends: its threads stop waiting for
     * the dequeue until stopLettingRendersThroughDequeue(). Calls nest.
     **/
    void letRendersThroughDequeue();
    void stopLettingRendersThroughDequeue();

    /**
     * @brief For a main-thread edit of the state renders read, made only while no render holds
     * the node. Returns false when one does. Otherwise renders starting on other threads wait
     * until releaseRenderStartsForEdit(), so none can start between the edit's check and its
     * writes. Render starts on the main thread do not wait.
     **/
    bool holdRenderStartsForEdit();
    void releaseRenderStartsForEdit();

    /**
     * @brief holdRenderStartsForEdit() even while renders hold the node, for a caller that then
     * waits for them to end before editing. Ended by releaseRenderStartsForEdit().
     **/
    void holdRenderStartsWhileRendering();

    /**
     * @brief True while an edit queued because the node was rendering, of its values, inputs or
     * outputs, waits to be applied by dequeueActions(). outputsOnly, when given, is set to whether
     * the outputs are all that is queued.
     **/
    bool hasQueuedActions(bool* outputsOnly = NULL) const;

    /**
     * @brief True while dequeueActions() applies the queued edits.
     **/
    bool isDequeuingActions() const;

    /**
     * @brief Records that an edit was queued because the node was rendering, so a dequeue
     * deferred by a render that still holds the node aborts the viewer renders instead of waiting
     * for them to end on their own.
     **/
    void notifyActionQueued();

    bool hasPersistentMessage() const;

    bool hasAnyPersistentMessage() const;

    /**
     * @brief The persistent message.
     **/
    void getPersistentMessage(QString* message, int* type, bool prefixLabelAndType = true) const;

    /**
     * @brief Appends to nodes, once each and nearest first, every node in roots or upstream of
     * them (through every input, into and out of groups) that has a persistent message.
     **/
    static void getNodesWithPersistentMessageUpstream(const NodesList& roots, NodesList* nodes);

    /**
     * @brief Attempts to detect cycles considering input being an input of this node.
     * Returns true if it couldn't detect any cycle, false otherwise.
     **/
    bool checkIfConnectingInputIsOk(Node* input) const;

    bool isForceCachingEnabled() const;

    enum ExecutionEnum {
        eExecutionAuto = 0,
        eExecutionCpu = 1,
        eExecutionGpu = 2
    };

    /**
     * @brief This node's own Execution setting; Auto when the node has no such knob. Safe from any thread.
     **/
    ExecutionEnum getExecution() const;

    /**
     * @brief The setting that applies: this node's own unless it is Auto, in which case the nearest enclosing
     * Group's that is not. Safe from any thread.
     **/
    ExecutionEnum getEffectiveExecution() const;

    /**
     * @brief Records why placement kept this node, forced onto the GPU, on the CPU; empty clears it. Safe from any
     * render thread. Emits forcedGpuFallbackChanged(), and descendantForcedGpuFallbackChanged() on each enclosing
     * Group's node, when getForcedGpuFallbackText() changes.
     **/
    void setForcedGpuPlacementFallback(const std::string& reason);

    /**
     * @brief Like setForcedGpuPlacementFallback(), for a fallback found while rendering, such as an exhausted device
     * or a lost one.
     **/
    void setForcedGpuRuntimeFallback(const std::string& reason);

    /**
     * @brief "forced GPU, ran CPU: " and the placement reason, else the runtime one; empty when there is neither.
     * Safe from any thread.
     **/
    std::string getForcedGpuFallbackText() const;

    /**
     * @brief Clears both fallback records unless the effective Execution is GPU.
     **/
    void clearForcedGpuFallbacksUnlessGpu();

    /**
     * @brief Declares to Python all parameters as attribute of the variable representing this node.
     **/
    void declarePythonFields();

private:
    /**
     * @brief Declares to Python all parameters, roto, tracking attributes
     * This is called in activate() whenever the node was deleted
     **/
    void declareAllPythonAttributes();

public:
    /**
     * @brief Set the node name.
     * Throws a run-time error with the message in case of error
     **/
    void setScriptName(const std::string & name);

    void setScriptName_no_error_check(const std::string & name);


    /**
     * @brief The node unique name.
     **/
    const std::string & getScriptName() const;
    std::string getScriptName_mt_safe() const;

    /**
       @brief Returns the name of the node, prepended by the name of all the group containing it, e.g:
     * - a node in the "root" project would be: Blur1
     * - a node within the group 1 of the project would be : <g>group1</g>Blur1
     * - a node within the group 1 of the group 1 of the project would be : <g>group1</g><g>group1</g>Blur1
     **/
    std::string getFullyQualifiedName() const;

    /**
     * @brief The script name; see getScriptName().
     **/
    const std::string& getLabel() const;
    std::string getLabel_mt_safe() const;
    std::string getBeforeRenderCallback() const;
    std::string getBeforeFrameRenderCallback() const;
    std::string getAfterRenderCallback() const;
    std::string getAfterFrameRenderCallback() const;
    std::string getAfterNodeCreatedCallback() const;
    std::string getBeforeNodeRemovalCallback() const;

    void onFileNameParameterChanged(KnobI* fileKnob);

    static void getOriginalFrameRangeForReader(const std::string& pluginID, const std::string& canonicalFileName, int* firstFrame, int* lastFrame);

    void computeFrameRangeForReader(KnobI* fileKnob);

    /**
     * @brief The overlay colour the GUI shows if there is one, otherwise the stored one.
     * Returns false if there is none.
     **/
    bool getOverlayColor(double* r, double* g, double* b) const;

    bool canHandleRenderScaleForOverlays() const;

    /**
     * @brief Push a new undo command to the undo/redo stack associated to this node.
     * The stack takes ownership of the shared pointer, so you should not hold a strong reference to the passed pointer.
     * If no undo/redo stack is present, the command will just be redone once then destroyed.
     **/
    void pushUndoCommand(const UndoCommandPtr& command);


    /**
     * @brief Set the cursor to be one of the default cursor.
     * @returns True if it successfully set the cursor, false otherwise.
     * Note: this can only be called during an overlay interact action.
     **/
    void setCurrentCursor(CursorEnum defaultCursor);
    bool setCurrentCursor(const QString& customCursorFilePath);

    bool shouldDrawOverlay() const;


    void drawHostOverlay(double time,
                         const RenderScale& renderScale,
                         ViewIdx view);

    bool onOverlayPenDownDefault(double time,
                                 const RenderScale& renderScale,
                                 ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure) WARN_UNUSED_RETURN;

    bool onOverlayPenDoubleClickedDefault(double time,
                                          const RenderScale& renderScale,
                                          ViewIdx view, const QPointF & viewportPos, const QPointF & pos) WARN_UNUSED_RETURN;


    bool onOverlayPenMotionDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure) WARN_UNUSED_RETURN;

    bool onOverlayPenUpDefault(double time,
                               const RenderScale& renderScale,
                               ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure) WARN_UNUSED_RETURN;

    bool onOverlayKeyDownDefault(double time,
                                 const RenderScale& renderScale,
                                 ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayKeyUpDefault(double time,
                               const RenderScale& renderScale,
                               ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayKeyRepeatDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayFocusGainedDefault(double time,
                                     const RenderScale& renderScale,
                                     ViewIdx view) WARN_UNUSED_RETURN;

    bool onOverlayFocusLostDefault(double time,
                                   const RenderScale& renderScale,
                                   ViewIdx view) WARN_UNUSED_RETURN;

    void addPositionInteract(const KnobDoublePtr& position,
                             const KnobBoolPtr& interactive);

    void addRectangleInteract(const KnobDoublePtr& bottomLeft,
                              const KnobDoublePtr& size,
                              const KnobBoolPtr& enable);

    /**
     * @brief Declares the ramp overlay: two draggable points, each with a dashed line through it
     * orthogonal to the line between them. A null interactive follows the global preference.
     **/
    void addRampInteract(const KnobDoublePtr& point0,
                         const KnobDoublePtr& point1,
                         const KnobBoolPtr& interactive = KnobBoolPtr());

    /**
     * @brief Host overlays declared before the node has a GUI; they are handed to the GUI by
     * initializeHostOverlays().
     **/
    std::list<HostOverlayKnobsPtr> getPendingHostOverlays() const;

    void addTransformInteract(const KnobDoublePtr& translate,
                              const KnobDoublePtr& scale,
                              const KnobBoolPtr& scaleUniform,
                              const KnobDoublePtr& rotate,
                              const KnobDoublePtr& skewX,
                              const KnobDoublePtr& skewY,
                              const KnobChoicePtr& skewOrder,
                              const KnobDoublePtr& center,
                              const KnobBoolPtr& invert,
                              const std::function<bool(double, Transform::Matrix3x3*)>& frame = std::function<bool(double, Transform::Matrix3x3*)>());

    /**
     * @brief The knobs of the transform interact that drives member, or of the first one the
     * node registered when member is null; empty when there is no such interact. A node may
     * register more than one (Roto has its own and its clone transform's).
     **/
    TransformInteractKnobs getTransformInteractKnobs(const KnobI* member = NULL) const;

    void addCornerPinInteract(const KnobDoublePtr& from1,
                              const KnobDoublePtr& from2,
                              const KnobDoublePtr& from3,
                              const KnobDoublePtr& from4,
                              const KnobDoublePtr& to1,
                              const KnobDoublePtr& to2,
                              const KnobDoublePtr& to3,
                              const KnobDoublePtr& to4,
                              const KnobBoolPtr& enable1,
                              const KnobBoolPtr& enable2,
                              const KnobBoolPtr& enable3,
                              const KnobBoolPtr& enable4,
                              const KnobChoicePtr& overlayPoints,
                              const KnobBoolPtr& invert);

    void removePositionHostOverlay(KnobI* knob);

    void initializeHostOverlays();

    bool hasHostOverlay() const;

    void setCurrentViewportForHostOverlays(OverlaySupport* viewPort);

    bool hasHostOverlayForParam(const KnobI* knob) const;

    /**
     * @brief The overlay images of the node's last finished pass. Held on the node because a render
     * clone produces them and the viewer reads them from the main instance.
     **/
    OverlayImageFrameConstPtr getOverlayImageFrame() const;

    /**
     * @brief What a pass captures before it reads the node's view knobs, to hand back to
     * setOverlayImageFrame().
     **/
    std::uint64_t getOverlayImageGeneration() const;

    /**
     * @brief Publishes frame unless clearOverlayImageFrame() ran since generation was captured,
     * and returns whether it did. Checked under the frame's lock, so a frame on the node is always
     * of the current generation.
     **/
    bool setOverlayImageFrame(const OverlayImageFrameConstPtr& frame, std::uint64_t generation);

    /**
     * @brief Drops the overlay images and refuses the frames of passes already running. Returns
     * whether there were any.
     **/
    bool clearOverlayImageFrame();

    /**
     * @brief Marks a pass as owed to the node until the returned token dies. While one is, the viewer
     * keeps drawing the node's previous images.
     **/
    std::shared_ptr<void> markOverlayImagePassPending();

    bool isOverlayImagePassPending() const;

    void setPluginIDAndVersionForGui(const std::list<std::string>& grouping,
                                     const std::string& pluginLabel,
                                     const std::string& pluginID,
                                     const std::string& pluginDesc,
                                     const std::string& pluginIconFilePath,
                                     unsigned int version);

    void setPluginPythonModule(const std::string& pythonModule);

    bool hasPyPlugBeenEdited() const;
    void setPyPlugEdited(bool edited);

    bool isPyPlug() const;

    std::string getPluginPythonModule() const;

    /**
     * @brief Tells the effect and the layer/channel knob GUIs that the layers present on the
     * inputs may have changed; the knobs list their layers themselves at display time.
     **/
    void refreshChannelSelectors();

    /**
     * @brief Emits layerListRefreshed() and nothing else, so the layer/channel knob GUIs relist
     * at the timeline's current frame. An input's layers can differ from one frame to the next,
     * so a list built at another frame can lack layers the input carries now.
     **/
    void relistLayerKnobs();

    // True for the handful of plug-ins (see adoptChannelQuad()) whose R/G/B/A quad the host
    // does not adopt as a per-channel mask: their quad stays visible and the layer knob's
    // row-0 channel buttons are ignored (the host treats every plane as fully processed).
    bool pluginOwnsChannelMask() const;

    /**
     * @brief False when the node's layer knob resolves to no channel at the given time and
     * view, which makes the node an identity of its preferred input. A node without a layer
     * knob always has something to process.
     **/
    bool hasAtLeastOneChannelToProcess(double time, ViewIdx view) const;

    void removeParameterFromPython(const std::string& parameterName);

    double getHostMixingValue(double time, ViewIdx view) const;

    void removeAllImagesFromCache(bool blocking);

    bool isDraftModeUsed() const;
    bool isInputRelatedDataDirty() const;

    /**
     * @brief Refreshes the input-related data of this node and of every node downstream of it
     * now, which reads all their hashes. For explicit refreshes of whole trees; an edit calls
     * refreshInputRelatedDataAfterInputChange() instead.
     **/
    void forceRefreshAllInputRelatedData();

    /**
     * @brief What an edit of this node's inputs refreshes: this node's input-related data now,
     * after that of its dirty inputs, then refreshShownDownstreamInputRelatedData(). Main thread
     * only.
     **/
    void refreshInputRelatedDataAfterInputChange();

    /**
     * @brief Leaves the input-related data (produced layers, channel selectors, identity state,
     * the current-frame metadata hook) of every node downstream of this one dirty, reading no
     * hash and visiting none of them: isInputRelatedDataDirty() finds the edit upstream. Renders
     * read none of it but the draft flag, which is settled here for the nodes whose flag the edit
     * changes. The nodes whose settings panel is visible, or that show a missing-channel message,
     * are refreshed now if dirty; the others when their panel is shown, except that a viewer
     * downstream has its layer menu relisted now. Main thread only.
     **/
    void refreshShownDownstreamInputRelatedData();

    /**
     * @brief The UI hook of a settings panel being shown: refreshes this node's input-related
     * data, after that of its dirty inputs, if an edit upstream left it dirty, and otherwise only
     * fires EffectInstance::refreshCurrentFrameMetadata() at the current frame. A viewer
     * refreshes only the inputs it shows. Does nothing unless canRunMainThreadMetadataRefresh(),
     * or inside another refresh.
     **/
    void refreshPanelInputRelatedData();

    /**
     * @brief Runs refreshPanelInputRelatedData() on every node whose settings panel is shown, for
     * metadata that moved under an unchanged hash: the metadata revision makes the nodes that read
     * it rerun their current-frame hook, the others only compare. A hidden panel catches up when it
     * is shown. Main thread only.
     **/
    static void refreshShownSettingsPanels();

    /**
     * @brief Whether a main-thread refresh of this node's metadata side effects (and an OpenFX
     * node's time-invariant derivation, which runs plug-in actions and may set parameters) may run
     * here: on the main thread, outside a hash recompute and an InputRelatedDataRefreshDeferral,
     * on a created, activated node not being destroyed, while the project is not closing, and,
     * while it loads or a node tree is being created, only inside the refresh that follows those.
     **/
    bool canRunMainThreadMetadataRefresh() const;

    /**
     * @brief While one lives on the calling thread, canRunMainThreadMetadataRefresh() is false
     * there. Held by a caller that may sit under a lock a refresh takes in the other order: an
     * OpenFX clip fetching its input's metadata runs under the host's metadata mutex, while a
     * refresh takes an effect's clip preferences lock for writing, which a render holds for
     * reading while it waits on that same metadata mutex.
     **/
    class InputRelatedDataRefreshDeferral {
    public:
        InputRelatedDataRefreshDeferral();
        ~InputRelatedDataRefreshDeferral();

    private:
        InputRelatedDataRefreshDeferral(const InputRelatedDataRefreshDeferral&);
        InputRelatedDataRefreshDeferral& operator=(const InputRelatedDataRefreshDeferral&);
    };

    /**
     * @brief While one lives on the main thread, activating, deactivating and reconnecting nodes
     * leaves invalid-expression rechecks, input-related refreshes and the project's layer table to
     * the end of the outermost one, which does each once. An edit of many nodes would otherwise
     * walk everything downstream of each, reading expressions that name nodes it has not restored
     * yet.
     **/
    class InputEditBatch {
    public:
        explicit InputEditBatch(const AppInstancePtr& app);
        ~InputEditBatch();

        InputEditBatch(const InputEditBatch&) = delete;
        InputEditBatch& operator=(const InputEditBatch&) = delete;

    private:
        AppInstancePtr _app;
    };

    /**
     * @brief While one lives on the main thread, the walks downstream of the nodes a value change
     * reaches (aborting viewer renders, refreshing the shown input-related data, rendering or
     * redrawing the viewers and refreshing previews) wait for the end of the outermost one, which
     * does each once from all of those nodes. A change with many expression dependents would
     * otherwise walk everything below each dependent. KnobHolder::endChanges() opens one. Off the
     * main thread it does nothing.
     **/
    class ValueChangeCascade {
    public:
        ValueChangeCascade();
        ~ValueChangeCascade();

        ValueChangeCascade(const ValueChangeCascade&) = delete;
        ValueChangeCascade& operator=(const ValueChangeCascade&) = delete;

    private:
        bool _active;
    };

    /**
     * @brief If a ValueChangeCascade lives on the calling thread, keeps the abort of the viewer
     * renders reading `node` for its end and returns true.
     **/
    static bool deferViewerAbortToCascade(const NodePtr& node);

    /**
     * @brief If a ValueChangeCascade lives on the calling thread, keeps the render (`isSignificant`)
     * or redraw of the viewers downstream of `node`, and the refresh of the previews downstream of
     * it at `time` when significant, for its end and returns true.
     **/
    static bool deferEvaluationToCascade(const NodePtr& node, bool isSignificant, double time);

    /**
     * @brief The number of nodes visited by the walks downstream of an edit since startup. For
     * tests.
     **/
    static U64 getDownstreamWalkVisitCount();

    /**
     * @brief The number of nodes the cycle checks of connections have walked since startup. For
     * tests.
     **/
    static U64 getCycleCheckVisitCount();

    /**
     * @brief The number of nodes whose newest upstream input-edit stamp has been worked out rather
     * than read from its memo, since startup. For tests.
     **/
    static U64 getUpstreamStampWalkVisitCount();

    /**
     * @brief The number of times a node's input-related data has been refreshed since startup. For
     * tests.
     **/
    static U64 getInputRelatedDataRefreshCount();

    /**
     * @brief Refreshes the input-related data of the dirty nodes among nodes and of their dirty
     * inputs, each once and after all of its inputs. Main thread only.
     **/
    static void refreshInputRelatedDataOf(const std::vector<NodePtr>& nodes);

    /**
     * @brief Appends to nodes, once each, every node downstream of the nodes already in it,
     * following group, precomp and builder redirections.
     **/
    static void appendNodesDownstream(std::vector<NodePtr>* nodes);

    /**
     * @brief While one lives on this thread, the walks finding the outputs whose renders to abort
     * share what they visited, so deactivating many nodes walks what is downstream of them once.
     * Open one only around removing nodes: connecting a node inside it would hide the new output.
     **/
    class RemovalBatch {
    public:
        RemovalBatch();
        ~RemovalBatch();

        RemovalBatch(const RemovalBatch&) = delete;
        RemovalBatch& operator=(const RemovalBatch&) = delete;
    };

    /**
     * @brief While one lives on the main thread, activate(), deactivate() and the creation of a
     * node outside a PyPlug leave declaring or deleting the nodes' Python variables, restoring
     * their expression functions and running their creation callbacks to the end of the outermost
     * one. It runs one script declaring every
     * activated node, one declaring all their parameters and one deleting every deactivated node,
     * without echoing them per node in the Script Editor. Open it inside the InputEditBatch of the
     * edit, whose rechecks and refreshes read the declarations.
     **/
    class PythonDeclarationBatch {
    public:
        PythonDeclarationBatch();
        ~PythonDeclarationBatch();

        PythonDeclarationBatch(const PythonDeclarationBatch&) = delete;
        PythonDeclarationBatch& operator=(const PythonDeclarationBatch&) = delete;
    };

    void markAllInputRelatedDataDirty();

    /**
     * @brief Fills ids with the layer ID of every layer/channel knob row on this node that
     * currently targets a non-empty selection. This is the single source of truth
     * Project::getLayerUsers() relies on to refuse removing a referenced layer.
     **/
    virtual void getReferencedLayerIDs(std::set<std::string>* ids) const;

    /**
     * @brief The channel set or layer select the host created on this node's main page,
     * or null when getLayerKnobSpec() asked for none.
     **/
    KnobIPtr getLayerKnob() const;

    /**
     * @brief The layers a layer/channel knob of this node may choose from: an input-bound
     * knob lists the present layers of its input (always including Color), a target knob
     * lists the project registry. A knob bound to the preferred input lists the input the
     * effect passes through at that time and view (EffectInstance::getLayersPassThroughInput()),
     * at the time and view it is read at there: a Switch lists the input it routes, a
     * FrameHold its held frame. A knob not declared on this node, such as a group's user
     * param aliased onto an inner node's layer knob, delegates to the node holding that inner
     * knob; the inner knob itself always resolves against its own node.
     **/
    void listLayersForKnob(const KnobIPtr& knob, std::list<ImageLayerDesc>* layers) const;

    /**
     * @brief Same, with an input-bound knob's present layers taken at the given time and view
     * instead of the timeline's current frame.
     **/
    void listLayersForKnob(const KnobIPtr& knob, double time, ViewIdx view, std::list<ImageLayerDesc>* layers) const;

    /**
     * @brief listLayersForKnob() as a user sees it: the colour storage entry is replaced, in
     * place, by the colour views it presents (ImageLayerDesc::expandColorViews()). This is the
     * list for the GUI and Python; engine code keeps to the storage-level listLayersForKnob().
     **/
    void listLayerViewsForKnob(const KnobIPtr& knob, std::list<ImageLayerDesc>* layers) const;

    void listLayerViewsForKnob(const KnobIPtr& knob, double time, ViewIdx view, std::list<ImageLayerDesc>* layers) const;

    /**
     * @brief listLayersForKnob() for a single-channel picker that lists the colour storage
     * entry as the one colour view matching its channel layout
     * (ImageLayerDesc::collapseColorToLayoutView()), because rgba.R, rgb.R alias one channel
     * and must not be offered twice.
     **/
    void listChannelViewsForKnob(const KnobIPtr& knob, std::list<ImageLayerDesc>* layers) const;

    /**
     * @brief Whether listLayersForKnob() lists the project registry for this knob (a target
     * knob) rather than an input's present layers. A group param aliased onto an inner node's
     * layer knob reports the inner knob's role.
     **/
    bool isTargetLayerKnob(const KnobIPtr& knob) const;

    /**
     * @brief Resolves the layer knob (channel set or layer select) against the layers it is
     * bound to at the given time and view. Returns false when the node has no layer knob,
     * in which case selected is left empty.
     **/
    bool resolveLayerKnob(double time, ViewIdx view, std::vector<ResolvedLayer>* selected) const;

    /**
     * @brief Same, for a caller that already has the effect's layers pass-through input and the
     * time and view it is read at (EffectInstance::getLayersPassThroughInput()): a knob bound to
     * the preferred input resolves against that input's present layers there, without asking
     * the effect's isIdentity() again.
     **/
    bool resolveLayerKnob(double time,
                          ViewIdx view,
                          int passThroughInputNb,
                          double passThroughTime,
                          ViewIdx passThroughView,
                          std::vector<ResolvedLayer>* selected) const;

    /**
     * @brief Points the layer knob at one registry layer, every channel, and makes it resolve
     * against the registry from now on whatever its inputs carry. The nodes of a RotoPaint
     * tree take the plane their RotoPaint targets this way: that plane need not exist
     * upstream yet. No-op on a node without a layer knob.
     **/
    void retargetLayerKnob(const std::string& layerID);

    /**
     * @brief Gives a channel set, layer select or channel select knob a listing role: an
     * input-bound knob (kPreferredInput's caller-facing spelling is Node::getPreferredInput(),
     * any other value a literal input number) lists that input's present layers, a target knob
     * lists the project registry. Works the same for a plugin- or node-owned knob as for the
     * host's own layerKnob, and makes listLayersForKnob() and getReferencedLayerIDs() see it.
     **/
    void declareLayerKnob(const KnobIPtr& knob, int inputNb, LayerKnobSpec::RoleEnum role);

    /**
     * @brief Repoints an already-declared input-bound layer/channel knob at another input and
     * emits layerListRefreshed() so its GUI relists. No-op on a knob never declared.
     **/
    void setLayerKnobInput(const KnobIPtr& knob, int inputNb);

    /**
     * @brief Makes an already-declared input-bound layer/channel knob list layer after its
     * input's layers, unless the input already has a layer of that ID: a layer the effect can
     * read that the stream does not present as one, such as a deep stream's depths. No-op on a
     * knob never declared.
     **/
    void addLayerKnobExtraLayer(const KnobIPtr& knob, const ImageLayerDesc& layer);

    /**
     * @brief Marks an already-declared layer/channel knob as following a container node's
     * layer selection (as retargetLayerKnob() does for the layer knob), so
     * getReferencedLayerIDs() does not count it as a separate reference to the registry.
     * No-op on a knob never declared.
     **/
    void setLayerKnobDrivenByContainer(const KnobIPtr& knob);

    /**
     * @brief Registers every non-Color layer this node produces (per
     * getComponentsNeededAndProduced_public()'s output entry) with the project-level
     * LayerRegistry. Main thread only, called at the end of refreshAllInputRelatedData() and when
     * the timeline moves to another frame.
     **/
    void registerProducedLayers();

    const std::vector<std::string>& getCreatedViews() const;

    void refreshCreatedViews(bool silent);

    void refreshIdentityState();

    /**
     * @brief Emits overlayMapChanged(). Safe from any thread: the signal is queued to receivers
     * living on other threads.
     **/
    void notifyOverlayMapChanged();

    bool getHideInputsKnobValue() const;
    void setHideInputsKnobValue(bool hidden);

    int getFrameStepKnobValue() const;

    void refreshFormatParamChoice(const std::vector<ChoiceOption>& entries, int defValue, bool loadingProject);

    bool handleFormatKnob(KnobI* knob);

    QString makeDocumentation(bool genHTML) const;

    /**
     * @brief Whether the documentation of \p pluginID lists menus built from the project's
     * OpenColorIO config, so that it must be generated live rather than read from a static page.
     **/
    static bool documentationDependsOnOcioConfig(const std::string& pluginID);

    void refreshPreviewsAfterProjectLoad();

    enum StreamWarningEnum
    {
        //A bitdepth conversion occurs and converts to a lower bitdepth the stream,
        //inducing a quality loss
        eStreamWarningBitdepth,

        //The node has inputs with different aspect ratios but does not handle it
        eStreamWarningPixelAspectRatio,

        //The node has inputs with different frame rates which may produce unwanted results
        eStreamWarningFrameRate,
    };

    void setStreamWarning(StreamWarningEnum warning, const QString& message);
    void setStreamWarnings(const std::map<StreamWarningEnum, QString>& warnings);
    void clearStreamWarning(StreamWarningEnum warning);
    void getStreamWarnings(std::map<StreamWarningEnum, QString>* warnings) const;

    /**
     * @brief The info page's readout for one input, or for the output when inputNumber is -1.
     **/
    std::string makeInfoForInput(int inputNumber) const;

private:

    bool setStreamWarningInternal(StreamWarningEnum warning, const QString& message);

    /**
     * @brief One accumulated data-kind constraint: no constraint yet (eDataKindPolymorphic), one
     * concrete kind, or ambiguous -- constrained to more than one concrete kind at once, which is
     * a different thing from being unconstrained.
     **/
    struct DataKindConstraint {
        DataKindEnum kind;
        bool ambiguous;

        explicit DataKindConstraint(DataKindEnum kind_ = eDataKindPolymorphic)
            : kind(kind_)
            , ambiguous(false)
        {
        }

        void merge(const DataKindConstraint& other);
    };

    static DataKindConstraint effectiveDataKindConstraintOf(const NodePtr& node);

    DataKindConstraint resolveDataKindConstraint(int overrideInputNb, const DataKindConstraint& overrideConstraint) const;

    void collectUpstreamDataKindConstraint(int overrideInputNb, const DataKindConstraint& overrideConstraint, DataKindConstraint* constraint) const;

    void collectDownstreamDataKindRequirement(DataKindConstraint* constraint) const;

    bool findDataKindConflictDownstream(const DataKindConstraint& constraint, NodePtr* conflictingNode) const;

    /**
     * @brief For a group node: whether constraint arriving at its input inputNb conflicts with
     * what the GroupInput standing for that input feeds, inside the group and beyond its output.
     **/
    bool findDataKindConflictInsideGroup(int inputNb, const DataKindConstraint& constraint, NodePtr* conflictingNode) const;

    /**
     * @brief The nodes whose hash folds in this one's: outputs through group redirections, every
     * group-redirect node passed through on the way, and the internal nodes of a roto paint tree.
     * leaves receives the nodes that appendHashLeafDependents() adds, from this node's effect and
     * from the group-redirect nodes passed through.
     **/
    void getHashDependents(std::vector<NodePtr>* dependents, std::vector<NodePtr>* leaves) const;

    /**
     * @brief What marking this node as a leaf marks too: its metadata readers, and in leaves what
     * its effect appends through appendHashLeafDependents().
     **/
    void getHashLeafDependents(std::vector<NodePtr>* dependents, std::vector<NodePtr>* leaves) const;

    struct HashInputs {
        bool isViewer = false;
        // By input slot: a viewer's two shown inputs, null when unconnected; for any other node
        // the connected inputs it folds in.
        std::vector<std::pair<int, NodePtr>> bySlot;
        // Other nodes whose hashes the knobs' content hashes fold: those whose metadata the
        // knobs' expressions read, directly or through the knobs they read.
        std::vector<NodePtr> metadataSources;
        // Other nodes whose stored hashes the effect folds in (see
        // EffectInstance::appendExtraHashSources()).
        std::vector<NodePtr> extraSources;
    };

    /**
     * @brief The nodes whose stored hashes this node's hashes fold in.
     **/
    void getHashInputs(HashInputs* inputs) const;

    /**
     * @brief The nodes whose context reads this node's read-set folds in: its inputs, through
     * group redirections, and the nodes its knobs' expressions and links read. overridden gets,
     * for each, the variables the effect sets on it, which it does not fold in.
     **/
    void getContextReadSuccessors(std::vector<NodePtr>* successors,
                                  std::vector<RenderContextReadSet>* overridden) const;

    void appendOwnContextReads(RenderContextReadSet* reads) const;

    /**
     * @brief The memoized read-set if it was computed at generation, else null.
     **/
    RenderContextReadSetConstPtr getMemoizedContextReads(U64 generation) const;

    void setMemoizedContextReads(U64 generation, const RenderContextReadSetConstPtr& reads) const;

    /**
     * @brief Appends the other nodes whose hashes this node's hash folds through the metadata
     * read by the expressions of its knobs, skipping any already in sources. The (knob, dimension)
     * pairs walked are added to reached, if not null, and not walked again.
     **/
    void appendMetadataSources(std::vector<NodePtr>* sources, std::set<std::pair<const KnobI*, int>>* reached) const;

    void refreshMetadataReaders(bool sameHash);

    U32 getInputSlotCount() const;

    /**
     * @brief Marks this node, and if includeGroupContents every node inside it when it is a
     * group. Its dependents are marked by the next flushHashDirtyMarks().
     **/
    void markHashDirtyInternal(bool includeGroupContents,
                               const char* reason,
                               const KnobI* knob);

    unsigned computeRetentionReasons(bool isFrameVaryingOrAnimated, double time, ViewIdx view) const;

    /**
     * @brief Marks the dependents of every node marked since the last flush. Any hash read
     * calls it first.
     **/
    static void flushHashDirtyMarks();

    /**
     * @brief flushHashDirtyMarks(), except when only reader is marked: none of the marks then
     * reaches a hash reader folds in.
     **/
    static void flushHashDirtyMarksBeforeRead(const Node* reader);

    bool isHashDirty() const;

    /**
     * @brief Recomputes this node's dirty hash and, inputs first, every dirty hash it folds in.
     **/
    void refreshDirtyHashes();

    struct HashWalk;

    /**
     * @brief Recomputes the hashes if they are dirty. With requireCleanInputs, gives up and
     * returns false if a hash it folds in is dirty, which only a concurrent mark or a cycle causes.
     * Without it, folds the dirty hash in but leaves this node dirty.
     **/
    bool recomputeHashIfDirty(bool requireCleanInputs, HashWalk* walk);

    /**
     * @brief Refreshes the node's content hash from its knobs, state and inputs,
     * reading the inputs' stored hashes. Leaves the dirty state and the change hooks to the caller.
     * @param projectDigest The project's content digest; 0 takes a fresh one.
     * @return True if the content hash has changed, false otherwise
     **/
    bool computeHashInternal(U64 projectDigest, const HashInputs& inputs, U64* contentHash) WARN_UNUSED_RETURN;

    /**
     * @brief The content hash, folding in each input's hash as inputHash gives it, the stored base
     * hash when it is null. namespaces, when not null, is set to the node's HashNamespaces, and
     * baseHash to the hash without them.
     **/
    U64 computeContentHash(U64 projectDigest,
                           const HashInputs& inputs,
                           const std::function<U64(const Node&)>* inputHash = nullptr,
                           HashNamespacesConstPtr* namespaces = nullptr,
                           U64* baseHash = nullptr) const;

    // The inputs' HashNamespaces with the node's own on top.
    HashNamespacesConstPtr mergeHashNamespaces(const HashInputs& inputs) const;
    // HashNamespaces::settingsScope, settingsScopeTimeVarying and settingsScopeUncertain of the
    // node. False when the node outputs no scene and no input has a table.
    bool computeSettingsScope(const HashInputs& inputs, U64* digest, bool* timeVarying, bool* uncertain) const;

    void refreshCreatedViews(KnobI* knob, bool silent);

    void refreshAllInputRelatedData(bool canChangeValues);

    bool refreshAllInputRelatedData(bool hasSerializationData, const std::vector<NodeWPtr>& inputs);

    // The pass of refreshInputRelatedDataOf() over roots, skipping and adding to done the nodes it
    // refreshes. With deferRotoTrees, the nodes of the paint tree of a RotoPaint in the pass are
    // left to that RotoPaint's refresh, which dirties them again.
    static void refreshInputRelatedDataInOrder(const std::vector<NodePtr>& roots,
                                               bool wholeRotoTrees,
                                               bool deferRotoTrees,
                                               std::set<const Node*>* done);

    // A RotoPaint's paint tree reads the RotoPaint's own state: dirties it and refreshes the bottom
    // Merge, what is below it, and with wholeTree every other node of the tree.
    void refreshRotoPaintTreeInputRelatedData(bool wholeTree, std::set<const Node*>* done);

    // Refreshes this node after its dirty inputs, except that a viewer only refreshes the inputs it
    // shows: its hash folds in only those, so the others are not read through it.
    bool refreshShownInputRelatedData(std::set<Node*>& visited);
    static void refreshInputRelatedDataAfterInputChanges(const std::vector<NodePtr>& edited);
    static void refreshShownDownstreamInputRelatedData(const std::vector<NodePtr>& edited);
    static void appendSettingsPanelCandidates(std::vector<std::pair<NodePtr, bool>>* candidates);

    // Drops the cached kinds of every node reached from starts both ways, without walking past a
    // node of concrete declared kind, then refreshes their diagnostics and emits their
    // dataKindChanged(), once each.
    static void invalidateEffectiveOutputDataKindCaches(const std::vector<Node*>& starts);

    // Returns whether the flag changed.
    bool refreshDraftFlagInternal(const std::vector<NodeWPtr>& inputs);

    // The nodes whose draft flag reads this one's: its outputs, and those the downstream walks
    // reach through a group, a GroupOutput or a precomp's output node.
    void appendDraftFlagDependents(std::vector<NodePtr>* dependents) const;

    // The nodes an edit of which reaches this one through appendOutputsWithGroupRedirection(), one
    // step up: the inputs, the output node of an input that is a group or a precomp, the result
    // node of an input that is a builder, and a GroupInput's container. A builder does not list its
    // own result node: its Inputs list the builder, so the walk would cycle through them and
    // memoize their stamps without what feeds the builder; its input-related data never reads its
    // result anyway.
    void appendInputEditSources(std::vector<NodePtr>* sources) const;

    // The newest input-edit stamp of any node upstream of this one, memoized. Main thread only.
    U64 getUpstreamInputEditStamp() const;

    // The graph generation the memoized upstream stamps agree with, read just before a graph change
    // for absorbGraphChangeOfOwnSources(); 0 when they have yet to take in an earlier change, or
    // off the main thread.
    static U64 getUpstreamInputEditStampGraphGeneration();

    // Takes in the one graph change made since generation, which could change no node's sources
    // but this one's, so that only the memos below this node are dropped. Without it, or when
    // anything else changed the graph as well, the next read drops every memo.
    void absorbGraphChangeOfOwnSources(U64 generation, bool sourcesChanged) const;

    // Drops the memoized upstream stamp of this node and of every node it reaches downstream.
    void invalidateUpstreamInputEditStampsFromHere() const;

    // The viewers below the edit of this node's inputs being ended, found when it aborted their
    // renders. False if the graph has changed since then, or if this is not that edit.
    bool getDownstreamViewersOfOwnEdit(std::list<ViewerInstance*>* viewers) const;

    // A multi-instance child, or a node with a link to another node's knob, shows its settings
    // panel as visible when another node's is.
    void refreshDerivedPanelVisibilityRegistration();

    void markRotoPaintTreeInputRelatedDataDirty();

    void setNameInternal(const std::string& name, bool throwErrors);

    std::string getFullyQualifiedNameInternal(const std::string& scriptName) const;

    void s_layerSelectionChanged() { Q_EMIT layerSelectionChanged(); }

public Q_SLOTS:


    void onProcessingQuitInDestroyNodeInternal(int taskID, const GenericWatcherCallerArgsPtr& args);

    void onRefreshIdentityStateRequestReceived();

    void doRefreshEdgesGUI()
    {
        Q_EMIT refreshEdgesGUI();
    }

    /*will force a preview re-computation not matter of the project's preview mode*/
    void computePreviewImage(double time)
    {
        Q_EMIT previewRefreshRequested(time);
    }

    /*will refresh the preview only if the project is in auto-preview mode*/
    void refreshPreviewImage(double time)
    {
        Q_EMIT previewImageChanged(time);
    }

    void onInputLabelChanged(const QString & name);

    void notifySettingsPanelClosed(bool closed )
    {
        Q_EMIT settingsPanelClosed(closed);
    }

    void dequeueActions();

    void onParentMultiInstanceInputChanged(int input);

Q_SIGNALS:

    void rightClickMenuKnobPopulated();

    void s_refreshPreviewsAfterProjectLoadRequested();

    void hideInputsKnobChanged(bool hidden);

    void refreshIdentityStateRequested();

    /**
     * @brief The way this node maps overlay points between its inputs and its output changed
     * without a knob or input change, for example when an asynchronous map image finished.
     **/
    void overlayMapChanged();

    void availableViewsChanged();

    void layerSelectionChanged();

    /**
     * @brief Emitted by refreshChannelSelectors() and relistLayerKnobs(): the layer/channel knob
     * GUIs list their layers themselves and only need to know that the input's present layers
     * may have changed.
     **/
    void layerListRefreshed();

    void settingsPanelClosed(bool);

    void persistentMessageChanged();

    /**
     * @brief Emitted for every node whose effective data kind may have changed, which is the whole
     * connected component the change reaches and not only the node whose input was edited: kinds
     * resolve bidirectionally, so an edit downstream can retype nodes upstream of it.
     **/
    void dataKindChanged();

    void inputsInitialized();

    void inputLabelChanged(int, QString);

    void knobsInitialized();

    /*
     * @brief Emitted whenever an input changed on the GUI. Note that at the time this signal is emitted, the value returned by
     * getInput() is not necessarily the same as the value returned by getGuiInput() since the node might still be rendering.
     */
    void inputChanged(int);

    /**
     * @brief Emitted once inputs or outputs changed during a render take effect, so getInput()
     * and getOutputs_mt_safe() now match what inputChanged announced.
     **/
    void connectionsCommitted();

    void outputsChanged();

    void activated(bool triggerRender);

    void deactivated(bool triggerRender);

    void canUndoChanged(bool);

    void canRedoChanged(bool);

    void scriptNameChanged(QString);

    /**
     * @brief Emitted when the user colour is set, changed or reset, whichever path did it.
     **/
    void userColorChanged();

    void inputEdgeLabelChanged(int, QString);

    void inputVisibilityChanged(int);

    void refreshEdgesGUI();

    void previewImageChanged(double);

    void previewRefreshRequested(double);

    void renderingStarted();

    void executionCountChanged();

    void inputExecutionCountChanged();

    void renderingEnded();

    ///how much has just changed, this not the new value but the difference between the new value
    ///and the old value
    void pluginMemoryUsageChanged(qint64 mem);

    ///Called when a knob is either slaved or unslaved
    void knobsLinksChanged();

    /// Emitted when a knob of this node joins or leaves a link group, or a node it is linked to is
    /// deactivated, activated or destroyed.
    void linksChanged();

    /// Emitted when a shape, layer or track of this node is added, removed, moved or renamed.
    void itemsChanged();

    void knobSlaved();

    void previewKnobToggled();

    void templateDisplayChanged();

    void executionChanged();

    // Emitted from the thread that recorded the fallback, which is often a render thread: connect it queued.
    void forcedGpuFallbackChanged();

    // Emitted on a Group's node when a descendant's fallback text changes, or a node with one is added or removed;
    // from any thread, like forcedGpuFallbackChanged().
    void descendantForcedGpuFallbackChanged();

    void disabledKnobToggled(bool disabled);

    void streamWarningsChanged();
    void nodeExtraLabelChanged(QString);


    void mustDequeueActions();

protected:
    /**
     * @brief Marks the hash of this node, and of every node downstream of it, for a recompute
     * when each is next read. Callable from any thread.
     **/
    void computeHash();

    /**
     * @brief Runs edit with render starts of this node held off, and marks the hash before they
     * are let in again when edit returns true.
     **/
    void editBeforeRenderStarts(const std::function<bool()>& edit);

private:


    void declareRotoPythonField();
    void declareTrackerPythonField();

    std::string makeCacheInfo() const;

    void setNodeIsRenderingInternal(std::list<NodeWPtr>& markedNodes,
                                    const AbortableRenderInfoPtr& started);

    /**
     * @brief Sets ok to whether this node's hash depends on input's, as hashDependsOn() with no
     * knob does.
     **/
    void isNodeUpstream(const Node* input, bool* ok) const;

    void declareNodeVariableToPython(const std::string& nodeName);
    void setNodeVariableToPython(const std::string& oldName, const std::string& newName);
    void deleteNodeVariableToPython(const std::string& nodeName);

    /**
     * @brief The scripts the functions above run, empty when there is nothing to run.
     **/
    std::string makeNodeVariableDeclarationScript(const std::string& nodeName);
    std::string makePythonFieldsScript();
    std::string makeNodeVariableDeletionScript(const std::string& nodeName);

    void restoreKnobsExpressionFunctions();

    /**
     * @brief Defines again the expression functions of this node's knobs and, for a group, of
     * every node inside it, which name the node by the path it had when they were defined.
     **/
    void redefineKnobsExpressionFunctions();

    /**
     * @brief Leaves deleting this node's Python variable to the end of the PythonDeclarationBatch.
     **/
    void queueNodeVariableDeletion();

    /**
     * @brief Keeps a reference to this node's Python object, about to be deleted from its parent,
     * so that activate() can put it back with its parameters and expression functions.
     **/
    void stashPythonObject();

    /**
     * @brief Puts the stashed object back under this node's name unless the name has changed or
     * something else holds it, then lets go of the stash.
     **/
    void restoreStashedPythonObject();
    void releaseStashedPythonObject();

    /**
     * @brief While a PythonDeclarationBatch is open, leaves declaring the Python variable and
     * parameters of this node being created to its end and returns true.
     **/
    bool deferPythonDeclarationToBatch();

    /**
     * @brief Leaves the creation callback and the recheck of expressions naming this node to the
     * end of the batch when its declaration was left to it, returning whether it was.
     **/
    bool finishCreationInPythonDeclarationBatch(bool userEdited);

    static void runPendingPythonDeclarations();

    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief An InspectorNode is a type of node that is able to have a dynamic number of inputs.
 * Only 1 input is considered to be the "active" input of the InspectorNode, but several inputs
 * can be connected. This Node is suitable for effects that take only 1 input in parameter.
 * This is used for example by the Viewer, to be able to switch quickly from several inputs
 * while still having 1 input active.
 **/
class InspectorNode
    : public Node
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    InspectorNode(const AppInstancePtr& app,
                  const NodeCollectionPtr& group,
                  Plugin* plugin);

    virtual ~InspectorNode();

    /**
     * @brief Same as connectInputBase but refuses a connection the input already has.
     **/
    virtual bool connectInput(const NodePtr& input, int inputNumber) OVERRIDE;
    virtual int getPreferredInputForConnection() const OVERRIDE FINAL;
    virtual int getPreferredInputForConnection(const std::optional<DataKindEnum>& upstreamKind,
                                               const std::vector<int>& excludedInputs = std::vector<int>()) const OVERRIDE FINAL;
    virtual int getPreferredInput() const OVERRIDE FINAL;

    void refreshActiveInputs(int inputNbChanged, bool isASide);

    void setInputA(int inputNb);

    void setInputB(int inputNb);

    void getActiveInputs(int & a, int &b) const;

    void setActiveInputAndRefresh(int inputNb, bool isASide);

Q_SIGNALS:

    void refreshOptionalState();

    void activeInputsChanged();

private:

    int getPreferredInputInternal(bool connected) const;


    mutable QMutex _activeInputsMutex;
    int _activeInputs[2]; //< indexes of the inputs used for the wipe
};


class RenderingFlagSetter
{
    NodeWPtr node;
    std::list<NodeWPtr> nodes;
    const AbortableRenderInfo* startedBy;

public:
    /** @brief started: the render setting the flag, marked as started once it holds each node. */
    explicit RenderingFlagSetter(const NodePtr& n,
                                 const AbortableRenderInfoPtr& started = AbortableRenderInfoPtr());

    ~RenderingFlagSetter();
};

/**
 * @brief Decides whether a result derived from a node may be stored in a cache under a hash of
 * that node. Construct it before the derive, after the cache missed, and ask allowsStoreUnder()
 * once the result is ready. A knob stores its value before it marks the hash, and a hash can
 * leave a state and come back to it during a derive, so a hash read once cannot vouch for what
 * the derive saw. The store is allowed only if, in this order, the hash is clean and equal to
 * the key, no knob content write is in flight, and the node's mark count has not moved since
 * construction. Any write whose value either the derive or the hash could have read began before
 * the in-flight check, so it has finished and raised its marks by then; marks raised after
 * construction refuse the store, and marks raised before it came before the derive's reads and
 * the hash's recompute alike, so a hash left dirty since before construction is recomputed at the
 * check when no mark has been raised since. Only writes in flight at the very check refuse the store, so the
 * settled case keeps caching while knobs of unrelated nodes are being dragged.
 *
 * Under a render context the key is the node's hash with its context key folded in
 * (mixRenderContextKey()), so the hash check compares the key with the clean hash mixed with
 * contextKey: the key of the context the result is derived and stored under, 0 for none. A key
 * folded with another context's key, or a plain hash stored for a derive that read a context, is
 * refused like a stale one. context is the node's context restricted to what it reads (see
 * restrictContextToNode()), null for none; its hash is the context key. The bindings it holds are
 * read live from their knobs, so the store is also refused when a bound knob no longer has the
 * content the key's binding identity stands for, or its node was marked since construction.
 **/
class CleanHashSnapshot {
public:
    CleanHashSnapshot(const NodePtr& node,
                      const RenderContextPtr& context);

    /// False for a null node, which has no hash to store under.
    bool allowsStoreUnder(U64 hash) const;

private:
    NodePtr _node;
    U64 _contextKey;
    U64 _marks;
    RenderContextBindingsSnapshot _bindings;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_NODE_H

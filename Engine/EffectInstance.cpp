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

#include "EffectInstance.h"
#include "EffectInstancePrivate.h"

#include <algorithm> // min, max
#include <atomic>
#include <bitset>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QCoreApplication>
#include <QDebug>
#include <QMutex>
#include <QReadWriteLock>
#include <QThread>
#include <QtConcurrentMap> // QtCore on Qt4, QtConcurrent on Qt5
#include <QtConcurrentRun> // QtCore on Qt4, QtConcurrent on Qt5

#include "Global/QtCompat.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/BlockingBackgroundRender.h"
#include "Engine/ContentHasher.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/FrameArgsOverlay.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GPUContextPool.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Log.h"
#include "Engine/MemoryInfo.h" // printAsRAM
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/OSGLContext.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OfxImageEffectInstance.h"
#include "Engine/OfxOverlayInteract.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/OverlayImage.h"
#include "Engine/OverlaySupport.h"
#include "Engine/PluginMemory.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Engine/Timer.h"
#include "Engine/Transform.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

//#define NATRON_ALWAYS_ALLOCATE_FULL_IMAGE_BOUNDS


NATRON_NAMESPACE_ENTER


class KnobFile;
class KnobOutputFile;


void
EffectInstance::addThreadLocalInputImageTempPointer(int inputNb,
                                                    const ImagePtr & img)
{
    _imp->addInputImageTempPointer(inputNb, img);
}

namespace {

QMutex&
liveEffectsMutex()
{
    // Leaked: effects may outlive static destruction.
    static QMutex* mutex = new QMutex();

    return *mutex;
}

std::unordered_map<const KnobHolder*, EffectInstance*>&
liveEffects()
{
    static std::unordered_map<const KnobHolder*, EffectInstance*>* effects = new std::unordered_map<const KnobHolder*, EffectInstance*>();

    return *effects;
}

void
registerLiveEffect(EffectInstance* effect)
{
    QMutexLocker k(&liveEffectsMutex());

    liveEffects()[effect] = effect;
}

// Set by markComponentsProvisional() during the getComponentsNeededAndProduced() call the thread
// is in; one per thread because a node's answer asks the nodes upstream for theirs on the same thread.
thread_local bool computingProvisionalComponents = false;

// Set by markActionResultsProvisional() during the metadata or RoD derivation the thread is in; one
// per thread for the same reason as computingProvisionalComponents.
thread_local bool computingProvisionalActionResults = false;

typedef std::tuple<const EffectInstance*, U64, double, int> ProvisionalFrameKey;
typedef std::tuple<const EffectInstance*, U64, double, int, unsigned int> ProvisionalRoDKey;

struct ProvisionalRoD {
    U64 generation;
    StatusEnum status;
    RectD rod;
    bool isProjectFormat;
};

// Each answer with the generation of the cache it would have been stored in.
struct ProvisionalAnswers {
    std::map<ProvisionalFrameKey, std::pair<U64, NodeMetadataConstPtr>> metadata;
    std::map<std::pair<const EffectInstance*, U64>, std::pair<U64, NodeMetadataConstPtr>> timeInvariantMetadata;
    std::map<ProvisionalFrameKey, std::pair<U64, ImageMetadata>> outputMetadata;
    std::map<ProvisionalRoDKey, ProvisionalRoD> regionsOfDefinition;
};

thread_local int provisionalScopeDepth = 0;
// Allocated at the first provisional answer only, so that the threads that never give one pay nothing.
thread_local ProvisionalAnswers* provisionalAnswers = nullptr;

ProvisionalAnswers*
provisionalAnswersToFill()
{
    if (provisionalScopeDepth == 0) {
        return nullptr;
    }
    if (!provisionalAnswers) {
        provisionalAnswers = new ProvisionalAnswers;
    }

    return provisionalAnswers;
}

template <typename Key, typename Value>
const Value*
findProvisionalAnswer(const std::map<Key, std::pair<U64, Value>>& answers,
                      const Key& key,
                      U64 generation)
{
    typename std::map<Key, std::pair<U64, Value>>::const_iterator found = answers.find(key);
    if ((found == answers.end()) || (found->second.first != generation)) {
        return nullptr;
    }
    computingProvisionalActionResults = true;

    return &found->second.second;
}
} // anon namespace

EffectInstance::ProvisionalActionResultsScope::ProvisionalActionResultsScope()
    : _outer(computingProvisionalActionResults)
{
    computingProvisionalActionResults = false;
    ++provisionalScopeDepth;
}

EffectInstance::ProvisionalActionResultsScope::~ProvisionalActionResultsScope()
{
    computingProvisionalActionResults = _outer || computingProvisionalActionResults;
    if ((--provisionalScopeDepth == 0) && provisionalAnswers) {
        delete provisionalAnswers;
        provisionalAnswers = nullptr;
    }
}

bool
EffectInstance::ProvisionalActionResultsScope::provisional() const
{
    return computingProvisionalActionResults;
}

bool
EffectInstance::findProvisionalOutputMetadata(U64 hash,
                                              double time,
                                              ViewIdx view,
                                              U64 generation,
                                              ImageMetadata* metadata) const
{
    if (!provisionalAnswers) {
        return false;
    }
    const ImageMetadata* found = findProvisionalAnswer(provisionalAnswers->outputMetadata, ProvisionalFrameKey(this, hash, time, view.value()), generation);
    if (!found) {
        return false;
    }
    *metadata = *found;

    return true;
}

void
EffectInstance::rememberProvisionalOutputMetadata(U64 hash,
                                                  double time,
                                                  ViewIdx view,
                                                  U64 generation,
                                                  const ImageMetadata& metadata) const
{
    ProvisionalAnswers* answers = provisionalAnswersToFill();
    if (answers) {
        answers->outputMetadata[ProvisionalFrameKey(this, hash, time, view.value())] = std::make_pair(generation, metadata);
    }
}

EffectInstance::EffectInstance(NodePtr node)
    : NamedKnobHolder( node ? node->getApp() : AppInstancePtr() )
    , _node(node)
    , _imp( new Implementation(this) )
{
    registerLiveEffect(this);
    if (node) {
        if ( !node->isRenderScaleSupportEnabledForPlugin() ) {
            setSupportsRenderScaleMaybe(eSupportsNo);
        }
    }
}

EffectInstance::EffectInstance(const EffectInstance& other)
    : NamedKnobHolder(other)
    , LockManagerI<Image>()
    , std::enable_shared_from_this<EffectInstance>()
    , _node( other.getNode() )
    , _imp( new Implementation(*other._imp) )
{
    _imp->_publicInterface = this;
    registerLiveEffect(this);
}

namespace {

/*
 * The edits a Viewer gesture makes, from the press an overlay takes to its release, form one undo
 * step: a drag is one undo, as an edit in the settings panel is. Overlay events arrive on the main
 * thread only, so one step at a time is open.
 */
struct OverlayEditStep {
    EffectInstance* owner = nullptr;
    std::weak_ptr<UndoRecorderI> recorder;
};

OverlayEditStep&
overlayEditStep()
{
    static OverlayEditStep step;

    return step;
}

void
closeOpenOverlayEditStep()
{
    OverlayEditStep& step = overlayEditStep();

    if (!step.owner) {
        return;
    }
    // A draw-list press opens a gesture its release ends; a release that never reached the owner
    // must not leave it open, or later edits of the owner would fold into the lost drag's step.
    step.owner->endUndoGesture();
    step.owner = nullptr;
    UndoRecorderPtr recorder = step.recorder.lock();
    step.recorder.reset();
    if (recorder) {
        recorder->closeStep();
    }
}

void
closeOverlayEditStepOf(const EffectInstance* effect)
{
    if (overlayEditStep().owner == effect) {
        closeOpenOverlayEditStep();
    }
}

// A step still open here lost its release, for instance to a panel closed mid-drag: it ends now
// rather than absorbing unrelated edits.
void
openOverlayEditStep(EffectInstance* effect)
{
    closeOpenOverlayEditStep();
    OverlayEditStep& step = overlayEditStep();
    // Owned even with no recorder, so that closing the step still ends the owner's gesture.
    step.owner = effect;
    AppInstancePtr app = effect->getApp();
    UndoRecorderPtr recorder = app ? app->getUndoRecorder() : UndoRecorderPtr();
    if (!recorder) {
        return;
    }
    NodePtr node = effect->getNode();
    QString label = node ? QString::fromUtf8(node->getLabel().c_str()) : QString();
    recorder->openStep(EffectInstance::tr("Edit %1 in Viewer").arg(label).toStdString());
    step.recorder = recorder;
}

} // anonymous namespace

void
EffectInstance::closeOverlayEditStep()
{
    assert(QThread::currentThread() == qApp->thread());
    closeOpenOverlayEditStep();
}

void
EffectInstance::closeOverlayEditStepIfOwner() const
{
    assert(QThread::currentThread() == qApp->thread());
    closeOverlayEditStepOf(this);
}

EffectInstance::~EffectInstance()
{
    {
        // Together, so that under the mutex a knob's holder is either a registered effect or no
        // effect at all: lockHolder() can then tell a dying effect from another kind of holder.
        QMutexLocker k(&liveEffectsMutex());
        liveEffects().erase(this);
        detachKnobs();
    }
    if (qApp && (QThread::currentThread() == qApp->thread())) {
        closeOverlayEditStepOf(this);
    }
    retireSceneInputContextIds();
}

EffectInstancePtr
EffectInstance::lockHolder(const KnobI& knob,
                           KnobHolder** holder)
{
    QMutexLocker k(&liveEffectsMutex());
    KnobHolder* loaded = knob.getHolder();
    std::unordered_map<const KnobHolder*, EffectInstance*>::const_iterator found = liveEffects().find(loaded);

    if (found == liveEffects().end()) {
        *holder = loaded;

        return EffectInstancePtr();
    }
    // Unregistering waits on the mutex, so a registered effect is not freed yet. One whose last owner is
    // gone already fails to lock.
    EffectInstancePtr effect = found->second->weak_from_this().lock();
    *holder = effect ? loaded : 0;

    return effect;
}

void
EffectInstance::lock(const ImagePtr & entry)
{
    NodePtr n = _node.lock();

    n->lock(entry);
}

bool
EffectInstance::tryLock(const ImagePtr & entry)
{
    NodePtr n = _node.lock();

    return n->tryLock(entry);
}

void
EffectInstance::unlock(const ImagePtr & entry)
{
    NodePtr n = _node.lock();

    n->unlock(entry);
}

/**
 * @brief Add the layers from the inputList to the toList if they do not already exist in the list.
 * For the color layer, if it already existed in toList it is replaced by the value in inputList
 **/
static void
mergeLayersList(const std::list<ImageLayerDesc>& inputList,
                std::list<ImageLayerDesc>* toList)
{
    for (std::list<ImageLayerDesc>::const_iterator it = inputList.begin(); it != inputList.end(); ++it) {

        std::list<ImageLayerDesc>::iterator foundMatch = ImageLayerDesc::findEquivalentLayer(*it, toList->begin(), toList->end());

        // If we found the color layer, replace it by this color layer which may have changed (e.g: input was Color.RGB but this node Color.RGBA)
        if (foundMatch != toList->end()) {
            toList->erase(foundMatch);
        }
        toList->push_back(*it);

    } // for each input components
} // mergeLayersList

/**
 * @brief The registry snapshot as a plain list, in registry order (built-ins first), the
 * shape every getAvailableLayers()-adjacent caller here expects.
 **/
static std::list<ImageLayerDesc>
getRegisteredProjectLayersList(const ProjectPtr& project)
{
    std::list<ImageLayerDesc> ret;
    std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();

    LayerRegistry::toStoragePlanes(snapshot, &ret);
    return ret;
}

/**
 * @brief Remove any layer from the toRemove list from toList.
 **/
static void
removeFromLayersList(const std::list<ImageLayerDesc>& toRemove,
                     std::list<ImageLayerDesc>* toList)
{
    for (std::list<ImageLayerDesc>::const_iterator it = toRemove.begin(); it != toRemove.end(); ++it) {
        std::list<ImageLayerDesc>::iterator foundMatch = ImageLayerDesc::findEquivalentLayer<std::list<ImageLayerDesc>::iterator>(*it, toList->begin(), toList->end());
        if (foundMatch != toList->end()) {
            toList->erase(foundMatch);
        }
    } // for each input components

} // removeFromLayersList

// Same ID and same channels, so colour layouts differ from each other, unlike findEquivalentLayer().
static bool
containsIdenticalLayer(const std::list<ImageLayerDesc>& list,
                       const ImageLayerDesc& layer)
{
    for (std::list<ImageLayerDesc>::const_iterator it = list.begin(); it != list.end(); ++it) {
        if ((it->getLayerID() == layer.getLayerID()) && (it->getChannels() == layer.getChannels())) {
            return true;
        }
    }

    return false;
}

const std::vector<std::string>&
EffectInstance::getUserLayers(std::string (*encode)(const ImageLayerDesc&)) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();
    assert(tls);
    tls->userLayerStrings.clear();

    std::list<ImageLayerDesc> projectLayers = getRegisteredProjectLayersList(getApp()->getProject());

    for (std::list<ImageLayerDesc>::iterator it = projectLayers.begin(); it != projectLayers.end(); ++it) {
        tls->userLayerStrings.push_back(encode(*it));
    }
    return tls->userLayerStrings;
}

void
EffectInstance::clearPluginMemoryChunks()
{
    // This will remove the mem from the pluginMemoryChunks list
    QMutexLocker l(&_imp->pluginMemoryChunksMutex);
    for (std::list<PluginMemoryWPtr>::iterator it = _imp->pluginMemoryChunks.begin(); it!=_imp->pluginMemoryChunks.end(); ++it) {
        PluginMemoryPtr mem = it->lock();
        if (!mem) {
            continue;
        }
        mem->setUnregisterOnDestructor(false);
    }
    _imp->pluginMemoryChunks.clear();
}

#ifdef DEBUG
void
EffectInstance::setCanSetValue(bool can)
{
    _imp->tlsData->getOrCreateTLSData()->canSetValue.push_back(can);
}

void
EffectInstance::invalidateCanSetValueFlag()
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    assert(tls);
    assert( !tls->canSetValue.empty() );
    tls->canSetValue.pop_back();
}

bool
EffectInstance::isDuringActionThatCanSetValue() const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls) {
        return true;
    }
    if ( tls->canSetValue.empty() ) {
        return true;
    }

    return tls->canSetValue.back();
}

#endif //DEBUG

ParallelRenderArgsPtr
EffectInstance::createParallelRenderArgs(double time,
                                         ViewIdx view,
                                         bool isRenderUserInteraction,
                                         bool isSequential,
                                         U64 nodeHash,
                                         const AbortableRenderInfoPtr& abortInfo,
                                         const NodePtr& treeRoot,
                                         int visitsCount,
                                         const NodeFrameRequestPtr& nodeRequest,
                                         int textureIndex,
                                         const TimeLine* timeline,
                                         bool isAnalysis,
                                         bool isDuringPaintStrokeCreation,
                                         const NodesList& rotoPaintNodes,
                                         RenderSafetyEnum currentThreadSafety,
                                         PluginOpenGLRenderSupport currentOpenGLSupport,
                                         bool draftMode,
                                         const RenderStatsPtr& stats) const
{
    ParallelRenderArgsPtr args = std::make_shared<ParallelRenderArgs>();

    args->time = time;
    args->timeline = timeline;
    args->view = view;
    args->isRenderResponseToUserInteraction = isRenderUserInteraction;
    args->isSequentialRender = isSequential;
    args->request = nodeRequest;
    if (nodeRequest) {
        args->nodeHash = nodeRequest->nodeHash;
    } else {
        args->nodeHash = nodeHash;
    }
    assert(abortInfo);
    args->abortInfo = abortInfo;
    args->treeRoot = treeRoot;
    args->visitsCount = visitsCount;
    args->textureIndex = textureIndex;
    args->isAnalysis = isAnalysis;
    args->isDuringPaintStrokeCreation = isDuringPaintStrokeCreation;
    args->currentThreadSafety = currentThreadSafety;
    args->currentOpenglSupport = currentOpenGLSupport;
    args->rotoPaintNodes = rotoPaintNodes;
    args->draftMode = draftMode;
    args->tilesSupported = getNode()->getCurrentSupportTiles();
    args->stats = stats;

    return args;
}

const TLSHolderBase*
EffectInstance::getTLSHolder() const
{
    return _imp->tlsData.get();
}

bool
EffectInstance::getThreadLocalRotoPaintTreeNodes(NodesList* nodes) const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (!args) {
        return false;
    }
    *nodes = args->rotoPaintNodes;

    return true;
}

ParallelRenderArgsPtr
EffectInstance::copyFrameArgsDuringPaintStroke(bool duringPaintStroke) const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (!args) {
        return ParallelRenderArgsPtr();
    }
    ParallelRenderArgsPtr copy = copyFrameArgs(args);
    copy->isDuringPaintStrokeCreation = duringPaintStroke;

    return copy;
}

FrameArgsToken
EffectInstance::setDuringPaintStrokeCreationThreadLocal(bool duringPaintStroke)
{
    ParallelRenderArgsPtr copy = copyFrameArgsDuringPaintStroke(duringPaintStroke);

    if (!copy) {
        return FrameArgsToken();
    }

    return FrameArgsToken(this, copy);
}

FrameArgsToken::FrameArgsToken()
    : _chain()
    , _installed(false)
{
}

FrameArgsToken::FrameArgsToken(const EffectInstance* effect,
                               const ParallelRenderArgsPtr& args)
    : _chain()
    , _installed(false)
{
    if (!effect || !args) {
        return;
    }
    _chain = FrameArgsScope(effect->getTLSHolder(), args);
    _installed = true;
}

FrameArgsToken::FrameArgsToken(const Pushes& pushes)
    : _chain()
    , _installed(false)
{
    FrameArgsOverlay::Entries entries;

    entries.reserve(pushes.size());
    for (Pushes::const_iterator it = pushes.begin(); it != pushes.end(); ++it) {
        if (it->first && it->second) {
            entries.push_back(FrameArgsOverlay::Entry(it->first->getTLSHolder(), it->second));
        }
    }
    _installed = !entries.empty();
    _chain = FrameArgsScope(std::move(entries));
}

FrameArgsToken::~FrameArgsToken()
{
}

FrameArgsToken::FrameArgsToken(FrameArgsToken&& other) noexcept
    : _chain(std::move(other._chain))
    , _installed(other._installed)
{
    other._installed = false;
}

FrameArgsToken&
FrameArgsToken::operator=(FrameArgsToken&& other) noexcept
{
    if (this != &other) {
        _chain = std::move(other._chain);
        _installed = other._installed;
        other._installed = false;
    }

    return *this;
}

void
FrameArgsToken::leaveInstalled()
{
    _chain.leaveInstalled();
    _installed = false;
}

ParallelRenderArgsPtr
EffectInstance::getFrameArgs() const
{
    return FrameArgsOverlay::lookup(getTLSHolder());
}

AbortableRenderInfoPtr
EffectInstance::getRefinementInfo() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();
    const AbortableRenderInfoPtr info = args ? args->abortInfo.lock() : AbortableRenderInfoPtr();

    return (info && info->acceptsRefinement()) ? info : AbortableRenderInfoPtr();
}

bool
EffectInstance::isRenderingTLS() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    return args && !args->isInstanceChangedAction;
}

bool
EffectInstance::isRenderingOwnSequence() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    // Only an OutputSchedulerThread render roots its frames at the output it drives and flags them
    // sequential; previews, analyses and input fetches root at a node but are never sequential.
    return args && args->isSequentialRender && args->treeRoot && (args->treeRoot == getNode());
}

U64
EffectInstance::getHash() const
{
    NodePtr n = _node.lock();

    return n ? n->getHashValue() : 0;
}

namespace {
struct UdimTileVersionKey {
    const Node* node;
    int tile;
    double time;
    int view;

    bool operator<(const UdimTileVersionKey& other) const
    {
        return std::tie(node, tile, time, view) < std::tie(other.node, other.tile, other.time, other.view);
    }
};

struct UdimTileVersionWalk {
    std::map<UdimTileVersionKey, U64> versions;
    std::set<UdimTileVersionKey> inProgress;
};

thread_local UdimTileVersionWalk* currentUdimTileVersionWalk = nullptr;

class UdimTileVersionWalkScope {
public:
    UdimTileVersionWalkScope()
        : _owned()
    {
        if (!currentUdimTileVersionWalk) {
            _owned.emplace();
            currentUdimTileVersionWalk = &*_owned;
        }
    }

    ~UdimTileVersionWalkScope()
    {
        if (_owned) {
            currentUdimTileVersionWalk = nullptr;
        }
    }

    bool isOutermost() const
    {
        return _owned.has_value();
    }

    UdimTileVersionWalk& walk() const
    {
        return *currentUdimTileVersionWalk;
    }

private:
    std::optional<UdimTileVersionWalk> _owned;
};

U64
udimTileVersionOf(const Node& node,
                  int tile,
                  double time,
                  ViewIdx view)
{
    EffectInstancePtr effect = node.getEffectInstance();
    if (!effect) {
        return 0;
    }
    UdimTileVersionWalkScope scope;
    if (scope.isOutermost()) {
        // Refreshed once here: the hashes read deeper in the walk are then the stored ones.
        (void)node.getContentHash();
    }
    UdimTileVersionWalk& walk = scope.walk();
    const UdimTileVersionKey key = { &node, tile, time, view.value() };
    std::map<UdimTileVersionKey, U64>::const_iterator found = walk.versions.find(key);
    if (found != walk.versions.end()) {
        return found->second;
    }
    if (!walk.inProgress.insert(key).second) {
        return node.getStoredContentHash();
    }
    const U64 version = effect->getUdimTileHash(tile, time, view);
    walk.inProgress.erase(key);
    walk.versions[key] = version;

    return version;
}
} // anonymous namespace

U64
udimTileVersion(const NodePtr& node,
                int tile,
                double time,
                ViewIdx view)
{
    return node ? udimTileVersionOf(*node, tile, time, view) : 0;
}

U64
EffectInstance::getUdimTileHash(int tile,
                                double time,
                                ViewIdx view)
{
    NodePtr node = getNode();
    if (!node) {
        return 0;
    }
    const std::function<U64(const Node&)> inputVersion = [tile, time, view](const Node& input) -> U64 {
        return udimTileVersionOf(input, tile, time, view);
    };

    return node->computeContentHashOverInputs(inputVersion);
}

namespace {

/**
 * @brief Whether the actions running on this thread answer for a context under which effect's
 * output has another key than the one of args, the frame args installed on it, and if so that key.
 **/
bool
actingUnderOtherKey(const EffectInstance* effect,
                    const ParallelRenderArgsPtr& args,
                    U64* key)
{
    if (!args || !renderContextsInUse()) {
        return false;
    }
    RenderContextPtr acting;
    if (!ActionContextScope::current(&acting) || (acting == args->context)) {
        return false;
    }
    *key = restrictContextToNode(acting, effect->getNode(), 0);

    return *key != args->contextKey;
}

/**
 * @brief The render hash args give, for the context they carry.
 **/
U64
argsRenderHash(const ParallelRenderArgsPtr& args)
{
    return args->request ? args->request->nodeHash : args->nodeHash;
}

bool
hasNoContextKey(const ParallelRenderArgsPtr& args)
{
    return args->contextKey == 0;
}
} // anonymous namespace

RenderContextPtr
EffectInstance::getCurrentRenderContext() const
{
    if (!renderContextsInUse()) {
        return RenderContextPtr();
    }
    RenderContextPtr acting;
    if (ActionContextScope::current(&acting)) {
        return acting;
    }
    const ParallelRenderArgsPtr args = getFrameArgs();

    return args ? args->context : RenderContextPtr();
}

U64
EffectInstance::getCurrentRenderContextKey() const
{
    if (!renderContextsInUse()) {
        return 0;
    }

    return restrictContextToNode(getCurrentRenderContext(), getNode(), 0);
}

RenderContextPtr
EffectInstance::getCurrentRestrictedRenderContext() const
{
    if (!renderContextsInUse()) {
        return RenderContextPtr();
    }
    RenderContextPtr restricted;
    (void)restrictContextToNode(getCurrentRenderContext(), getNode(), &restricted);

    return restricted;
}

bool
EffectInstance::getInputActionContext(int inputNb,
                                      double time,
                                      ViewIdx view,
                                      RenderContextPtr* context) const
{
    // Not gated on renderContextsInUse(): the context asked for here may be the first one built.
    if (inputNb < 0) {
        return false;
    }
    std::vector<RenderContextPtr> inputContexts;
    if (!getInputContexts(inputNb, time, view, getCurrentRenderContext(), &inputContexts) || inputContexts.empty()) {
        return false;
    }
    // Of several, the last pulled: the input is read under variables it renders under, as it is
    // where a scheduler splitting the pulls into steps asks the last step's.
    *context = inputContexts.back();

    return true;
}

std::shared_ptr<void>
EffectInstance::reserveActionsCacheState()
{
    ActionsCachePtr cache = _imp->actionsCache;

    cache->reserveState();

    return std::shared_ptr<void>(nullptr, [cache](void*) { cache->releaseState(); });
}

U64
EffectInstance::getRenderHash() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (!args) {
        // No frame args: the GUI hash, with the key of the context the actions on this thread
        // answer for folded in, so an input queried under a consumer's context outside a render
        // keys its cached answers apart from the empty context's.
        RenderContextPtr acting;
        if (renderContextsInUse() && ActionContextScope::current(&acting) && acting) {
            const U64 key = restrictContextToNode(acting, getNode(), 0);
            if (key != 0) {
                return mixRenderContextKey(getHash(), key);
            }
        }

        return getHash();
    }

    // Asked under a context its installed args do not carry (an input queried by a consumer acting
    // under one), the node answers with its context-free hash with that context's key folded in, as
    // the request pass keys its entry under that context.
    U64 key = 0;
    if (actingUnderOtherKey(this, args, &key)) {
        const ParallelRenderArgsPtr contextFree = FrameArgsOverlay::lookup(getTLSHolder(), hasNoContextKey);
        if (contextFree) {
            return mixRenderContextKey(argsRenderHash(contextFree), key);
        }
    }

    // A request pass was made, Hash for this thread was already computed, use it; else use the hash
    // that was computed when we set the ParallelRenderArgs TLS
    return argsRenderHash(args);
}

bool
EffectInstance::Implementation::aborted(bool isRenderResponseToUserInteraction,
                                        const AbortableRenderInfoPtr& abortInfo,
                                        const EffectInstancePtr& treeRoot)
{
    if (!isRenderResponseToUserInteraction) {
        // Rendering is playback or render on disk

        // If we have abort info, e just peek the atomic int inside the abort info, this is very fast
        if ( abortInfo && abortInfo->isAborted() ) {
            return true;
        }

        // Fallback on the flag set on the node that requested the render in OutputSchedulerThread
        if (treeRoot) {
            OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>( treeRoot.get() );
            assert(effect);
            if (effect) {
                return effect->isSequentialRenderBeingAborted();
            }
        }

        // We have no other means to know if abort was called
        return false;
    } else {
        // This is a render issued to refresh the image on the Viewer

        if ( !abortInfo || !abortInfo->canAbort() ) {
            // We do not have any abortInfo set or this render is not abortable. This should be avoided as much as possible!
            return false;
        }

        // This is very fast, we just peek the atomic int inside the abort info
        if ( (int)abortInfo->isAborted() ) {
            return true;
        }

        // If this node can start sequential renders (e.g: start playback like on the viewer or render on disk) and it is already doing a sequential render, abort
        // this render
        OutputEffectInstance* isRenderEffect = dynamic_cast<OutputEffectInstance*>( treeRoot.get() );
        if (isRenderEffect) {
            if ( isRenderEffect->isDoingSequentialRender() ) {
                return true;
            }
        }

        // The render was not aborted
        return false;
    }
}

namespace {
struct LentAbort {
    bool isRenderResponseToUserInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;
};

struct InheritedAbort : LentAbort {
    // The renders of enclosing scopes that lent another one: the work in the innermost scope is
    // done for them too, so it stops when any of them aborts.
    std::vector<LentAbort> outer;
};

thread_local InheritedAbort tInheritedAbort;
} // anonymous namespace

EffectInstance::InheritedAbortScope::InheritedAbortScope(bool isRenderResponseToUserInteraction,
                                                         const AbortableRenderInfoPtr& abortInfo,
                                                         const EffectInstancePtr& treeRoot)
    : _previousUserInteraction(tInheritedAbort.isRenderResponseToUserInteraction)
    , _previousAbortInfo(tInheritedAbort.abortInfo)
    , _previousTreeRoot(tInheritedAbort.treeRoot)
{
    if (_previousAbortInfo && (_previousAbortInfo != abortInfo)) {
        tInheritedAbort.outer.push_back(static_cast<const LentAbort&>(tInheritedAbort));
    }
    tInheritedAbort.isRenderResponseToUserInteraction = isRenderResponseToUserInteraction;
    tInheritedAbort.abortInfo = abortInfo;
    tInheritedAbort.treeRoot = treeRoot;
}

EffectInstance::InheritedAbortScope::~InheritedAbortScope()
{
    // Scopes nest, so the one the constructor kept is the last kept.
    if (_previousAbortInfo && (_previousAbortInfo != tInheritedAbort.abortInfo) && !tInheritedAbort.outer.empty()) {
        tInheritedAbort.outer.pop_back();
    }
    tInheritedAbort.isRenderResponseToUserInteraction = _previousUserInteraction;
    tInheritedAbort.abortInfo = _previousAbortInfo;
    tInheritedAbort.treeRoot = _previousTreeRoot;
}

bool
EffectInstance::getAbortState(bool* isRenderResponseToUserInteraction,
                              AbortableRenderInfoPtr* abortInfo,
                              EffectInstancePtr* treeRoot) const
{
    /* If this thread is an AbortableThread, this function will be extremely fast*/
    AbortableThread* isAbortableThread = dynamic_cast<AbortableThread*>(QThread::currentThread());

    if (isAbortableThread && isAbortableThread->getAbortInfo(isRenderResponseToUserInteraction, abortInfo, treeRoot)) {
        return true;
    }

    /**
       Threads that start a render generally already have the AbortableThread::setAbortInfo function called on them, but
       threads spawned from the thread pool may not: their info comes from this node's frame args, which
       is cached on an AbortableThread.
     **/
    const ParallelRenderArgsPtr args = getFrameArgs();
    AbortableRenderInfoPtr argsAbortInfo = args ? args->abortInfo.lock() : AbortableRenderInfoPtr();

    // Frame args a direct evaluation made up on a pool thread know no render, or carry the lent
    // one: it is answered without being cached on the thread, where it would outlive its scope.
    if (tInheritedAbort.abortInfo && (!argsAbortInfo || (argsAbortInfo == tInheritedAbort.abortInfo))) {
        *isRenderResponseToUserInteraction = tInheritedAbort.isRenderResponseToUserInteraction;
        *abortInfo = tInheritedAbort.abortInfo;
        *treeRoot = tInheritedAbort.treeRoot;

        return true;
    }
    if (!args) {
        return false;
    }
    *isRenderResponseToUserInteraction = args->isRenderResponseToUserInteraction;
    *abortInfo = argsAbortInfo;
    *treeRoot = args->treeRoot ? args->treeRoot->getEffectInstance() : EffectInstancePtr();
    if (isAbortableThread) {
        isAbortableThread->setAbortInfo(*isRenderResponseToUserInteraction, *abortInfo, *treeRoot);
    }

    return true;
}

bool
EffectInstance::aborted() const
{
    bool isRenderUserInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;

    // The internal function that given a AbortableRenderInfoPtr determines if a render was aborted or not
    if (getAbortState(&isRenderUserInteraction, &abortInfo, &treeRoot) && Implementation::aborted(isRenderUserInteraction, abortInfo, treeRoot)) {
        return true;
    }
    for (const LentAbort& outer : tInheritedAbort.outer) {
        if (Implementation::aborted(outer.isRenderResponseToUserInteraction, outer.abortInfo, outer.treeRoot)) {
            return true;
        }
    }

    return false;
} // EffectInstance::aborted

void
adoptThreadAbortState(ParallelRenderArgs* args)
{
    AbortableThread* isAbortableThread = dynamic_cast<AbortableThread*>(QThread::currentThread());
    bool isRenderUserInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;

    if (!args || !isAbortableThread || !isAbortableThread->getAbortInfo(&isRenderUserInteraction, &abortInfo, &treeRoot) || !abortInfo) {
        return;
    }
    args->isRenderResponseToUserInteraction = isRenderUserInteraction;
    args->abortInfo = abortInfo;
    args->treeRoot = treeRoot ? treeRoot->getNode() : NodePtr();
}

void
adoptInheritedAbortState(ParallelRenderArgs* args)
{
    if (!args || !tInheritedAbort.abortInfo) {
        return;
    }
    args->isRenderResponseToUserInteraction = tInheritedAbort.isRenderResponseToUserInteraction;
    args->abortInfo = tInheritedAbort.abortInfo;
    args->treeRoot = tInheritedAbort.treeRoot ? tInheritedAbort.treeRoot->getNode() : NodePtr();
}

bool
EffectInstance::abortIfSuperseded() const
{
    AbortableThread* isAbortableThread = dynamic_cast<AbortableThread*>(QThread::currentThread());
    bool isRenderUserInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;

    if (!isAbortableThread || !isAbortableThread->getAbortInfo(&isRenderUserInteraction, &abortInfo, &treeRoot)) {
        const ParallelRenderArgsPtr args = getFrameArgs();
        if (!args) {
            return false;
        }
        abortInfo = args->abortInfo.lock();
    }
    if (!abortInfo || !abortInfo->canAbort() || !abortInfo->isSuperseded()) {
        return false;
    }
    abortInfo->setAborted();

    return true;
}

bool
EffectInstance::shouldCacheOutput(bool isFrameVaryingOrAnimated,
                                  double time,
                                  ViewIdx view,
                                  int visitsCount) const
{
    NodePtr n = _node.lock();

    return n->shouldCacheOutput(isFrameVaryingOrAnimated, time, view, visitsCount);
}

bool
EffectInstance::admitsOutputToCache(const RenderContextPtr& context,
                                    const ParallelRenderArgs& frameArgs,
                                    bool isFrameVaryingOrAnimated,
                                    double time,
                                    ViewIdx view,
                                    const EffectInstance* caller) const
{
    if (renderContextHasLoopVariables(context)) {
        return false;
    }
    // Whatever the policy: an analysis is likely to ask its input for the same image again.
    if (frameArgs.isAnalysis && (frameArgs.treeRoot->getEffectInstance().get() == caller)) {
        return true;
    }

    return shouldCacheOutput(isFrameVaryingOrAnimated, time, view, frameArgs.visitsCount);
}

bool
EffectInstance::pullsInputsAtScaleOne() const
{
    // For multi-resolution we want input images with exactly the same size as the output image
    return getNode()->useScaleOneImagesWhenRenderScaleSupportIsDisabled() || !supportsMultiResolution();
}

ImageKey
EffectInstance::outputCacheKey(U64 nodeHash,
                               bool isFrameVaryingOrAnimated,
                               double time,
                               ViewIdx view,
                               bool draft,
                               unsigned int renderMappedMipmapLevel) const
{
    return ImageKey(getNode().get(), nodeHash, isFrameVaryingOrAnimated, time, view, draft, renderMappedMipmapLevel == 0 && !pullsInputsAtScaleOne());
}

namespace {

// What entry lacks of atLevel, in pixels at level.
void
restAt(const ImagePtr& entry,
       unsigned int level,
       const RectI& atLevel,
       const RectD& rod,
       double par,
       std::list<RectI>* rest)
{
    RectI at = atLevel;
    if (entry->getMipmapLevel() < level) {
        at = at.upscalePowerOfTwo(level - entry->getMipmapLevel()).intersect(rod.toPixelEnclosing(entry->getMipmapLevel(), par));
    }
    entry->getRestToRender(at, *rest);
}

} // anonymous namespace

ImagePtr
EffectInstance::mostCompleteCacheEntry(const std::list<ImagePtr>& entries,
                                       unsigned int level,
                                       const RectI& atLevel,
                                       const RectD& rod,
                                       double par)
{
    ImagePtr best;
    double bestMissing = 0.;
    int bestRank = 0;
    for (const ImagePtr& entry : entries) {
        std::list<RectI> rest;
        restAt(entry, level, atLevel, rod, par, &rest);
        double missingPixels = 0.;
        for (const RectI& rect : rest) {
            missingPixels += (double)rect.area();
        }
        const int rank = (entry->getStorageMode() == eStorageModeGLTex) ? 0 : (entry->isAllocated() ? 1 : 2);
        if (!best || (missingPixels < bestMissing) || ((missingPixels == bestMissing) && (rank < bestRank))) {
            best = entry;
            bestMissing = missingPixels;
            bestRank = rank;
        }
    }

    return best;
}

EffectInstance::OutputCacheCoverage
EffectInstance::probeOutputInCache(U64 nodeHash,
                                   bool isFrameVaryingOrAnimated,
                                   double time,
                                   ViewIdx view,
                                   unsigned int mipmapLevel,
                                   bool rendersFullScale,
                                   bool probesDraft,
                                   bool acceptsPartial,
                                   const RectI& region,
                                   const RectD& rod,
                                   double par,
                                   const std::list<ImageLayerDesc>& layers,
                                   ImageBitDepthEnum bitdepth,
                                   RectD* missing,
                                   OutputCacheTier* servedBy)
{
    if (layers.empty() || region.isNull()) {
        return OutputCacheCoverage::None;
    }
    bool everyLayerOnDevice = true;
    bool anyLayerOnDisk = false;
    const auto noteTier = [&](const ImagePtr& entry) {
        if (entry->getStorageMode() == eStorageModeGLTex) {
            return;
        }
        everyLayerOnDevice = false;
        anyLayerOnDisk = anyLayerOnDisk || !entry->isAllocated();
    };
    const auto reportTier = [&]() {
        if (servedBy) {
            *servedBy = everyLayerOnDevice ? OutputCacheTier::Device : (anyLayerOnDisk ? OutputCacheTier::Disk : OutputCacheTier::Memory);
        }
    };

    ComponentsNeededMap neededComps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime;
    int passThroughView;
    std::bitset<4> processChannels;
    ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput;
    getComponentsNeededAndProduced_public(nodeHash, time, view, &neededComps, &passThroughLayers, &passThroughTime,
                                          &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    const ComponentsNeededMap::const_iterator foundOutput = neededComps.find(-1);
    const std::list<ImageLayerDesc> outputComponents = foundOutput != neededComps.end() ? foundOutput->second : std::list<ImageLayerDesc>();

    const unsigned int renderLevel = rendersFullScale ? 0 : mipmapLevel;
    const ImageKey nonDraftKey = outputCacheKey(nodeHash, isFrameVaryingOrAnimated, time, view, false, renderLevel);
    const ImageKey draftKey = outputCacheKey(nodeHash, isFrameVaryingOrAnimated, time, view, true, renderLevel);
    const bool pinsOutput = dynamic_cast<DiskCacheNode*>(this) != nullptr;

    const auto coversInFull = [&](const ImagePtr& entry, unsigned int level, const RectI& atLevel) -> bool {
        std::list<RectI> rest;

        restAt(entry, level, atLevel, rod, par, &rest);

        return rest.empty();
    };

    const auto peekEntry = [&](const ImageKey& key, unsigned int level, const ImageLayerDesc& layer, const RectI& atLevel) -> ImagePtr {
        ImagePtr entry;
        key.forEachServingKey(level, 0, layer, bitdepth, [&](const ImageKey& candidate) {
            std::list<ImagePtr> images;
            if (pinsOutput) {
                appPTR->peekPinnedImage(candidate, &images);
            } else {
                appPTR->peekImage(candidate, &images);
            }
            std::list<ImagePtr> usable;
            for (const ImagePtr& image : images) {
                if (image->getParams()->isRodProjectFormat()) {
                    Format projectFormat;
                    getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
                    const RectD canonicalProject = projectFormat.toCanonicalFormat();
                    if (canonicalProject != image->getRoD()) {
                        continue;
                    }
                }
                if (image->getBounds().isNull()) {
                    continue;
                }
                // A device holder's entry has no pin to find it by, so renderRoI would not see it.
                if (pinsOutput && (image->getStorageMode() == eStorageModeGLTex)) {
                    continue;
                }
                // A finer device entry serves too: the scheduler downscales it on the device.
                usable.push_back(image);
            }
            entry = mostCompleteCacheEntry(usable, level, atLevel, rod, par);

            return (bool)entry;
        });

        return entry;
    };
    const auto findEntry = [&](unsigned int level, const ImageLayerDesc& layer, const RectI& atLevel) -> ImagePtr {
        ImagePtr entry = peekEntry(nonDraftKey, level, layer, atLevel);
        if (!entry && probesDraft) {
            entry = peekEntry(draftKey, level, layer, atLevel);
        }

        return entry;
    };

    const RectI renderRegion = rendersFullScale ? region.toCanonical(mipmapLevel, par, rod).toPixelEnclosing(0, par).intersect(rod.toPixelEnclosing(0, par)) : region;
    RectD missingCanonical;
    for (const ImageLayerDesc& layer : layers) {
        const ImageLayerDesc* cachedLayer = ImageKey::cachedLayerForRequest(layer, outputComponents);
        if (!cachedLayer) {
            return OutputCacheCoverage::None;
        }
        if (rendersFullScale) {
            const ImagePtr atRequestedLevel = findEntry(mipmapLevel, *cachedLayer, region);
            if (atRequestedLevel && coversInFull(atRequestedLevel, mipmapLevel, region)) {
                noteTier(atRequestedLevel);
                continue;
            }
        }
        const ImagePtr entry = findEntry(renderLevel, *cachedLayer, renderRegion);
        if (!entry) {
            return OutputCacheCoverage::None;
        }
        // A finer entry's bitmap is carried over by a downscale, whose edges can't be predicted well enough to trust a part.
        if (entry->getMipmapLevel() != renderLevel) {
            if (!coversInFull(entry, renderLevel, renderRegion)) {
                return OutputCacheCoverage::None;
            }
            noteTier(entry);
            continue;
        }
        noteTier(entry);
        std::list<RectI> rest;
        restAt(entry, renderLevel, renderRegion, rod, par, &rest);
        if (!rest.empty() && !acceptsPartial) {
            return OutputCacheCoverage::None;
        }
        for (const RectI& rect : rest) {
            const RectD canonicalRect = rect.toCanonical_noClipping(renderLevel, par);
            if (missingCanonical.isNull()) {
                missingCanonical = canonicalRect;
            } else {
                missingCanonical.merge(canonicalRect);
            }
        }
    }

    reportTier();
    if (missingCanonical.isNull()) {
        return OutputCacheCoverage::Full;
    }
    *missing = missingCanonical;

    return OutputCacheCoverage::Partial;
} // EffectInstance::probeOutputInCache

const std::string &
EffectInstance::getScriptName() const
{
    return getNode()->getScriptName();
}

std::string
EffectInstance::getScriptName_mt_safe() const
{
    return getNode()->getScriptName_mt_safe();
}

std::string
EffectInstance::getFullyQualifiedName() const
{
    return getNode()->getFullyQualifiedName();
}

int
EffectInstance::getRenderViewsCount() const
{
    return getApp()->getProject()->getProjectViewsCount();
}

bool
EffectInstance::hasOutputConnected() const
{
    return getNode()->hasOutputConnected();
}

EffectInstancePtr
EffectInstance::getInput(int n) const
{
    // No node once it is destroyed while a scene worker's job still holds this effect.
    const NodePtr node = getNode();
    NodePtr inputNode = node ? node->getInput(n) : NodePtr();

    if (inputNode) {
        return inputNode->getEffectInstance();
    }

    return EffectInstancePtr();
}

EffectInstancePtr
EffectInstance::getIdentitySource(int identityInputNb) const
{
    if (identityInputNb >= 0) {
        return getInput(identityInputNb);
    }
    if (identityInputNb == kIdentityInternalSource) {
        return getInternalIdentitySource();
    }

    return EffectInstancePtr();
}

std::string
EffectInstance::getInputLabel(int inputNb) const
{
    std::string out;

    out.append( 1, (char)(inputNb + 65) );

    return out;
}

std::string
EffectInstance::getInputHint(int /*inputNb*/) const
{
    return std::string();
}

bool
EffectInstance::retrieveGetImageDataUponFailure(const double time,
                                                const ViewIdx view,
                                                const RenderScale & scale,
                                                const RectD* optionalBoundsParam,
                                                U64* nodeHash_p,
                                                bool* isIdentity_p,
                                                EffectInstancePtr* identityInput_p,
                                                bool* duringPaintStroke_p,
                                                RectD* rod_p,
                                                RoIMap* inputRois_p, //!< output, only set if optionalBoundsParam != NULL
                                                RectD* optionalBounds_p) //!< output, only set if optionalBoundsParam != NULL
{
    /////Update 09/02/14
    /// We now AUTHORIZE GetRegionOfDefinition and isIdentity and getRegionsOfInterest to be called recursively.
    /// It didn't make much sense to forbid them from being recursive.

//#ifdef DEBUG
//    if (QThread::currentThread() != qApp->thread()) {
//        ///This is a bad plug-in
//        qDebug() << getNode()->getScriptName_mt_safe().c_str() << " is trying to call clipGetImage during an unauthorized time. "
//        "Developers of that plug-in should fix it. \n Reminder from the OpenFX spec: \n "
//        "Images may be fetched from an attached clip in the following situations... \n"
//        "- in the kOfxImageEffectActionRender action\n"
//        "- in the kOfxActionInstanceChanged and kOfxActionEndInstanceChanged actions with a kOfxPropChangeReason or kOfxChangeUserEdited";
//    }
//#endif

    ///Try to compensate for the mistake

    *nodeHash_p = getHash();
    *duringPaintStroke_p = getNode()->isDuringPaintStrokeCreation();
    const U64 & nodeHash = *nodeHash_p;

    {
        RECURSIVE_ACTION();
        StatusEnum stat = getRegionOfDefinition(nodeHash, time, scale, view, rod_p);
        if (stat == eStatusFailed) {
            return false;
        }
    }
    const RectD & rod = *rod_p;

    ///OptionalBoundsParam is the optional rectangle passed to getImage which may be NULL, in which case we use the RoD.
    if (!optionalBoundsParam) {
        ///// We cannot recover the RoI, we just assume the plug-in wants to render the full RoD.
        *optionalBounds_p = rod;
        ifInfiniteApplyHeuristic(nodeHash, time, scale, view, optionalBounds_p);
        const RectD & optionalBounds = *optionalBounds_p;

        /// If the region parameter is not set to NULL, then it will be clipped to the clip's
        /// Region of Definition for the given time. The returned image will be m at m least as big as this region.
        /// If the region parameter is not set, then the region fetched will be at least the Region of Interest
        /// the effect has previously specified, clipped the clip's Region of Definition.
        /// (renderRoI will do the clipping for us).


        ///// This code is wrong but executed ONLY IF THE PLUG-IN DOESN'T RESPECT THE SPECIFICATIONS. Recursive actions
        ///// should never happen.
        getRegionsOfInterest(time, scale, optionalBounds, optionalBounds, ViewIdx(0), inputRois_p);
    }

    assert(isSupportedRenderScale(supportsRenderScaleMaybe(), scale));
    const RectI pixelRod = rod.toPixelEnclosing(scale, getRenderMetadata(time, view)->getPixelAspectRatio(-1));
    try {
        int identityInputNb;
        double identityTime;
        ViewIdx identityView;
        *isIdentity_p = isIdentity_public(true, nodeHash, time, scale, pixelRod, view, &identityTime, &identityView, &identityInputNb);
        if (*isIdentity_p) {
            if (identityInputNb != -2) {
                *identityInput_p = getIdentitySource(identityInputNb);
            } else {
                *identityInput_p = shared_from_this();
            }
        }
    } catch (...) {
        return false;
    }

    return true;
} // EffectInstance::retrieveGetImageDataUponFailure

void
EffectInstance::getThreadLocalInputImages(InputImagesMap* images) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls) {
        return;
    }
    *images = tls->currentRenderArgs.inputImages;
}

bool
EffectInstance::getThreadLocalRegionsOfInterests(RoIMap & roiMap) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls) {
        return false;
    }
    roiMap = tls->currentRenderArgs.regionOfInterestResults;

    return true;
}

OSGLContextPtr
EffectInstance::getRenderGLContext()
{
    return appPTR->getGPUContextPool()->getOrCreateContextForCurrentThread();
}

OSGLContextPtr
EffectInstance::getThreadLocalOpenGLContext() const
{
    return appPTR->getGPUContextPool()->getContextForCurrentThread();
}

static bool
containsColorStorage(const std::list<ImageLayerDesc>& layers)
{
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->isColorLayer() && (it->getNumComponents() > 0)) {
            return true;
        }
    }

    return false;
}

// Metadata always declare a colour layout, so a stream whose colour plane was removed upstream
// is told apart only by its present layers. An unconnected input presents nothing, yet reads as
// an ordinary colour stream, so it never counts as colourless.
static bool
inputPresentsColorStorage(EffectInstance* effect,
                          double time,
                          ViewIdx view,
                          int inputNb)
{
    if ((inputNb < 0) || !effect->getInput(inputNb)) {
        return false;
    }

    std::list<ImageLayerDesc> present;
    effect->getAvailableLayers(time, view, inputNb, &present);

    return containsColorStorage(present);
}

static bool
inputPresentsNoColorStorage(EffectInstance* effect,
                            double time,
                            ViewIdx view,
                            int inputNb)
{
    return (inputNb >= 0) && effect->getInput(inputNb) && !inputPresentsColorStorage(effect, time, view, inputNb);
}

static void
removeColorLayers(std::list<ImageLayerDesc>* layers)
{
    for (std::list<ImageLayerDesc>::iterator it = layers->begin(); it != layers->end();) {
        if (it->isColorLayer()) {
            it = layers->erase(it);
        } else {
            ++it;
        }
    }
}

// Only an active row naming a colour view writes colour on purpose; All and regex rows select
// the channels the stream has, so they must not create a colour plane the stream lacks. A row-0
// None or All hides every later row from resolve(), so those rows name nothing.
static bool
layerKnobSelectsColorView(const KnobIPtr& knob)
{
    if (const KnobChannelSet* channelSet = dynamic_cast<const KnobChannelSet*>(knob.get())) {
        const std::vector<ChannelSetRow> rows = channelSet->getRows();
        if (rows.empty() || (rows[0].mode == ChannelSetRow::eModeNone) || (rows[0].mode == ChannelSetRow::eModeAll)) {
            return false;
        }
        for (std::vector<ChannelSetRow>::const_iterator it = rows.begin(); it != rows.end(); ++it) {
            if ((it->mode == ChannelSetRow::eModeLayer) && ImageLayerDesc::isColorViewID(it->layerOrPattern)) {
                return true;
            }
        }

        return false;
    }
    if (const KnobLayerSelect* layerSelect = dynamic_cast<const KnobLayerSelect*>(knob.get())) {
        return ImageLayerDesc::isColorViewID(layerSelect->getLayer());
    }

    return false;
}

bool
EffectInstance::lookupFrameStore(const EffectInstancePtr& input,
                                 double time,
                                 ViewIdx view,
                                 unsigned mipmap,
                                 const std::list<ImageLayerDesc>& comps,
                                 const RectI& pixelRoI,
                                 std::list<ImagePtr>* out,
                                 const InputContextArgs* inputContext)
{
    const FrameRenderContext* context = AppTLS::currentFrameContext();
    if (!context || !input || comps.empty() || pixelRoI.isNull()) {
        return false;
    }
    FrameStore::TaskKey key;
    key.node = input->getNode();
    key.time = time;
    key.view = view;
    key.mipmapLevel = mipmap;
    key.contextKey = inputContext ? inputContext->contextKey() : 0;
    if (!key.node) {
        return false;
    }
    RectI neededRoI = pixelRoI;
    // Read from the frame rather than the input's TLS, which would install the input's args on this thread.
    ParallelRenderArgsPtr inputFrameArgs = (inputContext && inputContext->args()) ? inputContext->args() : context->getArgsForHolder(input->getTLSHolder());
    const FrameViewRequest* request = (inputFrameArgs && inputFrameArgs->request) ? inputFrameArgs->request->getFrameViewRequest(time, view) : 0;
    if (request) {
        // Stored images stop at the region of definition, which a requested RoI may exceed.
        neededRoI = neededRoI.intersect(request->globalData.rod.toPixelEnclosing(mipmap, input->getRenderMetadata(inputFrameArgs, time, view)->getPixelAspectRatio(-1)));
        if (neededRoI.isNull()) {
            return false;
        }
    }

    // An extension's tasks read its own outputs first, then those of the graphs it extends.
    const std::vector<int>& generations = context->getStoreGenerations();
    for (std::vector<int>::const_iterator it = generations.begin(); it != generations.end(); ++it) {
        key.generation = *it;
        if (context->getStore().find(key, comps, neededRoI, out)) {
            return true;
        }
    }

    return false;
}

bool
EffectInstance::frameStoreImagesMatch(const std::list<ImagePtr>& images,
                                      ImageBitDepthEnum depth,
                                      StorageModeEnum storage)
{
    for (std::list<ImagePtr>::const_iterator it = images.begin(); it != images.end(); ++it) {
        if (!*it || ((*it)->getBitDepth() != depth) || ((*it)->getStorageMode() != storage)) {
            return false;
        }
    }

    return true;
}

namespace {

void holdPulledOutput(const EffectInstance* consumer,
                      const NodePtr& node,
                      U64 contextKey,
                      const EffectInstance::RenderRoIArgs& args,
                      const std::map<ImageLayerDesc, ImagePtr>& layers);

} // namespace

EffectInstance::RenderRoIRetCode
EffectInstance::renderInputOrTakeFromStore(const EffectInstancePtr& input,
                                           int inputNb,
                                           RenderRoIArgs* args,
                                           std::map<ImageLayerDesc, ImagePtr>* layers,
                                           const EffectInstance* consumer,
                                           InputContextArgs* inputContext,
                                           bool* freshInput)
{
    if (freshInput) {
        *freshInput = false;
    }
    std::unique_ptr<InputContextArgs> ownInputContext;
    if (!inputContext) {
        ownInputContext.reset(new InputContextArgs(consumer, input));
        inputContext = ownInputContext.get();
    }
    std::list<ImagePtr> stored;
    const bool fromStore = lookupFrameStore(input, args->time, args->view, args->mipmapLevel, args->components, args->roi, &stored, inputContext);
    if (fromStore) {
        noteFrameStoreHit();
    } else if (!args->roi.isNull() && !isRotoPaintTreePull(input)) {
        noteUnplannedPull();
    }
    const FrameRenderContext* frameContext = AppTLS::currentFrameContext();
    const NodePtr inputNode = input ? input->getNode() : NodePtr();
    if (fromStore && frameStoreImagesMatch(stored, args->bitdepth, args->returnStorage)) {
        std::list<ImagePtr>::const_iterator image = stored.begin();
        for (std::list<ImageLayerDesc>::const_iterator comp = args->components.begin(); comp != args->components.end(); ++comp, ++image) {
            layers->insert(std::make_pair(*comp, *image));
        }
        if (freshInput) {
            *freshInput = frameContext && frameContext->hasFreshOutput(inputNode.get(), args->time, args->view);
        }
        holdPulledOutput(consumer, inputNode, inputContext->contextKey(), *args, *layers);

        return eRenderRoIRetCodeOk;
    }
    if (fromStore) {
        ImageList& seeded = args->inputImagesList[inputNb];
        seeded.insert(seeded.end(), stored.begin(), stored.end());
    }
    inputContext->install();

    // A renderRoI returning before it records anything leaves what an earlier one published.
    takeLastRenderExecuted();
    takeLastPullFresh();
    const std::size_t layersBefore = layers->size();
    const RenderRoIRetCode code = input->renderRoI(*args, layers);
    const bool executed = takeLastRenderExecuted();
    const bool passedFresh = takeLastPullFresh();
    if (code != eRenderRoIRetCodeOk) {
        return code;
    }
    bool fresh = (frameContext && frameContext->hasFreshOutput(inputNode.get(), args->time, args->view)) || (!fromStore && passedFresh);
    if (!fromStore && executed && (layers->size() > layersBefore)) {
        fresh = true;
        if (inputNode) {
            inputNode->noteExecution(Node::eExecutionDeviceCpu);
        }
        if (frameContext) {
            frameContext->noteFreshOutput(inputNode.get(), args->time, args->view);
        }
    }
    if (freshInput) {
        *freshInput = fresh;
    }
    holdPulledOutput(consumer, inputNode, inputContext->contextKey(), *args, *layers);

    return code;
}

namespace {

struct HeldContinuationResult {
    const Node* consumer = 0;
    NodePtr node;
    U64 contextKey = 0;
    double time = 0.;
    ViewIdx view;
    unsigned int mipmapLevel = 0;
    std::map<ImageLayerDesc, ImagePtr> planes;
};

// With the cache bypassed, an output pulled again would render again, and an uncached or varying one could then differ
// between the probe and the render, which the task graph serves from one stored image.
thread_local std::vector<HeldContinuationResult> tHeldContinuationResults;

thread_local const Node* tHoldingConsumer = 0;

// Depth of the extension the render running on this thread belongs to.
thread_local int tRenderContinuationDepth = 0;

thread_local const Node* tHandledContinuationNode = 0;
thread_local double tHandledContinuationTime = 0.;
thread_local ViewIdx tHandledContinuationView;
thread_local U64 tHandledContinuationContextKey = 0;

class RenderContinuationDepthScope {
public:
    explicit RenderContinuationDepthScope(int depth)
        : _previous(tRenderContinuationDepth)
    {
        tRenderContinuationDepth = depth;
    }

    ~RenderContinuationDepthScope()
    {
        tRenderContinuationDepth = _previous;
    }

    RenderContinuationDepthScope(const RenderContinuationDepthScope&) = delete;
    RenderContinuationDepthScope& operator=(const RenderContinuationDepthScope&) = delete;

private:
    int _previous;
};

std::list<ImageLayerDesc>
continuationRequestComponents(const EffectInstance::RenderContinuationRequest& request)
{
    return request.comps.empty() ? std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()) : request.comps;
}

void
holdPulledOutput(const EffectInstance* consumer,
                 const NodePtr& node,
                 U64 contextKey,
                 const EffectInstance::RenderRoIArgs& args,
                 const std::map<ImageLayerDesc, ImagePtr>& layers)
{
    if (!tHoldingConsumer || !consumer || !node || (consumer->getNode().get() != tHoldingConsumer)) {
        return;
    }
    HeldContinuationResult held;
    for (const ImageLayerDesc& comp : args.components) {
        std::map<ImageLayerDesc, ImagePtr>::const_iterator plane = layers.find(comp);
        if ((plane == layers.end()) || !plane->second) {
            return;
        }
        held.planes.insert(*plane);
    }
    if (held.planes.empty()) {
        return;
    }
    held.consumer = tHoldingConsumer;
    held.node = node;
    held.contextKey = contextKey;
    held.time = args.time;
    held.view = args.view;
    held.mipmapLevel = args.mipmapLevel;
    tHeldContinuationResults.push_back(std::move(held));
}

bool
takeHeldContinuationResult(const Node* consumer,
                           const NodePtr& node,
                           U64 contextKey,
                           double time,
                           ViewIdx view,
                           unsigned int mipmapLevel,
                           const std::list<ImageLayerDesc>& comps,
                           const RectI& pixelRoI,
                           std::map<ImageLayerDesc, ImagePtr>* planes)
{
    for (std::vector<HeldContinuationResult>::const_reverse_iterator it = tHeldContinuationResults.rbegin(); it != tHeldContinuationResults.rend(); ++it) {
        if ((it->consumer != consumer) || (it->node != node) || (it->contextKey != contextKey) || (it->time != time) || (it->view != view) || (it->mipmapLevel != mipmapLevel)) {
            continue;
        }
        std::map<ImageLayerDesc, ImagePtr> found;
        for (const ImageLayerDesc& comp : comps) {
            std::map<ImageLayerDesc, ImagePtr>::const_iterator plane = it->planes.find(comp);
            if ((plane == it->planes.end()) || !plane->second || !plane->second->getBounds().contains(pixelRoI)) {
                found.clear();
                break;
            }
            found.insert(*plane);
        }
        if (!found.empty()) {
            planes->insert(found.begin(), found.end());

            return true;
        }
    }

    return false;
}

} // namespace

EffectInstance::RenderContinuationHandledScope::RenderContinuationHandledScope(const Node* node,
                                                                               double time,
                                                                               ViewIdx view,
                                                                               U64 contextKey,
                                                                               int depth)
    : _previousNode(tHandledContinuationNode)
    , _previousTime(tHandledContinuationTime)
    , _previousView(tHandledContinuationView)
    , _previousContextKey(tHandledContinuationContextKey)
    , _previousDepth(tRenderContinuationDepth)
{
    tHandledContinuationNode = node;
    tHandledContinuationTime = time;
    tHandledContinuationView = view;
    tHandledContinuationContextKey = contextKey;
    tRenderContinuationDepth = depth;
}

EffectInstance::RenderContinuationHandledScope::~RenderContinuationHandledScope()
{
    tHandledContinuationNode = _previousNode;
    tHandledContinuationTime = _previousTime;
    tHandledContinuationView = _previousView;
    tHandledContinuationContextKey = _previousContextKey;
    tRenderContinuationDepth = _previousDepth;
}

EffectInstance::RenderContinuationHoldScope::RenderContinuationHoldScope(const EffectInstance* consumer)
    : _heldBegin(tHeldContinuationResults.size())
    , _previousConsumer(tHoldingConsumer)
{
    tHoldingConsumer = consumer ? consumer->getNode().get() : 0;
}

EffectInstance::RenderContinuationHoldScope::~RenderContinuationHoldScope()
{
    tHoldingConsumer = _previousConsumer;
    if (_heldBegin < tHeldContinuationResults.size()) {
        tHeldContinuationResults.resize(_heldBegin);
    }
}

bool
EffectInstance::RenderContinuationHandledScope::isHandled(const Node* node,
                                                          double time,
                                                          ViewIdx view,
                                                          U64 contextKey)
{
    return node && (tHandledContinuationNode == node) && (tHandledContinuationTime == time) && (tHandledContinuationView == view)
        && (tHandledContinuationContextKey == contextKey);
}

EffectInstance::RenderRoIRetCode
EffectInstance::pullRenderContinuationRequest(const RenderContinuationRequest& request,
                                              unsigned int mipmapLevel,
                                              std::map<ImageLayerDesc, ImagePtr>* planes)
{
    const EffectInstancePtr input = request.node ? request.node->getEffectInstance() : EffectInstancePtr();
    if (!input || !planes) {
        return eRenderRoIRetCodeFailed;
    }
    const std::list<ImageLayerDesc> comps = continuationRequestComponents(request);
    InputContextScope scope(this, request.context);
    InputContextArgs inputContext(this, input, -1, request.time, request.view);
    double par = 1.;
    ImageBitDepthEnum depth = eImageBitDepthFloat;
    {
        ActionContextScope actions(true, request.context);
        const NodeMetadataConstPtr metadata = input->getRenderMetadata(request.time, request.view);
        if (metadata) {
            par = metadata->getPixelAspectRatio(-1);
            depth = metadata->getBitDepth(-1);
        }
    }
    const RectI pixelRoI = request.roi.toPixelEnclosing(mipmapLevel, par);
    if (takeHeldContinuationResult(getNode().get(), request.node, inputContext.contextKey(), request.time, request.view, mipmapLevel, comps, pixelRoI, planes)) {
        return eRenderRoIRetCodeOk;
    }
    RenderRoIArgs args(request.time,
                       RenderScale::fromMipmapLevel(mipmapLevel),
                       mipmapLevel,
                       request.view,
                       false /*byPassCache*/,
                       pixelRoI,
                       RectD(),
                       comps,
                       depth,
                       false /*calledFromGetImage*/,
                       this,
                       eStorageModeRAM,
                       request.time);

    return renderInputOrTakeFromStore(input, -1, &args, planes, this, &inputContext);
}

bool
EffectInstance::probesRenderContinuationInline(double time,
                                               ViewIdx view) const
{
    if (!offersRenderContinuation()) {
        return false;
    }
    const NodePtr node = getNode();
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();

    return node && !RenderContinuationHandledScope::isHandled(node.get(), time, view, frameArgs ? frameArgs->contextKey : 0);
}

EffectInstance::RenderRoIRetCode
EffectInstance::runRenderContinuationInline(double time,
                                            ViewIdx view,
                                            unsigned int mipmapLevel,
                                            const RectI& roi)
{
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    RenderContinuationArgs probeArgs;
    probeArgs.time = time;
    probeArgs.view = view;
    probeArgs.mipmapLevel = mipmapLevel;
    probeArgs.roi = roi;
    probeArgs.context = frameArgs ? frameArgs->context : RenderContextPtr();
    probeArgs.depth = tRenderContinuationDepth;
    RenderContinuation continuation;
    if (!getRenderContinuation(probeArgs, &continuation)) {
        return eRenderRoIRetCodeOk;
    }
    if (!continuation.requests.empty()) {
        if (probeArgs.depth >= kMaxRenderContinuationDepth) {
            failRenderContinuationTooDeep();

            return eRenderRoIRetCodeFailed;
        }
        RenderContinuationDepthScope deeper(probeArgs.depth + 1);
        for (const RenderContinuationRequest& request : continuation.requests) {
            if (aborted()) {
                return eRenderRoIRetCodeAborted;
            }
            std::map<ImageLayerDesc, ImagePtr> planes;
            const RenderRoIRetCode code = pullRenderContinuationRequest(request, mipmapLevel, &planes);
            if (code != eRenderRoIRetCodeOk) {
                return code;
            }
        }
    }
    if (aborted()) {
        return eRenderRoIRetCodeAborted;
    }
    if (continuation.continuation && (continuation.continuation() != eStatusOK)) {
        return eRenderRoIRetCodeFailed;
    }

    return eRenderRoIRetCodeOk;
}

void
EffectInstance::failRenderContinuationTooDeep()
{
    const std::string message = tr("%1 asks for a render continuation deeper than %2 levels.").arg(QString::fromUtf8(getScriptName_mt_safe().c_str())).arg(kMaxRenderContinuationDepth).toStdString();
    setPersistentMessage(eMessageTypeError, message);
}

bool
EffectInstance::isRotoPaintTreePull(const EffectInstancePtr& input)
{
    const FrameRenderContext* context = AppTLS::currentFrameContext();

    return context && input && context->isRotoPaintTreeNode(input->getNode().get());
}

void
EffectInstance::noteFrameStoreHit()
{
    const FrameRenderContext* context = AppTLS::currentFrameContext();
    if (context && context->getStats()) {
        context->getStats()->incFrameStoreHits();
    }
}

void
EffectInstance::noteUnplannedPull()
{
    const FrameRenderContext* context = AppTLS::currentFrameContext();
    if (context && context->getStats()) {
        context->getStats()->incUnplannedPulls();
    }
}

ImagePtr
EffectInstance::getImage(int inputNb,
                         const double time,
                         const RenderScale& scale,
                         const ViewIdx view,
                         const RectD* optionalBoundsParam, //!< optional region in canonical coordinates
                         const ImageLayerDesc* layer,
                         const bool mapToClipPrefs,
                         const bool dontUpscale,
                         const StorageModeEnum returnStorage,
                         const ImageBitDepthEnum* /*textureDepth*/, // < ignore requested texture depth because internally we use 32bit fp textures, so we offer the highest possible quality anyway.
                         RectI* roiPixel,
                         Transform::Matrix3x3Ptr* transform)
{
    if (time != time) {
        // time is NaN
        return ImagePtr();
    }

    ///The input we want the image from
    EffectInstancePtr inputEffect;
    bool redirected = false;

    //Check for transform redirections
    InputMatrixMapPtr transformRedirections;
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
    if (tls && tls->currentRenderArgs.validArgs) {
        transformRedirections = tls->currentRenderArgs.transformRedirections;
        if (transformRedirections) {
            InputMatrixMap::const_iterator foundRedirection = transformRedirections->find(inputNb);
            if ( ( foundRedirection != transformRedirections->end() ) && foundRedirection->second.newInputEffect ) {
                inputEffect = foundRedirection->second.newInputEffect->getInput(foundRedirection->second.newInputNbToFetchFrom);
                redirected = (bool)inputEffect;
                if (transform) {
                    *transform = foundRedirection->second.cat;
                }
            }
        }
    }

    NodePtr node = getNode();

    if (!inputEffect) {
        inputEffect = getInput(inputNb);
    }

    // The input renders under the context this effect pulls it under, for the whole fetch.
    InputContextArgs inputContext(this, inputEffect, inputNb, time, view);
    inputContext.install();

    ///Is this input a mask or not
    bool isMask = isInputMask(inputNb);

    ///If the input is a mask, this is the channel index in the layer of the mask channel
    int channelForMask = -1;

    ///Is this node a roto node or not. If so, find out if this input is the roto-brush
    RotoContextPtr roto;
    RotoDrawableItemPtr attachedStroke = node->getAttachedRotoItem();

    if (attachedStroke) {
        roto = attachedStroke->getPaintContext();
    }
    bool useRotoInput = false;
    bool inputIsRotoBrush = roto && isInputRotoBrush(inputNb);
    bool supportsOnlyAlpha = node->isInputOnlyAlpha(inputNb);
    if (roto) {
        useRotoInput = isMask || inputIsRotoBrush;
    }

    ///This is the actual layer that we are fetching in input
    ImageLayerDesc maskComps;
    if ( !isMaskEnabled(inputNb) ) {
        return ImagePtr();
    }

    ///If this is a mask, fetch the image from the effect indicated by the mask channel
    if (isMask || supportsOnlyAlpha) {
        if (!useRotoInput) {
            std::list<ImageLayerDesc> availableLayers;
            getAvailableLayers(time, view, inputNb, &availableLayers);

            channelForMask = getMaskChannel(inputNb, availableLayers, &maskComps);
        } else {
            channelForMask = 3; // default to alpha channel
            maskComps = ImageLayerDesc::getAlphaComponents();
        }
    }

    //Invalid mask
    if ( isMask && ( (channelForMask == -1) || (maskComps.getNumComponents() == 0) ) ) {
        return ImagePtr();
    }


    if ( ( !roto || (roto && !useRotoInput) ) && !inputEffect ) {
        //Disconnected input
        return ImagePtr();
    }

    ///If optionalBounds have been set, use this for the RoI instead of the data int the TLS
    RectD optionalBounds;
    if (optionalBoundsParam) {
        optionalBounds = *optionalBoundsParam;
    }

    /*
     * These are the data fields stored in the TLS from the on-going render action or instance changed action
     */
    unsigned int mipmapLevel = scale.toMipmapLevel();
    RoIMap inputsRoI;
    bool isIdentity = false;
    EffectInstancePtr identityInput;
    U64 nodeHash;
    bool duringPaintStroke;
    /// Never by-pass the cache here because we already computed the image in renderRoI and by-passing the cache again can lead to
    /// re-computing of the same image many many times
    bool byPassCache = false;

    ///The caller thread MUST be a thread owned by Natron. It cannot be a thread from the multi-thread suite.
    ///A call to getImage is forbidden outside an action running in a thread launched by Natron.

    /// From http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#ImageEffectsImagesAndClipsUsingClips
    //    Images may be fetched from an attached clip in the following situations...
    //    in the kOfxImageEffectActionRender action
    //    in the kOfxActionInstanceChanged and kOfxActionEndInstanceChanged actions with a kOfxPropChangeReason of kOfxChangeUserEdited
    RectD roi;
    bool roiWasInRequestPass = false;
    NodeFrameRequestPtr inputPlannedRequest;
    RectD inputRoDInRequestPass;
    bool isAnalysisPass = false;
    RectD thisRod;
    double thisEffectRenderTime = time;
    ViewIdx thisEffectRenderView = view;

    ///Try to find in the input images thread-local storage if we already pre-computed the image
    EffectInstance::InputImagesMap inputImagesThreadLocal;
    OSGLContextPtr glContext;
    AbortableRenderInfoPtr renderInfo;
    const ParallelRenderArgsPtr frameRenderArgs = getFrameArgs();
    const bool hasRenderArgs = tls && tls->currentRenderArgs.validArgs;
    if (!hasRenderArgs && !frameRenderArgs) {
        /*
           This is either a huge bug or an unknown thread that called clipGetImage from the OpenFX plug-in.
           Make-up some reasonable arguments
         */
        if ( !retrieveGetImageDataUponFailure(time, view, scale, optionalBoundsParam, &nodeHash, &isIdentity, &identityInput, &duringPaintStroke, &thisRod, &inputsRoI, &optionalBounds) ) {
            return ImagePtr();
        }
    } else {

        if (inputEffect) {
            //When analysing we do not compute a request pass so we do not enter this condition
            ParallelRenderArgsPtr inputFrameArgs = inputEffect->getFrameArgs();
            const FrameViewRequest* request = 0;
            if (inputFrameArgs && inputFrameArgs->request) {
                request = inputFrameArgs->request->getFrameViewRequest(time, view);
            }
            if (request) {
                roiWasInRequestPass = true;
                inputPlannedRequest = inputFrameArgs->request;
                // In the input's own canonical coordinates, as a region read outside the plan is.
                roi = levelZeroCanonicalWindow(request->finalData.finalPixelRoI, inputEffect->getRenderMetadata(time, view)->getPixelAspectRatio(-1));
                inputRoDInRequestPass = request->globalData.rod;
            }
        }

        if (frameRenderArgs) {
            nodeHash = frameRenderArgs->nodeHash;
            duringPaintStroke = frameRenderArgs->isDuringPaintStrokeCreation;
            isAnalysisPass = frameRenderArgs->isAnalysis;
            if (returnStorage == eStorageModeGLTex) {
                glContext = getRenderGLContext();
            }
            renderInfo = frameRenderArgs->abortInfo.lock();
        } else {
            //This is a bug, when entering here, frameArgs TLS should always have been set, except for unknown threads.
            nodeHash = getHash();
            duringPaintStroke = false;
        }
        if (hasRenderArgs) {
            //This will only be valid for render pass, not analysis
            const RenderArgs& renderArgs = tls->currentRenderArgs;
            if (!roiWasInRequestPass) {
                inputsRoI = renderArgs.regionOfInterestResults;
            }
            thisEffectRenderTime = renderArgs.time;
            thisEffectRenderView = renderArgs.view;
            isIdentity = renderArgs.isIdentity;
            identityInput = renderArgs.identityInput;
            inputImagesThreadLocal = renderArgs.inputImages;
            thisRod = renderArgs.rod;
        }
    }

    if ( (!glContext || !renderInfo) && returnStorage == eStorageModeGLTex ) {
        qDebug() << "[BUG]: " << getScriptName_mt_safe().c_str() << "is doing an OpenGL render but no context is bound to the current render.";

        return ImagePtr();
    }

    // Callers outside a render (input or knob changes) only give frame args to this node; the input
    // and its upstream get them here, for the duration of this fetch only, so renderRoI() does not
    // fall back to pushing args it never pops.
    ParallelRenderArgsSetterPtr inputFrameArgsSetter;
    if (inputEffect && !useRotoInput && (!tls || !tls->currentRenderArgs.validArgs) && !inputEffect->getFrameArgs()) {
        NodePtr inputNode = inputEffect->getNode();
        if (inputNode) {
            const bool isRenderUserInteraction = frameRenderArgs ? frameRenderArgs->isRenderResponseToUserInteraction : true;
            if (!renderInfo) {
                renderInfo = AbortableRenderInfo::create(false, 0);
            }
            inputFrameArgsSetter = std::make_shared<ParallelRenderArgsSetter>(time,
                                                                              view,
                                                                              isRenderUserInteraction,
                                                                              false, // isSequential
                                                                              renderInfo,
                                                                              inputNode,
                                                                              0, // texture index
                                                                              getApp()->getTimeLine().get(),
                                                                              NodePtr(), // activeRotoPaintNode
                                                                              isAnalysisPass,
                                                                              false, // draftMode
                                                                              RenderStatsPtr());
        }
    }

    RectD inputRoD;
    bool inputRoDSet = false;
    bool roiIsInputRoD = false;
    if (optionalBoundsParam) {
        //Set the RoI from the parameters given to clipGetImage
        roi = optionalBounds;
    } else if (roiWasInRequestPass) {
        // Partial cache hits leave out inputs that only the cached part of the output read. The rect being rendered
        // reads nothing of such an input, and the render gets what it gets from an empty RoI without a request pass.
        if (tls->currentRenderArgs.validArgs && inputRoIMissesRoD(tls->currentRenderArgs.regionOfInterestResults, inputEffect, inputRoDInRequestPass)) {
            return ImagePtr();
        }
    } else {
        //We did not have a request pass, use if possible the result of getRegionsOfInterest found in the TLS
        //If not, fallback on input RoD
        EffectInstancePtr inputToFind;
        if (useRotoInput) {
            if ( node->getRotoContext() ) {
                inputToFind = shared_from_this();
            } else {
                assert(attachedStroke);
                inputToFind = attachedStroke->getContext()->getNode()->getEffectInstance();
            }
        } else {
            inputToFind = inputEffect;
        }
        RoIMap::iterator found = inputsRoI.find(inputToFind);
        if ( found != inputsRoI.end() ) {
            ///RoI is in canonical coordinates since the results of getRegionsOfInterest is in canonical coords.
            roi = found->second;
        } else {
            ///Oops, we didn't find the roi in the thread-storage... use  the RoD instead...
            if (inputEffect && !isAnalysisPass) {
                qDebug() << QThread::currentThread() << getScriptName_mt_safe().c_str() << "[Bug] RoI not found in TLS...falling back on RoD when calling getImage() on" <<
                    inputEffect->getScriptName_mt_safe().c_str();
            }


            //We are either in analysis or in an unknown thread
            //do not set identity flags, request for RoI the full RoD of the input
            if (useRotoInput) {
                assert( !thisRod.isNull() );
                roi = thisRod;
            } else {
                if (inputEffect) {
                    StatusEnum stat = inputEffect->getRegionOfDefinition_public(inputEffect->getRenderHash(), time, scale, view, &inputRoD, 0);
                    if (stat != eStatusFailed) {
                        inputRoDSet = true;
                    }
                }

                roi = inputRoD;
                roiIsInputRoD = true;
            }
        }
    }

    if ( roi.isNull() ) {
        return ImagePtr();
    }


    if (isIdentity) {
        assert(identityInput.get() != this);
        ///If the effect is an identity but it didn't ask for the effect's image of which it is identity
        ///return a null image (only when non analysis)
        if ( (identityInput != inputEffect) && !isAnalysisPass ) {
            return ImagePtr();
        }
    }


    ///Does this node supports images at a scale different than 1
    bool renderFullScaleThenDownscale = (!supportsRenderScale() && mipmapLevel != 0 && returnStorage == eStorageModeRAM);

    bool renderScaleOneUpstreamIfRenderScaleSupportDisabled = false;
    unsigned int renderMappedMipmapLevel = mipmapLevel;
    if (renderFullScaleThenDownscale) {
        renderScaleOneUpstreamIfRenderScaleSupportDisabled = pullsInputsAtScaleOne();
        if (renderScaleOneUpstreamIfRenderScaleSupportDisabled) {
            renderMappedMipmapLevel = 0;
        }
    }

    /// Both the result of getRegionsOfInterest and optionalBounds are in canonical coordinates, we have to convert in both cases
    /// Convert to pixel coordinates
    // This node's clip for the input, as it is at the frame this node renders, whatever time the
    // input is fetched at.
    const NodeMetadataConstPtr thisMetadata = getRenderMetadata(thisEffectRenderTime, thisEffectRenderView);
    // A concatenated transform redirects the fetch to the chain's source, whose pixels and
    // region transformInputRois() left at the source's own ratio, not at this clip's.
    double par = thisMetadata->getPixelAspectRatio(inputNb);
    if (redirected) {
        const NodeMetadataConstPtr sourceMetadata = inputEffect->getRenderMetadata(time, view);
        if (sourceMetadata) {
            par = sourceMetadata->getPixelAspectRatio(-1);
        }
    }
    ImageBitDepthEnum depth = thisMetadata->getBitDepth(inputNb);
    ImageLayerDesc components;
    ImageLayerDesc clipPrefComps, clipPrefMappedComps;
    getLayersFromMetadata(*thisMetadata, inputNb, &clipPrefComps, &clipPrefMappedComps);

    if (layer) {
        components = *layer;
    } else {
        components = clipPrefComps;
    }

    // The request pass planned the input's pixels at this clip's ratio: that region is both what the
    // input is rendered for and what this node is told it may read. A region it did not plan is
    // converted once, the RoD of the input at the input's own ratio, any other at this clip's.
    RectI pixelRoI;
    if (optionalBoundsParam || !roiWasInRequestPass || !inputPlannedRequest->getFrameViewPixelRoI(time, view, renderMappedMipmapLevel, &pixelRoI)) {
        const double roiPar = roiIsInputRoD ? inputEffect->getRenderMetadata(time, view)->getPixelAspectRatio(-1) : par;
        pixelRoI = roi.toPixelEnclosing(renderMappedMipmapLevel, roiPar);
    }

    ImagePtr inputImg;

    ///For the roto brush, we do things separately and render the mask with the RotoContext.
    if (useRotoInput) {
        ///Usage of roto outside of the rotopaint node is no longer handled
        assert(attachedStroke);
        if (attachedStroke) {
            if (duringPaintStroke) {
                inputImg = node->getOrRenderLastStrokeImage(mipmapLevel, par, components, depth);
            } else {
                RectD rotoSrcRod;
                if (inputIsRotoBrush) {
                    //If the roto is inverted, we need to fill the full RoD of the input
                    bool inverted = attachedStroke->getInverted(time);
                    if (inverted) {
                        EffectInstancePtr rotoInput = getInput(0);
                        if (rotoInput) {
                            bool isProjectFormat;
                            StatusEnum st = rotoInput->getRegionOfDefinition_public(rotoInput->getRenderHash(), time, scale, view, &rotoSrcRod, &isProjectFormat);
                            (void)st;
                        }
                    }
                }

                inputImg = attachedStroke->renderMaskFromStroke(components,
                                                                time, view, depth, mipmapLevel, rotoSrcRod);

                if ( roto->isDoingNeatRender() ) {
                    getApp()->updateStrokeImage(inputImg, 0, false);
                }
            }
        }
        if (roiPixel) {
            *roiPixel = pixelRoI;
        }

        if ( inputImg && !pixelRoI.intersects( inputImg->getBounds() ) ) {
            //The RoI requested does not intersect with the bounds of the input image, return a NULL image.
#ifdef DEBUG
            RectI inputBounds = inputImg->getBounds();
            qDebug() << node->getScriptName_mt_safe().c_str() << ": The RoI requested to the roto mask does not intersect with the bounds of the input image: Pixel RoI x1=" << pixelRoI.x1 << "y1=" << pixelRoI.y1 << "x2=" << pixelRoI.x2 << "y2=" << pixelRoI.y2 <<
                "Bounds x1=" << inputBounds.x1 << "y1=" << inputBounds.y1 << "x2=" << inputBounds.x2 << "y2=" << inputBounds.y2;
#endif

            return ImagePtr();
        }

        if ( inputImg && inputImagesThreadLocal.empty() ) {
            ///If the effect is analysis (e.g: Tracker) there's no input images in the thread-local storage, hence add it
            tls->currentRenderArgs.inputImages[inputNb].push_back(inputImg);
        }

        if (inputImg && returnStorage == eStorageModeGLTex && (inputImg->getStorageMode() != eStorageModeGLTex)) {
            inputImg = convertRAMImageToOpenGLTexture(inputImg);
        }

        if (inputImg && mapToClipPrefs) {
            inputImg = convertLayersFormatsIfNeeded(inputImg, pixelRoI, clipPrefComps, depth, channelForMask);
        }

        return inputImg;
    }


    /// The node is connected.
    assert(inputEffect);

    // A plane requested with a channel subset of the one the input produces is rendered whole and
    // the requested channels are extracted from it, since renderRoI() only matches planes with
    // equal channel counts.
    std::vector<int> subsetChannelIndices;
    ImageLayerDesc renderedComps = isMask ? maskComps : components;
    if (layer && !isMask && !components.isColorLayer()) {
        std::list<ImageLayerDesc> producedLayers;
        inputEffect->getPresentLayers(time, view, -1, &producedLayers);
        for (std::list<ImageLayerDesc>::const_iterator it = producedLayers.begin(); it != producedLayers.end(); ++it) {
            if (it->getLayerID() != components.getLayerID()) {
                continue;
            }
            if (*it == components) {
                break;
            }
            const std::vector<std::string>& produced = it->getChannels();
            const std::vector<std::string>& wanted = components.getChannels();
            std::vector<int> indices;
            for (std::size_t w = 0; w < wanted.size(); ++w) {
                std::vector<std::string>::const_iterator found = std::find(produced.begin(), produced.end(), wanted[w]);
                if (found == produced.end()) {
                    break;
                }
                indices.push_back((int)std::distance(produced.begin(), found));
            }
            if (indices.size() == wanted.size()) {
                subsetChannelIndices = indices;
                renderedComps = *it;
            }
            break;
        }
    }

    std::list<ImageLayerDesc> requestedComps;
    requestedComps.push_back(renderedComps);
    std::map<ImageLayerDesc, ImagePtr> inputImages;
    std::list<ImagePtr> storedImages;
    // Rendering the input for any other region than the one this node reads would leave what it
    // reads to whatever the input's cached entry happens to cover.
    const bool fromStore = lookupFrameStore(inputEffect, time, view, renderMappedMipmapLevel, requestedComps, pixelRoI, &storedImages, &inputContext);
    if (fromStore) {
        // The pre-render of this render already counted the store images it handed over.
        bool handedOverByPreRender = false;
        EffectInstance::InputImagesMap::const_iterator preRendered = inputImagesThreadLocal.find(inputNb);
        if (preRendered != inputImagesThreadLocal.end()) {
            handedOverByPreRender = std::find(preRendered->second.begin(), preRendered->second.end(), storedImages.front()) != preRendered->second.end();
        }
        if (!handedOverByPreRender) {
            noteFrameStoreHit();
        }
    }
    if (fromStore && frameStoreImagesMatch(storedImages, depth, returnStorage)) {
        inputImages.insert(std::make_pair(renderedComps, storedImages.front()));
    } else {
        // Store images in another depth or storage go through renderRoI(), which finds them by key and converts them.
        // Only this input's images: identical inputs share an image key, and the image pre-rendered for
        // another one covers that input's region, not this one's.
        EffectInstance::InputImagesMap thisInputImages;
        if (!inputImagesThreadLocal.empty()) {
            ImageList& images = thisInputImages[inputNb];
            EffectInstance::InputImagesMap::const_iterator preRendered = inputImagesThreadLocal.find(inputNb);
            if (preRendered != inputImagesThreadLocal.end()) {
                images = preRendered->second;
            }
        }
        if (fromStore) {
            ImageList& seeded = thisInputImages[inputNb];
            seeded.insert(seeded.end(), storedImages.begin(), storedImages.end());
        }
        RenderRoIRetCode retCode = inputEffect->renderRoI(RenderRoIArgs(time,
                                                                        scale,
                                                                        renderMappedMipmapLevel,
                                                                        view,
                                                                        byPassCache,
                                                                        pixelRoI,
                                                                        RectD(),
                                                                        requestedComps,
                                                                        depth,
                                                                        true,
                                                                        this,
                                                                        returnStorage,
                                                                        thisEffectRenderTime,
                                                                        thisInputImages),
                                                          &inputImages);

        if (retCode != eRenderRoIRetCodeOk) {
            return ImagePtr();
        }
    }
    if (inputImages.empty()) {
        // A colourless input reads as zero in every colour channel. The plane is built here, not
        // in renderRoI(), so that no cache ever holds pixels the input never produced.
        if (isMask || !renderedComps.isColorLayer()) {
            return ImagePtr();
        }
        std::list<ImageLayerDesc> inputPresentLayers;
        inputEffect->getPresentLayers(time, view, -1, &inputPresentLayers);
        if (containsColorStorage(inputPresentLayers)) {
            return ImagePtr();
        }
        RectD zeroRoD;
        bool zeroRoDIsProjectFormat = false;
        if (inputEffect->getRegionOfDefinition_public(inputEffect->getRenderHash(), time, RenderScale::fromMipmapLevel(renderMappedMipmapLevel), view, &zeroRoD, &zeroRoDIsProjectFormat) == eStatusFailed) {
            return ImagePtr();
        }
        const RectI zeroBounds = pixelRoI.intersect(zeroRoD.toPixelEnclosing(renderMappedMipmapLevel, par));
        if (zeroBounds.isNull()) {
            return ImagePtr();
        }
        // Textures are always 32-bit float, so the plane uploaded to one is built at that depth.
        const ImageBitDepthEnum zeroDepth = (returnStorage == eStorageModeGLTex) ? eImageBitDepthFloat : depth;
        inputImg = std::make_shared<Image>(renderedComps, zeroRoD, zeroBounds, renderMappedMipmapLevel, par, zeroDepth, inputEffect->getRenderMetadata(time, view)->getOutputFielding(), false, eStorageModeRAM);
        inputImg->fillZero(zeroBounds);
        if (returnStorage == eStorageModeGLTex) {
            inputImg = convertRAMImageToOpenGLTexture(inputImg);
        }
    } else {
        assert(inputImages.size() == 1);
        inputImg = inputImages.begin()->second;
    }

    if ( !pixelRoI.intersects( inputImg->getBounds() ) ) {
        //The RoI requested does not intersect with the bounds of the input image, return a NULL image.
#ifdef DEBUG
        qDebug() << node->getScriptName_mt_safe().c_str() << ": The RoI requested to" << inputEffect->getScriptName_mt_safe().c_str() << "does not intersect with the bounds of the input image";
#endif

        return ImagePtr();
    }

    if (!subsetChannelIndices.empty()) {
        inputImg = inputImg->extractChannels(subsetChannelIndices);
        if (!inputImg) {
            return ImagePtr();
        }
    }

    /*
     * From now on this is the generic part. We first call renderRoI and then convert to the appropriate scale/components if needed.
     * Note that since the image has been pre-rendered before by the recursive nature of the algorithm, the call to renderRoI will be
     * instantaneous thanks to the image cache.
     */


    if (roiPixel) {
        *roiPixel = pixelRoI;
    }
    unsigned int inputImgMipmapLevel = inputImg->getMipmapLevel();

    ///If the plug-in doesn't support the render scale, but the image is downscaled, up-scale it.
    ///Note that we do NOT cache it because it is really low def!
    ///For OpenGL textures, we do not do it because GL_TEXTURE_2D uses normalized texture coordinates anyway, so any OpenGL plug-in should support render scale.
    if (!dontUpscale  && renderFullScaleThenDownscale && (inputImgMipmapLevel != 0) && returnStorage == eStorageModeRAM) {
        assert(inputImgMipmapLevel != 0);
        ///Resize the image according to the requested scale
        ImageBitDepthEnum bitdepth = inputImg->getBitDepth();
        const RectI bounds = inputImg->getRoD().toPixelEnclosing(0, par);
        ImagePtr rescaledImg = std::make_shared<Image>(inputImg->getComponents(), inputImg->getRoD(),
                                                       bounds, 0, par, bitdepth, inputImg->getFieldingOrder());
        inputImg->upscaleMipmap( inputImg->getBounds(), inputImgMipmapLevel, 0, rescaledImg.get() );
        if (roiPixel) {
            if (!inputRoDSet) {
                bool isProjectFormat;
                StatusEnum st = inputEffect->getRegionOfDefinition_public(inputEffect->getRenderHash(), time, scale, view, &inputRoD, &isProjectFormat);
                Q_UNUSED(st);
            }

            pixelRoI = pixelRoI.toNewMipmapLevel(inputImgMipmapLevel, 0, par, inputRoD);
            *roiPixel = pixelRoI;
        }

        inputImg = rescaledImg;
    }

    // Remap if needed
    if (mapToClipPrefs) {
        inputImg = convertLayersFormatsIfNeeded(inputImg, pixelRoI, clipPrefComps, depth, channelForMask);
    }

#ifdef DEBUG
    ///Check that the rendered image contains what we requested.
    if ( !mapToClipPrefs && ( ( !isMask && (inputImg->getComponents() != components) ) || ( isMask && (inputImg->getComponents() != maskComps) ) ) ) {
        ImageLayerDesc cc;
        if (isMask) {
            cc = maskComps;
        } else {
            cc = components;
        }
        qDebug() << "WARNING:" << node->getScriptName_mt_safe().c_str() << "requested" << cc.getUserFacingLabel().c_str() << "but" << inputEffect->getScriptName_mt_safe().c_str() << "returned an image with"
                 << inputImg->getComponents().getUserFacingLabel().c_str();
    }

#endif

    if ( inputImagesThreadLocal.empty() ) {
        ///If the effect is analysis (e.g: Tracker) there's no input images in the thread-local storage, hence add it
        tls->currentRenderArgs.inputImages[inputNb].push_back(inputImg);
    }

    return inputImg;
} // getImage

void
EffectInstance::calcDefaultRegionOfDefinition(U64 /*hash*/,
                                              double time,
                                              const RenderScale& scale,
                                              ViewIdx view,
                                              RectD* rod)
{

    unsigned int mipmapLevel = scale.toMipmapLevel();
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    RectI format = metadata->getOutputFormat();
    double par = metadata->getPixelAspectRatio(-1);
    *rod = format.toCanonical_noClipping(mipmapLevel, par);
}

StatusEnum
EffectInstance::getRegionOfDefinition(U64 hash,
                                      double time,
                                      const RenderScale & scale,
                                      ViewIdx view,
                                      RectD* rod) //!< rod is in canonical coordinates
{
    bool firstInput = true;
    RenderScale renderMappedScale = scale;

    assert(isSupportedRenderScale(supportsRenderScaleMaybe(), scale));

    for (int i = 0; i < getNInputs(); ++i) {
        if ( isInputMask(i) ) {
            continue;
        }
        EffectInstancePtr input = getInput(i);
        if (input) {
            RectD inputRod;
            bool isProjectFormat;
            StatusEnum st;
            {
                // Under the context this effect requests the input under, as the input renders under it.
                RenderContextPtr inputContext;
                const bool overlaid = getInputActionContext(i, time, view, &inputContext);
                ActionContextScope acting(overlaid, inputContext);
                st = input->getRegionOfDefinition_public(input->getRenderHash(), time, renderMappedScale, view, &inputRod, &isProjectFormat);
            }
            assert(inputRod.x2 >= inputRod.x1 && inputRod.y2 >= inputRod.y1);
            if (st == eStatusFailed) {
                return st;
            }

            if (firstInput) {
                *rod = inputRod;
                firstInput = false;
            } else {
                rod->merge(inputRod);
            }
            assert(rod->x1 <= rod->x2 && rod->y1 <= rod->y2);
        }
    }

    // if rod was not set, return default, else return OK
    return firstInput ? eStatusReplyDefault : eStatusOK;
}

bool
EffectInstance::ifInfiniteApplyHeuristic(U64 hash,
                                         double time,
                                         const RenderScale & scale,
                                         ViewIdx view,
                                         RectD* rod) //!< input/output
{
    /*If the rod is infinite clip it to the format*/


    assert(rod);
    if ( rod->isNull() ) {
        // if the RoD is empty, set it to a "standard" empty RoD (0,0,0,0)
        rod->clear();
    }
    assert(rod->x1 <= rod->x2 && rod->y1 <= rod->y2);
    bool x1Infinite = rod->x1 <= kOfxFlagInfiniteMin;
    bool y1Infinite = rod->y1 <= kOfxFlagInfiniteMin;
    bool x2Infinite = rod->x2 >= kOfxFlagInfiniteMax;
    bool y2Infinite = rod->y2 >= kOfxFlagInfiniteMax;

    ///Get the union of the inputs.
    RectD inputsUnion;

    ///Do the following only if one coordinate is infinite otherwise we wont need the RoD of the input
    if (x1Infinite || y1Infinite || x2Infinite || y2Infinite) {
        // initialize with the effect's default RoD, because inputs may not be connected to other effects (e.g. Roto)
        calcDefaultRegionOfDefinition(hash, time, scale, view, &inputsUnion);
        bool firstInput = true;
        for (int i = 0; i < getNInputs(); ++i) {
            EffectInstancePtr input = getInput(i);
            if (input) {
                RectD inputRod;
                bool isProjectFormat;
                RenderScale inputScale = scale;
                if (input->supportsRenderScaleMaybe() == eSupportsNo) {
                    inputScale = RenderScale::identity;
                }
                RenderContextPtr inputContext;
                const bool overlaid = getInputActionContext(i, time, view, &inputContext);
                ActionContextScope acting(overlaid, inputContext);
                StatusEnum st = input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, &inputRod, &isProjectFormat);
                if (st != eStatusFailed) {
                    if (firstInput) {
                        inputsUnion = inputRod;
                        firstInput = false;
                    } else {
                        inputsUnion.merge(inputRod);
                    }
                }
            }
        }
    }
    ///If infinite : clip to inputsUnion if not null, otherwise to project default


    RectD canonicalFormat;

    if (x1Infinite || y1Infinite || x2Infinite || y2Infinite) {
        const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
        RectI format = metadata->getOutputFormat();
        assert(!format.isNull());
        double par = metadata->getPixelAspectRatio(-1);
        unsigned int mipmapLevel = scale.toMipmapLevel();
        canonicalFormat = format.toCanonical_noClipping(mipmapLevel, par);
    }

    // BE CAREFUL:
    // std::numeric_limits<int>::infinity() does not exist (check std::numeric_limits<int>::has_infinity)
    bool isProjectFormat = false;
    if (x1Infinite) {
        if ( !inputsUnion.isNull() ) {
            rod->x1 = std::min(inputsUnion.x1, canonicalFormat.x1);
        } else {
            rod->x1 = canonicalFormat.x1;
            isProjectFormat = true;
        }
        rod->x2 = std::max(rod->x1, rod->x2);
    }
    if (y1Infinite) {
        if ( !inputsUnion.isNull() ) {
            rod->y1 = std::min(inputsUnion.y1, canonicalFormat.y1);
        } else {
            rod->y1 = canonicalFormat.y1;
            isProjectFormat = true;
        }
        rod->y2 = std::max(rod->y1, rod->y2);
    }
    if (x2Infinite) {
        if ( !inputsUnion.isNull() ) {
            rod->x2 = std::max(inputsUnion.x2, canonicalFormat.x2);
        } else {
            rod->x2 = canonicalFormat.x2;
            isProjectFormat = true;
        }
        rod->x1 = std::min(rod->x1, rod->x2);
    }
    if (y2Infinite) {
        if ( !inputsUnion.isNull() ) {
            rod->y2 = std::max(inputsUnion.y2, canonicalFormat.y2);
        } else {
            rod->y2 = canonicalFormat.y2;
            isProjectFormat = true;
        }
        rod->y1 = std::min(rod->y1, rod->y2);
    }
    if ( isProjectFormat && !isGenerator() ) {
        isProjectFormat = false;
    }
    assert(rod->x1 <= rod->x2 && rod->y1 <= rod->y2);

    return isProjectFormat;
} // ifInfiniteApplyHeuristic

void
EffectInstance::getRegionsOfInterest(double time,
                                     const RenderScale & scale,
                                     const RectD & /*outputRoD*/, //!< the RoD of the effect, in canonical coordinates
                                     const RectD & renderWindow, //!< the region to be rendered in the output image, in Canonical Coordinates
                                     ViewIdx view,
                                     RoIMap* ret)
{
    bool tilesSupported = supportsTiles();

    for (int i = 0; i < getNInputs(); ++i) {
        EffectInstancePtr input = getInput(i);
        if (input) {
            if (tilesSupported) {
                ret->insert( std::make_pair(input, renderWindow) );
            } else {
                //Tiles not supported: get the RoD as RoI
                RectD rod;
                bool isPF;
                RenderScale inpScale = (input->supportsRenderScale() ? scale : RenderScale::identity);
                StatusEnum stat = input->getRegionOfDefinition_public(input->getRenderHash(), time, inpScale, view, &rod, &isPF);
                if (stat == eStatusFailed) {
                    return;
                }
                ret->insert( std::make_pair(input, rod) );
            }
        }
    }
}

FramesNeededMap
EffectInstance::getFramesNeeded(double time,
                                ViewIdx view)
{
    FramesNeededMap ret;
    RangeD defaultRange;

    defaultRange.min = defaultRange.max = time;
    std::vector<RangeD> ranges;
    ranges.push_back(defaultRange);
    FrameRangesMap defViewRange;
    defViewRange.insert( std::make_pair(view, ranges) );
    for (int i = 0; i < getNInputs(); ++i) {
        if ( isInputRotoBrush(i) ) {
            ret.insert( std::make_pair(i, defViewRange) );
        } else {
            EffectInstancePtr input = getInput(i);
            if (input) {
                ret.insert( std::make_pair(i, defViewRange) );
            }
        }
    }

    return ret;
}

void
EffectInstance::getFrameRange(double *first,
                              double *last)
{
    // default is infinite if there are no non optional input clips
    *first = std::numeric_limits<int>::min();
    *last = std::numeric_limits<int>::max();
    const double time = getCurrentTime();
    const ViewIdx view = getCurrentView();
    for (int i = 0; i < getNInputs(); ++i) {
        EffectInstancePtr input = getInput(i);
        if (input) {
            double inpFirst, inpLast;
            // Under the context this effect requests the input under, as its metadata is; the
            // input's render hash then carries that context's key, so its cached range does too.
            RenderContextPtr inputContext;
            const bool overlaid = getInputActionContext(i, time, view, &inputContext);
            ActionContextScope acting(overlaid, inputContext);
            // Through the cached action: a graph whose inputs fan out and rejoin would otherwise be walked once per path.
            input->getFrameRange_public(input->getRenderHash(), &inpFirst, &inpLast);
            if (i == 0) {
                *first = inpFirst;
                *last = inpLast;
            } else {
                if (inpFirst < *first) {
                    *first = inpFirst;
                }
                if (inpLast > *last) {
                    *last = inpLast;
                }
            }
        }
    }
}

EffectInstance::NotifyRenderingStarted_RAII::NotifyRenderingStarted_RAII(Node* node)
    : _node(node)
    , _didGroupEmit(false)
{
    _didEmit = node->notifyRenderingStarted();

    // If the node is in a group, notify also the group
    NodeCollectionPtr group = node->getGroup();
    if (group) {
        NodeGroup* isGroupNode = dynamic_cast<NodeGroup*>(group.get());
        if (isGroupNode) {
            _didGroupEmit = isGroupNode->getNode()->notifyRenderingStarted();
        }
    }
}

EffectInstance::NotifyRenderingStarted_RAII::~NotifyRenderingStarted_RAII()
{
    if (_didEmit) {
        _node->notifyRenderingEnded();
    }
    if (_didGroupEmit) {
        NodeCollectionPtr group = _node->getGroup();
        if (group) {
            NodeGroup* isGroupNode = dynamic_cast<NodeGroup*>(group.get());
            if (isGroupNode) {
                isGroupNode->getNode()->notifyRenderingEnded();
            }
        }
    }
}

static void
getOrCreateFromCacheInternal(const ImageKey& key,
                             const ImageParamsPtr& params,
                             bool useCache,
                             bool pinned,
                             ImagePtr* image,
                             bool unpublished = false)
{
    if (!useCache) {
        *image = std::make_shared<Image>(key, params);
    } else {
        assert(params->getStorageInfo().mode != eStorageModeGLTex);

        if (params->getStorageInfo().mode == eStorageModeRAM) {
            if (unpublished) {
                appPTR->createUnpublishedImage(key, params, image);
            } else if (pinned) {
                appPTR->getPinnedImageOrCreate(key, params, image);
            } else {
                appPTR->getImageOrCreate(key, params, image);
            }
        }

        if (!*image) {
            std::stringstream ss;
            ss << "Failed to allocate an image of ";
            const CacheEntryStorageInfo& info = params->getStorageInfo();
            std::size_t size = info.dataTypeSize * info.numComponents * info.bounds.area();
            ss << printAsRAM(size).toStdString();
            Notifications::error(QCoreApplication::translate("EffectInstance", "Out of memory").toStdString(), ss.str());

            return;
        }

        /*
         * Unless unpublished, the image is already exposed to other threads at this point and another one might already
         * have allocated it. This function does nothing if it has been allocated already.
         */
        (*image)->allocateMemory();


        /*
         * Another thread might have allocated the same image in the cache but with another RoI, make sure
         * it is big enough for us, or resize it to our needs.
         */
        if (!unpublished) {
            Image::ensureBoundsByCopy(image, params->getBounds());
        }
    }
}

ImagePtr
EffectInstance::convertRAMImageToOpenGLTexture(const ImagePtr& image)
{
    assert(image->getStorageMode() != eStorageModeGLTex);

    ImageParamsPtr params = std::make_shared<ImageParams>( *image->getParams() );
    CacheEntryStorageInfo& info = params->getStorageInfo();
    info.mode = eStorageModeGLTex;
    info.textureTarget = GL_TEXTURE_2D;

    RectI bounds = image->getBounds();
    OSGLContextPtr context = getThreadLocalOpenGLContext();
    assert(context);
    if (!context) {
        throw std::runtime_error("No OpenGL context attached");
    }

    GLuint pboID = context->getPBOId();
    assert(pboID != 0);
    glEnable(GL_TEXTURE_2D);
    // bind PBO to update texture source
    glBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, pboID);

    std::size_t dataSize = bounds.area() * 4 * info.dataTypeSize;

    // Note that glMapBufferARB() causes sync issue.
    // If GPU is working with this buffer, glMapBufferARB() will wait(stall)
    // until GPU to finish its job. To avoid waiting (idle), you can call
    // first glBufferDataARB() with NULL pointer before glMapBufferARB().
    // If you do that, the previous data in PBO will be discarded and
    // glMapBufferARB() returns a new allocated pointer immediately
    // even if GPU is still working with the previous data.
    glBufferDataARB(GL_PIXEL_UNPACK_BUFFER_ARB, dataSize, 0, GL_DYNAMIC_DRAW_ARB);

    bool useTmpImage = image->getComponentsCount() != 4;
    ImagePtr tmpImg;
    if (useTmpImage) {
#ifdef BOOST_NO_CXX11_VARIADIC_TEMPLATES
        tmpImg.reset(new Image(ImageLayerDesc::getRGBAComponents(), image->getRoD(), bounds, 0, image->getPixelAspectRatio(), image->getBitDepth(), image->getFieldingOrder(), false, eStorageModeRAM));
#else
        tmpImg = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), image->getRoD(), bounds, 0, image->getPixelAspectRatio(), image->getBitDepth(), image->getFieldingOrder(), false, eStorageModeRAM);
#endif
        tmpImg->setKey(image->getKey());
        if (tmpImg->getComponents() == image->getComponents()) {
            tmpImg->pasteFrom(*image, bounds);
        } else {
            image->convertToFormat(bounds, -1, false, tmpImg.get());
        }
    }

    Image::ReadAccess racc( tmpImg ? tmpImg.get() : image.get() );
    const unsigned char* srcdata = racc.pixelAt(bounds.x1, bounds.y1);
    assert(srcdata);

    GLvoid* gpuData = glMapBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, GL_WRITE_ONLY_ARB);
    if (gpuData) {
            // update data directly on the mapped buffer
        memcpy(gpuData, srcdata, dataSize);
        GLboolean result = glUnmapBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB); // release the mapped buffer
        assert(result == GL_TRUE);
        Q_UNUSED(result);
    }
    glCheckError();

    // The creation of the image will use glTexImage2D and will get filled with the PBO
    ImagePtr gpuImage;
    getOrCreateFromCacheInternal(image->getKey(), params, false /*useCache*/, false /*pinned*/, &gpuImage);

    // it is good idea to release PBOs with ID 0 after use.
    // Once bound with 0, all pixel operations are back to normal ways.
    glBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, 0);
    //glBindTexture(GL_TEXTURE_2D, 0); // useless, we didn't bind anything
    glCheckError();


    return gpuImage;
} // convertRAMImageToOpenGLTexture

void
EffectInstance::getImageFromCacheAndConvertIfNeeded(bool /*useCache*/,
                                                    StorageModeEnum storage,
                                                    StorageModeEnum returnStorage,
                                                    const ImageKey& key,
                                                    unsigned int mipmapLevel,
                                                    const RectI* boundsParam,
                                                    const RectD* rodParam,
                                                    const RectI& roi,
                                                    ImageBitDepthEnum bitdepth,
                                                    const ImageLayerDesc& components,
                                                    const EffectInstance::InputImagesMap& inputImages,
                                                    const RenderStatsPtr& stats,
                                                    const OSGLContextAttacherPtr& glContextAttacher,
                                                    ImagePtr* image)
{
    /// A ptr to a finer level of the image, to downscale
    ImagePtr imageToConvert;

    key.forEachServingKey(mipmapLevel, 0, components, bitdepth, [&](const ImageKey& candidate) {
        ImageList cachedImages;

        /// Find first something in the input images list
        for (InputImagesMap::const_iterator it = inputImages.begin(); it != inputImages.end(); ++it) {
            for (ImageList::const_iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
                if (it2->get() && ((*it2)->getKey() == candidate)) {
                    cachedImages.push_back(*it2);
                }
            }
        }

        if (cachedImages.empty()) {
            // For textures, we lookup for a RAM image, if found we convert it to a texture
            if ((storage == eStorageModeRAM) || (storage == eStorageModeGLTex)) {
                if (dynamic_cast<DiskCacheNode*>(this)) {
                    appPTR->getPinnedImage(candidate, &cachedImages);
                } else {
                    appPTR->getImage(candidate, &cachedImages);
                }
            }
        }

        for (ImageList::iterator it = cachedImages.begin(); it != cachedImages.end(); ++it) {
            if ( (*it)->getParams()->isRodProjectFormat() ) {
                ////If the image was cached with a RoD dependent on the project format, but the project format changed,
                ////just discard this entry
                Format projectFormat;
                getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
                const RectD canonicalProject = projectFormat.toCanonicalFormat();
                if ( canonicalProject != (*it)->getRoD() ) {
                    appPTR->removeFromNodeCache(*it);
                    continue;
                }
            }

            if ((*it)->getBounds().isNull()) {
                continue;
            }

            // Without a bitmap nothing records which pixels were written: such an image holds its whole bounds
            // and can only serve a request it covers at its own level.
            if ((*it)->getStorageMode() == eStorageModeRAM && !(*it)->usesBitMap()) {
                if (candidate._mipmapLevel != mipmapLevel) {
                    continue;
                }
                const RectI needed = boundsParam ? roi.intersect(*boundsParam) : roi;
                if (!needed.isNull() && !(*it)->getBounds().contains(needed)) {
                    continue;
                }
            }

            if (candidate._mipmapLevel == mipmapLevel) {
                *image = *it;

                return true;
            }
            if ((*it)->getStorageMode() == eStorageModeRAM) {
                imageToConvert = *it;

                return true;
            }
        }

        return false;
    });

    if (imageToConvert && !*image) {
        /// Ensure the image is allocated
        (imageToConvert)->allocateMemory();

        if (imageToConvert->getMipmapLevel() != mipmapLevel) {
            ImageParamsPtr oldParams = imageToConvert->getParams();

            assert(imageToConvert->getMipmapLevel() < mipmapLevel);

            // This is the bounds of the upscaled image
            RectI imgToConvertBounds = imageToConvert->getBounds();

            // The rodParam might be different of oldParams->getRoD() simply because the RoD is dependent on the mipmap level
            const RectD& rod = rodParam ? *rodParam : oldParams->getRoD();

            RectI downscaledBounds = rod.toPixelEnclosing(mipmapLevel, imageToConvert->getPixelAspectRatio());

            if (boundsParam) {
                downscaledBounds.merge(*boundsParam);
            }

            ImageParamsPtr imageParams = Image::makeParams(rod,
                                                           downscaledBounds,
                                                           oldParams->getPixelAspectRatio(),
                                                           mipmapLevel,
                                                           oldParams->isRodProjectFormat(),
                                                           oldParams->getComponents(),
                                                           oldParams->getBitDepth(),
                                                           oldParams->getFieldingOrder(),
                                                           eStorageModeRAM);

            ImagePtr img;
            getOrCreateFromCacheInternal(key, imageParams, imageToConvert->usesBitMap(), dynamic_cast<DiskCacheNode*>(this) != nullptr, &img);
            if (!img) {
                return;
            }

            /*
               Since the RoDs of the 2 mipmaplevels are different, their bounds do not match exactly as po2
               To determine which portion we downscale, we downscale the initial image bounds to the mipmap level
               of the downscale image, clip it against the bounds of the downscale image, re-upscale it to the
               original mipmap level and ensure that it lies into the original image bounds
             */
            int downscaleLevels = img->getMipmapLevel() - imageToConvert->getMipmapLevel();
            RectI dstRoi = imgToConvertBounds.downscalePowerOfTwoSmallestEnclosing(downscaleLevels);
            dstRoi.clipIfOverlaps(downscaledBounds);
            dstRoi = dstRoi.upscalePowerOfTwo(downscaleLevels);
            dstRoi.clipIfOverlaps(imgToConvertBounds);

            if (imgToConvertBounds.area() > 1) {
                imageToConvert->downscaleMipmap(rod,
                                                dstRoi,
                                                imageToConvert->getMipmapLevel(), img->getMipmapLevel(),
                                                imageToConvert->usesBitMap(),
                                                img.get());
            } else {
                img->pasteFrom(*imageToConvert, imgToConvertBounds);
            }

            imageToConvert = img;
        }

        if (storage == eStorageModeGLTex) {

            // When using the GPU, we don't want to retrieve partially rendered image because rendering the portion
            // needed then reading it back to put it in the CPU image would take much more effort than just computing
            // the GPU image.
            std::list<RectI> restToRender;
            imageToConvert->getRestToRender(roi, restToRender);
            if (restToRender.empty()) {
                if (returnStorage == eStorageModeGLTex) {
                    assert(glContextAttacher);
                    glContextAttacher->attach();
                    *image = convertRAMImageToOpenGLTexture(imageToConvert);
                } else {
                    assert(returnStorage == eStorageModeRAM && imageToConvert->getStorageMode() == eStorageModeRAM);
                    // If renderRoI must return a RAM image, don't convert it back again!
                    *image = imageToConvert;
                }
            }
        } else {
            *image = imageToConvert;
        }
        if (stats && stats->isInDepthProfilingEnabled()) {
            stats->addCacheInfosForNode(getNode(), false, true);
        }
    } else if (*image) {
        /// Ensure the image is allocated
        if ((*image)->getStorageMode() != eStorageModeGLTex) {
            (*image)->allocateMemory();

            if (storage == eStorageModeGLTex) {

                // When using the GPU, we don't want to retrieve partially rendered image because rendering the portion
                // needed then reading it back to put it in the CPU image would take much more effort than just computing
                // the GPU image.
                std::list<RectI> restToRender;
                (*image)->getRestToRender(roi, restToRender);
                if ( restToRender.empty() ) {
                    // If renderRoI must return a RAM image, don't convert it back again!
                    if (returnStorage == eStorageModeGLTex) {
                        assert(glContextAttacher);
                        glContextAttacher->attach();
                        *image = convertRAMImageToOpenGLTexture(*image);
                    }
                } else {
                    image->reset();
                    return;
                }
            }
        }

        if (stats && stats->isInDepthProfilingEnabled()) {
            stats->addCacheInfosForNode(getNode(), false, false);
        }
    } else {
        if (stats && stats->isInDepthProfilingEnabled()) {
            stats->addCacheInfosForNode(getNode(), true, false);
        }
    }
} // EffectInstance::getImageFromCacheAndConvertIfNeeded

namespace {
struct ConcatenatedStep {
    Transform::Matrix3x3 matrix;
    EffectInstancePtr provider;
    InverseWarpChain::MapFactory factory;
    // The node the step goes through, and the redirection before it.
    EffectInstancePtr node;
    EffectInstancePtr previousEffect;
    int previousInputNb = -1;
};
} // namespace

void
EffectInstance::tryConcatenateTransforms(double time,
                                         bool draftRender,
                                         ViewIdx view,
                                         const RenderScale & scale,
                                         InputMatrixMap* inputTransforms)
{
    bool canTransform = getNode()->getCurrentCanTransform();
    const std::optional<EdgeMode> edgeMode = getConcatenationEdgeMode(time, view);

    //An effect might not be able to concatenate transforms but can still apply a transform (e.g CornerPinMasked)
    std::list<int> inputHoldingTransforms;
    bool canApplyTransform = getInputsHoldingTransform(&inputHoldingTransforms);

    assert(inputHoldingTransforms.empty() || canApplyTransform);

    // An input that takes a warp chain without holding a transform is only redirected through a
    // chain with a map step: such a consumer has no use for a concatenated matrix alone. Nor is
    // one whose effect is connected to another input too, which reads that effect's own output
    // over a region of interest the redirection would move upstream.
    std::vector<int> chainOnlyInputs;
    const int nInputs = getNInputs();
    for (int i = 0; i < nInputs; ++i) {
        if ((std::find(inputHoldingTransforms.begin(), inputHoldingTransforms.end(), i) != inputHoldingTransforms.end()) || !acceptsInverseWarpChain(i, time, view)) {
            continue;
        }
        const EffectInstancePtr input = getInput(i);
        bool shared = false;
        for (int j = 0; input && (j < nInputs) && !shared; ++j) {
            shared = (j != i) && (getInput(j) == input);
        }
        if (input && !shared) {
            inputHoldingTransforms.push_back(i);
            chainOnlyInputs.push_back(i);
        }
    }
    canApplyTransform = canApplyTransform || !chainOnlyInputs.empty();

    Transform::Matrix3x3 thisNodeTransform;
    EffectInstancePtr inputToTransform;
    bool getTransformSucceeded = false;

    if (canTransform) {
        /*
         * If getting the transform does not succeed, then this effect is treated as any other ones.
         */
        StatusEnum stat = getTransform_public(time, scale, draftRender, view, &inputToTransform, &thisNodeTransform);
        if (stat == eStatusOK) {
            getTransformSucceeded = true;
        }
    }

    const auto outputPar = [time, view](const EffectInstancePtr& effect) {
        const NodeMetadataConstPtr metadata = effect ? effect->getRenderMetadata(time, view) : NodeMetadataConstPtr();

        return metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    };
    // The input effect shows unchanged over its whole output, -1 when there is none at this time
    // and view; stepped over as a disabled node is, so that it leaves a chain of matrices one.
    const auto identityInputOf = [&](const EffectInstancePtr& effect) {
        const U64 hash = effect->getRenderHash();
        RectD rod;
        bool isProjectFormat = false;
        if ((effect->getRegionOfDefinition_public(hash, time, scale, view, &rod, &isProjectFormat) != eStatusOK) || rod.isInfinite()) {
            return -1;
        }
        double identityTime = time;
        ViewIdx identityView = view;
        int identityNb = -1;
        const RectI pixelRod = rod.toPixelEnclosing(scale, outputPar(effect));
        if (!effect->isIdentity_public(true, hash, time, scale, pixelRod, view, &identityTime, &identityView, &identityNb)) {
            return -1;
        }
        if ((identityNb < 0) || (identityTime != time) || (identityView != view) || !effect->getInput(identityNb)) {
            return -1;
        }

        return identityNb;
    };

    if ( (canTransform && getTransformSucceeded) || ( !canTransform && canApplyTransform && !inputHoldingTransforms.empty() ) ) {
        for (std::list<int>::iterator it = inputHoldingTransforms.begin(); it != inputHoldingTransforms.end(); ++it) {
            EffectInstancePtr input = getInput(*it);
            if (!input) {
                continue;
            }
            // From downstream to upstream; an entry without a provider is a matrix.
            std::vector<ConcatenatedStep> steps;
            InputMatrix im;
            im.newInputEffect = input;
            im.newInputNbToFetchFrom = *it;

            const bool consumerAcceptsWarps = acceptsInverseWarpChain(*it, time, view);

            // recursion upstream
            bool inputCanTransform = false;
            bool inputOffersWarp = false;
            bool inputCanWarp = false;
            bool inputIsDisabled = input->getNode()->isNodeDisabled(time);

            if (!inputIsDisabled) {
                inputCanTransform = input->getNode()->getCurrentCanTransform();
                inputOffersWarp = input->getNode()->getCurrentCanInverseWarp();
                inputCanWarp = consumerAcceptsWarps && inputOffersWarp;
            }

            while (input && (inputCanTransform || inputOffersWarp || inputIsDisabled)) {
                // input is either disabled, or identity or can concatenate a transform or a warp too
                if (inputIsDisabled) {
                    int prefInput;
                    input = input->getNearestNonDisabled(time);
                    prefInput = input ? input->getNode()->getPreferredInput() : -1;
                    if (prefInput == -1) {
                        break;
                    }

                    if (input) {
                        im.newInputNbToFetchFrom = prefInput;
                        im.newInputEffect = input;
                    }
                } else if (const int identityNb = inputOffersWarp ? identityInputOf(input) : -1; identityNb >= 0) {
                    im.newInputNbToFetchFrom = identityNb;
                    im.newInputEffect = input;
                    input = input->getInput(identityNb);
                } else {
                    const std::optional<EdgeMode> inputEdgeMode = input->getConcatenationEdgeMode(time, view);
                    if (edgeMode && inputEdgeMode && (*edgeMode != *inputEdgeMode)) {
                        break;
                    }
                    bool concatenated = false;
                    if (inputCanTransform) {
                        Transform::Matrix3x3 m;
                        inputToTransform.reset();
                        StatusEnum stat = input->getTransform_public(time, scale, draftRender, view, &inputToTransform, &m);
                        if (stat == eStatusOK) {
                            ConcatenatedStep step;
                            step.matrix = m;
                            step.node = input;
                            step.previousEffect = im.newInputEffect;
                            step.previousInputNb = im.newInputNbToFetchFrom;
                            steps.push_back(step);
                            if (inputToTransform) {
                                im.newInputNbToFetchFrom = input->getInputNumber(inputToTransform.get());
                                im.newInputEffect = input;
                                input = inputToTransform;
                            }
                            concatenated = true;
                        }
                    }
                    if (!concatenated && inputCanWarp) {
                        int sourceNb = -1;
                        EffectInstancePtr source;
                        if (input->canOfferInverseWarp(time, view, draftRender, &sourceNb) && (sourceNb >= 0)) {
                            source = input->getInput(sourceNb);
                        }
                        InverseWarpChain::MapFactory factory;
                        if (source) {
                            factory = input->getInverseWarpMapFactory(time, view, scale, draftRender);
                        }
                        if (source && factory) {
                            ConcatenatedStep step;
                            step.provider = input;
                            step.factory = factory;
                            step.node = input;
                            step.previousEffect = im.newInputEffect;
                            step.previousInputNb = im.newInputNbToFetchFrom;
                            steps.push_back(step);
                            im.newInputNbToFetchFrom = sourceNb;
                            im.newInputEffect = input;
                            input = source;
                            concatenated = true;
                        }
                    }
                    if (!concatenated) {
                        break;
                    }
                }

                if (input) {
                    inputIsDisabled = input->getNode()->isNodeDisabled(time);
                    if (!inputIsDisabled) {
                        inputCanTransform = input->getNode()->getCurrentCanTransform();
                        inputOffersWarp = input->getNode()->getCurrentCanInverseWarp();
                        inputCanWarp = consumerAcceptsWarps && inputOffersWarp;
                    }
                }
            }

            if (input && !steps.empty()) {
                assert(im.newInputEffect);

                bool hasProvider = false;
                for (const ConcatenatedStep& step : steps) {
                    hasProvider = hasProvider || bool(step.provider);
                }
                // A chain converts every entry with the consumer's pixel aspect ratio, so one
                // through a node with another ends before its first map, as matrices alone.
                if (hasProvider) {
                    const double par = outputPar(shared_from_this());
                    bool samePar = (outputPar(input) == par);
                    for (const ConcatenatedStep& step : steps) {
                        samePar = samePar && (outputPar(step.node) == par);
                    }
                    if (!samePar) {
                        std::size_t firstMap = 0;
                        while (!steps[firstMap].provider) {
                            ++firstMap;
                        }
                        im.newInputEffect = steps[firstMap].previousEffect;
                        im.newInputNbToFetchFrom = steps[firstMap].previousInputNb;
                        steps.resize(firstMap);
                        hasProvider = false;
                        if (steps.empty()) {
                            continue;
                        }
                    }
                }
                if (!hasProvider && (std::find(chainOnlyInputs.begin(), chainOnlyInputs.end(), *it) != chainOnlyInputs.end())) {
                    continue;
                }
                if (!hasProvider) {
                    /// Now actually concatenate matrices together
                    im.cat = std::make_shared<Transform::Matrix3x3>();
                    std::vector<ConcatenatedStep>::iterator it2 = steps.begin();
                    *im.cat = it2->matrix;
                    ++it2;
                    while (it2 != steps.end()) {
                        *im.cat = Transform::matMul(*im.cat, it2->matrix);
                        ++it2;
                    }
                } else {
                    // Every node of a chain with a map shares the consumer's aspect ratio, checked above.
                    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
                    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
                    std::shared_ptr<InverseWarpChain> chain = std::make_shared<InverseWarpChain>(scale, par);
                    for (const ConcatenatedStep& step : steps) {
                        if (!step.provider) {
                            chain->appendMatrix(step.matrix);
                            continue;
                        }
                        const unsigned gpuStep = step.provider->getInverseWarpGpuStep();
                        const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(step.provider.get());
                        const std::optional<GpuWeight> gpuWeight = native ? std::optional<GpuWeight>(native->gpuWeight(time, view, scale.toMipmapLevel())) : std::nullopt;
                        chain->appendMap(step.factory, gpuStep, gpuWeight);
                    }
                    const EffectInstancePtr chainSource = im.newInputEffect->getInput(im.newInputNbToFetchFrom);
                    chain->setSourceInfinite(chainSource && chainSource->isRegionOfDefinitionInfinite(time, view));
                    im.warpChain = chain;
                }

                inputTransforms->insert( std::make_pair(*it, im) );
            }
        } //  for (std::list<int>::iterator it = inputHoldingTransforms.begin(); it != inputHoldingTransforms.end(); ++it)
    } // if ((canTransform && getTransformSucceeded) || (canApplyTransform && !inputHoldingTransforms.empty()))
} // EffectInstance::tryConcatenateTransforms

InverseWarpChain::MapFactory
EffectInstance::getInverseWarpMapFactory(double time,
                                         ViewIdx view,
                                         const RenderScale& scale,
                                         bool draftRender)
{
    // Weak, so a chain held by a render does not keep a deleted provider alive.
    const EffectInstanceWPtr provider = shared_from_this();

    return InverseWarpChain::MapFactory([provider, time, view, scale, draftRender](const RectD& window) {
        const EffectInstancePtr effect = provider.lock();

        return effect ? effect->getInverseWarpMap(time, view, scale, draftRender, window) : InverseWarpMapConstPtr();
    });
}

InverseWarpChainConstPtr
EffectInstance::getConcatenatedWarpChain(int inputNb) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls || !tls->currentRenderArgs.validArgs || !tls->currentRenderArgs.transformRedirections) {
        return InverseWarpChainConstPtr();
    }
    InputMatrixMap::const_iterator found = tls->currentRenderArgs.transformRedirections->find(inputNb);
    if (found == tls->currentRenderArgs.transformRedirections->end()) {
        return InverseWarpChainConstPtr();
    }

    return found->second.warpChain;
}

void
EffectInstance::postWarpChainError(const InverseWarpChainConstPtr& chain)
{
    if (chain && chain->hasError()) {
        _imp->warpChainErrorPosted = true;
        setPersistentMessage(eMessageTypeError, chain->getError());

        return;
    }
    if (!_imp->warpChainErrorPosted.exchange(false)) {
        return;
    }
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (current == QString::fromUtf8(InverseWarpChain::getInfiniteWindowError().c_str())) {
        node->clearPersistentMessage(false);
    }
}

InverseWarpChainConstPtr
EffectInstance::getPreparedWarpChain(int inputNb,
                                     double time,
                                     ViewIdx view,
                                     const RenderScale& scale,
                                     const RectD& renderWindow)
{
    return getPreparedWarpChain(getConcatenatedWarpChain(inputNb), inputNb, time, view, scale, renderWindow);
}

InverseWarpChainConstPtr
EffectInstance::getPreparedWarpChain(const InverseWarpChainConstPtr& chain,
                                     int inputNb,
                                     double time,
                                     ViewIdx view,
                                     const RenderScale& scale,
                                     const RectD& renderWindow)
{
    const EffectInstancePtr input = getInput(inputNb);

    if (!chain || !chain->hasMapStep() || !input) {
        postWarpChainError(InverseWarpChainConstPtr());

        return InverseWarpChainConstPtr();
    }
    // The output region of definition is unused by the regions of interest a chain consumer gives.
    RoIMap rois;
    getRegionsOfInterest(time, scale, renderWindow, renderWindow, view, &rois);
    RoIMap::const_iterator found = rois.find(input);
    const RectD window = (found != rois.end()) ? found->second : RectD();
    const double filterSupport = getInverseWarpChainFilterSupport(inputNb, time, view);
    const InverseWarpChainConstPtr result = chain->prepareShared(window, filterSupport);
    postWarpChainError(result);

    return result;
}

bool
EffectInstance::allocateImageLayer(const ImageKey& key,
                                   const RectD& rod,
                                   const RectI& downscaleImageBounds,
                                   const RectI& fullScaleImageBounds,
                                   bool isProjectFormat,
                                   const ImageLayerDesc& components,
                                   ImageBitDepthEnum depth,
                                   ImageFieldingOrderEnum fielding,
                                   double par,
                                   unsigned int mipmapLevel,
                                   bool renderFullScaleThenDownscale,
                                   StorageModeEnum storage,
                                   bool createInCache,
                                   ImagePtr* fullScaleImage,
                                   ImagePtr* downscaleImage,
                                   bool unpublished)
{
    const bool pinned = dynamic_cast<DiskCacheNode*>(this) != nullptr;

    //If we're rendering full scale and with input images at full scale, don't cache the downscale image since it is cheap to
    //recreate, instead cache the full-scale image
    if (renderFullScaleThenDownscale) {
        *downscaleImage = std::make_shared<Image>(components, rod, downscaleImageBounds, mipmapLevel, par, depth, fielding, true);
        ImageParamsPtr upscaledImageParams = Image::makeParams(rod,
                                                               fullScaleImageBounds,
                                                               par,
                                                               0,
                                                               isProjectFormat,
                                                               components,
                                                               depth,
                                                               fielding,
                                                               storage,
                                                               GL_TEXTURE_2D);
        //The upscaled image will be rendered with input images at full def, it is then the best possibly rendered image so cache it!

        fullScaleImage->reset();
        getOrCreateFromCacheInternal(key, upscaledImageParams, createInCache, pinned, fullScaleImage, unpublished);

        if (!*fullScaleImage) {
            return false;
        }
    } else {
        ///Cache the image with the requested components instead of the remapped ones
        ImageParamsPtr cachedImgParams = Image::makeParams(rod,
                                                           downscaleImageBounds,
                                                           par,
                                                           mipmapLevel,
                                                           isProjectFormat,
                                                           components,
                                                           depth,
                                                           fielding,
                                                           storage,
                                                           GL_TEXTURE_2D);

        //Take the lock after getting the image from the cache or while allocating it
        ///to make sure a thread will not attempt to write to the image while its being allocated.
        ///When calling allocateMemory() on the image, the cache already has the lock since it added it
        ///so taking this lock now ensures the image will be allocated completely

        getOrCreateFromCacheInternal(key, cachedImgParams, createInCache, pinned, downscaleImage, unpublished);
        if (!*downscaleImage) {
            return false;
        }
        *fullScaleImage = *downscaleImage;
    }

    return true;
} // EffectInstance::allocateImageLayer

void
EffectInstance::transformInputRois(const EffectInstance* self,
                                   const InputMatrixMapPtr& inputTransforms,
                                   double time,
                                   ViewIdx view,
                                   const RenderScale& scale,
                                   RoIMap* inputsRoi,
                                   std::map<int, EffectInstancePtr>* reroutesMap)
{
    if (!inputTransforms) {
        return;
    }
    const NodeMetadataConstPtr metadata = self->getRenderMetadata(time, view);
    //Transform the RoIs by the inverse of the transform matrix (which is in pixel coordinates)
    for (InputMatrixMap::const_iterator it = inputTransforms->begin(); it != inputTransforms->end(); ++it) {
        RectD transformedRenderWindow;
        EffectInstancePtr effectInTransformInput = self->getInput(it->first);
        assert(effectInTransformInput);


        RoIMap::iterator foundRoI = inputsRoi->find(effectInTransformInput);
        if ( foundRoI == inputsRoi->end() ) {
            //There might be no RoI because it was null
            continue;
        }

        if (it->second.warpChain) {
            const double support = self->getInverseWarpChainFilterSupport(it->first, time, view);
            // Shared with the render's own preparation over the same region, so the request pass
            // and every tile build a provider's map once.
            transformedRenderWindow = it->second.warpChain->prepareShared(foundRoI->second, support)->getSourceRegion();
        } else {
            // invert it
            Transform::Matrix3x3 invertTransform;
            double det = Transform::matDeterminant(*it->second.cat);
            if (det != 0.) {
                invertTransform = Transform::matInverse(*it->second.cat, det);
            }

            // The matrix maps the source's pixels to those of this node's input clip, which differ
            // when a node of the chain changes the ratio or this node has several clip ratios.
            const double inputPar = metadata ? metadata->getPixelAspectRatio(it->first) : 1.;
            const EffectInstancePtr source = it->second.newInputEffect->getInput(it->second.newInputNbToFetchFrom);
            const NodeMetadataConstPtr sourceMetadata = source ? source->getRenderMetadata(time, view) : NodeMetadataConstPtr();
            const double sourcePar = sourceMetadata ? sourceMetadata->getPixelAspectRatio(-1) : inputPar;
            const auto scalePt = scale.toOfxPointD();
            Transform::Matrix3x3 canonicalToPixel = Transform::matCanonicalToPixel(inputPar, scalePt.x,
                                                                                   scalePt.y, false);
            Transform::Matrix3x3 pixelToCanonical = Transform::matPixelToCanonical(sourcePar, scalePt.x,
                                                                                   scalePt.y, false);

            invertTransform = Transform::matMul(Transform::matMul(pixelToCanonical, invertTransform), canonicalToPixel);
            Transform::transformRegionFromRoD(foundRoI->second, invertTransform, transformedRenderWindow);
        }

        //Replace the original RoI by the transformed RoI
        inputsRoi->erase(foundRoI);
        inputsRoi->insert( std::make_pair(it->second.newInputEffect->getInput(it->second.newInputNbToFetchFrom), transformedRenderWindow) );
        reroutesMap->insert( std::make_pair(it->first, it->second.newInputEffect) );
    }
}

EffectInstance::RenderRoIRetCode
EffectInstance::renderInputImagesForRoI(const FrameViewRequest* request,
                                        bool /*useTransforms*/,
                                        StorageModeEnum renderStorageMode,
                                        double time,
                                        ViewIdx view,
                                        const RectD& rod,
                                        const RectD& canonicalRenderWindow,
                                        const InputMatrixMapPtr& inputTransforms,
                                        unsigned int mipmapLevel,
                                        const RenderScale& renderMappedScale,
                                        bool useScaleOneInputImages,
                                        bool byPassCache,
                                        bool renderWindowIsPartOfRoI,
                                        const FramesNeededMap& framesNeeded,
                                        const EffectInstance::ComponentsNeededMap& neededComps,
                                        EffectInstance::InputImagesMap* inputImages,
                                        RoIMap* inputsRoi)
{
    // With transforms the map would name the effects the transforms redirect to rather than the inputs. Without a frame
    // context there is no plan that can have left an input out, and the planned RoI is read as before.
    const bool asksRenderWindow = renderWindowIsPartOfRoI && AppTLS::isRunningScheduledTask() && (!inputTransforms || inputTransforms->empty());
    if (!request || asksRenderWindow) {
        getRegionsOfInterest_public(time, renderMappedScale, rod, canonicalRenderWindow, view, inputsRoi);
    }
#ifdef DEBUG
    if ( !inputsRoi->empty() && framesNeeded.empty() && !isReader() && !isRotoPaintNode() ) {
        qDebug() << getNode()->getScriptName_mt_safe().c_str() << ": getRegionsOfInterestAction returned 1 or multiple input RoI(s) but returned "
                 << "an empty list with getFramesNeededAction";
    }
#endif

    return treeRecurseFunctor(getNode(),
                              framesNeeded,
                              *inputsRoi,
                              inputTransforms,
                              renderStorageMode,
                              mipmapLevel,
                              time,
                              view,
                              inputImages,
                              &neededComps,
                              useScaleOneInputImages,
                              byPassCache);
}

EffectInstance::RenderingFunctorRetEnum
EffectInstance::Implementation::tiledRenderingFunctor(EffectInstance::Implementation::TiledRenderingFunctorArgs & args,
                                                      const RectToRender & specificData,
                                                      QThread* callingThread)
{
    ///Make the thread-storage live as long as the render action is called if we're in a newly launched thread in eRenderSafetyFullySafeFrame mode
    AppTLS::SpawnedThreadScope spawnedThreadTLS(callingThread, args.frameContext, args.frameArgsHead, args.isolatedJob, AppTLS::eSpawnKindHostFrameThreading, args.scheduledTask);

    EffectInstance::RenderingFunctorRetEnum ret = tiledRenderingFunctor(specificData,
                                                                        args.renderFullScaleThenDownscale,
                                                                        args.isSequentialRender,
                                                                        args.isRenderResponseToUserInteraction,
                                                                        args.firstFrame,
                                                                        args.lastFrame,
                                                                        args.preferredInput,
                                                                        args.mipmapLevel,
                                                                        args.renderMappedMipmapLevel,
                                                                        args.rod,
                                                                        args.time,
                                                                        args.view,
                                                                        args.par,
                                                                        args.byPassCache,
                                                                        args.outputClipPrefDepth,
                                                                        args.outputClipPrefsComps,
                                                                        args.compsNeeded,
                                                                        args.processChannels,
                                                                        args.layers);

    return ret;
}

EffectInstance::RenderingFunctorRetEnum
EffectInstance::Implementation::tiledRenderingFunctor(const RectToRender& rectToRender,
                                                      const bool renderFullScaleThenDownscale,
                                                      const bool isSequentialRender,
                                                      const bool isRenderResponseToUserInteraction,
                                                      const int firstFrame,
                                                      const int lastFrame,
                                                      const int preferredInput,
                                                      const unsigned int mipmapLevel,
                                                      const unsigned int renderMappedMipmapLevel,
                                                      const RectD& rod,
                                                      const double time,
                                                      const ViewIdx view,
                                                      const double par,
                                                      const bool byPassCache,
                                                      const ImageBitDepthEnum outputClipPrefDepth,
                                                      const ImageLayerDesc& outputClipPrefsComps,
                                                      const ComponentsNeededMapPtr& compsNeeded,
                                                      const std::bitset<4>& processChannels,
                                                      const ImageLayersToRenderPtr& layers) // when MT, layers is a copy so there's is no data race
{
    ///There cannot be the same thread running 2 concurrent instances of renderRoI on the same effect.
#ifdef DEBUG
    {
        EffectTLSDataPtr tls = tlsData->getTLSData();
        assert(!tls || !tls->currentRenderArgs.validArgs);
    }
#endif
    EffectTLSDataPtr tls = tlsData->getOrCreateTLSData();

    if ( rectToRender.rect.isNull() ) {
        // should never happen, but crashes when loading
        // https://github.com/NatronGitHub/Natron/files/4630686/maskissue.log
        //assert(false);
        return eRenderingFunctorRetOK;
    }

    /*
     * renderMappedRectToRender is in the mapped mipmap level, i.e the expected mipmap level of the render action of the plug-in
     */
    RectI renderMappedRectToRender = rectToRender.rect;

    /*
     * downscaledRectToRender is in the mipmapLevel
     */
    RectI downscaledRectToRender = renderMappedRectToRender;


    ///Upscale the RoI to a region in the full scale image so it is in canonical coordinates
    if (renderFullScaleThenDownscale) {
        assert(mipmapLevel > 0 && renderMappedMipmapLevel != mipmapLevel);
        downscaledRectToRender = renderMappedRectToRender.toNewMipmapLevel(renderMappedMipmapLevel, mipmapLevel, par, rod);
    }

    // at this point, it may be unnecessary to call render because it was done a long time ago => check the bitmap here!
# ifndef NDEBUG
    const EffectInstance::LayerToRender& firstLayerToRender = layers->layers.begin()->second;
    RectI renderBounds = firstLayerToRender.renderMappedImage->getBounds();
    assert(renderBounds.x1 <= renderMappedRectToRender.x1 && renderMappedRectToRender.x2 <= renderBounds.x2 &&
           renderBounds.y1 <= renderMappedRectToRender.y1 && renderMappedRectToRender.y2 <= renderBounds.y2);
# endif

#ifndef NDEBUG
    const ParallelRenderArgsPtr frameArgs = _publicInterface->getFrameArgs();
#endif

      ///It might have been already rendered now
    if ( renderMappedRectToRender.isNull() ) {
        return eRenderingFunctorRetOK;
    }


    ///This RAII struct controls the lifetime of the validArgs Flag in tls->currentRenderArgs
    Implementation::ScopedRenderArgs scopedArgs(tls,
                                                rod,
                                                renderMappedRectToRender,
                                                time,
                                                view,
                                                rectToRender.isIdentity,
                                                rectToRender.identityTime,
                                                rectToRender.identityView,
                                                rectToRender.identityInput,
                                                rectToRender.identityContext,
                                                rectToRender.identityContextSet,
                                                compsNeeded,
                                                rectToRender.imgs,
                                                rectToRender.inputRois,
                                                firstFrame,
                                                lastFrame,
                                                layers->useOpenGL,
                                                layers->onTheFlyPlanes);
    ImagePtr maskImage;
    EffectInstance::InputImagesMap::const_iterator foundMaskInput = rectToRender.imgs.end();

    if ( _publicInterface->isHostMaskingEnabled() ) {
        foundMaskInput = rectToRender.imgs.find(_publicInterface->getHostMaskInputNb());
    }

    if ( ( foundMaskInput != rectToRender.imgs.end() ) && !foundMaskInput->second.empty() ) {
        maskImage = foundMaskInput->second.front();
        // The mask input is pre-rendered in the whole layer of the selected mask channel, while
        // the host mix reads one channel per pixel: extract the selected one.
        if (maskImage && (maskImage->getComponentsCount() != 1)) {
            const int maskInputNb = foundMaskInput->first;
            std::list<ImageLayerDesc> availableLayers;
            _publicInterface->getAvailableLayers(time, view, maskInputNb, &availableLayers);
            ImageLayerDesc maskLayer;
            const int maskChannel = _publicInterface->getMaskChannel(maskInputNb, availableLayers, &maskLayer);
            if (maskChannel >= 0) {
                maskImage = EffectInstance::convertLayersFormatsIfNeeded(maskImage, maskImage->getBounds(), ImageLayerDesc::getAlphaComponents(), maskImage->getBitDepth(), maskChannel);
            }
        }
    }

#ifndef NDEBUG
    RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);
    // check the dimensions of all input and output images
    const RectD& dstRodCanonical = firstLayerToRender.renderMappedImage->getRoD();
    const RectI dstBounds = dstRodCanonical.toPixelEnclosing(firstLayerToRender.renderMappedImage->getMipmapLevel(), par); // compute dstRod at level 0
    if (!frameArgs->tilesSupported) {
        const RectI dstRealBounds = firstLayerToRender.renderMappedImage->getBounds();
        assert(dstRealBounds.x1 == dstBounds.x1);
        assert(dstRealBounds.x2 == dstBounds.x2);
        assert(dstRealBounds.y1 == dstBounds.y1);
        assert(dstRealBounds.y2 == dstBounds.y2);
    }

    for (InputImagesMap::const_iterator it = rectToRender.imgs.begin();
         it != rectToRender.imgs.end();
         ++it) {
        for (ImageList::const_iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
            const RectD & srcRodCanonical = (*it2)->getRoD();
            const RectI srcBounds = srcRodCanonical.toPixelEnclosing( (*it2)->getMipmapLevel(), (*it2)->getPixelAspectRatio() ); // compute srcRod at level 0

            if (!frameArgs->tilesSupported) {
                // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsTiles
                //  If a clip or plugin does not support tiled images, then the host should supply full RoD images to the effect whenever it fetches one.

                /*
                 * The following asserts do not hold true: In the following graph example: Viewer-->Writer-->Blur-->Read
                 * The Writer does not support tiles. However Blur produces 2 distinct RoD depending on the render mipmap level
                 * If a Blur image was produced at mipmaplevel 0, and then we render in the Viewer with a mipmap level of 1, the
                 * Blur will actually retrieve the image from the cache and downscale it rather than recompute it.
                 * Since the Writer does not support tiles, the Blur image is the full image and not a tile, which can be veryfied by
                 *
                 * bounds = blurCachedImage->getRod().toPixelEnclosing(blurCachedImage->getMipmapLevel(), blurCachedImage->getPixelAspectRatio())
                 *
                 * Since the Blur RoD changed (the RoD at mmlevel 0 is different than the ROD at mmlevel 1),
                 * the resulting bounds of the downscaled image are not necessarily exactly result of the new downscaled RoD to the enclosing pixel
                 * bounds, i.e: the bounds of the downscaled image may be contained in the bounds computed
                 * by the line of code above (replacing blurCachedImage by the downscaledBlurCachedImage).
                 */
                /*
                   assert(srcRealBounds.x1 == srcBounds.x1);
                   assert(srcRealBounds.x2 == srcBounds.x2);
                   assert(srcRealBounds.y1 == srcBounds.y1);
                   assert(srcRealBounds.y2 == srcBounds.y2);*/
            }
            if ( !_publicInterface->supportsMultiResolution() ) {
                // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsMultiResolution
                //   Multiple resolution images mean...
                //    input and output images can be of any size
                //    input and output images can be offset from the origin
                // Commented-out: Some Furnace plug-ins from The Foundry (e.g F_Steadiness) are not supporting multi-resolution but actually produce an output
                // with a RoD different from the input
                /*/assert(srcBounds.x1 == 0);
                   assert(srcBounds.y1 == 0);
                   assert(srcBounds.x1 == dstBounds.x1);
                   assert(srcBounds.x2 == dstBounds.x2);
                   assert(srcBounds.y1 == dstBounds.y1);
                   assert(srcBounds.y2 == dstBounds.y2);*/
            }
        } // end for
    } //end for

    if (_publicInterface->supportsRenderScaleMaybe() == eSupportsNo) {
        assert(firstLayerToRender.renderMappedImage->getMipmapLevel() == 0);
        assert(renderMappedMipmapLevel == 0);
    }
#endif // !NDEBUG

    RenderingFunctorRetEnum handlerRet = renderHandler(tls,
                                                       mipmapLevel,
                                                       renderFullScaleThenDownscale,
                                                       isSequentialRender,
                                                       isRenderResponseToUserInteraction,
                                                       renderMappedRectToRender,
                                                       downscaledRectToRender,
                                                       byPassCache,
                                                       outputClipPrefDepth,
                                                       outputClipPrefsComps,
                                                       processChannels,
                                                       preferredInput,
                                                       maskImage,
                                                       *layers);
    if (handlerRet == eRenderingFunctorRetOK) {
        return eRenderingFunctorRetOK;
    } else {
        return handlerRet;
    }
} // EffectInstance::tiledRenderingFunctor

std::bitset<4>
EffectInstance::processChannelsForPlane(const ProcessChannelsPerPlaneMap& perPlane,
                                        const ImageLayerDesc& plane,
                                        const std::bitset<4>& defaultChannels)
{
    ProcessChannelsPerPlaneMap::const_iterator found = perPlane.find(plane);

    return found == perPlane.end() ? defaultChannels : found->second;
}

// A plug-in renders every plane through its Color output clip, so channel i of what it rendered
// is channel i of the plane. Image::convertToFormat's default fills a one-channel destination
// from the source's alpha, which is only right when that destination is Color's alpha.
static int
channelForAlphaForPlane(const ImageLayerDesc& plane)
{
    return plane.isColorLayer() ? -1 : 0;
}

// A one-channel plane's bits name its channel as bit 3. When the plug-in rendered that plane into
// a wider temporary image, the channel is wherever channelForAlphaForPlane() reads it back from.
static std::bitset<4>
processChannelsForImage(const ImageLayerDesc& plane,
                        const Image& image,
                        const std::bitset<4>& planeChannels)
{
    if ((plane.getNumComponents() != 1) || (image.getComponentsCount() == 1)) {
        return planeChannels;
    }
    std::bitset<4> channels;
    channels[channelForAlphaForPlane(plane) == 0 ? 0 : 3] = planeChannels[3];

    return channels;
}

// The preferred input's image of the given output plane: same layer ID, or any Color plane
// for a Color plane. Falls back to the first image so an input without that plane still
// feeds the mask/mix pass.
static ImagePtr
findInputImageForPlane(const EffectInstance::InputImagesMap& inputImages,
                       int inputNb,
                       const ImageLayerDesc& plane)
{
    EffectInstance::InputImagesMap::const_iterator found = inputImages.find(inputNb);
    if ((found == inputImages.end()) || found->second.empty()) {
        return ImagePtr();
    }
    for (ImageList::const_iterator it = found->second.begin(); it != found->second.end(); ++it) {
        const ImageLayerDesc& comps = (*it)->getComponents();
        const bool equivalent = plane.isColorLayer() ? comps.isColorLayer() : comps.getLayerID() == plane.getLayerID();
        if (equivalent) {
            return *it;
        }
    }

    return found->second.front();
}

// Input images reach this render in the depth their own node rendered them at, and only a fetch that maps to
// the clip preferences converts them. The unprocessed-channel copy, the mask/mix and the mipmap upscale read the
// source in the depth of the image they write, so a source of another depth is converted over rect first.
static ImagePtr
inputImageInDepth(const ImagePtr& input,
                  ImageBitDepthEnum depth,
                  const RectI& rect)
{
    if (!input || (input->getBitDepth() == depth) || (input->getStorageMode() != eStorageModeRAM)) {
        return input;
    }
    RectI window = rect.intersect(input->getBounds());
    if (window.isNull()) {
        window = input->getBounds();
    }
    ImagePtr converted = std::make_shared<Image>(input->getComponents(),
                                                 input->getRoD(),
                                                 window,
                                                 input->getMipmapLevel(),
                                                 input->getPixelAspectRatio(),
                                                 depth,
                                                 input->getFieldingOrder(),
                                                 false);
    input->convertToFormat(window, -1, false, converted.get());

    return converted;
}

// Reads what a plug-in rendered into an OpenGL texture back into the RAM layer image. The context that holds
// the texture must be current. glReadPixels() writes RGBA float, so a layer of another depth goes through a
// float temporary, the same way the CPU path converts its temporary image.
static void
readBackOpenGLRender(const Image& texture,
                     const ImageLayerDesc& plane,
                     const RectI& roi,
                     const OSGLContextPtr& glContext,
                     Image* layerImage)
{
    assert(texture.getStorageMode() == eStorageModeGLTex && layerImage->getStorageMode() != eStorageModeGLTex);
    if ((layerImage->getComponents() == texture.getComponents()) && (layerImage->getBitDepth() == eImageBitDepthFloat)) {
        layerImage->pasteFrom(texture, roi, false, glContext);

        return;
    }
    ImagePtr readBack = std::make_shared<Image>(texture.getComponents(), texture.getRoD(), roi, texture.getMipmapLevel(), texture.getPixelAspectRatio(), eImageBitDepthFloat, texture.getFieldingOrder(), false);
    readBack->pasteFrom(texture, roi, false, glContext);
    readBack->convertToFormat(roi, channelForAlphaForPlane(plane), false, layerImage);
}

EffectInstance::RenderingFunctorRetEnum
EffectInstance::Implementation::renderHandler(const EffectTLSDataPtr& tls,
                                              const unsigned int mipmapLevel,
                                              const bool renderFullScaleThenDownscale,
                                              const bool isSequentialRender,
                                              const bool isRenderResponseToUserInteraction,
                                              const RectI& renderMappedRectToRender,
                                              const RectI& downscaledRectToRender,
                                              const bool byPassCache,
                                              const ImageBitDepthEnum outputClipPrefDepth,
                                              const ImageLayerDesc& outputClipPrefsComps,
                                              const std::bitset<4>& processChannels,
                                              const int preferredInput,
                                              const ImagePtr& maskImage,
                                              ImageLayersToRender& layers)
{
    TimeLapsePtr timeRecorder;
    const ParallelRenderArgsPtr frameArgs = _publicInterface->getFrameArgs();

    if (frameArgs->stats) {
        timeRecorder = std::make_shared<TimeLapse>();
    }

    const EffectInstance::LayerToRender& firstLayer = layers.layers.begin()->second;
    const double time = tls->currentRenderArgs.time;
    const ViewIdx view = tls->currentRenderArgs.view;

    // at this point, it may be unnecessary to call render because it was done a long time ago => check the bitmap here!
# ifndef NDEBUG
    RectI renderBounds = firstLayer.renderMappedImage->getBounds();
    assert(renderBounds.x1 <= renderMappedRectToRender.x1 && renderMappedRectToRender.x2 <= renderBounds.x2 &&
           renderBounds.y1 <= renderMappedRectToRender.y1 && renderMappedRectToRender.y2 <= renderBounds.y2);
# endif

    RenderActionArgs actionArgs;
    actionArgs.byPassCache = byPassCache;
    actionArgs.processChannels = processChannels;
    actionArgs.mappedScale = RenderScale::fromMipmapLevel(firstLayer.renderMappedImage->getMipmapLevel());
    assert(isSupportedRenderScale(_publicInterface->supportsRenderScaleMaybe(), actionArgs.mappedScale));
    actionArgs.originalScale = RenderScale::fromMipmapLevel(mipmapLevel);
    actionArgs.draftMode = frameArgs->draftMode;
    actionArgs.useOpenGL = layers.useOpenGL;

    std::list<std::pair<ImageLayerDesc, ImagePtr>> tmpLayers;
    bool multiPlanar = _publicInterface->isMultiPlanar();

    actionArgs.roi = renderMappedRectToRender;


    // Setup the context when rendering using OpenGL
    OSGLContextPtr glContext;
    std::unique_ptr<OSGLContextAttacher> glContextAttacher;
    if (layers.useOpenGL) {
        // Setup the viewport and the framebuffer
        glContext = getRenderGLContext();
        AbortableRenderInfoPtr abortInfo = frameArgs->abortInfo.lock();
        assert(abortInfo);
        assert(glContext);

        // Ensure the context is current
        // scoped_ptr
        glContextAttacher.reset( new OSGLContextAttacher(glContext, abortInfo
#ifdef DEBUG
                                                         , frameArgs->time
#endif
                                                         ) );
        glContextAttacher->attach();


        GLuint fboID = glContext->getFBOId();
        glBindFramebuffer(GL_FRAMEBUFFER, fboID);
        glCheckError();
    }

    if (tls->currentRenderArgs.isIdentity) {
        std::list<ImageLayerDesc> comps;

        for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layers.layers.begin(); it != layers.layers.end(); ++it) {
            // If color layer, request the preferred comp of the identity input
            if (tls->currentRenderArgs.identityInput && it->second.renderMappedImage->getComponents().isColorLayer()) {
                ImageLayerDesc prefInputComps, prefInputCompsPaired;
                // Under the context the identity input is pulled under below, so its layers are
                // the ones it renders.
                ActionContextScope acting(tls->currentRenderArgs.identityContextSet, tls->currentRenderArgs.identityContext);
                getLayersFromMetadata(*tls->currentRenderArgs.identityInput->getRenderMetadata(tls->currentRenderArgs.identityTime, tls->currentRenderArgs.identityView), -1, &prefInputComps, &prefInputCompsPaired);
                comps.push_back(prefInputComps);
            } else {
                comps.push_back( it->second.renderMappedImage->getComponents() );
            }
        }
        assert( !comps.empty() );
        std::map<ImageLayerDesc, ImagePtr> identityLayers;
        // scoped_ptr
        std::unique_ptr<EffectInstance::RenderRoIArgs> renderArgs(new EffectInstance::RenderRoIArgs(tls->currentRenderArgs.identityTime,
                                                                                                    actionArgs.originalScale,
                                                                                                    mipmapLevel,
                                                                                                    tls->currentRenderArgs.identityView,
                                                                                                    false,
                                                                                                    downscaledRectToRender,
                                                                                                    RectD(),
                                                                                                    comps,
                                                                                                    outputClipPrefDepth,
                                                                                                    false,
                                                                                                    _publicInterface,
                                                                                                    eStorageModeRAM,
                                                                                                    time));
        if (!tls->currentRenderArgs.identityInput) {
            for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layers.layers.begin(); it != layers.layers.end(); ++it) {
                it->second.renderMappedImage->fillZero(renderMappedRectToRender);

                if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
                    frameArgs->stats->addRenderInfosForNode(_publicInterface->getNode(), NodePtr(), it->first.getUserFacingLabel(), renderMappedRectToRender, timeRecorder->getTimeSinceCreation());
                }
            }

            return eRenderingFunctorRetOK;
        } else {
            EffectInstance::RenderRoIRetCode renderOk;
            {
                // The identity input is pulled under the context the walk to it composed, as a
                // node on the way may set context variables over its input.
                std::unique_ptr<InputContextScope> identityScope;
                if (tls->currentRenderArgs.identityContextSet) {
                    identityScope.reset(new InputContextScope(_publicInterface, tls->currentRenderArgs.identityContext));
                }
                // renderRoI() finds store images needing a conversion by key, whatever input number they are filed under.
                renderOk = EffectInstance::renderInputOrTakeFromStore(tls->currentRenderArgs.identityInput, -1, renderArgs.get(), &identityLayers, _publicInterface);
            }
            if (renderOk == eRenderRoIRetCodeAborted) {
                return eRenderingFunctorRetAborted;
            } else if (renderOk == eRenderRoIRetCodeFailed) {
                return eRenderingFunctorRetFailed;
            } else if (identityLayers.empty()) {
                for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layers.layers.begin(); it != layers.layers.end(); ++it) {
                    it->second.renderMappedImage->fillZero(renderMappedRectToRender);

                    if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
                        frameArgs->stats->addRenderInfosForNode(_publicInterface->getNode(), tls->currentRenderArgs.identityInput->getNode(), it->first.getUserFacingLabel(), renderMappedRectToRender, timeRecorder->getTimeSinceCreation());
                    }
                }

                return eRenderingFunctorRetOK;
            } else {
                assert(identityLayers.size() == layers.layers.size());

                std::map<ImageLayerDesc, ImagePtr>::iterator idIt = identityLayers.begin();
                for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = layers.layers.begin(); it != layers.layers.end(); ++it, ++idIt) {
                    if ( renderFullScaleThenDownscale && ( idIt->second->getMipmapLevel() > it->second.fullscaleImage->getMipmapLevel() ) ) {
                        // We cannot be rendering using OpenGL in this case
                        assert(!layers.useOpenGL);

                        if ( !idIt->second->getBounds().contains(renderMappedRectToRender) ) {
                            ///Fill the RoI with 0's as the identity input image might have bounds contained into the RoI
                            it->second.fullscaleImage->fillZero(renderMappedRectToRender);
                        }

                        ///Convert format first if needed
                        ImagePtr sourceImage;
                        if ( ( it->second.fullscaleImage->getComponents() != idIt->second->getComponents() ) || ( it->second.fullscaleImage->getBitDepth() != idIt->second->getBitDepth() ) ) {
                            sourceImage = std::make_shared<Image>(it->second.fullscaleImage->getComponents(),
                                                                  idIt->second->getRoD(),
                                                                  idIt->second->getBounds(),
                                                                  idIt->second->getMipmapLevel(),
                                                                  idIt->second->getPixelAspectRatio(),
                                                                  it->second.fullscaleImage->getBitDepth(),
                                                                  idIt->second->getFieldingOrder(),
                                                                  false);

                            idIt->second->convertToFormat(idIt->second->getBounds(), 3, false, sourceImage.get());
                        } else {
                            sourceImage = idIt->second;
                        }

                        ///then upscale
                        const RectD & rod = sourceImage->getRoD();
                        const RectI bounds = rod.toPixelEnclosing(it->second.renderMappedImage->getMipmapLevel(), it->second.renderMappedImage->getPixelAspectRatio());
                        ImagePtr inputLayer = std::make_shared<Image>(it->first,
                                                                      rod,
                                                                      bounds,
                                                                      it->second.renderMappedImage->getMipmapLevel(),
                                                                      it->second.renderMappedImage->getPixelAspectRatio(),
                                                                      it->second.renderMappedImage->getBitDepth(),
                                                                      it->second.renderMappedImage->getFieldingOrder(),
                                                                      false);
                        sourceImage->upscaleMipmap(sourceImage->getBounds(), sourceImage->getMipmapLevel(), inputLayer->getMipmapLevel(), inputLayer.get());
                        it->second.fullscaleImage->pasteFrom(*inputLayer, renderMappedRectToRender, false);
                    } else {
                        if ( !idIt->second->getBounds().contains(downscaledRectToRender) ) {
                            ///Fill the RoI with 0's as the identity input image might have bounds contained into the RoI
                            it->second.downscaleImage->fillZero(downscaledRectToRender);
                        }

                        ///Convert format if needed or copy
                        if ((it->second.downscaleImage->getComponents() != idIt->second->getComponents()) || (it->second.downscaleImage->getBitDepth() != idIt->second->getBitDepth())) {
                            const RectI convertWindow = idIt->second->getBounds().intersect(downscaledRectToRender);
                            idIt->second->convertToFormat(convertWindow, 3, false, it->second.downscaleImage.get());
                        } else {
                            it->second.downscaleImage->pasteFrom(*(idIt->second), downscaledRectToRender, false);
                        }
                    }

                    if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
                        frameArgs->stats->addRenderInfosForNode(_publicInterface->getNode(), tls->currentRenderArgs.identityInput->getNode(), it->first.getUserFacingLabel(), renderMappedRectToRender, timeRecorder->getTimeSinceCreation());
                    }
                }

                return eRenderingFunctorRetOK;
            } // if (renderOk == eRenderRoIRetCodeAborted) {
        }  //  if (!identityInput) {
    } // if (identity) {

    tls->currentRenderArgs.outputLayers = layers.layers;
    for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator it = tls->currentRenderArgs.outputLayers.begin(); it != tls->currentRenderArgs.outputLayers.end(); ++it) {
        /*
         * When using the cache, allocate a local temporary buffer onto which the plug-in will render, and then safely
         * copy this buffer to the shared (among threads) image.
         * This is also needed if the plug-in does not support the number of components of the renderMappedImage
         */
        ImageLayerDesc prefComp;
        if (multiPlanar) {
            prefComp = _publicInterface->getNode()->findClosestSupportedComponents( -1, it->second.renderMappedImage->getComponents() );
        } else {
            prefComp = outputClipPrefsComps;
        }

        const bool mappedMatchesOutput = (prefComp == it->second.renderMappedImage->getComponents()) && (outputClipPrefDepth == it->second.renderMappedImage->getBitDepth());
        // Rendering straight into renderMappedImage is safe: renderRoI() hands the render a private image, unpublished
        // or a copy beside the cache entry, that no other thread reaches until it is published once the render
        // succeeded, so what a failed, aborted or throwing kernel left there is never read. Host-tiled renders keep
        // the temporary because tiles writing into one image would serialise on its write lock.
        const bool rendersIntoMappedImage = mappedMatchesOutput && !layers.useOpenGL && (it->second.renderMappedImage->getStorageMode() == eStorageModeRAM) && (layers.rectsToRender.size() == 1) && _publicInterface->rendersOnlyInsideRenderWindow();

        if (layers.useOpenGL) {
            // Only the plug-in's output is a texture. It covers the render window and is read back into
            // renderMappedImage right after the render action, so the host wrappers below run on RAM.
            ImageParamsPtr textureParams = Image::makeParams(it->second.renderMappedImage->getRoD(),
                                                             actionArgs.roi,
                                                             it->second.renderMappedImage->getPixelAspectRatio(),
                                                             it->second.renderMappedImage->getMipmapLevel(),
                                                             false /*isRoDProjectFormat*/,
                                                             prefComp,
                                                             eImageBitDepthFloat,
                                                             it->second.renderMappedImage->getFieldingOrder(),
                                                             eStorageModeGLTex,
                                                             GL_TEXTURE_2D);
            it->second.tmpImage = std::make_shared<Image>(it->second.renderMappedImage->getKey(), textureParams);
        } else if ((it->second.renderMappedImage->usesBitMap() || !mappedMatchesOutput) && !rendersIntoMappedImage && !_publicInterface->isPaintingOverItselfEnabled()) {
            it->second.tmpImage = std::make_shared<Image>(prefComp,
                                                          it->second.renderMappedImage->getRoD(),
                                                          actionArgs.roi,
                                                          it->second.renderMappedImage->getMipmapLevel(),
                                                          it->second.renderMappedImage->getPixelAspectRatio(),
                                                          outputClipPrefDepth,
                                                          it->second.renderMappedImage->getFieldingOrder(),
                                                          false); //< no bitmap
        } else {
            it->second.tmpImage = it->second.renderMappedImage;
        }
        tmpLayers.push_back(std::make_pair(it->second.renderMappedImage->getComponents(), it->second.tmpImage));
    }

    /// Render in the temporary image


    actionArgs.time = time;
    actionArgs.view = view;
    actionArgs.isSequentialRender = isSequentialRender;
    actionArgs.isRenderResponseToUserInteraction = isRenderResponseToUserInteraction;
    actionArgs.inputImages = tls->currentRenderArgs.inputImages;

    std::list<std::list<std::pair<ImageLayerDesc, ImagePtr>>> layersLists;
    if (!multiPlanar) {
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::iterator it = tmpLayers.begin(); it != tmpLayers.end(); ++it) {
            std::list<std::pair<ImageLayerDesc, ImagePtr>> tmp;
            tmp.push_back(*it);
            layersLists.push_back(tmp);
        }
    } else {
        layersLists.push_back(tmpLayers);
    }

    bool renderAborted = false;
    std::map<ImageLayerDesc, EffectInstance::LayerToRender> outputLayers;
    for (std::list<std::list<std::pair<ImageLayerDesc, ImagePtr>>>::iterator it = layersLists.begin(); it != layersLists.end(); ++it) {
        if (!multiPlanar) {
            assert( !it->empty() );
            tls->currentRenderArgs.outputLayerBeingRendered = it->front().first;
            actionArgs.processChannels = EffectInstance::processChannelsForPlane(layers.processChannelsPerPlane, it->front().first, processChannels);
        }
        actionArgs.outputLayers = *it;

        int textureTarget = 0;
        if (layers.useOpenGL) {
            actionArgs.glContextData = layers.glContextData;

            // Effects that render multiple layers at once are NOT supported by the OpenGL render suite
            // We only bind to the framebuffer color attachment 0 the "main" output image layer
            assert(actionArgs.outputLayers.size() == 1);

            const ImagePtr& mainImageLayer = actionArgs.outputLayers.front().second;
            assert(mainImageLayer->getStorageMode() == eStorageModeGLTex && mainImageLayer->getBounds() == actionArgs.roi);
            textureTarget = mainImageLayer->getGLTextureTarget();
            glEnable(textureTarget);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(textureTarget, mainImageLayer->getGLTextureID());
            glCheckError();
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textureTarget, mainImageLayer->getGLTextureID(), 0 /*LoD*/);
            glCheckError();
            glCheckFramebufferError();

            // setup the output viewport
            RectI imageBounds = mainImageLayer->getBounds();
            glViewport( actionArgs.roi.x1 - imageBounds.x1, actionArgs.roi.y1 - imageBounds.y1, actionArgs.roi.width(), actionArgs.roi.height() );

            glMatrixMode(GL_PROJECTION);
            glLoadIdentity();
            glOrtho(actionArgs.roi.x1, actionArgs.roi.x2, actionArgs.roi.y1, actionArgs.roi.y2, -1, 1);
            glMatrixMode(GL_MODELVIEW);
            glLoadIdentity();


            glCheckError();

            // Enable scissor to make the plug-in doesn't render outside of the viewport...
            glEnable(GL_SCISSOR_TEST);
            glScissor( actionArgs.roi.x1 - imageBounds.x1, actionArgs.roi.y1 - imageBounds.y1, actionArgs.roi.width(), actionArgs.roi.height() );

            if (_publicInterface->getNode()->isGLFinishRequiredBeforeRender()) {
                // Ensure that previous asynchronous operations are done (e.g: glTexImage2D) some plug-ins seem to require it (Hitfilm Ignite plugin-s)
                glFinish();
            }
        }

        StatusEnum st = _publicInterface->render_public(actionArgs);

        if (layers.useOpenGL) {
            glDisable(GL_SCISSOR_TEST);
            glCheckError();
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(textureTarget, 0);
            glCheckError();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glCheckError();
        }

        renderAborted = _publicInterface->aborted();

        /*
         * Since new layers can have been allocated on the fly by allocateImageLayerAndSetInThreadLocalStorage(), refresh
         * the layers map from the thread-local storage once the render action is finished
         */
        if (it == layersLists.begin()) {
            outputLayers = tls->currentRenderArgs.outputLayers;
            assert(!outputLayers.empty());
        }

        if ((st != eStatusOK) || renderAborted) {
            switch (st) {
            case eStatusFailed:

                return eRenderingFunctorRetFailed;
            case eStatusOutOfMemory:

                return eRenderingFunctorRetOutOfGPUMemory;
            case eStatusOK:
            default:

                return eRenderingFunctorRetAborted;
            }
        } // if (st != eStatusOK || renderAborted) {

        if (layers.useOpenGL) {
            for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::iterator itLayer = outputLayers.begin(); itLayer != outputLayers.end(); ++itLayer) {
                if (!itLayer->second.tmpImage || (itLayer->second.tmpImage->getStorageMode() != eStorageModeGLTex)) {
                    continue;
                }
                bool renderedNow = false;
                for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator itRendered = it->begin(); itRendered != it->end(); ++itRendered) {
                    if (itRendered->second == itLayer->second.tmpImage) {
                        renderedNow = true;
                        break;
                    }
                }
                if (!renderedNow) {
                    continue;
                }
                readBackOpenGLRender(*itLayer->second.tmpImage, itLayer->first, actionArgs.roi, glContext, itLayer->second.renderMappedImage.get());
                itLayer->second.tmpImage = itLayer->second.renderMappedImage;
            }
        }
    } // for (std::list<std::list<std::pair<ImageLayerDesc,ImagePtr> > >::iterator it = layersLists.begin(); it != layersLists.end(); ++it)

    assert(!renderAborted);

    bool useMaskMix = _publicInterface->isHostMaskingEnabled() || _publicInterface->isHostMixingEnabled();
    double mix = useMaskMix ? _publicInterface->getNode()->getHostMixingValue(time, view) : 1.;
    bool doMask = useMaskMix ? _publicInterface->getNode()->isMaskEnabled(_publicInterface->getHostMaskInputNb()) : false;
    const bool rendersUnprocessed = _publicInterface->rendersUnprocessedChannels();

    for (std::map<ImageLayerDesc, EffectInstance::LayerToRender>::const_iterator it = outputLayers.begin(); it != outputLayers.end(); ++it) {
        // Per the no-shuffle invariant (see EffectInstance::resolveInputPlaneForRender), the channels
        // of plane L the node does not process come from the preferred input's plane L, with
        // L's own bits: one bitset and one source image for every plane would shuffle planes.
        const ImagePtr originalInputImage = findInputImageForPlane(tls->currentRenderArgs.inputImages, preferredInput, it->first);
        const std::bitset<4> planeProcessChannels = EffectInstance::processChannelsForPlane(layers.processChannelsPerPlane, it->first, processChannels);

        // The other half of the host-owned "(Un)premult by": the plug-in was handed a source
        // divided by unPremultDivisorImage, so multiply what it rendered back by the same
        // channel of the same image. Before copyUnProcessedChannels(), which brings back the
        // channels the plug-in did not write from the undivided input, and before
        // applyMaskMix(), which mixes against that same undivided input.
        ImagePtr unPremultDivisorImage;
        ImageLayerDesc unPremultDivisorLayer;
        int unPremultDivisorChannel = -1;
        const bool reUnPremult = !rendersUnprocessed && !layers.useOpenGL && _publicInterface->getThreadLocalUnPremultDivisor(&unPremultDivisorImage, &unPremultDivisorLayer, &unPremultDivisorChannel);
        const int unPremultSkipChannel = reUnPremult ? Node::getUnPremultSkipChannel(it->first, unPremultDivisorLayer, unPremultDivisorChannel) : -1;

        if (it->second.isAllocatedOnTheFly) {
            /// Layer allocated on the fly only have a temp image if using the cache and it is defined over the render window only
            if (it->second.tmpImage != it->second.renderMappedImage) {
                // We cannot be rendering using OpenGL in this case
                assert(!layers.useOpenGL);

                assert(it->second.tmpImage->getBounds() == actionArgs.roi);

                if ( ( it->second.renderMappedImage->getComponents() != it->second.tmpImage->getComponents() ) ||
                     ( it->second.renderMappedImage->getBitDepth() != it->second.tmpImage->getBitDepth() ) ) {
                    it->second.tmpImage->convertToFormat(it->second.tmpImage->getBounds(), channelForAlphaForPlane(it->first), false, it->second.renderMappedImage.get());
                } else {
                    it->second.renderMappedImage->pasteFrom(*(it->second.tmpImage), it->second.tmpImage->getBounds(), false);
                }
                if (layers.onTheFlyPlanes) {
                    std::lock_guard<std::mutex> l(layers.onTheFlyPlanes->lock);
                    std::map<ImageLayerDesc, EffectInstance::OnTheFlyPlane>::iterator plane = layers.onTheFlyPlanes->planes.find(it->first);
                    if ((plane != layers.onTheFlyPlanes->planes.end()) && (plane->second.image == it->second.renderMappedImage)) {
                        plane->second.renderedRects.push_back(it->second.tmpImage->getBounds());
                    }
                }
            }
        } else {
            if (renderFullScaleThenDownscale) {
                // We cannot be rendering using OpenGL in this case
                assert(!layers.useOpenGL);

                ///copy the rectangle rendered in the full scale image to the downscaled output
                assert(mipmapLevel != 0);

                assert(it->second.fullscaleImage != it->second.downscaleImage && it->second.renderMappedImage == it->second.fullscaleImage);

                const ImagePtr originalInTmpDepth = (originalInputImage && (originalInputImage->getMipmapLevel() != 0))
                    ? inputImageInDepth(originalInputImage, it->second.tmpImage->getBitDepth(), originalInputImage->getBounds())
                    : inputImageInDepth(originalInputImage, it->second.tmpImage->getBitDepth(), renderMappedRectToRender);
                ImagePtr mappedOriginalInputImage = originalInTmpDepth;
                const std::bitset<4> tmpProcessChannels = processChannelsForImage(it->first, *it->second.tmpImage, planeProcessChannels);

                if ( originalInputImage && (originalInputImage->getMipmapLevel() != 0) ) {
                    bool mustCopyUnprocessedChannels = !rendersUnprocessed && it->second.tmpImage->canCallCopyUnProcessedChannels(tmpProcessChannels);
                    if (mustCopyUnprocessedChannels || useMaskMix) {
                        ///there is some processing to be done by copyUnProcessedChannels or applyMaskMix
                        ///but originalInputImage is not in the correct mipmapLevel, upscale it
                        assert(originalInputImage->getMipmapLevel() > it->second.tmpImage->getMipmapLevel() &&
                               originalInputImage->getMipmapLevel() == mipmapLevel);
                        ImagePtr tmp = std::make_shared<Image>(it->second.tmpImage->getComponents(),
                                                               it->second.tmpImage->getRoD(),
                                                               renderMappedRectToRender,
                                                               0,
                                                               it->second.tmpImage->getPixelAspectRatio(),
                                                               it->second.tmpImage->getBitDepth(),
                                                               it->second.tmpImage->getFieldingOrder(),
                                                               false);
                        originalInTmpDepth->upscaleMipmap(downscaledRectToRender, originalInTmpDepth->getMipmapLevel(), 0, tmp.get());
                        mappedOriginalInputImage = tmp;
                    }
                }

                if (reUnPremult) {
                    it->second.tmpImage->premultiplyByChannel(renderMappedRectToRender, unPremultDivisorImage.get(), unPremultDivisorChannel, tmpProcessChannels, unPremultSkipChannel);
                }

                if (mappedOriginalInputImage) {
                    // Mix first: it blends every channel in float and would round a channel copied back from the source.
                    if (useMaskMix) {
                        it->second.tmpImage->applyMaskMix(renderMappedRectToRender, maskImage.get(), mappedOriginalInputImage.get(), doMask, false, mix);
                    }
                    if (!rendersUnprocessed) {
                        it->second.tmpImage->copyUnProcessedChannels(renderMappedRectToRender, tmpProcessChannels, mappedOriginalInputImage);
                    }
                }
                if ( ( it->second.fullscaleImage->getComponents() != it->second.tmpImage->getComponents() ) ||
                     ( it->second.fullscaleImage->getBitDepth() != it->second.tmpImage->getBitDepth() ) ) {
                    /*
                     * BitDepth/Components conversion required as well as downscaling, do conversion to a tmp buffer
                     */
#ifdef BOOST_NO_CXX11_VARIADIC_TEMPLATES
                    ImagePtr tmp(new Image(it->second.fullscaleImage->getComponents(),
                                           it->second.tmpImage->getRoD(),
                                           renderMappedRectToRender,
                                           mipmapLevel,
                                           it->second.tmpImage->getPixelAspectRatio(),
                                           it->second.fullscaleImage->getBitDepth(),
                                           it->second.fullscaleImage->getFieldingOrder(),
                                           false));
#else
                    ImagePtr tmp = std::make_shared<Image>(it->second.fullscaleImage->getComponents(),
                                                           it->second.tmpImage->getRoD(),
                                                           renderMappedRectToRender,
                                                           mipmapLevel,
                                                           it->second.tmpImage->getPixelAspectRatio(),
                                                           it->second.fullscaleImage->getBitDepth(),
                                                           it->second.fullscaleImage->getFieldingOrder(),
                                                           false);
#endif

                    it->second.tmpImage->convertToFormat(renderMappedRectToRender, channelForAlphaForPlane(it->first), false, tmp.get());
                    tmp->downscaleMipmap( it->second.tmpImage->getRoD(),
                                          renderMappedRectToRender, 0, mipmapLevel, false, it->second.downscaleImage.get() );
                    it->second.fullscaleImage->pasteFrom(*tmp, renderMappedRectToRender, false);
                } else {
                    /*
                     *  Downscaling required only
                     */
                    it->second.tmpImage->downscaleMipmap( it->second.tmpImage->getRoD(),
                                                          actionArgs.roi, 0, mipmapLevel, false, it->second.downscaleImage.get() );
                    if (it->second.tmpImage != it->second.fullscaleImage) {
                        it->second.fullscaleImage->pasteFrom(*(it->second.tmpImage), renderMappedRectToRender, false);
                    }
                }


            } else { // if (renderFullScaleThenDownscale) {
                ///Copy the rectangle rendered in the downscaled image
                if (it->second.tmpImage != it->second.downscaleImage) {
                    // We cannot be rendering using OpenGL in this case
                    assert(!layers.useOpenGL);

                    if ( ( it->second.downscaleImage->getComponents() != it->second.tmpImage->getComponents() ) ||
                         ( it->second.downscaleImage->getBitDepth() != it->second.tmpImage->getBitDepth() ) ) {
                        /*
                         * BitDepth/Components conversion required
                         */

                        it->second.tmpImage->convertToFormat(it->second.tmpImage->getBounds(), channelForAlphaForPlane(it->first), false, it->second.downscaleImage.get());
                    } else {
                        /*
                         * No conversion required, copy to output
                         */

                        it->second.downscaleImage->pasteFrom(*(it->second.tmpImage), it->second.downscaleImage->getBounds(), false);
                    }
                }

                if (reUnPremult) {
                    it->second.downscaleImage->premultiplyByChannel(actionArgs.roi, unPremultDivisorImage.get(), unPremultDivisorChannel, planeProcessChannels, unPremultSkipChannel);
                }

                const bool readsOriginal = useMaskMix || (!rendersUnprocessed && it->second.downscaleImage->canCallCopyUnProcessedChannels(planeProcessChannels));
                const ImagePtr originalInOutputDepth = readsOriginal ? inputImageInDepth(originalInputImage, it->second.downscaleImage->getBitDepth(), actionArgs.roi) : originalInputImage;
                // Mix first: it blends every channel in float and would round a channel copied back from the source.
                if (useMaskMix) {
                    it->second.downscaleImage->applyMaskMix(actionArgs.roi, maskImage.get(), originalInOutputDepth.get(), doMask, false, mix);
                }
                if (!rendersUnprocessed) {
                    it->second.downscaleImage->copyUnProcessedChannels(actionArgs.roi, planeProcessChannels, originalInOutputDepth);
                }
            } // if (renderFullScaleThenDownscale) {
        } // if (it->second.isAllocatedOnTheFly) {

        if ( frameArgs->stats && frameArgs->stats->isInDepthProfilingEnabled() ) {
            frameArgs->stats->addRenderInfosForNode(_publicInterface->getNode(), NodePtr(), it->first.getUserFacingLabel(), renderMappedRectToRender, timeRecorder->getTimeSinceCreation());
        }
    } // for (std::map<ImageLayerDesc,LayerToRender>::const_iterator it = outputLayers.begin(); it != outputLayers.end(); ++it) {

    return eRenderingFunctorRetOK;
} // tiledRenderingFunctor

ImagePtr
EffectInstance::allocateImageLayerAndSetInThreadLocalStorage(const ImageLayerDesc& layer)
{
    /*
     * The idea here is that we may have asked the plug-in to render say motion.forward, but it can only render both fotward
     * and backward at a time.
     * So it needs to allocate motion.backward and store it in the cache for efficiency.
     * Note that when calling this, the plug-in is already in the render action, hence in case of Host frame threading,
     * this function will be called as many times as there were thread used by the host frame threading.
     * For all other layers, there was a local temporary image, shared among all threads for the calls to render.
     * Since we may be in a thread of the host frame threading, only allocate a temporary image of the size of the rectangle
     * to render and mark that we're a layer allocated on the fly so that the tiledRenderingFunctor can know this is a layer
     * to handle specifically.
     */
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls || !tls->currentRenderArgs.validArgs) {
        return ImagePtr();
    }

    assert(!tls->currentRenderArgs.outputLayers.empty());

    const EffectInstance::LayerToRender& firstLayer = tls->currentRenderArgs.outputLayers.begin()->second;
    const OnTheFlyCachedPlanesPtr& onTheFlyPlanes = tls->currentRenderArgs.onTheFlyPlanes;
    bool useCache = onTheFlyPlanes && (firstLayer.fullscaleImage->usesBitMap() || firstLayer.downscaleImage->usesBitMap());
    if ( getNode()->getPluginID().rfind("uk.co.thefoundry.furnace", 0) != std::string::npos ) {
        // Furnace plug-ins are bugged and do not render properly both layers, just wipe the image.
        useCache = false;
    }
    const ImagePtr& img = firstLayer.fullscaleImage->usesBitMap() ? firstLayer.fullscaleImage : firstLayer.downscaleImage;
    EffectInstance::LayerToRender p;
    p.isAllocatedOnTheFly = true;
    if (useCache) {
        // Made unpublished, like the requested planes, so that no other render reads it before this one has succeeded
        // and an abort leaves nothing in the cache. Its bounds are those of the requested plane being rendered, which
        // span every tile of this render.
        std::lock_guard<std::mutex> l(onTheFlyPlanes->lock);
        OnTheFlyPlane& plane = onTheFlyPlanes->planes[layer];
        if (!plane.image) {
            ImagePtr unused;
            if (!allocateImageLayer(img->getKey(),
                                    tls->currentRenderArgs.rod,
                                    img->getBounds(),
                                    img->getBounds(),
                                    false /*isProjectFormat*/,
                                    layer,
                                    img->getBitDepth(),
                                    img->getFieldingOrder(),
                                    img->getPixelAspectRatio(),
                                    img->getMipmapLevel(),
                                    false,
                                    img->getParams()->getStorageInfo().mode,
                                    true /*createInCache*/,
                                    &unused,
                                    &plane.image,
                                    true /*unpublished*/)) {
                onTheFlyPlanes->planes.erase(layer);

                return ImagePtr();
            }
        }
        p.fullscaleImage = plane.image;
        p.downscaleImage = plane.image;
        p.renderMappedImage = plane.image;
        // The plug-in writes its render window here, and the render pastes it into the private image once the action
        // has returned.
        p.tmpImage = std::make_shared<Image>(plane.image->getComponents(),
                                             plane.image->getRoD(),
                                             tls->currentRenderArgs.renderWindowPixel,
                                             plane.image->getMipmapLevel(),
                                             plane.image->getPixelAspectRatio(),
                                             plane.image->getBitDepth(),
                                             plane.image->getFieldingOrder(),
                                             false /*useBitmap*/,
                                             img->getParams()->getStorageInfo().mode);
    } else {
        if (!allocateImageLayer(img->getKey(),
                                tls->currentRenderArgs.rod,
                                tls->currentRenderArgs.renderWindowPixel,
                                tls->currentRenderArgs.renderWindowPixel,
                                false /*isProjectFormat*/,
                                layer,
                                img->getBitDepth(),
                                img->getFieldingOrder(),
                                img->getPixelAspectRatio(),
                                img->getMipmapLevel(),
                                false,
                                img->getParams()->getStorageInfo().mode,
                                false /*createInCache*/,
                                &p.fullscaleImage,
                                &p.downscaleImage)) {
            return ImagePtr();
        }
        p.renderMappedImage = p.downscaleImage;
        p.tmpImage = p.renderMappedImage;
    }
    tls->currentRenderArgs.outputLayers.insert(std::make_pair(layer, p));

    return p.tmpImage;
} // allocateImageLayerAndSetInThreadLocalStorage

void
EffectInstance::openImageFileKnob()
{
    const std::vector<KnobIPtr> & knobs = getKnobs();

    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( knobs[i]->typeName() == KnobFile::typeNameStatic() ) {
            KnobFilePtr fk = std::dynamic_pointer_cast<KnobFile>(knobs[i]);
            assert(fk);
            if ( fk->isInputImageFile() ) {
                std::string file = fk->getValue();
                if ( file.empty() ) {
                    fk->open_file();
                }
                break;
            }
        } else if ( knobs[i]->typeName() == KnobOutputFile::typeNameStatic() ) {
            KnobOutputFilePtr fk = std::dynamic_pointer_cast<KnobOutputFile>(knobs[i]);
            assert(fk);
            if ( fk->isOutputImageFile() ) {
                std::string file = fk->getValue();
                if ( file.empty() ) {
                    fk->open_file();
                }
                break;
            }
        }
    }
}

void
EffectInstance::onSignificantEvaluateAboutToBeCalled(KnobI* knob)
{
    //We changed, abort any ongoing current render to refresh them with a newer version
    abortViewerRendersForChange();

    NodePtr node = getNode();
    if ( !node->isNodeCreated() ) {
        return;
    }

    bool isMT = QThread::currentThread() == qApp->thread();

    // A non-persistent knob is not saved, so changing it leaves the project as it was.
    if (isMT && (!knob || (knob->getEvaluateOnChange() && knob->getIsPersistent()))) {
        getApp()->triggerAutoSave();
    }

    if (isMT) {
        node->refreshIdentityState();
    }
    // Each reader recomputes what it reads, so only the nodes between this one and what is
    // looked at are rehashed. The viewers re-render through the evaluate() that follows, on the
    // main thread for an edit made on another one, and so read the hashes they need.
    node->markHashDirty();
}

void
EffectInstance::onKnobContentChanged(const KnobI* knob)
{
    NodePtr node = _node.lock();

    if (node) {
        node->onKnobContentChanged(knob);
    }
}

void
EffectInstance::evaluate(bool isSignificant,
                         bool refreshMetadatas)
{
    NodePtr node = getNode();

    if ( refreshMetadatas && node->isNodeCreated() ) {
        refreshMetadataSideEffects();
    }

    /*
       We always have to trigger a render because this might be a tree not connected via a link to the knob who changed
       but just an expression

       if (reason == eValueChangedReasonSlaveRefresh) {
        //do not trigger a render, the master will do it already
        return;
       }*/


    double time = getCurrentTime();
    if (Node::deferEvaluationToCascade(node, isSignificant, time)) {
        return;
    }
    std::list<ViewerInstance* > viewers;
    node->hasViewersConnected(&viewers);
    for (std::list<ViewerInstance* >::iterator it = viewers.begin();
         it != viewers.end();
         ++it) {
        if (isSignificant) {
            (*it)->renderCurrentFrame(true);
        } else {
            (*it)->redrawViewer();
        }
    }
    if (isSignificant) {
        node->refreshPreviewsRecursivelyDownstream(time);
        if (AppInstancePtr app = getApp()) {
            Q_EMIT app->nodeEvaluated();
        }
    }
} // evaluate

bool
EffectInstance::message(MessageTypeEnum type,
                        const std::string & content) const
{
    NodePtr node = getNode();
    assert(node);
    return node ? node->message(type, content) : false;
}

namespace {
bool isCheckingIdentityForMetadata(const EffectInstance* effect);
}

bool
EffectInstance::setPersistentMessage(MessageTypeEnum type,
                                     const std::string& content)
{
    // The identity rule asks a metadata question at every current-frame refresh, not a render's:
    // a plug-in error posted from it would overwrite the host's own report, which nothing then
    // clears. A render asking the same identity still posts it.
    if (isCheckingIdentityForMetadata(this)) {
        return false;
    }
    // No node once it is destroyed while a scene worker's job still evaluates this effect.
    NodePtr node = getNode();
    if (!node) {
        return false;
    }
    node->setPersistentMessage(type, content);

    return true;
}

bool
EffectInstance::hasPersistentMessage()
{
    NodePtr node = getNode();
    return node ? node->hasPersistentMessage() : false;
}

void
EffectInstance::clearPersistentMessage(bool recurse)
{
    NodePtr node = getNode();
    if (node) {
        node->clearPersistentMessage(recurse);
        assert(!node->hasPersistentMessage());
    }
}

int
EffectInstance::getInputNumber(const EffectInstance* inputEffect) const
{
    for (int i = 0; i < getNInputs(); ++i) {
        if (getInput(i).get() == inputEffect) {
            return i;
        }
    }

    return -1;
}

/**
 * @brief Does this effect supports rendering at a different scale than 1 ?
 * There is no OFX property for this purpose. The only solution found for OFX is that if a isIdentity
 * with renderscale != 1 fails, the host retries with renderscale = 1 (and upscaled images).
 * If the renderScale support was not set, this throws an exception.
 **/
bool
EffectInstance::supportsRenderScale() const
{
    if (_imp->supportsRenderScale == eSupportsMaybe) {
        qDebug() << "EffectInstance::supportsRenderScale should be set before calling supportsRenderScale(), or use supportsRenderScaleMaybe() instead";
        throw std::runtime_error("supportsRenderScale not set");
    }

    return _imp->supportsRenderScale == eSupportsYes;
}

EffectInstance::SupportsEnum
EffectInstance::supportsRenderScaleMaybe() const
{
    QMutexLocker l(&_imp->supportsRenderScaleMutex);

    return _imp->supportsRenderScale;
}

/// should be set during effect initialization, but may also be set by the first getRegionOfDefinition that succeeds
void
EffectInstance::setSupportsRenderScaleMaybe(EffectInstance::SupportsEnum s) const
{
    {
        QMutexLocker l(&_imp->supportsRenderScaleMutex);

        _imp->supportsRenderScale = s;
    }
    NodePtr node = getNode();

    if (node) {
        node->onSetSupportRenderScaleMaybeSet( (int)s );
    }
}

void
EffectInstance::setOutputFilesForWriter(const std::string & pattern)
{
    if ( !isWriter() ) {
        return;
    }

    const KnobsVec & knobs = getKnobs();
    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( knobs[i]->typeName() == KnobOutputFile::typeNameStatic() ) {
            KnobOutputFilePtr fk = std::dynamic_pointer_cast<KnobOutputFile>(knobs[i]);
            assert(fk);
            if ( fk->isOutputImageFile() ) {
                fk->setValue(pattern);
                break;
            }
        }
    }
}

PluginMemoryPtr
EffectInstance::newMemoryInstance(size_t nBytes)
{
    PluginMemoryPtr ret = std::make_shared<PluginMemory>( shared_from_this() ); //< hack to get "this" as a shared ptr

    addPluginMemoryPointer(ret);
    bool wasntLocked = ret->alloc(nBytes);

    assert(wasntLocked);
    Q_UNUSED(wasntLocked);

    return ret;
}

void
EffectInstance::addPluginMemoryPointer(const PluginMemoryPtr& mem)
{
    QMutexLocker l(&_imp->pluginMemoryChunksMutex);

    _imp->pluginMemoryChunks.push_back(mem);
}

void
EffectInstance::removePluginMemoryPointer(const PluginMemory* mem)
{
    std::list<PluginMemoryPtr> safeCopy;

    {
        QMutexLocker l(&_imp->pluginMemoryChunksMutex);
        // make a copy of the list so that elements don't get deleted while the mutex is held

        for (std::list<PluginMemoryWPtr>::iterator it = _imp->pluginMemoryChunks.begin(); it != _imp->pluginMemoryChunks.end(); ++it) {
            PluginMemoryPtr p = it->lock();
            if (!p) {
                continue;
            }
            safeCopy.push_back(p);
            if (p.get() == mem) {
                _imp->pluginMemoryChunks.erase(it);

                return;
            }
        }
    }
}

void
EffectInstance::registerPluginMemory(size_t nBytes)
{
    getNode()->registerPluginMemory(nBytes);
}

void
EffectInstance::unregisterPluginMemory(size_t nBytes)
{
    getNode()->unregisterPluginMemory(nBytes);
}

void
EffectInstance::onKnobSlaved(const KnobIPtr& slave,
                             const KnobIPtr& master,
                             int dimension,
                             bool isSlave,
                             bool isExpression)
{
    // Null once a destroyed node's effect outlives it: its links died with the node.
    NodePtr node = getNode();
    if (node) {
        node->onKnobSlaved(slave, master, dimension, isSlave, isExpression);
    }
}

void
EffectInstance::setCurrentViewportForOverlays_public(OverlaySupport* viewport)
{
    assert( QThread::currentThread() == qApp->thread() );
    getNode()->setCurrentViewportForHostOverlays(viewport);
    _imp->overlaysViewport = viewport;
    setCurrentViewportForOverlays(viewport);
}

OverlaySupport*
EffectInstance::getCurrentViewportForOverlays() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->overlaysViewport;
}

void
EffectInstance::setDrawingPassiveOverlay(bool passive)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->drawingPassiveOverlay = passive;
}

bool
EffectInstance::isDrawingPassiveOverlay() const
{
    assert(QThread::currentThread() == qApp->thread());

    return _imp->drawingPassiveOverlay;
}

void
EffectInstance::setDoingInteractAction(bool doing)
{
    _imp->setDuringInteractAction(doing);
}

void
EffectInstance::drawOverlay_public(double time,
                                   const RenderScale & renderScale,
                                   ViewIdx view)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return;
    }

    RECURSIVE_ACTION();

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    _imp->setDuringInteractAction(true);
    bool drawHostOverlay = shouldDrawHostOverlay();
    if (hasOverlayDrawList() && _imp->overlaysViewport) {
        const OverlayDrawList& list = buildOverlay_public(time, actualScale, view);
        const OverlayDrawState state = getOverlayDrawState();
        if (!list.empty()) {
            _imp->overlaysViewport->drawOverlayDrawList(list, state);
        }
        const OverlayDrawList& hover = buildOverlayHover_public(time, actualScale, view);
        if (!hover.empty()) {
            _imp->overlaysViewport->drawOverlayDrawList(hover, state);
        }
    }
    drawOverlay(time, actualScale, view);
    if (drawHostOverlay) {
        OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
        const double hostStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
        const double rendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
        getNode()->drawHostOverlay(time, actualScale, view);
        if (drawProbe) {
            drawProbe->noteHost(OverlayDrawProbe::nowMs() - hostStartMs - (drawProbe->rendererMs() - rendererBeforeMs));
        }
    }
    _imp->setDuringInteractAction(false);
}

const OverlayDrawList&
EffectInstance::buildOverlay_public(double time,
                                    const RenderScale& renderScale,
                                    ViewIdx view)
{
    assert(QThread::currentThread() == qApp->thread());
    double pixelScaleX = 1., pixelScaleY = 1.;
    if (_imp->overlaysViewport) {
        _imp->overlaysViewport->getPixelScale(pixelScaleX, pixelScaleY);
    }
    const unsigned long long version = _imp->overlayContentVersion.load();
    const int zoomX = overlayZoomBucket(pixelScaleX);
    const int zoomY = overlayZoomBucket(pixelScaleY);
    const bool cached = hasOverlayDrawList() && isOverlayDrawListCached();
    U64 signature = 0;
    if (cached) {
        ContentHasher hasher;
        appendOverlayDrawListSignature(time, view, &hasher);
        signature = hasher.finalize();
    }
    const bool passive = _imp->drawingPassiveOverlay;
    const bool reuse = cached && _imp->overlayCacheValid && (_imp->overlayCachedVersion == version) && (_imp->overlayCachedTime == time) && (_imp->overlayCachedView == (int)view) && (_imp->overlayCachedMipmapLevel == renderScale.toMipmapLevel()) && (_imp->overlayCachedZoomX == zoomX) && (_imp->overlayCachedZoomY == zoomY) && (_imp->overlayCachedViewport == _imp->overlaysViewport) && (_imp->overlayCachedPassive == passive) && (_imp->overlayCachedSignature == signature);
    if (!reuse) {
        _imp->overlayDrawList.clear();
        if (hasOverlayDrawList()) {
            ++_imp->overlayBuildCount;
            buildOverlay(time, renderScale, view, &_imp->overlayDrawList);
        }
        _imp->overlayCacheValid = cached;
        _imp->overlayCachedVersion = version;
        _imp->overlayCachedTime = time;
        _imp->overlayCachedView = (int)view;
        _imp->overlayCachedMipmapLevel = renderScale.toMipmapLevel();
        _imp->overlayCachedZoomX = zoomX;
        _imp->overlayCachedZoomY = zoomY;
        _imp->overlayCachedViewport = _imp->overlaysViewport;
        _imp->overlayCachedPassive = passive;
        _imp->overlayCachedSignature = signature;
    }
    double x, y;
    if ((_imp->overlayHoveredHandle != OverlayDrawList::kNoHandle) && !_imp->overlayDrawList.getHandlePosition(_imp->overlayHoveredHandle, &x, &y)) {
        _imp->overlayHoveredHandle = OverlayDrawList::kNoHandle;
    }

    return _imp->overlayDrawList;
}

const OverlayDrawList&
EffectInstance::getOverlayDrawList() const
{
    return _imp->overlayDrawList;
}

const OverlayDrawList&
EffectInstance::buildOverlayHover_public(double time,
                                         const RenderScale& renderScale,
                                         ViewIdx view)
{
    assert(QThread::currentThread() == qApp->thread());
    _imp->overlayHoverDrawList.clear();
    if (hasOverlayDrawList()) {
        buildOverlayHover(time, renderScale, view, &_imp->overlayHoverDrawList);
    }

    return _imp->overlayHoverDrawList;
}

void
EffectInstance::invalidateOverlayDrawList()
{
    ++_imp->overlayContentVersion;
}

unsigned long long
EffectInstance::getOverlayContentVersion() const
{
    return _imp->overlayContentVersion.load();
}

unsigned long long
EffectInstance::getOverlayBuildCount() const
{
    return _imp->overlayBuildCount;
}

int
EffectInstance::overlayZoomBucket(double pixelScale)
{
    return OverlayDrawList::zoomBucket(pixelScale);
}

OverlayDrawState
EffectInstance::getOverlayDrawState() const
{
    OverlayDrawState state;

    state.hoveredHandle = _imp->overlayHoveredHandle;
    state.pressedHandle = _imp->overlayPressedHandle;
    double r, g, b;
    if (getNode()->getOverlayColor(&r, &g, &b)) {
        state.nodeR = (float)r;
        state.nodeG = (float)g;
        state.nodeB = (float)b;
    }

    return state;
}

bool
EffectInstance::isOverlayImageRequested() const
{
    return isOverlayImageViewOn() && getNode()->isSettingsPanelVisible();
}

bool
EffectInstance::isOverlayImageRender() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    return args && args->overlayImagePass;
}

bool
EffectInstance::isOverlayImagePassSuperseded() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    return args && args->overlayImagePass && (args->overlayImagePass->generation() != getNode()->getOverlayImageGeneration());
}

void
EffectInstance::addOverlayImageTile(const std::string& plane,
                                    const OverlayColor& tint,
                                    const RectI& bounds,
                                    unsigned int mipmapLevel,
                                    std::vector<unsigned char>&& values)
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (args && args->overlayImagePass) {
        args->overlayImagePass->addTile(plane, tint, bounds, mipmapLevel, std::move(values));
    }
}

bool
EffectInstance::overlayImagesStale(const OverlayImageRequest& request) const
{
    if (request.visibleCanonical.isNull()) {
        return false;
    }
    const NodePtr node = getNode();
    if (!node) {
        return false;
    }
    const OverlayImageFrameConstPtr frame = node->getOverlayImageFrame();
    U64 hash = 0;

    return !frame || !node->getHashValueIfUpToDate(&hash) || !frame->satisfies(hash, request);
}

bool
EffectInstance::renderOverlayImages(const OverlayImageRequest& request,
                                    const AbortableRenderInfoPtr& abortInfo)
{
    const NodePtr node = getNode();
    if (!node) {
        return false;
    }
    ParallelRenderArgsSetter frameArgs(request.time,
                                       request.view,
                                       true /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       node,
                                       0 /*textureIndex*/,
                                       node->getApp()->getTimeLine().get(),
                                       NodePtr() /*rotoPaintNode*/,
                                       false /*isAnalysis*/,
                                       request.draftMode,
                                       RenderStatsPtr());
    const std::uint64_t generation = node->getOverlayImageGeneration();
    const OverlayImagePassPtr pass = std::make_shared<OverlayImagePass>(request.mipmapLevel, generation);

    U64 hash = 0;
    double par = 1.;
    const auto publish = [&](std::vector<OverlayImagePlane>&& planes) {
        std::shared_ptr<OverlayImageFrame> frame = std::make_shared<OverlayImageFrame>();
        frame->nodeHash = hash;
        frame->request = request;
        frame->pixelAspectRatio = par;
        frame->planes = std::move(planes);

        return node->setOverlayImageFrame(frame, generation);
    };

    // A failed pass must not stop the viewer's own render, which reports the error if it has it too.
    try {
        // A render under a pass runs its action beside any cached image, which a pass that only reads
        // planes must not do: it would cost a render for what the cache already holds.
        std::list<ImageLayerDesc> components = overlayImageSourcePlanes(request.time, request.view);
        const bool readsPlanes = !components.empty();
        if (!readsPlanes) {
            getFrameArgs()->overlayImagePass = pass;
            components.push_back(ImageLayerDesc::getRGBAComponents());
        }

        hash = getRenderHash();
        const RenderScale scale = RenderScale::fromMipmapLevel(request.mipmapLevel);
        RectD rod;
        bool isProjectFormat;
        if (getRegionOfDefinition_public(hash, request.time, scale, request.view, &rod, &isProjectFormat) == eStatusFailed) {
            publish({});

            return false;
        }
        par = getRenderMetadata(request.time, request.view)->getPixelAspectRatio(-1);
        const RectD visible(request.visibleCanonical.x1, request.visibleCanonical.y1, request.visibleCanonical.x2, request.visibleCanonical.y2);
        const RectD canonicalRoI = rod.intersect(visible);
        const RectI roi = canonicalRoI.toPixelEnclosing(request.mipmapLevel, par);

        if (!roi.isNull()) {
            std::shared_ptr<FrameRequestMap> requestPass = std::make_shared<FrameRequestMap>();
            if (computeRequestPass(request.time, request.view, request.mipmapLevel, canonicalRoI, node, *requestPass) == eStatusFailed) {
                publish({});

                return false;
            }
            frameArgs.updateNodesRequest(*requestPass);

            RenderRoIArgs args(request.time,
                               scale,
                               request.mipmapLevel,
                               request.view,
                               false /*byPassCache*/,
                               roi,
                               rod,
                               components,
                               eImageBitDepthFloat,
                               false /*calledFromGetImage*/,
                               0 /*caller*/,
                               eStorageModeRAM,
                               request.time);
            // The side buffer is CPU memory, and a GPU route of a node has no tile to hand over.
            args.allowGPURendering = false;

            std::map<ImageLayerDesc, ImagePtr> planes;
            const RenderRoIRetCode ret = renderRoI(args, &planes);
            if ((ret == eRenderRoIRetCodeAborted) || aborted()) {
                return false;
            }
            if (ret != eRenderRoIRetCodeOk) {
                publish({});

                return false;
            }
            if (readsPlanes) {
                getFrameArgs()->overlayImagePass = pass;
                addOverlayImagesFromPlanes(planes, request.time, request.view, canonicalRoI);
            }
        }

        return publish(pass->takePlanes());
    } catch (const std::exception& e) {
        qDebug() << "Overlay image render failed:" << e.what();
    }
    publish({});

    return false;
}

OverlayImageFrameConstPtr
EffectInstance::getOverlayImages(double time,
                                 ViewIdx view) const
{
    if (!isOverlayImageRequested()) {
        return OverlayImageFrameConstPtr();
    }
    const OverlayImageFrameConstPtr frame = getNode()->getOverlayImageFrame();
    U64 hash = 0;
    if (!frame || !getNode()->getHashValueIfUpToDate(&hash) || (frame->nodeHash != hash) || (frame->request.time != time) || (frame->request.view != view)) {
        return OverlayImageFrameConstPtr();
    }

    return frame;
}

void
EffectInstance::refreshOverlayImages()
{
    const AppInstancePtr app = getApp();

    if (!app) {
        return;
    }
    // View knobs stay out of the hash, so the frame of the view before this one would still pass for
    // current and the pass would never run.
    const bool hadFrame = getNode()->clearOverlayImageFrame();

    if (isOverlayImageRequested()) {
        app->renderAllViewers(true /*canAbort*/);
    } else {
        releaseOverlayImageResources();
        if (hadFrame) {
            app->redrawAllViewers();
        }
    }
}

bool
EffectInstance::hasAnyOverlay() const
{
    return hasOverlay() || hasOverlayDrawList() || getNode()->hasHostOverlay();
}

namespace {

// Brackets a handle callback so its knob edits make one undoable command, as the host interacts do.
class OverlayHandleEdit {
public:
    explicit OverlayHandleEdit(EffectInstance* effect)
        : _effect(effect)
    {
        _effect->setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    }

    ~OverlayHandleEdit()
    {
        _effect->setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
    }

private:
    EffectInstance* _effect;
};

} // anon namespace

bool
EffectInstance::onOverlayDrawListPenDown(double time,
                                         ViewIdx view,
                                         const QPointF& pos)
{
    if (!hasOverlayDrawList() || !_imp->overlaysViewport) {
        return false;
    }
    double scaleX, scaleY;
    _imp->overlaysViewport->getPixelScale(scaleX, scaleY);
    const int id = _imp->overlayDrawList.hitTestHandle(pos.x(), pos.y(), scaleX, scaleY);
    if (id == OverlayDrawList::kNoHandle) {
        return false;
    }
    bool taken;
    // One undo step per press-to-release, never merged into the previous drag's.
    beginUndoGesture();
    {
        OverlayHandleEdit edit(this);
        taken = onOverlayHandlePressed(id, time, view, pos);
    }
    if (!taken) {
        endUndoGesture();

        return false;
    }
    _imp->overlayPressedHandle = id;
    _imp->overlayHoveredHandle = id;
    _imp->overlayLastPenPos = pos;
    redrawOverlayInteract();

    return true;
}

bool
EffectInstance::onOverlayDrawListPenMotion(double time,
                                           ViewIdx view,
                                           const QPointF& pos)
{
    if (!hasOverlayDrawList()) {
        return false;
    }
    if (_imp->overlayPressedHandle != OverlayDrawList::kNoHandle) {
        const QPointF delta = pos - _imp->overlayLastPenPos;
        _imp->overlayLastPenPos = pos;
        {
            OverlayHandleEdit edit(this);
            onOverlayHandleDragged(_imp->overlayPressedHandle, time, view, pos, delta);
        }
        redrawOverlayInteract();

        return true;
    }
    if (!_imp->overlaysViewport) {
        return false;
    }
    double scaleX, scaleY;
    _imp->overlaysViewport->getPixelScale(scaleX, scaleY);
    const int hovered = _imp->overlayDrawList.hitTestHandle(pos.x(), pos.y(), scaleX, scaleY);
    if (hovered == _imp->overlayHoveredHandle) {
        return false;
    }
    _imp->overlayHoveredHandle = hovered;
    redrawOverlayInteract();

    return true;
}

bool
EffectInstance::onOverlayDrawListPenUp(double time,
                                       ViewIdx view,
                                       const QPointF& pos)
{
    if (_imp->overlayPressedHandle == OverlayDrawList::kNoHandle) {
        return false;
    }
    const int id = _imp->overlayPressedHandle;
    _imp->overlayPressedHandle = OverlayDrawList::kNoHandle;
    {
        OverlayHandleEdit edit(this);
        onOverlayHandleReleased(id, time, view, pos);
    }
    endUndoGesture();
    redrawOverlayInteract();

    return true;
}

bool
EffectInstance::onOverlayPenDown_public(double time,
                                        const RenderScale & renderScale,
                                        ViewIdx view,
                                        const QPointF & viewportPos,
                                        const QPointF & pos,
                                        double pressure,
                                        double timestamp,
                                        PenType pen)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    closeOpenOverlayEditStep();
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    openOverlayEditStep(this);
    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        bool drawHostOverlay = shouldDrawHostOverlay();
        if (!shouldPreferPluginOverlayOverHostOverlay()) {
            ret = drawHostOverlay ? getNode()->onOverlayPenDownDefault(time, actualScale, view, viewportPos, pos, pressure) : false;
            if (!ret) {
                ret |= onOverlayPenDown(time, actualScale, view, viewportPos, pos, pressure, timestamp, pen);
            }
        } else {
            ret = onOverlayPenDown(time, actualScale, view, viewportPos, pos, pressure, timestamp, pen);
            if (!ret && drawHostOverlay) {
                ret |= getNode()->onOverlayPenDownDefault(time, actualScale, view, viewportPos, pos, pressure);
            }
        }
        if (!ret) {
            ret = onOverlayDrawListPenDown(time, view, pos);
        }

        _imp->setDuringInteractAction(false);
    }
    if (!ret) {
        closeOverlayEditStepOf(this);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayPenDoubleClicked_public(double time,
                                                 const RenderScale & renderScale,
                                                 ViewIdx view,
                                                 const QPointF & viewportPos,
                                                 const QPointF & pos)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        bool drawHostOverlay = shouldDrawHostOverlay();
        if (!shouldPreferPluginOverlayOverHostOverlay()) {
            ret = drawHostOverlay ? getNode()->onOverlayPenDoubleClickedDefault(time, actualScale, view, viewportPos, pos) : false;
            if (!ret) {
                ret |= onOverlayPenDoubleClicked(time, actualScale, view, viewportPos, pos);
            }
        } else {
            ret = onOverlayPenDoubleClicked(time, actualScale, view, viewportPos, pos);
            if (!ret && drawHostOverlay) {
                ret |= getNode()->onOverlayPenDoubleClickedDefault(time, actualScale, view, viewportPos, pos);
            }
        }

        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayPenMotion_public(double time,
                                          const RenderScale & renderScale,
                                          ViewIdx view,
                                          const QPointF & viewportPos,
                                          const QPointF & pos,
                                          double pressure,
                                          double timestamp)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    NON_RECURSIVE_ACTION();
    _imp->setDuringInteractAction(true);
    bool ret;
    bool drawHostOverlay = shouldDrawHostOverlay();
    if (_imp->overlayPressedHandle != OverlayDrawList::kNoHandle) {
        ret = onOverlayDrawListPenMotion(time, view, pos);
    } else if (!shouldPreferPluginOverlayOverHostOverlay()) {
        ret = drawHostOverlay ? getNode()->onOverlayPenMotionDefault(time, actualScale, view, viewportPos, pos, pressure) : false;
        if (!ret) {
            ret |= onOverlayPenMotion(time, actualScale, view, viewportPos, pos, pressure, timestamp);
        }
    } else {
        ret = onOverlayPenMotion(time, actualScale, view, viewportPos, pos, pressure, timestamp);
        if (!ret && drawHostOverlay) {
            ret |= getNode()->onOverlayPenMotionDefault(time, actualScale, view, viewportPos, pos, pressure);
        }
    }
    if (!ret) {
        ret = onOverlayDrawListPenMotion(time, view, pos);
    }

    _imp->setDuringInteractAction(false);
    //Don't check if render is needed on pen motion, wait for the pen up

    //checkIfRenderNeeded();
    return ret;
}

bool
EffectInstance::onOverlayPenUp_public(double time,
                                      const RenderScale & renderScale,
                                      ViewIdx view,
                                      const QPointF & viewportPos,
                                      const QPointF & pos,
                                      double pressure,
                                      double timestamp)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        closeOverlayEditStepOf(this);

        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        bool drawHostOverlay = shouldDrawHostOverlay();
        if (onOverlayDrawListPenUp(time, view, pos)) {
            ret = true;
        } else if (!shouldPreferPluginOverlayOverHostOverlay()) {
            ret = drawHostOverlay ? getNode()->onOverlayPenUpDefault(time, actualScale, view, viewportPos, pos, pressure) : false;
            if (!ret) {
                ret |= onOverlayPenUp(time, actualScale, view, viewportPos, pos, pressure, timestamp);
            }
        } else {
            ret = onOverlayPenUp(time, actualScale, view, viewportPos, pos, pressure, timestamp);
            if (!ret && drawHostOverlay) {
                ret |= getNode()->onOverlayPenUpDefault(time, actualScale, view, viewportPos, pos, pressure);
            }
        }

        _imp->setDuringInteractAction(false);
    }
    closeOverlayEditStepOf(this);
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayWheel_public(double time,
                                      const RenderScale& renderScale,
                                      ViewIdx view,
                                      const QPointF& viewportPos,
                                      const QPointF& pos,
                                      double delta,
                                      KeyboardModifiers modifiers)
{
    /// cannot be run in another thread
    assert(QThread::currentThread() == qApp->thread());
    if (!hasOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if (!canHandleRenderScaleForOverlays()) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        ret = onOverlayWheel(time, actualScale, view, viewportPos, pos, delta, modifiers);
        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayKeyDown_public(double time,
                                        const RenderScale & renderScale,
                                        ViewIdx view,
                                        Key key,
                                        KeyboardModifiers modifiers)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }


    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        ret = onOverlayKeyDown(time, actualScale, view, key, modifiers);
        if (!ret && shouldDrawHostOverlay()) {
            ret |= getNode()->onOverlayKeyDownDefault(time, actualScale, view, key, modifiers);
        }
        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayKeyUp_public(double time,
                                      const RenderScale & renderScale,
                                      ViewIdx view,
                                      Key key,
                                      KeyboardModifiers modifiers)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();

        _imp->setDuringInteractAction(true);
        ret = onOverlayKeyUp(time, actualScale, view, key, modifiers);
        if (!ret && shouldDrawHostOverlay()) {
            ret |= getNode()->onOverlayKeyUpDefault(time, actualScale, view, key, modifiers);
        }
        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayKeyRepeat_public(double time,
                                          const RenderScale & renderScale,
                                          ViewIdx view,
                                          Key key,
                                          KeyboardModifiers modifiers)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        ret = onOverlayKeyRepeat(time, actualScale, view, key, modifiers);
        if (!ret && shouldDrawHostOverlay()) {
            ret |= getNode()->onOverlayKeyRepeatDefault(time, actualScale, view, key, modifiers);
        }
        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayFocusGained_public(double time,
                                            const RenderScale & renderScale,
                                            ViewIdx view)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }

    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        ret = onOverlayFocusGained(time, actualScale, view);
        if (shouldDrawHostOverlay()) {
            ret |= getNode()->onOverlayFocusGainedDefault(time, actualScale, view);
        }

        _imp->setDuringInteractAction(false);
    }
    checkIfRenderNeeded();

    return ret;
}

bool
EffectInstance::onOverlayFocusLost_public(double time,
                                          const RenderScale & renderScale,
                                          ViewIdx view)
{
    ///cannot be run in another thread
    assert( QThread::currentThread() == qApp->thread() );
    if (!hasAnyOverlay()) {
        closeOverlayEditStepOf(this);

        return false;
    }

    RenderScale actualScale;
    if ( !canHandleRenderScaleForOverlays() ) {
        actualScale = RenderScale::identity;
    } else {
        actualScale = renderScale;
    }


    bool ret;
    {
        NON_RECURSIVE_ACTION();
        _imp->setDuringInteractAction(true);
        ret = onOverlayFocusLost(time, actualScale, view);
        if (shouldDrawHostOverlay()) {
            ret |= getNode()->onOverlayFocusLostDefault(time, actualScale, view);
        }

        _imp->setDuringInteractAction(false);
    }
    closeOverlayEditStepOf(this);
    checkIfRenderNeeded();

    return ret;
}

void
EffectInstance::setInteractColourPicker_public(const OfxRGBAColourD& color, bool setColor, bool hasColor)
{
    const KnobsVec& knobs = getKnobs();
    for (KnobsVec::const_iterator it2 = knobs.begin(); it2 != knobs.end(); ++it2) {
        const KnobIPtr& k = *it2;
        if (!k) {
            continue;
        }
        OfxParamOverlayInteractPtr interact = k->getCustomInteract();
        if (!interact) {
            continue;
        }

        if (!interact->isColorPickerRequired()) {
            continue;
        }
        if (!hasColor) {
            interact->setHasColorPicker(false);
        } else {
            if (setColor) {
                interact->setLastColorPickerColor(color);
            }
            interact->setHasColorPicker(true);
        }

        k->redraw();
    }

    setInteractColourPicker(color, setColor, hasColor);

}

bool
EffectInstance::isDoingInteractAction() const
{
    QReadLocker l(&_imp->duringInteractActionMutex);

    return _imp->duringInteractAction;
}

StatusEnum
EffectInstance::render_public(const RenderActionArgs & args)
{
    NON_RECURSIVE_ACTION();
    REPORT_CURRENT_THREAD_ACTION( kOfxImageEffectActionRender, getNode() );

    return render(args);
}

StatusEnum
EffectInstance::getTransform_public(double time,
                                    const RenderScale & renderScale,
                                    bool draftRender,
                                    ViewIdx view,
                                    EffectInstancePtr* inputToTransform,
                                    Transform::Matrix3x3* transform)
{
    RECURSIVE_ACTION();
    //assert( getNode()->getCurrentCanTransform() ); // called in every case for overlays

    return getTransform(time, renderScale, draftRender, view, inputToTransform, transform);
}

StatusEnum
EffectInstance::getOverlayTransform_public(double time,
                                           const RenderScale& renderScale,
                                           bool draftRender,
                                           ViewIdx view,
                                           EffectInstancePtr* inputToTransform,
                                           Transform::Matrix3x3* transform)
{
    RECURSIVE_ACTION();

    return getOverlayTransform(time, renderScale, draftRender, view, inputToTransform, transform);
}

bool
EffectInstance::getOverlayCanonicalMatrix(double time,
                                          ViewIdx view,
                                          int inputNb,
                                          Transform::Matrix3x3* forward)
{
    EffectInstancePtr input;
    Transform::Matrix3x3 pixel;

    // Draft mode answers the matrix even where a full render would motion blur.
    const StatusEnum stat = getOverlayTransform_public(time, RenderScale::identity, /*draftRender=*/true, view, &input, &pixel);
    if ((stat != eStatusOK) || !input || (input != getInput(inputNb))) {
        return false;
    }
    const NodeMetadataConstPtr metadata = getMetadata(time, view);
    const double sourcePar = metadata ? metadata->getPixelAspectRatio(inputNb) : 1.;
    const double outputPar = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    Transform::Matrix3x3 mat = Transform::matMul(Transform::matPixelToCanonical(outputPar, 1., 1., false), pixel);
    mat = Transform::matMul(mat, Transform::matCanonicalToPixel(sourcePar, 1., 1., false));
    *forward = mat;

    return true;
}

OverlayPointMap::Result
EffectInstance::mapOverlayPoint(double time,
                                ViewIdx view,
                                int inputNb,
                                OverlayPointMap::Direction direction,
                                const Point& in,
                                Point* out)
{
    const OverlayPointMap::PreparedLegConstPtr leg = prepareOverlayMap(time, view, inputNb);

    if (!leg) {
        return OverlayPointMap::eIdentity;
    }

    return leg->map(direction, in, out);
}

OverlayPointMap::PreparedLegConstPtr
EffectInstance::prepareOverlayMap(double time,
                                  ViewIdx view,
                                  int inputNb)
{
    Transform::Matrix3x3 forward;

    if (!getOverlayCanonicalMatrix(time, view, inputNb, &forward)) {
        return OverlayPointMap::identityLeg();
    }

    return OverlayPointMap::matrixLeg(forward);
}

OverlayPointMap::Kind
EffectInstance::overlayMapKind(double time,
                               ViewIdx view)
{
    for (int i = 0; i < getNInputs(); ++i) {
        Transform::Matrix3x3 forward;
        if (getInput(i) && getOverlayCanonicalMatrix(time, view, i, &forward)) {
            return OverlayPointMap::eKindMatrix;
        }
    }

    return OverlayPointMap::eKindNone;
}

OverlayPointMap::Result
EffectInstance::mapOverlayPoint_public(double time,
                                       ViewIdx view,
                                       int inputNb,
                                       OverlayPointMap::Direction direction,
                                       const Point& in,
                                       Point* out,
                                       const Point* seed)
{
    RECURSIVE_ACTION();
    if (getNode()->isNodeDisabled(time)) {
        *out = in;

        return OverlayPointMap::eIdentity;
    }
    Point result = seed ? *seed : in;
    const OverlayPointMap::Result answer = mapOverlayPoint(time, view, inputNb, direction, in, &result);
    switch (answer) {
    case OverlayPointMap::eMapped:
        *out = result;
        break;
    case OverlayPointMap::eIdentity:
        *out = in;
        break;
    case OverlayPointMap::eUnmappable:
    case OverlayPointMap::ePending:
        break;
    }

    return answer;
}

OverlayPointMap::Kind
EffectInstance::overlayMapKind_public(double time,
                                      ViewIdx view)
{
    RECURSIVE_ACTION();
    if (getNode()->isNodeDisabled(time)) {
        return OverlayPointMap::eKindNone;
    }

    return overlayMapKind(time, view);
}

OverlayPointMap::PreparedLegConstPtr
EffectInstance::prepareOverlayMap_public(double time,
                                         ViewIdx view,
                                         int inputNb)
{
    RECURSIVE_ACTION();
    if (getNode()->isNodeDisabled(time)) {
        return OverlayPointMap::identityLeg();
    }

    return prepareOverlayMap(time, view, inputNb);
}

bool
EffectInstance::isIdentity_public(bool useIdentityCache, // only set to true when calling for the whole image (not for a subrect)
                                  U64 hash,
                                  double time,
                                  const RenderScale & scale,
                                  const RectI & renderWindow,
                                  ViewIdx view,
                                  double* inputTime,
                                  ViewIdx* inputView,
                                  int* inputNb)
{
    // -1 is both what a non-identity answers and an identity of no input (transparent black), so
    // the cache stores a non-identity under its own value to tell the two apart on a hit.
    const int kIdentityCacheNotIdentity = std::numeric_limits<int>::min();

    if (useIdentityCache) {
        double timeF = 0.;
        bool foundInCache = _imp->actionsCache->getIdentityResult(hash, time, view, scale.toMipmapLevel(), inputNb, inputView, &timeF);
        if (foundInCache) {
            *inputTime = timeF;
            if (*inputNb == kIdentityCacheNotIdentity) {
                *inputNb = -1;

                return false;
            }

            return true;
        }
    }
    const CleanHashSnapshot clean(useIdentityCache ? getNode() : NodePtr(), useIdentityCache ? getCurrentRestrictedRenderContext() : RenderContextPtr());

    ///EDIT: We now allow isIdentity to be called recursively.
    RECURSIVE_ACTION();


    bool ret = false;
    RotoDrawableItemPtr rotoItem = getNode()->getAttachedRotoItem();
    if ((rotoItem && !rotoItem->isActivated(time)) || getNode()->isNodeDisabled(time)) {
        ret = true;
        *inputNb = getNode()->getDisabledInput();
        *inputTime = time;
        *inputView = view;
    } else if (processesNoChannel(time, view)) {
        // The selection is resolved against the pass-through input, so choosing that input
        // cannot depend on the selection: while it is being chosen only the plug-in answers.
        // An unprocessed output then shows that input, not the preferred one: a Switch whose
        // selected layer its routed input lacks still shows the routed input.
        ret = true;
        getLayersPassThroughInput(time, view, inputNb, inputTime, inputView);
    } else if (appPTR->isBackground() && (dynamic_cast<DiskCacheNode*>(this) != NULL)) {
        ret = true;
        *inputNb = 0;
        *inputTime = time;
        *inputView = view;
    } else {
        /// Don't call isIdentity if plugin is sequential only.
        if (getSequentialPreference() != eSequentialPreferenceOnlySequential) {
            try {
                *inputView = view;
                ret = isIdentity(time, scale, renderWindow, view, inputTime, inputView, inputNb);
            } catch (...) {
                throw;
            }
        }
    }
    if (!ret) {
        *inputNb = -1;
        *inputTime = time;
        *inputView = view;
    }

    // An answer cut short by an abort (a scene the check composes given up on) holds for this
    // render only, so it is not kept for the hash.
    if (useIdentityCache && clean.allowsStoreUnder(hash) && !aborted()) {
        _imp->actionsCache->setIdentityResult(hash, time, view, scale.toMipmapLevel(), ret ? *inputNb : kIdentityCacheNotIdentity, *inputView, *inputTime);
    }

    return ret;
} // EffectInstance::isIdentity_public

void
EffectInstance::onInputChanged(int /*inputNo*/)
{
}

StatusEnum
EffectInstance::getRegionOfDefinitionFromCache(U64 hash,
                                               double time,
                                               const RenderScale & scale,
                                               ViewIdx view,
                                               RectD* rod,
                                               bool* isProjectFormat)
{
    unsigned int mipmapLevel = scale.toMipmapLevel();
    bool foundInCache = _imp->actionsCache->getRoDResult(hash, time, view, mipmapLevel, rod);

    if (foundInCache) {
        if (isProjectFormat) {
            *isProjectFormat = false;
        }
        if ( rod->isNull() ) {
            return eStatusFailed;
        }

        return eStatusOK;
    }

    return eStatusFailed;
}

bool
EffectInstance::hasComponentsNeededInCache(U64 hash,
                                           double time,
                                           ViewIdx view) const
{
    return (bool)_imp->actionsCache->getComponentsNeededResults(hash, time, view);
}

bool
EffectInstance::hasMetadataInCache(U64 hash,
                                   double time,
                                   ViewIdx view) const
{
    return (bool)_imp->actionsCache->getMetadataResult(hash, time, view);
}

bool
EffectInstance::hasRangeMetadataSummaryInCache(U64 hash,
                                               ViewIdx view,
                                               double min,
                                               double max) const
{
    std::vector<NodeMetadataConstPtr> answers;

    return _imp->actionsCache->getRangeMetadataSummary(hash, view, min, max, &answers);
}

bool
EffectInstance::isRegionOfDefinitionInfinite(double time,
                                             ViewIdx view)
{
    if (!isEffectCreated()) {
        return false;
    }
    if (getNode()->isNodeDisabled(time)) {
        NodePtr preferredInput = getNode()->getDisabledInputNode();

        return preferredInput && preferredInput->getEffectInstance()->isRegionOfDefinitionInfinite(time, view);
    }

    RECURSIVE_ACTION();
    RectD rod;
    const StatusEnum stat = getRegionOfDefinition(getRenderHash(), time, RenderScale::identity, view, &rod);

    return ((stat == eStatusOK) || (stat == eStatusReplyDefault)) && rod.isInfinite();
}

namespace {

struct RegionOfDefinitionFailure {
    StatusEnum status;
    RectD rod;
};

typedef std::map<std::tuple<const EffectInstance*, U64, double, int, unsigned int>, RegionOfDefinitionFailure> RegionOfDefinitionFailureMap;

thread_local RegionOfDefinitionFailureMap* regionOfDefinitionFailures = nullptr;

} // namespace

EffectInstance::RegionOfDefinitionFailureScope::RegionOfDefinitionFailureScope()
    : _outermost(regionOfDefinitionFailures == nullptr)
{
    if (_outermost) {
        regionOfDefinitionFailures = new RegionOfDefinitionFailureMap;
    }
}

EffectInstance::RegionOfDefinitionFailureScope::~RegionOfDefinitionFailureScope()
{
    if (_outermost) {
        delete regionOfDefinitionFailures;
        regionOfDefinitionFailures = nullptr;
    }
}

bool
EffectInstance::isRegionOfDefinitionKnown(U64 hash,
                                          double time,
                                          const RenderScale& scale,
                                          ViewIdx view) const
{
    const unsigned int mipmapLevel = scale.toMipmapLevel();
    RectD rod;

    if (_imp->actionsCache->getRoDResult(hash, time, view, mipmapLevel, &rod)) {
        return true;
    }
    const ProvisionalRoDKey key(this, hash, time, view.value(), mipmapLevel);
    if (provisionalAnswers) {
        std::map<ProvisionalRoDKey, ProvisionalRoD>::const_iterator given = provisionalAnswers->regionsOfDefinition.find(key);
        if ((given != provisionalAnswers->regionsOfDefinition.end()) && (given->second.generation == _imp->actionsCache->getMetadataGeneration())) {
            return true;
        }
    }

    return regionOfDefinitionFailures && (regionOfDefinitionFailures->count(key) != 0);
}

StatusEnum
EffectInstance::getRegionOfDefinition_public(U64 hash,
                                             double time,
                                             const RenderScale & scale,
                                             ViewIdx view,
                                             RectD* rod,
                                             bool* isProjectFormat)
{
    if ( !isEffectCreated() ) {
        return eStatusFailed;
    }

    unsigned int mipmapLevel = scale.toMipmapLevel();
    bool foundInCache = _imp->actionsCache->getRoDResult(hash, time, view, mipmapLevel, rod);
    if (foundInCache) {
        if (isProjectFormat) {
            *isProjectFormat = false;
        }
//#pragma message WARN("[FD] why is an empty RoD a failure case? this is ignored in renderRoI, search for 'if getRoD fails, this might be because the RoD is null after all (e.g: an empty Roto node), we don't want the render to fail'")
        if ( rod->isNull() ) {
            return eStatusFailed;
        }

        return eStatusOK;
    } else {
        ///If this is running on a render thread, attempt to find the RoD in the thread-local storage.

        if ( QThread::currentThread() != qApp->thread() ) {
            EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
            if (tls && tls->currentRenderArgs.validArgs) {
                *rod = tls->currentRenderArgs.rod;
                if (isProjectFormat) {
                    *isProjectFormat = false;
                }

                return rod->isNull() ? eStatusFailed : eStatusOK;
            }
        }

        if (getNode()->isNodeDisabled(time)) {
            NodePtr preferredInput = getNode()->getDisabledInputNode();
            if (!preferredInput) {
                return eStatusFailed;
            }

            return preferredInput->getEffectInstance()->getRegionOfDefinition_public(preferredInput->getEffectInstance()->getRenderHash(), time, scale, view, rod, isProjectFormat);
        }

        const RegionOfDefinitionFailureScope failures;
        const std::tuple<const EffectInstance*, U64, double, int, unsigned int> failureKey(this, hash, time, view.value(), mipmapLevel);
        {
            RegionOfDefinitionFailureMap::const_iterator failed = regionOfDefinitionFailures->find(failureKey);
            if (failed != regionOfDefinitionFailures->end()) {
                *rod = failed->second.rod;

                return failed->second.status;
            }
        }

        // The metadata generation, as every drop of the actions cache moves it, RoDs and all.
        const U64 generation = _imp->actionsCache->getMetadataGeneration();
        if (provisionalAnswers) {
            std::map<ProvisionalRoDKey, ProvisionalRoD>::const_iterator given = provisionalAnswers->regionsOfDefinition.find(failureKey);
            if ((given != provisionalAnswers->regionsOfDefinition.end()) && (given->second.generation == generation)) {
                markActionResultsProvisional();
                *rod = given->second.rod;
                if (isProjectFormat) {
                    *isProjectFormat = given->second.isProjectFormat;
                }

                return given->second.status;
            }
        }
        const ProvisionalActionResultsScope provisionalScope;
        // Cold, each input's query recurses into its own inputs, a stack frame chain as deep as the graph.
        warmInputRegionsOfDefinition(hash, time, view, mipmapLevel);

        const CleanHashSnapshot clean(getNode(), getCurrentRestrictedRenderContext());
        StatusEnum ret;
        {
            RECURSIVE_ACTION();


            ret = getRegionOfDefinition(hash, time, supportsRenderScaleMaybe() == eSupportsNo ? RenderScale::identity : scale, view, rod);

            if ( (ret != eStatusOK) && (ret != eStatusReplyDefault) ) {
                // Not cached: a failure can be transient (inputs not ready yet during a load), and
                // a content hash is reached again whenever its state is, so a cached failure would
                // replay there. Only a successfully computed empty RoD is cached.
                _imp->actionsCache->clearResults(hash);
                (*regionOfDefinitionFailures)[failureKey] = RegionOfDefinitionFailure { ret, *rod };

                return ret;
            }

            if ( rod->isNull() ) {
                // RoD is empty, which means output is black and transparent
                if (clean.allowsStoreUnder(hash) && !aborted()) {
                    if (!provisionalScope.provisional()) {
                        _imp->actionsCache->setRoDResult(hash, time, view, mipmapLevel, RectD());
                    } else if (ProvisionalAnswers* answers = provisionalAnswersToFill()) {
                        answers->regionsOfDefinition[failureKey] = ProvisionalRoD { generation, eStatusFailed, RectD(), false };
                    }
                }

                // What the cached result reports, so that whether the RoD came from the cache
                // never shows in the status.
                return eStatusFailed;
            }

            assert( (ret == eStatusOK || ret == eStatusReplyDefault) && (rod->x1 <= rod->x2 && rod->y1 <= rod->y2) );
        }
        bool isProject = ifInfiniteApplyHeuristic(hash, time, scale, view, rod);
        if (isProjectFormat) {
            *isProjectFormat = isProject;
        }
        assert(rod->x1 <= rod->x2 && rod->y1 <= rod->y2);

        //if (!isDuringStrokeCreation) {
        if (clean.allowsStoreUnder(hash) && !aborted()) {
            if (!provisionalScope.provisional()) {
                _imp->actionsCache->setRoDResult(hash, time, view, mipmapLevel, *rod);
            } else if (ProvisionalAnswers* answers = provisionalAnswersToFill()) {
                answers->regionsOfDefinition[failureKey] = ProvisionalRoD { generation, eStatusOK, *rod, isProject };
            }
        }

        //}
        // The cached result cannot tell a default reply from an explicit one, so neither can this.
        return eStatusOK;
    }
} // EffectInstance::getRegionOfDefinition_public

void
EffectInstance::getRegionsOfInterest_public(double time,
                                            const RenderScale& scale,
                                            const RectD& outputRoD, //!< effect RoD in canonical coordinates
                                            const RectD& renderWindow, //!< the region to be rendered in the output image, in Canonical Coordinates
                                            ViewIdx view,
                                            RoIMap* ret,
                                            const InputMatrixMapPtr& transforms,
                                            std::map<int, EffectInstancePtr>* reroutesMap)
{
    NON_RECURSIVE_ACTION();
    assert(outputRoD.x2 >= outputRoD.x1 && outputRoD.y2 >= outputRoD.y1);
    assert(renderWindow.x2 >= renderWindow.x1 && renderWindow.y2 >= renderWindow.y1);

    getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
    const bool transformed = transforms && reroutesMap;
    if (transformed) {
        transformInputRois(this, transforms, time, view, scale, ret, reroutesMap);
    }
    adjustInputRegionsOfInterest(time, scale, view, transformed ? transforms.get() : nullptr, ret);
}

FramesNeededMap
EffectInstance::getFramesNeeded_public(U64 hash,
                                       double time,
                                       ViewIdx view,
                                       unsigned int mipmapLevel,
                                       bool bypassCache)
{
    NON_RECURSIVE_ACTION();
    FramesNeededMap framesNeeded;
    if (!bypassCache && _imp->actionsCache->getFramesNeededResult(hash, time, view, mipmapLevel, &framesNeeded)) {
        return framesNeeded;
    }

    const CleanHashSnapshot clean(bypassCache ? NodePtr() : getNode(), bypassCache ? RenderContextPtr() : getCurrentRestrictedRenderContext());
    try {
        framesNeeded = getFramesNeeded(time, view);
    } catch (std::exception &e) {
        if ( !hasPersistentMessage() ) { // plugin may already have set a message
            setPersistentMessage( eMessageTypeError, e.what() );
        }
    }

    if (!bypassCache && clean.allowsStoreUnder(hash) && !aborted()) {
        _imp->actionsCache->setFramesNeededResult(hash, time, view, mipmapLevel, framesNeeded);
    }

    return framesNeeded;
}

bool
EffectInstance::hasCachedFrameRange(U64 hash) const
{
    double first = 0., last = 0.;

    return _imp->actionsCache->getTimeDomainResult(hash, &first, &last);
}

bool
EffectInstance::hasCachedRoD(U64 hash,
                             double time,
                             ViewIdx view,
                             unsigned int mipmapLevel) const
{
    RectD rod;

    return _imp->actionsCache->getRoDResult(hash, time, view, mipmapLevel, &rod);
}

void
EffectInstance::getFrameRange_public(U64 hash,
                                     double *first,
                                     double *last,
                                     bool bypasscache)
{
    double fFirst = 0., fLast = 0.;
    bool foundInCache = false;

    if (!bypasscache) {
        foundInCache = _imp->actionsCache->getTimeDomainResult(hash, &fFirst, &fLast);
    }
    if (foundInCache) {
        *first = std::floor(fFirst + 0.5);
        *last = std::floor(fLast + 0.5);
    } else {
        ///If this is running on a render thread, attempt to find the info in the thread-local storage.
        if ( QThread::currentThread() != qApp->thread() ) {
            EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
            if (tls && tls->currentRenderArgs.validArgs) {
                *first = tls->currentRenderArgs.firstFrame;
                *last = tls->currentRenderArgs.lastFrame;

                return;
            }
        }

        NON_RECURSIVE_ACTION();
        const CleanHashSnapshot clean(getNode(), getCurrentRestrictedRenderContext());
        getFrameRange(first, last);
        if (clean.allowsStoreUnder(hash)) {
            _imp->actionsCache->setTimeDomainResult(hash, *first, *last);
        }
    }
}

StatusEnum
EffectInstance::beginSequenceRender_public(double first,
                                           double last,
                                           double step,
                                           bool interactive,
                                           const RenderScale & scale,
                                           bool isSequentialRender,
                                           bool isRenderResponseToUserInteraction,
                                           bool draftMode,
                                           ViewIdx view,
                                           bool isOpenGLRender,
                                           const EffectInstance::OpenGLContextEffectDataPtr& glContextData)
{
    NON_RECURSIVE_ACTION();
    REPORT_CURRENT_THREAD_ACTION( kOfxImageEffectActionBeginSequenceRender, getNode() );
    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();
    assert(tls);
    ++tls->beginEndRenderCount;

    return beginSequenceRender(first, last, step, interactive, scale,
                               isSequentialRender, isRenderResponseToUserInteraction, draftMode, view, isOpenGLRender, glContextData);
}

StatusEnum
EffectInstance::endSequenceRender_public(double first,
                                         double last,
                                         double step,
                                         bool interactive,
                                         const RenderScale & scale,
                                         bool isSequentialRender,
                                         bool isRenderResponseToUserInteraction,
                                         bool draftMode,
                                         ViewIdx view,
                                         bool isOpenGLRender,
                                         const EffectInstance::OpenGLContextEffectDataPtr& glContextData)
{
    NON_RECURSIVE_ACTION();
    REPORT_CURRENT_THREAD_ACTION( kOfxImageEffectActionEndSequenceRender, getNode() );
    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();
    assert(tls);
    --tls->beginEndRenderCount;
    assert(tls->beginEndRenderCount >= 0);

    return endSequenceRender(first, last, step, interactive, scale, isSequentialRender, isRenderResponseToUserInteraction, draftMode, view, isOpenGLRender, glContextData);
}

EffectInstancePtr
EffectInstance::getOrCreateRenderInstance()
{
    QMutexLocker k(&_imp->renderClonesMutex);
    if (!_imp->isDoingInstanceSafeRender) {
        // The main instance is not rendering, use it
        _imp->isDoingInstanceSafeRender = true;
        return shared_from_this();
    }
    // Ok get a clone
    if (!_imp->renderClonesPool.empty()) {
        EffectInstancePtr ret =  _imp->renderClonesPool.front();
        _imp->renderClonesPool.pop_front();
        ret->_imp->isDoingInstanceSafeRender = true;
        return ret;
    }

    EffectInstancePtr clone = createRenderClone();
    if (!clone) {
        // We have no way but to use this node since the effect does not support render clones
        _imp->isDoingInstanceSafeRender = true;
        return shared_from_this();
    }
    clone->_imp->isDoingInstanceSafeRender = true;
    return clone;
}

void
EffectInstance::clearRenderInstances()
{
    QMutexLocker k(&_imp->renderClonesMutex);
    _imp->renderClonesPool.clear();
}

void
EffectInstance::releaseRenderInstance(const EffectInstancePtr& instance)
{
    if (!instance) {
        return;
    }
    QMutexLocker k(&_imp->renderClonesMutex);
    instance->_imp->isDoingInstanceSafeRender = false;
    if (instance.get() == this) {
        return;
    }

    // Make this instance available again
    _imp->renderClonesPool.push_back(instance);
}

/**
 * @brief This function calls the implementation specific attachOpenGLContext()
 **/
StatusEnum
EffectInstance::attachOpenGLContext_public(const OSGLContextPtr& glContext,
                                           EffectInstance::OpenGLContextEffectDataPtr* data)
{
    NON_RECURSIVE_ACTION();
    bool concurrentGLRender = supportsConcurrentOpenGLRenders();
    std::unique_ptr<QMutexLocker<QRecursiveMutex>> locker;
    if (concurrentGLRender) {
        locker.reset( new QMutexLocker(&_imp->attachedContextsMutex) );
    } else {
        _imp->attachedContextsMutex.lock();
    }

    OpenGLContextEffectsMap::iterator found = _imp->attachedContexts.find(glContext);
    if ( found != _imp->attachedContexts.end() ) {
        // The context is already attached
        *data = found->second;

        return eStatusOK;
    }


    StatusEnum ret = attachOpenGLContext(data);

    if ( (ret == eStatusOK) || (ret == eStatusReplyDefault) ) {
        // An effect that keeps no per-context state leaves the data unset, but the render and the detach still
        // track the context lock and the attachment through it.
        if (!*data) {
            *data = std::make_shared<OpenGLContextEffectData>();
        }
        if (!concurrentGLRender) {
            (*data)->setHasTakenLock(true);
        }
        _imp->attachedContexts.insert( std::make_pair(glContext, *data) );
    } else if (!concurrentGLRender) {
        // The concurrent case holds the mutex through the scoped locker, which releases it.
        _imp->attachedContextsMutex.unlock();
    }

    // Take the lock until dettach is called for plug-ins that do not support concurrent GL renders
    return ret;
}

void
EffectInstance::dettachAllOpenGLContexts()
{
    QMutexLocker<QRecursiveMutex> locker(&_imp->attachedContextsMutex);
    // Runs on the GUI thread when a node is deactivated, where the final
    // unset would otherwise drop Qt's own context.
    const OSGLContextBindingRestore restoreOnExit;

    for (EffectInstance::OpenGLContextEffectsMap::iterator it = _imp->attachedContexts.begin(); it != _imp->attachedContexts.end(); ++it) {
        OSGLContextPtr context = it->first.lock();
        // A context bound for a render is current on the render's thread, where a thread-exclusive one must stay.
        if (!context || (context->getRenderBindCount() != 0)) {
            continue;
        }
        context->setContextCurrentNoRender();
        if (it->second.use_count() == 1) {
            // If no render is using it, dettach the context
            dettachOpenGLContext(it->second);
        }
    }
    if ( !_imp->attachedContexts.empty() ) {
        OSGLContext::unsetCurrentContextNoRender();
    }
    _imp->attachedContexts.clear();
}

/**
 * @brief This function calls the implementation specific dettachOpenGLContext()
 **/
StatusEnum
EffectInstance::dettachOpenGLContext_public(const OSGLContextPtr& glContext, const EffectInstance::OpenGLContextEffectDataPtr& data)
{
    NON_RECURSIVE_ACTION();
    bool concurrentGLRender = supportsConcurrentOpenGLRenders();
    std::unique_ptr<QMutexLocker<QRecursiveMutex>> locker;
    if (concurrentGLRender) {
        locker.reset( new QMutexLocker(&_imp->attachedContextsMutex) );
    }


    bool mustUnlock = data->getHasTakenLock();
    EffectInstance::OpenGLContextEffectsMap::iterator found = _imp->attachedContexts.find(glContext);
    if ( found != _imp->attachedContexts.end() ) {
        _imp->attachedContexts.erase(found);
    }

    StatusEnum ret = dettachOpenGLContext(data);
    if (mustUnlock) {
        _imp->attachedContextsMutex.unlock();
    }

    return ret;
}

bool
EffectInstance::isSupportedComponent(int inputNb,
                                     const ImageLayerDesc& comp) const
{
    return getNode()->isSupportedComponent(inputNb, comp);
}

ImageBitDepthEnum
EffectInstance::getBestSupportedBitDepth() const
{
    return getNode()->getBestSupportedBitDepth();
}

bool
EffectInstance::isSupportedBitDepth(ImageBitDepthEnum depth) const
{
    return getNode()->isSupportedBitDepth(depth);
}

ImageLayerDesc
EffectInstance::findClosestSupportedComponents(int inputNb,
                                               const ImageLayerDesc& comp) const
{
    return getNode()->findClosestSupportedComponents(inputNb, comp);
}

void
EffectInstance::clearActionsCache()
{
    _imp->actionsCache->clearAll();
}



void
EffectInstance::getComponentsNeededAndProduced(double time,
                                               ViewIdx view,
                                               EffectInstance::ComponentsNeededMap* comps,
                                               double* passThroughTime,
                                               int* passThroughView,
                                               int* passThroughInputNb)
{
    std::bitset<4> processChannels;
    ProcessChannelsPerPlaneMap processChannelsPerPlane;
    std::list<ImageLayerDesc> passThroughLayers;
    getComponentsNeededDefault(time, view, comps, &passThroughLayers, passThroughTime, passThroughView, &processChannels, &processChannelsPerPlane, passThroughInputNb);
}

namespace {
class TLSFlagSetter {
public:
    explicit TLSFlagSetter(bool* flag)
        : _flag(flag)
    {
        *_flag = true;
    }

    ~TLSFlagSetter()
    {
        *_flag = false;
    }

    TLSFlagSetter(const TLSFlagSetter&) = delete;
    TLSFlagSetter& operator=(const TLSFlagSetter&) = delete;

private:
    bool* _flag;
};
} // anon namespace

bool
EffectInstance::isResolvingLayersPassThrough() const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    return tls && tls->resolvingLayersPassThrough;
}

bool
EffectInstance::processesNoChannel(double time,
                                   ViewIdx view) const
{
    return !isResolvingLayersPassThrough() && outputFollowsLayerKnob(time, view) && !getNode()->hasAtLeastOneChannelToProcess(time, view);
}

bool
EffectInstance::selectsOnlyLayersWithNoChannel(double time,
                                               ViewIdx view) const
{
    if (isResolvingLayersPassThrough() || !outputFollowsLayerKnob(time, view)) {
        return false;
    }
    std::vector<ResolvedLayer> selected;
    if (!getNode()->resolveLayerKnob(time, view, &selected) || selected.empty()) {
        return false;
    }
    for (std::vector<ResolvedLayer>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (it->channels.any()) {
            return false;
        }
    }

    return true;
}

void
EffectInstance::getLayersPassThroughInput(double time,
                                          ViewIdx view,
                                          int* inputNb,
                                          double* inputTime,
                                          ViewIdx* inputView,
                                          bool* isIdentity)
{
    *inputNb = getNode()->isNodeDisabled(time) ? getNode()->getDisabledInput() : getNode()->getPreferredInput();
    *inputTime = time;
    *inputView = view;
    if (isIdentity) {
        *isIdentity = false;
    }

    if ((getNInputs() == 0) || isResolvingLayersPassThrough()) {
        return;
    }

    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();
    double identityTime = time;
    ViewIdx identityView = view;
    int identityInputNb = -1;
    bool identity = false;
    // Its own slot, not the render-window identity cache: this answer is for the whole image and
    // skips the layer selection, so a render asking about its own window must not be served it.
    // It reads this effect's metadata, so it is stored under the metadata it read and kept only
    // where that metadata is final: not inside this effect's own identity rule, which hands out
    // the metadata being checked, nor inside its time-invariant derivation, which hands out
    // partial answers. Stored as getMetadata() stores, so an edit the hash does not yet reflect,
    // or a same-hash drop, leaves nothing behind; a render whose frame hash is not the node's
    // current one reads a snapshot this key does not name.
    // Keyed by the plain node hash, so cacheable only where the render hash carries no context key.
    NodePtr node = getNode();
    const CleanHashSnapshot clean(node, RenderContextPtr());
    const U64 generation = _imp->actionsCache->getMetadataGeneration();
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    U64 hash = 0;
    bool cacheable = !isCheckingIdentityForMetadata(this) && !tls->timeInvariantInProgress && !tls->timeInvariantInputsMetadata && node->getHashValueIfUpToDate(&hash) && (getRenderHash() == hash);
    if (!cacheable || !_imp->actionsCache->getPassThroughIdentityResult(hash, time, view, metadata, &identity, &identityInputNb, &identityView, &identityTime)) {
        {
            const TLSFlagSetter resolving(&tls->resolvingLayersPassThrough);
            identity = isIdentity_public(false, 0, time, RenderScale::identity, metadata->getOutputFormat(), view, &identityTime, &identityView, &identityInputNb);
        }
        if (cacheable && clean.allowsStoreUnder(hash)) {
            PassThroughIdentityResults results;
            results.metadata = metadata;
            results.identity = identity;
            results.inputIdentityNb = identityInputNb;
            results.inputIdentityTime = identityTime;
            results.inputView = identityView;
            _imp->actionsCache->setPassThroughIdentityResult(hash, time, view, results, generation);
        }
    }

    if (identity && (identityInputNb >= 0)) {
        *inputNb = identityInputNb;
        *inputTime = identityTime;
        *inputView = identityView;
        if (isIdentity) {
            *isIdentity = true;
        }
    } else if (identity && (identityInputNb == kIdentityInternalSource)) {
        // The output is none of the inputs' layers, so none of them passes through; the effect
        // presents its internal source's layers itself.
        *inputNb = -1;
    }
}

// The plane(s) the plug-in declared in its metadata for this clip: the Color plane at the
// declared channel count, or, for Furnace-style effects, a disparity/motion plane with its
// paired plane, since both must be rendered at once. RGBA until the metadata are set.
static void
getMetadataPlanes(const NodeMetadata& metadata,
                  int inputNb,
                  std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc metadataLayer, metadataPairedLayer;
    EffectInstance::getLayersFromMetadata(metadata, inputNb, &metadataLayer, &metadataPairedLayer);
    if (metadataLayer.getNumComponents() > 0) {
        planes->push_back(metadataLayer);
    }
    if (metadataPairedLayer.getNumComponents() > 0) {
        planes->push_back(metadataPairedLayer);
    }
    if (planes->empty()) {
        planes->push_back(ImageLayerDesc::getRGBAComponents());
    }
}

// A selected Color plane is produced at the channel count the clip's metadata declare rather
// than at the input stream's, so each clip maps it through its own metadata planes.
static void
appendSelectedPlanes(const std::vector<ResolvedLayer>& selected,
                     const std::list<ImageLayerDesc>& metadataPlanes,
                     std::list<ImageLayerDesc>* planes,
                     EffectInstance::ProcessChannelsPerPlaneMap* processChannelsPerPlane)
{
    for (std::vector<ResolvedLayer>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (it->desc.isColorLayer()) {
            for (std::list<ImageLayerDesc>::const_iterator plane = metadataPlanes.begin(); plane != metadataPlanes.end(); ++plane) {
                planes->push_back(*plane);
                if (processChannelsPerPlane) {
                    (*processChannelsPerPlane)[*plane] = it->channels;
                }
            }
        } else {
            planes->push_back(it->desc);
            if (processChannelsPerPlane) {
                (*processChannelsPerPlane)[it->desc] = it->channels;
            }
        }
    }
}

void
EffectInstance::getComponentsNeededDefault(double time, ViewIdx view,
                                           EffectInstance::ComponentsNeededMap* comps,
                                           std::list<ImageLayerDesc>* passThroughLayers,
                                           double* passThroughTime,
                                           int* passThroughView,
                                           std::bitset<4>* processChannels,
                                           ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                           int* passThroughInputNb)
{
    NodePtr node = getNode();
    const NodeMetadataConstPtr renderMetadata = getRenderMetadata(time, view);

    ViewIdx ptView;
    bool routesPassThroughInputOnly = false;
    getLayersPassThroughInput(time, view, passThroughInputNb, passThroughTime, &ptView, &routesPassThroughInputOnly);
    *passThroughView = ptView;
    passThroughLayers->clear();
    processChannelsPerPlane->clear();

    bool sourceInputsAreColorless = false;
    if (*passThroughInputNb != -1) {
        getAvailableLayers(*passThroughTime, ptView, *passThroughInputNb, passThroughLayers);
        sourceInputsAreColorless = getInput(*passThroughInputNb) && !containsColorStorage(*passThroughLayers);
        filterPassThroughLayers(*passThroughTime, ptView, passThroughLayers);
    }
    // Colour read from another input still makes the output's colour, e.g. Merge's A over a
    // colourless B. An effect that is an identity of its pass-through input, such as a Switch,
    // reads no other input, so another input's colour is not the output's.
    for (int i = 0; sourceInputsAreColorless && !routesPassThroughInputOnly && (i < getNInputs()); ++i) {
        if ((i != *passThroughInputNb) && !isInputMask(i) && inputPresentsColorStorage(this, time, view, i)) {
            sourceInputsAreColorless = false;
        }
    }

    // Resolve the layer knob once against the list it is bound to; the same selection is
    // read from every non-mask input and written to the output (no-shuffle invariant).
    std::vector<ResolvedLayer> selected;
    const bool hasLayerKnob = node->resolveLayerKnob(time, view, *passThroughInputNb, *passThroughTime, ptView, &selected);

    // The knob lists a colour plane on every stream, so on a colourless one an All or regex row
    // would otherwise resolve to colour, and a None row would fall back to the metadata colour
    // plane, either way producing a plane the inputs lack.
    const KnobIPtr layerKnob = node->getLayerKnob();
    const bool suppressColor = sourceInputsAreColorless && hasLayerKnob && !node->isTargetLayerKnob(layerKnob) && !layerKnobSelectsColorView(layerKnob);
    if (suppressColor) {
        std::vector<ResolvedLayer>::iterator newEnd = std::remove_if(selected.begin(), selected.end(), [](const ResolvedLayer& layer) {
            return layer.desc.isColorLayer();
        });
        selected.erase(newEnd, selected.end());
    }

    {
        std::list<ImageLayerDesc> metadataPlanes;
        getMetadataPlanes(*renderMetadata, -1, &metadataPlanes);

        std::list<ImageLayerDesc>& outputPlanes = (*comps)[-1];
        outputPlanes.clear();
        if (hasLayerKnob) {
            // Plug-ins that own their channel mask (see Node::adoptChannelQuad()) read their
            // R/G/B/A quad themselves; leaving processChannelsPerPlane empty for them makes
            // processChannelsForPlane() fall back to the node-wide bitset below, which stays
            // all-true, instead of the layer knob's row-0 buttons masking their output.
            appendSelectedPlanes(selected, metadataPlanes, &outputPlanes, node->pluginOwnsChannelMask() ? NULL : processChannelsPerPlane);
        }
        if (outputPlanes.empty()) {
            outputPlanes = metadataPlanes;
            if (suppressColor) {
                removeColorLayers(&outputPlanes);
            }
        }
    }

    std::list<ImageLayerDesc> producedPlanes;
    {
        std::list<ImageLayerDesc> declared;
        addProducedPlanes(time, view, &declared);
        std::list<ImageLayerDesc>& outputPlanes = (*comps)[-1];
        for (std::list<ImageLayerDesc>::const_iterator it = declared.begin(); it != declared.end(); ++it) {
            if ((it->getNumComponents() > 0) && (ImageLayerDesc::findEquivalentLayer(*it, outputPlanes.begin(), outputPlanes.end()) == outputPlanes.end())) {
                outputPlanes.push_back(*it);
                producedPlanes.push_back(*it);
            }
        }
        addProducedPlanesChannels(time, view, outputPlanes, processChannelsPerPlane);
    }

    processChannels->set();
    ProcessChannelsPerPlaneMap::const_iterator foundColor = processChannelsPerPlane->find(ImageLayerDesc::getRGBAComponents());
    if (foundColor != processChannelsPerPlane->end()) {
        *processChannels = foundColor->second;
    } else if (!processChannelsPerPlane->empty()) {
        processChannels->reset();
        for (ProcessChannelsPerPlaneMap::const_iterator it = processChannelsPerPlane->begin(); it != processChannelsPerPlane->end(); ++it) {
            *processChannels |= it->second;
        }
    }

    // A produced plane is the effect's own output, not a plane the layer knob chose, so the knob's
    // channel buttons say nothing about it: without an entry the render would take the node-wide
    // bits, which the GPU path, reading the map, never does. Filled after the node-wide bits so
    // they still describe only the planes the knob or the effect chose channels for.
    std::bitset<4> allChannels;
    allChannels.set();
    for (std::list<ImageLayerDesc>::const_iterator it = producedPlanes.begin(); it != producedPlanes.end(); ++it) {
        processChannelsPerPlane->insert(std::make_pair(*it, allChannels));
    }

    int maxInput = getNInputs();
    for (int i = 0; i < maxInput; ++i) {
        std::list<ImageLayerDesc>& inputPlanes = (*comps)[i];
        inputPlanes.clear();

        std::list<ImageLayerDesc> upstreamAvailableLayers;
        getAvailableLayers(time, view, i, &upstreamAvailableLayers);

        ImageLayerDesc maskComp;
        int channelMask = node->getMaskChannel(i, upstreamAvailableLayers, &maskComp);
        if ( (channelMask != -1) && (maskComp.getNumComponents() > 0) ) {
            inputPlanes.push_back(maskComp);
            continue;
        }

        std::list<ImageLayerDesc> readLayers;
        const bool declaresLayersRead = getInputLayersRead(i, time, view, &readLayers);
        if (declaresLayersRead) {
            inputPlanes = readLayers;
        } else {
            std::list<ImageLayerDesc> metadataPlanes;
            getMetadataPlanes(*renderMetadata, i, &metadataPlanes);
            if (hasLayerKnob) {
                appendSelectedPlanes(selected, metadataPlanes, &inputPlanes, NULL);
            }
            if (inputPlanes.empty()) {
                inputPlanes = metadataPlanes;
            }
        }

        // The "(Un)premult by" divisor is fetched from every non-mask input next to the planes
        // being processed, so the request pass must plan it too. A colour divisor already in the
        // list as a colour plane is not added again: findEquivalentLayer() would then be
        // choosing between two colour layouts for the plane being rendered.
        ImageLayerDesc divisorLayer;
        if ((node->getUnPremultChannel(upstreamAvailableLayers, &divisorLayer) != -1) && (divisorLayer.getNumComponents() > 0)) {
            bool planned = false;
            for (std::list<ImageLayerDesc>::const_iterator it = inputPlanes.begin(); it != inputPlanes.end(); ++it) {
                if (divisorLayer.isColorLayer() ? it->isColorLayer() : (*it == divisorLayer)) {
                    planned = true;
                    break;
                }
            }
            if (!planned) {
                inputPlanes.push_back(divisorLayer);
            }
        }

        // A produced plane is read from an input only to be edited there, so an input that lacks
        // it cannot supply it, and asking would fetch that input a second time outside the plan.
        for (std::list<ImageLayerDesc>::const_iterator it = producedPlanes.begin(); it != producedPlanes.end(); ++it) {
            if (ImageLayerDesc::findEquivalentLayer(*it, upstreamAvailableLayers.begin(), upstreamAvailableLayers.end()) == upstreamAvailableLayers.end()) {
                continue;
            }
            if (ImageLayerDesc::findEquivalentLayer(*it, inputPlanes.begin(), inputPlanes.end()) == inputPlanes.end()) {
                inputPlanes.push_back(*it);
            }
        }
    }
    addInputLayersNeeded(time, view, producedPlanes, comps);
} // EffectInstance::getComponentsNeededDefault

void
EffectInstance::computeComponentsNeededAndProduced(double time,
                                                   ViewIdx view,
                                                   EffectInstance::ComponentsNeededMap* comps,
                                                   std::list<ImageLayerDesc>* passThroughLayers,
                                                   double* passThroughTime,
                                                   int* passThroughView,
                                                   std::bitset<4>* processChannels,
                                                   ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                                   int* passThroughInputNb)
{
    // A node disabled at `time`, one that outputs its pass-through input unchanged there, or one
    // whose selection picks layers but none of their channels (an identity of that input, as
    // isIdentity_public() answers) produces no layer of its own and every layer of that input
    // passes through. A target layer the input lacks is then not presented, as nothing would
    // write it. A selection that picks no layer at all falls back to the metadata planes below.
    if (getNode()->isNodeDisabled(time) || presentsOnlyPassThroughLayers(time, view) || selectsOnlyLayersWithNoChannel(time, view)) {
        ViewIdx ptView;
        getLayersPassThroughInput(time, view, passThroughInputNb, passThroughTime, &ptView);
        *passThroughView = ptView;

        comps->clear();
        (*comps)[-1];
        int maxInput = getNInputs();
        for (int i = 0; i < maxInput; ++i) {
            (*comps)[i];
        }

        passThroughLayers->clear();
        if (*passThroughInputNb != -1) {
            getAvailableLayers(*passThroughTime, ptView, *passThroughInputNb, passThroughLayers);
        }
        processChannels->set();
        processChannelsPerPlane->clear();

        return;
    }

    // A deep stream always carries colour, so the default path's colourless-stream handling has
    // nothing to do here. The split is by exact layout rather than findEquivalentLayer(), which
    // sees every colour layout as one layer: a node that narrows or widens its input's colour,
    // or drops a layer, would otherwise go on presenting the input's.
    if (producesDeepData()) {
        std::list<ImageLayerDesc> deepLayers;
        getDeepLayers(time, view, &deepLayers);

        ViewIdx ptView;
        getLayersPassThroughInput(time, view, passThroughInputNb, passThroughTime, &ptView);
        *passThroughView = ptView;

        passThroughLayers->clear();
        if (*passThroughInputNb != -1) {
            std::list<ImageLayerDesc> upstreamLayers;
            getAvailableLayers(*passThroughTime, ptView, *passThroughInputNb, &upstreamLayers);
            for (std::list<ImageLayerDesc>::const_iterator it = upstreamLayers.begin(); it != upstreamLayers.end(); ++it) {
                if (containsIdenticalLayer(deepLayers, *it)) {
                    passThroughLayers->push_back(*it);
                }
            }
            filterPassThroughLayers(*passThroughTime, ptView, passThroughLayers);
        }

        comps->clear();
        std::list<ImageLayerDesc>& outputLayers = (*comps)[-1];
        for (std::list<ImageLayerDesc>::const_iterator it = deepLayers.begin(); it != deepLayers.end(); ++it) {
            if (!containsIdenticalLayer(*passThroughLayers, *it)) {
                outputLayers.push_back(*it);
            }
        }
        int maxInput = getNInputs();
        for (int i = 0; i < maxInput; ++i) {
            (*comps)[i];
        }

        processChannels->set();
        processChannelsPerPlane->clear();

        return;
    }

    if ( !isMultiPlanar() ) {
        getComponentsNeededDefault(time, view, comps, passThroughLayers, passThroughTime, passThroughView, processChannels, processChannelsPerPlane, passThroughInputNb);
        return;
    }


    // call the getClipComponents action

    getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);

    // upstreamAvailableLayers now contain all available layers in input of this node
    // Remove from this list all layers produced from this node to get the pass-through layers list
    std::list<ImageLayerDesc>& outputLayers = (*comps)[-1];

    // Ensure the plug-in made the metadata layer available.
    if (producesMetadataLayerImplicitly()) {
        std::list<ImageLayerDesc> metadataLayers;
        ImageLayerDesc metadataLayer, metadataPairedLayer;
        getLayersFromMetadata(*getRenderMetadata(time, view), -1, &metadataLayer, &metadataPairedLayer);
        if (metadataPairedLayer.getNumComponents() > 0) {
            metadataLayers.push_back(metadataPairedLayer);
        }
        if (metadataLayer.getNumComponents() > 0) {
            metadataLayers.push_back(metadataLayer);
        }
        if (*passThroughInputNb >= 0) {
            // Most effects can make colour without their pass-through input's (a generator, or one
            // reading another input), so only an effect whose colour comes from that input alone
            // loses the plane when the input has none; an encoder would otherwise write zeros.
            if (producesColorOnlyFromPassThroughInput() && inputPresentsNoColorStorage(this, *passThroughTime, ViewIdx(*passThroughView), *passThroughInputNb)) {
                removeColorLayers(&metadataLayers);
            }
        }
        mergeLayersList(metadataLayers, &outputLayers);
    }

    // If the plug-in does not block upstream layers, recurse up-stream on the pass-through input to get available components.
    PassThroughEnum passThrough = isPassThroughForNonRenderedLayers();
    if (*passThroughInputNb != -1 && ((passThrough == ePassThroughPassThroughNonRenderedLayers) || (passThrough == ePassThroughRenderAllRequestedLayers))) {

        std::list<ImageLayerDesc> upstreamAvailableLayers;
        getAvailableLayers(*passThroughTime, ViewIdx(*passThroughView), *passThroughInputNb, &upstreamAvailableLayers);

        removeFromLayersList(outputLayers, &upstreamAvailableLayers);

        filterPassThroughLayers(*passThroughTime, ViewIdx(*passThroughView), &upstreamAvailableLayers);

        *passThroughLayers = upstreamAvailableLayers;

    } // if pass-through for layers

    processChannels->set();
    processChannelsPerPlane->clear();
} // EffectInstance::computeComponentsNeededAndProduced

// The produced and pass-through layers merged into presentLayers, the Color layer first.
static void
appendPresentLayers(const EffectInstance::ComponentsNeededResults& results,
                    std::list<ImageLayerDesc>* presentLayers)
{
    std::list<ImageLayerDesc> layers = results.passThroughLayers;
    EffectInstance::ComponentsNeededMap::const_iterator foundOutput = results.neededComps.find(-1);
    if (foundOutput != results.neededComps.end()) {
        mergeLayersList(foundOutput->second, &layers);
    }
    for (std::list<ImageLayerDesc>::iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->isColorLayer()) {
            presentLayers->push_front(*it);
            layers.erase(it);
            break;
        }
    }
    mergeLayersList(layers, presentLayers);
}

void
EffectInstance::markComponentsProvisional()
{
    computingProvisionalComponents = true;
}

void
EffectInstance::markActionResultsProvisional()
{
    computingProvisionalActionResults = true;
}

EffectInstance::ComponentsNeededResultsPtr
EffectInstance::getComponentsNeededAndProducedShared(U64 hash,
                                                     double time,
                                                     ViewIdx view)
{
    RECURSIVE_ACTION();

    ComponentsNeededResultsPtr cached = _imp->actionsCache->getComponentsNeededResults(hash, time, view);
    if (cached) {
        return cached;
    }

    const CleanHashSnapshot clean(getNode(), getCurrentRestrictedRenderContext());
    std::shared_ptr<ComponentsNeededResults> results = std::make_shared<ComponentsNeededResults>();
    int passThroughView = 0;
    const bool outerProvisional = computingProvisionalComponents;
    computingProvisionalComponents = false;
    computeComponentsNeededAndProduced(time, view, &results->neededComps, &results->passThroughLayers, &results->passThroughTime, &passThroughView,
                                       &results->processChannels, &results->processChannelsPerPlane, &results->passThroughInputNb);
    const bool provisional = computingProvisionalComponents;
    // A provisional answer upstream makes the caller's answer, computed from it, provisional too.
    computingProvisionalComponents = outerProvisional || provisional;
    results->passThroughView = ViewIdx(passThroughView);

    // Kept apart, so a getPresentLayers() on a hit builds nothing.
    appendPresentLayers(*results, &results->presentLayers);

    // Computed while this effect's own isIdentity() is choosing its pass-through input, the
    // result used the preferred-input fallback and must not outlive that query.
    if (!provisional && !isResolvingLayersPassThrough() && clean.allowsStoreUnder(hash)) {
        _imp->actionsCache->setComponentsNeededResults(hash, time, view, results);
    }

    return results;
}

void
EffectInstance::getComponentsNeededAndProduced_public(U64 hash,
                                                      double time,
                                                      ViewIdx view,
                                                      EffectInstance::ComponentsNeededMap* comps,
                                                      std::list<ImageLayerDesc>* passThroughLayers,
                                                      double* passThroughTime,
                                                      int* passThroughView,
                                                      std::bitset<4>* processChannels,
                                                      ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                                      int* passThroughInputNb)
{
    ComponentsNeededResultsPtr results = getComponentsNeededAndProducedShared(hash, time, view);

    *comps = results->neededComps;
    *passThroughLayers = results->passThroughLayers;
    *passThroughTime = results->passThroughTime;
    *passThroughView = results->passThroughView;
    *processChannels = results->processChannels;
    *processChannelsPerPlane = results->processChannelsPerPlane;
    *passThroughInputNb = results->passThroughInputNb;
} // EffectInstance::getComponentsNeededAndProduced_public

std::bitset<4>
EffectInstance::getProcessChannelsForPlane(U64 hash,
                                           double time,
                                           ViewIdx view,
                                           const ImageLayerDesc& plane)
{
    ComponentsNeededResultsPtr results = getComponentsNeededAndProducedShared(hash, time, view);

    ProcessChannelsPerPlaneMap::const_iterator found = results->processChannelsPerPlane.find(plane);
    if (found != results->processChannelsPerPlane.end()) {
        return found->second;
    }

    std::bitset<4> all;
    all.set();

    return all;
}

EffectInstance::ComponentsNeededResultsPtr
EffectInstance::getPresentLayersResults(double time, ViewIdx view, int inputNb)
{
    EffectInstancePtr effect;
    if (inputNb >= 0) {
        effect = getInput(inputNb);
    } else {
        effect = shared_from_this();
    }
    if (!effect) {
        return ComponentsNeededResultsPtr();
    }

    // An input's layers are read under the context this effect requests it under, the pass-through
    // input's among them, so the layers a node passes through are those its input makes there.
    RenderContextPtr inputContext;
    const bool overlaid = getInputActionContext(inputNb, time, view, &inputContext);
    ActionContextScope acting(overlaid, inputContext);

    // Key this query on the queried effect's own hash: it caches into that effect's ActionsCache, and a foreign
    // (caller's) hash would pollute or stale-serve that cache independently of the effect's own invalidation.
    return effect->getComponentsNeededAndProducedShared(effect->getRenderHash(), time, view);
}

std::shared_ptr<const std::list<ImageLayerDesc>>
EffectInstance::getPresentLayersShared(double time, ViewIdx view, int inputNb)
{
    ComponentsNeededResultsPtr results = getPresentLayersResults(time, view, inputNb);
    if (!results) {
        return std::shared_ptr<const std::list<ImageLayerDesc>>();
    }

    return std::shared_ptr<const std::list<ImageLayerDesc>>(results, &results->presentLayers);
}

void
EffectInstance::getPresentLayers(double time, ViewIdx view, int inputNb, std::list<ImageLayerDesc>* presentLayers)
{
    ComponentsNeededResultsPtr results = getPresentLayersResults(time, view, inputNb);
    if (!results) {
        return;
    }
    if (presentLayers->empty()) {
        *presentLayers = results->presentLayers;
    } else {
        appendPresentLayers(*results, presentLayers);
    }
} // getPresentLayers

void
EffectInstance::getDeepLayers(double time,
                              ViewIdx view,
                              std::list<ImageLayerDesc>* layers)
{
    int inputNb = -1;
    double inputTime = time;
    ViewIdx inputView = view;

    getLayersPassThroughInput(time, view, &inputNb, &inputTime, &inputView);
    if (inputNb == -1) {
        return;
    }
    getPresentLayers(inputTime, inputView, inputNb, layers);
}

void
EffectInstance::getAvailableLayers(double time, ViewIdx view, int inputNb, std::list<ImageLayerDesc>* availableLayers)
{
    getPresentLayers(time, view, inputNb, availableLayers);

    // In output, also make available every layer registered at the project level, whether or not
    // this stream currently carries it (a target knob may create it on write).
    if (inputNb == -1) {

        std::list<ImageLayerDesc> projectLayers = getRegisteredProjectLayersList(getApp()->getProject());
        // The registry's colour entry is the RGBA layout; merging it would replace the stream's own
        // colour layout, since mergeLayersList() treats every colour layout as the same layer.
        const bool streamHasColor = std::any_of(availableLayers->begin(), availableLayers->end(),
                                                [](const ImageLayerDesc& layer) { return layer.isColorLayer(); });
        if (streamHasColor) {
            projectLayers.remove_if([](const ImageLayerDesc& layer) { return layer.isColorLayer(); });
        }
        mergeLayersList(projectLayers, availableLayers);
    }

} // getAvailableLayers

void
EffectInstance::getColorWriteBits(const ImageLayerDesc& storage,
                                  std::bitset<4>* bits) const
{
    bits->reset();

    NodePtr node = getNode();
    KnobIPtr layerKnob = node ? node->getLayerKnob() : KnobIPtr();
    const std::list<ImageLayerDesc> present(1, storage);
    std::vector<ResolvedLayer> selected;
    if (const KnobChannelSet* channelSet = dynamic_cast<const KnobChannelSet*>(layerKnob.get())) {
        selected = channelSet->resolve(present);
    } else if (const KnobLayerSelect* layerSelect = dynamic_cast<const KnobLayerSelect*>(layerKnob.get())) {
        ResolvedLayer one;
        if (layerSelect->resolve(present, &one)) {
            selected.push_back(one);
        }
    }
    for (std::vector<ResolvedLayer>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (it->desc.isColorLayer()) {
            *bits |= it->channels;
        }
    }
}

LayerKnobSpec
EffectInstance::getLayerKnobSpec() const
{
    if (isMultiPlanar() || isReader() || isWriter() || getOutputDataKind() != eDataKindImage || getPluginID().rfind("uk.co.thefoundry.furnace", 0) != std::string::npos) {
        return LayerKnobSpec();
    }

    return LayerKnobSpec(LayerKnobSpec::eKindChannelSet, LayerKnobSpec::eRoleInputBound, true);
}

int
EffectInstance::getMaskChannel(int inputNb, const std::list<ImageLayerDesc>& availableLayers, ImageLayerDesc* comps) const
{
    return getNode()->getMaskChannel(inputNb, availableLayers, comps);
}

bool
EffectInstance::isMaskEnabled(int inputNb) const
{
    return getNode()->isMaskEnabled(inputNb);
}

bool
EffectInstance::resolveInputPlaneForRender(int inputNb,
                                           double time,
                                           ViewIdx view,
                                           ImageLayerDesc* layer,
                                           int* maskChannel)
{
    ImageLayerDesc metadataLayer, metadataPairedLayer;

    getLayersFromMetadata(*getRenderMetadata(time, view), inputNb, &metadataLayer, &metadataPairedLayer);

    return resolveInputPlaneForRender(inputNb, time, view, metadataLayer, layer, maskChannel);
}

bool
EffectInstance::resolveInputPlaneForRender(int inputNb,
                                           double time,
                                           ViewIdx view,
                                           const ImageLayerDesc& fallbackLayer,
                                           ImageLayerDesc* layer,
                                           int* maskChannel)
{
    *layer = ImageLayerDesc();
    if (maskChannel) {
        *maskChannel = -1;
    }

    NodePtr node = getNode();
    std::list<ImageLayerDesc> availableLayers;
    ImageLayerDesc maskLayer;
    int maskChannelIndex = -1;
    bool maskResolved = false;

    ComponentsNeededMapPtr neededComps;
    getThreadLocalNeededComponents(&neededComps);
    const std::list<ImageLayerDesc>* neededPlanes = NULL;
    if (neededComps) {
        ComponentsNeededMap::const_iterator found = neededComps->find(inputNb);
        if (found != neededComps->end()) {
            neededPlanes = &found->second;
        }
    }

    if (neededPlanes) {
        if (neededPlanes->empty()) {
            // A multiplanar effect, or a mask input, that declared no plane for this input.
            *layer = fallbackLayer;
        } else {
            // No-shuffle invariant: a node rendering plane L reads plane L from every
            // non-mask input and writes plane L; the channels of L it does not process
            // are copied from the preferred input's plane L. The needed list carries
            // every plane the node renders, so the entry equivalent to the plane being
            // rendered is picked; only a list without it (mask inputs, multiplanar
            // effects) yields the front.
            *layer = neededPlanes->front();
            ImageLayerDesc layerBeingRendered;
            if (getThreadLocalOutputLayerBeingRendered(&layerBeingRendered) && (layerBeingRendered.getNumComponents() > 0)) {
                std::list<ImageLayerDesc>::const_iterator equivalent = ImageLayerDesc::findEquivalentLayer(layerBeingRendered, neededPlanes->begin(), neededPlanes->end());
                if (equivalent != neededPlanes->end()) {
                    *layer = *equivalent;
                }
            }
        }
    } else {
        // Analysis, or an effect without any input: no render action planned the planes.
        getAvailableLayers(time, view, inputNb, &availableLayers);
        maskChannelIndex = node->getMaskChannel(inputNb, availableLayers, &maskLayer);
        maskResolved = true;

        std::vector<ResolvedLayer> selected;
        if ((maskChannelIndex != -1) && (maskLayer.getNumComponents() > 0)) {
            *layer = maskLayer;
        } else if (node->resolveLayerKnob(time, view, &selected) && !selected.empty() && !selected.front().desc.isColorLayer()) {
            *layer = selected.front().desc;
        } else {
            *layer = fallbackLayer;
        }
    }

    if (maskChannel) {
        if (!maskResolved) {
            getAvailableLayers(time, view, inputNb, &availableLayers);
            maskChannelIndex = node->getMaskChannel(inputNb, availableLayers, &maskLayer);
        }
        if ((maskChannelIndex != -1) && (maskLayer.getNumComponents() > 0)) {
            *maskChannel = maskChannelIndex;
        }
    }

    return layer->getNumComponents() > 0;
} // EffectInstance::resolveInputPlaneForRender

bool
EffectInstance::onKnobValueChanged(KnobI* /*k*/,
                                   ValueChangedReasonEnum /*reason*/,
                                   double /*time*/,
                                   ViewSpec /*view*/,
                                   bool /*originatedFromMainThread*/)
{
    return false;
}

bool
EffectInstance::getThreadLocalRenderedLayers(std::map<ImageLayerDesc, EffectInstance::LayerToRender>* outputLayers,
                                             ImageLayerDesc* layerBeingRendered,
                                             RectI* renderWindow) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (tls && tls->currentRenderArgs.validArgs) {
        assert(!tls->currentRenderArgs.outputLayers.empty());
        *layerBeingRendered = tls->currentRenderArgs.outputLayerBeingRendered;
        *outputLayers = tls->currentRenderArgs.outputLayers;
        *renderWindow = tls->currentRenderArgs.renderWindowPixel;

        return true;
    }

    return false;
}

bool
EffectInstance::getThreadLocalOutputLayerBeingRendered(ImageLayerDesc* layer) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (tls && tls->currentRenderArgs.validArgs) {
        *layer = tls->currentRenderArgs.outputLayerBeingRendered;

        return true;
    }

    return false;
}

void
EffectInstance::setThreadLocalUnPremultDivisor(const ImagePtr& image,
                                               const ImageLayerDesc& layer,
                                               int channelIndex)
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls || !tls->currentRenderArgs.validArgs) {
        return;
    }
    tls->currentRenderArgs.unPremultDivisorImage = image;
    tls->currentRenderArgs.unPremultDivisorLayer = layer;
    tls->currentRenderArgs.unPremultDivisorChannel = channelIndex;
}

bool
EffectInstance::getThreadLocalUnPremultDivisor(ImagePtr* image,
                                               ImageLayerDesc* layer,
                                               int* channelIndex) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls || !tls->currentRenderArgs.validArgs || !tls->currentRenderArgs.unPremultDivisorImage) {
        return false;
    }
    *image = tls->currentRenderArgs.unPremultDivisorImage;
    *layer = tls->currentRenderArgs.unPremultDivisorLayer;
    *channelIndex = tls->currentRenderArgs.unPremultDivisorChannel;

    return true;
}

bool
EffectInstance::getThreadLocalNeededComponents(ComponentsNeededMapPtr* neededComps) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (tls && tls->currentRenderArgs.validArgs) {
        assert(!tls->currentRenderArgs.outputLayers.empty());
        *neededComps = tls->currentRenderArgs.compsNeeded;

        return true;
    }

    return false;
}

void
EffectInstance::updateThreadLocalRenderTime(double time)
{
    if ( QThread::currentThread() != qApp->thread() ) {
        EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
        if (tls && tls->currentRenderArgs.validArgs) {
            tls->currentRenderArgs.time = time;
        }
    }
}

bool
EffectInstance::isDuringPaintStrokeCreationThreadLocal() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (args) {
        return args->isDuringPaintStrokeCreation;
    }

    return getNode()->isDuringPaintStrokeCreation();
}

void
EffectInstance::redrawOverlayInteract()
{
    if ( isDoingInteractAction() ) {
        getApp()->queueRedrawForAllViewers();
    } else {
        getApp()->redrawAllViewers();
    }
}

RenderScale
EffectInstance::getOverlayInteractRenderScale() const
{
    RenderScale renderScale;

    if (isDoingInteractAction() && _imp->overlaysViewport) {
        renderScale = RenderScale::fromMipmapLevel(_imp->overlaysViewport->getCurrentMipmapLevel());
    }

    return renderScale;
}

void
EffectInstance::pushUndoCommand(UndoCommand* command)
{
    UndoCommandPtr ptr(command);

    getNode()->pushUndoCommand(ptr);
}

void
EffectInstance::pushUndoCommand(const UndoCommandPtr& command)
{
    getNode()->pushUndoCommand(command);
}

bool
EffectInstance::setCurrentCursor(CursorEnum defaultCursor)
{
    if ( !isDoingInteractAction() ) {
        return false;
    }
    getNode()->setCurrentCursor(defaultCursor);

    return true;
}

bool
EffectInstance::setCurrentCursor(const QString& customCursorFilePath)
{
    if ( !isDoingInteractAction() ) {
        return false;
    }

    return getNode()->setCurrentCursor(customCursorFilePath);
}

void
EffectInstance::addOverlaySlaveParam(const KnobIPtr& knob)
{
    _imp->overlaySlaves.push_back(knob);
}

bool
EffectInstance::isOverlaySlaveParam(const KnobI* knob) const
{
    for (std::list<KnobIWPtr>::const_iterator it = _imp->overlaySlaves.begin(); it != _imp->overlaySlaves.end(); ++it) {
        KnobIPtr k = it->lock();
        if (!k) {
            continue;
        }
        if (k.get() == knob) {
            return true;
        }
    }

    return false;
}

bool
EffectInstance::onKnobValueChanged_public(KnobI* k,
                                          ValueChangedReasonEnum reason,
                                          double time,
                                          ViewSpec view,
                                          bool originatedFromMainThread)
{
    NodePtr node = getNode();

    ///If the param changed is a button and the node is disabled don't do anything which might
    ///trigger an analysis
    if ( (reason == eValueChangedReasonUserEdited) && dynamic_cast<KnobButton*>(k) && node->isNodeDisabled() ) {
        return false;
    }

    if (reason != eValueChangedReasonTimeChanged) {
        invalidateOverlayDrawList();
    }

    // for image readers, image writers, and video writers, frame range must be updated before kOfxActionInstanceChanged is called on kOfxImageEffectFileParamName
    bool mustCallOnFileNameParameterChanged = false;
    if ( (reason != eValueChangedReasonTimeChanged) && ( isReader() || isWriter() ) && k && (k->getName() == kOfxImageEffectFileParamName) ) {
        node->computeFrameRangeForReader(k);
        mustCallOnFileNameParameterChanged = true;
    }

    if ((reason != eValueChangedReasonTimeChanged) && getApp()->isDraftRenderEnabled()) {
        getApp()->noteDraftEdit(node);
    }

    bool ret = false;

    // assert(!(view.isAll() || view.isCurrent())); // not yet implemented
    const ViewIdx viewIdx( ( view.isAll() || view.isCurrent() ) ? 0 : view );
    bool wasFormatKnobCaught = node->handleFormatKnob(k);
    KnobHelper* kh = dynamic_cast<KnobHelper*>(k);
    assert(kh);

    // While creating a PyPlug, never handle changes, but call syncPrivateData before any other action,
    // fixes https://github.com/MrKepzie/Natron/issues/1637. A toolset's nodes are not a PyPlug's
    // contents: their panels must follow the values the toolset sets, as they would for the user.
    if (getApp()->isCreatingPythonGroupContents() && kh && kh->isDeclaredByPlugin() && !wasFormatKnobCaught) {
        // synced before the next time-invariant clip preferences (see deriveTimeInvariantMetadata())
        QMutexLocker l(&_imp->mustSyncPrivateDataMutex);
        _imp->mustSyncPrivateData = true;
    } else if (kh && kh->isDeclaredByPlugin() && !wasFormatKnobCaught) {
        // Upstream frame args are installed on demand by getImage if instanceChanged pulls an input.
        ParallelRenderArgsSetterPtr setter;
        if (reason != eValueChangedReasonTimeChanged) {
            AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
            const bool isRenderUserInteraction = true;
            const bool isSequentialRender = false;
            AbortableThread* isAbortable = dynamic_cast<AbortableThread*>( QThread::currentThread() );
            if (isAbortable) {
                isAbortable->setAbortInfo( isRenderUserInteraction, abortInfo, node->getEffectInstance() );
            }
#ifdef BOOST_NO_CXX11_VARIADIC_TEMPLATES
            setter.reset(new ParallelRenderArgsSetter(time,
                                                      viewIdx, // view
                                                      isRenderUserInteraction, // isRenderUserInteraction
                                                      isSequentialRender, // isSequential
                                                      abortInfo, // abortInfo
                                                      node, // treeRoot
                                                      0, // texture index
                                                      getApp()->getTimeLine().get(),
                                                      NodePtr(), // activeRotoPaintNode
                                                      true, // isAnalysis
                                                      false, // draftMode
                                                      RenderStatsPtr(),
                                                      false)); // setUpstreamArgs
#else
            setter = std::make_shared<ParallelRenderArgsSetter>(time,
                                                                viewIdx, // view
                                                                isRenderUserInteraction, // isRenderUserInteraction
                                                                isSequentialRender, // isSequential
                                                                abortInfo, // abortInfo
                                                                node, // treeRoot
                                                                0, // texture index
                                                                getApp()->getTimeLine().get(),
                                                                NodePtr(), // activeRotoPaintNode
                                                                true, // isAnalysis
                                                                false, // draftMode
                                                                RenderStatsPtr(),
                                                                false); // setUpstreamArgs
#endif
            const std::map<NodePtr, ParallelRenderArgsPtr>& installed = setter->getInstalledArgs();
            const std::map<NodePtr, ParallelRenderArgsPtr>::const_iterator own = installed.find(node);
            if ((own != installed.end()) && own->second) {
                own->second->isInstanceChangedAction = true;
            }
        }
        {
            RECURSIVE_ACTION();
            REPORT_CURRENT_THREAD_ACTION( kOfxActionInstanceChanged, getNode() );
            // Map to a plug-in known reason
            if (reason == eValueChangedReasonNatronGuiEdited) {
                reason = eValueChangedReasonUserEdited;
            } 
            ret |= knobChanged(k, reason, view, time, originatedFromMainThread);
        }
    }

    // for video readers, frame range must be updated after kOfxActionInstanceChanged is called on kOfxImageEffectFileParamName
    if (mustCallOnFileNameParameterChanged) {
        node->onFileNameParameterChanged(k);
    }

    if ( kh && ( QThread::currentThread() == qApp->thread() ) &&
         originatedFromMainThread && ( reason != eValueChangedReasonTimeChanged) ) {
        ///Run the following only in the main-thread
        if ((hasOverlay() || hasOverlayDrawList()) && node->shouldDrawOverlay() && !node->hasHostOverlayForParam(k)) {
            // Some plugins (e.g. by digital film tools) forget to set kOfxInteractPropSlaveToParam.
            // Most hosts trigger a redraw if the plugin has an active overlay.
            incrementRedrawNeededCounter();

            if ( !isDequeueingValuesSet() && (getRecursionLevel() == 0) && checkIfOverlayRedrawNeeded() ) {
                redrawOverlayInteract();
            }
        }
        if (isOverlaySlaveParam(kh)) {
            kh->redraw();
        }
    }

    ret |= node->onEffectKnobValueChanged(k, reason);

    // What RFVRead nodes list follows the variables, and the time a parameter of a time node on
    // their path moves them to.
    if (k && (reason != eValueChangedReasonTimeChanged) && (QThread::currentThread() == qApp->thread()) && (k->getEvaluateOnChange() || (RFV::findDeclaredVariable(this, k->getName()).get() == k))) {
        RFV::scheduleReaderRefresh(getApp());
    }

    //Don't call the python callback if the reason is time changed
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }

    KnobButton* isButton = dynamic_cast<KnobButton*>(k);
    if (isButton && isButton->isUserKnob() && ((reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited)) && (QThread::currentThread() == qApp->thread()) && !(getApp() && getApp()->isReplayingUndo())) {
        isButton->runScript();
    }

    /// If there's a knobChanged Python callback, run it
    // Undoing or redoing recorded edits replays what the callback did, so it must not run again.
    std::string pythonCB = getNode()->getKnobChangedCallback();

    if (!pythonCB.empty() && !(getApp() && getApp()->isReplayingUndo())) {
        bool userEdited = reason == eValueChangedReasonNatronGuiEdited ||
                          reason == eValueChangedReasonUserEdited;
        _imp->runChangedParamCallback(k, userEdited, pythonCB);
    }

    ///Refresh the dynamic properties that can be changed during the instanceChanged action
    node->refreshDynamicProperties();

    ///Clear input images pointers that were stored in getImage() for the main-thread.
    ///This is safe to do so because if this is called while in render() it won't clear the input images
    ///pointers for the render thread. This is helpful for analysis effects which call getImage() on the main-thread
    ///and whose render() function is never called.
    _imp->clearInputImagePointers();

    // If there are any render clones, kill them as the plug-in might have changed internally
    clearRenderInstances();

    return ret;
} // onKnobValueChanged_public

void
EffectInstance::clearLastRenderedImage()
{
}

/**
 * @brief Returns a pointer to the first non disabled upstream node.
 * When cycling through the tree, we prefer non optional inputs and we span inputs
 * from last to first.
 **/
EffectInstancePtr
EffectInstance::getNearestNonDisabled(double time) const
{
    NodePtr node = getNode();

    if (!node->isNodeDisabled(time)) {
        return node->getEffectInstance();
    } else if (node->getDeclaredDisabledInput() != -1) {
        const EffectInstancePtr passThrough = getInput(node->getDeclaredDisabledInput());
        const EffectInstancePtr inputRet = passThrough ? passThrough->getNearestNonDisabled(time) : EffectInstancePtr();

        return inputRet ? inputRet : node->getEffectInstance();
    } else {
        const int mainInput = getMainInput();
        if (mainInput >= 0) {
            const EffectInstancePtr input = getInput(mainInput);

            return input ? input->getNearestNonDisabled(time) : node->getEffectInstance();
        }
        ///Test all inputs recursively, going from last to first, preferring non optional inputs.
        std::list<EffectInstancePtr> nonOptionalInputs;
        std::list<EffectInstancePtr> optionalInputs;
        const bool useInputA = false;

        ///Find an input named A
        std::string inputNameToFind, otherName;
        if (useInputA) {
            inputNameToFind = "A";
            otherName = "B";
        } else {
            inputNameToFind = "B";
            otherName = "A";
        }
        int foundOther = -1;
        int maxinputs = getNInputs();
        for (int i = 0; i < maxinputs; ++i) {
            std::string inputLabel = getInputLabel(i);
            if (inputLabel == inputNameToFind) {
                EffectInstancePtr inp = getInput(i);
                if (inp) {
                    nonOptionalInputs.push_front(inp);
                    break;
                }
            } else if (inputLabel == otherName) {
                foundOther = i;
            }
        }

        if ( (foundOther != -1) && nonOptionalInputs.empty() ) {
            EffectInstancePtr inp = getInput(foundOther);
            if (inp) {
                nonOptionalInputs.push_front(inp);
            }
        }

        ///If we found A or B so far, cycle through them
        for (std::list<EffectInstancePtr> ::iterator it = nonOptionalInputs.begin(); it != nonOptionalInputs.end(); ++it) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabled(time);
            if (inputRet) {
                return inputRet;
            }
        }


        ///We cycle in reverse by default. It should be a setting of the application.
        ///In this case it will return input B instead of input A of a merge for example.
        for (int i = 0; i < maxinputs; ++i) {
            EffectInstancePtr inp = getInput(i);
            bool optional = isInputOptional(i);
            if (inp) {
                if (optional) {
                    optionalInputs.push_back(inp);
                } else {
                    nonOptionalInputs.push_back(inp);
                }
            }
        }

        ///Cycle through all non optional inputs first
        for (std::list<EffectInstancePtr> ::iterator it = nonOptionalInputs.begin(); it != nonOptionalInputs.end(); ++it) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabled(time);
            if (inputRet) {
                return inputRet;
            }
        }

        ///Cycle through optional inputs...
        for (std::list<EffectInstancePtr> ::iterator it = optionalInputs.begin(); it != optionalInputs.end(); ++it) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabled(time);
            if (inputRet) {
                return inputRet;
            }
        }

        ///We didn't find anything upstream, return
        return node->getEffectInstance();
    }
} // EffectInstance::getNearestNonDisabled

EffectInstancePtr
EffectInstance::getNearestNonDisabledPrevious(double time, int* inputNb)
{
    assert(getNode()->isNodeDisabled(time));

    const int declaredInput = getNode()->getDeclaredDisabledInput();
    if (declaredInput != -1) {
        const EffectInstancePtr passThrough = getInput(declaredInput);
        if (passThrough && passThrough->getNode()->isNodeDisabled(time)) {
            const EffectInstancePtr inputRet = passThrough->getNearestNonDisabledPrevious(time, inputNb);
            if (inputRet) {
                return inputRet;
            }
        }
        *inputNb = declaredInput;

        return shared_from_this();
    }

    ///Test all inputs recursively, going from last to first, preferring non optional inputs.
    std::list<EffectInstancePtr> nonOptionalInputs;
    std::list<EffectInstancePtr> optionalInputs;
    int localPreferredInput = -1;
    const bool useInputA = false;
    ///Find an input named A
    std::string inputNameToFind, otherName;
    if (useInputA) {
        inputNameToFind = "A";
        otherName = "B";
    } else {
        inputNameToFind = "B";
        otherName = "A";
    }
    int foundOther = -1;
    int maxinputs = getNInputs();
    for (int i = 0; i < maxinputs; ++i) {
        std::string inputLabel = getInputLabel(i);
        if (inputLabel == inputNameToFind) {
            EffectInstancePtr inp = getInput(i);
            if (inp) {
                nonOptionalInputs.push_front(inp);
                localPreferredInput = i;
                break;
            }
        } else if (inputLabel == otherName) {
            foundOther = i;
        }
    }

    if ( (foundOther != -1) && nonOptionalInputs.empty() ) {
        EffectInstancePtr inp = getInput(foundOther);
        if (inp) {
            nonOptionalInputs.push_front(inp);
            localPreferredInput = foundOther;
        }
    }

    ///If we found A or B so far, cycle through them
    for (std::list<EffectInstancePtr> ::iterator it = nonOptionalInputs.begin(); it != nonOptionalInputs.end(); ++it) {
        if ((*it)->getNode()->isNodeDisabled(time)) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabledPrevious(time, inputNb);
            if (inputRet) {
                return inputRet;
            }
        }
    }


    ///We cycle in reverse by default. It should be a setting of the application.
    ///In this case it will return input B instead of input A of a merge for example.
    for (int i = 0; i < maxinputs; ++i) {
        EffectInstancePtr inp = getInput(i);
        bool optional = isInputOptional(i);
        if (inp) {
            if (optional) {
                if (localPreferredInput == -1) {
                    localPreferredInput = i;
                }
                optionalInputs.push_back(inp);
            } else {
                if (localPreferredInput == -1) {
                    localPreferredInput = i;
                }
                nonOptionalInputs.push_back(inp);
            }
        }
    }


    ///Cycle through all non optional inputs first
    for (std::list<EffectInstancePtr> ::iterator it = nonOptionalInputs.begin(); it != nonOptionalInputs.end(); ++it) {
        if ((*it)->getNode()->isNodeDisabled(time)) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabledPrevious(time, inputNb);
            if (inputRet) {
                return inputRet;
            }
        }
    }

    ///Cycle through optional inputs...
    for (std::list<EffectInstancePtr> ::iterator it = optionalInputs.begin(); it != optionalInputs.end(); ++it) {
        if ((*it)->getNode()->isNodeDisabled(time)) {
            EffectInstancePtr inputRet = (*it)->getNearestNonDisabledPrevious(time, inputNb);
            if (inputRet) {
                return inputRet;
            }
        }
    }

    *inputNb = localPreferredInput;

    return shared_from_this();
} // EffectInstance::getNearestNonDisabledPrevious

EffectInstancePtr
EffectInstance::getNearestNonIdentity(double time)
{
    U64 hash = getRenderHash();
    Format frmt;

    getApp()->getProject()->getProjectDefaultFormat(&frmt);

    double inputTimeIdentity;
    int inputNbIdentity;
    ViewIdx inputView;
    // Uncached: the identity cache holds whole-image answers keyed on the hash alone, and the
    // project format is not this effect's image, so an answer that depends on the window (a
    // mask that misses it, say) must neither be served here nor be left for a render to find.
    if (!isIdentity_public(false, hash, time, RenderScale::identity, frmt, ViewIdx(0), &inputTimeIdentity, &inputView, &inputNbIdentity)) {
        return shared_from_this();
    } else {
        EffectInstancePtr effect = getIdentitySource(inputNbIdentity);

        return effect ? effect->getNearestNonIdentity(time) : shared_from_this();
    }
}

void
EffectInstance::onNodeHashChanged(U64 hash)
{
    // A hash stands for one state, so the results stored under it stay valid and a node returning
    // to an earlier state is served the ones it had then. Reloading a file changed on disk re-keys
    // the node through its stamp; Reload also drops the node's results, for changes the stamp misses.
    _imp->actionsCache->useHash(hash);
    _imp->actionsCache->moveMetadataGeneration();

    NodePtr node = _node.lock();
    if (node) {
        node->onMetadataMayHaveChanged();
    }

    // Only expressions cache results, and walking every knob of every node a change reaches is
    // what an edit would otherwise pay for.
    if (node && !node->mayHaveKnobExpressions()) {
        return;
    }
    // Called from the hash recompute, which runs on whichever thread reads a dirty hash.
    const KnobsVec knobs = getKnobs_mt_safe();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        for (int i = 0; i < (*it)->getDimension(); ++i) {
            (*it)->clearExpressionsResults(i);
        }
    }
}

namespace {
std::atomic<bool> s_queuesWritesDuringBackgroundRenders(false);
}

void
EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(bool queues)
{
    s_queuesWritesDuringBackgroundRenders = queues;
}

bool
EffectInstance::canSetValue() const
{
    // A render can keep the effect alive after its node is destroyed; nothing renders the node then.
    NodePtr node = getNode();

    return !node || !node->isNodeRendering() || (appPTR->isBackground() && !s_queuesWritesDuringBackgroundRenders);
}

void
EffectInstance::getDownstreamOutputs(std::list<OutputEffectInstance*>* outputNodes) const
{
    NodePtr node = getNode();

    assert(node);
    const NodeGroup* isGroup = dynamic_cast<const NodeGroup*>(this);
    if (isGroup && isGroup->isPassThrough()) {
        NodesList inputOutputs;
        isGroup->getInputsOutputs(&inputOutputs, false);
        for (NodesList::iterator it = inputOutputs.begin(); it != inputOutputs.end(); ++it) {
            (*it)->hasOutputNodesConnected(outputNodes);
        }
    } else {
        RotoDrawableItemPtr attachedStroke = node->getAttachedRotoItem();
        if (attachedStroke) {
            ///For nodes internal to the rotopaint tree, check outputs of the rotopaint node instead
            RotoCurveContextPtr context = attachedStroke->getContext();
            assert(context);
            if (context) {
                NodePtr rotonode = context->getNode();
                if (rotonode) {
                    rotonode->hasOutputNodesConnected(outputNodes);
                }
            }
        } else {
            node->hasOutputNodesConnected(outputNodes);
        }
    }
}

void
EffectInstance::abortViewerRendersForEdit()
{
    if (Node::deferViewerAbortToCascade(getNode())) {
        return;
    }
    const NodePtr node = getNode();
    std::list<OutputEffectInstance*> outputNodes;
    if (node && !node->abortCooksStaleAfterEditFindingOutputs(&outputNodes)) {
        node->abortCooksStaleAfterEditDownstream();
        getDownstreamOutputs(&outputNodes);
    }
    for (std::list<OutputEffectInstance*>::const_iterator it = outputNodes.begin(); it != outputNodes.end(); ++it) {
        // Only a viewer reads knob values while the user edits them. Any other render keeps going
        // on the values it started with, as nothing in the GUI can edit while it runs.
        if (!dynamic_cast<ViewerInstance*>(*it)) {
            continue;
        }
        // Does not wait: a render in progress may still be running when this returns, and
        // playback restarts once it has stopped.
        (*it)->getRenderEngine()->abortRenderingAutoRestart();
    }
}

void
EffectInstance::notifyValueQueued()
{
    NodePtr node = getNode();
    if (node) {
        node->notifyActionQueued();
    }
}

void
EffectInstance::abortAllRendersReadingThis()
{
    std::list<OutputEffectInstance*> outputNodes;
    getDownstreamOutputs(&outputNodes);
    for (std::list<OutputEffectInstance*>::const_iterator it = outputNodes.begin(); it != outputNodes.end(); ++it) {
        (*it)->getRenderEngine()->abortRenderingNoRestart(false);
    }
}

void
EffectInstance::abortWriterRendersReadingThis(std::list<ViewerInstance*>* viewers)
{
    std::list<OutputEffectInstance*> outputNodes;
    getDownstreamOutputs(&outputNodes);
    for (std::list<OutputEffectInstance*>::const_iterator it = outputNodes.begin(); it != outputNodes.end(); ++it) {
        ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(*it);
        if (viewer) {
            viewers->push_back(viewer);
        } else {
            (*it)->getRenderEngine()->abortRenderingNoRestart(false);
        }
    }
}

double
EffectInstance::getCurrentTime() const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
    AppInstancePtr app = getApp();
    if (!app) {
        return 0.;
    }
    if (tls) {
        if (!tls->actionTimeView.empty()) {
            return tls->actionTimeView.back().first;
        }
        if (tls->currentRenderArgs.validArgs) {
            return tls->currentRenderArgs.time;
        }
    }
    const ParallelRenderArgsPtr args = getFrameArgs();
    if (args) {
        return args->time;
    }

    return app->getTimeLine()->currentFrame();
}

ViewIdx
EffectInstance::getCurrentView() const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (tls) {
        if (!tls->actionTimeView.empty()) {
            return tls->actionTimeView.back().second;
        }
        if (tls->currentRenderArgs.validArgs) {
            return tls->currentRenderArgs.view;
        }
    }
    const ParallelRenderArgsPtr args = getFrameArgs();
    if (args) {
        return args->view;
    }

    return ViewIdx(0);
}

bool
EffectInstance::getActionScopeTime(double* time) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
    if (!tls || tls->actionTimeView.empty()) {
        return false;
    }
    *time = tls->actionTimeView.back().first;

    return true;
}

EffectInstance::ActionTimeViewScope::ActionTimeViewScope(EffectInstance* effect,
                                                         double time,
                                                         ViewIdx view)
    : _tls(effect->_imp->tlsData->getOrCreateTLSData())
{
    _tls->actionTimeView.push_back(std::make_pair(time, view));
}

EffectInstance::ActionTimeViewScope::~ActionTimeViewScope()
{
    _tls->actionTimeView.pop_back();
}

SequenceTime
EffectInstance::getFrameRenderArgsCurrentTime() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (!args) {
        return getApp()->getTimeLine()->currentFrame();
    }

    return args->time;
}

ViewIdx
EffectInstance::getFrameRenderArgsCurrentView() const
{
    const ParallelRenderArgsPtr args = getFrameArgs();

    if (!args) {
        return ViewIdx(0);
    }

    return args->view;
}

#ifdef DEBUG
void
EffectInstance::checkCanSetValueAndWarn() const
{
    if ( !checkCanSetValue() ) {
        qDebug() << getScriptName_mt_safe().c_str() << ": setValue()/setValueAtTime() was called during an action that is not allowed to call this function.";
    }
}

#endif

// A shape counts only when it renders differently at another frame, so a single key on it leaves
// the output, and every cache keyed on it, shared between frames.
static bool
curveContextVariesOverFrames(const RotoCurveContextPtr& context)
{
    if (!context) {
        return false;
    }
    const std::list<RotoDrawableItemPtr> items = context->getCurvesByRenderOrder(/*onlyActivated=*/false);
    for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        if (!(*it)->isFrameInvariant()) {
            return true;
        }
    }

    return false;
}

static bool
isFrameVaryingOrAnimatedOwn(const EffectInstance* node)
{
    return const_cast<EffectInstance*>(node)->getTimeInvariantMetadata()->getIsFrameVarying() || node->getHasAnimation() || curveContextVariesOverFrames(node->getNode()->getCurveContext());
}

static bool
isFrameVaryingOrAnimated_impl(const EffectInstance* root,
                              std::map<const EffectInstance*, bool>& memo)
{
    typedef std::map<const EffectInstance*, bool> Memo;
    {
        Memo::iterator found = memo.find(root);
        if (found != memo.end()) {
            return found->second;
        }
    }

    // Iterative so a chain of tens of thousands of nodes does not grow the caller's stack.
    struct Frame {
        const EffectInstance* node;
        EffectInstancePtr holder;
        Memo::iterator slot;
        int nextInput;
        int maxInputs;
        bool ret;
    };
    std::vector<Frame> stack;

    const auto push = [&memo, &stack](const EffectInstance* node, const EffectInstancePtr& holder) {
        // Inserted as false before walking the inputs so a node reached again while its inputs are still being walked does not loop.
        Memo::iterator slot = memo.insert(std::make_pair(node, false)).first;
        const bool own = isFrameVaryingOrAnimatedOwn(node);
        const bool walkInputs = !own && !node->isOutputTimeInvariantWhateverInputs();
        stack.push_back(Frame { node, holder, slot, 0, walkInputs ? node->getNInputs() : 0, own });
    };

    push(root, EffectInstancePtr());
    bool childResult = false;
    while (true) {
        Frame& top = stack.back();
        if (!top.ret && top.nextInput < top.maxInputs) {
            EffectInstancePtr input = top.node->getInput(top.nextInput);
            ++top.nextInput;
            if (!input) {
                continue;
            }
            Memo::iterator found = memo.find(input.get());
            if (found != memo.end()) {
                top.ret = found->second;
                continue;
            }
            push(input.get(), input);
            continue;
        }
        top.slot->second = top.ret;
        childResult = top.ret;
        stack.pop_back();
        if (stack.empty()) {
            break;
        }
        stack.back().ret = childResult;
    }

    return childResult;
}

bool
EffectInstance::isFrameVaryingOrAnimated_Recursive() const
{
    std::map<const EffectInstance*, bool> memo;

    return isFrameVaryingOrAnimated_impl(this, memo);
}

bool
EffectInstance::isFrameVaryingOrAnimated_Recursive(std::map<const EffectInstance*, bool>* memo) const
{
    assert(memo);

    return isFrameVaryingOrAnimated_impl(this, *memo);
}

bool
EffectInstance::isPaintingOverItselfEnabled() const
{
    return isDuringPaintStrokeCreationThreadLocal();
}

EffectInstance::CurveContextKindEnum
EffectInstance::getCurveContextKind() const
{
    NodePtr node = getNode();

    if (node && (node->getPluginID() == PLUGINID_OFX_ROTO)) {
        return eCurveContextKindPaint;
    }

    return eCurveContextKindNone;
}

NodePtr
EffectInstance::getPaintTreeSource() const
{
    NodePtr node = getNode();

    return node ? node->getInput(0) : NodePtr();
}

NodePtr
EffectInstance::getPaintTreeSourceFor(const RotoDrawableItem& /*item*/) const
{
    return getPaintTreeSource();
}

NodePtr
EffectInstance::getPaintTreeRevealSource(const RotoDrawableItem& /*item*/,
                                         int sourceEntry) const
{
    NodePtr node = getNode();

    return node ? node->getInput(sourceEntry - 1) : NodePtr();
}

RotoCurveContextPtr
EffectInstance::createGeometryCurveContext(const NodePtr& node) const
{
    return RotoCurveContext::create(node);
}

namespace {
// Points getInputMetadataAt() at the inputs' answers a derivation started from, or at nothing,
// for as long as that derivation runs on this thread.
class InputsMetadataScope {
public:
    InputsMetadataScope(const std::vector<NodeMetadataConstPtr>** slot,
                        const std::vector<NodeMetadataConstPtr>* inputsMetadata)
        : _slot(slot)
        , _previous(*slot)
    {
        *_slot = inputsMetadata;
    }

    ~InputsMetadataScope()
    {
        *_slot = _previous;
    }

    InputsMetadataScope(const InputsMetadataScope&) = delete;
    InputsMetadataScope& operator=(const InputsMetadataScope&) = delete;

private:
    const std::vector<NodeMetadataConstPtr>** _slot;
    const std::vector<NodeMetadataConstPtr>* _previous;
};

// What getTimeInvariantMetadata() answers on this thread while it derives that very answer: a
// clip of the plug-in whose preferences run asks for it, and reads what the inputs give.
class TimeInvariantInProgressScope {
public:
    TimeInvariantInProgressScope(NodeMetadataConstPtr* slot,
                                 const NodeMetadataConstPtr& inProgress)
        : _slot(slot)
        , _previous(*slot)
    {
        *_slot = inProgress;
    }

    ~TimeInvariantInProgressScope()
    {
        *_slot = _previous;
    }

    TimeInvariantInProgressScope(const TimeInvariantInProgressScope&) = delete;
    TimeInvariantInProgressScope& operator=(const TimeInvariantInProgressScope&) = delete;

private:
    NodeMetadataConstPtr* _slot;
    NodeMetadataConstPtr _previous;
};
} // anon namespace

NodeMetadataConstPtr
EffectInstance::getInputMetadataAt(int inputNb,
                                   double time,
                                   ViewIdx view) const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
    if (tls && tls->timeInvariantInputsMetadata) {
        const std::vector<NodeMetadataConstPtr>& inputsMetadata = *tls->timeInvariantInputsMetadata;

        return ((inputNb >= 0) && (inputNb < (int)inputsMetadata.size())) ? inputsMetadata[inputNb] : NodeMetadataConstPtr();
    }
    EffectInstancePtr input = getInput(inputNb);

    return input ? input->getMetadata(time, view) : NodeMetadataConstPtr();
}

static void
metadataComponentsToLayers(int nComps,
                           ImageComponentsTypeEnum componentsType,
                           ImageLayerDesc* layer,
                           ImageLayerDesc* pairedLayer)
{
    switch (componentsType) {
    case eImageComponentsTypeColor:
        *layer = ImageLayerDesc::mapNCompsToColorLayer(nComps);
        break;
    case eImageComponentsTypeDisparity:
        *layer = ImageLayerDesc::getDisparityLeftComponents();
        *pairedLayer = ImageLayerDesc::getDisparityRightComponents();
        break;
    case eImageComponentsTypeMotion:
        *layer = ImageLayerDesc::getBackwardMotionComponents();
        *pairedLayer = ImageLayerDesc::getForwardMotionComponents();
        break;
    case eImageComponentsTypeNone:
        *layer = ImageLayerDesc::getNoneComponents();
        break;
    }
}

static int
metadataNComps(const NodeMetadata& metadata,
               int inputNb)
{
    if ((inputNb == -1) && (metadata.getOutputStorageNComps() > 0) && (metadata.getComponentsType(-1) == eImageComponentsTypeColor)) {
        return metadata.getOutputStorageNComps();
    }

    return metadata.getNComps(inputNb);
}

// The colour channels the streams on the non-mask inputs carry, read from each input's own
// output metadata rather than from this node's clips, which may already be clamped to wider
// layouts. False when no such input is connected.
static bool
getInputsColorStorageBits(const EffectInstance* self,
                          const std::vector<EffectInstancePtr>& inputs,
                          const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                          std::bitset<4>* bits)
{
    NodePtr node = self->getNode();
    bool found = false;

    bits->reset();
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (!inputs[i] || !inputsMetadata[i] || self->isInputMask(i) || (node && node->isInputOnlyAlpha(i))) {
            continue;
        }
        ImageLayerDesc layer, pairedLayer;
        metadataComponentsToLayers(metadataNComps(*inputsMetadata[i], -1), inputsMetadata[i]->getComponentsType(-1), &layer, &pairedLayer);
        if (!layer.isColorLayer() || (layer.getNumComponents() == 0)) {
            continue;
        }
        *bits |= ImageLayerDesc::colorStorageBits(layer);
        found = true;
    }

    return found;
}

static int
getUnmappedComponentsForInput(EffectInstance* self,
                              int inputNb,
                              const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                              int firstNonOptionalConnectedInputComps)
{
    int rawComps;

    if (inputsMetadata[inputNb]) {
        rawComps = metadataNComps(*inputsMetadata[inputNb], -1);
    } else {
        ///The node is not connected but optional, return the closest supported components
        ///of the first connected non optional input.
        rawComps = firstNonOptionalConnectedInputComps;
    }
    if (rawComps) {
        if (!rawComps) {
            //None comps
            return rawComps;
        } else {
            ImageLayerDesc supportedComps = self->findClosestSupportedComponents(inputNb, ImageLayerDesc::mapNCompsToColorLayer(rawComps)); // turn that into a comp the plugin expects on that clip
            rawComps = supportedComps.getNumComponents();
        }
    }
    if (!rawComps) {
        rawComps = 4; // default to RGBA
    }

    return rawComps;
}

void
EffectInstance::getInputsMetadataAt(double time,
                                    ViewIdx view,
                                    std::vector<EffectInstancePtr>* inputs,
                                    std::vector<NodeMetadataConstPtr>* inputsMetadata)
{
    const int nInputs = getNInputs();

    inputs->assign(nInputs, EffectInstancePtr());
    inputsMetadata->assign(nInputs, NodeMetadataConstPtr());
    for (int i = 0; i < nInputs; ++i) {
        (*inputs)[i] = getInput(i);
        if ((*inputs)[i]) {
            // Under the context this effect requests the input under, as in applyIdentityRule().
            RenderContextPtr inputContext;
            const bool overlaid = getInputActionContext(i, time, view, &inputContext);
            ActionContextScope acting(overlaid, inputContext);
            (*inputsMetadata)[i] = (*inputs)[i]->getMetadata(time, view);
        }
    }
}

StatusEnum
EffectInstance::getDefaultMetadataAt(double time,
                                     ViewIdx view,
                                     NodeMetadata& metadata)
{
    std::vector<EffectInstancePtr> inputs;
    std::vector<NodeMetadataConstPtr> inputsMetadata;

    getInputsMetadataAt(time, view, &inputs, &inputsMetadata);

    return getDefaultMetadataFromInputs(inputs, inputsMetadata, metadata);
}

StatusEnum
EffectInstance::getDefaultMetadataFromInputs(const std::vector<EffectInstancePtr>& inputs,
                                             const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                                             NodeMetadata& metadata)
{
    NodePtr node = getNode();

    if (!node) {
        return eStatusFailed;
    }

    const bool multiBitDepth = supportsMultipleClipDepths();
    int nInputs = (int)inputs.size();
    metadata.clearAndResize(nInputs);

    // OK find the deepest chromatic component on our input clips and the one with the
    // most components
    bool hasSetCompsAndDepth = false;
    ImageBitDepthEnum deepestBitDepth = eImageBitDepthNone;
    int mostComponents = 0;

    //Default to the project frame rate
    double frameRate = getApp()->getProjectFrameRate();

    // Find the components of the first non optional connected input
    // They will be used for disconnected input
    int firstNonOptionalConnectedInputComps = 0;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (!firstNonOptionalConnectedInputComps && inputsMetadata[i] && !isInputOptional(i)) {
            firstNonOptionalConnectedInputComps = metadataNComps(*inputsMetadata[i], -1);
        }
    }

    double inputPar = 1.;
    bool inputParSet = false;
    for (int i = 0; i < nInputs; ++i) {
        const NodeMetadataConstPtr& input = inputsMetadata[i];
        if (input) {
            frameRate = std::max(frameRate, input->getOutputFrameRate());
        }


        if (input) {
            if (!inputParSet) {
                inputPar = input->getPixelAspectRatio(-1);
                inputParSet = true;
            }
        }

        int rawComp = getUnmappedComponentsForInput(this, i, inputsMetadata, firstNonOptionalConnectedInputComps);
        ImageBitDepthEnum rawDepth = input ? input->getBitDepth(-1) : eImageBitDepthFloat;

        if (input) {
            //Update deepest bitdepth and most components only if the infos are relevant, i.e: only if the clip is connected
            hasSetCompsAndDepth = true;
            if ( getSizeOfForBitDepth(deepestBitDepth) < getSizeOfForBitDepth(rawDepth) ) {
                deepestBitDepth = rawDepth;
            }

            if ( rawComp > mostComponents ) {
                mostComponents = rawComp;
            }
        }

    } // for each input


    if (!hasSetCompsAndDepth) {
        mostComponents = 4;
        deepestBitDepth = eImageBitDepthFloat;
    }

    // set some stuff up
    metadata.setOutputFrameRate(frameRate);
    metadata.setOutputFielding(eImageFieldingOrderNone);
    metadata.setIsFrameVarying( node->hasAnimatedKnob() );
    metadata.setIsContinuous(false);

    // now find the best depth that the plugin supports
    deepestBitDepth = node->getClosestSupportedBitDepth(deepestBitDepth);

    bool multipleClipsPAR = supportsMultipleClipPARs();


    Format projectFormat;
    getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
    double projectPAR = projectFormat.getPixelAspectRatio();

    RectI firstOptionalInputFormat, firstNonOptionalInputFormat;
    EdgeMode firstOptionalInputEdgeMode = EdgeMode::Stretch, firstNonOptionalInputEdgeMode = EdgeMode::Stretch;

    // Format: Take format from the first non optional input if any. Otherwise from the first optional input.
    // Otherwise fallback on project format
    bool firstOptionalInputFormatSet = false, firstNonOptionalInputFormatSet = false;
    bool firstOptionalInputFormatFromProject = false, firstNonOptionalInputFormatFromProject = false;

    // now add the input gubbins to the per inputs metadata
    for (int i = -1; i < (int)inputs.size(); ++i) {
        const NodeMetadata* inputMetadata = (i >= 0) ? inputsMetadata[i].get() : 0;

        double par;
        if (!multipleClipsPAR) {
            par = inputParSet ? inputPar : projectPAR;
        } else {
            if (inputParSet) {
                par = inputPar;
            } else if (i >= 0) {
                par = inputMetadata ? inputMetadata->getPixelAspectRatio(-1) : projectPAR;
            } else {
                // This node's own answer is the one being derived.
                par = projectPAR;
            }
        }
        metadata.setPixelAspectRatio(i, par);

        bool isOptional = i >= 0 && isInputOptional(i);
        if (i >= 0) {
            if (isOptional) {
                if (!firstOptionalInputFormatSet && inputMetadata) {
                    firstOptionalInputFormat = inputMetadata->getOutputFormat();
                    firstOptionalInputFormatFromProject = inputMetadata->isOutputFormatFromProject();
                    firstOptionalInputEdgeMode = inputMetadata->getEdgeMode();
                    firstOptionalInputFormatSet = true;
                }
            } else {
                if (!firstNonOptionalInputFormatSet && inputMetadata) {
                    firstNonOptionalInputFormat = inputMetadata->getOutputFormat();
                    firstNonOptionalInputFormatFromProject = inputMetadata->isOutputFormatFromProject();
                    firstNonOptionalInputEdgeMode = inputMetadata->getEdgeMode();
                    firstNonOptionalInputFormatSet = true;
                }
            }
        }

        if ( (i == -1) || isOptional ) {
            // "Optional input clips can always have their component types remapped"
            // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#id482755
            ImageBitDepthEnum depth = deepestBitDepth;
            int remappedComps = mostComponents;
            remappedComps = findClosestSupportedComponents(i, ImageLayerDesc::mapNCompsToColorLayer(remappedComps)).getNumComponents();
            std::bitset<4> inputsStorageBits;
            if ((i == -1) && !isWriter() && node->getLayerKnob() && getInputsColorStorageBits(this, inputs, inputsMetadata, &inputsStorageBits)) {
                // Offered unclamped, so checkMetadata() can tell a plug-in that picked its output
                // layout from one that kept the stream's, whose output it may then narrow.
                remappedComps = ImageLayerDesc::narrowestColorStorageCovering(inputsStorageBits).getNumComponents();
                metadata.setOutputStorageNComps(remappedComps);
            }
            metadata.setNComps(i, remappedComps);
            metadata.setComponentsType(i, eImageComponentsTypeColor);
            metadata.setBitDepth(i, depth);
        } else {

            int rawComps = getUnmappedComponentsForInput(this, i, inputsMetadata, firstNonOptionalConnectedInputComps);
            ImageBitDepthEnum rawDepth = inputMetadata ? inputMetadata->getBitDepth(-1) : eImageBitDepthFloat;

            ImageBitDepthEnum depth = multiBitDepth ? node->getClosestSupportedBitDepth(rawDepth) : deepestBitDepth;
            metadata.setBitDepth(i, depth);

            metadata.setNComps(i, rawComps);
            metadata.setComponentsType(i, eImageComponentsTypeColor);
        }
    }

    RectI outputFormat;
    bool outputFormatFromProject = true;

    if (firstNonOptionalInputFormatSet) {
        outputFormat = firstNonOptionalInputFormat;
        outputFormatFromProject = firstNonOptionalInputFormatFromProject;
    } else if (firstOptionalInputFormatSet) {
        outputFormat = firstOptionalInputFormat;
        outputFormatFromProject = firstOptionalInputFormatFromProject;
    } else {
        outputFormat = projectFormat;
    }


    metadata.setOutputFormat(outputFormat);
    metadata.setOutputFormatFromProject(outputFormatFromProject);

    // The same input gives the format and the edge mode. A plug-in's clip preferences cannot
    // express an edge mode, so an OpenFX effect starts from Stretch whatever its inputs say.
    EdgeMode edgeMode = EdgeMode::Stretch;
    if (!isOpenFX()) {
        if (firstNonOptionalInputFormatSet) {
            edgeMode = firstNonOptionalInputEdgeMode;
        } else if (firstOptionalInputFormatSet) {
            edgeMode = firstOptionalInputEdgeMode;
        }
    }
    metadata.setEdgeMode(edgeMode);

    return eStatusOK;
} // EffectInstance::getDefaultMetadataFromInputs

// Copies what an output carries, leaving this node's clips alone. With defaults, the answer the
// node's inputs alone give, a field the node set to something else is its own and stays: an
// identity at the current knob values (a Grade at defaults, a mix of 0) still writes the layout
// its channels declare, which must not change with those values.
static void
copyOutputMetadata(const NodeMetadata& from,
                   const NodeMetadata* defaults,
                   NodeMetadata* to)
{
    if (!defaults || ((to->getNComps(-1) == defaults->getNComps(-1)) && (to->getComponentsType(-1) == defaults->getComponentsType(-1)))) {
        to->setNComps(-1, from.getNComps(-1));
        to->setComponentsType(-1, from.getComponentsType(-1));
        to->setOutputStorageNComps(from.getOutputStorageNComps());
    }
    if (!defaults || (to->getBitDepth(-1) == defaults->getBitDepth(-1))) {
        to->setBitDepth(-1, from.getBitDepth(-1));
    }
    if (!defaults || (to->getPixelAspectRatio(-1) == defaults->getPixelAspectRatio(-1))) {
        to->setPixelAspectRatio(-1, from.getPixelAspectRatio(-1));
    }
    if (!defaults || ((to->getOutputFormat() == defaults->getOutputFormat()) && (to->isOutputFormatFromProject() == defaults->isOutputFormatFromProject()))) {
        to->setOutputFormat(from.getOutputFormat());
        to->setOutputFormatFromProject(from.isOutputFormatFromProject());
    }
    if (!defaults || (to->getOutputFrameRate() == defaults->getOutputFrameRate())) {
        to->setOutputFrameRate(from.getOutputFrameRate());
    }
    if (!defaults || (to->getOutputFielding() == defaults->getOutputFielding())) {
        to->setOutputFielding(from.getOutputFielding());
    }
    if (!defaults || (to->getIsContinuous() == defaults->getIsContinuous())) {
        to->setIsContinuous(from.getIsContinuous());
    }
    if (!defaults || (to->getEdgeMode() == defaults->getEdgeMode())) {
        to->setEdgeMode(from.getEdgeMode());
    }
    to->setIsFrameVarying(to->getIsFrameVarying() || from.getIsFrameVarying());
}

namespace {
struct IdentityCheck {
    const EffectInstance* effect;
    U64 hash;
    NodeMetadataConstPtr own;
};

// The identity checks running on this thread, innermost last. Thread-local rather than in the
// effect's TLS, which threads spawned meanwhile copy and keep after the check ends.
thread_local std::vector<IdentityCheck> t_identityChecks;

class IdentityCheckScope {
public:
    IdentityCheckScope(const EffectInstance* effect,
                       U64 hash,
                       const NodeMetadataConstPtr& own)
    {
        IdentityCheck check;
        check.effect = effect;
        check.hash = hash;
        check.own = own;
        t_identityChecks.push_back(check);
    }

    ~IdentityCheckScope()
    {
        t_identityChecks.pop_back();
    }

    IdentityCheckScope(const IdentityCheckScope&) = delete;
    IdentityCheckScope& operator=(const IdentityCheckScope&) = delete;
};

const IdentityCheck*
findIdentityCheck(const EffectInstance* effect)
{
    for (std::vector<IdentityCheck>::const_reverse_iterator it = t_identityChecks.rbegin(); it != t_identityChecks.rend(); ++it) {
        if (it->effect == effect) {
            return &*it;
        }
    }

    return 0;
}

bool
isCheckingIdentityForMetadata(const EffectInstance* effect)
{
    return findIdentityCheck(effect) != 0;
}
} // anon namespace

NodeMetadataConstPtr
EffectInstance::applyIdentityRule(U64 hash,
                                  double time,
                                  ViewIdx view,
                                  const NodeMetadataConstPtr& own,
                                  const NodeMetadata* defaults)
{
    // The identity is asked over this node's own format, not over a format read back through
    // getMetadata(), which would recurse into this very derivation.
    double inputTime = time;
    ViewIdx inputView = view;
    int inputNb = -1;
    bool identity = false;
    try {
        const IdentityCheckScope checking(this, hash, own);
        identity = isIdentity_public(false, hash, time, RenderScale::identity, own->getOutputFormat(), view, &inputTime, &inputView, &inputNb);
    } catch (...) {
        identity = false;
    }
    if (!identity) {
        return own;
    }
    EffectInstancePtr input = getIdentitySource(inputNb);
    if (!input) {
        return own;
    }
    // The defaults are what the inputs give, and an internal source is none of them, so every
    // output field is taken from the source.
    if (inputNb == kIdentityInternalSource) {
        defaults = NULL;
    }
    NodeMetadataConstPtr inputMetadata;
    {
        // The input passed through is read under the context this node requests it under, as it
        // renders under it: a node setting context variables passes on what its input makes of them.
        RenderContextPtr inputContext;
        const bool overlaid = getInputActionContext(inputNb, time, view, &inputContext);
        ActionContextScope acting(overlaid, inputContext);
        inputMetadata = input->getMetadata(inputTime, inputView);
    }
    if (!inputMetadata) {
        return own;
    }
    std::shared_ptr<NodeMetadata> metadata = std::make_shared<NodeMetadata>(*own);
    copyOutputMetadata(*inputMetadata, defaults, metadata.get());
    // An OpenFX effect resets the edge mode (getDefaultMetadataFromInputs()) even where the
    // plug-in passes its input through; only the host's bypass of an inactive node forwards it.
    if (isOpenFX()) {
        const NodePtr node = getNode();
        const RotoDrawableItemPtr rotoItem = node ? node->getAttachedRotoItem() : RotoDrawableItemPtr();
        const bool bypassed = node && (node->isNodeDisabled(time) || (rotoItem && !rotoItem->isActivated(time)));
        if (!bypassed) {
            metadata->setEdgeMode(own->getEdgeMode());
        }
    }

    return metadata;
}

NodeMetadataConstPtr
EffectInstance::deriveMetadataAt(U64 hash,
                                 double time,
                                 ViewIdx view)
{
    // Built in the object handed out, so the answer is not copied once derived.
    std::shared_ptr<NodeMetadata> metadata = std::make_shared<NodeMetadata>();
    std::vector<EffectInstancePtr> inputs;
    std::vector<NodeMetadataConstPtr> inputsMetadata;

    getInputsMetadataAt(time, view, &inputs, &inputsMetadata);
    StatusEnum stat = getDefaultMetadataFromInputs(inputs, inputsMetadata, *metadata);
    // A disabled node passes its input through whole; an enabled one keeps what it sets itself,
    // told apart from the defaults, which only it needs.
    const bool disabled = getNode()->isNodeDisabled(time);
    std::optional<NodeMetadata> defaults;
    if (!disabled) {
        defaults.emplace(*metadata);
    }
    if ((stat != eStatusFailed) && !disabled) {
        // Asked from inside this node's time-invariant derivation, this answer is still at time.
        const InputsMetadataScope scope(&_imp->tlsData->getOrCreateTLSData()->timeInvariantInputsMetadata, NULL);
        getPreferredMetadataAt(time, view, *metadata);
    }
    _imp->clampMetadata(inputs, inputsMetadata, *metadata);

    return applyIdentityRule(hash, time, view, metadata, defaults ? &*defaults : NULL);
}

NodeMetadataConstPtr
EffectInstance::deriveTimeInvariantMetadata()
{
    NodeMetadata metadata;
    const int nInputs = getNInputs();
    std::vector<EffectInstancePtr> inputs(nInputs);
    std::vector<NodeMetadataConstPtr> inputsMetadata(nInputs);

    for (int i = 0; i < nInputs; ++i) {
        inputs[i] = getInput(i);
        if (inputs[i]) {
            inputsMetadata[i] = inputs[i]->getTimeInvariantMetadata();
        }
    }
    StatusEnum stat = getDefaultMetadataFromInputs(inputs, inputsMetadata, metadata);
    const TimeInvariantInProgressScope inProgress(&_imp->tlsData->getOrCreateTLSData()->timeInvariantInProgress, std::make_shared<const NodeMetadata>(metadata));
    // A Disable that varies with time is resolved as enabled: this answer is then the one of the
    // frames where the node actually renders.
    if ((stat != eStatusFailed) && !getNode()->isNodeDisabledAtAllTimes()) {
        // Native nodes answer at a time only; the timeless answer is theirs at the frame the knobs
        // read by default. Their inputs are read as the defaults above read them, not at that frame.
        const InputsMetadataScope scope(&_imp->tlsData->getOrCreateTLSData()->timeInvariantInputsMetadata, &inputsMetadata);
        if (isOpenFX()) {
            // Only the main thread gets here: the plug-in may set parameters in its private data sync.
            bool mustSyncPrivateData = false;
            {
                QMutexLocker l(&_imp->mustSyncPrivateDataMutex);
                mustSyncPrivateData = _imp->mustSyncPrivateData;
                _imp->mustSyncPrivateData = false;
            }
            OfxEffectInstance* effect = mustSyncPrivateData ? dynamic_cast<OfxEffectInstance*>(this) : NULL;
            if (effect) {
                effect->onSyncPrivateDataRequested();
            }
            getTimeInvariantClipPreferences(metadata);
        } else {
            getPreferredMetadataAt(getCurrentTime(), getCurrentView(), metadata);
        }
    }
    _imp->clampMetadata(inputs, inputsMetadata, metadata);

    return std::make_shared<const NodeMetadata>(metadata);
}

bool
EffectInstance::mayDeriveOpenFXTimeInvariantMetadata() const
{
    NodePtr node = getNode();

    return node && node->canRunMainThreadMetadataRefresh();
}

// OpenFX nodes. At a frame, an identity passes an input through and runs no plug-in action for it;
// otherwise the plug-in's clip preferences answer for what its inputs give there.
NodeMetadataConstPtr
EffectInstance::getOpenFXMetadataForInputsAt(U64 hash,
                                             double time,
                                             ViewIdx view,
                                             const NodeMetadataConstPtr& fallback)
{
    std::vector<EffectInstancePtr> inputs;
    std::vector<NodeMetadataConstPtr> inputsMetadata;
    getInputsMetadataOverFramesNeeded(hash, time, view, &inputs, &inputsMetadata);
    NodeMetadata defaults;
    if (getDefaultMetadataFromInputs(inputs, inputsMetadata, defaults) == eStatusFailed) {
        return fallback ? fallback : std::make_shared<const NodeMetadata>(defaults);
    }
    NodeMetadataConstPtr own = getPreferredMetadataForInputs(hash, time, view, inputs, inputsMetadata, defaults);
    if (own) {
        return own;
    }
    if (fallback) {
        return fallback;
    }
    clampMetadataForInputs(inputs, inputsMetadata, defaults);

    return std::make_shared<const NodeMetadata>(defaults);
}

namespace {
// How often getMetadata() derives an answer again whose derivation raced an edit, before giving
// up telling which hash it belongs to.
const int kMaxMetadataDerivationAttempts = 3;

// Calls f with each time a reader asking for [min, max] can be given: every frame from min on, at
// min's fraction, then max itself. An integral range gives the frames a render pre-fetches, and a
// range of one time, whole or not, that time.
template <typename F>
void
forEachTimeInRange(double min,
                   double max,
                   F f)
{
    double t = min;
    for (; t <= max; t += 1.) {
        f(t);
    }
    if (t - 1. != max) {
        f(max);
    }
}

// Whether a and b widen a reader's output alike.
bool
widensAlike(const NodeMetadata& a,
            const NodeMetadata& b)
{
    return (a.getComponentsType(-1) == b.getComponentsType(-1)) && (a.getNComps(-1) == b.getNComps(-1)) && (metadataNComps(a, -1) == metadataNComps(b, -1)) && (a.getBitDepth(-1) == b.getBitDepth(-1));
}

// Widens widened to metadata's colour components and depth where those are wider. Everything
// else stays as read at the frame being answered.
void
widenOutputMetadata(const NodeMetadata& metadata,
                    NodeMetadata* widened)
{
    if ((metadata.getComponentsType(-1) == eImageComponentsTypeColor) && (widened->getComponentsType(-1) == eImageComponentsTypeColor)) {
        const int nComps = metadataNComps(metadata, -1);
        if (nComps > metadataNComps(*widened, -1)) {
            widened->setNComps(-1, std::max(widened->getNComps(-1), metadata.getNComps(-1)));
            widened->setOutputStorageNComps((nComps > widened->getNComps(-1)) ? nComps : 0);
        }
    }
    if (getSizeOfForBitDepth(metadata.getBitDepth(-1)) > getSizeOfForBitDepth(widened->getBitDepth(-1))) {
        widened->setBitDepth(-1, metadata.getBitDepth(-1));
    }
}
} // anon namespace

void
EffectInstance::getInputsMetadataOverFramesNeeded(U64 hash,
                                                  double time,
                                                  ViewIdx view,
                                                  std::vector<EffectInstancePtr>* inputs,
                                                  std::vector<NodeMetadataConstPtr>* inputsMetadata)
{
    getInputsMetadataAt(time, view, inputs, inputsMetadata);

    FramesNeededMap framesNeeded;
    try {
        framesNeeded = getFramesNeeded_public(hash, time, view, 0);
    } catch (...) {
        return;
    }
    // Widening the input's answer at time and view by itself changes nothing, so a range is
    // widened over all its times, whatever time it is read for, and its answers are kept with
    // the input's hash for the next reader of the same range.
    for (FramesNeededMap::const_iterator it = framesNeeded.begin(); it != framesNeeded.end(); ++it) {
        const int inputNb = it->first;
        if ((inputNb < 0) || (inputNb >= (int)inputs->size()) || !(*inputsMetadata)[inputNb]) {
            continue;
        }
        const EffectInstancePtr& input = (*inputs)[inputNb];
        RenderContextPtr inputContext;
        const bool overlaid = getInputActionContext(inputNb, time, view, &inputContext);
        ActionContextScope acting(overlaid, inputContext);
        std::shared_ptr<NodeMetadata> widened;
        std::vector<NodeMetadataConstPtr> answers;
        for (FrameRangesMap::const_iterator viewIt = it->second.begin(); viewIt != it->second.end(); ++viewIt) {
            for (std::vector<RangeD>::const_iterator range = viewIt->second.begin(); range != viewIt->second.end(); ++range) {
                if (range->max < range->min) {
                    continue;
                }
                answers.clear();
                if (range->max - range->min < 1.) {
                    forEachTimeInRange(range->min, range->max, [&](double t) {
                        if ((t != time) || (viewIt->first != view)) {
                            answers.push_back(input->getMetadata(t, viewIt->first));
                        }
                    });
                } else {
                    input->getMetadataOverRange(viewIt->first, range->min, range->max, &answers);
                }
                for (std::vector<NodeMetadataConstPtr>::const_iterator answer = answers.begin(); answer != answers.end(); ++answer) {
                    if (!*answer) {
                        continue;
                    }
                    if (!widened) {
                        widened = std::make_shared<NodeMetadata>(*(*inputsMetadata)[inputNb]);
                    }
                    widenOutputMetadata(**answer, widened.get());
                }
            }
        }
        if (widened && (*widened != *(*inputsMetadata)[inputNb])) {
            (*inputsMetadata)[inputNb] = widened;
        }
    }
}

void
EffectInstance::getMetadataOverRange(ViewIdx view,
                                     double min,
                                     double max,
                                     std::vector<NodeMetadataConstPtr>* answers)
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    const U64 generation = _imp->actionsCache->getMetadataGeneration();
    // Keyed as getMetadata() keys each answer, so each context keeps its own summary.
    const U64 hash = mixRenderContextKey(node->getHashValue(), getCurrentRenderContextKey());
    if (_imp->actionsCache->getRangeMetadataSummary(hash, view, min, max, answers)) {
        return;
    }
    RangeMetadataSummary summary;
    summary.view = view;
    summary.min = min;
    summary.max = max;
    // Kept only if every time's answer belongs to the hash it is kept under.
    bool belongs = true;
    const ProvisionalActionResultsScope provisionalScope;
    forEachTimeInRange(min, max, [&](double t) {
        U64 answerHash = 0;
        NodeMetadataConstPtr answer = getMetadata(t, view, &answerHash);
        belongs = belongs && (answerHash == hash);
        if (!answer) {
            return;
        }
        for (std::vector<NodeMetadataConstPtr>::const_iterator kept = summary.answers.begin(); kept != summary.answers.end(); ++kept) {
            if (widensAlike(**kept, *answer)) {
                return;
            }
        }
        summary.answers.push_back(answer);
    });
    if (belongs && !provisionalScope.provisional()) {
        _imp->actionsCache->setRangeMetadataSummary(hash, summary, generation);
    }
    *answers = summary.answers;
}

void
EffectInstance::clampMetadataForInputs(const std::vector<EffectInstancePtr>& inputs,
                                       const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                                       NodeMetadata& metadata)
{
    _imp->clampMetadata(inputs, inputsMetadata, metadata);
}

NodeMetadataConstPtr
EffectInstance::getOpenFXMetadataAt(U64 hash,
                                    double time,
                                    ViewIdx view)
{
    const NodeMetadataConstPtr timeInvariant = getTimeInvariantMetadata();
    if (!timeInvariant) {
        return timeInvariant;
    }
    // A pass-through comes back as a new answer; asking the plug-in there would describe an image
    // it never makes.
    NodeMetadataConstPtr passedThrough = applyIdentityRule(hash, time, view, timeInvariant, NULL);
    if (passedThrough != timeInvariant) {
        return passedThrough;
    }

    return getOpenFXMetadataForInputsAt(hash, time, view, timeInvariant);
}
// End of OpenFX nodes.

NodeMetadataConstPtr
EffectInstance::getMetadata(double time,
                            ViewIdx view)
{
    U64 hash = 0;
    bool validated = false;

    // Live: an answer raced by an edit is as good as the next one, so it is not derived again.
    return getMetadataAttempt(time, view, &hash, &validated);
}

NodeMetadataConstPtr
EffectInstance::getMetadata(double time,
                            ViewIdx view,
                            U64* hashOut)
{
    NodeMetadataConstPtr metadata;

    for (int attempt = 0; attempt < kMaxMetadataDerivationAttempts; ++attempt) {
        bool validated = false;
        metadata = getMetadataAttempt(time, view, hashOut, &validated);
        if (validated) {
            return metadata;
        }
    }
    // The hash read before the last attempt need not be the state it saw.
    *hashOut = 0;

    return metadata;
}

NodeMetadataConstPtr
EffectInstance::getMetadataAttempt(double time,
                                   ViewIdx view,
                                   U64* hashOut,
                                   bool* validated)
{
    NodePtr node = getNode();

    *hashOut = 0;
    *validated = true;
    if (!node) {
        return std::make_shared<const NodeMetadata>();
    }
    // The identity check can ask for this node's layers (an OpenFX clip's components, a render's
    // planes), which read its metadata: that is the answer being checked, whatever the time, since
    // deriving it again would re-enter the check. The derivation running the check validates it.
    const IdentityCheck* checking = findIdentityCheck(this);
    if (checking) {
        *hashOut = checking->hash;

        return checking->own;
    }
    // The generation catches a drop under the same hash. Under a context, the answer is keyed by the node hash
    // with the key of the context restricted to what the node's output reads folded in, as the
    // node's render hash is, so each context derives and keeps its own; the inputs read during
    // the derivation see the same context.
    const bool contexts = renderContextsInUse();
    RenderContextPtr context;
    U64 contextKey = 0;
    if (contexts) {
        contextKey = restrictContextToNode(getCurrentRenderContext(), node, &context);
    }
    const CleanHashSnapshot clean(node, context);
    const U64 hash = mixRenderContextKey(node->getHashValue(), contextKey);
    *hashOut = hash;
    NodeMetadataConstPtr cached = _imp->actionsCache->getMetadataResult(hash, time, view);
    if (cached) {
        return cached;
    }
    const U64 generation = _imp->actionsCache->getMetadataGeneration();
    const ProvisionalFrameKey provisionalKey(this, hash, time, view.value());
    if (provisionalAnswers) {
        const NodeMetadataConstPtr* given = findProvisionalAnswer(provisionalAnswers->metadata, provisionalKey, generation);
        if (given) {
            return *given;
        }
    }
    const ProvisionalActionResultsScope provisionalScope;
    NodeMetadataConstPtr metadata;
    {
        ActionContextScope derivingUnder(contexts, context);
        metadata = isOpenFX() ? getOpenFXMetadataAt(hash, time, view) : deriveMetadataAt(hash, time, view);
    }
    *validated = clean.allowsStoreUnder(hash) && (_imp->actionsCache->getMetadataGeneration() == generation);
    // An abort during the derivation may have cut short an identity check, so the answer is
    // derived again next time. While still validated, deriving again under a provisional scope
    // could only give the same provisional answer.
    if (*validated && !aborted()) {
        if (!provisionalScope.provisional()) {
            _imp->actionsCache->setMetadataResult(hash, time, view, metadata, generation);
        } else if (ProvisionalAnswers* answers = provisionalAnswersToFill()) {
            answers->metadata[provisionalKey] = std::make_pair(generation, metadata);
        }
    }

    return metadata;
}

NodeMetadataConstPtr
EffectInstance::getTimeInvariantMetadata()
{
    NodePtr node = getNode();

    if (!node) {
        return std::make_shared<const NodeMetadata>();
    }
    // Asked again from inside its own derivation (see TimeInvariantInProgressScope).
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();
    if (tls && tls->timeInvariantInProgress) {
        return tls->timeInvariantInProgress;
    }
    // As getMetadata(), under the empty context it is derived under.
    const CleanHashSnapshot clean(node, RenderContextPtr());
    const U64 hash = node->getHashValue();
    NodeMetadataConstPtr cached = _imp->actionsCache->getTimeInvariantMetadataResult(hash);
    if (cached) {
        return cached;
    }
    const bool openFX = isOpenFX();
    if (openFX && !mayDeriveOpenFXTimeInvariantMetadata()) {
        return getOpenFXMetadataForInputsAt(hash, getCurrentTime(), getCurrentView(), NodeMetadataConstPtr());
    }
    const U64 generation = _imp->actionsCache->getMetadataGeneration();
    const std::pair<const EffectInstance*, U64> provisionalKey(this, hash);
    if (provisionalAnswers) {
        const NodeMetadataConstPtr* given = findProvisionalAnswer(provisionalAnswers->timeInvariantMetadata, provisionalKey, generation);
        if (given) {
            return *given;
        }
    }
    const ProvisionalActionResultsScope provisionalScope;
    NodeMetadataConstPtr metadata;
    // Keyed by the node hash alone, so derived under the empty context whatever this thread renders under.
    ActionContextScope derivingUnder(renderContextsInUse(), RenderContextPtr());
    if (openFX) {
        // The parameters the plug-in sets in its clip preferences come back to
        // refreshMetadataSideEffects(), which waits for this derivation to end.
        ClipPreferencesRunning_RAII runningflag_(this);
        metadata = deriveTimeInvariantMetadata();
        onTimeInvariantMetadataDerived(*metadata);
    } else {
        metadata = deriveTimeInvariantMetadata();
    }
    if (clean.allowsStoreUnder(hash) && !aborted()) {
        if (!provisionalScope.provisional()) {
            _imp->actionsCache->setTimeInvariantMetadataResult(hash, metadata, generation);
        } else if (ProvisionalAnswers* answers = provisionalAnswersToFill()) {
            answers->timeInvariantMetadata[provisionalKey] = std::make_pair(generation, metadata);
        }
    }

    return metadata;
}

NodeMetadataConstPtr
EffectInstance::findRenderMetadata(const ParallelRenderArgsPtr& frameArgs,
                                   double time,
                                   ViewIdx view) const
{
    if (!frameArgs || !frameArgs->metadata) {
        return NodeMetadataConstPtr();
    }
    if ((frameArgs->time == time) && (frameArgs->view == view)) {
        return frameArgs->metadata;
    }
    const std::pair<double, int> key(time, (int)view);
    {
        std::lock_guard<std::mutex> l(frameArgs->retainedMetadata.mutex);
        std::map<std::pair<double, int>, NodeMetadataConstPtr>::const_iterator found = frameArgs->retainedMetadata.answers.find(key);
        if (found != frameArgs->retainedMetadata.answers.end()) {
            return found->second;
        }
    }
    NodeMetadataConstPtr cached = _imp->actionsCache->getMetadataResult(frameArgs->nodeHash, time, view);
    if (!cached) {
        return cached;
    }
    // Kept for the frame, so a later read finds the same answer once the cache moved on.
    std::lock_guard<std::mutex> l(frameArgs->retainedMetadata.mutex);

    return frameArgs->retainedMetadata.answers.insert(std::make_pair(key, cached)).first->second;
}

NodeMetadataConstPtr
EffectInstance::getRenderMetadata(const ParallelRenderArgsPtr& frameArgs,
                                  double time,
                                  ViewIdx view) const
{
    NodeMetadataConstPtr found = findRenderMetadata(frameArgs, time, view);
    if (found) {
        return found;
    }
    if (!frameArgs) {
        return const_cast<EffectInstance*>(this)->getMetadata(time, view);
    }
    // The answer is the one of the context the args carry, whatever context the caller's thread
    // acts under: nodeHash has that context's key folded in, and a scheduler thread acts under none.
    ActionContextScope underArgsContext(renderContextsInUse(), frameArgs->context);
    if (!frameArgs->metadata) {
        return const_cast<EffectInstance*>(this)->getMetadata(time, view);
    }
    // A time or view other than the frame's (a time remap or a view switch downstream) is derived
    // when first read: only the times and views the frame reaches cost anything, which a snapshot
    // of every frame and view requested could not promise on a deep or wide graph.
    U64 hash = 0;
    NodeMetadataConstPtr metadata = const_cast<EffectInstance*>(this)->getMetadata(time, view, &hash);
    // As in a frame's snapshot, an answer no derivation could tell the hash of (a knob written
    // anywhere while deriving) is the frame's while the node is still at its hash.
    U64 current = 0;
    NodePtr node = getNode();
    if ((hash == frameArgs->nodeHash) || ((hash == 0) && node && node->getHashValueIfUpToDate(&current) && (mixRenderContextKey(current, frameArgs->contextKey) == frameArgs->nodeHash))) {
        const std::pair<double, int> key(time, (int)view);
        std::lock_guard<std::mutex> l(frameArgs->retainedMetadata.mutex);

        return frameArgs->retainedMetadata.answers.insert(std::make_pair(key, metadata)).first->second;
    }
    // The node moved since the frame was set up: the edit that moved it aborts the frame, which
    // must not render meanwhile with an answer of the new state. A render that cannot be aborted
    // goes on with it, as with any edit.
    AbortableRenderInfoPtr abortInfo = frameArgs->abortInfo.lock();
    if (abortInfo && abortInfo->canAbort()) {
        abortInfo->setAborted();
    }

    return metadata;
}

NodeMetadataConstPtr
EffectInstance::getRenderMetadata(double time,
                                  ViewIdx view) const
{
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    U64 key = 0;
    if (actingUnderOtherKey(this, frameArgs, &key)) {
        // The snapshot is the installed args' context's: under another, the answers are the ones the
        // frame keeps for this node under that context, read live when the request pass planned none.
        const std::shared_ptr<const ContextFrameArgsMap> planned = frameArgs->contextArgs.lock();
        if (planned && (key != 0)) {
            ContextFrameArgsMap::const_iterator found = planned->find(NodeCtxKey(getNode(), key));
            if ((found != planned->end()) && found->second) {
                return getRenderMetadata(found->second, time, view);
            }
        }

        return const_cast<EffectInstance*>(this)->getMetadata(time, view);
    }

    return getRenderMetadata(frameArgs, time, view);
}

NodeMetadataConstPtr
EffectInstance::getRenderMetadata() const
{
    ParallelRenderArgsPtr frameArgs = getFrameArgs();

    if (frameArgs) {
        return getRenderMetadata(frameArgs->time, frameArgs->view);
    }

    return const_cast<EffectInstance*>(this)->getMetadata(getCurrentTime(), getCurrentView());
}

void
EffectInstance::getLayersFromMetadata(const NodeMetadata& metadata,
                                      int inputNb,
                                      ImageLayerDesc* layer,
                                      ImageLayerDesc* pairedLayer)
{
    metadataComponentsToLayers(metadataNComps(metadata, inputNb), metadata.getComponentsType(inputNb), layer, pairedLayer);
}

int
EffectInstance::getNCompsFromMetadata(const NodeMetadata& metadata,
                                      int inputNb)
{
    return metadataNComps(metadata, inputNb);
}

void
EffectInstance::getOutputClipLayersFromMetadata(const NodeMetadata& metadata,
                                                ImageLayerDesc* layer,
                                                ImageLayerDesc* pairedLayer)
{
    metadataComponentsToLayers(metadata.getNComps(-1), metadata.getComponentsType(-1), layer, pairedLayer);
}

void
EffectInstance::dropCachedMetadata()
{
    _imp->actionsCache->clearMetadataResults();
    // Produced planes follow the metadata (a reader reports the file's colour component count only
    // once the file is loaded), so they are as stale.
    _imp->actionsCache->clearComponentsNeededResults();
}

void
EffectInstance::dropCachedMetadataDownstream()
{
    dropCachedMetadata();
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    std::unordered_set<const Node*> visited;
    std::vector<NodePtr> toVisit;
    visited.insert(node.get());
    node->appendOutputsWithGroupRedirection(&toVisit);
    while (!toVisit.empty()) {
        NodePtr output = std::move(toVisit.back());
        toVisit.pop_back();
        if (!output || !visited.insert(output.get()).second) {
            continue;
        }
        EffectInstancePtr effect = output->getEffectInstance();
        if (effect) {
            effect->dropCachedMetadata();
        }
        output->appendOutputsWithGroupRedirection(&toVisit);
    }
}

void
EffectInstance::refreshCurrentFrameMetadata(double time,
                                            bool force)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!getNode()) {
        return;
    }
    // Read before the metadata: a change landing between the two then costs one extra refresh
    // later instead of being recorded as already shown.
    const U64 revision = getNode()->getMetadataRevision();
    NodeMetadataConstPtr metadata = getMetadata(time, ViewIdx(0));
    if (!metadata) {
        refreshStateMessage(time);

        return;
    }
    _imp->refreshStreamWarnings(time, ViewIdx(0), *metadata);
    // The hook's work (menus, panel state) runs only when what it reads moved. The node metadata
    // holds no image metadata (an upstream render's Cryptomatte manifest, a file's headers), which
    // can move under an unchanged hash: only the metadata revision tells of that.
    const bool changed = force || !_imp->currentFrameMetadata || (*_imp->currentFrameMetadata != *metadata) || (_imp->currentFrameMetadataRevision != revision);
    _imp->currentFrameMetadata = metadata;
    _imp->currentFrameMetadataRevision = revision;
    if (changed) {
        onCurrentFrameMetadataChanged(*metadata);
    }
    refreshStateMessage(time);
}

void
EffectInstance::refreshMetadataSideEffects()
{
    assert(QThread::currentThread() == qApp->thread());

    // The clip preferences this refresh runs may set parameters, whose changes come back here.
    if (_imp->runningClipPreferences) {
        return;
    }
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    {
        ClipPreferencesRunning_RAII runningflag_(this);
        // An OpenFX node derives (and pushes to its clips) the answer for its new state here.
        getTimeInvariantMetadata();
        AppInstancePtr app = getApp();
        if (app) {
            refreshCurrentFrameMetadata(app->getTimeLine()->currentFrame(), true);
        }
        node->refreshIdentityState();
        if (!node->duringInputChangedAction()) {
            // The inputChanged action refreshes the channel selectors itself.
            node->refreshChannelSelectors();
        }
    }
    node->refreshShownDownstreamInputRelatedData();
}

void
EffectInstance::Implementation::clampMetadata(const std::vector<EffectInstancePtr>& inputs,
                                              const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                                              NodeMetadata& md)
{
    NodePtr node = _publicInterface->getNode();

    if (!node) {
        return;
    }
    int nInputs = (int)inputs.size();

    const bool outputKeptInputsStorage = (md.getComponentsType(-1) == eImageComponentsTypeColor) && (md.getOutputStorageNComps() > 0) && (md.getNComps(-1) == md.getOutputStorageNComps());
    md.setOutputStorageNComps(0);

    for (int i = -1; i < nInputs; ++i) {
        md.setBitDepth( i, node->getClosestSupportedBitDepth( md.getBitDepth(i) ) );
        int nComps = md.getNComps(i);
        if (md.getComponentsType(i) == eImageComponentsTypeColor) {
            md.setNComps(i, node->findClosestSupportedComponents(i, ImageLayerDesc::mapNCompsToColorLayer(nComps)).getNumComponents());
        }
    }

    const bool supportsMultipleClipDepths = _publicInterface->supportsMultipleClipDepths();
    const bool supportsMultipleClipPARs = _publicInterface->supportsMultipleClipPARs();
    const ImageBitDepthEnum outputDepth = md.getBitDepth(-1);
    const double outputPAR = md.getPixelAspectRatio(-1);
    for (int i = 0; i < nInputs; ++i) {
        // Check that the bitdepths are all the same if the plug-in doesn't support multiple depths
        if (!supportsMultipleClipDepths && (md.getBitDepth(i) != outputDepth)) {
            md.setBitDepth(i, outputDepth);
        }
        if (!supportsMultipleClipPARs && (md.getPixelAspectRatio(i) != outputPAR)) {
            md.setPixelAspectRatio(i, outputPAR);
        }
    }

    // An effect that explicitly writes a colour channel its stream lacks (e.g. a Grade on rgba over
    // RGB) widens its output and every colour input to RGBA together: the plane has to hold that
    // channel, and plug-ins such as Grade reject a source layout that differs from the output's.
    // The widened inputs read the missing channels as zero. A writer's channel set only picks what
    // goes to the file, so it never widens: an RGB image would otherwise gain a zero alpha there.
    if (!_publicInterface->isWriter() && (md.getComponentsType(-1) == eImageComponentsTypeColor)) {
        // md.getNComps(-1) may already have been clamped, above and in getDefaultMetadata, to the
        // nearest layout this node's clip preferences support (e.g. Alpha clamped to RGBA, because
        // Grade declares no Alpha clip). That clamp can coincidentally already satisfy the write
        // bits below, hiding a colour channel the real upstream stream never had. Read the
        // connected inputs' own unclamped metadata instead, so the check sees the true storage.
        std::bitset<4> storageBits;
        const bool hasInputStorage = getInputsColorStorageBits(_publicInterface, inputs, inputsMetadata, &storageBits);
        if (!hasInputStorage) {
            storageBits = ImageLayerDesc::colorStorageBits(ImageLayerDesc::mapNCompsToColorLayer(md.getNComps(-1)));
        }
        if (storageBits.any()) {
            const ImageLayerDesc storage = ImageLayerDesc::narrowestColorStorageCovering(storageBits);
            std::bitset<4> writeBits;
            _publicInterface->getColorWriteBits(storage, &writeBits);
            if ((writeBits & ~ImageLayerDesc::colorStorageBits(storage)).any()) {
                const ImageLayerDesc& rgba = ImageLayerDesc::getRGBAComponents();
                bool rgbaSupported = node->findClosestSupportedComponents(-1, rgba) == rgba;
                std::vector<int> widenedInputs;
                for (int i = 0; rgbaSupported && i < nInputs; ++i) {
                    if (!inputs[i] || _publicInterface->isInputMask(i) || node->isInputOnlyAlpha(i) || (md.getComponentsType(i) != eImageComponentsTypeColor)) {
                        continue;
                    }
                    if (node->findClosestSupportedComponents(i, rgba) == rgba) {
                        widenedInputs.push_back(i);
                    } else {
                        rgbaSupported = false;
                    }
                }
                if (rgbaSupported) {
                    md.setNComps(-1, 4);
                    for (std::vector<int>::const_iterator it = widenedInputs.begin(); it != widenedInputs.end(); ++it) {
                        md.setNComps(*it, 4);
                    }
                }
            }

            // The output holds the stream's channels plus those the node writes, and nothing else:
            // an Alpha stream through a Grade on alpha stays Alpha even though Grade renders it
            // as RGBA. A plug-in that picked its own output layout (e.g. a keyer's RGBA) keeps it.
            const ImageLayerDesc clipLayout = ImageLayerDesc::mapNCompsToColorLayer(md.getNComps(-1));
            const ImageLayerDesc stored = ImageLayerDesc::narrowestColorStorageCovering(storageBits | writeBits);
            if (hasInputStorage && outputKeptInputsStorage && (stored.getNumComponents() > 0) && (stored.getNumComponents() < clipLayout.getNumComponents()) && (ImageLayerDesc::colorStorageBits(stored) & ~ImageLayerDesc::colorStorageBits(clipLayout)).none()) {
                md.setOutputStorageNComps(stored.getNumComponents());
            }
        }
    }
} // EffectInstance::Implementation::clampMetadata

void
EffectInstance::Implementation::refreshStreamWarnings(double time,
                                                      ViewIdx view,
                                                      const NodeMetadata& md)
{
    NodePtr node = _publicInterface->getNode();

    if (!node) {
        return;
    }
    std::vector<EffectInstancePtr> inputs;
    std::vector<NodeMetadataConstPtr> inputsMetadata;
    _publicInterface->getInputsMetadataAt(time, view, &inputs, &inputsMetadata);
    int nInputs = (int)inputs.size();

    const bool supportsMultipleClipPARs = _publicInterface->supportsMultipleClipPARs();
    const bool supportsMultipleClipFPSs = _publicInterface->supportsMultipleClipFPSs();
    const double outputPAR = md.getPixelAspectRatio(-1);

    /// Set a warning on the node if the bitdepth conversion from one of the input clip to the output clip is lossy
    QString bitDepthWarning = tr("This nodes converts higher bit depths images from its inputs to work. As "
                                 "a result of this process, the quality of the images is degraded. The following conversions are done:");
    bitDepthWarning.append(QChar::fromLatin1('\n'));
    bool setBitDepthWarning = false;

    bool outputFrameRateSet = false;
    double outputFrameRate = md.getOutputFrameRate();
    bool mustWarnFPS = false;
    bool mustWarnPAR = false;

    int nbConnectedInputs = 0;
    for (int i = 0; i < nInputs; ++i) {
        if (!inputs[i] || !inputsMetadata[i]) {
            continue;
        }

        ++nbConnectedInputs;

        const NodeMetadata& inputMd = *inputsMetadata[i];
        const double fps = inputMd.getOutputFrameRate();

        if (!supportsMultipleClipFPSs) {
            if (!outputFrameRateSet) {
                outputFrameRate = fps;
                outputFrameRateSet = true;
            } else if (std::abs(outputFrameRate - fps) > 0.01) {
                // We have several inputs with different frame rates
                mustWarnFPS = true;
            }
        }

        // The clip PAR is already clamped to the output's here, so the input's own tells.
        mustWarnPAR |= !supportsMultipleClipPARs && (inputMd.getPixelAspectRatio(-1) != outputPAR);

        ImageBitDepthEnum inputOutputDepth = inputMd.getBitDepth(-1);

        //If the bit-depth conversion will be lossy, warn the user
        if ( Image::isBitDepthConversionLossy( inputOutputDepth, md.getBitDepth(i) ) ) {
            bitDepthWarning.append( QString::fromUtf8( inputs[i]->getNode()->getLabel_mt_safe().c_str() ) );
            bitDepthWarning.append( QString::fromUtf8(" (") + QString::fromUtf8( Image::getDepthString(inputOutputDepth).c_str() ) + QChar::fromLatin1(')') );
            bitDepthWarning.append( QString::fromUtf8(" ----> ") );
            bitDepthWarning.append( QString::fromUtf8( node->getLabel_mt_safe().c_str() ) );
            bitDepthWarning.append( QString::fromUtf8(" (") + QString::fromUtf8( Image::getDepthString( md.getBitDepth(i) ).c_str() ) + QChar::fromLatin1(')') );
            bitDepthWarning.append( QChar::fromLatin1('\n') );
            setBitDepthWarning = true;
        }
    }

    std::map<Node::StreamWarningEnum, QString> warnings;
    if (setBitDepthWarning) {
        warnings[Node::eStreamWarningBitdepth] = bitDepthWarning;
    } else {
        warnings[Node::eStreamWarningBitdepth] = QString();
    }

    if (mustWarnFPS && nbConnectedInputs > 1) {
        QString fpsWarning = tr("One or multiple inputs have a frame rate different of the output. "
                                "It is not handled correctly by this node. To remove this warning make sure all inputs have "
                                "the same frame-rate, either by adjusting project settings or the upstream Read node.");
        warnings[Node::eStreamWarningFrameRate] = fpsWarning;
    } else {
        warnings[Node::eStreamWarningFrameRate] = QString();
    }

    if (mustWarnPAR && nbConnectedInputs > 1) {
        QString parWarnings = tr("One or multiple input have a pixel aspect ratio different of the output. It is not "
                                 "handled correctly by this node and may yield unwanted results. Please adjust the "
                                 "pixel aspect ratios of the inputs so that they match by using a Reformat node.");
        warnings[Node::eStreamWarningPixelAspectRatio] = parWarnings;
    } else {
        warnings[Node::eStreamWarningPixelAspectRatio] = QString();
    }


    node->setStreamWarnings(warnings);
} // EffectInstance::Implementation::refreshStreamWarnings

void
EffectInstance::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                  double time)
{
    KnobHolder::refreshExtraStateAfterTimeChanged(isPlayback, time);

    NodePtr node = getNode();
    node->refreshIdentityState();
    // Layer menus list what the inputs carry at the current frame, which can change with it.
    node->relistLayerKnobs();
    node->registerProducedLayers();
    refreshCurrentFrameMetadata(time, false);
}

void
EffectInstance::assertActionIsNotRecursive() const
{
# ifdef DEBUG
    ///Only check recursions which are on a render threads, because we do authorize recursions in getRegionOfDefinition and such
    if ( QThread::currentThread() != qApp->thread() ) {
        int recursionLvl = getRecursionLevel();
        if ( getApp() && getApp()->isShowingDialog() ) {
            return;
        }
        if (recursionLvl != 0) {
            qDebug() << "A non-recursive action has been called recursively.";
        }
    }
# endif // DEBUG
}

void
EffectInstance::incrementRecursionLevel()
{
    EffectTLSDataPtr tls = _imp->tlsData->getOrCreateTLSData();

    assert(tls);
    ++tls->actionRecursionLevel;
}

void
EffectInstance::decrementRecursionLevel()
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    assert(tls);
    --tls->actionRecursionLevel;
}

int
EffectInstance::getRecursionLevel() const
{
    EffectTLSDataPtr tls = _imp->tlsData->getTLSData();

    if (!tls) {
        return 0;
    }

    return tls->actionRecursionLevel;
}

bool
EffectInstance::setClipPreferencesRunning(bool running)
{
    assert( QThread::currentThread() == qApp->thread() );
    const bool previous = _imp->runningClipPreferences;
    _imp->runningClipPreferences = running;

    return previous;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_EffectInstance.cpp"


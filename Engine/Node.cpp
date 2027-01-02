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

#include "NodePrivate.h"

#include <algorithm> // min, max
#include <atomic>
#include <bitset>
#include <cassert>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <locale>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Global/Macros.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QReadWriteLock>
#include <QTextStream>
#include <QUuid>
#include <QWaitCondition>

#include <SequenceParsing.h>
#include <ofxNatron.h>

#include "Global/FStreamsSupport.h"
#ifdef DEBUG
#include "Global/FloatingPointExceptions.h"
#endif

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Backdrop.h"
#include "Engine/CacheRetention.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/Dot.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileSystemModel.h"
#include "Engine/Format.h"
#include "Engine/GPUContextPool.h"
#include "Engine/GenericSchedulerThreadWatcher.h"
#include "Engine/Geo/GeoGroupSummary.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Log.h"
#include "Engine/Lut.h"
#include "Engine/MemoryInfo.h" // printAsRAM
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeGuiI.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OfxHost.h"
#include "Engine/OneViewNode.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/Plugin.h"
#include "Engine/PrecompNode.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurvePanelHook.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Engine/TemplateNode.h"
#include "Engine/TimeLine.h"
#include "Engine/Timer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/UndoCommand.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/VectorFollowKnobs.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"

#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"

#ifndef M_LN2
#define M_LN2       0.693147180559945309417232121458176568  /* loge(2)        */
#endif

///The flickering of edges/nodes in the nodegraph will be refreshed
///at most every...
#define NATRON_RENDER_GRAPHS_HINTS_REFRESH_RATE_SECONDS 1

// The openfx-misc generator base's own components choice (ofxsGenerator.h); it reads this
// unconditionally, so a generator's layer select must keep it in sync rather than leave it
// as a second, redundant control on the panel.
#define kParamGeneratorOutputComponents "outputComponents"

NATRON_NAMESPACE_ENTER

using std::make_pair;
using std::cout; using std::endl;
using std::shared_ptr;


// protect local classes in anonymous namespace
NATRON_NAMESPACE_ANONYMOUS_ENTER



NATRON_NAMESPACE_ANONYMOUS_EXIT



class RefreshingInputData_RAII
{
    Node::Implementation *_imp;

public:

    RefreshingInputData_RAII(Node::Implementation* imp)
        : _imp(imp)
    {
        ++_imp->isRefreshingInputRelatedData;
    }

    ~RefreshingInputData_RAII()
    {
        --_imp->isRefreshingInputRelatedData;
    }
};


/**
 *@brief Actually converting to ARGB... but it is called BGRA by
   the texture format GL_UNSIGNED_INT_8_8_8_8_REV
 **/
static unsigned int toBGRA(unsigned char r, unsigned char g, unsigned char b, unsigned char a) WARN_UNUSED_RETURN;
unsigned int
toBGRA(unsigned char r,
       unsigned char g,
       unsigned char b,
       unsigned char a)
{
    return (a << 24) | (r << 16) | (g << 8) | b;
}

namespace {
// Set while this thread computes a hash. A hash read from inside it, such as an expression's
// random seed, gets the stored hash: recomputing there would nest node locks in no fixed order.
thread_local int hashComputeDepth = 0;

// The hashes of the body nodes of the loop walkLoopBody() is hashing on this thread, if any.
thread_local const std::function<U64(const Node&)>* enclosingLoopBodyHash = 0;

class HashComputeScope {
public:
    HashComputeScope() { ++hashComputeDepth; }

    ~HashComputeScope() { --hashComputeDepth; }
};

// Set while the main thread refreshes a node's input-related data. The refresh orders the nodes
// it reaches itself, inputs first, so a reader inside it takes the data as it stands instead of
// starting another refresh from the middle of this one.
int inputRelatedDataRefreshDepth = 0;

class InputRelatedDataRefreshScope {
public:
    InputRelatedDataRefreshScope() { ++inputRelatedDataRefreshDepth; }

    ~InputRelatedDataRefreshScope() { --inputRelatedDataRefreshDepth; }
};

thread_local int inputRelatedDataRefreshDeferralDepth = 0;

int inputEditBatchDepth = 0;
std::vector<NodeWPtr> inputEditBatchEdited;

// Each edit takes the next value as the stamp of the nodes it edits. Main thread only.
U64 inputEditGeneration = 0;

// A memoized upstream stamp holds while stored under the current epoch, and the memos agree with
// the graph as of upstreamStampGraphGeneration. A graph change not taken in by a node whose
// sources it changed moves the epoch, dropping them all. Main thread only.
U64 upstreamStampEpoch = 1;
U64 upstreamStampGraphGeneration = 0;

// The walk dropping the memos below a node cannot step from a precomp's output node to the nodes
// below the precomp, which are in another app, so once one has been read as a source every drop
// drops them all.
bool upstreamStampsReadAPrecompOutput = false;

std::atomic<U64> upstreamStampWalkVisits { 0 };

std::atomic<U64> inputRelatedDataRefreshes { 0 };

bool
isOnMainThread()
{
    QCoreApplication* app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

// A cached data kind or downstream requirement counts only if stored under the current epoch.
// Moving it drops every cache at once, which an InputEditBatch does instead of walking from each
// node it invalidates; the walk at its end then reaches each node once.
std::atomic<U64> dataKindCacheEpoch { 0 };
std::vector<NodeWPtr> inputEditBatchDataKindInvalidated;
std::atomic<U64> dataKindInvalidationVisits { 0 };

// Each node whose links changed in the outermost InputEditBatch, with whether it owes linksChanged()
// rather than knobsLinksChanged() alone. The node graph rebuilds a node's link arrows on either, so
// an edit restoring many links emits once per node at the batch end instead of once per link.
std::vector<std::pair<NodeWPtr, bool>> inputEditBatchLinksChanged;
std::unordered_map<const Node*, std::size_t> inputEditBatchLinksChangedIndex;

bool
deferLinksChangedToInputEditBatch(Node* node,
                                  bool allLinks)
{
    if ((inputEditBatchDepth == 0) || (QThread::currentThread() != qApp->thread())) {
        return false;
    }
    NodePtr shared = node->weak_from_this().lock();
    if (!shared) {
        return false;
    }
    std::unordered_map<const Node*, std::size_t>::const_iterator found = inputEditBatchLinksChangedIndex.find(node);
    // Unless another node took the address since.
    if ((found != inputEditBatchLinksChangedIndex.end()) && (inputEditBatchLinksChanged[found->second].first.lock() == shared)) {
        inputEditBatchLinksChanged[found->second].second |= allLinks;

        return true;
    }
    inputEditBatchLinksChangedIndex[node] = inputEditBatchLinksChanged.size();
    inputEditBatchLinksChanged.push_back(std::make_pair(NodeWPtr(shared), allLinks));

    return true;
}

void
emitLinksChangedDeferredToInputEditBatch()
{
    std::vector<std::pair<NodeWPtr, bool>> pending;
    pending.swap(inputEditBatchLinksChanged);
    inputEditBatchLinksChangedIndex.clear();
    for (const std::pair<NodeWPtr, bool>& entry : pending) {
        NodePtr node = entry.first.lock();
        if (!node) {
            continue;
        }
        // linksChanged() reaches every slot knobsLinksChanged() does.
        if (entry.second) {
            Q_EMIT node->linksChanged();
        } else {
            Q_EMIT node->knobsLinksChanged();
        }
    }
}

int layerTableRefreshHoldDepth = 0;
ProjectWPtr layerTableRefreshPending;

// Encoding the project's layer table visits every node, and the table's widget is rebuilt when it
// changes, so a refresh reaching many nodes does this once, after the last of them.
void
releaseLayerTableRefreshHold()
{
    if (--layerTableRefreshHoldDepth > 0) {
        return;
    }
    ProjectPtr project = layerTableRefreshPending.lock();
    layerTableRefreshPending.reset();
    if (project && !project->isLoadingProject() && !project->isProjectClosing()) {
        project->queueLayersKnobRefresh();
    }
}

class LayerTableRefreshHold {
public:
    LayerTableRefreshHold() { ++layerTableRefreshHoldDepth; }

    ~LayerTableRefreshHold() { releaseLayerTableRefreshHold(); }

    LayerTableRefreshHold(const LayerTableRefreshHold&) = delete;
    LayerTableRefreshHold& operator=(const LayerTableRefreshHold&) = delete;
};

bool
isSkippedByHashInputs(const Node& node)
{
    const EffectInstancePtr effect = node.getEffectInstance();

    return node.isPassThroughGroup() || actsAsGroupInput(effect.get()) || dynamic_cast<GroupOutput*>(effect.get()) || dynamic_cast<PrecompNode*>(effect.get());
}
} // anonymous namespace

namespace {
// Cache IDs held by live nodes of every project in the process: the caches are shared.
std::mutex liveCacheIDsMutex;
std::set<std::string> liveCacheIDs;
} // anon namespace

bool
Node::claimCacheID(const std::string& cacheID)
{
    if (cacheID.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> l(liveCacheIDsMutex);

    return liveCacheIDs.insert(cacheID).second;
}

void
Node::releaseCacheID(const std::string& cacheID)
{
    if (cacheID.empty()) {
        return;
    }
    std::lock_guard<std::mutex> l(liveCacheIDsMutex);
    liveCacheIDs.erase(cacheID);
}

Node::Node(const AppInstancePtr& app,
           const NodeCollectionPtr& group,
           Plugin* plugin)
    : QObject()
    , _imp( new Implementation(this, app, group, plugin) )
{
    do {
        _imp->cacheID = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    } while (!claimCacheID(_imp->cacheID));
    _imp->cacheIDClaimed = true;
    _imp->nodeId = QUuid::createUuid().toString(QUuid::Id128).toStdString();
    QObject::connect( this, SIGNAL(pluginMemoryUsageChanged(qint64)), appPTR, SLOT(onNodeMemoryRegistered(qint64)) );
    QObject::connect(this, SIGNAL(mustDequeueActions()), this, SLOT(dequeueActions()));
    QObject::connect(this, SIGNAL(refreshIdentityStateRequested()), this, SLOT(onRefreshIdentityStateRequestReceived()), Qt::QueuedConnection);

    if (plugin && plugin->getPluginID().startsWith(QLatin1String("com.FXHOME.HitFilm"))) {
        _imp->requiresGLFinishBeforeRender = true;
    }
    _imp->setsProjectFormatFromReads = !GraphEditRecorder::isSuppressed();
}

bool
Node::isGLFinishRequiredBeforeRender() const
{
    return _imp->requiresGLFinishBeforeRender;
}

bool
Node::isPartOfProject() const
{
    return _imp->isPartOfProject;
}

bool
Node::setsProjectFormatFromReads() const
{
    return _imp->isPartOfProject && _imp->setsProjectFormatFromReads;
}

void
Node::createRotoContextConditionnally()
{
    assert(!_imp->curveContext);
    assert(_imp->effect);
    const EffectInstance::CurveContextKindEnum kind = _imp->effect->getCurveContextKind();
    if (kind == EffectInstance::eCurveContextKindNone) {
        return;
    }
    _imp->effect->beginChanges();
    if (kind == EffectInstance::eCurveContextKindPaint) {
        _imp->rotoContext = RotoContext::create( shared_from_this() );
        _imp->curveContext = _imp->rotoContext;
    } else {
        _imp->curveContext = _imp->effect->createGeometryCurveContext(shared_from_this());
        assert(_imp->curveContext);
    }
    _imp->effect->endChanges(true);
    _imp->curveContext->createBaseLayer();
}

void
Node::createTrackerContextConditionnally()
{
    assert(!_imp->trackContext);
    assert(_imp->effect);
    ///Initialize the tracker context if any
    if ( _imp->effect->isBuiltinTrackerNode() ) {
        _imp->trackContext = TrackerContext::create( shared_from_this() );
    }
}

const Plugin*
Node::getPlugin() const
{
    return _imp->plugin;
}

void
Node::switchInternalPlugin(Plugin* plugin)
{
    _imp->plugin = plugin;
}

void
Node::setPrecompNode(const PrecompNodePtr& precomp)
{
    //QMutexLocker k(&_imp->pluginsPropMutex);
    _imp->precomp = precomp;
}

PrecompNodePtr
Node::isPartOfPrecomp() const
{
    //QMutexLocker k(&_imp->pluginsPropMutex);
    return _imp->precomp.lock();
}

void
Node::setWhileCreatingPaintStroke(bool creating)
{
    QMutexLocker k(&_imp->lastStrokeMovementMutex);

    _imp->duringPaintStrokeCreation = creating;
}

bool
Node::isDuringPaintStrokeCreation() const
{
    QMutexLocker k(&_imp->lastStrokeMovementMutex);

    return _imp->duringPaintStrokeCreation;
}

void
Node::setRenderThreadSafety(RenderSafetyEnum safety)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentThreadSafety = safety;
}

RenderSafetyEnum
Node::getCurrentRenderThreadSafety() const
{
    if ( !isMultiThreadingSupportEnabledForPlugin() ) {
        return eRenderSafetyInstanceSafe;
    }
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentThreadSafety;
}

void
Node::revertToPluginThreadSafety()
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentThreadSafety = _imp->pluginSafety;
}

void
Node::setCurrentOpenGLRenderSupport(PluginOpenGLRenderSupport support)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentSupportOpenGLRender = support;
}

PluginOpenGLRenderSupport
Node::getCurrentOpenGLRenderSupport() const
{

    if (_imp->plugin) {
        PluginOpenGLRenderSupport pluginProp = _imp->plugin->getPluginOpenGLRenderSupport();
        if (pluginProp != ePluginOpenGLRenderSupportYes) {
            return pluginProp;
        }
    }

    if (!appPTR->getGPUContextPool()->isRenderingEnabled()) {
        return ePluginOpenGLRenderSupportNone;
    }

    if (getEffectiveExecution() == eExecutionCpu) {
        return ePluginOpenGLRenderSupportNone;
    }

    // Descriptor returned that it supported OpenGL, let's see if it turned off/on in the instance the OpenGL rendering
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentSupportOpenGLRender;
}

void
Node::setCurrentSequentialRenderSupport(SequentialPreferenceEnum support)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentSupportSequentialRender = support;
}

SequentialPreferenceEnum
Node::getCurrentSequentialRenderSupport() const
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentSupportSequentialRender;
}

void
Node::setCurrentSupportTiles(bool support)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentSupportTiles = support;
}

bool
Node::getCurrentSupportTiles() const
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentSupportTiles;
}

void
Node::setCurrentCanTransform(bool support)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentCanTransform = support;
}

bool
Node::getCurrentCanTransform() const
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentCanTransform;
}

void
Node::setCurrentCanInverseWarp(bool support)
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    _imp->currentCanInverseWarp = support;
}

bool
Node::getCurrentCanInverseWarp() const
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->currentCanInverseWarp;
}

void
Node::refreshDynamicProperties()
{
    PluginOpenGLRenderSupport pluginGLSupport = ePluginOpenGLRenderSupportNone;
    if (_imp->plugin) {
        pluginGLSupport = _imp->plugin->getPluginOpenGLRenderSupport();
        if (_imp->plugin->isOpenGLEnabled() && pluginGLSupport == ePluginOpenGLRenderSupportYes) {
            // Ok the plug-in supports OpenGL, figure out now if can be turned on/off by the instance
            pluginGLSupport = _imp->effect->supportsOpenGLRender();
        }
    }


    setCurrentOpenGLRenderSupport(pluginGLSupport);
    bool tilesSupported = _imp->effect->supportsTiles();
    bool multiResSupported = _imp->effect->supportsMultiResolution();
    bool canTransform = _imp->effect->getCanTransform();
    RenderSafetyEnum safety = _imp->effect->renderThreadSafety();
    setRenderThreadSafety(safety);
    setCurrentSupportTiles(multiResSupported && tilesSupported);
    setCurrentSequentialRenderSupport( _imp->effect->getSequentialPreference() );
    setCurrentCanTransform(canTransform);
    setCurrentCanInverseWarp(_imp->effect->getCanInverseWarp());
}

bool
Node::isRenderScaleSupportEnabledForPlugin() const
{
    return _imp->plugin ? _imp->plugin->isRenderScaleEnabled() : true;
}

bool
Node::isMultiThreadingSupportEnabledForPlugin() const
{
    return _imp->plugin ? _imp->plugin->isMultiThreadingEnabled() : true;
}

void
Node::prepareForNextPaintStrokeRender()
{
    {
        QMutexLocker k(&_imp->lastStrokeMovementMutex);
        _imp->strokeBitmapCleared = false;
    }
    _imp->effect->clearActionsCache();
}

void
Node::setLastPaintStrokeDataNoRotopaint()
{
    {
        QMutexLocker k(&_imp->lastStrokeMovementMutex);
        _imp->strokeBitmapCleared = false;
        _imp->duringPaintStrokeCreation = true;
    }
}

void
Node::invalidateLastPaintStrokeDataNoRotopaint()
{
    {
        QMutexLocker k(&_imp->lastStrokeMovementMutex);
        _imp->duringPaintStrokeCreation = false;
    }
}

RectD
Node::getPaintStrokeRoD_duringPainting() const
{
    return getApp()->getPaintStrokeWholeBbox();
}

void
Node::getPaintStrokeRoD(double time,
                        RectD* bbox) const
{
    bool duringPaintStroke = _imp->effect->isDuringPaintStrokeCreationThreadLocal();
    QMutexLocker k(&_imp->lastStrokeMovementMutex);

    if (duringPaintStroke) {
        *bbox = getPaintStrokeRoD_duringPainting();
    } else {
        RotoDrawableItemPtr stroke = _imp->paintStroke.lock();
        if (!stroke) {
            throw std::logic_error("");
        }
        *bbox = stroke->getBoundingBox(time, false);
    }
}

bool
Node::isLastPaintStrokeBitmapCleared() const
{
    QMutexLocker k(&_imp->lastStrokeMovementMutex);

    return _imp->strokeBitmapCleared;
}

void
Node::clearLastPaintStrokeRoD()
{
    QMutexLocker k(&_imp->lastStrokeMovementMutex);

    _imp->strokeBitmapCleared = true;
}

void
Node::getLastPaintStrokePoints(double time,
                               unsigned int mipmapLevel,
                               std::list<std::list<std::pair<Point, double> > >* strokes,
                               int* strokeIndex) const
{
    bool duringPaintStroke;
    {
        QMutexLocker k(&_imp->lastStrokeMovementMutex);
        duringPaintStroke = _imp->duringPaintStrokeCreation;
    }

    if (duringPaintStroke) {
        getApp()->getLastPaintStrokePoints(strokes, strokeIndex);
        //adapt to mipmaplevel if needed
        if (mipmapLevel == 0) {
            return;
        }
        int pot = 1 << mipmapLevel;
        for (std::list<std::list<std::pair<Point, double> > >::iterator it = strokes->begin(); it != strokes->end(); ++it) {
            for (std::list<std::pair<Point, double> >::iterator it2 = it->begin(); it2 != it->end(); ++it2) {
                std::pair<Point, double> &p = *it2;
                p.first.x /= pot;
                p.first.y /= pot;
            }
        }
    } else {
        RotoDrawableItemPtr item = _imp->paintStroke.lock();
        RotoStrokeItem* stroke = dynamic_cast<RotoStrokeItem*>( item.get() );
        assert(stroke);
        if (!stroke) {
            throw std::logic_error("");
        }
        stroke->evaluateStroke(mipmapLevel, time, strokes);
        *strokeIndex = 0;
    }
}

ImagePtr
Node::getOrRenderLastStrokeImage(unsigned int mipmapLevel,
                                 double par,
                                 const ImageLayerDesc& components,
                                 ImageBitDepthEnum depth) const
{
    QMutexLocker k(&_imp->lastStrokeMovementMutex);
    std::list<RectI> restToRender;
    RotoDrawableItemPtr item = _imp->paintStroke.lock();
    RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);

    assert(stroke);
    if (!stroke) {
        throw std::logic_error("");
    }

    // qDebug() << getScriptName_mt_safe().c_str() << "Rendering stroke: " << _imp->lastStrokeMovementBbox.x1 << _imp->lastStrokeMovementBbox.y1 << _imp->lastStrokeMovementBbox.x2 << _imp->lastStrokeMovementBbox.y2;

    RectD lastStrokeBbox;
    std::list<std::pair<Point, double> > lastStrokePoints;
    double distNextIn = 0.;
    ImagePtr strokeImage;
    getApp()->getRenderStrokeData(&lastStrokeBbox, &lastStrokePoints, &distNextIn, &strokeImage);
    double distToNextOut = stroke->renderSingleStroke(lastStrokeBbox, lastStrokePoints, mipmapLevel, par, components, depth, distNextIn, &strokeImage);

    getApp()->updateStrokeImage(strokeImage, distToNextOut, true);

    return strokeImage;
}

void
Node::refreshAcceptedBitDepths()
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->effect->addSupportedBitDepth(&_imp->supportedDepths);
}

bool
Node::isNodeCreated() const
{
    return _imp->nodeCreated;
}

bool
Node::setStreamWarningInternal(StreamWarningEnum warning,
                               const QString& message)
{
    assert( QThread::currentThread() == qApp->thread() );
    std::map<Node::StreamWarningEnum, QString>::iterator found = _imp->streamWarnings.find(warning);
    if ( found == _imp->streamWarnings.end() ) {
        _imp->streamWarnings.insert( std::make_pair(warning, message) );

        return true;
    } else {
        if (found->second != message) {
            found->second = message;

            return true;
        }
    }

    return false;
}

void
Node::setStreamWarning(StreamWarningEnum warning,
                       const QString& message)
{
    if ( setStreamWarningInternal(warning, message) ) {
        Q_EMIT streamWarningsChanged();
    }
}

void
Node::setStreamWarnings(const std::map<StreamWarningEnum, QString>& warnings)
{
    bool changed = false;

    for (std::map<StreamWarningEnum, QString>::const_iterator it = warnings.begin(); it != warnings.end(); ++it) {
        changed |= setStreamWarningInternal(it->first, it->second);
    }
    if (changed) {
        Q_EMIT streamWarningsChanged();
    }
}

void
Node::clearStreamWarning(StreamWarningEnum warning)
{
    assert( QThread::currentThread() == qApp->thread() );
    std::map<Node::StreamWarningEnum, QString>::iterator found = _imp->streamWarnings.find(warning);
    if ( ( found == _imp->streamWarnings.end() ) || found->second.isEmpty() ) {
        return;
    }
    found->second.clear();
    Q_EMIT streamWarningsChanged();
}

void
Node::getStreamWarnings(std::map<StreamWarningEnum, QString>* warnings) const
{
    assert( QThread::currentThread() == qApp->thread() );
    *warnings = _imp->streamWarnings;
}

void
Node::declareRotoPythonField()
{
    if (getScriptName_mt_safe().empty() || _imp->pythonDeclarationDeferred) {
        return;
    }
    assert(_imp->curveContext);
    std::string appID = getApp()->getAppIDString();
    std::string nodeName = getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    std::string err;
    std::string script = nodeFullName + ".roto = " + nodeFullName + ".getRotoContext()\n";
    if ( !appPTR->isBackground() ) {
        getApp()->printAutoDeclaredVariable(script);
    }
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("Node::declareRotoPythonField(): interpretPythonScript(" + script + ") failed!");
    }
    _imp->curveContext->declarePythonFields();
}

void
Node::declareTrackerPythonField()
{
    if (getScriptName_mt_safe().empty() || _imp->pythonDeclarationDeferred) {
        return;
    }

    assert(_imp->trackContext);
    std::string appID = getApp()->getAppIDString();
    std::string nodeName = getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    std::string err;
    std::string script = nodeFullName + ".tracker = " + nodeFullName + ".getTrackerContext()\n";
    if ( !appPTR->isBackground() ) {
        getApp()->printAutoDeclaredVariable(script);
    }
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("Node::declareTrackerPythonField(): interpretPythonScript(" + script + ") failed!");
    }
    _imp->trackContext->declarePythonFields();
}

NodeCollectionPtr
Node::getGroup() const
{
    return _imp->group.lock();
}

void
Node::Implementation::appendChild(const NodePtr& child)
{
    QMutexLocker k(&childrenMutex);

    for (NodesWList::iterator it = children.begin(); it != children.end(); ++it) {
        if (it->lock() == child) {
            return;
        }
    }
    children.push_back(child);
}

void
Node::fetchParentMultiInstancePointer()
{
    NodesList nodes = _imp->group.lock()->getNodes();
    NodePtr thisShared = shared_from_this();

    for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ( (*it)->getScriptName() == _imp->multiInstanceParentName ) {
            ///no need to store the boost pointer because the main instance lives the same time
            ///as the child
            _imp->multiInstanceParent = *it;
            (*it)->_imp->appendChild(thisShared);
            refreshDerivedPanelVisibilityRegistration();
            QObject::connect( it->get(), SIGNAL(inputChanged(int)), this, SLOT(onParentMultiInstanceInputChanged(int)) );
            break;
        }
    }
}

NodePtr
Node::getParentMultiInstance() const
{
    return _imp->multiInstanceParent.lock();
}

bool
Node::isMultiInstance() const
{
    return _imp->isMultiInstance;
}

///Accessed by the serialization thread, but mt safe since never changed
std::string
Node::getParentMultiInstanceName() const
{
    return _imp->multiInstanceParentName;
}

void
Node::getChildrenMultiInstance(NodesList* children) const
{
    QMutexLocker k(&_imp->childrenMutex);

    for (NodesWList::const_iterator it = _imp->children.begin(); it != _imp->children.end(); ++it) {
        children->push_back( it->lock() );
    }
}

U64
Node::getHashValue() const
{
    return getContentHash();
}

U64
Node::getContentHash() const
{
    if (hashComputeDepth == 0) {
        flushHashDirtyMarksBeforeRead(this);
        if (isHashDirty()) {
            const_cast<Node*>(this)->refreshDirtyHashes();
        }
    }

    return getStoredContentHash();
}

U64
Node::getStoredContentHash() const
{
    U64 hash;
    {
        QReadLocker l(&_imp->contentHashMutex);
        hash = _imp->contentHash;
    }
    if (ContentHasher::isSalted(hash)) {
        ContentHasher::noteSalted();
    }

    return hash;
}

U64
Node::getStoredBaseContentHash() const
{
    QReadLocker l(&_imp->contentHashMutex);

    return _imp->baseContentHash;
}

U64
Node::computeContentHashOverInputs(const std::function<U64(const Node&)>& inputHash) const
{
    if (!_imp->effect) {
        return 0;
    }
    (void)getContentHash();
    HashInputs inputs;
    getHashInputs(&inputs);
    HashComputeScope computing;

    return computeContentHash(0, inputs, &inputHash);
}

bool
Node::isHashComputeInProgress()
{
    return hashComputeDepth > 0;
}

bool
Node::getHashValueIfUpToDate(U64* hash) const
{
    if (hashComputeDepth == 0) {
        flushHashDirtyMarksBeforeRead(this);
    }
    if (isHashDirty()) {
        return false;
    }
    *hash = getStoredContentHash();

    return true;
}

void
Node::adoptSerializedCacheID(const std::string& cacheID)
{
    // A paste or a second open of the same project keeps the fresh ID.
    if (!claimCacheID(cacheID)) {
        return;
    }
    std::string previous;
    {
        QMutexLocker k(&_imp->nameMutex);
        if (_imp->cacheIDClaimed) {
            previous = _imp->cacheID;
        }
        _imp->cacheID = cacheID;
        _imp->cacheIDClaimed = true;
    }
    releaseCacheID(previous);
}

void
Node::releaseOwnCacheID()
{
    std::string id;
    {
        QMutexLocker k(&_imp->nameMutex);
        if (!_imp->cacheIDClaimed) {
            return;
        }
        id = _imp->cacheID;
        _imp->cacheIDClaimed = false;
    }
    releaseCacheID(id);
}

std::string
Node::getCacheID() const
{
    QMutexLocker k(&_imp->nameMutex);

    return _imp->cacheID;
}

std::string
Node::getNodeId() const
{
    QMutexLocker k(&_imp->nameMutex);

    return _imp->nodeId;
}

bool
Node::isValidNodeId(const std::string& id)
{
    return Serialization::isWellFormedNodeId(id);
}

bool
Node::computeHashInternal(U64 projectDigest,
                          const HashInputs& inputs,
                          U64* newContentHash)
{
    *newContentHash = 0;
    if (!_imp->effectForWorker()) {
        return false;
    }
    if (!_imp->inputsInitialized) {
        qDebug() << "Node::computeHash(): inputs not initialized";
    }

    // Computed before taking contentHashMutex: knob content hashing and input reads must not run
    // under this node's write lock.
    HashNamespacesConstPtr namespaces;
    U64 baseContentHash = 0;
    const U64 contentHash = computeContentHash(projectDigest, inputs, nullptr, &namespaces, &baseContentHash);

    U64 oldContentHash;
    {
        QWriteLocker l(&_imp->contentHashMutex);

        oldContentHash = _imp->contentHash;
        _imp->contentHash = contentHash;
        _imp->baseContentHash = baseContentHash;
        _imp->hashNamespaces = namespaces;
    }
    *newContentHash = contentHash;

    return oldContentHash != contentHash;
} // Node::computeHashInternal

namespace {
// The digest of the entries in hashNamespace; empty is the knobs of the content hash.
template <class Entries>
U64
digestKnobsDigestEntries(const Entries& entries,
                         const std::string& hashNamespace)
{
    ContentHasher h;
    U64 count = 0;

    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].hashNamespace != hashNamespace) {
            continue;
        }
        h.appendString(entries[i].name);
        const KnobIPtr liveKnob = entries[i].liveKnob.lock();
        h.appendU64(liveKnob ? liveKnob->getContentHash() : entries[i].hash);
        ++count;
    }
    h.appendU64(count);

    return h.finalize();
}
} // anon namespace

U64
Node::getKnobsContentDigest(bool* hasExpression,
                            bool* hasLiveOrAnimated) const
{
    // Read before any knob: an edit made meanwhile invalidates after it lands, so it moves the
    // generation past the one stored here and the next call rebuilds.
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        *hasExpression = false;
        if (hasLiveOrAnimated) {
            *hasLiveOrAnimated = false;
        }

        return 0;
    }
    const U64 generation = effect->getKnobsContentGeneration();
    const KnobHolder* holder = effect.get();

    QMutexLocker l(&_imp->knobsDigestMutex);
    if (!_imp->knobsDigestValid || (_imp->knobsDigestGeneration != generation)) {
        std::vector<Implementation::KnobsDigestEntry>& entries = _imp->knobsDigestEntries;
        entries.clear();
        bool anyExpression = false;
        bool anyLive = false;
        bool anyAnimated = false;
        // Hashes are recomputed on render threads too, while the main thread may add or remove knobs.
        const KnobsVec knobs = effect->getKnobs_mt_safe();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            const KnobIPtr& knob = *it;
            if (!knob || !knob->isRenderHashed()) {
                continue;
            }
            bool knobHasExpression = false;
            bool readsOutsideKnob = false;
            knob->getContentHashDependencies(&knobHasExpression, &readsOutsideKnob);
            anyExpression = anyExpression || knobHasExpression;
            anyAnimated = anyAnimated || knob->hasAnimation();
            Implementation::KnobsDigestEntry entry;
            entry.name = knob->getName();
            entry.hash = 0;
            entry.hashNamespace = knob->getHashNamespace();
            // A knob owned by another holder invalidates that holder's generation, not this one,
            // so it is hashed live like a knob that reads another knob or a file.
            if (readsOutsideKnob || (knob->getHolder() != holder)) {
                entry.liveKnob = knob;
                anyLive = true;
            } else {
                entry.hash = knob->getContentHash();
            }
            entries.push_back(entry);
        }
        std::sort(entries.begin(), entries.end(),
                  [](const Implementation::KnobsDigestEntry& a, const Implementation::KnobsDigestEntry& b) {
                      return a.name < b.name;
                  });
        _imp->knobsDigestHasExpression = anyExpression;
        _imp->knobsDigestHasLiveEntries = anyLive;
        _imp->knobsDigestHasAnimation = anyAnimated;
        _imp->knobsDigestGeneration = generation;
        _imp->knobsDigestValid = true;
        if (!anyLive) {
            _imp->knobsDigest = digestKnobsDigestEntries(entries, std::string());
        }
    }

    *hasExpression = _imp->knobsDigestHasExpression;
    if (hasLiveOrAnimated) {
        *hasLiveOrAnimated = _imp->knobsDigestHasLiveEntries || _imp->knobsDigestHasAnimation;
    }
    if (!_imp->knobsDigestHasLiveEntries) {
        return _imp->knobsDigest;
    }

    return digestKnobsDigestEntries(_imp->knobsDigestEntries, std::string());
} // Node::getKnobsContentDigest

std::map<std::string, U64>
Node::getKnobsNamespaceDigests() const
{
    std::map<std::string, U64> digests;

    if (!_imp->effectForWorker()) {
        return digests;
    }
    // Brings the entries up to date.
    bool hasExpression = false;
    (void)getKnobsContentDigest(&hasExpression);

    QMutexLocker l(&_imp->knobsDigestMutex);
    const std::vector<Implementation::KnobsDigestEntry>& entries = _imp->knobsDigestEntries;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::string& hashNamespace = entries[i].hashNamespace;
        if (!hashNamespace.empty() && !digests.count(hashNamespace)) {
            digests[hashNamespace] = digestKnobsDigestEntries(entries, hashNamespace);
        }
    }

    return digests;
}

HashNamespacesConstPtr
Node::getHashNamespaces() const
{
    QReadLocker l(&_imp->contentHashMutex);

    return _imp->hashNamespaces;
}

void
HashNamespaces::appendAll(ContentHasher& h) const
{
    h.appendU64(scopes.size());
    for (std::map<std::string, Scope>::const_iterator scope = scopes.begin(); scope != scopes.end(); ++scope) {
        h.appendString(scope->first);
        h.appendString(scope->second.defaultRenderer);
        h.appendBool(scope->second.settled);
        h.appendU64(scope->second.digests.size());
        for (std::map<std::string, U64>::const_iterator digest = scope->second.digests.begin(); digest != scope->second.digests.end(); ++digest) {
            h.appendString(digest->first);
            h.appendU64(digest->second);
        }
    }
    h.appendString(active);
    h.appendBool(uncertain);
    h.appendBool(activeSettled);
}

void
HashNamespaces::unsettle()
{
    uncertain = true;
    activeSettled = false;
    for (std::map<std::string, Scope>::iterator scope = scopes.begin(); scope != scopes.end(); ++scope) {
        scope->second.settled = false;
    }
}

U64
Node::computeContentHash(U64 projectDigest,
                         const HashInputs& inputs,
                         const std::function<U64(const Node&)>* inputHash,
                         HashNamespacesConstPtr* namespaces,
                         U64* baseHash) const
{
    ContentHasher::SaltScope salt;
    ContentHasher h;
    auto hashOf = [inputHash](const Node& input) -> U64 {
        const U64 hash = inputHash ? (*inputHash)(input) : input.getStoredBaseContentHash();
        if (ContentHasher::isSalted(hash)) {
            ContentHasher::noteSalted();
        }

        return hash;
    };

    h.appendString(getPluginID());
    if (_imp->plugin) {
        h.appendI64(_imp->plugin->getMajorVersion());
        h.appendI64(_imp->plugin->getMinorVersion());
        h.appendU64(_imp->plugin->getBinaryContentStamp());
    } else {
        h.appendBool(false);
    }

    bool hasExpression = false;
    h.appendU64(getKnobsContentDigest(&hasExpression));
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (effect) {
        effect->appendNodeContentHash(h);
    }

    // Expressions resolve thisNode/thisGroup and other nodes by name, so the same expression
    // under another name can evaluate differently.
    h.appendBool(hasExpression);
    if (hasExpression) {
        h.appendString(getFullyQualifiedName());
    }

    // Content hashes are never 0, so 0 marks an unconnected viewer input unambiguously.
    if (inputs.isViewer) {
        for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
            h.appendI64(inputs.bySlot[i].first);
            const NodePtr& input = inputs.bySlot[i].second;
            h.appendU64(input ? hashOf(*input) : 0);
        }
    } else {
        for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
            h.appendI64(inputs.bySlot[i].first);
            h.appendU64(hashOf(*inputs.bySlot[i].second));
        }
        h.appendU64(inputs.bySlot.size());
    }

    // Roto geometry lives in the context and the items, not in knobs, so it is hashed here. The
    // tags keep absent and present contributions from colliding.
    if (_imp->curveContext) {
        h.appendString("rotoContext");
        h.appendU64(_imp->curveContext->getContentHash());
    }
    RotoDrawableItemPtr strokeItem = _imp->paintStroke.lock();
    if (strokeItem) {
        h.appendString("rotoItem");
        h.appendU64(strokeItem->getContentHash());
    }

    // isNodeDisabled() inherits the disabled state and the lifetime of the enclosing groups, and
    // identity results are cached under this hash, so editing either on a group must move the
    // hashes of the nodes inside it.
    U64 enclosingGroups = 0;
    NodeCollectionPtr collection = getGroup();
    while (NodeGroup* enclosingGroup = dynamic_cast<NodeGroup*>(collection.get())) {
        NodePtr groupNode = enclosingGroup->getNode();
        if (!groupNode) {
            break;
        }
        KnobBoolPtr groupDisabled = groupNode->getDisabledKnob();
        h.appendBool(bool(groupDisabled));
        if (groupDisabled) {
            groupDisabled->appendContentHash(h);
        }
        KnobBoolPtr groupLifetimeEnabled = groupNode->_imp->enableLifeTimeKnob.lock();
        h.appendBool(bool(groupLifetimeEnabled));
        if (groupLifetimeEnabled) {
            groupLifetimeEnabled->appendContentHash(h);
        }
        KnobIntPtr groupLifetime = groupNode->_imp->lifeTimeKnob.lock();
        h.appendBool(bool(groupLifetime));
        if (groupLifetime) {
            groupLifetime->appendContentHash(h);
        }
        ++enclosingGroups;
        collection = groupNode->getGroup();
    }
    h.appendU64(enclosingGroups);

    ProjectPtr project = getApp()->getProject();
    // The project digest leaves the frame range out, so only the nodes that can read it re-key
    // when it changes. An expression may read it through the project's parameters.
    const bool usesProjectFrameRange = hasExpression || (effect && effect->dependsOnProjectFrameRange());
    h.appendBool(usesProjectFrameRange);
    if (usesProjectFrameRange) {
        double first = 0., last = 0.;
        project->getFrameRange(&first, &last);
        h.appendDouble(first);
        h.appendDouble(last);
    }

    const U64 digest = projectDigest ? projectDigest : project->getContentDigest();
    if (ContentHasher::isSalted(digest)) {
        ContentHasher::noteSalted();
    }
    h.appendU64(digest);

    // A table holds plain digests, so a salted namespace upstream shows only in the full hash of
    // the input it came through, which getStoredContentHash() notes as salted.
    const auto noteNamespaceSalt = [&inputs]() {
        for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
            const NodePtr& input = inputs.bySlot[i].second;
            if (input && input->getHashNamespaces()) {
                (void)input->getStoredContentHash();
            }
        }
    };
    // An effect that folds what it reads of the namespaces itself has them in its base hash.
    const bool consumesNamespaces = effect && effect->consumesHashNamespaces();
    if (consumesNamespaces) {
        noteNamespaceSalt();
    }
    const U64 base = ContentHasher::withSaltFlag(h.finalize(), salt.salted());
    if (baseHash) {
        *baseHash = base;
    }

    // The namespaced knobs upstream are in the stage this node reads, so every node folds them
    // all, but an effect that folds what it reads of them itself and outputs no stage. They are
    // folded last and kept out of the base hash: the inputs' base hashes are what a node folds, so
    // a consumer is not moved by the namespaces it leaves out.
    HashNamespacesConstPtr table;
    if (effect && !consumesNamespaces) {
        table = mergeHashNamespaces(inputs);
    }
    if (namespaces) {
        *namespaces = table;
    }
    if (!table) {
        return base;
    }
    noteNamespaceSalt();
    ContentHasher full;
    full.appendU64(base);
    table->appendAll(full);

    return ContentHasher::withSaltFlag(full.finalize(), salt.salted());
} // Node::computeContentHash

HashNamespacesConstPtr
Node::mergeHashNamespaces(const HashInputs& inputs) const
{
    // The inputs' tables, weakest first, as USDMerge stacks a later input's layers over an
    // earlier one's, then the node's own on top.
    std::shared_ptr<HashNamespaces> merged;
    HashNamespacesConstPtr only;
    int tables = 0;
    bool unsettled = false;
    for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
        const NodePtr& input = inputs.bySlot[i].second;
        HashNamespacesConstPtr table = input ? input->getHashNamespaces() : HashNamespacesConstPtr();
        if (!table) {
            continue;
        }
        if (tables++ == 0) {
            only = table;
            continue;
        }
        if (!merged) {
            merged = std::make_shared<HashNamespaces>(*only);
            unsettled = only->uncertain;
        }
        unsettled = unsettled || table->uncertain;
        for (std::map<std::string, HashNamespaces::Scope>::const_iterator scope = table->scopes.begin(); scope != table->scopes.end(); ++scope) {
            HashNamespaces::Scope& into = merged->scopes[scope->first];
            for (std::map<std::string, U64>::const_iterator digest = scope->second.digests.begin(); digest != scope->second.digests.end(); ++digest) {
                ContentHasher h;
                h.appendU64(into.digests[digest->first]);
                h.appendU64(digest->second);
                into.digests[digest->first] = h.finalize();
            }
            if (scope->second.defaultRenderer.empty()) {
                continue;
            }
            // A layer two inputs share keeps its weakest position in the merge, so the later
            // input is not stronger for what it shares: two renderers on a prim stay unsettled.
            if (!into.defaultRenderer.empty() && (into.defaultRenderer != scope->second.defaultRenderer)) {
                unsettled = true;
            }
            into.defaultRenderer = scope->second.defaultRenderer;
        }
        if (!table->active.empty()) {
            if (!merged->active.empty() && (merged->active != table->active)) {
                unsettled = true;
            }
            merged->active = table->active;
        }
    }

    // A file read may author render settings prims, naming another renderer or active prim.
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (effect && effect->mayAuthorUntrackedRenderSettings()) {
        unsettled = true;
    }

    std::string path, defaultRenderer;
    bool active = false;
    const bool authors = effect && effect->getHashNamespaceScope(&path, &defaultRenderer, &active);
    U64 settingsScope = 0;
    bool timeVarying = false, scopeUncertain = false;
    const bool hasScope = computeSettingsScope(inputs, &settingsScope, &timeVarying, &scopeUncertain);
    if (!authors && !unsettled && !hasScope) {
        return merged ? HashNamespacesConstPtr(merged) : only;
    }
    if (!merged) {
        merged = only ? std::make_shared<HashNamespaces>(*only) : std::make_shared<HashNamespaces>();
    }
    if (unsettled) {
        merged->unsettle();
    }
    merged->settingsScope = settingsScope;
    merged->settingsScopeTimeVarying = timeVarying;
    merged->settingsScopeUncertain = !hasScope || scopeUncertain;
    if (!authors) {
        return merged;
    }
    HashNamespaces::Scope& own = merged->scopes[path];
    const std::map<std::string, U64> digests = getKnobsNamespaceDigests();
    for (std::map<std::string, U64>::const_iterator digest = digests.begin(); digest != digests.end(); ++digest) {
        // What upstream authors on the prim stays where this node authors nothing.
        ContentHasher h;
        h.appendU64(own.digests[digest->first]);
        h.appendU64(digest->second);
        own.digests[digest->first] = h.finalize();
    }
    // The node's layer is over everything upstream, so what it authors is settled.
    own.defaultRenderer = defaultRenderer;
    own.settled = true;
    if (active) {
        merged->active = path;
        merged->activeSettled = true;
    }

    return merged;
} // Node::mergeHashNamespaces

bool
Node::computeSettingsScope(const HashInputs& inputs,
                           U64* digest,
                           bool* timeVarying,
                           bool* uncertain) const
{
    *digest = 0;
    *timeVarying = false;
    *uncertain = false;
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return false;
    }
    std::vector<std::pair<int, NodePtr>> sources;
    for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
        if (inputs.bySlot[i].second) {
            sources.push_back(inputs.bySlot[i]);
        }
    }
    for (std::size_t i = 0; i < inputs.extraSources.size(); ++i) {
        if (inputs.extraSources[i]) {
            sources.push_back(std::make_pair(-1 - (int)i, inputs.extraSources[i]));
        }
    }
    int tables = 0;
    HashNamespacesConstPtr onlyTable;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (HashNamespacesConstPtr table = sources[i].second->getHashNamespaces()) {
            ++tables;
            onlyTable = table;
        }
    }
    if ((tables == 0) && (effect->getOutputDataKind() != eDataKindScene)) {
        return false;
    }

    const bool authors = effect->mayAuthorRenderSettingsScope();
    if (!authors && (tables == 1) && (sources.size() == 1)) {
        *digest = onlyTable->settingsScope;
        *timeVarying = onlyTable->settingsScopeTimeVarying;
        *uncertain = onlyTable->settingsScopeUncertain;

        return true;
    }

    ContentHasher h;
    h.appendString(getPluginID());
    h.appendBool(authors);
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const NodePtr& source = sources[i].second;
        h.appendI64(sources[i].first);
        if (HashNamespacesConstPtr table = source->getHashNamespaces()) {
            h.appendBool(true);
            h.appendU64(table->settingsScope);
            *timeVarying = *timeVarying || table->settingsScopeTimeVarying;
            *uncertain = *uncertain || table->settingsScopeUncertain;
            continue;
        }
        h.appendBool(false);
        // Pixels never become stage opinions; any other kind without a table (raw data,
        // geometry, a pass-through fed by one) is keyed whole.
        const EffectInstancePtr sourceEffect = source->getEffectInstance();
        if (!authors || (sourceEffect && (sourceEffect->getOutputDataKind() == eDataKindImage))) {
            continue;
        }
        h.appendU64(source->getStoredBaseContentHash());
        *timeVarying = true;
    }
    h.appendU64(sources.size());
    if (!authors) {
        *digest = h.finalize();

        return true;
    }

    if (_imp->plugin) {
        h.appendI64(_imp->plugin->getMajorVersion());
        h.appendI64(_imp->plugin->getMinorVersion());
        h.appendU64(_imp->plugin->getBinaryContentStamp());
    }
    bool hasExpression = false, liveOrAnimated = false;
    h.appendU64(getKnobsContentDigest(&hasExpression, &liveOrAnimated));
    const std::map<std::string, U64> namespaceDigests = getKnobsNamespaceDigests();
    for (std::map<std::string, U64>::const_iterator it = namespaceDigests.begin(); it != namespaceDigests.end(); ++it) {
        h.appendString(it->first);
        h.appendU64(it->second);
    }
    effect->appendNodeContentHash(h);
    *timeVarying = *timeVarying || liveOrAnimated;
    *uncertain = *uncertain || hasExpression || !inputs.metadataSources.empty();

    int first = 0, last = 0;
    if (isLifetimeActivated(&first, &last)) {
        h.appendI64(first);
        h.appendI64(last);
        *timeVarying = true;
    }
    if (effect->dependsOnProjectFrameRange()) {
        double rangeFirst = 0., rangeLast = 0.;
        getApp()->getProject()->getFrameRange(&rangeFirst, &rangeLast);
        h.appendDouble(rangeFirst);
        h.appendDouble(rangeLast);
    }
    // An enclosing group's disabled state and lifetime apply to the node.
    NodeCollectionPtr collection = getGroup();
    while (NodeGroup* enclosingGroup = dynamic_cast<NodeGroup*>(collection.get())) {
        NodePtr groupNode = enclosingGroup->getNode();
        if (!groupNode) {
            break;
        }
        bool groupExpression = false, groupLiveOrAnimated = false;
        h.appendU64(groupNode->getKnobsContentDigest(&groupExpression, &groupLiveOrAnimated));
        int groupFirst = 0, groupLast = 0;
        *timeVarying = *timeVarying || groupLiveOrAnimated || groupNode->isLifetimeActivated(&groupFirst, &groupLast);
        *uncertain = *uncertain || groupExpression;
        collection = groupNode->getGroup();
    }
    *digest = h.finalize();

    return true;
} // Node::computeSettingsScope

void
Node::walkLoopBody(const std::vector<NodePtr>& begins,
                   const NodePtr& tail,
                   const NodePtr& end,
                   U64* digest,
                   std::vector<NodePtr>* outsideSources)
{
    // Stands for every one of begins, whatever they render: they all output the same iteration,
    // and what their own hashes fold in is their inputs'.
    const U64 kBeginTag = 0x6c6f6f70426567ULL;

    if (digest) {
        *digest = kBeginTag;
    }
    if (begins.empty() || !tail) {
        return;
    }
    // The walk can run outside a hash refresh, and must not start one from inside its own hashing.
    std::optional<HashComputeScope> computing;
    if (digest) {
        computing.emplace();
    }
    std::unordered_set<const Node*> beginSet;
    for (const NodePtr& begin : begins) {
        if (begin) {
            beginSet.insert(begin.get());
        }
    }
    const bool tailIsBegin = (beginSet.find(tail.get()) != beginSet.end());
    // Downstream of begins, so only these can be in the body: the walk up from tail does not
    // enter what feeds the body from outside.
    std::unordered_set<const Node*> downstream;
    {
        std::vector<NodePtr> pending;
        for (const NodePtr& begin : begins) {
            if (begin) {
                begin->appendOutputsWithGroupRedirection(&pending);
            }
        }
        while (!pending.empty()) {
            NodePtr node = std::move(pending.back());
            pending.pop_back();
            if (!node || (node == end) || (beginSet.find(node.get()) != beginSet.end()) || !downstream.insert(node.get()).second) {
                continue;
            }
            node->appendOutputsWithGroupRedirection(&pending);
        }
    }
    if (!tailIsBegin && (downstream.find(tail.get()) == downstream.end())) {
        return;
    }

    std::unordered_map<const Node*, U64> bodyHashes;
    const std::function<U64(const Node&)>* enclosing = enclosingLoopBodyHash;
    const std::function<U64(const Node&)> hashOf = [&](const Node& node) -> U64 {
        if (beginSet.find(&node) != beginSet.end()) {
            return kBeginTag;
        }
        std::unordered_map<const Node*, U64>::const_iterator found = bodyHashes.find(&node);
        if (found != bodyHashes.end()) {
            return found->second;
        }

        return enclosing ? (*enclosing)(node) : node.getStoredContentHash();
    };
    const U64 projectDigest = digest ? tail->getApp()->getProject()->getContentDigest() : 0;
    std::unordered_set<const Node*> sourcesSeen;
    std::unordered_set<const Node*> entered;
    // Post-order, so every body node is hashed after the body nodes it reads.
    std::vector<std::pair<NodePtr, bool>> stack(1, std::make_pair(tail, false));
    HashInputs inputs;

    struct LoopBodyHashScope {
        const std::function<U64(const Node&)>* previous;
        explicit LoopBodyHashScope(const std::function<U64(const Node&)>* current)
            : previous(enclosingLoopBodyHash)
        {
            enclosingLoopBodyHash = current;
        }

        ~LoopBodyHashScope() { enclosingLoopBodyHash = previous; }
    };
    LoopBodyHashScope scope(&hashOf);
    while (!stack.empty()) {
        const NodePtr node = stack.back().first;
        const bool expanded = stack.back().second;
        if (beginSet.find(node.get()) != beginSet.end()) {
            stack.pop_back();
            continue;
        }
        if (expanded) {
            stack.pop_back();
            if (digest) {
                node->getHashInputs(&inputs);
                bodyHashes[node.get()] = node->computeContentHash(projectDigest, inputs, &hashOf);
            } else {
                bodyHashes[node.get()] = 0;
            }
            continue;
        }
        if (!entered.insert(node.get()).second) {
            // Reached again through another path; a cycle leaves it to its first visit.
            stack.pop_back();
            continue;
        }
        stack.back().second = true;
        node->getHashInputs(&inputs);
        // A nested feedback loop's LoopBegin folds what feeds its body in: walked first, so it
        // reads their hashes as this walk gives them.
        std::vector<NodePtr> reads;
        reads.reserve(inputs.bySlot.size() + inputs.extraSources.size());
        for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
            reads.push_back(inputs.bySlot[i].second);
        }
        reads.insert(reads.end(), inputs.extraSources.begin(), inputs.extraSources.end());
        for (const NodePtr& input : reads) {
            if (!input || (beginSet.find(input.get()) != beginSet.end())) {
                continue;
            }
            if (downstream.find(input.get()) != downstream.end()) {
                if (entered.find(input.get()) == entered.end()) {
                    stack.push_back(std::make_pair(input, false));
                }
            } else if (outsideSources && sourcesSeen.insert(input.get()).second) {
                outsideSources->push_back(input);
            }
        }
    }
    if (digest && !tailIsBegin) {
        *digest = hashOf(*tail);
        if (ContentHasher::isSalted(*digest)) {
            ContentHasher::noteSalted();
        }
    }
} // Node::walkLoopBody

bool
Node::dependsOnProjectFrameRange() const
{
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return false;
    }
    if (effect->dependsOnProjectFrameRange()) {
        return true;
    }
    // The predicate computeContentHash() folds the range under: an expression on a knob that
    // does not key renders cannot change one.
    bool hasExpression = false;
    (void)getKnobsContentDigest(&hasExpression);

    return hasExpression;
}

void
Node::getHashDependents(std::vector<NodePtr>* dependents,
                        std::vector<NodePtr>* leaves) const
{
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    const bool isRotoPaint = effect->isRotoPaintNode();
    // The appended range doubles as the queue of outputs still to look at; entries it drops are
    // compacted away behind the read position.
    std::size_t write = dependents->size();
    appendOutputsThroughOneRedirection(dependents);
    std::vector<const Node*> passedThrough;
    for (std::size_t read = write; read < dependents->size(); ++read) {
        NodePtr output = (*dependents)[read];
        assert(output);
        // The paint tree's own nodes are added from the context below.
        if (isRotoPaint) {
            RotoDrawableItemPtr attachedStroke = output->getAttachedRotoItem();
            if (attachedStroke && (attachedStroke->getContext()->getNode().get() == this)) {
                continue;
            }
        }
        // Inputs read through a group, its GroupInput and GroupOutput nodes and a precomp, so no
        // hash folds these in and they can stay dirty while the nodes below them are recomputed.
        // A dirty mark walk stops at a dirty node, so the nodes past them are listed here too.
        // Each is stepped through one redirection at a time, so that a group the redirection
        // crosses, such as a pass-through one, is listed too: its hash folds in what it reads
        // through, but a full redirection jumps past it.
        const bool redirects = isSkippedByHashInputs(*output) || output->isPrecompOutputNode();
        if (redirects && (std::find(passedThrough.begin(), passedThrough.end(), output.get()) == passedThrough.end())) {
            passedThrough.push_back(output.get());
            output->appendOutputsThroughOneRedirection(dependents);
            if (const EffectInstancePtr outputEffect = output->_imp->effectForWorker()) {
                outputEffect->appendHashLeafDependents(leaves);
            }
        } else if (NodeGroup* builder = output->isEffectGroup()) {
            // getHashInputs() follows the GroupInput nodes of a group with a result of its own out
            // to what feeds the group, so the nodes they feed fold that in too.
            if (!builder->isPassThrough() && (std::find(passedThrough.begin(), passedThrough.end(), output.get()) == passedThrough.end())) {
                passedThrough.push_back(output.get());
                NodesList inputsOutputs;
                builder->getInputsOutputs(&inputsOutputs, false);
                dependents->insert(dependents->end(), inputsOutputs.begin(), inputsOutputs.end());
            }
        }
        (*dependents)[write++] = std::move(output);
    }
    dependents->resize(write);

    if (_imp->rotoContext) {
        NodesList paintTree;
        _imp->rotoContext->getRotoPaintTreeNodes(&paintTree);
        dependents->insert(dependents->end(), paintTree.begin(), paintTree.end());
    }
    // A group with a result of its own makes it from the nodes inside, which have no output
    // leading to it. A Viewer inside one only shows its nodes and is no part of that result.
    const NodeGroupPtr enclosing = std::dynamic_pointer_cast<NodeGroup>(getGroup());
    if (enclosing && !enclosing->isPassThrough() && !isEffectViewer()) {
        if (const NodePtr enclosingNode = enclosing->getNode()) {
            dependents->push_back(enclosingNode);
        }
    }
    effect->appendExtraHashDependents(dependents);
    appendOffGraphViewers(dependents);
    getHashLeafDependents(dependents, leaves);
}

void
Node::getHashLeafDependents(std::vector<NodePtr>* dependents,
                            std::vector<NodePtr>* leaves) const
{
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    effect->appendHashLeafDependents(leaves);

    std::list<std::pair<KnobIPtr, int>> readers;
    getMetadataReaders(&readers);
    for (std::list<std::pair<KnobIPtr, int>>::const_iterator it = readers.begin(); it != readers.end(); ++it) {
        EffectInstance* readerEffect = dynamic_cast<EffectInstance*>(it->first->getHolder());
        NodePtr readerNode = readerEffect ? readerEffect->getNode() : NodePtr();
        if (readerNode && (readerNode.get() != this)) {
            dependents->push_back(readerNode);
        }
    }
}

U32
Node::getInputSlotCount() const
{
    // Hashes are recomputed on render threads while the main thread may grow the inputs.
    QMutexLocker l(&_imp->inputsMutex);

    return (U32)_imp->inputs.size();
}

void
Node::getHashInputs(HashInputs* inputs) const
{
    inputs->isViewer = false;
    inputs->bySlot.clear();
    inputs->metadataSources.clear();
    inputs->extraSources.clear();
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    ViewerInstance* isViewer = dynamic_cast<ViewerInstance*>(effect.get());
    if (isViewer) {
        inputs->isViewer = true;
        int activeInput[2];
        isViewer->getActiveInputs(activeInput[0], activeInput[1]);
        for (int i = 0; i < 2; ++i) {
            inputs->bySlot.push_back(std::make_pair(activeInput[i], getInput(activeInput[i])));
        }
        appendMetadataSources(&inputs->metadataSources, NULL);

        return;
    }
    RotoDrawableItemPtr attachedStroke = _imp->paintStroke.lock();
    NodePtr attachedStrokeContextNode;
    if (attachedStroke) {
        attachedStrokeContextNode = attachedStroke->getContext()->getNode();
    }
    // Unconnected inputs are left out rather than marked: nodes such as Merge grow and keep empty
    // input slots, which must not make an otherwise identical graph hash differently. The RotoPaint
    // node is connected to the internal nodes of its paint tree; hashing it would make every stroke
    // node change with it.
    for (U32 i = 0, n = getInputSlotCount(); i < n; ++i) {
        NodePtr input = getInput(i);
        if (!input || (attachedStroke && (input == attachedStrokeContextNode))) {
            continue;
        }
        inputs->bySlot.push_back(std::make_pair((int)i, std::move(input)));
    }
    appendMetadataSources(&inputs->metadataSources, NULL);
    effect->appendExtraHashSources(&inputs->extraSources);
}

bool
Node::knobMetadataReadsFoldIntoHash(const KnobI& knob) const
{
    // A hash-exempt knob is refreshed through its metadata reader registration instead, and may
    // read a node downstream, which as a hash input would make the hash order cyclic.
    return knob.isRenderHashed() || dynamic_cast<const ViewerInstance*>(_imp->effectForWorker().get());
}

void
Node::appendMetadataSources(std::vector<NodePtr>* sources,
                            std::set<std::pair<const KnobI*, int>>* reached) const
{
    // A walk looking for a knob must pass through every expression, metadata reads or not.
    if (!reached && !KnobHelper::anyExpressionReadsMetadata()) {
        return;
    }
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return;
    }
    std::vector<NodePtr> read;
    // Read before the knobs, so that a change landing during the walk leaves the result stale.
    const U64 generation = KnobHelper::getHashedMetadataSourcesGeneration();
    bool cached = false;
    if (!reached) {
        QMutexLocker l(&_imp->hashedMetadataSourcesMutex);
        if (_imp->hashedMetadataSourcesGeneration == generation) {
            cached = true;
            for (std::size_t i = 0; i < _imp->hashedMetadataSources.size(); ++i) {
                NodePtr source = _imp->hashedMetadataSources[i].lock();
                if (source) {
                    read.push_back(std::move(source));
                }
            }
        }
    }
    if (!cached) {
        std::set<std::pair<const KnobI*, int>> visited;
        std::set<std::pair<const KnobI*, int>>* walked = reached ? reached : &visited;
        const KnobsVec knobs = effect->getKnobs_mt_safe();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            const KnobHelper* knob = dynamic_cast<const KnobHelper*>(it->get());
            if (!knob || !knobMetadataReadsFoldIntoHash(*knob)) {
                continue;
            }
            for (int i = 0; i < knob->getDimension(); ++i) {
                knob->appendHashedMetadataSources(i, &read, walked);
            }
        }
        // A walk sharing reached with other nodes skips the knobs they walked, so its result is
        // partial.
        if (!reached) {
            QMutexLocker l(&_imp->hashedMetadataSourcesMutex);
            _imp->hashedMetadataSourcesGeneration = generation;
            _imp->hashedMetadataSources.assign(read.begin(), read.end());
        }
    }
    for (std::vector<NodePtr>::iterator it = read.begin(); it != read.end(); ++it) {
        if ((it->get() != this) && (std::find(sources->begin(), sources->end(), *it) == sources->end())) {
            sources->push_back(std::move(*it));
        }
    }
}

bool
Node::hashDependsOn(const Node* node,
                    const KnobI* knob,
                    int dimension) const
{
    // A diamond-shaped graph has exponentially many paths but linearly many nodes.
    std::unordered_set<const Node*> visited;
    std::vector<const Node*> stack;
    std::set<std::pair<const KnobI*, int>> reachedKnobs;
    visited.insert(this);
    stack.push_back(this);
    while (!stack.empty()) {
        const Node* current = stack.back();
        stack.pop_back();
        std::vector<NodePtr> dependencies;
        {
            QMutexLocker l(&current->_imp->inputsMutex);
            for (std::size_t i = 0; i < current->_imp->inputs.size(); ++i) {
                NodePtr in = current->_imp->inputs[i].lock();
                if (in) {
                    dependencies.push_back(in);
                }
            }
        }
        current->appendMetadataSources(&dependencies, knob ? &reachedKnobs : NULL);
        if (knob && (reachedKnobs.find(std::make_pair(knob, dimension)) != reachedKnobs.end())) {
            return true;
        }
        for (std::size_t i = 0; i < dependencies.size(); ++i) {
            const Node* dependency = dependencies[i].get();
            if (dependency == node) {
                return true;
            }
            if (visited.insert(dependency).second) {
                stack.push_back(dependency);
            }
        }
    }

    return false;
}

namespace {
std::atomic<U64>&
hashEpoch()
{
    static std::atomic<U64> epoch(1);

    return epoch;
}

// Nodes marked since the last flush, whose dependents are still to be marked. A mark is queued
// rather than walked at once because knob setters mark while holding knob, curve or roto locks,
// under which the walk through outputs and paint trees must not run.
struct HashDirtyEntry {
    NodeWPtr node;
    const Node* address; //< compared, never dereferenced
    bool includeGroupContents; //< whether the nodes inside a group are marked too
};

struct HashDirtyQueue {
    std::mutex entriesMutex; //< a leaf: nothing is taken under it
    std::vector<HashDirtyEntry> entries;
    std::atomic<std::size_t> pending { 0 }; //< entries not yet fully walked
    std::mutex flushMutex; //< held through a flush, so that a reader waits for the marks it must see

    // Reused by every flush, under flushMutex, so that a walk allocates nothing per node.
    U64 pass = 0;
    std::vector<HashDirtyEntry> batch;
    std::vector<NodePtr> toExpand;
    std::vector<NodePtr> dependents;
};

// Deliberately leaked, like the audit: nodes can still be marked during static destruction.
HashDirtyQueue&
hashDirtyQueue()
{
    static HashDirtyQueue* queue = new HashDirtyQueue;

    return *queue;
}

thread_local bool flushingHashDirtyMarks = false;

// The hash mark trace tests install. Off, a mark only loads the flag.
std::atomic<bool> hashMarkTraceOn(false);

struct HashMarkTraceSlot {
    std::mutex mutex; //< held through a call, so that removing the trace waits for one in progress
    Node::HashMarkTrace trace;
};

// Deliberately leaked, like the queue.
HashMarkTraceSlot&
hashMarkTraceSlot()
{
    static HashMarkTraceSlot* slot = new HashMarkTraceSlot;

    return *slot;
}

void
traceHashMark(const Node* node,
              const char* reason,
              const KnobI* knob)
{
    if (!hashMarkTraceOn.load(std::memory_order_relaxed)) {
        return;
    }
    HashMarkTraceSlot& slot = hashMarkTraceSlot();
    std::lock_guard<std::mutex> l(slot.mutex);
    if (slot.trace) {
        slot.trace(node, reason, knob);
    }
}

// Kept apart from HashMarkObservers so that a mark nobody observes shares no cache line that marks
// write to.
std::atomic<bool> hashMarksObserved(false);

typedef std::shared_ptr<const std::function<void()>> HashMarkCallbackPtr;

struct HashMarkObservers {
    QObject relay; //< receives the posted deliveries; lives in the main thread
    std::atomic<bool> deliveryPosted { false };
    std::vector<HashMarkCallbackPtr> callbacks; //< main thread only
};

// Deliberately leaked, like the queue: a mark may still be posting while the last observer goes.
// First called by a registration, which puts the relay in the main thread.
HashMarkObservers&
hashMarkObservers()
{
    static HashMarkObservers* observers = new HashMarkObservers;

    return *observers;
}

void
deliverHashMarks()
{
    HashMarkObservers& observers = hashMarkObservers();

    // An exchange, not a store: it synchronizes with the marks that found the flag set and left
    // their delivery to this one, so the callbacks see them.
    observers.deliveryPosted.exchange(false);

    // A callback may add or remove observers, itself included.
    const std::vector<HashMarkCallbackPtr> callbacks = observers.callbacks;
    for (const HashMarkCallbackPtr& callback : callbacks) {
        if (std::find(observers.callbacks.begin(), observers.callbacks.end(), callback) != observers.callbacks.end()) {
            (*callback)();
        }
    }
}

// To be called once the mark is complete and with no lock of the hash queue held.
void
notifyHashMarkObservers()
{
    // Sequentially consistent, which on x86-64 is the same plain load as a relaxed one: a relaxed
    // load could be ordered before the mark, and a registration in between would miss it.
    if (!hashMarksObserved.load()) {
        return;
    }
    HashMarkObservers& observers = hashMarkObservers();
    if (observers.deliveryPosted.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(&observers.relay, []() { deliverHashMarks(); }, Qt::QueuedConnection);
}

class FlushingHashDirtyMarksFlag {
public:
    FlushingHashDirtyMarksFlag() { flushingHashDirtyMarks = true; }

    ~FlushingHashDirtyMarksFlag() { flushingHashDirtyMarks = false; }
};
} // anonymous namespace

// One project digest per project and hash epoch for a whole refresh: every node in it then hashes
// the same project state, and a file stamp the digest folds in is taken once. A refresh can cross
// into a precomp's project, hence one entry per project.
struct Node::HashWalk {
    struct Digest {
        ProjectPtr project;
        U64 epoch;
        U64 digest;
    };

    U64 projectDigest(const Node& node,
                      U64 epoch)
    {
        AppInstancePtr app = node.getApp();
        if (!app) {
            return 0;
        }
        ProjectPtr project = app->getProject();
        if (!project) {
            return 0;
        }
        for (std::size_t i = 0; i < digests.size(); ++i) {
            if (digests[i].project == project) {
                // A digest taken before the epoch moved may predate the change that moved it.
                if (digests[i].epoch != epoch) {
                    digests[i].epoch = epoch;
                    digests[i].digest = project->getContentDigest();
                }

                return digests[i].digest;
            }
        }
        Digest entry;
        entry.project = project;
        entry.epoch = epoch;
        entry.digest = project->getContentDigest();
        digests.push_back(entry);

        return entry.digest;
    }

    std::vector<Digest> digests;
};

void
Node::markHashDirty()
{
    markHashDirtyInternal(false, "markHashDirty", 0);
}

void
Node::markHashDirtyInternal(bool includeGroupContents,
                            const char* reason,
                            const KnobI* knob)
{
    // Raised before the generation moves: a walk that finds the node dirty must also see that its
    // mark is pending, or it would stop at the node and leave the dependents clean.
    const bool alreadyQueued = _imp->hashDirtyQueued.exchange(true);
    _imp->hashDirtyGeneration.fetch_add(1);
    invalidateRenderContextReads();
    traceHashMark(this, reason, knob);
    if (alreadyQueued && !includeGroupContents) {
        notifyHashMarkObservers();

        return;
    }
    NodePtr self = weak_from_this().lock();
    if (!self) {
        // Not owned yet, or being destroyed: in no graph, so there is nothing downstream to mark.
        _imp->hashDirtyQueued.store(false);

        return;
    }
    HashDirtyEntry entry;
    entry.node = self;
    entry.address = this;
    entry.includeGroupContents = includeGroupContents;
    {
        HashDirtyQueue& queue = hashDirtyQueue();
        std::lock_guard<std::mutex> l(queue.entriesMutex);
        queue.entries.push_back(entry);
        ++queue.pending;
    }
    // Only now: a delivery that ran before the entry is queued would find the dependents clean,
    // and nothing would tell the observers again.
    notifyHashMarkObservers();
}

void
Node::invalidateAllHashes(const char* reason,
                          const KnobI* knob)
{
    hashEpoch().fetch_add(1);
    invalidateRenderContextReads();
    traceHashMark(0, reason, knob);
    notifyHashMarkObservers();
}

void
Node::setHashMarkTraceForTesting(const HashMarkTrace& trace)
{
    HashMarkTraceSlot& slot = hashMarkTraceSlot();
    std::lock_guard<std::mutex> l(slot.mutex);

    slot.trace = trace;
    hashMarkTraceOn.store(bool(trace));
}

std::unique_ptr<Node::HashMarkObserver>
Node::observeHashMarks(const std::function<void()>& callback)
{
    if (!callback || !qApp || (QThread::currentThread() != qApp->thread())) {
        return std::unique_ptr<HashMarkObserver>();
    }

    return std::unique_ptr<HashMarkObserver>(new HashMarkObserver(std::make_shared<const std::function<void()>>(callback)));
}

Node::HashMarkObserver::HashMarkObserver(const CallbackPtr& callback)
    : _callback(callback)
{
    hashMarkObservers().callbacks.push_back(_callback);
    hashMarksObserved.store(true);
}

Node::HashMarkObserver::~HashMarkObserver()
{
    std::vector<HashMarkCallbackPtr>& callbacks = hashMarkObservers().callbacks;

    callbacks.erase(std::remove(callbacks.begin(), callbacks.end(), _callback), callbacks.end());
    hashMarksObserved.store(!callbacks.empty());
}

namespace {
std::atomic<bool> inputEditHookOn(false);

struct InputEditHookSlot {
    std::mutex mutex;
    Node::InputEditHook hook;
};

InputEditHookSlot&
inputEditHookSlot()
{
    static InputEditHookSlot* slot = new InputEditHookSlot;

    return *slot;
}
} // anonymous namespace

void
Node::setInputEditHookForTesting(const InputEditHook& hook)
{
    InputEditHookSlot& slot = inputEditHookSlot();
    std::lock_guard<std::mutex> l(slot.mutex);

    slot.hook = hook;
    inputEditHookOn.store(bool(hook));
}

std::unique_lock<QMutex>
Node::Implementation::lockRenderStarts(bool* rendering)
{
    std::unique_lock<QMutex> renderStarts(nodeIsDequeuingMutex);
    {
        QMutexLocker k(&nodeIsRenderingMutex);
        *rendering = nodeIsRendering > 0;
    }
    if (inputEditHookOn.load(std::memory_order_relaxed)) {
        InputEditHookSlot& slot = inputEditHookSlot();
        std::lock_guard<std::mutex> l(slot.mutex);
        if (slot.hook) {
            slot.hook(_publicInterface, *rendering);
        }
    }

    return renderStarts;
}

std::unique_lock<QMutex>
Node::Implementation::lockOutputEditStarts(bool* queued)
{
    std::unique_lock<QMutex> renderStarts(nodeIsDequeuingMutex);
    QMutexLocker k(&nodeIsRenderingMutex);

    *queued = nodeIsRendering > 0;

    return renderStarts;
}

void
Node::flushHashDirtyMarksBeforeRead(const Node* reader)
{
    HashDirtyQueue& queue = hashDirtyQueue();

    if ((queue.pending.load() == 0) || flushingHashDirtyMarks) {
        return;
    }
    {
        // A node's mark only reaches its dependents, and in an acyclic graph none of them is folded
        // into its own hash, so a read of the only node marked leaves the walk to the next read of
        // another one. This is what keeps an edit's own reads (the instance-changed action, the
        // metadata refresh) from walking everything downstream of it. Not while a batch is being
        // walked: its marks may be ones the reader must see.
        std::lock_guard<std::mutex> l(queue.entriesMutex);
        if (!queue.entries.empty() && (queue.pending.load() == queue.entries.size())) {
            bool onlyReader = true;
            for (std::size_t i = 0; i < queue.entries.size(); ++i) {
                if (queue.entries[i].address != reader) {
                    onlyReader = false;
                    break;
                }
            }
            if (onlyReader) {
                return;
            }
        }
    }
    flushHashDirtyMarks();
}

void
Node::flushHashDirtyMarks()
{
    HashDirtyQueue& queue = hashDirtyQueue();

    if ((queue.pending.load() == 0) || flushingHashDirtyMarks) {
        return;
    }
    std::lock_guard<std::mutex> flushLock(queue.flushMutex);
    FlushingHashDirtyMarksFlag flushing;
    std::vector<HashDirtyEntry>& batch = queue.batch;
    std::vector<NodePtr>& toExpand = queue.toExpand;
    std::vector<NodePtr>& dependents = queue.dependents;
    std::vector<NodePtr> stopped;
    std::vector<NodePtr> leaves;
    std::vector<NodePtr> leafDependents;
    for (;;) {
        batch.clear();
        {
            std::lock_guard<std::mutex> l(queue.entriesMutex);
            batch.swap(queue.entries);
        }
        if (batch.empty()) {
            break;
        }
        // Per batch: a node marked again after a walk went past it must be walked again.
        const U64 pass = ++queue.pass;
        auto visit = [pass](const NodePtr& node) {
            if (node->_imp->hashFlushVisit == pass) {
                return false;
            }
            node->_imp->hashFlushVisit = pass;

            return true;
        };
        // A feedback loop's LoopBegin folds its body's state in, not the body's hashes: a walk
        // stopping at a dirty body node must still reach it, as it may be clean. Only a LoopEnd in
        // Feedback mode or Cross Frame has its LoopBegins fold in its body or its knobs.
        const bool feedbackLoops = LoopEnd::anyFeedbackExists();
        std::optional<LoopEnd::FeedbackBeginsLookup> feedbackBegins;
        // Answers whether the walk goes past a node reached for the first time this pass.
        auto mark = [&visit, &stopped, feedbackLoops](const NodePtr& node) {
            if (!visit(node)) {
                return false;
            }
            const U64 previous = node->_imp->hashDirtyGeneration.fetch_add(1);
            traceHashMark(node.get(), "reached by a mark upstream", 0);
            const bool wasDirty = (previous != node->_imp->hashCleanGeneration.load()) || (hashEpoch().load() != node->_imp->hashCleanEpoch.load());
            // Whatever folds in a dirty node is dirty too, except below a node whose own mark is
            // still pending, so the walk stops at dirty nodes that are not pending.
            if (!wasDirty || node->_imp->hashDirtyQueued.load()) {
                return true;
            }
            if (feedbackLoops) {
                stopped.push_back(node);
            }

            return false;
        };
        auto reach = [&mark, &toExpand, pass](const NodePtr& node) {
            if (!node) {
                return;
            }
            const bool owed = (node->_imp->hashFlushDeferredVisit == pass);
            if (owed) {
                node->_imp->hashFlushDeferredVisit = 0;
            }
            if ((mark(node) || owed) && (node->_imp->hashFlushRootVisit != pass)) {
                toExpand.push_back(node);
            }
        };
        // A leaf's dependents are walked even when the leaf is already dirty: the dirty-stop rule
        // assumes whatever folds in a dirty node is dirty too, and nothing folds in a leaf's hash.
        auto reachLeaf = [&mark, &leaves, pass](const NodePtr& node) {
            if (!node || (node->_imp->hashFlushLeafVisit == pass)) {
                return;
            }
            node->_imp->hashFlushLeafVisit = pass;
            if (mark(node) && (node->_imp->hashFlushRootVisit != pass)) {
                node->_imp->hashFlushDeferredVisit = pass;
            }
            leaves.push_back(node);
        };
        for (std::size_t i = 0; i < batch.size(); ++i) {
            NodePtr root = batch[i].node.lock();
            if (!root) {
                continue;
            }
            root->_imp->hashDirtyQueued.store(false);
            // Walking from a root does not count as reaching it: a read of the only node marked
            // recomputes it with its mark still queued, so a root may be clean, and another root
            // of the batch it folds in must still mark it. A root reached already was walked from, unless
            // it was reached as a leaf only.
            const bool owed = (root->_imp->hashFlushDeferredVisit == pass);
            if (((root->_imp->hashFlushVisit != pass) || owed) && (root->_imp->hashFlushRootVisit != pass)) {
                root->_imp->hashFlushRootVisit = pass;
                root->_imp->hashFlushDeferredVisit = 0;
                toExpand.push_back(root);
            }
            if (batch[i].includeGroupContents) {
                const EffectInstancePtr rootEffect = root->_imp->effectForWorker();
                NodeGroup* isGroup = dynamic_cast<NodeGroup*>(rootEffect.get());
                if (isGroup) {
                    NodesList inner;
                    isGroup->getNodes_recursive(inner, false);
                    for (NodesList::const_iterator it = inner.begin(); it != inner.end(); ++it) {
                        reach(*it);
                    }
                }
            }
            while (!toExpand.empty() || !leaves.empty() || !stopped.empty()) {
                dependents.clear();
                leafDependents.clear();
                if (!toExpand.empty()) {
                    NodePtr node = std::move(toExpand.back());
                    toExpand.pop_back();
                    node->getHashDependents(&dependents, &leafDependents);
                } else if (!leaves.empty()) {
                    NodePtr node = std::move(leaves.back());
                    leaves.pop_back();
                    node->getHashLeafDependents(&dependents, &leafDependents);
                } else {
                    NodePtr node = std::move(stopped.back());
                    stopped.pop_back();
                    if (!feedbackBegins) {
                        feedbackBegins.emplace();
                    }
                    feedbackBegins->appendFeedbackBeginsOf(node, &dependents);
                    // A LoopEnd is not in its own body, but its LoopBegin folds its knobs in.
                    if (const EffectInstancePtr nodeEffect = node->_imp->effectForWorker()) {
                        nodeEffect->appendExtraHashDependents(&dependents);
                    }
                }
                for (std::size_t d = 0; d < dependents.size(); ++d) {
                    reach(dependents[d]);
                }
                for (std::size_t d = 0; d < leafDependents.size(); ++d) {
                    reachLeaf(leafDependents[d]);
                }
            }
        }
        const std::size_t walked = batch.size();
        // Nodes are not kept alive past the flush by the reused containers.
        batch.clear();
        dependents.clear();
        leafDependents.clear();
        queue.pending.fetch_sub(walked);
    }
} // Node::flushHashDirtyMarks

U64
Node::getHashMarkCount() const
{
    // A queued mark has not reached this node's generation yet.
    if (hashComputeDepth == 0) {
        flushHashDirtyMarksBeforeRead(this);
    }

    // Both only grow, so the sum stays put only while neither moves.
    return _imp->hashDirtyGeneration.load() + hashEpoch().load();
}

CleanHashSnapshot::CleanHashSnapshot(const NodePtr& node,
                                     const RenderContextPtr& context)
    : _node(node)
    , _contextKey(context ? context->hash() : 0)
    , _marks(node ? node->getHashMarkCount() : 0)
    , _bindings(node ? context : RenderContextPtr())
{
}

bool
CleanHashSnapshot::allowsStoreUnder(U64 hash) const
{
    if (!_node) {
        return false;
    }
    // The hash check comes first: a recompute it relies on may have read a value whose write
    // has not marked yet, and that write began before the in-flight check below.
    U64 current = 0;
    if (!_node->getHashValueIfUpToDate(&current) && (hashComputeDepth == 0) && (_node->getHashMarkCount() == _marks)) {
        // Marked before construction and recomputed by no one since, as when the state moved and
        // came back between a frame's setup and its render. With a mark raised since, the store
        // is refused whatever the hash, so an edit in progress costs no recompute.
        (void)_node->getHashValue();
    }
    if (!_node->getHashValueIfUpToDate(&current) || (mixRenderContextKey(current, _contextKey) != hash)) {
        return false;
    }
    if (!_bindings.identitiesCurrent()) {
        return false;
    }
    if (!KnobContentWrite::noneInFlight()) {
        return false;
    }

    return (_node->getHashMarkCount() == _marks) && _bindings.marksUnmoved();
}

bool
Node::isHashDirty() const
{
    return (_imp->hashDirtyGeneration.load() != _imp->hashCleanGeneration.load()) || (hashEpoch().load() != _imp->hashCleanEpoch.load());
}

bool
Node::recomputeHashIfDirty(bool requireCleanInputs,
                           HashWalk* walk)
{
    const EffectInstancePtr effect = _imp->effectForWorker();
    if (!effect) {
        return true;
    }
    bool changed = false;
    U64 contentHash = 0;
    {
        QMutexLocker k(&_imp->hashRecomputeMutex);
        // Both are read before anything the hashes cover, so an edit landing from here on leaves
        // the node dirty.
        const U64 generation = _imp->hashDirtyGeneration.load();
        const U64 epoch = hashEpoch().load();
        if ((generation == _imp->hashCleanGeneration.load()) && (epoch == _imp->hashCleanEpoch.load())) {
            return true;
        }
        // Gathered and checked after the generation is read: an input marked or reconnected after
        // this marks this node again, while one dirty now would be folded in with its stale hash.
        // The inputs checked are the ones hashed.
        HashInputs inputs;
        getHashInputs(&inputs);
        bool inputsClean = true;
        for (std::size_t i = 0; inputsClean && (i < inputs.bySlot.size()); ++i) {
            const NodePtr& input = inputs.bySlot[i].second;
            inputsClean = !input || !input->isHashDirty();
        }
        for (std::size_t i = 0; inputsClean && (i < inputs.metadataSources.size()); ++i) {
            inputsClean = !inputs.metadataSources[i]->isHashDirty();
        }
        for (std::size_t i = 0; inputsClean && (i < inputs.extraSources.size()); ++i) {
            inputsClean = !inputs.extraSources[i]->isHashDirty();
        }
        if (!inputsClean && requireCleanInputs) {
            return false;
        }
        {
            HashComputeScope computing;
            changed = computeHashInternal(walk->projectDigest(*this, epoch), inputs, &contentHash);
        }
        // Folded over a dirty input, the hash may stand for a state the graph has left, so the
        // node stays dirty: a mark flush stops at a dirty node that is not queued, on the promise
        // that everything folding it in is dirty too, and a clean node here would keep that stale
        // hash, and its mark count, through the edits that flush skips.
        if (inputsClean) {
            _imp->hashCleanEpoch.store(epoch);
            _imp->hashCleanGeneration.store(generation);
        }
    }

    // Run outside the recompute lock, since they take the effect's and knobs' locks. The cache entries
    // made under the node's other keys are left to the caches' LRU: a content key names one state only, so they stay valid for a return to it.
    if (changed) {
        effect->onNodeHashChanged(contentHash);
    }

    return true;
} // Node::recomputeHashIfDirty

void
Node::refreshDirtyHashes()
{
    // Another attempt is only needed when a concurrent mark lands mid-refresh. The last one
    // accepts dirty inputs, so that a read under contention or in a cycle still gets a hash, but
    // leaves the nodes that folded one in dirty.
    const int attempts = 4;
    NodePtr self = weak_from_this().lock();

    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (!isHashDirty()) {
            return;
        }
        const bool lastAttempt = (attempt + 1 == attempts);
        HashWalk walk;
        if (!self) {
            recomputeHashIfDirty(false, &walk);

            return;
        }

        // Depth-first post-order over the dirty inputs, so every node comes after the inputs it
        // folds in. Clean inputs are not entered: marking a node marks everything that folds it
        // in, so nothing above a clean node is dirty.
        std::vector<NodePtr> order;
        std::unordered_map<const Node*, char> state; // 1: entered, 2: ordered
        std::vector<std::pair<NodePtr, bool>> stack(1, std::make_pair(self, false));
        HashInputs inputs;
        while (!stack.empty()) {
            NodePtr node = stack.back().first;
            if (stack.back().second) {
                stack.pop_back();
                state[node.get()] = 2;
                order.push_back(node);
                continue;
            }
            char& nodeState = state[node.get()];
            if (nodeState != 0) {
                // Reached again through another path, or through a cycle.
                stack.pop_back();
                continue;
            }
            nodeState = 1;
            stack.back().second = true;
            node->getHashInputs(&inputs);
            for (std::size_t i = 0; i < inputs.bySlot.size(); ++i) {
                const NodePtr& input = inputs.bySlot[i].second;
                if (input && input->isHashDirty() && (state.find(input.get()) == state.end())) {
                    stack.push_back(std::make_pair(input, false));
                }
            }
            for (std::size_t i = 0; i < inputs.metadataSources.size(); ++i) {
                const NodePtr& source = inputs.metadataSources[i];
                if (source->isHashDirty() && (state.find(source.get()) == state.end())) {
                    stack.push_back(std::make_pair(source, false));
                }
            }
            for (std::size_t i = 0; i < inputs.extraSources.size(); ++i) {
                const NodePtr& source = inputs.extraSources[i];
                if (source->isHashDirty() && (state.find(source.get()) == state.end())) {
                    stack.push_back(std::make_pair(source, false));
                }
            }
        }

        bool complete = true;
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (!order[i]->recomputeHashIfDirty(!lastAttempt, &walk)) {
                complete = false;
                break;
            }
        }
        if (complete) {
            return;
        }
    }
} // Node::refreshDirtyHashes

bool
Node::refreshHashNow()
{
    const U64 before = getStoredContentHash();

    markHashDirty();

    return getHashValue() != before;
}

void
Node::onKnobContentChanged(const KnobI* knob)
{
    // isNodeDisabled() of the nodes inside a group reads the group's disabled and lifetime knobs.
    bool groupState = false;
    if (knob && dynamic_cast<NodeGroup*>(_imp->effect.get())) {
        groupState = (knob == _imp->disableNodeKnob.lock().get()) || (knob == _imp->lifeTimeKnob.lock().get()) || (knob == _imp->enableLifeTimeKnob.lock().get());
    }
    markHashDirtyInternal(groupState, "knob content changed", knob);

    // Building a node sets every knob, and a knob that does not evaluate changes no image, so neither is an edit.
    if (knob && isNodeCreated() && knob->getEvaluateOnChange()) {
        const std::uint64_t now = CacheRetention::nowNs();
        if (_imp->retentionSignals->noteEdited(now)) {
            const int inputCount = getInputSlotCount();
            for (int i = 0; i < inputCount; ++i) {
                const NodePtr input = getInput(i);
                if (input) {
                    input->getRetentionSignals()->noteInputOfEdited(now);
                }
            }
        }
    }
}

bool
Node::mayHaveKnobExpressions() const
{
    QMutexLocker l(&_imp->knobsDigestMutex);

    return !_imp->knobsDigestValid || _imp->knobsDigestHasExpression;
}

void
Node::addMetadataReader(const KnobIPtr& knob,
                        int dimension)
{
    if (!knob) {
        return;
    }
    QMutexLocker l(&_imp->metadataReadersMutex);
    std::list<std::pair<KnobIWPtr, int>>& readers = _imp->metadataReaders;
    for (std::list<std::pair<KnobIWPtr, int>>::iterator it = readers.begin(); it != readers.end();) {
        KnobIPtr reader = it->first.lock();
        if (!reader) {
            it = readers.erase(it);
            continue;
        }
        if ((reader == knob) && (it->second == dimension)) {
            return;
        }
        ++it;
    }
    readers.push_back(std::make_pair(KnobIWPtr(knob), dimension));
}

void
Node::removeMetadataReader(const KnobI* knob,
                           int dimension)
{
    QMutexLocker l(&_imp->metadataReadersMutex);
    std::list<std::pair<KnobIWPtr, int>>& readers = _imp->metadataReaders;

    for (std::list<std::pair<KnobIWPtr, int>>::iterator it = readers.begin(); it != readers.end();) {
        KnobIPtr reader = it->first.lock();
        if (!reader || ((reader.get() == knob) && (it->second == dimension))) {
            it = readers.erase(it);
        } else {
            ++it;
        }
    }
}

void
Node::getMetadataReaders(std::list<std::pair<KnobIPtr, int>>* readers) const
{
    QMutexLocker l(&_imp->metadataReadersMutex);

    for (std::list<std::pair<KnobIWPtr, int>>::const_iterator it = _imp->metadataReaders.begin(); it != _imp->metadataReaders.end(); ++it) {
        KnobIPtr reader = it->first.lock();
        if (reader) {
            readers->push_back(std::make_pair(reader, it->second));
        }
    }
}

void
Node::onMetadataMayHaveChanged()
{
    refreshMetadataReaders(false);
}

void
Node::onMetadataChangedUnderSameHash()
{
    // The nodes downstream derive their metadata from this one's under hashes that do not move
    // either, so their caches and the expressions reading them are as stale as this node's.
    std::unordered_set<const Node*> visited;
    std::vector<NodePtr> toVisit;
    visited.insert(this);
    appendOutputsWithGroupRedirection(&toVisit);
    while (!toVisit.empty()) {
        NodePtr output = std::move(toVisit.back());
        toVisit.pop_back();
        if (!output || !visited.insert(output.get()).second) {
            continue;
        }
        EffectInstancePtr effect = output->getEffectInstance();
        if (effect) {
            effect->dropCachedOutputMetadata();
            effect->dropCachedMetadata();
            // RoD, identity and the other action results are keyed by the unmoved hash too.
            effect->clearActionsCache();
        }
        output->_imp->metadataRevision.fetch_add(1);
        output->refreshMetadataReaders(true);
        output->appendOutputsWithGroupRedirection(&toVisit);
    }
    if (_imp->effect) {
        _imp->effect->dropCachedMetadata();
        _imp->effect->clearActionsCache();
    }
    _imp->metadataRevision.fetch_add(1);
    refreshMetadataReaders(true);
}

U64
Node::getMetadataRevision() const
{
    return _imp->metadataRevision.load();
}

void
Node::refreshMetadataReaders(bool sameHash)
{
    std::list<std::pair<KnobIPtr, int>> readers;
    getMetadataReaders(&readers);
    // This node's render-hashed knobs reading its metadata are not registered as readers: a hash
    // change already drops their results. A change under the same hash is not one.
    if (sameHash && _imp->effect && KnobHelper::anyExpressionReadsMetadata()) {
        const KnobsVec knobs = _imp->effect->getKnobs_mt_safe();
        for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (!*it || !(*it)->isRenderHashed()) {
                continue;
            }
            for (int i = 0; i < (*it)->getDimension(); ++i) {
                std::list<NodePtr> sources;
                (*it)->getMetadataDependencies(i, &sources);
                if (std::find_if(sources.begin(), sources.end(), [this](const NodePtr& source) { return source.get() == this; }) != sources.end()) {
                    (*it)->clearExpressionsResults(i);
                    (*it)->invalidateContentHash();
                }
            }
        }
    }
    if (readers.empty()) {
        return;
    }
    // Done here rather than on the main thread: a render reading the expression before the queued
    // refresh runs must not be served the old result, nor reuse renders keyed on the old hash.
    for (std::list<std::pair<KnobIPtr, int>>::const_iterator it = readers.begin(); it != readers.end(); ++it) {
        it->first->clearExpressionsResults(it->second);
        // A knob's content hash leaves out its own node's hash, but not the metadata revision.
        if (sameHash || (it->first->getHolder() != _imp->effect.get())) {
            it->first->invalidateContentHash();
        }
    }

    // Evaluating a knob change runs actions and requests renders, which a hash recompute on a
    // render thread must not do.
    if (!qApp || _imp->metadataReadersRefreshRequested.exchange(true)) {
        return;
    }
    NodeWPtr weakSelf = weak_from_this();
    QMetaObject::invokeMethod(qApp, [weakSelf]() {
        NodePtr node = weakSelf.lock();
        if (!node) {
            return;
        }
        node->_imp->metadataReadersRefreshRequested.store(false);
        std::list<std::pair<KnobIPtr, int>> readers;
        node->getMetadataReaders(&readers);
        for (std::list<std::pair<KnobIPtr, int>>::const_iterator it = readers.begin(); it != readers.end(); ++it) {
            it->first->evaluateValueChange(it->second, it->first->getCurrentTime(), ViewSpec::all(), eValueChangedReasonSlaveRefresh);
        } }, Qt::QueuedConnection);
}

void
Node::removeAllImagesFromCache(bool blocking)
{
    AppInstancePtr app = getApp();

    if (!app) {
        return;
    }
    ProjectPtr proj = app->getProject();

    if ( proj->isProjectClosing() || proj->isLoadingProject() ) {
        return;
    }
    appPTR->removeAllCacheEntriesForHolder(this, blocking);
}

void
Node::computeHash()
{
    markHashDirty();
}

namespace {
// One node whose data-kind resolution is in progress on this thread. A resolution recurses into
// other nodes' getEffectiveOutputDataKind(), which can come back to a node already being resolved:
// a node's own policy may consult a neighbour, and that neighbour's resolution reaches back. The
// stack detects that without threading an extra parameter through every recursive call.
struct DataKindResolutionFrame {
    const Node* node;
    bool reachedThroughCycle;

    explicit DataKindResolutionFrame(const Node* node_)
        : node(node_)
        , reachedThroughCycle(false)
    {
    }
};
}

static thread_local std::vector<DataKindResolutionFrame> dataKindResolutionStack;
static thread_local U64 dataKindResolutionTruncations = 0;

// Truncating a resolution loop yields an answer that depends on which node the query started from,
// so nothing currently being resolved may be memoized: caching one of those would freeze one entry
// point's answer into the graph and make every later read depend on the order nodes were queried.
static void
markDataKindResolutionCycle()
{
    ++dataKindResolutionTruncations;
    for (std::vector<DataKindResolutionFrame>::iterator it = dataKindResolutionStack.begin(); it != dataKindResolutionStack.end(); ++it) {
        it->reachedThroughCycle = true;
    }
}

// A node owning its resolution policy decides for itself which of its inputs its output kind
// follows. Everything else -- every OFX plugin, every built-in pass-through -- passes through.
static bool
nodePropagatesDataKindThroughInput(const NodePtr& node,
                                   int inputNb)
{
    if (!node) {
        return false;
    }
    NativeEffectBase* isNative = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());

    return !isNative || isNative->inputParticipatesInDataKindPropagation(inputNb);
}

// The conversions the engine is willing to insert without a node in the graph to show for it. A
// fixed table rather than a registry on purpose: adding a row widens what the type system permits
// everywhere at once, which is a design decision taken here, not a capability a node -- or a
// plugin -- can grant itself by answering a virtual. Raw has no row: demosaicing and camera colour
// are user-visible nodes with their own parameters, never a silent conversion.
static bool
isRegisteredAdapter(DataKindEnum from,
                    DataKindEnum to)
{
    return (from == eDataKindDeep) && (to == eDataKindImage);
}

// Raw, scene and geometry reach an image input only at the Viewer, which feeds nothing downstream:
// it shows raw values as they are for display (RawDisplay) and hands a scene or geometry to its 3D
// view instead of rendering it as an image. They are kept out of the table above so that no other
// image input, whatever its virtual answers, can take raw without a RawToImage, or a scene or
// geometry at all. A network node joins network inputs only, but for the Viewer, which shows a
// shader node through a hidden ShaderView; which network nodes it takes is checked by
// isInputDataKindUnacceptable(), which knows the upstream node.
static bool
isViewerOnlyAdapter(const EffectInstancePtr& effect,
                    DataKindEnum from,
                    DataKindEnum to)
{
    return ((from == eDataKindRaw) || (from == eDataKindScene) || (from == eDataKindGeometry) || (from == eDataKindNetwork)) && (to == eDataKindImage) && dynamic_cast<const ViewerInstance*>(effect.get());
}

static bool
inputAcceptsViaAdapter(const EffectInstancePtr& effect,
                       int inputNb,
                       DataKindEnum from,
                       DataKindEnum required)
{
    return (isRegisteredAdapter(from, required) || isViewerOnlyAdapter(effect, from, required)) && effect->inputAcceptsDataKindViaAdapter(inputNb, from);
}

bool
Node::inputAcceptsKindViaAdapter(int inputNb,
                                 DataKindEnum kind) const
{
    return inputAcceptsViaAdapter(_imp->effect, inputNb, kind, _imp->effect->getInputDataKind(inputNb));
}

// The connector inside group standing for its input inputNb, when it hands on what feeds that
// input; null when there is none, or when it delivers a kind of its own whatever feeds it, such as
// a kernel graph's input turning geometry into kernel values, so the group's declared input kind
// is all that input requires.
static NodePtr
passThroughGroupInput(const NodeGroup* group,
                      int inputNb)
{
    NodePtr groupInput = group ? group->getGroupInputNode(inputNb) : NodePtr();

    if (groupInput && (groupInput->getEffectInstance()->getOutputDataKind() != eDataKindPolymorphic)) {
        return NodePtr();
    }

    return groupInput;
}

// The node whose consumers receive what node delivers. A GroupOutput has none inside its group:
// what reaches it leaves through the group node, so the group node's consumers are the ones.
static NodePtr
dataKindDeliveringNode(const Node* node)
{
    if (dynamic_cast<GroupOutput*>(node->getEffectInstance().get())) {
        NodeGroup* group = dynamic_cast<NodeGroup*>(node->getGroup().get());
        NodePtr groupNode = group ? group->getNode() : NodePtr();
        if (groupNode) {
            return groupNode;
        }
    }

    return std::const_pointer_cast<Node>(node->shared_from_this());
}

DataKindEnum
Node::getEffectiveOutputDataKind(bool* isAmbiguous) const
{
    if (isAmbiguous) {
        *isAmbiguous = false;
    }

    DataKindEnum declared = _imp->effect->getOutputDataKind();

    if (declared != eDataKindPolymorphic) {
        return declared;
    }

    const U64 epoch = dataKindCacheEpoch.load();
    {
        QMutexLocker l(&_imp->effectiveDataKindMutex);
        if (_imp->effectiveDataKindCacheSet && (_imp->effectiveDataKindCacheEpoch == epoch)) {
            if (isAmbiguous) {
                *isAmbiguous = _imp->effectiveDataKindCacheAmbiguous;
            }

            return _imp->effectiveDataKindCache;
        }
    }

    for (std::vector<DataKindResolutionFrame>::const_iterator it = dataKindResolutionStack.begin(); it != dataKindResolutionStack.end(); ++it) {
        if (it->node == this) {
            markDataKindResolutionCycle();

            return eDataKindPolymorphic;
        }
    }
    dataKindResolutionStack.push_back(DataKindResolutionFrame(this));
    bool ambiguous = false;
    DataKindEnum resolved;
    NativeEffectBase* isNative = dynamic_cast<NativeEffectBase*>(_imp->effect.get());
    if (isNative) {
        resolved = isNative->resolveOutputDataKind(&ambiguous);
    } else {
        resolved = resolveStructuralOutputDataKind(&ambiguous);
    }
    const bool reachedThroughCycle = dataKindResolutionStack.back().reachedThroughCycle;
    dataKindResolutionStack.pop_back();

    if (!reachedThroughCycle) {
        QMutexLocker l(&_imp->effectiveDataKindMutex);
        _imp->effectiveDataKindCache = resolved;
        _imp->effectiveDataKindCacheAmbiguous = ambiguous;
        _imp->effectiveDataKindCacheSet = true;
        _imp->effectiveDataKindCacheEpoch = epoch;
    }

    if (isAmbiguous) {
        *isAmbiguous = ambiguous;
    }

    return resolved;
} // getEffectiveOutputDataKind

void
Node::DataKindConstraint::merge(const Node::DataKindConstraint& other)
{
    if (ambiguous) {
        return;
    }
    if (other.ambiguous) {
        ambiguous = true;
        kind = eDataKindPolymorphic;

        return;
    }
    if (other.kind == eDataKindPolymorphic) {
        return;
    }
    if (kind == eDataKindPolymorphic) {
        kind = other.kind;

        return;
    }
    if (kind != other.kind) {
        ambiguous = true;
        kind = eDataKindPolymorphic;
    }
} // Node::DataKindConstraint::merge

Node::DataKindConstraint
Node::effectiveDataKindConstraintOf(const NodePtr& node)
{
    DataKindConstraint constraint;

    if (node) {
        bool ambiguous = false;
        constraint.kind = node->getEffectiveOutputDataKind(&ambiguous);
        constraint.ambiguous = ambiguous;
    }

    return constraint;
}

DataKindEnum
Node::resolveStructuralOutputDataKind(bool* isAmbiguous) const
{
    DataKindConstraint constraint = resolveDataKindConstraint(-1, DataKindConstraint());

    if (isAmbiguous) {
        *isAmbiguous = constraint.ambiguous;
    }

    return constraint.kind;
}

Node::DataKindConstraint
Node::resolveDataKindConstraint(int overrideInputNb,
                                const DataKindConstraint& overrideConstraint) const
{
    DataKindConstraint constraint;

    collectUpstreamDataKindConstraint(overrideInputNb, overrideConstraint, &constraint);
    collectDownstreamDataKindRequirement(&constraint);

    return constraint;
}

void
Node::collectUpstreamDataKindConstraint(int overrideInputNb,
                                        const DataKindConstraint& overrideConstraint,
                                        DataKindConstraint* constraint) const
{
    // A group renders nothing itself: what leaves it is what reaches its GroupOutput, so its own
    // inputs only count through what they feed inside.
    NodeGroup* isGroup = isEffectGroup();
    if (isGroup) {
        NodePtr outputNode = isGroup->getOutputNode(false);
        if (outputNode) {
            constraint->merge(effectiveDataKindConstraintOf(outputNode->getRealInput(0)));
        }

        return;
    }

    int nInputs = getNInputs();

    for (int i = 0; i < nInputs; ++i) {
        // An input declaring a concrete kind says what may connect to it; it never decides what a
        // polymorphic output carries, or a mask declared eDataKindImage would type the whole node.
        if (_imp->effect->getInputDataKind(i) != eDataKindPolymorphic) {
            continue;
        }
        if (i == overrideInputNb) {
            constraint->merge(overrideConstraint);
            continue;
        }
        constraint->merge(effectiveDataKindConstraintOf(getRealInput(i)));
    }

    // A GroupInput has no real inputs of its own: what feeds it is whatever is connected to the
    // corresponding input of the enclosing Group node, one graph up.
    if (actsAsGroupInput(_imp->effect.get())) {
        NodeGroup* group = dynamic_cast<NodeGroup*>(getGroup().get());
        if (group) {
            NodePtr thisShared = std::const_pointer_cast<Node>(shared_from_this());
            NodePtr realInput = group->getRealInputForInput(false, thisShared);
            if (realInput && (realInput.get() != this)) {
                constraint->merge(effectiveDataKindConstraintOf(realInput));
            }
        }
    }
} // collectUpstreamDataKindConstraint

void
Node::collectDownstreamDataKindRequirement(DataKindConstraint* constraint) const
{
    // Same discipline as the upstream re-entrancy guard: walking consumers can come back through a
    // node already on the walk, and a thread-local stack ends that without threading a visited set
    // through every recursive call.
    static thread_local std::vector<const Node*> requirementStack;
    if (std::find(requirementStack.begin(), requirementStack.end(), this) != requirementStack.end()) {
        markDataKindResolutionCycle();

        return;
    }

    // The walk folds the consumers' requirements into the constraint it starts from, and the
    // adapter test reads that running constraint, so the result is a function of the starting
    // constraint alone unless a loop truncated the walk somewhere below.
    const DataKindConstraint from = *constraint;
    const U64 epoch = dataKindCacheEpoch.load();
    {
        QMutexLocker l(&_imp->effectiveDataKindMutex);
        if (_imp->downstreamDataKindRequirementsEpoch != epoch) {
            _imp->downstreamDataKindRequirements.clear();
            _imp->downstreamDataKindRequirementsEpoch = epoch;
        }
        for (const Implementation::DownstreamDataKindRequirement& memo : _imp->downstreamDataKindRequirements) {
            if ((memo.fromKind == from.kind) && (memo.fromAmbiguous == from.ambiguous)) {
                constraint->kind = memo.kind;
                constraint->ambiguous = memo.ambiguous;

                return;
            }
        }
    }
    const U64 truncationsBefore = dataKindResolutionTruncations;

    requirementStack.push_back(this);

    NodePtr deliveringNode = dataKindDeliveringNode(this);
    NodesWList outputs;
    deliveringNode->getOutputs_mt_safe(outputs);

    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr consumer = it->lock();
        if (!consumer) {
            continue;
        }
        int slot = consumer->getInputIndex(deliveringNode.get());
        if (slot < 0) {
            continue;
        }
        // A group's input requires whatever the consumers of its GroupInput inside require.
        NodeGroup* consumerGroup = consumer->isEffectGroup();
        if (consumerGroup) {
            const NodePtr groupInput = consumerGroup->getGroupInputNode(slot);
            if (!groupInput) {
                continue;
            }
            if (passThroughGroupInput(consumerGroup, slot)) {
                groupInput->collectDownstreamDataKindRequirement(constraint);
                continue;
            }
        }
        DataKindEnum required = consumer->getEffectInstance()->getInputDataKind(slot);
        if (required != eDataKindPolymorphic) {
            // A consumer reached by an adapter requires nothing of this node: the conversion is
            // what satisfies it, so merging its declared kind in would make every pass-through
            // between a deep source and such a consumer hold two kinds at once and go ambiguous.
            if (!constraint->ambiguous && inputAcceptsViaAdapter(consumer->getEffectInstance(), slot, constraint->kind, required)) {
                continue;
            }
            constraint->merge(DataKindConstraint(required));
            continue;
        }
        // A consumer that accepts anything requires nothing of its own, but what it must in turn
        // deliver still reaches back through it: that is what resolves a whole chain of
        // pass-throughs feeding one concrete consumer. Its other inputs are deliberately not
        // consulted -- they are its business, not this node's.
        if (consumer->getEffectInstance()->getOutputDataKind() != eDataKindPolymorphic) {
            continue;
        }
        // Unless the consumer's own policy does not carry this input through to its output, in
        // which case what the consumer must deliver says nothing about what reaches that input.
        if (!nodePropagatesDataKindThroughInput(consumer, slot)) {
            continue;
        }
        consumer->collectDownstreamDataKindRequirement(constraint);
    }

    requirementStack.pop_back();

    if (dataKindResolutionTruncations == truncationsBefore) {
        QMutexLocker l(&_imp->effectiveDataKindMutex);
        if (_imp->downstreamDataKindRequirementsEpoch == epoch) {
            _imp->downstreamDataKindRequirements.push_back({ from.kind, from.ambiguous, constraint->kind, constraint->ambiguous });
        }
    }
} // collectDownstreamDataKindRequirement

bool
Node::findDataKindConflictDownstream(const DataKindConstraint& constraint,
                                     NodePtr* conflictingNode) const
{
    NodePtr deliveringNode = dataKindDeliveringNode(this);
    NodesWList outputs;

    deliveringNode->getOutputs_mt_safe(outputs);

    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr consumer = it->lock();
        if (!consumer) {
            continue;
        }
        int slot = consumer->getInputIndex(deliveringNode.get());
        if (slot < 0) {
            continue;
        }
        NodeGroup* consumerGroup = consumer->isEffectGroup();
        if (consumerGroup && (!consumerGroup->getGroupInputNode(slot) || passThroughGroupInput(consumerGroup, slot))) {
            if (consumer->findDataKindConflictInsideGroup(slot, constraint, conflictingNode)) {
                return true;
            }
            continue;
        }
        DataKindEnum required = consumer->getEffectInstance()->getInputDataKind(slot);
        if (required != eDataKindPolymorphic) {
            if (!constraint.ambiguous && inputAcceptsViaAdapter(consumer->getEffectInstance(), slot, constraint.kind, required)) {
                continue;
            }
            if (constraint.ambiguous || ((constraint.kind != eDataKindPolymorphic) && (required != constraint.kind))) {
                if (conflictingNode) {
                    *conflictingNode = consumer;
                }

                return true;
            }
            continue;
        }
        if (!constraint.ambiguous && (constraint.kind != eDataKindPolymorphic) && consumer->getEffectInstance()->canRefuseInputKinds() && consumer->getEffectInstance()->inputRefusesDataKind(slot, constraint.kind, 0)) {
            if (conflictingNode) {
                *conflictingNode = consumer;
            }

            return true;
        }
        if (consumer->getEffectInstance()->getOutputDataKind() != eDataKindPolymorphic) {
            continue;
        }
        if (!nodePropagatesDataKindThroughInput(consumer, slot)) {
            continue;
        }

        DataKindConstraint consumerSimulated = consumer->resolveDataKindConstraint(slot, constraint);
        if ((consumerSimulated.ambiguous || (consumerSimulated.kind != eDataKindPolymorphic)) && consumer->findDataKindConflictDownstream(consumerSimulated, conflictingNode)) {
            return true;
        }
    }

    return false;
} // findDataKindConflictDownstream

bool
Node::findDataKindConflictInsideGroup(int inputNb,
                                      const DataKindConstraint& constraint,
                                      NodePtr* conflictingNode) const
{
    NodePtr groupInput = passThroughGroupInput(isEffectGroup(), inputNb);

    if (!groupInput) {
        return false;
    }

    // The GroupInput has no inputs to override: constraint stands for what the group's input
    // would carry, and what the GroupInput's consumers require is merged in as it would be for
    // any other pass-through.
    DataKindConstraint simulated = constraint;
    groupInput->collectDownstreamDataKindRequirement(&simulated);

    return (simulated.ambiguous || (simulated.kind != eDataKindPolymorphic)) && groupInput->findDataKindConflictDownstream(simulated, conflictingNode);
}

bool
Node::upstreamCanCarryKind(const NodePtr& input,
                           DataKindEnum kind,
                           std::string* reason) const
{
    const EffectInstancePtr inputEffect = input->getEffectInstance();
    if (!inputEffect->canRefuseInputKinds() || (inputEffect->getOutputDataKind() != eDataKindPolymorphic)) {
        return true;
    }
    for (int i = 0; i < inputEffect->getNInputs(); ++i) {
        if ((inputEffect->getInputDataKind(i) == eDataKindPolymorphic) && inputEffect->inputRefusesDataKind(i, kind, reason)) {
            return false;
        }
    }

    return true;
}

bool
Node::isInputDataKindUnacceptable(const NodePtr& input,
                                  int inputNumber,
                                  std::string* reason) const
{
    DataKindEnum requiredKind = _imp->effect->getInputDataKind(inputNumber);

    if (requiredKind == eDataKindPolymorphic) {
        if (!_imp->effect->canRefuseInputKinds()) {
            return false;
        }
        const DataKindConstraint upstream = effectiveDataKindConstraintOf(input);

        return !upstream.ambiguous && (upstream.kind != eDataKindPolymorphic) && _imp->effect->inputRefusesDataKind(inputNumber, upstream.kind, reason);
    }

    DataKindConstraint upstream = effectiveDataKindConstraintOf(input);

    if (upstream.ambiguous) {
        return true;
    }
    if (upstream.kind == eDataKindPolymorphic) {
        // An input with nothing yet to give it a kind would take on the kind required here, so
        // it must be able to carry it.
        return !upstreamCanCarryKind(input, requiredKind, reason);
    }
    if (requiredKind == upstream.kind) {
        return false;
    }
    if ((upstream.kind == eDataKindNetwork) && dynamic_cast<const ViewerInstance*>(_imp->effect.get()) && !ViewerInstance::getViewedShaderNode(input)) {
        return true;
    }

    return !inputAcceptsViaAdapter(_imp->effect, inputNumber, upstream.kind, requiredKind);
} // isInputDataKindUnacceptable

Node::CanConnectInputReturnValue
Node::checkDataKindCompatibility(const NodePtr& input,
                                 int inputNumber,
                                 NodePtr* conflictingNode) const
{
    if (isInputDataKindUnacceptable(input, inputNumber)) {
        if (conflictingNode) {
            *conflictingNode = input;
        }

        return eCanConnectInput_incompatibleDataKind;
    }

    if (isEffectGroup()) {
        if (findDataKindConflictInsideGroup(inputNumber, effectiveDataKindConstraintOf(input), conflictingNode)) {
            return eCanConnectInput_incompatibleDataKind;
        }

        return eCanConnectInput_ok;
    }

    if (_imp->effect->getOutputDataKind() == eDataKindPolymorphic) {
        DataKindConstraint simulated = resolveDataKindConstraint(inputNumber, effectiveDataKindConstraintOf(input));
        if ((simulated.ambiguous || (simulated.kind != eDataKindPolymorphic)) && findDataKindConflictDownstream(simulated, conflictingNode)) {
            return eCanConnectInput_incompatibleDataKind;
        }
    }

    return eCanConnectInput_ok;
} // Node::checkDataKindCompatibility

void
Node::invalidateEffectiveOutputDataKindCache()
{
    if ((inputEditBatchDepth > 0) && (QThread::currentThread() == qApp->thread())) {
        NodePtr thisShared = weak_from_this().lock();
        if (thisShared) {
            // A walk visits everything connected to this node, so one per call would make a batch
            // removing or restoring many connected nodes cost the square of their number.
            dataKindCacheEpoch.fetch_add(1);
            inputEditBatchDataKindInvalidated.push_back(thisShared);

            return;
        }
    }
    invalidateEffectiveOutputDataKindCaches(std::vector<Node*>(1, this));
}

U64
Node::getDataKindInvalidationVisitCount()
{
    return dataKindInvalidationVisits.load();
}

void
Node::invalidateEffectiveOutputDataKindCaches(const std::vector<Node*>& starts)
{
    if (starts.empty()) {
        return;
    }
    // Resolution is bidirectional, so a memoized kind may depend on a node on either side of a
    // start; the walk therefore goes both ways, and the visited set is what keeps it finite.
    //
    // It stops at a node declaring a concrete output kind, which it still visits: that node's kind
    // is a constant, an upstream constraint reads it without looking past it, and a downstream
    // requirement does not reach back through it, so nothing beyond it can have changed. Only its
    // diagnostic, which reads the kinds of its inputs, needs refreshing. A start is always walked
    // past, since its own edges are what changed.
    std::set<Node*> visited;
    std::vector<Node*> pending;
    std::vector<Node*> component;

    for (Node* start : starts) {
        if (start && visited.insert(start).second) {
            pending.push_back(start);
        }
    }
    const std::set<Node*> startSet(visited);

    while (!pending.empty()) {
        Node* node = pending.back();
        pending.pop_back();
        component.push_back(node);
        dataKindInvalidationVisits.fetch_add(1);

        {
            QMutexLocker l(&node->_imp->effectiveDataKindMutex);
            node->_imp->effectiveDataKindCacheSet = false;
            node->_imp->downstreamDataKindRequirements.clear();
        }

        const EffectInstance* effect = node->_imp->effect.get();
        if (effect && (effect->getOutputDataKind() != eDataKindPolymorphic) && !startSet.count(node)) {
            continue;
        }

        // Group nodes and their GroupInput and GroupOutput nodes each resolve a kind of their own,
        // and the redirected outputs step over them, so the direct outputs are walked and the
        // boundary is crossed explicitly. Only past a precomp's output node does the redirection
        // reach consumers that nothing else here does.
        NodesList neighbours;
        NodesWList directOutputs;
        node->getOutputs_mt_safe(directOutputs);
        for (NodesWList::const_iterator it = directOutputs.begin(); it != directOutputs.end(); ++it) {
            neighbours.push_back(it->lock());
        }
        NodeGroup* isGroup = node->isEffectGroup();
        if (isGroup) {
            neighbours.push_back(isGroup->getOutputNode(false));
            std::vector<NodePtr> groupInputs;
            isGroup->getInputs(&groupInputs, false);
            neighbours.insert(neighbours.end(), groupInputs.begin(), groupInputs.end());
        }
        PrecompNodePtr precomp = node->isPartOfPrecomp();
        if (precomp && (precomp->getOutputNode().get() == node)) {
            node->getOutputsWithGroupRedirection(neighbours);
        }
        if (actsAsGroupInput(effect) || dynamic_cast<const GroupOutput*>(effect)) {
            NodeGroup* enclosing = dynamic_cast<NodeGroup*>(node->getGroup().get());
            if (enclosing) {
                neighbours.push_back(enclosing->getNode());
            }
        }

        for (NodesList::const_iterator it = neighbours.begin(); it != neighbours.end(); ++it) {
            if (*it && visited.insert(it->get()).second) {
                pending.push_back(it->get());
            }
        }

        int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            NodePtr input = node->getRealInput(i);
            if (input && visited.insert(input.get()).second) {
                pending.push_back(input.get());
            }
        }
    }

    AppInstancePtr app = starts.front()->getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    // Mid-restore, half the connections are missing and the answer is meaningless; the whole graph
    // is checked once at the end of the load by Project::reportDataKindConflicts().
    const bool refreshDiagnostic = !project || !project->isLoadingProject();

    // Nothing is read back until every cached kind in the component has been dropped, or a node
    // recomputed early would memoize an answer derived from a neighbour's stale one.
    for (std::vector<Node*>::const_iterator it = component.begin(); it != component.end(); ++it) {
        Node* node = *it;
        if (refreshDiagnostic) {
            node->refreshDataKindConflictMessage();
        }
        Q_EMIT node->dataKindChanged();
    }
} // invalidateEffectiveOutputDataKindCaches

void
Node::refreshDataKindConflictMessage()
{
    QStringList unhandled;
    const int nInputs = getNInputs();

    for (int i = 0; i < nInputs; ++i) {
        NodePtr inputNode = getRealInput(i);
        std::string reason;
        if (!inputNode || !isInputDataKindUnacceptable(inputNode, i, &reason)) {
            continue;
        }
        if (!reason.empty()) {
            unhandled.push_back(QString::fromUtf8(reason.c_str()));
            continue;
        }
        unhandled.push_back(tr("Input \"%1\" is connected to %2, which carries a kind of data this node cannot handle.")
                                .arg(QString::fromUtf8(getInputLabel(i).c_str()))
                                .arg(QString::fromUtf8(inputNode->getScriptName_mt_safe().c_str())));
    }

    const QString message = unhandled.join(QString::fromUtf8("\n"));
    QString previous;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        previous = _imp->dataKindConflictMessage;
        _imp->dataKindConflictMessage = message;
    }

    if (!message.isEmpty()) {
        setPersistentMessage(eMessageTypeError, message.toStdString());

        return;
    }
    if (previous.isEmpty()) {
        return;
    }

    // A persistent message is a single slot with no record of who posted it, so anything else that
    // reported on this node since has overwritten ours and clearing would delete that instead.
    // Only the exact text this node last posted here is ours to take back.
    QString current;
    int type;
    getPersistentMessage(&current, &type, false);
    if (current == previous) {
        clearPersistentMessage(false);
    }
} // refreshDataKindConflictMessage

bool
Node::setContextCountWarning(const QString& message,
                             U64 renderSequence)
{
    bool log;
    bool post;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        const bool posted = !_imp->contextCountWarningMessage.isEmpty();
        // Outside a render there is no render to log it once for: it is logged when first posted.
        log = (renderSequence == 0) ? !posted : (renderSequence != _imp->contextCountWarningSequence);
        post = (_imp->persistentMessage != message);
        _imp->contextCountWarningMessage = message;
        if (log) {
            _imp->contextCountWarningSequence = renderSequence;
        }
    }
    if (post) {
        setPersistentMessage(eMessageTypeWarning, message.toStdString());
    }

    return log;
}

void
Node::clearContextCountWarning()
{
    QString previous;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        if (_imp->contextCountWarningMessage.isEmpty()) {
            return;
        }
        previous = _imp->contextCountWarningMessage;
        _imp->contextCountWarningMessage.clear();
        _imp->contextCountWarningSequence = 0;
    }

    // As refreshDataKindConflictMessage(): only the exact text posted here is ours to take back.
    QString current;
    int type;
    getPersistentMessage(&current, &type, false);
    if (current == previous) {
        clearPersistentMessage(false);
    }
}

void
Node::fromSerialization(const Serialization::NodeSerialization& serialization,
                        bool updateKnobGui)
{
    ///Only called from the main thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->knobsInitialized);

    Q_UNUSED(updateKnobGui);
    const bool wasRestoringKnobs = _imp->restoringKnobs;
    _imp->restoringKnobs = true;

    // Looked up by name, as a node can have thousands of knobs (an RFVSwitch with 1024 rows).
    std::unordered_map<std::string, std::vector<const Serialization::KnobSerialization*>> savedByName;
    for (const Serialization::KnobSerialization& saved : serialization.knobs) {
        savedByName[NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(saved.name)].push_back(&saved);
    }
    // Loading a knob may add or delete knobs (a node whose knobs follow a choice), so this walks
    // copies of the list, skips knobs deleted meanwhile, and goes again over the knobs added.
    std::set<KnobIPtr> loaded;
    // Addresses of the knobs in the list as of liveGeneration; only compared, never dereferenced.
    std::unordered_set<const KnobI*> live;
    bool liveValid = false;
    U64 liveGeneration = 0;
    for (;;) {
        const std::vector<KnobIPtr> nodeKnobs = getKnobs();
        bool loadedAny = false;
        for (const KnobIPtr& knob : nodeKnobs) {
            if (loaded.count(knob)) {
                continue;
            }
            // The value-change generation would move on every knob loaded and force a rebuild each time.
            const U64 generation = _imp->effect->getKnobListGeneration();
            if (!liveValid || generation != liveGeneration) {
                live.clear();
                for (const KnobIPtr& k : getKnobs()) {
                    live.insert(k.get());
                }
                liveGeneration = generation;
                liveValid = true;
            }
            if (!live.count(knob.get())) {
                continue;
            }
            loaded.insert(knob);
            loadedAny = true;
            const auto found = savedByName.find(knob->getName());
            if (found == savedByName.end()) {
                continue;
            }
            for (const Serialization::KnobSerialization* saved : found->second) {
                // A knob might change its type between versions: fromSerialization() then loads nothing.
                if (!knob->fromSerialization(*saved)) {
                    continue;
                }
                if (knob->getName() == kOfxImageEffectFileParamName) {
                    computeFrameRangeForReader(knob.get());
                }
                break;
            }
        }
        if (!loadedAny) {
            break;
        }
    }

    ///now restore the roto context if the node has a roto context
    if (serialization.hasRotoContext && _imp->curveContext) {
        _imp->curveContext->fromSerialization(serialization.rotoContext);
    }

    if (serialization.hasTrackerContext && _imp->trackContext) {
        _imp->trackContext->fromSerialization(serialization.trackerContext);
    }

    restoreUserKnobs(serialization);

    if (OfxEffectInstance* isOfxEffect = dynamic_cast<OfxEffectInstance*>(_imp->effect.get())) {
        isOfxEffect->syncMultiplaneTwinsAfterLoad();
        refreshHostDrivenOverlayParams();
    }

    // The serialized age is not read: the node cache key is a content hash, so a saved age carries
    // no information and the hash must be recomputed from the freshly restored knobs and inputs.
    computeHash();

    _imp->restoringKnobs = wasRestoringKnobs;
    if (!wasRestoringKnobs) {
        yieldRestoredTemplateFlag();
    }
    _imp->effect->onKnobsLoaded();
}

void
Node::yieldRestoredTemplateFlag()
{
    // A pasted, duplicated or preset-loaded copy of a flagged node brings the flag along; it yields
    // to the group's flagged node rather than taking the flag outside any undoable step.
    if (!isTemplateDisplayEnabled()) {
        return;
    }
    const ProjectPtr project = getApp() ? getApp()->getProject() : ProjectPtr();
    const NodeCollectionPtr group = getGroup();
    if (!project || project->isLoadingProject() || !group) {
        return;
    }
    for (const NodePtr& other : group->getTemplateNodes()) {
        if (other.get() != this) {
            setTemplateDisplayValue(false);

            return;
        }
    }
}

bool
Node::isRestoringKnobs() const
{
    return _imp->restoringKnobs;
}

void
Node::restoreSublabel()
{
    //Check if natron custom tags are present and insert them if needed
    /// If the node has a sublabel, restore it in the label
    KnobStringPtr labelKnob = _imp->nodeLabelKnob.lock();

    if (labelKnob) {
        QString labeltext = QString::fromUtf8( labelKnob->getValue().c_str() );
        int foundNatronCustomTag = labeltext.indexOf( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START) );
        if (foundNatronCustomTag == -1) {
            QString sublabel = QString::fromUtf8(getSublabel().c_str());
            if (!sublabel.isEmpty()) {
                int fontEndTagFound = labeltext.lastIndexOf(QString::fromUtf8(kFontEndTag));
                if (fontEndTagFound == -1) {
                    labeltext.append(QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START));
                    labeltext.append(QLatin1Char('(') + sublabel + QLatin1Char(')'));
                    labeltext.append(QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END));
                } else {
                    QString toAppend(QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START));
                    toAppend += QLatin1Char('(');
                    toAppend += sublabel;
                    toAppend += QLatin1Char(')');
                    toAppend += QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END);
                    labeltext.insert(fontEndTagFound, toAppend);
                }
                labelKnob->setValue(labeltext.toStdString());
            }
        }
    }
}

std::string
Node::getSublabel() const
{
    KnobIPtr sublabelKnob = getKnobByName(kNatronOfxParamStringSublabelName);
    if (sublabelKnob) {
        KnobString* isString = dynamic_cast<KnobString*>(sublabelKnob.get());

        return isString ? isString->getValue(0) : std::string();
    }

    return _imp->effect ? _imp->effect->getSublabel() : std::string();
}

void
Node::refreshSublabel()
{
    if (QThread::currentThread() != qApp->thread()) {
        QMetaObject::invokeMethod(this, [this]() { refreshSublabel(); }, Qt::QueuedConnection);

        return;
    }
    if (!_imp->effect) {
        return;
    }
    showSublabel(QString::fromUtf8(_imp->effect->getSublabel().c_str()));
}

void
Node::showSublabel(const QString& sublabel)
{
    QString data = sublabel;
    if (!data.isEmpty()) {
        data.prepend(QLatin1Char('('));
        data.append(QLatin1Char(')'));
    }
    replaceCustomDataInlabel(data);
}

void
Node::setPagesOrder(const std::list<std::string>& pages)
{
    setKnobPagesOrder(*_imp->effect, pages);
}

std::list<std::string>
Node::getPagesOrder() const
{
    return getKnobPagesOrder(*_imp->effect);
}

bool
Node::isRenderingPreview() const
{
    QMutexLocker l(&_imp->computingPreviewMutex);

    return _imp->computingPreview;
}


void
Node::Implementation::abortPreview_non_blocking()
{
    bool computing;
    {
        QMutexLocker locker(&computingPreviewMutex);
        computing = computingPreview;
    }

    if (computing) {
        QMutexLocker l(&mustQuitPreviewMutex);
        ++mustQuitPreview;
    }
}

void
Node::Implementation::abortPreview_blocking(bool allowPreviewRenders)
{
    bool computing;
    {
        QMutexLocker locker(&computingPreviewMutex);
        computing = computingPreview;
        previewThreadQuit = !allowPreviewRenders;
    }

    if (computing) {
        QMutexLocker l(&mustQuitPreviewMutex);
        assert(!mustQuitPreview);
        ++mustQuitPreview;
        while (mustQuitPreview) {
            mustQuitPreviewCond.wait(l.mutex());
        }
    }
}

bool
Node::Implementation::checkForExitPreview()
{
    {
        QMutexLocker locker(&mustQuitPreviewMutex);
        if (mustQuitPreview || previewThreadQuit) {
            mustQuitPreview = 0;
            mustQuitPreviewCond.wakeOne();

            return true;
        }

        return false;
    }
}

namespace {
VectorFollowControls*
vectorFollowOf(EffectInstance* effect)
{
    RotoCurvePanelHook* hook = effect ? effect->getCurvePanelHook() : nullptr;

    return hook ? hook->getVectorFollowControls() : nullptr;
}
} // anonymous namespace

bool
Node::areAllProcessingThreadsQuit() const
{
    {
        QMutexLocker locker(&_imp->mustQuitPreviewMutex);
        if (!_imp->previewThreadQuit) {
            return false;
        }
    }

    //If this effect has a RenderEngine, make sure it is finished
    const RenderEnginePtr engine = _imp->renderEngine();
    if (engine && engine->hasThreadsAlive()) {
        return false;
    }

    TrackerContextPtr trackerContext = getTrackerContext();
    if (trackerContext) {
        if ( !trackerContext->hasTrackerThreadQuit() ) {
            return false;
        }
    }

    if (isRotoPaintingNode()) {
        RotoPaint* rotoPaint = dynamic_cast<RotoPaint*>(_imp->effect.get());
        if (rotoPaint && rotoPaint->isObjectSelectEncoding()) {
            return false;
        }
    }
    const VectorFollowControls* follow = vectorFollowOf(_imp->effect.get());
    if (follow && follow->isFollowing()) {
        return false;
    }

    if (OverlayMapFetch::hasAppFetches(_imp->effect->getApp().get())) {
        return false;
    }

    return true;
}

void
Node::quitAnyProcessing_non_blocking()
{
    if (_imp->effect) {
        _imp->effect->quitBackgroundWork(false);
        OverlayMapFetch::abortFetches(_imp->effect.get(), false);
    }

    //If this effect has a RenderEngine, make sure it is finished
    const RenderEnginePtr engine = _imp->renderEngine();
    if (engine) {
        engine->quitEngine(true);
    }

    //Returns when the preview is done computign
    _imp->abortPreview_non_blocking();

    TrackerContextPtr trackerContext = getTrackerContext();
    if (trackerContext) {
        trackerContext->quitTrackerThread_non_blocking();
    }

    if (VectorFollowControls* follow = vectorFollowOf(_imp->effect.get())) {
        follow->abortFollow(false);
    }

    if ( isRotoPaintingNode() ) {
        if (RotoPaint* rotoPaint = dynamic_cast<RotoPaint*>(_imp->effect.get())) {
            rotoPaint->abortObjectSelectEncoding(false);
        }
        NodesList rotopaintNodes;
        if (RotoContextPtr roto = getRotoContext()) {
            roto->getRotoPaintTreeNodes(&rotopaintNodes);
        }
        for (NodesList::iterator it = rotopaintNodes.begin(); it != rotopaintNodes.end(); ++it) {
            (*it)->quitAnyProcessing_non_blocking();
        }
    }
}

void
Node::quitAnyProcessing_blocking(bool allowThreadsToRestart)
{
    QMutexLocker teardownLocker(&_imp->effectTeardownMutex);

    if (_imp->effect) {
        _imp->effect->quitBackgroundWork(true);
        OverlayMapFetch::abortFetches(_imp->effect.get(), true);
        // A fetch renders everything upstream of its input, so it reaches this node without being
        // owned by it or reading it directly; none may still run on the graph while a node leaves it.
        OverlayMapFetch::abortAppFetches(_imp->effect->getApp().get(), true, _imp->effect.get());
    }

    {
        QMutexLocker k(&_imp->nodeIsDequeuingMutex);
        if (_imp->nodeIsDequeuing) {
            _imp->nodeIsDequeuing = false;

            //Attempt to wake-up  sleeping threads of the thread pool
            _imp->nodeIsDequeuingCond.wakeAll();
        }
    }


    //If this effect has a RenderEngine, make sure it is finished
    const RenderEnginePtr engine = _imp->renderEngine();
    if (engine) {
        engine->quitEngine(allowThreadsToRestart);
        engine->waitForEngineToQuit_enforce_blocking();
    }

    //Returns when the preview is done computign
    _imp->abortPreview_blocking(allowThreadsToRestart);

    TrackerContextPtr trackerContext = getTrackerContext();
    if (trackerContext) {
        trackerContext->quitTrackerThread_blocking(allowThreadsToRestart);
    }

    if (VectorFollowControls* follow = vectorFollowOf(_imp->effect.get())) {
        follow->abortFollow(true);
    }

    if ( isRotoPaintingNode() ) {
        if (RotoPaint* rotoPaint = dynamic_cast<RotoPaint*>(_imp->effect.get())) {
            rotoPaint->abortObjectSelectEncoding(true);
        }
        NodesList rotopaintNodes;
        if (RotoContextPtr roto = getRotoContext()) {
            roto->getRotoPaintTreeNodes(&rotopaintNodes);
        }
        for (NodesList::iterator it = rotopaintNodes.begin(); it != rotopaintNodes.end(); ++it) {
            (*it)->quitAnyProcessing_blocking(allowThreadsToRestart);
        }
    }
}

void
Node::abortAnyProcessing_non_blocking()
{
    const RenderEnginePtr engine = _imp->renderEngine();
    if (engine) {
        engine->abortRenderingNoRestart();
    }

    TrackerContextPtr trackerContext = getTrackerContext();
    if (trackerContext) {
        trackerContext->abortTracking();
    }

    if (VectorFollowControls* follow = vectorFollowOf(_imp->effect.get())) {
        follow->abortFollow(false);
    }

    _imp->abortPreview_non_blocking();
    OverlayMapFetch::abortFetches(_imp->effect.get(), false);
}

namespace {

// Lets a timeline move revalidate only the nodes owning a channel-selector error instead of
// every node of the project.
QMutex channelSelectorOwnersMutex;
std::map<const Node*, NodeWPtr> channelSelectorOwners;

// Lets an edit refresh the shown nodes it leaves dirty without walking below it to find them.
QMutex panelVisibilityRegistryMutex;
std::map<const Node*, NodeWPtr> nodesWithVisibleSettingsPanel;
std::map<const Node*, NodeWPtr> nodesWithDerivedPanelVisibility;

} // namespace

Node::~Node()
{
    destroyNode(true, false);
    releaseStashedPythonObject();
    releaseOwnCacheID();

    {
        QMutexLocker k(&panelVisibilityRegistryMutex);
        nodesWithVisibleSettingsPanel.erase(this);
        nodesWithDerivedPanelVisibility.erase(this);
    }
    QMutexLocker k(&channelSelectorOwnersMutex);
    channelSelectorOwners.erase(this);
}



AppInstancePtr
Node::getApp() const
{
    return _imp->app.lock();
}

bool
Node::isActivated() const
{
    QMutexLocker l(&_imp->activatedMutex);

    return _imp->activated;
}

bool
Node::isBeingDestroyed() const
{
    QMutexLocker l(&_imp->isBeingDestroyedMutex);

    return _imp->isBeingDestroyed;
}

std::string
Node::makeCacheInfo() const
{
    std::size_t ram, disk;

    appPTR->getMemoryStatsForCacheEntryHolder(this, &ram, &disk);
    QString ramSizeStr = printAsRAM( (U64)ram );
    QString diskSizeStr = printAsRAM( (U64)disk );
    std::stringstream ss;
    ss << "<b><font color=\"green\">Cache occupancy:</font></b> RAM: <font color=#c8c8c8>" << ramSizeStr.toStdString() << "</font> / Disk: <font color=#c8c8c8>" << diskSizeStr.toStdString() << "</font>";

    return ss.str();
}

std::string
Node::makeInfoForInput(int inputNumber) const
{
    if ( (inputNumber < -1) || ( inputNumber >= getNInputs() ) ) {
        return "";
    }
    EffectInstancePtr input;
    if (inputNumber != -1) {
        input = _imp->effect->getInput(inputNumber);
        /*if (input) {
            input = input->getNearestNonIdentity( getApp()->getTimeLine()->currentFrame() );
        }*/
    } else {
        input = _imp->effect;
    }

    if (!input) {
        return "";
    }


    double time = getApp()->getTimeLine()->currentFrame();
    std::stringstream ss;
    { // input name
        QString inputName;
        if (inputNumber != -1) {
            inputName = QString::fromUtf8( getInputLabel(inputNumber).c_str() );
        } else {
            inputName = tr("Output");
        }
        ss << "<b><font color=\"orange\">" << tr("%1:").arg(inputName).toStdString() << "</font></b><br />";
    }
    { // image format
        ss << "<b>" << tr("Layers:").toStdString() << "</b> <font color=#c8c8c8>";
        std::list<ImageLayerDesc> availableLayers;
        input->getAvailableLayers(time, ViewIdx(0), -1, &availableLayers); // get the layers in the input's output (thus the -1)!
        std::list<ImageLayerDesc>::iterator next = availableLayers.begin();
        if ( next != availableLayers.end() ) {
            ++next;
        }
        for (std::list<ImageLayerDesc>::iterator it = availableLayers.begin(); it != availableLayers.end(); ++it) {

            ss << " " << it->getUserFacingLabel();
            if ( next != availableLayers.end() ) {
                ss << ", ";
                ++next;
            }
        }
        ss << "</font><br />";
    }
    {
        ImageBitDepthEnum depth = _imp->effect->getMetadata(time, ViewIdx(0))->getBitDepth(inputNumber);
        QString depthStr = tr("unknown");
        switch (depth) {
            case eImageBitDepthByte:
                depthStr = tr("8u");
                break;
            case eImageBitDepthShort:
                depthStr = tr("16u");
                break;
            case eImageBitDepthFloat:
                depthStr = tr("32fp");
                break;
            case eImageBitDepthHalf:
                depthStr = tr("16fp");
            case eImageBitDepthNone:
                break;
        }
        ss << "<b>" << tr("BitDepth:").toStdString() << "</b> <font color=#c8c8c8>" << depthStr.toStdString() << "</font><br />";
    }
    const NodeMetadataConstPtr inputMetadata = input->getMetadata(time, ViewIdx(0));
    {
        RectI format = inputMetadata->getOutputFormat();
        if ( !format.isNull() ) {
            ss << "<b>" << tr("Format (pixels):").toStdString() << "</b> <font color=#c8c8c8>";
            ss << tr("left = %1 bottom = %2 right = %3 top = %4").arg(format.x1).arg(format.y1).arg(format.x2).arg(format.y2).toStdString() << "</font><br />";
        }
    }
    { // par
        double par = inputMetadata->getPixelAspectRatio(-1);
        ss << "<b>" << tr("Pixel aspect ratio:").toStdString() << "</b> <font color=#c8c8c8>" << par << "</font><br />";
    }
    {
        const QString edgeMode = (inputMetadata->getEdgeMode() == EdgeMode::Black) ? tr("Black") : tr("Stretch");
        ss << "<b>" << tr("Edge Mode:").toStdString() << "</b> <font color=#c8c8c8>" << edgeMode.toStdString() << "</font><br />";
    }
    { // fps
        double fps = inputMetadata->getOutputFrameRate();
        ss << "<b>" << tr("Frame rate:").toStdString() << "</b> <font color=#c8c8c8>" << tr("%1fps").arg(fps).toStdString() << "</font><br />";
    }
    {
        double first = 1., last = 1.;
        input->getFrameRange_public(input->getRenderHash(), &first, &last);
        ss << "<b>" << tr("Frame range:").toStdString() << "</b> <font color=#c8c8c8>" << first << " - " << last << "</font><br />";
    }
    {
        RectD rod;
        bool isProjectFormat;
        StatusEnum stat = input->getRegionOfDefinition_public(input->getRenderHash(),
                                                              time,
                                                              RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat);
        if (stat != eStatusFailed) {
            ss << "<b>" << tr("Region of Definition (at t=%1):").arg(time).toStdString() << "</b> <font color=#c8c8c8>";
            ss << tr("left = %1 bottom = %2 right = %3 top = %4").arg(rod.x1).arg(rod.y1).arg(rod.x2).arg(rod.y2).toStdString() << "</font><br />";
        }
    }

    return ss.str();
} // Node::makeInfoForInput

void
Node::findPluginFormatKnobs()
{
    findPluginFormatKnobs(getKnobs(), true);
}

void
Node::findRightClickMenuKnob(const KnobsVec& knobs)
{
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i]->getName() == kNatronOfxParamRightClickMenu) {
            KnobIPtr rightClickKnob = knobs[i];
            KnobChoice* isChoice = dynamic_cast<KnobChoice*>( rightClickKnob.get() );
            if (isChoice) {
                QObject::connect( isChoice, SIGNAL(populated()), this, SIGNAL(rightClickMenuKnobPopulated()) );
            }
            break;
        }
    }
}

void
Node::findPluginFormatKnobs(const KnobsVec & knobs,
                            bool loadingSerialization)
{
    ///Try to find a format param and hijack it to handle it ourselves with the project's formats
    KnobIPtr formatKnob;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i]->getName() == kNatronParamFormatChoice) {
            formatKnob = knobs[i];
            break;
        }
    }
    if (formatKnob) {
        KnobIPtr formatSize;
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            if (knobs[i]->getName() == kNatronParamFormatSize) {
                formatSize = knobs[i];
                break;
            }
        }
        KnobIPtr formatPar;
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            if (knobs[i]->getName() == kNatronParamFormatPar) {
                formatPar = knobs[i];
                break;
            }
        }
        if (formatSize && formatPar) {
            _imp->pluginFormatKnobs.formatChoice = std::dynamic_pointer_cast<KnobChoice>(formatKnob);
            formatSize->setEvaluateOnChange(false);
            formatPar->setEvaluateOnChange(false);
            formatSize->setSecret(true);
            formatSize->setSecretByDefault(true);
            formatPar->setSecret(true);
            formatPar->setSecretByDefault(true);
            _imp->pluginFormatKnobs.size = std::dynamic_pointer_cast<KnobInt>(formatSize);
            _imp->pluginFormatKnobs.par = std::dynamic_pointer_cast<KnobDouble>(formatPar);

            std::vector<ChoiceOption> formats;
            int defValue;
            getApp()->getProject()->getProjectFormatEntries(&formats, &defValue);
            refreshFormatParamChoice(formats, defValue, loadingSerialization);
        }
    }
}

void
Node::createNodePage(const KnobPagePtr& settingsPage)
{
    KnobBoolPtr hideInputs = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Hide Inputs"), 1, false);

    hideInputs->setName("hideInputs");
    hideInputs->setHashExempt(true);
    const NetworkPorts* network = networkPortsOf(_imp->effect.get());
    hideInputs->setDefaultValue(network && network->hidesInputsByDefault());
    hideInputs->setAnimationEnabled(false);
    hideInputs->setAddNewLine(false);
    hideInputs->setIsPersistent(true);
    hideInputs->setEvaluateOnChange(false);
    hideInputs->setHintToolTip( tr("When checked, the input arrows of the node in the nodegraph will be hidden") );
    _imp->hideInputs = hideInputs;
    settingsPage->addKnob(hideInputs);

    KnobBoolPtr fCaching = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Force Caching"), 1, false);
    fCaching->setName("forceCaching");
    fCaching->setHashExempt(true);
    fCaching->setDefaultValue(false);
    fCaching->setAnimationEnabled(false);
    fCaching->setAddNewLine(false);
    fCaching->setIsPersistent(true);
    fCaching->setEvaluateOnChange(false);
    fCaching->setHintToolTip( tr("When checked, the output of this node will always be kept in the RAM cache for fast access of already computed "
                                 "images.") );
    _imp->forceCaching = fCaching;
    settingsPage->addKnob(fCaching);

    if (!isEffectViewer() && !dynamic_cast<Backdrop*>(_imp->effect.get())) {
        const DataKindEnum outputKind = _imp->effect->getOutputDataKind();
        if (isEffectGroup() || (outputKind == eDataKindImage) || (outputKind == eDataKindRaw)) {
            KnobChoicePtr execution = AppManager::createKnob<KnobChoice>(_imp->effect.get(), tr("Execution"), 1, false);
            execution->setName("execution");
            std::vector<ChoiceOption> executionOptions;
            executionOptions.push_back(ChoiceOption("auto", "Auto", ""));
            executionOptions.push_back(ChoiceOption("cpu", "CPU", ""));
            executionOptions.push_back(ChoiceOption("gpu", "GPU", ""));
            execution->populateChoices(executionOptions);
            execution->setDefaultValue(eExecutionAuto);
            execution->setHashExempt(true);
            execution->setAnimationEnabled(false);
            execution->setIsPersistent(true);
            execution->setEvaluateOnChange(false);
            execution->setHintToolTip(tr("Where this node renders. Auto lets placement decide from the node's cost and its neighbours. "
                                         "CPU keeps it on the CPU. GPU sends it to the GPU even when its region is small; when it "
                                         "cannot run there it renders on the CPU and the node graph shows why. Inside a Group, "
                                         "Auto takes the Group's setting."));
            _imp->executionKnob = execution;
            settingsPage->addKnob(execution);
        }
    }

    KnobBoolPtr previewEnabled = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Enable Preview"), 1, false);
    assert(previewEnabled);
    previewEnabled->setDefaultValue( makePreviewByDefault() );
    previewEnabled->setName(kEnablePreviewKnobName);
    previewEnabled->setHashExempt(true);
    previewEnabled->setAnimationEnabled(false);
    previewEnabled->setAddNewLine(false);
    previewEnabled->setIsPersistent(true);
    previewEnabled->setEvaluateOnChange(false);
    previewEnabled->setHintToolTip( tr("Whether to show a preview on the node box in the node-graph.") );
    settingsPage->addKnob(previewEnabled);
    _imp->previewEnabledKnob = previewEnabled;

    if (_imp->effect->getOutputDataKind() == eDataKindGeometry) {
        KnobBoolPtr templateDisplay = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Template Display"), 1, false);
        assert(templateDisplay);
        templateDisplay->setDefaultValue(false);
        templateDisplay->setName(kTemplateDisplayKnobName);
        templateDisplay->setHashExempt(true);
        templateDisplay->setAnimationEnabled(false);
        templateDisplay->setIsPersistent(true);
        templateDisplay->setEvaluateOnChange(false);
        templateDisplay->setSecret(true);
        templateDisplay->setHintToolTip(tr("Draws this node's geometry as a wireframe behind the geometry being viewed. "
                                           "Only one node per group is the template: turning it on here turns it off on the others."));
        settingsPage->addKnob(templateDisplay);
        _imp->templateDisplayKnob = templateDisplay;
    }

    KnobBoolPtr disableNodeKnob = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Disable Node"), 1, false);
    assert(disableNodeKnob);
    disableNodeKnob->setIsMetadataSlave(true);
    disableNodeKnob->setName(kDisableNodeKnobName);
    disableNodeKnob->setAddNewLine(false);
    disableNodeKnob->setHintToolTip( tr("When disabled, this node acts as a pass through.") );
    settingsPage->addKnob(disableNodeKnob);
    _imp->disableNodeKnob = disableNodeKnob;

    KnobBoolPtr useFullScaleImagesWhenRenderScaleUnsupported = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("High Def Upstream"), 1, false);
    useFullScaleImagesWhenRenderScaleUnsupported->setAnimationEnabled(false);
    useFullScaleImagesWhenRenderScaleUnsupported->setDefaultValue(false);
    useFullScaleImagesWhenRenderScaleUnsupported->setName("highDefUpstream");
    useFullScaleImagesWhenRenderScaleUnsupported->setHintToolTip( tr("This node does not support rendering images at a scale lower than 1, it "
                                                                     "can only render high definition images. When checked this parameter controls "
                                                                     "whether the rest of the graph upstream should be rendered with a high quality too or at "
                                                                     "the most optimal resolution for the current viewer's viewport. Typically checking this "
                                                                     "means that an image will be slow to be rendered, but once rendered it will stick in the cache "
                                                                     "whichever zoom level you are using on the Viewer, whereas when unchecked it will be much "
                                                                     "faster to render but will have to be recomputed when zooming in/out in the Viewer.") );
    if ( ( isRenderScaleSupportEnabledForPlugin() ) && (getEffectInstance()->supportsRenderScaleMaybe() == EffectInstance::eSupportsYes) ) {
        useFullScaleImagesWhenRenderScaleUnsupported->setSecretByDefault(true);
    }
    settingsPage->addKnob(useFullScaleImagesWhenRenderScaleUnsupported);
    _imp->useFullScaleImagesWhenRenderScaleUnsupported = useFullScaleImagesWhenRenderScaleUnsupported;

    KnobIntPtr lifeTimeKnob = AppManager::createKnob<KnobInt>(_imp->effect.get(), tr("Node Life Time"), 2, false);
    assert(lifeTimeKnob);
    lifeTimeKnob->setAnimationEnabled(false);
    lifeTimeKnob->setIsMetadataSlave(true);
    lifeTimeKnob->setName(kLifeTimeNodeKnobName);
    lifeTimeKnob->setAddNewLine(false);
    lifeTimeKnob->setHintToolTip(tr("This is the frame range during which the node will be active if Enable Node Life Time is checked"));
    settingsPage->addKnob(lifeTimeKnob);
    _imp->lifeTimeKnob = lifeTimeKnob;

    KnobBoolPtr enableLifetimeNodeKnob = AppManager::createKnob<KnobBool>(_imp->effect.get(), tr("Enable Node Life Time"), 1, false);
    assert(enableLifetimeNodeKnob);
    enableLifetimeNodeKnob->setAnimationEnabled(false);
    enableLifetimeNodeKnob->setDefaultValue(false);
    enableLifetimeNodeKnob->setIsMetadataSlave(true);
    enableLifetimeNodeKnob->setName(kEnableLifeTimeNodeKnobName);
    enableLifetimeNodeKnob->setHintToolTip(tr("When checked, the node is only active during the specified frame range by the Node Life Time parameter. "
                                              "Outside of this frame range, it behaves as if the Disable parameter is checked"));
    settingsPage->addKnob(enableLifetimeNodeKnob);
    _imp->enableLifeTimeKnob = enableLifetimeNodeKnob;

    KnobStringPtr knobChangedCallback = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("On Param Changed"), 1, false);
    knobChangedCallback->setHintToolTip( tr("Name of a Python function to be called at each  "
                                            "parameter change. Either define this function in the Script Editor "
                                            "or in the init.py script or even in the script of a Python group plug-in.\n"
                                            "The signature of the callback is: callback(thisParam, thisNode, thisGroup, app, userEdited) where:\n"
                                            "- thisParam: The parameter which just had its value changed\n"
                                            "- userEdited: A boolean informing whether the change was due to user interaction or "
                                            "because something internally triggered the change.\n"
                                            "- thisNode: The node holding the parameter\n"
                                            "- app: points to the current application instance\n"
                                            "- thisGroup: The group holding thisNode (only if thisNode belongs to a group)") );
    knobChangedCallback->setAnimationEnabled(false);
    knobChangedCallback->setName("onParamChanged");
    knobChangedCallback->setHashExempt(true);
    settingsPage->addKnob(knobChangedCallback);
    _imp->knobChangedCallback = knobChangedCallback;

    KnobStringPtr inputChangedCallback = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("On Input Changed"), 1, false);
    inputChangedCallback->setHintToolTip( tr("Name of a Python function to be called after "
                                             "an input connection of the node is changed. "
                                             "Either define this function in the Script Editor "
                                             "or in the init.py script or even in the script of a Python group plug-in.\n"
                                             "The signature of the callback is: callback(inputIndex, thisNode, thisGroup, app):\n"
                                             "- inputIndex: the index of the input which changed, you can query the node "
                                             "connected to the input by calling the getInput(...) function.\n"
                                             "- thisNode: The node holding the parameter\n"
                                             "- app: points to the current application instance\n"
                                             "- thisGroup: The group holding thisNode (only if thisNode belongs to a group)") );

    inputChangedCallback->setAnimationEnabled(false);
    inputChangedCallback->setName("onInputChanged");
    inputChangedCallback->setHashExempt(true);
    settingsPage->addKnob(inputChangedCallback);
    _imp->inputChangedCallback = inputChangedCallback;

    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGroup) {
        KnobStringPtr onNodeCreated = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("After Node Created"), 1, false);
        onNodeCreated->setName("afterNodeCreated");
        onNodeCreated->setHashExempt(true);
        onNodeCreated->setHintToolTip( tr("Name of a Python function to be called each time a node "
                                          "is created in the group. This is called in addition to the After Node Created "
                                          " callback of the project for the group node and all nodes within it (not recursively).\n"
                                          "The boolean variable userEdited is set to True if the node was created "
                                          "by the user or False otherwise (such as when loading a project, or pasting a node).\n"
                                          "The signature of the callback is: callback(thisNode, app, userEdited) where:\n"
                                          "- thisNode: the node which has just been created\n"
                                          "- userEdited: a boolean indicating whether the node was created by user interaction or from "
                                          "a script/project load/copy-paste\n"
                                          "- app: points to the current application instance.") );
        onNodeCreated->setAnimationEnabled(false);
        _imp->nodeCreatedCallback = onNodeCreated;
        settingsPage->addKnob(onNodeCreated);

        KnobStringPtr onNodeDeleted = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("Before Node Removal"), 1, false);
        onNodeDeleted->setName("beforeNodeRemoval");
        onNodeDeleted->setHashExempt(true);
        onNodeDeleted->setHintToolTip( tr("Add here the name of a Python-defined function that will be called each time a node "
                                          "is about to be deleted. This will be called in addition to the Before Node Removal "
                                          " callback of the project for the group node and all nodes within it (not recursively).\n"
                                          "This function will not be called when the project is closing.\n"
                                          "The signature of the callback is: callback(thisNode, app) where:\n"
                                          "- thisNode: the node about to be deleted\n"
                                          "- app: points to the current application instance.") );
        onNodeDeleted->setAnimationEnabled(false);
        _imp->nodeRemovalCallback = onNodeDeleted;
        settingsPage->addKnob(onNodeDeleted);
    }
    if (_imp->effect->isWriter()) {
        KnobStringPtr beforeFrameRender = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("Before Frame Render"), 1, false);

        beforeFrameRender->setName("beforeFrameRender");
        beforeFrameRender->setHashExempt(true);
        beforeFrameRender->setAnimationEnabled(false);
        beforeFrameRender->setHintToolTip( tr("Add here the name of a Python defined function that will be called before rendering "
                                              "any frame.\n "
                                              "The signature of the callback is: callback(frame, thisNode, app) where:\n"
                                              "- frame: the frame to be rendered\n"
                                              "- thisNode: points to the writer node\n"
                                              "- app: points to the current application instance") );
        settingsPage->addKnob(beforeFrameRender);
        _imp->beforeFrameRender = beforeFrameRender;

        KnobStringPtr beforeRender = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("Before Render"), 1, false);
        beforeRender->setName("beforeRender");
        beforeRender->setHashExempt(true);
        beforeRender->setAnimationEnabled(false);
        beforeRender->setHintToolTip( tr("Add here the name of a Python defined function that will be called once when "
                                         "starting rendering.\n "
                                         "The signature of the callback is: callback(thisNode, app) where:\n"
                                         "- thisNode: points to the writer node\n"
                                         "- app: points to the current application instance") );
        settingsPage->addKnob(beforeRender);
        _imp->beforeRender = beforeRender;

        KnobStringPtr afterFrameRender = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("After Frame Render"), 1, false);
        afterFrameRender->setName("afterFrameRender");
        afterFrameRender->setHashExempt(true);
        afterFrameRender->setAnimationEnabled(false);
        afterFrameRender->setHintToolTip( tr("Add here the name of a Python defined function that will be called after rendering "
                                             "any frame.\n "
                                             "The signature of the callback is: callback(frame, thisNode, app) where:\n"
                                             "- frame: the frame that has been rendered\n"
                                             "- thisNode: points to the writer node\n"
                                             "- app: points to the current application instance") );
        settingsPage->addKnob(afterFrameRender);
        _imp->afterFrameRender = afterFrameRender;

        KnobStringPtr afterRender = AppManager::createKnob<KnobString>(_imp->effect.get(), tr("After Render"), 1, false);
        afterRender->setName("afterRender");
        afterRender->setHashExempt(true);
        afterRender->setAnimationEnabled(false);
        afterRender->setHintToolTip( tr("Add here the name of a Python defined function that will be called once when the rendering "
                                        "is finished.\n "
                                        "The signature of the callback is: callback(aborted, thisNode, app) where:\n"
                                        "- aborted: True if the render ended because it was aborted, False upon completion\n"
                                        "- thisNode: points to the writer node\n"
                                        "- app: points to the current application instance") );
        settingsPage->addKnob(afterRender);
        _imp->afterRender = afterRender;
    }
} // Node::createNodePage

void
Node::createInfoPage()
{
    KnobPagePtr infoPage = AppManager::createKnob<KnobPage>(_imp->effect.get(), tr("Info").toStdString(), 1, false);

    infoPage->setName(NATRON_PARAMETER_PAGE_NAME_INFO);
    _imp->infoPage = infoPage;

    KnobStringPtr nodeInfos = AppManager::createKnob<KnobString>(_imp->effect.get(), std::string(), 1, false);
    nodeInfos->setName("nodeInfos");
    nodeInfos->setHashExempt(true);
    nodeInfos->setAnimationEnabled(false);
    nodeInfos->setIsPersistent(false);
    nodeInfos->setAsMultiLine();
    nodeInfos->setAsCustomHTMLText(true);
    nodeInfos->setEvaluateOnChange(false);
    nodeInfos->setHintToolTip( tr("Input and output information, press Refresh to update them with current values") );
    infoPage->addKnob(nodeInfos);
    _imp->nodeInfos = nodeInfos;


    KnobButtonPtr refreshInfoButton = AppManager::createKnob<KnobButton>(_imp->effect.get(), tr("Refresh Info"), 1, false);
    refreshInfoButton->setName("refreshInfo");
    refreshInfoButton->setEvaluateOnChange(false);
    infoPage->addKnob(refreshInfoButton);
    _imp->refreshInfoButton = refreshInfoButton;
}

void
Node::createHostMixKnob(const KnobPagePtr& mainPage)
{
    KnobDoublePtr mixKnob = AppManager::createKnob<KnobDouble>(_imp->effect.get(), tr("Mix"), 1, false);

    mixKnob->setName("hostMix");
    mixKnob->setHintToolTip( tr("Mix between the source image at 0 and the full effect at 1.") );
    mixKnob->setMinimum(0.);
    mixKnob->setMaximum(1.);
    mixKnob->setDefaultValue(1.);
    if (mainPage) {
        mainPage->addKnob(mixKnob);
    }
    _imp->mixWithSource = mixKnob;
}

std::vector<KnobIPtr>
Node::moveClampKnobsToFooter(const KnobPagePtr& mainPage)
{
    std::vector<KnobIPtr> moved;
    if (!mainPage) {
        return moved;
    }
    KnobBoolPtr clampBlack = _imp->effect->getKnobByNameAndType<KnobBool>("clampBlack");
    KnobBoolPtr clampWhite = _imp->effect->getKnobByNameAndType<KnobBool>("clampWhite");
    if (clampBlack && (clampBlack->getParentKnob() != mainPage)) {
        clampBlack.reset();
    }
    if (clampWhite && (clampWhite->getParentKnob() != mainPage)) {
        clampWhite.reset();
    }
    if (clampBlack) {
        clampBlack->setAddNewLine(!clampWhite);
        mainPage->removeKnob(clampBlack.get());
        mainPage->addKnob(clampBlack);
        moved.push_back(clampBlack);
    }
    if (clampWhite) {
        clampWhite->setAddNewLine(true);
        mainPage->removeKnob(clampWhite.get());
        mainPage->addKnob(clampWhite);
        moved.push_back(clampWhite);
    }

    return moved;
}

void
Node::createFooterSeparator(const KnobPagePtr& mainPage,
                            const std::vector<KnobIPtr>& footerKnobs)
{
    if (!mainPage) {
        return;
    }
    const KnobsVec children = mainPage->getChildren();
    int first = -1;
    for (int i = 0; i < (int)children.size(); ++i) {
        if (std::find(footerKnobs.begin(), footerKnobs.end(), children[i]) != footerKnobs.end()) {
            first = i;
            break;
        }
    }
    if (first <= 0) {
        return;
    }
    int previous = first - 1;
    while ((previous >= 0) && children[previous]->getIsSecret()) {
        --previous;
    }
    if ((previous < 0) || dynamic_cast<KnobSeparator*>(children[previous].get())) {
        return;
    }
    KnobSeparatorPtr sep = AppManager::createKnob<KnobSeparator>(_imp->effect.get(), std::string(), 1, false);
    sep->setName("advancedSep");
    mainPage->insertKnob(first, sep);
}

void
Node::createUnPremultSelector(const KnobPagePtr& mainPage)
{
    // openfx-misc's colour family declares "(Un)premult by" as a bool plus a fixed R/G/B/A
    // choice, and its ofxsUnPremult()/ofxsPremult() pair can only ever divide by a channel of
    // the very plane it is handed -- never by another layer's. The host owns the channel
    // routing, so it owns this convenience too: the plug-in's pair is switched off and hidden,
    // and one channel selector over every layer of the source takes their place. The divide and
    // the multiply are then done either side of the plug-in's render action, by
    // OfxClipInstance::getInputImageInternal() and EffectInstance::tiledRenderingFunctor().
    // An effect asking through wantsHostUnPremultSelector() has no such pair to hide, and does
    // the divide and the multiply in its own render.
    KnobBoolPtr pluginEnabled = _imp->effect->getKnobByNameAndType<KnobBool>(kUnPremultByPluginKnobName);
    KnobChoicePtr pluginChannel = _imp->effect->getKnobByNameAndType<KnobChoice>(kUnPremultByChannelPluginKnobName);
    const bool pluginDeclaresPair = pluginEnabled && pluginChannel;

    if (!pluginDeclaresPair && !_imp->effect->wantsHostUnPremultSelector()) {
        return;
    }

    if (pluginDeclaresPair) {
        pluginEnabled->setValue(false);
        pluginEnabled->setSecret(true);
        pluginEnabled->setSecretLocked(true);
        pluginEnabled->setIsPersistent(false);
        pluginChannel->setSecret(true);
        pluginChannel->setSecretLocked(true);
        pluginChannel->setIsPersistent(false);
    }

    // A Divisor stage hands the channel to the node's own maths: a Premult or Unpremult node,
    // whose whole work is the multiply or the divide, and which starts on alpha.
    const StagedImageEffect* staged = dynamic_cast<const StagedImageEffect*>(_imp->effect.get());
    const bool divisorToOp = !pluginDeclaresPair && staged && staged->imagePipelineSpec().stages.has(Stage::Divisor);
    const char* label = (divisorToOp && staged->imagePipelineSpec().divisorLabel) ? staged->imagePipelineSpec().divisorLabel : kUnPremultByKnobLabel;
    KnobChannelSelectPtr channel = _imp->effect->createChannelSelectKnob(kUnPremultByKnobName, tr(label).toStdString(), false);
    channel->setAnimationEnabled(false);
    if (divisorToOp) {
        channel->setDefaultValue(channel->encode(std::string(kNatronColorViewRGBA) + ".A"));
        channel->setHintToolTip(tr("The channel this node multiplies or divides the processed channels by. Any "
                                   "layer.channel of the source, or None to leave the image as it is."));
    } else {
        // A KnobChannelSelect left empty reads as rgba.A, which is the right default for a mask
        // footer but not here: the plug-in's own bool defaulted to off, and quietly
        // unpremultiplying every colour node by alpha is not something to turn on behind the
        // user's back.
        channel->setDefaultValue(channel->encode(std::string()));
        channel->setHintToolTip(tr("Divide the image by this channel of the source before processing, and multiply it "
                                   "back afterwards. Any layer.channel of the source, or None for no (un)premult. Use it "
                                   "where the values being processed are premultiplied, as any correction that moves the "
                                   "black point has to be done unpremultiplied."));
    }
    _imp->layerKnobSources[channel.get()] = LayerKnobSource(channel, LayerKnobSource::kPreferredInput, LayerKnobSpec::eRoleInputBound);
    if (mainPage) {
        mainPage->addKnob(channel);
    }
    _imp->unPremultBySelector = channel;
} // Node::createUnPremultSelector

namespace {

enum HostDrivenOverlayParamEnum {
    eHostDrivenOverlayParamNone,
    eHostDrivenOverlayParamInteractive,
    eHostDrivenOverlayParamHiDPI
};

HostDrivenOverlayParamEnum
hostDrivenOverlayParam(const KnobIPtr& knob)
{
    if (!dynamic_cast<KnobBool*>(knob.get())) {
        return eHostDrivenOverlayParamNone;
    }
    const std::string& name = knob->getName();
    if ((name == "interactive") || (name == "transformInteractive") || (name == "rampInteractive")) {
        return eHostDrivenOverlayParamInteractive;
    }
    if (name == "hidpi") {
        return eHostDrivenOverlayParamHiDPI;
    }

    return eHostDrivenOverlayParamNone;
}

} // anon namespace

void
Node::adoptHostDrivenOverlayParams()
{
    // openfx-supportext overlays each carry their own "interactive" and "hidpi" toggles; the
    // host has one global toggle and knows the screen, so it hides theirs and drives them.
    if (!dynamic_cast<OfxEffectInstance*>(_imp->effect.get())) {
        return;
    }
    const KnobsVec& knobs = _imp->effect->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (hostDrivenOverlayParam(*it) == eHostDrivenOverlayParamNone) {
            continue;
        }
        (*it)->setSecret(true);
        (*it)->setSecretLocked(true);
        (*it)->setIsPersistent(false);
    }
    refreshHostDrivenOverlayParams();
}

void
Node::refreshHostDrivenOverlayParams()
{
    if (!dynamic_cast<OfxEffectInstance*>(_imp->effect.get())) {
        return;
    }
    const bool interactive = !appPTR->getCurrentSettings()->getRenderOnEditingFinishedOnly();
    const bool hiDPI = appPTR->getScreenDevicePixelRatio() >= 1.5;
    const KnobsVec& knobs = _imp->effect->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        const HostDrivenOverlayParamEnum role = hostDrivenOverlayParam(*it);
        if (role == eHostDrivenOverlayParamNone) {
            continue;
        }
        KnobBool* param = static_cast<KnobBool*>(it->get());
        const bool value = (role == eHostDrivenOverlayParamInteractive) ? interactive : hiDPI;
        if (param->getValue() != value) {
            param->setValue(value);
        }
    }
}

KnobChannelSelectPtr
Node::getUnPremultBySelector() const
{
    return _imp->unPremultBySelector.lock();
}

int
Node::getUnPremultSkipChannel(const ImageLayerDesc& plane,
                              const ImageLayerDesc& divisorLayer,
                              int divisorChannel)
{
    if (!divisorLayer.isColorLayer()) {
        return (plane.getLayerID() == divisorLayer.getLayerID()) ? divisorChannel : -1;
    }
    if (!plane.isColorLayer()) {
        return -1;
    }

    // The divisor may have been fetched in a wider colour layout than plane (see
    // KnobChannelSelect::resolve()), so match the channel by its colour bit, not its index.
    const int bit = ImageLayerDesc::colorViewChannelBit(ImageLayerDesc::colorViewForNComps(divisorLayer.getNumComponents()).getLayerID(), divisorChannel);

    return ImageLayerDesc::colorViewChannelIndex(ImageLayerDesc::colorViewForNComps(plane.getNumComponents()).getLayerID(), bit);
}

int
Node::getUnPremultChannel(const std::list<ImageLayerDesc>& availableLayers,
                          ImageLayerDesc* comps) const
{
    *comps = ImageLayerDesc::getNoneComponents();

    KnobChannelSelectPtr channel = _imp->unPremultBySelector.lock();
    if (!channel) {
        return -1;
    }
    int channelIndex = -1;
    ImageLayerDesc layer;
    if (!channel->resolve(availableLayers, &layer, &channelIndex)) {
        return -1;
    }
    *comps = layer;

    return channelIndex;
}

void
Node::createMaskSelectors(const std::vector<std::pair<bool, bool> >& hasMaskChannelSelector,
                          const std::vector<std::string>& inputLabels,
                          const KnobPagePtr& mainPage,
                          bool addNewLineOnLastMask,
                          KnobIPtr* lastKnobCreated)
{
    assert( hasMaskChannelSelector.size() == inputLabels.size() );

    for (std::size_t i = 0; i < hasMaskChannelSelector.size(); ++i) {
        if (!hasMaskChannelSelector[i].first) {
            continue;
        }


        MaskSelector sel;
        KnobBoolPtr enabled = AppManager::createKnob<KnobBool>(_imp->effect.get(), inputLabels[i], 1, false);

        enabled->setDefaultValue(false, 0);
        enabled->setAddNewLine(false);
        if (hasMaskChannelSelector[i].second) {
            std::string enableMaskName(std::string(kEnableMaskKnobName) + "_" + inputLabels[i]);
            enabled->setName(enableMaskName);
            enabled->setHintToolTip( tr("Enable the mask to come from the channel named by the choice parameter on the right. "
                                        "Turning this off will act as though the mask was disconnected.") );
        } else {
            std::string enableMaskName(std::string(kEnableInputKnobName) + "_" + inputLabels[i]);
            enabled->setName(enableMaskName);
            enabled->setHintToolTip( tr("Enable the image to come from the channel named by the choice parameter on the right. "
                                        "Turning this off will act as though the input was disconnected.") );
        }
        enabled->setAnimationEnabled(false);
        if (mainPage) {
            mainPage->addKnob(enabled);
        }


        sel.enabled = enabled;

        std::string channelKnobName = std::string(hasMaskChannelSelector[i].second ? kMaskChannelKnobName : kInputChannelKnobName) + "_" + inputLabels[i];
        KnobChannelSelectPtr channel = _imp->effect->createChannelSelectKnob(channelKnobName, std::string(), false);
        channel->setAnimationEnabled(false);
        channel->setHintToolTip(tr("One layer.channel of this input, or None. A selected channel this input no longer has "
                                   "is kept and marked \"(not in input)\". Setting this to None is the same as disconnecting "
                                   "the input."));
        sel.channel = channel;
        _imp->layerKnobSources[channel.get()] = LayerKnobSource(channel, i, LayerKnobSpec::eRoleInputBound);
        if (mainPage) {
            mainPage->addKnob(channel);
        }

        //Make sure the first default param in the vector is MaskInvert

        if (!addNewLineOnLastMask) {
            //If there is a MaskInvert parameter, make it on the same line as the Mask channel parameter
            channel->setAddNewLine(false);
        }
        if (!*lastKnobCreated) {
            *lastKnobCreated = enabled;
        }

        _imp->maskSelectors[i] = sel;
    } // for (int i = 0; i < inputsCount; ++i) {
} // Node::createMaskSelectors

KnobPagePtr
Node::getOrCreateMainPage()
{
    const KnobsVec & knobs = _imp->effect->getKnobs();
    KnobPagePtr mainPage;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobPagePtr p = std::dynamic_pointer_cast<KnobPage>(knobs[i]);
        if ( p && (p->getLabel() != NATRON_PARAMETER_PAGE_NAME_INFO) &&
             (p->getLabel() != NATRON_PARAMETER_PAGE_NAME_EXTRA) ) {
            mainPage = p;
            break;
        }
    }
    if (!mainPage) {
        mainPage = AppManager::createKnob<KnobPage>( _imp->effect.get(), tr("Settings") );
    }

    return mainPage;
}

void
Node::createLabelKnob(const KnobPagePtr& settingsPage,
                      const std::string& label)
{
    KnobStringPtr nodeLabel = AppManager::createKnob<KnobString>(_imp->effect.get(), label, 1, false);

    assert(nodeLabel);
    nodeLabel->setName(kUserLabelKnobName);
    nodeLabel->setHashExempt(true);
    nodeLabel->setAnimationEnabled(false);
    nodeLabel->setEvaluateOnChange(false);
    nodeLabel->setAsMultiLine();
    nodeLabel->setUsesRichText(true);
    nodeLabel->setHintToolTip( tr("This label gets appended to the node name on the node graph.") );
    if (dynamic_cast<Anchor*>(_imp->effect.get())) {
        // Before a load restores the label, so a saved label wins and an untouched one is not saved.
        nodeLabel->setDefaultValue(Anchor::defaultLabel());
    }
    settingsPage->addKnob(nodeLabel);
    _imp->nodeLabelKnob = nodeLabel;
}

void
Node::adoptChannelQuad()
{
    // DenoiseSharpen's quad collapses R/G/B into a single "process chroma" flag and ClipTest's
    // ORs the selected channels into one zebra-stripe decision: neither is a per-channel output
    // mask, so forcing the quad true and letting the host mask instead would silently change what
    // they compute.
    static const std::set<std::string> pluginsOwningChannelMask = {
        "net.sf.openfx.DenoiseSharpen",
        "net.sf.openfx.ClipTestPlugin"
    };

    KnobIPtr layerKnob = _imp->layerKnob.lock();
    KnobChannelSet* isChannelSet = dynamic_cast<KnobChannelSet*>(layerKnob.get());
    KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get());
    const bool defaultsToAll = isChannelSet && _imp->effect->defaultProcessesAllLayers();

    if (defaultsToAll) {
        std::vector<ChannelSetRow> allRows(1);
        allRows[0].mode = ChannelSetRow::eModeAll;
        isChannelSet->setDefaultValue(isChannelSet->encodeRows(allRows));
    }

    if (pluginsOwningChannelMask.count(getPluginID()) > 0) {
        _imp->pluginOwnsChannelMask = true;
        return;
    }

    static const std::string channelNames[4] = { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA };
    static const std::string channelShortNames[4] = { "R", "G", "B", "A" };
    KnobBoolPtr foundEnabled[4];
    const KnobsVec& knobs = _imp->effect->getKnobs();

    for (int i = 0; i < 4; ++i) {
        for (std::size_t j = 0; j < knobs.size(); ++j) {
            if (knobs[j]->getOriginalName() == channelNames[i]) {
                foundEnabled[i] = std::dynamic_pointer_cast<KnobBool>(knobs[j]);
                break;
            }
        }
    }

    bool foundAll = foundEnabled[0] && foundEnabled[1] && foundEnabled[2] && foundEnabled[3];
    bool pluginDefaultPref[4];
    bool hostChannelSelectorEnabled = _imp->effect->isHostChannelSelectorSupported(&pluginDefaultPref[0], &pluginDefaultPref[1], &pluginDefaultPref[2], &pluginDefaultPref[3]);

    bool enabledByDefault[4] = { true, true, true, true };
    if (foundAll) {
        for (int i = 0; i < 4; ++i) {
            enabledByDefault[i] = foundEnabled[i]->getDefaultValue(0);
            // The layer knob now owns the channel choice; the plug-in's own quad stays fully
            // on so the host decides which channels reach the output.
            foundEnabled[i]->setSecretByDefault(true);
            foundEnabled[i]->setIsPersistent(false);
            foundEnabled[i]->setValue(true);
        }
    } else if (hostChannelSelectorEnabled) {
        for (int i = 0; i < 4; ++i) {
            enabledByDefault[i] = pluginDefaultPref[i];
        }
    }

    std::vector<std::string> enabledChannels;
    for (int i = 0; i < 4; ++i) {
        if (enabledByDefault[i]) {
            enabledChannels.push_back(channelShortNames[i]);
        }
    }

    // All four channels already enabled by default: the layer knob's "every channel" state
    // already matches, so there is nothing to seed on it.
    if (enabledChannels.size() != 4) {
        if (isChannelSet) {
            std::vector<ChannelSetRow> rows = KnobChannelSet::defaultRows();
            if (enabledChannels.empty()) {
                rows[0].mode = ChannelSetRow::eModeNone;
            } else {
                rows[0].channels = enabledChannels;
            }
            if (!defaultsToAll) {
                isChannelSet->setDefaultValue(isChannelSet->encodeRows(rows));
            }
        } else if (isLayerSelect && isLayerSelect->getWithChannelButtons()) {
            isLayerSelect->setChannels(enabledChannels);
            isLayerSelect->setDefaultValue(isLayerSelect->getValue());
        }
    }

    if (isLayerSelect && isLayerSelect->getWithChannelButtons()) {
        // The layer select now owns which channels the generator writes; the plug-in's own
        // outputComponents choice would otherwise stay on the panel as a second, redundant
        // control, and openfx-misc generators read it unconditionally (unlike GenericWriter,
        // there is no secret gate to piggyback on).
        KnobChoicePtr outputComponents = _imp->effect->getKnobByNameAndType<KnobChoice>(kParamGeneratorOutputComponents);
        if (outputComponents) {
            outputComponents->setSecret(true);
            outputComponents->setSecretLocked(true);
            outputComponents->setIsPersistent(false);
        }
        refreshGeneratorOutputComponentsKnob();
    }
} // Node::adoptChannelQuad

void
Node::refreshGeneratorOutputComponentsKnob()
{
    KnobIPtr layerKnob = _imp->layerKnob.lock();
    KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get());
    if (!isLayerSelect || !isLayerSelect->getWithChannelButtons()) {
        return;
    }
    KnobChoicePtr outputComponents = _imp->effect->getKnobByNameAndType<KnobChoice>(kParamGeneratorOutputComponents);
    if (!outputComponents) {
        return;
    }

    // The layer select's buttons choose which channels the plug-in writes; the rest pass
    // through unchanged (or are zero with no source), so the stream itself must always carry
    // all four channels, whatever the selection: outputComponents is pinned to RGBA.
    std::vector<ChoiceOption> entries = outputComponents->getEntries_mt_safe();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id != "RGBA") {
            continue;
        }
        if (outputComponents->getValue() != (int)i) {
            outputComponents->setValue((int)i);
        }
        break;
    }
} // Node::refreshGeneratorOutputComponentsKnob

void
Node::createLayerKnob(const LayerKnobSpec& spec,
                      const KnobPagePtr& mainPage)
{
    KnobIPtr knob;

    if (spec.kind == LayerKnobSpec::eKindChannelSet) {
        KnobChannelSetPtr channelSet = _imp->effect->createChannelSetKnob(kNodeParamChannelSet, tr(kNodeParamChannelSetLabel).toStdString(), false);
        channelSet->setHintToolTip(tr("The layers and channels this node processes in place; every other channel of every layer "
                                      "passes through unchanged. Row 0 can be None, All, a regex over layer names, or a layer; "
                                      "more rows add layers. A selected layer that the input no longer has is kept and marked "
                                      "\"(not in input)\"."));
        knob = channelSet;
    } else {
        KnobLayerSelectPtr layerSelect = _imp->effect->createLayerSelectKnob(kNodeParamLayerSelect, tr(kNodeParamLayerSelectLabel).toStdString(), spec.withChannelButtons, false);
        layerSelect->setHintToolTip(spec.role == LayerKnobSpec::eRoleTarget ? tr("The layer this node writes into. Choosing \"New layer...\" creates a project layer. "
                                                                                 "A selected layer no longer in the project is kept and marked \"(not in project)\".")
                                                                            : tr("The layer of the input this node reads. A selected layer the input no longer has is "
                                                                                 "kept and marked \"(not in input)\"."));
        knob = layerSelect;
    }
    knob->setAnimationEnabled(false);
    knob->setIsMetadataSlave(true);
    knob->setAddNewLine(true);
    mainPage->insertKnob(0, knob);

    KnobSeparatorPtr separator = AppManager::createKnob<KnobSeparator>(_imp->effect.get(), std::string(), 1, false);
    separator->setName(kNodeParamLayerSeparator);
    separator->setIsPersistent(false);
    mainPage->insertKnob(1, separator);

    int inputNb = spec.role == LayerKnobSpec::eRoleTarget ? -1 : LayerKnobSource::kPreferredInput;
    _imp->layerKnob = knob;
    _imp->layerKnobSpec = spec;
    _imp->layerKnobSources[knob.get()] = LayerKnobSource(knob, inputNb, spec.role);
} // Node::createLayerKnob

void
Node::initializeDefaultKnobs(bool loadingSerialization)
{
    //Add the "Node" page
    KnobPagePtr settingsPage = AppManager::createKnob<KnobPage>(_imp->effect.get(), tr(NATRON_PARAMETER_PAGE_NAME_EXTRA), 1, false);
    _imp->nodeSettingsPage = settingsPage;

    //Create the "Label" knob
    Backdrop* isBackdropNode = dynamic_cast<Backdrop*>( _imp->effect.get() );
    QString labelKnobLabel = isBackdropNode ? tr("Name label") : tr("Label");
    createLabelKnob( settingsPage, labelKnobLabel.toStdString() );

    if (isBackdropNode) {
        //backdrops just have a label
        return;
    }

    // Disable, lifetime, caching, preview and the info page act on an image a node outputs; a
    // viewer outputs none, so its panel holds its own knobs and the label.
    if (dynamic_cast<ViewerInstance*>(_imp->effect.get())) {
        return;
    }

    ///find in all knobs a page param to set this param into
    const KnobsVec & knobs = _imp->effect->getKnobs();

    findPluginFormatKnobs(knobs, loadingSerialization);
    findRightClickMenuKnob(knobs);

    KnobPagePtr mainPage;


    // Scan all inputs to find masks and get inputs labels
    //Pair hasMaskChannelSelector, isMask
    int inputsCount = getNInputs();
    std::vector<std::pair<bool, bool> > hasMaskChannelSelector(inputsCount);
    std::vector<std::string> inputLabels(inputsCount);
    for (int i = 0; i < inputsCount; ++i) {
        inputLabels[i] = _imp->effect->getInputLabel(i);

        assert( i < (int)_imp->inputsComponents.size() );
        bool isMask = _imp->effect->isInputMask(i);
        bool supportsOnlyAlpha = isInputOnlyAlpha(i);

        hasMaskChannelSelector[i].first = false;
        hasMaskChannelSelector[i].second = isMask;

        if ( (isMask || supportsOnlyAlpha) &&
             !_imp->effect->isInputRotoBrush(i) ) {
            hasMaskChannelSelector[i].first = true;
            if (!mainPage) {
                mainPage = getOrCreateMainPage();
            }
        }
    }

    LayerKnobSpec layerKnobSpec = _imp->effect->getLayerKnobSpec();
    KnobIPtr lastKnobBeforeAdvancedOption;

    if (!mainPage) {
        mainPage = getOrCreateMainPage();
    }
    if (layerKnobSpec.kind != LayerKnobSpec::eKindNone) {
        createLayerKnob(layerKnobSpec, mainPage);
        adoptChannelQuad();
    }

    ///Find in the plug-in the Mask/Mix related parameter to re-order them so it is consistent across nodes
    std::vector<std::pair<std::string, KnobIPtr> > foundPluginDefaultKnobsToReorder;
    foundPluginDefaultKnobsToReorder.push_back( std::make_pair( kOfxMaskInvertParamName, KnobIPtr() ) );
    foundPluginDefaultKnobsToReorder.push_back( std::make_pair( kOfxMixParamName, KnobIPtr() ) );

    ///Insert auto-added knobs before mask invert if found
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        for (std::size_t j = 0; j < foundPluginDefaultKnobsToReorder.size(); ++j) {
            if (knobs[i]->getName() == foundPluginDefaultKnobsToReorder[j].first) {
                foundPluginDefaultKnobsToReorder[j].second = knobs[i];
            }
        }
    }


    assert(foundPluginDefaultKnobsToReorder.size() > 0 && foundPluginDefaultKnobsToReorder[0].first == kOfxMaskInvertParamName);

    std::vector<KnobIPtr> footerKnobs = moveClampKnobsToFooter(mainPage);
    createUnPremultSelector(mainPage);
    footerKnobs.push_back(_imp->unPremultBySelector.lock());
    adoptHostDrivenOverlayParams();

    OfxEffectInstance* isOfxEffect = dynamic_cast<OfxEffectInstance*>(_imp->effect.get());
    if (isOfxEffect && isOfxEffect->isMultiPlanar()) {
        isOfxEffect->takeOverMultiplaneChoices(mainPage);
    }

    createMaskSelectors(hasMaskChannelSelector, inputLabels, mainPage, !foundPluginDefaultKnobsToReorder[0].second.get(), &lastKnobBeforeAdvancedOption);


    //Create the host mix if needed
    if ( _imp->effect->isHostMixingEnabled() ) {
        if (!mainPage) {
            mainPage = getOrCreateMainPage();
        }
        createHostMixKnob(mainPage);
    }


    /*
     * Reposition the MaskInvert and Mix parameters declared by the plug-in
     */
    for (std::size_t i = 0; i < foundPluginDefaultKnobsToReorder.size(); ++i) {
        if (foundPluginDefaultKnobsToReorder[i].second) {
            if (!mainPage) {
                mainPage = getOrCreateMainPage();
            }
            if (foundPluginDefaultKnobsToReorder[i].second->getParentKnob() == mainPage) {
                mainPage->removeKnob( foundPluginDefaultKnobsToReorder[i].second.get() );
                mainPage->addKnob(foundPluginDefaultKnobsToReorder[i].second);
                footerKnobs.push_back(foundPluginDefaultKnobsToReorder[i].second);
            }
        }
    }
    footerKnobs.push_back(lastKnobBeforeAdvancedOption);
    footerKnobs.push_back(_imp->mixWithSource.lock());
    createFooterSeparator(mainPage, footerKnobs);

    createNodePage(settingsPage);

    NodeGroup* isGroup = dynamic_cast<NodeGroup*>(_imp->effect.get());
    if (!isGroup && !isBackdropNode) {
        createInfoPage();
    }

    if (_imp->effect->isWriter()) {
        if (!mainPage) {
            mainPage = getOrCreateMainPage();
        }

        KnobButtonPtr renderButton = AppManager::createKnob<KnobButton>(_imp->effect.get(), tr("Render"), 1, false);
        renderButton->setHintToolTip( tr("Starts rendering the specified frame range.") );
        renderButton->setAsRenderButton();
        renderButton->setName(kNatronWriteParamStartRender);
        renderButton->setEvaluateOnChange(false);
        _imp->renderButton = renderButton;
        mainPage->addKnob(renderButton);
    }
} // Node::initializeDefaultKnobs

void
Node::initializeKnobs(bool loadingSerialization)
{
    ////Only called by the main-thread
    NodeCreationStageLog::Scope stage("initializeKnobs");

    _imp->effect->beginChanges();

    assert( QThread::currentThread() == qApp->thread() );
    assert(!_imp->knobsInitialized);

    /// For groups, declare the plugin knobs after the node knobs because we want to use the Node page
    // A network builder is a NodeGroup too: its initializeKnobs() adds to the Node page.
    bool effectIsGroup = getPluginID() == PLUGINID_NATRON_GROUP || dynamic_cast<NetworkBuilder*>(_imp->effect.get());

    if (!effectIsGroup) {
        //Initialize plug-in knobs
        _imp->effect->initializeKnobsPublic();
    }

    InitializeKnobsFlag_RAII __isInitializingKnobsFlag__( _imp->effect.get() );

    if ( _imp->effect->getMakeSettingsPanel() ) {
        //initialize default knobs added by Natron
        initializeDefaultKnobs(loadingSerialization);
    }

    if (effectIsGroup) {
        _imp->effect->initializeKnobsPublic();
    }
    if (dynamic_cast<NetworkBuilder*>(_imp->effect.get())) {
        moveNodePageAfterBuilderPages();
    }
    _imp->effect->endChanges();

    _imp->knobsInitialized = true;
    declareGeoGroupHint();

    Q_EMIT knobsInitialized();
} // initializeKnobs

void
Node::moveNodePageAfterBuilderPages()
{
    const KnobPagePtr nodePage = _imp->nodeSettingsPage.lock();
    if (!nodePage) {
        return;
    }
    // The panel opens on the first page in list order, and a builder's own pages are made after the Node page.
    const std::vector<KnobIPtr> knobs = _imp->effect->getKnobs_mt_safe();
    int nodePageIndex = -1;
    int lastPageIndex = -1;
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i] == nodePage) {
            nodePageIndex = (int)i;
        } else if (dynamic_cast<KnobPage*>(knobs[i].get())) {
            lastPageIndex = (int)i;
        }
    }
    if ((nodePageIndex < 0) || (lastPageIndex < nodePageIndex)) {
        return;
    }
    _imp->effect->removeKnobFromList(nodePage.get());
    _imp->effect->insertKnob((int)knobs.size(), nodePage);
}

void
Node::recordGeometryOutput(const GeoDetailConstPtr& detail)
{
    if (!detail) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->geometrySummaryMutex);
        if (_imp->summarisedDetail.lock() == detail) {
            return;
        }
    }
    GeoGroupSummaryConstPtr summary = std::make_shared<const GeoGroupSummary>(geoSummarizeGroups(*detail, true));
    std::lock_guard<std::mutex> lock(_imp->geometrySummaryMutex);
    _imp->summarisedDetail = detail;
    _imp->geometrySummary = summary;
}

GeoGroupSummaryConstPtr
Node::getLastGeometrySummary() const
{
    std::lock_guard<std::mutex> lock(_imp->geometrySummaryMutex);

    return _imp->geometrySummary;
}

void
Node::declareGeoGroupHint()
{
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(_imp->effect.get());
    const NodeSpec* spec = native ? native->nodeSpec() : nullptr;

    if (!spec || spec->geoGroupKnob.empty()) {
        return;
    }
    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(getKnobByName(std::string(spec->geoGroupKnob)));
    if (!group) {
        return;
    }
    int input = 0;
    int first = 0;
    for (const InputSpec& in : spec->inputs) {
        if ((in.role != InputRole::Mask) && ((in.kind == eDataKindGeometry) || (in.kind == eDataKindPolymorphic))) {
            input = first;
            break;
        }
        first += in.count;
    }
    group->setGeoGroupHint(std::string(spec->geoGroupTypeKnob), input, spec->geoGroupClasses);
}

int
Node::getFrameStepKnobValue() const
{
    KnobIPtr knob = getKnobByName(kNatronWriteParamFrameStep);
    if (!knob) {
        return 1;
    }
    KnobInt* k = dynamic_cast<KnobInt*>(knob.get());

    if (!k) {
        return 1;
    } else {
        int v = k->getValue();

        return std::max(1, v);
    }
}

bool
Node::handleFormatKnob(KnobI* knob)
{
    KnobChoicePtr choice = _imp->pluginFormatKnobs.formatChoice.lock();

    if (!choice) {
        return false;
    }

    if ( knob != choice.get() ) {
        return false;
    }
    if (choice->getIsSecret()) {
        return true;
    }
    int curIndex = choice->getValue();
    Format f;
    if ( !getApp()->getProject()->getProjectFormatAtIndex(curIndex, &f) ) {
        assert(false);

        return true;
    }

    KnobIntPtr size = _imp->pluginFormatKnobs.size.lock();
    KnobDoublePtr par = _imp->pluginFormatKnobs.par.lock();
    assert(size && par);

    _imp->effect->beginChanges();
    size->blockValueChanges();
    size->setValues(f.width(), f.height(), ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    size->unblockValueChanges();
    par->blockValueChanges();
    par->setValue( f.getPixelAspectRatio() );
    par->unblockValueChanges();

    _imp->effect->endChanges();

    return true;
}

void
Node::refreshFormatParamChoice(const std::vector<ChoiceOption>& entries,
                               int defValue,
                               bool loadingProject)
{
    KnobChoicePtr choice = _imp->pluginFormatKnobs.formatChoice.lock();

    if (!choice) {
        return;
    }
    int curIndex = choice->getValue();
    choice->populateChoices(entries);
    choice->beginChanges();
    choice->setDefaultValueWithoutApplying(defValue);
    if (!loadingProject) {
        //changedKnob was not called because we are initializing knobs
        handleFormatKnob( choice.get() );
    } else {
        if ( curIndex < (int)entries.size() ) {
            choice->setValue(curIndex);
        }
    }

    choice->endChanges();
}

void
Node::refreshPreviewsAfterProjectLoad()
{
    computePreviewImage( getApp()->getTimeLine()->currentFrame() );
    Q_EMIT s_refreshPreviewsAfterProjectLoadRequested();
}


bool
Node::isForceCachingEnabled() const
{
    KnobBoolPtr b = _imp->forceCaching.lock();

    return b ? b->getValue() : false;
}

Node::ExecutionEnum
Node::getExecution() const
{
    KnobChoicePtr k = _imp->executionKnob.lock();

    if (!k) {
        return eExecutionAuto;
    }
    const int v = k->getValue();

    return (v == eExecutionCpu) ? eExecutionCpu : ((v == eExecutionGpu) ? eExecutionGpu : eExecutionAuto);
}

Node::ExecutionEnum
Node::getEffectiveExecution() const
{
    ExecutionEnum own = getExecution();

    if (own != eExecutionAuto) {
        return own;
    }
    NodeCollectionPtr collection = getGroup();
    while (collection) {
        NodeGroup* group = dynamic_cast<NodeGroup*>(collection.get());
        if (!group) {
            break;
        }
        NodePtr groupNode = group->getNode();
        if (!groupNode) {
            break;
        }
        own = groupNode->getExecution();
        if (own != eExecutionAuto) {
            return own;
        }
        collection = groupNode->getGroup();
    }

    return eExecutionAuto;
}

namespace {

// Logs each (node, text) the first time it is recorded in the session, so a farm render that falls back says so once.
void
noteForcedGpuFallback(const std::string& nodeName,
                      const std::string& text)
{
    static std::mutex mutex;
    static std::set<std::pair<std::string, std::string>> logged;
    {
        std::lock_guard<std::mutex> k(mutex);
        if (!logged.insert(std::make_pair(nodeName, text)).second) {
            return;
        }
    }
    qInfo().noquote() << QString::fromUtf8("Node %1: %2").arg(QString::fromStdString(nodeName), QString::fromStdString(text));
}

// Emitted on every enclosing Group so a Group's badge, which summarises its descendants, learns about a change
// without walking them on each refresh.
void
notifyEnclosingGroupsOfForcedGpuFallback(const Node& node)
{
    NodeCollectionPtr collection = node.getGroup();
    while (collection) {
        NodeGroup* group = dynamic_cast<NodeGroup*>(collection.get());
        if (!group) {
            break;
        }
        NodePtr groupNode = group->getNode();
        if (!groupNode) {
            break;
        }
        Q_EMIT groupNode->descendantForcedGpuFallbackChanged();
        collection = groupNode->getGroup();
    }
}

} // namespace

void
Node::setForcedGpuPlacementFallback(const std::string& reason)
{
    std::string before, after;
    {
        std::lock_guard<std::mutex> k(_imp->forcedGpuFallbackMutex);
        if (_imp->forcedGpuPlacementFallback == reason) {
            return;
        }
        before = _imp->forcedGpuPlacementFallback.empty() ? _imp->forcedGpuRuntimeFallback : _imp->forcedGpuPlacementFallback;
        _imp->forcedGpuPlacementFallback = reason;
        after = reason.empty() ? _imp->forcedGpuRuntimeFallback : reason;
    }
    if (before != after) {
        if (!after.empty()) {
            noteForcedGpuFallback(getFullyQualifiedName(), getForcedGpuFallbackText());
        }
        Q_EMIT forcedGpuFallbackChanged();
        notifyEnclosingGroupsOfForcedGpuFallback(*this);
    }
}

void
Node::setForcedGpuRuntimeFallback(const std::string& reason)
{
    std::string before, after;
    {
        std::lock_guard<std::mutex> k(_imp->forcedGpuFallbackMutex);
        if (_imp->forcedGpuRuntimeFallback == reason) {
            return;
        }
        before = _imp->forcedGpuPlacementFallback.empty() ? _imp->forcedGpuRuntimeFallback : _imp->forcedGpuPlacementFallback;
        _imp->forcedGpuRuntimeFallback = reason;
        after = _imp->forcedGpuPlacementFallback.empty() ? reason : _imp->forcedGpuPlacementFallback;
    }
    if (before != after) {
        if (!after.empty()) {
            noteForcedGpuFallback(getFullyQualifiedName(), getForcedGpuFallbackText());
        }
        Q_EMIT forcedGpuFallbackChanged();
        notifyEnclosingGroupsOfForcedGpuFallback(*this);
    }
}

std::string
Node::getForcedGpuFallbackText() const
{
    std::lock_guard<std::mutex> k(_imp->forcedGpuFallbackMutex);
    const std::string& reason = _imp->forcedGpuPlacementFallback.empty() ? _imp->forcedGpuRuntimeFallback : _imp->forcedGpuPlacementFallback;

    return reason.empty() ? std::string() : ("forced GPU, ran CPU: " + reason);
}

void
Node::clearForcedGpuFallbacksUnlessGpu()
{
    if (getEffectiveExecution() != eExecutionGpu) {
        setForcedGpuPlacementFallback(std::string());
        setForcedGpuRuntimeFallback(std::string());
    }
}

void
Node::onSetSupportRenderScaleMaybeSet(int support)
{
    if ( (EffectInstance::SupportsEnum)support == EffectInstance::eSupportsYes ) {
        KnobBoolPtr b = _imp->useFullScaleImagesWhenRenderScaleUnsupported.lock();
        if (b) {
            b->setSecretByDefault(true);
            b->setSecret(true);
        }
    }
}

bool
Node::useScaleOneImagesWhenRenderScaleSupportIsDisabled() const
{
    KnobBoolPtr b =  _imp->useFullScaleImagesWhenRenderScaleUnsupported.lock();

    return b ? b->getValue() : false;
}

void
Node::beginEditKnobs()
{
    _imp->effect->beginEditKnobs();
}

void
Node::setEffect(const EffectInstancePtr& effect)
{
    ////Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    _imp->publishEffect(effect);
    _imp->effect->adoptKnobLifetimes();
    _imp->hostedEffect.store(effect.get(), std::memory_order_release);
    _imp->effect->initializeData();
}

bool
Node::hostsEffect(const EffectInstance* effect) const
{
    return effect && (_imp->hostedEffect.load(std::memory_order_acquire) == effect);
}

bool
Node::hasEffectAttached() const
{
    return _imp->hostedEffect.load(std::memory_order_acquire) != nullptr;
}

EffectInstancePtr
Node::getEffectInstance() const
{
    // Destroying the node swaps the effect out under this mutex while render threads read it.
    return _imp->effectForWorker();
}

std::optional<DataKindEnum>
Node::getOutputDataKindIfKnown() const
{
    if (!_imp->effect) {
        return std::nullopt;
    }
    bool ambiguous = false;
    const DataKindEnum kind = getEffectiveOutputDataKind(&ambiguous);
    if (ambiguous) {
        return std::nullopt;
    }

    return kind;
}

namespace {
std::atomic<U64> downstreamWalkVisits { 0 };

void
countDownstreamWalkVisit()
{
    downstreamWalkVisits.fetch_add(1, std::memory_order_relaxed);
}

// Depth first through the outputs, visiting each node once; stop decides at a node whether to
// collect it and go no further below it. Every edit runs it over everything downstream of it, so
// the visited test is a hash lookup and the outputs are gathered into reused vectors.
template <typename Stop>
void
walkDownstreamUntil(const Node* start,
                    std::unordered_set<const Node*>* visited,
                    Stop stop)
{
    std::vector<NodePtr> outputs;
    std::vector<NodePtr> stack;

    if (!visited->insert(start).second) {
        return;
    }
    countDownstreamWalkVisit();
    if (stop(start)) {
        return;
    }
    start->appendOutputsWithGroupRedirection(&outputs);
    start->appendOffGraphViewers(&outputs);
    stack.insert(stack.end(), outputs.rbegin(), outputs.rend());
    while (!stack.empty()) {
        NodePtr node = std::move(stack.back());
        stack.pop_back();
        assert(node);
        if (!visited->insert(node.get()).second) {
            continue;
        }
        countDownstreamWalkVisit();
        if (stop(node.get())) {
            continue;
        }
        outputs.clear();
        node->appendOutputsWithGroupRedirection(&outputs);
        node->appendOffGraphViewers(&outputs);
        stack.insert(stack.end(), outputs.rbegin(), outputs.rend());
    }
}

thread_local int removalBatchDepth = 0;
thread_local std::unordered_set<const Node*> removalBatchOutputWalkVisited;
thread_local std::unordered_set<const Node*> removalBatchStaleCookWalkVisited;
thread_local std::unordered_set<const Node*> removalBatchViewerWalkVisited;

int pythonDeclarationBatchDepth = 0;
// Each deactivated node with the name its variable was deleted under, and the script deleting all.
std::vector<std::pair<NodePtr, std::string>> pythonDeclarationBatchDeleted;
std::string pythonDeclarationBatchDeletionScript;
std::vector<NodePtr> pythonDeclarationBatchActivated;
// Each node with the userEdited argument of its creation callback.
std::vector<std::pair<NodePtr, bool>> pythonDeclarationBatchCreated;
std::set<std::string> pythonDeclarationBatchRechecked;

// Errors abort a script at the failing line, leaving the lines after it unrun.
bool
runBatchedDeclarationScript(const AppInstancePtr& app,
                            const std::string& script)
{
    if (!appPTR->isBackground()) {
        app->printAutoDeclaredVariable(script);
    }
    std::string err;
    std::string output;
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, &output)) {
        qDebug() << err.c_str();

        return false;
    }

    return true;
}

bool
collectViewer(std::list<ViewerInstance*>* viewers,
              const Node* node)
{
    ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(node->getEffectInstance().get());
    if (viewer) {
        viewers->push_back(viewer);

        return true;
    }

    return false;
}

void
noteEndShownInItsBody(std::vector<const Node*>* ends,
                      const Node* node)
{
    const LoopBlockEnd* block = dynamic_cast<const LoopBlockEnd*>(node->getEffectInstance().get());
    if (block && block->viewersOfTheBodyShowItsOutput()) {
        ends->push_back(node);
    }
}

void
appendViewersOfBodies(const std::vector<const Node*>& ends,
                      std::list<ViewerInstance*>* viewers)
{
    for (const Node* end : ends) {
        ViewerInstance::appendViewersShowingBodyOf(end, viewers);
    }
}
} // anonymous namespace

Node::RemovalBatch::RemovalBatch()
{
    ++removalBatchDepth;
}

Node::RemovalBatch::~RemovalBatch()
{
    if (--removalBatchDepth == 0) {
        removalBatchOutputWalkVisited.clear();
        removalBatchStaleCookWalkVisited.clear();
        removalBatchViewerWalkVisited.clear();
    }
}

Node::PythonDeclarationBatch::PythonDeclarationBatch()
{
    assert(QThread::currentThread() == qApp->thread());
    ++pythonDeclarationBatchDepth;
}

Node::PythonDeclarationBatch::~PythonDeclarationBatch()
{
    assert(QThread::currentThread() == qApp->thread());
    if (--pythonDeclarationBatchDepth == 0) {
        runPendingPythonDeclarations();
    }
}

void
Node::runPendingPythonDeclarations()
{
    std::vector<std::pair<NodePtr, std::string>> deleted;
    deleted.swap(pythonDeclarationBatchDeleted);
    std::string deletionScript;
    deletionScript.swap(pythonDeclarationBatchDeletionScript);
    std::vector<NodePtr> activated;
    activated.swap(pythonDeclarationBatchActivated);
    std::vector<std::pair<NodePtr, bool>> created;
    created.swap(pythonDeclarationBatchCreated);
    {
        // A node whose loading threw before reaching its end was removed from its group.
        std::unordered_set<const Node*> loaded;
        for (const std::pair<NodePtr, bool>& node : created) {
            loaded.insert(node.first.get());
        }
        std::vector<NodePtr> kept;
        kept.reserve(activated.size());
        for (const NodePtr& node : activated) {
            const bool abandoned = node->_imp->pythonDeclarationDeferred && !loaded.count(node.get());
            node->_imp->pythonDeclarationDeferred = false;
            if (!abandoned) {
                kept.push_back(node);
            }
        }
        activated.swap(kept);
    }
    std::set<std::string> rechecked;
    rechecked.swap(pythonDeclarationBatchRechecked);

#ifndef NATRON_RUN_WITHOUT_PYTHON
    // Deleting first: a node deactivated and then activated again in the batch ends up declared.
    if (!deletionScript.empty()) {
        if (!runBatchedDeclarationScript(deleted.front().first->getApp(), deletionScript)) {
            // Each skips a variable the script deleted before failing.
            for (const std::pair<NodePtr, std::string>& node : deleted) {
                node.first->deleteNodeVariableToPython(node.second);
            }
        }
        KnobHelper::moveExpressionFunctionsGeneration();
    }

    if (!activated.empty()) {
        const AppInstancePtr app = activated.front()->getApp();
        for (const NodePtr& node : activated) {
            node->restoreStashedPythonObject();
        }

        // A group's variable is declared before the variables of the nodes inside it, which hang
        // under it, because activate() reaches the group first.
        std::vector<NodePtr> declared;
        std::string variablesScript;
        for (const NodePtr& node : activated) {
            if (node->getScriptName_mt_safe().empty()) {
                continue;
            }
            try {
                variablesScript += node->makeNodeVariableDeclarationScript(node->getFullyQualifiedName());
                declared.push_back(node);
            } catch (const std::exception& e) {
                qDebug() << e.what();
            }
        }
        if (!variablesScript.empty() && !runBatchedDeclarationScript(app, variablesScript)) {
            for (const NodePtr& node : declared) {
                try {
                    node->declareNodeVariableToPython(node->getFullyQualifiedName());
                } catch (const std::exception& e) {
                    qDebug() << e.what();
                }
            }
        }

        // The parameters already on a node's object are read from it, so this follows the script
        // declaring the objects.
        std::vector<NodePtr> withFields;
        std::string fieldsScript;
        for (const NodePtr& node : declared) {
            try {
                fieldsScript += node->makePythonFieldsScript();
                withFields.push_back(node);
            } catch (const std::exception& e) {
                qDebug() << e.what();
            }
        }
        if (!fieldsScript.empty() && !runBatchedDeclarationScript(app, fieldsScript)) {
            for (const NodePtr& node : withFields) {
                try {
                    node->declarePythonFields();
                } catch (const std::exception& e) {
                    qDebug() << e.what();
                }
            }
        }

        for (const NodePtr& node : withFields) {
            try {
                if (node->_imp->curveContext) {
                    node->declareRotoPythonField();
                }
                if (node->_imp->trackContext) {
                    node->declareTrackerPythonField();
                }
            } catch (const std::exception& e) {
                qDebug() << e.what();
            }
        }
        KnobHelper::moveExpressionFunctionsGeneration();
    }
#endif // ifndef NATRON_RUN_WITHOUT_PYTHON

    for (const NodePtr& node : activated) {
        node->restoreKnobsExpressionFunctions();
    }
    if (!rechecked.empty() && !activated.empty()) {
        activated.front()->getApp()->recheckInvalidExpressionsReferencing(rechecked);
    }
    for (const std::pair<NodePtr, bool>& node : created) {
        node.first->_imp->runOnNodeCreatedCB(node.second);
    }
} // Node::runPendingPythonDeclarations

bool
Node::deferPythonDeclarationToBatch()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return false;
#endif
    if ((pythonDeclarationBatchDepth == 0) || (QThread::currentThread() != qApp->thread()) || _imp->nodeCreated || getScriptName_mt_safe().empty() || !_imp->multiInstanceParentName.empty()) {
        return false;
    }
    // A PyPlug's script reads the variables of the nodes it creates as it goes.
    AppInstancePtr app = getApp();
    if (!app || app->isCreatingPythonGroup() || !getPluginPythonModule().empty()) {
        return false;
    }
    _imp->pythonDeclarationDeferred = true;
    pythonDeclarationBatchActivated.push_back(shared_from_this());

    return true;
}

bool
Node::finishCreationInPythonDeclarationBatch(bool userEdited)
{
    if (!_imp->pythonDeclarationDeferred) {
        return false;
    }
    pythonDeclarationBatchCreated.push_back(std::make_pair(shared_from_this(), userEdited));
    if (!getApp()->getProject()->isLoadingProject()) {
        pythonDeclarationBatchRechecked.insert(getScriptName_mt_safe());
    }

    return true;
}

void
Node::hasOutputNodesConnected(std::list<OutputEffectInstance*>* writers) const
{
    std::unordered_set<const Node*> visited;

    // Removing nodes only takes edges away, so what an earlier walk of the batch reached was all
    // reachable before this walk, and the renders of its outputs have been aborted.
    walkDownstreamUntil(this, (removalBatchDepth > 0) ? &removalBatchOutputWalkVisited : &visited, [writers](const Node* node) {
        OutputEffectInstance* writer = dynamic_cast<OutputEffectInstance*>(node->getEffectInstance().get());
        if (writer && writer->isOutput() && !dynamic_cast<GroupOutput*>(writer)) {
            writers->push_back(writer);

            return true;
        }

        return false;
    });
}

void
Node::abortCooksStaleAfterEditDownstream()
{
    // A paint tree's nodes are read through the paint node, below which its outputs are.
    NodePtr start = shared_from_this();
    RotoDrawableItemPtr attachedStroke = getAttachedRotoItem();
    if (attachedStroke) {
        RotoCurveContextPtr context = attachedStroke->getContext();
        NodePtr paintNode = context ? context->getNode() : NodePtr();
        if (!paintNode) {
            return;
        }
        start = paintNode;
    }
    // Only the start is tested, as an edit of a node no render reads applies at once. The walk
    // does not stop at nodes below it that are not marked rendering: a group's inner nodes may
    // render unmarked.
    if (!start->isNodeRendering()) {
        return;
    }
    std::unordered_set<const Node*> visited;
    // A node an earlier walk of the batch reached already heard of an edit at least as old.
    walkDownstreamUntil(start.get(), (removalBatchDepth > 0) ? &removalBatchStaleCookWalkVisited : &visited, [](const Node* node) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (effect) {
            effect->abortCooksStaleAfterEdit();
        }

        return false;
    });
}

namespace {
void
abortCooksStaleAfterEditAt(const Node* node)
{
    const EffectInstancePtr effect = node->getEffectInstance();
    if (effect) {
        effect->abortCooksStaleAfterEdit();
    }
}

// Completes a walk that stopped at the stops: what is below them and was not visited hears of the
// edit too.
void
abortCooksStaleAfterEditBelow(const std::vector<const Node*>& stops,
                              std::unordered_set<const Node*>* visited)
{
    std::vector<NodePtr> below;
    for (const Node* stop : stops) {
        below.clear();
        stop->appendOutputsWithGroupRedirection(&below);
        for (const NodePtr& node : below) {
            walkDownstreamUntil(node.get(), visited, [](const Node* reached) {
                abortCooksStaleAfterEditAt(reached);

                return false;
            });
        }
    }
}
} // anonymous namespace

bool
Node::abortCooksStaleAfterEditFindingOutputs(std::list<OutputEffectInstance*>* outputs)
{
    if ((removalBatchDepth > 0) || isPassThroughGroup() || getAttachedRotoItem()) {
        return false;
    }
    const bool rendering = isNodeRendering();
    std::unordered_set<const Node*> visited;
    std::vector<const Node*> found;
    walkDownstreamUntil(this, &visited, [rendering, outputs, &found](const Node* node) {
        if (rendering) {
            abortCooksStaleAfterEditAt(node);
        }
        OutputEffectInstance* writer = dynamic_cast<OutputEffectInstance*>(node->getEffectInstance().get());
        if (writer && writer->isOutput() && !dynamic_cast<GroupOutput*>(writer)) {
            outputs->push_back(writer);
            found.push_back(node);

            return true;
        }

        return false;
    });
    if (rendering) {
        abortCooksStaleAfterEditBelow(found, &visited);
    }

    return true;
}

bool
Node::couldReachConnectedViewer() const
{
    // A walk downstream of any other node reaches a viewer only through that viewer's inputs, or
    // through a node one shows off the graph.
    return dynamic_cast<ViewerInstance*>(getEffectInstance().get()) || ViewerInstance::isAnyViewerConnected() || _imp->hasOffGraphViewers.load();
}

void
Node::addOffGraphViewer(const NodePtr& viewer)
{
    if (!viewer) {
        return;
    }
    std::lock_guard<std::mutex> k(_imp->offGraphViewersMutex);
    for (const NodeWPtr& registered : _imp->offGraphViewers) {
        if (registered.lock() == viewer) {
            return;
        }
    }
    _imp->offGraphViewers.push_back(viewer);
    _imp->hasOffGraphViewers.store(true);
}

void
Node::removeOffGraphViewer(const Node* viewer)
{
    std::lock_guard<std::mutex> k(_imp->offGraphViewersMutex);
    std::vector<NodeWPtr>& viewers = _imp->offGraphViewers;
    const auto drops = [viewer](const NodeWPtr& registered) {
        const NodePtr node = registered.lock();

        return !node || (node.get() == viewer);
    };
    viewers.erase(std::remove_if(viewers.begin(), viewers.end(), drops), viewers.end());
    _imp->hasOffGraphViewers.store(!viewers.empty());
}

void
Node::appendOffGraphViewers(std::vector<NodePtr>* viewers) const
{
    if (!_imp->hasOffGraphViewers.load()) {
        return;
    }
    std::vector<NodePtr> live;
    {
        std::lock_guard<std::mutex> k(_imp->offGraphViewersMutex);
        for (const NodeWPtr& registered : _imp->offGraphViewers) {
            if (NodePtr node = registered.lock()) {
                live.push_back(std::move(node));
            }
        }
    }
    // A deleted viewer stays alive for its undo, out of the graph.
    for (NodePtr& node : live) {
        if (node->isActivated()) {
            viewers->push_back(std::move(node));
        }
    }
}

void
Node::hasViewersConnected(std::list<ViewerInstance* >* viewers) const
{
    if (!couldReachConnectedViewer()) {
        return;
    }
    std::unordered_set<const Node*> visited;
    std::vector<const Node*> ends;

    walkDownstreamUntil(this, &visited, [viewers, &ends](const Node* node) {
        noteEndShownInItsBody(&ends, node);

        return collectViewer(viewers, node);
    });
    appendViewersOfBodies(ends, viewers);
}

bool
Node::abortViewerRendersForInputEdit(std::list<ViewerInstance*>* viewersDownstream)
{
    // A group or a paint tree's node aborts from other nodes than its viewers are found from, and
    // the walks of a removal batch share what they visited.
    if ((removalBatchDepth > 0) || isPassThroughGroup() || getAttachedRotoItem()) {
        _imp->effect->abortViewerRendersForEdit();

        return false;
    }
    if (deferViewerAbortToCascade(shared_from_this())) {
        return false;
    }
    if (!couldReachConnectedViewer()) {
        abortCooksStaleAfterEditDownstream();

        return true;
    }

    // The renders to abort are those of the viewers hasOutputNodesConnected() reaches, which stops
    // at every output node; hasViewersConnected() also goes on past the other output nodes, so
    // carrying on from them under the same visited set completes it. These walks, with the one on
    // from the viewers, reach every node abortCooksStaleAfterEditDownstream() does.
    const bool rendering = isNodeRendering();
    std::unordered_set<const Node*> visited;
    std::list<ViewerInstance*> toAbort;
    std::vector<const Node*> otherOutputs;
    std::vector<const Node*> viewerNodes;
    walkDownstreamUntil(this, &visited, [rendering, &toAbort, &otherOutputs, &viewerNodes](const Node* node) {
        if (rendering) {
            abortCooksStaleAfterEditAt(node);
        }
        OutputEffectInstance* output = dynamic_cast<OutputEffectInstance*>(node->getEffectInstance().get());
        if (!output || !output->isOutput() || dynamic_cast<GroupOutput*>(output)) {
            return false;
        }
        ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(output);
        if (viewer) {
            toAbort.push_back(viewer);
            viewerNodes.push_back(node);
        } else {
            otherOutputs.push_back(node);
        }

        return true;
    });
    viewersDownstream->insert(viewersDownstream->end(), toAbort.begin(), toAbort.end());
    std::vector<NodePtr> below;
    for (const Node* output : otherOutputs) {
        below.clear();
        output->appendOutputsWithGroupRedirection(&below);
        for (const NodePtr& node : below) {
            walkDownstreamUntil(node.get(), &visited, [rendering, viewersDownstream, &viewerNodes](const Node* reached) {
                if (rendering) {
                    abortCooksStaleAfterEditAt(reached);
                }
                if (collectViewer(viewersDownstream, reached)) {
                    viewerNodes.push_back(reached);

                    return true;
                }

                return false;
            });
        }
    }
    if (rendering) {
        abortCooksStaleAfterEditBelow(viewerNodes, &visited);
    }

    for (ViewerInstance* viewer : toAbort) {
        // Does not wait, as EffectInstance::abortViewerRendersForEdit().
        viewer->getRenderEngine()->abortRenderingAutoRestart();
    }

    return true;
}

void
Node::abortRendersForRemoval(std::vector<NodeWPtr>* viewersToRestart)
{
    abortCooksStaleAfterEditDownstream();
    // getDownstreamOutputs() also goes through a pass-through group's input nodes and from a
    // paint-tree node to its paint node's outputs, which the walk below does not follow, so the
    // writers and viewers only reached that way are found here.
    std::list<ViewerInstance*> viewers;
    _imp->effect->abortWriterRendersReadingThis(&viewers);
    if (couldReachConnectedViewer()) {
        // Removing nodes only takes edges away, so a viewer an earlier walk of the batch reached
        // had its render stopped then.
        std::unordered_set<const Node*> visited;
        std::vector<const Node*> ends;
        walkDownstreamUntil(this, (removalBatchDepth > 0) ? &removalBatchViewerWalkVisited : &visited, [&viewers, &ends](const Node* node) {
            noteEndShownInItsBody(&ends, node);

            return collectViewer(&viewers, node);
        });
        // A viewer of a body node shows the solve, so it reads this node though not below it.
        appendViewersOfBodies(ends, &viewers);
    }
    viewers.sort();
    viewers.unique();
    for (ViewerInstance* viewer : viewers) {
        // Not a stop: a playback goes on with the graph left, as after any other edit.
        if (viewer->getRenderEngine()->abortRenderingAutoRestart()) {
            viewersToRestart->push_back(viewer->getNode());
        }
    }
}

void
Node::getViewersDownstreamOf(const std::list<NodePtr>& nodes,
                             std::list<ViewerInstance*>* viewers)
{
    std::unordered_set<const Node*> visited;
    std::vector<const Node*> ends;

    for (const NodePtr& start : nodes) {
        if (!start->couldReachConnectedViewer()) {
            continue;
        }
        walkDownstreamUntil(start.get(), &visited, [viewers, &ends](const Node* node) {
            noteEndShownInItsBody(&ends, node);

            return collectViewer(viewers, node);
        });
    }
    appendViewersOfBodies(ends, viewers);
}

int
Node::getMajorVersion() const
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if (_imp->pyPlugInfo.isPyPlug) {
            return _imp->pyPlugInfo.pyPlugVersion;
        }
    }
    if (!_imp->plugin) {
        return 0;
    }

    return _imp->plugin->getMajorVersion();
}

int
Node::getMinorVersion() const
{
    ///Thread safe as it never changes
    if (!_imp->plugin) {
        return 0;
    }
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( _imp->pyPlugInfo.isPyPlug ) {
            return 0;
        }
    }

    return _imp->plugin->getMinorVersion();
}




void
Node::clearLastRenderedImage()
{
    _imp->effect->clearLastRenderedImage();
}

/*After this call this node still knows the link to the old inputs/outputs
   but no other node knows this node.*/
void
Node::notifyOutputsOfDeletion()
{
    const AppInstancePtr app = getApp();

    // Closing a project deletes every node, and nothing will read what the outputs would record.
    if (!app || !app->getProject() || app->getProject()->isProjectClosing()) {
        return;
    }
    const std::string name = getFullyQualifiedName();
    for (DeactivatedState::const_iterator it = _imp->deactivatedState.begin(); it != _imp->deactivatedState.end(); ++it) {
        const NodePtr output = it->first.lock();
        const EffectInstancePtr effect = output ? output->getEffectInstance() : EffectInstancePtr();
        if (effect && !output->getRealInput(it->second)) {
            effect->onInputSourceDeleted(it->second, name);
        }
    }
}

int
Node::getInputReconnectedOnDelete() const
{
    int firstNonOptionalInput = -1;
    int firstOptionalInput = -1;
    bool hasOnlyOneInputConnected = false;
    // guiInputs is only written on the main thread.
    for (std::size_t i = 0; i < _imp->guiInputs.size(); ++i) {
        if (!_imp->guiInputs[i].lock()) {
            continue;
        }
        if (!_imp->effect->isInputOptional(i)) {
            if (firstNonOptionalInput == -1) {
                firstNonOptionalInput = (int)i;
                hasOnlyOneInputConnected = true;
            } else {
                hasOnlyOneInputConnected = false;
            }
        } else if (firstOptionalInput == -1) {
            firstOptionalInput = (int)i;
            hasOnlyOneInputConnected = !hasOnlyOneInputConnected;
        }
    }
    if (!hasOnlyOneInputConnected) {
        return -1;
    }

    return (firstNonOptionalInput != -1) ? firstNonOptionalInput : firstOptionalInput;
}

bool
Node::destroyLeavesGraphRunning() const
{
    if (AppManager::isTearingDown() || weak_from_this().expired()) {
        return false;
    }
    const AppInstancePtr app = getApp();
    if (!app || !app->getProject() || app->getProject()->isProjectClosing()) {
        return false;
    }
    for (NodeCollectionPtr collection = getGroup(); collection;) {
        const NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(collection);
        if (!group) {
            break;
        }
        const NodePtr groupNode = group->getNode();
        if (!groupNode || groupNode->isBeingDestroyed()) {
            return false;
        }
        collection = groupNode->getGroup();
    }

    return true;
}

void
Node::deactivate(const std::list<NodePtr> & outputsToDisconnect,
                 bool disconnectAll,
                 bool reconnect,
                 bool hideGui,
                 bool triggerRender,
                 bool unslaveKnobs)
{

    if ( !_imp->effect || !isActivated() ) {
        return;
    }
    // A node whose load threw was never recorded as created nor announced to deletion callbacks.
    if (GraphEditRecorder::isActive() && !_imp->activationPending) {
        GraphEditRecorder::onNodeDeactivating(this);
    }
    _imp->effect->quitBackgroundWork(true);
    OverlayMapFetch::abortAppFetches(_imp->effect->getApp().get(), false, _imp->effect.get());
    //first tell the gui to clear any persistent message linked to this node
    clearPersistentMessage(false);



    bool beingDestroyed;
    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        beingDestroyed = _imp->isBeingDestroyed;
    }

    // A current-frame render can only be asked for on the main thread, and a viewer's own render
    // has nothing to restart into.
    std::vector<NodeWPtr> viewersToRestart;
    const bool restartViewers = qApp && (QThread::currentThread() == qApp->thread()) && !isEffectViewer();
    if (!beingDestroyed) {
        if (restartViewers) {
            abortRendersForRemoval(&viewersToRestart);
        } else {
            _imp->effect->abortAllRendersReadingThis();
        }
        _imp->abortPreview_non_blocking();
    } else if (restartViewers && destroyLeavesGraphRunning()) {
        abortRendersForRemoval(&viewersToRestart);
    }

    NodeCollectionPtr parentCol = getGroup();


    if (unslaveKnobs) {
        ///For all knobs that have listeners, invalidate expressions
        NodeGroup* isParentGroup = dynamic_cast<NodeGroup*>( parentCol.get() );
        // The effect holding a knob that reads this node from outside it and its enclosing group, and
        // its node, or nulls. Both are held through the edit: the effect's last owner may be a render
        // thread, and the effect only weakly references its node, which endChanges() reaches.
        struct OutsideReader {
            EffectInstancePtr effect;
            NodePtr node;
        };
        const auto outsideReader = [this, isParentGroup](const KnobIPtr& listener) -> OutsideReader {
            KnobHolder* holder = 0;
            OutsideReader reader;
            reader.effect = EffectInstance::lockHolder(*listener, &holder);
            if (!reader.effect || (holder == _imp->effect.get()) || (holder == isParentGroup)) {
                return OutsideReader();
            }
            reader.node = reader.effect->getNode();
            if (!reader.node || !reader.node->hostsEffect(reader.effect.get())) {
                return OutsideReader();
            }
            {
                QMutexLocker k(&reader.node->_imp->isBeingDestroyedMutex);
                if (reader.node->_imp->isBeingDestroyed) {
                    return OutsideReader();
                }
            }
            NodeCollectionPtr effectParent = reader.node->getGroup();
            if (!effectParent) {
                return OutsideReader();
            }
            NodeGroup* isEffectParentGroup = dynamic_cast<NodeGroup*>(effectParent.get());
            if (isEffectParentGroup && (isEffectParentGroup == _imp->effect.get())) {
                return OutsideReader();
            }

            return reader;
        };
        std::stringstream missingNode;
        missingNode << tr("Missing node ").toStdString();
        missingNode << getFullyQualifiedName();
        missingNode << ' ';
        missingNode << tr("in expression.").toStdString();

        // Null when called from the destructor, where nothing will bring this node back.
        const NodePtr thisNode = weak_from_this().lock();
        const auto markMissing = [&thisNode, &missingNode](const KnobIPtr& knob, int dim) {
            if (thisNode) {
                knob->setExpressionMissingNode(dim, thisNode, missingNode.str());
            } else {
                knob->setExpressionInvalid(dim, false, missingNode.str());
            }
        };
        KnobsVec  knobs = _imp->effect->getKnobs_mt_safe();
        for (U32 i = 0; i < knobs.size(); ++i) {
            KnobI::ListenerDimsMap listeners;
            knobs[i]->getListeners(listeners);
            for (KnobI::ListenerDimsMap::iterator it = listeners.begin(); it != listeners.end(); ++it) {
                KnobIPtr listener = it->first.lock();
                if (!listener) {
                    continue;
                }
                const OutsideReader reader = outsideReader(listener);
                EffectInstance* isEffect = reader.effect.get();
                if (!isEffect) {
                    continue;
                }

                isEffect->beginChanges();
                for (int dim = 0; dim < listener->getDimension(); ++dim) {
                    std::pair<int, KnobIPtr> master = listener->getMaster(dim);
                    if (master.second == knobs[i]) {
                        listener->unSlave(dim, true);
                    }

                    std::string hasExpr = listener->getExpression(dim);
                    if ( !hasExpr.empty() ) {
                        markMissing(listener, dim);
                    }
                }
                isEffect->endChanges(true);
            }
        }

        // Their cached results were derived from this node's metadata.
        std::list<std::pair<KnobIPtr, int>> metadataReaders;
        getMetadataReaders(&metadataReaders);
        for (std::list<std::pair<KnobIPtr, int>>::const_iterator it = metadataReaders.begin(); it != metadataReaders.end(); ++it) {
            const OutsideReader reader = outsideReader(it->first);
            EffectInstance* isEffect = reader.effect.get();
            if (!isEffect || it->first->getExpression(it->second).empty()) {
                continue;
            }
            isEffect->beginChanges();
            it->first->clearExpressionsResults(it->second);
            markMissing(it->first, it->second);
            isEffect->endChanges(true);
        }
    }

    NodePtr inputToConnectTo;
    if (reconnect) {
        const int bridged = getInputReconnectedOnDelete();
        if (bridged != -1) {
            inputToConnectTo = _imp->effect->isInputOptional(bridged) ? _imp->guiInputs[bridged].lock() : getRealGuiInput(bridged);
        }
    }
    /*Removing this node from the output of all inputs*/
    _imp->deactivatedState.clear();


    std::vector<NodePtr> inputsQueueCopy;
    std::vector<NodePtr> detachedInputs;

    ///For multi-instances, if we deactivate the main instance without hiding the GUI (the default state of the tracker node)
    ///then don't remove it from outputs of the inputs
    if (hideGui || !_imp->isMultiInstance) {
        for (std::size_t i = 0; i < _imp->guiInputs.size(); ++i) {
            NodePtr input = _imp->guiInputs[i].lock();
            if (input) {
                input->disconnectOutput(false, this);
                detachedInputs.push_back(input);
            }
        }
    }


    ///For each output node we remember that the output node  had its input number inputNb connected
    ///to this node
    NodesWList outputsQueueCopy;
    {
        QMutexLocker l(&_imp->outputsMutex);
        outputsQueueCopy = _imp->guiOutputs;
    }


    for (NodesWList::iterator it = outputsQueueCopy.begin(); it != outputsQueueCopy.end(); ++it) {
        NodePtr output = it->lock();
        if (!output) {
            continue;
        }
        bool dc = false;
        if (disconnectAll) {
            dc = true;
        } else {
            for (NodesList::const_iterator found = outputsToDisconnect.begin(); found != outputsToDisconnect.end(); ++found) {
                if (*found == output) {
                    dc = true;
                    break;
                }
            }
        }
        if (dc) {
            int inputNb = output->getInputIndex(this);
            if (inputNb == -1) {
                // A connection queued behind a render is in the GUI inputs only.
                const std::vector<NodeWPtr>& guiInputs = output->getGuiInputs();
                for (std::size_t i = 0; i < guiInputs.size(); ++i) {
                    if (guiInputs[i].lock().get() == this) {
                        inputNb = (int)i;
                        break;
                    }
                }
            }
            if (inputNb != -1) {
                _imp->deactivatedState.insert( make_pair(*it, inputNb) );

                // A link names the one node it follows, so it is orphaned rather than bridged.
                const std::string outputID = output->getPluginID();
                const bool isLink = (outputID == PLUGINID_NATRON_LINK) || (outputID == PLUGINID_NATRON_LOCALLINK);
                if (inputToConnectTo && !isLink) {
                    output->replaceInputInternal(inputToConnectTo, inputNb, false);
                } else {
                    ignore_result( output->disconnectInputInternal(this, false) );
                }
            }
        }
    }

    // An output whose disconnect from this node is queued behind its render has left the GUI
    // outputs but still reads this node through its real input, which would outlive the effect.
    if (disconnectAll) {
        NodesWList remaining;
        {
            QMutexLocker l(&_imp->outputsMutex);
            remaining = _imp->outputs;
            remaining.insert(remaining.end(), _imp->guiOutputs.begin(), _imp->guiOutputs.end());
        }
        for (NodesWList::iterator it = remaining.begin(); it != remaining.end(); ++it) {
            NodePtr output = it->lock();
            if (output && output->dropInputsFromDeactivated(this)) {
                disconnectOutput(false, output.get());
            }
        }
    }

    // Disconnecting an output never invalidates the node it leaves, so without this an input would
    // keep the kind it took from this node's requirement after the node is gone.
    AppInstancePtr detachedApp = getApp();
    if (!detachedInputs.empty() && detachedApp && !detachedApp->getProject()->isProjectClosing()) {
        if ((inputEditBatchDepth > 0) && (QThread::currentThread() == qApp->thread())) {
            for (const NodePtr& input : detachedInputs) {
                if (input->isActivated()) {
                    input->invalidateEffectiveOutputDataKindCache();
                }
            }
        } else {
            std::vector<Node*> starts;
            for (const NodePtr& input : detachedInputs) {
                if (input->isActivated()) {
                    starts.push_back(input.get());
                }
            }
            invalidateEffectiveOutputDataKindCaches(starts);
        }
    }

    // If the effect was doing OpenGL rendering and had context(s) bound, detach them.
    _imp->effect->dettachAllOpenGLContexts();

    ///Free all memory used by the plug-in.

    ///COMMENTED-OUT: Don't do this, the node may still be rendering here since the abort call is not blocking.
    ///_imp->effect->clearPluginMemoryChunks();
    clearLastRenderedImage();

    // A node destroyed without a prior delete, as a graph op or a script does, must still give up
    // its group's slot unless the group is going too. A node whose load threw before announcing it
    // never had one.
    if (parentCol && !_imp->activationPending) {
        if (!beingDestroyed || destroyLeavesGraphRunning()) {
            parentCol->notifyNodeDeactivated(shared_from_this());
        } else {
            parentCol->notifyNodeDestroying(this);
        }
    }

    if (hideGui && !beingDestroyed) {
        Q_EMIT deactivated(triggerRender);
    }
    {
        QMutexLocker l(&_imp->activatedMutex);
        _imp->activated = false;
    }
    if (!beingDestroyed && !getForcedGpuFallbackText().empty()) {
        notifyEnclosingGroupsOfForcedGpuFallback(*this);
    }
    if (AppInstancePtr app = getApp()) {
        app->invalidateNodeKeyframeIndicators();
    }
    {
        NodeCollectionPtr collection = getGroup();
        if (collection) {
            collection->notifyNodeNamesFreed(this);
        }
    }
    LoopEnd::onGraphChanged();
    emitLinksChanged(NodesList());
    if (TemplateNode* isTemplate = dynamic_cast<TemplateNode*>(_imp->effect.get())) {
        isTemplate->onNodeDeactivated();
    }
    if (!beingDestroyed) {
        ViewerProcess::onGraphChanged(getApp());
    }

    ///If the node is a group, deactivate all nodes within the group
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGrp) {
        isGrp->setIsDeactivatingGroup(true);
        NodesList nodes = isGrp->getNodes();
        for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
            (*it)->deactivate(std::list<NodePtr>(), false, false, true, false);
        }
        isGrp->setIsDeactivatingGroup(false);
    }

    ///If the node has children (i.e it is a multi-instance), deactivate its children
    for (NodesWList::iterator it = _imp->children.begin(); it != _imp->children.end(); ++it) {
        it->lock()->deactivate(std::list<NodePtr>(), false, false, true, false);
    }


    AppInstancePtr app = getApp();
    if (app && !app->getProject()->isProjectClosing() && !_imp->activationPending) {
        _imp->runOnNodeDeleteCB();
    }

    if (beingDestroyed) {
        releaseStashedPythonObject();
    } else {
        stashPythonObject();
    }
    if ((pythonDeclarationBatchDepth > 0) && (QThread::currentThread() == qApp->thread())) {
        // The pending declarations are run first, as their scripts are made when they run and would
        // otherwise declare this node again.
        if (!pythonDeclarationBatchActivated.empty()) {
            runPendingPythonDeclarations();
        }
        queueNodeVariableDeletion();
    } else {
        deleteNodeVariableToPython(getFullyQualifiedName());
    }
    _imp->notifyLayerReferencesChanged();
    // Queued, so it renders the graph this removal and the rest of its batch leave.
    for (const NodeWPtr& weak : viewersToRestart) {
        const NodePtr viewerNode = weak.lock();
        ViewerInstance* viewer = viewerNode ? viewerNode->isEffectViewer() : NULL;
        if (viewer && viewerNode->isActivated()) {
            viewer->renderCurrentFrame(true);
        }
    }
} // deactivate

void
Node::queueNodeVariableDeletion()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (getScriptName_mt_safe().empty()) {
        return;
    }
    const std::string nodeName = getFullyQualifiedName();
    const std::string script = makeNodeVariableDeletionScript(nodeName);
    if (script.empty()) {
        return;
    }
    pythonDeclarationBatchDeleted.push_back(std::make_pair(shared_from_this(), nodeName));
    pythonDeclarationBatchDeletionScript += script;
}

namespace {
// A new reference to the object a dotted path names from __main__, or null with no error set.
PyObject*
lookupMainPythonPath(const std::string& path)
{
    PyObject* object = NATRON_PYTHON_NAMESPACE::getMainModule();
    if (!object) {
        return 0;
    }
    Py_INCREF(object);
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t dot = path.find('.', start);
        if (dot == std::string::npos) {
            dot = path.size();
        }
        PyObject* attr = PyObject_GetAttrString(object, path.substr(start, dot - start).c_str());
        Py_DECREF(object);
        if (!attr) {
            PyErr_Clear();

            return 0;
        }
        object = attr;
        start = dot + 1;
    }

    return object;
}
} // anonymous namespace

void
Node::stashPythonObject()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    releaseStashedPythonObject();
    if (getScriptName_mt_safe().empty() || getParentMultiInstance() || (QThread::currentThread() != qApp->thread())) {
        return;
    }
    AppInstancePtr app = getApp();
    if (!app) {
        return;
    }
    const std::string name = getFullyQualifiedName();
    PythonGILLocker pgl;
    _imp->deactivatedPythonObject = lookupMainPythonPath(app->getAppIDString() + "." + name);
    if (_imp->deactivatedPythonObject) {
        _imp->deactivatedPythonObjectName = name;
    }
}

void
Node::restoreStashedPythonObject()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (!_imp->deactivatedPythonObject) {
        return;
    }
    PythonGILLocker pgl;
    PyObject* object = _imp->deactivatedPythonObject;
    _imp->deactivatedPythonObject = nullptr;
    std::string name;
    name.swap(_imp->deactivatedPythonObjectName);
    AppInstancePtr app = getApp();
    if (app && (name == getFullyQualifiedName())) {
        const std::string path = app->getAppIDString() + "." + name;
        const std::size_t dot = path.rfind('.');
        const std::string attrName = path.substr(dot + 1);
        PyObject* parent = lookupMainPythonPath(path.substr(0, dot));
        if (parent && !PyObject_HasAttrString(parent, attrName.c_str())) {
            if (PyObject_SetAttrString(parent, attrName.c_str(), object) != 0) {
                PyErr_Clear();
            }
        }
        Py_XDECREF(parent);
    }
    Py_DECREF(object);
}

void
Node::releaseStashedPythonObject()
{
    if (!_imp->deactivatedPythonObject) {
        return;
    }
    PyObject* object = _imp->deactivatedPythonObject;
    _imp->deactivatedPythonObject = nullptr;
    _imp->deactivatedPythonObjectName.clear();
    if (Py_IsInitialized()) {
        PythonGILLocker pgl;
        Py_DECREF(object);
    }
}

void
Node::redefineKnobsExpressionFunctions()
{
    const EffectInstancePtr effect = getEffectInstance();
    if (!effect) {
        return;
    }
    const KnobsVec& knobs = getKnobs();
    effect->beginChanges();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        for (int d = 0; d < (*it)->getDimension(); ++d) {
            const std::string expression = (*it)->getExpression(d);
            if (expression.empty()) {
                continue;
            }
            try {
                (*it)->restoreExpression(d, expression, (*it)->isExpressionUsingRetVariable(d));
            } catch (const std::exception& e) {
                qDebug() << e.what();
            }
        }
    }
    effect->endChanges();

    const NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(effect);
    if (group) {
        const NodesList children = group->getNodes();
        for (NodesList::const_iterator it = children.begin(); it != children.end(); ++it) {
            (*it)->redefineKnobsExpressionFunctions();
        }
    }
}

void
Node::restoreKnobsExpressionFunctions()
{
    const KnobsVec& knobs = getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        (*it)->restoreExpressionFunctions();
    }
}

void
Node::activate(const std::list<NodePtr> & outputsToRestore,
               bool restoreAll,
               bool triggerRender)
{
    ///Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    if ( !_imp->effect || isActivated() ) {
        return;
    }
    GraphEditRecorder::CreationScope creationScope(this);

    // A refresh from reconnecting an output below would read this node's expressions before they
    // can run: its Python attributes are only declared further down.
    InputEditBatch batch(getApp());

    ///No need to lock, guiInputs is only written to by the main-thread
    NodePtr thisShared = shared_from_this();

    ///for all inputs, reconnect their output to this node
    for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
        NodePtr input = _imp->inputs[i].lock();
        if (input) {
            input->connectOutput(false, thisShared);
            // Reconnecting an output never invalidates the input it rejoins, whose kind may now
            // follow this node's requirement again. The batch above defers the walk to its end.
            input->invalidateEffectiveOutputDataKindCache();
        }
    }


    ///Restore all outputs that was connected to this node
    for (DeactivatedState::iterator it = _imp->deactivatedState.begin();
         it != _imp->deactivatedState.end(); ++it) {
        NodePtr output = it->first.lock();
        if (!output) {
            continue;
        }

        bool restore = false;
        if (restoreAll) {
            restore = true;
        } else {
            for (NodesList::const_iterator found = outputsToRestore.begin(); found != outputsToRestore.end(); ++found) {
                if (*found == output) {
                    restore = true;
                    break;
                }
            }
        }

        if (restore) {
            ///before connecting the outputs to this node, disconnect any link that has been made
            ///between the outputs by the user. This should normally never happen as the undo/redo
            ///stack follow always the same order.
            NodePtr outputHasInput = output->getInput(it->second);
            if (outputHasInput) {
                ignore_result(output->disconnectInput(it->second));
            }

            ///and connect the output to this node
            output->connectInput(thisShared, it->second);
        }
    }

    {
        QMutexLocker l(&_imp->activatedMutex);
        _imp->activated = true; //< flag it true before notifying the GUI because the gui rely on this flag (especially the Viewer)
    }
    if (AppInstancePtr app = getApp()) {
        app->invalidateNodeKeyframeIndicators();
    }
    LoopEnd::onGraphChanged();

    NodeCollectionPtr group = getGroup();
    if (group) {
        group->notifyNodeActivated( shared_from_this() );
    }
    ViewerProcess::onGraphChanged(getApp());
    Q_EMIT activated(triggerRender);
    if (!getForcedGpuFallbackText().empty()) {
        notifyEnclosingGroupsOfForcedGpuFallback(*this);
    }
    emitLinksChanged(NodesList());
    if (TemplateNode* isTemplate = dynamic_cast<TemplateNode*>(_imp->effect.get())) {
        isTemplate->onNodeActivated();
    }

    const bool batchingPython = pythonDeclarationBatchDepth > 0;
    if (batchingPython) {
        pythonDeclarationBatchActivated.push_back(thisShared);
        pythonDeclarationBatchRechecked.insert(getScriptName_mt_safe());
    } else {
        restoreStashedPythonObject();
        declareAllPythonAttributes();
        restoreKnobsExpressionFunctions();
        std::set<std::string> names;
        names.insert(getScriptName_mt_safe());
        getApp()->recheckInvalidExpressionsReferencing(names);
    }

    ///If the node is a group, activate all nodes within the group first
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGrp) {
        isGrp->setIsActivatingGroup(true);
        NodesList nodes = isGrp->getNodes();
        for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
            (*it)->activate(std::list<NodePtr>(), false, false);
        }
        isGrp->setIsActivatingGroup(false);
    }

    ///If the node has children (i.e it is a multi-instance), activate its children
    for (NodesWList::iterator it = _imp->children.begin(); it != _imp->children.end(); ++it) {
        it->lock()->activate(std::list<NodePtr>(), false, false);
    }

    if (batchingPython) {
        pythonDeclarationBatchCreated.push_back(std::make_pair(thisShared, true));
    } else {
        _imp->runOnNodeCreatedCB(true);
    }
    _imp->notifyLayerReferencesChanged();
} // activate





KnobIPtr
Node::getKnobByName(const std::string & name) const
{
    ///MT-safe, never changes
    assert(_imp->knobsInitialized);
    if (!_imp->effect) {
        return KnobIPtr();
    }

    return _imp->effect->getKnobByName(name);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

///output is always RGBA with alpha = 255
template <typename PIX, int maxValue, int srcNComps>
void
renderPreview(const Image& srcImg,
              int* dstWidth,
              int* dstHeight,
              const ProjectColorManagement::DisplayProcessor* processor,
              unsigned int* dstPixels)
{
#if defined(DEBUG) && !defined(DEBUG_NAN)
    // Some plugins generate FP exceptions
    boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
    ///recompute it after the rescaling
    const RectI & srcBounds = srcImg.getBounds();
    double yZoomFactor = *dstHeight / (double)srcBounds.height();
    double xZoomFactor = *dstWidth / (double)srcBounds.width();
    double zoomFactor;

    if (xZoomFactor < yZoomFactor) {
        zoomFactor = xZoomFactor;
        *dstHeight = srcBounds.height() * zoomFactor;
    } else {
        zoomFactor = yZoomFactor;
        *dstWidth = srcBounds.width() * zoomFactor;
    }

    Image::ReadAccess acc = srcImg.getReadRights();

    std::vector<float> scanline((std::size_t)*dstWidth * 4);
    std::vector<char> inBounds((std::size_t)*dstWidth);

    for (int i = 0; i < *dstHeight; ++i) {
        double y = (i - *dstHeight / 2.) / zoomFactor + (srcBounds.y1 + srcBounds.y2) / 2.;
        int yi = std::floor(y + 0.5);
        U32 *dst_pixels = dstPixels + *dstWidth * (*dstHeight - 1 - i);
        const PIX* src_pixels = (const PIX*)acc.pixelAt(srcBounds.x1, yi);
        std::fill(inBounds.begin(), inBounds.end(), 0);
        if (src_pixels) {
            for (int j = 0; j < *dstWidth; ++j) {
                // bilinear interpolation is pointless when downscaling a lot, and this is a preview anyway.
                // just use nearest neighbor
                double x = (j - *dstWidth / 2.) / zoomFactor + (srcBounds.x1 + srcBounds.x2) / 2.;
                int xi = std::floor(x + 0.5) - srcBounds.x1;     // round to nearest
                if ( (xi < 0) || ( xi >= (srcBounds.x2 - srcBounds.x1) ) ) {
                    continue;
                }
                float* px = &scanline[(std::size_t)j * 4];
                const PIX* src = src_pixels + xi * srcNComps;
                if (maxValue == 1) {
                    px[0] = (float)src[0];
                    px[1] = srcNComps < 2 ? px[0] : (float)src[1];
                    px[2] = srcNComps < 3 ? (srcNComps == 1 ? px[0] : 0.f) : (float)src[2];
                } else {
                    px[0] = Color::intToFloat<maxValue + 1>((int)src[0]);
                    px[1] = srcNComps < 2 ? px[0] : Color::intToFloat<maxValue + 1>((int)src[1]);
                    px[2] = srcNComps < 3 ? (srcNComps == 1 ? px[0] : 0.f) : Color::intToFloat<maxValue + 1>((int)src[2]);
                }
                px[3] = 1.f;
                inBounds[j] = 1;
            }
            if (processor) {
                applyViewerDisplayTransform(*processor, &scanline[0], *dstWidth, 1., 0., 1.);
            }
        }
        for (int j = 0; j < *dstWidth; ++j) {
            if (!inBounds[j]) {
#ifndef __NATRON_WIN32__
                dst_pixels[j] = toBGRA(0, 0, 0, 0);
#else
                dst_pixels[j] = toBGRA(0, 0, 0, 255);
#endif
            } else {
                const float* px = &scanline[(std::size_t)j * 4];
                dst_pixels[j] = toBGRA(Color::floatToInt<256>(px[0]),
                                       Color::floatToInt<256>(px[1]),
                                       Color::floatToInt<256>(px[2]),
                                       255);
            }
        }
    }
}     // renderPreview

///output is always RGBA with alpha = 255
template <typename PIX, int maxValue>
void
renderPreviewForDepth(const Image& srcImg,
                      int elemCount,
                      int* dstWidth,
                      int* dstHeight,
                      const ProjectColorManagement::DisplayProcessor* processor,
                      unsigned int* dstPixels)
{
    switch (elemCount) {
    case 0:

        return;
    case 1:
        renderPreview<PIX, maxValue, 1>(srcImg, dstWidth, dstHeight, processor, dstPixels);
        break;
    case 2:
        renderPreview<PIX, maxValue, 2>(srcImg, dstWidth, dstHeight, processor, dstPixels);
        break;
    case 3:
        renderPreview<PIX, maxValue, 3>(srcImg, dstWidth, dstHeight, processor, dstPixels);
        break;
    case 4:
        renderPreview<PIX, maxValue, 4>(srcImg, dstWidth, dstHeight, processor, dstPixels);
        break;
    default:
        break;
    }
}     // renderPreviewForDepth

NATRON_NAMESPACE_ANONYMOUS_EXIT


class ComputingPreviewSetter_RAII
{
    Node::Implementation* _imp;

public:
    ComputingPreviewSetter_RAII(Node::Implementation* imp)
        : _imp(imp)
    {
        _imp->setComputingPreview(true);
    }

    ~ComputingPreviewSetter_RAII()
    {
        _imp->setComputingPreview(false);

        bool mustQuitPreview = _imp->checkForExitPreview();
        Q_UNUSED(mustQuitPreview);
    }
};

bool
Node::makePreviewImage(SequenceTime time,
                       int *width,
                       int *height,
                       unsigned int* buf)
{
    assert(_imp->knobsInitialized);


    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        if (_imp->isBeingDestroyed) {
            return false;
        }
    }

    if ( _imp->checkForExitPreview() ) {
        return false;
    }

    /// prevent 2 previews to occur at the same time since there's only 1 preview instance
    ComputingPreviewSetter_RAII computingPreviewRAII( _imp.get() );
    RectD rod;
    bool isProjectFormat;
    EffectInstance* effect = 0;
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGroup) {
        effect = isGroup->getOutputNode(false)->getEffectInstance().get();
    } else {
        effect = _imp->effect.get();
    }

    if (!_imp->effect) {
        return false;
    }
    if (effect->getNode()->getEffectiveOutputDataKind() == eDataKindNetwork) {
        return false;
    }
    // A group's hash does not cover its inner graph, so the output node's own hash must key its
    // actions cache here.
    U64 nodeHash = effect->getHash();

    effect->getNode()->clearPersistentMessageForPreview();

    StatusEnum stat = effect->getRegionOfDefinition_public(nodeHash, time, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat);
    if ( (stat == eStatusFailed) || rod.isNull() ) {
        return false;
    }
    assert( !rod.isNull() );
    double yZoomFactor = (double)*height / (double)rod.height();
    double xZoomFactor = (double)*width / (double)rod.width();
    double closestPowerOf2X = xZoomFactor >= 1 ? 1 : ipow( 2, (int)-std::ceil( std::log(xZoomFactor) / M_LN2 ) );
    double closestPowerOf2Y = yZoomFactor >= 1 ? 1 : ipow( 2, (int)-std::ceil( std::log(yZoomFactor) / M_LN2 ) );
    int closestPowerOf2 = std::max(closestPowerOf2X, closestPowerOf2Y);
    unsigned int mipmapLevel = std::min(std::log( (double)closestPowerOf2 ) / std::log(2.), 5.);

    const RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);

    const NodeMetadataConstPtr metadata = effect->getMetadata(time, ViewIdx(0));
    const double par = metadata->getPixelAspectRatio(-1);
    const RectI renderWindow = rod.toPixelEnclosing(mipmapLevel, par);

    NodePtr thisNode = shared_from_this();
    RenderingFlagSetter flagIsRendering(thisNode);


    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        const bool isRenderUserInteraction = true;
        const bool isSequentialRender = false;
        AbortableThread* isAbortable = dynamic_cast<AbortableThread*>( QThread::currentThread() );
        if (isAbortable) {
            isAbortable->setAbortInfo( isRenderUserInteraction, abortInfo, thisNode->getEffectInstance() );
        }
        ParallelRenderArgsSetter frameRenderArgs( time,
                                                  ViewIdx(0), //< preview only renders view 0 (left)
                                                  isRenderUserInteraction, //<isRenderUserInteraction
                                                  isSequentialRender, //isSequential
                                                  abortInfo, // abort info
                                                  thisNode, // viewer requester
                                                  0, //texture index
                                                  getApp()->getTimeLine().get(), // timeline
                                                  NodePtr(), //rotoPaint node
                                                  false, // isAnalysis
                                                  true, // isDraft
                                                  RenderStatsPtr() );
        FrameRequestMap request;
        stat = EffectInstance::computeRequestPass(time, ViewIdx(0), mipmapLevel, rod, thisNode, request);
        if (stat == eStatusFailed) {
            return false;
        }

        frameRenderArgs.updateNodesRequest(request);

        std::list<ImageLayerDesc> requestedComps;
        ImageBitDepthEnum depth = metadata->getBitDepth(-1);
        {
            ImageLayerDesc layer, pairedLayer;
            EffectInstance::getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
            requestedComps.push_back(layer);
        }


        // Exceptions are caught because the program can run without a preview,
        // but any exception in renderROI is probably fatal.
        std::map<ImageLayerDesc, ImagePtr> layers;
        try {
            std::unique_ptr<EffectInstance::RenderRoIArgs> renderArgs( new EffectInstance::RenderRoIArgs(time,
                                                                                                           scale,
                                                                                                           mipmapLevel,
                                                                                                           ViewIdx(0), //< preview only renders view 0 (left)
                                                                                                           false,
                                                                                                           renderWindow,
                                                                                                           rod,
                                                                                                           requestedComps, //< preview is always rgb...
                                                                                                           depth,
                                                                                                           false,
                                                                                                           effect,
                                                                                                           eStorageModeRAM /*returnStorage*/,
                                                                                                           time /*callerRenderTime*/) );
            EffectInstance::RenderRoIRetCode retCode;
            retCode = effect->renderRoI(*renderArgs, &layers);
            if (retCode != EffectInstance::eRenderRoIRetCodeOk) {
                return false;
            }
        } catch (...) {
            return false;
        }

        if (layers.empty()) {
            return false;
        }

        const ImagePtr& img = layers.begin()->second;
        const ImageLayerDesc& components = img->getComponents();
        int elemCount = components.getNumComponents();

        ProjectColorManagement::DisplayProcessorPtr processor;
        {
            const ProjectPtr project = getApp()->getProject();
            const ProjectColorManagementPtr colorManagement = project->getColorManagement();
            std::string display, view;
            project->getDefaultDisplayView(&display, &view);
            processor = colorManagement->getDisplayProcessor(project->getWorkingColorSpace(), display, view, std::string());
        }

        switch ( img->getBitDepth() ) {
        case eImageBitDepthByte: {
            renderPreviewForDepth<unsigned char, 255>(*img, elemCount, width, height, processor.get(), buf);
            break;
        }
        case eImageBitDepthShort: {
            renderPreviewForDepth<unsigned short, 65535>(*img, elemCount, width, height, processor.get(), buf);
            break;
        }
        case eImageBitDepthHalf:
            break;
        case eImageBitDepthFloat: {
            renderPreviewForDepth<float, 1>(*img, elemCount, width, height, processor.get(), buf);
            break;
        }
        case eImageBitDepthNone:
            break;
        }
    } // ParallelRenderArgsSetter

    ///Exit of the thread
    appPTR->getAppTLS()->cleanupTLSForThread();

    return true;
} // makePreviewImage

bool
Node::isInputNode() const
{
    ///MT-safe, never changes
    return _imp->effect->isGenerator() && ! _imp->effect->isFilter();
}

bool
Node::isOutputNode() const
{   ///MT-safe, never changes
    return _imp->effect->isOutput();
}

bool
Node::isTerminalOutputNode() const
{
    return _imp->effect->isOutput() && !_imp->effect->servesDownstream();
}

bool
Node::isOpenFXNode() const
{
    ///MT-safe, never changes
    return _imp->effect->isOpenFX();
}

bool
Node::isRotoNode() const
{
    ///Runs only in the main thread (checked by getName())

    ///Crude way to distinguish between Rotoscoping and Rotopainting nodes.
    return getPluginID() == PLUGINID_OFX_ROTO;
}

/**
 * @brief Returns true if the node is a rotopaint node
 **/
bool
Node::isRotoPaintingNode() const
{
    return _imp->effect ? _imp->effect->isRotoPaintNode() : false;
}

ViewerInstance*
Node::isEffectViewer() const
{
    return dynamic_cast<ViewerInstance*>( _imp->effect.get() );
}

NodeGroup*
Node::isEffectGroup() const
{
    return dynamic_cast<NodeGroup*>( _imp->effect.get() );
}

NodeGroup*
Node::isPassThroughGroup() const
{
    NodeGroup* group = isEffectGroup();

    return (group && group->isPassThrough()) ? group : NULL;
}

RotoContextPtr
Node::getRotoContext() const
{
    return _imp->rotoContext;
}

RotoCurveContextPtr
Node::getCurveContext() const
{
    return _imp->curveContext;
}

TrackerContextPtr
Node::getTrackerContext() const
{
    return _imp->trackContext;
}

U64
Node::getRotoAge() const
{
    if (_imp->curveContext) {
        return _imp->curveContext->getAge();
    }

    RotoDrawableItemPtr item = _imp->paintStroke.lock();
    if (item) {
        return item->getContext()->getAge();
    }

    return 0;
}

const KnobsVec &
Node::getKnobs() const
{
    ///MT-safe from EffectInstance::getKnobs()
    return _imp->effect->getKnobs();
}

void
Node::setKnobsFrozen(bool frozen)
{
    ///MT-safe from EffectInstance::setKnobsFrozen
    _imp->effect->setKnobsFrozen(frozen);

    QMutexLocker l(&_imp->inputsMutex);
    for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
        NodePtr input = _imp->inputs[i].lock();
        if (input) {
            input->setKnobsFrozen(frozen);
        }
    }
}

std::string
Node::getPluginIconFilePath() const
{
    if (!_imp->plugin) {
        return std::string();
    }

    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( !_imp->pyPlugInfo.pyPlugIconFilePath.empty() ) {
            return _imp->pyPlugInfo.pyPlugIconFilePath;
        }
    }
    return _imp->plugin->getIconFilePath().toStdString();
}

std::string
Node::getPluginID() const
{
    if (!_imp->plugin) {
        return std::string();
    }

    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( _imp->pyPlugInfo.isPyPlug ) {
            return _imp->pyPlugInfo.pyPlugID;
        }
    }

    return _imp->plugin->getPluginID().toStdString();
}

std::string
Node::getPluginLabel() const
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( !_imp->pyPlugInfo.pyPlugLabel.empty() ) {
            return _imp->pyPlugInfo.pyPlugLabel;
        }
    }

    return _imp->effect->getPluginLabel();
}

std::string
Node::getPluginResourcesPath() const
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( !_imp->pyPlugInfo.pluginPythonModule.empty() ) {
            std::size_t foundSlash = _imp->pyPlugInfo.pluginPythonModule.find_last_of("/");
            if (foundSlash != std::string::npos) {
                return _imp->pyPlugInfo.pluginPythonModule.substr(0, foundSlash);
            }
        }
    }

    return _imp->plugin->getResourcesPath().toStdString();
}

std::string
Node::getPluginDescription() const
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( _imp->pyPlugInfo.isPyPlug ) {
            return _imp->pyPlugInfo.pyPlugDesc;
        }
    }

    return _imp->effect->getPluginDescription();
}

void
Node::getPluginGrouping(std::list<std::string>* grouping) const
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        if ( !_imp->pyPlugInfo.pyPlugGrouping.empty() ) {
            *grouping =  _imp->pyPlugInfo.pyPlugGrouping;
            return;
        }
    }
    _imp->effect->getPluginGrouping(grouping);
}

NodeCategoryEnum
Node::getNodeCategory() const
{
    EffectInstancePtr effect = getEffectInstance();
    if (!effect) {
        return eNodeCategoryOther;
    }

    std::list<std::string> grouping;
    getPluginGrouping(&grouping);

    // Domain categories carry their own colour identity and win over Reader/Writer/Generator:
    // this is what makes DeepWrite (which also sets isWriter()) and DeepRead (which does not)
    // agree on being coloured as Deep, rather than one of them falling through to Writer grey.
    NodeCategoryEnum domainCategory;
    if (domainCategoryFromGrouping(grouping, &domainCategory)) {
        return domainCategory;
    }

    if (effect->isReader()) {
        return eNodeCategoryRead;
    }
    if (effect->isWriter()) {
        return eNodeCategoryWrite;
    }
    if (effect->isGenerator()) {
        return eNodeCategoryGenerator;
    }

    return categoryFromGroupingAndLabel(grouping.empty() ? std::string() : grouping.front(), getPluginLabel());
}

NodeCategoryEnum
Node::categoryForPlugin(const Plugin& plugin)
{
    const QStringList& qgrouping = plugin.getGrouping();
    std::list<std::string> grouping;
    for (QStringList::const_iterator it = qgrouping.begin(); it != qgrouping.end(); ++it) {
        grouping.push_back(it->toStdString());
    }

    NodeCategoryEnum domainCategory;
    if (domainCategoryFromGrouping(grouping, &domainCategory)) {
        return domainCategory;
    }

    if (plugin.isReader()) {
        return eNodeCategoryRead;
    }
    if (plugin.isWriter()) {
        return eNodeCategoryWrite;
    }

    return categoryFromGroupingAndLabel(grouping.empty() ? std::string() : grouping.front(), plugin.getPluginLabel().toStdString());
}

bool
Node::domainCategoryFromGrouping(const std::list<std::string>& grouping,
                                 NodeCategoryEnum* category)
{
    if (grouping.empty()) {
        return false;
    }
    const std::string& major = grouping.front();
    if (major == PLUGIN_GROUP_DEEP) {
        *category = eNodeCategoryDeep;

        return true;
    }
    if (major == PLUGIN_GROUP_VDB || major == PLUGIN_GROUP_PYRO) {
        *category = eNodeCategoryVDB;

        return true;
    }
    if (major == PLUGIN_GROUP_USD) {
        *category = eNodeCategoryUsd3D;

        return true;
    }
    if (major == PLUGIN_GROUP_GEOMETRY_ROOT) {
        *category = eNodeCategoryNative3D;

        return true;
    }
    if (major == PLUGIN_GROUP_PARTICLES) {
        *category = eNodeCategoryNative3D;

        return true;
    }
    if (major == PLUGIN_GROUP_3D) {
        *category = eNodeCategoryNative3D;

        return true;
    }

    return false;
}

// Splits on non-alphanumeric characters, letter/digit transitions and camel case, so that
// "ZBlur", "Roto_Paint2" or "KeyMix" yield whole words a keyword must equal.
static std::vector<std::string>
labelWords(const std::string& label)
{
    std::vector<std::string> words;
    std::string current;
    const std::size_t n = label.size();

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(label[i]);
        if (!std::isalnum(c)) {
            if (!current.empty()) {
                words.push_back(current);
                current.clear();
            }
            continue;
        }
        if (!current.empty()) {
            const unsigned char prev = static_cast<unsigned char>(label[i - 1]);
            const bool lowerToUpper = std::islower(prev) && std::isupper(c);
            const bool acronymEnd = std::isupper(prev) && std::isupper(c) && (i + 1 < n) && std::islower(static_cast<unsigned char>(label[i + 1]));
            const bool digitBoundary = (std::isdigit(prev) != 0) != (std::isdigit(c) != 0);
            if (lowerToUpper || acronymEnd || digitBoundary) {
                words.push_back(current);
                current.clear();
            }
        }
        current.push_back(static_cast<char>(std::tolower(c)));
    }
    if (!current.empty()) {
        words.push_back(current);
    }

    return words;
}

NodeCategoryEnum
Node::categoryFromGroupingAndLabel(const std::string& majorGrouping,
                                   const std::string& label)
{
    if (majorGrouping == PLUGIN_GROUP_COLOR) {
        return eNodeCategoryColor;
    }
    if (majorGrouping == PLUGIN_GROUP_FILTER) {
        return eNodeCategoryFilter;
    }
    if (majorGrouping == PLUGIN_GROUP_CHANNEL) {
        return eNodeCategoryChannel;
    }
    if (majorGrouping == PLUGIN_GROUP_KEYER) {
        return eNodeCategoryKeyer;
    }
    if (majorGrouping == PLUGIN_GROUP_MERGE) {
        return eNodeCategoryMerge;
    }
    if (majorGrouping == PLUGIN_GROUP_PAINT) {
        return eNodeCategoryDraw;
    }
    if (majorGrouping == PLUGIN_GROUP_TIME) {
        return eNodeCategoryTime;
    }
    if (majorGrouping == PLUGIN_GROUP_TRANSFORM) {
        return eNodeCategoryTransform;
    }
    if (majorGrouping == PLUGIN_GROUP_MULTIVIEW) {
        return eNodeCategoryViews;
    }

    // The label is the last signal available for a third-party OFX plugin with an arbitrary
    // grouping string. Earlier entries win, which is why "mix" precedes "key": a KeyMix
    // combines two inputs through a mask, it does not pull a key.
    struct KeywordEntry {
        const char* keyword;
        NodeCategoryEnum category;
    };
    static const KeywordEntry keywordTable[] = {
        { "blur", eNodeCategoryFilter },
        { "defocus", eNodeCategoryFilter },
        { "merge", eNodeCategoryMerge },
        { "over", eNodeCategoryMerge },
        { "plus", eNodeCategoryMerge },
        { "mix", eNodeCategoryMerge },
        { "key", eNodeCategoryKeyer },
        { "keyer", eNodeCategoryKeyer },
        { "grade", eNodeCategoryColor },
        { "color", eNodeCategoryColor },
        { "colour", eNodeCategoryColor },
        { "hue", eNodeCategoryColor },
        { "sat", eNodeCategoryColor },
        { "saturation", eNodeCategoryColor },
        { "transform", eNodeCategoryTransform },
        { "crop", eNodeCategoryTransform },
        { "reformat", eNodeCategoryTransform },
        { "warp", eNodeCategoryTransform },
        { "time", eNodeCategoryTime },
        { "frame", eNodeCategoryTime },
        { "paint", eNodeCategoryDraw },
        { "roto", eNodeCategoryDraw },
        { "draw", eNodeCategoryDraw },
        { "shuffle", eNodeCategoryChannel },
        { "channel", eNodeCategoryChannel },
        { "copy", eNodeCategoryChannel },
    };

    const std::vector<std::string> words = labelWords(label);

    for (std::size_t i = 0; i < sizeof(keywordTable) / sizeof(keywordTable[0]); ++i) {
        if (std::find(words.begin(), words.end(), keywordTable[i].keyword) != words.end()) {
            return keywordTable[i].category;
        }
    }

    return eNodeCategoryOther;
}

std::string
Node::getPyPlugID() const
{
    return _imp->pyPlugInfo.pyPlugID;
}

std::string
Node::getPyPlugLabel() const
{
    return _imp->pyPlugInfo.pyPlugLabel;
}

std::string
Node::getPyPlugDescription() const
{
    return _imp->pyPlugInfo.pyPlugDesc;
}

void
Node::getPyPlugGrouping(std::list<std::string>* grouping) const
{
    *grouping = _imp->pyPlugInfo.pyPlugGrouping;
}


std::string
Node::getPyPlugIconFilePath() const
{
    return _imp->pyPlugInfo.pyPlugIconFilePath;
}

int
Node::getPyPlugMajorVersion() const
{
    return _imp->pyPlugInfo.pyPlugVersion;
}

bool
Node::makePreviewByDefault() const
{
    ///MT-safe, never changes
    assert(_imp->effect);

    return _imp->effect->makePreviewByDefault();
}

void
Node::togglePreview()
{
    ///MT-safe from Knob
    assert(_imp->knobsInitialized);
    KnobBoolPtr b = _imp->previewEnabledKnob.lock();
    if (!b) {
        return;
    }
    b->setValue( !b->getValue() );
}

bool
Node::isPreviewEnabled() const
{
    ///MT-safe from EffectInstance
    if (!_imp->knobsInitialized) {
        qDebug() << "Node::isPreviewEnabled(): knobs not initialized (including previewEnabledKnob)";
    }
    KnobBoolPtr b = _imp->previewEnabledKnob.lock();
    if (!b) {
        return false;
    }

    return b->getValue();
}

bool
Node::hasTemplateDisplayKnob() const
{
    return _imp->templateDisplayKnob.lock() != nullptr;
}

bool
Node::isTemplateDisplayEnabled() const
{
    KnobBoolPtr b = _imp->templateDisplayKnob.lock();

    return b && b->getValue();
}

bool
Node::setTemplateDisplayValue(bool enabled,
                              bool renderViewers)
{
    KnobBoolPtr b = _imp->templateDisplayKnob.lock();
    if (!b || (b->getValue() == enabled)) {
        return false;
    }
    _imp->templateDisplayApplying = true;
    b->setValue(enabled);
    _imp->templateDisplayApplying = false;
    if (renderViewers) {
        renderGeometryViewersOfGroup();
    }

    return true;
}

void
Node::renderGeometryViewersOfGroup()
{
    const ProjectPtr project = getApp() ? getApp()->getProject() : ProjectPtr();
    const NodeCollectionPtr group = getGroup();
    if (!group || !project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    for (const NodePtr& node : group->getNodes()) {
        ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(node->getEffectInstance().get());
        if (viewer && node->isActivated() && (viewer->getActiveInputDataKind() == eDataKindGeometry)) {
            viewer->renderCurrentFrame(true);
        }
    }
}

bool
Node::aborted() const
{
    ///MT-safe from EffectInstance
    assert(_imp->effect);

    return _imp->effect->aborted();
}

bool
Node::message(MessageTypeEnum type,
              const std::string & content) const
{
    ///If the node was aborted, don't transmit any message because we could cause a deadlock
    if ( _imp->effect->aborted() || (!_imp->nodeCreated && _imp->wasCreatedSilently)) {
        std::cerr << getScriptName_mt_safe() << " message: " << content << std::endl;
        return false;
    }

    // See https://github.com/MrKepzie/Natron/issues/1313
    // Messages posted from a separate thread should be logged and not show a pop-up
    if ( QThread::currentThread() != qApp->thread() ) {

        LogEntry::LogEntryColor c;
        if (getColor(&c.r, &c.g, &c.b)) {
            c.colorSet = true;
        }
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8( getLabel_mt_safe().c_str() ), QDateTime::currentDateTime(), QString::fromUtf8( content.c_str() ), false, c);
        if (type == eMessageTypeError) {
            appPTR->showErrorLog();
        }
        return true;
    }

    // Some nodes may be hidden from the user but may still report errors (such that the group is in fact hidden to the user)
    if ( !isPartOfProject() && getGroup() ) {
        NodeGroup* isGroup = dynamic_cast<NodeGroup*>( getGroup().get() );
        if (isGroup) {
            isGroup->message(type, content);
        }
    }

    switch (type) {
    case eMessageTypeInfo:
        Notifications::info(getLabel_mt_safe(), content);

        return true;
    case eMessageTypeWarning:
        Notifications::warning(getLabel_mt_safe(), content);

        return true;
    case eMessageTypeError:
        Notifications::error(getLabel_mt_safe(), content);

        return true;
    case eMessageTypeQuestion:

        return Dialogs::questionDialog(getLabel_mt_safe(), content, false) == eStandardButtonYes;
    default:

        return false;
    }
}

void
Node::setPersistentMessage(MessageTypeEnum type,
                           const std::string & content)
{
    postPersistentMessage(type, content, false, 0, NULL);
}

void
Node::setQuietInfoMessage(const std::string& content)
{
    postPersistentMessage(eMessageTypeInfo, content, false, 0, NULL);
}

bool
Node::forwardedMessageReplacesHeld(MessageTypeEnum forwarded,
                                   bool groupHasMessage,
                                   int groupType)
{
    if ((forwarded != eMessageTypeInfo) || !groupHasMessage) {
        return true;
    }

    return (groupType != (int)eMessageTypeError) && (groupType != (int)eMessageTypeWarning);
}

void
Node::setChannelSelectorMessage(const std::string& content,
                                U64 renderSequence)
{
    postPersistentMessage(eMessageTypeError, content, true, renderSequence, NULL);
}

void
Node::setChannelSelectorMessageFromRender(const std::string& content,
                                          const AbortableRenderInfoPtr& render)
{
    postPersistentMessage(eMessageTypeError, content, true, render ? render->getRenderSequence() : 0, render.get());
}

bool
Node::storePersistentMessage(MessageTypeEnum type,
                             const std::string& content,
                             bool fromChannelSelector,
                             U64 renderSequence,
                             const AbortableRenderInfo* render)
{
    QMutexLocker k(&_imp->persistentMessageMutex);

    if (fromChannelSelector && (renderSequence != 0) && (renderSequence <= _imp->channelSelectorResolvedSequence)) {
        return false;
    }
    if (fromChannelSelector && render && (render->isAborted() || render->isSuperseded())) {
        return false;
    }
    QString mess = QString::fromUtf8(content.c_str());
    if ((mess == _imp->persistentMessage) && ((int)type == _imp->persistentMessageType)) {
        // The same text posted by the other kind of poster keeps the current owner, so a
        // generic message cannot take a channel error out of reach of its clear, nor hand a
        // generic one to it.
        if (fromChannelSelector && _imp->persistentMessageFromChannelSelector) {
            _imp->persistentMessageRenderSequence = std::max(_imp->persistentMessageRenderSequence, renderSequence);
        }

        return false;
    }
    setChannelSelectorOwnership(fromChannelSelector);
    _imp->persistentMessageRenderSequence = fromChannelSelector ? renderSequence : 0;
    _imp->persistentMessageType = (int)type;
    _imp->persistentMessage = mess;

    return true;
}

void
Node::postPersistentMessage(MessageTypeEnum type,
                            const std::string& content,
                            bool fromChannelSelector,
                            U64 renderSequence,
                            const AbortableRenderInfo* render)
{
    // Late messages from detached jobs would otherwise reach a node whose GUI is already gone.
    if (isBeingDestroyed()) {
        return;
    }

    if (!_imp->nodeCreated && _imp->wasCreatedSilently) {
        std::cerr << getScriptName_mt_safe() << " message: " << content << std::endl;
        return;
    }

    if (!appPTR->isBackground()) {
        // Some nodes may be hidden from the user but may still report errors (such that the group is in fact hidden to the user)
        if ( !isPartOfProject() && getGroup() ) {
            NodeGroup* isGroup = dynamic_cast<NodeGroup*>( getGroup().get() );
            NodePtr groupNode = isGroup ? isGroup->getNode() : NodePtr();
            if (groupNode) {
                QString held;
                int heldType = (int)eMessageTypeInfo;
                groupNode->getPersistentMessage(&held, &heldType, false);
                if (forwardedMessageReplacesHeld(type, !held.isEmpty(), heldType)) {
                    isGroup->setPersistentMessage(type, content);
                }
            }
        }

        if (storePersistentMessage(type, content, fromChannelSelector, renderSequence, render)) {
            Q_EMIT persistentMessageChanged();
        }
    } else {
        const bool changed = storePersistentMessage(type, content, fromChannelSelector, renderSequence, render);
        // Renders repeat the same info, which a batch log should show once.
        if (changed || (type != eMessageTypeInfo)) {
            std::cout << "Persistent message: " << content << std::endl;
        }
    }
}

bool
Node::hasPersistentMessage() const
{
    QMutexLocker k(&_imp->persistentMessageMutex);

    return !_imp->persistentMessage.isEmpty();
}

bool
Node::hasAnyPersistentMessage() const
{
    QMutexLocker k(&_imp->persistentMessageMutex);
    return !_imp->persistentMessage.isEmpty();
}

void
Node::getPersistentMessage(QString* message,
                           int* type,
                           bool prefixLabelAndType) const
{
    QMutexLocker k(&_imp->persistentMessageMutex);

    *type = _imp->persistentMessageType;

    if ( prefixLabelAndType && !_imp->persistentMessage.isEmpty() ) {
        message->append( QString::fromUtf8( getLabel_mt_safe().c_str() ) );
        if (*type == eMessageTypeError) {
            message->append( QString::fromUtf8(" error: ") );
        } else if (*type == eMessageTypeWarning) {
            message->append( QString::fromUtf8(" warning: ") );
        }
    }
    message->append(_imp->persistentMessage);
}

void
Node::clearPersistentMessageRecursive(std::list<Node*>& markedNodes)
{
    if ( std::find(markedNodes.begin(), markedNodes.end(), this) != markedNodes.end() ) {
        return;
    }
    markedNodes.push_back(this);
    clearPersistentMessageInternal();

    int nInputs = getNInputs();
    ///No need to lock, guiInputs is only written to by the main-thread
    for (int i = 0; i < nInputs; ++i) {
        NodePtr input = getInput(i);
        if (input) {
            input->clearPersistentMessageRecursive(markedNodes);
        }
    }
}

void
Node::clearPersistentMessageInternal()
{
    bool changed;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        changed = resetPersistentMessage();
    }

    if (changed) {
        Q_EMIT persistentMessageChanged();
    }
}

bool
Node::resetPersistentMessage()
{
    setChannelSelectorOwnership(false);
    _imp->persistentMessageRenderSequence = 0;
    _imp->persistentMessageType = (int)eMessageTypeInfo;
    const bool hadText = !_imp->persistentMessage.isEmpty();
    _imp->persistentMessage.clear();

    return hadText;
}

bool
Node::clearPersistentMessageIfEquals(const std::string& content)
{
    if (!getApp() || content.empty()) {
        return false;
    }
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        if (_imp->persistentMessage != QString::fromUtf8(content.c_str())) {
            return false;
        }
        resetPersistentMessage();
    }
    Q_EMIT persistentMessageChanged();

    return true;
}

void
Node::clearChannelSelectorMessage()
{
    if (!getApp()) {
        return;
    }
    bool changed = false;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        _imp->channelSelectorResolvedSequence = std::max(_imp->channelSelectorResolvedSequence, AbortableRenderInfo::getLatestRenderSequence());
        if (_imp->persistentMessageFromChannelSelector) {
            changed = resetPersistentMessage();
        }
    }

    if (changed) {
        Q_EMIT persistentMessageChanged();
    }
}

void
Node::clearChannelSelectorMessageFromRender(U64 renderSequence,
                                            bool renderAborted)
{
    if (renderAborted || !getApp()) {
        return;
    }
    bool changed = false;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        _imp->channelSelectorResolvedSequence = std::max(_imp->channelSelectorResolvedSequence, renderSequence);
        if (_imp->persistentMessageFromChannelSelector && (renderSequence > _imp->persistentMessageRenderSequence)) {
            changed = resetPersistentMessage();
        }
    }

    if (changed) {
        Q_EMIT persistentMessageChanged();
    }
}

void
Node::refreshChannelSelectorMessageAtTime(double time,
                                          const std::list<ViewIdx>& views)
{
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        if (!_imp->persistentMessageFromChannelSelector || _imp->persistentMessage.isEmpty()) {
            return;
        }
    }
    for (std::list<ViewIdx>::const_iterator it = views.begin(); it != views.end(); ++it) {
        std::string message;
        if (!checkSelectedChannelsPresent(time, *it, &message)) {
            return;
        }
    }
    clearChannelSelectorMessage();
}

void
Node::refreshChannelSelectorMessageAtTime(double time,
                                          ViewIdx view)
{
    refreshChannelSelectorMessageAtTime(time, std::list<ViewIdx>(1, view));
}

void
Node::setChannelSelectorOwnership(bool owned)
{
    if (_imp->persistentMessageFromChannelSelector == owned) {
        return;
    }
    _imp->persistentMessageFromChannelSelector = owned;

    QMutexLocker k(&channelSelectorOwnersMutex);
    if (owned) {
        channelSelectorOwners[this] = weak_from_this();
    } else {
        channelSelectorOwners.erase(this);
    }
}

void
Node::getNodesOwningChannelSelectorMessage(NodesList* nodes)
{
    QMutexLocker k(&channelSelectorOwnersMutex);

    for (std::map<const Node*, NodeWPtr>::const_iterator it = channelSelectorOwners.begin(); it != channelSelectorOwners.end(); ++it) {
        NodePtr node = it->second.lock();
        if (node) {
            nodes->push_back(node);
        }
    }
}

void
Node::clearPersistentMessageForPreview()
{
    if (!getApp()) {
        return;
    }
    bool changed = false;
    {
        QMutexLocker k(&_imp->persistentMessageMutex);
        if (!_imp->persistentMessageFromChannelSelector) {
            changed = resetPersistentMessage();
        }
    }

    if (changed) {
        Q_EMIT persistentMessageChanged();
    }
}

OverlayImageFrameConstPtr
Node::getOverlayImageFrame() const
{
    QMutexLocker l(&_imp->overlayImageFrameMutex);

    return _imp->overlayImageFrame;
}

std::uint64_t
Node::getOverlayImageGeneration() const
{
    QMutexLocker l(&_imp->overlayImageFrameMutex);

    return _imp->overlayImageGeneration;
}

bool
Node::setOverlayImageFrame(const OverlayImageFrameConstPtr& frame,
                           std::uint64_t generation)
{
    QMutexLocker l(&_imp->overlayImageFrameMutex);

    if (generation != _imp->overlayImageGeneration) {
        return false;
    }
    _imp->overlayImageFrame = frame;

    return true;
}

bool
Node::clearOverlayImageFrame()
{
    QMutexLocker l(&_imp->overlayImageFrameMutex);
    const bool hadFrame = (bool)_imp->overlayImageFrame;

    _imp->overlayImageFrame.reset();
    ++_imp->overlayImageGeneration;

    return hadFrame;
}

std::shared_ptr<void>
Node::markOverlayImagePassPending()
{
    const std::shared_ptr<std::atomic<int>> pending = _imp->overlayImagePassesPending;

    ++*pending;

    return std::shared_ptr<void>(nullptr, [pending](void*) { --*pending; });
}

bool
Node::isOverlayImagePassPending() const
{
    return *_imp->overlayImagePassesPending > 0;
}

void
Node::getNodesWithPersistentMessageUpstream(const NodesList& roots,
                                            NodesList* nodes)
{
    std::set<Node*> visited;
    std::list<NodePtr> queue(roots.begin(), roots.end());

    while (!queue.empty()) {
        NodePtr node = queue.front();
        queue.pop_front();
        if (!node || !visited.insert(node.get()).second) {
            continue;
        }
        if (node->hasAnyPersistentMessage()) {
            nodes->push_back(node);
        }
        int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            // The real input keeps a group (which reports errors of hidden nodes) in the walk,
            // the redirected one steps into it or out of a GroupInput.
            queue.push_back(node->getRealInput(i));
            queue.push_back(node->getInput(i));
        }
    }
}

void
Node::clearPersistentMessage(bool recurse)
{
    AppInstancePtr app = getApp();

    if (!app) {
        return;
    }
    if (recurse) {
        std::list<Node*> markedNodes;
        clearPersistentMessageRecursive(markedNodes);
    } else {
        clearPersistentMessageInternal();
    }
}

void
Node::purgeAllInstancesCaches()
{
    ///Only called by the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(_imp->effect);
    _imp->effect->purgeCachesKeepingFileStamps();
    // Native effects leave purgeCaches() empty, and their ActionsCache is keyed by content hash
    // and never dropped on a hash change, so the only thing that empties it is this.
    _imp->effect->clearActionsCache();
    // The paint tree's nodes are not in any node collection.
    RotoContextPtr roto = getRotoContext();
    if (roto) {
        NodesList tree;
        roto->getRotoPaintTreeNodes(&tree);
        for (NodesList::const_iterator it = tree.begin(); it != tree.end(); ++it) {
            const EffectInstancePtr treeEffect = (*it)->getEffectInstance();
            if (treeEffect) {
                treeEffect->purgeCachesKeepingFileStamps();
                treeEffect->clearActionsCache();
            }
        }
    }
}

bool
Node::notifyRenderingStarted()
{
    if ( !getApp() || getApp()->isGuiFrozen() ) {
        return false;
    }

    timeval now;

    gettimeofday(&now, 0);


    QMutexLocker l(&_imp->lastRenderStartedMutex);
    double t =  now.tv_sec  - _imp->lastRenderStartedSlotCallTime.tv_sec +
               (now.tv_usec - _imp->lastRenderStartedSlotCallTime.tv_usec) * 1e-6f;

    if ( (t > NATRON_RENDER_GRAPHS_HINTS_REFRESH_RATE_SECONDS) || (_imp->renderStartedCounter == 0) ) {
        _imp->lastRenderStartedSlotCallTime = now;
        ++_imp->renderStartedCounter;


        l.unlock();

        Q_EMIT renderingStarted();

        return true;
    }

    return false;
}

void
Node::notifyRenderingEnded()
{
    {
        QMutexLocker l(&_imp->lastRenderStartedMutex);
        --_imp->renderStartedCounter;
    }
    Q_EMIT renderingEnded();
}

int
Node::getIsNodeRenderingCounter() const
{
    QMutexLocker l(&_imp->lastRenderStartedMutex);

    return _imp->renderStartedCounter;
}

void
Node::noteExecution(ExecutionDeviceEnum device,
                    int count)
{
    if (count <= 0) {
        return;
    }
    if (_imp->executionCounts[device].fetch_add(count) == 0) {
        Q_EMIT executionCountChanged();
    }
}

int
Node::takeExecutionCount(ExecutionDeviceEnum device)
{
    return _imp->executionCounts[device].exchange(0);
}

void
Node::noteInputExecution(int inputNb)
{
    const Node::Implementation::InputExecutionCounts* counts = _imp->inputExecutionCounts.load(std::memory_order_acquire);
    if (!counts || (inputNb < 0) || (inputNb >= counts->size)) {
        return;
    }
    if (counts->counts[inputNb].fetch_add(1) == 0) {
        Q_EMIT inputExecutionCountChanged();
    }
}

int
Node::takeInputExecutionCount(int inputNb)
{
    const Node::Implementation::InputExecutionCounts* counts = _imp->inputExecutionCounts.load(std::memory_order_acquire);
    if (!counts || (inputNb < 0) || (inputNb >= counts->size)) {
        return 0;
    }

    return counts->counts[inputNb].exchange(0);
}

void
Node::stampFreshOutput(std::uint64_t key) const
{
    _imp->freshOutputStamps[key % Node::Implementation::kFreshOutputSlots].store(key, std::memory_order_release);
}

bool
Node::hasFreshOutputStamp(std::uint64_t key) const
{
    return _imp->freshOutputStamps[key % Node::Implementation::kFreshOutputSlots].load(std::memory_order_acquire) == key;
}

void
Node::setOutputFilesForWriter(const std::string & pattern)
{
    assert(_imp->effect);
    _imp->effect->setOutputFilesForWriter(pattern);
}

void
Node::registerPluginMemory(size_t nBytes)
{
    {
        QMutexLocker l(&_imp->memoryUsedMutex);
        _imp->pluginInstanceMemoryUsed += nBytes;
    }
    Q_EMIT pluginMemoryUsageChanged(nBytes);
}

void
Node::unregisterPluginMemory(size_t nBytes)
{
    {
        QMutexLocker l(&_imp->memoryUsedMutex);
        _imp->pluginInstanceMemoryUsed -= nBytes;
    }
    Q_EMIT pluginMemoryUsageChanged(-nBytes);
}

QMutex &
Node::getRenderInstancesSharedMutex()
{
    return _imp->renderInstancesSharedMutex;
}

static void
refreshPreviewsRecursivelyUpstreamInternal(double time,
                                           Node* node,
                                           std::unordered_set<Node*>& marked)
{
    if (!marked.insert(node).second) {
        return;
    }

    if ( node->isPreviewEnabled() ) {
        node->refreshPreviewImage( time );
    }

    std::vector<NodeWPtr> inputs = node->getInputs_copy();

    for (std::size_t i = 0; i < inputs.size(); ++i) {
        NodePtr input = inputs[i].lock();
        if (input) {
            refreshPreviewsRecursivelyUpstreamInternal(time, input.get(), marked);
        }
    }
}

void
Node::refreshPreviewsRecursivelyUpstream(double time)
{
    std::unordered_set<Node*> marked;

    refreshPreviewsRecursivelyUpstreamInternal(time, this, marked);
}

// The set is shared by the whole walk: a node below several paths is visited once, where a set per
// call made the walk exponential in the number of merges below an edit.
static void
refreshPreviewsRecursivelyDownstreamInternal(double time,
                                             Node* node,
                                             std::unordered_set<Node*>& marked)
{
    if (!node->getNodeGui() || !marked.insert(node).second) {
        return;
    }
    countDownstreamWalkVisit();

    if ( node->isPreviewEnabled() ) {
        node->refreshPreviewImage( time );
    }

    NodesWList outputs;
    node->getOutputs_mt_safe(outputs);
    for (NodesWList::iterator it = outputs.begin(); it != outputs.end(); ++it) {
        NodePtr output = it->lock();
        if (output) {
            refreshPreviewsRecursivelyDownstreamInternal(time, output.get(), marked);
        }
    }
}

void
Node::refreshPreviewsRecursivelyDownstream(double time)
{
    std::unordered_set<Node*> marked;
    refreshPreviewsRecursivelyDownstreamInternal(time, this, marked);
}

namespace {
// Main thread only, like the batches above.
int valueChangeCascadeDepth = 0;
std::vector<NodeWPtr> valueChangeCascadeAborts;
std::vector<NodeWPtr> valueChangeCascadeInputRelatedRefreshes;

struct CascadeEvaluation {
    NodeWPtr node;
    bool significant;
    double time;
};
std::vector<CascadeEvaluation> valueChangeCascadeEvaluations;

bool
valueChangeCascadeOpenHere()
{
    return (QThread::currentThread() == qApp->thread()) && (valueChangeCascadeDepth > 0);
}

std::vector<NodePtr>
lockEachOnce(const std::vector<NodeWPtr>& nodes)
{
    std::vector<NodePtr> ret;
    std::unordered_set<const Node*> seen;
    for (const NodeWPtr& weak : nodes) {
        NodePtr node = weak.lock();
        if (node && seen.insert(node.get()).second) {
            ret.push_back(node);
        }
    }

    return ret;
}
} // anonymous namespace

Node::ValueChangeCascade::ValueChangeCascade()
    : _active(QThread::currentThread() == qApp->thread())
{
    if (_active) {
        ++valueChangeCascadeDepth;
    }
}

Node::ValueChangeCascade::~ValueChangeCascade()
{
    if (!_active || (--valueChangeCascadeDepth > 0)) {
        return;
    }
    // Taken before any of it runs: what it runs may change values again, in a cascade of its own.
    std::vector<NodeWPtr> abortsWeak;
    std::vector<NodeWPtr> refreshesWeak;
    std::vector<CascadeEvaluation> evaluationsWeak;
    abortsWeak.swap(valueChangeCascadeAborts);
    refreshesWeak.swap(valueChangeCascadeInputRelatedRefreshes);
    evaluationsWeak.swap(valueChangeCascadeEvaluations);

    // In the order a single change does them: abort, input-related data, viewers, previews.
    const std::vector<NodePtr> aborts = lockEachOnce(abortsWeak);
    if (!aborts.empty()) {
        // Nothing is connected between these walks, so sharing what they visited hides no output.
        RemovalBatch shareVisited;
        for (const NodePtr& node : aborts) {
            EffectInstancePtr effect = node->getEffectInstance();
            if (effect) {
                effect->abortViewerRendersForEdit();
            }
        }
    }

    const std::vector<NodePtr> refreshes = lockEachOnce(refreshesWeak);
    if (!refreshes.empty()) {
        refreshShownDownstreamInputRelatedData(refreshes);
    }

    std::vector<std::pair<NodePtr, double>> significant;
    std::vector<NodePtr> insignificant;
    {
        std::unordered_map<const Node*, std::size_t> index;
        std::vector<std::pair<NodePtr, CascadeEvaluation>> merged;
        for (const CascadeEvaluation& evaluation : evaluationsWeak) {
            NodePtr node = evaluation.node.lock();
            if (!node) {
                continue;
            }
            std::unordered_map<const Node*, std::size_t>::iterator found = index.find(node.get());
            if (found == index.end()) {
                index[node.get()] = merged.size();
                merged.emplace_back(node, evaluation);
            } else if (evaluation.significant && !merged[found->second].second.significant) {
                merged[found->second].second = evaluation;
            }
        }
        for (const std::pair<NodePtr, CascadeEvaluation>& entry : merged) {
            if (entry.second.significant) {
                significant.emplace_back(entry.first, entry.second.time);
            } else {
                insignificant.push_back(entry.first);
            }
        }
    }

    // A viewer reached from a significant change is rendered, which also redraws it, so the walk
    // from the others shares what that one visited.
    std::list<ViewerInstance*> toRender;
    std::list<ViewerInstance*> toRedraw;
    std::unordered_set<const Node*> visited;
    for (const std::pair<NodePtr, double>& entry : significant) {
        if (!entry.first->couldReachConnectedViewer()) {
            continue;
        }
        walkDownstreamUntil(entry.first.get(), &visited, [&toRender](const Node* node) {
            return collectViewer(&toRender, node);
        });
    }
    for (const NodePtr& node : insignificant) {
        if (!node->couldReachConnectedViewer()) {
            continue;
        }
        walkDownstreamUntil(node.get(), &visited, [&toRedraw](const Node* reached) {
            return collectViewer(&toRedraw, reached);
        });
    }
    for (ViewerInstance* viewer : toRender) {
        viewer->renderCurrentFrame(true);
    }
    for (ViewerInstance* viewer : toRedraw) {
        viewer->redrawViewer();
    }

    std::unordered_set<Node*> previewsMarked;
    for (const std::pair<NodePtr, double>& entry : significant) {
        refreshPreviewsRecursivelyDownstreamInternal(entry.second, entry.first.get(), previewsMarked);
    }
} // Node::ValueChangeCascade::~ValueChangeCascade

bool
Node::deferViewerAbortToCascade(const NodePtr& node)
{
    if (!node || !valueChangeCascadeOpenHere()) {
        return false;
    }
    valueChangeCascadeAborts.push_back(node);

    return true;
}

bool
Node::deferEvaluationToCascade(const NodePtr& node,
                               bool isSignificant,
                               double time)
{
    if (!node || !valueChangeCascadeOpenHere()) {
        return false;
    }
    CascadeEvaluation evaluation;
    evaluation.node = node;
    evaluation.significant = isSignificant;
    evaluation.time = time;
    valueChangeCascadeEvaluations.push_back(evaluation);

    return true;
}

U64
Node::getDownstreamWalkVisitCount()
{
    return downstreamWalkVisits.load();
}

void
Node::onKnobSlaved(const KnobIPtr& slave,
                   const KnobIPtr& master,
                   int dimension,
                   bool isSlave,
                   bool isExpression)
{
    KnobHolder* const masterHolder = master->getHolder();
    // A roto item's knobs have no holder; they link to the node of the item they belong to.
    const std::shared_ptr<KnobItemOwner> masterItem = masterHolder ? std::shared_ptr<KnobItemOwner>() : KnobHelper::getItemOwner(master.get());
    assert(!isSlave || masterHolder || masterItem);

    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(masterHolder);
    NodePtr parentNode;
    if (isEffect) {
        parentNode = isEffect->getNode();
    } else if (TrackMarker* isMarker = dynamic_cast<TrackMarker*>(masterHolder)) {
        parentNode = isMarker->getContext()->getNode();
    } else if (masterItem) {
        parentNode = masterItem->getItemNode();
    }

    const KnobLinkKindEnum kind = isExpression ? eKnobLinkKindExpression : eKnobLinkKindSlave;
    bool changed = false;
    {
        QMutexLocker l(&_imp->nodeLinksMutex);
        KnobLinkList::iterator found = _imp->nodeLinks.end();
        for (KnobLinkList::iterator it = _imp->nodeLinks.begin(); it != _imp->nodeLinks.end(); ++it) {
            if ((it->kind == kind) && (it->dimension == dimension) && (it->slave.lock() == slave) && (it->master.lock() == master)) {
                found = it;
                break;
            }
        }

        if (isSlave && (found == _imp->nodeLinks.end())) {
            KnobLink link;
            link.masterNode = parentNode;
            link.slave = slave;
            link.master = master;
            link.dimension = dimension;
            link.kind = kind;
            _imp->nodeLinks.push_back(link);
            changed = true;
        } else if (!isSlave && (found != _imp->nodeLinks.end())) {
            _imp->nodeLinks.erase(found);
            changed = true;
        }
    }
    if (changed) {
        refreshDerivedPanelVisibilityRegistration();
    }
    if (changed && !deferLinksChangedToInputEditBatch(this, false)) {
        Q_EMIT knobsLinksChanged();
    }
} // onKnobSlaved

void
Node::getKnobsLinks(std::list<Node::KnobLink> & links) const
{
    {
        QMutexLocker l(&_imp->nodeLinksMutex);

        links = _imp->nodeLinks;
    }

    EffectInstancePtr effect = _imp->effect;
    if (!effect) {
        return;
    }
    const KnobsVec& knobs = effect->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        std::vector<KnobLinkedDimension> linked = (*it)->getLinkedKnobs();
        for (std::vector<KnobLinkedDimension>::const_iterator l = linked.begin(); l != linked.end(); ++l) {
            NodePtr node;
            KnobHolder* holder = l->knob->getHolder();
            if (EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder)) {
                node = isEffect->getNode();
            } else if (TrackMarker* isMarker = dynamic_cast<TrackMarker*>(holder)) {
                node = isMarker->getContext()->getNode();
            }
            if (!node || !node->isActivated()) {
                continue;
            }
            KnobLink link;
            link.slave = *it;
            link.master = l->knob;
            link.masterNode = node;
            link.dimension = l->dimension;
            link.kind = eKnobLinkKindLinkGroup;
            links.push_back(link);
        }
    }
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(it->get());
        if (!helper) {
            continue;
        }
        for (int d = 0; d < helper->getDimension(); ++d) {
            std::list<NodePtr> sources;
            helper->getCurveNetReads(d, &sources);
            for (std::list<NodePtr>::const_iterator source = sources.begin(); source != sources.end(); ++source) {
                KnobLink link;
                link.slave = *it;
                link.masterNode = *source;
                link.dimension = d;
                link.kind = eKnobLinkKindCurveNetRead;
                links.push_back(link);
            }
        }
    }
}

void
Node::onKnobCurveNetReadsChanged()
{
    for (NodePtr node = weak_from_this().lock(); node;) {
        if (!deferLinksChangedToInputEditBatch(node.get(), false)) {
            Q_EMIT node->knobsLinksChanged();
        }
        const NodeGroupPtr enclosing = std::dynamic_pointer_cast<NodeGroup>(node->getGroup());
        node = enclosing ? enclosing->getNode() : NodePtr();
    }
}

static bool
isLinkedNodeKnob(const KnobIPtr& knob)
{
    if (!knob->isDeclaredByPlugin() && !knob->isUserKnob()) {
        return false;
    }

    return !dynamic_cast<KnobButton*>(knob.get()) && !dynamic_cast<KnobPage*>(knob.get()) && !dynamic_cast<KnobGroup*>(knob.get()) && !dynamic_cast<KnobSeparator*>(knob.get());
}

bool
Node::canPluginBeLinkedNode(const std::string& pluginID)
{
    return pluginID != PLUGINID_NATRON_VIEWER;
}

bool
Node::canBeLinkedNode() const
{
    return getEffectInstance() && !isEffectViewer() && canPluginBeLinkedNode(getPluginID()) && !isMultiInstance() && !getParentMultiInstance();
}

bool
Node::linkAllKnobsTo(const NodePtr& other)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!other || (other.get() == this) || !canBeLinkedNode() || !other->canBeLinkedNode() || (getPluginID() != other->getPluginID())) {
        return false;
    }

    // Groups this node leaves by joining other's ones must notify their remaining members too.
    NodesList previouslyLinked;
    collectLinkedNodes(false, false, &previouslyLinked);

    bool linked = false;
    const KnobsVec& otherKnobs = other->getEffectInstance()->getKnobs();
    _imp->effect->beginChanges();
    for (KnobsVec::const_iterator it = otherKnobs.begin(); it != otherKnobs.end(); ++it) {
        if (!isLinkedNodeKnob(*it)) {
            continue;
        }
        KnobIPtr thisKnob = _imp->effect->getKnobByName((*it)->getName());
        if (!thisKnob || !thisKnob->linkTo(-1, *it, -1)) {
            continue;
        }
        // linkTo(-1, other, -1) linked the dimensions both knobs have one-to-one. A Paste Link group that
        // either knob was already in is joined, not taken over: only these two members become node links.
        const int nDims = std::min(thisKnob->getDimension(), (*it)->getDimension());
        for (int i = 0; i < nDims; ++i) {
            KnobLinkGroupPtr group = thisKnob->getLinkGroup(i);
            if (group && (group == (*it)->getLinkGroup(i))) {
                group->setMemberNodeLink(thisKnob.get(), i, true);
                group->setMemberNodeLink(it->get(), i, true);
            }
        }
        linked = true;
    }
    _imp->effect->endChanges();

    if (linked) {
        emitLinksChanged(previouslyLinked);
    }

    return linked;
}

bool
Node::unlinkAllKnobs(KnobsVec* unlinkedKnobs)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!_imp->effect) {
        return false;
    }

    NodesList previouslyLinked;
    collectLinkedNodes(false, false, &previouslyLinked);

    bool unlinked = false;
    const KnobsVec& knobs = _imp->effect->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ((*it)->unlinkFromGroups()) {
            unlinked = true;
            if (unlinkedKnobs) {
                unlinkedKnobs->push_back(*it);
            }
        }
    }

    if (unlinked) {
        emitLinksChanged(previouslyLinked);
    }

    return unlinked;
}

bool
Node::relinkKnobs(const KnobsVec& knobs)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!_imp->effect) {
        return false;
    }

    bool relinked = false;
    _imp->effect->beginChanges();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ((*it)->getHolder() == _imp->effect.get() && (*it)->relinkToGroups()) {
            relinked = true;
        }
    }
    _imp->effect->endChanges();

    if (relinked) {
        emitLinksChanged(NodesList());
    }

    return relinked;
}

bool
Node::isLinkedNode() const
{
    NodesList nodes;

    collectLinkedNodes(true, true, &nodes);

    return !nodes.empty();
}

void
Node::getLinkedNodes(NodesList* nodes) const
{
    collectLinkedNodes(true, true, nodes);
}

void
Node::getKnobLinkedNodes(NodesList* nodes) const
{
    collectLinkedNodes(false, true, nodes);
}

void
Node::collectLinkedNodes(bool nodeLinksOnly,
                         bool activeOnly,
                         NodesList* nodes) const
{
    EffectInstancePtr effect = _imp->effect;
    if (!effect) {
        return;
    }

    const KnobsVec& knobs = effect->getKnobs();
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        std::vector<KnobLinkedDimension> linked = (*it)->getLinkedKnobs();
        for (std::vector<KnobLinkedDimension>::const_iterator l = linked.begin(); l != linked.end(); ++l) {
            if (nodeLinksOnly) {
                KnobLinkGroupPtr group = (*it)->getLinkGroup(l->dimension);
                if (!group || !group->isMemberNodeLink(it->get(), l->dimension) || !group->isMemberNodeLink(l->knob.get(), l->otherDimension)) {
                    continue;
                }
            }
            NodePtr node;
            KnobHolder* holder = l->knob->getHolder();
            if (EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder)) {
                node = isEffect->getNode();
            } else if (TrackMarker* isMarker = dynamic_cast<TrackMarker*>(holder)) {
                node = isMarker->getContext()->getNode();
            }
            if (!node || (node.get() == this) || (activeOnly && !node->isActivated())) {
                continue;
            }
            if (std::find(nodes->begin(), nodes->end(), node) == nodes->end()) {
                nodes->push_back(node);
            }
        }
    }
}

void
Node::emitLinksChanged(const NodesList& alsoNotify)
{
    NodesList nodes = alsoNotify;

    collectLinkedNodes(false, false, &nodes);
    if (!deferLinksChangedToInputEditBatch(this, true)) {
        Q_EMIT linksChanged();
    }
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((it->get() != this) && !deferLinksChangedToInputEditBatch(it->get(), true)) {
            Q_EMIT(*it)->linksChanged();
        }
    }
}

ImageLayerDesc
Node::findClosestInList(const ImageLayerDesc& comp,
                        const std::list<ImageLayerDesc>& components,
                        bool multiPlanar)
{
    if ( components.empty() ) {
        return ImageLayerDesc::getNoneComponents();
    }

    // A colour layout the clip lacks goes to the narrowest supported layout holding all of its
    // channels, so none is dropped: Alpha on an RGB/RGBA clip is RGBA, not RGB.
    if (comp.isColorLayer() && (comp.getNumComponents() > 0)) {
        const std::bitset<4> storageBits = ImageLayerDesc::colorStorageBits(comp);
        bool exactMatch = false;
        std::list<ImageLayerDesc>::const_iterator covering = components.end();
        for (std::list<ImageLayerDesc>::const_iterator it = components.begin(); it != components.end(); ++it) {
            if (it->getNumComponents() == comp.getNumComponents()) {
                exactMatch = true;
                break;
            }
            if (!it->isColorLayer() || (storageBits & ~ImageLayerDesc::colorStorageBits(*it)).any()) {
                continue;
            }
            if ((covering == components.end()) || (it->getNumComponents() < covering->getNumComponents())) {
                covering = it;
            }
        }
        if (!exactMatch && (covering != components.end())) {
            return *covering;
        }
    }

    std::list<ImageLayerDesc>::const_iterator closestComp = components.end();
    for (std::list<ImageLayerDesc>::const_iterator it = components.begin(); it != components.end(); ++it) {
        if ( closestComp == components.end() ) {
            if ( multiPlanar && ( it->getNumComponents() == comp.getNumComponents() ) ) {
                return comp;
            }
            closestComp = it;
        } else {
            if ( it->getNumComponents() == comp.getNumComponents() ) {
                if (multiPlanar) {
                    return comp;
                }
                closestComp = it;
                break;
            } else {
                int diff = it->getNumComponents() - comp.getNumComponents();
                int diffSoFar = closestComp->getNumComponents() - comp.getNumComponents();
                if ( (diff > 0) && (diff < diffSoFar) ) {
                    closestComp = it;
                }
            }
        }
    }
    if ( closestComp == components.end() ) {
        return ImageLayerDesc::getNoneComponents();
    }

    return *closestComp;
}

ImageLayerDesc
Node::findClosestSupportedComponents(int inputNb,
                                     const ImageLayerDesc& comp) const
{
    // Searched in place: this runs for every input of every node each frame, and the lists are
    // only replaced, under the same lock, when the inputs are initialized.
    const bool multiPlanar = _imp->effect->isMultiPlanar();
    QMutexLocker l(&_imp->inputsMutex);

    if (inputNb >= 0) {
        assert(inputNb < (int)_imp->inputsComponents.size());

        return findClosestInList(comp, _imp->inputsComponents[inputNb], multiPlanar);
    }
    assert(inputNb == -1);

    return findClosestInList(comp, _imp->outputComponents, multiPlanar);
}

int
Node::isMaskChannelKnob(const KnobI* knob) const
{
    for (std::map<int, MaskSelector >::const_iterator it = _imp->maskSelectors.begin(); it != _imp->maskSelectors.end(); ++it) {
        if (it->second.channel.lock().get() == knob) {
            return it->first;
        }
    }

    return -1;
}

KnobBoolPtr
Node::getMaskEnabledKnob(int inputNb) const
{
    std::map<int, MaskSelector>::const_iterator it = _imp->maskSelectors.find(inputNb);

    return (it != _imp->maskSelectors.end()) ? it->second.enabled.lock() : KnobBoolPtr();
}

bool
Node::isMaskEnabled(int inputNb) const
{
    std::map<int, MaskSelector >::const_iterator it = _imp->maskSelectors.find(inputNb);

    if ( it != _imp->maskSelectors.end() ) {
        return it->second.enabled.lock()->getValue();
    } else {
        return true;
    }
}

bool
Node::checkSelectedChannelsPresent(std::string* message) const
{
    AppInstancePtr app = getApp();
    const double time = app ? app->getTimeLine()->currentFrame() : 0.;

    return checkSelectedChannelsPresent(time, ViewIdx(0), message);
}

bool
Node::checkSelectedChannelsPresent(double time,
                                   ViewIdx view,
                                   std::string* message) const
{
    for (std::map<int, MaskSelector>::const_iterator it = _imp->maskSelectors.begin(); it != _imp->maskSelectors.end(); ++it) {
        int inputNb = it->first;
        if (!getInput(inputNb)) {
            continue;
        }
        if (!isMaskEnabled(inputNb)) {
            continue;
        }
        KnobChannelSelectPtr channel = it->second.channel.lock();
        if (!channel || channel->isNone()) {
            continue;
        }
        std::list<ImageLayerDesc> present;
        listLayersForKnob(channel, time, view, &present);
        if (channel->resolve(present, 0, 0)) {
            continue;
        }
        if (message) {
            *message = "Mask channel " + channel->get() + " is not in the " + getInputLabel(inputNb) + " input";
        }

        return false;
    }

    // A divisor the source no longer carries would otherwise leave the node rendering
    // premultiplied values with no sign that the selection was dropped.
    KnobChannelSelectPtr unPremultBy = _imp->unPremultBySelector.lock();
    if (unPremultBy && !unPremultBy->isNone()) {
        const int inputNb = getPreferredInput();
        std::list<ImageLayerDesc> present;
        listLayersForKnob(unPremultBy, time, view, &present);
        if ((inputNb >= 0) && getInput(inputNb) && !unPremultBy->resolve(present, 0, 0)) {
            if (message) {
                *message = "(Un)premult by channel " + unPremultBy->get() + " is not in the " + getInputLabel(inputNb) + " input";
            }

            return false;
        }
    }

    if (_imp->effect && !_imp->effect->checkExtraChannelsPresent(time, view, message)) {
        return false;
    }

    return true;
} // Node::checkSelectedChannelsPresent

void
Node::lock(const ImagePtr & image)
{
    QMutexLocker l(&_imp->imagesBeingRenderedMutex);
    std::list<ImagePtr>::iterator it =
        std::find(_imp->imagesBeingRendered.begin(), _imp->imagesBeingRendered.end(), image);

    while ( it != _imp->imagesBeingRendered.end() ) {
        _imp->imagesBeingRenderedCond.wait(l.mutex());
        it = std::find(_imp->imagesBeingRendered.begin(), _imp->imagesBeingRendered.end(), image);
    }
    ///Okay the image is not used by any other thread, claim that we want to use it
    assert( it == _imp->imagesBeingRendered.end() );
    _imp->imagesBeingRendered.push_back(image);
}

bool
Node::tryLock(const ImagePtr & image)
{
    QMutexLocker l(&_imp->imagesBeingRenderedMutex);
    std::list<ImagePtr>::iterator it =
        std::find(_imp->imagesBeingRendered.begin(), _imp->imagesBeingRendered.end(), image);

    if ( it != _imp->imagesBeingRendered.end() ) {
        return false;
    }
    ///Okay the image is not used by any other thread, claim that we want to use it
    assert( it == _imp->imagesBeingRendered.end() );
    _imp->imagesBeingRendered.push_back(image);

    return true;
}

void
Node::unlock(const ImagePtr & image)
{
    QMutexLocker l(&_imp->imagesBeingRenderedMutex);
    std::list<ImagePtr>::iterator it =
        std::find(_imp->imagesBeingRendered.begin(), _imp->imagesBeingRendered.end(), image);

    ///The image must exist, otherwise this is a bug
    assert( it != _imp->imagesBeingRendered.end() );
    _imp->imagesBeingRendered.erase(it);
    ///Notify all waiting threads that we're finished
    _imp->imagesBeingRenderedCond.wakeAll();
}

void
Node::onParentMultiInstanceInputChanged(int input)
{
    ++_imp->inputModifiedRecursion;
    _imp->effect->onInputChanged(input);
    --_imp->inputModifiedRecursion;
}

void
Node::onFileNameParameterChanged(KnobI* fileKnob)
{
    if (_imp->effect->isReader()) {
        // Every peer renders the reader, and formats added in a different order on each would
        // number the project's formats differently: only where the file was set does a render
        // add or set the project format, which is recorded for the others.
        _imp->setsProjectFormatFromReads = !GraphEditRecorder::isSuppressed();
        // Replaying an edit, as a live session does another peer's, must not set the range again:
        // where the edit was made, setting it was recorded too. A reader out of the project, such
        // as a file dialog's preview, is no Read of the project.
        if (isPartOfProject() && !GraphEditRecorder::isSuppressed() && !getApp()->getProject()->isFrameRangeLocked()) {
            double leftBound = std::numeric_limits<int>::min(), rightBound = std::numeric_limits<int>::max();
            _imp->effect->getFrameRange_public(getHashValue(), &leftBound, &rightBound, true);

            if ( (leftBound != std::numeric_limits<int>::min()) && (rightBound != std::numeric_limits<int>::max()) ) {
                if (getGroup()) {
                    getApp()->getProject()->setFrameRangeFromReader(leftBound, rightBound);
                }
            }
        }
    } else if (_imp->effect->isWriter()) {
        KnobIPtr sublabelKnob = getKnobByName(kNatronOfxParamStringSublabelName);
        KnobOutputFile* isFile = dynamic_cast<KnobOutputFile*>(fileKnob);
        if (isFile && sublabelKnob) {
            KnobStringBase* isString = dynamic_cast<KnobStringBase*>( sublabelKnob.get() );

            std::string pattern = isFile->getValue();
            if (isString) {
                std::size_t foundSlash = pattern.find_last_of("/");
                if (foundSlash != std::string::npos) {
                    pattern = pattern.substr(foundSlash + 1);
                }

                isString->setValue(pattern);
            }
        }

        /*
           Check if the filename param has a %V in it, in which case make sure to hide the Views parameter
         */
        KnobOutputFile* fileParam = dynamic_cast<KnobOutputFile*>(fileKnob);
        if (fileParam) {
            std::string pattern = fileParam->getValue();
            if ((pattern.find("%v") != std::string::npos) || (pattern.find("%V") != std::string::npos)) {
                //We found view pattern
                KnobIPtr viewsKnob = getKnobByName(kWriteParamViews);
                if (viewsKnob) {
                    KnobChoice* viewsSelector = dynamic_cast<KnobChoice*>( viewsKnob.get() );
                    if (viewsSelector) {
                        viewsSelector->setSecret(true);
                    }
                }
            }
        }
    }
} // Node::onFileNameParameterChanged

void
Node::getOriginalFrameRangeForReader(const std::string& /*pluginID*/,
                                     const std::string& canonicalFileName,
                                     int* firstFrame,
                                     int* lastFrame)
{
    SequenceParsing::SequenceFromPattern seq;
    FileSystemModel::filesListFromPattern(canonicalFileName, &seq);
    // SequenceParsing files the matches of a pattern without a frame number under frame -1, and a
    // frame number it parses has no sign, so a pattern that matches a single frame keeps its number.
    if (seq.empty() || (seq.begin()->first < 0)) {
        *firstFrame = 1;
        *lastFrame = 1;
    } else {
        *firstFrame = seq.begin()->first;
        *lastFrame = seq.rbegin()->first;
    }
}

void
Node::computeFrameRangeForReader(KnobI* fileKnob)
{
    /*
       We compute the original frame range of the sequence for the plug-in
       because the plug-in does not have access to the exact original pattern
       hence may not exactly end-up with the same file sequence as what the user
       selected from the file dialog.
     */
    int leftBound = std::numeric_limits<int>::min();
    int rightBound = std::numeric_limits<int>::max();
    ///Set the originalFrameRange parameter of the reader if it has one.
    KnobIPtr knob = getKnobByName(kReaderParamNameOriginalFrameRange);
    if (knob) {
        KnobInt* originalFrameRange = dynamic_cast<KnobInt*>( knob.get() );
        if ( originalFrameRange && (originalFrameRange->getDimension() == 2) ) {
            KnobFile* isFile = dynamic_cast<KnobFile*>(fileKnob);
            assert(isFile);
            if (!isFile) {
                throw std::logic_error("Node::computeFrameRangeForReader");
            }

            std::string pattern = isFile->getValue();
            getApp()->getProject()->canonicalizePath(pattern);
            getOriginalFrameRangeForReader(getPluginID(), pattern, &leftBound, &rightBound);
            originalFrameRange->setValues(leftBound, rightBound, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
        }
    }
}


void
Node::setPluginIDAndVersionForGui(const std::list<std::string>& grouping,
                                  const std::string& pluginLabel,
                                  const std::string& pluginID,
                                  const std::string& pluginDesc,
                                  const std::string& pluginIconFilePath,
                                  unsigned int version)
{
    assert( QThread::currentThread() == qApp->thread() );
    NodeGuiIPtr nodeGui = getNodeGui();

    setPyPlugEdited(false);
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);
        _imp->pyPlugInfo.pyPlugVersion = version;
        _imp->pyPlugInfo.pyPlugID = pluginID;
        _imp->pyPlugInfo.pyPlugDesc = pluginDesc;
        _imp->pyPlugInfo.pyPlugLabel = pluginLabel;
        _imp->pyPlugInfo.pyPlugGrouping = grouping;
        _imp->pyPlugInfo.pyPlugIconFilePath = pluginIconFilePath;
    }

    if (!nodeGui) {
        return;
    }

    nodeGui->setPluginIDAndVersion(grouping, pluginLabel, pluginID, pluginDesc, pluginIconFilePath, version);
}

bool
Node::hasPyPlugBeenEdited() const
{
    QMutexLocker k(&_imp->pyPluginInfoMutex);

    return !_imp->pyPlugInfo.isPyPlug || _imp->pyPlugInfo.pluginPythonModule.empty();
}

void
Node::setPyPlugEdited(bool edited)
{
    {
        QMutexLocker k(&_imp->pyPluginInfoMutex);

        _imp->pyPlugInfo.isPyPlug = !edited;
    }
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>(_imp->effect.get());
    if (isGroup) {
        KnobButtonPtr convertToGroupButton = isGroup->getConvertToGroupButton();
        KnobButtonPtr exportPyPlugButton = isGroup->getExportAsPyPlugButton();
        if (convertToGroupButton) {
            convertToGroupButton->setSecret(edited);
        }
        if (exportPyPlugButton) {
            exportPyPlugButton->setSecret(!edited);
        }

    }
}

bool
Node::isPyPlug() const
{
    return _imp->pyPlugInfo.isPyPlug;
}

void
Node::setPluginPythonModule(const std::string& pythonModule)
{
    QMutexLocker k(&_imp->pyPluginInfoMutex);

    _imp->pyPlugInfo.pluginPythonModule = pythonModule;
}

std::string
Node::getPluginPythonModule() const
{
    QMutexLocker k(&_imp->pyPluginInfoMutex);

    return _imp->pyPlugInfo.pluginPythonModule;
}


void
Node::pushUndoCommand(const UndoCommandPtr& command)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        nodeGui->pushUndoCommand(command);
    } else {
        command->redo();
    }
}



const std::vector<std::string>&
Node::getCreatedViews() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->createdViews;
}

void
Node::refreshCreatedViews(bool silent)
{
    KnobIPtr knob = getKnobByName(kReadOIIOAvailableViewsKnobName);

    if (knob) {
        refreshCreatedViews( knob.get(), silent );
    }
}

void
Node::refreshCreatedViews(KnobI* knob, bool silent)
{
    assert( QThread::currentThread() == qApp->thread() );

    KnobString* availableViewsKnob = dynamic_cast<KnobString*>(knob);
    if (!availableViewsKnob) {
        return;
    }
    QString value = QString::fromUtf8( availableViewsKnob->getValue().c_str() );
    QStringList views = value.split( QLatin1Char(',') );

    _imp->createdViews.clear();

    const std::vector<std::string>& projectViews = getApp()->getProject()->getProjectViewNames();
    QStringList qProjectViews;
    for (std::size_t i = 0; i < projectViews.size(); ++i) {
        qProjectViews.push_back( QString::fromUtf8( projectViews[i].c_str() ) );
    }

    QStringList missingViews;
    for (QStringList::Iterator it = views.begin(); it != views.end(); ++it) {
        if ( !qProjectViews.contains(*it, Qt::CaseInsensitive) && !it->isEmpty() ) {
            missingViews.push_back(*it);
        }
        _imp->createdViews.push_back( it->toStdString() );
    }

    if ( !missingViews.isEmpty() && !silent ) {
        KnobIPtr fileKnob = getKnobByName(kOfxImageEffectFileParamName);
        KnobFile* inputFileKnob = dynamic_cast<KnobFile*>( fileKnob.get() );
        if (inputFileKnob) {
            std::string filename = inputFileKnob->getValue();
            std::stringstream ss;
            for (int i = 0; i < missingViews.size(); ++i) {
                ss << missingViews[i].toStdString();
                if (i < missingViews.size() - 1) {
                    ss << ", ";
                }
            }
            ss << std::endl;
            ss << std::endl;
            ss << tr("These views are in %1 but do not exist in the project.\nWould you like to create them?").arg( QString::fromUtf8( filename.c_str() ) ).toStdString();
            std::string question  = ss.str();
            StandardButtonEnum rep = Dialogs::questionDialog(tr("Views available").toStdString(), question, false, StandardButtons(eStandardButtonYes | eStandardButtonNo), eStandardButtonYes);
            if (rep == eStandardButtonYes) {
                std::vector<std::string> viewsToCreate;
                for (QStringList::Iterator it = missingViews.begin(); it != missingViews.end(); ++it) {
                    viewsToCreate.push_back( it->toStdString() );
                }
                getApp()->getProject()->createProjectViews(viewsToCreate);
            }
        }
    }

    Q_EMIT availableViewsChanged();
} // Node::refreshCreatedViews

bool
Node::getHideInputsKnobValue() const
{
    KnobBoolPtr k = _imp->hideInputs.lock();

    if (!k) {
        return false;
    }

    return k->getValue();
}

void
Node::setHideInputsKnobValue(bool hidden)
{
    KnobBoolPtr k = _imp->hideInputs.lock();

    if (!k) {
        return;
    }
    k->setValue(hidden);
}

void
Node::onRefreshIdentityStateRequestReceived()
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( (_imp->refreshIdentityStateRequestsCount == 0) || !_imp->effect ) {
        //was already processed
        return;
    }
    _imp->refreshIdentityStateRequestsCount = 0;

    ProjectPtr project = getApp()->getProject();
    double time = project->currentFrame();
    double inputTime = 0;
    U64 hash = getHashValue();
    bool viewAware =  _imp->effect->isViewAware();
    int nViews = !viewAware ? 1 : project->getProjectViewsCount();
    // Do not test identity on the project format! intermediate images may be much bigger!
    // see https://github.com/MrKepzie/Natron/issues/1578#issuecomment-377640892
    //Format frmt;
    //project->getProjectDefaultFormat(&frmt);
    RectI frmt;
    frmt.x1 = frmt.y1 = kOfxFlagInfiniteMin;
    frmt.x2 = frmt.y2 = kOfxFlagInfiniteMax;

    //The one view node might report it is identity, but we do not want it to display it


    bool isIdentity = false;
    int inputNb = -1;
    OneViewNode* isOneView = dynamic_cast<OneViewNode*>( _imp->effect.get() );
    if (!isOneView) {
        for (int i = 0; i < nViews; ++i) {
            int identityInputNb = -1;
            ViewIdx identityView;
            bool isViewIdentity = _imp->effect->isIdentity_public(true, hash, time, RenderScale::identity, frmt, ViewIdx(i), &inputTime, &identityView, &identityInputNb);
            if ( (i > 0) && ( (isViewIdentity != isIdentity) || (identityInputNb != inputNb) || (identityView.value() != i) ) ) {
                isIdentity = false;
                inputNb = -1;
                break;
            }
            isIdentity |= isViewIdentity;
            inputNb = identityInputNb;
            if (!isIdentity) {
                break;
            }
        }
    }

    //Check for consistency across views or then say the effect is not identity since the UI cannot display 2 different states
    //depending on the view


    NodeGuiIPtr nodeUi = _imp->guiPointer.lock();
    assert(nodeUi);
    nodeUi->onIdentityStateChanged(isIdentity ? inputNb : -1);
} // Node::onRefreshIdentityStateRequestReceived

void
Node::notifyOverlayMapChanged()
{
    Q_EMIT overlayMapChanged();
}

void
Node::refreshIdentityState()
{
    assert( QThread::currentThread() == qApp->thread() );

    if ( !_imp->guiPointer.lock() ) {
        return;
    }

    //Post a new request
    ++_imp->refreshIdentityStateRequestsCount;
    Q_EMIT refreshIdentityStateRequested();
}

/*
   This is called AFTER the instanceChanged action has been called on the plug-in
 */
bool
Node::onEffectKnobValueChanged(KnobI* what,
                               ValueChangedReasonEnum reason)
{
    if (!what) {
        return false;
    }
    for (std::map<int, MaskSelector >::iterator it = _imp->maskSelectors.begin(); it != _imp->maskSelectors.end(); ++it) {
        if (it->second.channel.lock().get() == what) {
            _imp->onMaskSelectorChanged(it->first, it->second);
            break;
        }
    }

    // Every declared layer knob is a reference counted in the project's "Used by" column,
    // whatever its role; a target-role knob changes no input, so nothing else refreshes it.
    if (_imp->layerKnobSources.find(what) != _imp->layerKnobSources.end()) {
        _imp->notifyLayerReferencesChanged();
    }

    bool ret = true;
    if (what == _imp->templateDisplayKnob.lock().get()) {
        if (!_imp->templateDisplayApplying && !_imp->restoringKnobs) {
            ProjectPtr project = getApp()->getProject();
            if (isTemplateDisplayEnabled() && project && !project->isLoadingProject() && !project->isProjectClosing()) {
                NodeCollectionPtr group = getGroup();
                if (group) {
                    group->setTemplateNode(shared_from_this());
                }
            }
        }
        Q_EMIT templateDisplayChanged();
        if (!_imp->templateDisplayApplying) {
            renderGeometryViewersOfGroup();
        }
    } else if (what == _imp->previewEnabledKnob.lock().get()) {
        if ( (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonSlaveRefresh) || (reason == eValueChangedReasonNatronInternalEdited) ) {
            Q_EMIT previewKnobToggled();
        }
    } else if (what == _imp->renderButton.lock().get()) {
        if (getEffectInstance()->isWriter() && !_imp->renderButton.lock()->isTriggeringCallbacksOnly()) {
            /*if this is a button and it is a render button,we're safe to assume the plug-ins wants to start rendering.*/
            AppInstance::RenderWork w;
            w.writer = dynamic_cast<OutputEffectInstance*>( _imp->effect.get() );
            w.firstFrame = std::numeric_limits<int>::min();
            w.lastFrame = std::numeric_limits<int>::max();
            w.frameStep = std::numeric_limits<int>::min();
            w.useRenderStats = getApp()->isRenderStatsActionChecked();
            std::list<AppInstance::RenderWork> works;
            works.push_back(w);
            getApp()->renderForeground(works);
        }
    } else if ((what == _imp->disableNodeKnob.lock().get()) && !_imp->isMultiInstance && !_imp->multiInstanceParent.lock()) {
        Q_EMIT disabledKnobToggled( _imp->disableNodeKnob.lock()->getValue() );
        if ( QThread::currentThread() == qApp->thread() ) {
            getApp()->redrawAllViewers();
        }
    } else if (what == _imp->nodeLabelKnob.lock().get()) {
        Q_EMIT nodeExtraLabelChanged( QString::fromUtf8( _imp->nodeLabelKnob.lock()->getValue().c_str() ) );
    } else if (what->getName() == kNatronOfxParamStringSublabelName) {
        KnobString* strKnob = dynamic_cast<KnobString*>(what);
        if (strKnob) {
            showSublabel(QString::fromUtf8(strKnob->getValue().c_str()));
        }
    } else if (what == _imp->executionKnob.lock().get()) {
        // A Group's value is the children's effective one when they are Auto.
        clearForcedGpuFallbacksUnlessGpu();
        NodeGroup* groupEffect = dynamic_cast<NodeGroup*>(_imp->effect.get());
        if (groupEffect) {
            NodesList descendants;
            groupEffect->getNodes_recursive(descendants, false);
            for (const NodePtr& descendant : descendants) {
                descendant->clearForcedGpuFallbacksUnlessGpu();
            }
        }
        Q_EMIT executionChanged();
        ViewerInstance::requestGpuPlacementDryRunForEveryViewer();
    } else if (what == _imp->hideInputs.lock().get()) {
        Q_EMIT hideInputsKnobChanged( _imp->hideInputs.lock()->getValue() );
    } else if (_imp->effect->isReader() && (what->getName() == kReadOIIOAvailableViewsKnobName)) {
        refreshCreatedViews(what, false /*silent*/);
    } else if (what == _imp->refreshInfoButton.lock().get() || (what == _imp->infoPage.lock().get() && reason == eValueChangedReasonUserEdited)) {
        std::stringstream ssinfo;
        int maxinputs = getNInputs();
        for (int i = 0; i < maxinputs; ++i) {
            std::string inputInfo = makeInfoForInput(i);
            if ( !inputInfo.empty() ) {
                ssinfo << inputInfo << "<br />";
            }
        }
        std::string outputInfo = makeInfoForInput(-1);
        ssinfo << outputInfo << "<br />";
        std::string cacheInfo = makeCacheInfo();
        ssinfo << cacheInfo << "<br />";
        ssinfo << "<b>" << tr("Supports tiles:").toStdString() << "</b> <font color=#c8c8c8>";
        ssinfo << ( getCurrentSupportTiles() ? tr("Yes") : tr("No") ).toStdString() << "</font><br />";
        if (_imp->effect) {
            ssinfo << "<b>" << tr("Supports multiresolution:").toStdString() << "</b> <font color=#c8c8c8>";
            ssinfo << ( _imp->effect->supportsMultiResolution() ? tr("Yes") : tr("No") ).toStdString() << "</font><br />";
            ssinfo << "<b>" << tr("Supports renderscale:").toStdString() << "</b> <font color=#c8c8c8>";
            switch ( _imp->effect->supportsRenderScaleMaybe() ) {
                case EffectInstance::eSupportsMaybe:
                    ssinfo << tr("Maybe").toStdString();
                    break;

                case EffectInstance::eSupportsNo:
                    ssinfo << tr("No").toStdString();
                    break;

                case EffectInstance::eSupportsYes:
                    ssinfo << tr("Yes").toStdString();
                    break;
            }
            ssinfo << "</font><br />";
            ssinfo << "<b>" << tr("Supports multiple clip PARs:").toStdString() << "</b> <font color=#c8c8c8>";
            ssinfo << ( _imp->effect->supportsMultipleClipPARs() ? tr("Yes") : tr("No") ).toStdString() << "</font><br />";
            ssinfo << "<b>" << tr("Supports multiple clip depths:").toStdString() << "</b> <font color=#c8c8c8>";
            ssinfo << ( _imp->effect->supportsMultipleClipDepths() ? tr("Yes") : tr("No") ).toStdString() << "</font><br />";
        }
        ssinfo << "<b>" << tr("Render thread safety:").toStdString() << "</b> <font color=#c8c8c8>";
        switch ( getCurrentRenderThreadSafety() ) {
            case eRenderSafetyUnsafe:
                ssinfo << tr("Unsafe").toStdString();
                break;

            case eRenderSafetyInstanceSafe:
                ssinfo << tr("Safe").toStdString();
                break;

            case eRenderSafetyFullySafe:
                ssinfo << tr("Fully safe").toStdString();
                break;

            case eRenderSafetyFullySafeFrame:
                ssinfo << tr("Fully safe frame").toStdString();
                break;
        }
        ssinfo << "</font><br />";
        ssinfo << "<b>" << tr("OpenGL Rendering Support:").toStdString() << "</b>: <font color=#c8c8c8>";
        PluginOpenGLRenderSupport glSupport = getCurrentOpenGLRenderSupport();
        switch (glSupport) {
            case ePluginOpenGLRenderSupportNone:
                ssinfo << tr("No").toStdString();
                break;
            case ePluginOpenGLRenderSupportNeeded:
                ssinfo << tr("Yes but CPU rendering is not supported").toStdString();
                break;
            case ePluginOpenGLRenderSupportYes:
                ssinfo << tr("Yes").toStdString();
                break;
            default:
                break;
        }
        ssinfo << "</font>";
        _imp->nodeInfos.lock()->setValue(ssinfo.str());
    } else {
        ret = false;
    }

    if (!ret) {
        KnobGroup* isGroup = dynamic_cast<KnobGroup*>(what);
        if ( isGroup && isGroup->getIsDialog() ) {
            NodeGuiIPtr gui = getNodeGui();
            if (gui) {
                gui->showGroupKnobAsDialog(isGroup);
                ret = true;
            }
        }
    }

    if (!ret) {
        OfxEffectInstance* isOfxEffect = dynamic_cast<OfxEffectInstance*>(_imp->effect.get());
        if (isOfxEffect && isOfxEffect->onMultiplaneTwinChanged(what)) {
            _imp->notifyLayerReferencesChanged();
            ret = true;
        }
    }

    if (!ret && (what == _imp->layerKnob.lock().get())) {
        if (_imp->rotoContext) {
            _imp->rotoContext->retargetRotoPaintTree();
        }
        s_layerSelectionChanged();
        ret = true;
    }

    if (!ret) {
        if (actsAsGroupInput(_imp->effect.get())) {
            if ( (what->getName() == kNatronGroupInputIsOptionalParamName)
                 || ( what->getName() == kNatronGroupInputIsMaskParamName) ) {
                NodeCollectionPtr col = getGroup();
                assert(col);
                // An Input node can be created at the top level of the project, where there is no
                // group whose inputs it drives.
                NodeGroup* isGrp = dynamic_cast<NodeGroup*>(col.get());
                if (isGrp) {
                    ///Refresh input arrows of the node to reflect the state
                    isGrp->getNode()->initializeInputs();
                    ret = true;
                }
            }
        }
    }

    return ret;
} // Node::onEffectKnobValueChanged

void
Node::getReferencedLayerIDs(std::set<std::string>* ids) const
{
    // Walks every declared layer/channel knob (the host's own layerKnob, its mask and
    // unpremult-by channel selectors, and any plugin- or node-owned knob added through
    // declareLayerKnob()), not just the host's single layerKnob: each is an independent
    // reference to the project layer registry unless a container drives its value.
    for (std::map<const KnobI*, LayerKnobSource>::const_iterator it = _imp->layerKnobSources.begin(); it != _imp->layerKnobSources.end(); ++it) {
        if (it->second.drivenByContainer) {
            // A container (e.g. RotoPaint) drives this knob's value; it is not a separate reference.
            continue;
        }
        KnobIPtr knob = it->second.knob.lock();
        if (!knob) {
            continue;
        }
        if (KnobChannelSet* isChannelSet = dynamic_cast<KnobChannelSet*>(knob.get())) {
            isChannelSet->getReferencedLayerIDs(ids);
        } else if (KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(knob.get())) {
            isLayerSelect->getReferencedLayerIDs(ids);
        } else if (KnobChannelSelect* isChannelSelect = dynamic_cast<KnobChannelSelect*>(knob.get())) {
            isChannelSelect->getReferencedLayerIDs(ids);
        }
    }
} // Node::getReferencedLayerIDs

KnobIPtr
Node::getLayerKnob() const
{
    return _imp->layerKnob.lock();
}

// An alias slave reads its value from the master but its image stream is its own node's
// input, so layers are always resolved on the slave's node. A master (typically a group's
// user param) is not declared on its own node and has no stream: it answers through the
// inner node that holds its alias slave.
static KnobIPtr
findAliasSlaveOnOtherNode(const KnobIPtr& master,
                          const Node* self,
                          NodePtr* slaveNode)
{
    KnobsVec aliases = master->getAliasesOfThis();
    for (KnobsVec::const_iterator it = aliases.begin(); it != aliases.end(); ++it) {
        const KnobIPtr& listener = *it;
        EffectInstance* effect = dynamic_cast<EffectInstance*>(listener->getHolder());
        NodePtr node = effect ? effect->getNode() : NodePtr();
        if (node && (node.get() != self)) {
            *slaveNode = node;

            return listener;
        }
    }

    return KnobIPtr();
}

// The layers an image stream on inputNb carries. Every image stream carries a Color plane, so an
// unconnected input still lists it.
static std::shared_ptr<const std::list<ImageLayerDesc>>
getInputStreamLayers(const EffectInstancePtr& effect,
                     int inputNb,
                     double time,
                     ViewIdx view)
{
    std::shared_ptr<const std::list<ImageLayerDesc>> present;
    if (effect && (inputNb >= 0)) {
        present = effect->getPresentLayersShared(time, view, inputNb);
    }
    if (present) {
        for (std::list<ImageLayerDesc>::const_iterator it = present->begin(); it != present->end(); ++it) {
            if (it->isColorLayer()) {
                return present;
            }
        }
    }
    std::shared_ptr<std::list<ImageLayerDesc>> layers = std::make_shared<std::list<ImageLayerDesc>>(1, ImageLayerDesc::getRGBAComponents());
    if (present) {
        layers->insert(layers->end(), present->begin(), present->end());
    }

    return layers;
}

static void
appendInputStreamLayers(const EffectInstancePtr& effect,
                        int inputNb,
                        double time,
                        ViewIdx view,
                        std::list<ImageLayerDesc>* layers)
{
    std::shared_ptr<const std::list<ImageLayerDesc>> present = getInputStreamLayers(effect, inputNb, time, view);
    layers->insert(layers->end(), present->begin(), present->end());
}

void
Node::listLayersForKnob(const KnobIPtr& knob,
                        std::list<ImageLayerDesc>* layers) const
{
    AppInstancePtr app = getApp();
    double time = app ? app->getTimeLine()->currentFrame() : 0.;

    listLayersForKnob(knob, time, ViewIdx(0), layers);
}

void
Node::listLayersForKnob(const KnobIPtr& knob,
                        double time,
                        ViewIdx view,
                        std::list<ImageLayerDesc>* layers) const
{
    if (!knob) {
        return;
    }

    std::map<const KnobI*, LayerKnobSource>::const_iterator found = _imp->layerKnobSources.find(knob.get());
    if (found == _imp->layerKnobSources.end()) {
        NodePtr slaveNode;
        KnobIPtr slave = findAliasSlaveOnOtherNode(knob, this, &slaveNode);
        if (slave) {
            slaveNode->listLayersForKnob(slave, time, view, layers);
        }

        return;
    }

    if (found->second.role == LayerKnobSpec::eRoleTarget) {
        AppInstancePtr app = getApp();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (!project) {
            return;
        }
        std::shared_ptr<const std::vector<LayerRegistryEntry>> snapshot = project->getLayerRegistrySnapshot();
        std::list<ImageLayerDesc> storagePlanes;
        LayerRegistry::toStoragePlanes(snapshot, &storagePlanes);
        layers->insert(layers->end(), storagePlanes.begin(), storagePlanes.end());

        return;
    }

    int inputNb = found->second.inputNb;
    double inputTime = time;
    ViewIdx inputView = view;
    if (inputNb == LayerKnobSource::kPreferredInput) {
        if (_imp->effect) {
            _imp->effect->getLayersPassThroughInput(time, view, &inputNb, &inputTime, &inputView);
        } else {
            inputNb = -1;
        }
    }
    const std::size_t inputLayerCount = layers->size();
    appendInputStreamLayers(_imp->effect, inputNb, inputTime, inputView, layers);
    for (std::list<ImageLayerDesc>::const_iterator extra = found->second.extraLayers.begin(); extra != found->second.extraLayers.end(); ++extra) {
        std::list<ImageLayerDesc>::const_iterator listed = layers->begin();
        std::advance(listed, inputLayerCount);
        while ((listed != layers->end()) && (listed->getLayerID() != extra->getLayerID())) {
            ++listed;
        }
        if (listed == layers->end()) {
            layers->push_back(*extra);
        }
    }
} // Node::listLayersForKnob

void
Node::listLayerViewsForKnob(const KnobIPtr& knob,
                            std::list<ImageLayerDesc>* layers) const
{
    std::list<ImageLayerDesc> storage;
    listLayersForKnob(knob, &storage);
    ImageLayerDesc::expandColorViews(&storage);
    layers->insert(layers->end(), storage.begin(), storage.end());
}

void
Node::listLayerViewsForKnob(const KnobIPtr& knob,
                            double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers) const
{
    std::list<ImageLayerDesc> storage;
    listLayersForKnob(knob, time, view, &storage);
    ImageLayerDesc::expandColorViews(&storage);
    layers->insert(layers->end(), storage.begin(), storage.end());
}

void
Node::listChannelViewsForKnob(const KnobIPtr& knob,
                              std::list<ImageLayerDesc>* layers) const
{
    std::list<ImageLayerDesc> storage;
    listLayersForKnob(knob, &storage);
    ImageLayerDesc::collapseColorToLayoutView(&storage);
    layers->insert(layers->end(), storage.begin(), storage.end());
}

bool
Node::isTargetLayerKnob(const KnobIPtr& knob) const
{
    if (!knob) {
        return false;
    }

    std::map<const KnobI*, LayerKnobSource>::const_iterator found = _imp->layerKnobSources.find(knob.get());
    if (found == _imp->layerKnobSources.end()) {
        NodePtr slaveNode;
        KnobIPtr slave = findAliasSlaveOnOtherNode(knob, this, &slaveNode);

        return slave && slaveNode->isTargetLayerKnob(slave);
    }

    return found->second.role == LayerKnobSpec::eRoleTarget;
}

static void
resolveAgainstPresentLayers(const KnobChannelSet* channelSet,
                            const KnobLayerSelect* layerSelect,
                            const std::list<ImageLayerDesc>& present,
                            std::vector<ResolvedLayer>* selected)
{
    if (channelSet) {
        *selected = channelSet->resolve(present);
    } else if (layerSelect) {
        ResolvedLayer one;
        if (layerSelect->resolve(present, &one)) {
            selected->push_back(one);
        }
    }
}

bool
Node::resolveLayerKnob(double time,
                       ViewIdx view,
                       std::vector<ResolvedLayer>* selected) const
{
    selected->clear();

    KnobIPtr layerKnob = getLayerKnob();
    KnobChannelSet* channelSet = dynamic_cast<KnobChannelSet*>(layerKnob.get());
    KnobLayerSelect* layerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get());
    if (!channelSet && !layerSelect) {
        return false;
    }

    std::map<const KnobI*, LayerKnobSource>::const_iterator found = _imp->layerKnobSources.find(layerKnob.get());
    if ((found != _imp->layerKnobSources.end()) && (found->second.role != LayerKnobSpec::eRoleTarget)) {
        int inputNb = found->second.inputNb;
        double inputTime = time;
        ViewIdx inputView = view;
        if (inputNb == LayerKnobSource::kPreferredInput) {
            if (_imp->effect) {
                _imp->effect->getLayersPassThroughInput(time, view, &inputNb, &inputTime, &inputView);
            } else {
                inputNb = -1;
            }
        }
        resolveAgainstPresentLayers(channelSet, layerSelect, *getInputStreamLayers(_imp->effect, inputNb, inputTime, inputView), selected);

        return true;
    }

    std::list<ImageLayerDesc> present;
    listLayersForKnob(layerKnob, time, view, &present);
    resolveAgainstPresentLayers(channelSet, layerSelect, present, selected);

    return true;
}

bool
Node::resolveLayerKnob(double time,
                       ViewIdx view,
                       int passThroughInputNb,
                       double passThroughTime,
                       ViewIdx passThroughView,
                       std::vector<ResolvedLayer>* selected) const
{
    selected->clear();

    KnobIPtr layerKnob = getLayerKnob();
    KnobChannelSet* channelSet = dynamic_cast<KnobChannelSet*>(layerKnob.get());
    KnobLayerSelect* layerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get());
    if (!channelSet && !layerSelect) {
        return false;
    }

    std::map<const KnobI*, LayerKnobSource>::const_iterator found = _imp->layerKnobSources.find(layerKnob.get());
    if ((found != _imp->layerKnobSources.end()) && (found->second.role != LayerKnobSpec::eRoleTarget) && (found->second.inputNb == LayerKnobSource::kPreferredInput)) {
        resolveAgainstPresentLayers(channelSet, layerSelect, *getInputStreamLayers(_imp->effect, passThroughInputNb, passThroughTime, passThroughView), selected);
    } else {
        std::list<ImageLayerDesc> present;
        listLayersForKnob(layerKnob, time, view, &present);
        resolveAgainstPresentLayers(channelSet, layerSelect, present, selected);
    }

    return true;
}

void
Node::retargetLayerKnob(const std::string& layerID)
{
    KnobIPtr layerKnob = _imp->layerKnob.lock();

    if (!layerKnob) {
        return;
    }
    _imp->layerKnobSpec.role = LayerKnobSpec::eRoleTarget;
    LayerKnobSource source(layerKnob, -1, LayerKnobSpec::eRoleTarget);
    source.drivenByContainer = true;
    _imp->layerKnobSources[layerKnob.get()] = source;

    if (KnobChannelSet* channelSet = dynamic_cast<KnobChannelSet*>(layerKnob.get())) {
        std::vector<ChannelSetRow> rows(1);
        rows[0].mode = ChannelSetRow::eModeLayer;
        rows[0].layerOrPattern = layerID;
        if (channelSet->getRows() != rows) {
            channelSet->setRows(rows);
        }
    } else if (KnobLayerSelect* layerSelect = dynamic_cast<KnobLayerSelect*>(layerKnob.get())) {
        if (layerSelect->getLayer() != layerID || !layerSelect->getChannels().empty()) {
            layerSelect->setLayer(layerID);
        }
    }
    _imp->notifyLayerReferencesChanged();
}

void
Node::declareLayerKnob(const KnobIPtr& knob,
                       int inputNb,
                       LayerKnobSpec::RoleEnum role)
{
    if (!knob) {
        return;
    }
    _imp->layerKnobSources[knob.get()] = LayerKnobSource(knob, inputNb, role);
}

void
Node::setLayerKnobInput(const KnobIPtr& knob,
                        int inputNb)
{
    if (!knob) {
        return;
    }
    std::map<const KnobI*, LayerKnobSource>::iterator found = _imp->layerKnobSources.find(knob.get());
    if (found == _imp->layerKnobSources.end()) {
        return;
    }
    found->second.inputNb = inputNb;
    Q_EMIT layerListRefreshed();
}

void
Node::addLayerKnobExtraLayer(const KnobIPtr& knob,
                             const ImageLayerDesc& layer)
{
    if (!knob) {
        return;
    }
    std::map<const KnobI*, LayerKnobSource>::iterator found = _imp->layerKnobSources.find(knob.get());
    if (found == _imp->layerKnobSources.end()) {
        return;
    }
    found->second.extraLayers.push_back(layer);
    Q_EMIT layerListRefreshed();
}

void
Node::setLayerKnobDrivenByContainer(const KnobIPtr& knob)
{
    if (!knob) {
        return;
    }
    std::map<const KnobI*, LayerKnobSource>::iterator found = _imp->layerKnobSources.find(knob.get());
    if (found == _imp->layerKnobSources.end()) {
        return;
    }
    found->second.drivenByContainer = true;
    _imp->notifyLayerReferencesChanged();
}

void
Node::registerProducedLayers()
{
    assert(QThread::currentThread() == qApp->thread());
    if (!_imp->effect || !isActivated()) {
        return;
    }
    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        if (_imp->isBeingDestroyed) {
            return;
        }
    }

    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return;
    }

    double time = app->getTimeLine()->currentFrame();
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime;
    int passThroughView;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInputNb;

    _imp->effect->getComponentsNeededAndProduced_public(getHashValue(), time, ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInputNb);

    EffectInstance::ComponentsNeededMap::const_iterator foundOutput = comps.find(-1);
    if (foundOutput == comps.end()) {
        return;
    }

    LayerRegistryEntry::OriginEnum origin = _imp->effect->isReader() ? LayerRegistryEntry::eOriginFile : LayerRegistryEntry::eOriginPlugin;
    for (std::list<ImageLayerDesc>::const_iterator it = foundOutput->second.begin(); it != foundOutput->second.end(); ++it) {
        if (it->isColorLayer()) {
            continue;
        }
        std::string error;
        project->addLayer(*it, origin, &error);
    }
} // Node::registerProducedLayers

void
Node::Implementation::onMaskSelectorChanged(int inputNb,
                                            const MaskSelector& selector)
{
    KnobChannelSelectPtr channel = selector.channel.lock();
    KnobBoolPtr enabled = selector.enabled.lock();

    if (channel->isNone() && enabled->isEnabled(0)) {
        enabled->setValue(false);
        enabled->setEnabled(0, false);
    } else if (!enabled->isEnabled(0)) {
        enabled->setEnabled(0, true);
        if ( _publicInterface->getInput(inputNb) ) {
            enabled->setValue(true);
        }
    }

    if (!isRefreshingInputRelatedData) {
        ///Clip preferences have changed
        effect->refreshMetadataSideEffects();
    }
}

void
Node::Implementation::notifyLayerReferencesChanged()
{
    if (QThread::currentThread() != qApp->thread()) {
        return;
    }
    // The table counts only the references of declared layer knobs, which are never undeclared, so
    // a node without one has never changed it. A group still refreshes it for the nodes inside.
    if (layerKnobSources.empty() && !_publicInterface->isEffectGroup()) {
        return;
    }
    AppInstancePtr app = _publicInterface->getApp();
    if (!app) {
        return;
    }
    ProjectPtr project = app->getProject();
    if (!project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    NodePtr self = _publicInterface->weak_from_this().lock();
    if (self && !project->updateLayerUsersOf(self)) {
        return;
    }
    if (layerTableRefreshHoldDepth > 0) {
        layerTableRefreshPending = project;

        return;
    }
    project->queueLayersKnobRefresh();
}

bool
Node::pluginOwnsChannelMask() const
{
    return _imp->pluginOwnsChannelMask;
}

bool
Node::hasAtLeastOneChannelToProcess(double time,
                                    ViewIdx view) const
{
    std::vector<ResolvedLayer> selected;
    if (!resolveLayerKnob(time, view, &selected)) {
        return true;
    }
    for (std::vector<ResolvedLayer>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (it->channels.any()) {
            return true;
        }
    }

    return false;
}

void
Node::replaceCustomDataInlabel(const QString & data)
{
    assert( QThread::currentThread() == qApp->thread() );
    KnobStringPtr labelKnob = _imp->nodeLabelKnob.lock();
    if (!labelKnob) {
        return;
    }
    QString label = QString::fromUtf8( labelKnob->getValue().c_str() );
    ///Since the label is html encoded, find the text's start
    int foundFontTag = label.indexOf( QString::fromUtf8("<font") );
    bool htmlPresent =  (foundFontTag != -1);
    ///we're sure this end tag is the one of the font tag
    QString endFont( QString::fromUtf8("\">") );
    int endFontTag = label.indexOf(endFont, foundFontTag);
    QString customTagStart( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START) );
    QString customTagEnd( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END) );
    int foundNatronCustomDataTag = label.indexOf(customTagStart, endFontTag == -1 ? 0 : endFontTag);
    if (foundNatronCustomDataTag != -1) {
        ///remove the current custom data
        int foundNatronEndTag = label.indexOf(customTagEnd, foundNatronCustomDataTag);
        assert(foundNatronEndTag != -1);

        foundNatronEndTag += customTagEnd.size();
        label.remove(foundNatronCustomDataTag, foundNatronEndTag - foundNatronCustomDataTag);
    }

    int i = htmlPresent ? endFontTag + endFont.size() : 0;
    label.insert(i, customTagStart);
    label.insert(i + customTagStart.size(), data);
    label.insert(i + customTagStart.size() + data.size(), customTagEnd);
    labelKnob->setValue( label.toStdString() );
}

KnobBoolPtr
Node::getDisabledKnob() const
{
    return _imp->disableNodeKnob.lock();
}

bool
Node::isLifetimeActivated(int *firstFrame,
                          int *lastFrame) const
{
    KnobBoolPtr enableLifetimeKnob = _imp->enableLifeTimeKnob.lock();

    if (!enableLifetimeKnob) {
        return false;
    }
    if ( !enableLifetimeKnob->getValue() ) {
        return false;
    }
    KnobIntPtr lifetimeKnob = _imp->lifeTimeKnob.lock();
    *firstFrame = lifetimeKnob->getValue(0);
    *lastFrame = lifetimeKnob->getValue(1);

    return true;
}

bool
Node::isNodeDisabled() const
{
    KnobBoolPtr b = _imp->disableNodeKnob.lock();
    bool thisDisabled = b ? b->getValue() : false;
    NodeGroup* isContainerGrp = dynamic_cast<NodeGroup*>( getGroup().get() );

    if (isContainerGrp) {
        return thisDisabled || isContainerGrp->getNode()->isNodeDisabled();
    }
    int lifeTimeFirst, lifeTimeEnd;
    bool lifeTimeEnabled = isLifetimeActivated(&lifeTimeFirst, &lifeTimeEnd);
    double curFrame = _imp->effect->getCurrentTime();
    bool enabled = ( !lifeTimeEnabled || (curFrame >= lifeTimeFirst && curFrame <= lifeTimeEnd) ) && !thisDisabled;

    return !enabled;
}

bool
Node::isNodeDisabled(double time) const
{
    KnobBoolPtr b = _imp->disableNodeKnob.lock();
    bool thisDisabled = b ? b->getValueAtTime(time) : false;
    NodeGroup* isContainerGrp = dynamic_cast<NodeGroup*>(getGroup().get());

    if (isContainerGrp) {
        return thisDisabled || isContainerGrp->getNode()->isNodeDisabled(time);
    }
    int lifeTimeFirst, lifeTimeEnd;
    bool lifeTimeEnabled = isLifetimeActivated(&lifeTimeFirst, &lifeTimeEnd);
    bool enabled = (!lifeTimeEnabled || (time >= lifeTimeFirst && time <= lifeTimeEnd)) && !thisDisabled;

    return !enabled;
}

bool
Node::isNodeDisabledAtAllTimes() const
{
    KnobBoolPtr b = _imp->disableNodeKnob.lock();
    bool thisDisabled = b && !b->hasAnimation() && b->getValue();
    NodeGroup* isContainerGrp = dynamic_cast<NodeGroup*>(getGroup().get());

    if (isContainerGrp) {
        return thisDisabled || isContainerGrp->getNode()->isNodeDisabledAtAllTimes();
    }
    return thisDisabled;
}

void
Node::setNodeDisabled(bool disabled)
{
    KnobBoolPtr b = _imp->disableNodeKnob.lock();

    if (b) {
        b->setValue(disabled);

        // Clear the actions cache because if this function is called from another thread, the hash will not be incremented
        _imp->effect->clearActionsCache();
    }
}

void
Node::showKeyframesOnTimeline(bool /*emitSignal*/)
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( _imp->keyframesDisplayedOnTimeline || appPTR->isBackground() ) {
        return;
    }
    _imp->keyframesDisplayedOnTimeline = true;
    getApp()->setNodeShownOnTimeline(shared_from_this(), true);
}

void
Node::hideKeyframesFromTimeline(bool /*emitSignal*/)
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( !_imp->keyframesDisplayedOnTimeline || appPTR->isBackground() ) {
        return;
    }
    _imp->keyframesDisplayedOnTimeline = false;
    getApp()->setNodeShownOnTimeline(shared_from_this(), false);
}

bool
Node::areKeyframesVisibleOnTimeline() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->keyframesDisplayedOnTimeline;
}

bool
Node::hasAnimatedKnob() const
{
    // Metadata derivation asks this from render threads, so the knob list is copied under its lock.
    const KnobsVec knobs = _imp->effect->getKnobs_mt_safe();
    bool hasAnimation = false;

    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( knobs[i]->canAnimate() ) {
            for (int j = 0; j < knobs[i]->getDimension(); ++j) {
                if ( knobs[i]->isAnimated(j) ) {
                    hasAnimation = true;
                    break;
                }
            }
        }
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knobs[i].get());
        if (helper && helper->hasAnimatedDriver()) {
            hasAnimation = true;
        }
        if (hasAnimation) {
            break;
        }
    }

    return hasAnimation;
}

void
Node::getAllKnobsKeyframes(std::list<SequenceTime>* keyframes,
                           const std::function<bool(const KnobIPtr&)>& accept)
{
    assert(keyframes);
    const KnobsVec & knobs = getKnobs();

    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( knobs[i]->getIsSecret() || !knobs[i]->getIsPersistent() ) {
            continue;
        }
        if ( !knobs[i]->canAnimate() ) {
            continue;
        }
        if (accept && !accept(knobs[i])) {
            continue;
        }
        int dim = knobs[i]->getDimension();
        KnobFile* isFile = dynamic_cast<KnobFile*>( knobs[i].get() );
        if (isFile) {
            ///skip file knobs
            continue;
        }
        const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knobs[i].get());
        for (int j = 0; j < dim; ++j) {
            // An edit made during a render stays on the GUI curve until the render ends, but the
            // user's editors already show it.
            CurvePtr curve = (helper && helper->hasGuiCurveChanged(ViewIdx(0), j)) ? knobs[i]->getGuiCurve(ViewIdx(0), j) : knobs[i]->getCurve(ViewIdx(0), j);
            if (curve) {
                KeyFrameSet kfs = curve->getKeyFrames_mt_safe();
                for (KeyFrameSet::iterator it = kfs.begin(); it != kfs.end(); ++it) {
                    keyframes->push_back( it->getTime() );
                }
            }
        }
        if (helper) {
            helper->getDriverKeyTimes(keyframes);
        }
    }
}

std::string
Node::getNodeExtraLabel() const
{
    KnobStringPtr s = _imp->nodeLabelKnob.lock();

    if (s) {
        return s->getValue();
    } else {
        return std::string();
    }
}


bool
Node::isTrackerNodePlugin() const
{
    return _imp->effect->isTrackerNodePlugin();
}

bool
Node::isPointTrackerNode() const
{
    return getPluginID() == PLUGINID_OFX_TRACKERPM;
}

bool
Node::isBackdropNode() const
{
    return getPluginID() == PLUGINID_NATRON_BACKDROP;
}

void
Node::updateEffectLabelKnob(const QString & name)
{
    if (!_imp->effect) {
        return;
    }
    KnobIPtr knob = getKnobByName(kNatronOfxParamStringSublabelName);
    KnobString* strKnob = dynamic_cast<KnobString*>( knob.get() );
    if (strKnob) {
        strKnob->setValue( name.toStdString() );
    }
}

bool
Node::canOthersConnectToThisNode() const
{
    if (dynamic_cast<Backdrop*>(_imp->effect.get()) || dynamic_cast<TemplateNode*>(_imp->effect.get())) {
        return false;
    } else if (dynamic_cast<GroupOutput*>(_imp->effect.get())) {
        return false;
    } else if (_imp->effect->isWriter() && (_imp->effect->getSequentialPreference() == eSequentialPreferenceOnlySequential)) {
        return false;
    }
    ///In debug mode only allow connections to Writer nodes
# ifdef DEBUG

    return dynamic_cast<const ViewerInstance*>( _imp->effect.get() ) == NULL;
# else // !DEBUG
    return dynamic_cast<const ViewerInstance*>( _imp->effect.get() ) == NULL /* && !_imp->effect->isWriter()*/;
# endif // !DEBUG
}

void
Node::setNodeIsRenderingInternal(std::list<NodeWPtr>& markedNodes,
                                 const AbortableRenderInfoPtr& started)
{
    ///If marked, we already set render args
    for (std::list<NodeWPtr>::iterator it = markedNodes.begin(); it != markedNodes.end(); ++it) {
        if (it->lock().get() == this) {
            return;
        }
    }

    // The count goes up under the dequeuing lock, so dequeueActions either sees this render and
    // defers, or finishes applying the queue before the render starts.
    {
        QMutexLocker k(&_imp->nodeIsDequeuingMutex);
        if (QThread::currentThread() != qApp->thread()) {
            while (((_imp->nodeIsDequeuing && (_imp->rendersLetThroughDequeue == 0)) || (_imp->renderStartsHeldByEdits > 0)) && !aborted()) {
                // Nothing wakes this condition on an abort, so the wait must time out to notice one.
                _imp->nodeIsDequeuingCond.wait(k.mutex(), 10);
            }
        }
        // Before the count: an edit this render holds back then counts the render among those
        // started before it.
        if (started) {
            started->markStarted();
        }
        QMutexLocker nrLocker(&_imp->nodeIsRenderingMutex);
        ++_imp->nodeIsRendering;
        _imp->renderHolders.push_back(std::make_pair(started.get(), AbortableRenderInfoWPtr(started)));
    }

    ///mark this
    markedNodes.push_back( shared_from_this() );

    ///Call recursively

    int maxInpu = getNInputs();
    for (int i = 0; i < maxInpu; ++i) {
        NodePtr input = getInput(i);
        if (input) {
            input->setNodeIsRenderingInternal(markedNodes, started);
        }
    }
}

RenderingFlagSetter::RenderingFlagSetter(const NodePtr& n,
                                         const AbortableRenderInfoPtr& started)
    : node(n)
    , nodes()
    , startedBy(started.get())
{
    n->setNodeIsRendering(nodes, started);
}

RenderingFlagSetter::~RenderingFlagSetter()
{
    for (std::list<NodeWPtr>::iterator it = nodes.begin(); it != nodes.end(); ++it) {
        NodePtr n = it->lock();
        if (!n) {
            continue;
        }
        n->unsetNodeIsRendering(startedBy);
    }
}

void
Node::setNodeIsRendering(std::list<NodeWPtr>& nodes,
                         const AbortableRenderInfoPtr& started)
{
    setNodeIsRenderingInternal(nodes, started);
}

void
Node::unsetNodeIsRendering(const AbortableRenderInfo* startedBy)
{
    bool mustDequeue;
    {
        int nodeIsRendering;
        ///Decrement the node is rendering counter
        QMutexLocker k(&_imp->nodeIsRenderingMutex);
        if (_imp->nodeIsRendering > 1) {
            --_imp->nodeIsRendering;
        } else {
            _imp->nodeIsRendering = 0;
        }
        std::list<std::pair<const AbortableRenderInfo*, AbortableRenderInfoWPtr>>::iterator holder = _imp->renderHolders.begin();
        while ((holder != _imp->renderHolders.end()) && (holder->first != startedBy)) {
            ++holder;
        }
        if (holder != _imp->renderHolders.end()) {
            _imp->renderHolders.erase(holder);
        } else if (!_imp->renderHolders.empty()) {
            _imp->renderHolders.pop_front();
        }
        if (_imp->nodeIsRendering == 0) {
            _imp->renderHolders.clear();
        }
        nodeIsRendering = _imp->nodeIsRendering;

        // Background renders dequeue too, or an edit queued during one would never apply.
        mustDequeue = nodeIsRendering == 0;
    }

    if (mustDequeue) {
        Q_EMIT mustDequeueActions();
    }
}

bool
Node::isNodeRendering() const
{
    QMutexLocker k(&_imp->nodeIsRenderingMutex);

    return _imp->nodeIsRendering > 0;
}

int
Node::getNRendersHoldingNode() const
{
    QMutexLocker k(&_imp->nodeIsRenderingMutex);

    return _imp->nodeIsRendering;
}

bool
Node::holdRenderStartsForEdit()
{
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);
    {
        QMutexLocker nrLocker(&_imp->nodeIsRenderingMutex);
        if (_imp->nodeIsRendering > 0) {
            return false;
        }
    }
    ++_imp->renderStartsHeldByEdits;

    return true;
}

void
Node::releaseRenderStartsForEdit()
{
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    assert(_imp->renderStartsHeldByEdits > 0);
    if (--_imp->renderStartsHeldByEdits == 0) {
        _imp->nodeIsDequeuingCond.wakeAll();
    }
}

bool
Node::areAllRendersHoldingNodeAborted() const
{
    QMutexLocker k(&_imp->nodeIsRenderingMutex);

    if (_imp->renderHolders.empty()) {
        return false;
    }
    for (std::list<std::pair<const AbortableRenderInfo*, AbortableRenderInfoWPtr>>::const_iterator it = _imp->renderHolders.begin(); it != _imp->renderHolders.end(); ++it) {
        const AbortableRenderInfoPtr info = it->second.lock();
        if (!info || !info->isAborted()) {
            return false;
        }
    }

    return true;
}

void
Node::letRendersThroughDequeue()
{
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    if (++_imp->rendersLetThroughDequeue == 1) {
        _imp->nodeIsDequeuingCond.wakeAll();
    }
}

void
Node::stopLettingRendersThroughDequeue()
{
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    assert(_imp->rendersLetThroughDequeue > 0);
    if (_imp->rendersLetThroughDequeue > 0) {
        --_imp->rendersLetThroughDequeue;
    }
}

void
Node::holdRenderStartsWhileRendering()
{
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    ++_imp->renderStartsHeldByEdits;
}

bool
Node::hasQueuedActions(bool* outputsOnly) const
{
    if (outputsOnly) {
        *outputsOnly = false;
    }
    {
        QMutexLocker k(&_imp->nodeIsDequeuingMutex);
        if (_imp->actionsQueued) {
            return true;
        }
    }

    // A queued output edit leaves actionsQueued alone, so that it aborts no viewer render.
    bool queued;
    {
        QMutexLocker k(&_imp->outputsMutex);
        queued = (_imp->outputs.size() != _imp->guiOutputs.size());
        NodesWList::const_iterator gui = _imp->guiOutputs.begin();
        for (NodesWList::const_iterator it = _imp->outputs.begin(); !queued && it != _imp->outputs.end(); ++it, ++gui) {
            queued = (it->lock() != gui->lock());
        }
    }
    if (outputsOnly) {
        *outputsOnly = queued;
    }

    return queued;
}

bool
Node::isDequeuingActions() const
{
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    return _imp->nodeIsDequeuing;
}

void
Node::notifyActionQueued()
{
    QMutexLocker k(&_imp->nodeIsDequeuingMutex);

    _imp->actionsQueued = true;
}

void
Node::dequeueActions()
{
    assert(QThread::currentThread() == qApp->thread());

    // A render that started after mustDequeueActions was emitted still holds the node: its hash
    // names the inputs it started with, so the queue waits. Its unsetNodeIsRendering emits again.
    bool held;
    bool abortHolders;
    {
        QMutexLocker k(&_imp->nodeIsDequeuingMutex);
        if (_imp->nodeIsDequeuing) {
            return;
        }
        {
            QMutexLocker nrLocker(&_imp->nodeIsRenderingMutex);
            held = _imp->nodeIsRendering > 0;
        }
        abortHolders = held && _imp->actionsQueued;
        if (!held) {
            _imp->nodeIsDequeuing = true;
            _imp->actionsQueued = false;
        }
    }
    if (held) {
        // During playback the frames overlap and a new one may start before this slot runs, so
        // without an abort a queued edit could wait until playback stops. The aborted renders end
        // quickly, the last one emits again, and the edit's own render restarts playback.
        if (abortHolders && _imp->effect) {
            _imp->effect->abortViewerRendersForEdit();
        }

        return;
    }
    bool hasChanged = false;
    bool valuesChanged = false;
    if (_imp->effect) {
        valuesChanged |= _imp->effect->dequeueValuesSet();
        NodeGroup* isGroup = dynamic_cast<NodeGroup*>( _imp->effect.get() );
        if (isGroup) {
            isGroup->dequeueConnexions();
        }
    }
    if (_imp->curveContext) {
        _imp->curveContext->dequeueGuiActions();
    }

    // The value changes above run callbacks on this thread, and a render started from one (a
    // nested event loop can start a viewer render here) did not wait for the dequeue. It found the
    // current inputs, so they stay queued until it ends; its unsetNodeIsRendering emits again.
    std::set<int> inputChanges;
    bool outputsCommitted = false;
    {
        bool rendering;
        std::unique_lock<QMutex> renderStarts = _imp->lockRenderStarts(&rendering);
        if (rendering) {
            _imp->actionsQueued = true;
        } else {
            {
                QMutexLocker k(&_imp->inputsMutex);
                assert(_imp->guiInputs.size() == _imp->inputs.size());

                for (std::size_t i = 0; i < _imp->inputs.size(); ++i) {
                    NodePtr inp = _imp->inputs[i].lock();
                    NodePtr guiInp = _imp->guiInputs[i].lock();
                    if (inp != guiInp) {
                        inputChanges.insert(i);
                        _imp->inputs[i] = guiInp;
                    }
                }
            }
            {
                QMutexLocker k(&_imp->outputsMutex);
                outputsCommitted = (_imp->outputs.size() != _imp->guiOutputs.size());
                NodesWList::const_iterator gui = _imp->guiOutputs.begin();
                for (NodesWList::const_iterator it = _imp->outputs.begin(); !outputsCommitted && it != _imp->outputs.end(); ++it, ++gui) {
                    outputsCommitted = (it->lock() != gui->lock());
                }
                _imp->outputs = _imp->guiOutputs;
            }
            if (!inputChanges.empty() || outputsCommitted) {
                LoopEnd::onGraphChanged();
            }
            // Before a render can start, as in connectInput().
            if (!inputChanges.empty()) {
                markHashDirty();
            }
        }
    }

    if ( !inputChanges.empty() ) {
        beginInputEdition();
        hasChanged = true;
        for (std::set<int>::iterator it = inputChanges.begin(); it != inputChanges.end(); ++it) {
            onInputChanged(*it);
        }
        endInputEdition(true);
    }
    if (!inputChanges.empty() || outputsCommitted) {
        Q_EMIT connectionsCommitted();
    }
    if (valuesChanged) {
        computeHash();
    }
    if (hasChanged || valuesChanged) {
        refreshIdentityState();
    }

    {
        QMutexLocker k(&_imp->nodeIsDequeuingMutex);
        //Another slots in this thread might have aborted the dequeuing
        if (_imp->nodeIsDequeuing) {
            _imp->nodeIsDequeuing = false;

            //There might be multiple threads waiting
            _imp->nodeIsDequeuingCond.wakeAll();
        }
    }
} // Node::dequeueActions

static void
addIdentityNodesRecursively(const Node* caller,
                            const Node* node,
                            double time,
                            ViewIdx view,
                            std::list<const Node*>* outputs,
                            std::list<const Node*>* markedNodes)
{
    if ( std::find(markedNodes->begin(), markedNodes->end(), node) != markedNodes->end() ) {
        return;
    }

    markedNodes->push_back(node);


    if (caller != node) {
        ParallelRenderArgsPtr inputFrameArgs = node->getEffectInstance()->getFrameArgs();
        const FrameViewRequest* request = 0;
        bool isIdentity = false;
        if (inputFrameArgs && inputFrameArgs->request) {
            request = inputFrameArgs->request->getFrameViewRequest(time, view);
            if (request) {
                isIdentity = request->globalData.identityInputNb != -1;
            }
        }

        if (!request) {
            // An output this render does not reach. Its identity is asked under its own hash, and
            // recomputing a dirty one here would rehash every branch below the rendered nodes that
            // no viewer reads. Taken as not identity, it counts as one consumer of the image.
            U64 renderHash = 0;
            bool hashKnown = true;
            if (inputFrameArgs) {
                renderHash = node->getEffectInstance()->getRenderHash();
            } else {
                hashKnown = node->getHashValueIfUpToDate(&renderHash);
            }
            if (hashKnown) {
                double inputTimeId;
                ViewIdx identityView;
                int inputNbId;
                RectI format = node->getEffectInstance()->getMetadata(time, view)->getOutputFormat();

                // Uncached: the output format is not the node's image, and the identity cache keeps
                // whole-image answers keyed on the hash alone, which the node's own render would then
                // take for its region of definition.
                isIdentity = node->getEffectInstance()->isIdentity_public(false, renderHash, time, RenderScale::identity, format, view, &inputTimeId, &identityView, &inputNbId);
            }
        }


        if (!isIdentity) {
            outputs->push_back(node);

            return;
        }
    }

    ///Append outputs of this node instead
    NodesWList nodeOutputs;
    node->getOutputs_mt_safe(nodeOutputs);
    NodesWList outputsToAdd;
    for (NodesWList::iterator it = nodeOutputs.begin(); it != nodeOutputs.end(); ++it) {
        NodePtr output = it->lock();
        if (!output) {
            continue;
        }
        GroupOutput* isOutputNode = dynamic_cast<GroupOutput*>( output->getEffectInstance().get() );
        //If the node is an output node, add all the outputs of the group node instead
        if (isOutputNode) {
            NodeCollectionPtr collection = output->getGroup();
            assert(collection);
            NodeGroup* isGrp = dynamic_cast<NodeGroup*>( collection.get() );
            if (isGrp) {
                NodesWList groupOutputs;
                isGrp->getNode()->getOutputs_mt_safe(groupOutputs);
                for (NodesWList::iterator it2 = groupOutputs.begin(); it2 != groupOutputs.end(); ++it2) {
                    outputsToAdd.push_back(*it2);
                }
            }
        }

        //If the node is a group, add all its inputs
        NodeGroup* isGrp = dynamic_cast<NodeGroup*>(output->getEffectInstance().get());
        if (isGrp) {
            NodesList inputOutputs;
            isGrp->getInputsOutputs(&inputOutputs, false);
            for (NodesList::iterator it2 = inputOutputs.begin(); it2 != inputOutputs.end(); ++it2) {
                outputsToAdd.push_back(*it2);
            }

        }

    }
    nodeOutputs.insert( nodeOutputs.end(), outputsToAdd.begin(), outputsToAdd.end() );
    for (NodesWList::iterator it = nodeOutputs.begin(); it != nodeOutputs.end(); ++it) {
        NodePtr node = it->lock();
        if (node) {
            addIdentityNodesRecursively(caller, node.get(), time, view, outputs, markedNodes);
        }
    }
} // addIdentityNodesRecursively

const CacheRetentionSignalsPtr&
Node::getRetentionSignals() const
{
    return _imp->retentionSignals;
}

bool
Node::shouldCacheOutput(bool isFrameVaryingOrAnimated,
                        double time,
                        ViewIdx view,
                        int /*visitsCount*/) const
{
    const unsigned reasons = computeRetentionReasons(isFrameVaryingOrAnimated, time, view);

    // renderRoI notes the static output itself, for every node, including those whose reasons stop before testing it.
    _imp->retentionSignals->noteReasons(reasons & ~CacheRetention::eReasonStaticOutput);

    return CacheRetention::admit(reasons, *_imp->retentionSignals);
}

// Does not stop at the first reason, because each one also weighs in the priority. Every test is one a node with no
// reason already paid for, so this costs at most what an uncached node always cost.
unsigned
Node::computeRetentionReasons(bool isFrameVaryingOrAnimated,
                              double time,
                              ViewIdx view) const
{
    using namespace CacheRetention;

    /*
     * Here is a list of reasons when caching is enabled for a node:
     * - It is references multiple times below in the graph
     * - Its single output has its settings panel opened,  meaning the user is actively editing the output
     * - The force caching parameter in the "Node" tab is checked
     * - We are in a recursive action (such as an analysis)
     * - The plug-in does temporal clip access
     * - Preview image is enabled (and Natron is not running in background)
     * - The node is a direct input of a viewer, this is to overcome linear graphs where all nodes would not be cached
     * - The node is not frame varying, meaning it will always produce the same image at any time
     * - The node is a roto node and it is being edited
     * - The node does not support tiles
     */

    std::list<const Node*> outputs;
    {
        std::list<const Node*> markedNodes;
        addIdentityNodesRecursively(this, this, time, view, &outputs, &markedNodes);
    }
    // A viewer without the GUI never pulls images, so it does not count as a reference.
    if (appPTR->isBackground()) {
        outputs.remove_if([](const Node* output) { return output->isEffectViewer() != 0; });
    }
    const std::size_t sz = outputs.size();
    const RotoDrawableItemPtr attachedStroke = _imp->paintStroke.lock();
    const bool strokeBeingEdited = attachedStroke && attachedStroke->getContext()->getNode()->isSettingsPanelVisible();
    unsigned reasons = 0;

    if (sz == 0) {
        // Nothing reads this output, so only an explicit request or a rotopaint internal node is a reason to keep it.
        if (isForceCachingEnabled()) {
            reasons |= eReasonForced;
        }
        if (strokeBeingEdited) {
            reasons |= eReasonRotoEditing;
        }

        return reasons;
    }

    if (sz > 1) {
        reasons |= eReasonMultipleOutputs;

        const std::uint64_t now = CacheRetention::nowNs();
        if (_imp->retentionSignals->panelScanDue(now)) {
            for (const Node* output : outputs) {
                if (output->isSettingsPanelVisible()) {
                    _imp->retentionSignals->notePanelOfOutput(now);
                    break;
                }
            }
        }
    } else {
        const Node* output = outputs.front();
        ViewerInstance* isViewer = output->isEffectViewer();
        if (isViewer) {
            int activeInputs[2];
            isViewer->getActiveInputs(activeInputs[0], activeInputs[1]);
            if ((output->getInput(activeInputs[0]).get() == this) || (output->getInput(activeInputs[1]).get() == this)) {
                reasons |= eReasonViewerInput;
            }
        }
        if (dynamic_cast<RotoPaint*>(output->getEffectInstance().get())) {
            // The roto internally makes multiple references to its input.
            reasons |= eReasonRotoInput;
        }
        if (!isFrameVaryingOrAnimated) {
            reasons |= eReasonStaticOutput;
        }
        if (output->isSettingsPanelVisible()) {
            reasons |= eReasonOutputPanel;
            _imp->retentionSignals->notePanelOfOutput(CacheRetention::nowNs());
        }
    }

    if (_imp->effect->doesTemporalClipAccess()) {
        reasons |= eReasonTemporalAccess;
    }
    if (!_imp->effect->supportsTiles()) {
        // The image is produced whole, and other RoIs will ask for it again.
        reasons |= eReasonNoTiles;
    }
    if (_imp->effect->getRecursionLevel() > 0) {
        // Inside getImage(), so likely an analysis pass that will ask again.
        reasons |= eReasonNestedRender;
    }
    NodeGroup* parentIsGroup = dynamic_cast<NodeGroup*>(getGroup().get());
    if (isForceCachingEnabled() || (parentIsGroup && parentIsGroup->getNode()->isForceCachingEnabled() && (parentIsGroup->getOutputNodeInput(false).get() == this))) {
        reasons |= eReasonForced;
    }
    if (isPreviewEnabled() && !appPTR->isBackground()) {
        // Computed again between previews and actual renders.
        reasons |= eReasonPreview;
    }
    // A roto node has an internal node tree, whose outputs say nothing about its panel.
    if ((isRotoPaintingNode() && isSettingsPanelVisible()) || strokeBeingEdited) {
        reasons |= eReasonRotoEditing;
    }

    return reasons;
} // Node::computeRetentionReasons

bool
Node::refreshMaskEnabledNess(int inputNb)
{
    std::map<int, MaskSelector>::iterator found = _imp->maskSelectors.find(inputNb);
    NodePtr inp = getInput(inputNb);
    bool changed = false;

    if ( found != _imp->maskSelectors.end() ) {
        KnobBoolPtr enabled = found->second.enabled.lock();
        assert(enabled);
        enabled->blockValueChanges();
        bool curValue = enabled->getValue();
        bool newValue = inp ? true : false;
        changed = curValue != newValue;
        if (changed) {
            // Each copy of a shared project derives this from its own input change, which is
            // shared already: shared too, it would land out of order with the inputs it follows.
            GraphEditRecorder::Suppress derived;
            enabled->setValue(newValue);
        }
        enabled->unblockValueChanges();
    }

    return changed;
}

bool
Node::refreshDraftFlagInternal(const std::vector<NodeWPtr>& inputs)
{
    bool hasDraftInput = false;

    for (std::size_t i = 0; i < inputs.size(); ++i) {
        NodePtr input = inputs[i].lock();
        if (input) {
            hasDraftInput |= input->isDraftModeUsed();
        }
    }
    hasDraftInput |= _imp->effect->supportsRenderQuality();
    bool changed;
    {
        QMutexLocker k(&_imp->pluginsPropMutex);
        changed = _imp->draftModeUsed != hasDraftInput;
        _imp->draftModeUsed = hasDraftInput;
    }

    return changed;
}

void
Node::refreshAllInputRelatedData(bool canChangeValues)
{
    refreshAllInputRelatedData( canChangeValues, getInputs_copy() );
}

bool
Node::refreshAllInputRelatedData(bool /*canChangeValues*/,
                                 const std::vector<NodeWPtr>& inputs)
{
    assert( QThread::currentThread() == qApp->thread() );
    inputRelatedDataRefreshes.fetch_add(1, std::memory_order_relaxed);
    RefreshingInputData_RAII _refreshingflag( _imp.get() );
    InputRelatedDataRefreshScope refreshing;
    {
        QMutexLocker k(&_imp->pluginsPropMutex);
        _imp->mustComputeInputRelatedData = false;
        _imp->inputRelatedDataRefreshedAt = inputEditGeneration;
    }
    bool hasChanged = false;
    hasChanged |= refreshDraftFlagInternal(inputs);

    bool loadingProject = getApp()->getProject()->isLoadingProject();
    ///if all non optional clips are connected, call getClipPrefs
    ///The clip preferences action is never called until all non optional clips have been attached to the plugin.
    /// EDIT: we allow calling getClipPreferences even if some non optional clip is not connected so that layer menus get properly created
    const bool canCallRefreshMetadata = true; // = !hasMandatoryInputDisconnected();

    if (canCallRefreshMetadata) {
        if (loadingProject) {
            //Nb: we clear the action cache because when creating the node many calls to getRoD and stuff might have returned
            //empty rectangles, but since we force the hash to remain what was in the project file, we might then get wrong RoDs returned
            _imp->effect->clearActionsCache();
        }

        double time = (double)getApp()->getTimeLine()->currentFrame();
        ///Render scale support might not have been set already because getRegionOfDefinition could have failed until all non optional inputs were connected
        if (_imp->effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsMaybe) {
            RectD rod;
            StatusEnum stat = _imp->effect->getRegionOfDefinition(getHashValue(), time, RenderScale::identity, ViewIdx(0), &rod);
            if (stat != eStatusFailed) {
                stat = _imp->effect->getRegionOfDefinition(getHashValue(), time, RenderScale::fromMipmapLevel(1), ViewIdx(0), &rod);
                if (stat != eStatusFailed) {
                    _imp->effect->setSupportsRenderScaleMaybe(EffectInstance::eSupportsYes);
                } else {
                    _imp->effect->setSupportsRenderScaleMaybe(EffectInstance::eSupportsNo);
                }
            }
        }
        // Renders compute their metadata per frame and need nothing from here. An OpenFX node
        // derives (and pushes to its clips) its time-invariant answer for its new state, and the
        // UI hook below follows the answer at the current frame.
        (void)_imp->effect->getTimeInvariantMetadata();
    }

    refreshChannelSelectors();

    registerProducedLayers();
    _imp->notifyLayerReferencesChanged();

    refreshIdentityState();

    _imp->effect->refreshCurrentFrameMetadata(getApp()->getTimeLine()->currentFrame(), false);

    if (loadingProject) {
        hasChanged |= refreshHashNow();
    }

    return hasChanged;
} // Node::refreshAllInputRelatedData

bool
Node::isInputRelatedDataDirty() const
{
    U64 refreshedAt;
    {
        QMutexLocker k(&_imp->pluginsPropMutex);
        if (_imp->mustComputeInputRelatedData) {
            return true;
        }
        refreshedAt = _imp->inputRelatedDataRefreshedAt;
    }

    return getUpstreamInputEditStamp() > refreshedAt;
}

void
Node::appendInputEditSources(std::vector<NodePtr>* sources) const
{
    if (!_imp->inputsInitialized) {
        return;
    }
    const std::vector<NodeWPtr> inputs = getInputs_copy();
    for (const NodeWPtr& weak : inputs) {
        NodePtr input = weak.lock();
        if (!input) {
            continue;
        }
        if (NodeGroup* isGroup = input->isPassThroughGroup()) {
            NodePtr output = isGroup->getOutputNode(false);
            if (output) {
                sources->push_back(std::move(output));
            }
        } else if (PrecompNode* isPrecomp = dynamic_cast<PrecompNode*>(input->getEffectInstance().get())) {
            NodePtr output = isPrecomp->getOutputNode();
            if (output) {
                upstreamStampsReadAPrecompOutput = true;
                sources->push_back(std::move(output));
            }
        } else if (NetworkBuilder* isBuilder = dynamic_cast<NetworkBuilder*>(input->getEffectInstance().get())) {
            NodePtr result = isBuilder->getResultNode();
            if (result) {
                sources->push_back(std::move(result));
            }
        }
        sources->push_back(std::move(input));
    }
    if (actsAsGroupInput(_imp->effect.get())) {
        NodeGroup* isGroup = dynamic_cast<NodeGroup*>(getGroup().get());
        NodePtr container = isGroup ? isGroup->getNode() : NodePtr();
        if (container) {
            sources->push_back(std::move(container));
        }
    }
}

U64
Node::getUpstreamInputEditStamp() const
{
    const U64 graphGeneration = LoopEnd::getGraphGeneration();
    if (graphGeneration != upstreamStampGraphGeneration) {
        ++upstreamStampEpoch;
        upstreamStampGraphGeneration = graphGeneration;
    }
    const U64 epoch = upstreamStampEpoch;
    auto memoized = [epoch](const Node* node) {
        return node->_imp->upstreamInputEditStampEpoch == epoch;
    };

    if (memoized(this)) {
        return _imp->upstreamInputEditStamp;
    }

    // Depth first and iterative, as a long chain would overflow the stack; each node's answer is
    // memoized when its sources are done, so a node below several paths is walked once.
    struct Frame {
        const Node* node;
        std::vector<NodePtr> sources;
        std::size_t next;
        U64 newest;
    };
    std::vector<Frame> stack;
    U64 visits = 0;
    auto push = [&stack, &visits](const Node* node) {
        ++visits;
        node->_imp->upstreamInputEditStampComputing = true;
        stack.push_back(Frame { node, std::vector<NodePtr>(), 0, 0 });
        node->appendInputEditSources(&stack.back().sources);
    };

    push(this);
    U64 result = 0;
    while (!stack.empty()) {
        Frame& frame = stack.back();
        if (frame.next < frame.sources.size()) {
            const Node* source = frame.sources[frame.next++].get();
            frame.newest = std::max(frame.newest, source->_imp->inputEditStamp);
            if (memoized(source)) {
                frame.newest = std::max(frame.newest, source->_imp->upstreamInputEditStamp);
            } else if (!source->_imp->upstreamInputEditStampComputing) {
                push(source);
            }
            continue;
        }
        const Node* done = frame.node;
        result = frame.newest;
        done->_imp->upstreamInputEditStamp = result;
        done->_imp->upstreamInputEditStampEpoch = epoch;
        done->_imp->upstreamInputEditStampComputing = false;
        stack.pop_back();
        if (!stack.empty()) {
            stack.back().newest = std::max(stack.back().newest, result);
        }
    }
    upstreamStampWalkVisits.fetch_add(visits, std::memory_order_relaxed);

    return result;
}

U64
Node::getUpstreamStampWalkVisitCount()
{
    return upstreamStampWalkVisits.load();
}

U64
Node::getUpstreamInputEditStampGraphGeneration()
{
    if (!isOnMainThread()) {
        return 0;
    }
    const U64 graphGeneration = LoopEnd::getGraphGeneration();

    return (graphGeneration == upstreamStampGraphGeneration) ? graphGeneration : 0;
}

void
Node::absorbGraphChangeOfOwnSources(U64 generation,
                                    bool sourcesChanged) const
{
    if ((generation == 0) || !isOnMainThread() || (upstreamStampGraphGeneration != generation) || (LoopEnd::getGraphGeneration() != generation + 1)) {
        return;
    }
    upstreamStampGraphGeneration = generation + 1;
    if (sourcesChanged) {
        invalidateUpstreamInputEditStampsFromHere();
    }
}

void
Node::invalidateUpstreamInputEditStampsFromHere() const
{
    if (upstreamStampsReadAPrecompOutput) {
        ++upstreamStampEpoch;

        return;
    }

    // The reverse of appendInputEditSources(). No memo is stored before those of its sources, and
    // each drop goes on to everything below, so below a node whose memo is already dropped every
    // memo is too, and the walk stops there.
    std::vector<const Node*> stack(1, this);
    std::vector<NodePtr> keepAlive;
    while (!stack.empty()) {
        const Node* node = stack.back();
        stack.pop_back();
        if (node->_imp->upstreamInputEditStampEpoch != upstreamStampEpoch) {
            continue;
        }
        node->_imp->upstreamInputEditStampEpoch = 0;

        auto pushNode = [&stack, &keepAlive](NodePtr dependent) {
            if (dependent) {
                stack.push_back(dependent.get());
                keepAlive.push_back(std::move(dependent));
            }
        };
        {
            QMutexLocker l(&node->_imp->outputsMutex);
            for (const NodeWPtr& output : node->_imp->guiOutputs) {
                pushNode(output.lock());
            }
            for (const NodeWPtr& output : node->_imp->outputs) {
                pushNode(output.lock());
            }
        }
        NodesList children;
        node->getChildrenMultiInstance(&children);
        for (NodePtr& child : children) {
            pushNode(std::move(child));
        }
        if (NodeGroup* isGroup = dynamic_cast<NodeGroup*>(node->_imp->effect.get())) {
            std::vector<NodePtr> groupInputs;
            isGroup->getInputs(&groupInputs, false);
            isGroup->getInputs(&groupInputs, true);
            for (NodePtr& groupInput : groupInputs) {
                pushNode(std::move(groupInput));
            }
        }
        if (NodeGroup* parentGroup = dynamic_cast<NodeGroup*>(node->getGroup().get())) {
            if (parentGroup->getOutputNode(false).get() == node) {
                pushNode(parentGroup->getNode());
            }
        }
        pushNode(node->getBuilderOfResultNode());
    }
}

void
Node::forceRefreshAllInputRelatedData()
{
    std::vector<NodePtr> below(1, shared_from_this());
    appendNodesDownstream(&below);
    for (const NodePtr& node : below) {
        node->markAllInputRelatedDataDirty();
    }

    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( _imp->effect.get() );
    if (isGroup) {
        // What is downstream of the container is not what is inside it, which its input nodes
        // lead to.
        below.clear();
        NodesList inputs;
        isGroup->getInputsOutputs(&inputs, false);
        for (NodesList::iterator it = inputs.begin(); it != inputs.end(); ++it) {
            if ( (*it) ) {
                below.push_back(*it);
            }
        }
        appendNodesDownstream(&below);
    }
    if (!getApp()->isCreatingNodeTree()) {
        std::set<const Node*> done;
        refreshInputRelatedDataInOrder(below, true, true, &done);
    }
    if (isGroup) {
        // The pass above refreshes the nodes inside the group and never the container, whose
        // metadata is its output node's; a container with a host layer knob (Write) lists its
        // own inputs' layers on it, so its selectors need refreshing here like a plain node's.
        if (_imp->layerKnob.lock()) {
            refreshChannelSelectors();
        }
    }
}

void
Node::markAllInputRelatedDataDirty()
{
    {
        QMutexLocker k(&_imp->pluginsPropMutex);
        _imp->mustComputeInputRelatedData = true;
    }
    if ( isRotoPaintingNode() ) {
        markRotoPaintTreeInputRelatedDataDirty();
    }
}

void
Node::markRotoPaintTreeInputRelatedDataDirty()
{
    RotoContextPtr roto = getRotoContext();
    assert(roto);
    NodesList rotoNodes;
    roto->getRotoPaintTreeNodes(&rotoNodes);
    for (NodesList::iterator it = rotoNodes.begin(); it != rotoNodes.end(); ++it) {
        (*it)->markAllInputRelatedDataDirty();
    }
}

void
Node::appendNodesDownstream(std::vector<NodePtr>* nodes)
{
    std::set<const Node*> seen;
    for (const NodePtr& node : *nodes) {
        seen.insert(node.get());
    }
    std::vector<NodePtr> outputs;
    for (std::size_t next = 0; next < nodes->size(); ++next) {
        outputs.clear();
        (*nodes)[next]->appendOutputsWithGroupRedirection(&outputs);
        for (NodePtr& output : outputs) {
            if (seen.insert(output.get()).second) {
                nodes->push_back(std::move(output));
            }
        }
    }
}

U64
Node::getInputRelatedDataRefreshCount()
{
    return inputRelatedDataRefreshes.load();
}

void
Node::refreshInputRelatedDataOf(const std::vector<NodePtr>& nodes)
{
    if (nodes.empty() || nodes.front()->getApp()->isCreatingNodeTree()) {
        return;
    }
    std::set<const Node*> done;
    refreshInputRelatedDataInOrder(nodes, true, true, &done);
}

void
Node::refreshInputRelatedDataInOrder(const std::vector<NodePtr>& roots,
                                     bool wholeRotoTrees,
                                     bool deferRotoTrees,
                                     std::set<const Node*>* done)
{
    assert(QThread::currentThread() == qApp->thread());
    LayerTableRefreshHold holdLayerTable;

    // One depth-first walk up the inputs, iterative as a long chain would overflow the stack,
    // gives every node after all of its inputs; a node below several paths is placed once. A clean
    // input outside roots is left as it is, with everything above it.
    std::set<const Node*> roster;
    for (const NodePtr& root : roots) {
        roster.insert(root.get());
    }
    struct Frame {
        NodePtr node;
        std::vector<NodePtr> inputs;
        std::size_t next;
    };
    auto inputsOf = [](const NodePtr& node) {
        std::vector<NodePtr> inputs;
        const int maxInputs = node->getNInputs();
        for (int i = 0; i < maxInputs; ++i) {
            NodePtr input = node->getInput(i);
            if (input) {
                inputs.push_back(std::move(input));
            }
        }
        // A container's selectors are refreshed after the nodes inside it.
        if (NodeGroup* isGroup = dynamic_cast<NodeGroup*>(node->_imp->effect.get())) {
            NodePtr output = isGroup->getOutputNode(false);
            if (output) {
                inputs.push_back(std::move(output));
            }
        }
        // A builder reads its result nodes, which are not its group output.
        if (NetworkBuilder* isBuilder = dynamic_cast<NetworkBuilder*>(node->_imp->effect.get())) {
            for (NodePtr& result : isBuilder->getResultNodes()) {
                inputs.push_back(std::move(result));
            }
        }

        return inputs;
    };
    std::vector<NodePtr> order;
    std::set<const Node*> placed;
    std::vector<Frame> stack;
    for (const NodePtr& root : roots) {
        if (!root || !placed.insert(root.get()).second) {
            continue;
        }
        stack.push_back(Frame { root, inputsOf(root), 0 });
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.next < frame.inputs.size()) {
                const NodePtr& input = frame.inputs[frame.next++];
                if (!placed.count(input.get()) && (roster.count(input.get()) || input->isInputRelatedDataDirty())) {
                    placed.insert(input.get());
                    NodePtr pushed = input;
                    stack.push_back(Frame { pushed, inputsOf(pushed), 0 });
                }
                continue;
            }
            order.push_back(std::move(frame.node));
            stack.pop_back();
        }
    }

    std::set<const Node*> deferred;
    if (deferRotoTrees) {
        for (const NodePtr& node : order) {
            if (node->isRotoPaintingNode() && node->isInputRelatedDataDirty()) {
                RotoContextPtr roto = node->getRotoContext();
                NodesList tree;
                // Without a bottom Merge the RotoPaint's refresh reaches none of its tree, whose
                // spare global Merges are then refreshed here like any other node.
                if (roto && roto->getRotoPaintBottomMergeNode()) {
                    roto->getRotoPaintTreeNodes(&tree);
                }
                for (NodesList::const_iterator it = tree.begin(); it != tree.end(); ++it) {
                    deferred.insert(it->get());
                }
            }
        }
    }

    for (const NodePtr& node : order) {
        if (done->count(node.get()) || deferred.count(node.get())) {
            continue;
        }
        // An earlier refresh in the pass may have run a callback deleting this node.
        if (!node->isActivated()) {
            continue;
        }
        if (node->isPassThroughGroup()) {
            // Its consumers read the nodes inside it, whose refresh is its own; as
            // forceRefreshAllInputRelatedData() does for a container.
            done->insert(node.get());
            if (node->_imp->layerKnob.lock()) {
                node->refreshChannelSelectors();
            }
            continue;
        }
        if (!node->isInputRelatedDataDirty()) {
            continue;
        }
        done->insert(node.get());
        const int maxInputs = node->getNInputs();
        std::vector<NodeWPtr> inputsCopy(maxInputs);
        for (int i = 0; i < maxInputs; ++i) {
            inputsCopy[i] = node->getInput(i);
        }
        node->refreshAllInputRelatedData(false, inputsCopy);
        if (node->isRotoPaintingNode()) {
            node->refreshRotoPaintTreeInputRelatedData(wholeRotoTrees, done);
        }
    }
}

void
Node::refreshRotoPaintTreeInputRelatedData(bool wholeTree,
                                           std::set<const Node*>* done)
{
    RotoContextPtr roto = getRotoContext();
    assert(roto);
    NodePtr bottomMerge = roto ? roto->getRotoPaintBottomMergeNode() : NodePtr();
    if (!bottomMerge) {
        return;
    }
    markRotoPaintTreeInputRelatedDataDirty();

    std::vector<NodePtr> roots;
    if (wholeTree) {
        NodesList tree;
        roto->getRotoPaintTreeNodes(&tree);
        roots.assign(tree.begin(), tree.end());
    }
    std::vector<NodePtr> below(1, bottomMerge);
    appendNodesDownstream(&below);
    roots.insert(roots.end(), below.begin(), below.end());
    refreshInputRelatedDataInOrder(roots, wholeTree, false, done);
}

bool
Node::refreshShownInputRelatedData(std::set<Node*>& visited)
{
    if (!visited.insert(this).second) {
        return false;
    }
    if (!isInputRelatedDataDirty()) {
        return false;
    }

    int shown[2] = { -1, -1 };
    ViewerInstance* isViewer = dynamic_cast<ViewerInstance*>(_imp->effect.get());
    if (isViewer) {
        isViewer->getActiveInputs(shown[0], shown[1]);
    }
    const int maxInputs = getNInputs();
    std::vector<NodeWPtr> inputsCopy(maxInputs);
    for (int i = 0; i < maxInputs; ++i) {
        NodePtr input = getInput(i);
        inputsCopy[i] = input;
        if (!input || (isViewer && (i != shown[0]) && (i != shown[1]))) {
            continue;
        }
        input->refreshShownInputRelatedData(visited);
    }

    bool hasChanged = refreshAllInputRelatedData(false, inputsCopy);

    if (isRotoPaintingNode()) {
        std::set<const Node*> done;
        done.insert(this);
        refreshRotoPaintTreeInputRelatedData(false, &done);
    }

    return hasChanged;
} // Node::refreshShownInputRelatedData

void
Node::refreshInputRelatedDataAfterInputChange()
{
    assert(QThread::currentThread() == qApp->thread());
    if (inputEditBatchDepth > 0) {
        inputEditBatchEdited.push_back(shared_from_this());

        return;
    }
    refreshInputRelatedDataAfterInputChanges(std::vector<NodePtr>(1, shared_from_this()));
}

void
Node::refreshInputRelatedDataAfterInputChanges(const std::vector<NodePtr>& edited)
{
    LayerTableRefreshHold holdLayerTable;

    for (const NodePtr& node : edited) {
        node->markAllInputRelatedDataDirty();
    }
    refreshShownDownstreamInputRelatedData(edited);

    std::set<Node*> visited;
    for (const NodePtr& node : edited) {
        NodeGroup* isGroup = dynamic_cast<NodeGroup*>(node->_imp->effect.get());
        if (isGroup) {
            // A container's inputs feed the nodes inside it, which are refreshed as nodes downstream
            // of the edit. A container with a host layer knob (Write) lists its own inputs' layers on
            // it, so its selectors are refreshed here like those of the node the edit is on.
            if (node->_imp->layerKnob.lock()) {
                node->refreshChannelSelectors();
            }
            continue;
        }
        node->refreshShownInputRelatedData(visited);
    }
}

Node::InputEditBatch::InputEditBatch(const AppInstancePtr& app)
    : _app(app)
{
    assert(QThread::currentThread() == qApp->thread());
    ++inputEditBatchDepth;
    ++layerTableRefreshHoldDepth;
    if (_app) {
        _app->beginInvalidExpressionRecheckBatch();
    }
}

Node::InputEditBatch::~InputEditBatch()
{
    // Rechecks first, so that the refresh below reads the expressions they restore. A recheck that
    // edits a node still lands in the batch.
    if (_app) {
        _app->endInvalidExpressionRecheckBatch();
    }
    if (--inputEditBatchDepth == 0) {
        std::vector<NodePtr> invalidated;
        std::vector<Node*> starts;
        for (const NodeWPtr& weak : inputEditBatchDataKindInvalidated) {
            NodePtr node = weak.lock();
            if (node) {
                starts.push_back(node.get());
                invalidated.push_back(node);
            }
        }
        inputEditBatchDataKindInvalidated.clear();
        invalidateEffectiveOutputDataKindCaches(starts);

        std::vector<NodePtr> edited;
        std::unordered_set<const Node*> seen;
        for (const NodeWPtr& weak : inputEditBatchEdited) {
            NodePtr node = weak.lock();
            if (node && node->isActivated() && seen.insert(node.get()).second) {
                edited.push_back(node);
            }
        }
        inputEditBatchEdited.clear();
        refreshInputRelatedDataAfterInputChanges(edited);
        emitLinksChangedDeferredToInputEditBatch();
    }
    releaseLayerTableRefreshHold();
}

void
Node::refreshShownDownstreamInputRelatedData()
{
    assert(QThread::currentThread() == qApp->thread());
    if (valueChangeCascadeDepth > 0) {
        valueChangeCascadeInputRelatedRefreshes.push_back(shared_from_this());

        return;
    }
    refreshShownDownstreamInputRelatedData(std::vector<NodePtr>(1, shared_from_this()));
}

void
Node::appendSettingsPanelCandidates(std::vector<std::pair<NodePtr, bool>>* candidates)
{
    QMutexLocker k(&panelVisibilityRegistryMutex);

    for (std::map<const Node*, NodeWPtr>::const_iterator it = nodesWithVisibleSettingsPanel.begin(); it != nodesWithVisibleSettingsPanel.end(); ++it) {
        NodePtr node = it->second.lock();
        if (node) {
            candidates->push_back(std::make_pair(std::move(node), true));
        }
    }
    for (std::map<const Node*, NodeWPtr>::const_iterator it = nodesWithDerivedPanelVisibility.begin(); it != nodesWithDerivedPanelVisibility.end(); ++it) {
        NodePtr node = it->second.lock();
        if (node) {
            candidates->push_back(std::make_pair(std::move(node), false));
        }
    }
}

void
Node::refreshShownSettingsPanels()
{
    assert(QThread::currentThread() == qApp->thread());

    std::vector<std::pair<NodePtr, bool>> candidates;
    appendSettingsPanelCandidates(&candidates);
    std::unordered_set<const Node*> handled;
    for (const std::pair<NodePtr, bool>& candidate : candidates) {
        const NodePtr& node = candidate.first;
        if (!(candidate.second || node->isSettingsPanelVisible()) || !handled.insert(node.get()).second) {
            continue;
        }
        node->refreshPanelInputRelatedData();
    }
}

void
Node::refreshShownDownstreamInputRelatedData(const std::vector<NodePtr>& edited)
{
    assert(QThread::currentThread() == qApp->thread());

    for (const NodePtr& node : edited) {
        node->_imp->inputEditStamp = ++inputEditGeneration;
        node->invalidateUpstreamInputEditStampsFromHere();
    }

    // The draft flag is the one piece of this data a render reads; it only reads the inputs'
    // flags, so it is settled here without reading a hash. A node whose flag the edit leaves as
    // it was changes nothing below it, so only the nodes below a change are visited.
    std::vector<NodePtr> pending;
    for (const NodePtr& node : edited) {
        if (node->_imp->effect && node->refreshDraftFlagInternal(node->getInputs_copy())) {
            node->appendDraftFlagDependents(&pending);
        }
    }
    for (std::size_t next = 0; next < pending.size(); ++next) {
        NodePtr node = std::move(pending[next]);
        countDownstreamWalkVisit();
        if (node->_imp->effect && node->refreshDraftFlagInternal(node->getInputs_copy())) {
            node->appendDraftFlagDependents(&pending);
        }
    }

    // The rest is what panels and the node graph show: the nodes whose settings panel is visible,
    // and those showing a missing-channel message the edit may have resolved, are refreshed now if
    // the edit left them dirty. The others are refreshed when their panel is shown
    // (refreshPanelInputRelatedData()). The edited nodes are left to the caller.
    std::unordered_set<const Node*> handled;
    for (const NodePtr& node : edited) {
        handled.insert(node.get());
    }
    std::vector<std::pair<NodePtr, bool>> candidates;
    appendSettingsPanelCandidates(&candidates);
    {
        NodesList owners;
        getNodesOwningChannelSelectorMessage(&owners);
        for (NodesList::iterator it = owners.begin(); it != owners.end(); ++it) {
            candidates.push_back(std::make_pair(*it, true));
        }
    }
    for (const std::pair<NodePtr, bool>& candidate : candidates) {
        const NodePtr& node = candidate.first;
        if (handled.count(node.get()) || !(candidate.second || node->isSettingsPanelVisible())) {
            continue;
        }
        handled.insert(node.get());
        if (node->isInputRelatedDataDirty()) {
            node->refreshPanelInputRelatedData();
        }
    }

    // A viewer's layer menu and displayed format are on screen with its panel closed. The format
    // reaches the viewer only through the current-frame hook, which a metadata comparison on the
    // viewer's own answer would not run for a format change upstream, so it is forced. One call
    // per viewer below the edit, not per node.
    std::list<ViewerInstance*> viewers;
    if ((edited.size() != 1) || !edited.front()->getDownstreamViewersOfOwnEdit(&viewers)) {
        viewers.clear();
        getViewersDownstreamOf(std::list<NodePtr>(edited.begin(), edited.end()), &viewers);
    }
    for (ViewerInstance* viewer : viewers) {
        NodePtr node = viewer->getNode();
        if (!node || !handled.insert(node.get()).second) {
            continue;
        }
        viewer->onChannelsSelectorRefreshed();
        viewer->refreshCurrentFrameMetadata(node->getApp()->getTimeLine()->currentFrame(), true);
    }
}

Node::InputRelatedDataRefreshDeferral::InputRelatedDataRefreshDeferral()
{
    ++inputRelatedDataRefreshDeferralDepth;
}

Node::InputRelatedDataRefreshDeferral::~InputRelatedDataRefreshDeferral()
{
    --inputRelatedDataRefreshDeferralDepth;
}

bool
Node::canRunMainThreadMetadataRefresh() const
{
    if (QThread::currentThread() != qApp->thread()) {
        return false;
    }
    if ((hashComputeDepth > 0) || (inputRelatedDataRefreshDeferralDepth > 0)) {
        return false;
    }
    if (!_imp->effect || !isNodeCreated() || !isActivated()) {
        return false;
    }
    {
        QMutexLocker k(&_imp->isBeingDestroyedMutex);
        if (_imp->isBeingDestroyed) {
            return false;
        }
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || project->isProjectClosing()) {
        return false;
    }
    // While the project loads or a node tree is created, only the refresh that follows covers it.
    if ((app->isCreatingNodeTree() || project->isLoadingProject()) && (inputRelatedDataRefreshDepth == 0)) {
        return false;
    }

    return true;
}

void
Node::refreshPanelInputRelatedData()
{
    // A refresh already running orders the nodes it reaches itself, inputs first.
    if ((inputRelatedDataRefreshDepth > 0) || !canRunMainThreadMetadataRefresh()) {
        return;
    }
    if (isInputRelatedDataDirty()) {
        std::set<Node*> visited;
        refreshShownInputRelatedData(visited);
    } else {
        _imp->effect->refreshCurrentFrameMetadata(getApp()->getTimeLine()->currentFrame(), false);
    }
}

bool
Node::isDraftModeUsed() const
{
    QMutexLocker k(&_imp->pluginsPropMutex);

    return _imp->draftModeUsed;
}

void
Node::setPosition(double x,
                  double y)
{
    setLayoutFromGuiPosition(x, y);
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (gui) {
        gui->setPosition(x, y);
    }
}

void
Node::getPosition(double *x,
                  double *y) const
{
    QMutexLocker k(&_imp->layoutMutex);

    *x = _imp->posX;
    *y = _imp->posY;
}

void
Node::setSize(double w,
              double h)
{
    setLayoutFromGuiSize(w, h);
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (gui) {
        gui->setSize(w, h);
    }
}

void
Node::getSize(double* w,
              double* h) const
{
    {
        QMutexLocker k(&_imp->layoutMutex);
        if (_imp->hasSizeSet) {
            *w = _imp->sizeW;
            *h = _imp->sizeH;

            return;
        }
    }
    // A node that was never sized is laid out by its GUI.
    NodeGuiIPtr gui = _imp->guiPointer.lock();
    if (gui) {
        gui->getSize(w, h);

        return;
    }
    *w = 0.;
    *h = 0.;
}

bool
Node::hasSize() const
{
    QMutexLocker k(&_imp->layoutMutex);

    return _imp->hasSizeSet;
}

void
Node::clearSize()
{
    {
        QMutexLocker k(&_imp->layoutMutex);

        if (!_imp->hasSizeSet) {
            return;
        }
        _imp->hasSizeSet = false;
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
}

bool
Node::getColor(double* r,
               double *g,
               double* b) const
{
    {
        QMutexLocker k(&_imp->layoutMutex);
        if (_imp->userColorSet) {
            *r = _imp->userColor[0];
            *g = _imp->userColor[1];
            *b = _imp->userColor[2];

            return true;
        }
    }
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (gui) {
        gui->getColor(r, g, b);

        return true;
    }
    *r = 0.;
    *g = 0.;
    *b = 0.;

    return false;
}

void
Node::setColor(double r,
               double g,
               double b)
{
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (!gui) {
        setLayoutFromGuiUserColor(true, r, g, b);

        return;
    }
    gui->setColor(r, g, b);
    // The GUI drops a colour close to the category colour, which only it knows. A backdrop's
    // colour is its body rather than a user colour, so the GUI never reports one for it.
    setLayoutFromGuiUserColor(isBackdropNode() || gui->hasUserColor(), r, g, b);
}

bool
Node::hasUserColor() const
{
    QMutexLocker k(&_imp->layoutMutex);

    return _imp->userColorSet;
}

void
Node::getUserColor(double* r,
                   double* g,
                   double* b) const
{
    QMutexLocker k(&_imp->layoutMutex);

    *r = _imp->userColor[0];
    *g = _imp->userColor[1];
    *b = _imp->userColor[2];
}

void
Node::resetColor()
{
    setLayoutFromGuiUserColor(false, 0., 0., 0.);
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (gui) {
        gui->clearUserColor();
    }
}

void
Node::setLayoutFromGuiPosition(double x,
                               double y)
{
    {
        QMutexLocker k(&_imp->layoutMutex);

        _imp->posX = x;
        _imp->posY = y;
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
}

void
Node::setLayoutFromGuiSize(double w,
                           double h)
{
    {
        QMutexLocker k(&_imp->layoutMutex);

        _imp->sizeW = w;
        _imp->sizeH = h;
        _imp->hasSizeSet = true;
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
}

void
Node::setLayoutFromGuiUserColor(bool hasColor,
                                double r,
                                double g,
                                double b)
{
    bool changed;
    {
        QMutexLocker k(&_imp->layoutMutex);

        const double newColor[3] = { hasColor ? r : 0., hasColor ? g : 0., hasColor ? b : 0. };
        changed = (_imp->userColorSet != hasColor) || (_imp->userColor[0] != newColor[0])
            || (_imp->userColor[1] != newColor[1]) || (_imp->userColor[2] != newColor[2]);
        _imp->userColorSet = hasColor;
        _imp->userColor[0] = newColor[0];
        _imp->userColor[1] = newColor[1];
        _imp->userColor[2] = newColor[2];
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
    if (changed) {
        Q_EMIT userColorChanged();
    }
}

void
Node::setNodeGuiPointer(const NodeGuiIPtr& gui)
{
    assert( !_imp->guiPointer.lock() );
    assert( QThread::currentThread() == qApp->thread() );
    _imp->guiPointer = gui;
}

NodeGuiIPtr
Node::getNodeGui() const
{
    return _imp->guiPointer.lock();
}

bool
Node::isUserSelected() const
{
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (!gui) {
        return false;
    }

    return gui->isUserSelected();
}

bool
Node::isSettingsPanelMinimized() const
{
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (!gui) {
        return false;
    }

    return gui->isSettingsPanelMinimized();
}

bool
Node::isSettingsPanelVisibleInternal(std::set<const Node*>& recursionList) const
{
    NodeGuiIPtr gui = _imp->guiPointer.lock();

    if (!gui) {
        return false;
    }
    NodePtr parent = _imp->multiInstanceParent.lock();
    if (parent) {
        return parent->isSettingsPanelVisible();
    }

    if ( recursionList.find(this) != recursionList.end() ) {
        return false;
    }
    recursionList.insert(this);

    {
        for (KnobLinkList::iterator it = _imp->nodeLinks.begin(); it != _imp->nodeLinks.end(); ++it) {
            NodePtr masterNode = it->masterNode.lock();
            if ( masterNode && (masterNode.get() != this) && masterNode->isSettingsPanelVisibleInternal(recursionList) ) {
                return true;
            }
        }
    }

    return gui->isSettingsPanelVisible();
}

bool
Node::isSettingsPanelVisible() const
{
    std::set<const Node*> tmplist;

    return isSettingsPanelVisibleInternal(tmplist);
}

void
Node::noteSettingsPanelVisibility(bool visible)
{
    {
        QMutexLocker k(&panelVisibilityRegistryMutex);

        if (visible) {
            nodesWithVisibleSettingsPanel[this] = weak_from_this();
        } else {
            nodesWithVisibleSettingsPanel.erase(this);
        }
    }
    if (EffectInstancePtr effect = getEffectInstance()) {
        effect->onSettingsPanelVisibilityChanged(visible);
    }
}

void
Node::refreshDerivedPanelVisibilityRegistration()
{
    bool derived = bool(_imp->multiInstanceParent.lock());
    if (!derived) {
        QMutexLocker l(&_imp->nodeLinksMutex);
        for (KnobLinkList::const_iterator it = _imp->nodeLinks.begin(); it != _imp->nodeLinks.end(); ++it) {
            NodePtr masterNode = it->masterNode.lock();
            if (masterNode && (masterNode.get() != this)) {
                derived = true;
                break;
            }
        }
    }
    QMutexLocker k(&panelVisibilityRegistryMutex);
    if (derived) {
        nodesWithDerivedPanelVisibility[this] = weak_from_this();
    } else {
        nodesWithDerivedPanelVisibility.erase(this);
    }
}

void
Node::attachRotoItem(const RotoDrawableItemPtr& stroke)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->paintStroke = stroke;
    // The hash reads the attached item, so the stored one must not predate it.
    computeHash();
}

RotoDrawableItemPtr
Node::getAttachedRotoItem() const
{
    return _imp->paintStroke.lock();
}

void
Node::declareNodeVariableToPython(const std::string& nodeName)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (getScriptName_mt_safe().empty()) {
        return;
    }
    KnobHelper::moveExpressionFunctionsGeneration();
    const std::string script = makeNodeVariableDeclarationScript(nodeName);
    if (script.empty()) {
        return;
    }
    std::string output;
    std::string err;
    if (!appPTR->isBackground()) {
        getApp()->printAutoDeclaredVariable(script);
    }
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, &output)) {
        qDebug() << err.c_str();
    }
}

std::string
Node::makeNodeVariableDeclarationScript(const std::string& nodeName)
{
    if ( NATRON_PYTHON_NAMESPACE::isKeyword(nodeName) ) {
        throw std::runtime_error(nodeName + " is a Python keyword");
    }

    PythonGILLocker pgl;
    PyObject* mainModule = appPTR->getMainModule();
    assert(mainModule);

    std::string appID = getApp()->getAppIDString();
    std::string nodeFullName = appID + "." + nodeName;
    bool alreadyDefined = false;
    PyObject* nodeObj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(nodeFullName, mainModule, &alreadyDefined);
    assert(nodeObj);
    Q_UNUSED(nodeObj);

    if (alreadyDefined) {
        return std::string();
    }
    std::stringstream ss;
    ss << nodeFullName << " = " << appID << ".getNode(\"" << nodeName << "\")\n";
#ifdef DEBUG
    ss << "if not " << nodeFullName << ":\n";
    ss << "    print(\"[BUG]: " << nodeFullName << " does not exist!\")\n";
#endif

    return ss.str();
}

void
Node::setNodeVariableToPython(const std::string& oldName,
                              const std::string& newName)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (getScriptName_mt_safe().empty()) {
        return;
    }
    if (_imp->pythonDeclarationDeferred) {
        return;
    }
    KnobHelper::moveExpressionFunctionsGeneration();
    QString appID = QString::fromUtf8( getApp()->getAppIDString().c_str() );
    QString str = QString( appID + QString::fromUtf8(".%1 = ") + appID + QString::fromUtf8(".%2\ndel ") + appID + QString::fromUtf8(".%2\n") ).arg( QString::fromUtf8( newName.c_str() ) ).arg( QString::fromUtf8( oldName.c_str() ) );
    std::string script = str.toStdString();
    std::string err;
    if ( !appPTR->isBackground() ) {
        getApp()->printAutoDeclaredVariable(script);
    }
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0) ) {
        qDebug() << err.c_str();
    }
}

void
Node::deleteNodeVariableToPython(const std::string& nodeName)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
   if (getScriptName_mt_safe().empty()) {
        return;
    }
    KnobHelper::moveExpressionFunctionsGeneration();
    const std::string script = makeNodeVariableDeletionScript(nodeName);
    if (script.empty()) {
        return;
    }
    std::string err;
    if (!appPTR->isBackground()) {
        getApp()->printAutoDeclaredVariable(script);
    }
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        qDebug() << err.c_str();
    }
}

std::string
Node::makeNodeVariableDeletionScript(const std::string& nodeName)
{
    if (getParentMultiInstance()) {
        return std::string();
    }

    AppInstancePtr app = getApp();
    if (!app) {
        return std::string();
    }
    // A node destroyed long after it was deactivated, as when an undone creation is dropped, may
    // have had its name taken by a new node since: the variable is that node's then.
    const NodePtr holder = app->getNodeByFullySpecifiedName(nodeName);
    if (holder && (holder.get() != this)) {
        return std::string();
    }
    std::string nodeFullName = app->getAppIDString() + "." + nodeName;
    bool alreadyDefined = false;
    PyObject* nodeObj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(nodeFullName, appPTR->getMainModule(), &alreadyDefined);
    assert(nodeObj);
    Q_UNUSED(nodeObj);
    if (!alreadyDefined) {
        return std::string();
    }

    return "del " + nodeFullName + "\n";
}

void
Node::declarePythonFields()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (getScriptName_mt_safe().empty() || _imp->pythonDeclarationDeferred) {
        return;
    }
    KnobHelper::moveExpressionFunctionsGeneration();
    std::string script = makePythonFieldsScript();
    if (!script.empty()) {
        if (!appPTR->isBackground()) {
            getApp()->printAutoDeclaredVariable(script);
        }
        std::string err;
        std::string output;
        if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, &output)) {
            qDebug() << err.c_str();
        }
    }
} // Node::declarePythonFields

std::string
Node::makePythonFieldsScript()
{
    PythonGILLocker pgl;

    if ( !getGroup() ) {
        return std::string();
    }

    std::locale locale;
    std::string nodeName = getFullyQualifiedName();
    std::string appID = getApp()->getAppIDString();
    bool alreadyDefined = false;
    std::string nodeFullName = appID + "." + nodeName;
    PyObject* nodeObj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(nodeFullName, NATRON_PYTHON_NAMESPACE::getMainModule(), &alreadyDefined);
    assert(nodeObj);
    Q_UNUSED(nodeObj);
    if (!alreadyDefined) {
        qDebug() << QString::fromUtf8("declarePythonFields(): attribute ") + QString::fromUtf8( nodeFullName.c_str() ) + QString::fromUtf8(" is not defined");
        throw std::logic_error(std::string("declarePythonFields(): attribute ") + nodeFullName + " is not defined");
    }


    std::stringstream ss;
#ifdef DEBUG
    ss << "if not " << nodeFullName << ":\n";
    ss << "    print(\"[BUG]: " << nodeFullName << " is not defined!\")\n";
#endif
    const KnobsVec& knobs = getKnobs();
    for (U32 i = 0; i < knobs.size(); ++i) {
        const std::string& knobName = knobs[i]->getName();
        if ( !knobName.empty() && (knobName.find(" ") == std::string::npos) && !std::isdigit(knobName[0], locale) ) {
            if ( PyObject_HasAttrString( nodeObj, knobName.c_str() ) ) {
                continue;
            }
            ss << nodeFullName <<  "." << knobName << " = ";
            ss << nodeFullName << ".getParam(\"" << knobName << "\")\n";
        }
    }

    return ss.str();
} // Node::makePythonFieldsScript

void
Node::removeParameterFromPython(const std::string& parameterName)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (getScriptName_mt_safe().empty() || _imp->pythonDeclarationDeferred) {
        return;
    }
    KnobHelper::moveExpressionFunctionsGeneration();
    PythonGILLocker pgl;
    std::string appID = getApp()->getAppIDString();
    std::string nodeName = getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    bool alreadyDefined = false;
    PyObject* nodeObj = NATRON_PYTHON_NAMESPACE::getAttrRecursive(nodeFullName, NATRON_PYTHON_NAMESPACE::getMainModule(), &alreadyDefined);
    assert(nodeObj);
    Q_UNUSED(nodeObj);
    if (!alreadyDefined) {
        qDebug() << QString::fromUtf8("removeParameterFromPython(): attribute ") + QString::fromUtf8( nodeFullName.c_str() ) + QString::fromUtf8(" is not defined");
        throw std::logic_error(std::string("removeParameterFromPython(): attribute ") + nodeFullName + " is not defined");
    }
    // declarePythonFields() skips knobs whose name is not a valid Python identifier, so those have
    // no attribute to delete.
    if (!PyObject_HasAttrString(nodeObj, parameterName.c_str())) {
        return;
    }
    std::string script = "del " + nodeFullName + "." + parameterName;
    if ( !appPTR->isBackground() ) {
        getApp()->printAutoDeclaredVariable(script);
    }
    std::string err;
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0) ) {
        qDebug() << err.c_str();
    }
}

void
Node::declareAllPythonAttributes()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    try {
        declareNodeVariableToPython( getFullyQualifiedName() );
        declarePythonFields();
        if (_imp->curveContext) {
            declareRotoPythonField();
        }
        if (_imp->trackContext) {
            declareTrackerPythonField();
        }
    } catch (const std::exception& e) {
        qDebug() << e.what();
    }
}

std::string
Node::getKnobChangedCallback() const
{
    KnobStringPtr s = _imp->knobChangedCallback.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getInputChangedCallback() const
{
    KnobStringPtr s = _imp->inputChangedCallback.lock();

    return s ? s->getValue() : std::string();
}

void
Node::Implementation::runOnNodeCreatedCBInternal(const std::string& cb,
                                                 bool userEdited)
{
    std::vector<std::string> args;
    std::string error;
    if (_publicInterface->getScriptName_mt_safe().empty()) {
        return;
    }
    try {
        NATRON_PYTHON_NAMESPACE::getFunctionArguments(cb, &error, &args);
    } catch (const std::exception& e) {
        _publicInterface->getApp()->appendToScriptEditor( std::string("Failed to get signature onNodeCreated callback: ")
                                                          + e.what() );

        return;
    }

    if ( !error.empty() ) {
        _publicInterface->getApp()->appendToScriptEditor("Failed to get signature onNodeCreated callback: " + error);

        return;
    }

    std::string signatureError;
    signatureError.append("The on node created callback supports the following signature(s):\n");
    signatureError.append("- callback(thisNode,app,userEdited)");
    if (args.size() != 3) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onNodeCreated callback: " + signatureError);

        return;
    }

    if ( (args[0] != "thisNode") || (args[1] != "app") || (args[2] != "userEdited") ) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onNodeCreated callback: " + signatureError);

        return;
    }

    std::string appID = _publicInterface->getApp()->getAppIDString();
    std::string scriptName = _publicInterface->getScriptName_mt_safe();
    if ( scriptName.empty() ) {
        return;
    }
    std::stringstream ss;
    ss << cb << "(" << appID << "." << _publicInterface->getFullyQualifiedName() << "," << appID << ",";
    if (userEdited) {
        ss << "True";
    } else {
        ss << "False";
    }
    ss << ")\n";
    std::string output;
    std::string script = ss.str();
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, &output) ) {
        _publicInterface->getApp()->appendToScriptEditor("Failed to run onNodeCreated callback: " + error);
    } else if ( !output.empty() ) {
        _publicInterface->getApp()->appendToScriptEditor(output);
    }
} // Node::Implementation::runOnNodeCreatedCBInternal

void
Node::Implementation::runOnNodeDeleteCBInternal(const std::string& cb)
{
    std::vector<std::string> args;
    std::string error;

    try {
        NATRON_PYTHON_NAMESPACE::getFunctionArguments(cb, &error, &args);
    } catch (const std::exception& e) {
        _publicInterface->getApp()->appendToScriptEditor( std::string("Failed to get signature of onNodeDeletion callback: ")
                                                          + e.what() );

        return;
    }

    if ( !error.empty() ) {
        _publicInterface->getApp()->appendToScriptEditor("Failed to get signature of onNodeDeletion callback: " + error);

        return;
    }

    std::string signatureError;
    signatureError.append("The on node deletion callback supports the following signature(s):\n");
    signatureError.append("- callback(thisNode,app)");
    if (args.size() != 2) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onNodeDeletion callback: " + signatureError);

        return;
    }

    if ( (args[0] != "thisNode") || (args[1] != "app") ) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onNodeDeletion callback: " + signatureError);

        return;
    }

    std::string appID = _publicInterface->getApp()->getAppIDString();
    std::stringstream ss;
    ss << cb << "(" << appID << "." << _publicInterface->getFullyQualifiedName() << "," << appID << ")\n";

    std::string err;
    std::string output;
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(ss.str(), &err, &output) ) {
        _publicInterface->getApp()->appendToScriptEditor("Failed to run onNodeDeletion callback: " + err);
    } else if ( !output.empty() ) {
        _publicInterface->getApp()->appendToScriptEditor(output);
    }
}

void
Node::Implementation::runOnNodeCreatedCB(bool userEdited)
{
    if (!isPartOfProject) {
        return;
    }
    std::string cb = _publicInterface->getApp()->getProject()->getOnNodeCreatedCB();
    NodeCollectionPtr group = _publicInterface->getGroup();

    if (!group) {
        return;
    }
    if ( !cb.empty() ) {
        runOnNodeCreatedCBInternal(cb, userEdited);
    }

    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( group.get() );
    KnobStringPtr nodeCreatedCbKnob = nodeCreatedCallback.lock();
    if (!nodeCreatedCbKnob && isGroup) {
        cb = isGroup->getNode()->getAfterNodeCreatedCallback();
    } else if (nodeCreatedCbKnob) {
        cb = nodeCreatedCbKnob->getValue();
    }
    if ( !cb.empty() ) {
        runOnNodeCreatedCBInternal(cb, userEdited);
    }
}

RenderEnginePtr
Node::Implementation::renderEngine() const
{
    OutputEffectInstance* isOutput = dynamic_cast<OutputEffectInstance*>(effect.get());
    RenderEnginePtr engine = isOutput ? isOutput->getRenderEngine() : RenderEnginePtr();
    assert(engine || !isOutput || activationPending);

    return engine;
}

void
Node::Implementation::runOnNodeDeleteCB()
{
    if (!isPartOfProject) {
        return;
    }

    if (_publicInterface->getScriptName_mt_safe().empty()) {
        return;
    }
    std::string cb = _publicInterface->getApp()->getProject()->getOnNodeDeleteCB();
    NodeCollectionPtr group = _publicInterface->getGroup();

    if (!group) {
        return;
    }
    if ( !cb.empty() ) {
        runOnNodeDeleteCBInternal(cb);
    }


    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( group.get() );
    KnobStringPtr nodeDeletedKnob = nodeRemovalCallback.lock();
    if (!nodeDeletedKnob && isGroup) {
        NodePtr grpNode = isGroup->getNode();
        if (grpNode) {
            cb = grpNode->getBeforeNodeRemovalCallback();
        }
    } else if (nodeDeletedKnob) {
        cb = nodeDeletedKnob->getValue();
    }
    if ( !cb.empty() ) {
        runOnNodeDeleteCBInternal(cb);
    }
}

std::string
Node::getBeforeRenderCallback() const
{
    KnobStringPtr s = _imp->beforeRender.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getBeforeFrameRenderCallback() const
{
    KnobStringPtr s = _imp->beforeFrameRender.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getAfterRenderCallback() const
{
    KnobStringPtr s = _imp->afterRender.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getAfterFrameRenderCallback() const
{
    KnobStringPtr s = _imp->afterFrameRender.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getAfterNodeCreatedCallback() const
{
    KnobStringPtr s = _imp->nodeCreatedCallback.lock();

    return s ? s->getValue() : std::string();
}

std::string
Node::getBeforeNodeRemovalCallback() const
{
    KnobStringPtr s = _imp->nodeRemovalCallback.lock();

    return s ? s->getValue() : std::string();
}

void
Node::runInputChangedCallback(int index)
{
    std::string cb = getInputChangedCallback();

    if ( !cb.empty() ) {
        _imp->runInputChangedCallback(index, cb);
    }
}

void
Node::Implementation::runInputChangedCallback(int index,
                                              const std::string& cb)
{
    // Undoing or redoing recorded edits replays what the callback did, so it must not run again.
    AppInstancePtr app = _publicInterface->getApp();
    if (app && app->isReplayingUndo()) {
        return;
    }

    std::vector<std::string> args;
    std::string error;

    try {
        NATRON_PYTHON_NAMESPACE::getFunctionArguments(cb, &error, &args);
    } catch (const std::exception& e) {
        _publicInterface->getApp()->appendToScriptEditor( std::string("Failed to get signature of onInputChanged callback: ")
                                                          + e.what() );

        return;
    }

    if ( !error.empty() ) {
        _publicInterface->getApp()->appendToScriptEditor("Failed to get signature of onInputChanged callback: " + error);

        return;
    }

    std::string signatureError;
    signatureError.append("The on input changed callback supports the following signature(s):\n");
    signatureError.append("- callback(inputIndex,thisNode,thisGroup,app)");
    if (args.size() != 4) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onInputChanged callback: " + signatureError);

        return;
    }

    if ( (args[0] != "inputIndex") || (args[1] != "thisNode") || (args[2] != "thisGroup") || (args[3] != "app") ) {
        _publicInterface->getApp()->appendToScriptEditor("Wrong signature of onInputChanged callback: " + signatureError);

        return;
    }

    std::string appID = _publicInterface->getApp()->getAppIDString();
    NodeCollectionPtr collection = _publicInterface->getGroup();
    assert(collection);
    if (!collection) {
        return;
    }

    std::string thisGroupVar;
    NodeGroup* isParentGrp = dynamic_cast<NodeGroup*>( collection.get() );
    if (isParentGrp) {
        std::string nodeName = isParentGrp->getNode()->getFullyQualifiedName();
        std::string nodeFullName = appID + "." + nodeName;
        thisGroupVar = nodeFullName;
    } else {
        thisGroupVar = appID;
    }

    std::stringstream ss;
    ss << cb << "(" << index << "," << appID << "." << _publicInterface->getFullyQualifiedName() << "," << thisGroupVar << "," << appID << ")\n";

    std::string script = ss.str();
    std::string output;
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, &output) ) {
        _publicInterface->getApp()->appendToScriptEditor( tr("Failed to execute callback: %1").arg( QString::fromUtf8( error.c_str() ) ).toStdString() );
    } else {
        if ( !output.empty() ) {
            _publicInterface->getApp()->appendToScriptEditor(output);
        }
    }
} // Node::Implementation::runInputChangedCallback

int
Node::getMaskChannel(int inputNb, const std::list<ImageLayerDesc>& availableLayers, ImageLayerDesc* comps) const
{
    *comps = ImageLayerDesc::getNoneComponents();

    std::map<int, MaskSelector >::const_iterator it = _imp->maskSelectors.find(inputNb);

    if ( it == _imp->maskSelectors.end() ) {
        return -1;
    }
    KnobChannelSelectPtr channel = it->second.channel.lock();
    if (!channel) {
        return -1;
    }
    int channelIndex = -1;
    ImageLayerDesc layer;
    if (!channel->resolve(availableLayers, &layer, &channelIndex)) {
        return -1;
    }
    *comps = layer;

    return channelIndex;
}

void
Node::refreshChannelSelectors()
{
    if ( !isNodeCreated() ) {
        return;
    }

    _imp->effect->onChannelsSelectorRefreshed();

    if (checkSelectedChannelsPresent(0)) {
        clearChannelSelectorMessage();
    }

    Q_EMIT layerListRefreshed();
    s_layerSelectionChanged();
}

void
Node::relistLayerKnobs()
{
    Q_EMIT layerListRefreshed();
}

double
Node::getHostMixingValue(double time,
                         ViewIdx view) const
{
    KnobDoublePtr mix = _imp->mixWithSource.lock();

    return mix ? mix->getValueAtTime(time, 0, view) : 1.;
}

std::optional<PortDescriptor>
Node::getInputPortDescriptor(int inputNb) const
{
    const NetworkPorts* network = networkPortsOf(_imp->effect.get());

    return network ? network->getInputPortDescriptor(inputNb) : std::nullopt;
}

std::vector<OutputPortDescriptor>
Node::getOutputPorts() const
{
    const NetworkPorts* network = networkPortsOf(_imp->effect.get());

    return network ? network->getOutputPorts() : std::vector<OutputPortDescriptor>();
}

bool
Node::hasNoOutputs() const
{
    const NetworkPorts* network = networkPortsOf(_imp->effect.get());

    return network && !network->hasVaryingOutputs() && network->getOutputPorts().empty();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Node.cpp"

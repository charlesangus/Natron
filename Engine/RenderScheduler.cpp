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

#include "RenderScheduler.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include <QDateTime>
#include <QDebug>
#include <QMutexLocker>
#include <QRunnable>
#include <QString>
#include <QThread>
#include <QThreadPool>

#include <unistd.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/CacheRetention.h"
#include "Engine/GPUContextPool.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/Image.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/NonKeyParams.h"
#include "Engine/OSGLContext.h"
#include "Engine/OpenMPThreads.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/PoolQueueWait.h"
#include "Engine/RectD.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderStats.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Global/FloatingPointExceptions.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/CacheEntry.h"
#include "Engine/Gpu/GpuDownscale.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

FrameFuture::FrameFuture()
    : _mutex()
    , _finishedCond()
    , _finished(false)
    , _retCode(EffectInstance::eRenderRoIRetCodeOk)
    , _rootPlanes()
{
}

FrameFuture::~FrameFuture()
{
}

namespace {

std::atomic<int> gPoolThreadWaits { 0 };

} // namespace

EffectInstance::RenderRoIRetCode
FrameFuture::wait()
{
    if (QThreadPool::globalInstance()->contains(QThread::currentThread())) {
        ++gPoolThreadWaits;
        qWarning("RenderScheduler: a frame was waited for on a thread of the global pool, which may deadlock");
    }
    assert(!QThreadPool::globalInstance()->contains(QThread::currentThread()));

    QMutexLocker k(&_mutex);
    while (!_finished) {
        _finishedCond.wait(&_mutex);
    }

    return _retCode;
}

int
FrameFuture::getPoolThreadWaitsForTests()
{
    return gPoolThreadWaits.load();
}

bool
FrameFuture::isFinished() const
{
    QMutexLocker k(&_mutex);

    return _finished;
}

EffectInstance::RenderRoIRetCode
FrameFuture::result() const
{
    QMutexLocker k(&_mutex);

    if (!_finished) {
        qWarning("RenderScheduler: the result of a frame was read before it finished");

        return EffectInstance::eRenderRoIRetCodeFailed;
    }

    return _retCode;
}

std::map<ImageLayerDesc, ImagePtr>
FrameFuture::getRootPlanes() const
{
    QMutexLocker k(&_mutex);

    return _rootPlanes;
}

std::map<ImageLayerDesc, ImagePtr>
FrameFuture::takeRootPlanes()
{
    std::map<ImageLayerDesc, ImagePtr> planes;
    QMutexLocker k(&_mutex);

    planes.swap(_rootPlanes);

    return planes;
}

std::vector<RegionFallback>
FrameFuture::getRegionFallbacks() const
{
    QMutexLocker k(&_mutex);

    return _fallbacks;
}

bool
FrameFuture::finish(EffectInstance::RenderRoIRetCode retCode,
                    std::map<ImageLayerDesc, ImagePtr> rootPlanes,
                    std::vector<RegionFallback> fallbacks)
{
    CompletionCallback callback;
    {
        QMutexLocker k(&_mutex);

        if (_finished) {
            qWarning("RenderScheduler: a frame was finished twice; the second result (%d) is dropped", (int)retCode);

            return false;
        }
        _retCode = retCode;
        _rootPlanes = std::move(rootPlanes);
        _fallbacks = std::move(fallbacks);
        _finished = true;
        callback.swap(_callback);
        _finishedCond.wakeAll();
    }
    // Outside the lock: the callback may read the planes back through this future.
    if (callback) {
        callback(retCode);
    }

    return true;
}

void
FrameFuture::onFinished(CompletionCallback callback)
{
    EffectInstance::RenderRoIRetCode retCode;
    {
        QMutexLocker k(&_mutex);

        if (!_finished) {
            _callback = std::move(callback);

            return;
        }
        retCode = _retCode;
    }
    if (callback) {
        callback(retCode);
    }
}

struct RenderScheduler::Continuation {
    // Installed while the continuation and the task's render run, so that they read what the extension rendered.
    FrameRenderContextPtr context;

    // One per read of a requested output by the continuation, released once the task rendered.
    std::vector<FrameStore::TaskKey> rootKeys;

    // One per request, in their order, for a GPU region to read the outputs from.
    std::vector<RenderScheduler::ContinuationInput> inputs;
    std::function<StatusEnum()> callback;
    std::shared_ptr<const void> state;

    // Guarded by the scheduler's mutex; null once the extension finished, or when nothing was left to render.
    FramePtr extension;
};

struct RenderScheduler::Frame {
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
    Priority priority = Priority::Background;
    unsigned long long sequence = 0;

    // graph.tasks holds the submitted tasks below this index and, from it, one task per region standing for the
    // region in the ready heaps: its dependencies and consumerTasks are the edges between members and the tasks
    // outside the region.
    int regionTasksBegin = 0;

    // The fields below are guarded by the scheduler's mutex.
    int remainingTasks = 0;
    int runningTasks = 0;
    bool dead = false;
    bool finished = false;

    // A region lost the device: the frame is rendered again on the CPU once its running tasks returned.
    bool restartOnCpu = false;

    // The frame was rendered again on the CPU after losing the device, so the extensions of its tasks are not placed.
    bool cpuOnly = false;
    EffectInstance::RenderRoIRetCode retCode = EffectInstance::eRenderRoIRetCodeOk;
    std::map<ImageLayerDesc, ImagePtr> rootPlanes;
    std::vector<RegionFallback> fallbacks;

    // Released only once the store holds no device image any more.
    std::shared_ptr<void> gpuLease;

    // Set on an extension: the frame whose task parentTask waits for it. An extension shares that frame's store and
    // abort info, and has no future: finishing resumes the task.
    FramePtr parent;
    int parentTask = -1;

    // How many extensions the frames this one extends make, 0 for a submitted frame.
    int depth = 0;

    // Guarded by the scheduler's mutex: the extensions of this frame's tasks that did not finish, which still read
    // and write its store, and per waiting or resumed task what its continuation runs.
    int pendingExtensions = 0;
    std::map<int, std::unique_ptr<Continuation>> continuations;
};

class RenderScheduler::NodeTask
    : public QRunnable {
public:
    explicit NodeTask(RenderScheduler* scheduler)
        : QRunnable()
        , _scheduler(scheduler)
        , _enqueueStamp(PoolQueueWait::stamp())
    {
    }

    virtual void run() OVERRIDE FINAL
    {
        PoolQueueWait::noteStarted(PoolQueueWait::eClassRenderTask, _enqueueStamp);
#ifdef DEBUG
        // A pool thread inherits the floating-point environment of whichever thread spawned it,
        // so every task sets the one render threads use instead of depending on that.
        boost_adaptbx::floating_point::exception_trapping trap(boost_adaptbx::floating_point::exception_trapping::division_by_zero | boost_adaptbx::floating_point::exception_trapping::invalid | boost_adaptbx::floating_point::exception_trapping::overflow);
#endif
        _scheduler->runOneTask();
    }

private:
    RenderScheduler* _scheduler;
    quint64 _enqueueStamp;
};

namespace {

class ProfileSink {
public:
    ProfileSink()
        : _enabled(false)
    {
        const char* env = std::getenv("NATRON_RENDER_PROFILE");
        if (env && *env) {
            setPath(env);
        }
    }

    bool isEnabled() const
    {
        return _enabled.load(std::memory_order_relaxed);
    }

    // append() re-reads the path under the lock, so a task that saw a stale isEnabled() only loses its line.
    void setPath(const std::string& path)
    {
        std::lock_guard<std::mutex> k(_mutex);

        flushLocked();
        if (path.empty()) {
            _filePath.clear();
            _enabled.store(false);
        } else {
            _filePath = path + "." + std::to_string(static_cast<long long>(::getpid()));
            _enabled.store(true);
        }
    }

    std::string getFilePath()
    {
        std::lock_guard<std::mutex> k(_mutex);

        return _filePath;
    }

    void append(const std::string& line)
    {
        std::lock_guard<std::mutex> k(_mutex);

        if (_filePath.empty()) {
            return;
        }
        _buffer += line;
        if (_buffer.size() >= kFlushBytes) {
            flushLocked();
        }
    }

    void flush()
    {
        std::lock_guard<std::mutex> k(_mutex);

        flushLocked();
    }

private:
    static const std::size_t kFlushBytes = 256 * 1024;

    void flushLocked()
    {
        if (_buffer.empty() || _filePath.empty()) {
            _buffer.clear();

            return;
        }
        std::FILE* file = std::fopen(_filePath.c_str(), "ab");
        if (file) {
            std::fwrite(_buffer.data(), 1, _buffer.size(), file);
            std::fclose(file);
        } else if (!_openFailureReported) {
            _openFailureReported = true;
            std::cerr << "NATRON_RENDER_PROFILE: cannot open " << _filePath << " for writing; profile records are dropped" << std::endl;
        }
        _buffer.clear();
    }

    std::atomic<bool> _enabled;
    bool _openFailureReported = false;
    std::mutex _mutex;
    std::string _filePath;
    std::string _buffer;
};

// Heap-allocated and never destroyed because pool threads can still append while static destructors run; the
// environment is read on first use and the atexit handler flushes what remains.
ProfileSink&
profileSink()
{
    static ProfileSink* sink = []() {
        ProfileSink* created = new ProfileSink;

        std::atexit([]() {
            profileSink().flush();
        });

        return created;
    }();

    return *sink;
}

void
appendJSONString(const std::string& value,
                 std::string* out)
{
    out->push_back('"');
    for (std::size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        switch (c) {
        case '"':
            out->append("\\\"");
            break;
        case '\\':
            out->append("\\\\");
            break;
        case '\n':
            out->append("\\n");
            break;
        case '\r':
            out->append("\\r");
            break;
        case '\t':
            out->append("\\t");
            break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out->append(buf);
            } else {
                out->push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out->push_back('"');
}

const char*
bitDepthName(ImageBitDepthEnum depth)
{
    switch (depth) {
    case eImageBitDepthByte:
        return "byte";
    case eImageBitDepthShort:
        return "short";
    case eImageBitDepthHalf:
        return "half";
    case eImageBitDepthFloat:
        return "float";
    case eImageBitDepthNone:
        break;
    }

    return "none";
}

const char*
renderCacheStateName(EffectInstance::RenderCacheStateEnum state)
{
    switch (state) {
    case EffectInstance::eRenderCacheStateHit:
        return "hit";
    case EffectInstance::eRenderCacheStatePartial:
        return "partial";
    case EffectInstance::eRenderCacheStateMiss:
        return "miss";
    case EffectInstance::eRenderCacheStateBypass:
        break;
    }

    return "bypass";
}

std::string
formatTaskRecord(const FrameGraph::Task& task,
                 const EffectInstancePtr& effect,
                 unsigned long long frameSequence,
                 int taskIndex,
                 long long wallNs,
                 bool ok,
                 bool ranOnCpu = false,
                 EffectInstance::RenderCacheStateEnum cacheState = EffectInstance::eRenderCacheStateBypass)
{
    const NodePtr& node = task.key.node;
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get());
    const bool pointOp = native && (native->opKind() == OpKind::Point);
    const bool glSupport = effect && (effect->supportsOpenGLRender() != ePluginOpenGLRenderSupportNone);
    char num[192];
    std::string line;

    line.reserve(384);
    std::snprintf(num, sizeof(num), "{\"frame\":%llu,\"task\":%d,\"plugin\":", frameSequence, taskIndex);
    line.append(num);
    appendJSONString(node ? node->getPluginID() : std::string(), &line);
    line.append(",\"node\":");
    appendJSONString(node ? node->getScriptName_mt_safe() : std::string(), &line);
    std::snprintf(num, sizeof(num), ",\"time\":%.17g,\"view\":%d,\"mipmapLevel\":%u,\"roiPixels\":%llu,",
                  task.key.time, task.key.view.value(), task.key.mipmapLevel,
                  static_cast<unsigned long long>(task.roi.isNull() ? 0 : task.roi.area()));
    line.append(num);
    line.append("\"components\":[");
    for (std::list<ImageLayerDesc>::const_iterator it = task.components.begin(); it != task.components.end(); ++it) {
        if (it != task.components.begin()) {
            line.push_back(',');
        }
        appendJSONString(it->getUserFacingLabel(), &line);
    }
    std::snprintf(num, sizeof(num), "],\"bitDepth\":\"%s\",\"deps\":[", bitDepthName(task.bitdepth));
    line.append(num);
    for (std::size_t i = 0; i < task.dependencies.size(); ++i) {
        if (i > 0) {
            line.push_back(',');
        }
        line.append(std::to_string(task.dependencies[i]));
    }
    std::snprintf(num, sizeof(num), "],\"estimatedBytes\":%llu,\"wallNs\":%lld,",
                  static_cast<unsigned long long>(task.estimatedBytes), wallNs);
    line.append(num);
    line.append("\"pointOp\":");
    line.append(pointOp ? "true" : "false");
    line.append(",\"glSupport\":");
    line.append(glSupport ? "true" : "false");
    std::snprintf(num, sizeof(num), ",\"device\":\"%s\",\"regionId\":%d,\"ok\":",
                  (!ranOnCpu && (task.device == FrameGraph::Device::Gpu)) ? "gpu" : "cpu", task.regionId);
    line.append(num);
    line.append(ok ? "true" : "false");
    line.append(",\"cache\":\"");
    line.append(renderCacheStateName(cacheState));
    line.append("\"}\n");

    return line;
}

const int kBackgroundRunnablePriority = 0;
const int kInteractiveRunnablePriority = 2;

int
runnablePriorityOf(RenderScheduler::Priority priority)
{
    return (priority == RenderScheduler::Priority::Interactive) ? kInteractiveRunnablePriority : kBackgroundRunnablePriority;
}

void
getOutputComponents(const EffectInstancePtr& effect,
                    U64 hash,
                    double time,
                    ViewIdx view,
                    const NodeMetadata& metadata,
                    std::list<ImageLayerDesc>* components)
{
    EffectInstance::ComponentsNeededMap neededComps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime;
    int passThroughView;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput;

    effect->getComponentsNeededAndProduced_public(hash, time, view, &neededComps, &passThroughLayers, &passThroughTime, &passThroughView,
                                                  &processChannels, &processChannelsPerPlane, &passThroughInput);
    EffectInstance::ComponentsNeededMap::const_iterator foundOutput = neededComps.find(-1);
    if (foundOutput != neededComps.end()) {
        components->insert(components->end(), foundOutput->second.begin(), foundOutput->second.end());
    }
    if (components->empty()) {
        ImageLayerDesc layer, pairedLayer;
        EffectInstance::getLayersFromMetadata(metadata, -1, &layer, &pairedLayer);
        if (layer.getNumComponents() > 0) {
            components->push_back(layer);
        }
    }
}

std::size_t
estimateBytes(const RectI& roi,
              const std::list<ImageLayerDesc>& components,
              ImageBitDepthEnum bitdepth)
{
    std::size_t channels = 0;

    for (std::list<ImageLayerDesc>::const_iterator it = components.begin(); it != components.end(); ++it) {
        channels += (std::size_t)std::max(0, it->getNumComponents());
    }

    return (std::size_t)roi.area() * channels * (std::size_t)getSizeOfForBitDepth(bitdepth);
}

} // namespace

RenderScheduler::RenderScheduler()
    : _mutex()
    , _freeReady()
    , _admittedReady()
    , _gatedReady()
    , _sharedOutputsRunning()
    , _deferredReady()
    , _activeFrames()
    , _gpuWaiting()
    , _framesByAbortInfo()
    , _nextFrameSequence(0)
    , _outstandingRunnables(0)
    , _runningTasks(0)
    , _reservedBytes(0)
    , _bytesBudget(std::numeric_limits<std::size_t>::max())
    , _runningGpuTasks(0)
    , _fallbackCpuTasks(0)
    , _gpuMaxConcurrentTasks(2)
    , _peakBytesInFlight(0)
    , _regionBody(&runGpuRegion)
    , _tasksRendering(0)
    , _nextStoreGeneration(1)
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    // Half of what the image cache may hold, so that the images handed from task to task and the cache together stay
    // within the RAM the user granted.
    if (settings) {
        _bytesBudget = (std::size_t)(settings->getRamMaximumPercent() * (double)getSystemTotalRAM_conditionnally() / 2.);
    }

    // Placement forms regions only while a body that renders them on the GPU is installed.
    setGpuPlacementAvailableFunc(&isGpuRegionBodyAvailable);
}

RenderScheduler::~RenderScheduler()
{
    setGpuPlacementAvailableFunc(nullptr);
}

namespace {

void
setBranchFlags(FrameGraph* graph)
{
    for (std::size_t i = 0; i < graph->tasks.size(); ++i) {
        FrameGraph::Task& task = graph->tasks[i];
        bool allLeaves = true;
        bool releasesAnInput = false;
        for (std::vector<int>::const_iterator it = task.dependencies.begin(); it != task.dependencies.end(); ++it) {
            const FrameGraph::Task& input = graph->tasks[*it];
            if (!input.dependencies.empty()) {
                allLeaves = false;
            }
            bool onlyConsumer = true;
            for (std::vector<int>::const_iterator c = input.consumerTasks.begin(); c != input.consumerTasks.end(); ++c) {
                if (*c != (int)i) {
                    onlyConsumer = false;
                    break;
                }
            }
            releasesAnInput = releasesAnInput || onlyConsumer;
        }
        task.startsBranch = allLeaves;
        task.sharesEveryInput = !task.dependencies.empty() && !releasesAnInput;
    }
}

} // anonymous namespace

FrameGraph
RenderScheduler::buildGraph(const FrameRenderContextPtr& context,
                            const NodePtr& root,
                            double time,
                            ViewIdx view,
                            unsigned int mipmapLevel)
{
    if (!root) {
        return FrameGraph();
    }
    FrameStore::TaskKey rootKey;
    rootKey.node = root;
    rootKey.time = time;
    rootKey.view = view;
    rootKey.mipmapLevel = mipmapLevel;

    return buildGraph(context, std::vector<FrameStore::TaskKey>(1, rootKey));
}

FrameGraph
RenderScheduler::buildGraph(const FrameRenderContextPtr& context,
                            const std::vector<FrameStore::TaskKey>& roots)
{
    const utilityProfile::Span timed("task_graph_build");
    FrameGraph graph;

    if (!context || roots.empty() || !context->getRequest()) {
        return graph;
    }
    const FrameRequestMap& request = *context->getRequest();
    for (const FrameStore::TaskKey& root : roots) {
        if (!root.node || !request.findFrameViewRequest(NodeCtxKey(root.node, root.contextKey), root.time, root.view)) {
            return graph;
        }
    }

    std::unordered_map<FrameStore::TaskKey, int, FrameStore::TaskKeyHash> indices;
    std::vector<int> toExpand;
    const auto taskFor = [&](const FrameStore::TaskKey& key) -> int {
        std::unordered_map<FrameStore::TaskKey, int, FrameStore::TaskKeyHash>::const_iterator found = indices.find(key);
        if (found != indices.end()) {
            return found->second;
        }
        const int index = (int)graph.tasks.size();
        graph.tasks.emplace_back();
        graph.tasks.back().key = key;
        indices.emplace(key, index);
        toExpand.push_back(index);

        return index;
    };

    for (const FrameStore::TaskKey& root : roots) {
        taskFor(root);
    }
    // Expanded from the first root, as a single root's graph is.
    std::reverse(toExpand.begin(), toExpand.end());

    while (!toExpand.empty()) {
        const int index = toExpand.back();
        toExpand.pop_back();
        const FrameStore::TaskKey key = graph.tasks[index].key;
        const FrameViewRequest* fvRequest = request.findFrameViewRequest(NodeCtxKey(key.node, key.contextKey), key.time, key.view);
        if (!fvRequest) {
            continue;
        }
        for (std::vector<FrameViewRequest::TaskEdge>::const_iterator it = fvRequest->dependencies.begin(); it != fvRequest->dependencies.end(); ++it) {
            NodePtr inputNode = it->node.lock();
            if (!inputNode) {
                continue;
            }
            FrameStore::TaskKey inputKey;
            inputKey.node = inputNode;
            inputKey.time = it->time;
            inputKey.view = it->view;
            inputKey.mipmapLevel = it->mipmapLevel;
            // The edge names its dependency's context, which may differ from this task's.
            inputKey.contextKey = it->contextKey;
            const int inputIndex = taskFor(inputKey);
            graph.tasks[index].dependencies.push_back(inputIndex);
            graph.tasks[index].dependencyInputNbs.push_back(it->inputNb);
            graph.tasks[inputIndex].consumerTasks.push_back(index);
        }
    }

    for (std::size_t i = 0; i < graph.tasks.size(); ++i) {
        FrameGraph::Task& task = graph.tasks[i];
        task.consumers = (int)task.consumerTasks.size();

        EffectInstancePtr effect = task.key.node->getEffectInstance();
        const NodeCtxKey nodeKey(task.key.node, task.key.contextKey);
        FrameRequestMap::const_iterator nodeRequest = request.find(nodeKey);
        const FrameViewRequest* fvRequest = request.findFrameViewRequest(nodeKey, task.key.time, task.key.view);
        if (!effect || (nodeRequest == request.end()) || !nodeRequest->second || !fvRequest) {
            continue;
        }

        task.dfsPostOrder = fvRequest->dfsPostOrder;
        task.isIdentity = fvRequest->globalData.isIdentity;
        if (task.isIdentity) {
            const CacheRetentionSignals& identity = *task.key.node->getRetentionSignals();
            for (const int dependency : task.dependencies) {
                graph.tasks[dependency].key.node->getRetentionSignals()->inheritInputOfEdited(identity);
            }
        }
        // The frame's own layout, not the widest over the sequence, sizes the memory estimate.
        const NodeMetadataConstPtr metadata = effect->getRenderMetadata(context->getArgs(nodeKey), task.key.time, task.key.view);
        task.bitdepth = metadata->getBitDepth(-1);

        const double par = metadata->getPixelAspectRatio(-1);
        if (!fvRequest->finalData.finalPixelRoI.isNull()) {
            task.roi = downscalePlannedPixelRoI(fvRequest->finalData.finalPixelRoI, task.key.mipmapLevel);
        }

        task.components = fvRequest->componentsRequested;
        if (task.components.empty()) {
            getOutputComponents(effect, nodeRequest->second->nodeHash, task.key.time, task.key.view, *metadata, &task.components);
        }

        ParallelRenderArgsPtr frameArgs = effect->getFrameArgs();

        // renderRoI renders at full scale then downscales for eSupportsNo, and also for eSupportsMaybe, which it
        // switches to full scale once the identity check is done.
        const bool rendersFullScale = (task.key.mipmapLevel != 0) && (effect->supportsRenderScaleMaybe() != EffectInstance::eSupportsYes);

        // Composed transforms can ask for an infinite RoI, which renderRoI clips to the RoD.
        task.renderedRoI = task.roi;
        task.pixelAspectRatio = par;
        if (!fvRequest->globalData.rod.isNull()) {
            const RectI pixelRoD = fvRequest->globalData.rod.toPixelEnclosing(task.key.mipmapLevel, par);
            task.pixelRoD = pixelRoD;
            const RectI estimatedRoI = task.roi.intersect(pixelRoD);
            // An effect without tiles support renders its whole RoD whatever the RoI, but when it renders at full
            // scale only the RoI is downscaled.
            const bool rendersWholeRoD = frameArgs && !frameArgs->tilesSupported && !task.isIdentity && !rendersFullScale;
            task.renderedRoI = rendersWholeRoD ? pixelRoD : estimatedRoI;
        }
        task.estimatedBytes = estimateBytes(task.renderedRoI, task.components, task.bitdepth);

        // A frame with an analysis is not scheduled, so no caller is needed for the analysis answer.
        if (!task.isIdentity && frameArgs && frameArgs->frameVaryingComputed) {
            task.cacheKeyHasTime = frameArgs->isFrameVaryingOrAnimated;
            task.cacheMipmapLevel = rendersFullScale ? 0 : task.key.mipmapLevel;
            // The cases renderRoI answers without a lookup, or whose entries it doesn't take at face value. A stroke being
            // painted clears the bitmap of the entry it finds.
            task.probesCachedOutput = !frameArgs->overlayImagePass && !frameArgs->isDuringPaintStrokeCreation
                && !(effect->isWriter() && effect->isRenderingOwnSequence())
                && !renderContextHasLoopVariables(nodeRequest->second->context);
            if (effect->admitsOutputToCache(nodeRequest->second->context, *frameArgs, frameArgs->isFrameVaryingOrAnimated, task.key.time, task.key.view, nullptr)) {
                task.sharesCachedOutput = true;
                task.nodeHash = nodeRequest->second->nodeHash;
            }
        }
    }

    setBranchFlags(&graph);

    return graph;
} // RenderScheduler::buildGraph

namespace {

// Whether the part of the task's output a partial cache hit left to render reads dep. Anything this can't show to be
// unread stays a dependency: a render that does read it would pull it unplanned.
bool
missingPartReads(const FrameGraph::Task& dep,
                 const FrameViewRequest& request,
                 const FrameRequestMap& requests,
                 const RoIMap& missingPartRoIs)
{
    bool foundEdge = false;
    const EffectInstancePtr depEffect = dep.key.node->getEffectInstance();
    for (const FrameViewRequest::TaskEdge& edge : request.dependencies) {
        if ((edge.node.lock() != dep.key.node) || (edge.time != dep.key.time) || (edge.view != dep.key.view)
            || (edge.mipmapLevel != dep.key.mipmapLevel) || (edge.contextKey != dep.key.contextKey)) {
            continue;
        }
        foundEdge = true;
        if (edge.inputNb < 0) {
            return true;
        }
        const FrameViewRequest* depRequest = requests.findFrameViewRequest(NodeCtxKey(dep.key.node, dep.key.contextKey), dep.key.time, dep.key.view);
        if (!depRequest || !inputRoIMissesRoD(missingPartRoIs, depEffect, depRequest->globalData.rod)) {
            return true;
        }
    }

    return !foundEdge;
}

} // anonymous namespace

void
RenderScheduler::pruneBehindCacheHits(FrameGraph& graph,
                                      const FrameRenderContextPtr& context,
                                      int rootCount)
{
    if (graph.tasks.empty() || !context || !context->getRequest() || !appPTR) {
        return;
    }
    const FrameRequestMap& requests = *context->getRequest();
    const int count = (int)graph.tasks.size();

    // A task is only known to be needed once all its consumers have decided.
    std::vector<int> undecidedConsumers(count);
    std::vector<int> order;
    order.reserve(count);
    for (int i = 0; i < count; ++i) {
        undecidedConsumers[i] = (int)graph.tasks[i].consumerTasks.size();
        if (undecidedConsumers[i] == 0) {
            order.push_back(i);
        }
    }
    for (std::size_t next = 0; next < order.size(); ++next) {
        for (const int dep : graph.tasks[order[next]].dependencies) {
            if (--undecidedConsumers[dep] == 0) {
                order.push_back(dep);
            }
        }
    }
    if ((int)order.size() != count) {
        return;
    }

    std::vector<char> needed(count, 0);
    for (int i = 0; (i < rootCount) && (i < count); ++i) {
        needed[i] = 1;
    }
    // Edge positions rather than task indices, so that dependencyInputNbs is filtered alongside dependencies.
    std::vector<std::vector<int>> keptEdges(count);
    bool droppedAny = false;
    for (const int index : order) {
        if (!needed[index]) {
            continue;
        }
        FrameGraph::Task& task = graph.tasks[index];
        std::vector<int>& kept = keptEdges[index];
        kept.resize(task.dependencies.size());
        for (std::size_t e = 0; e < kept.size(); ++e) {
            kept[e] = (int)e;
        }

        const NodeCtxKey nodeKey(task.key.node, task.key.contextKey);
        const FrameRequestMap::const_iterator nodeRequest = requests.find(nodeKey);
        const FrameViewRequest* request = requests.findFrameViewRequest(nodeKey, task.key.time, task.key.view);
        const EffectInstancePtr effect = task.key.node->getEffectInstance();
        const ParallelRenderArgsPtr frameArgs = context->getArgs(nodeKey);
        if (task.probesCachedOutput && effect && (nodeRequest != requests.end()) && nodeRequest->second && request && frameArgs) {
            // The viewer sets its root's RoI after planning it, and the planned region doesn't follow.
            RectI region = task.renderedRoI;
            const RectI clippedRoI = task.roi.intersect(task.pixelRoD);
            if (!clippedRoI.isNull()) {
                region.merge(clippedRoI);
            }

            const bool rendersFullScale = (task.key.mipmapLevel != 0) && (task.cacheMipmapLevel == 0);
            RectD missing;
            EffectInstance::OutputCacheTier servedBy = EffectInstance::OutputCacheTier::Memory;
            const EffectInstance::OutputCacheCoverage coverage = effect->probeOutputInCache(nodeRequest->second->nodeHash, task.cacheKeyHasTime, task.key.time, task.key.view, task.key.mipmapLevel,
                                                                                            rendersFullScale, frameArgs->draftMode && task.key.node->isDraftModeUsed(), frameArgs->tilesSupported,
                                                                                            region, request->globalData.rod, task.pixelAspectRatio, task.components, task.bitdepth, &missing, &servedBy);
            if (coverage == EffectInstance::OutputCacheCoverage::Full) {
                kept.clear();
                task.servedFromCache = true;
                task.servedTier = servedBy;
            } else if (coverage == EffectInstance::OutputCacheCoverage::Partial) {
                // The device tier holds entries at the exact level only, which is the level a region renders at.
                if ((servedBy == EffectInstance::OutputCacheTier::Device) && !rendersFullScale) {
                    task.deviceMissingRoI = missing.toPixelEnclosing(task.key.mipmapLevel, task.pixelAspectRatio).intersect(task.renderedRoI);
                }
                task.servedTier = servedBy;
                if (!kept.empty() && (!request->globalData.transforms || request->globalData.transforms->empty())) {
                    RoIMap missingPartRoIs;
                    effect->getRegionsOfInterest_public(task.key.time, nodeRequest->second->mappedScale, request->globalData.rod, missing, task.key.view, &missingPartRoIs);
                    const std::size_t before = kept.size();
                    kept.erase(std::remove_if(kept.begin(), kept.end(), [&](int edge) {
                                   return !missingPartReads(graph.tasks[task.dependencies[edge]], *request, requests, missingPartRoIs);
                               }),
                               kept.end());
                    task.servedFromCache = kept.size() != before;
                }
            }
        }
        droppedAny = droppedAny || (kept.size() != task.dependencies.size());
        for (const int edge : kept) {
            needed[task.dependencies[edge]] = 1;
        }
    }
    if (!droppedAny) {
        return;
    }

    std::vector<int> newIndex(count, -1);
    int keptCount = 0;
    for (int i = 0; i < count; ++i) {
        if (needed[i]) {
            newIndex[i] = keptCount++;
        }
    }
    std::vector<FrameGraph::Task> tasks;
    for (int i = 0; i < count; ++i) {
        if (needed[i]) {
            FrameGraph::Task task = std::move(graph.tasks[i]);
            std::vector<int> dependencies;
            std::vector<int> dependencyInputNbs;
            for (const int edge : keptEdges[i]) {
                dependencies.push_back(newIndex[task.dependencies[edge]]);
                if (edge < (int)task.dependencyInputNbs.size()) {
                    dependencyInputNbs.push_back(task.dependencyInputNbs[edge]);
                }
            }
            task.dependencies = std::move(dependencies);
            task.dependencyInputNbs = std::move(dependencyInputNbs);
            task.consumerTasks.clear();
            tasks.push_back(std::move(task));
        }
    }
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        for (const int dep : tasks[i].dependencies) {
            tasks[dep].consumerTasks.push_back((int)i);
        }
    }
    for (FrameGraph::Task& task : tasks) {
        task.consumers = (int)task.consumerTasks.size();
    }
    graph.tasks = std::move(tasks);
    setBranchFlags(&graph);
} // RenderScheduler::pruneBehindCacheHits

FrameFuturePtr
RenderScheduler::submit(const FrameRenderContextPtr& context,
                        FrameGraph&& graph,
                        Priority priority)
{
    FrameFuturePtr future = std::make_shared<FrameFuture>();

    if (!context || graph.tasks.empty()) {
        future->finish(EffectInstance::eRenderRoIRetCodeFailed, std::map<ImageLayerDesc, ImagePtr>());

        return future;
    }

    FramePtr frame = std::make_shared<Frame>();
    frame->context = context;
    frame->graph = std::move(graph);
    frame->future = future;
    frame->priority = priority;
    frame->regionTasksBegin = (int)frame->graph.tasks.size();
    frame->remainingTasks = (int)frame->graph.tasks.size();
    if (!frame->graph.regions.empty()) {
        appendRegionTasks(frame.get());
        frame->gpuLease = holdGpuRegionRuntime();
    }

    int toStart = 0;
    int runnablePriority = 0;
    {
        QMutexLocker k(&_mutex);
        frame->sequence = _nextFrameSequence++;
        _activeFrames.push_back(frame);
        if (context->getAbortInfo()) {
            _framesByAbortInfo.emplace(context->getAbortInfo().get(), frame);
        }
        for (std::size_t i = 0; i < frame->graph.tasks.size(); ++i) {
            FrameGraph::Task& task = frame->graph.tasks[i];
            task.remainingDeps = (int)task.dependencies.size();
            task.unstartedConsumers = (int)task.consumerTasks.size();
            task.started = false;
            const bool member = (task.regionId >= 0) && ((int)i < frame->regionTasksBegin);
            if ((task.remainingDeps == 0) && !member) {
                pushReadyLocked(frame, (int)i);
            }
        }
        toStart = reserveRunnablesLocked(&runnablePriority);
    }
    startRunnables(toStart, runnablePriority);

    return future;
}

void
RenderScheduler::appendRegionTasks(Frame* frame)
{
    FrameGraph& graph = frame->graph;
    const int regionCount = (int)graph.regions.size();
    int memberCount = 0;

    graph.tasks.reserve(graph.tasks.size() + regionCount);
    for (int r = 0; r < regionCount; ++r) {
        const FrameGraph::Region& region = graph.regions[r];
        FrameGraph::Task unit;
        unit.device = FrameGraph::Device::Gpu;
        unit.regionId = r;
        if (!region.members.empty()) {
            unit.dfsPostOrder = graph.tasks[region.members.front()].dfsPostOrder;
        }
        for (int m : region.members) {
            const FrameGraph::Task& member = graph.tasks[m];
            for (std::size_t e = 0; e < member.dependencies.size(); ++e) {
                const int d = member.dependencies[e];
                if (graph.tasks[d].regionId != r) {
                    unit.dependencies.push_back(d);
                    unit.dependencyInputNbs.push_back(member.dependencyInputNbs[e]);
                }
            }
            for (int c : member.consumerTasks) {
                if (graph.tasks[c].regionId != r) {
                    unit.consumerTasks.push_back(c);
                }
            }
            unit.dfsPostOrder = std::min(unit.dfsPostOrder, member.dfsPostOrder);
        }
        unit.consumers = (int)unit.consumerTasks.size();
        for (const FrameGraph::Region::Output& output : region.outputs) {
            if (output.isRoot || (output.externalConsumers > 0)) {
                unit.estimatedBytes += graph.tasks[output.task].estimatedBytes;
            }
        }
        unit.startsBranch = true;
        for (int d : unit.dependencies) {
            if (!graph.tasks[d].dependencies.empty()) {
                unit.startsBranch = false;
                break;
            }
        }
        memberCount += (int)region.members.size();
        graph.tasks.push_back(std::move(unit));
    }
    frame->remainingTasks += regionCount - memberCount;
}

void
RenderScheduler::abort(const FrameRenderContextPtr& context)
{
    if (!context) {
        return;
    }

    std::vector<ReadyRef> purged;
    std::vector<FramePtr> finished;
    bool aborted = false;
    {
        QMutexLocker k(&_mutex);
        std::vector<FramePtr> frames;
        for (std::list<FramePtr>::const_iterator it = _activeFrames.begin(); it != _activeFrames.end(); ++it) {
            if ((*it)->context == context) {
                frames.push_back(*it);
            }
        }
        for (std::vector<FramePtr>::const_iterator it = frames.begin(); it != frames.end(); ++it) {
            abortLocked(*it, &purged, &finished);
        }
        aborted = !frames.empty();
    }
    if (!aborted) {
        return;
    }
    if (context->getAbortInfo()) {
        context->getAbortInfo()->setAborted();
    }
    finishAbort(purged, finished);
}

void
RenderScheduler::abort(const AbortableRenderInfoPtr& abortInfo)
{
    if (!abortInfo) {
        return;
    }

    std::vector<ReadyRef> purged;
    std::vector<FramePtr> finished;
    bool aborted = false;
    {
        QMutexLocker k(&_mutex);
        std::vector<FramePtr> frames;
        typedef std::multimap<const AbortableRenderInfo*, FramePtr>::const_iterator RegistryIt;
        const std::pair<RegistryIt, RegistryIt> range = _framesByAbortInfo.equal_range(abortInfo.get());
        for (RegistryIt it = range.first; it != range.second; ++it) {
            frames.push_back(it->second);
        }
        // Collected first: aborting a frame with no running task finishes it, which erases it from the registry.
        for (std::vector<FramePtr>::const_iterator it = frames.begin(); it != frames.end(); ++it) {
            abortLocked(*it, &purged, &finished);
        }
        aborted = !frames.empty();
    }
    if (!aborted) {
        return;
    }
    abortInfo->setAborted();
    finishAbort(purged, finished);
}

int
RenderScheduler::getFramesInFlight(const AbortableRenderInfoPtr& abortInfo) const
{
    if (!abortInfo) {
        return 0;
    }
    QMutexLocker k(&_mutex);

    return (int)_framesByAbortInfo.count(abortInfo.get());
}

int
RenderScheduler::getOutstandingRunnables() const
{
    QMutexLocker k(&_mutex);

    return _outstandingRunnables;
}

void
RenderScheduler::getLoad(int* running,
                         int* ready) const
{
    QMutexLocker k(&_mutex);

    *running = _runningTasks;
    *ready = (int)(_freeReady.size() + _admittedReady.size() + _gatedReady.size() + _deferredReady.size() + _gpuWaiting.size());
}

int
RenderScheduler::runnablePriority(Priority priority)
{
    return runnablePriorityOf(priority);
}

int
RenderScheduler::computeTaskBudget(int poolMax,
                                   int running,
                                   int ready,
                                   int cores,
                                   int perEffect)
{
    const int coreCap = std::max(1, (perEffect > 0) ? std::min(cores, perEffect) : cores);
    const int idle = std::min(std::max(poolMax - running - ready + 1, 1), coreCap);
    const int sharers = std::max(1, running + ready);
    const int share = std::max(1, (poolMax + sharers - 1) / sharers);

    return std::min(idle, share);
}

namespace {

thread_local RenderScheduler::TaskBudgetInputs lastTaskBudgetInputs;

} // namespace

RenderScheduler::TaskBudgetInputs
RenderScheduler::getLastTaskBudgetInputsForTests()
{
    return lastTaskBudgetInputs;
}

int
RenderScheduler::cpuTaskBudgetLocked() const
{
    const int poolMax = std::max(1, QThreadPool::globalInstance()->maxThreadCount());
    int nThreadsToRender = 0;
    int nThreadsPerEffect = 0;
    int cores = poolMax;
    if (appPTR) {
        appPTR->getNThreadsSettings(&nThreadsToRender, &nThreadsPerEffect);
        cores = appPTR->getHardwareIdealThreadCount();
    }
    // The gated and deferred tasks are left out: they cannot start before a running task finished, so they do not
    // compete for threads now.
    const auto regionsIn = [](const ReadyHeap& heap) {
        return (int)std::count_if(heap.begin(), heap.end(), [](const ReadyRef& r) { return isRegionTask(r); });
    };
    const int ready = (int)(_freeReady.size() + _admittedReady.size()) - regionsIn(_freeReady) - regionsIn(_admittedReady);
    const int running = _runningTasks - _runningGpuTasks + _fallbackCpuTasks;
    const int budget = computeTaskBudget(poolMax, running, ready, cores, nThreadsPerEffect);

    lastTaskBudgetInputs.poolMax = poolMax;
    lastTaskBudgetInputs.running = running;
    lastTaskBudgetInputs.ready = ready;
    lastTaskBudgetInputs.cores = cores;
    lastTaskBudgetInputs.perEffect = nThreadsPerEffect;

    return budget;
}

std::shared_ptr<void>
RenderScheduler::leaseCpuThreads(int* budget)
{
    {
        QMutexLocker k(&_mutex);
        ++_fallbackCpuTasks;
        *budget = cpuTaskBudgetLocked();
    }

    return std::shared_ptr<void>(this, [](RenderScheduler* self) {
        QMutexLocker k(&self->_mutex);
        --self->_fallbackCpuTasks;
    });
}

std::size_t
RenderScheduler::getBytesBudget() const
{
    QMutexLocker k(&_mutex);

    return _bytesBudget;
}

int
RenderScheduler::getGpuMaxConcurrentTasks() const
{
    QMutexLocker k(&_mutex);

    return _gpuMaxConcurrentTasks;
}

void
RenderScheduler::setGpuMaxConcurrentTasks(int count)
{
    {
        QMutexLocker k(&_mutex);
        _gpuMaxConcurrentTasks = std::max(1, count);
        releaseGpuWaitingLocked();
    }
    reevaluate();
}

void
RenderScheduler::setBytesBudgetForTests(std::size_t bytes)
{
    {
        QMutexLocker k(&_mutex);
        _bytesBudget = bytes;
    }
    reevaluate();
}

std::size_t
RenderScheduler::getPeakBytesInFlight() const
{
    QMutexLocker k(&_mutex);

    return _peakBytesInFlight;
}

void
RenderScheduler::resetPeakBytesInFlight()
{
    QMutexLocker k(&_mutex);

    _peakBytesInFlight = 0;
}

std::size_t
RenderScheduler::getReservedBytesForTests() const
{
    QMutexLocker k(&_mutex);

    return _reservedBytes;
}

void
RenderScheduler::reserveLocked(const FrameGraph::Task& task)
{
    _reservedBytes += task.estimatedBytes;
}

void
RenderScheduler::unreserveLocked(const FrameGraph::Task& task)
{
    _reservedBytes -= task.estimatedBytes;
}

void
RenderScheduler::releaseGpuWaitingLocked()
{
    std::vector<ReadyRef> waiting;

    waiting.swap(_gpuWaiting);
    for (ReadyRef& ref : waiting) {
        pushReadyLocked(ref.frame, ref.task);
    }
}

void
RenderScheduler::setRegionBody(const RegionBody& body)
{
    QMutexLocker k(&_mutex);

    _regionBody = body;
}

RenderScheduler::RegionBody
RenderScheduler::getRegionBody() const
{
    QMutexLocker k(&_mutex);

    return _regionBody;
}

bool
RenderScheduler::ReadyRefWorse::operator()(const ReadyRef& a,
                                           const ReadyRef& b) const
{
    if (a.frame->priority != b.frame->priority) {
        return a.frame->priority == Priority::Background;
    }
    if (a.frame->sequence != b.frame->sequence) {
        return a.frame->sequence > b.frame->sequence;
    }
    const int aOrder = a.frame->graph.tasks[a.task].dfsPostOrder;
    const int bOrder = b.frame->graph.tasks[b.task].dfsPostOrder;
    if (aOrder != bOrder) {
        return aOrder > bOrder;
    }

    return a.task > b.task;
}

void
RenderScheduler::runOneTask()
{
    std::vector<FramePtr> finished;
    FramePtr frame;
    int task = -1;
    int budget = 1;
    bool popped;
    {
        QMutexLocker k(&_mutex);
        popped = popLocked(&frame, &task, &budget, &finished);
        if (!popped) {
            --_outstandingRunnables;
        }
    }
    if (popped) {
        executeTask(frame, task, budget, &finished);
    }
    destroyRetiredContinuations();
    if (!finished.empty()) {
        finalizeFrames(finished);
        reevaluate();
    }
}

bool
RenderScheduler::popLocked(FramePtr* frame,
                           int* task,
                           int* budget,
                           std::vector<FramePtr>* finished)
{
    ReadyHeap* heap = NULL;
    ReadyRef ref;
    for (;;) {
        discardStaleTopsLocked(&_freeReady, finished);
        discardStaleTopsLocked(&_admittedReady, finished);
        discardStaleTopsLocked(&_gatedReady, finished);

        const bool freeAvailable = !_freeReady.empty();
        const bool admittedAvailable = !_admittedReady.empty();
        if (!freeAvailable && !admittedAvailable) {
            return false;
        }

        if (freeAvailable && admittedAvailable) {
            heap = ReadyRefWorse()(_freeReady.front(), _admittedReady.front()) ? &_admittedReady : &_freeReady;
        } else {
            heap = freeAvailable ? &_freeReady : &_admittedReady;
        }
        std::pop_heap(heap->begin(), heap->end(), ReadyRefWorse());
        ref = std::move(heap->back());
        heap->pop_back();

        const FrameGraph::Task& popped = ref.frame->graph.tasks[ref.task];
        if (isRegionTask(ref) && (_runningGpuTasks >= _gpuMaxConcurrentTasks)) {
            // Its reservation is dropped, as for a deferred task: once released it goes through admission again if it
            // starts a branch.
            if (heap == &_admittedReady) {
                unreserveLocked(popped);
            }
            _gpuWaiting.push_back(std::move(ref));
            continue;
        }
        if (!popped.sharesCachedOutput) {
            break;
        }
        const SharedOutputKey key = sharedOutputKeyOf(popped);
        if (_sharedOutputsRunning.insert(key).second) {
            break;
        }
        // Its reservation is dropped: once released it goes through admission again if it starts a branch.
        if (heap == &_admittedReady) {
            unreserveLocked(popped);
        }
        _deferredReady.emplace(key, std::move(ref));
    }

    *frame = ref.frame;
    *task = ref.task;
    markStartedLocked(ref.frame.get(), ref.task);
    ++ref.frame->runningTasks;
    ++_runningTasks;
    const bool region = isRegionTask(ref);
    if (region) {
        ++_runningGpuTasks;
    }
    if (heap == &_freeReady) {
        reserveLocked(ref.frame->graph.tasks[ref.task]);
    }

    if (region) {
        // The region drives the device from this thread; the threads of a CPU task would only idle.
        *budget = 1;

        return true;
    }
    *budget = cpuTaskBudgetLocked();

    return true;
}

namespace {

void
failTaskWithReason(const EffectInstancePtr& effect,
                   const char* reason)
{
    if (!appPTR) {
        return;
    }
    const QString name = QString::fromUtf8(effect->getScriptName_mt_safe().c_str());
    appPTR->writeToErrorLog_mt_safe(name, QDateTime::currentDateTime(), QString::fromUtf8("Render task failed: the node %1").arg(QString::fromUtf8(reason)));
}

// Whether a region reads the task's output on the device, and whether a task or the frame's future reads it in RAM.
void
consumerDevices(const FrameGraph& graph,
                const FrameGraph::Task& task,
                bool* onGpu,
                bool* onCpu)
{
    *onGpu = false;
    *onCpu = task.consumers == 0;
    for (const int consumer : task.consumerTasks) {
        if (graph.tasks[consumer].regionId >= 0) {
            *onGpu = true;
        } else {
            *onCpu = true;
        }
    }
}

#ifdef NATRON_HAVE_GPU
/**
 * @brief For a task the device tier holds layer of only at a finer level: that entry box-downscaled on the device to
 * the task's level, over its renderedRoI, and cached in the tier under exact, the key the task's level is looked up by.
 * The finer entries tried are those ImageKey::forEachServingKey offers for base. Null when no finer entry holds all of what the downscale reads, or the downscale cannot be made; also when the render
 * was aborted while the device ran it, which sets *aborted.
 **/
CacheDeviceEntryPtr
downscaleFinerDeviceEntry(CacheDeviceTier& tier,
                          const ImageKey& base,
                          const ImageKey& exact,
                          const FrameGraph::Task& task,
                          const ImageLayerDesc& layer,
                          const RenderStatsPtr& stats,
                          const AbortableRenderInfoPtr& abortInfo,
                          bool* aborted)
{
    gpu::GpuRuntime* runtime = tier.runtime();
    const unsigned int level = task.key.mipmapLevel;
    if (!runtime || (level == 0) || task.renderedRoI.isNull()) {
        return CacheDeviceEntryPtr();
    }
    const std::uint64_t generation = CacheDeviceTier::purgeGeneration();
    CacheDeviceEntryPtr served;
    base.forEachServingKey(level, 0, layer, eImageBitDepthFloat, [&](const ImageKey& candidate) {
        const unsigned int finer = candidate._mipmapLevel;
        if ((finer == level) || (candidate._layer != exact._layer) || (candidate._bitDepth != exact._bitDepth)) {
            return false;
        }
        const CacheDeviceEntryPtr source = tier.findServing(candidate);
        if (!source) {
            return false;
        }
        const GpuDeviceImagePtr& image = source->image();
        const GpuImageLayout& from = image->layout();
        if ((image->runtime() != runtime) || (from.mipmapLevel != finer) || (from.layer.getChannels() != layer.getChannels())) {
            return false;
        }
        const unsigned int levels = level - finer;
        const RectI read = task.renderedRoI.upscalePowerOfTwo(levels).intersect(from.rod.toPixelEnclosing(finer, from.par));
        if (read.isNull() || !from.bounds.contains(read)) {
            return false;
        }
        std::list<RectI> unrendered;
        source->header()->bitmap.minimalNonMarkedRects(read, unrendered);
        if (!unrendered.empty()) {
            return false;
        }

        GpuImageLayout layout = from;
        layout.bounds = task.renderedRoI;
        layout.mipmapLevel = level;
        layout.key = exact;
        gpu::GpuBufferHandle handle;
        if (!runtime->acquire(layout.deviceBytes(), handle)) {
            return true;
        }
        std::unique_ptr<gpu::GpuRecordContext> recorder;
        if (!runtime->newRecordContext(recorder) || !recorder) {
            return true;
        }
        gpu::GpuBuffer* sourceBuffer = image->pin();
        if (!sourceBuffer) {
            return false;
        }
        // The view holds only what the downscale reads, so that a partial edge block averages none of the entry's
        // pixels beyond the RoD.
        gpu::GpuDownscaleView src;
        src.buffer = sourceBuffer;
        src.strideFloats = (std::uint32_t)(from.bounds.width() * from.nComps());
        src.offsetFloats = (std::uint64_t)(read.y1 - from.bounds.y1) * src.strideFloats + (std::uint64_t)(read.x1 - from.bounds.x1) * from.nComps();
        src.bounds = { read.x1, read.y1, read.x2, read.y2 };
        src.nComps = (std::uint32_t)from.nComps();
        gpu::GpuDownscaleView dst;
        dst.buffer = &handle.buffer();
        dst.bounds = { layout.bounds.x1, layout.bounds.y1, layout.bounds.x2, layout.bounds.y2 };
        dst.strideFloats = (std::uint32_t)(layout.bounds.width() * layout.nComps());
        dst.nComps = (std::uint32_t)layout.nComps();
        gpu::GpuStatus status = gpu::recordMipDownscale(*recorder, src, dst, dst.bounds, levels);
        if (status) {
            const std::function<bool()> stop = [&abortInfo]() { return abortInfo && abortInfo->isAborted(); };
            status = recorder->submitAndWait(30'000'000'000ull, stop);
        }
        image->unpin();
        if (!status) {
            if (status.result == VK_INCOMPLETE) {
                *aborted = true;
            } else {
                runtime->note(status);
            }

            return true;
        }

        const GpuDeviceImagePtr downscaled = GpuDeviceImage::create(*runtime, handle, layout, stats);
        if (!downscaled) {
            return true;
        }
        const CacheEntryHeaderPtr header = std::make_shared<CacheEntryHeader>();
        header->key = std::make_shared<const ImageKey>(exact);
        header->bounds = layout.bounds;
        header->bitmap.initialize(layout.bounds);
        header->bitmap.setTo1();
        header->recomputeCostNs.store(source->header()->recomputeCostNs.load());

        served = tier.insert(exact, downscaled, header, std::function<void()>(), generation);

        return true;
    });

    return served;
} // downscaleFinerDeviceEntry
#endif // NATRON_HAVE_GPU

/**
 * @brief Gives the task the device tier's entries of its layers without rendering it: as device layers when a region
 * reads them, which it then does in place, and otherwise moved to the host tier as planes. A layer the tier holds only
 * at a finer level is downscaled on the device first. False, with both maps left empty, when an entry left the tier or
 * the device was lost since the plan, so that the task renders instead, or when the render was aborted during a
 * downscale, which sets *aborted.
 **/
bool
serveFromDeviceTier(const FrameRenderContext& context,
                    const FrameGraph& graph,
                    const FrameGraph::Task& task,
                    const EffectInstancePtr& effect,
                    std::map<ImageLayerDesc, ImagePtr>* planes,
                    std::map<ImageLayerDesc, DeviceImagePtr>* deviceLayers,
                    std::vector<CacheDeviceEntryPtr>* inPlace,
                    bool* aborted)
{
#ifdef NATRON_HAVE_GPU
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::shared_ptr<void> held = gpu ? gpu->holdRuntime() : std::shared_ptr<void>();
    const CacheDeviceTierPtr tier = held ? appPTR->getDeviceCacheTier() : CacheDeviceTierPtr();
    if (!tier || task.components.empty()) {
        return false;
    }
    const ParallelRenderArgsPtr frameArgs = context.getArgs(NodeCtxKey(task.key.node, task.key.contextKey));
    const bool draft = task.key.node->isDraftModeUsed() && frameArgs && frameArgs->draftMode;
    const ImageKey base = effect->outputCacheKey(task.nodeHash, task.cacheKeyHasTime, task.key.time, task.key.view, draft, task.cacheMipmapLevel);

    std::map<ImageLayerDesc, CacheDeviceEntryPtr> entries;
    for (const ImageLayerDesc& layer : task.components) {
        const ImageKey exact = base.forEntry(task.key.mipmapLevel, layer, eImageBitDepthFloat);
        CacheDeviceEntryPtr entry = tier->findServing(exact);
        if (!entry) {
            entry = downscaleFinerDeviceEntry(*tier, base, exact, task, layer, context.getStats(), context.getAbortInfo(), aborted);
        }
        if (!entry) {
            return false;
        }
        // A consumer of the store gets exactly the channels it asked for, over all of what the task renders.
        const GpuDeviceImagePtr& image = entry->image();
        if ((image->runtime() != tier->runtime()) || (image->layout().layer.getChannels() != layer.getChannels()) || !image->bounds().contains(task.renderedRoI)) {
            return false;
        }
        entries[layer] = entry;
    }

    bool onGpu = false;
    bool onCpu = false;
    consumerDevices(graph, task, &onGpu, &onCpu);
    std::map<ImageLayerDesc, ImagePtr> ram;
    std::map<ImageLayerDesc, DeviceImagePtr> device;
    std::vector<CacheDeviceEntryPtr> readInPlace;
    for (const std::pair<const ImageLayerDesc, CacheDeviceEntryPtr>& entry : entries) {
        // A RAM consumer beside a region downloads from the store, after or instead of the region's read in place.
        if (onGpu) {
            device[entry.first] = entry.second->image();
            readInPlace.push_back(entry.second);
            continue;
        }
        const ImagePtr image = tier->downloadToHost(entry.second);
        if (!image) {
            return false;
        }
        ram[entry.first] = image;
    }
    planes->swap(ram);
    deviceLayers->swap(device);
    inPlace->swap(readInPlace);

    return true;
#else
    (void)context;
    (void)graph;
    (void)task;
    (void)effect;
    (void)planes;
    (void)deviceLayers;
    (void)inPlace;
    (void)aborted;

    return false;
#endif
} // serveFromDeviceTier

// Uploads the cached planes a region is about to read into the device tier, so that the region reads them in place and
// the next frame is served from the device.
void
promoteForGpu(const std::map<ImageLayerDesc, ImagePtr>& planes,
              std::map<ImageLayerDesc, DeviceImagePtr>* deviceLayers,
              std::vector<CacheDeviceEntryPtr>* inPlace)
{
#ifdef NATRON_HAVE_GPU
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::shared_ptr<void> held = gpu ? gpu->holdRuntime() : std::shared_ptr<void>();
    const CacheDeviceTierPtr tier = held ? appPTR->getDeviceCacheTier() : CacheDeviceTierPtr();
    if (!tier) {
        return;
    }
    for (const std::pair<const ImageLayerDesc, ImagePtr>& plane : planes) {
        const ImagePtr& image = plane.second;
        if (!image || !image->getCacheAPI() || !image->getEntryHeader() || !tier->promote(image)) {
            continue;
        }
        const CacheDeviceEntryPtr entry = tier->find(image->getKey());
        if (entry) {
            (*deviceLayers)[plane.first] = entry->image();
            inPlace->push_back(entry);
        }
    }
#else
    (void)planes;
    (void)deviceLayers;
    (void)inPlace;
#endif
}

/**
 * @brief Makes the frame store's entry of key the other holder of the device tier's images it was handed in place, as
 * it is of a region's outputs: when the pool takes one of their buffers mid-frame, the tier demotes or drops its entry
 * and the store still moves the pixels to RAM for the consumers left. Without it the store would keep a device image
 * nothing reads back, and its consumers would fall back to the CPU.
 **/
void
holdInStore(const FrameRenderContextPtr& context,
            const FrameStore::TaskKey& key,
            const std::vector<CacheDeviceEntryPtr>& inPlace)
{
#ifdef NATRON_HAVE_GPU
    if (inPlace.empty()) {
        return;
    }
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::shared_ptr<void> runtimeHeld = gpu ? gpu->holdRuntime() : std::shared_ptr<void>();
    const CacheDeviceTierPtr tier = runtimeHeld ? appPTR->getDeviceCacheTier() : CacheDeviceTierPtr();
    if (!tier) {
        return;
    }
    const std::weak_ptr<FrameRenderContext> weakContext = context;
    const std::weak_ptr<RenderStats> weakStats = context->getStats();
    for (const CacheDeviceEntryPtr& entry : inPlace) {
        // Only the layer whose buffer was taken: the others may still be read in place, by this frame and by others
        // the tier served them to.
        const DeviceImage* image = entry->image().get();
        const std::function<void()> evictFromStore = [weakContext, weakStats, key, image]() {
            const FrameRenderContextPtr held = weakContext.lock();
            if (held && (held->getStore().evictToRam(key, image) > 0)) {
                if (const RenderStatsPtr stats = weakStats.lock()) {
                    stats->noteEviction();
                }
            }
        };
        if (!tier->holdFor(entry, evictFromStore, weakContext)) {
            // The image left the tier after the store took it, so no eviction reaches the store any more and the pool
            // may have taken the buffer already: the store keeps its pixels in RAM instead.
            evictFromStore();
        }
    }
#else
    (void)context;
    (void)key;
    (void)inPlace;
#endif
}

} // namespace

EffectInstance::RenderRoIRetCode
RenderScheduler::renderTaskOnCpu(const FrameGraph& graph,
                                 int taskIndex,
                                 StorageModeEnum storage,
                                 std::map<ImageLayerDesc, ImagePtr>* planes)
{
    const FrameGraph::Task& task = graph.tasks[taskIndex];
    EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        return EffectInstance::eRenderRoIRetCodeFailed;
    }
    const FrameGraph::Task& caller = task.consumerTasks.empty() ? task : graph.tasks[task.consumerTasks.front()];
    EffectInstancePtr callerEffect = caller.key.node ? caller.key.node->getEffectInstance() : EffectInstancePtr();
    EffectInstance::RenderRoIArgs args(task.key.time,
                                       RenderScale::fromMipmapLevel(task.key.mipmapLevel),
                                       task.key.mipmapLevel,
                                       task.key.view,
                                       false /*byPassCache*/,
                                       task.roi,
                                       RectD(),
                                       task.components,
                                       task.bitdepth,
                                       false /*calledFromGetImage*/,
                                       callerEffect.get(),
                                       storage,
                                       caller.key.time);
    // A task under a context renders under the frame args the request pass planned for it.
    const FrameRenderContext* frameContext = AppTLS::currentFrameContext();
    ContextFrameArgsScope contextArgs(effect, (task.key.contextKey && frameContext) ? frameContext->getArgs(NodeCtxKey(task.key.node, task.key.contextKey)) : ParallelRenderArgsPtr());
    try {
        return effect->renderRoI(args, planes);
    } catch (const std::exception&) {
        return EffectInstance::eRenderRoIRetCodeFailed;
    } catch (...) {
        return EffectInstance::eRenderRoIRetCodeFailed;
    }
}

void
RenderScheduler::noteTaskRanOnCpu(const FrameRenderContext& context,
                                  const FrameGraph& graph,
                                  int taskIndex,
                                  EffectInstance::RenderCacheStateEnum cacheState,
                                  bool executed)
{
    const FrameGraph::Task& task = graph.tasks[taskIndex];
    if (!task.key.node || (cacheState == EffectInstance::eRenderCacheStateHit)) {
        return;
    }
    if (task.isIdentity || !executed) {
        for (int d : task.dependencies) {
            const FrameStore::TaskKey& input = graph.tasks[d].key;
            if (context.hasFreshOutput(input.node.get(), input.time, input.view)) {
                context.noteFreshOutput(task.key.node.get(), task.key.time, task.key.view);
                break;
            }
        }

        return;
    }
    task.key.node->noteExecution(Node::eExecutionDeviceCpu);
    context.noteFreshOutput(task.key.node.get(), task.key.time, task.key.view);
}

void
RenderScheduler::executeTask(const FramePtr& frame,
                             int taskIndex,
                             int budget,
                             std::vector<FramePtr>* finished)
{
    if (taskIndex >= frame->regionTasksBegin) {
        executeRegion(frame, taskIndex, budget, finished);

        return;
    }

    const FrameGraph::Task& task = frame->graph.tasks[taskIndex];
    const utilityProfile::Span timed("scheduler_task", [&task]() { return task.key.node ? task.key.node->getScriptName_mt_safe() : std::string(); });
    EffectInstance::RenderRoIRetCode retCode = EffectInstance::eRenderRoIRetCodeFailed;
    std::map<ImageLayerDesc, ImagePtr> planes;
    std::map<ImageLayerDesc, DeviceImagePtr> deviceLayers;
    EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
    bool servedInPlace = false;
    bool serveAborted = false;
    std::vector<CacheDeviceEntryPtr> inPlace;

    if (effect && task.servedFromCache && (task.servedTier == EffectInstance::OutputCacheTier::Device) && task.deviceMissingRoI.isNull()) {
        ProfileSink& sink = profileSink();
        const std::chrono::steady_clock::time_point serveStart = sink.isEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
        servedInPlace = serveFromDeviceTier(*frame->context, frame->graph, task, effect, &planes, &deviceLayers, &inPlace, &serveAborted);
        if (serveAborted) {
            retCode = EffectInstance::eRenderRoIRetCodeAborted;
        }
        if (servedInPlace) {
            retCode = EffectInstance::eRenderRoIRetCodeOk;
            if (sink.isEnabled()) {
                const long long wallNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - serveStart).count();
                sink.append(formatTaskRecord(task, effect, frame->sequence, taskIndex, wallNs, true, false, EffectInstance::eRenderCacheStateHit));
            }
        }
    }

    std::unique_ptr<Continuation> continuation;
    bool renders = effect && !servedInPlace && !serveAborted;
    if (renders && task.reusesStore) {
        renders = false;
        retCode = EffectInstance::eRenderRoIRetCodeOk;
    } else if (renders && !task.servedFromCache) {
        {
            QMutexLocker k(&_mutex);
            std::map<int, std::unique_ptr<Continuation>>::iterator resumed = frame->continuations.find(taskIndex);
            if ((resumed != frame->continuations.end()) && !resumed->second->extension) {
                continuation = std::move(resumed->second);
                frame->continuations.erase(resumed);
            }
        }
        if (!continuation) {
            switch (probeRenderContinuation(frame, taskIndex, taskIndex, budget, &continuation)) {
            case ProbeOutcome::Render:
                break;
            case ProbeOutcome::Parked:

                return;
            case ProbeOutcome::Failed:
                renders = false;
                retCode = EffectInstance::eRenderRoIRetCodeFailed;
                break;
            case ProbeOutcome::Aborted:
                renders = false;
                retCode = EffectInstance::eRenderRoIRetCodeAborted;
                break;
            }
        }
    }

    if (renders && continuation) {
        const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
        if (abortInfo && abortInfo->isAborted()) {
            renders = false;
            retCode = EffectInstance::eRenderRoIRetCodeAborted;
        } else if (!runContinuationCallback(frame, taskIndex, *continuation, budget)) {
            renders = false;
            retCode = EffectInstance::eRenderRoIRetCodeFailed;
        }
    }

    if (renders) {
        const FrameRenderContextPtr& renderContext = continuation ? continuation->context : frame->context;
        AppTLS::FrameContextScope scope(renderContext.get(), budget, runnablePriorityOf(frame->priority), true);
        OpenMPThreadsScope openMPThreads(budget);
        // A partial cache hit was not probed: renderRoI probes it inline if something is left to render.
        std::optional<EffectInstance::RenderContinuationHandledScope> handled;
        if (!task.servedFromCache) {
            handled.emplace(task.key.node.get(), task.key.time, task.key.view, task.key.contextKey, frame->depth, continuation ? continuation->state : std::shared_ptr<const void>());
        }
        ProfileSink& sink = profileSink();
        const bool profiling = sink.isEnabled();
        const std::chrono::steady_clock::time_point renderStart = profiling ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
        const int rendering = ++_tasksRendering;
        if (frame->context->getStats()) {
            frame->context->getStats()->noteConcurrentTasks(rendering);
        }
        EffectInstance::takeLastRenderCacheState();
        EffectInstance::takeLastRenderExecuted();
        retCode = renderTaskOnCpu(frame->graph, taskIndex, task.storage, &planes);
        const EffectInstance::RenderCacheStateEnum cacheState = EffectInstance::takeLastRenderCacheState();
        const bool executed = EffectInstance::takeLastRenderExecuted();
        if (retCode == EffectInstance::eRenderRoIRetCodeOk) {
            noteTaskRanOnCpu(*frame->context, frame->graph, taskIndex, cacheState, executed);
        }
        --_tasksRendering;
        if (profiling) {
            const long long wallNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - renderStart).count();
            sink.append(formatTaskRecord(task, effect, frame->sequence, taskIndex, wallNs, retCode == EffectInstance::eRenderRoIRetCodeOk, false, cacheState));
        }

#ifndef NDEBUG
        for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
            assert(!it->second || (it->second->getStorageMode() != eStorageModeGLTex));
        }
#endif
        const OSGLContextPtr threadContext = appPTR ? appPTR->getGPUContextPool()->getContextForCurrentThread() : OSGLContextPtr();
        if (threadContext) {
            if (threadContext->getRenderBindCount() != 0) {
                failTaskWithReason(effect, "left its thread's OpenGL context bound");
                retCode = EffectInstance::eRenderRoIRetCodeFailed;
            }
            // The next task on this thread may belong to another frame and must find no context current.
            OSGLContext::unsetCurrentContextNoRender();
        }
    }

    if (continuation) {
        FrameStore& store = frame->context->getStore();
        for (const FrameStore::TaskKey& key : continuation->rootKeys) {
            store.release(key);
        }
    }

    if ((retCode == EffectInstance::eRenderRoIRetCodeOk) && !task.reusesStore) {
        FrameStore& store = frame->context->getStore();
        // Released before storing this task's planes, so that the inputs and the output of a chain are never both
        // counted in flight.
        for (std::vector<int>::const_iterator it = task.dependencies.begin(); it != task.dependencies.end(); ++it) {
            store.release(frame->graph.tasks[*it].key);
        }
        const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
        // The consumers of a task of an aborted frame never run, so its planes would only be held until it finishes.
        if ((task.consumers > 0) && !(abortInfo && abortInfo->isAborted())) {
            if (task.servedFromCache && !servedInPlace) {
                bool onGpu = false;
                bool onCpu = false;
                consumerDevices(frame->graph, task, &onGpu, &onCpu);
                if (onGpu) {
                    promoteForGpu(planes, &deviceLayers, &inPlace);
                }
            }
            if (deviceLayers.empty()) {
                store.put(task.key, planes, task.renderedRoI, task.consumers);
            } else {
                store.put(task.key, planes, std::move(deviceLayers), task.renderedRoI, task.consumers);
                holdInStore(frame->context, task.key, inPlace);
            }
        }
        // A task served in place ran nothing.
        if (frame->context->getStats() && !servedInPlace) {
            frame->context->getStats()->incTasksRun();
        }
    }

    completeTask(frame, taskIndex, retCode, std::move(planes), finished);
} // RenderScheduler::executeTask

bool
RenderScheduler::runContinuationCallback(const FramePtr& frame,
                                         int probed,
                                         const Continuation& continuation,
                                         int budget)
{
    if (!continuation.callback) {
        return true;
    }
    const FrameGraph::Task& task = frame->graph.tasks[probed];
    const EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
    AppTLS::FrameContextScope scope(continuation.context.get(), budget, runnablePriorityOf(frame->priority), true);
    OpenMPThreadsScope openMPThreads(budget);
    ContextFrameArgsScope contextArgs(effect, task.key.contextKey ? continuation.context->getArgs(NodeCtxKey(task.key.node, task.key.contextKey)) : ParallelRenderArgsPtr());
    EffectInstance::RenderContinuationHandledScope handled(task.key.node.get(), task.key.time, task.key.view, task.key.contextKey, frame->depth + 1);
    StatusEnum status = eStatusFailed;
    try {
        status = continuation.callback();
    } catch (...) {
        status = eStatusFailed;
    }

    return status == eStatusOK;
}

RenderScheduler::ProbeOutcome
RenderScheduler::probeRenderContinuation(const FramePtr& frame,
                                         int taskIndex,
                                         int probedIndex,
                                         int budget,
                                         std::unique_ptr<Continuation>* continuation)
{
    const FrameGraph::Task& task = frame->graph.tasks[taskIndex];
    const FrameGraph::Task& probedTask = frame->graph.tasks[probedIndex];
    const EffectInstancePtr effect = probedTask.key.node->getEffectInstance();
    if (!effect) {
        return ProbeOutcome::Failed;
    }
    AppTLS::FrameContextScope scope(frame->context.get(), budget, runnablePriorityOf(frame->priority), true);
    EffectInstance::RenderContinuation probed;
    bool hasContinuation = false;
    const Node* refused = 0;
    {
        std::vector<EffectInstance::RenderContinuationGuardedOutput> guarded;
        if (taskIndex >= frame->regionTasksBegin) {
            for (int member : frame->graph.regions[taskIndex - frame->regionTasksBegin].members) {
                if (member == probedIndex) {
                    continue;
                }
                const FrameGraph::Task& memberTask = frame->graph.tasks[member];
                EffectInstance::RenderContinuationGuardedOutput output;
                output.node = memberTask.key.node.get();
                output.time = memberTask.key.time;
                output.view = memberTask.key.view;
                output.contextKey = memberTask.key.contextKey;
                guarded.push_back(output);
            }
        }
        EffectInstance::RenderContinuationProbeGuardScope guard(std::move(guarded));
        const ParallelRenderArgsPtr taskArgs = frame->context->getArgs(NodeCtxKey(probedTask.key.node, probedTask.key.contextKey));
        ContextFrameArgsScope contextArgs(effect, probedTask.key.contextKey ? taskArgs : ParallelRenderArgsPtr());
        EffectInstance::RenderContinuationHandledScope handled(probedTask.key.node.get(), probedTask.key.time, probedTask.key.view, probedTask.key.contextKey, frame->depth);
        EffectInstance::RenderContinuationArgs args;
        args.time = probedTask.key.time;
        args.view = probedTask.key.view;
        args.mipmapLevel = probedTask.key.mipmapLevel;
        args.roi = probedTask.roi;
        args.context = taskArgs ? taskArgs->context : RenderContextPtr();
        args.depth = frame->depth;
        try {
            hasContinuation = effect->getRenderContinuation(args, &probed);
        } catch (...) {
            failTaskWithReason(effect, "threw from its render continuation probe");

            return ProbeOutcome::Failed;
        }
        refused = guard.refusedNode();
    }
    if (refused) {
        bool directInput = false;
        for (int i = 0; i < effect->getNInputs(); ++i) {
            const EffectInstancePtr input = effect->getInput(i);
            if (input && (input->getNode().get() == refused)) {
                directInput = true;
                break;
            }
        }
        effect->failRenderContinuationUndeclaredRead(refused->getScriptName_mt_safe(), directInput);
        failTaskWithReason(effect, directInput ? "read an input its render continuation probe declares unread" : "pulled a node its region renders after the render continuation probe");

        return ProbeOutcome::Failed;
    }
    if (!hasContinuation) {
        return ProbeOutcome::Render;
    }
    std::unique_ptr<Continuation> made(new Continuation);
    made->context = frame->context;
    made->callback = std::move(probed.continuation);
    made->state = std::move(probed.state);
    if (probed.requests.empty()) {
        *continuation = std::move(made);

        return ProbeOutcome::Render;
    }
    if (frame->depth >= EffectInstance::kMaxRenderContinuationDepth) {
        effect->failRenderContinuationTooDeep();
        failTaskWithReason(effect, "asked for a render continuation deeper than the most allowed");

        return ProbeOutcome::Failed;
    }

    std::vector<RequestPassRoot> passRoots;
    std::vector<FrameStore::TaskKey> rootKeys;
    std::vector<std::list<ImageLayerDesc>> rootComponents;
    // Requests for different layers of one output share its root, which renders their union.
    std::vector<std::list<ImageLayerDesc>> requestComponents;
    requestComponents.reserve(probed.requests.size());
    for (const EffectInstance::RenderContinuationRequest& request : probed.requests) {
        if (!request.node || !request.node->getEffectInstance()) {
            failTaskWithReason(effect, "asked its render continuation for a node without an effect");

            return ProbeOutcome::Failed;
        }
        RenderContextPtr restricted;
        FrameStore::TaskKey key;
        key.node = request.node;
        key.time = request.time;
        key.view = request.view;
        key.mipmapLevel = probedTask.key.mipmapLevel;
        key.contextKey = restrictContextToNode(request.context, request.node, &restricted);
        RequestPassRoot root;
        root.node = request.node;
        root.context = restricted;
        root.time = request.time;
        root.view = request.view;
        root.mipmapLevel = probedTask.key.mipmapLevel;
        root.roi = request.roi;
        passRoots.push_back(root);
        // Distinct keys in their first request's order, which is how buildGraph numbers its roots.
        std::size_t index = 0;
        while ((index < rootKeys.size()) && !(rootKeys[index] == key)) {
            ++index;
        }
        if (index == rootKeys.size()) {
            rootKeys.push_back(key);
            rootComponents.emplace_back();
        }
        const std::list<ImageLayerDesc> comps = request.comps.empty() ? std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()) : request.comps;
        for (const ImageLayerDesc& comp : comps) {
            if (std::find(rootComponents[index].begin(), rootComponents[index].end(), comp) == rootComponents[index].end()) {
                rootComponents[index].push_back(comp);
            }
        }
        requestComponents.push_back(comps);
    }
    std::vector<int> rootReads(rootKeys.size(), 0);
    std::vector<int> requestRoots;
    requestRoots.reserve(probed.requests.size());
    for (const EffectInstance::RenderContinuationRequest& request : probed.requests) {
        RenderContextPtr restricted;
        FrameStore::TaskKey key;
        key.node = request.node;
        key.time = request.time;
        key.view = request.view;
        key.mipmapLevel = probedTask.key.mipmapLevel;
        key.contextKey = restrictContextToNode(request.context, request.node, &restricted);
        requestRoots.push_back((int)(std::find(rootKeys.begin(), rootKeys.end(), key) - rootKeys.begin()));
        ++rootReads[requestRoots.back()];
    }

    // The extension's own map: the planned one is read without a lock by the tasks running.
    const std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
    if (EffectInstance::extendRequestPass(passRoots, *request, 0) == eStatusFailed) {
        failTaskWithReason(effect, "asked its render continuation for outputs the request pass could not plan");

        return ProbeOutcome::Failed;
    }
    const FrameRenderContextPtr extensionContext = FrameRenderContext::createExtension(frame->context, request, _nextStoreGeneration++);
    FrameGraph graph;
    {
        AppTLS::FrameContextScope extensionScope(extensionContext.get(), budget, runnablePriorityOf(frame->priority), true);
        graph = buildGraph(extensionContext, rootKeys);
        if (graph.tasks.size() < rootKeys.size()) {
            failTaskWithReason(effect, "asked its render continuation for outputs the request pass did not reach");

            return ProbeOutcome::Failed;
        }
        for (std::size_t i = 0; i < rootKeys.size(); ++i) {
            FrameGraph::Task& root = graph.tasks[i];
            root.components = rootComponents[i];
            root.estimatedBytes = estimateBytes(root.renderedRoI, root.components, root.bitdepth);
        }
        // A task served from the cache is not probed, as renderRoI returns a full hit before its probe.
        pruneBehindCacheHits(graph, extensionContext, (int)rootKeys.size());
    }
    made->context = extensionContext;
    planExtensionReuse(graph, rootReads, *extensionContext, &made->rootKeys);
    // The reuse keeps every root, first and in its order, with the key the store holds it under.
    for (std::size_t r = 0; r < probed.requests.size(); ++r) {
        const FrameGraph::Task& root = graph.tasks[requestRoots[r]];
        ContinuationInput input;
        input.request = probed.requests[r];
        input.key = root.key;
        input.renderedRoI = root.renderedRoI;
        input.components = requestComponents[r];
        made->inputs.push_back(std::move(input));
    }

    bool rendersAny = false;
    for (const FrameGraph::Task& extensionTask : graph.tasks) {
        rendersAny = rendersAny || !extensionTask.reusesStore;
    }
    if (!rendersAny) {
        *continuation = std::move(made);

        return ProbeOutcome::Render;
    }

    if (!frame->cpuOnly) {
        AppTLS::FrameContextScope extensionScope(extensionContext.get(), budget, runnablePriorityOf(frame->priority), true);
        // A parked region task reads the roots on the device; a CPU task reads them in RAM.
        placeExtensionGraph(graph, extensionContext, taskIndex >= frame->regionTasksBegin);
    }
    // The extension's regions leave device images in the store it shares, which outlives the extension.
    std::shared_ptr<void> gpuLease = graph.regions.empty() ? std::shared_ptr<void>() : holdGpuRegionRuntime();

    FramePtr extension = std::make_shared<Frame>();
    extension->context = extensionContext;
    extension->graph = std::move(graph);
    extension->priority = frame->priority;
    extension->regionTasksBegin = (int)extension->graph.tasks.size();
    extension->remainingTasks = (int)extension->graph.tasks.size();
    if (!extension->graph.regions.empty()) {
        appendRegionTasks(extension.get());
        extension->gpuLease = gpuLease;
    }
    extension->cpuOnly = frame->cpuOnly;
    extension->parent = frame;
    extension->parentTask = taskIndex;
    extension->depth = frame->depth + 1;
    made->extension = extension;

    int toStart = 0;
    int runnablePriority = 0;
    {
        QMutexLocker k(&_mutex);
        const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
        // The pins the reuse took go with the store, which the frame's end or restart clears.
        if (frame->dead || frame->finished || frame->restartOnCpu || (abortInfo && abortInfo->isAborted())) {
            extension->parent.reset();

            return ProbeOutcome::Aborted;
        }
        extension->sequence = frame->sequence;
        // The task waits on no thread: its runnable ends here and the task is pushed again once the extension
        // finished.
        --_outstandingRunnables;
        --_runningTasks;
        unreserveLocked(task);
        --frame->runningTasks;
        if (taskIndex >= frame->regionTasksBegin) {
            --_runningGpuTasks;
            releaseGpuWaitingLocked();
        }
        if (task.sharesCachedOutput) {
            releaseSharedOutputLocked(task);
        }
        ++frame->pendingExtensions;
        std::unique_ptr<Continuation>& slot = frame->continuations[taskIndex];
        if (slot) {
            retireContinuationLocked(std::move(slot));
        }
        slot = std::move(made);
        if (gpuLease) {
            Frame* owner = frame.get();
            while (owner->parent) {
                owner = owner->parent.get();
            }
            if (!owner->gpuLease) {
                owner->gpuLease = gpuLease;
            }
        }
        _activeFrames.push_back(extension);
        if (abortInfo) {
            _framesByAbortInfo.emplace(abortInfo.get(), extension);
        }
        for (std::size_t i = 0; i < extension->graph.tasks.size(); ++i) {
            FrameGraph::Task& extensionTask = extension->graph.tasks[i];
            extensionTask.remainingDeps = (int)extensionTask.dependencies.size();
            extensionTask.unstartedConsumers = (int)extensionTask.consumerTasks.size();
            extensionTask.started = false;
            const bool member = (extensionTask.regionId >= 0) && ((int)i < extension->regionTasksBegin);
            if ((extensionTask.remainingDeps == 0) && !member) {
                pushReadyLocked(extension, (int)i);
            }
        }
        toStart = reserveRunnablesLocked(&runnablePriority);
    }
    startRunnables(toStart, runnablePriority);

    return ProbeOutcome::Parked;
} // RenderScheduler::probeRenderContinuation

void
RenderScheduler::planExtensionReuse(FrameGraph& graph,
                                    const std::vector<int>& rootReads,
                                    const FrameRenderContext& extension,
                                    std::vector<FrameStore::TaskKey>* rootKeys)
{
    FrameStore& store = extension.getStore();
    const std::vector<int>& generations = extension.getStoreGenerations();
    const int count = (int)graph.tasks.size();

    // Consumers before their dependencies, so that a task is decided once every task that could read it has been.
    std::vector<int> undecidedConsumers(count);
    std::vector<int> order;
    order.reserve(count);
    for (int i = 0; i < count; ++i) {
        undecidedConsumers[i] = (int)graph.tasks[i].consumerTasks.size();
        if (undecidedConsumers[i] == 0) {
            order.push_back(i);
        }
    }
    for (std::size_t next = 0; next < order.size(); ++next) {
        for (const int dep : graph.tasks[order[next]].dependencies) {
            if (--undecidedConsumers[dep] == 0) {
                order.push_back(dep);
            }
        }
    }

    std::vector<char> needed(count, 0);
    for (std::size_t i = 0; (i < rootReads.size()) && ((int)i < count); ++i) {
        needed[i] = rootReads[i] > 0;
    }
    if ((int)order.size() == count) {
        for (const int index : order) {
            if (!needed[index]) {
                continue;
            }
            FrameGraph::Task& task = graph.tasks[index];
            // Pinned once now, so that the entry outlives the release of its last planned consumer.
            for (std::size_t g = 1; g < generations.size(); ++g) {
                FrameStore::TaskKey key = task.key;
                key.generation = generations[g];
                if (store.retain(key, task.components, task.renderedRoI, 1)) {
                    task.key.generation = key.generation;
                    task.reusesStore = true;
                    break;
                }
            }
            if (!task.reusesStore) {
                for (const int dep : task.dependencies) {
                    needed[dep] = 1;
                }
            }
        }
    } else {
        std::fill(needed.begin(), needed.end(), 1);
    }

    std::vector<int> newIndex(count, -1);
    int keptCount = 0;
    for (int i = 0; i < count; ++i) {
        if (needed[i]) {
            newIndex[i] = keptCount++;
        }
    }
    std::vector<FrameGraph::Task> tasks;
    tasks.reserve(keptCount);
    for (int i = 0; i < count; ++i) {
        if (!needed[i]) {
            continue;
        }
        FrameGraph::Task task = std::move(graph.tasks[i]);
        if (task.reusesStore) {
            task.dependencies.clear();
            task.dependencyInputNbs.clear();
            task.estimatedBytes = 0;
        } else {
            for (int& dep : task.dependencies) {
                dep = newIndex[dep];
            }
            task.key.generation = generations.front();
        }
        task.consumerTasks.clear();
        tasks.push_back(std::move(task));
    }
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        for (const int dep : tasks[i].dependencies) {
            tasks[dep].consumerTasks.push_back((int)i);
        }
    }
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        tasks[i].consumers = (int)tasks[i].consumerTasks.size();
    }
    for (std::size_t i = 0; (i < rootReads.size()) && ((int)i < count); ++i) {
        if (newIndex[i] < 0) {
            continue;
        }
        FrameGraph::Task& root = tasks[newIndex[i]];
        root.consumers += rootReads[i];
        for (int r = 0; r < rootReads[i]; ++r) {
            rootKeys->push_back(root.key);
        }
    }
    for (FrameGraph::Task& task : tasks) {
        // The pin already counts one of the reads.
        if (task.reusesStore && (task.consumers > 1)) {
            store.retain(task.key, task.components, task.renderedRoI, task.consumers - 1);
        }
    }
    graph.tasks = std::move(tasks);
    setBranchFlags(&graph);
} // RenderScheduler::planExtensionReuse

void
RenderScheduler::executeRegion(const FramePtr& frame,
                               int taskIndex,
                               int budget,
                               std::vector<FramePtr>* finished)
{
    const utilityProfile::Span timed("scheduler_region");
    const FrameGraph::Task& unit = frame->graph.tasks[taskIndex];
    const int region = taskIndex - frame->regionTasksBegin;
    EffectInstance::RenderRoIRetCode retCode = EffectInstance::eRenderRoIRetCodeFailed;
    std::map<ImageLayerDesc, ImagePtr> planes;
    RegionBody body;
    {
        QMutexLocker k(&_mutex);
        body = _regionBody;
    }
    bool deviceLost = false;

    // Placement keeps the tasks the member's probe reads out of the region, so the probe finds them in the store as a
    // CPU task's would.
    int continuationMember = -1;
    if (body) {
        const std::vector<int>& members = frame->graph.regions[region].members;
        for (std::size_t i = 0; i < members.size(); ++i) {
            const FrameGraph::Task& member = frame->graph.tasks[members[i]];
            const EffectInstancePtr effect = member.key.node ? member.key.node->getEffectInstance() : EffectInstancePtr();
            if (effect && !member.isIdentity && !member.servedFromCache && !member.reusesStore && effect->offersRenderContinuation()) {
                continuationMember = (int)i;
                break;
            }
        }
    }
    std::unique_ptr<Continuation> continuation;
    bool runsBody = (bool)body;
    const int probed = (continuationMember >= 0) ? frame->graph.regions[region].members[continuationMember] : -1;
    if (continuationMember >= 0) {
        {
            QMutexLocker k(&_mutex);
            std::map<int, std::unique_ptr<Continuation>>::iterator resumed = frame->continuations.find(taskIndex);
            if ((resumed != frame->continuations.end()) && !resumed->second->extension) {
                continuation = std::move(resumed->second);
                frame->continuations.erase(resumed);
            }
        }
        if (!continuation) {
            switch (probeRenderContinuation(frame, taskIndex, probed, budget, &continuation)) {
            case ProbeOutcome::Render:
                break;
            case ProbeOutcome::Parked:

                return;
            case ProbeOutcome::Failed:
                runsBody = false;
                retCode = EffectInstance::eRenderRoIRetCodeFailed;
                break;
            case ProbeOutcome::Aborted:
                runsBody = false;
                retCode = EffectInstance::eRenderRoIRetCodeAborted;
                break;
            }
        }
        if (runsBody && continuation) {
            const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
            if (abortInfo && abortInfo->isAborted()) {
                runsBody = false;
                retCode = EffectInstance::eRenderRoIRetCodeAborted;
            } else if (!runContinuationCallback(frame, probed, *continuation, budget)) {
                runsBody = false;
                retCode = EffectInstance::eRenderRoIRetCodeFailed;
            }
        }
    }

    if (runsBody) {
        // The host time either side of the region, when the device idles and may lower its clocks.
        std::optional<utilityProfile::Span> enterTimed(std::in_place, "gpu_region_enter");
        // As executeTask(): should the member fall back to the CPU, its renderRoI neither probes again nor misses
        // the extension's outputs.
        const FrameRenderContextPtr& renderContext = continuation ? continuation->context : frame->context;
        AppTLS::FrameContextScope scope(renderContext.get(), budget, runnablePriorityOf(frame->priority), true);
        OpenMPThreadsScope openMPThreads(budget);
        std::optional<EffectInstance::RenderContinuationHandledScope> handled;
        if (continuation) {
            const FrameGraph::Task& probedTask = frame->graph.tasks[probed];
            handled.emplace(probedTask.key.node.get(), probedTask.key.time, probedTask.key.view, probedTask.key.contextKey, frame->depth, continuation->state);
        }
        const int rendering = ++_tasksRendering;
        if (frame->context->getStats()) {
            frame->context->getStats()->noteConcurrentTasks(rendering);
        }
        RegionReport report;
        report.recordTransfers = profileSink().isEnabled();
        report.continuationMember = continuationMember;
        if (continuation) {
            report.continuationInputs = continuation->inputs;
            report.continuationState = continuation->state;
        }
        enterTimed.reset();
        try {
            retCode = body(frame->context, frame->graph, region, [this](int* cpuBudget) { return leaseCpuThreads(cpuBudget); }, &planes, &report);
        } catch (const std::exception&) {
            retCode = EffectInstance::eRenderRoIRetCodeFailed;
        } catch (...) {
            retCode = EffectInstance::eRenderRoIRetCodeFailed;
        }
        --_tasksRendering;
        const utilityProfile::Span exitTimed("gpu_region_exit");
        ProfileSink& sink = profileSink();
        if (sink.isEnabled()) {
            const std::vector<int>& members = frame->graph.regions[region].members;
            const bool ok = retCode == EffectInstance::eRenderRoIRetCodeOk;
            std::string lines;
            GpuRegionTimes times;
            for (std::size_t i = 0; i < members.size(); ++i) {
                const FrameGraph::Task& member = frame->graph.tasks[members[i]];
                const EffectInstancePtr effect = member.key.node ? member.key.node->getEffectInstance() : EffectInstancePtr();
                const long long memberNs = (i < report.memberNs.size()) ? report.memberNs[i] : 0;
                const EffectInstance::RenderCacheStateEnum memberState = (i < report.memberCache.size()) ? report.memberCache[i] : EffectInstance::eRenderCacheStateBypass;
                lines += formatTaskRecord(member, effect, frame->sequence, members[i], memberNs, ok, !report.cpuFallback.empty(), memberState);
                const bool ran = report.cpuFallback.empty() || ((i < report.memberCache.size()) && (memberState != EffectInstance::eRenderCacheStateHit));
                if (ran) {
                    times.executed.push_back(members[i]);
                }
            }
            times.uploadMs = report.uploadMs;
            times.uploadBytes = report.uploadBytes;
            times.kernelMs = report.kernelMs;
            times.downloadMs = report.downloadMs;
            times.downloadBytes = report.downloadBytes;
            times.wallMs = report.wallMs;
            times.strips = report.strips;
            times.stripsInFlight = report.stripsInFlight;
            times.overlapStrips = report.overlapStrips;
            times.transferHiddenMs = report.transferHiddenMs;
            times.transferExposedMs = report.transferExposedMs;
            times.planMs = report.planMs;
            times.prepareMs = report.prepareMs;
            times.recordMs = report.recordMs;
            times.acquireMs = report.acquireMs;
            times.submitWaitMs = report.submitWaitMs;
            times.poolMisses = report.poolMisses;
            times.importCount = report.importCount;
            times.newImportBytes = report.newImportBytes;
            times.predictedTransferMs = report.predictedTransferMs;
            times.prepareWaitMs = report.prepareWaitMs;
            times.uploadsImported = report.uploadsImported;
            times.uploadsStaged = report.uploadsStaged;
            times.downloadsImported = report.downloadsImported;
            times.downloadsStaged = report.downloadsStaged;
            times.importsAtUpload = report.importsAtUpload;
            times.importsAtDownload = report.importsAtDownload;
            times.stagedDisabled = report.stagedDisabled;
            times.stagedUnaligned = report.stagedUnaligned;
            times.stagedImportFailed = report.stagedImportFailed;
            times.stagedForgotten = report.stagedForgotten;
            times.memberIntervals = std::move(report.memberIntervals);
            times.ownershipMs = report.ownershipMs;
            times.uploads = std::move(report.uploads);
            times.downloads = std::move(report.downloads);
            times.fallback = report.cpuFallback;
            times.retries = report.retries;
            lines += formatRegionRecord(frame->sequence, region, members, times);
            sink.append(lines);
        }
        deviceLost = report.deviceLost && (retCode != EffectInstance::eRenderRoIRetCodeAborted);
        if ((retCode == EffectInstance::eRenderRoIRetCodeOk) && !deviceLost) {
            const std::vector<int>& members = frame->graph.regions[region].members;
            // Members read one another on the device, where no pull lights their edges; members come after their
            // inputs, so an input's output is known fresh before its consumers are looked at.
            for (std::size_t i = 0; (i < members.size()) && (i < report.memberRanOnDevice.size()); ++i) {
                const FrameGraph::Task& member = frame->graph.tasks[members[i]];
                if (!member.key.node) {
                    continue;
                }
                const bool ran = report.memberRanOnDevice[i] != 0;
                bool freshInput = false;
                for (std::size_t k = 0; (k < member.dependencies.size()) && (k < member.dependencyInputNbs.size()); ++k) {
                    const FrameStore::TaskKey& input = frame->graph.tasks[member.dependencies[k]].key;
                    if ((member.dependencyInputNbs[k] < 0) || !frame->context->hasFreshOutput(input.node.get(), input.time, input.view)) {
                        continue;
                    }
                    freshInput = true;
                    if (ran || member.isIdentity) {
                        member.key.node->noteInputExecution(member.dependencyInputNbs[k]);
                    }
                }
                if (ran) {
                    member.key.node->noteExecution(Node::eExecutionDeviceGpu);
                    if (member.userPlacement == FrameGraph::UserPlacement::Gpu) {
                        member.key.node->setForcedGpuRuntimeFallback(std::string());
                    }
                }
                if (ran || (member.isIdentity && freshInput)) {
                    frame->context->noteFreshOutput(member.key.node.get(), member.key.time, member.key.view);
                }
            }
        }
        if (deviceLost || !report.cpuFallback.empty()) {
            RegionFallback fallback;
            fallback.region = region;
            fallback.reason = report.cpuFallback;
            fallback.deviceLost = deviceLost;
            fallback.retries = report.retries;
            const std::string forcedText = deviceLost ? std::string("device lost") : report.cpuFallback;
            const std::vector<int>& members = frame->graph.regions[region].members;
            for (std::size_t i = 0; i < members.size(); ++i) {
                const FrameGraph::Task& member = frame->graph.tasks[members[i]];
                // A partial fallback keeps the members that finished on the device; a lost device discards them all.
                const bool ranOnDevice = !deviceLost && (i < report.memberRanOnDevice.size()) && (report.memberRanOnDevice[i] != 0);
                if (member.key.node && !member.isIdentity && !ranOnDevice && (member.userPlacement == FrameGraph::UserPlacement::Gpu)) {
                    member.key.node->setForcedGpuRuntimeFallback(forcedText);
                }
            }
            QMutexLocker k(&_mutex);
            frame->fallbacks.push_back(std::move(fallback));
        }
    } else if (!body && appPTR) {
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("RenderScheduler"), QDateTime::currentDateTime(),
                                        QString::fromUtf8("Render task failed: a GPU region was scheduled with no region body set"));
    }

    if (continuation) {
        FrameStore& store = frame->context->getStore();
        for (const FrameStore::TaskKey& key : continuation->rootKeys) {
            store.release(key);
        }
    }

    if ((retCode == EffectInstance::eRenderRoIRetCodeOk) && !deviceLost) {
        FrameStore& store = frame->context->getStore();
        for (std::vector<int>::const_iterator it = unit.dependencies.begin(); it != unit.dependencies.end(); ++it) {
            store.release(frame->graph.tasks[*it].key);
        }
        const RenderStatsPtr& stats = frame->context->getStats();
        if (stats) {
            for (std::size_t i = 0; i < frame->graph.regions[region].members.size(); ++i) {
                stats->incTasksRun();
            }
        }
    }

    completeTask(frame, taskIndex, retCode, std::move(planes), finished, deviceLost);
}

void
RenderScheduler::completeTask(const FramePtr& frame,
                              int taskIndex,
                              EffectInstance::RenderRoIRetCode retCode,
                              std::map<ImageLayerDesc, ImagePtr>&& planes,
                              std::vector<FramePtr>* finished,
                              bool deviceLost)
{
    const FrameGraph::Task& task = frame->graph.tasks[taskIndex];
    int toStart = 0;
    int runnablePriority = 0;
    std::vector<ReadyRef> purgedOnFailure;
    bool failsFrame = retCode == EffectInstance::eRenderRoIRetCodeFailed;

    // Once the consumers are ready the frame can finish and its caller clear the cache before this
    // thread returns, and a plane held here would count as a use that keeps the cleared entry in
    // RAM. The consumers read theirs from the store.
    if (task.consumers > 0) {
        planes.clear();
    }
    {
        QMutexLocker k(&_mutex);
        --_outstandingRunnables;
        --_runningTasks;
        unreserveLocked(task);
        --frame->runningTasks;
        if (taskIndex >= frame->regionTasksBegin) {
            --_runningGpuTasks;
            releaseGpuWaitingLocked();
        }
        _peakBytesInFlight = std::max(_peakBytesInFlight, bytesInFlightLocked());
        if (task.sharesCachedOutput) {
            releaseSharedOutputLocked(task);
        }

        if (deviceLost && frame->parent) {
            // An extension shares the store of the frame it extends, which a restart clears: the frame owning the
            // store restarts, and its extensions, this one among them, are dropped.
            FramePtr owner = frame->parent;
            while (owner->parent) {
                owner = owner->parent;
            }
            if (!owner->dead && !owner->finished && !owner->restartOnCpu) {
                owner->restartOnCpu = true;
                std::vector<int> dropped;
                purgeQueuedLocked(owner, &dropped);
                std::vector<FramePtr> extensions;
                for (const std::pair<const int, std::unique_ptr<Continuation>>& waiting : owner->continuations) {
                    if (waiting.second->extension) {
                        extensions.push_back(waiting.second->extension);
                    }
                }
                std::vector<ReadyRef> droppedExtensionTasks;
                for (const FramePtr& extension : extensions) {
                    abortLocked(extension, &droppedExtensionTasks, finished);
                }
            }
            deviceLost = false;
            failsFrame = false;
            retCode = EffectInstance::eRenderRoIRetCodeAborted;
        }
        if (deviceLost && !frame->dead && !frame->finished && !frame->restartOnCpu) {
            frame->restartOnCpu = true;
            // The store goes with the restart, so the inputs of the dropped tasks need no release.
            std::vector<int> dropped;
            purgeQueuedLocked(frame, &dropped);
        }

        const bool restarting = frame->restartOnCpu && !frame->dead;
        if (restarting) {
            // What a task returns while the frame waits for its restart is dropped with the store; a failure caused by
            // the loss would only recur, or not, on the CPU.
            failsFrame = false;
            // An extension's tasks read and write the store the restart clears.
            std::vector<FramePtr> extensions;
            for (const std::pair<const int, std::unique_ptr<Continuation>>& waiting : frame->continuations) {
                if (waiting.second->extension) {
                    extensions.push_back(waiting.second->extension);
                }
            }
            std::vector<ReadyRef> droppedExtensionTasks;
            for (const FramePtr& extension : extensions) {
                abortLocked(extension, &droppedExtensionTasks, finished);
            }
            if (frame->restartOnCpu && canFinishLocked(*frame)) {
                restartOnCpuLocked(frame, finished);
            }
        } else if (retCode != EffectInstance::eRenderRoIRetCodeOk) {
            markDeadLocked(frame, retCode);
            if (retCode == EffectInstance::eRenderRoIRetCodeFailed) {
                abortLocked(frame, &purgedOnFailure, finished);
            }
        } else if (frame->context->getAbortInfo() && frame->context->getAbortInfo()->isAborted()) {
            markDeadLocked(frame, EffectInstance::eRenderRoIRetCodeAborted);
        }

        // A restart may have dropped the task standing for a region, which task refers to.
        if (!restarting && frame->dead) {
            if (canFinishLocked(*frame)) {
                finishLocked(frame, finished);
            }
        } else if (!restarting) {
            if (task.consumers == 0) {
                frame->rootPlanes = std::move(planes);
            }
            --frame->remainingTasks;
            if (frame->graph.regions.empty()) {
                for (std::vector<int>::const_iterator it = task.consumerTasks.begin(); it != task.consumerTasks.end(); ++it) {
                    FrameGraph::Task& consumer = frame->graph.tasks[*it];
                    if (--consumer.remainingDeps == 0) {
                        pushReadyLocked(frame, *it);
                    }
                }
            } else {
                // A consumer inside a region waits through the task standing for its region.
                for (std::vector<int>::const_iterator it = task.consumerTasks.begin(); it != task.consumerTasks.end(); ++it) {
                    const int consumerRegion = frame->graph.tasks[*it].regionId;
                    const int next = (consumerRegion >= 0) ? (frame->regionTasksBegin + consumerRegion) : *it;
                    FrameGraph::Task& consumer = frame->graph.tasks[next];
                    if (--consumer.remainingDeps == 0) {
                        pushReadyLocked(frame, next);
                    }
                }
            }
            if (frame->remainingTasks == 0) {
                finishLocked(frame, finished);
            }
        }
        toStart = reserveRunnablesLocked(&runnablePriority);
    }
    startRunnables(toStart, runnablePriority);

    if (failsFrame) {
        releasePurgedInputs(purgedOnFailure);
        // The running siblings would otherwise render in full for a frame whose result is dropped.
        const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
        if (abortInfo) {
            abortInfo->setAborted();
            abort(abortInfo);
        }
    }
} // RenderScheduler::completeTask

void
RenderScheduler::setProfilePath(const std::string& path)
{
    profileSink().setPath(path);
}

std::string
RenderScheduler::getProfileFilePath()
{
    return profileSink().getFilePath();
}

void
RenderScheduler::flushProfile()
{
    profileSink().flush();
}

RenderScheduler::SharedOutputKey
RenderScheduler::sharedOutputKeyOf(const FrameGraph::Task& task)
{
    const double time = task.cacheKeyHasTime ? task.key.time : 0.;

    return SharedOutputKey(task.key.node.get(), task.nodeHash, task.key.view.value(), task.cacheMipmapLevel, task.cacheKeyHasTime, time);
}

void
RenderScheduler::releaseSharedOutputLocked(const FrameGraph::Task& task)
{
    const SharedOutputKey key = sharedOutputKeyOf(task);

    if (_sharedOutputsRunning.erase(key) == 0) {
        return;
    }

    typedef std::multimap<SharedOutputKey, ReadyRef>::iterator DeferredIt;
    const std::pair<DeferredIt, DeferredIt> range = _deferredReady.equal_range(key);
    for (DeferredIt it = range.first; it != range.second; ++it) {
        pushReadyLocked(it->second.frame, it->second.task);
    }
    _deferredReady.erase(range.first, range.second);
}

void
RenderScheduler::pushReadyLocked(const FramePtr& frame,
                                 int task)
{
    ReadyHeap* heap = isGatedLocked(*frame, task) ? &_gatedReady : &_freeReady;
    ReadyRef ref;

    ref.frame = frame;
    ref.task = task;
    heap->push_back(std::move(ref));
    std::push_heap(heap->begin(), heap->end(), ReadyRefWorse());
}

bool
RenderScheduler::isGatedLocked(const Frame& frame,
                               int task)
{
    const FrameGraph::Task& t = frame.graph.tasks[task];

    if (t.startsBranch) {
        return true;
    }
    if (!t.sharesEveryInput) {
        return false;
    }
    // The last of the consumers of an input to start frees it, as a task continuing a branch does: the sides of a
    // diamond run together, while the many iterations of a loop body reading one image are admitted under the budget.
    for (std::vector<int>::const_iterator it = t.dependencies.begin(); it != t.dependencies.end(); ++it) {
        const int ownEdges = t.started ? 0 : (int)std::count(t.dependencies.begin(), t.dependencies.end(), *it);
        if (frame.graph.tasks[*it].unstartedConsumers == ownEdges) {
            return false;
        }
    }

    return true;
}

void
RenderScheduler::markStartedLocked(Frame* frame,
                                   int task)
{
    FrameGraph::Task& t = frame->graph.tasks[task];

    if (t.started) {
        return;
    }
    t.started = true;
    for (std::vector<int>::const_iterator it = t.dependencies.begin(); it != t.dependencies.end(); ++it) {
        --frame->graph.tasks[*it].unstartedConsumers;
    }
}

bool
RenderScheduler::isRegionTask(const ReadyRef& ref)
{
    return ref.task >= ref.frame->regionTasksBegin;
}

bool
RenderScheduler::isStaleLocked(const ReadyRef& ref) const
{
    if (ref.frame->finished || ref.frame->dead) {
        return true;
    }
    const AbortableRenderInfoPtr& abortInfo = ref.frame->context->getAbortInfo();

    return abortInfo && abortInfo->isAborted();
}

void
RenderScheduler::discardStaleTopsLocked(ReadyHeap* heap,
                                        std::vector<FramePtr>* finished)
{
    while (!heap->empty() && isStaleLocked(heap->front())) {
        FramePtr frame = heap->front().frame;
        if (heap == &_admittedReady) {
            unreserveLocked(frame->graph.tasks[heap->front().task]);
        }
        std::pop_heap(heap->begin(), heap->end(), ReadyRefWorse());
        heap->pop_back();
        if (frame->finished) {
            continue;
        }
        if (frame->context->getStats()) {
            frame->context->getStats()->incTasksPurged();
        }
        markDeadLocked(frame, EffectInstance::eRenderRoIRetCodeAborted);
        if (canFinishLocked(*frame)) {
            finishLocked(frame, finished);
        }
    }
}

void
RenderScheduler::admitGatedLocked(int maxRunnables)
{
    if (_gatedReady.empty()) {
        return;
    }
    // Admitting more than the threads that could take them would only hold their bytes back from other branches.
    int freeSlots = maxRunnables - _runningTasks - (int)_admittedReady.size();
    if (freeSlots <= 0) {
        return;
    }
    const std::size_t inFlight = bytesInFlightLocked();

    while ((freeSlots > 0) && !_gatedReady.empty()) {
        const ReadyRef& top = _gatedReady.front();
        const FrameGraph::Task& topTask = top.frame->graph.tasks[top.task];
        const std::size_t estimated = topTask.estimatedBytes;
        // A stale task is admitted only to be dropped by the next pop, which releases its reservation.
        const bool fits = isStaleLocked(top) || !isGatedLocked(*top.frame, top.task) || ((estimated <= _bytesBudget) && (inFlight + _reservedBytes <= _bytesBudget - estimated));
        const bool idle = (_runningTasks == 0) && _freeReady.empty() && _admittedReady.empty();
        // Stopping at the first task that does not fit, rather than skipping to smaller ones, keeps a large branch
        // from being starved by the small ones behind it.
        if (!fits && !idle) {
            break;
        }
        std::pop_heap(_gatedReady.begin(), _gatedReady.end(), ReadyRefWorse());
        ReadyRef ref = std::move(_gatedReady.back());
        _gatedReady.pop_back();
        // Counted as started once admitted, so that the next sibling sharing its inputs is admitted in this pass.
        markStartedLocked(ref.frame.get(), ref.task);
        _admittedReady.push_back(std::move(ref));
        std::push_heap(_admittedReady.begin(), _admittedReady.end(), ReadyRefWorse());
        _reservedBytes += estimated;
        --freeSlots;
    }
}

std::size_t
RenderScheduler::bytesInFlightLocked() const
{
    std::size_t bytes = 0;

    for (std::list<FramePtr>::const_iterator it = _activeFrames.begin(); it != _activeFrames.end(); ++it) {
        // An extension's outputs are in the store of the frame it extends.
        if (!(*it)->parent) {
            bytes += (*it)->context->getStore().hostBytesInFlight();
        }
    }

    return bytes;
}

void
RenderScheduler::markDeadLocked(const FramePtr& frame,
                                EffectInstance::RenderRoIRetCode retCode)
{
    if (frame->dead) {
        return;
    }
    frame->dead = true;
    frame->retCode = retCode;
}

void
RenderScheduler::finishLocked(const FramePtr& frame,
                              std::vector<FramePtr>* finished)
{
    if (frame->finished) {
        return;
    }
    frame->finished = true;
    _activeFrames.remove(frame);

    const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
    if (abortInfo) {
        typedef std::multimap<const AbortableRenderInfo*, FramePtr>::iterator RegistryIt;
        const std::pair<RegistryIt, RegistryIt> range = _framesByAbortInfo.equal_range(abortInfo.get());
        for (RegistryIt it = range.first; it != range.second; ++it) {
            if (it->second == frame) {
                _framesByAbortInfo.erase(it);
                break;
            }
        }
    }

    // The store is cleared by finalizeFrames(), so the inputs of the purged tasks need no release.
    std::vector<int> purged;
    purgeQueuedLocked(frame, &purged);
    retireContinuationsLocked(frame.get());

    if (frame->parent) {
        finishExtensionLocked(frame, finished);

        return;
    }
    finished->push_back(frame);
}

bool
RenderScheduler::canFinishLocked(const Frame& frame)
{
    return (frame.runningTasks == 0) && (frame.pendingExtensions == 0);
}

void
RenderScheduler::retireContinuationLocked(std::unique_ptr<Continuation> continuation)
{
    if (continuation) {
        _retiredContinuations.push_back(std::move(continuation));
    }
}

void
RenderScheduler::retireContinuationsLocked(Frame* frame)
{
    for (std::pair<const int, std::unique_ptr<Continuation>>& waiting : frame->continuations) {
        retireContinuationLocked(std::move(waiting.second));
    }
    frame->continuations.clear();
}

void
RenderScheduler::destroyRetiredContinuations()
{
    std::vector<std::unique_ptr<Continuation>> retired;
    {
        QMutexLocker k(&_mutex);
        retired.swap(_retiredContinuations);
    }
}

void
RenderScheduler::finishExtensionLocked(const FramePtr& extension,
                                       std::vector<FramePtr>* finished)
{
    const FramePtr parent = extension->parent;
    // Breaks the cycle through the continuation that holds the extension.
    extension->parent.reset();
    --parent->pendingExtensions;
    std::map<int, std::unique_ptr<Continuation>>::iterator waiting = parent->continuations.find(extension->parentTask);
    const bool ours = (waiting != parent->continuations.end()) && (waiting->second->extension == extension);
    const AbortableRenderInfoPtr& abortInfo = parent->context->getAbortInfo();
    const bool parentAlive = !parent->dead && !parent->finished && !parent->restartOnCpu && !(abortInfo && abortInfo->isAborted());
    if (ours && !extension->dead && parentAlive) {
        waiting->second->extension.reset();
        // Ahead of admission: what the task waits on is already held, and waiting for budget it holds itself could
        // stall the frame.
        ReadyRef ref;
        ref.frame = parent;
        ref.task = extension->parentTask;
        _freeReady.push_back(std::move(ref));
        std::push_heap(_freeReady.begin(), _freeReady.end(), ReadyRefWorse());

        return;
    }
    if (ours) {
        retireContinuationLocked(std::move(waiting->second));
        parent->continuations.erase(waiting);
    }
    if (parent->finished) {
        return;
    }
    if (parent->restartOnCpu && !parent->dead) {
        if (canFinishLocked(*parent)) {
            restartOnCpuLocked(parent, finished);
        }

        return;
    }
    const EffectInstance::RenderRoIRetCode retCode = extension->dead ? extension->retCode : EffectInstance::eRenderRoIRetCodeAborted;
    markDeadLocked(parent, retCode);
    if (retCode == EffectInstance::eRenderRoIRetCodeFailed) {
        // The abort that a failed task of the extension raises may have reached the frame first.
        parent->retCode = retCode;
    }
    std::vector<int> purged;
    purgeQueuedLocked(parent, &purged);
    if (canFinishLocked(*parent)) {
        finishLocked(parent, finished);
    }
}

void
RenderScheduler::restartOnCpuLocked(const FramePtr& frame,
                                    std::vector<FramePtr>* finished)
{
    frame->restartOnCpu = false;
    const AbortableRenderInfoPtr& abortInfo = frame->context->getAbortInfo();
    if (abortInfo && abortInfo->isAborted()) {
        markDeadLocked(frame, EffectInstance::eRenderRoIRetCodeAborted);
        finishLocked(frame, finished);

        return;
    }
    if (frame->context->getStats()) {
        frame->context->getStats()->noteCpuFallback("device lost");
    }
    frame->cpuOnly = true;
    // No task of the frame runs or is queued, so nothing reads the store or the graph.
    frame->context->getStore().clear();
    frame->gpuLease.reset();
    frame->rootPlanes.clear();
    retireContinuationsLocked(frame.get());

    FrameGraph& graph = frame->graph;
    graph.tasks.resize(frame->regionTasksBegin);
    graph.regions.clear();
    for (FrameGraph::Task& task : graph.tasks) {
        task.device = FrameGraph::Device::Cpu;
        task.regionId = -1;
        task.storage = eStorageModeRAM;
        task.remainingDeps = (int)task.dependencies.size();
        task.unstartedConsumers = (int)task.consumerTasks.size();
        task.started = false;
    }
    frame->remainingTasks = (int)graph.tasks.size();
    for (std::size_t i = 0; i < graph.tasks.size(); ++i) {
        if (graph.tasks[i].remainingDeps == 0) {
            pushReadyLocked(frame, (int)i);
        }
    }
}

void
RenderScheduler::purgeQueuedLocked(const FramePtr& frame,
                                   std::vector<int>* purged)
{
    ReadyHeap* const heaps[] = { &_freeReady, &_admittedReady, &_gatedReady };
    const std::size_t purgedBefore = purged->size();

    for (ReadyHeap* heap : heaps) {
        ReadyHeap::iterator kept = heap->begin();
        for (ReadyHeap::iterator it = heap->begin(); it != heap->end(); ++it) {
            if (it->frame == frame) {
                if (heap == &_admittedReady) {
                    unreserveLocked(frame->graph.tasks[it->task]);
                }
                purged->push_back(it->task);
            } else {
                if (kept != it) {
                    *kept = std::move(*it);
                }
                ++kept;
            }
        }
        if (kept != heap->end()) {
            heap->erase(kept, heap->end());
            std::make_heap(heap->begin(), heap->end(), ReadyRefWorse());
        }
    }
    for (std::vector<ReadyRef>::iterator it = _gpuWaiting.begin(); it != _gpuWaiting.end();) {
        if (it->frame == frame) {
            purged->push_back(it->task);
            it = _gpuWaiting.erase(it);
        } else {
            ++it;
        }
    }
    for (std::multimap<SharedOutputKey, ReadyRef>::iterator it = _deferredReady.begin(); it != _deferredReady.end();) {
        if (it->second.frame == frame) {
            purged->push_back(it->second.task);
            it = _deferredReady.erase(it);
        } else {
            ++it;
        }
    }

    const RenderStatsPtr& stats = frame->context->getStats();
    if (stats) {
        for (std::size_t i = purgedBefore; i < purged->size(); ++i) {
            stats->incTasksPurged();
        }
    }
}

void
RenderScheduler::abortLocked(const FramePtr& frame,
                             std::vector<ReadyRef>* purged,
                             std::vector<FramePtr>* finished)
{
    if (frame->finished) {
        return;
    }
    markDeadLocked(frame, EffectInstance::eRenderRoIRetCodeAborted);

    std::vector<int> tasks;
    purgeQueuedLocked(frame, &tasks);
    if (canFinishLocked(*frame)) {
        finishLocked(frame, finished);

        return;
    }
    for (std::vector<int>::const_iterator it = tasks.begin(); it != tasks.end(); ++it) {
        ReadyRef ref;
        ref.frame = frame;
        ref.task = *it;
        purged->push_back(std::move(ref));
    }
}

void
RenderScheduler::releasePurgedInputs(const std::vector<ReadyRef>& purged)
{
    // The running tasks of these frames may still read their inputs from the store, so it is not cleared until the
    // last of them returned; only the entries the purged tasks would have released go now.
    for (std::vector<ReadyRef>::const_iterator it = purged.begin(); it != purged.end(); ++it) {
        const FrameGraph& graph = it->frame->graph;
        const std::vector<int>& dependencies = graph.tasks[it->task].dependencies;
        for (std::vector<int>::const_iterator dep = dependencies.begin(); dep != dependencies.end(); ++dep) {
            it->frame->context->getStore().release(graph.tasks[*dep].key);
        }
    }
}

void
RenderScheduler::finishAbort(const std::vector<ReadyRef>& purged,
                             const std::vector<FramePtr>& finished)
{
    releasePurgedInputs(purged);
    destroyRetiredContinuations();
    if (!finished.empty()) {
        finalizeFrames(finished);
    }
    reevaluate();
}

int
RenderScheduler::reserveRunnablesLocked(int* priority)
{
    const int maxRunnables = std::max(1, QThreadPool::globalInstance()->maxThreadCount());

    admitGatedLocked(maxRunnables);

    const int idleRunnables = _outstandingRunnables - _runningTasks;
    const int wanted = (int)(_freeReady.size() + _admittedReady.size());
    const int toStart = std::min(wanted - idleRunnables, maxRunnables - _outstandingRunnables);
    if (toStart <= 0) {
        return 0;
    }
    _outstandingRunnables += toStart;

    bool interactive = false;
    if (!_freeReady.empty() && (_freeReady.front().frame->priority == Priority::Interactive)) {
        interactive = true;
    }
    if (!_admittedReady.empty() && (_admittedReady.front().frame->priority == Priority::Interactive)) {
        interactive = true;
    }
    *priority = interactive ? kInteractiveRunnablePriority : kBackgroundRunnablePriority;

    return toStart;
}

void
RenderScheduler::startRunnables(int count,
                                int priority)
{
    QThreadPool* pool = QThreadPool::globalInstance();

    for (int i = 0; i < count; ++i) {
        pool->start(new NodeTask(this), priority);
    }
}

void
RenderScheduler::finalizeFrames(const std::vector<FramePtr>& finished)
{
    if (!finished.empty() && profileSink().isEnabled()) {
        profileSink().flush();
    }
    for (std::vector<FramePtr>::const_iterator it = finished.begin(); it != finished.end(); ++it) {
        const FramePtr& frame = *it;
        // No task of a finished frame runs or is queued any more, so its fields are read without the lock.
        frame->context->getStore().clear();
        frame->gpuLease.reset();
        if (frame->dead) {
            frame->future->finish(frame->retCode, std::map<ImageLayerDesc, ImagePtr>(), std::move(frame->fallbacks));
        } else {
            frame->future->finish(EffectInstance::eRenderRoIRetCodeOk, std::move(frame->rootPlanes), std::move(frame->fallbacks));
        }
    }
}

void
RenderScheduler::reevaluate()
{
    int toStart = 0;
    int runnablePriority = 0;
    {
        QMutexLocker k(&_mutex);
        toStart = reserveRunnablesLocked(&runnablePriority);
    }
    startRunnables(toStart, runnablePriority);
}

NATRON_NAMESPACE_EXIT

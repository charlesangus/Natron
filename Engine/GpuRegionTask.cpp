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

#include "GpuRegionTask.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QDateTime>
#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/CacheRetention.h"
#include "Engine/CacheTier.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuMemberTiming.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuTransferModel.h"
#include "Engine/HostImageMemory.h"
#include "Engine/Image.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/OpenMPThreads.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderStats.h"
#include "Engine/TLSHolder.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDownscale.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

std::atomic<bool> gForceRaster(false);

// Only HostImageMemory's large buffers tell the import cache when they are freed. Smaller ones are
// plain mallocs and disk-cache images are mapped files, so an import of either cached by address
// could outlive the memory and serve a later allocation at that address.
bool
mayCacheImport(const void* data,
               std::size_t bytes)
{
    return data && (bytes > 0) && (HostImageMemory::bytesFrom(data) >= bytes);
}

void
logRegion(const NodePtr& node,
          const QString& message)
{
    if (!appPTR) {
        return;
    }
    const QString name = node ? QString::fromUtf8(node->getScriptName_mt_safe().c_str()) : QString::fromUtf8("RenderScheduler");
    appPTR->writeToErrorLog_mt_safe(name, QDateTime::currentDateTime(), message);
}

void
logRegionFailure(const NodePtr& node,
                 const std::string& reason)
{
    logRegion(node, QString::fromUtf8("GPU render failed: %1").arg(QString::fromUtf8(reason.c_str())));
}

gpu::GpuRuntime*
availableRuntime()
{
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;

    return (gpu && gpu->isAvailable()) ? gpu->runtime() : nullptr;
}

// The categories the CPU fallbacks are counted under; the detail goes to the error log.
const char* const kFallbackOutOfMemory = "out of device memory";
const char* const kFallbackRefused = "GPU refused";
const char* const kFallbackDeviceError = "GPU error";
const char* const kFallbackNoGpu = "no GPU";
const char* const kFallbackTooLarge = "too large for the GPU";
const char* const kFallbackRejected = "GPU result rejected";

// Two layers with one ID can still differ in channel names.
bool
sameLayer(const ImageLayerDesc& a,
          const ImageLayerDesc& b)
{
    return (a == b) && (a.getChannels() == b.getChannels());
}

bool
isContextAborted(const FrameRenderContextPtr& context)
{
    const AbortableRenderInfoPtr& abortInfo = context->getAbortInfo();

    return abortInfo && abortInfo->isAborted();
}

/**
 * @brief Renders the members of the region with renderRoI in topological order, as tasks outside every region would
 * run: each reads its inputs from the store and stores its output for its consumers, members and others, releasing the
 * outputs of the members it read. The images another region left on the device are downloaded first.
 **/
EffectInstance::RenderRoIRetCode
renderMembersOnCpu(const FrameRenderContextPtr& context,
                   const FrameGraph& graph,
                   int regionIndex,
                   const RenderScheduler::CpuFallbackLease& leaseCpu,
                   gpu::GpuRuntime* runtime,
                   std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
                   RenderScheduler::RegionReport* report)
{
    const FrameGraph::Region& region = graph.regions[regionIndex];
    FrameStore& store = context->getStore();

    for (int input : region.externalInputs) {
        const FrameGraph::Task& task = graph.tasks[input];
        std::list<DeviceImagePtr> deviceImages;
        if (task.components.empty() || !store.findDevice(task.key, task.components, task.renderedRoI, &deviceImages)) {
            continue;
        }
        std::list<ImagePtr> images;
        if (store.find(task.key, task.components, task.renderedRoI, &images)) {
            continue;
        }
#ifdef NATRON_HAVE_GPU
        // A member missing it would render it again through renderRoI, which only a lost device makes pointless.
        if (runtime && runtime->isLost()) {
            report->deviceLost = true;

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
#else
        Q_UNUSED(runtime);
        Q_UNUSED(report);
#endif
    }

    // Held while the members render, so that the CPU tasks sharing the pool count this region among them.
    int budget = 1;
    const std::shared_ptr<void> lease = leaseCpu ? leaseCpu(&budget) : std::shared_ptr<void>();
    AppTLS::ThreadBudgetScope budgetScope(budget);
    OpenMPThreadsScope openMPThreads(budget);

    for (int m : region.members) {
        if (isContextAborted(context)) {
            return EffectInstance::eRenderRoIRetCodeAborted;
        }
        const FrameGraph::Task& task = graph.tasks[m];
        std::map<ImageLayerDesc, ImagePtr> planes;
        EffectInstance::takeLastRenderCacheState();
        EffectInstance::takeLastRenderExecuted();
        const EffectInstance::RenderRoIRetCode code = RenderScheduler::renderTaskOnCpu(graph, m, eStorageModeRAM, &planes);
        const EffectInstance::RenderCacheStateEnum cacheState = EffectInstance::takeLastRenderCacheState();
        const bool executed = EffectInstance::takeLastRenderExecuted();
        if (report) {
            report->memberCache.push_back(cacheState);
        }
        if (code != EffectInstance::eRenderRoIRetCodeOk) {
            return code;
        }
        RenderScheduler::noteTaskRanOnCpu(*context, graph, m, cacheState, executed);
        for (int d : task.dependencies) {
            if (graph.tasks[d].regionId == regionIndex) {
                store.release(graph.tasks[d].key);
            }
        }
        if (task.consumers == 0) {
            if (rootPlanes) {
                *rootPlanes = planes;
            }
        } else if (!isContextAborted(context)) {
            store.put(task.key, planes, task.renderedRoI, task.consumers);
        }
    }

    return EffectInstance::eRenderRoIRetCodeOk;
}

#ifdef NATRON_HAVE_GPU

// A transparent huge page on x86-64 and on the common arm64 configuration.
constexpr VkDeviceSize kPrepareChunkAlignment = VkDeviceSize(2) << 20;

typedef std::chrono::steady_clock Clock;

long long
nsBetween(Clock::time_point begin,
          Clock::time_point end)
{
    return (long long)std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count();
}

double
msBetween(Clock::time_point begin,
          Clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

GpuImageView
viewOf(gpu::GpuBuffer* buffer,
       const GpuImageLayout& layout)
{
    GpuImageView view;

    view.buffer = buffer;
    view.byteOffset = 0;
    view.bounds = layout.bounds;
    view.rowStrideFloats = layout.bounds.width() * layout.nComps();
    view.nComps = layout.nComps();

    return view;
}

gpu::GpuDownscaleView
downscaleViewOf(const GpuImageView& view)
{
    gpu::GpuDownscaleView out;

    out.buffer = view.buffer;
    out.offsetFloats = view.byteOffset / sizeof(float);
    out.bounds = { view.bounds.x1, view.bounds.y1, view.bounds.x2, view.bounds.y2 };
    out.strideFloats = (std::uint32_t)view.rowStrideFloats;
    out.nComps = (std::uint32_t)view.nComps;

    return out;
}

/**
 * @brief One image the region holds on the device: an external input, or what a member writes. An identity member
 * shares the slot of its input.
 **/
struct Slot {
    GpuImageLayout layout;
    GpuImageView view;

    // The buffer the region owns, or none for a device image of another region read in place, held in pinned.
    gpu::GpuBufferHandle handle;
    GpuDeviceImagePtr pinned;

    // For an external input in RAM: the float image uploaded from, and the bytes uploaded of it.
    ImagePtr source;
    // Held from when the layout takes the source's bounds until the upload, so the pixels uploaded are the ones the
    // bounds describe.
    std::shared_ptr<Image::ReadAccess> sourceAccess;
    std::size_t uploadBytes = 0;

    // The buffer the upload lands in. A region run whole issues its uploads after recording every member, by which
    // time the slot may have released its handle to the spare list, so the upload keeps its own reference.
    gpu::GpuBufferHandle uploadTarget;

    // For an external input: its task, and what the members read of it.
    int externalTask = -1;
    RectI neededRoI;

    // The member writing it, -1 for an external input, and the last member reading it.
    int producer = -1;
    int lastRead = -1;

    // Read on the CPU after the region, so downloaded once nothing in the region uses it any more.
    bool download = false;
    int downloadAt = -1;
    bool downloadIssued = false;
    std::shared_ptr<Image::WriteAccess> downloadAccess;
    ImagePtr downloadImage;
    std::size_t downloadBytes = 0;
    gpu::TimelineValue downloadDone;
    ImagePtr downloaded;

    // In a region run whole, the segment releasing it to the transfer queue for its download.
    int downloadSegment = -1;

    // Read by another region or the root after this one, so never reused for another member.
    bool keep = false;
    int deviceOutputs = 0;

    // The root, handed to the viewer on the device, unless the region runs as strips, which download it.
    bool deviceRoot = false;

    // An admitted member's output, kept on the device to the end of a region run whole and then cached in the device
    // tier instead of being released.
    bool publish = false;

    // The download image is made as an entry of the host tier, which takes it once the run is done.
    bool admitHost = false;

    // Downloaded from a stripped run only for the host tier, read by nothing after the region: when no host entry can
    // be allocated for it, it is not downloaded at all.
    bool hostOnly = false;

    // For a member output grown from a partial entry of the device tier: that entry's image, pinned until the run is
    // drained, which the member's buffer is copied from before the member renders the rest, and the entry's bitmap.
    GpuDeviceImagePtr cachedPart;
    gpu::GpuBuffer* cachedBuffer = nullptr;
    Bitmap cachedBitmap;
    float cachedCostNs = 0.f;

    bool released = false;
};

/**
 * @brief One plane of a member task of the region. A plane the task passes through, or every plane of an identity
 * task, is an identity member sharing the slot it aliases.
 **/
struct Member {
    int task = -1;
    ImageLayerDesc plane;
    NativeEffectBase* effect = nullptr;
    GpuQuery query;
    bool identity = false;
    int outSlot = -1;

    // For an identity member aliasing an image of a task outside the region: that task and the layer it is read in,
    // outSlot being -1. Its image goes to the store as the store holds it, and a member reading it reads that task.
    int externalTask = -1;
    ImageLayerDesc externalLayer;

    // The first nInputs are indexed by input number, -1 for an input the member does not read at its own time; the
    // others are read from input inputSlotInput[k] at inputSlotTime[k] in inputSlotLayer[k]: the layers
    // getGpuExtraInputLayers() names at the member's time, and the inputs at the other times its query lists; then
    // one per output the task requests under a context, in the request's order, inputSlotInput[k] being
    // kContextRequestInputNb, inputSlotTime[k] the member's time and the slot -1 for one the member does not read; then,
    // for the member whose render continuation ran, one per output it requested, in the request's order,
    // inputSlotInput[k] being kGpuContinuationInputNb.
    int nInputs = 0;
    std::vector<int> inputSlots;
    std::vector<int> inputSlotInput;
    std::vector<ImageLayerDesc> inputSlotLayer;
    std::vector<double> inputSlotTime;

    // Installed around every call asking effect about the task or recording it; null under no context.
    ParallelRenderArgsPtr contextArgs;

    // What the member renders when its output slot is grown from the device tier; null for the task's renderedRoI.
    RectI renderRect;

    // For a task gpuRendersFullScale(): the level-0 slot the effect renders fullRect of, which is then box-downscaled
    // into outSlot at the task's level. Only that downscale reads it.
    int fullSlot = -1;

    // The transforms the frame's request concatenated into the member's inputs, and, by input number, what
    // renderGpu() is handed of them.
    InputMatrixMapPtr transforms;
    std::vector<GpuInputChain> inputChains;
    RectI fullRect;

    // What the member's prepareGpu() returned for this run, handed to each of its renderGpu() calls.
    std::shared_ptr<const void> prepared;
};

/**
 * @brief A strip of a pipelined region from its uploads until its downloads land: the transfers and compute it waits
 * for before its buffers are reused, and the record context its command buffer and scratch buffers live in until then.
 **/
struct StripInFlight {
    std::size_t index = 0;
    std::unique_ptr<gpu::GpuRecordContext> recorder;
    gpu::TimelineValue computeDone;
    std::vector<gpu::TimelineValue> transfers;
    bool downloadsIssued = false;

    // By slot: the buffer the strip used for it, if any.
    std::vector<gpu::GpuBufferHandle> handles;

    // Buffers the strip's members released to one another.
    std::vector<gpu::GpuBufferHandle> spare;
};

class RegionRun {
public:
    RegionRun(const FrameRenderContextPtr& context,
              const FrameGraph& graph,
              int regionIndex,
              gpu::GpuRuntime& runtime,
              int forcedRows,
              bool allowPipeline,
              RenderScheduler::RegionReport* report)
        : _context(context)
        , _graph(graph)
        , _region(graph.regions[regionIndex])
        , _runtime(runtime)
        , _store(context->getStore())
        , _stats(context->getStats())
        , _report(report)
        , _forcedRows(forcedRows)
        , _allowPipeline(allowPipeline)
        , _failedNode()
        , _failure()
        , _failureKind(FailureKind::None)
    {
        if (report && (report->continuationMember >= 0)) {
            _continuationMember = report->continuationMember;
            for (const RenderScheduler::ContinuationInput& input : report->continuationInputs) {
                FrameGraph::Task task;
                task.key = input.key;
                task.renderedRoI = input.renderedRoI;
                task.components = input.components;
                _continuationTasks.push_back(std::move(task));
            }
        }
    }

    ~RegionRun()
    {
        drain();
        // Work a stop left running on the device may still write the queries or wait on the timeline.
        gpu::GpuDevice& device = _runtime.device();
        const VkDevice vk = device.device();
        if (_queries) {
            device.destroyWhenRetired([vk, pool = _queries]() { vkDestroyQueryPool(vk, pool, nullptr); });
        }
        if (_segmentQueries) {
            device.destroyWhenRetired([vk, pool = _segmentQueries]() { vkDestroyQueryPool(vk, pool, nullptr); });
        }
        if (_computeTimeline) {
            device.destroyWhenRetired([vk, semaphore = _computeTimeline]() { vkDestroySemaphore(vk, semaphore, nullptr); });
        }
    }

    RegionRun(const RegionRun&) = delete;
    RegionRun& operator=(const RegionRun&) = delete;

    EffectInstance::RenderRoIRetCode run(std::map<ImageLayerDesc, ImagePtr>* rootPlanes)
    {
        const EffectInstance::RenderRoIRetCode code = runPlanned(rootPlanes);
        const utilityProfile::Span publishTimed("gpu_region_publish");
        {
            const utilityProfile::Span reportTimed("gpu_region_report");
            reportIntervals();
            reportTimesByTask();
        }
        // An unfinished frame is shown once and asked for again, never cached as the output of its key.
        const AbortableRenderInfoPtr& abortInfo = _context->getAbortInfo();
        if ((code == EffectInstance::eRenderRoIRetCodeOk) && !(abortInfo && abortInfo->isRefining())) {
            {
                const utilityProfile::Span deviceTierTimed("gpu_region_device_tier");
                publishToDeviceTier();
            }
            const utilityProfile::Span hostTierTimed("gpu_region_host_tier");
            admitToHostTier();
        }
        if (_report) {
            _report->wholePeakDeviceBytes = _wholePeakBytes;
            _report->plannedPeakDeviceBytes = _plannedPeakBytes;
            _report->peakDeviceBytes = _peakDeviceBytes;
        }

        return code;
    }

private:
    EffectInstance::RenderRoIRetCode runPlanned(std::map<ImageLayerDesc, ImagePtr>* rootPlanes)
    {
        // Until its first submission, the host work of the region would otherwise leave the device idle long enough
        // for its first copies to run at the slower rate of a device that has idled.
        _busy = _runtime.holdBusy();
        const Clock::time_point planBegin = Clock::now();
        const std::uint64_t allocationsBefore = _runtime.pool().allocationCount();
        const std::uint64_t importsBefore = _runtime.transfer().hostImportCount();
        const std::uint64_t importBytesBefore = _runtime.transfer().hostImportBytes();
        const gpu::HostImportStats importStatsBefore = _runtime.transfer().hostImportStats();
        const gpu::StagedReasonCounts stagedBefore = _runtime.transfer().stagedReasons();
        std::vector<GpuStrip> strips;
        {
            const utilityProfile::Span planTimed("gpu_region_plan");
            if (!plan() || !resolveInputs() || !planStrips(&strips) || !allocateDownloadImages(strips)) {
                return failed();
            }
        }
        const Clock::time_point planEnd = Clock::now();
        {
            const utilityProfile::Span prepareTimed("gpu_region_prepare");
            const EffectInstance::RenderRoIRetCode prepared = prepareMembers();
            if (prepared != EffectInstance::eRenderRoIRetCodeOk) {
                return (prepared == EffectInstance::eRenderRoIRetCodeFailed) ? failed() : prepared;
            }
        }
        const Clock::time_point begin = Clock::now();
        if (_report) {
            _report->planMs = msBetween(planBegin, planEnd);
            _report->prepareMs = msBetween(planEnd, begin);
            _report->strips = (int)strips.size();
            _report->stripsInFlight = strips.empty() ? 0 : _inFlight;
            _report->overlapStrips = _overlapped;
            _report->graphicsQueue = _raster;
        }
        {
            const utilityProfile::Span importTimed("gpu_region_import");
            importSources();
        }
        if (strips.empty()) {
            bool timed;
            {
                const utilityProfile::Span queriesTimed("gpu_region_queries");
                timed = timeTransfersForProfile(1);
            }
            bool acquired = false;
            if (timed) {
                const utilityProfile::Span acquireTimed("gpu_region_acquire");
                acquired = acquireUploadBuffers();
            }
            if (!acquired) {
                return failed();
            }
            EffectInstance::RenderRoIRetCode recorded;
            {
                const utilityProfile::Span recordTimed("gpu_region_record");
                recorded = record();
            }
            if (recorded != EffectInstance::eRenderRoIRetCodeOk) {
                return (recorded == EffectInstance::eRenderRoIRetCodeFailed) ? failed() : recorded;
            }
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            bool submitted;
            {
                const utilityProfile::Span submitTimed("gpu_region_submit");
                submitted = submitChain();
            }
            if (!submitted) {
                return failed();
            }
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            bool chainFinished;
            {
                const utilityProfile::Span finishTimed("gpu_region_finish");
                chainFinished = finishChain();
            }
            if (!chainFinished) {
                return failed();
            }
        } else {
            const EffectInstance::RenderRoIRetCode recorded = (_inFlight > 1) ? pipelineStrips(strips) : recordStrips(strips);
            if (recorded != EffectInstance::eRenderRoIRetCodeOk) {
                return (recorded == EffectInstance::eRenderRoIRetCodeFailed) ? failed() : recorded;
            }
        }
        if (_report) {
            _report->wallMs = msBetween(begin, Clock::now());
            if (_inFlight <= 1) {
                _report->transferExposedMs = _report->uploadMs + _report->downloadMs;
            }
            _report->poolMisses = _runtime.pool().allocationCount() - allocationsBefore;
            _report->importCount = _runtime.transfer().hostImportCount() - importsBefore;
            _report->newImportBytes = _runtime.transfer().hostImportBytes() - importBytesBefore;
            const gpu::HostImportStats importStats = _runtime.transfer().hostImportStats();
            _report->importsAtUpload = importStats.atUpload - importStatsBefore.atUpload;
            _report->importsAtDownload = importStats.atDownload - importStatsBefore.atDownload;
            const gpu::StagedReasonCounts staged = _runtime.transfer().stagedReasons();
            _report->stagedDisabled = staged.disabled - stagedBefore.disabled;
            _report->stagedUnaligned = staged.unaligned - stagedBefore.unaligned;
            _report->stagedImportFailed = staged.importFailed - stagedBefore.importFailed;
            _report->stagedForgotten = staged.forgotten - stagedBefore.forgotten;
            _report->predictedTransferMs = GpuTransferModel::session().transferMs((double)_report->uploadBytes, (double)ownDownloadBytes());
        }
        if (isAborted()) {
            return EffectInstance::eRenderRoIRetCodeAborted;
        }
        if (!resultsAccepted()) {
            return failed();
        }
        bool stored;
        {
            const utilityProfile::Span storeTimed("gpu_region_store");
            stored = storeOutputs(rootPlanes);
        }
        if (!stored) {
            return failed();
        }
        noteSuccess();

        return EffectInstance::eRenderRoIRetCodeOk;
    } // runPlanned

    EffectInstance::RenderRoIRetCode prepareMembers()
    {
        for (Member& member : _members) {
            if (member.identity || !member.effect) {
                continue;
            }
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            GpuPrepareArgs args;
            args.query = member.query;
            args.outputRect = renderRectOf(member);
            args.aborted = stopWhenAborted();
            args.newComputeContext = [this]() {
                std::unique_ptr<gpu::GpuRecordContext> recorder;
                if (!_runtime.newRecordContext(recorder).ok()) {
                    recorder.reset();
                }

                return recorder;
            };
            std::shared_ptr<const void> prepared;
            StatusEnum status = eStatusFailed;
            try {
                const ContextFrameArgsScope contextScope(member.contextArgs ? member.effect->shared_from_this() : EffectInstancePtr(), member.contextArgs);
                status = member.effect->prepareGpu(args, &prepared);
            } catch (const std::exception& e) {
                fail(member.task, std::string("preparing threw: ") + e.what());
            } catch (...) {
                fail(member.task, "preparing threw");
            }
            if (status == eStatusOK) {
                member.prepared = std::move(prepared);
                continue;
            }
            if (_runtime.isLost()) {
                fail(member.task, "the device was lost while the node prepared its GPU work", FailureKind::DeviceError);
            } else if (isAborted()) {
                // A prepare that gives up on the abort reports a failure, which must not cost the frame a CPU fallback.
                _stoppedByAbort = true;
            } else if (status == eStatusOutOfMemory) {
                fail(member.task, "the node ran out of device memory preparing its GPU work", FailureKind::OutOfMemory);
            } else {
                fail(member.task, "the node failed to prepare its GPU work");
            }

            return EffectInstance::eRenderRoIRetCodeFailed;
        }

        return EffectInstance::eRenderRoIRetCodeOk;
    }

public:
    enum class FailureKind {
        None,

        // The region cannot run as planned on the GPU: a member has no GPU path for it, or refused to record.
        Refused,
        OutOfMemory,

        // A member's work over the region would not fit the device, but would over fewer rows.
        RegionTooLarge,

        // Not even the thinnest strip of the region fits the buffers a kernel may bind.
        TooLarge,
        DeviceError,

        // A member's result check was set once the device work was done; failure() is the reason it gave.
        Rejected
    };

    FailureKind failureKind() const
    {
        return _failureKind;
    }

    const NodePtr& failedNode() const
    {
        return _failedNode;
    }

    std::string failure() const
    {
        return _failure.empty() ? std::string("unknown error") : _failure;
    }

    /**
     * @brief The height of the strips the run was planned with; for a run planned whole, the height of the rows it
     * renders; 0 before it was planned.
     **/
    int stripRows() const
    {
        return _stripRows;
    }

    // How many strips the run was planned to hold in flight at once; 1 for a run planned whole or serial.
    int stripsInFlight() const
    {
        return _inFlight;
    }

private:
    bool fail(const NodePtr& node,
              const std::string& reason,
              FailureKind kind = FailureKind::Refused)
    {
        if (_failure.empty()) {
            _failedNode = node;
            _failure = reason;
            _failureKind = kind;
        }

        return false;
    }

    bool fail(int memberTask,
              const std::string& reason,
              FailureKind kind = FailureKind::Refused)
    {
        return fail((memberTask >= 0) ? taskAt(memberTask).key.node : NodePtr(), reason, kind);
    }

    // The graph's tasks, then the outputs the continuation member's requests named, which the region reads as it reads
    // the external inputs.
    const FrameGraph::Task& taskAt(int index) const
    {
        const int graphTasks = (int)_graph.tasks.size();

        return (index < graphTasks) ? _graph.tasks[index] : _continuationTasks[index - graphTasks];
    }

    bool failGpu(int memberTask,
                 const std::string& what,
                 const gpu::GpuStatus& status)
    {
        const FailureKind kind = (status.result == VK_ERROR_OUT_OF_DEVICE_MEMORY) ? FailureKind::OutOfMemory : FailureKind::DeviceError;

        return fail(memberTask, what + ": " + status.message, kind);
    }

    // Node code reports any failure to record the same way; the record context tells running out of memory apart.
    void failRecording(int memberTask,
                       const gpu::GpuRecordContext& recorder)
    {
        if (recorder.ranOutOfMemory()) {
            fail(memberTask, "the node ran out of device memory recording its GPU work", FailureKind::OutOfMemory);
        } else if (isAborted()) {
            // Node code that notices the abort while recording reports it as a failure, which must not cost the frame
            // a CPU fallback.
            _stoppedByAbort = true;
        } else if (recorder.regionTooLarge()) {
            fail(memberTask, "the node's GPU work over the region is too large for the device", FailureKind::RegionTooLarge);
        } else {
            fail(memberTask, "the node failed to record its GPU work");
        }
    }

    // Copies the status words of the member's checks to host memory in the command buffer that writes them, for
    // resultsAccepted() to read.
    bool recordResultChecks(int memberTask,
                            const std::vector<GpuResultCheck>& checks,
                            gpu::GpuRecordContext& recorder)
    {
        if (checks.empty()) {
            return true;
        }
        std::size_t words = 0;
        for (const GpuResultCheck& check : checks) {
            words += check.words;
        }
        const std::shared_ptr<gpu::GpuBuffer> readback = std::make_shared<gpu::GpuBuffer>();
        const gpu::GpuStatus created = gpu::GpuBuffer::createStaging(recorder.device(), (VkDeviceSize)words * sizeof(std::uint32_t), gpu::kGpuBufferDefaultUsage, *readback);
        if (!created) {
            return failGpu(memberTask, "cannot allocate the read-back of its result checks", created);
        }
        // Work a stop leaves running still writes it after the run is gone.
        recorder.hold(readback);
        std::size_t firstWord = 0;
        for (const GpuResultCheck& check : checks) {
            const VkDeviceSize bytes = (VkDeviceSize)check.words * sizeof(std::uint32_t);
            if (!recorder.copyBuffer(*check.status, 0, *readback, (VkDeviceSize)firstWord * sizeof(std::uint32_t), bytes)) {
                failRecording(memberTask, recorder);

                return false;
            }
            _resultChecks.push_back(PendingResultCheck { memberTask, readback, firstWord, check.words, check.reason, check.onReject });
            firstWord += check.words;
        }

        return true;
    }

    // Only once every submission of the run has been waited for. A member whose check rejects is told, once, before
    // the caller starts the CPU fallback; the first rejection is the run's failure.
    bool resultsAccepted()
    {
        bool accepted = true;
        std::vector<int> told;
        for (const PendingResultCheck& check : _resultChecks) {
            const gpu::GpuStatus visible = check.readback->invalidate((VkDeviceSize)check.firstWord * sizeof(std::uint32_t), (VkDeviceSize)check.words * sizeof(std::uint32_t));
            if (!visible) {
                return failGpu(check.task, "cannot read back its result checks", visible);
            }
            const std::uint32_t* words = static_cast<const std::uint32_t*>(check.readback->mapped()) + check.firstWord;
            if (std::none_of(words, words + check.words, [](std::uint32_t word) { return word != 0; })) {
                continue;
            }
            accepted = false;
            fail(check.task, check.reason.empty() ? std::string(kFallbackRejected) : check.reason, FailureKind::Rejected);
            if (check.onReject && (std::find(told.begin(), told.end(), check.task) == told.end())) {
                told.push_back(check.task);
                check.onReject();
            }
        }

        return accepted;
    }

    EffectInstance::RenderRoIRetCode failed()
    {
        drain();

        return _stoppedByAbort ? EffectInstance::eRenderRoIRetCodeAborted : EffectInstance::eRenderRoIRetCodeFailed;
    }

    bool isAborted() const
    {
        return isContextAborted(_context);
    }

    std::function<bool()> stopWhenAborted() const
    {
        return [this]() { return isAborted(); };
    }

    // A record context's submit stopped by stopWhenAborted() signals nothing, and the device keeps what any work it
    // left running uses; it fails only so that the region unwinds.
    bool noteStopped(const gpu::GpuStatus& status)
    {
        if (status.result != VK_INCOMPLETE) {
            return false;
        }
        _stoppedByAbort = true;

        return true;
    }

    GpuImageLayout layoutOf(const FrameGraph::Task& task,
                            const ImageLayerDesc& layer,
                            const RectI& bounds,
                            unsigned int mipmapLevel) const
    {
        GpuImageLayout layout;
        const EffectInstancePtr effect = task.key.node->getEffectInstance();
        const NodeCtxKey nodeKey(task.key.node, task.key.contextKey);
        const FrameViewRequest* request = _context->getRequest() ? _context->getRequest()->findFrameViewRequest(nodeKey, task.key.time, task.key.view) : 0;

        layout.layer = layer;
        layout.rod = request ? request->globalData.rod : RectD();
        layout.bounds = bounds;
        layout.mipmapLevel = mipmapLevel;
        const ParallelRenderArgsPtr frameArgs = _context->getArgs(nodeKey);
        const NodeMetadataConstPtr metadata = effect ? effect->getRenderMetadata(frameArgs, task.key.time, task.key.view) : NodeMetadataConstPtr();
        layout.par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        layout.fielding = metadata ? metadata->getOutputFielding() : eImageFieldingOrderNone;
        FrameRequestMap::const_iterator nodeRequest = _context->getRequest() ? _context->getRequest()->find(nodeKey) : FrameRequestMap::const_iterator();
        const U64 nodeHash = (_context->getRequest() && (nodeRequest != _context->getRequest()->end()) && nodeRequest->second) ? nodeRequest->second->nodeHash : 0;
        layout.key = ImageKey(task.key.node.get(),
                              nodeHash,
                              frameArgs ? frameArgs->isFrameVaryingOrAnimated : true,
                              task.key.time,
                              task.key.view,
                              frameArgs && frameArgs->draftMode,
                              (mipmapLevel == 0) && !(effect && effect->pullsInputsAtScaleOne()));

        return layout;
    }

    int externalSlot(int task,
                     const ImageLayerDesc& layer,
                     const RectI& needed)
    {
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if ((slot.externalTask == task) && sameLayer(slot.layout.layer, layer)) {
                slot.neededRoI.merge(needed);

                return (int)s;
            }
        }
        Slot slot;
        slot.layout.layer = layer;
        slot.externalTask = task;
        slot.neededRoI = needed;
        _slots.push_back(slot);

        return (int)_slots.size() - 1;
    }

    // The member of the task at position pos of the region that produces layer, -1 for none. When aliasing, a colour
    // layer stands for another colour layout, as renderRoI() hands an identity's input over in the layout it has.
    int memberOf(int pos,
                 const ImageLayerDesc& layer,
                 bool aliasing) const
    {
        for (int m : _taskMembers[pos]) {
            if (sameLayer(_members[m].plane, layer)) {
                return m;
            }
        }
        if (aliasing && layer.isColorLayer()) {
            for (int m : _taskMembers[pos]) {
                if (_members[m].plane.isColorLayer()) {
                    return m;
                }
            }
        }

        return -1;
    }

    // The slot holding task in layer; -1 when task is a member producing no such plane.
    int slotOfTask(int task,
                   const ImageLayerDesc& layer,
                   const RectI& needed,
                   bool aliasing)
    {
        const int pos = _position[task];
        if (pos < 0) {
            return externalSlot(task, layer, needed);
        }
        const int m = memberOf(pos, layer, aliasing);
        if (m < 0) {
            return -1;
        }
        const Member& member = _members[m];

        return (member.outSlot >= 0) ? member.outSlot : externalSlot(member.externalTask, member.externalLayer, needed);
    }

    // The slot a member reads task from in layer, -1 when the region holds no image of task in that layer.
    int readSlot(int task,
                 const ImageLayerDesc& layer,
                 const RectI& needed)
    {
        const int slot = slotOfTask(task, layer, needed, false);
        if ((slot < 0) || ((_position[task] >= 0) && !sameLayer(_slots[slot].layout.layer, layer))) {
            return -1;
        }

        return slot;
    }

    // Makes member an identity of task in layer: it shares the slot of the member producing that plane, or aliases
    // the image of a task outside the region.
    bool aliasTask(Member* member,
                   int task,
                   const ImageLayerDesc& layer) const
    {
        member->identity = true;
        const int pos = _position[task];
        if (pos < 0) {
            member->externalTask = task;
            member->externalLayer = layer;

            return true;
        }
        const int m = memberOf(pos, layer, true);
        if (m < 0) {
            return false;
        }
        member->outSlot = _members[m].outSlot;
        member->externalTask = _members[m].externalTask;
        member->externalLayer = _members[m].externalLayer;

        return true;
    }

    void addMember(int pos,
                   const Member& member)
    {
        _taskMembers[pos].push_back((int)_members.size());
        _members.push_back(member);
    }

    // The input slots of a member rendering its plane: one per input it reads, in getGpuInputLayer()'s layer, then one
    // per layer getGpuExtraInputLayers() adds. An input readsGpuInput() leaves out keeps no slot, since the layer it
    // would be read in may be one its task never renders.
    const RectI& renderRectOf(const Member& member) const
    {
        if (member.fullSlot >= 0) {
            return member.fullRect;
        }

        return member.renderRect.isNull() ? _graph.tasks[member.task].renderedRoI : member.renderRect;
    }

    /**
     * @brief For a member of a task the device tier holds part of: grows out to the union of the entry's bounds and the
     * task's renderedRoI, as Image::ensureBounds() would, and makes the member render only the task's
     * deviceMissingRoI, the rest being copied from the entry on the device. False when the entry cannot be read in
     * place or misses more than that rectangle, leaving out and the member as they were.
     **/
    bool growFromDeviceTier(Member* member,
                            Slot* out)
    {
#ifdef NATRON_HAVE_GPU
        const FrameGraph::Task& task = _graph.tasks[member->task];
        const CacheDeviceTierPtr tier = appPTR ? appPTR->getDeviceCacheTier() : CacheDeviceTierPtr();
        if ((_deviceGrowth == DeviceGrowth::None) || task.deviceMissingRoI.isNull() || !tier || (tier->runtime() != &_runtime)) {
            return false;
        }
        const CacheDeviceEntryPtr entry = tier->findServing(cacheKeyOf(*member, *out));
        if (!entry) {
            return false;
        }
        const GpuDeviceImagePtr image = entry->image();
        const GpuImageLayout& cached = image->layout();
        if ((image->runtime() != &_runtime) || (cached.nComps() != out->layout.nComps()) || !sameLayer(cached.layer, out->layout.layer)
            || (cached.mipmapLevel != out->layout.mipmapLevel) || cached.bounds.intersect(task.renderedRoI).isNull()) {
            return false;
        }
        // A member served from the cache fails the region without its cached part, so it grows whatever it costs.
        if ((_deviceGrowth == DeviceGrowth::WithinRoI) && !task.servedFromCache && !task.renderedRoI.contains(cached.bounds)) {
            return false;
        }
        // The tier's headers belong to no image and do not change once inserted, so this needs no image's lock.
        const Bitmap bitmap = entry->header()->bitmap;
        if (bitmap.getBounds() != cached.bounds) {
            return false;
        }
        std::list<RectI> missing;
        bitmap.minimalNonMarkedRects(task.renderedRoI, missing);
        for (const RectI& rect : missing) {
            if (!task.deviceMissingRoI.contains(rect)) {
                return false;
            }
        }
        gpu::GpuBuffer* buffer = image->pin();
        if (!buffer) {
            return false;
        }
        RectI bounds = cached.bounds;
        bounds.merge(task.renderedRoI);
        out->layout.bounds = bounds;
        out->cachedPart = image;
        out->cachedBuffer = buffer;
        out->cachedBitmap = bitmap;
        out->cachedCostNs = entry->header()->recomputeCostNs.load();
        member->renderRect = task.deviceMissingRoI;

        return true;
#else
        (void)member;
        (void)out;

        return false;
#endif
    } // growFromDeviceTier

    /**
     * @brief Gives member, of a task gpuRendersFullScale(), the level-0 slot it renders into: the pixels of the level-0
     * image that the box downscale to out, its output slot's layout, reads.
     **/
    bool planFullScale(Member* member,
                       const GpuImageLayout& out)
    {
        const FrameGraph::Task& task = _graph.tasks[member->task];
        RectI full = task.renderedRoI.upscalePowerOfTwo(task.key.mipmapLevel);
        if (!out.rod.isNull()) {
            full = full.intersect(out.rod.toPixelEnclosing(0, out.par));
        }
        if (full.isNull()) {
            return fail(member->task, "the task renders an empty window at full scale");
        }
        Slot fullSlot;
        fullSlot.layout = layoutOf(task, member->plane, full, 0);
        _slots.push_back(fullSlot);
        member->fullSlot = (int)_slots.size() - 1;
        member->fullRect = full;

        return true;
    }

    // Records the box downscale of the member's level-0 render into rect of its output slot, after a barrier.
    bool recordFullScaleDownscale(const Member& member,
                                  gpu::GpuRecordContext& recorder,
                                  const RectI& rect)
    {
        const Slot& full = _slots[member.fullSlot];
        const Slot& out = _slots[member.outSlot];
        recorder.computeBarrier();
        const gpu::GpuStatus status = gpu::recordMipDownscale(recorder, downscaleViewOf(full.view), downscaleViewOf(out.view), { rect.x1, rect.y1, rect.x2, rect.y2 },
                                                              out.layout.mipmapLevel - full.layout.mipmapLevel);
        if (!status) {
            return failGpu(member.task, "cannot downscale the full-scale render", status);
        }

        return true;
    }

    // The copies bringing the cached part of a grown slot into its buffer, row by row unless both share their width.
    static std::vector<VkBufferCopy> cachedPartCopies(const Slot& slot)
    {
        std::vector<VkBufferCopy> copies;
        const RectI& from = slot.cachedPart->layout().bounds;
        const RectI& to = slot.layout.bounds;
        const VkDeviceSize pixelBytes = (VkDeviceSize)slot.layout.nComps() * sizeof(float);
        const VkDeviceSize rowBytes = (VkDeviceSize)from.width() * pixelBytes;
        const auto offsetIn = [pixelBytes](const RectI& bounds, int x, int y) {
            return ((VkDeviceSize)(y - bounds.y1) * (VkDeviceSize)bounds.width() + (VkDeviceSize)(x - bounds.x1)) * pixelBytes;
        };
        if ((from.x1 == to.x1) && (from.x2 == to.x2)) {
            VkBufferCopy copy {};
            copy.srcOffset = 0;
            copy.dstOffset = offsetIn(to, from.x1, from.y1);
            copy.size = rowBytes * (VkDeviceSize)from.height();
            if (copy.size > 0) {
                copies.push_back(copy);
            }

            return copies;
        }
        for (int y = from.y1; y < from.y2; ++y) {
            VkBufferCopy copy {};
            copy.srcOffset = offsetIn(from, from.x1, y);
            copy.dstOffset = offsetIn(to, from.x1, y);
            copy.size = rowBytes;
            if (copy.size > 0) {
                copies.push_back(copy);
            }
        }

        return copies;
    }

    // inputNb's entry of transforms, null when the input is fetched directly.
    static const InputMatrix* concatenationOf(const InputMatrixMapPtr& transforms,
                                              int inputNb)
    {
        if (!transforms) {
            return nullptr;
        }
        const InputMatrixMap::const_iterator found = transforms->find(inputNb);

        return ((found != transforms->end()) && found->second.newInputEffect) ? &found->second : nullptr;
    }

    // What effect reads of input inputNb over rect, in the pixels of the image its edge holds: for an input fetched
    // through concatenated nodes, the effect's region pulled back through them as transformInputRois() pulls it
    // back for the CPU, since the edge holds the image upstream of them.
    static RectI inputRoIOf(NativeEffectBase* effect,
                            const GpuQuery& q,
                            const InputMatrixMapPtr& transforms,
                            int inputNb,
                            const RectI& rect)
    {
        const RectI direct = effect->getGpuInputRoI(inputNb, q.time, q.view, rect, q.mappedScale);
        const InputMatrix* concatenation = concatenationOf(transforms, inputNb);
        const EffectInstancePtr input = effect->getInput(inputNb);
        if (!concatenation || direct.isNull() || !input) {
            return direct;
        }
        const EffectInstancePtr source = concatenation->newInputEffect->getInput(concatenation->newInputNbToFetchFrom);
        if (!source) {
            return RectI();
        }
        const NodeMetadataConstPtr metadata = effect->getRenderMetadata(q.time, q.view);
        const double inputPar = metadata ? metadata->getPixelAspectRatio(inputNb) : 1.;
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        const InputMatrixMapPtr single = std::make_shared<InputMatrixMap>();
        single->insert(std::make_pair(inputNb, *concatenation));
        RoIMap rois;
        rois[input] = direct.toCanonical_noClipping(q.mappedScale.toMipmapLevel(), inputPar);
        std::map<int, EffectInstancePtr> reroutes;
        EffectInstance::transformInputRois(effect, single, q.time, q.view, par, q.mappedScale, &rois, &reroutes);
        const RoIMap::const_iterator found = rois.find(source);
        if ((found == rois.end()) || found->second.isNull()) {
            return RectI();
        }
        const NodeMetadataConstPtr sourceMetadata = source->getRenderMetadata(q.time, q.view);

        return found->second.toPixelEnclosing(q.mappedScale, sourceMetadata ? sourceMetadata->getPixelAspectRatio(-1) : 1.);
    }

    // Fills member's inputChains from its transforms: a map chain prepared over renderRect and packed for
    // warpchain.slang. False, failing the region so that the CPU renders and reports it, for a chain that cannot
    // be prepared, has a node with no GPU form or does not fit a scratch buffer.
    bool planInputChains(Member* member)
    {
        member->inputChains.clear();
        if (!member->transforms) {
            return true;
        }
        NativeEffectBase* effect = member->effect;
        const GpuQuery& q = member->query;
        const NodeMetadataConstPtr metadata = effect->getRenderMetadata(q.time, q.view);
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        const RectD window = renderRectOf(*member).toCanonical_noClipping(q.mappedScale.toMipmapLevel(), par);
        for (InputMatrixMap::const_iterator it = member->transforms->begin(); it != member->transforms->end(); ++it) {
            const InputMatrix* concatenation = concatenationOf(member->transforms, it->first);
            if (!concatenation || (it->first < 0)) {
                continue;
            }
            if ((int)member->inputChains.size() <= it->first) {
                member->inputChains.resize(it->first + 1);
            }
            GpuInputChain& chain = member->inputChains[it->first];
            chain.source = concatenation->newInputEffect->getInput(concatenation->newInputNbToFetchFrom);
            const InputMatrixMapPtr transforms = member->transforms;
            const int inputNb = it->first;
            chain.sourceRoI = [effect, q, transforms, inputNb](const RectI& rect) {
                return inputRoIOf(effect, q, transforms, inputNb, rect);
            };
            if (!concatenation->warpChain) {
                chain.cat = concatenation->cat;
                if (!chain.cat) {
                    return fail(member->task, "an input concatenates transforms the GPU path does not have");
                }
                continue;
            }
            if (!(concatenation->warpChain->getScale() == q.mappedScale)) {
                return fail(member->task, "a warp concatenated into the node is at another scale than the GPU renders");
            }
            const InverseWarpChainConstPtr prepared = effect->getPreparedWarpChain(concatenation->warpChain, it->first, q.time, q.view, q.mappedScale, window);
            if (!prepared || prepared->hasError()) {
                return fail(member->task, prepared ? prepared->getError() : std::string("a warp concatenated into the node could not be prepared"));
            }
            std::shared_ptr<std::vector<uint32_t>> words = std::make_shared<std::vector<uint32_t>>();
            if (!prepared->packGpu(words.get())) {
                return fail(member->task, "a warp concatenated into the node has no GPU form");
            }
            if ((uint64_t)words->size() * sizeof(uint32_t) > q.maxScratchBytes) {
                return fail(member->task, "a warp concatenated into the node does not fit a GPU scratch buffer");
            }
            chain.warpChain = prepared;
            chain.gpuWords = words;
            if (chain.source) {
                // Pulling the node's region back again would prepare the chain over a window rounded
                // otherwise, building its maps a second time, and read another region than the
                // chain the GPU samples through.
                const RectI preparedRect = renderRectOf(*member);
                const NodeMetadataConstPtr sourceMetadata = chain.source->getRenderMetadata(q.time, q.view);
                const double sourcePar = sourceMetadata ? sourceMetadata->getPixelAspectRatio(-1) : 1.;
                chain.sourceRoI = [effect, q, transforms, inputNb, prepared, preparedRect, sourcePar](const RectI& rect) {
                    if (rect == preparedRect) {
                        return prepared->getSourcePixels(sourcePar);
                    }

                    return inputRoIOf(effect, q, transforms, inputNb, rect);
                };
            }
        }

        return true;
    }

    // inputRoIOf() through the chain planInputChains() prepared for inputNb, when it did.
    static RectI chainInputRoIOf(const std::vector<GpuInputChain>& chains,
                                 NativeEffectBase* effect,
                                 const GpuQuery& q,
                                 const InputMatrixMapPtr& transforms,
                                 int inputNb,
                                 const RectI& rect)
    {
        if ((inputNb >= 0) && (inputNb < (int)chains.size()) && chains[inputNb].sourceRoI) {
            return chains[inputNb].sourceRoI(rect);
        }

        return inputRoIOf(effect, q, transforms, inputNb, rect);
    }

    bool planInputs(const std::vector<std::pair<int, int>>& edges,
                    Member* member)
    {
        const FrameGraph::Task& task = _graph.tasks[member->task];
        NativeEffectBase* effect = member->effect;
        const RectI& renderRect = renderRectOf(*member);

        member->nInputs = std::max(0, effect->getNInputs());
        member->inputSlots.assign(member->nInputs, -1);
        member->inputSlotInput.resize(member->nInputs);
        member->inputSlotLayer.assign(member->nInputs, ImageLayerDesc());
        member->inputSlotTime.assign(member->nInputs, task.key.time);
        std::vector<int> inputTasks(member->nInputs, -1);
        std::vector<bool> unread(member->nInputs, false);
        std::vector<bool> readAtOtherTimes(member->nInputs, false);
        for (int inputNb = 0; inputNb < member->nInputs; ++inputNb) {
            member->inputSlotInput[inputNb] = inputNb;
            unread[inputNb] = !effect->readsGpuInput(inputNb, member->plane, task.key.time, task.key.view);
        }
        // An input at another time than the task's is the task of that time, read in the same layer; makeGpuTaskPlanes()
        // has checked the request pass planned every time the query lists.
        std::vector<std::pair<int, double>> timed;
        for (const GpuInputTimes& input : member->query.inputTimes) {
            for (double time : input.times) {
                if (time != task.key.time) {
                    timed.push_back(std::make_pair(input.inputNb, time));
                }
            }
        }
        if ((int)timed.size() > kGpuMaxInputTimes) {
            return fail(member->task, "the node reads its inputs at more times than a region keeps resident");
        }
        for (std::size_t e = 0; e < edges.size(); ++e) {
            const int inputNb = edges[e].first;
            if ((inputNb < 0) || (inputNb >= member->nInputs) || unread[inputNb]) {
                continue;
            }
            const double edgeTime = _graph.tasks[edges[e].second].key.time;
            if (edgeTime != task.key.time) {
                const std::vector<std::pair<int, double>>::iterator wanted = std::find(timed.begin(), timed.end(), std::make_pair(inputNb, edgeTime));
                if (wanted == timed.end()) {
                    continue;
                }
                timed.erase(wanted);
                ImageLayerDesc layer;
                if (!effect->getGpuInputLayer(inputNb, member->plane, task.key.time, task.key.view, &layer)) {
                    return fail(member->task, "the node cannot read an input on the GPU");
                }
                if (_graph.tasks[edges[e].second].renderedRoI.isNull()) {
                    return fail(member->task, "an input renders an empty window");
                }
                const RectI needed = effect->getGpuInputRoI(inputNb, member->query.time, member->query.view, renderRect, member->query.mappedScale);
                const int slot = readSlot(edges[e].second, layer, needed);
                if (slot < 0) {
                    return fail(member->task, "an input produced in the region is not in the layer the node reads");
                }
                member->inputSlots.push_back(slot);
                member->inputSlotInput.push_back(inputNb);
                member->inputSlotLayer.push_back(layer);
                member->inputSlotTime.push_back(edgeTime);
                readAtOtherTimes[inputNb] = true;
                continue;
            }
            ImageLayerDesc layer;
            if (!effect->getGpuInputLayer(inputNb, member->plane, task.key.time, task.key.view, &layer)) {
                return fail(member->task, "the node cannot read an input on the GPU");
            }
            if (_graph.tasks[edges[e].second].renderedRoI.isNull()) {
                return fail(member->task, "an input renders an empty window");
            }
            const RectI needed = chainInputRoIOf(member->inputChains, effect, member->query, member->transforms, inputNb, renderRect);
            const int slot = readSlot(edges[e].second, layer, needed);
            if (slot < 0) {
                return fail(member->task, "an input produced in the region is not in the layer the node reads");
            }
            member->inputSlots[inputNb] = slot;
            member->inputSlotLayer[inputNb] = layer;
            inputTasks[inputNb] = edges[e].second;
        }

        if (!timed.empty()) {
            return fail(member->task, "an input time the node reads has no task to read");
        }
        for (int inputNb = 0; inputNb < member->nInputs; ++inputNb) {
            // The pruning let go of the inputs that only the cached part of a partial device hit reads.
            const bool readByRenderRect = !task.servedFromCache || member->renderRect.isNull();
            if ((member->inputSlots[inputNb] < 0) && !readAtOtherTimes[inputNb] && !unread[inputNb] && readByRenderRect && effect->getInput(inputNb) && !effect->isInputMask(inputNb)) {
                return fail(member->task, "a connected input has no task to read");
            }
        }

        for (int inputNb = 0; inputNb < member->nInputs; ++inputNb) {
            if (inputTasks[inputNb] < 0) {
                continue;
            }
            std::vector<ImageLayerDesc> layers;
            if (!effect->getGpuExtraInputLayers(inputNb, member->plane, task.key.time, task.key.view, &layers)) {
                return fail(member->task, "the node cannot read an input on the GPU");
            }
            const RectI needed = chainInputRoIOf(member->inputChains, effect, member->query, member->transforms, inputNb, renderRect);
            for (const ImageLayerDesc& layer : layers) {
                const int slot = readSlot(inputTasks[inputNb], layer, needed);
                if (slot < 0) {
                    return fail(member->task, "an input produced in the region does not carry a layer the node reads");
                }
                member->inputSlots.push_back(slot);
                member->inputSlotInput.push_back(inputNb);
                member->inputSlotLayer.push_back(layer);
                member->inputSlotTime.push_back(task.key.time);
            }
        }

        for (std::size_t e = 0; e < edges.size(); ++e) {
            const int inputNb = edges[e].first;
            if (inputNb != FrameViewRequest::TaskEdge::kContextRequestInputNb) {
                continue;
            }
            int slot = -1;
            ImageLayerDesc layer;
            if (effect->readsGpuInput(inputNb, member->plane, task.key.time, task.key.view)) {
                if (!effect->getGpuInputLayer(inputNb, member->plane, task.key.time, task.key.view, &layer)) {
                    return fail(member->task, "the node cannot read an output it requests under a context on the GPU");
                }
                if (_graph.tasks[edges[e].second].renderedRoI.isNull()) {
                    return fail(member->task, "an output requested under a context renders an empty window");
                }
                const RectI needed = effect->getGpuInputRoI(inputNb, member->query.time, member->query.view, renderRect, member->query.mappedScale);
                slot = readSlot(edges[e].second, layer, needed);
                if (slot < 0) {
                    return fail(member->task, "an output requested under a context is not in the layer the node reads");
                }
            }
            member->inputSlots.push_back(slot);
            member->inputSlotInput.push_back(inputNb);
            member->inputSlotLayer.push_back(layer);
            member->inputSlotTime.push_back(task.key.time);
        }

        if ((_continuationMember >= 0) && (_position[member->task] == _continuationMember)) {
            const int graphTasks = (int)_graph.tasks.size();
            for (std::size_t c = 0; c < _continuationTasks.size(); ++c) {
                const FrameGraph::Task& input = _continuationTasks[c];
                if (input.components.empty() || input.renderedRoI.isNull()) {
                    return fail(member->task, "an output its render continuation requested renders an empty window");
                }
                ImageLayerDesc layer;
                if (!effect->getGpuInputLayer(kGpuContinuationInputNb, member->plane, task.key.time, task.key.view, &layer)) {
                    return fail(member->task, "the node cannot read an output its render continuation requested on the GPU");
                }
                const bool requested = std::any_of(input.components.begin(), input.components.end(), [&layer](const ImageLayerDesc& comp) {
                    return sameLayer(comp, layer);
                });
                if (!requested) {
                    return fail(member->task, "an output its render continuation requested is not in the layer the node reads");
                }
                // Requests for disjoint regions of one output share its root, so they read one upload of it.
                std::size_t first = 0;
                while (!(_continuationTasks[first].key == input.key)) {
                    ++first;
                }
                member->inputSlots.push_back(externalSlot(graphTasks + (int)first, layer, input.renderedRoI));
                member->inputSlotInput.push_back(kGpuContinuationInputNb);
                member->inputSlotLayer.push_back(layer);
                member->inputSlotTime.push_back(input.key.time);
            }
        }

        return true;
    } // planInputs

    bool plan()
    {
        const int nTasks = (int)_graph.tasks.size();
        const std::shared_ptr<FrameRequestMap>& request = _context->getRequest();

        _position.assign(nTasks, -1);
        for (std::size_t i = 0; i < _region.members.size(); ++i) {
            _position[_region.members[i]] = (int)i;
        }
        _taskMembers.assign(_region.members.size(), std::vector<int>());
        _taskEffects.assign(_region.members.size(), EffectInstancePtr());
        if (_region.members.empty() || !request) {
            return fail(NodePtr(), "the region has no member or no request");
        }
        _raster = gForceRaster.load();
        int rasterTask = _raster ? _region.members.front() : -1;

        for (std::size_t i = 0; i < _region.members.size(); ++i) {
            const int taskIndex = _region.members[i];
            const FrameGraph::Task& task = _graph.tasks[taskIndex];
            if (!task.key.node || task.components.empty()) {
                return fail(taskIndex, "the task renders no plane");
            }
            // A node deleted meanwhile drops its effect; every use below, and the members' raw effect pointers,
            // rely on this reference outliving the run.
            _taskEffects[i] = task.key.node->getEffectInstance();
            if (!_taskEffects[i]) {
                return fail(taskIndex, "the node is being deleted");
            }

            // Task::dependencies follows the request's edges, skipping those whose node is gone.
            std::vector<std::pair<int, int>> edges;
            const FrameViewRequest* fvRequest = request->findFrameViewRequest(NodeCtxKey(task.key.node, task.key.contextKey), task.key.time, task.key.view);
            if (fvRequest) {
                std::size_t d = 0;
                for (std::vector<FrameViewRequest::TaskEdge>::const_iterator it = fvRequest->dependencies.begin(); it != fvRequest->dependencies.end(); ++it) {
                    if (!it->node.lock()) {
                        continue;
                    }
                    if (d < task.dependencies.size()) {
                        edges.push_back(std::make_pair(it->inputNb, task.dependencies[d]));
                    }
                    ++d;
                }
            }

            if (task.isIdentity) {
                std::vector<int> deps = task.dependencies;
                std::sort(deps.begin(), deps.end());
                deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
                if (deps.size() != 1) {
                    return fail(taskIndex, "an identity task without a single input");
                }
                // A plane its input in the region does not produce is one renderRoI() would leave out of both.
                for (const ImageLayerDesc& plane : task.components) {
                    Member member;
                    member.task = taskIndex;
                    member.plane = plane;
                    if (aliasTask(&member, deps.front(), plane)) {
                        addMember((int)i, member);
                    }
                }
                if (_taskMembers[i].empty()) {
                    return fail(taskIndex, "an identity task whose input produces none of its planes in the region");
                }
                continue;
            }

            const EffectInstancePtr& owner = _taskEffects[i];
            NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(owner.get());
            if (!effect) {
                return fail(taskIndex, "the node has no GPU path");
            }
            const ParallelRenderArgsPtr contextArgs = gpuTaskContextArgs(task, *_context);
            const ContextFrameArgsScope contextScope(owner, contextArgs);
            std::vector<GpuTaskPlane> planes;
            std::string refusal;
            if (!makeGpuTaskPlanes(task, *_context, &planes, &refusal)) {
                return fail(taskIndex, refusal.empty() ? std::string("the node cannot render these settings on the GPU") : refusal);
            }
            const bool fullScale = gpuRendersFullScale(task, *effect);
            if (task.renderedRoI.isNull()) {
                return fail(taskIndex, "the task renders an empty window");
            }

            for (const GpuTaskPlane& plane : planes) {
                Member member;
                member.task = taskIndex;
                member.plane = plane.plane;
                member.effect = effect;
                if (plane.passThrough) {
                    int input = -1;
                    for (const std::pair<int, int>& edge : edges) {
                        const FrameGraph::Task& dependency = _graph.tasks[edge.second];
                        if ((edge.first == plane.passThroughInput) && (dependency.key.time == plane.passThroughTime) && (dependency.key.view == plane.passThroughView)) {
                            input = edge.second;
                            break;
                        }
                    }
                    if ((input < 0) || !aliasTask(&member, input, plane.passThroughLayer)) {
                        return fail(taskIndex, "a plane the node passes through is not in the region");
                    }
                    addMember((int)i, member);
                    continue;
                }

                member.query = plane.query;
                member.contextArgs = contextArgs;
                if (!_raster && effect->gpuRecordsDraws(member.query)) {
                    _raster = true;
                    rasterTask = taskIndex;
                }
                Slot out;
                out.layout = layoutOf(task, plane.plane, task.renderedRoI, task.key.mipmapLevel);
                if (fullScale) {
                    // Only the part of a partial hit at the task's level is cached, and no downscale renders less.
                    if (task.servedFromCache) {
                        return fail(taskIndex, "the plan let go of inputs of a node rendering at full scale");
                    }
                    if (!planFullScale(&member, out.layout)) {
                        return false;
                    }
                } else if (!growFromDeviceTier(&member, &out) && task.servedFromCache) {
                    return fail(taskIndex, (_deviceGrowth != DeviceGrowth::None) ? "the device tier no longer holds the part of the output whose inputs the plan let go" : "a strip records an output grown from the device tier whole only, and the plan let go of inputs the rest of it reads");
                }
                member.transforms = fvRequest ? fvRequest->globalData.transforms : InputMatrixMapPtr();
                if (!planInputChains(&member) || !planInputs(edges, &member)) {
                    if (out.cachedPart) {
                        out.cachedPart->unpin();
                    }

                    return false;
                }
                for (int slot : member.inputSlots) {
                    if (fullScale && (slot >= 0) && (_slots[slot].layout.mipmapLevel != 0)) {
                        return fail(taskIndex, "the node renders at full scale from an input not at full scale");
                    }
                }
                out.producer = (int)_members.size();
                if (fullScale) {
                    _slots[member.fullSlot].producer = out.producer;
                    _slots[member.fullSlot].lastRead = out.producer;
                }
                _slots.push_back(out);
                member.outSlot = (int)_slots.size() - 1;
                addMember((int)i, member);
            }
        }

        if (_raster && !_runtime.device().info().rasterFloatBlend) {
            return fail(rasterTask, "the node records draws, which the device cannot blend");
        }

        // Reads are marked once every slot exists, as an identity member reads through to the slot it shares.
        for (std::size_t i = 0; i < _members.size(); ++i) {
            for (int slot : _members[i].inputSlots) {
                if (slot >= 0) {
                    _slots[slot].lastRead = std::max(_slots[slot].lastRead, (int)i);
                }
            }
        }

        const bool wantsRootOnDevice = _context->wantsRootOnDevice();
        for (const FrameGraph::Region::Output& output : _region.outputs) {
            const FrameGraph::Task& task = _graph.tasks[output.task];
            bool slotted = false;
            bool ownsAllSlots = true;
            for (int m : _taskMembers[_position[output.task]]) {
                if (_members[m].outSlot >= 0) {
                    slotted = true;
                    ownsAllSlots = ownsAllSlots && (_slots[_members[m].outSlot].producer >= 0);
                }
            }
            // An identity root sharing an input's slot has no buffer of the region's own to hand over.
            const bool deviceRoot = output.isRoot && wantsRootOnDevice && slotted && ownsAllSlots;
            if (deviceRoot) {
                for (int m : _taskMembers[_position[output.task]]) {
                    if (_members[m].outSlot >= 0) {
                        _slots[_members[m].outSlot].deviceRoot = true;
                    }
                }
            }
            bool cpuConsumer = output.isRoot && !deviceRoot;
            for (int consumer : task.consumerTasks) {
                if (_graph.tasks[consumer].regionId < 0) {
                    cpuConsumer = true;
                }
            }
            for (int m : _taskMembers[_position[output.task]]) {
                if (_members[m].outSlot < 0) {
                    continue;
                }
                Slot& slot = _slots[_members[m].outSlot];
                if (cpuConsumer) {
                    slot.download = true;
                } else if (output.externalConsumers > 0) {
                    ++slot.deviceOutputs;
                }
                if (output.isRoot || (output.externalConsumers > 0)) {
                    slot.keep = true;
                }
            }
        }
        for (Slot& slot : _slots) {
            // A device image evicted under one key would leave the others sharing it without pixels.
            if (slot.deviceOutputs > 1) {
                slot.download = true;
            }
        }
        // A task's planes go to the store as one entry, which holds RAM images or device images but not both: one plane
        // in RAM, downloaded or aliased from outside the region, sends the others there too.
        for (bool changed = true; changed;) {
            changed = false;
            for (const FrameGraph::Region::Output& output : _region.outputs) {
                if (!output.isRoot && (output.externalConsumers <= 0)) {
                    continue;
                }
                const std::vector<int>& members = _taskMembers[_position[output.task]];
                bool inRam = false;
                for (int m : members) {
                    inRam = inRam || (_members[m].outSlot < 0) || _slots[_members[m].outSlot].download;
                }
                for (int m : members) {
                    if (inRam && (_members[m].outSlot >= 0) && !_slots[_members[m].outSlot].download) {
                        _slots[_members[m].outSlot].download = true;
                        changed = true;
                    }
                }
            }
        }
        for (Slot& slot : _slots) {
            if (slot.download) {
                slot.downloadAt = std::max(0, std::max(slot.producer, slot.lastRead));
            }
        }
        if (_report) {
            _report->renderedRects.assign(_region.members.size(), RectI());
            for (const Member& member : _members) {
                if (!member.identity) {
                    _report->renderedRects[_position[member.task]].merge((member.fullSlot >= 0) ? _graph.tasks[member.task].renderedRoI : renderRectOf(member));
                }
            }
        }

        return true;
    } // plan

    // A reused buffer may still be owned by the transfer family after a download, or by the compute family after a
    // dispatch. Every use writes the range it later reads before reading it, so the next queue takes the buffer over
    // without an ownership transfer, which Vulkan allows at the cost of leaving its contents undefined.
    bool acquireBuffer(VkDeviceSize size,
                       int memberTask,
                       gpu::GpuBufferHandle* out)
    {
        const Clock::time_point begin = Clock::now();
        const bool acquired = acquireBufferUntimed(size, memberTask, out);
        if (_report) {
            _report->acquireMs += msBetween(begin, Clock::now());
        }

        return acquired;
    }

    bool acquireBufferUntimed(VkDeviceSize size,
                              int memberTask,
                              gpu::GpuBufferHandle* out)
    {
        std::size_t best = _spare.size();
        for (std::size_t i = 0; i < _spare.size(); ++i) {
            if ((_spare[i].size() >= size) && ((best == _spare.size()) || (_spare[i].size() < _spare[best].size()))) {
                best = i;
            }
        }
        if (best < _spare.size()) {
            *out = _spare[best];
            _spare.erase(_spare.begin() + (std::ptrdiff_t)best);

            return true;
        }
        best = _recycled.size();
        for (std::size_t i = 0; i < _recycled.size(); ++i) {
            if ((_recycled[i].size() >= size) && ((best == _recycled.size()) || (_recycled[i].size() < _recycled[best].size()))) {
                best = i;
            }
        }
        if (best < _recycled.size()) {
            *out = _recycled[best];
            _recycled.erase(_recycled.begin() + (std::ptrdiff_t)best);

            return true;
        }
        const gpu::GpuStatus status = _runtime.acquire(size, *out);
        if (!status) {
            return failGpu(memberTask, "cannot allocate device memory", status);
        }
        notePeak();

        return true;
    }

    void notePeak()
    {
        std::size_t bytes = 0;
        for (const Slot& slot : _slots) {
            if (slot.handle) {
                bytes += (std::size_t)slot.handle.size();
            }
        }
        for (const gpu::GpuBufferHandle& spare : _spare) {
            bytes += (std::size_t)spare.size();
        }
        for (const gpu::GpuBufferHandle& recycled : _recycled) {
            bytes += (std::size_t)recycled.size();
        }
        for (const StripInFlight& flight : _inFlightStrips) {
            for (const gpu::GpuBufferHandle& handle : flight.handles) {
                bytes += handle ? (std::size_t)handle.size() : 0;
            }
            for (const gpu::GpuBufferHandle& handle : flight.spare) {
                bytes += (std::size_t)handle.size();
            }
        }
        _peakDeviceBytes = std::max(_peakDeviceBytes, bytes);
    }

    bool resolveInputs()
    {
        for (Slot& slot : _slots) {
            if (slot.externalTask < 0) {
                continue;
            }
            const FrameGraph::Task& input = taskAt(slot.externalTask);
            RectI pixelRoI = slot.neededRoI.intersect(input.renderedRoI);
            if (pixelRoI.isNull()) {
                pixelRoI = input.renderedRoI;
            }
            std::list<ImageLayerDesc> needed(1, slot.layout.layer);

            std::list<DeviceImagePtr> deviceImages;
            if (_store.findDevice(input.key, needed, pixelRoI, &deviceImages)) {
                GpuDeviceImagePtr image = std::dynamic_pointer_cast<GpuDeviceImage>(deviceImages.front());
                gpu::GpuBuffer* buffer = (image && (image->runtime() == &_runtime) && (image->nComps() == slot.layout.nComps())) ? image->pin() : nullptr;
                if (buffer) {
                    slot.pinned = image;
                    slot.layout = image->layout();
                    slot.view = viewOf(buffer, slot.layout);
                    continue;
                }
            }

            std::list<ImagePtr> images;
            bool found = _store.find(input.key, needed, pixelRoI, &images);
            // The conversion below copies channels by position, which is only right between two layouts
            // of the colour plane: only another colour layout stands for a colour layer, and any other
            // layer is read as stored or not at all.
            if (!found && slot.layout.layer.isColorLayer()) {
                for (const ImageLayerDesc& layer : input.components) {
                    if (layer.isColorLayer()) {
                        found = _store.find(input.key, std::list<ImageLayerDesc>(1, layer), pixelRoI, &images);
                        break;
                    }
                }
            }
            if (!found || images.empty() || !images.front()) {
                return fail(input.key.node, "its output is not in the frame store");
            }
            ImagePtr image = images.front();
            std::shared_ptr<Image::ReadAccess> access = std::make_shared<Image::ReadAccess>(image.get());
            const RectI bounds = image->getBounds();
            if ((image->getBitDepth() != eImageBitDepthFloat) || ((int)image->getComponentsCount() != slot.layout.nComps()) || (image->getStorageMode() == eStorageModeGLTex)) {
                ImagePtr converted;
                try {
                    converted = std::make_shared<Image>(slot.layout.layer, image->getRoD(), bounds, image->getMipmapLevel(), image->getPixelAspectRatio(),
                                                        eImageBitDepthFloat, image->getFieldingOrder(), false, eStorageModeRAM);
                } catch (const std::bad_alloc&) {
                    return fail(input.key.node, "cannot allocate the converted input");
                }
                image->convertToFormat(bounds, 3, false, converted.get());
                image = converted;
                access = std::make_shared<Image::ReadAccess>(image.get());
            }
            slot.layout.rod = image->getRoD();
            slot.layout.bounds = bounds;
            slot.layout.mipmapLevel = image->getMipmapLevel();
            slot.layout.par = image->getPixelAspectRatio();
            slot.layout.fielding = image->getFieldingOrder();
            slot.layout.key = image->getKey();
            slot.source = image;
            slot.sourceAccess = access;
        }

        return true;
    } // resolveInputs

    // Gives each RAM input its device buffer before anything is recorded, so that the members can be recorded against
    // it and the upload issued only once the whole region is ready to follow it on the device.
    bool acquireUploadBuffers()
    {
        for (Slot& slot : _slots) {
            if (!slot.source) {
                continue;
            }
            slot.uploadBytes = gpuHostTransferBytes(*slot.source);
            if (!acquireBuffer(std::max(slot.uploadBytes, slot.layout.deviceBytes()), slot.externalTask, &slot.handle)) {
                return false;
            }
            slot.view = viewOf(&slot.handle.buffer(), slot.layout);
            slot.uploadTarget = slot.handle;
        }

        return true;
    }

    // The first segment takes the uploaded ranges over from the transfer queue, so the uploads need no compute
    // submission of their own.
    bool issueUploads()
    {
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (!slot.source) {
                continue;
            }
            const ImagePtr& image = slot.source;
            const std::shared_ptr<Image::ReadAccess> access = slot.sourceAccess;
            const RectI bounds = image->getBounds();
            const unsigned char* data = access->pixelAt(bounds.x1, bounds.y1);
            if (!data) {
                return fail(taskAt(slot.externalTask).key.node, "its image has no pixels");
            }
            gpu::StreamOptions options;
            options.handoff = gpu::ComputeHandoff::Record;
            options.family = handoffFamily();
            if (_queries && (_uploadQuery[s] >= 0)) {
                options.timestampPool = _queries;
                options.timestampQuery = queryOf(0, _uploadQuery[s]);
            }
            gpu::TransferPath path = gpu::TransferPath::Staging;
            options.path = &path;
            options.cacheImport = mayCacheImport(data, slot.uploadBytes);
            gpu::TimelineValue done;
            // upload() only reads the host range.
            const gpu::GpuStatus status = _runtime.upload({ const_cast<unsigned char*>(data), slot.uploadBytes }, slot.uploadTarget.buffer(), 0, done, options);
            if (!status) {
                return failGpu(slot.externalTask, "upload failed", status);
            }
            notePath(path, true);
            noteTransferRecord(true, slot.layout.pixelBytes(), -1, slot.layout.nComps(), path, s);
            _uploadsDone.push_back(done);
            _uploadAccesses.push_back(access);
            if (_stats) {
                _stats->noteUpload(slot.layout.pixelBytes());
            }
            if (_report) {
                _report->uploadBytes += slot.layout.pixelBytes();
            }
        }

        return true;
    } // issueUploads

    void drainUploads(const std::vector<gpu::TimelineValue>& uploads)
    {
        for (const gpu::TimelineValue& done : uploads) {
            _runtime.wait(done);
        }
    }

    // A slot no later member reads goes back to the spare list unless the region still needs it; the buffer is reused
    // only by work recorded after the barrier that follows its last reader.
    void releaseSlotsReadLastBy(int position)
    {
        for (Slot& slot : _slots) {
            if (slot.released || slot.keep || slot.download || slot.publish || (slot.lastRead != position)) {
                continue;
            }
            slot.released = true;
            if (slot.handle) {
                _spare.push_back(slot.handle);
                slot.handle = gpu::GpuBufferHandle();
            }
            if (slot.pinned) {
                _unpinAfterSubmit.push_back(slot.pinned);
                slot.pinned.reset();
            }
            slot.view = GpuImageView();
        }
    }

    // Times a segment's device work so that its device time can be reported: query first is written as it begins,
    // query first + k + 1 once its k-th member is done, and the query after its last member as it ends. A member's
    // time runs from the timestamp before it, so it carries the barrier it waits on. A device without timestamps, or a
    // pool that cannot be made, leaves the segment on its host interval. A region run whole keeps all its segments in
    // flight at once, so the pool holds a range for each segment it can split into.
    void beginTimedSegment(gpu::GpuRecordContext& recorder,
                           std::uint32_t first = 0)
    {
        _segmentTimed = false;
        const std::uint32_t count = (std::uint32_t)_members.size() + 2;
        if (!_segmentQueries) {
            if (!_runtime.transfer().timestampsSupported(handoffFamily())) {
                return;
            }
            VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = count * ((std::uint32_t)_members.size() + 1);
            if (vkCreateQueryPool(_runtime.device().device(), &info, nullptr, &_segmentQueries) != VK_SUCCESS) {
                _segmentQueries = VK_NULL_HANDLE;

                return;
            }
            _segmentQueryCount = info.queryCount;
        }
        if (first + count > _segmentQueryCount) {
            return;
        }
        recorder.resetQueries(_segmentQueries, first, count);
        recorder.writeTimestamp(_segmentQueries, first);
        _segmentTimed = true;
    }

    /**
     * @brief Reads the timestamps of a submitted segment of nMembers members, from query first on, into the device
     * time of each member and of the whole segment, and into stamps the raw one each member starts from followed by
     * the last member's. Returns false, leaving them all alone, when one of them cannot be read.
     **/
    bool segmentDeviceNs(std::size_t nMembers,
                         std::vector<long long>* memberNs,
                         long long* totalNs,
                         std::vector<std::uint64_t>* stamps,
                         std::uint32_t first = 0) const
    {
        const std::uint32_t count = (std::uint32_t)nMembers + 2;
        std::vector<std::uint64_t> results((std::size_t)count * 2, 0);
        const VkResult read = vkGetQueryPoolResults(_runtime.device().device(), _segmentQueries, first, count, results.size() * sizeof(std::uint64_t), results.data(),
                                                    2 * sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (read != VK_SUCCESS) {
            return false;
        }
        for (std::uint32_t q = 0; q < count; ++q) {
            if ((results[q * 2 + 1] == 0) || ((q > 0) && (results[q * 2] < results[q * 2 - 2]))) {
                return false;
            }
        }
        const double nsPerTick = _runtime.transfer().timestampPeriodNs();
        memberNs->assign(nMembers, 0);
        for (std::size_t k = 0; k < nMembers; ++k) {
            (*memberNs)[k] = (long long)((double)(results[k * 2 + 2] - results[k * 2]) * nsPerTick);
        }
        *totalNs = (long long)((double)(results[(std::size_t)(count - 1) * 2] - results[0]) * nsPerTick);
        stamps->assign(nMembers + 1, 0);
        for (std::size_t k = 0; k <= nMembers; ++k) {
            (*stamps)[k] = results[k * 2];
        }

        return true;
    }

    // segment holds indices in _members; the report is in Region::members order.
    void noteRanOnDevice(const std::vector<int>& segment)
    {
        if (!_report || segment.empty()) {
            return;
        }
        if (_report->memberRanOnDevice.size() != _region.members.size()) {
            _report->memberRanOnDevice.assign(_region.members.size(), 0);
        }
        for (int i : segment) {
            const int position = _position[_members[i].task];
            if (position >= 0) {
                _report->memberRanOnDevice[position] = 1;
            }
        }
    }

    // Splits ns evenly among the members of segment, for device time no timestamp divides.
    void chargeEvenly(const std::vector<int>& segment,
                      long long ns)
    {
        if (segment.empty()) {
            return;
        }
        for (int position : segment) {
            _report->memberNs[position] += ns / (long long)segment.size();
        }
    }

    // Keeps, for reportIntervals(), the device interval of each member of segment: stamps[j] to stamps[j + 1] for the
    // j-th. strip is null for a region run whole, whose members render their whole RoI.
    void noteMemberStamps(const std::vector<int>& segment,
                          const std::vector<std::uint64_t>& stamps,
                          const GpuStrip* strip,
                          int stripIndex)
    {
        for (std::size_t j = 0; (j < segment.size()) && (j + 1 < stamps.size()); ++j) {
            const Member& member = _members[segment[j]];
            const RectI& rect = strip ? strip->rects[member.outSlot] : _graph.tasks[member.task].renderedRoI;
            MemberStamps entry;
            entry.strip = stripIndex;
            entry.member = _position[member.task];
            entry.begin = stamps[j];
            entry.end = stamps[j + 1];
            entry.pixels = (unsigned long long)rect.width() * (unsigned long long)rect.height();
            _memberStamps.push_back(entry);
        }
    }

    /**
     * @brief Moves the member and copy timestamps the region kept into the report, in ns from the earliest of them,
     * so that the profile lines up the members of every strip with the copies around them.
     **/
    void reportIntervals()
    {
        if (!_report || (_memberStamps.empty() && _transferStamps.empty())) {
            return;
        }
        std::uint64_t origin = std::numeric_limits<std::uint64_t>::max();
        for (const MemberStamps& entry : _memberStamps) {
            origin = std::min(origin, entry.begin);
        }
        for (const TransferStamps& entry : _transferStamps) {
            origin = std::min(origin, entry.begin);
        }
        const double nsPerTick = _runtime.transfer().timestampPeriodNs();
        const auto nsOf = [origin, nsPerTick](std::uint64_t stamp) {
            return (long long)((double)(stamp - origin) * nsPerTick);
        };
        _report->memberIntervals.clear();
        for (const MemberStamps& entry : _memberStamps) {
            GpuMemberInterval interval;
            interval.strip = entry.strip;
            interval.member = entry.member;
            interval.beginNs = nsOf(entry.begin);
            interval.endNs = nsOf(entry.end);
            interval.pixels = entry.pixels;
            _report->memberIntervals.push_back(interval);
        }
        for (const TransferStamps& entry : _transferStamps) {
            std::vector<GpuTransferRecord>& records = entry.upload ? _report->uploads : _report->downloads;
            if (entry.record < records.size()) {
                records[entry.record].beginNs = nsOf(entry.begin);
                records[entry.record].endNs = nsOf(entry.end);
            }
        }
    }

    bool submit(std::unique_ptr<gpu::GpuRecordContext>* recorder,
                const std::vector<int>& segment,
                Clock::time_point segmentBegin,
                const GpuStrip& strip,
                int stripIndex)
    {
        // A segment with no recorder was already submitted, and its time already counted.
        const bool submitted = (bool)*recorder;
        bool measured = false;
        long long deviceNs = 0;
        std::vector<long long> memberNs;
        std::vector<std::uint64_t> stamps;
        long long waitNs = 0;
        if (submitted) {
            const bool timed = _segmentTimed;
            if (timed) {
                (*recorder)->writeTimestamp(_segmentQueries, (std::uint32_t)segment.size() + 1);
            }
            _segmentTimed = false;
            const Clock::time_point waitBegin = Clock::now();
            // The runtime's own entry points report to its state machine; a record context's submission does not.
            const gpu::GpuStatus status = _runtime.note((*recorder)->submitAndWait(30'000'000'000ull, stopWhenAborted()));
            waitNs = nsBetween(waitBegin, Clock::now());
            recorder->reset();
            if (noteStopped(status)) {
                return false;
            }
            if (!status) {
                return failGpu(segment.empty() ? -1 : _members[segment.front()].task, "the device work failed", status);
            }
            noteRanOnDevice(segment);
            if (timed) {
                measured = segmentDeviceNs(segment.size(), &memberNs, &deviceNs, &stamps);
            }
        }
        if (submitted && _report) {
            if (measured) {
                _report->kernelMs += (double)deviceNs * 1e-6;
                _report->submitWaitMs += (double)std::max(0LL, waitNs - deviceNs) * 1e-6;
                for (std::size_t k = 0; k < segment.size(); ++k) {
                    _report->memberNs[segment[k]] += memberNs[k];
                }
                noteMemberStamps(segment, stamps, &strip, stripIndex);
            } else {
                const long long ns = nsBetween(segmentBegin, Clock::now());
                _report->kernelMs += (double)ns * 1e-6;
                _report->submitWaitMs += (double)waitNs * 1e-6;
                chargeEvenly(segment, ns);
            }
        }
        // Submitted and finished, so no other thread acquiring them from the pool can race the work that used them.
        _spare.clear();
        for (const GpuDeviceImagePtr& image : _unpinAfterSubmit) {
            image->unpin();
        }
        _unpinAfterSubmit.clear();

        return true;
    }

    /**
     * @brief Imports each RAM input whole into the transfer's cache, so that every upload from it, a strip's rows at
     * any alignment included, copies out of that import rather than pinning or staging its part. Only a buffer of
     * HostImageMemory is imported: the cache must forget an import before its memory goes back to the OS, and only
     * those buffers call the free hook that does.
     **/
    void importSources()
    {
        const Clock::time_point begin = Clock::now();
        bool imported = false;

        for (Slot& slot : _slots) {
            if (!slot.source) {
                continue;
            }
            const std::size_t bytes = gpuHostTransferBytes(*slot.source);
            const RectI bounds = slot.source->getBounds();
            const unsigned char* data = slot.sourceAccess->pixelAt(bounds.x1, bounds.y1);
            if (!mayCacheImport(data, bytes)) {
                continue;
            }
            // prepareImport() only pins the range.
            _runtime.transfer().prepareImport({ const_cast<unsigned char*>(data), (VkDeviceSize)bytes });
            imported = true;
        }
        if (imported && _report) {
            _report->prepareWaitMs += msBetween(begin, Clock::now());
        }
    }

    void notePath(gpu::TransferPath path,
                  bool upload)
    {
        if (!_report) {
            return;
        }
        const bool direct = (path == gpu::TransferPath::HostImport);
        if (upload) {
            ++(direct ? _report->uploadsImported : _report->uploadsStaged);
        } else {
            ++(direct ? _report->downloadsImported : _report->downloadsStaged);
        }
    }

    /**
     * @brief Lists a copy in the profile record; null when the profile is off. timedAt is the copy's strip * slots +
     * slot entry in the timestamp pool, for a copy that the pool times.
     **/
    GpuTransferRecord* noteTransferRecord(bool upload,
                                          std::size_t bytes,
                                          int strip,
                                          int comps,
                                          gpu::TransferPath path,
                                          std::optional<std::size_t> timedAt = std::nullopt)
    {
        if (!_report || !_report->recordTransfers) {
            return nullptr;
        }
        const gpu::GpuDevice& device = _runtime.device();
        GpuTransferRecord record;
        record.bytes = bytes;
        record.strip = strip;
        record.queueFamily = device.queueFamily(upload ? gpu::QueueKind::Upload : gpu::QueueKind::Download);
        record.queueIndex = upload ? device.info().uploadQueueIndex : device.info().downloadQueueIndex;
        record.comps = comps;
        record.staged = (path != gpu::TransferPath::HostImport);
        std::vector<GpuTransferRecord>& records = upload ? _report->uploads : _report->downloads;
        records.push_back(record);
        std::vector<int>& recordOf = upload ? _uploadRecordOf : _downloadRecordOf;
        if (timedAt && (*timedAt < recordOf.size())) {
            recordOf[*timedAt] = (int)records.size() - 1;
        }

        return &records.back();
    }

    // The store downloads a pinned slot outside downloadMs, so the transfer model learns from the other downloads only.
    unsigned long long ownDownloadBytes() const
    {
        unsigned long long bytes = _report->downloadBytes;
        for (const GpuTransferRecord& download : _report->downloads) {
            if (download.pinned) {
                bytes -= download.bytes;
            }
        }

        return bytes;
    }

    // A region run whole or as serial strips times its copies only for the profile.
    bool timeTransfersForProfile(std::size_t nStrips)
    {
        return !_report || !_report->recordTransfers || createQueries(nStrips, false);
    }

    // Gives each copy the profile lists the time between the timestamps written around it, once every copy has landed.
    void noteTransferTimes(std::size_t nStrips)
    {
        if (!_queries || _uploadRecordOf.empty()) {
            return;
        }
        const std::uint32_t count = (std::uint32_t)nStrips * _queriesPerStrip;
        std::vector<std::uint64_t> results((std::size_t)count * 2, 0);
        const VkResult read = vkGetQueryPoolResults(_runtime.device().device(), _queries, 0, count, results.size() * sizeof(std::uint64_t), results.data(),
                                                    2 * sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if ((read != VK_SUCCESS) && (read != VK_NOT_READY)) {
            return;
        }
        const double msPerTick = _runtime.transfer().timestampPeriodNs() * 1e-6;
        for (std::size_t k = 0; k < nStrips; ++k) {
            for (std::size_t s = 0; s < _slots.size(); ++s) {
                for (const bool upload : { true, false }) {
                    const int pair = upload ? _uploadQuery[s] : _downloadQuery[s];
                    const int record = (upload ? _uploadRecordOf : _downloadRecordOf)[k * _slots.size() + s];
                    if ((pair < 0) || (record < 0)) {
                        continue;
                    }
                    const std::size_t q = queryOf(k, pair);
                    if ((results[q * 2 + 1] == 0) || (results[q * 2 + 3] == 0) || (results[q * 2 + 2] < results[q * 2])) {
                        continue;
                    }
                    (upload ? _report->uploads : _report->downloads)[(std::size_t)record].deviceMs = (double)(results[q * 2 + 2] - results[q * 2]) * msPerTick;
                    TransferStamps stamps;
                    stamps.upload = upload;
                    stamps.record = (std::size_t)record;
                    stamps.begin = results[q * 2];
                    stamps.end = results[q * 2 + 2];
                    _transferStamps.push_back(stamps);
                }
            }
        }
    }

    /**
     * @brief Allocates the RAM images every download lands in, and has the runtime's helper thread fault them in and
     * import them while the uploads and the compute run, so that the downloads pay neither. Stripped, each image is
     * prepared in chunks, in strip order, and a strip's download waits only for the chunks its rows lie in.
     **/
    bool allocateDownloadImages(const std::vector<GpuStrip>& strips)
    {
        struct Destination {
            std::size_t slot = 0;
            unsigned char* data = nullptr;
            VkDeviceSize bytes = 0;
            VkDeviceSize queued = 0;
        };
        std::vector<Destination> destinations;

        const CacheDeviceHost* host = appPTR ? appPTR->getNodeCacheHost() : nullptr;
        _hostGeneration = host ? host->deviceHostGeneration() : 0;
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (!slot.download || slot.pinned) {
                continue;
            }
            const int producerTask = (slot.producer >= 0) ? _members[slot.producer].task : slot.externalTask;
            if (host && !slot.publish && (slot.producer >= 0) && isCachedOutput(slot.producer)) {
                slot.downloadImage = newHostEntryImage(*host, _members[slot.producer], slot);
                slot.admitHost = bool(slot.downloadImage);
            }
            if (!slot.downloadImage && slot.hostOnly) {
                slot.download = false;
                continue;
            }
            if (!slot.downloadImage) {
                slot.downloadImage = slot.layout.newRamImage();
            }
            if (!slot.downloadImage) {
                return fail(producerTask, "cannot allocate the downloaded image");
            }
            // Sized before the write lock is taken: querying an image's bounds read-locks it, which waits forever on
            // the thread that holds its write lock.
            slot.downloadBytes = gpuHostTransferBytes(*slot.downloadImage);
            slot.downloadAccess = std::make_shared<Image::WriteAccess>(slot.downloadImage.get());
            unsigned char* data = slot.downloadAccess->pixelAt(slot.layout.bounds.x1, slot.layout.bounds.y1);
            if (data) {
                destinations.push_back({ s, data, (VkDeviceSize)slot.downloadBytes, 0 });
            }
        }

        // A chunk ends past its strip's last row, on a huge-page boundary: the next chunk's faulting then never writes
        // a page the strip's download is writing, and never splits a transparent huge page with it.
        const VkDeviceSize chunkAlignment = std::max<VkDeviceSize>(kPrepareChunkAlignment, _runtime.transfer().hostImportAlignment());
        std::vector<gpu::HostRange> ranges;
        _stripPrepared.assign(strips.size(), 0);
        for (std::size_t k = 0; k < strips.size(); ++k) {
            for (Destination& d : destinations) {
                const Slot& slot = _slots[d.slot];
                const RectI& interior = strips[k].interiors[d.slot];
                if (interior.isNull()) {
                    continue;
                }
                const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(d.data);
                const std::uintptr_t rowsEnd = base + (std::uintptr_t)rowBytes(slot) * (std::uintptr_t)(interior.y2 - slot.layout.bounds.y1);
                const std::uintptr_t chunkEnd = (rowsEnd + chunkAlignment - 1) / chunkAlignment * chunkAlignment;
                const VkDeviceSize end = std::min<VkDeviceSize>(d.bytes, chunkEnd - base);
                if (end > d.queued) {
                    ranges.push_back({ d.data + d.queued, end - d.queued });
                    d.queued = end;
                }
            }
            _stripPrepared[k] = ranges.size();
        }
        for (Destination& d : destinations) {
            if (d.queued < d.bytes) {
                ranges.push_back({ d.data + d.queued, d.bytes - d.queued });
            }
        }
        // The rest is prepared before the last strip lands, so that no page of an output is written once it is stored.
        if (!_stripPrepared.empty()) {
            _stripPrepared.back() = ranges.size();
        }
        _prepared = _runtime.prepareImports(std::move(ranges));

        return true;
    }

    // The helper thread writes the pages it faults in, so it must be done with the ones a download lands in before the
    // device writes them: all of them for a whole region, the strip's chunks and those before them for a strip.
    void awaitPreparedDownloads(std::optional<std::size_t> strip = std::nullopt)
    {
        if (!_prepared) {
            return;
        }
        const Clock::time_point begin = Clock::now();
        if (strip) {
            _prepared->waitFor(_stripPrepared[*strip]);
        } else {
            _prepared->wait();
            _prepared.reset();
        }
        if (_report) {
            _report->prepareWaitMs += msBetween(begin, Clock::now());
        }
    }

    // Each download waits on the device for the segment that released its range to the transfer queue.
    bool issueDownloads()
    {
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (!slot.download || slot.downloadIssued || slot.pinned) {
                continue;
            }
            slot.downloadIssued = true;
            const int producerTask = (slot.producer >= 0) ? _members[slot.producer].task : slot.externalTask;
            if ((slot.downloadSegment < 0) || !_segments[(std::size_t)slot.downloadSegment].submitted) {
                return fail(producerTask, "the image was not rendered on the device");
            }
            awaitPreparedDownloads();
            const Clock::time_point begin = Clock::now();
            if (!slot.downloadImage || !slot.downloadAccess) {
                return fail(producerTask, "cannot allocate the downloaded image");
            }
            const std::size_t bytes = slot.downloadBytes;
            if (!slot.handle || (bytes > (std::size_t)slot.handle.size())) {
                return fail(producerTask, "the device buffer is smaller than its image");
            }
            unsigned char* data = slot.downloadAccess->pixelAt(slot.layout.bounds.x1, slot.layout.bounds.y1);
            if (!data) {
                return fail(producerTask, "the downloaded image has no pixels");
            }
            gpu::StreamOptions options;
            options.handoff = gpu::ComputeHandoff::Record;
            options.family = handoffFamily();
            options.waits = std::span<const gpu::TimelineValue>(&_segments[(std::size_t)slot.downloadSegment].done, 1);
            if (_queries && (_downloadQuery[s] >= 0)) {
                options.timestampPool = _queries;
                options.timestampQuery = queryOf(0, _downloadQuery[s]);
            }
            gpu::TransferPath path = gpu::TransferPath::Staging;
            options.path = &path;
            options.cacheImport = mayCacheImport(data, bytes);
            const gpu::GpuStatus status = _runtime.download(slot.handle.buffer(), 0, { data, bytes }, slot.downloadDone, options);
            if (!status) {
                return failGpu(producerTask, "download failed", status);
            }
            notePath(path, false);
            noteTransferRecord(false, slot.layout.pixelBytes(), -1, slot.layout.nComps(), path, s);
            if (_stats) {
                _stats->noteDownload(slot.layout.pixelBytes());
            }
            if (_report) {
                _report->downloadBytes += slot.layout.pixelBytes();
                _report->downloadMs += msBetween(begin, Clock::now());
            }
        }

        return true;
    } // issueDownloads

    // The device image of another region goes through the store, which keeps the RAM copy for its other consumers.
    bool downloadPinned(Slot& slot)
    {
        const FrameGraph::Task& input = taskAt(slot.externalTask);
        GpuDeviceImagePtr image = slot.pinned;

        slot.pinned.reset();
        image->unpin();
        std::list<ImagePtr> images;
        if (!_store.find(input.key, std::list<ImageLayerDesc>(1, slot.layout.layer), image->bounds(), &images) || images.empty()) {
            return fail(input.key.node, "its device image could not be downloaded");
        }
        slot.downloaded = images.front();
        GpuTransferRecord* record = noteTransferRecord(false, slot.layout.pixelBytes(), -1, slot.layout.nComps(), gpu::TransferPath::HostImport);
        if (record) {
            record->pinned = true;
            _report->downloadBytes += record->bytes;
        }

        return true;
    }

    // The views of the slots member reads, by input number, as layer inputs and as context inputs; false when one is
    // not on the device.
    bool setInputs(const Member& member,
                   GpuRenderArgs* args) const
    {
        args->inputs.assign(member.nInputs, GpuImageView());
        args->inputChains = member.inputChains;
        args->layerInputs.clear();
        args->contextInputs.clear();
        args->timedInputs.clear();
        args->continuationInputs.clear();
        args->continuationState.reset();
        if (_report && (_continuationMember >= 0) && (_position[member.task] == _continuationMember)) {
            args->continuationState = _report->continuationState;
        }
        for (std::size_t k = 0; k < member.inputSlots.size(); ++k) {
            if (((int)k >= member.nInputs) && (member.inputSlotInput[k] == kGpuContinuationInputNb)) {
                const std::size_t c = args->continuationInputs.size();
                if (!_report || (c >= _report->continuationInputs.size())) {
                    return false;
                }
                const EffectInstance::RenderContinuationRequest& request = _report->continuationInputs[c].request;
                GpuContinuationInput input;
                input.context = request.context;
                input.time = request.time;
                input.layer = member.inputSlotLayer[k];
                input.view = _slots[member.inputSlots[k]].view;
                if (!input.view.buffer) {
                    return false;
                }
                args->continuationInputs.push_back(input);
                continue;
            }
            const bool contextInput = ((int)k >= member.nInputs) && (member.inputSlotInput[k] == FrameViewRequest::TaskEdge::kContextRequestInputNb);
            if (contextInput) {
                GpuContextInput input;
                input.layer = member.inputSlotLayer[k];
                args->contextInputs.push_back(input);
            }
            if (member.inputSlots[k] < 0) {
                continue;
            }
            const GpuImageView& view = _slots[member.inputSlots[k]].view;
            if (!view.buffer) {
                return false;
            }
            if (contextInput) {
                args->contextInputs.back().view = view;
                continue;
            }
            if ((int)k < member.nInputs) {
                args->inputs[k] = view;
                continue;
            }
            if (member.inputSlotTime[k] != member.query.time) {
                GpuTimedInput timedInput;
                timedInput.inputNb = member.inputSlotInput[k];
                timedInput.time = member.inputSlotTime[k];
                timedInput.view = view;
                args->timedInputs.push_back(timedInput);
                continue;
            }
            GpuLayerInput layerInput;
            layerInput.inputNb = member.inputSlotInput[k];
            layerInput.layer = member.inputSlotLayer[k];
            layerInput.view = view;
            args->layerInputs.push_back(layerInput);
        }

        return true;
    }

    // A segment of a region run whole: its members, recorded in one command buffer and submitted once the whole
    // region is recorded, behind the uploads or the segment before it.
    struct Segment {
        std::unique_ptr<gpu::GpuRecordContext> recorder;
        std::vector<int> members;

        // Ownership transfers it records, which it must run even with no member in it.
        int handoffs = 0;
        bool timed = false;

        std::uint32_t firstQuery = 0;
        bool submitted = false;
        gpu::TimelineValue done;

        // What the host blocked submitting it, which a split segment spends on its work.
        long long submitNs = 0;
    };

    int taskOf(const Segment& segment) const
    {
        return segment.members.empty() ? firstMemberTask() : _members[segment.members.front()].task;
    }

    gpu::GpuStatus newRecordContext(std::unique_ptr<gpu::GpuRecordContext>& out)
    {
        return _raster ? _runtime.newRasterRecordContext(out) : _runtime.newRecordContext(out);
    }

    gpu::HandoffFamily handoffFamily() const
    {
        return _raster ? gpu::HandoffFamily::Graphics : gpu::HandoffFamily::Compute;
    }

    bool openSegment()
    {
        _segments.emplace_back();
        Segment& segment = _segments.back();
        const gpu::GpuStatus status = newRecordContext(segment.recorder);
        if (!status) {
            return failGpu(firstMemberTask(), "cannot record device work", status);
        }
        if (_segments.size() == 1) {
            for (const Slot& slot : _slots) {
                if (slot.source && slot.uploadTarget) {
                    segment.recorder->acquireFromTransfer(_runtime.transfer(), slot.uploadTarget.buffer(), 0, slot.uploadBytes);
                    ++segment.handoffs;
                }
            }
        }
        segment.firstQuery = (std::uint32_t)(_segments.size() - 1) * ((std::uint32_t)_members.size() + 2);
        beginTimedSegment(*segment.recorder, segment.firstQuery);
        segment.timed = _segmentTimed;
        _segmentTimed = false;

        return true;
    }

    // Ends the segment with the release, to the transfer queue, of every image downloadable once the member at
    // position is done, so the downloads wait for nothing but this segment on the device.
    void closeSegment(int position)
    {
        Segment& segment = _segments.back();
        if (segment.timed) {
            segment.recorder->writeTimestamp(_segmentQueries, segment.firstQuery + (std::uint32_t)segment.members.size() + 1);
        }
        for (Slot& slot : _slots) {
            if (!slot.download || slot.pinned || (slot.downloadSegment >= 0) || (slot.downloadAt > position)) {
                continue;
            }
            slot.downloadSegment = (int)_segments.size() - 1;
            if (slot.handle && (slot.downloadBytes <= (std::size_t)slot.handle.size())) {
                segment.recorder->releaseToTransfer(_runtime.transfer(), slot.handle.buffer(), 0, slot.downloadBytes);
            }
            ++segment.handoffs;
        }
    }

    bool downloadDueAt(int position) const
    {
        for (const Slot& slot : _slots) {
            if (slot.download && !slot.pinned && (slot.downloadSegment < 0) && (slot.downloadAt == position)) {
                return true;
            }
        }

        return false;
    }

    /**
     * @brief Records every member of a region run whole, without submitting anything, in segments that each end
     * where a download can start. The uploads, the segments and the downloads are then submitted back to back, so
     * that the device never waits on the host between them: a copy issued after the device idled runs much slower.
     **/
    EffectInstance::RenderRoIRetCode record()
    {
        if (_report) {
            _report->memberNs.assign(_members.size(), 0);
        }
        if (!openSegment()) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        for (std::size_t i = 0; i < _members.size(); ++i) {
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            Member& member = _members[i];
            if (!member.identity) {
                Segment& segment = _segments.back();
                gpu::GpuRecordContext& recorder = *segment.recorder;
                if (!segment.members.empty()) {
                    recorder.computeBarrier();
                }
                const Clock::time_point recordBegin = Clock::now();
                Slot& out = _slots[member.outSlot];
                if (!acquireBuffer(out.layout.deviceBytes(), member.task, &out.handle)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                out.view = viewOf(&out.handle.buffer(), out.layout);
                Slot& target = (member.fullSlot >= 0) ? _slots[member.fullSlot] : out;
                if (member.fullSlot >= 0) {
                    if (!acquireBuffer(target.layout.deviceBytes(), member.task, &target.handle)) {
                        return EffectInstance::eRenderRoIRetCodeFailed;
                    }
                    target.view = viewOf(&target.handle.buffer(), target.layout);
                }

                if (out.cachedPart) {
                    // The union of the entry's bounds and the RoI has corners neither covers, which the download to the
                    // host tier and a device copy would otherwise move as garbage.
                    const gpu::GpuStatus cleared = recorder.fillBuffer(out.handle.buffer(), (VkDeviceSize)out.layout.pixelBytes(), 0u);
                    if (!cleared.ok()) {
                        fail(member.task, "cannot clear the output grown from the device tier: " + cleared.message);

                        return EffectInstance::eRenderRoIRetCodeFailed;
                    }
                    const std::vector<VkBufferCopy> copies = cachedPartCopies(out);
                    const gpu::GpuStatus copied = recorder.copyBuffer(*out.cachedBuffer, out.handle.buffer(), copies);
                    if (!copied.ok()) {
                        fail(member.task, "cannot copy the cached part of the output: " + copied.message);

                        return EffectInstance::eRenderRoIRetCodeFailed;
                    }
                    if (_report) {
                        ++_report->grownFromDevice;
                    }
                }

                GpuRenderArgs args(recorder);
                args.recordScope = this;
                args.query = member.query;
                args.outputRect = renderRectOf(member);
                args.refinement = refinementOf(member);
                args.prepared = member.prepared;
                std::vector<GpuResultCheck> resultChecks;
                args.resultChecks = &resultChecks;
                if (!setInputs(member, &args)) {
                    fail(member.task, "an input is not on the device");

                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                args.output = target.view;
                StatusEnum status = eStatusFailed;
                try {
                    const ContextFrameArgsScope contextScope(member.contextArgs ? member.effect->shared_from_this() : EffectInstancePtr(), member.contextArgs);
                    status = member.effect->renderGpu(args);
                } catch (const std::exception& e) {
                    fail(member.task, std::string("recording threw: ") + e.what());
                } catch (...) {
                    fail(member.task, "recording threw");
                }
                if (_report) {
                    _report->recordMs += msBetween(recordBegin, Clock::now());
                }
                if (status != eStatusOK) {
                    failRecording(member.task, recorder);

                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                if (!recordResultChecks(member.task, resultChecks, recorder)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                if ((member.fullSlot >= 0) && !recordFullScaleDownscale(member, recorder, out.layout.bounds)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                if (segment.timed) {
                    recorder.writeTimestamp(_segmentQueries, segment.firstQuery + (std::uint32_t)segment.members.size() + 1);
                }
                segment.members.push_back((int)i);
            }
            releaseSlotsReadLastBy((int)i);

            if ((i + 1 < _members.size()) && downloadDueAt((int)i)) {
                closeSegment((int)i);
                if (!openSegment()) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
            }
        }
        closeSegment(std::numeric_limits<int>::max());

        return EffectInstance::eRenderRoIRetCodeOk;
    } // record

    // The device work of a region run whole, issued with no host wait between its parts.
    bool submitChain()
    {
        if (!_computeTimeline) {
            const gpu::GpuStatus created = _runtime.note(_runtime.device().createTimelineSemaphore(0, _computeTimeline));
            if (!created) {
                _computeTimeline = VK_NULL_HANDLE;

                return failGpu(firstMemberTask(), "cannot create the region's timeline", created);
            }
        }
        _uploadBegin = Clock::now();
        if (!issueUploads()) {
            return false;
        }
        _busy.release();
        gpu::TimelineValue previous;
        for (Segment& segment : _segments) {
            if (segment.members.empty() && (segment.handoffs == 0)) {
                continue;
            }
            std::vector<gpu::TimelineValue> waits;
            if (previous) {
                waits.push_back(previous);
            } else {
                waits = _uploadsDone;
            }
            segment.done = gpu::TimelineValue { _computeTimeline, ++_computeValue };
            const Clock::time_point submitBegin = Clock::now();
            const gpu::GpuStatus status = _runtime.note(segment.recorder->submit(waits, segment.done, stopWhenAborted()));
            segment.submitNs = nsBetween(submitBegin, Clock::now());
            _chainSubmitNs += segment.submitNs;
            if (noteStopped(status)) {
                return false;
            }
            if (!status) {
                return failGpu(taskOf(segment), "the device work failed", status);
            }
            segment.submitted = true;
            noteRanOnDevice(segment.members);
            previous = segment.done;
        }

        return true;
    } // submitChain

    // The host times each part in turn, so the uploads and downloads keep the exposure the gate judges: what the host
    // waits for them beyond the compute.
    void noteSegmentTimes(const Segment& segment,
                          long long waitNs)
    {
        if (!_report || segment.members.empty()) {
            return;
        }
        long long deviceNs = 0;
        std::vector<long long> memberNs;
        std::vector<std::uint64_t> stamps;
        if (segment.timed && segmentDeviceNs(segment.members.size(), &memberNs, &deviceNs, &stamps, segment.firstQuery)) {
            _report->kernelMs += (double)deviceNs * 1e-6;
            _report->submitWaitMs += (double)std::max(0LL, waitNs - deviceNs) * 1e-6;
            for (std::size_t k = 0; k < segment.members.size(); ++k) {
                _report->memberNs[segment.members[k]] += memberNs[k];
            }
            noteMemberStamps(segment.members, stamps, nullptr, -1);
        } else {
            _report->kernelMs += (double)waitNs * 1e-6;
            _report->submitWaitMs += (double)waitNs * 1e-6;
            chargeEvenly(segment.members, waitNs);
        }
    }

    bool finishChain()
    {
        for (const gpu::TimelineValue& done : _uploadsDone) {
            const gpu::GpuStatus status = _runtime.wait(done);
            if (!status) {
                return failGpu(-1, "upload failed", status);
            }
        }
        _uploadsDone.clear();
        _uploadAccesses.clear();
        for (Slot& slot : _slots) {
            slot.sourceAccess.reset();
            slot.source.reset();
            slot.uploadTarget = gpu::GpuBufferHandle();
        }
        if (_report) {
            _report->uploadMs = std::max(0., msBetween(_uploadBegin, Clock::now()) - (double)_chainSubmitNs * 1e-6);
        }
        if (!issueDownloads()) {
            return false;
        }
        for (const Segment& segment : _segments) {
            if (!segment.submitted) {
                continue;
            }
            const Clock::time_point waitBegin = Clock::now();
            const gpu::GpuStatus status = _runtime.wait(segment.done);
            if (!status) {
                return failGpu(taskOf(segment), "the device work failed", status);
            }
            noteSegmentTimes(segment, segment.submitNs + nsBetween(waitBegin, Clock::now()));
        }
        // Done on the device, so no other thread acquiring them from the pool can race the work that used them.
        _segments.clear();
        _spare.clear();
        for (const GpuDeviceImagePtr& image : _unpinAfterSubmit) {
            image->unpin();
        }
        _unpinAfterSubmit.clear();
        for (Slot& slot : _slots) {
            if (slot.download && slot.pinned && !slot.downloadIssued) {
                slot.downloadIssued = true;
                if (!downloadPinned(slot)) {
                    return false;
                }
            }
        }

        return finishDownloads();
    } // finishChain

    bool finishDownloads()
    {
        const Clock::time_point begin = Clock::now();
        for (Slot& slot : _slots) {
            if (!slot.downloadImage) {
                continue;
            }
            const gpu::GpuStatus status = _runtime.wait(slot.downloadDone);
            slot.downloadDone = gpu::TimelineValue();
            slot.downloadAccess.reset();
            if (!status) {
                return failGpu((slot.producer >= 0) ? _members[slot.producer].task : slot.externalTask, "download failed", status);
            }
            slot.downloaded = slot.downloadImage;
            slot.downloadImage.reset();
            if (!slot.publish) {
                slot.handle = gpu::GpuBufferHandle();
            }
        }
        if (_report) {
            _report->downloadMs += msBetween(begin, Clock::now());
        }
        noteTransferTimes(1);

        return true;
    }

    GpuStripGraph stripGraph() const
    {
        GpuStripGraph graph;
        const std::uint64_t maxScratchBytes = gpu::GpuRecordContext::maxScratchBytesFor(_runtime.device().info().maxStorageBufferRange);

        for (const Slot& slot : _slots) {
            GpuStripSlot stripSlot;
            stripSlot.bounds = slot.layout.bounds;
            stripSlot.nComps = slot.layout.nComps();
            stripSlot.mipmapLevel = slot.layout.mipmapLevel;
            stripSlot.external = (slot.externalTask >= 0);
            stripSlot.resident = bool(slot.pinned);
            stripSlot.interior = slot.keep || slot.download;
            stripSlot.keptOnDevice = slot.keep && !slot.download;
            graph.images.push_back(stripSlot);
        }
        for (const Member& member : _members) {
            if (member.identity) {
                continue;
            }
            GpuStripMember stripMember;
            stripMember.outSlot = (member.fullSlot >= 0) ? member.fullSlot : member.outSlot;
            stripMember.inputSlots = member.inputSlots;
            NativeEffectBase* effect = member.effect;
            const RenderScale scale = member.query.mappedScale;
            const double time = member.query.time;
            const ViewIdx view = member.query.view;
            const std::vector<int> inputOfSlot = member.inputSlotInput;
            const std::vector<double> timeOfSlot = member.inputSlotTime;
            const ParallelRenderArgsPtr contextArgs = member.contextArgs;
            const EffectInstancePtr owner = contextArgs ? effect->shared_from_this() : EffectInstancePtr();
            const GpuQuery query = member.query;
            const InputMatrixMapPtr transforms = member.transforms;
            const std::vector<GpuInputChain> chains = member.inputChains;
            stripMember.inputRoI = [effect, owner, contextArgs, time, view, scale, inputOfSlot, timeOfSlot, query, transforms, chains](int k, const RectI& rect) {
                const ContextFrameArgsScope contextScope(owner, contextArgs);
                if (transforms && (timeOfSlot[k] == time)) {
                    return chainInputRoIOf(chains, effect, query, transforms, inputOfSlot[k], rect);
                }

                return effect->getGpuInputRoI(inputOfSlot[k], time, view, rect, scale);
            };
            // The probe's state, as the member's render reads it, so that what the probe found
            // narrows the scratch a strip needs.
            const std::shared_ptr<const void> continuationState = (_report && (_continuationMember >= 0) && (_position[member.task] == _continuationMember)) ? _report->continuationState : std::shared_ptr<const void>();
            {
                const ContextFrameArgsScope contextScope(owner, contextArgs);
                if (!continuationState) {
                    stripMember.scratchBytes = effect->getGpuScratchEstimate(time, view, scale, maxScratchBytes);
                } else {
                    const ParallelRenderArgsPtr frameArgs = effect->getFrameArgs();
                    const EffectInstance::RenderContinuationHandledScope handled(effect->getNode().get(), time, view, frameArgs ? frameArgs->contextKey : 0,
                                                                                 EffectInstance::RenderContinuationHandledScope::currentDepth(), continuationState);
                    stripMember.scratchBytes = effect->getGpuScratchEstimate(time, view, scale, maxScratchBytes);
                }
            }
            graph.members.push_back(stripMember);
            if (member.fullSlot >= 0) {
                GpuStripMember downscale;
                downscale.outSlot = member.outSlot;
                downscale.inputSlots.push_back(member.fullSlot);
                const unsigned int levels = _slots[member.outSlot].layout.mipmapLevel;
                downscale.inputRoI = [levels](int, const RectI& rect) {
                    return rect.upscalePowerOfTwo(levels);
                };
                graph.members.push_back(downscale);
            }
        }

        return graph;
    }

    /**
     * @brief Leaves strips empty when the region fits the device whole and no strip height is forced, unless it
     * moves enough bytes for pipelined strips to hide its transfer behind its kernels, and otherwise fills it with
     * the strips it runs as. A stripped output never exists whole on the device, so every
     * output read after the region is downloaded and stored in RAM, including those another region would have read on
     * the device, and the device tier gets none of them. The host tier gets them instead, and the other cacheable
     * outputs too, as far as the strips still fit with them downloaded: see planHostDownloads().
     **/
    bool planStrips(std::vector<GpuStrip>* strips)
    {
        GpuStripLimits limits;
        const std::uint64_t deviceRange = _runtime.device().info().maxStorageBufferRange;
        const std::uint64_t rangeOverride = gpuStripMaxBufferOverride();

        if (deviceRange != 0) {
            limits.maxBufferBytes = deviceRange;
        }
        if (rangeOverride != 0) {
            limits.maxBufferBytes = std::min(limits.maxBufferBytes, rangeOverride);
        }
        limits.budgetBytes = gpuStripBudgetBytes(_runtime.pool().budget(), _runtime.device().info().deviceLocalHeapSize);
        limits.maxRows = (gpuStripRowsOverride() > 0) ? gpuStripRowsOverride() : kGpuStripDefaultRows;
        limits.forcedRows = _forcedRows;
        limits.maxInFlight = pipelineAllowed() ? kGpuStripMaxInFlight : 1;
        limits.overlapMinBytes = kGpuStripOverlapMinBytes;
        limits.transferMs = [](std::uint64_t uploadBytes, std::uint64_t downloadBytes) {
            return GpuTransferModel::session().transferMs((double)uploadBytes, (double)downloadBytes);
        };
        limits.allocationBytes = [](std::uint64_t bytes) {
            return (std::uint64_t)gpu::GpuBufferPool::sizeClass(bytes);
        };

        const GpuStripGraph graph = stripGraph();
        int rows = 0;
        const GpuStripResult result = planGpuStrips(graph, limits, strips, &rows, &_inFlight, &_overlapped);
        if (result == GpuStripResult::Strips) {
            planHostDownloads(graph, limits, strips, &rows);
        }
        switch (result) {
        case GpuStripResult::Whole:
            _stripRows = std::max(0, gpuStripBands(graph).height());
            break;
        case GpuStripResult::Strips:
            _stripRows = rows;
            break;
        case GpuStripResult::TooLarge:
            return fail(NodePtr(), "not even a strip of " + std::to_string(kGpuStripRowQuantum) + " rows fits the device's " + std::to_string(limits.maxBufferBytes) + "-byte storage buffer range", FailureKind::TooLarge);
        case GpuStripResult::OverBudget:
            // The same outcome as the pool refusing the first buffer: the device is out of memory for this region, and
            // thinner strips would not fit either.
            _runtime.noteOutOfMemory(0);
            _stripRows = kGpuStripRowQuantum;

            return fail(NodePtr(), "not even a strip of " + std::to_string(kGpuStripRowQuantum) + " rows fits the device budget of " + std::to_string(limits.budgetBytes) + " bytes", FailureKind::OutOfMemory);
        case GpuStripResult::Unstrippable:
            return fail(NodePtr(), "a strip of the region would read nothing of an input");
        }
        if (!strips->empty()) {
            for (const Slot& slot : _slots) {
                if (slot.cachedPart) {
                    return replanWithoutDeviceTier(strips);
                }
            }
            for (Slot& slot : _slots) {
                if (slot.keep) {
                    slot.download = true;
                }
                slot.publish = false;
            }
        } else {
            choosePublished(graph, limits);
        }

        return true;
    }

    /**
     * @brief Plans the region again for a run as strips, which cannot copy the part of an output a partial device entry
     * holds into each strip's rows. First only outputs a cached part leaves no wider than their RoI grow from it, which
     * needs no more memory than rendering them whole, so a region that then fits whole keeps its reuse. When that still
     * runs as strips, every member renders its whole RoI, and one whose partial hit let its inputs go fails the region,
     * as they no longer cover what it would render.
     **/
    bool replanWithoutDeviceTier(std::vector<GpuStrip>* strips)
    {
        for (Slot& slot : _slots) {
            if (slot.pinned) {
                slot.pinned->unpin();
            }
            if (slot.cachedPart) {
                slot.cachedPart->unpin();
            }
        }
        _slots.clear();
        _members.clear();
        strips->clear();
        _deviceGrowth = (_deviceGrowth == DeviceGrowth::All) ? DeviceGrowth::WithinRoI : DeviceGrowth::None;

        return plan() && resolveInputs() && planStrips(strips);
    }

    /**
     * @brief Marks for download to the host tier the cacheable outputs of a stripped run that nothing reads after the
     * region, so that an edit downstream of them finds them there, and re-plans the strips with them downloaded, which
     * keeps their rows on the device to the end of each strip. When the strips no longer fit with all of them, the
     * least expensive per byte are left out first, down to none, which is the plan already made.
     **/
    void planHostDownloads(const GpuStripGraph& graph,
                           const GpuStripLimits& limits,
                           std::vector<GpuStrip>* strips,
                           int* rows)
    {
        if (!appPTR || !appPTR->getNodeCacheHost()) {
            return;
        }
        std::vector<std::pair<double, int>> ranked;
        for (std::size_t m = 0; m < _members.size(); ++m) {
            if (!isCachedOutput((int)m)) {
                continue;
            }
            const Member& member = _members[m];
            const Slot& slot = _slots[member.outSlot];
            if (slot.keep || slot.download) {
                continue;
            }
            const double bytes = (double)std::max<std::size_t>(1, slot.layout.deviceBytes());
            ranked.push_back(std::make_pair((double)expectedCostNs(member) / bytes, member.outSlot));
        }
        if (ranked.empty()) {
            return;
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const std::pair<double, int>& a, const std::pair<double, int>& b) {
            return a.first > b.first;
        });

        struct Plan {
            std::vector<GpuStrip> strips;
            int rows = 0;
            int inFlight = 1;
            bool overlapped = false;
        };
        // A region stripped only to hide its transfers may come back whole with more to download, and a whole run
        // would keep none of them.
        const auto planWith = [&](std::size_t count,
                                  Plan* plan) {
            GpuStripGraph extended = graph;
            for (std::size_t k = 0; k < count; ++k) {
                extended.images[ranked[k].second].interior = true;
            }

            return planGpuStrips(extended, limits, &plan->strips, &plan->rows, &plan->inFlight, &plan->overlapped) == GpuStripResult::Strips;
        };

        Plan best;
        std::size_t kept = ranked.size();
        if (!planWith(kept, &best)) {
            // Each download only adds rows kept on the device, so fewer of them fit whenever more do.
            std::size_t lo = 0;
            std::size_t hi = ranked.size() - 1;
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo + 1) / 2;
                Plan candidate;
                if (planWith(mid, &candidate)) {
                    lo = mid;
                    best = std::move(candidate);
                } else {
                    hi = mid - 1;
                }
            }
            kept = lo;
        }
        if (kept == 0) {
            return;
        }
        strips->swap(best.strips);
        *rows = best.rows;
        _inFlight = best.inFlight;
        _overlapped = best.overlapped;
        for (std::size_t k = 0; k < kept; ++k) {
            Slot& slot = _slots[ranked[k].second];
            slot.download = true;
            slot.hostOnly = true;
            slot.downloadAt = std::max(0, std::max(slot.producer, slot.lastRead));
        }
    } // planHostDownloads

    // Whether the member's output is one renderRoI would cache under its own key, rather than a pass-through or
    // an output another member of the region owns.
    bool isCachedOutput(int m) const
    {
        const Member& member = _members[m];
        if (member.identity || (member.outSlot < 0)) {
            return false;
        }
        const FrameGraph::Task& task = _graph.tasks[member.task];
        const Slot& slot = _slots[member.outSlot];

        return task.sharesCachedOutput && !task.isIdentity && !slot.pinned && (slot.producer == m);
    }

    // The key renderRoI looks the member's output up by, whichever tier it is cached in.
    ImageKey cacheKeyOf(const Member& member,
                        const Slot& slot) const
    {
        const FrameGraph::Task& task = _graph.tasks[member.task];
        const NodePtr& node = task.key.node;
        const EffectInstancePtr& effect = _taskEffects[_position[member.task]];
        const ParallelRenderArgsPtr frameArgs = _context->getArgs(NodeCtxKey(node, task.key.contextKey));
        const bool draft = node->isDraftModeUsed() && frameArgs && frameArgs->draftMode;

        return effect->outputCacheKey(task.nodeHash, task.cacheKeyHasTime, task.key.time, task.key.view, draft, task.cacheMipmapLevel)
            .forEntry(slot.layout.mipmapLevel, member.plane, eImageBitDepthFloat);
    }

    // Marks the header as that of a fully rendered cache entry of the member's output, charged the device time of its
    // task. A device without timestamp queries measures nothing, and an entry costing nothing would be demoted as a
    // drop and ranked below every other.
    void stampCacheHeader(CacheEntryHeader& header,
                          const Member& member,
                          const Slot& slot,
                          const ImageKey& key) const
    {
        const NodePtr& node = _graph.tasks[member.task].key.node;
        const AbortableRenderInfoPtr& abortInfo = _context->getAbortInfo();
        const std::uint64_t renderSequence = abortInfo ? abortInfo->getRenderSequence() : 0;
        const bool timed = _report && (_report->memberNs.size() == _region.members.size());
        header.key = std::make_shared<const ImageKey>(key);
        header.bounds = slot.layout.bounds;
        header.bitmap.initialize(slot.layout.bounds);
        if (slot.cachedPart) {
            const RectI cachedPart = slot.cachedBitmap.getBounds().intersect(slot.layout.bounds);
            if (!cachedPart.isNull()) {
                header.bitmap.copyBitmapPortion(cachedPart, slot.cachedBitmap);
            }
            header.bitmap.markForRendered(renderRectOf(member));
        } else {
            header.bitmap.setTo1();
        }
        const double area = (double)slot.layout.bounds.area();
        const long long ownNs = timed ? _report->memberNs[_position[member.task]] : 0;
        const CacheRetentionSignalsPtr retention = node->getRetentionSignals();
        if (ownNs > 0) {
            // A grown entry's own time covers only the part it rendered, so the cost the entry had is kept under it.
            const float measured = CacheEviction::costAfterRender(0.f, (double)ownNs, area, area);
            header.recomputeCostNs.store(slot.cachedPart ? slot.cachedCostNs + measured : measured);
            if (retention) {
                retention->rememberCost(header.recomputeCostNs.load());
            }
        } else {
            header.recomputeCostNs.store(expectedCostNs(member));
        }
        if (retention) {
            CacheRetention::noteStored(header, retention, renderSequence);
        }
    }

    // A RAM image of the slot's layout that the host tier will hold under the member's cache key, so that it needs no
    // copy; null when it cannot be allocated.
    ImagePtr newHostEntryImage(const CacheDeviceHost& host,
                               const Member& member,
                               const Slot& slot) const
    {
        const GpuImageLayout& layout = slot.layout;
        if (layout.pixelBytes() == 0) {
            return ImagePtr();
        }
        host.makeHostRoom(layout.pixelBytes());
        try {
            const ImageParamsPtr params = Image::makeParams(layout.rod, layout.bounds, layout.par, layout.mipmapLevel, false,
                                                            layout.layer, eImageBitDepthFloat, layout.fielding, eStorageModeRAM);
            const ImagePtr image = std::make_shared<Image>(cacheKeyOf(member, slot), params, host.deviceHostCache());
            image->allocateMemory();

            return image;
        } catch (const std::bad_alloc&) {
            return ImagePtr();
        }
    }

    /**
     * @brief Hands the host tier the images read back for it, unless the key was cached meanwhile or the cache was
     * cleared since they were allocated.
     **/
    void admitToHostTier()
    {
        const CacheDeviceHost* host = appPTR ? appPTR->getNodeCacheHost() : nullptr;
        if (!host) {
            return;
        }
        int admitted = 0;
        for (Slot& slot : _slots) {
            if (!slot.admitHost || !slot.downloaded || (slot.producer < 0)) {
                continue;
            }
            const Member& member = _members[slot.producer];
            const ImagePtr& image = slot.downloaded;
            stampCacheHeader(*image->getEntryHeader(), member, slot, image->getKey());
            if (host->adoptFromDevice(image, _hostGeneration)) {
                ++admitted;
            }
        }
        if (_report) {
            _report->admittedToHost = admitted;
        }
    }

    // The cost the device tier would first score the member's output by: its node's last measured one.
    float expectedCostNs(const Member& member) const
    {
        const NodePtr& node = _graph.tasks[member.task].key.node;
        const CacheRetentionSignalsPtr retention = node ? node->getRetentionSignals() : CacheRetentionSignalsPtr();
        const float remembered = retention ? retention->rememberedCostNs() : 0.f;

        return (remembered > 0.f) ? remembered : CacheEviction::kUnmeasuredCostNs;
    }

    /**
     * @brief Marks for the device tier the outputs of the admitted members, the most expensive per byte first, while
     * the run's peak with them kept to its end stays under the strip budget, and while the run's peak without them
     * plus what they hold after it does too, so that a repeat of the run still fits beside them. An output another
     * region or the viewer keeps on the device costs neither. A downloaded output is one only where download and
     * compute share a queue family: elsewhere the download leaves the range to the transfer family, and compute may
     * not read it again.
     **/
    void choosePublished(const GpuStripGraph& graph,
                         const GpuStripLimits& limits)
    {
        GpuStripGraph held = graph;
        std::vector<RectI> rects;
        for (const GpuStripSlot& slot : held.images) {
            rects.push_back(slot.bounds);
        }
        const std::uint64_t basePeak = gpuStripCost(held, rects, limits).peakBytes;
        _wholePeakBytes = basePeak;
        _plannedPeakBytes = basePeak;
        if (!appPTR || !appPTR->getDeviceCacheTier()) {
            return;
        }
        const gpu::GpuDevice& device = _runtime.device();
        const gpu::QueueKind recordQueue = _raster ? gpu::QueueKind::Graphics : gpu::QueueKind::Compute;
        const bool downloadsStayReadable = device.queueFamily(gpu::QueueKind::Download) == device.queueFamily(recordQueue);
        std::vector<std::pair<double, int>> candidates;
        for (std::size_t m = 0; m < _members.size(); ++m) {
            if (!isCachedOutput((int)m)) {
                continue;
            }
            const Member& member = _members[m];
            const Slot& slot = _slots[member.outSlot];
            if (slot.download && !downloadsStayReadable) {
                continue;
            }
            const double bytes = (double)std::max<std::size_t>(1, slot.layout.deviceBytes());
            // Unpublished, a grown output would leave the tier holding the smaller entry it replaced.
            const double rank = slot.cachedPart ? std::numeric_limits<double>::infinity() : (double)expectedCostNs(member) / bytes;
            candidates.push_back(std::make_pair(rank, member.outSlot));
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const std::pair<double, int>& a, const std::pair<double, int>& b) {
            return a.first > b.first;
        });

        std::uint64_t keptAfter = 0;
        for (const std::pair<double, int>& candidate : candidates) {
            const Slot& slot = _slots[candidate.second];
            const bool keptAnyway = slot.keep && !slot.download;
            const std::uint64_t after = keptAnyway ? 0 : limits.allocationBytes(slot.layout.deviceBytes());
            held.images[candidate.second].held = true;
            const std::uint64_t peak = gpuStripCost(held, rects, limits).peakBytes;
            if ((peak > limits.budgetBytes) || (basePeak + keptAfter + after > limits.budgetBytes)) {
                held.images[candidate.second].held = false;
                continue;
            }
            keptAfter += after;
            _slots[candidate.second].publish = true;
            _plannedPeakBytes = peak;
        }
    }

    static std::size_t rowBytes(const Slot& slot)
    {
        return (std::size_t)std::max(0, slot.layout.bounds.width()) * (std::size_t)std::max(0, slot.layout.nComps()) * sizeof(float);
    }

    static GpuImageView stripView(gpu::GpuBuffer* buffer,
                                  const Slot& slot,
                                  const RectI& rect)
    {
        GpuImageView view;

        view.buffer = buffer;
        view.byteOffset = 0;
        view.bounds = rect;
        view.rowStrideFloats = rect.width() * slot.layout.nComps();
        view.nComps = slot.layout.nComps();

        return view;
    }

    // The read accesses of the inputs uploaded from RAM, by slot, and the RAM images the strips' interiors land in.
    bool prepareStripImages(std::vector<std::shared_ptr<Image::ReadAccess>>* sources)
    {
        sources->assign(_slots.size(), std::shared_ptr<Image::ReadAccess>());
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (slot.source) {
                (*sources)[s] = std::make_shared<Image::ReadAccess>(slot.source.get());
            }
        }
        if (_report) {
            _report->memberNs.assign(_members.size(), 0);
        }

        return true;
    }

    // Once every strip has landed: the outputs are whole in RAM.
    bool finishStripImages()
    {
        for (Slot& slot : _slots) {
            if (!slot.download) {
                continue;
            }
            if (slot.pinned) {
                if (!downloadPinned(slot)) {
                    return false;
                }
                continue;
            }
            slot.downloadAccess.reset();
            slot.downloaded = slot.downloadImage;
            slot.downloadImage.reset();
        }

        return true;
    }

    EffectInstance::RenderRoIRetCode recordStrips(const std::vector<GpuStrip>& strips)
    {
        std::vector<std::shared_ptr<Image::ReadAccess>> sources;

        if (!prepareStripImages(&sources) || !timeTransfersForProfile(strips.size())) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        for (std::size_t index = 0; index < strips.size(); ++index) {
            const GpuStrip& strip = strips[index];
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            if (!uploadStrip(strips, index, sources)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            const EffectInstance::RenderRoIRetCode recorded = recordStrip(strip, (int)index);
            if (recorded != EffectInstance::eRenderRoIRetCodeOk) {
                return recorded;
            }
            if (!downloadStrip(strips, index)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            for (Slot& slot : _slots) {
                if (!slot.pinned) {
                    slot.handle = gpu::GpuBufferHandle();
                    slot.view = GpuImageView();
                }
                slot.released = false;
            }
        }

        if (!finishStripImages()) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        noteTransferTimes(strips.size());

        return EffectInstance::eRenderRoIRetCodeOk;
    } // recordStrips

    // Pipelined, the uploads are left in flight for the strip's compute to wait on, and the compute queue's half of
    // their ownership transfer is left to the strip's command buffer.
    bool uploadStrip(const std::vector<GpuStrip>& strips,
                     std::size_t index,
                     const std::vector<std::shared_ptr<Image::ReadAccess>>& sources,
                     StripInFlight* flight = nullptr,
                     std::vector<gpu::TimelineValue>* pending = nullptr)
    {
        const GpuStrip& strip = strips[index];
        _busy.release();
        const Clock::time_point begin = Clock::now();
        std::vector<gpu::TimelineValue> uploads;

        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            const RectI& rect = strip.rects[s];
            if (!slot.source || rect.isNull()) {
                continue;
            }
            const std::size_t bytes = rowBytes(slot) * (std::size_t)rect.height();
            if (!acquireBuffer(bytes, slot.externalTask, &slot.handle)) {
                drainUploads(uploads);

                return false;
            }
            const unsigned char* data = sources[s]->pixelAt(slot.layout.bounds.x1, rect.y1);
            if (!data) {
                drainUploads(uploads);

                return fail(taskAt(slot.externalTask).key.node, "its image has no pixels");
            }
            gpu::StreamOptions options;
            options.handoff = flight ? gpu::ComputeHandoff::Record : gpu::ComputeHandoff::Submit;
            options.family = handoffFamily();
            if (_queries && (_uploadQuery[s] >= 0)) {
                options.timestampPool = _queries;
                options.timestampQuery = queryOf(index, _uploadQuery[s]);
            }
            gpu::TransferPath path = gpu::TransferPath::Staging;
            options.path = &path;
            options.cacheImport = mayCacheImport(data, bytes);
            gpu::TimelineValue done;
            // upload() only reads the host range.
            const gpu::GpuStatus status = _runtime.upload({ const_cast<unsigned char*>(data), bytes }, slot.handle.buffer(), 0, done, options);
            if (!status) {
                drainUploads(uploads);

                return failGpu(slot.externalTask, "upload failed", status);
            }
            notePath(path, true);
            noteTransferRecord(true, bytes, (int)index, slot.layout.nComps(), path, index * _slots.size() + s);
            if (flight) {
                flight->transfers.push_back(done);
                pending->push_back(done);
            } else {
                uploads.push_back(done);
            }
            slot.view = stripView(&slot.handle.buffer(), slot, rect);
            if (_stats) {
                _stats->noteUpload(bytes);
            }
            if (_report) {
                _report->uploadBytes += bytes;
            }
        }
        if (flight) {
            return true;
        }
        for (const gpu::TimelineValue& done : uploads) {
            const gpu::GpuStatus status = _runtime.wait(done);
            if (!status) {
                drainUploads(uploads);

                return failGpu(-1, "upload failed", status);
            }
        }
        if (_report) {
            _report->uploadMs += msBetween(begin, Clock::now());
        }

        return true;
    } // uploadStrip

    // With a stamp pool, the k-th member recorded writes query firstStamp + k once it is done.
    EffectInstance::RenderRoIRetCode recordStripMembers(const GpuStrip& strip,
                                                        gpu::GpuRecordContext& recorder,
                                                        std::vector<int>* segment,
                                                        VkQueryPool stampPool,
                                                        std::uint32_t firstStamp)
    {
        for (std::size_t i = 0; i < _members.size(); ++i) {
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            Member& member = _members[i];
            if (member.identity || strip.rects[member.outSlot].isNull()) {
                continue;
            }
            const RectI& outRect = strip.rects[member.outSlot];
            const int targetSlot = (member.fullSlot >= 0) ? member.fullSlot : member.outSlot;
            const RectI& rect = strip.rects[targetSlot];
            if (rect.isNull()) {
                fail(member.task, "a strip of its full-scale render is empty");

                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            if (!segment->empty()) {
                recorder.computeBarrier();
            }
            const Clock::time_point recordBegin = Clock::now();
            Slot& out = _slots[member.outSlot];
            if (!acquireBuffer(rowBytes(out) * (std::size_t)outRect.height(), member.task, &out.handle)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            out.view = stripView(&out.handle.buffer(), out, outRect);
            Slot& target = _slots[targetSlot];
            if (member.fullSlot >= 0) {
                if (!acquireBuffer(rowBytes(target) * (std::size_t)rect.height(), member.task, &target.handle)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
                target.view = stripView(&target.handle.buffer(), target, rect);
            }

            GpuRenderArgs args(recorder);
            args.query = member.query;
            args.outputRect = rect;
            args.refinement = refinementOf(member);
            args.prepared = member.prepared;
            std::vector<GpuResultCheck> resultChecks;
            args.resultChecks = &resultChecks;
            if (!setInputs(member, &args)) {
                fail(member.task, "a strip of its input is not on the device");

                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            args.output = target.view;
            StatusEnum status = eStatusFailed;
            try {
                const ContextFrameArgsScope contextScope(member.contextArgs ? member.effect->shared_from_this() : EffectInstancePtr(), member.contextArgs);
                status = member.effect->renderGpu(args);
            } catch (const std::exception& e) {
                fail(member.task, std::string("recording threw: ") + e.what());
            } catch (...) {
                fail(member.task, "recording threw");
            }
            if (_report) {
                _report->recordMs += msBetween(recordBegin, Clock::now());
            }
            if (status != eStatusOK) {
                failRecording(member.task, recorder);

                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            if (!recordResultChecks(member.task, resultChecks, recorder)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            if ((member.fullSlot >= 0) && !recordFullScaleDownscale(member, recorder, outRect)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            if (stampPool) {
                recorder.writeTimestamp(stampPool, firstStamp + (std::uint32_t)segment->size());
            }
            segment->push_back((int)i);
            releaseStripSlotsReadLastBy((int)i);
        }

        return EffectInstance::eRenderRoIRetCodeOk;
    } // recordStripMembers

    int firstMemberTask() const
    {
        return _members.empty() ? -1 : _members.front().task;
    }

    EffectInstance::RenderRoIRetCode recordStrip(const GpuStrip& strip,
                                                 int stripIndex)
    {
        std::unique_ptr<gpu::GpuRecordContext> recorder;
        std::vector<int> segment;

        const gpu::GpuStatus status = newRecordContext(recorder);
        if (!status) {
            failGpu(firstMemberTask(), "cannot record device work", status);

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        const Clock::time_point segmentBegin = Clock::now();
        beginTimedSegment(*recorder);
        const EffectInstance::RenderRoIRetCode recorded = recordStripMembers(strip, *recorder, &segment, _segmentTimed ? _segmentQueries : VK_NULL_HANDLE, 1);
        if (recorded != EffectInstance::eRenderRoIRetCodeOk) {
            return recorded;
        }
        if (!submit(&recorder, segment, segmentBegin, strip, stripIndex)) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }

        return EffectInstance::eRenderRoIRetCodeOk;
    } // recordStrip

    // As releaseSlotsReadLastBy(), except that a device image of another region stays pinned for the next strips.
    void releaseStripSlotsReadLastBy(int position)
    {
        for (Slot& slot : _slots) {
            if (slot.released || slot.pinned || slot.keep || slot.download || (slot.lastRead != position)) {
                continue;
            }
            slot.released = true;
            if (slot.handle) {
                _spare.push_back(slot.handle);
                slot.handle = gpu::GpuBufferHandle();
            }
            slot.view = GpuImageView();
        }
    }

    // The row offset and the bytes of the interior of slot s that strip downloads; 0 bytes when it downloads none.
    std::pair<VkDeviceSize, std::size_t> interiorRange(const GpuStrip& strip,
                                                       std::size_t s) const
    {
        const Slot& slot = _slots[s];
        const RectI& interior = strip.interiors[s];
        if (!slot.download || slot.pinned || interior.isNull()) {
            return std::make_pair(VkDeviceSize(0), std::size_t(0));
        }
        const std::size_t lineBytes = rowBytes(slot);

        return std::make_pair((VkDeviceSize)lineBytes * (VkDeviceSize)(interior.y1 - strip.rects[s].y1), lineBytes * (std::size_t)interior.height());
    }

    // Pipelined, each range must match the one submitStrip released to the transfer family exactly.
    bool downloadStrip(const std::vector<GpuStrip>& strips,
                       std::size_t index,
                       StripInFlight* flight = nullptr)
    {
        const GpuStrip& strip = strips[index];
        awaitPreparedDownloads(index);
        const Clock::time_point begin = Clock::now();
        std::vector<gpu::TimelineValue> downloads;

        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            const std::pair<VkDeviceSize, std::size_t> range = interiorRange(strip, s);
            if (range.second == 0) {
                continue;
            }
            const int producerTask = (slot.producer >= 0) ? _members[slot.producer].task : slot.externalTask;
            const gpu::GpuBufferHandle& handle = flight ? flight->handles[s] : slot.handle;
            if (!handle || (range.first + range.second > (std::size_t)handle.size())) {
                drainUploads(downloads);

                return fail(producerTask, "the strip was not rendered on the device");
            }
            unsigned char* data = slot.downloadAccess->pixelAt(slot.layout.bounds.x1, strip.interiors[s].y1);
            if (!data) {
                drainUploads(downloads);

                return fail(producerTask, "the downloaded image has no pixels");
            }
            gpu::StreamOptions options;
            options.handoff = flight ? gpu::ComputeHandoff::Record : gpu::ComputeHandoff::Submit;
            options.family = handoffFamily();
            if (flight) {
                options.waits = std::span<const gpu::TimelineValue>(&flight->computeDone, 1);
            }
            if (_queries && (_downloadQuery[s] >= 0)) {
                options.timestampPool = _queries;
                options.timestampQuery = queryOf(index, _downloadQuery[s]);
            }
            gpu::TransferPath path = gpu::TransferPath::Staging;
            options.path = &path;
            options.cacheImport = mayCacheImport(data, range.second);
            gpu::TimelineValue done;
            const gpu::GpuStatus status = _runtime.download(handle.buffer(), range.first, { data, range.second }, done, options);
            if (!status) {
                drainUploads(downloads);

                return failGpu(producerTask, "download failed", status);
            }
            notePath(path, false);
            noteTransferRecord(false, range.second, (int)index, slot.layout.nComps(), path, index * _slots.size() + s);
            if (flight) {
                flight->transfers.push_back(done);
            } else {
                downloads.push_back(done);
            }
            if (_stats) {
                _stats->noteDownload(range.second);
            }
            if (_report) {
                _report->downloadBytes += range.second;
            }
        }
        if (flight) {
            flight->downloadsIssued = true;

            return true;
        }
        for (const gpu::TimelineValue& done : downloads) {
            const gpu::GpuStatus status = _runtime.wait(done);
            if (!status) {
                drainUploads(downloads);

                return failGpu(-1, "download failed", status);
            }
        }
        if (_report) {
            _report->downloadMs += msBetween(begin, Clock::now());
        }

        return true;
    } // downloadStrip

    bool pipelineAllowed() const
    {
        const gpu::GpuDeviceInfo& info = _runtime.device().info();

        // gpuStripPipeliningAllowed() reasons about the transfer and compute queues, not the graphics queue.
        return _allowPipeline && !_raster && gpuStripPipeliningAllowed(info.pushDescriptor, info.transferSharesComputeQueue);
    }

    std::uint32_t queryOf(std::size_t strip,
                          int pair) const
    {
        return (std::uint32_t)(strip * _queriesPerStrip) + (std::uint32_t)pair * 2;
    }

    bool startPipeline(std::size_t nStrips)
    {
        gpu::GpuDevice& device = _runtime.device();
        const gpu::GpuStatus status = _runtime.note(device.createTimelineSemaphore(0, _computeTimeline));
        if (!status) {
            _computeTimeline = VK_NULL_HANDLE;

            return failGpu(firstMemberTask(), "cannot create the strips' timeline", status);
        }

        return createQueries(nStrips, true);
    } // startPipeline

    /**
     * @brief Makes the pool that times, per strip, the copy of each slot uploaded or downloaded, and with timeMembers
     * the strip's compute, the end of its acquires and each member it records. A region run whole is one strip. A
     * device that cannot time both its queues, or a query pool that cannot be made, leaves the region untimed rather
     * than failing it.
     **/
    bool createQueries(std::size_t nStrips,
                       bool timeMembers)
    {
        gpu::GpuDevice& device = _runtime.device();
        if (!_runtime.transfer().timestampsSupported(handoffFamily())) {
            return true;
        }
        int pairs = 1;
        _uploadQuery.assign(_slots.size(), -1);
        _downloadQuery.assign(_slots.size(), -1);
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            if (_slots[s].source) {
                _uploadQuery[s] = pairs++;
            }
            if (_slots[s].download && !_slots[s].pinned) {
                _downloadQuery[s] = pairs++;
            }
        }
        if ((pairs == 1) && !timeMembers) {
            return true;
        }
        std::uint32_t recorded = 0;
        for (const Member& member : _members) {
            recorded += (member.identity || !timeMembers) ? 0 : 1;
        }
        _acquiredStamp = (std::uint32_t)pairs * 2;
        _memberStamp0 = _acquiredStamp + (timeMembers ? 1 : 0);
        _queriesPerStrip = _memberStamp0 + recorded;
        VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = (std::uint32_t)nStrips * _queriesPerStrip;
        if (vkCreateQueryPool(device.device(), &info, nullptr, &_queries) != VK_SUCCESS) {
            _queries = VK_NULL_HANDLE;

            return true;
        }
        gpu::GpuStatus resetStatus;
        if (device.info().hostQueryReset) {
            vkResetQueryPool(device.device(), _queries, 0, info.queryCount);
        } else {
            // The queries are written from both queues, so without host resets they are reset on the device, and
            // waited for, before any strip starts.
            std::unique_ptr<gpu::GpuRecordContext> reset;
            resetStatus = newRecordContext(reset);
            if (resetStatus) {
                reset->resetQueries(_queries, 0, info.queryCount);
                resetStatus = _runtime.note(reset->submitAndWait(30'000'000'000ull, stopWhenAborted()));
            }
        }
        if (noteStopped(resetStatus)) {
            return false;
        }
        if (!resetStatus) {
            if (_runtime.isLost()) {
                return failGpu(firstMemberTask(), "cannot reset the strips' timestamps", resetStatus);
            }
            const VkDevice vk = device.device();
            device.destroyWhenRetired([vk, pool = _queries]() { vkDestroyQueryPool(vk, pool, nullptr); });
            _queries = VK_NULL_HANDLE;

            return true;
        }
        if (_report && _report->recordTransfers) {
            _uploadRecordOf.assign(nStrips * _slots.size(), -1);
            _downloadRecordOf.assign(nStrips * _slots.size(), -1);
        }

        return true;
    } // createQueries

    // flight takes over the buffers the strip used, which stay out of reach of later strips until retireStrip sees
    // its device work done.
    EffectInstance::RenderRoIRetCode submitStrip(const GpuStrip& strip,
                                                 StripInFlight* flight,
                                                 const std::vector<gpu::TimelineValue>& uploads)
    {
        const gpu::GpuStatus created = newRecordContext(flight->recorder);
        if (!created) {
            failGpu(firstMemberTask(), "cannot record device work", created);

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        gpu::GpuRecordContext& recorder = *flight->recorder;
        const gpu::GpuTransfer& transfer = _runtime.transfer();
        if (_queries) {
            recorder.writeTimestamp(_queries, queryOf(flight->index, 0));
        }
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            const Slot& slot = _slots[s];
            if (slot.source && !strip.rects[s].isNull() && slot.handle) {
                recorder.acquireFromTransfer(transfer, slot.handle.buffer(), 0, rowBytes(slot) * (std::size_t)strip.rects[s].height());
            }
        }
        if (_queries) {
            recorder.writeTimestamp(_queries, (std::uint32_t)(flight->index * _queriesPerStrip) + _acquiredStamp);
        }
        const EffectInstance::RenderRoIRetCode recorded = recordStripMembers(strip, recorder, &_stripSegments[flight->index], _queries,
                                                                             (std::uint32_t)(flight->index * _queriesPerStrip) + _memberStamp0);
        if (recorded != EffectInstance::eRenderRoIRetCodeOk) {
            return recorded;
        }
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            const std::pair<VkDeviceSize, std::size_t> range = interiorRange(strip, s);
            if ((range.second > 0) && _slots[s].handle) {
                recorder.releaseToTransfer(transfer, _slots[s].handle.buffer(), range.first, range.second);
            }
        }
        if (_queries) {
            recorder.writeTimestamp(_queries, queryOf(flight->index, 0) + 1);
        }
        const gpu::TimelineValue done { _computeTimeline, ++_computeValue };
        const Clock::time_point submitBegin = Clock::now();
        const gpu::GpuStatus status = _runtime.note(recorder.submit(uploads, done, stopWhenAborted()));
        if (_report) {
            _report->submitWaitMs += msBetween(submitBegin, Clock::now());
        }
        if (noteStopped(status)) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        if (!status) {
            failGpu(firstMemberTask(), "the device work failed", status);

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        noteRanOnDevice(_stripSegments[flight->index]);
        flight->computeDone = done;

        flight->handles.assign(_slots.size(), gpu::GpuBufferHandle());
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (!slot.pinned) {
                flight->handles[s] = slot.handle;
                slot.handle = gpu::GpuBufferHandle();
                slot.view = GpuImageView();
            }
            slot.released = false;
        }
        flight->spare.swap(_spare);
        _spare.clear();

        return EffectInstance::eRenderRoIRetCodeOk;
    } // submitStrip

    bool retireStrip(const std::vector<GpuStrip>& strips)
    {
        StripInFlight& flight = _inFlightStrips.front();

        if (!flight.downloadsIssued && !downloadStrip(strips, flight.index, &flight)) {
            return false;
        }
        const Clock::time_point waitBegin = Clock::now();
        gpu::GpuStatus status = _runtime.wait(flight.computeDone);
        if (_report) {
            _report->submitWaitMs += msBetween(waitBegin, Clock::now());
        }
        for (std::size_t t = 0; status && (t < flight.transfers.size()); ++t) {
            status = _runtime.wait(flight.transfers[t]);
        }
        if (!status) {
            return failGpu(firstMemberTask(), "the strip failed on the device", status);
        }
        for (gpu::GpuBufferHandle& handle : flight.handles) {
            if (handle) {
                _recycled.push_back(handle);
            }
        }
        for (gpu::GpuBufferHandle& handle : flight.spare) {
            _recycled.push_back(handle);
        }
        _inFlightStrips.pop_front();

        return true;
    }

    /**
     * @brief Runs the strips as a pipeline of _inFlight strips at most: strip k's compute waits on its uploads on the
     * device, strip k+1 uploads while it runs, and strip k's downloads are issued once strip k+1 is submitted, so the
     * compute queue always has the next strip queued behind the one it runs. The host waits only to reuse the buffers
     * of the oldest strip.
     **/
    EffectInstance::RenderRoIRetCode pipelineStrips(const std::vector<GpuStrip>& strips)
    {
        std::vector<std::shared_ptr<Image::ReadAccess>> sources;

        _pipelineBegin = Clock::now();
        _stripSegments.assign(strips.size(), std::vector<int>());
        if (!prepareStripImages(&sources) || !startPipeline(strips.size())) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        for (std::size_t k = 0; k < strips.size(); ++k) {
            if (isAborted()) {
                return EffectInstance::eRenderRoIRetCodeAborted;
            }
            while ((int)_inFlightStrips.size() >= _inFlight) {
                if (!retireStrip(strips)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
            }
            _inFlightStrips.emplace_back();
            StripInFlight& flight = _inFlightStrips.back();
            flight.index = k;
            std::vector<gpu::TimelineValue> uploads;
            if (!uploadStrip(strips, k, sources, &flight, &uploads)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            const EffectInstance::RenderRoIRetCode submitted = submitStrip(strips[k], &flight, uploads);
            if (submitted != EffectInstance::eRenderRoIRetCodeOk) {
                return submitted;
            }
            notePeak();
            gpuStripSubmitted(k);
            if (_inFlightStrips.size() >= 2) {
                StripInFlight& previous = _inFlightStrips[_inFlightStrips.size() - 2];
                if (!previous.downloadsIssued && !downloadStrip(strips, previous.index, &previous)) {
                    return EffectInstance::eRenderRoIRetCodeFailed;
                }
            }
        }
        while (!_inFlightStrips.empty()) {
            if (!retireStrip(strips)) {
                return EffectInstance::eRenderRoIRetCodeFailed;
            }
        }
        _recycled.clear();
        if (!finishStripImages()) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        notePipelineTimes(strips);

        return EffectInstance::eRenderRoIRetCodeOk;
    } // pipelineStrips

    // Without timestamps, the region's wall time stands for its compute, which over-charges its members.
    void notePipelineTimes(const std::vector<GpuStrip>& strips)
    {
        if (!_report) {
            return;
        }
        const std::size_t nStrips = strips.size();
        std::vector<long long> stripNs(nStrips, 0);
        std::vector<bool> stripMeasured(nStrips, false);
        if (_queries) {
            const std::uint32_t count = (std::uint32_t)nStrips * _queriesPerStrip;
            std::vector<std::uint64_t> results((std::size_t)count * 2, 0);
            vkGetQueryPoolResults(_runtime.device().device(), _queries, 0, count, results.size() * sizeof(std::uint64_t), results.data(), 2 * sizeof(std::uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            const double nsPerTick = _runtime.transfer().timestampPeriodNs();
            const auto pairOf = [&](std::size_t strip, int pair, std::pair<std::uint64_t, std::uint64_t>* interval) {
                const std::size_t q = queryOf(strip, pair);
                if ((results[q * 2 + 1] == 0) || (results[q * 2 + 3] == 0) || (results[q * 2 + 2] < results[q * 2])) {
                    return false;
                }
                *interval = std::make_pair(results[q * 2], results[q * 2 + 2]);

                return true;
            };
            const auto msOf = [nsPerTick](std::uint64_t ticks) {
                return (double)ticks * nsPerTick * 1e-6;
            };
            GpuMemberTiming::Intervals compute;
            GpuMemberTiming::Intervals transfers;
            std::uint64_t uploadTicks = 0;
            std::uint64_t downloadTicks = 0;
            for (std::size_t k = 0; k < nStrips; ++k) {
                std::pair<std::uint64_t, std::uint64_t> interval;
                if (pairOf(k, 0, &interval)) {
                    compute.push_back(interval);
                    stripNs[k] = (long long)((double)(interval.second - interval.first) * nsPerTick);
                    stripMeasured[k] = measureStripMembers(strips[k], k, results, interval, nsPerTick);
                }
                for (std::size_t s = 0; s < _slots.size(); ++s) {
                    if ((_uploadQuery[s] >= 0) && _slots[s].source && !strips[k].rects[s].isNull()) {
                        if (pairOf(k, _uploadQuery[s], &interval)) {
                            transfers.push_back(interval);
                            uploadTicks += interval.second - interval.first;
                        }
                    }
                    if ((_downloadQuery[s] >= 0) && (interiorRange(strips[k], s).second != 0)) {
                        if (pairOf(k, _downloadQuery[s], &interval)) {
                            transfers.push_back(interval);
                            downloadTicks += interval.second - interval.first;
                        }
                    }
                }
            }
            const GpuMemberTiming::Intervals computeBusy = GpuMemberTiming::unionOf(compute);
            const GpuMemberTiming::Intervals transferBusy = GpuMemberTiming::unionOf(transfers);
            const std::uint64_t hidden = GpuMemberTiming::overlapOf(transferBusy, computeBusy);
            _report->uploadMs = msOf(uploadTicks);
            _report->downloadMs = msOf(downloadTicks);
            _report->kernelMs = msOf(GpuMemberTiming::lengthOf(computeBusy));
            _report->transferHiddenMs = msOf(hidden);
            _report->transferExposedMs = msOf(GpuMemberTiming::lengthOf(transferBusy) - hidden);
            noteTransferTimes(nStrips);
        } else {
            const long long ns = (long long)(msBetween(_pipelineBegin, Clock::now()) * 1e6);
            _report->kernelMs = (double)ns * 1e-6;
            for (std::size_t k = 0; k < nStrips; ++k) {
                stripNs[k] = ns / (long long)std::max<std::size_t>(1, nStrips);
            }
        }
        for (std::size_t k = 0; k < nStrips; ++k) {
            if (!stripMeasured[k]) {
                chargeEvenly(_stripSegments[k], stripNs[k]);
            }
        }
    } // notePipelineTimes

    /**
     * @brief Charges each member of strip k the device time from the timestamp before it, the one written once the
     * strip's acquires are done for the first, to its own, as results holds them with their availability, and the
     * report's ownership time the rest of the strip's interval: its acquires before the first member and its releases
     * after the last. Returns false, charging nothing, when one of them cannot be read.
     **/
    bool measureStripMembers(const GpuStrip& strip,
                             std::size_t k,
                             const std::vector<std::uint64_t>& results,
                             std::pair<std::uint64_t, std::uint64_t> interval,
                             double nsPerTick)
    {
        const std::vector<int>& segment = _stripSegments[k];
        const std::size_t base = k * _queriesPerStrip;
        std::vector<std::uint64_t> stamps;
        std::uint64_t previous = interval.first;
        for (std::size_t j = 0; j <= segment.size(); ++j) {
            const std::size_t q = base + ((j == 0) ? _acquiredStamp : _memberStamp0 + j - 1);
            if ((results[q * 2 + 1] == 0) || (results[q * 2] < previous)) {
                return false;
            }
            previous = results[q * 2];
            stamps.push_back(previous);
        }
        if (interval.second < previous) {
            return false;
        }
        for (std::size_t j = 0; j < segment.size(); ++j) {
            _report->memberNs[segment[j]] += (long long)((double)(stamps[j + 1] - stamps[j]) * nsPerTick);
        }
        _report->ownershipMs += (double)((stamps.front() - interval.first) + (interval.second - stamps.back())) * nsPerTick * 1e-6;
        noteMemberStamps(segment, stamps, &strip, (int)k);

        return true;
    }

    // The image of the task outside the region that member aliases, as the store holds it.
    bool findAliasedImage(const Member& member,
                          ImagePtr* image) const
    {
        const FrameGraph::Task& input = taskAt(member.externalTask);
        RectI pixelRoI = _graph.tasks[member.task].renderedRoI.intersect(input.renderedRoI);
        if (pixelRoI.isNull()) {
            pixelRoI = input.renderedRoI;
        }
        std::list<ImagePtr> images;
        if (!_store.find(input.key, std::list<ImageLayerDesc>(1, member.externalLayer), pixelRoI, &images) || images.empty() || !images.front()) {
            return false;
        }
        *image = images.front();

        return true;
    }

    AbortableRenderInfoPtr refinementOf(const Member& member) const
    {
        const AbortableRenderInfoPtr& abortInfo = _context->getAbortInfo();
        if (!abortInfo || !abortInfo->acceptsRefinement() || (member.outSlot < 0)) {
            return AbortableRenderInfoPtr();
        }

        return abortInfo;
    }

    // Each output task goes to the store as one entry holding all its planes.
    bool storeOutputs(std::map<ImageLayerDesc, ImagePtr>* rootPlanes)
    {
        _deviceImages.assign(_slots.size(), GpuDeviceImagePtr());
        _holderEvicts.assign(_slots.size(), std::function<void()>());
        std::vector<GpuDeviceImagePtr>& deviceImages = _deviceImages;
        std::vector<std::pair<ImageLayerDesc, int>> deviceRoots;

        for (const FrameGraph::Region::Output& output : _region.outputs) {
            const FrameGraph::Task& task = _graph.tasks[output.task];
            if (!output.isRoot && (output.externalConsumers <= 0)) {
                continue;
            }
            std::map<ImageLayerDesc, ImagePtr> ramPlanes;
            std::map<ImageLayerDesc, DeviceImagePtr> devicePlanes;
            std::vector<int> created;
            for (int m : _taskMembers[_position[output.task]]) {
                const Member& member = _members[m];
                if (member.outSlot < 0) {
                    ImagePtr image;
                    if (!findAliasedImage(member, &image)) {
                        return fail(output.task, "a plane it passes through is not in the frame store");
                    }
                    ramPlanes[member.plane] = image;
                    continue;
                }
                const int s = member.outSlot;
                Slot& slot = _slots[s];
                if (slot.downloaded) {
                    if (output.isRoot && slot.deviceRoot && _stats) {
                        _stats->incLegacyFallbacks("viewer handoff: strips");
                    }
                    ramPlanes[member.plane] = slot.downloaded;
                    continue;
                }
                if (output.isRoot) {
                    if (!slot.deviceRoot) {
                        return fail(output.task, "the root was not downloaded");
                    }
                    deviceRoots.push_back(std::make_pair(member.plane, s));
                    continue;
                }
                GpuDeviceImagePtr image = slot.pinned;
                if (!image) {
                    image = deviceImages[s] ? deviceImages[s] : GpuDeviceImage::create(_runtime, slot.handle, slot.layout, _stats);
                    if (!image) {
                        return fail(output.task, "cannot wrap its device image");
                    }
                    if (!deviceImages[s]) {
                        deviceImages[s] = image;
                        created.push_back(s);
                    }
                }
                devicePlanes[member.plane] = image;
            }
            if (!ramPlanes.empty() && !devicePlanes.empty()) {
                return fail(output.task, "its planes are split between RAM and the device");
            }
            if (output.isRoot) {
                if (rootPlanes) {
                    rootPlanes->insert(ramPlanes.begin(), ramPlanes.end());
                }
                continue;
            }
            if (!ramPlanes.empty()) {
                _store.put(task.key, ramPlanes, task.renderedRoI, output.externalConsumers);
                continue;
            }
            _store.putDevice(task.key, devicePlanes, task.renderedRoI, output.externalConsumers);
            const std::weak_ptr<FrameRenderContext> weakContext = _context;
            const std::weak_ptr<RenderStats> weakStats = _stats;
            const FrameStore::TaskKey key = task.key;
            const std::function<void()> evictFromStore = [weakContext, weakStats, key]() {
                const FrameRenderContextPtr context = weakContext.lock();
                if (context && (context->getStore().evictToRam(key) > 0)) {
                    if (const RenderStatsPtr stats = weakStats.lock()) {
                        stats->noteEviction();
                    }
                }
            };
            for (int s : created) {
                deviceImages[s]->setEvictable(evictFromStore);
                _holderEvicts[s] = evictFromStore;
            }
        }

        if (deviceRoots.empty()) {
            return true;
        }
        std::map<ImageLayerDesc, GpuDeviceImagePtr> rootDevicePlanes;
        for (const std::pair<ImageLayerDesc, int>& root : deviceRoots) {
            const int s = root.second;
            // A slot the store already holds is evicted through the store, which leaves the image its RAM copy too.
            GpuDeviceImagePtr image = deviceImages[s];
            if (!image) {
                image = GpuDeviceImage::create(_runtime, _slots[s].handle, _slots[s].layout, _stats);
                if (!image) {
                    return fail(_members[_slots[s].producer].task, "cannot wrap the root's device image");
                }
                deviceImages[s] = image;
                const std::weak_ptr<GpuDeviceImage> weakImage = image;
                const std::weak_ptr<RenderStats> weakStats = _stats;
                const std::function<void()> evictForViewer = [weakImage, weakStats]() {
                    const GpuDeviceImagePtr held = weakImage.lock();
                    // A root published to the device tier is moved to RAM by the tier first, which leaves nothing for
                    // evictToRam to do but still takes the root off the device.
                    if (held && (held->evictToRam() || (held->bytes() == 0))) {
                        if (const RenderStatsPtr stats = weakStats.lock()) {
                            stats->noteEviction();
                        }
                    }
                };
                image->setEvictable(evictForViewer);
                _holderEvicts[s] = evictForViewer;
            }
            rootDevicePlanes[root.first] = image;
        }
        _context->setRootDevicePlanes(std::move(rootDevicePlanes));

        return true;
    } // storeOutputs

    /**
     * @brief Caches the published slots in the device tier under the keys renderRoI looks the members' outputs up by,
     * at the device time reportTimesByTask() gave their task. One the store or the viewer also holds keeps their way
     * of evicting it, which runs once the tier has demoted or dropped it.
     **/
    void publishToDeviceTier()
    {
        const CacheDeviceTierPtr tier = appPTR ? appPTR->getDeviceCacheTier() : CacheDeviceTierPtr();
        if (!tier || (tier->runtime() != &_runtime)) {
            return;
        }
        int published = 0;
        for (std::size_t s = 0; s < _slots.size(); ++s) {
            Slot& slot = _slots[s];
            if (!slot.publish || (slot.producer < 0) || !slot.handle) {
                continue;
            }
            const Member& member = _members[slot.producer];
            GpuDeviceImagePtr image = (s < _deviceImages.size()) ? _deviceImages[s] : GpuDeviceImagePtr();
            if (!image) {
                image = GpuDeviceImage::create(_runtime, slot.handle, slot.layout, _stats);
            }
            if (!image) {
                continue;
            }
            const ImageKey key = cacheKeyOf(member, slot);
            const CacheEntryHeaderPtr header = std::make_shared<CacheEntryHeader>();
            stampCacheHeader(*header, member, slot, key);
            if (tier->insert(key, image, header, (s < _holderEvicts.size()) ? _holderEvicts[s] : std::function<void()>(),
                             _context->deviceTierGeneration())) {
                ++published;
            }
        }
        if (_report) {
            _report->publishedToDevice = published;
        }
    }

    // Region::members order, as RegionReport::memberNs is read: each task's planes are added up.
    void reportTimesByTask()
    {
        if (!_report || (_report->memberNs.size() != _members.size())) {
            return;
        }
        std::vector<long long> byTask(_region.members.size(), 0);
        for (std::size_t i = 0; i < _members.size(); ++i) {
            byTask[_position[_members[i].task]] += _report->memberNs[i];
        }
        _report->memberNs.swap(byTask);
    }

    void noteSuccess()
    {
        if (_report) {
            GpuTransferModel::session().observeTransfer((double)_report->uploadBytes, (double)ownDownloadBytes(), _report->uploadMs + _report->downloadMs);
        }
        std::vector<bool> rendered(_region.members.size(), false);
        for (const Member& member : _members) {
            if (!member.identity) {
                rendered[_position[member.task]] = true;
            }
        }
        if (_context) {
            for (std::size_t pos = 0; pos < _region.members.size(); ++pos) {
                if (rendered[pos]) {
                    _context->noteNodeRendered(_graph.tasks[_region.members[pos]].key.node.get());
                }
            }
        }
        if (!_stats) {
            return;
        }
        for (std::size_t pos = 0; pos < _region.members.size(); ++pos) {
            if (rendered[pos]) {
                _stats->noteGpuTaskRun(_graph.tasks[_region.members[pos]].key.node->getScriptName_mt_safe());
            }
        }
        _stats->noteGpuRegionRun();
        _stats->notePeakDeviceBytes(_peakDeviceBytes);
        if (_inFlight > 1) {
            _stats->noteGpuPipelinedRegion(_report ? _report->transferHiddenMs : 0., _report ? _report->transferExposedMs : 0.);
        }
    }

    // Every transfer issued must land before the host memory it reads or writes goes away.
    void drain()
    {
        if (_prepared) {
            _prepared->cancel();
            _prepared.reset();
        }
        // Waiting for a transfer fails at once after a loss, while an injected one leaves the device running it.
        if (_runtime.isLost()) {
            _runtime.device().drainQueues();
        }
        while (!_inFlightStrips.empty()) {
            StripInFlight& flight = _inFlightStrips.front();
            _runtime.wait(flight.computeDone);
            for (const gpu::TimelineValue& transfer : flight.transfers) {
                _runtime.wait(transfer);
            }
            _inFlightStrips.pop_front();
        }
        for (const gpu::TimelineValue& done : _uploadsDone) {
            _runtime.wait(done);
        }
        _uploadsDone.clear();
        _uploadAccesses.clear();
        for (const Segment& segment : _segments) {
            if (segment.submitted) {
                _runtime.wait(segment.done);
            }
        }
        // Their command buffers and the buffers released to _spare are done with only once the device is.
        _segments.clear();
        _spare.clear();
        _recycled.clear();
        for (Slot& slot : _slots) {
            slot.uploadTarget = gpu::GpuBufferHandle();
            slot.sourceAccess.reset();
            if (slot.downloadImage) {
                _runtime.wait(slot.downloadDone);
                slot.downloadDone = gpu::TimelineValue();
                slot.downloadAccess.reset();
                slot.downloadImage.reset();
            }
            if (slot.pinned) {
                slot.pinned->unpin();
                slot.pinned.reset();
            }
            if (slot.cachedPart) {
                slot.cachedPart->unpin();
                slot.cachedPart.reset();
                slot.cachedBuffer = nullptr;
            }
        }
        for (const GpuDeviceImagePtr& image : _unpinAfterSubmit) {
            image->unpin();
        }
        _unpinAfterSubmit.clear();
    }

    const FrameRenderContextPtr& _context;
    const FrameGraph& _graph;

    // The outputs the render continuation of the member at position _continuationMember of _region.members requested,
    // one per request, indexed after the graph's tasks by taskAt(); _continuationMember is -1 for none.
    std::vector<FrameGraph::Task> _continuationTasks;
    int _continuationMember = -1;
    const FrameGraph::Region& _region;
    gpu::GpuRuntime& _runtime;
    FrameStore& _store;
    const RenderStatsPtr _stats;
    RenderScheduler::RegionReport* _report;
    const int _forcedRows;
    const bool _allowPipeline;
    // Some member records draws, so every context of the region records on the graphics queue.
    bool _raster = false;
    int _stripRows = 0;
    int _inFlight = 1;
    bool _overlapped = false;

    // Narrowed each time the region turns out to run as strips, which record a grown output whole only.
    enum class DeviceGrowth {
        All,
        WithinRoI,
        None
    };

    DeviceGrowth _deviceGrowth = DeviceGrowth::All;

    // Index in Region::members of each member task, -1 for every other task.
    std::vector<int> _position;
    std::vector<Member> _members;

    // By index in Region::members: the members of the task's planes, in _members.
    std::vector<std::vector<int>> _taskMembers;
    // Indexed by region position: the effects the region renders, held for the whole run.
    std::vector<EffectInstancePtr> _taskEffects;
    std::vector<Slot> _slots;

    // Buffers no later member of the submission being recorded reads, reused before a new one is acquired.
    std::vector<gpu::GpuBufferHandle> _spare;
    std::vector<GpuDeviceImagePtr> _unpinAfterSubmit;

    // A region run whole: its segments, its uploads in flight and the RAM they read, from when it submits them.
    std::vector<Segment> _segments;
    std::vector<gpu::TimelineValue> _uploadsDone;
    std::vector<std::shared_ptr<Image::ReadAccess>> _uploadAccesses;
    Clock::time_point _uploadBegin;

    // Keeps the device busy from the start of the region until it submits its first copy.
    gpu::GpuBusyHold _busy;

    // The helper thread's job faulting in and importing the download images, until a download or drain() waits for it.
    std::shared_ptr<gpu::GpuImportJob> _prepared;
    // By strip: how many of _prepared's ranges its download waits for.
    std::vector<std::size_t> _stripPrepared;

    // Pipelined strips: those whose device work may still run, oldest first, and the buffers of those that landed.
    std::deque<StripInFlight> _inFlightStrips;
    std::vector<gpu::GpuBufferHandle> _recycled;
    VkSemaphore _computeTimeline = VK_NULL_HANDLE;
    std::uint64_t _computeValue = 0;
    long long _chainSubmitNs = 0;
    bool _stoppedByAbort = false;
    Clock::time_point _pipelineBegin;
    std::vector<std::vector<int>> _stripSegments;

    // Timestamps of the pipelined strips, when the device writes them on both queues, or, for the profile only, of
    // the copies of a region run whole or of serial strips. A strip's pairs are its compute, unwritten unless
    // pipelined, then those of the slots _uploadQuery and _downloadQuery number, -1 for a slot without one, then come
    // the single queries of its members when pipelined. _segmentQueries times the submissions of a region run whole or
    // of serial strips.
    VkQueryPool _queries = VK_NULL_HANDLE;
    VkQueryPool _segmentQueries = VK_NULL_HANDLE;
    std::uint32_t _segmentQueryCount = 0;
    bool _segmentTimed = false;
    std::uint32_t _queriesPerStrip = 0;

    // Pipelined, the query a strip writes once its acquires are done, then the first of those its members write, one
    // each in the order they are recorded.
    std::uint32_t _acquiredStamp = 0;
    std::uint32_t _memberStamp0 = 0;
    std::vector<int> _uploadQuery;
    std::vector<int> _downloadQuery;

    // Per strip and slot, the index in the report's uploads or downloads of the copy the pool times, -1 for none;
    // empty unless the profile is on and the pool was made.
    std::vector<int> _uploadRecordOf;
    std::vector<int> _downloadRecordOf;

    // Raw timestamps of each member's interval on each strip and of each timed copy, until reportIntervals() puts
    // them in the report from the earliest one.
    struct MemberStamps {
        int strip = -1;
        int member = 0;
        std::uint64_t begin = 0;
        std::uint64_t end = 0;
        unsigned long long pixels = 0;
    };
    struct TransferStamps {
        bool upload = true;
        std::size_t record = 0;
        std::uint64_t begin = 0;
        std::uint64_t end = 0;
    };
    std::vector<MemberStamps> _memberStamps;
    std::vector<TransferStamps> _transferStamps;

    std::size_t _peakDeviceBytes = 0;

    // The peaks gpuStripCost() gives the run whole without and with its published slots held, 0 for one run as strips.
    std::uint64_t _wholePeakBytes = 0;
    std::uint64_t _plannedPeakBytes = 0;

    // The host tier's generation when the download images were allocated.
    std::uint64_t _hostGeneration = 0;

    // By slot: the device image storeOutputs() made of it, and what makes the store or the viewer holding it evict it.
    std::vector<GpuDeviceImagePtr> _deviceImages;
    std::vector<std::function<void()>> _holderEvicts;

    // The checks the members of every segment and strip recorded, the words of each in readback from firstWord on.
    struct PendingResultCheck {
        int task;
        std::shared_ptr<gpu::GpuBuffer> readback;
        std::size_t firstWord;
        unsigned int words;
        std::string reason;
        std::function<void()> onReject;
    };
    std::vector<PendingResultCheck> _resultChecks;
    NodePtr _failedNode;
    std::string _failure;
    FailureKind _failureKind;
};

// The strip setting the out-of-memory ladder ended on for a region shape. A device other than the one that taught it
// has other limits, so a different generation starts over. The key holds the member plugins and node hashes, which
// change with a parameter edit, the rendered bounds and the channel counts; a parameter animated per frame hashes
// differently each frame and is learned afresh.
class StripMemory {
public:
    struct Setting {
        int forcedRows = 0;
        bool serial = false;
    };

    bool find(std::uint64_t generation, const std::string& key, Setting* out)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (generation != _generation) {
            return false;
        }
        const auto it = _entries.find(key);
        if (it == _entries.end()) {
            return false;
        }
        *out = it->second;

        return true;
    }

    void remember(std::uint64_t generation, const std::string& key, const Setting& setting)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if ((generation != _generation) || (_entries.size() >= kMaxEntries)) {
            _entries.clear();
            _generation = generation;
        }
        _entries[key] = setting;
    }

    void forget()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _entries.clear();
        _generation = 0;
    }

private:
    static constexpr std::size_t kMaxEntries = 256;

    std::mutex _mutex;
    std::uint64_t _generation = 0;
    std::map<std::string, Setting> _entries;
};

StripMemory&
stripMemory()
{
    static StripMemory memory;

    return memory;
}

template <typename T>
void
appendBytes(std::string* key, const T& value)
{
    key->append(reinterpret_cast<const char*>(&value), sizeof(value));
}

std::string
regionShapeKey(const FrameGraph& graph, int region)
{
    std::string key;
    for (const int member : graph.regions[region].members) {
        const FrameGraph::Task& task = graph.tasks[member];
        const std::string plugin = task.key.node->getPluginID();
        appendBytes(&key, plugin.size());
        key += plugin;
        appendBytes(&key, task.nodeHash);
        appendBytes(&key, task.renderedRoI.x1);
        appendBytes(&key, task.renderedRoI.y1);
        appendBytes(&key, task.renderedRoI.x2);
        appendBytes(&key, task.renderedRoI.y2);
        int comps = 0;
        for (const ImageLayerDesc& layer : task.components) {
            comps += layer.getNumComponents();
        }
        appendBytes(&key, comps);
    }

    return key;
}

// What renderRoI() does for a task it renders, since a member the region delivered never goes through it: a
// render that delivers its image retires the channel-selector error of an older one. An identity member
// returns before renderRoI()'s channel check and so retires nothing there either.
void
retireChannelSelectorMessages(const FrameRenderContextPtr& context,
                              const FrameGraph& graph,
                              int regionIndex)
{
    const AbortableRenderInfoPtr& abortInfo = context->getAbortInfo();
    const U64 renderSequence = abortInfo ? abortInfo->getRenderSequence() : 0;
    const bool aborted = isContextAborted(context);

    for (int member : graph.regions[regionIndex].members) {
        const FrameGraph::Task& task = graph.tasks[member];
        if (!task.isIdentity && task.key.node) {
            task.key.node->clearChannelSelectorMessageFromRender(renderSequence, aborted);
        }
    }
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance::RenderRoIRetCode
runGpuRegion(const FrameRenderContextPtr& context,
             const FrameGraph& graph,
             int region,
             const RenderScheduler::CpuFallbackLease& leaseCpu,
             std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
             RenderScheduler::RegionReport* report)
{
    if (!context || (region < 0) || (region >= (int)graph.regions.size())) {
        logRegionFailure(NodePtr(), "the region does not exist");

        return EffectInstance::eRenderRoIRetCodeFailed;
    }
    RenderScheduler::RegionReport localReport;
    if (!report) {
        report = &localReport;
    }
    const RenderStatsPtr& stats = context->getStats();
    std::string reason = kFallbackNoGpu;
    std::string detail = "no GPU is available";
    int retries = 0;
    NodePtr node;
    gpu::GpuRuntime* runtime = nullptr;

#ifdef NATRON_HAVE_GPU
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    runtime = gpu ? gpu->runtime() : nullptr;
    const auto lost = [&]() {
        report->deviceLost = true;
        stripMemory().forget();
        logRegion(NodePtr(), QString::fromUtf8("GPU device lost; the frame is rendered again on the CPU"));

        return EffectInstance::eRenderRoIRetCodeFailed;
    };
    if (runtime && runtime->isLost()) {
        return lost();
    }
    if (runtime && gpu->isAvailable()) {
        bool evicted = false;
        bool serial = false;
        int forcedRows = 0;
        const std::uint64_t generation = runtime->generation();
        const std::string shapeKey = regionShapeKey(graph, region);
        {
            StripMemory::Setting remembered;
            if (stripMemory().find(generation, shapeKey, &remembered)) {
                forcedRows = remembered.forcedRows;
                serial = remembered.serial;
            }
        }
        for (;;) {
            const bool recordTransfers = report->recordTransfers;
            const int continuationMember = report->continuationMember;
            std::vector<RenderScheduler::ContinuationInput> continuationInputs;
            continuationInputs.swap(report->continuationInputs);
            std::shared_ptr<const void> continuationState = std::move(report->continuationState);
            std::vector<char> ranOnDevice;
            ranOnDevice.swap(report->memberRanOnDevice);
            *report = RenderScheduler::RegionReport();
            report->recordTransfers = recordTransfers;
            report->continuationMember = continuationMember;
            report->continuationInputs.swap(continuationInputs);
            report->continuationState = std::move(continuationState);
            report->memberRanOnDevice.swap(ranOnDevice);
            RegionRun::FailureKind kind;
            int rows = 0;
            int inFlight = 1;
            {
                const gpu::GpuRegionFaultScope faultScope;
                // Before run, so that it times the run's teardown as well.
                std::optional<utilityProfile::Span> teardownTimed;
                std::optional<utilityProfile::Span> setupTimed(std::in_place, "gpu_region_setup");
                RegionRun run(context, graph, region, *runtime, forcedRows, !serial, report);
                setupTimed.reset();
                const EffectInstance::RenderRoIRetCode code = run.run(rootPlanes);
                teardownTimed.emplace("gpu_region_teardown");
                if (code != EffectInstance::eRenderRoIRetCodeFailed) {
                    report->retries = retries;
                    if (serial || (forcedRows > 0)) {
                        stripMemory().remember(generation, shapeKey, { forcedRows, serial });
                    }
                    if (code == EffectInstance::eRenderRoIRetCodeOk) {
                        retireChannelSelectorMessages(context, graph, region);
                    }

                    return code;
                }
                kind = run.failureKind();
                node = run.failedNode();
                detail = run.failure();
                rows = run.stripRows();
                inFlight = run.stripsInFlight();
            }
            if (runtime->isLost()) {
                return lost();
            }
            if (kind == RegionRun::FailureKind::RegionTooLarge) {
                // Evicting or serialising strips leaves each strip's own work as large as it was.
                reason = kFallbackTooLarge;
                if (rows <= kGpuStripRowQuantum) {
                    break;
                }
                ++retries;
                forcedRows = std::max(kGpuStripRowQuantum, rows / 2 / kGpuStripRowQuantum * kGpuStripRowQuantum);
                if (stats) {
                    stats->noteGpuStripHalving();
                }
                logRegion(node, QString::fromUtf8("GPU region too large; retrying as strips of %1 rows: %2").arg(forcedRows).arg(QString::fromUtf8(detail.c_str())));
                continue;
            }
            if (kind != RegionRun::FailureKind::OutOfMemory) {
                switch (kind) {
                case RegionRun::FailureKind::Refused:
                    reason = kFallbackRefused;
                    break;
                case RegionRun::FailureKind::TooLarge:
                    reason = kFallbackTooLarge;
                    break;
                case RegionRun::FailureKind::Rejected:
                    reason = detail;
                    detail = kFallbackRejected;
                    break;
                default:
                    reason = kFallbackDeviceError;
                    break;
                }
                break;
            }
            reason = kFallbackOutOfMemory;
            if (!evicted) {
                evicted = true;
                // The run released its buffers when it ended, so what is evicted now makes room for the next one.
                runtime->pool().evict(graph.regions[region].workingSetBytes);
                if (stats) {
                    stats->noteGpuRegionRetry();
                }
                logRegion(node, QString::fromUtf8("GPU out of memory; retrying after evicting device buffers: %1").arg(QString::fromUtf8(detail.c_str())));
                ++retries;
                continue;
            }
            if (inFlight > 1) {
                // The same strips one at a time hold a fraction of the buffers.
                serial = true;
                ++retries;
                forcedRows = rows;
                if (stats) {
                    stats->noteGpuStripPipelineSerialized();
                }
                logRegion(node, QString::fromUtf8("GPU out of memory; retrying with strips of %1 rows one at a time: %2").arg(rows).arg(QString::fromUtf8(detail.c_str())));
                continue;
            }
            if (rows <= kGpuStripRowQuantum) {
                break;
            }
            ++retries;
            forcedRows = std::max(kGpuStripRowQuantum, rows / 2 / kGpuStripRowQuantum * kGpuStripRowQuantum);
            if (stats) {
                stats->noteGpuStripHalving();
            }
            logRegion(node, QString::fromUtf8("GPU out of memory; retrying as strips of %1 rows: %2").arg(forcedRows).arg(QString::fromUtf8(detail.c_str())));
        }
    }
#endif

    report->graphicsQueue = false;
    report->cpuFallback = reason;
    report->retries = retries;
    if (stats) {
        stats->noteCpuFallback(reason);
    }
    logRegion(node, QString::fromUtf8("GPU region rendered on the CPU (%1): %2").arg(QString::fromUtf8(reason.c_str()), QString::fromUtf8(detail.c_str())));

    return renderMembersOnCpu(context, graph, region, leaseCpu, runtime, rootPlanes, report);
}

void
setGpuRegionForceRasterForTests(bool force)
{
    gForceRaster.store(force);
}

std::shared_ptr<void>
holdGpuRegionRuntime()
{
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;

    return gpu ? gpu->holdRuntime() : std::shared_ptr<void>();
}

bool
isGpuRegionBodyAvailable()
{
    return availableRuntime() != nullptr;
}

NATRON_NAMESPACE_EXIT

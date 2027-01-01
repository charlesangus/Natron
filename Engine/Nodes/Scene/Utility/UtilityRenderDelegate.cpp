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

#include "UtilityRenderDelegate.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include <QtCore/QDebug>
#include <QtCore/QString>

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/bprim.h>
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/extComputation.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"
#include "Engine/Nodes/Scene/Utility/UtilityCamera.h"
#include "Engine/Nodes/Scene/Utility/UtilityDeepBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityInstancer.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityMesh.h"
#include "Engine/Nodes/Scene/Utility/UtilityPoints.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderPass.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolume.h"
#include "Engine/Nodes/Scene/Utility/WavefrontCpu.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
std::atomic<int> gLiveDelegates { 0 };

// Live delegates in construction order, for lastLive().
std::mutex gLiveListMutex;
std::vector<UtilityRenderDelegate*> gLiveList;

// How often a frame waiting for the GPU executor to compile its kernels looks at its cancel flag.
const std::chrono::milliseconds kGpuExecutorPoll(20);

// Hydra has no public tokens for the field prim types; these match UsdVolImaging's.
const TfToken&
openVdbAssetType()
{
    static const TfToken type("openvdbAsset");

    return type;
}

const TfToken&
field3dAssetType()
{
    static const TfToken type("field3dAsset");

    return type;
}

#ifdef NATRON_HAVE_GPU
// How long a GPU context going away waits for the executors still being made on its runtime.
const std::chrono::seconds kGpuExecutorTeardownWait(2);

// The threads making an executor, by runtime. Never destroyed, as a detached one may end during static destruction.
struct MakingThreads {
    std::mutex mutex;
    std::condition_variable ended;
    std::map<const gpu::GpuRuntime*, int> running;
    std::function<void()> hookForTests;
};

MakingThreads&
makingThreads()
{
    static MakingThreads* threads = new MakingThreads;

    return *threads;
}
#endif

std::string
settingText(const VtValue& value)
{
    if (value.IsHolding<TfToken>()) {
        return value.UncheckedGet<TfToken>().GetString();
    }
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }

    return std::string();
}
} // anon namespace

UtilityUnwrapTarget
utilityUnwrapTarget(const HdRenderDelegate& delegate)
{
    UtilityUnwrapTarget target;

    if (settingText(delegate.GetRenderSetting(TfToken(kUtilitySettingProjection))) != kUtilityProjectionUvUnwrap) {
        return target;
    }

    const std::string prim = settingText(delegate.GetRenderSetting(TfToken(kUtilitySettingUvPrim)));
    const VtValue primvar = delegate.GetRenderSetting(TfToken(kUtilitySettingUvPrimvar));
    const VtValue tile = VtValue::Cast<int>(delegate.GetRenderSetting(TfToken(kUtilitySettingUdimTile)));
    const VtValue bounces = VtValue::Cast<bool>(delegate.GetRenderSetting(TfToken(kUtilitySettingUvBakeBounces)));
    std::string error;

    if (SdfPath::IsValidPathString(prim, &error)) {
        target.prim = SdfPath(prim);
    }
    target.primvar = primvar.IsEmpty() ? std::string(kUtilityDefaultUvPrimvar) : settingText(primvar);
    target.udimTile = tile.IsEmpty() ? kUtilityDefaultUdimTile : tile.UncheckedGet<int>();
    target.bounces = !bounces.IsEmpty() && bounces.UncheckedGet<bool>();

    return target;
}

UtilitySubdivisionSettings
utilitySubdivisionSettings(const HdRenderDelegate& delegate)
{
    UtilitySubdivisionSettings settings;
    const VtValue enabled = VtValue::Cast<bool>(delegate.GetRenderSetting(TfToken(kUtilitySettingSubdivisionSurfaces)));
    const VtValue rate = VtValue::Cast<float>(delegate.GetRenderSetting(TfToken(kUtilitySettingDicingRate)));
    const VtValue maxLevel = VtValue::Cast<int>(delegate.GetRenderSetting(TfToken(kUtilitySettingMaxSubdivisionLevel)));
    const VtValue offscreen = VtValue::Cast<float>(delegate.GetRenderSetting(TfToken(kUtilitySettingOffscreenDicingScale)));
    const VtValue maxTriangles = VtValue::Cast<int>(delegate.GetRenderSetting(TfToken(kUtilitySettingMaxSubdivTriangles)));
    const std::string space = settingText(delegate.GetRenderSetting(TfToken(kUtilitySettingAdaptiveSpace)));
    const std::string camera = settingText(delegate.GetRenderSetting(TfToken(kUtilitySettingDicingCamera)));

    settings.enabled = !enabled.IsEmpty() && enabled.UncheckedGet<bool>();
    settings.dicing.rate = rate.IsEmpty() ? kUtilityDefaultDicingRate : rate.UncheckedGet<float>();
    settings.dicing.maxLevel = maxLevel.IsEmpty() ? kUtilityDefaultMaxSubdivisionLevel : std::max(0, std::min(maxLevel.UncheckedGet<int>(), 16));
    settings.dicing.offscreenScale = offscreen.IsEmpty() ? kUtilityDefaultOffscreenDicingScale : offscreen.UncheckedGet<float>();
    settings.dicing.space = space == kUtilityAdaptiveSpaceObject ? UtilityDicingSpace::Object : UtilityDicingSpace::Pixel;
    // A non-positive or non-finite rate would dice everything at the finest level.
    if (!(settings.dicing.rate > 0.f) || !std::isfinite(settings.dicing.rate)) {
        settings.dicing.rate = kUtilityDefaultDicingRate;
    }
    if (!(settings.dicing.offscreenScale >= 1.f) || !std::isfinite(settings.dicing.offscreenScale)) {
        settings.dicing.offscreenScale = 1.f;
    }
    if (!camera.empty() && SdfPath::IsValidPathString(camera)) {
        settings.dicingCamera = SdfPath(camera);
    }
    settings.maxTriangles = maxTriangles.IsEmpty() ? UtilitySubdivSurfaces::kDefaultMaxTriangles : static_cast<std::size_t>(std::max(0, maxTriangles.UncheckedGet<int>()));

    return settings;
}

UtilityRenderParam::UtilityRenderParam(UtilityScene* scene,
                                       WavefrontExecutor* executor)
    : _scene(scene)
    , _executor(executor)
    , _gpuPhase(std::make_shared<WavefrontPhase>())
{
}

UtilityRenderParam::~UtilityRenderParam()
{
    cancelFrameAndWait();
    {
        const std::lock_guard<std::mutex> l(_workMutex);

        _workerQuit = true;
    }
    _workPosted.notify_all();
    if (_worker.joinable()) {
        _worker.join();
    }
    dropGpuExecutor();
}

void
UtilityRenderParam::workerLoop()
{
    std::unique_lock<std::mutex> l(_workMutex);

    for (;;) {
        _workPosted.wait(l, [this]() { return _workerQuit || static_cast<bool>(_work); });
        if (!_work) {
            return;
        }

        std::function<void()> work = std::move(_work);

        _work = nullptr;
        l.unlock();
        work();
        l.lock();
        _workBusy = false;
        _workDone.notify_all();
    }
}

void
UtilityRenderParam::waitForWorkerIdle()
{
    std::unique_lock<std::mutex> l(_workMutex);

    _workDone.wait(l, [this]() { return !_workBusy; });
}

UtilityScene*
UtilityRenderParam::scene() const
{
    return _scene;
}

WavefrontExecutor*
UtilityRenderParam::executor() const
{
    return _executor;
}

#ifdef NATRON_HAVE_GPU
/**
 * @brief An executor being made on a thread of its own: the driver compiles every kernel as the executor creates
 * it, which on a software device takes seconds, and a frame stopped meanwhile must not wait for that.
 **/
struct UtilityRenderParam::PendingGpu {
    std::mutex mutex;
    std::condition_variable cond;
    bool finished = false;
    std::unique_ptr<WavefrontGpu> executor;
    std::shared_ptr<void> hold;
    // What the executor threw while being made, when it was not.
    std::string failure;
    std::thread thread;
};
#endif

WavefrontGpu*
UtilityRenderParam::gpuExecutor(std::string* unavailable)
{
#ifdef NATRON_HAVE_GPU
    if (_gpu) {
        if (!_gpu->deviceLost()) {
            return _gpu.get();
        }
        dropGpuExecutor();
    }
    if (!_gpuPending) {
        UtilityGpu gpu = acquireUtilityGpu(&_cancel);

        if (!gpu.runtime) {
            *unavailable = gpu.unavailable;

            return nullptr;
        }

        const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime);

        if (!missing.empty()) {
            *unavailable = missing;

            return nullptr;
        }

        std::shared_ptr<PendingGpu> pending = std::make_shared<PendingGpu>();
        auto* const runtime = gpu.runtime;
        MakingThreads& threads = makingThreads();

        static std::once_flag registered;

        std::call_once(registered, []() {
            GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& made) { return UtilityRenderParam::waitForGpuExecutorsMade(made, kGpuExecutorTeardownWait); });
        });
        pending->hold = gpu.hold;
        {
            const std::lock_guard<std::mutex> l(threads.mutex);

            ++threads.running[runtime];
        }
        try {
            pending->thread = std::thread([pending, runtime, phase = _gpuPhase]() mutable {
                std::unique_ptr<WavefrontGpu> executor;
                std::string failure;
                std::function<void()> hook;

                {
                    MakingThreads& making = makingThreads();
                    const std::lock_guard<std::mutex> l(making.mutex);

                    hook = making.hookForTests;
                }
                try {
                    if (hook) {
                        hook();
                    }
                    executor.reset(new WavefrontGpu(runtime->registry(), runtime->pool(), pending->hold, &runtime->pipelines(), phase.get()));
                } catch (const std::exception& e) {
                    failure = e.what();
                }
                {
                    const std::lock_guard<std::mutex> l(pending->mutex);

                    pending->executor = std::move(executor);
                    pending->failure = failure;
                    pending->finished = true;
                }
                pending->cond.notify_all();
                // A dropped param left the executor and the runtime hold to this thread, which lets go of them, and
                // of the phase the executor reports to, before the runtime may go.
                pending.reset();
                phase.reset();

                MakingThreads& making = makingThreads();

                {
                    const std::lock_guard<std::mutex> l(making.mutex);

                    --making.running[runtime];
                }
                making.ended.notify_all();
            });
        } catch (const std::system_error& e) {
            {
                const std::lock_guard<std::mutex> l(threads.mutex);

                --threads.running[runtime];
            }
            threads.ended.notify_all();
            *unavailable = std::string("the GPU executor could not start: ") + e.what();

            return nullptr;
        }
        _gpuPending = std::move(pending);
    }
    _gpuPhase->enter(kWavefrontPhaseCompile);
    {
        std::unique_lock<std::mutex> l(_gpuPending->mutex);

        while (!_gpuPending->finished) {
            if (_cancel.load()) {
                *unavailable = "the frame was stopped while the GPU executor was compiling its kernels";

                return nullptr;
            }
            _gpuPending->cond.wait_for(l, kGpuExecutorPoll);
        }
    }
    _gpuPending->thread.join();

    const std::shared_ptr<PendingGpu> pending = std::move(_gpuPending);

    if (!pending->executor) {
        throw std::runtime_error("The Utility renderer could not make its GPU executor: " + pending->failure);
    }

    const Tracer::Outcome outcome = pending->executor->status();

    if (outcome.status != Tracer::Status::Ok) {
        *unavailable = outcome.message;

        return nullptr;
    }
    _gpuHold = pending->hold;
    _gpu = std::move(pending->executor);

    return _gpu.get();
#else
    *unavailable = acquireUtilityGpu().unavailable;

    return nullptr;
#endif
}

void
UtilityRenderParam::dropGpuExecutor()
{
#ifdef NATRON_HAVE_GPU
    if (_gpuPending) {
        bool finished = false;
        {
            const std::lock_guard<std::mutex> l(_gpuPending->mutex);

            finished = _gpuPending->finished;
        }
        // The driver compiles a kernel in one call that nothing stops, which on a software device takes seconds
        // each: a param going, or giving its memory back, must not wait for that.
        if (finished) {
            _gpuPending->thread.join();
        } else {
            _gpuPending->thread.detach();
        }
        _gpuPending.reset();
    }
    _gpu.reset();
#endif
    _gpuHold.reset();
}

bool
UtilityRenderParam::waitForGpuExecutorsMade(const gpu::GpuRuntime& runtime,
                                            std::chrono::milliseconds timeout)
{
#ifdef NATRON_HAVE_GPU
    MakingThreads& threads = makingThreads();
    std::unique_lock<std::mutex> l(threads.mutex);

    return threads.ended.wait_for(l, timeout, [&threads, &runtime]() {
        const auto found = threads.running.find(&runtime);

        return found == threads.running.end() || found->second == 0;
    });
#else
    Q_UNUSED(runtime);
    Q_UNUSED(timeout);

    return true;
#endif
}

void
UtilityRenderParam::setGpuExecutorHookForTests(const std::function<void()>& hook)
{
#ifdef NATRON_HAVE_GPU
    MakingThreads& threads = makingThreads();
    const std::lock_guard<std::mutex> l(threads.mutex);

    threads.hookForTests = hook;
#else
    Q_UNUSED(hook);
#endif
}

void
UtilityRenderParam::rememberGpuFallback(std::uint64_t version,
                                        std::uint64_t budget,
                                        std::uint64_t generation,
                                        const std::string& warning)
{
    _gpuFallback = true;
    _gpuFallbackVersion = version;
    _gpuFallbackBudget = budget;
    _gpuFallbackGeneration = generation;
    _gpuFallbackWarning = warning;
}

bool
UtilityRenderParam::gpuFallback(std::uint64_t version,
                                std::uint64_t budget,
                                std::uint64_t generation,
                                std::string* warning) const
{
    if (!_gpuFallback || (version != _gpuFallbackVersion) || (budget != _gpuFallbackBudget) || (generation != _gpuFallbackGeneration)) {
        return false;
    }
    *warning = _gpuFallbackWarning;

    return true;
}

void
UtilityRenderParam::releaseGpu()
{
    cancelFrameAndWait();
    dropGpuExecutor();
    // Memory given back may be what the remembered scene lacked.
    _gpuFallback = false;

#ifdef NATRON_HAVE_GPU
    std::set<UtilityRenderBuffer*> buffers;
    {
        const std::lock_guard<std::mutex> l(_buffersMutex);
        buffers = _buffers;
    }
    for (UtilityRenderBuffer* buffer : buffers) {
        buffer->releaseDevice();
    }
#endif
}

void
UtilityRenderParam::releaseGpuIfLost()
{
    if (frameRunning()) {
        return;
    }
#ifdef NATRON_HAVE_GPU
    if (_gpu && _gpu->deviceLost()) {
        dropGpuExecutor();
    }
#endif
}

void
UtilityRenderParam::addBuffer(UtilityRenderBuffer* buffer)
{
    const std::lock_guard<std::mutex> l(_buffersMutex);

    _buffers.insert(buffer);
}

void
UtilityRenderParam::removeBuffer(UtilityRenderBuffer* buffer)
{
    const std::lock_guard<std::mutex> l(_buffersMutex);

    _buffers.erase(buffer);
}

void
UtilityRenderParam::setFrameReport(const std::string& device,
                                   const std::string& warning)
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    _reportDevice = device;
    _reportWarning = warning;
}

void
UtilityRenderParam::logFrameDevice(const std::string& device,
                                   const std::string& reason)
{
    {
        const std::lock_guard<std::mutex> l(_reportMutex);

        if (_deviceLogged && (device == _loggedDevice) && (reason == _loggedReason)) {
            return;
        }
        _deviceLogged = true;
        _loggedDevice = device;
        _loggedReason = reason;
    }

    const std::string line = "Natron Utility renders on " + device + (reason.empty() ? std::string() : ": " + reason);

    qInfo().noquote() << QString::fromStdString(line);
}

void
UtilityRenderParam::frameReport(std::string* device,
                                std::string* warning) const
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    *device = _reportDevice;
    *warning = _reportWarning;
}

void
UtilityRenderParam::setAovPrimvar(const TfToken& name)
{
    const std::lock_guard<std::mutex> l(_aovPrimvarMutex);

    _aovPrimvar = name;
}

TfToken
UtilityRenderParam::aovPrimvar() const
{
    const std::lock_guard<std::mutex> l(_aovPrimvarMutex);

    return _aovPrimvar;
}

void
UtilityRenderParam::setCryptomatteAovs(const TfTokenVector& names)
{
    const std::lock_guard<std::mutex> l(_aovPrimvarMutex);

    _cryptomatteAovs = names;
}

TfTokenVector
UtilityRenderParam::cryptomatteAovs() const
{
    const std::lock_guard<std::mutex> l(_aovPrimvarMutex);

    return _cryptomatteAovs;
}

void
UtilityRenderParam::setSampleProgress(std::size_t done,
                                      std::size_t wanted)
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    _samplesDone = done;
    _samplesWanted = wanted;
}

void
UtilityRenderParam::sampleProgress(std::size_t* done,
                                   std::size_t* wanted) const
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    *done = _samplesDone;
    *wanted = _samplesWanted;
}

void
UtilityRenderParam::beginFrameProgress(std::size_t wanted,
                                       bool progressive)
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    _samplesDone = 0;
    _samplesWanted = wanted;
    ++_framesBegun;
    _frameProgressive = progressive;
    _gpuPhase->clear();
}

WavefrontPhase&
UtilityRenderParam::gpuPhase()
{
    return *_gpuPhase;
}

const WavefrontPhase&
UtilityRenderParam::gpuPhase() const
{
    return *_gpuPhase;
}

void
UtilityRenderParam::frameProgress(std::uint64_t* frame,
                                  bool* progressive) const
{
    const std::lock_guard<std::mutex> l(_reportMutex);

    *frame = _framesBegun;
    *progressive = _frameProgressive;
}

const std::atomic<bool>&
UtilityRenderParam::cancelFlag() const
{
    return _cancel;
}

bool
UtilityRenderParam::isStopped() const
{
    return _stop.load();
}

const std::atomic<bool>&
UtilityRenderParam::stopFlag() const
{
    return _stop;
}

void
UtilityRenderParam::stop(bool blocking)
{
    _stopRequestedAt.store(std::chrono::steady_clock::now().time_since_epoch().count());
    utilityProfile::markPhase("stop requested");
    _stop.store(true);
    _cancel.store(true);
    if (blocking) {
        waitForFrame();
    }
}

double
UtilityRenderParam::stopLatencyMs() const
{
    const std::chrono::steady_clock::rep requested = _stopRequestedAt.load();
    const std::chrono::steady_clock::rep ended = _stoppedFrameEndedAt.load();

    if ((requested == 0) || (ended < requested)) {
        return -1.;
    }

    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::duration(ended - requested)).count();
}

void
UtilityRenderParam::restart()
{
    waitForFrame();
    _stop.store(false);
    _cancel.store(false);
}

void
UtilityRenderParam::syncAgain(const SdfPath& id,
                              HdDirtyBits dirtyBits)
{
    const std::lock_guard<std::mutex> l(_syncAgainMutex);

    _syncAgain.emplace_back(id, dirtyBits);
}

std::vector<std::pair<SdfPath, HdDirtyBits>>
UtilityRenderParam::takeSyncsAgain()
{
    std::vector<std::pair<SdfPath, HdDirtyBits>> taken;
    const std::lock_guard<std::mutex> l(_syncAgainMutex);

    taken.swap(_syncAgain);

    return taken;
}

void
UtilityRenderParam::addDicedMesh(const SdfPath& id,
                                 UtilityMesh* mesh)
{
    const std::lock_guard<std::mutex> l(_dicedMeshesMutex);

    _dicedMeshes[id] = mesh;
}

void
UtilityRenderParam::removeDicedMesh(const SdfPath& id)
{
    const std::lock_guard<std::mutex> l(_dicedMeshesMutex);

    _dicedMeshes.erase(id);
}

std::vector<std::pair<SdfPath, UtilityMesh*>>
UtilityRenderParam::dicedMeshes() const
{
    const std::lock_guard<std::mutex> l(_dicedMeshesMutex);

    return std::vector<std::pair<SdfPath, UtilityMesh*>>(_dicedMeshes.begin(), _dicedMeshes.end());
}

void
UtilityRenderParam::setSubdivisionScheme(const SdfPath& id,
                                         bool subdivides)
{
    const std::lock_guard<std::mutex> l(_dicedMeshesMutex);

    if (subdivides) {
        _subdivisionMeshes.insert(id);
    } else {
        _subdivisionMeshes.erase(id);
    }
}

std::vector<SdfPath>
UtilityRenderParam::subdivisionMeshes() const
{
    const std::lock_guard<std::mutex> l(_dicedMeshesMutex);

    return std::vector<SdfPath>(_subdivisionMeshes.begin(), _subdivisionMeshes.end());
}

bool
UtilityRenderParam::startFrame(const std::function<void()>& body)
{
    const std::lock_guard<std::mutex> l(_threadMutex);

    waitForWorkerIdle();
    // In this order, or a stop landing between the two could be wiped out.
    _cancel.store(false);
    if (_stop.load()) {
        _cancel.store(true);

        return false;
    }
    _frameRunning.store(true);
    try {
        const std::lock_guard<std::mutex> w(_workMutex);

        if (!_worker.joinable()) {
            _worker = std::thread([this]() { workerLoop(); });
        }
        _work = [this, body]() {
            utilityProfile::markPhase("frame start");
            body();
            utilityProfile::markPhase("frame end");
            if (_stop.load()) {
                _stoppedFrameEndedAt.store(std::chrono::steady_clock::now().time_since_epoch().count());
            }
            _frameRunning.store(false);
            // A frame that ended without converging leaves a caller waiting for it to start the next one.
            UtilityRenderBuffer::wakeConvergedWaiters();
        };
        _workBusy = true;
    } catch (...) {
        _frameRunning.store(false);
        throw;
    }
    _workPosted.notify_one();

    return true;
}

bool
UtilityRenderParam::frameRunning() const
{
    return _frameRunning.load();
}

void
UtilityRenderParam::cancelFrame()
{
    _cancel.store(true);
}

void
UtilityRenderParam::cancelFrameAndWait()
{
    _cancel.store(true);
    waitForFrame();
}

void
UtilityRenderParam::waitForFrame()
{
    const std::lock_guard<std::mutex> l(_threadMutex);

    waitForWorkerIdle();
}

UtilityRenderDelegate::UtilityRenderDelegate()
{
    construct();
}

UtilityRenderDelegate::UtilityRenderDelegate(const HdRenderSettingsMap& settings)
    : HdRenderDelegate(settings)
{
    construct();
}

void
UtilityRenderDelegate::construct()
{
    _resourceRegistry = std::make_shared<HdResourceRegistry>();
    _scene.reset(new UtilityScene());
    _executor.reset(new WavefrontCpu());
    _renderParam.reset(new UtilityRenderParam(_scene.get(), _executor.get()));
    _PopulateDefaultSettings(GetRenderSettingDescriptors());
    ++gLiveDelegates;
    {
        const std::lock_guard<std::mutex> lock(gLiveListMutex);
        gLiveList.push_back(this);
    }
}

UtilityRenderDelegate::~UtilityRenderDelegate()
{
    {
        const std::lock_guard<std::mutex> lock(gLiveListMutex);
        gLiveList.erase(std::remove(gLiveList.begin(), gLiveList.end(), this), gLiveList.end());
    }
    --gLiveDelegates;
}

UtilityRenderDelegate*
UtilityRenderDelegate::lastLive()
{
    const std::lock_guard<std::mutex> lock(gLiveListMutex);

    return gLiveList.empty() ? nullptr : gLiveList.back();
}

int
UtilityRenderDelegate::liveCount()
{
    return gLiveDelegates.load();
}

HdRenderParam*
UtilityRenderDelegate::GetRenderParam() const
{
    return _renderParam.get();
}

const TfTokenVector&
UtilityRenderDelegate::GetSupportedRprimTypes() const
{
    static const TfTokenVector types = { HdPrimTypeTokens->mesh, HdPrimTypeTokens->points, HdPrimTypeTokens->volume };

    return types;
}

const TfTokenVector&
UtilityRenderDelegate::GetSupportedSprimTypes() const
{
    static const TfTokenVector types = [] {
        TfTokenVector all = { HdPrimTypeTokens->camera, HdPrimTypeTokens->extComputation, HdPrimTypeTokens->material };

        all.insert(all.end(), UtilityLight::supportedTypes().begin(), UtilityLight::supportedTypes().end());

        return all;
    }();

    return types;
}

const TfTokenVector&
UtilityRenderDelegate::GetSupportedBprimTypes() const
{
    static const TfTokenVector types = { HdPrimTypeTokens->renderBuffer, openVdbAssetType(), field3dAssetType() };

    return types;
}

HdResourceRegistrySharedPtr
UtilityRenderDelegate::GetResourceRegistry() const
{
    return _resourceRegistry;
}

HdRenderPassSharedPtr
UtilityRenderDelegate::CreateRenderPass(HdRenderIndex* index,
                                        const HdRprimCollection& collection)
{
    return std::make_shared<UtilityRenderPass>(index, collection, _renderParam.get());
}

HdInstancer*
UtilityRenderDelegate::CreateInstancer(HdSceneDelegate* delegate,
                                       const SdfPath& id)
{
    return new UtilityInstancer(delegate, id);
}

void
UtilityRenderDelegate::DestroyInstancer(HdInstancer* instancer)
{
    delete instancer;
}

HdRprim*
UtilityRenderDelegate::CreateRprim(const TfToken& typeId,
                                   const SdfPath& rprimId)
{
    if (typeId == HdPrimTypeTokens->mesh) {
        return new UtilityMesh(rprimId);
    }
    if (typeId == HdPrimTypeTokens->points) {
        return new UtilityPoints(rprimId);
    }
    if (typeId == HdPrimTypeTokens->volume) {
        return new UtilityVolume(rprimId);
    }
    TF_CODING_ERROR("Unknown Rprim type %s", typeId.GetText());

    return nullptr;
}

void
UtilityRenderDelegate::DestroyRprim(HdRprim* rprim)
{
    delete rprim;
}

HdSprim*
UtilityRenderDelegate::CreateSprim(const TfToken& typeId,
                                   const SdfPath& sprimId)
{
    if (typeId == HdPrimTypeTokens->camera) {
        return new UtilityCamera(sprimId);
    }
    if (typeId == HdPrimTypeTokens->extComputation) {
        return new HdExtComputation(sprimId);
    }
    if (typeId == HdPrimTypeTokens->material) {
        return new UtilityMaterial(sprimId);
    }
    const TfTokenVector& lights = UtilityLight::supportedTypes();

    if (std::find(lights.begin(), lights.end(), typeId) != lights.end()) {
        return new UtilityLight(sprimId, typeId);
    }
    TF_CODING_ERROR("Unknown Sprim type %s", typeId.GetText());

    return nullptr;
}

HdSprim*
UtilityRenderDelegate::CreateFallbackSprim(const TfToken& typeId)
{
    return CreateSprim(typeId, SdfPath::EmptyPath());
}

void
UtilityRenderDelegate::DestroySprim(HdSprim* sprim)
{
    delete sprim;
}

HdBprim*
UtilityRenderDelegate::CreateBprim(const TfToken& typeId,
                                   const SdfPath& bprimId)
{
    if (typeId == HdPrimTypeTokens->renderBuffer) {
        // The task controller names the buffer of an AOV "aov_<name>", and its scene-index form names it "<name>".
        const std::string& bufferName = bprimId.GetName();
        if ((bufferName == "aov_deep") || (bufferName == "deep")) {
            return new UtilityDeepBuffer(bprimId);
        }

        UtilityRenderBuffer* buffer = new UtilityRenderBuffer(bprimId);

        _renderParam->addBuffer(buffer);

        return buffer;
    }
    if ((typeId == openVdbAssetType()) || (typeId == field3dAssetType())) {
        return new UtilityField(typeId, bprimId);
    }
    TF_CODING_ERROR("Unknown Bprim type %s", typeId.GetText());

    return nullptr;
}

HdBprim*
UtilityRenderDelegate::CreateFallbackBprim(const TfToken& typeId)
{
    return CreateBprim(typeId, SdfPath::EmptyPath());
}

void
UtilityRenderDelegate::DestroyBprim(HdBprim* bprim)
{
    // The deep AOV's buffer and the volume fields are the Bprims the frames do not track.
    UtilityRenderBuffer* buffer = dynamic_cast<UtilityRenderBuffer*>(bprim);

    if (buffer) {
        _renderParam->removeBuffer(buffer);
    }
    delete bprim;
}

void
UtilityRenderDelegate::CommitResources(HdChangeTracker* /*tracker*/)
{
}

HdAovDescriptor
UtilityRenderDelegate::GetDefaultAovDescriptor(const TfToken& name) const
{
    return utilityAovDescriptor(name);
}

bool
UtilityRenderDelegate::IsStopSupported() const
{
    return true;
}

bool
UtilityRenderDelegate::IsStopped() const
{
    return _renderParam->isStopped();
}

bool
UtilityRenderDelegate::Stop(bool blocking)
{
    _renderParam->stop(blocking);

    return true;
}

bool
UtilityRenderDelegate::Restart()
{
    _renderParam->restart();

    return true;
}

HdCommandDescriptors
UtilityRenderDelegate::GetCommandDescriptors() const
{
    return {
        HdCommandDescriptor(TfToken(kUtilityCommandReleaseGpu), "Give back the GPU memory the renderer keeps between frames"),
        HdCommandDescriptor(TfToken(kUtilityCommandReleaseLostGpu), "Let go of a lost GPU, so that it can be recreated"),
    };
}

bool
UtilityRenderDelegate::InvokeCommand(const TfToken& command,
                                     const HdCommandArgs& /*args*/)
{
    if (command == TfToken(kUtilityCommandReleaseGpu)) {
        _renderParam->releaseGpu();

        return true;
    }
    if (command == TfToken(kUtilityCommandReleaseLostGpu)) {
        _renderParam->releaseGpuIfLost();

        return true;
    }

    return false;
}

GfVec2d
utilityMotionShutter(const HdRenderDelegate& delegate,
                     const char* toggleKey)
{
    const VtValue shutter = delegate.GetRenderSetting(TfToken(kRenderDelegateUtilityShutterSetting));

    if (!shutter.IsHolding<GfVec2d>() || !delegate.GetRenderSetting<bool>(TfToken(toggleKey), true)) {
        return GfVec2d(0.);
    }
    const GfVec2d interval = shutter.UncheckedGet<GfVec2d>();

    return (interval[1] > interval[0]) ? interval : GfVec2d(0.);
}

HdRenderSettingDescriptorList
UtilityRenderDelegate::GetRenderSettingDescriptors() const
{
    return settingDescriptors();
}

HdRenderSettingDescriptorList
UtilityRenderDelegate::settingDescriptors()
{
    return {
        HdRenderSettingDescriptor { "Device", TfToken(kUtilitySettingDevice), VtValue(TfToken(kUtilityDeviceAuto)) },
        HdRenderSettingDescriptor { "Render Mode", TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRaster)) },
        HdRenderSettingDescriptor { "Raster Samples", TfToken(kUtilitySettingRasterSamples), VtValue(int(kWavefrontDefaultRasterSamples)) },
        HdRenderSettingDescriptor { "Pixel Samples", TfToken(kUtilitySettingPixelSamples), VtValue(int(kUtilityDefaultPixelSamples)) },
        HdRenderSettingDescriptor { "Pixel Filter", TfToken(kUtilitySettingPixelFilter), VtValue(TfToken(kUtilityFilterBlackmanHarris)) },
        HdRenderSettingDescriptor { "Filter Width", TfToken(kUtilitySettingFilterWidth), VtValue(kUtilityDefaultFilterWidth) },
        HdRenderSettingDescriptor { "Seed", TfToken(kUtilitySettingSeed), VtValue(int(0)) },
        HdRenderSettingDescriptor { "Max Cutouts", TfToken(kUtilitySettingMaxCutouts), VtValue(static_cast<int>(kWavefrontDefaultMaxCutouts)) },
        HdRenderSettingDescriptor { "Volume Step Rate", TfToken(kUtilitySettingVolumeStepRate), VtValue(kWavefrontDefaultVolumeStepRate) },
        HdRenderSettingDescriptor { "Volume Dome Ambient", TfToken(kUtilitySettingVolumeDomeAmbient), VtValue(true) },
        HdRenderSettingDescriptor { "Max Ray Depth", TfToken(kUtilitySettingMaxRayDepth), VtValue(static_cast<int>(kWavefrontDefaultMaxRayDepth)) },
        HdRenderSettingDescriptor { "Reflection Depth", TfToken(kUtilitySettingReflectionDepth), VtValue(static_cast<int>(kWavefrontDefaultReflectionDepth)) },
        HdRenderSettingDescriptor { "Refraction Depth", TfToken(kUtilitySettingRefractionDepth), VtValue(static_cast<int>(kWavefrontDefaultRefractionDepth)) },
        HdRenderSettingDescriptor { "Shutter Segments", TfToken(kUtilitySettingShutterSegments), VtValue(int(kUtilityDefaultShutterSegments)) },
        HdRenderSettingDescriptor { "Camera Motion Blur", TfToken(kUtilitySettingCameraMotionBlur), VtValue(true) },
        HdRenderSettingDescriptor { "Transform Motion Blur", TfToken(kUtilitySettingTransformMotionBlur), VtValue(true) },
        HdRenderSettingDescriptor { "Deformation Motion Blur", TfToken(kUtilitySettingDeformationMotionBlur), VtValue(true) },
        HdRenderSettingDescriptor { "Motion Vector Mode", TfToken(kUtilitySettingMotionVectorMode), VtValue(TfToken(kUtilityMotionVectorsPixelsPerFrame)) },
        HdRenderSettingDescriptor { "Point Shape", TfToken(kUtilitySettingPointShape), VtValue(TfToken(kUtilityPointShapeDisc)) },
        HdRenderSettingDescriptor { "Point Blend", TfToken(kUtilitySettingPointBlend), VtValue(TfToken(kUtilityPointBlendOpaque)) },
        HdRenderSettingDescriptor { "Cryptomatte Depth", TfToken(kUtilitySettingCryptomatteDepth), VtValue(static_cast<int>(kWavefrontDefaultCryptomatteDepth)) },
        HdRenderSettingDescriptor { "Deep Merge Distance", TfToken(kUtilitySettingDeepMergeDistance), VtValue(0.1f) },
        HdRenderSettingDescriptor { "Deep Max Samples", TfToken(kUtilitySettingDeepMaxSamples), VtValue(0) },
        HdRenderSettingDescriptor { "Deep Alpha Cull", TfToken(kUtilitySettingDeepAlphaCull), VtValue(0.f) },
        HdRenderSettingDescriptor { "Deep Occlusion Cutoff", TfToken(kUtilitySettingDeepOcclusionCutoff), VtValue(1.f) },
        HdRenderSettingDescriptor { "Deep Working Samples", TfToken(kUtilitySettingDeepWorkingSamples), VtValue(static_cast<int>(kWavefrontDefaultDeepSlots)) },
        HdRenderSettingDescriptor { "Subdivision Surfaces", TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(false) },
        HdRenderSettingDescriptor { "Dicing Rate", TfToken(kUtilitySettingDicingRate), VtValue(kUtilityDefaultDicingRate) },
        HdRenderSettingDescriptor { "Max Subdivision Level", TfToken(kUtilitySettingMaxSubdivisionLevel), VtValue(int(kUtilityDefaultMaxSubdivisionLevel)) },
        HdRenderSettingDescriptor { "Adaptive Space", TfToken(kUtilitySettingAdaptiveSpace), VtValue(TfToken(kUtilityAdaptiveSpacePixel)) },
        HdRenderSettingDescriptor { "Dicing Camera", TfToken(kUtilitySettingDicingCamera), VtValue(std::string()) },
        HdRenderSettingDescriptor { "Offscreen Dicing Scale", TfToken(kUtilitySettingOffscreenDicingScale), VtValue(kUtilityDefaultOffscreenDicingScale) },
        HdRenderSettingDescriptor { "Max Subdiv Triangles", TfToken(kUtilitySettingMaxSubdivTriangles), VtValue(static_cast<int>(UtilitySubdivSurfaces::kDefaultMaxTriangles)) },
        HdRenderSettingDescriptor { "Projection", TfToken(kUtilitySettingProjection), VtValue(TfToken(kUtilityProjectionCamera)) },
        HdRenderSettingDescriptor { "Overscan", TfToken(kUtilitySettingOverscan), VtValue(int(0)) },
        HdRenderSettingDescriptor { "UV Prim", TfToken(kUtilitySettingUvPrim), VtValue(std::string()) },
        HdRenderSettingDescriptor { "UV Primvar", TfToken(kUtilitySettingUvPrimvar), VtValue(std::string(kUtilityDefaultUvPrimvar)) },
        HdRenderSettingDescriptor { "UDIM Tile", TfToken(kUtilitySettingUdimTile), VtValue(int(kUtilityDefaultUdimTile)) },
        HdRenderSettingDescriptor { "UV Bake Bounces", TfToken(kUtilitySettingUvBakeBounces), VtValue(false) },
    };
}

VtDictionary
UtilityRenderDelegate::GetRenderStats() const
{
    const UtilityScene::Stats stats = _scene->stats();
    VtDictionary dictionary;

    dictionary[kUtilityStatGeometryCount] = VtValue(stats.geometryCount);
    dictionary[kUtilityStatInstanceCount] = VtValue(stats.instanceCount);
    dictionary[kUtilityStatTriangleCount] = VtValue(stats.triangleCount);
    dictionary[kUtilityStatPointCount] = VtValue(stats.pointCount);
    dictionary[kUtilityStatTopologyBuilds] = VtValue(stats.topologyBuilds);
    dictionary[kUtilityStatPointUpdates] = VtValue(stats.pointUpdates);
    dictionary[kUtilityStatColorUpdates] = VtValue(stats.colorUpdates);
    dictionary[kUtilityStatSceneVersion] = VtValue(stats.version);
    dictionary[kUtilityStatPrimSyncs] = VtValue(stats.primSyncs);

    std::string device;
    std::string warning;

    _renderParam->frameReport(&device, &warning);
    dictionary[kUtilityStatFrameWarning] = VtValue(warning);
    for (const std::string& line : stats.warnings) {
        warning += (warning.empty() ? "" : "\n") + line;
    }
    dictionary[kUtilityStatDevice] = VtValue(device);
    dictionary[kUtilityStatWarning] = VtValue(warning);
    dictionary[kUtilityStatSceneWarning] = VtValue(TfStringJoin(_scene->warnings(), "\n"));

    std::size_t samples = 0;
    std::size_t samplesWanted = 0;

    _renderParam->sampleProgress(&samples, &samplesWanted);
    dictionary[kUtilityStatSamples] = VtValue(samples);
    dictionary[kUtilityStatSamplesWanted] = VtValue(samplesWanted);

    std::uint64_t frame = 0;
    bool progressive = false;

    _renderParam->frameProgress(&frame, &progressive);
    dictionary[kUtilityStatFrame] = VtValue(frame);
    dictionary[kUtilityStatProgressive] = VtValue(progressive);
    dictionary[kUtilityStatFrameRunning] = VtValue(_renderParam->frameRunning());
    dictionary[kUtilityStatStopLatencyMs] = VtValue(_renderParam->stopLatencyMs());

    const std::string phase = _renderParam->gpuPhase().text();

    if (!phase.empty()) {
        dictionary["renderProgressAnnotation"] = VtValue(phase);
    }

    std::string motionWarning;

    for (const SdfPath& path : stats.topologyVaryingPaths) {
        motionWarning += (motionWarning.empty() ? "" : ", ") + path.GetString();
    }
    if (!motionWarning.empty()) {
        motionWarning = "The topology of " + motionWarning + " changes within the shutter, so they do not deform there.";
    }
    dictionary[kUtilityStatMotionWarning] = VtValue(motionWarning);

    const TfTokenVector cryptomatteAovs = _renderParam->cryptomatteAovs();

    if (!cryptomatteAovs.empty()) {
        const std::array<std::set<std::string>, kUtilityCryptomatteLevels> names = _scene->cryptomatteNames();
        std::array<VtDictionary, kUtilityCryptomatteLevels> metadata;

        for (const TfToken& name : cryptomatteAovs) {
            UtilityAov aov = UtilityAov::Color;
            std::size_t level = 0;

            if (!utilityAovFind(name, &aov) || !utilityCryptomatteLevel(aov, &level)) {
                continue;
            }
            if (metadata[level].empty()) {
                metadata[level] = utilityCryptomatteMetadata(utilityAovInfo(aov).name, names[level]);
            }
            dictionary["aovMetadata:" + name.GetString()] = VtValue(metadata[level]);
        }
    }

    return dictionary;
}

// Sdr finds natronProject3D.glslfx's node only for a delegate that takes glslfx sources.
TfTokenVector
UtilityRenderDelegate::GetShaderSourceTypes() const
{
    return { TfToken("glslfx") };
}

NATRON_NAMESPACE_EXIT

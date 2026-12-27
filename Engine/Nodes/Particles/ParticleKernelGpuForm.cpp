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

#include "ParticleKernelGpuForm.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GeoDetail.h"
#include "Engine/GpuContext.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

namespace {

// What the GPU compiler made of a plan's source.
struct GpuCompile {
    bool compiles = false;
    // Set when the compiler refused the source itself, which it refuses again every time.
    bool rejected = false;
    std::string why;
};

std::atomic<int> gCompileDelayMs { 0 };

#ifdef NATRON_HAVE_GPU

// How long a GPU context going away waits for the compiles still running on its runtime.
const std::chrono::seconds kCompileTeardownWait(2);

// How often a render waiting for a compile asks whether it was aborted.
const std::chrono::milliseconds kCompilePoll(10);

// The compile threads still running, by runtime. Never destroyed, as a detached thread may end
// during static destruction.
struct CompileThreads {
    std::mutex mutex;
    std::condition_variable ended;
    std::map<const gpu::GpuRuntime*, int> running;
};

CompileThreads&
compileThreads()
{
    static CompileThreads* threads = new CompileThreads;

    return *threads;
}

bool
waitForCompiles(const gpu::GpuRuntime& runtime)
{
    CompileThreads& threads = compileThreads();
    std::unique_lock<std::mutex> lock(threads.mutex);

    return threads.ended.wait_for(lock, kCompileTeardownWait, [&]() { return threads.running[&runtime] == 0; });
}

/**
 * @brief The compile thread: it keeps the runtime hold itself, as nothing waits for it to end
 * but the runtime's teardown, and lets go of it before it counts itself out.
 **/
void
runCompile(gpu::GpuRuntime* runtime,
           std::shared_ptr<void> hold,
           std::string source,
           std::shared_ptr<std::promise<GpuCompile>> promise)
{
    GpuCompile outcome;
    const int delay = gCompileDelayMs.load();
    if (delay > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }
    try {
        outcome.compiles = geoKernelGpuCompiles(source, *runtime, &outcome.why, &outcome.rejected);
    } catch (const std::exception& e) {
        outcome.why = std::string("the GPU compiler failed: ") + e.what();
    } catch (...) {
        outcome.why = "the GPU compiler failed";
    }
    promise->set_value(std::move(outcome));
    promise.reset();
    hold.reset();

    CompileThreads& threads = compileThreads();
    {
        std::lock_guard<std::mutex> lock(threads.mutex);
        --threads.running[runtime];
    }
    threads.ended.notify_all();
}

// Fulfils promise with the GPU compile of source, on a thread of its own.
void
startCompile(const std::string& source,
             std::promise<GpuCompile> promise)
{
    GpuCompile failed;
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    std::shared_ptr<void> hold = (gpuContext && gpuContext->isAvailable()) ? gpuContext->holdRuntime() : std::shared_ptr<void>();
    gpu::GpuRuntime* const runtime = hold ? gpuContext->runtime() : nullptr;
    if (!runtime) {
        failed.why = "the GPU is unavailable";
        promise.set_value(std::move(failed));

        return;
    }
    static std::once_flag registered;
    std::call_once(registered, []() { GpuContext::addTeardownWaiter(waitForCompiles); });

    CompileThreads& threads = compileThreads();
    {
        std::lock_guard<std::mutex> lock(threads.mutex);
        ++threads.running[runtime];
    }
    const std::shared_ptr<std::promise<GpuCompile>> shared = std::make_shared<std::promise<GpuCompile>>(std::move(promise));
    try {
        std::thread(runCompile, runtime, std::move(hold), source, shared).detach();
    } catch (const std::exception& e) {
        {
            std::lock_guard<std::mutex> lock(threads.mutex);
            --threads.running[runtime];
        }
        threads.ended.notify_all();
        failed.why = std::string("the GPU compile could not start: ") + e.what();
        shared->set_value(std::move(failed));
    }
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

struct ParticleKernelGpuForm::Resident {
    std::shared_ptr<const KernelProgram> program;
    KernelGpuPlan plan;
    // Why the plan cannot run on resident particles.
    std::string problem;
    // Under _residentLock: the GPU compile of plan, once started, and how many were started.
    std::shared_future<GpuCompile> compiled;
    std::uint64_t attempt = 0;
};

ParticleKernelGpuForm::ParticleKernelGpuForm(const EffectInstance* owner,
                                             Setup setup,
                                             std::string uncompiled)
    : _owner(owner)
    , _setup(std::move(setup))
    , _uncompiled(std::move(uncompiled))
{
}

ParticleKernelGpuForm::~ParticleKernelGpuForm()
{
}

void
ParticleKernelGpuForm::delayCompileForTests(int milliseconds)
{
    gCompileDelayMs.store(milliseconds);
}

std::shared_ptr<ParticleKernelGpuForm::Resident>
ParticleKernelGpuForm::resident(const std::shared_ptr<const KernelProgram>& program) const
{
    {
        std::lock_guard<std::mutex> lock(_residentLock);
        if (_resident && (_resident->program == program)) {
            return _resident;
        }
    }
    std::shared_ptr<Resident> made = std::make_shared<Resident>();
    made->program = program;
    made->plan = kernelGpuPlan(*program, geoKernelResidentGpuTarget());
    made->problem = geoKernelResidentProblem(*program, made->plan);
    std::lock_guard<std::mutex> lock(_residentLock);
    if (!_resident || (_resident->program != program)) {
        _resident = made;
    }

    return _resident;
}

std::shared_ptr<const ParticleKernelGpuForm::Resident>
ParticleKernelGpuForm::compiledResident(const std::shared_ptr<const KernelProgram>& program) const
{
    std::lock_guard<std::mutex> lock(_residentLock);
    if (!_resident || (_resident->program != program) || !_resident->compiled.valid()
        || (_resident->compiled.wait_for(std::chrono::seconds(0)) != std::future_status::ready) || !_resident->compiled.get().compiles) {
        return std::shared_ptr<const Resident>();
    }

    return _resident;
}

void
ParticleKernelGpuForm::gpuResidentAttributes(double time,
                                             ViewSpec view,
                                             std::vector<GeoAttributeDesc>* attributes) const
{
    GeoKernelSetup setup;
    _setup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), nullptr, &setup);
    if (setup.blank || !setup.program) {
        return;
    }
    // A run over no points creates every attribute the snippet writes.
    const GeoDetail empty;
    const std::array<const GeoDetail*, 1> inputs = { &empty };
    GeoKernelRunOptions options = setup.options;
    options.group.clear();
    const GeoKernelRunResult ran = geoKernelRun(*setup.program, eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs), options);
    if (ran.status != KernelRunStatus::eDone) {
        return;
    }
    for (std::size_t i = 0; i < ran.detail.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttributeDesc& desc = ran.detail.attribute(eGeoAttribClassPoint, i).desc();
        if (!empty.findAttribute(eGeoAttribClassPoint, desc.name) && !desc.isArray
            && ((desc.storage == eGeoStorageFloat32) || (desc.storage == eGeoStorageInt32))) {
            attributes->push_back(desc);
        }
    }
}

bool
ParticleKernelGpuForm::gpuReadsSideInputs(double time,
                                          ViewSpec view) const
{
    if (_owner->getInput(1)) {
        return true;
    }
    GeoKernelSetup setup;
    _setup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), nullptr, &setup);

    return !setup.blank && setup.program && geoKernelResidentNeedsCounts(*setup.program);
}

bool
ParticleKernelGpuForm::gpuFormRuns(double time,
                                   ViewSpec view,
                                   std::string* reason) const
{
    GeoKernelSetup setup;
    _setup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), nullptr, &setup);
    if (setup.blank) {
        return true;
    }
    if (!setup.program) {
        *reason = _uncompiled + setup.compileError;

        return false;
    }
    const std::shared_ptr<const Resident> plan = resident(setup.program);
    if (!plan->problem.empty()) {
        *reason = plan->problem;

        return false;
    }

    return true;
}

ParticleGpuStatusEnum
ParticleKernelGpuForm::gpuFormReady(double time,
                                    ViewSpec view,
                                    const std::function<bool()>& aborted,
                                    std::string* reason) const
{
#ifndef NATRON_HAVE_GPU
    (void)time;
    (void)view;
    (void)aborted;
    (void)reason;

    return eParticleGpuDone;
#else
    GeoKernelSetup setup;
    _setup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), nullptr, &setup);
    if (setup.blank || !setup.program) {
        return eParticleGpuDone;
    }
    const std::shared_ptr<Resident> plan = resident(setup.program);
    if (!plan->problem.empty()) {
        return eParticleGpuDone;
    }
    std::promise<GpuCompile> promise;
    std::shared_future<GpuCompile> compiled;
    std::uint64_t attempt = 0;
    bool starts = false;
    {
        std::lock_guard<std::mutex> lock(_residentLock);
        if (!plan->compiled.valid()) {
            plan->compiled = promise.get_future().share();
            ++plan->attempt;
            starts = true;
        }
        compiled = plan->compiled;
        attempt = plan->attempt;
    }
    if (starts) {
        startCompile(plan->plan.source, std::move(promise));
    }
    // The compile cannot be cancelled: an abort leaves it running for the next render to use.
    while (compiled.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (aborted && aborted()) {
            return eParticleGpuAborted;
        }
        compiled.wait_for(kCompilePoll);
    }
    const GpuCompile& outcome = compiled.get();
    if (outcome.compiles) {
        return eParticleGpuDone;
    }
    if (!outcome.rejected) {
        // A device failure may pass: the next render compiles again.
        std::lock_guard<std::mutex> lock(_residentLock);
        if (plan->attempt == attempt) {
            plan->compiled = std::shared_future<GpuCompile>();
        }
    }
    if (reason) {
        *reason = outcome.why;
    }

    return eParticleGpuFailed;
#endif // NATRON_HAVE_GPU
}

ParticleGpuStatusEnum
ParticleKernelGpuForm::recordGpuForm(ParticleGpuState& state,
                                     gpu::GpuRecordContext& context,
                                     double time,
                                     ViewSpec view,
                                     bool byPassCache,
                                     std::string* error) const
{
    const ViewIdx viewIdx = view.isAll() ? ViewIdx(0) : ViewIdx(view.value());
    GeoKernelSetup setup;
    _setup(time, viewIdx, &state.source(), &setup);
    if (setup.blank) {
        return eParticleGpuDone;
    }
    if (!setup.program) {
        if (error) {
            *error = setup.compileError;
        }

        return eParticleGpuFailed;
    }
    // Recording the plan of any other program would compile it here, holding up the solve.
    const std::shared_ptr<const Resident> plan = compiledResident(setup.program);
    if (!plan) {
        if (error) {
            *error = "the code generated for the particles' attributes is not compiled for the GPU yet";
        }

        return eParticleGpuDeclined;
    }
    GeoDetailConstPtr second;
    const EffectInstancePtr input = _owner->getInput(1);
    if (input && input->producesGeometryData()) {
        // The solver opens the substep's context on this thread for the inputs to evaluate under.
        RenderContextPtr renderContext;
        ActionContextScope::current(&renderContext);
        std::string inputError;
        const EffectInstance::RenderRoIRetCode code = input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, viewIdx, byPassCache, renderContext), &second, &inputError);
        if (code == EffectInstance::eRenderRoIRetCodeAborted) {
            return eParticleGpuAborted;
        }
        if (code != EffectInstance::eRenderRoIRetCodeOk) {
            if (error) {
                *error = inputError;
            }

            return eParticleGpuFailed;
        }
    }

    return geoKernelRecordResident(*setup.program, plan->plan, state, context, second.get(), setup.options, error);
}

NATRON_NAMESPACE_EXIT

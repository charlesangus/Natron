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

#include "GeoKernelGpuCompile.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GpuContext.h"

NATRON_NAMESPACE_ENTER

namespace {

std::atomic<int> gCompileDelayMs { 0 };

#ifdef NATRON_HAVE_GPU

// How long a GPU context going away waits for the compiles still running on its runtime.
const std::chrono::seconds kCompileTeardownWait(2);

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

// Keeps the runtime hold itself, as nothing waits for it to end but the runtime's teardown, and
// lets go of it before it counts itself out.
void
runCompile(gpu::GpuRuntime* runtime,
           std::shared_ptr<void> hold,
           std::string source,
           std::shared_ptr<std::promise<GeoKernelGpuCompile>> promise)
{
    GeoKernelGpuCompile outcome;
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

#endif // NATRON_HAVE_GPU

} // anonymous namespace

void
geoKernelGpuCompileStart(const std::string& source,
                         std::promise<GeoKernelGpuCompile> promise)
{
    GeoKernelGpuCompile failed;
#ifdef NATRON_HAVE_GPU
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
    const std::shared_ptr<std::promise<GeoKernelGpuCompile>> shared = std::make_shared<std::promise<GeoKernelGpuCompile>>(std::move(promise));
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
#else
    (void)source;
    failed.why = "built without the GPU backend";
    promise.set_value(std::move(failed));
#endif
}

void
geoKernelGpuCompileDelayForTests(int milliseconds)
{
    gCompileDelayMs.store(milliseconds);
}

NATRON_NAMESPACE_EXIT

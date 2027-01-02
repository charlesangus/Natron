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

#include "GeoKernelCook.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <variant>

#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GeoDetail.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/GpuContext.h"
#endif
#include "Engine/EffectInstance.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {

std::string
trimmed(const std::string& s)
{
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    const auto first = std::find_if(s.begin(), s.end(), notSpace);
    const auto last = std::find_if(s.rbegin(), s.rend(), notSpace).base();

    return first < last ? std::string(first, last) : std::string();
}

std::string
compileKey(const std::string& snippet,
           GeoAttribClassEnum runOver,
           const GeoKernelParameters& parameters)
{
    std::string key = std::to_string(int(runOver));
    for (const auto& p : parameters) {
        key += '\n';
        key += p.first;
        key += ':';
        key += std::to_string(int(p.second.kind));
    }
    key += '\0';
    key += snippet;

    return key;
}

} // namespace

GeoKernelCook::GeoKernelCook() = default;

std::string
GeoKernelCook::compileErrorText(const KernelCompileError& error)
{
    return "line " + std::to_string(error.line) + ", column " + std::to_string(error.column) + ": " + error.message;
}

std::shared_ptr<const GeoKernelCook::Compiled>
GeoKernelCook::compile(const KnobHolder* holder,
                       const std::string& source,
                       GeoAttribClassEnum runOver,
                       const GeoKernelParameters& parameters) const
{
    const std::string key = compileKey(source, runOver, parameters);
    {
        std::lock_guard<std::mutex> lock(_compiledLock);
        if (_compiled && (_compiledKey == key)) {
            return _compiled;
        }
    }

    std::shared_ptr<Compiled> compiled = std::make_shared<Compiled>();
    if (!holder || geoKernelCheckParameterNames(*holder, source, parameters, &compiled->error)) {
        const GeoKernelBinding binding(runOver, &parameters);
        std::shared_ptr<KernelProgram> program = std::make_shared<KernelProgram>();
        if (kernelCompile(source, binding, *program, compiled->error)) {
            compiled->gpuPlan = kernelGpuPlan(*program, geoKernelGpuTarget());
            compiled->program = std::move(program);
        }
    }

    std::lock_guard<std::mutex> lock(_compiledLock);
    _compiledKey = key;
    _compiled = compiled;

    return compiled;
}

void
GeoKernelCook::fillRunOptions(const EffectInstance& effect,
                              double time,
                              GeoAttribClassEnum runOver,
                              const std::string& group,
                              const GeoKernelParameters& parameters,
                              GeoKernelRunOptions* options)
{
    options->frame = time;
    const double fps = effect.getApp() ? effect.getApp()->getProjectFrameRate() : 0.;
    options->time = fps > 0. ? time / fps : 0.;
    {
        // loop.dt is the frames a geometry solver substep covers; outside one a step is a frame.
        double frames = 1.;
        const RenderContextPtr renderContext = effect.getCurrentRenderContext();
        const RenderContextValue* dt = renderContext ? renderContext->find(RenderContextName::loop("dt")) : NULL;
        if (const double* value = dt ? std::get_if<double>(dt) : NULL) {
            frames = *value;
        }
        options->timeInc = fps > 0. ? frames / fps : 0.;
    }
    options->group = runOver == eGeoAttribClassDetail ? std::string() : trimmed(group);
    options->parameters = &parameters;
}

GeoKernelCook::Outcome
GeoKernelCook::run(const Compiled& compiled,
                   GeoAttribClassEnum cls,
                   std::span<const GeoDetail* const> inputs,
                   GeoKernelRunOptions& options,
                   const RunContext& context) const
{
    // The kernel polls from pool threads, where the node's abort state is not visible: they read
    // the render's abort info, and the stop latched by the render thread, which also runs batches
    // and can ask nodeAborted. An edit stops the run even when none of those exist.
    const AbortableRenderInfoPtr render = context.render;
    const std::function<bool()> nodeAborted = context.nodeAborted;
    const QThread* const renderThread = QThread::currentThread();
    const std::uint64_t generation = _editGeneration.load(std::memory_order_relaxed);
    std::atomic<bool> stopped { false };
    options.aborted = [this, render, nodeAborted, renderThread, generation, &stopped]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool stop = _editGeneration.load(std::memory_order_relaxed) != generation || (render && render->isAborted())
            || (QThread::currentThread() == renderThread && nodeAborted && nodeAborted());
        if (stop) {
            stopped.store(true, std::memory_order_relaxed);
        }

        return stop;
    };

    std::string rejection;
    {
        std::lock_guard<std::mutex> lock(compiled.gpuRejectionLock);
        rejection = compiled.gpuRejection;
    }
    gpu::GpuRuntime* runtime = nullptr;
    std::shared_ptr<void> runtimeHold;
#ifdef NATRON_HAVE_GPU
    const std::size_t elements = cls == eGeoAttribClassDetail ? 1 : std::size_t(inputs[0]->indexMap(cls).size());
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    if (rejection.empty() && gpuContext && gpuContext->isAvailable()
        && geoKernelGpuPlaced(*compiled.program, compiled.gpuPlan, elements)) {
        runtimeHold = gpuContext->holdRuntime();
        runtime = runtimeHold ? gpuContext->runtime() : nullptr;
    }
    // A program the GPU cannot run is never placed, so without this the node would not say why.
    if (rejection.empty() && gpuContext && gpuContext->isAvailable() && !compiled.gpuPlan.runsOnGpu()) {
        rejection = compiled.gpuPlan.cpuOnlyReason;
    }
#endif
    GeoKernelGpuRunResult ran = geoKernelRunGpu(*compiled.program, compiled.gpuPlan, cls, inputs, options, runtime);
    runtimeHold.reset();
    if (ran.compilerRejected) {
        std::lock_guard<std::mutex> lock(compiled.gpuRejectionLock);
        compiled.gpuRejection = ran.fallback;
    }
    if (ran.fallback.empty()) {
        ran.fallback = rejection;
    }

    Outcome outcome;
    GeoKernelRunResult& result = ran.result;
    if (result.status == KernelRunStatus::eAborted) {
        outcome.status = Status::eAborted;
    } else if (result.status == KernelRunStatus::eFailed) {
        outcome.status = Status::eFailed;
        outcome.error = result.error;
    } else {
        outcome.status = Status::eOk;
        outcome.fallback = ran.fallback;
        outcome.detail = std::make_shared<const GeoDetail>(std::move(result.detail));
    }

    return outcome;
}

NATRON_NAMESPACE_EXIT

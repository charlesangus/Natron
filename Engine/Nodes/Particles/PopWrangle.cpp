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

#include "PopWrangle.h"

#include <array>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GeoDetail.h"
#include "Engine/GpuContext.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

PopWrangle::PopWrangle(NodePtr node)
    : GeoWrangle(node)
{
}

PopWrangle::~PopWrangle()
{
}

const NodeSpec*
PopWrangle::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
PopWrangle::defaultSnippet() const
{
    return kPopWrangleDefaultSnippet;
}

bool
PopWrangle::runsOverPointsOnly() const
{
    return true;
}

std::shared_ptr<const PopWrangle::Resident>
PopWrangle::resident(const std::shared_ptr<const KernelProgram>& program,
                     bool check,
                     std::string* problem) const
{
    std::lock_guard<std::mutex> lock(_residentLock);
    if (!_resident || (_resident->program != program)) {
        std::shared_ptr<Resident> made = std::make_shared<Resident>();
        made->program = program;
        made->plan = kernelGpuPlan(*program, geoKernelResidentGpuTarget());
        made->problem = geoKernelResidentProblem(*program, made->plan);
        _resident = made;
    }
    std::string transient;
#ifdef NATRON_HAVE_GPU
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    if (check && !_resident->compilerChecked && _resident->problem.empty() && gpuContext && gpuContext->isAvailable()) {
        const std::shared_ptr<void> hold = gpuContext->holdRuntime();
        gpu::GpuRuntime* const runtime = hold ? gpuContext->runtime() : nullptr;
        if (runtime) {
            std::string why;
            bool rejected = false;
            if (geoKernelGpuCompiles(_resident->plan.source, *runtime, &why, &rejected)) {
                _resident->compilerChecked = true;
            } else if (rejected) {
                _resident->compilerChecked = true;
                _resident->problem = why;
            } else {
                transient = why;
            }
        }
    }
#else
    (void)check;
#endif
    if (problem) {
        *problem = _resident->problem.empty() ? transient : _resident->problem;
    }

    return _resident;
}

void
PopWrangle::gpuResidentAttributes(std::vector<GeoAttributeDesc>* attributes) const
{
    KernelSetup setup;
    kernelSetup(0., ViewIdx(0), &setup);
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
PopWrangle::gpuReadsSideInputs(double time,
                               ViewSpec view) const
{
    if (getInput(1)) {
        return true;
    }
    KernelSetup setup;
    kernelSetup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), &setup);

    return !setup.blank && setup.program && geoKernelResidentNeedsCounts(*setup.program);
}

bool
PopWrangle::gpuFormRuns(double time,
                        ViewSpec view,
                        std::string* reason) const
{
    KernelSetup setup;
    kernelSetup(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value()), &setup);
    if (setup.blank) {
        return true;
    }
    if (!setup.program) {
        *reason = "the snippet does not compile: " + setup.compileError;

        return false;
    }
    std::string problem;
    (void)resident(setup.program, true, &problem);
    if (!problem.empty()) {
        *reason = problem;

        return false;
    }

    return true;
}

ParticleGpuStatusEnum
PopWrangle::recordGpuForm(ParticleGpuState& state,
                          gpu::GpuRecordContext& context,
                          double time,
                          ViewSpec view,
                          std::string* error) const
{
    const ViewIdx viewIdx = view.isAll() ? ViewIdx(0) : ViewIdx(view.value());
    KernelSetup setup;
    kernelSetup(time, viewIdx, &setup);
    if (setup.blank) {
        return eParticleGpuDone;
    }
    if (!setup.program) {
        if (error) {
            *error = setup.compileError;
        }

        return eParticleGpuFailed;
    }
    GeoDetailConstPtr second;
    const EffectInstancePtr input = getInput(1);
    if (input && input->producesGeometryData()) {
        // The solver opens the substep's context on this thread for the inputs to evaluate under.
        RenderContextPtr renderContext;
        ActionContextScope::current(&renderContext);
        std::string inputError;
        const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs(time, viewIdx, false, renderContext), &second, &inputError);
        if (code == eRenderRoIRetCodeAborted) {
            return eParticleGpuAborted;
        }
        if (code != eRenderRoIRetCodeOk) {
            if (error) {
                *error = inputError;
            }

            return eParticleGpuFailed;
        }
    }
    std::string problem;
    const std::shared_ptr<const Resident> plan = resident(setup.program, false, &problem);
    if (!problem.empty()) {
        if (error) {
            *error = problem;
        }

        return eParticleGpuFailed;
    }

    return geoKernelRecordResident(*setup.program, plan->plan, state, context, second.get(), setup.options, error);
}

NATRON_NAMESPACE_EXIT

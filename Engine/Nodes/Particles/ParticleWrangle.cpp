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

#include "ParticleWrangle.h"

#include "Engine/Geo/ParticleGpuState.h"

#include <functional>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

ParticleWrangle::ParticleWrangle(NodePtr node)
    : GeoWrangle(node)
    , _gpuForm(this, [this](double time, ViewIdx view, const GeoDetail* /*particles*/, GeoKernelSetup* setup) { kernelSetup(time, view, setup); }, "the snippet does not compile: ")
{
}

ParticleWrangle::~ParticleWrangle()
{
}

void
ParticleWrangle::delayGpuCompileForTests(int milliseconds)
{
    ParticleKernelGpuForm::delayCompileForTests(milliseconds);
}

const NodeSpec*
ParticleWrangle::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
ParticleWrangle::defaultSnippet() const
{
    return kParticleWrangleDefaultSnippet;
}

std::string
ParticleWrangle::kernelContextId() const
{
    return "particles";
}

bool
ParticleWrangle::runsOverPointsOnly() const
{
    return true;
}

void
ParticleWrangle::gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const
{
    _gpuForm.gpuResidentAttributes(time, view, attributes);
}

bool
ParticleWrangle::gpuReadsSideInputs(double time,
                                    ViewSpec view) const
{
    return _gpuForm.gpuReadsSideInputs(time, view);
}

bool
ParticleWrangle::gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const
{
    return _gpuForm.gpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleWrangle::gpuFormReady(double time,
                              ViewSpec view,
                              const std::function<bool()>& aborted,
                              std::string* reason) const
{
    return _gpuForm.gpuFormReady(time, view, aborted, reason);
}

ParticleGpuStatusEnum
ParticleWrangle::recordGpuForm(ParticleGpuState& state,
                               gpu::GpuRecordContext& context,
                               double time,
                               ViewSpec view,
                               bool byPassCache,
                               std::string* error) const
{
    // Only the particles are described here: the Second input is evaluated inside the form, and its last CPU table stays.
    recordFirstInputAttributes(state.source());

    return _gpuForm.recordGpuForm(state, context, time, view, byPassCache, error);
}

NATRON_NAMESPACE_EXIT

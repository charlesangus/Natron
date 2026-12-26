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

#include "PyroMicrosolver.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileVDB.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
residentMissing(const SparseTileField& field,
                const PyroResidentField& resident)
{
    if (resident.type == PyroResidentField::Type::eScalar) {
        return field.scalarFieldIndex(resident.name) < 0;
    }

    return field.vectorFieldIndex(resident.name) < 0;
}

} // anonymous namespace

#ifdef NATRON_HAVE_GPU
PyroMicrosolverGpu::PyroMicrosolverGpu(gpu::GpuRuntime& runtime,
                                       std::unique_ptr<gpu::GpuRecordContext>& context,
                                       std::function<bool()> aborted)
    : _runtime(runtime)
    , _context(context)
    , _aborted(std::move(aborted))
{
}

gpu::GpuStatus
PyroMicrosolverGpu::flush()
{
    gpu::GpuStatus s = _context->submitAndWait(30'000'000'000ull, _aborted);
    if (s) {
        s = _runtime.newRecordContext(_context);
    }

    return s;
}
#endif // NATRON_HAVE_GPU

PyroMicrosolverStep::~PyroMicrosolverStep() = default;

std::vector<PyroResidentField>
PyroMicrosolverStep::residentFields() const
{
    return std::vector<PyroResidentField>();
}

bool
PyroMicrosolverStep::writesVelocity() const
{
    return false;
}

bool
PyroMicrosolverStep::startsMotion() const
{
    return writesVelocity();
}

bool
PyroMicrosolverStep::setsVelocityBackground() const
{
    return false;
}

bool
PyroMicrosolverStep::gpuRuns(std::string* why) const
{
    if (why) {
        *why = "the step has no GPU form";
    }

    return false;
}

std::string
PyroMicrosolverStep::note(const SparseTileField& /*field*/) const
{
    return std::string();
}

void
PyroMicrosolverStep::prepareGpu(SparseTileField& /*field*/,
                                const PyroSubstep& /*sub*/) const
{
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroMicrosolverStep::uploadSideInputs(gpu::GpuRuntime& /*runtime*/,
                                      const SparseTileField& /*field*/) const
{
    return {};
}

gpu::GpuStatus
PyroMicrosolverStep::recordGpu(PyroMicrosolverGpu& /*recorder*/,
                               const SparseTileField& /*field*/,
                               SparseTileFieldGpu& /*device*/,
                               const PyroSubstep& /*sub*/) const
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_FEATURE_NOT_PRESENT;
    s.message = "the step has no GPU form";

    return s;
}
#endif

std::vector<std::string>
PyroMicrosolverStep::guideFields() const
{
    return std::vector<std::string>();
}

bool
pyroMicrosolversRunOnGpu(const std::vector<PyroMicrosolverStepConstPtr>& steps,
                         std::string* why,
                         int* refusing)
{
    for (std::size_t i = 0; i < steps.size(); ++i) {
        std::string reason;
        if (steps[i] && !steps[i]->gpuRuns(&reason)) {
            if (why) {
                *why = reason;
            }
            if (refusing) {
                *refusing = static_cast<int>(i);
            }

            return false;
        }
    }

    return true;
}

bool
pyroMicrosolverFieldsMissing(const SparseTileField& field,
                             const std::vector<PyroMicrosolverStepConstPtr>& steps)
{
    for (const PyroMicrosolverStepConstPtr& step : steps) {
        if (!step) {
            continue;
        }
        for (const PyroResidentField& resident : step->residentFields()) {
            if (residentMissing(field, resident)) {
                return true;
            }
        }
    }

    return false;
}

void
pyroAddMicrosolverFields(SparseTileField& field,
                         const std::vector<PyroMicrosolverStepConstPtr>& steps)
{
    for (const PyroMicrosolverStepConstPtr& step : steps) {
        if (!step) {
            continue;
        }
        for (const PyroResidentField& resident : step->residentFields()) {
            if (resident.name == kSparseTileVelocityGridName) {
                throw std::invalid_argument("pyro microsolver: the velocity is always resident, not a field to add");
            }
            const bool scalar = resident.type == PyroResidentField::Type::eScalar;
            const bool otherKind = scalar ? (field.vectorFieldIndex(resident.name) >= 0) : (field.scalarFieldIndex(resident.name) >= 0);
            if (otherKind) {
                throw std::invalid_argument("pyro microsolver: " + resident.name + " is asked for as both a scalar and a vector field");
            }
            if (!residentMissing(field, resident)) {
                continue;
            }
            if (scalar) {
                (void)field.addScalarField(resident.name, resident.defaultValue[0]);
            } else {
                (void)field.addVectorField(resident.name, resident.defaultValue);
            }
        }
    }
}

std::vector<std::string>
pyroMicrosolverNotes(const SparseTileField& field,
                     const std::vector<PyroMicrosolverStepConstPtr>& steps)
{
    std::vector<std::vector<PyroResidentField>> missing(steps.size());
    bool anyMissing = false;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (!steps[i]) {
            continue;
        }
        for (const PyroResidentField& resident : steps[i]->residentFields()) {
            if (residentMissing(field, resident)) {
                missing[i].push_back(resident);
                anyMissing = true;
            }
        }
    }

    std::vector<std::string> notes(steps.size());
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (!steps[i]) {
            continue;
        }
        bool othersAdd = false;
        for (std::size_t j = 0; anyMissing && (j < steps.size()) && !othersAdd; ++j) {
            othersAdd = (j != i) && !missing[j].empty();
        }
        if (!othersAdd) {
            notes[i] = steps[i]->note(field);
            continue;
        }
        // Names are all a note reads but for data checks it skips on a field without tiles, and
        // copying the voxels of a large field for a note would cost as much as the substep.
        SparseTileField planned(field.voxelSize(), field.origin(), field.velocityVoxelScale(), field.lattices());
        for (int f = 0; f < field.scalarFieldCount(); ++f) {
            (void)planned.addScalarField(field.scalarFieldName(f), field.scalarBackground(f));
        }
        for (int f = 0; f < field.vectorFieldCount(); ++f) {
            (void)planned.addVectorField(field.vectorFieldName(f), field.vectorBackground(f));
        }
        planned.setVelocityBackground(field.velocityBackground());
        for (std::size_t j = 0; j < steps.size(); ++j) {
            if (j == i) {
                continue;
            }
            for (const PyroResidentField& resident : missing[j]) {
                if (!residentMissing(planned, resident)) {
                    continue;
                }
                if (resident.type == PyroResidentField::Type::eScalar) {
                    (void)planned.addScalarField(resident.name, resident.defaultValue[0]);
                } else {
                    (void)planned.addVectorField(resident.name, resident.defaultValue);
                }
            }
        }
        notes[i] = steps[i]->note(planned);
    }

    return notes;
}

PyroFrameClock
pyroUniformFrameClock(double secondsPerFrame)
{
    PyroFrameClock clock;
    clock.secondsPerFrame = secondsPerFrame;

    return clock;
}

double
pyroFrameClockSeconds(const PyroFrameClock& clock,
                      double substepTime)
{
    // The product, not the sum, when every frame is alike: a constant Time Scale then gives the
    // times to the last bit whatever the frame.
    if (clock.uniform) {
        return substepTime * clock.secondsPerFrame;
    }

    return clock.startSeconds + (substepTime - (double)(clock.frame - 1)) * clock.secondsPerFrame;
}

PyroFrameClock
PyroSimulationClock::at(int frame,
                        const std::function<double(int)>& secondsPerFrameAt)
{
    PyroFrameClock clock;
    clock.frame = frame;
    clock.secondsPerFrame = secondsPerFrameAt(frame);
    if (frame < 1) {
        double sum = 0.;
        bool allEqual = true;
        for (int g = 0; g >= frame; --g) {
            const double seconds = (g == frame) ? clock.secondsPerFrame : secondsPerFrameAt(g);
            allEqual = allEqual && (seconds == clock.secondsPerFrame);
            sum += seconds;
        }
        clock.startSeconds = -sum;
        clock.uniform = allEqual;

        return clock;
    }
    if (frame < _next) {
        _next = 1;
        _sum = 0.;
        _first = 0.;
        _allEqual = true;
    }
    for (; _next < frame; ++_next) {
        const double seconds = secondsPerFrameAt(_next);
        if (_next == 1) {
            _first = seconds;
        } else {
            _allEqual = _allEqual && (seconds == _first);
        }
        _sum += seconds;
    }
    clock.startSeconds = _sum;
    clock.uniform = (frame == 1) || (_allEqual && (_first == clock.secondsPerFrame));

    return clock;
}

NATRON_NAMESPACE_EXIT

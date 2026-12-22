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

NATRON_NAMESPACE_EXIT

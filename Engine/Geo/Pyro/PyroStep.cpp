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

#include "PyroStep.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "Engine/Geo/Sparse/SparseTileVDB.h"

#ifdef NATRON_HAVE_GPU
#include <memory>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

bool
sameTiles(const SparseTileField& field,
          const std::vector<SparseTileCoord>& sortedTarget)
{
    if (field.tileCount() != sortedTarget.size()) {
        return false;
    }
    std::vector<SparseTileCoord> current = field.topology().coords();
    std::sort(current.begin(), current.end());

    return current == sortedTarget;
}

// Reassigning the topology, even to the same tiles, forces the device copy to be uploaded again.
void
applyBounds(SparseTileField& field,
            const SparseTileResizeSettings& bounds)
{
    if (sameTiles(field, sparseTileResizeActiveSet(field, bounds))) {
        return;
    }
    (void)sparseTileResize(field, bounds);
}

std::unordered_set<SparseTileCoord, SparseTileCoordHash>
coordSet(const SparseTileTopology& topology)
{
    return std::unordered_set<SparseTileCoord, SparseTileCoordHash>(topology.coords().begin(), topology.coords().end());
}

// Sets the reset fields back to their background in the tiles absent from the sets taken before
// the resize.
void
resetEnteredTiles(SparseTileField& field,
                  const std::vector<std::string>& names,
                  const std::unordered_set<SparseTileCoord, SparseTileCoordHash>& before,
                  const std::unordered_set<SparseTileCoord, SparseTileCoordHash>& velocityBefore)
{
    const std::size_t voxels = static_cast<std::size_t>(kSparseTileVoxels);
    for (const std::string& name : names) {
        const int scalar = field.scalarFieldIndex(name);
        if (scalar >= 0) {
            const float background = field.scalarBackground(scalar);
            float* data = field.scalarData(scalar);
            for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
                if (!before.count(field.topology().coordOf(static_cast<std::int32_t>(slot)))) {
                    std::fill(data + slot * voxels, data + (slot + 1) * voxels, background);
                }
            }
        }
        const int vector = field.vectorFieldIndex(name);
        if (vector >= 0) {
            const SparseTileVec3f background = field.vectorBackground(vector);
            float* data = field.vectorData(vector);
            for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
                if (before.count(field.topology().coordOf(static_cast<std::int32_t>(slot)))) {
                    continue;
                }
                for (std::size_t v = slot * voxels; v < (slot + 1) * voxels; ++v) {
                    std::copy(background.begin(), background.end(), data + v * 3);
                }
            }
        }
        if (name == kSparseTileVelocityGridName) {
            const SparseTileVec3f background = field.velocityBackground();
            for (std::size_t slot = 0; slot < field.velocityTileCount(); ++slot) {
                if (velocityBefore.count(field.velocityTopology().coordOf(static_cast<std::int32_t>(slot)))) {
                    continue;
                }
                for (int axis = 0; axis < 3; ++axis) {
                    float* data = field.velocityData(axis);
                    std::fill(data + slot * voxels, data + (slot + 1) * voxels, background[static_cast<std::size_t>(axis)]);
                }
            }
        }
    }
}

// The end of substep k of n, in units of 1/m of the global substep, rounded to the nearest unit.
int
quantizedBoundary(int k,
                  int n,
                  int m)
{
    return (2 * k * m + n) / (2 * n);
}

} // anonymous namespace

void
pyroValidateStepSettings(const PyroStepSettings& settings)
{
    if (!std::isfinite(settings.timeScale) || (settings.timeScale < 0.)) {
        throw std::invalid_argument("pyro step: the time scale must be finite and non-negative");
    }
    if (!std::isfinite(settings.framesPerSecond) || (settings.framesPerSecond <= 0.)) {
        throw std::invalid_argument("pyro step: the frame rate must be positive");
    }
    if ((settings.globalSubsteps < 1) || (settings.maxSubsteps < 1)) {
        throw std::invalid_argument("pyro step: there must be at least one substep");
    }
    if (!std::isfinite(settings.cflCondition) || (settings.cflCondition <= 0.)) {
        throw std::invalid_argument("pyro step: the CFL condition must be positive");
    }
    pyroValidateAdvectSettings(settings.advect);
    pyroValidateProjectSettings(settings.project);
}

SparseTileField
pyroMakeField(double voxelSize,
              double velocityVoxelScale)
{
    SparseTileField field(voxelSize, { 0., 0., 0. }, velocityVoxelScale);
    field.addScalarField(kPyroDensityField, 0.f);
    field.addScalarField(kPyroTemperatureField, 0.f);

    return field;
}

double
pyroMaxSpeed(const SparseTileField& field)
{
    const std::size_t count = field.velocityTileCount() * static_cast<std::size_t>(kSparseTileVoxels);
    double sum = 0.;
    for (int axis = 0; axis < 3; ++axis) {
        const float* data = field.velocityData(axis);
        double peak = std::abs(static_cast<double>(field.velocityBackground()[static_cast<std::size_t>(axis)]));
        for (std::size_t i = 0; i < count; ++i) {
            peak = std::max(peak, std::abs(static_cast<double>(data[i])));
        }
        sum += peak * peak;
    }

    return std::sqrt(sum);
}

int
pyroCflSubsteps(const SparseTileField& field,
                double dt,
                double cflCondition,
                int maxSubsteps)
{
    const double travel = pyroMaxSpeed(field) * dt / (cflCondition * field.voxelSize());
    if (!std::isfinite(travel)) {
        return std::max(1, maxSubsteps);
    }

    return std::clamp(static_cast<int>(std::ceil(travel)), 1, std::max(1, maxSubsteps));
}

SparseTileField
pyroSourceField(const SparseTileField& like)
{
    SparseTileField source(like.voxelSize(), like.origin(), like.velocityVoxelScale());
    for (int f = 0; f < like.scalarFieldCount(); ++f) {
        source.addScalarField(like.scalarFieldName(f), like.scalarBackground(f));
    }

    return source;
}

bool
pyroSourceMaximum(SparseTileField& field,
                  const SparseTileField& source,
                  bool activate,
                  std::string* error)
{
    if ((source.voxelSize() != field.voxelSize()) || (source.origin() != field.origin())) {
        return fail(error, "pyro source: the source is not on the field's lattice");
    }
    if (source.tileCount() == 0) {
        return true;
    }
    if (activate) {
        try {
            field.addTiles(source.topology().coords());
        } catch (const std::invalid_argument& e) {
            return fail(error, e.what());
        }
    }
    for (int s = 0; s < source.scalarFieldCount(); ++s) {
        const int f = field.scalarFieldIndex(source.scalarFieldName(s));
        if (f < 0) {
            continue;
        }
        const float* from = source.scalarData(s);
        float* to = field.scalarData(f);
        source.forEachTile([&](std::int32_t slot) {
            const std::int32_t target = field.topology().slotOf(source.topology().coordOf(slot));
            if (target < 0) {
                return;
            }
            const std::size_t src = static_cast<std::size_t>(slot) * kSparseTileVoxels;
            const std::size_t dst = static_cast<std::size_t>(target) * kSparseTileVoxels;
            for (int v = 0; v < kSparseTileVoxels; ++v) {
                to[dst + v] = std::max(to[dst + v], from[src + v]);
            }
        });
    }

    return true;
}

PyroStepper::PyroStepper(SparseTileField field)
    : _field(std::move(field))
{
}

PyroStepper::~PyroStepper()
{
#ifdef NATRON_HAVE_GPU
    _projectGpu.release();
    _device.release();
#endif
}

void
PyroStepper::setGpu(gpu::GpuRuntime* runtime)
{
    if (runtime == _runtime) {
        return;
    }
    std::string ignored;
    if (_runtime) {
        (void)syncHost(&ignored);
        releaseGpu();
    }
    _runtime = runtime;
    _deviceCurrent = false;
}

bool
PyroStepper::syncHost(std::string* error)
{
    if (_hostCurrent) {
        return true;
    }
#ifdef NATRON_HAVE_GPU
    if (_runtime) {
        const gpu::GpuStatus s = _device.download(*_runtime, _field);
        if (!s) {
            return fail(error, "pyro step: reading the field back from the GPU failed: " + s.message);
        }
        _hostCurrent = true;

        return true;
    }
#endif

    return fail(error, "pyro step: the field is only on a GPU that is gone");
}

void
PyroStepper::releaseGpu()
{
#ifdef NATRON_HAVE_GPU
    _projectGpu.release();
    _device.release();
#endif
    _deviceCurrent = false;
}

bool
PyroStepper::hostStage(std::string* error)
{
    if (!syncHost(error)) {
        return false;
    }
    _deviceCurrent = false;

    return true;
}

bool
PyroStepper::deviceStage(std::string* error)
{
    if (_deviceCurrent) {
        return true;
    }
#ifdef NATRON_HAVE_GPU
    if (_runtime) {
        const gpu::GpuStatus s = _device.upload(*_runtime, _field);
        if (!s) {
            return fail(error, "pyro step: copying the field to the GPU failed: " + s.message);
        }
        _deviceCurrent = true;

        return true;
    }
#endif
    (void)error;

    return true;
}

bool
PyroStepper::substep(const PyroStepSettings& settings,
                     const PyroStepHooks& hooks,
                     const PyroSubstep& sub,
                     PyroStepStats* stats,
                     std::string* error)
{
    const bool resize = !(settings.staticBounds && _bounded);
    if (hooks.source || hooks.forces || resize) {
        if (!hostStage(error)) {
            return false;
        }
        try {
            if (hooks.source) {
                hooks.source(_field, sub);
            }
            if (resize) {
                const bool resetEntered = !settings.resetFields.empty()
                    && ((settings.resetRule == PyroResetRule::eNewlyOccupied)
                        || (settings.resetRule == PyroResetRule::eNewlyOccupiedOrDeoccupied));
                std::unordered_set<SparseTileCoord, SparseTileCoordHash> before;
                std::unordered_set<SparseTileCoord, SparseTileCoordHash> velocityBefore;
                if (resetEntered) {
                    before = coordSet(_field.topology());
                    velocityBefore = coordSet(_field.velocityTopology());
                }
                applyBounds(_field, settings.bounds);
                _bounded = true;
                if (resetEntered) {
                    resetEnteredTiles(_field, settings.resetFields, before, velocityBefore);
                }
            }
            if (hooks.forces && !settings.sourceOnly) {
                hooks.forces(_field, sub);
            }
        } catch (const std::exception& e) {
            return fail(error, e.what());
        }
    }
    if (settings.sourceOnly || (sub.dt <= 0.) || (_field.tileCount() == 0)) {
        return true;
    }
    const std::vector<std::string> names = pyroAdvectFieldNames(settings.advect);
#ifdef NATRON_HAVE_GPU
    if (_runtime) {
        if (!deviceStage(error)) {
            return false;
        }
        std::unique_ptr<gpu::GpuRecordContext> ctx;
        gpu::GpuStatus s = _runtime->newRecordContext(ctx);
        if (s && hooks.forcesGpu) {
            s = hooks.forcesGpu(*ctx, _field, _device, sub);
        }
        if (s) {
            s = pyroAdvectFieldsGpu(*ctx, _field, _device, sub.dt, settings.advect, names);
        }
        if (s) {
            s = ctx->submitAndWait();
        }
        PyroProjectStats projected;
        if (s) {
            s = _projectGpu.step(*_runtime, _field, _device, sub.dt, settings.advect, settings.project, projected);
        }
        _hostCurrent = false;
        if (!s) {
            return fail(error, "pyro step: the GPU solve failed: " + s.message);
        }
        if (stats) {
            stats->converged = stats->converged && projected.converged;
        }

        return true;
    }
#endif
    try {
        pyroAdvectFields(_field, sub.dt, settings.advect, names);
        const PyroProjectStats projected = _project.step(_field, sub.dt, settings.advect, settings.project);
        if (stats) {
            stats->converged = stats->converged && projected.converged;
        }
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }

    return true;
} // PyroStepper::substep

PyroStepResult
PyroStepper::step(int frame,
                  const PyroStepSettings& settings,
                  const PyroStepHooks& hooks,
                  PyroStepStats* stats,
                  std::string* error)
{
    try {
        pyroValidateStepSettings(settings);
    } catch (const std::invalid_argument& e) {
        (void)fail(error, e.what());

        return PyroStepResult::eFailed;
    }
    PyroStepStats local;
    PyroStepStats* out = stats ? stats : &local;
    *out = PyroStepStats();

    const double globalDt = settings.timeScale / settings.framesPerSecond / settings.globalSubsteps;
    int index = 0;
    for (int g = 0; g < settings.globalSubsteps; ++g) {
        int count = settings.sourceOnly ? 1 : settings.maxSubsteps;
        if (!settings.sourceOnly && !settings.fixedSubsteps && (settings.maxSubsteps > 1)) {
            if (!syncHost(error)) {
                return PyroStepResult::eFailed;
            }
            count = pyroCflSubsteps(_field, globalDt, settings.cflCondition, settings.maxSubsteps);
        }
        const bool quantize = settings.quantizeToMaxSubsteps && (count < settings.maxSubsteps);
        for (int k = 0; k < count; ++k) {
            if (hooks.aborted && hooks.aborted()) {
                return PyroStepResult::eAborted;
            }
            const double begin = quantize ? (double)quantizedBoundary(k, count, settings.maxSubsteps) / settings.maxSubsteps : 0.;
            const double end = quantize ? (double)quantizedBoundary(k + 1, count, settings.maxSubsteps) / settings.maxSubsteps : (k + 1.) / count;
            PyroSubstep sub;
            sub.frame = frame;
            sub.fraction = (g + end) / settings.globalSubsteps;
            sub.index = index++;
            sub.dt = quantize ? globalDt * (end - begin) : globalDt / count;
            if (!substep(settings, hooks, sub, out, error)) {
                return PyroStepResult::eFailed;
            }
        }
    }
    out->substeps = index;

    return PyroStepResult::eOk;
} // PyroStepper::step

NATRON_NAMESPACE_EXIT

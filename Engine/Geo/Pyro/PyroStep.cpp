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
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/Pyro/PyroFields.h"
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
// Returns whether the tiles were reassigned, which is when the previous-slot maps describe this
// resize.
bool
applyBounds(SparseTileField& field,
            const SparseTileResizeSettings& bounds)
{
    if (sameTiles(field, sparseTileResizeActiveSet(field, bounds))) {
        return false;
    }
    (void)sparseTileResize(field, bounds);

    return true;
}

// With collision off the solve ignores these fields, but the collision guide and exported fields
// still read them, so they must not keep the last colliders.
void
clearCollisionFields(SparseTileField& field)
{
    const std::size_t voxels = field.tileCount() * static_cast<std::size_t>(kSparseTileVoxels);
    const int collision = field.scalarFieldIndex(kPyroCollisionField);
    if (collision >= 0) {
        std::fill(field.scalarData(collision), field.scalarData(collision) + voxels, field.scalarBackground(collision));
    }
    const int collisionVelocity = field.vectorFieldIndex(kPyroCollisionVelocityField);
    if (collisionVelocity >= 0) {
        const SparseTileVec3f background = field.vectorBackground(collisionVelocity);
        float* v = field.vectorData(collisionVelocity);
        for (std::size_t i = 0; i < voxels; ++i) {
            std::copy(background.begin(), background.end(), v + i * 3);
        }
    }
}

// Sets the reset fields back to their background in the tiles the last resize added. A velocity
// face tile that became a core tile counts as added: the resize already dropped its values and
// extrapolated into it like any other entering tile.
void
resetEnteredTiles(SparseTileField& field,
                  const std::vector<std::string>& names)
{
    const std::size_t voxels = static_cast<std::size_t>(kSparseTileVoxels);
    const std::vector<std::int32_t>& previous = field.previousSlots();
    const std::vector<std::int32_t>& velocityPrevious = field.velocityPreviousSlots();
    for (const std::string& name : names) {
        const int scalar = field.scalarFieldIndex(name);
        if (scalar >= 0) {
            const float background = field.scalarBackground(scalar);
            float* data = field.scalarData(scalar);
            for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
                if (previous[slot] < 0) {
                    std::fill(data + slot * voxels, data + (slot + 1) * voxels, background);
                }
            }
        }
        const int vector = field.vectorFieldIndex(name);
        if (vector >= 0) {
            const SparseTileVec3f background = field.vectorBackground(vector);
            float* data = field.vectorData(vector);
            for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
                if (previous[slot] >= 0) {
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
                if (velocityPrevious[slot] >= 0) {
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

// The scalar fields the core stages of @p settings write that @p field lacks.
std::vector<std::string>
missingCoreFields(const SparseTileField& field,
                  const PyroStepSettings& settings)
{
    std::vector<std::string> names;
    for (const PyroResidentField& f : pyroCombustionWrites(settings.combustion)) {
        if (field.scalarFieldIndex(f.name) < 0) {
            names.push_back(f.name);
        }
    }
    if (settings.calculateSpeed && (field.scalarFieldIndex(kPyroSpeedField) < 0)) {
        names.push_back(kPyroSpeedField);
    }
    if (!settings.filterStrengthField.empty() && (field.scalarFieldIndex(settings.filterStrengthField) < 0)) {
        names.push_back(settings.filterStrengthField);
    }

    return names;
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
    pyroValidateCombustionPass(settings.combustion);
    pyroValidateGroundPlanes(settings.groundPlanes);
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
PyroStepper::admitMicrosolvers(const std::vector<PyroMicrosolverStepConstPtr>& steps,
                               const std::function<bool()>& aborted,
                               bool* onGpu,
                               PyroStepStats* stats,
                               std::string* error)
{
    if (pyroMicrosolverFieldsMissing(_field, steps)) {
        if (!hostStage(error)) {
            return false;
        }
        try {
            pyroAddMicrosolverFields(_field, steps);
        } catch (const std::exception& e) {
            return fail(error, e.what());
        }
    }
    std::string refusal;
    int refusing = -1;
    if (*onGpu && !pyroMicrosolversRunOnGpu(steps, &refusal, &refusing)) {
        if (!hostStage(error)) {
            return false;
        }
        *onGpu = false;
        stats->cpuReason = refusal;
        stats->cpuMicrosolver = refusing;
    }
#ifdef NATRON_HAVE_GPU
    if (*onGpu && _runtime) {
        // Otherwise a field too large for the device would be blamed on a side input.
        if (!deviceStage(error)) {
            return false;
        }
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (aborted && aborted()) {
                return true;
            }
            if (!steps[i]) {
                continue;
            }
            const gpu::GpuStatus s = steps[i]->uploadSideInputs(*_runtime, _field);
            if (s) {
                continue;
            }
            if (!SparseTileFieldGpu::isOutOfDeviceMemory(s)) {
                return fail(error, "pyro step: copying a side input to the GPU failed: " + s.message);
            }
            if (!hostStage(error)) {
                return false;
            }
            *onGpu = false;
            stats->cpuReason = "its side input does not fit in the GPU memory";
            stats->cpuMicrosolver = static_cast<int>(i);
            break;
        }
    }
#else
    (void)aborted;
#endif

    return true;
}

bool
PyroStepper::collisionIsCurrent(const PyroStepSettings& settings) const
{
    return _planesCurrent && (_planes == settings.groundPlanes) && (_planesBackground == pyroCollisionBackground(_field, settings.collision))
        && (_planesTopology == _field.topology().identity());
}

bool
PyroStepper::substep(const PyroStepSettings& settings,
                     const PyroStepHooks& hooks,
                     const PyroSubstep& sub,
                     bool* onGpu,
                     PyroStepStats* stats,
                     std::string* error)
{
    const bool resize = !(settings.staticBounds && _bounded);
    const bool expand = settings.combustion.flame.addExpansion && !settings.sourceOnly;
    const bool planes = pyroAnyGroundPlane(settings.groundPlanes);
    const bool collide = hooks.collision || planes;
    if (!collide) {
        _planesCurrent = false;
    }
    if (hooks.source || hooks.collision || resize || expand || (planes && !collisionIsCurrent(settings))) {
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
                const bool resized = applyBounds(_field, settings.bounds);
                _bounded = true;
                if (resetEntered && resized) {
                    resetEnteredTiles(_field, settings.resetFields);
                }
            }
            if (hooks.collision || (planes && !collisionIsCurrent(settings))) {
                _planesCurrent = false;
                if (hooks.collision) {
                    hooks.collision(_field, sub);
                } else {
                    pyroRasterizeCollision(_field, std::vector<PyroColliderFramePtr>(), settings.collision);
                }
                pyroApplyGroundPlanes(_field, settings.groundPlanes, settings.collision);
                _planesCurrent = !hooks.collision;
                _collisionWritten = true;
                _planes = settings.groundPlanes;
                _planesBackground = pyroCollisionBackground(_field, settings.collision);
                _planesTopology = _field.topology().identity();
            }
            if (expand) {
                (void)pyroApplyCombustion(_field, sub.dt, settings.combustion);
            }
        } catch (const std::exception& e) {
            return fail(error, e.what());
        }
    }
    const bool idle = settings.sourceOnly || (sub.dt <= 0.) || (_field.tileCount() == 0);
    if (idle) {
        return true;
    }
    std::vector<PyroMicrosolverStepConstPtr> microsolvers;
    if (hooks.makeMicrosolvers) {
        try {
            microsolvers = hooks.makeMicrosolvers(_field, sub);
        } catch (const std::exception& e) {
            return fail(error, e.what());
        }
        if (!admitMicrosolvers(microsolvers, hooks.aborted, onGpu, stats, error)) {
            return false;
        }
        if (hooks.aborted && hooks.aborted()) {
            return true;
        }
    }
    const bool windy = std::any_of(microsolvers.begin(), microsolvers.end(), [](const PyroMicrosolverStepConstPtr& step) {
        return step && step->setsVelocityBackground();
    });
    if (!windy) {
        // The device keeps no copy of the background.
        _field.setVelocityBackground({ 0.f, 0.f, 0.f });
    }
    const std::vector<std::string> names = pyroAdvectFieldNames(settings.advect);
    PyroProjectSettings project = settings.project;
    project.pressure.aborted = hooks.aborted;
    project.hourglass.strengthField = settings.filterStrengthField.empty() ? -1 : _field.scalarFieldIndex(settings.filterStrengthField);
    if (expand) {
        project.pressure.goalDivergenceField = _field.scalarFieldIndex(kPyroDivergenceField);
    }
    if (collide) {
        project.pressure.solidDistanceField = _field.scalarFieldIndex(kPyroCollisionField);
        project.pressure.solidVelocityField = _field.vectorFieldIndex(kPyroCollisionVelocityField);
    }
    if (planes) {
        try {
            pyroGroundPlaneWalls(_field, settings.groundPlanes, project.pressure.walls);
        } catch (const std::exception& e) {
            return fail(error, e.what());
        }
    }
    const bool correct = collide && settings.correctCollisions && !settings.correctFields.empty();
    const bool speed = settings.calculateSpeed;
#ifdef NATRON_HAVE_GPU
    if (*onGpu && _runtime) {
        if (!deviceStage(error)) {
            return false;
        }
        std::unique_ptr<gpu::GpuRecordContext> ctx;
        gpu::GpuStatus s = _runtime->newRecordContext(ctx);
        if (s && !expand) {
            s = pyroApplyCombustionGpu(*ctx, _field, _device, sub.dt, settings.combustion);
        }
        if (s) {
            s = pyroAdvectFieldsGpu(*ctx, _field, _device, sub.dt, settings.advect, names);
        }
        if (s && correct) {
            s = pyroCorrectCollisionsGpu(*ctx, _field, _device, settings.correctFields);
        }
        if (s && speed) {
            s = pyroCalculateSpeedGpu(*ctx, _field, _device);
        }
        if (s && !microsolvers.empty()) {
            PyroMicrosolverGpu recorder(*_runtime, ctx, hooks.aborted);
            for (const PyroMicrosolverStepConstPtr& step : microsolvers) {
                if (hooks.aborted && hooks.aborted()) {
                    // A microsolver may have submitted work before the stop, and so changed the device copy.
                    _hostCurrent = false;

                    return true;
                }
                if (!step) {
                    continue;
                }
                // One fenced wait per pass keeps a slow device on a large grid inside the wait's limit.
                s = recorder.flush();
                if (!s) {
                    break;
                }
                step->prepareGpu(_field, sub);
                s = step->recordGpu(recorder, _field, _device, sub);
                if (!s) {
                    break;
                }
            }
        }
        if (s) {
            s = ctx->submitAndWait(30'000'000'000ull, hooks.aborted);
        }
        PyroProjectStats projected;
        if (s) {
            s = _projectGpu.step(*_runtime, _field, _device, sub.dt, settings.advect, project, projected);
        }
        _hostCurrent = false;
        if (!s) {
            return fail(error, "pyro step: the GPU solve failed: " + s.message);
        }
        if (stats) {
            stats->converged = stats->converged && projected.converged;
            stats->removedNetDivergence = stats->removedNetDivergence || projected.pressure.removedNetDivergence;
        }

        return true;
    }
#endif
    (void)onGpu;
    // A stop part way returns with the field half stepped; step() sees the abort and reports it.
    const auto stopped = [&hooks]() {
        return hooks.aborted && hooks.aborted();
    };
    try {
        if (!expand) {
            (void)pyroApplyCombustion(_field, sub.dt, settings.combustion);
        }
        if (stopped()) {
            return true;
        }
        pyroAdvectFields(_field, sub.dt, settings.advect, names);
        if (correct) {
            pyroCorrectCollisions(_field, settings.correctFields);
        }
        if (speed) {
            pyroCalculateSpeed(_field);
        }
        for (const PyroMicrosolverStepConstPtr& step : microsolvers) {
            if (stopped()) {
                return true;
            }
            if (step) {
                step->applyCpu(_field, sub);
            }
        }
        if (stopped()) {
            return true;
        }
        const PyroProjectStats projected = _project.step(_field, sub.dt, settings.advect, project);
        if (stats) {
            stats->converged = stats->converged && projected.converged;
            stats->removedNetDivergence = stats->removedNetDivergence || projected.pressure.removedNetDivergence;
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
    if (const std::vector<std::string> added = missingCoreFields(_field, settings); !added.empty()) {
        if (!hostStage(error)) {
            return PyroStepResult::eFailed;
        }
        try {
            for (const std::string& name : added) {
                (void)_field.addScalarField(name, 0.f);
            }
        } catch (const std::exception& e) {
            (void)fail(error, e.what());

            return PyroStepResult::eFailed;
        }
    }
    if ((settings.project.reflection == PyroAdvectionReflection::eSingleProject) && !settings.sourceOnly && _field.hasVelocityLattice() && (_field.staggeredFieldIndex(kPyroReflectionField) < 0)) {
        if (!hostStage(error)) {
            return PyroStepResult::eFailed;
        }
        (void)pyroAddReflectionField(_field);
    }
    if (hooks.collision || pyroAnyGroundPlane(settings.groundPlanes)) {
        try {
            pyroValidateCollisionSettings(settings.collision);
        } catch (const std::invalid_argument& e) {
            (void)fail(error, e.what());

            return PyroStepResult::eFailed;
        }
        if ((_field.scalarFieldIndex(kPyroCollisionField) < 0) || (_field.vectorFieldIndex(kPyroCollisionVelocityField) < 0)) {
            if (!hostStage(error)) {
                return PyroStepResult::eFailed;
            }
            (void)pyroAddCollisionFields(_field, settings.collision);
            _planesCurrent = false;
        }
    } else if (_collisionWritten) {
        if (!hostStage(error)) {
            return PyroStepResult::eFailed;
        }
        clearCollisionFields(_field);
        _collisionWritten = false;
    }
    bool onGpu = usesGpu();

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
                out->substeps = index;

                return PyroStepResult::eAborted;
            }
            const double begin = quantize ? (double)quantizedBoundary(k, count, settings.maxSubsteps) / settings.maxSubsteps : 0.;
            const double end = quantize ? (double)quantizedBoundary(k + 1, count, settings.maxSubsteps) / settings.maxSubsteps : (k + 1.) / count;
            PyroSubstep sub;
            sub.frame = frame;
            sub.fraction = (g + end) / settings.globalSubsteps;
            sub.index = index++;
            sub.dt = quantize ? globalDt * (end - begin) : globalDt / count;
            sub.aborted = hooks.aborted;
            sub.abortedOnAnyThread = hooks.abortedOnAnyThread;
            const bool stepped = substep(settings, hooks, sub, &onGpu, out, error);
            // The substep polls the callback too and may have stopped part way, with or without a
            // failure; the stopped substep counts as run because it may have touched the field.
            if (hooks.aborted && hooks.aborted()) {
                out->substeps = index;

                return PyroStepResult::eAborted;
            }
            if (!stepped) {
                return PyroStepResult::eFailed;
            }
        }
    }
    out->substeps = index;

    return PyroStepResult::eOk;
} // PyroStepper::step

NATRON_NAMESPACE_EXIT

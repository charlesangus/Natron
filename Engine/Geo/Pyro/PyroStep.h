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

#ifndef Engine_Geo_Pyro_PyroStep_h
#define Engine_Geo_Pyro_PyroStep_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroAdvect.h"
#include "Engine/Geo/Pyro/PyroCollision.h"
#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroProject.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileResize.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

namespace gpu {
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

/*
 * One frame of a pyro simulation on a SparseTileField: Global Substeps equal parts, each split
 * into as many substeps as the CFL condition asks for, up to Max Substeps. Every substep runs
 *
 *   source -> resize (the Bounds) -> collision -> combustion -> advect the fields ->
 *   correct collisions -> speed -> microsolvers -> project the velocity
 *
 * where source, collision and the microsolvers are hooks the caller fills, and the fields are
 * advected by the velocity as it stands before the projection step advects it. The speed is the one
 * the microsolvers find, so it does not hold what they and the projection do to the velocity. With a
 * collision hook or a closed ground plane the collision fields (PyroCollision.h) are written on the
 * host every substep that needs it, and the projection takes them as its solid distance and solid
 * velocity. Combustion with expansion runs on the host, because the projection reads its goal
 * divergence from the host copy. Times are in seconds: a frame lasts timeScale / framesPerSecond.
 */

inline constexpr const char* kPyroDensityField = "density";
inline constexpr const char* kPyroTemperatureField = "temperature";

/** @brief Where a substep's resize sets the reset fields back to their background. */
enum class PyroResetRule {
    eDisabled,
    // The tiles the resize added.
    eNewlyOccupied,
    // The tiles the resize removed: they drop their values, so they already come back at the background.
    eNewlyDeoccupied,
    eNewlyOccupiedOrDeoccupied,
};

struct PyroStepSettings {
    double timeScale = 1.;
    double framesPerSecond = 24.;
    int globalSubsteps = 1;
    int maxSubsteps = 1;
    double cflCondition = 1.;
    // Every global substep takes exactly maxSubsteps substeps, whatever the velocity.
    bool fixedSubsteps = false;
    /**
     * @brief The substeps the CFL condition asks for start and end on multiples of 1 / maxSubsteps
     * of the global substep: 3 substeps of 4 last 1/4, 2/4 and 1/4.
     **/
    bool quantizeToMaxSubsteps = false;
    // Each global substep only sources and resizes, in one substep: no combustion, microsolvers, advection or projection.
    bool sourceOnly = false;
    // The bounds are applied at the stepper's first substep and then left alone.
    bool staticBounds = false;
    PyroResetRule resetRule = PyroResetRule::eDisabled;
    // Scalar or vector field names; vel is the velocity.
    std::vector<std::string> resetFields;
    SparseTileResizeSettings bounds;
    PyroAdvectSettings advect;
    PyroProjectSettings project;
    PyroCombustionPassSettings combustion;
    // Adds the speed field and writes it every substep.
    bool calculateSpeed = false;
    // When set, adds this scalar field and has every hourglass filter pass write its strength there.
    std::string filterStrengthField;
    // The Bandwidth of the collision fields; the collision hook rasterizes with the rest.
    PyroCollisionSettings collision;
    // Folded into the collision field after the collision hook.
    PyroGroundPlanes groundPlanes;
    // After advection, the scalar and vector fields named in correctFields go back to their
    // background inside the colliders.
    bool correctCollisions = false;
    std::vector<std::string> correctFields;
};

/** @brief Throws std::invalid_argument for settings no step can run with. */
void pyroValidateStepSettings(const PyroStepSettings& settings);

struct PyroSubstep {
    // The frame being solved, and the part of it solved once this substep is, in (0, 1].
    int frame = 0;
    double fraction = 1.;
    // Counted over the whole frame.
    int index = 0;
    double dt = 0.;
    // PyroStepHooks::aborted and abortedOnAnyThread, for a step that polls while it runs.
    std::function<bool()> aborted;
    std::function<bool()> abortedOnAnyThread;
};

struct PyroStepHooks {
    // Each runs on the host copy of the field, at every substep, when set.
    std::function<void(SparseTileField&, const PyroSubstep&)> source;
    // After the resize: writes the collision fields over the active tiles, with
    // pyroRasterizeCollision(). Setting it makes every substep a host stage.
    std::function<void(SparseTileField&, const PyroSubstep&)> collision;
    // When set, gives each substep's microsolvers, run in order on whichever of the host and device
    // copies the substep solves on. With a GPU runtime set, a step that does not run on the GPU, or
    // whose side input does not fit in its memory, makes the rest of the frame solve on the CPU.
    // Called once a substep, except in substeps that stop after the resize, once the active tiles
    // are the substep's and before the advection; the field's values may be stale. Throws
    // std::exception to fail the frame.
    std::function<std::vector<PyroMicrosolverStepConstPtr>(const SparseTileField&, const PyroSubstep&)> makeMicrosolvers;
    // Polled between substeps and between the phases, microsolvers and solver iterations inside one; true stops the frame.
    // Called only on the thread running step().
    std::function<bool()> aborted;
    // Some of the stops aborted sees, safe to call from any thread, for work a microsolver splits over threads.
    std::function<bool()> abortedOnAnyThread;
};

struct PyroStepStats {
    // The substeps run; on eAborted, those started before the abort, so 0 leaves the field as it was.
    int substeps = 0;
    bool converged = true;
    // A projection removed the mean of the goal divergence over a region with no open side.
    bool removedNetDivergence = false;
    // The index, in its substep's list, of the microsolver that made the frame solve on the CPU
    // though a GPU runtime was set; -1 when none did.
    int cpuMicrosolver = -1;
    // The reason that microsolver gave; may be empty.
    std::string cpuReason;
};

enum class PyroStepResult {
    eOk,
    eFailed,
    eAborted,
};

/** @brief An empty field holding the base fields, density and temperature, both 0 outside. */
SparseTileField pyroMakeField(double voxelSize,
                              double velocityVoxelScale);

/** @brief An upper bound of the speed of the field's velocity. */
double pyroMaxSpeed(const SparseTileField& field);

/** @brief The substeps a time step of dt needs for the CFL condition, in [1, maxSubsteps]. */
int pyroCflSubsteps(const SparseTileField& field,
                    double dt,
                    double cflCondition,
                    int maxSubsteps);

/**
 * @brief Owns a simulation's field between frames and solves frame after frame, on the CPU or
 * with the kernels of a GPU runtime. On the GPU the device copy stays resident from one substep
 * and one frame to the next; the host copy is refreshed only when a host stage needs it.
 **/
class PyroStepper {
public:
    explicit PyroStepper(SparseTileField field);
    ~PyroStepper();

    PyroStepper(const PyroStepper&) = delete;
    PyroStepper& operator=(const PyroStepper&) = delete;

    /**
     * @brief Solves with @p runtime's kernels from now on, or on the CPU when null. The runtime
     * must outlive this stepper or the next call.
     **/
    void setGpu(gpu::GpuRuntime* runtime);

    bool usesGpu() const { return _runtime != nullptr; }

    /** @brief Solves one frame. On eFailed, *error says why and the field is left part-way. */
    PyroStepResult step(int frame,
                        const PyroStepSettings& settings,
                        const PyroStepHooks& hooks,
                        PyroStepStats* stats,
                        std::string* error);

    /** @brief Brings the host copy up to date with the device's. */
    bool syncHost(std::string* error);

    /** @brief The host copy, current after syncHost(). */
    const SparseTileField& field() const { return _field; }

    /** @brief Returns the device buffers to the pool; the host copy must be current. */
    void releaseGpu();

private:
    bool hostStage(std::string* error);
    bool deviceStage(std::string* error);
    /**
     * @brief Adds the resident fields @p steps lack and uploads their side inputs. With a step the
     * GPU does not run, or a side input its memory cannot hold, clears *onGpu, bringing the field
     * back to the host, and names the step in @p stats.
     **/
    bool admitMicrosolvers(const std::vector<PyroMicrosolverStepConstPtr>& steps,
                           const std::function<bool()>& aborted,
                           bool* onGpu,
                           PyroStepStats* stats,
                           std::string* error);
    bool collisionIsCurrent(const PyroStepSettings& settings) const;
    bool substep(const PyroStepSettings& settings,
                 const PyroStepHooks& hooks,
                 const PyroSubstep& sub,
                 bool* onGpu,
                 PyroStepStats* stats,
                 std::string* error);

    SparseTileField _field;
    gpu::GpuRuntime* _runtime = nullptr;
    bool _hostCurrent = true;
    bool _deviceCurrent = false;
    bool _bounded = false;
    // Whether the collision fields hold just the ground planes below, at that background, over the
    // current tiles: with no collision hook they are only rewritten when that changes.
    bool _planesCurrent = false;
    PyroGroundPlanes _planes;
    float _planesBackground = 0.f;
    std::uint64_t _planesTopology = 0;
    // Whether the collision fields may hold a collider or plane, to clear once collision is off.
    bool _collisionWritten = false;
    PyroProjectStepper _project;
#ifdef NATRON_HAVE_GPU
    SparseTileFieldGpu _device;
    PyroProjectStepperGpu _projectGpu;
#endif
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroStep_h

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

#ifndef Engine_Geo_Pyro_PyroMicrosolver_h
#define Engine_Geo_Pyro_PyroMicrosolver_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

namespace gpu {
class GpuRecordContext;
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

struct PyroSubstep;

/*
 * A microsolver as the pyro stepper runs it: one operation on the field, run every substep after
 * advection and collision correction and before the pressure projection, in the order the steps are
 * listed. A step is immutable, its parameters taken when it was made, so the stepper may run it on
 * any substep and on either the CPU or the GPU with the same result.
 */

struct PyroResidentField {
    enum class Type {
        eScalar,
        eVector,
    };

    std::string name;
    Type type = Type::eScalar;
    // A scalar field's is the first component. It is also the field's background.
    SparseTileVec3f defaultValue = { 0.f, 0.f, 0.f };
};

#ifdef NATRON_HAVE_GPU
/**
 * @brief The GPU recording a step adds its work to. The context is replaced by flush(), so a step
 * must not keep it across a flush.
 **/
class PyroMicrosolverGpu {
public:
    /**
     * @brief Records into @p context, which flush() submits and replaces with a new context of
     * @p runtime; @p aborted, when set, stops the wait.
     **/
    PyroMicrosolverGpu(gpu::GpuRuntime& runtime,
                       std::unique_ptr<gpu::GpuRecordContext>& context,
                       std::function<bool()> aborted);

    PyroMicrosolverGpu(const PyroMicrosolverGpu&) = delete;
    PyroMicrosolverGpu& operator=(const PyroMicrosolverGpu&) = delete;

    gpu::GpuRuntime& runtime() const { return _runtime; }

    gpu::GpuRecordContext& context() const { return *_context; }

    /**
     * @brief Submits what is recorded, waits for it, and opens a fresh context: for a step that
     * reads results back or runs a solve with its own submissions, such as an implicit diffusion.
     **/
    gpu::GpuStatus flush();

private:
    gpu::GpuRuntime& _runtime;
    std::unique_ptr<gpu::GpuRecordContext>& _context;
    std::function<bool()> _aborted;
};
#endif

class PyroMicrosolverStep {
public:
    virtual ~PyroMicrosolverStep();

    /**
     * @brief The fields the step reads or writes besides the velocity. The stepper adds each one
     * missing, at its default, before the first substep that runs the step. None by default.
     **/
    virtual std::vector<PyroResidentField> residentFields() const;

    /** @brief Whether the step changes the velocity. False by default. */
    virtual bool writesVelocity() const;

    /**
     * @brief Whether the step can set still air moving, rather than only reshape motion already
     * there. writesVelocity() by default.
     **/
    virtual bool startsMotion() const;

    /**
     * @brief Whether the step sets the velocity background, the air's velocity outside the active
     * tiles. The stepper puts it back to 0 in substeps where no step does. False by default.
     **/
    virtual bool setsVelocityBackground() const;

    /**
     * @brief Whether recordGpu() can run the step; false, with the reason in @p why, makes the
     * frame solve on the CPU. False by default.
     **/
    virtual bool gpuRuns(std::string* why) const;

    /** @brief Runs the step on the host copy of the field. Throws std::exception to fail the frame. */
    virtual void applyCpu(SparseTileField& field,
                          const PyroSubstep& sub) const
        = 0;

    /**
     * @brief What the step leaves undone on @p field: empty, or sentences to show the user. Empty
     * by default. @p field has the fields the step will see when it runs except the resident
     * fields only this step adds, which the note may announce; its values may be stale and, on a
     * substep where another step adds a field, it has no tiles (see pyroMicrosolverNotes()).
     **/
    virtual std::string note(const SparseTileField& field) const;

    /**
     * @brief Changes what recordGpu() needs of the host field but cannot change itself: state with
     * no device copy, such as the velocity background. Runs right before recordGpu(), after the
     * steps listed earlier are recorded, and must leave the topology, the fields and their values
     * alone. Not run on the CPU. Does nothing by default.
     **/
    virtual void prepareGpu(SparseTileField& field,
                            const PyroSubstep& sub) const;

#ifdef NATRON_HAVE_GPU
    /**
     * @brief Puts what recordGpu() reads besides @p field on @p runtime. Runs before any step of
     * the substep is recorded, so an upload refused for lack of device memory (see
     * SparseTileFieldGpu::isOutOfDeviceMemory()) makes the frame solve on the CPU instead of
     * failing it. Does nothing by default.
     **/
    virtual gpu::GpuStatus uploadSideInputs(gpu::GpuRuntime& runtime,
                                            const SparseTileField& field) const;

    /**
     * @brief Records the step on @p device, the upload of @p field, whose topology, field indices
     * and backgrounds are current but whose values may be stale. The stepper orders later work
     * after it. Fails by default.
     **/
    virtual gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     const PyroSubstep& sub) const;
#endif

    /** @brief The resident fields that exist only to show what the step did. None by default. */
    virtual std::vector<std::string> guideFields() const;
};

using PyroMicrosolverStepConstPtr = std::shared_ptr<const PyroMicrosolverStep>;

/**
 * @brief Whether every step of @p steps runs on the GPU; when one does not, false with its reason
 * in @p why and its index in @p refusing.
 **/
bool pyroMicrosolversRunOnGpu(const std::vector<PyroMicrosolverStepConstPtr>& steps,
                              std::string* why,
                              int* refusing = nullptr);

/** @brief Whether a resident field of @p steps is missing from @p field. */
bool pyroMicrosolverFieldsMissing(const SparseTileField& field,
                                  const std::vector<PyroMicrosolverStepConstPtr>& steps);

/**
 * @brief Adds every resident field of @p steps missing from @p field at its default. Throws
 * std::invalid_argument when a name is asked for as both a scalar and a vector, or names the velocity.
 **/
void pyroAddMicrosolverFields(SparseTileField& field,
                              const std::vector<PyroMicrosolverStepConstPtr>& steps);

/**
 * @brief The note() of each step of @p steps, in order (empty for a null step), each made on
 * @p field as it is before the stepper adds the resident fields, plus those the other steps add.
 **/
std::vector<std::string> pyroMicrosolverNotes(const SparseTileField& field,
                                              const std::vector<PyroMicrosolverStepConstPtr>& steps);

/**
 * @brief The simulated time of one frame: how long it lasts, and the seconds from the start of
 * frame 1 to its start, each frame in between lasting what its own Time Scale makes it.
 **/
struct PyroFrameClock {
    int frame = 1;
    double secondsPerFrame = 0.;
    double startSeconds = 0.;
    // Every frame from frame 1 to this one, both included, lasts secondsPerFrame.
    bool uniform = true;
};

/** @brief The clock of frames that all last @p secondsPerFrame. */
PyroFrameClock pyroUniformFrameClock(double secondsPerFrame) WARN_UNUSED_RETURN;

/**
 * @brief The simulated seconds at @p substepTime, frame - 1 plus the part of the frame solved, in
 * @p clock's frame. A uniform clock gives substepTime * secondsPerFrame.
 **/
double pyroFrameClockSeconds(const PyroFrameClock& clock,
                             double substepTime) WARN_UNUSED_RETURN;

/**
 * @brief Gives each frame's PyroFrameClock from the length of every frame since frame 1, added
 * up in the same order whichever frame is asked for first, so a solve going on from a checkpoint
 * or a kept frame sees the very times one solving from Start Frame does.
 **/
class PyroSimulationClock {
public:
    /** @brief The clock of @p frame, @p secondsPerFrameAt giving the simulated seconds a frame lasts. */
    PyroFrameClock at(int frame,
                      const std::function<double(int)>& secondsPerFrameAt) WARN_UNUSED_RETURN;

private:
    // The lengths of frames 1 to _next - 1 are added up in _sum.
    int _next = 1;
    double _sum = 0.;
    double _first = 0.;
    bool _allEqual = true;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroMicrosolver_h

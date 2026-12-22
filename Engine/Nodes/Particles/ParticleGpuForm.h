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

#ifndef Engine_Nodes_Particles_ParticleGpuForm_h
#define Engine_Nodes_Particles_ParticleGpuForm_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/ParticleGpuState.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

class ParticleGpuBirthFrame;
class ParticleGpuBirthItem;

/**
 * @brief What a node in the body of a particle solver does to the particles resident on the
 * device, in place of its renderGeometry(). A solver runs its body on the GPU only when every
 * node of the body has a GPU form that runs for the substep's parameters.
 **/
class ParticleGpuForm {
public:
    virtual ~ParticleGpuForm();

    /**
     * @brief Adds the point attributes the GPU form writes with the parameters at @p time and
     * @p view and the uploaded particles may lack, to be passed to ParticleGpuState::upload() as
     * ensure. The solver asks at every substep's time. None by default.
     **/
    virtual void gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const;

    /**
     * @brief Whether recordGpuForm() at @p time and @p view evaluates the node's side inputs,
     * which must then not reach the particles, or reads the particles back from the device. The
     * solver submits the work recorded before it, so the inputs evaluate and the reads see it
     * with no recording open. False by default: a node with a side input connected then runs on
     * the CPU.
     **/
    virtual bool gpuReadsSideInputs(double time,
                                    ViewSpec view) const;

    /**
     * @brief Whether the GPU form can run with the parameters at @p time and @p view; false
     * with the reason when the node must run on the CPU.
     **/
    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const
        = 0;

    /**
     * @brief Waits for what the GPU form needs before it records at @p time and @p view, such as
     * a compile, without holding up other evaluations of the node. Aborted as soon as
     * @p aborted returns true, whatever is still running; failed, with the reason, when the
     * node must run on the CPU. Done at once by default.
     **/
    virtual ParticleGpuStatusEnum gpuFormReady(double time,
                                               ViewSpec view,
                                               const std::function<bool()>& aborted,
                                               std::string* reason) const;

    /**
     * @brief Records the node's effect on @p state with the parameters at @p time and @p view
     * into @p context, followed by a compute barrier, so later dispatches, other GPU forms'
     * or ParticleGpuState::recordStep()'s, see it. Side inputs evaluate with @p byPassCache.
     * Declined, with the reason in @p error, when what it would record differs from what
     * gpuFormReady() made ready.
     **/
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const
        = 0;
};

/** @brief What ParticleGpuEmitter::gpuEmit() gives birth for: one substep of a particle solver. */
struct ParticleGpuEmitArgs {
    double time = 0.;
    ViewIdx view;
    bool byPassCache = false;
    // The substep's render context, which the side inputs are pulled under.
    RenderContextPtr context;
    AbortableRenderInfoPtr abortInfo;
    std::function<bool()> aborted;
};

/**
 * @brief The births of one substep of an emitter, split so a solver can give every substep of a
 * frame its births before any runs: prepare() and sample() may run on any thread, alongside other
 * substeps' births, and count() runs on the solve thread, substep after substep. Together they
 * give what ParticleGpuEmitter::gpuEmit() gives for the substep.
 **/
class ParticleGpuBirths {
public:
    virtual ~ParticleGpuBirths() = default;

    /**
     * @brief Readies what the births are placed with. False, with @p error set, when gpuEmit()
     * would fail, or when @p aborted returns true.
     **/
    virtual bool prepare(const std::function<bool()>& aborted,
                         std::string* error)
        = 0;

    /**
     * @brief After prepare(): sets the detail attributes of @p particles, a births builder as
     * gpuEmit() takes it, to what the births leave for the next substep, as gpuEmit() would, without
     * adding any point.
     **/
    virtual void count(GeoDetailBuilder& particles) = 0;

    /**
     * @brief After prepare(): appends the births to @p particles, which holds the detail attributes
     * count() was given, as gpuEmit() does. False, with @p error set, when gpuEmit() would fail, or
     * when @p aborted returns true.
     **/
    virtual bool sample(GeoDetailBuilder& particles,
                        const std::function<bool()>& aborted,
                        std::string* error)
        = 0;

    /** @brief On the solve thread: shows the messages gpuEmit() would, @p born being whether the births succeeded. */
    virtual void report(bool born) = 0;

    /**
     * @brief Before prepare(), or before sample() again: lets sample() place the births on the
     * device with @p frame, which outlives sample(), appending points that hold only their
     * defaults to its particles and leaving deviceBirths() to write them. Null places them on the
     * CPU, as do emitters that ignore it.
     **/
    virtual void useDevice(ParticleGpuBirthFrame* /*frame*/)
    {
    }

    /** @brief After sample(): what writes the births on the device, or null when sample() wrote them. */
    virtual std::shared_ptr<ParticleGpuBirthItem> deviceBirths() const
    {
        return std::shared_ptr<ParticleGpuBirthItem>();
    }
};

/**
 * @brief A node in the body of a particle solver that gives birth to particles. With the body on
 * the GPU, the births are placed on the device when the emitter can, else computed on the CPU and the
 * particles born are uploaded.
 **/
class ParticleGpuEmitter {
public:
    virtual ~ParticleGpuEmitter() = default;

    /**
     * @brief On the solve thread, under the substep's context: reads what the births of the
     * substep @p args describes need of the parameters and the inputs, into @p births. Leaves
     * @p births null when the emitter gives birth through gpuEmit() alone, as it does by default.
     * False, with @p error set, when gpuEmit() would fail, or when @p args.aborted returns true.
     **/
    virtual bool gpuBirths(const ParticleGpuEmitArgs& /*args*/,
                           std::unique_ptr<ParticleGpuBirths>* births,
                           std::string* /*error*/)
    {
        births->reset();

        return true;
    }

    /**
     * @brief Appends to @p particles the particles born over the substep @p args describes, as
     * the node's render does to its Particles input, and shows the messages the render shows.
     * @p particles may hold no points, only the particles' point attributes, groups and detail
     * attributes, so the births must depend on nothing but those, the inputs and the parameters;
     * when it does hold the particles, only the detail attributes and the attributes and groups
     * no GPU form writes hold current values. Returns false with @p error set when the render would fail, or
     * when @p args.aborted returns true.
     **/
    virtual bool gpuEmit(GeoDetailBuilder& particles,
                         const ParticleGpuEmitArgs& args,
                         std::string* error)
        = 0;
};

/** @brief The entry points of Engine/Gpu/Kernels/particleforces.slang. */
enum ParticleGpuKernelEnum {
    eParticleGpuKernelForce = 0,
    eParticleGpuKernelWind,
    eParticleGpuKernelDrag,
    eParticleGpuKernelAxis,
    eParticleGpuKernelSpeedLimit,
    eParticleGpuKernelKill,
};

/** @brief The points a dispatch selects: a point group pattern, or one attribute comparison. */
struct ParticleGpuSelection {
    bool byCompare = false;
    // As geoSelectElements() reads it; blank selects every point.
    std::string group;
    // With byCompare: the attribute, component, operator and value text of the comparison.
    GeoAttribCompare compare;
};

/** @brief One dispatch of a particleforces kernel over every chunk of the particles. */
struct ParticleGpuDispatch {
    ParticleGpuKernelEnum kernel = eParticleGpuKernelForce;
    ParticleGpuSelection selection;
    // A numeric point attribute with one component, blank for none, as ParticleForceCommonParams has it.
    std::string scaleAttribute;
    // The kernel's own float4 a, b and c and uint4 u, as particleforces.slang reads them.
    std::array<float, 12> values {};
    std::array<std::uint32_t, 4> flags {};
};

/**
 * @brief A selection and scale on the device, read as Engine/Gpu/Kernels/particleselect.slang reads
 * them, for kernels that select and scale points as the particleforces kernels do.
 **/
struct ParticleGpuSelectionBuffers {
    gpu::GpuBuffer* program = nullptr;
    gpu::GpuBuffer* staticScales = nullptr;
    // A static scale as doubles, for particleScaleDouble(); staticScales when the scale is not static.
    gpu::GpuBuffer* staticDoubles = nullptr;
    std::uint32_t tokens = 0;
    // The scale bits of particleselect.slang's options word.
    std::uint32_t scaleOptions = 0;
    std::uint32_t colScale = 0;
};

namespace ParticleGpu {
/**
 * @brief Whether the GPU reads @p pattern as geoSelectElements() does: false, with the
 * reason, for point numbers, which shift as particles die.
 **/
bool patternRunsOnGpu(std::string_view pattern,
                      std::string* reason);

/**
 * @brief Uploads @p selection and the scale attribute @p scaleAttribute (blank for none) of
 * @p state into @p out, with record()'s errors for them. The buffers live as long as @p context.
 **/
ParticleGpuStatusEnum recordSelection(ParticleGpuState& state,
                                      gpu::GpuRecordContext& context,
                                      const ParticleGpuSelection& selection,
                                      const std::string& scaleAttribute,
                                      ParticleGpuSelectionBuffers* out,
                                      std::string* error);

/**
 * @brief Records @p dispatch over every chunk of @p state, then a compute barrier. A group
 * term or a comparison on an attribute that is not resident is evaluated on state.source(),
 * whose particles keep their values in a body of GPU forms, and uploaded. Fails with @p error
 * set as the CPU node would for a malformed pattern or a bad scale attribute, for point
 * numbers in the pattern, or for a dispatch the device refuses.
 **/
ParticleGpuStatusEnum record(ParticleGpuState& state,
                             gpu::GpuRecordContext& context,
                             const ParticleGpuDispatch& dispatch,
                             std::string* error);
} // namespace ParticleGpu

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleGpuForm_h

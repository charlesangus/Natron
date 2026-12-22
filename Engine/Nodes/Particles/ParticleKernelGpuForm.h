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

#ifndef Engine_Nodes_Particles_ParticleKernelGpuForm_h
#define Engine_Nodes_Particles_ParticleKernelGpuForm_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Nodes/Geometry/GeoKernelCook.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The GPU form of a node of a particle solver's body that cooks a point kernel: its plan
 * against geoKernelResidentGpuTarget(), its GPU compile, started on a thread of its own and
 * waited for with aborts polled, and its recording over the resident particles with the node's
 * input 1 as the second geometry. The node forwards each ParticleGpuForm call to the method of
 * the same name. Thread-safe.
 **/
class ParticleKernelGpuForm {
public:
    /**
     * @brief Fills setup as the node's cook at time and view sees it. particles is the geometry
     * the kernel runs over when recording, null for the calls made before the particles exist.
     **/
    typedef std::function<void(double time, ViewIdx view, const GeoDetail* particles, GeoKernelSetup* setup)> Setup;

    /**
     * @brief owner is the node, which must outlive this. uncompiled starts the reason
     * gpuFormRuns() gives for a kernel that does not compile, followed by the compile error.
     **/
    ParticleKernelGpuForm(const EffectInstance* owner,
                          Setup setup,
                          std::string uncompiled);
    ~ParticleKernelGpuForm();

    ParticleKernelGpuForm(const ParticleKernelGpuForm&) = delete;
    ParticleKernelGpuForm& operator=(const ParticleKernelGpuForm&) = delete;

    /** @brief Holds every GPU compile back by @p milliseconds before it starts. For tests. */
    static void delayCompileForTests(int milliseconds);

    void gpuResidentAttributes(double time,
                               ViewSpec view,
                               std::vector<GeoAttributeDesc>* attributes) const;
    bool gpuReadsSideInputs(double time,
                            ViewSpec view) const WARN_UNUSED_RETURN;
    bool gpuFormRuns(double time,
                     ViewSpec view,
                     std::string* reason) const WARN_UNUSED_RETURN;
    ParticleGpuStatusEnum gpuFormReady(double time,
                                       ViewSpec view,
                                       const std::function<bool()>& aborted,
                                       std::string* reason) const WARN_UNUSED_RETURN;
    ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                        gpu::GpuRecordContext& context,
                                        double time,
                                        ViewSpec view,
                                        bool byPassCache,
                                        std::string* error) const WARN_UNUSED_RETURN;

private:
    // A program's plan against geoKernelResidentGpuTarget() and its GPU compile.
    struct Resident;

    /**
     * @brief The plan of @p program, made once per program and kept for later calls. The
     * GPU compile of the plan is started separately, by gpuFormReady().
     **/
    std::shared_ptr<Resident> resident(const std::shared_ptr<const KernelProgram>& program) const;

    /**
     * @brief The plan of @p program when gpuFormReady() made it and its GPU compile succeeded,
     * otherwise null. Makes no plan.
     **/
    std::shared_ptr<const Resident> compiledResident(const std::shared_ptr<const KernelProgram>& program) const;

    const EffectInstance* const _owner;
    const Setup _setup;
    const std::string _uncompiled;

    mutable std::mutex _residentLock;
    mutable std::shared_ptr<Resident> _resident;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleKernelGpuForm_h

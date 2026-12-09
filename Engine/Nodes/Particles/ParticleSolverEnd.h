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

#ifndef Engine_Nodes_Particles_ParticleSolverEnd_h
#define Engine_Nodes_Particles_ParticleSolverEnd_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/ParticleGpuProfile.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"

#define PLUGINID_NATRON_PARTICLESOLVEREND "ParticleSolverEnd"

#define kParticleSolverEndParamIntegrator "integrator"
#define kParticleSolverEndParamSpace "space"

namespace gpu {
struct TimelineValue;
}

NATRON_NAMESPACE_ENTER

class NanoVdbDeviceGridCache;
class ParticleGpuBirthFrame;
class ParticleGpuDeviceBirths;
class ParticleGpuEmitter;

/**
 * @brief Closes a particle solver: a GeoSolverEnd that, after each substep's body, integrates the
 * points' velocities and positions from their force, advances their age, removes those past
 * their life or marked dead and clears force (GeoParticles::step()).
 **/
class ParticleSolverEnd
    : public GeoSolverEnd {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLESOLVEREND,
        .label = "ParticleSolverEnd",
        .description = "Closes a particle solver opened by the ParticleSolverBegin nodes above it. Particles are the "
                       "points of the geometry. Each frame, or each of Substeps per frame, the nodes between them "
                       "cook and add to each point's force; this node then moves the points by Integrator, adds "
                       "the substep's time in seconds to age, removes the points whose age is past their life or "
                       "whose dead is set, and clears force. An absent mass is 1. Start Frame, Substeps, the "
                       "simulation cache and the loop variables are those of GeoSolverEnd.",
        .grouping = PLUGIN_GROUP_LOOP,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-solver.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = GeoSolverEnd::kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleSolverEnd(node);
    }

    explicit ParticleSolverEnd(NodePtr node);
    virtual ~ParticleSolverEnd();

    GeoParticleIntegratorEnum getIntegrator() const WARN_UNUSED_RETURN;
    GeoParticleSpaceEnum getSpace() const WARN_UNUSED_RETURN;

    /** @brief The innermost particle solver whose body holds @p node; null outside every one. */
    static std::shared_ptr<ParticleSolverEnd> enclosing(const NodePtr& node) WARN_UNUSED_RETURN;

    /** @brief The Space of enclosing(@p node), 3D outside every particle solver. */
    static GeoParticleSpaceEnum spaceEnclosing(const NodePtr& node) WARN_UNUSED_RETURN;

    /** @brief The frames this node has solved with the particles resident on the GPU. */
    std::uint64_t getGpuSolvedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief The frames this node has begun to solve on the GPU, those that went back to the CPU included. */
    std::uint64_t getGpuAttemptedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief The GPU frames that went on from the particles the frame before left on the device. */
    std::uint64_t getResidentFrameCount() const WARN_UNUSED_RETURN;

    /** @brief The views whose particles are kept on the device for their next frame. */
    std::size_t getResidentViewCount() const WARN_UNUSED_RETURN;

    /** @brief The uploads of ParticleCollide collider grids this node's GPU solves have made. */
    std::uint64_t getColliderGridUploadCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Makes every particle solver whose body can run on the GPU run there, however few
     * the particles, so tests can compare small simulations.
     **/
    static void forceGpuPlacementForTests(bool force);

    /**
     * @brief Makes GPU solves give each substep's births as its substep comes, as frames whose
     * substeps differ in their emitters do, so tests can compare them with the frame's births
     * given together.
     **/
    static void disableBirthBatchesForTests(bool disable);

    /**
     * @brief Makes every GPU substep submitted from now on wait on the device for @p until before
     * it runs, so tests can stop a solve with its substeps still queued; null stops holding them.
     **/
    static void holdSubstepsForTests(const gpu::TimelineValue* until);

    /** @brief The profile of the last frame this node solved, on the GPU or the CPU. */
    ParticleSolveProfile lastSolveProfile() const WARN_UNUSED_RETURN;

    /** @brief The frames whose CPU solve has started on some render thread and not yet ended. */
    std::size_t getPendingCpuSolveCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Writes every particle solver's profile lines to @p path from now on, in place of the
     * file NATRON_PARTICLE_PROFILE names; an empty path writes none.
     **/
    static void setSolveProfilePathForTests(const std::string& path);

    struct ResidentParticles;

private:
    // A frame the GPU declined, whose substeps the CPU is solving on one render thread.
    struct CpuSolve {
        std::chrono::steady_clock::time_point started;
        ParticleSolveProfile profile;
        std::uint64_t lastCount = 0;
        int finished = 0;
    };

    enum FrameBirthsEnum {
        eFrameBirthsSampled = 0,
        eFrameBirthsStopped,
        eFrameBirthsFailed,
        // The births do not fit the particles' columns: nothing was reported or uploaded.
        eFrameBirthsUnfit,
    };

    /**
     * @brief The births of every substep of @p solve, emitters in the order of @p emitters within
     * each substep, as the substeps would give them one after the other from @p schema, the
     * births schema the frame starts from. Each substep reads its parameters and inputs under its
     * own context on this thread; the births themselves are placed on the global thread pool.
     * With @p frame, the emitters that can place their births on the device do: their births
     * hold only defaults, @p device has what writes them at the same index, null for the others,
     * and @p waits what their upload waits on. With @p fits, births it refuses end the sampling
     * before anything is reported or uploaded.
     **/
    FrameBirthsEnum sampleFrameBirths(const FrameSolve& solve,
                                      const std::vector<ParticleGpuEmitter*>& emitters,
                                      GeoDetail schema,
                                      const AbortableRenderInfoPtr& render,
                                      const std::function<bool()>& stopped,
                                      std::vector<GeoDetail>* births,
                                      ParticleSolveProfile* profile,
                                      const std::function<bool(const GeoDetail& births)>& fits = {},
                                      ParticleGpuBirthFrame* frame = nullptr,
                                      std::vector<std::shared_ptr<const ParticleGpuDeviceBirths>>* device = nullptr,
                                      std::vector<gpu::TimelineValue>* waits = nullptr) WARN_UNUSED_RETURN;
    virtual FrameSolveEnum solveFrameElsewhere(const FrameSolve& solve,
                                               GeoDetailConstPtr* result) OVERRIDE FINAL WARN_UNUSED_RETURN;
    FrameSolveEnum solveFrameOnGpu(const FrameSolve& solve,
                                   GeoDetailConstPtr* result,
                                   ParticleSolveProfile* profile) WARN_UNUSED_RETURN;
    void publishSolveProfile(const ParticleSolveProfile& profile);
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeSolverKnobs(const KnobPagePtr& page) OVERRIDE FINAL;
    virtual StatusEnum finishSubstep(const GeoDetailConstPtr& bodyOutput,
                                     double frames,
                                     GeoDetailConstPtr* result,
                                     std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onSimulationReset() OVERRIDE FINAL;
    virtual void onFrameCookFailed() OVERRIDE FINAL;
    virtual void appendExtraHashDependents(std::vector<NodePtr>* dependents) const OVERRIDE FINAL;

    KnobChoiceWPtr _integrator;
    KnobChoiceWPtr _space;
    std::atomic<std::uint64_t> _gpuFrames { 0 };
    std::atomic<std::uint64_t> _gpuAttempts { 0 };
    std::atomic<std::uint64_t> _residentFrames { 0 };
    // The ParticleCollide collider grids on the device, kept across frames: a still collider is
    // uploaded once per solve rather than once per frame.
    std::unique_ptr<NanoVdbDeviceGridCache> _colliderGrids;
    // The particles each view's last GPU frame left on the device, from which the next frame goes
    // on without uploading them again.
    std::shared_ptr<ResidentParticles> _resident;
    // The render hash of the series the GPU failed in, which solves on the CPU from then on.
    std::mutex _gpuRefusedLock;
    bool _gpuRefused = false;
    std::uint64_t _gpuRefusedHash = 0;
    mutable std::mutex _profileLock;
    ParticleSolveProfile _lastProfile;
    std::map<std::thread::id, CpuSolve> _cpuSolves;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleSolverEnd_h

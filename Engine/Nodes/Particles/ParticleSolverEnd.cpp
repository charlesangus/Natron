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

#include "ParticleSolverEnd.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/Geo/ParticleGpuState.h"
#include "Engine/GpuWeight.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Particles/PopCollide.h"
#include "Engine/Nodes/Particles/PopGpuForm.h"
#include "Engine/Nodes/Particles/PopInteract.h"
#include "Engine/ParallelRenderArgs.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

std::atomic<bool> gForceGpuPlacement { false };

#ifdef NATRON_HAVE_GPU

// What each substep's integrate, age, kill and compaction weigh, in point nodes.
constexpr double kStepWeight = 3.;

struct BodyStep {
    EffectInstancePtr effect;
    const PopGpuForm* form = nullptr;
    PopGpuEmitter* emitter = nullptr;
};

bool
reachesAny(const NodePtr& node,
           const std::set<NodePtr>& targets,
           std::set<NodePtr>* seen)
{
    if (!node || !seen->insert(node).second) {
        return false;
    }
    if (targets.count(node)) {
        return true;
    }
    for (int i = 0; i < node->getNInputs(); ++i) {
        if (reachesAny(node->getInput(i), targets, seen)) {
            return true;
        }
    }

    return false;
}

/**
 * @brief The nodes from the solver's begin to bodyNode, in cooking order, when each has a GPU
 * form that runs at time or gives birth on the CPU, and the particles go through them one after
 * the other; false with the reason, naming the node, otherwise.
 **/
bool
planBody(const NodePtr& bodyNode,
         const std::vector<NodePtr>& begins,
         double time,
         ViewIdx view,
         std::vector<BodyStep>* steps,
         std::string* reason)
{
    steps->clear();
    const std::set<NodePtr> beginSet(begins.begin(), begins.end());
    std::set<NodePtr> walked;
    NodePtr node = bodyNode;
    NodePtr consumer;
    for (;;) {
        if (!node) {
            *reason = (consumer ? consumer->getFullyQualifiedName() : std::string("the body")) + " does not take the particles from the solver's begin";

            return false;
        }
        const std::string name = node->getFullyQualifiedName();
        if (!walked.insert(node).second) {
            *reason = name + " is in a cycle";

            return false;
        }
        if (beginSet.count(node)) {
            const GeoSolverBegin* const begin = dynamic_cast<const GeoSolverBegin*>(node->getEffectInstance().get());
            if (!begin || (begin->getMethod() != eGeoSolverBeginPrevFrame)) {
                *reason = name + " does not start from the frame before";

                return false;
            }
            break;
        }
        if ((node->getPluginID() == PLUGINID_NATRON_DOT) || node->isNodeDisabled(time)) {
            consumer = node;
            node = node->getPreferredInputNode();
            continue;
        }
        BodyStep step;
        step.effect = node->getEffectInstance();
        step.form = dynamic_cast<const PopGpuForm*>(step.effect.get());
        step.emitter = dynamic_cast<PopGpuEmitter*>(step.effect.get());
        if (!step.form && !step.emitter) {
            *reason = name + " has no GPU form";

            return false;
        }
        for (int i = 1; i < node->getNInputs(); ++i) {
            const NodePtr side = node->getInput(i);
            if (!side) {
                continue;
            }
            std::set<NodePtr> upstream;
            const bool reads = step.emitter || (step.form && step.form->gpuReadsSideInputs(time, view));
            if (!reads || reachesAny(side, beginSet, &upstream)) {
                *reason = name + " branches or merges the particles";

                return false;
            }
        }
        std::string why;
        if (step.form && !step.form->gpuFormRuns(time, view, &why)) {
            *reason = name + ": " + why;

            return false;
        }
        steps->push_back(step);
        consumer = node;
        node = node->getInput(0);
    }
    std::reverse(steps->begin(), steps->end());

    return true;
} // planBody

/**
 * @brief Waits for every GPU form of steps to be ready at time; failed with the reason, naming
 * the node, or aborted as soon as stopped returns true.
 **/
ParticleGpuStatusEnum
readyBody(const std::vector<BodyStep>& steps,
          double time,
          ViewIdx view,
          const std::function<bool()>& stopped,
          std::string* reason)
{
    for (const BodyStep& step : steps) {
        if (!step.form) {
            continue;
        }
        std::string why;
        const ParticleGpuStatusEnum ready = step.form->gpuFormReady(time, view, stopped, &why);
        if (ready != eParticleGpuDone) {
            const NodePtr node = step.effect->getNode();
            *reason = (node ? node->getFullyQualifiedName() : std::string("the body")) + ": " + why;

            return ready;
        }
    }

    return eParticleGpuDone;
}

// The words each particle of detail takes on the device, as ParticleGpuState lays them out.
std::size_t
residentWords(const GeoDetail& detail)
{
    std::size_t words = 1;
    for (std::size_t i = 0; i < detail.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = detail.attribute(eGeoAttribClassPoint, i);
        if (!attribute.isArray() && ((attribute.storage() == eGeoStorageFloat32) || (attribute.storage() == eGeoStorageInt32))) {
            words += (std::size_t)attribute.tupleSize();
        }
    }

    return words;
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

ParticleSolverEnd::ParticleSolverEnd(NodePtr node)
    : GeoSolverEnd(node)
    , _colliderGrids(new NanoVdbDeviceGridCache)
{
}

ParticleSolverEnd::~ParticleSolverEnd()
{
}

const NodeSpec*
ParticleSolverEnd::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

GeoParticleIntegratorEnum
ParticleSolverEnd::getIntegrator() const
{
    KnobChoicePtr integrator = _integrator.lock();

    return integrator ? (GeoParticleIntegratorEnum)integrator->getValue() : eGeoParticleIntegratorSymplecticEuler;
}

GeoParticleSpaceEnum
ParticleSolverEnd::getSpace() const
{
    KnobChoicePtr space = _space.lock();

    return (space && (space->getValue() == (int)eGeoParticleSpace2D)) ? eGeoParticleSpace2D : eGeoParticleSpace3D;
}

std::shared_ptr<ParticleSolverEnd>
ParticleSolverEnd::enclosing(const NodePtr& node)
{
    for (const NodePtr& end : LoopBlocks::enclosingEnds(node)) {
        const EffectInstancePtr effect = end ? end->getEffectInstance() : EffectInstancePtr();
        if (std::shared_ptr<ParticleSolverEnd> solver = std::dynamic_pointer_cast<ParticleSolverEnd>(effect)) {
            return solver;
        }
    }

    return std::shared_ptr<ParticleSolverEnd>();
}

GeoParticleSpaceEnum
ParticleSolverEnd::spaceEnclosing(const NodePtr& node)
{
    const std::shared_ptr<ParticleSolverEnd> solver = enclosing(node);

    return solver ? solver->getSpace() : eGeoParticleSpace3D;
}

void
ParticleSolverEnd::initializeSolverKnobs(const KnobPagePtr& page)
{
    KnobChoicePtr integrator = createKnob<KnobChoice>(tr("Integrator").toStdString());
    integrator->setName(kParticleSolverEndParamIntegrator);
    integrator->setAnimationEnabled(false);
    integrator->setHintToolTip(tr("How each substep moves the particles from their velocity v and their force, over the "
                                  "substep's time in seconds.")
                                   .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("euler", tr("Euler").toStdString(),
                                       tr("Moves P by v, then v by force / mass. The simplest, and the least stable: "
                                          "orbits and springs gain energy.")
                                           .toStdString()));
        options.push_back(ChoiceOption("symplecticEuler", tr("Symplectic Euler").toStdString(),
                                       tr("Moves v by force / mass, then P by the new v. As cheap as Euler, and keeps "
                                          "orbits and springs stable.")
                                           .toStdString()));
        options.push_back(ChoiceOption("constantAcceleration", tr("Constant Acceleration").toStdString(),
                                       tr("Moves P by v and half the substep's change of velocity, then v by force / "
                                          "mass. Exact under a constant force such as gravity.")
                                           .toStdString()));
        integrator->populateChoices(options);
    }
    integrator->setDefaultValue((int)eGeoParticleIntegratorSymplecticEuler);
    page->addKnob(integrator);
    _integrator = integrator;

    KnobChoicePtr space = createKnob<KnobChoice>(tr("Space").toStdString());
    space->setName(kParticleSolverEndParamSpace);
    space->setAnimationEnabled(false);
    space->setHintToolTip(tr("Where the particles move.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("3d", tr("3D").toStdString(),
                                       tr("Anywhere in space.").toStdString()));
        options.push_back(ChoiceOption("2d", tr("2D").toStdString(),
                                       tr("In the z = 0 plane, as on an image in its canonical coordinates: the z of "
                                          "force is ignored, and each substep sets the z of P and v to 0.")
                                           .toStdString()));
        space->populateChoices(options);
    }
    space->setDefaultValue((int)eGeoParticleSpace3D);
    page->addKnob(space);
    _space = space;
}

StatusEnum
ParticleSolverEnd::finishSubstep(const GeoDetailConstPtr& bodyOutput,
                                 double frames,
                                 GeoDetailConstPtr* result,
                                 std::string* errorMessage)
{
    const AppInstancePtr app = getApp();
    const double fps = app ? app->getProjectFrameRate() : 0.;
    const float dt = (fps > 0.) ? (float)(frames / fps) : 0.f;

    try {
        GeoDetailBuilder builder(*bodyOutput);
        geoSdfCollideEndStep(builder);
        GeoParticles::step(builder, getIntegrator(), dt, getSpace() == eGeoParticleSpace2D);
        *result = std::make_shared<const GeoDetail>(builder.finish());
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return eStatusFailed;
    }

    return eStatusOK;
}

std::uint64_t
ParticleSolverEnd::getGpuSolvedFrameCount() const
{
    return _gpuFrames.load();
}

std::uint64_t
ParticleSolverEnd::getGpuAttemptedFrameCount() const
{
    return _gpuAttempts.load();
}

std::uint64_t
ParticleSolverEnd::getColliderGridUploadCount() const
{
    return _colliderGrids->uploadCount();
}

void
ParticleSolverEnd::onSimulationReset()
{
    _colliderGrids->clear();
}

void
ParticleSolverEnd::appendExtraHashDependents(std::vector<NodePtr>* dependents) const
{
    GeoSolverEnd::appendExtraHashDependents(dependents);
    // Space shapes what the body's emitters give birth to, though not every emitter is fed
    // by a begin.
    const NodePtr node = getNode();
    if (node) {
        const std::vector<NodePtr> body = LoopBlocks::bodyNodes(node);
        dependents->insert(dependents->end(), body.begin(), body.end());
    }
}

void
ParticleSolverEnd::forceGpuPlacementForTests(bool force)
{
    gForceGpuPlacement.store(force);
}

GeoSolverEnd::FrameSolveEnum
ParticleSolverEnd::solveFrameElsewhere(const FrameSolve& solve,
                                       GeoDetailConstPtr* result)
{
#ifndef NATRON_HAVE_GPU
    (void)solve;
    (void)result;

    return eFrameSolveDeclined;
#else
    const auto decline = [this](MessageTypeEnum type,
                                const std::string& why) {
        setSolveNote(type, why.empty() ? why : "Ran on the CPU: " + why);

        return eFrameSolveDeclined;
    };
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    if (!gpuContext || !gpuContext->isAvailable() || !solve.previous || !solve.body) {
        return decline(eMessageTypeInfo, std::string());
    }
    const U64 hash = getContextFreeRenderHash();
    {
        std::lock_guard<std::mutex> lock(_gpuRefusedLock);
        if (_gpuRefused && (_gpuRefusedHash == hash)) {
            return eFrameSolveDeclined;
        }
        _gpuRefused = false;
    }
    const auto refuse = [&](const std::string& why) {
        {
            std::lock_guard<std::mutex> lock(_gpuRefusedLock);
            _gpuRefusedHash = hash;
            _gpuRefused = true;
        }

        return decline(eMessageTypeWarning, why);
    };

    const NodePtr bodyNode = solve.body->getNode();
    const std::vector<NodePtr> begins = getBegins();
    std::vector<BodyStep> steps;
    std::string reason;
    {
        ActionContextScope scope(true, solve.context(0));
        if (!planBody(bodyNode, begins, solve.substepTime(0), solve.view, &steps, &reason)) {
            return decline(eMessageTypeInfo, reason);
        }
    }
    if (!ParticleGpuState::accepts(*solve.previous, &reason)) {
        return decline(eMessageTypeInfo, reason);
    }

    bool heavy = false;
    std::vector<GeoAttributeDesc> ensure;
    for (const BodyStep& step : steps) {
        heavy = heavy || dynamic_cast<const PopInteract*>(step.effect.get());
    }
    for (int k = 0; k < solve.substeps; ++k) {
        ActionContextScope scope(true, solve.context(k));
        for (const BodyStep& step : steps) {
            if (step.form) {
                step.form->gpuResidentAttributes(solve.substepTime(k), solve.view, &ensure);
            }
        }
    }
    {
        std::set<std::string> named;
        ensure.erase(std::remove_if(ensure.begin(), ensure.end(), [&](const GeoAttributeDesc& desc) { return !named.insert(desc.name).second; }), ensure.end());
    }
    const double pixels = (double)solve.previous->pointCount() * (double)residentWords(*solve.previous) / 4.;
    const double weight = (double)solve.substeps * ((double)steps.size() + kStepWeight) * kGpuPointWeight;
    if (!gForceGpuPlacement.load() && !gpuWeightAccepts(pixels, weight, heavy)) {
        return decline(eMessageTypeInfo, std::string());
    }
    const std::shared_ptr<void> runtimeHold = gpuContext->holdRuntime();
    gpu::GpuRuntime* const runtime = runtimeHold ? gpuContext->runtime() : nullptr;
    if (!runtime || runtime->isLost()) {
        return decline(eMessageTypeInfo, std::string());
    }

    // The GPU's abort check may run off the render thread, where only the render's own abort
    // flag can be read.
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    const QThread* const renderThread = QThread::currentThread();
    std::atomic<bool> stop { false };
    const std::function<bool()> stopped = [&]() {
        if (stop.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool now = (render && render->isAborted()) || ((QThread::currentThread() == renderThread) && solve.stopped());
        if (now) {
            stop.store(true, std::memory_order_relaxed);
        }

        return now;
    };
    {
        ActionContextScope scope(true, solve.context(0));
        const ParticleGpuStatusEnum ready = readyBody(steps, solve.substepTime(0), solve.view, stopped, &reason);
        if (ready == eParticleGpuAborted) {
            return eFrameSolveStopped;
        }
        if (ready != eParticleGpuDone) {
            return decline(eMessageTypeInfo, reason);
        }
    }

    ++_gpuAttempts;
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(*runtime, *solve.previous, &error, ensure);
    if (!state) {
        return refuse(error);
    }
    const AppInstancePtr app = getApp();
    const double fps = app ? app->getProjectFrameRate() : 0.;
    const float dt = (fps > 0.) ? (float)((1. / (double)solve.substeps) / fps) : 0.f;
    const GeoParticleIntegratorEnum integrator = getIntegrator();
    const bool planar = getSpace() == eGeoParticleSpace2D;

    // Whether a substep's step ran on the particles since they were uploaded.
    bool stepped = false;
    std::unique_ptr<gpu::GpuRecordContext> recording;
    const auto record = [&]() {
        if (recording) {
            return true;
        }
        const gpu::GpuStatus st = runtime->newRecordContext(recording);
        if (!st || !recording) {
            error = "the GPU could not record" + (st.message.empty() ? std::string() : ": " + st.message);
            recording.reset();

            return false;
        }
        recording->setAbortCheck(stopped);

        return true;
    };
    const auto submit = [&]() {
        const gpu::GpuStatus st = runtime->note(recording->submitAndWait(30'000'000'000ull, stopped));
        recording.reset();
        if (st) {
            return eParticleGpuDone;
        }
        if (st.aborted || (st.result == VK_INCOMPLETE)) {
            return eParticleGpuAborted;
        }
        error = "the GPU particle substep failed" + (st.message.empty() ? std::string() : ": " + st.message);

        return eParticleGpuFailed;
    };

    for (int k = 0; k < solve.substeps; ++k) {
        const RenderContextPtr context = solve.context(k);
        const double time = solve.substepTime(k);
        // Knobs the loop drives read the substep's context.
        ActionContextScope scope(true, context);
        if (k > 0) {
            if (!planBody(bodyNode, begins, time, solve.view, &steps, &reason)) {
                return decline(eMessageTypeInfo, reason);
            }
            const ParticleGpuStatusEnum ready = readyBody(steps, time, solve.view, stopped, &reason);
            if (ready == eParticleGpuAborted) {
                return eFrameSolveStopped;
            }
            if (ready != eParticleGpuDone) {
                return decline(eMessageTypeInfo, reason);
            }
        }
        bool collided = false;
        for (const BodyStep& step : steps) {
            if (stopped()) {
                return eFrameSolveStopped;
            }
            if (step.emitter) {
                if (recording) {
                    const ParticleGpuStatusEnum ran = submit();
                    if (ran == eParticleGpuAborted) {
                        return eFrameSolveStopped;
                    }
                    if (ran != eParticleGpuDone) {
                        return refuse(error);
                    }
                }
                PopGpuEmitArgs emitArgs;
                emitArgs.time = time;
                emitArgs.view = solve.view;
                emitArgs.byPassCache = solve.byPassCache;
                emitArgs.context = context;
                emitArgs.abortInfo = render;
                emitArgs.aborted = stopped;
                // The solve on the CPU reports the emitter's own errors, and fails the same way
                // every frame until the inputs change, so the GPU is not tried again before then.
                GeoDetailBuilder particles { GeoDetail(state->source()) };
                // Without the next id, births number from the largest live id, and source() still
                // holds the particles a substep removed. Every emitter that succeeds sets it.
                if (stepped && !state->source().findAttribute(eGeoAttribClassDetail, kGeoParticleDetailNextId)) {
                    GeoDetail live;
                    if (!state->readback(&live, &error)) {
                        return refuse(error);
                    }
                    GeoAttributeDesc desc;
                    desc.name = kGeoParticleDetailNextId;
                    desc.storage = eGeoStorageInt32;
                    geoConformAttribute(particles, eGeoAttribClassDetail, desc).set<std::int32_t>(0, (std::int32_t)GeoParticleBirth::nextId(live));
                }
                if (!step.emitter->gpuEmit(particles, emitArgs, &error)) {
                    return stopped() ? eFrameSolveStopped : refuse(std::string());
                }
                const ParticleGpuAppendEnum appended = state->append(particles.finish(), &error);
                if (appended == eParticleGpuAppendFailed) {
                    return refuse(error);
                }
                if (appended == eParticleGpuAppendColumns) {
                    // The births brought attributes of their own: they are given again to the
                    // particles read back, which then go up with the new columns.
                    GeoDetail live;
                    if (!state->readback(&live, &error)) {
                        return refuse(error);
                    }
                    GeoDetailBuilder again { std::move(live) };
                    if (!step.emitter->gpuEmit(again, emitArgs, &error)) {
                        return stopped() ? eFrameSolveStopped : refuse(std::string());
                    }
                    const GeoDetail next = again.finish();
                    state.reset();
                    state = ParticleGpuState::upload(*runtime, next, &error, ensure);
                    if (!state) {
                        return refuse(error);
                    }
                    stepped = false;
                }
                continue;
            }
            if (recording && step.form->gpuReadsSideInputs(time, solve.view)) {
                const ParticleGpuStatusEnum ran = submit();
                if (ran == eParticleGpuAborted) {
                    return eFrameSolveStopped;
                }
                if (ran != eParticleGpuDone) {
                    return refuse(error);
                }
            }
            if (!record()) {
                return refuse(error);
            }
            ParticleGpuStatusEnum recorded = eParticleGpuFailed;
            if (const PopCollide* collide = dynamic_cast<const PopCollide*>(step.effect.get())) {
                recorded = collide->recordGpuCollide(*state, *recording, time, solve.view, solve.byPassCache, !collided, _colliderGrids.get(), &error);
                collided = true;
            } else {
                recorded = step.form->recordGpuForm(*state, *recording, time, solve.view, solve.byPassCache, &error);
            }
            if (recorded == eParticleGpuAborted) {
                return eFrameSolveStopped;
            }
            if (recorded != eParticleGpuDone) {
                return refuse(error);
            }
        }
        if (!record()) {
            return refuse(error);
        }
        const ParticleGpuStatusEnum recorded = state->recordStep(*recording, integrator, dt, planar, &error);
        if (recorded == eParticleGpuAborted) {
            return eFrameSolveStopped;
        }
        if (recorded != eParticleGpuDone) {
            return refuse(error);
        }
        const ParticleGpuStatusEnum ran = submit();
        if (ran == eParticleGpuAborted) {
            return eFrameSolveStopped;
        }
        if (ran != eParticleGpuDone) {
            return refuse(error);
        }
        stepped = true;
        if (stopped()) {
            return eFrameSolveStopped;
        }
    }

    GeoDetail out;
    if (!state->readback(&out, &error)) {
        return refuse(error);
    }
    // The substep's collisions ended with its step, as finishSubstep() ends them.
    GeoDetailBuilder ended { std::move(out) };
    geoSdfCollideEndStep(ended);
    *result = std::make_shared<const GeoDetail>(ended.finish());
    ++_gpuFrames;
    setSolveNote(eMessageTypeInfo, std::string());

    return eFrameSolveDone;
#endif // NATRON_HAVE_GPU
} // ParticleSolverEnd::solveFrameElsewhere

NATRON_NAMESPACE_EXIT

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
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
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
#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/Geo/ParticleGpuState.h"
#include "Engine/GpuWeight.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Particles/ParticleCollide.h"
#include "Engine/Nodes/Particles/ParticleGpuBirthTables.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/Nodes/Particles/ParticleInteract.h"
#include "Engine/ParallelRenderArgs.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

struct ParticleSolverEnd::ResidentParticles {
    struct Slot {
        std::unique_ptr<ParticleGpuState> state;
        // The frame's output, as upload(output, ensure) would leave the state.
        std::weak_ptr<const GeoDetail> result;
        U64 hash = 0;
        int frame = 0;
        const void* runtime = nullptr;
        std::vector<GeoAttributeDesc> ensure;
        // Which keep this is: an eviction callback of an earlier keep of the same state, still
        // running, must not drop this one.
        std::uint64_t generation = 0;
    };

    std::mutex mutex;
    std::map<int, Slot> views;
    std::atomic<std::uint64_t> generations { 0 };

    // Slots are handed out rather than destroyed under the lock, so their device memory is freed
    // outside it.
    Slot take(int view)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const std::map<int, Slot>::iterator it = views.find(view);
        if (it == views.end()) {
            return Slot();
        }
        Slot taken = std::move(it->second);
        views.erase(it);

        return taken;
    }

    Slot takeIfHolding(int view,
                       std::uint64_t generation)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const std::map<int, Slot>::iterator it = views.find(view);
        if ((it == views.end()) || (it->second.generation != generation)) {
            return Slot();
        }
        Slot taken = std::move(it->second);
        views.erase(it);

        return taken;
    }

    template <typename Pred>
    std::vector<Slot> takeAll(Pred pred)
    {
        std::vector<Slot> taken;
        std::lock_guard<std::mutex> lock(mutex);
        for (std::map<int, Slot>::iterator it = views.begin(); it != views.end();) {
            if (pred(it->second)) {
                taken.push_back(std::move(it->second));
                it = views.erase(it);
            } else {
                ++it;
            }
        }

        return taken;
    }

    void keep(int view,
              Slot slot)
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::swap(views[view], slot);
    }
};

namespace {

std::atomic<bool> gForceGpuPlacement { false };
std::atomic<bool> gNoBirthBatches { false };

struct ProfileSink {
    std::mutex lock;
    std::string path;
    std::atomic<bool> enabled { false };
};

ProfileSink&
profileSink()
{
    // Never destroyed: a render thread may still finish a frame while the process exits.
    static ProfileSink* const sink = []() {
        ProfileSink* made = new ProfileSink;
        const char* const path = std::getenv("NATRON_PARTICLE_PROFILE");
        if (path && *path) {
            made->path = path;
            made->enabled.store(true);
        }

        return made;
    }();

    return *sink;
}

void
appendJsonNumber(std::string* line,
                 const char* key,
                 double value)
{
    char buffer[64];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 3);
    *line += ",\"";
    *line += key;
    *line += "\":";
    line->append(buffer, r.ptr);
}

void
appendJsonInteger(std::string* line,
                  const char* key,
                  std::uint64_t value)
{
    *line += ",\"";
    *line += key;
    *line += "\":";
    *line += std::to_string(value);
}

std::string
jsonString(const std::string& text)
{
    std::string quoted = "\"";
    for (const char c : text) {
        if ((c == '"') || (c == '\\')) {
            quoted += '\\';
            quoted += c;
        } else if ((unsigned char)c < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)(unsigned char)c);
            quoted += escaped;
        } else {
            quoted += c;
        }
    }

    return quoted + "\"";
}

std::string
profileJsonLine(const std::string& node,
                const ParticleSolveProfile& profile)
{
    std::string line = "{\"node\":" + jsonString(node);
    line += ",\"frame\":" + std::to_string(profile.frame);
    line += ",\"view\":" + std::to_string(profile.view);
    line += profile.gpu ? ",\"path\":\"gpu\"" : ",\"path\":\"cpu\"";
    appendJsonInteger(&line, "live", profile.live);
    appendJsonInteger(&line, "births", profile.births);
    line += ",\"substeps\":" + std::to_string(profile.substeps);
    appendJsonInteger(&line, "upload_bytes", profile.transfers.uploadBytes);
    appendJsonNumber(&line, "upload_ms", profile.transfers.uploadMs);
    appendJsonInteger(&line, "birth_uploads", profile.transfers.birthUploads);
    appendJsonInteger(&line, "readback_bytes", profile.transfers.readbackBytes);
    appendJsonNumber(&line, "readback_ms", profile.transfers.readbackMs);
    appendJsonNumber(&line, "readback_sync_ms", profile.transfers.readbackSyncMs);
    appendJsonNumber(&line, "readback_dma_ms", profile.transfers.readbackDmaMs);
    appendJsonNumber(&line, "readback_build_ms", profile.transfers.readbackBuildMs);
    appendJsonInteger(&line, "sync_counts_calls", profile.transfers.syncCountsCalls);
    appendJsonNumber(&line, "sync_counts_ms", profile.transfers.syncCountsMs);
    appendJsonInteger(&line, "submits", profile.submits);
    appendJsonInteger(&line, "waits", profile.waits);
    appendJsonNumber(&line, "wait_ms", profile.waitMs);
    appendJsonInteger(&line, "rebases", profile.rebases);
    appendJsonNumber(&line, "rebase_ms", profile.rebaseMs);
    appendJsonNumber(&line, "birth_cpu_ms", profile.birthCpuMs);
    appendJsonInteger(&line, "birth_batches", profile.birthBatches);
    appendJsonInteger(&line, "gpu_births", profile.gpuBirths);
    appendJsonInteger(&line, "birth_table_uploads", profile.birthTableUploads);
    appendJsonNumber(&line, "record_ms", profile.recordMs);
    appendJsonNumber(&line, "total_ms", profile.totalMs);
    line += profile.residentHit ? ",\"resident_hit\":true}\n" : ",\"resident_hit\":false}\n";

    return line;
}

#ifdef NATRON_HAVE_GPU

// What each substep's integrate, age, kill and compaction weigh, in point nodes.
constexpr double kStepWeight = 3.;

struct HeldSubsteps {
    std::mutex lock;
    bool held = false;
    gpu::TimelineValue until;
};

HeldSubsteps&
heldSubsteps()
{
    static HeldSubsteps held;

    return held;
}

struct BodyStep {
    EffectInstancePtr effect;
    const ParticleGpuForm* form = nullptr;
    ParticleGpuEmitter* emitter = nullptr;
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
        step.form = dynamic_cast<const ParticleGpuForm*>(step.effect.get());
        step.emitter = dynamic_cast<ParticleGpuEmitter*>(step.effect.get());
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

struct ResidentRegistry {
    std::mutex mutex;
    std::vector<std::weak_ptr<ParticleSolverEnd::ResidentParticles>> all;
};

ResidentRegistry&
residentRegistry()
{
    static ResidentRegistry* registry = new ResidentRegistry;

    return *registry;
}

std::vector<std::shared_ptr<ParticleSolverEnd::ResidentParticles>>
liveResidents()
{
    ResidentRegistry& registry = residentRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    std::vector<std::shared_ptr<ParticleSolverEnd::ResidentParticles>> live;
    std::vector<std::weak_ptr<ParticleSolverEnd::ResidentParticles>> kept;
    for (const std::weak_ptr<ParticleSolverEnd::ResidentParticles>& weak : registry.all) {
        if (std::shared_ptr<ParticleSolverEnd::ResidentParticles> resident = weak.lock()) {
            live.push_back(resident);
            kept.push_back(weak);
        }
    }
    registry.all.swap(kept);

    return live;
}

void
registerResident(const std::shared_ptr<ParticleSolverEnd::ResidentParticles>& resident)
{
    static std::once_flag registered;
    std::call_once(registered, []() {
        GpuContext::addLossReleaser([]() {
            for (const std::shared_ptr<ParticleSolverEnd::ResidentParticles>& r : liveResidents()) {
                (void)r->takeAll([](const ParticleSolverEnd::ResidentParticles::Slot&) { return true; });
            }
        });
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) {
            const void* const gone = &runtime;
            for (const std::shared_ptr<ParticleSolverEnd::ResidentParticles>& r : liveResidents()) {
                (void)r->takeAll([gone](const ParticleSolverEnd::ResidentParticles::Slot& slot) { return slot.runtime == gone; });
            }

            return true;
        });
    });
    ResidentRegistry& registry = residentRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.all.push_back(resident);
}

// A solve's substeps, each submitted after the one before it on a timeline of its own, so the host
// records the next substep and gives birth to its particles while the device runs the last one.
class SubstepChain {
public:
    explicit SubstepChain(gpu::GpuRuntime& runtime)
        : _runtime(runtime)
    {
    }

    // The device keeps what the substeps still queued use, and holds back the state's buffers they
    // bind from reuse, until they have run, so the state may go at once after this.
    ~SubstepChain()
    {
        drain();
        if (_timeline != VK_NULL_HANDLE) {
            gpu::GpuDevice& device = _runtime.device();
            const VkDevice vk = device.device();
            device.destroyWhenRetired([vk, semaphore = _timeline]() { vkDestroySemaphore(vk, semaphore, nullptr); });
        }
    }

    SubstepChain(const SubstepChain&) = delete;
    SubstepChain& operator=(const SubstepChain&) = delete;

    // The context the next submit sends, made on first use.
    gpu::GpuRecordContext* recording(const std::function<bool()>& stopped,
                                     std::string* error)
    {
        if (_recording) {
            return _recording.get();
        }
        gpu::GpuStatus st;
        if (_timeline == VK_NULL_HANDLE) {
            st = _runtime.note(_runtime.device().createTimelineSemaphore(0, _timeline));
            if (!st) {
                _timeline = VK_NULL_HANDLE;
            }
        }
        if (st) {
            st = _runtime.newRecordContext(_recording);
        }
        if (!st || !_recording) {
            *error = "the GPU could not record" + (st.message.empty() ? std::string() : ": " + st.message);
            _recording.reset();

            return nullptr;
        }
        _recording->setAbortCheck(stopped);
        {
            HeldSubsteps& held = heldSubsteps();
            std::lock_guard<std::mutex> lock(held.lock);
            if (held.held) {
                _recording->waitTimeline(held.until);
            }
        }

        return _recording.get();
    }

    // Where the recording's uploads go: its submit waits for them.
    std::vector<gpu::TimelineValue>* uploads()
    {
        return &_uploads;
    }

    ParticleGpuStatusEnum submit(const std::function<bool()>& stopped,
                                 ParticleSolveProfile* profile,
                                 std::string* error)
    {
        if (!_recording) {
            return eParticleGpuDone;
        }
        std::vector<gpu::TimelineValue> waits = _uploads;
        if (_submitted > 0) {
            waits.push_back(gpu::TimelineValue { _timeline, _submitted });
        }
        const gpu::TimelineValue signal { _timeline, _submitted + 1 };
        const gpu::GpuStatus st = _runtime.note(_recording->submit(waits, signal, stopped));
        ++profile->submits;
        if (st || st.aborted) {
            // An aborted context still reaches its signal, having submitted its waits alone.
            _submitted = signal.value;
            _inFlight.emplace_back(signal.value, std::move(_recording));
            _uploads.clear();
        } else {
            dropRecording();
        }
        if (st) {
            return eParticleGpuDone;
        }
        if (st.aborted || (st.result == VK_INCOMPLETE)) {
            return eParticleGpuAborted;
        }
        *error = "the GPU particle substep failed" + (st.message.empty() ? std::string() : ": " + st.message);

        return eParticleGpuFailed;
    }

    // Submits the recording and blocks until the device has run every substep submitted, asking
    // stopped as it waits.
    ParticleGpuStatusEnum finish(const std::function<bool()>& stopped,
                                 ParticleSolveProfile* profile,
                                 std::string* error)
    {
        const ParticleGpuStatusEnum submitted = submit(stopped, profile, error);
        if (submitted != eParticleGpuDone) {
            return submitted;
        }
        if (_submitted <= _reached) {
            return eParticleGpuDone;
        }
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        ++profile->waits;
        gpu::GpuStatus st;
        bool late = false;
        // Each substep gets the timeout on its own, so that only a device that stops making
        // progress fails, however many substeps the frame has.
        std::chrono::steady_clock::time_point progressed = started;
        while (_reached < _submitted) {
            st = _runtime.device().waitSemaphore(_timeline, _reached + 1, kChainWaitSliceNs);
            if (st) {
                ++_reached;
                progressed = std::chrono::steady_clock::now();
                continue;
            }
            if ((st.result != VK_TIMEOUT) || stopped()) {
                break;
            }
            late = std::chrono::steady_clock::now() - progressed > std::chrono::nanoseconds(kSubstepTimeoutNs);
            if (late) {
                break;
            }
        }
        profile->waitMs += particleProfileMsSince(started);
        releaseReached();
        if (_reached < _submitted) {
            if ((st.result == VK_TIMEOUT) && !late) {
                return eParticleGpuAborted;
            }
            if (late) {
                // As submitAndWait() does: work that never ends may still use what it binds, so
                // nothing it holds is freed, and the device is not used again.
                std::fprintf(stderr, "ParticleSolverEnd: a GPU particle substep did not finish within %llu ms; the GPU device is treated as lost\n",
                             static_cast<unsigned long long>(kSubstepTimeoutNs / 1000000));
                _runtime.device().abandonInFlightWork("ParticleSolverEnd substep");
                st = gpu::GpuStatus { VK_ERROR_DEVICE_LOST, "the device work timed out" };
            }
            *error = "the GPU particle substep failed" + (st.message.empty() ? std::string() : ": " + st.message);
            (void)_runtime.note(st);

            return eParticleGpuFailed;
        }

        return eParticleGpuDone;
    }

private:
    using InFlight = std::pair<std::uint64_t, std::unique_ptr<gpu::GpuRecordContext>>;

    static constexpr std::uint64_t kChainWaitSliceNs = 20'000'000ull;
    // As long as submitAndWait() gives one substep by default.
    static constexpr std::uint64_t kSubstepTimeoutNs = 30'000'000'000ull;

    // A context never submitted holds the host memory of its uploads, which may still be read.
    void dropRecording()
    {
        for (const gpu::TimelineValue& upload : _uploads) {
            (void)_runtime.wait(upload);
        }
        _uploads.clear();
        _recording.reset();
    }

    void releaseReached()
    {
        _inFlight.erase(std::remove_if(_inFlight.begin(), _inFlight.end(), [this](const InFlight& f) { return f.first <= _reached; }), _inFlight.end());
    }

    // Never waits for the substeps still queued: a stopped solve returns at once, and the device
    // holds back what they use until they have run.
    void drain()
    {
        dropRecording();
        gpu::GpuDevice& device = _runtime.device();
        if ((_runtime.isLost() || device.isLost()) && !device.hasAbandonedWork()) {
            device.drainQueues();
            _inFlight.clear();

            return;
        }
        while (!_inFlight.empty() && _inFlight.front().second->retireAfter(gpu::TimelineValue { _timeline, _inFlight.front().first })) {
            _inFlight.erase(_inFlight.begin());
        }
        if (_inFlight.empty()) {
            return;
        }
        if (!_runtime.wait(gpu::TimelineValue { _timeline, _submitted })) {
            device.abandonInFlightWork("ParticleSolverEnd substep");
            for (InFlight& f : _inFlight) {
                (void)f.second->retireAfter(gpu::TimelineValue { _timeline, f.first });
            }
        }
        _inFlight.clear();
    }

    gpu::GpuRuntime& _runtime;
    VkSemaphore _timeline = VK_NULL_HANDLE;
    std::uint64_t _submitted = 0;
    std::uint64_t _reached = 0;
    std::unique_ptr<gpu::GpuRecordContext> _recording;
    std::vector<gpu::TimelineValue> _uploads;
    std::vector<InFlight> _inFlight;
};
#endif // NATRON_HAVE_GPU

} // anonymous namespace

ParticleSolverEnd::ParticleSolverEnd(NodePtr node)
    : GeoSolverEnd(node)
    , _colliderGrids(new NanoVdbDeviceGridCache)
    , _resident(std::make_shared<ResidentParticles>())
{
#ifdef NATRON_HAVE_GPU
    registerResident(_resident);
#endif
}

ParticleSolverEnd::~ParticleSolverEnd()
{
    // A loss releaser or an eviction may hold the holder a while longer; the particles go with the node.
    (void)_resident->takeAll([](const ResidentParticles::Slot&) { return true; });
    ParticleGpuBirthTables::forget(this);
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

    ParticleSolveProfile solved;
    {
        std::lock_guard<std::mutex> lock(_profileLock);
        const std::map<std::thread::id, CpuSolve>::iterator found = _cpuSolves.find(std::this_thread::get_id());
        if (found == _cpuSolves.end()) {
            return eStatusOK;
        }
        CpuSolve& cpu = found->second;
        const std::uint64_t bodyCount = (std::uint64_t)bodyOutput->pointCount();
        if (bodyCount > cpu.lastCount) {
            cpu.profile.births += bodyCount - cpu.lastCount;
        }
        cpu.lastCount = (std::uint64_t)(*result)->pointCount();
        if (++cpu.finished < cpu.profile.substeps) {
            return eStatusOK;
        }
        solved = cpu.profile;
        solved.live = cpu.lastCount;
        solved.totalMs = particleProfileMsSince(cpu.started);
        _cpuSolves.erase(found);
    }
    publishSolveProfile(solved);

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
ParticleSolverEnd::getResidentFrameCount() const
{
    return _residentFrames.load();
}

std::size_t
ParticleSolverEnd::getResidentViewCount() const
{
    std::lock_guard<std::mutex> lock(_resident->mutex);

    return _resident->views.size();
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
    (void)_resident->takeAll([](const ResidentParticles::Slot&) { return true; });
}

void
ParticleSolverEnd::onFrameCookFailed()
{
    std::lock_guard<std::mutex> lock(_profileLock);
    _cpuSolves.erase(std::this_thread::get_id());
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

void
ParticleSolverEnd::disableBirthBatchesForTests(bool disable)
{
    gNoBirthBatches.store(disable);
}

void
ParticleSolverEnd::holdSubstepsForTests(const gpu::TimelineValue* until)
{
#ifdef NATRON_HAVE_GPU
    HeldSubsteps& held = heldSubsteps();
    std::lock_guard<std::mutex> lock(held.lock);
    held.held = until != nullptr;
    held.until = until ? *until : gpu::TimelineValue();
#else
    (void)until;
#endif
}

ParticleSolveProfile
ParticleSolverEnd::lastSolveProfile() const
{
    std::lock_guard<std::mutex> lock(_profileLock);

    return _lastProfile;
}

std::size_t
ParticleSolverEnd::getPendingCpuSolveCount() const
{
    std::lock_guard<std::mutex> lock(_profileLock);

    return _cpuSolves.size();
}

void
ParticleSolverEnd::setSolveProfilePathForTests(const std::string& path)
{
    ProfileSink& sink = profileSink();
    std::lock_guard<std::mutex> lock(sink.lock);

    sink.path = path;
    sink.enabled.store(!path.empty());
}

void
ParticleSolverEnd::publishSolveProfile(const ParticleSolveProfile& profile)
{
    {
        std::lock_guard<std::mutex> lock(_profileLock);
        _lastProfile = profile;
    }
    ProfileSink& sink = profileSink();
    if (!sink.enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const NodePtr node = getNode();
    const std::string line = profileJsonLine(node ? node->getFullyQualifiedName() : std::string(), profile);
    std::lock_guard<std::mutex> lock(sink.lock);
    if (sink.path.empty()) {
        return;
    }
    if (std::FILE* const file = std::fopen(sink.path.c_str(), "a")) {
        std::fwrite(line.data(), 1, line.size(), file);
        std::fclose(file);
    }
}

GeoSolverEnd::FrameSolveEnum
ParticleSolverEnd::solveFrameElsewhere(const FrameSolve& solve,
                                       GeoDetailConstPtr* result)
{
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    ParticleSolveProfile profile;
    profile.frame = solve.frame;
    profile.view = (int)solve.view;
    profile.substeps = solve.substeps;
    const FrameSolveEnum solved = solveFrameOnGpu(solve, result, &profile);
    if ((solved == eFrameSolveDone) && *result) {
        profile.gpu = true;
        profile.live = (std::uint64_t)(*result)->pointCount();
        profile.totalMs = particleProfileMsSince(started);
        {
            std::lock_guard<std::mutex> lock(_profileLock);
            _cpuSolves.erase(std::this_thread::get_id());
        }
        publishSolveProfile(profile);
    } else if (solved != eFrameSolveStopped) {
        // A frame done without a result is cooked on the CPU as a declined one is.
        CpuSolve cpu;
        cpu.started = started;
        cpu.profile.frame = solve.frame;
        cpu.profile.view = (int)solve.view;
        cpu.profile.substeps = solve.substeps;
        cpu.lastCount = solve.previous ? (std::uint64_t)solve.previous->pointCount() : 0;
        std::lock_guard<std::mutex> lock(_profileLock);
        _cpuSolves[std::this_thread::get_id()] = cpu;
    }

    return solved;
}

ParticleSolverEnd::FrameBirthsEnum
ParticleSolverEnd::sampleFrameBirths(const FrameSolve& solve,
                                     const std::vector<ParticleGpuEmitter*>& emitters,
                                     GeoDetail schema,
                                     const AbortableRenderInfoPtr& render,
                                     const std::function<bool()>& stopped,
                                     std::vector<GeoDetail>* births,
                                     ParticleSolveProfile* profile,
                                     const std::function<bool(const GeoDetail& births)>& fits,
                                     ParticleGpuBirthFrame* frame,
                                     std::vector<std::shared_ptr<const ParticleGpuDeviceBirths>>* device,
                                     std::vector<gpu::TimelineValue>* waits)
{
    births->clear();
    if (device) {
        device->clear();
    }
    if (!device || !waits) {
        frame = nullptr;
    }
    struct Item {
        std::unique_ptr<ParticleGpuBirths> births;
        std::unique_ptr<GeoDetailBuilder> particles;
        // What the particles start from, for placing the births on the CPU after all.
        std::unique_ptr<GeoDetail> start;
        std::string error;
        bool failed = false;
        bool again = false;
    };
    const std::size_t perSubstep = emitters.size();
    const std::size_t count = (std::size_t)solve.substeps * perSubstep;
    std::vector<Item> items(count);
    const auto argsOf = [&](int k) {
        ParticleGpuEmitArgs args;
        args.time = solve.substepTime(k);
        args.view = solve.view;
        args.byPassCache = solve.byPassCache;
        args.context = solve.context(k);
        args.abortInfo = render;
        args.aborted = stopped;

        return args;
    };
    const auto outcome = [&]() {
        return stopped() ? eFrameBirthsStopped : eFrameBirthsFailed;
    };

    for (int k = 0; k < solve.substeps; ++k) {
        const ParticleGpuEmitArgs args = argsOf(k);
        ActionContextScope scope(true, args.context);
        for (std::size_t e = 0; e < perSubstep; ++e) {
            if (stopped()) {
                return eFrameBirthsStopped;
            }
            Item& item = items[(std::size_t)k * perSubstep + e];
            if (!emitters[e]->gpuBirths(args, &item.births, &item.error)) {
                return outcome();
            }
            if (item.births) {
                item.births->useDevice(frame);
            }
        }
    }

    const auto anyFailed = [&]() {
        for (const Item& item : items) {
            if (item.failed) {
                return true;
            }
        }

        return false;
    };
    geoParallelFor(
        count, [&](std::size_t i) {
            Item& item = items[i];
            if (item.births && !stopped()) {
                item.failed = !item.births->prepare(stopped, &item.error);
            }
        },
        2);
    if (stopped()) {
        return eFrameBirthsStopped;
    }
    if (anyFailed()) {
        return eFrameBirthsFailed;
    }

    // The carries and the ids each substep starts from follow from the births before it, and
    // are cheap to work out one after the other; the placements that follow from them are not.
    GeoDetailBuilder seed { std::move(schema) };
    for (int k = 0; k < solve.substeps; ++k) {
        const ParticleGpuEmitArgs args = argsOf(k);
        ActionContextScope scope(true, args.context);
        for (std::size_t e = 0; e < perSubstep; ++e) {
            if (stopped()) {
                return eFrameBirthsStopped;
            }
            Item& item = items[(std::size_t)k * perSubstep + e];
            item.particles = std::make_unique<GeoDetailBuilder>(GeoDetail(seed.detail()));
            if (item.births) {
                if (frame) {
                    item.start = std::make_unique<GeoDetail>(seed.detail());
                }
                item.births->count(seed);
                continue;
            }
            if (!emitters[e]->gpuEmit(*item.particles, args, &item.error)) {
                return outcome();
            }
            const GeoDetail& emitted = item.particles->detail();
            const std::size_t element = 0;
            for (std::size_t i = 0; i < emitted.attributeCount(eGeoAttribClassDetail); ++i) {
                const GeoAttribute& attribute = emitted.attribute(eGeoAttribClassDetail, i);
                GeoAttribute& target = geoConformAttribute(seed, eGeoAttribClassDetail, attribute.desc());
                geoCopyAttributeElements(attribute, std::span<const std::size_t>(&element, 1), target, std::span<const std::size_t>(&element, 1));
            }
        }
    }

    geoParallelFor(
        count, [&](std::size_t i) {
            Item& item = items[i];
            if (item.births && !stopped()) {
                item.failed = !item.births->sample(*item.particles, stopped, &item.error);
            }
        },
        2);
    if (stopped()) {
        return eFrameBirthsStopped;
    }
    if (anyFailed()) {
        return eFrameBirthsFailed;
    }
    if (fits) {
        for (const Item& item : items) {
            if (!fits(item.particles->detail())) {
                return eFrameBirthsUnfit;
            }
        }
    }

    if (frame) {
        std::vector<std::shared_ptr<ParticleGpuBirthItem>> placed;
        for (Item& item : items) {
            if (item.births && item.births->deviceBirths()) {
                placed.push_back(item.births->deviceBirths());
            }
        }
        std::string uploadError;
        const bool uploaded = !placed.empty() && frame->upload(placed, waits, &uploadError);
        if (uploaded) {
            ++profile->transfers.birthUploads;
        } else if (!placed.empty()) {
            for (Item& item : items) {
                if (item.births && item.births->deviceBirths() && item.start) {
                    item.births->useDevice(nullptr);
                    item.particles = std::make_unique<GeoDetailBuilder>(std::move(*item.start));
                    item.again = true;
                }
            }
            geoParallelFor(
                count, [&](std::size_t i) {
                    Item& item = items[i];
                    if (item.again && !stopped()) {
                        item.failed = !item.births->sample(*item.particles, stopped, &item.error);
                    }
                },
                2);
            if (stopped()) {
                return eFrameBirthsStopped;
            }
            if (anyFailed()) {
                return eFrameBirthsFailed;
            }
        }
        for (Item& item : items) {
            const std::shared_ptr<ParticleGpuBirthItem> onDevice = item.births ? item.births->deviceBirths() : nullptr;
            if (onDevice) {
                profile->gpuBirths += onDevice->births;
            }
            device->push_back(onDevice);
        }
        profile->birthTableUploads += frame->uploads();
        profile->transfers.uploadBytes += frame->uploadBytes();
    }
    for (Item& item : items) {
        if (item.births) {
            item.births->report(true);
        }
    }
    births->reserve(count);
    for (Item& item : items) {
        births->push_back(item.particles->finish());
    }
    profile->birthBatches = 1;

    return eFrameBirthsSampled;
} // ParticleSolverEnd::sampleFrameBirths

GeoSolverEnd::FrameSolveEnum
ParticleSolverEnd::solveFrameOnGpu(const FrameSolve& solve,
                                   GeoDetailConstPtr* result,
                                   ParticleSolveProfile* profile)
{
#ifndef NATRON_HAVE_GPU
    (void)solve;
    (void)result;
    (void)profile;

    return eFrameSolveDeclined;
#else
    // Taken whatever this frame does: a frame that is not solved here leaves nothing to go on from.
    ResidentParticles::Slot kept = _resident->take((int)solve.view);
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
        heavy = heavy || dynamic_cast<const ParticleInteract*>(step.effect.get());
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
    // A recording the stop cut short fails like any other, and the GPU would then be refused
    // for this hash, sending every later walk of the series to the CPU.
    const auto refuse = [&](const std::string& why) {
        if (stopped()) {
            return eFrameSolveStopped;
        }
        {
            std::lock_guard<std::mutex> lock(_gpuRefusedLock);
            _gpuRefusedHash = hash;
            _gpuRefused = true;
        }

        return decline(eMessageTypeWarning, why);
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
    std::unique_ptr<ParticleGpuState> state;
    if (kept.state && (kept.runtime == runtime) && (kept.hash == hash) && (kept.frame + 1 == solve.frame) && (kept.ensure == ensure)
        && (kept.result.lock() == solve.previous) && kept.state->takeFromIdle()) {
        state = std::move(kept.state);
        profile->residentHit = true;
        ++_residentFrames;
    } else {
        kept.state.reset();
        state = ParticleGpuState::upload(*runtime, *solve.previous, &error, ensure);
        if (!state) {
            return refuse(error);
        }
    }
    const AppInstancePtr app = getApp();
    const double fps = app ? app->getProjectFrameRate() : 0.;
    const float dt = (fps > 0.) ? (float)((1. / (double)solve.substeps) / fps) : 0.f;
    const GeoParticleIntegratorEnum integrator = getIntegrator();
    const bool planar = getSpace() == eGeoParticleSpace2D;

    // Whether a substep's step ran on the particles since they were uploaded.
    bool stepped = false;
    // Outlives the chain, whose submits read the staged births.
    ParticleGpuStagedBirths staged;
    SubstepChain chain(*runtime);
    const auto record = [&]() {
        const std::chrono::steady_clock::time_point recordStarted = std::chrono::steady_clock::now();
        gpu::GpuRecordContext* const recording = chain.recording(stopped, &error);
        profile->recordMs += particleProfileMsSince(recordStarted);

        return recording;
    };
    // The particles on the device are read only once every substep submitted has run.
    const auto finish = [&]() {
        return chain.finish(stopped, profile, &error);
    };

    // Every substep's births are placed together and go up in one upload when the substeps
    // give birth with the same emitters in the same order: each substep's appends then take
    // their share of it. Otherwise each emitter gives birth as its substep comes.
    bool batched = false;
    // The plans of the substeps after the first the batching check made, for the substeps to use.
    std::vector<std::optional<std::vector<BodyStep>>> plans((std::size_t)solve.substeps);
    {
        std::vector<ParticleGpuEmitter*> emitters;
        for (const BodyStep& step : steps) {
            if (step.emitter) {
                emitters.push_back(step.emitter);
            }
        }
        bool same = !emitters.empty() && !gNoBirthBatches.load();
        for (int k = 1; same && (k < solve.substeps); ++k) {
            ActionContextScope scope(true, solve.context(k));
            std::vector<BodyStep> later;
            std::string why;
            same = planBody(bodyNode, begins, solve.substepTime(k), solve.view, &later, &why);
            if (!same) {
                break;
            }
            std::vector<ParticleGpuEmitter*> laterEmitters;
            for (const BodyStep& step : later) {
                if (step.emitter) {
                    laterEmitters.push_back(step.emitter);
                }
            }
            same = laterEmitters == emitters;
            plans[(std::size_t)k] = std::move(later);
        }
        if (same) {
            GeoDetailBuilder schema { state->birthSchema() };
            if (!state->source().findAttribute(eGeoAttribClassDetail, kGeoParticleDetailNextId)) {
                GeoAttributeDesc desc;
                desc.name = kGeoParticleDetailNextId;
                desc.storage = eGeoStorageInt32;
                geoConformAttribute(schema, eGeoAttribClassDetail, desc).set<std::int32_t>(0, (std::int32_t)GeoParticleBirth::nextId(state->source()));
            }
            std::vector<GeoDetail> births;
            std::vector<std::shared_ptr<const ParticleGpuDeviceBirths>> device;
            const std::unique_ptr<ParticleGpuBirthFrame> frame = ParticleGpuBirthFrame::create(*state, this, (int)solve.view);
            const std::chrono::steady_clock::time_point birthStarted = std::chrono::steady_clock::now();
            const ParticleGpuState& particles = *state;
            const auto fits = [&particles](const GeoDetail& born) {
                return particles.birthsFit(born);
            };
            const FrameBirthsEnum sampled = sampleFrameBirths(solve, emitters, schema.finish(), render, stopped, &births, profile, fits, frame.get(), &device, chain.uploads());
            profile->birthCpuMs += particleProfileMsSince(birthStarted);
            if (sampled == eFrameBirthsStopped) {
                return eFrameSolveStopped;
            }
            if ((sampled != eFrameBirthsSampled) && (sampled != eFrameBirthsUnfit)) {
                return stopped() ? eFrameSolveStopped : refuse(std::string());
            }
            if (sampled == eFrameBirthsSampled) {
                const ParticleGpuAppendEnum staging = state->stageBirths(std::move(births), &staged, chain.uploads(), &error, std::move(device));
                if (staging == eParticleGpuAppendFailed) {
                    return refuse(error);
                }
                batched = staging == eParticleGpuAppended;
                if (!batched) {
                    staged = ParticleGpuStagedBirths();
                    profile->birthBatches = 0;
                    profile->gpuBirths = 0;
                }
            }
        }
    }

    for (int k = 0; k < solve.substeps; ++k) {
        const RenderContextPtr context = solve.context(k);
        const double time = solve.substepTime(k);
        // Knobs the loop drives read the substep's context.
        ActionContextScope scope(true, context);
        if (k > 0) {
            if (plans[(std::size_t)k]) {
                steps = std::move(*plans[(std::size_t)k]);
            } else if (!planBody(bodyNode, begins, time, solve.view, &steps, &reason)) {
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
            if (step.emitter && batched) {
                gpu::GpuRecordContext* const recording = record();
                if (!recording) {
                    return refuse(error);
                }
                if (staged.next < staged.births.size()) {
                    profile->births += (std::uint64_t)staged.births[staged.next].pointCount();
                }
                if (state->appendStagedBirths(*recording, staged, chain.uploads(), &error) != eParticleGpuAppended) {
                    return refuse(error);
                }
                continue;
            }
            if (step.emitter) {
                ParticleGpuEmitArgs emitArgs;
                emitArgs.time = time;
                emitArgs.view = solve.view;
                emitArgs.byPassCache = solve.byPassCache;
                emitArgs.context = context;
                emitArgs.abortInfo = render;
                emitArgs.aborted = stopped;
                // The solve on the CPU reports the emitter's own errors, and fails the same way
                // every frame until the inputs change, so the GPU is not tried again before then.
                GeoDetailBuilder particles { state->birthSchema() };
                // Without the next id, births number from the largest live id, and source() still
                // holds the particles a substep removed. Every emitter that succeeds sets it.
                if (!state->source().findAttribute(eGeoAttribClassDetail, kGeoParticleDetailNextId)) {
                    std::int64_t nextId = 0;
                    if (stepped) {
                        const ParticleGpuStatusEnum ran = finish();
                        if (ran == eParticleGpuAborted) {
                            return eFrameSolveStopped;
                        }
                        GeoDetail live;
                        if ((ran != eParticleGpuDone) || !state->readback(&live, &error)) {
                            return refuse(error);
                        }
                        nextId = GeoParticleBirth::nextId(live);
                    } else {
                        nextId = GeoParticleBirth::nextId(state->source());
                    }
                    GeoAttributeDesc desc;
                    desc.name = kGeoParticleDetailNextId;
                    desc.storage = eGeoStorageInt32;
                    geoConformAttribute(particles, eGeoAttribClassDetail, desc).set<std::int32_t>(0, (std::int32_t)nextId);
                }
                const std::chrono::steady_clock::time_point birthStarted = std::chrono::steady_clock::now();
                const bool emitted = step.emitter->gpuEmit(particles, emitArgs, &error);
                profile->birthCpuMs += particleProfileMsSince(birthStarted);
                if (!emitted) {
                    return stopped() ? eFrameSolveStopped : refuse(std::string());
                }
                GeoDetail births = particles.finish();
                profile->births += (std::uint64_t)births.pointCount();
                gpu::GpuRecordContext* const recording = record();
                if (!recording) {
                    return refuse(error);
                }
                const ParticleGpuAppendEnum appended = state->appendBirths(*recording, std::move(births), chain.uploads(), &error);
                if (appended == eParticleGpuAppendFailed) {
                    return refuse(error);
                }
                if (appended == eParticleGpuAppendColumns) {
                    // The births brought attributes of their own: they are given again to the
                    // particles read back, which then go up with the new columns.
                    const ParticleGpuStatusEnum ran = finish();
                    if (ran == eParticleGpuAborted) {
                        return eFrameSolveStopped;
                    }
                    GeoDetail live;
                    if ((ran != eParticleGpuDone) || !state->readback(&live, &error)) {
                        return refuse(error);
                    }
                    GeoDetailBuilder again { std::move(live) };
                    const std::chrono::steady_clock::time_point againStarted = std::chrono::steady_clock::now();
                    const bool emittedAgain = step.emitter->gpuEmit(again, emitArgs, &error);
                    profile->birthCpuMs += particleProfileMsSince(againStarted);
                    if (!emittedAgain) {
                        return stopped() ? eFrameSolveStopped : refuse(std::string());
                    }
                    const GeoDetail next = again.finish();
                    profile->transfers.add(state->profile());
                    state.reset();
                    state = ParticleGpuState::upload(*runtime, next, &error, ensure);
                    if (!state) {
                        return refuse(error);
                    }
                    stepped = false;
                }
                continue;
            }
            if (step.form->gpuReadsSideInputs(time, solve.view)) {
                const ParticleGpuStatusEnum ran = finish();
                if (ran == eParticleGpuAborted) {
                    return eFrameSolveStopped;
                }
                if (ran != eParticleGpuDone) {
                    return refuse(error);
                }
            }
            gpu::GpuRecordContext* const recording = record();
            if (!recording) {
                return refuse(error);
            }
            ParticleGpuStatusEnum recorded = eParticleGpuFailed;
            const std::chrono::steady_clock::time_point recordStarted = std::chrono::steady_clock::now();
            if (const ParticleCollide* collide = dynamic_cast<const ParticleCollide*>(step.effect.get())) {
                recorded = collide->recordGpuCollide(*state, *recording, time, solve.view, solve.byPassCache, !collided, _colliderGrids.get(), &error);
                collided = true;
            } else {
                recorded = step.form->recordGpuForm(*state, *recording, time, solve.view, solve.byPassCache, &error);
            }
            profile->recordMs += particleProfileMsSince(recordStarted);
            if (recorded == eParticleGpuAborted) {
                return eFrameSolveStopped;
            }
            if (recorded == eParticleGpuDeclined) {
                const NodePtr node = step.effect->getNode();

                return decline(eMessageTypeInfo, (node ? node->getFullyQualifiedName() : std::string("the body")) + ": " + error);
            }
            if (recorded != eParticleGpuDone) {
                return refuse(error);
            }
        }
        gpu::GpuRecordContext* const recording = record();
        if (!recording) {
            return refuse(error);
        }
        const std::chrono::steady_clock::time_point stepStarted = std::chrono::steady_clock::now();
        const ParticleGpuStatusEnum recorded = state->recordStep(*recording, integrator, dt, planar, &error);
        profile->recordMs += particleProfileMsSince(stepStarted);
        if (recorded == eParticleGpuAborted) {
            return eFrameSolveStopped;
        }
        if (recorded != eParticleGpuDone) {
            return refuse(error);
        }
        const ParticleGpuStatusEnum ran = chain.submit(stopped, profile, &error);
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

    {
        const ParticleGpuStatusEnum ran = finish();
        if (ran == eParticleGpuAborted) {
            return eFrameSolveStopped;
        }
        if (ran != eParticleGpuDone) {
            return refuse(error);
        }
    }
    GeoDetail out;
    if (!state->readback(&out, &error)) {
        return refuse(error);
    }
    profile->transfers.add(state->profile());
    // The substep's collisions ended with its step, as finishSubstep() ends them.
    GeoDetailBuilder ended { std::move(out) };
    geoSdfCollideEndStep(ended);
    const GeoDetailConstPtr output = std::make_shared<const GeoDetail>(ended.finish());
    *result = output;
    ++_gpuFrames;
    setSolveNote(eMessageTypeInfo, std::string());

    // The next frame goes on from the particles left on the device only when they are what
    // uploading this frame's output would give; otherwise it uploads them.
    const std::chrono::steady_clock::time_point rebaseStarted = std::chrono::steady_clock::now();
    const bool rebased = state->rebase(*output, ensure, stopped, &error);
    ++profile->rebases;
    profile->rebaseMs += particleProfileMsSince(rebaseStarted);
    if (rebased) {
        const int view = (int)solve.view;
        const std::weak_ptr<ResidentParticles> holder = _resident;
        const std::uint64_t generation = ++_resident->generations;
        state->markIdle([holder, view, generation]() {
            if (const std::shared_ptr<ResidentParticles> resident = holder.lock()) {
                (void)resident->takeIfHolding(view, generation);
            }
        });
        ResidentParticles::Slot slot;
        slot.generation = generation;
        slot.state = std::move(state);
        slot.result = output;
        slot.hash = hash;
        slot.frame = solve.frame;
        slot.runtime = runtime;
        slot.ensure = std::move(ensure);
        _resident->keep(view, std::move(slot));
    }

    return eFrameSolveDone;
#endif // NATRON_HAVE_GPU
} // ParticleSolverEnd::solveFrameOnGpu

NATRON_NAMESPACE_EXIT

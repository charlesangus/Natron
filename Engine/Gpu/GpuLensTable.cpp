#include "GpuLensTable.h"

#include "GpuBuffer.h"
#include "GpuBufferPool.h"
#include "GpuDevice.h"
#include "GpuKernel.h"
#include "GpuRecord.h"
#include "GpuRuntime.h"

#include "Engine/Optics/TraceDelta.h"
#include "Global/FloatingPointExceptions.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>

namespace gpu {

namespace {

    using Natron::LensTrace::LensGridJob;
    using Natron::LensTrace::LensGridPoint;

    // Must match opticsTrace.slang.
    constexpr uint32_t kSurfaceWords = 12;

    // Must match lensdelta.slang.
    constexpr uint32_t kResultWords = 128;
    constexpr uint32_t kWordFound = 0;
    constexpr uint32_t kWordInside = 1;
    constexpr uint32_t kWordLit = 2;
    constexpr uint32_t kWordTail = 3;
    constexpr uint32_t kWordMap = 4;
    constexpr uint32_t kWordOffset = 8;
    constexpr uint32_t kWordBox = 10;
    constexpr uint32_t kWordCentre = 14;
    constexpr uint32_t kWordRings = 16;
    constexpr uint32_t kWordMade = 118;
    constexpr uint32_t kWordCuts = 119;
    constexpr uint32_t kWordAgreement = 121;
    constexpr uint32_t kWordDraws = 122;
    constexpr uint32_t kWordAimed = 123;
    constexpr uint32_t kSamples = Natron::LensTrace::RimOutline::kSamples;
    constexpr uint32_t kDirections = 2 * kSamples;
    constexpr uint32_t kBuckets = 40;
    constexpr uint32_t kPhaseFirst = 0;
    constexpr uint32_t kPhaseSweep = 1;
    constexpr uint32_t kPhaseRim = 2;
    constexpr uint32_t kEntrySymmetric = 1;
    constexpr uint32_t kEntryPupil = 2;
    constexpr uint32_t kEntryRadial = 4;

    // LensTable.cpp's kCoarsePasses.
    constexpr int kCoarsePasses = 8;

    // Must match lensdelta.slang.
    constexpr uint32_t kNoSource = 0xffffffffu;
    constexpr uint32_t kWaits = 0xfffffffeu;
    constexpr uint32_t kUnfinished = 0xffffffffu;
    constexpr uint32_t kNoPlace = 0x7fffffffu;
    constexpr uint32_t kInStop = 0x80000000u;
    constexpr int kMeshMost = Natron::LensTrace::TracedKernel::kMeshHigh;
    constexpr int kReachSamples = 8;
    constexpr double kMostLeftOut = 4.;

    // Bytes of the largest buffer one batch keeps on the device, rays or vertices: over 2000 whole grids, so
    // a colour channel is one batch.
    constexpr uint64_t kEntryBufferBytes = 128ull << 20;

    // The workgroups a side every device can dispatch.
    constexpr uint64_t kMostEntries = 65535;

    // GpuRecordContext::chargeWork() units of one ray at one surface.
    constexpr uint64_t kSurfaceWork = 16;

    // About what an aim takes on average.
    constexpr uint64_t kAimRays = 4;

    // Reads of the agreement's two rounds of 160 x 160 samples.
    constexpr uint64_t kAgreementReads = 2 * 160 * 160;

    // About how many outlines are asked for each vertex of a mesh to extend.
    constexpr uint64_t kExtendReads = 8;

    // About how many samples a mesh cell has read for its reach.
    constexpr uint64_t kReachReads = 32;

    // About how many aims an outline's direction takes, over all entries: half of those are mirrored.
    constexpr uint64_t kDirectionAims = 4;

    // Aims a searching thread is given on average: enough that few threads are left waiting on the last
    // ones, few enough that the threads still fill the device.
    constexpr uint64_t kAimsPerThread = 8;

    // lensdelta.slang's Entry, whose members it explains.
    struct EntryHead {
        uint32_t firstSurface = 0;
        uint32_t surfaceCount = 0;
        uint32_t rayCount = 0;
        uint32_t firstRow = 0;
        uint32_t grid = 0;
        uint32_t flags = 0;
        uint32_t rings = 0;
        uint32_t firstPacked = 0;
        float direction[4] = {};
        float exitDirection[4] = {};
        float exitSlopeFrame[4] = {};
        float stopLanding[4] = {};
        float slopeWindow[4] = {};
        float terms0[4] = {};
        float terms1[4] = {};
        float terms2[4] = {};
        float firstCrossing[4] = {};
    };
    static_assert(sizeof(EntryHead) == 176);

    constexpr GpuKernelId kEntryKernels[] = {
        GpuKernelId::lensdelta_coarse, GpuKernelId::lensdelta_bounds, GpuKernelId::lensdelta_fine, GpuKernelId::lensdelta_mean,
        GpuKernelId::lensdelta_map, GpuKernelId::lensdelta_tail, GpuKernelId::lensdelta_rings, GpuKernelId::lensdelta_cut,
        GpuKernelId::lensdelta_march, GpuKernelId::lensdelta_outline, GpuKernelId::lensdelta_pick, GpuKernelId::lensdelta_aim,
        GpuKernelId::lensdelta_agreement, GpuKernelId::lensdelta_pack,
        GpuKernelId::lensdelta_extend, GpuKernelId::lensdelta_reach
    };
    // Their places in kEntryKernels.
    enum EntryKernel : std::size_t {
        eEntryCoarse,
        eEntryBounds,
        eEntryFine,
        eEntryMean,
        eEntryMap,
        eEntryTail,
        eEntryRings,
        eEntryCut,
        eEntryMarch,
        eEntryOutline,
        eEntryPick,
        eEntryAim,
        eEntryAgreement,
        eEntryPack,
        eEntryExtend,
        eEntryReach,
    };
    constexpr std::size_t kEntryKernelCount = std::size(kEntryKernels);
    typedef std::array<std::shared_ptr<GpuKernel>, kEntryKernelCount> EntryKernels;

    // The builds of kEntryKernels, by GpuRuntime::generation(). Never destroyed, as a detached thread may
    // end during static destruction.
    struct EntryBuilds {
        struct Build {
            bool running = false;
            bool ready = false;
            bool stop = false;
        };
        std::mutex mutex;
        std::condition_variable ended;
        std::map<uint64_t, Build> builds;
    };

    EntryBuilds&
    entryBuilds()
    {
        static EntryBuilds* builds = new EntryBuilds;

        return *builds;
    }

    // From the runtime's pipeline cache and not its registry, which every dispatch on the device would
    // wait for while it builds.
    GpuStatus
    entryKernel(GpuRuntime& runtime,
                std::size_t i,
                std::shared_ptr<GpuKernel>& out)
    {
        const GpuKernelDesc* desc = runtime.registry().desc(kEntryKernels[i]);
        if (!desc) {
            return { VK_ERROR_INITIALIZATION_FAILED, "the lens table's kernels are not registered" };
        }

        return runtime.pipelines().kernel(*desc, out);
    }

    void
    buildEntryKernels(GpuRuntime* runtime,
                      uint64_t generation,
                      std::shared_ptr<void> hold)
    {
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        EntryBuilds& all = entryBuilds();
        bool built = true;
        for (std::size_t i = 0; i < kEntryKernelCount && built; ++i) {
            {
                std::lock_guard<std::mutex> lock(all.mutex);
                built = !all.builds[generation].stop;
            }
            std::shared_ptr<GpuKernel> kernel;
            try {
                built = built && (bool)entryKernel(*runtime, i, kernel);
            } catch (const std::exception&) {
                built = false;
            }
        }
        // Whoever waits for the build may destroy the runtime as soon as it counts as ended.
        hold.reset();
        {
            std::lock_guard<std::mutex> lock(all.mutex);
            all.builds[generation].ready = built;
            all.builds[generation].running = false;
        }
        all.ended.notify_all();
    }

    bool
    waitForEntryBuild(const GpuRuntime& runtime,
                      std::chrono::milliseconds timeout,
                      bool stop)
    {
        EntryBuilds& all = entryBuilds();
        std::unique_lock<std::mutex> lock(all.mutex);
        const auto at = all.builds.find(runtime.generation());
        if (at == all.builds.end()) {
            return true;
        }
        at->second.stop = at->second.stop || stop;

        return all.ended.wait_for(lock, timeout, [&]() { return !at->second.running; });
    }

    // What lensdelta.slang reads of one task with a base ray, but where its surfaces start.
    EntryHead
    entryHead(const LensGridJob& job,
              const LensGridJob::Task& task)
    {
        const Natron::Optics::DeltaChief& base = *task.base;
        const auto fromLens = [&](const double v[2], double out[2]) {
            out[0] = task.cosine * v[0] + task.sine * v[1];
            out[1] = -task.sine * v[0] + task.cosine * v[1];
        };
        double stop[2], landing[2], slope[2], first[2];
        fromLens(base.stop, stop);
        fromLens(base.landing, landing);
        fromLens(base.slope, slope);
        fromLens(base.firstSurface, first);
        EntryHead head;
        const uint32_t grid = (uint32_t)job.grid;
        head.surfaceCount = (uint32_t)base.surfaces.size();
        head.firstRow = task.symmetric ? grid / 2 : 0;
        head.rayCount = (grid - head.firstRow) * grid;
        head.grid = grid;
        head.flags = (task.symmetric ? kEntrySymmetric : 0u) | (task.pupil ? kEntryPupil : 0u) | (task.radial ? kEntryRadial : 0u);
        head.rings = (uint32_t)job.rings;
        std::copy(base.direction, base.direction + 3, head.direction);
        head.direction[3] = base.perDistance;
        std::copy(base.exitDirection, base.exitDirection + 3, head.exitDirection);
        head.exitDirection[3] = base.exitTravel;
        const double frame[4] = { base.exitSlope[0], base.exitSlope[1], task.cosine, task.sine };
        const double crossings[4] = { stop[0], stop[1], landing[0] - task.chiefX, landing[1] - task.chiefY };
        const double window[4] = { slope[0], slope[1], 1.6 * job.frontSemiDiameter, job.reach * job.reach };
        const auto store = [](const double* from, float* to) { std::transform(from, from + 4, to, [](double v) { return (float)v; }); };
        store(frame, head.exitSlopeFrame);
        store(crossings, head.stopLanding);
        store(window, head.slopeWindow);
        head.firstCrossing[0] = (float)first[0];
        head.firstCrossing[1] = (float)first[1];
        if (task.pupil) {
            // Optics::PupilTerms::deltaZ() at field position (h, 0).
            constexpr double kPi = 3.14159265358979323846;
            const Natron::Optics::PupilTerms& t = job.terms;
            const double h = task.heightMm / job.fieldRadiusMm;
            const double colour = task.channel == 1 ? t.caGreenMagenta : (task.channel == 0 ? 0.5 : -0.5) * t.caRedBlue;
            const double terms0[4] = { t.fieldCurvature * h * h + colour, t.coma * std::fabs(h), t.impression, t.astigmatism * h * h };
            const double terms1[4] = { 2. * t.impressionPower, t.zonalRipple, 2. * kPi * t.rippleRings, t.lobes };
            const double terms2[4] = { t.lobeCount, t.lobePower, std::remainder(t.lobeCount * (t.lobeAngle + kPi), 2. * kPi), 0. };
            store(terms0, head.terms0);
            store(terms1, head.terms1);
            store(terms2, head.terms2);
        }

        return head;
    }

    // The vertices of a spot mesh that the stop's cells use, rows from the middle up first, which are all a
    // symmetric entry has.
    struct MeshLayout {
        std::vector<uint32_t> vertices;
        uint32_t upper = 0;
    };

    MeshLayout
    meshLayout(int meshN)
    {
        MeshLayout layout;
        const double step = 2. / (meshN - 1), reach = 1. + std::sqrt(2.) * step;
        const auto add = [&](int first, int last) {
            for (int j = first; j < last; ++j) {
                for (int i = 0; i < meshN; ++i) {
                    if (std::hypot(-1. + i * step, -1. + j * step) <= reach) {
                        layout.vertices.push_back((uint32_t)(j * meshN + i));
                    }
                }
            }
        };
        add((meshN - 1) / 2, meshN);
        layout.upper = (uint32_t)layout.vertices.size();
        add(0, (meshN - 1) / 2);

        return layout;
    }

    // One value pair a vertex, as the device packed them, into a whole mesh.
    void
    unpackMesh(const MeshLayout& layout,
               int meshN,
               bool symmetric,
               const float* values,
               std::vector<float>* to)
    {
        to->assign(2 * (std::size_t)meshN * meshN, std::numeric_limits<float>::quiet_NaN());
        const std::size_t count = symmetric ? layout.upper : layout.vertices.size();
        for (std::size_t k = 0; k < count; ++k) {
            const int v = (int)layout.vertices[k];
            const float x = values[2 * k], y = values[2 * k + 1];
            (*to)[2 * v] = x;
            (*to)[2 * v + 1] = y;
            const int row = v / meshN, mirrored = (meshN - 1 - row) * meshN + v % meshN;
            if (symmetric && mirrored != v) {
                (*to)[2 * mirrored] = x;
                (*to)[2 * mirrored + 1] = -y;
            }
        }
    }

    void
    unpackEntry(const LensGridJob& job,
                const LensGridJob::Task& task,
                const uint32_t* words,
                const float* outline,
                LensGridPoint* pt)
    {
        const auto value = [words](uint32_t at) {
            float v = 0.f;
            std::memcpy(&v, words + at, sizeof(v));

            return (double)v;
        };
        if (words[kWordFound] == 0) {
            pt->status = 2;

            return;
        }
        pt->status = 0;
        pt->fitted = true;
        pt->centreX = task.frontX + value(kWordBox);
        pt->centreY = task.frontY + value(kWordBox + 1);
        pt->halfX = value(kWordBox + 2);
        pt->halfY = value(kWordBox + 3);
        Natron::LensTrace::LensGridFit& fit = pt->fit;
        fit.inside = (int)words[kWordInside];
        fit.lit = (int)words[kWordLit];
        if (fit.lit == 0) {
            return;
        }
        for (uint32_t i = 0; i < 4; ++i) {
            fit.map[i] = value(kWordMap + i);
        }
        fit.offset[0] = value(kWordOffset);
        fit.offset[1] = value(kWordOffset + 1);
        fit.tail = value(kWordTail);
        constexpr uint32_t kMaxRings = Natron::LensTrace::TracedKernel::kMaxRings;
        for (uint32_t r = 0; r < (uint32_t)job.rings; ++r) {
            fit.crossing[r] = words[kWordRings + r];
            fit.passing[r] = words[kWordRings + kMaxRings + r];
            fit.landing[r] = words[kWordRings + 2 * kMaxRings + r];
        }
        pt->rim.cuts = words[kWordCuts] != 0;
        pt->rim.cx = value(kWordCentre);
        std::copy(outline, outline + kSamples, pt->rim.r);
        std::copy(outline + kSamples, outline + kDirections, pt->rim.rLow);
        pt->agreement = value(kWordAgreement);
        pt->draws = words[kWordDraws] != 0;
        pt->aimedRays = (int)words[kWordAimed];
    }

    bool
    fail(std::string* error,
         const std::string& what,
         const GpuStatus& status = {})
    {
        if (error) {
            *error = status.message.empty() ? what : what + ": " + status.message;
        }

        return false;
    }

    uint32_t
    kindWord(LensGridJob::SurfaceKind kind)
    {
        switch (kind) {
        case LensGridJob::SurfaceKind::Plane:
            return 0;
        case LensGridJob::SurfaceKind::Sphere:
            return 1;
        case LensGridJob::SurfaceKind::EvenAsphere:
            return 2;
        case LensGridJob::SurfaceKind::OddAsphere:
            return 3;
        case LensGridJob::SurfaceKind::CylinderX:
            return 4;
        case LensGridJob::SurfaceKind::CylinderY:
            return 5;
        case LensGridJob::SurfaceKind::Biconic:
            return 6;
        case LensGridJob::SurfaceKind::Toroidal:
            return 7;
        }

        return 0;
    }

    // The surfaces, their coefficients, then the indices; *iorOffset is where those start.
    std::vector<double>
    packLens(const LensGridJob& job,
             uint32_t* iorOffset)
    {
        std::vector<double> words(job.surfaces.size() * kSurfaceWords, 0.);
        for (std::size_t i = 0; i < job.surfaces.size(); ++i) {
            const LensGridJob::Surface& s = job.surfaces[i];
            const std::size_t base = i * kSurfaceWords;
            words[base + 0] = kindWord(s.kind);
            words[base + 1] = s.stop ? 1. : 0.;
            words[base + 2] = s.vertexZ;
            // A plane's centre is at infinity; the kernels never read it.
            const bool quadric = s.kind == LensGridJob::SurfaceKind::Sphere || s.kind == LensGridJob::SurfaceKind::CylinderX
                || s.kind == LensGridJob::SurfaceKind::CylinderY;
            words[base + 3] = quadric ? s.centreZ : 0.;
            words[base + 4] = s.curvature;
            words[base + 5] = s.conic;
            words[base + 6] = s.semiDiameter;
            words[base + 7] = (double)words.size();
            words[base + 8] = (double)s.coefficients.size();
            words[base + 9] = s.curvatureX;
            words[base + 10] = s.conicX;
            words[base + 11] = s.rotationRadius;
            words.insert(words.end(), s.coefficients.begin(), s.coefficients.end());
        }
        *iorOffset = (uint32_t)words.size();
        words.insert(words.end(), job.ior.begin(), job.ior.end());

        return words;
    }

    GpuStatus
    transfer(GpuRuntime& runtime,
             GpuBuffer& buffer,
             void* data,
             std::size_t bytes,
             bool toDevice)
    {
        TimelineValue done;
        const HostRange range { data, bytes };
        GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
        // Pieces submitted before a failure still use the memory.
        const GpuStatus waited = runtime.wait(done);
        if (!waited) {
            runtime.device().drainQueues();
        }

        return s ? waited : s;
    }

    // Adds the time it lives to *to, or reads no clock without one.
    class Span {
    public:
        explicit Span(double* to)
            : _to(to)
        {
            if (_to) {
                _start = std::chrono::steady_clock::now();
            }
        }

        ~Span() { stop(); }

        Span(const Span&) = delete;
        Span& operator=(const Span&) = delete;

        void stop()
        {
            if (_to) {
                *_to += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _start).count();
                _to = nullptr;
            }
        }

    private:
        double* _to;
        std::chrono::steady_clock::time_point _start;
    };

    // Transfers under way, which the host's memory and the device's buffers have to outlive.
    class Transfers {
    public:
        explicit Transfers(GpuRuntime& runtime)
            : _runtime(runtime)
        {
        }

        GpuStatus upload(const void* data,
                         std::size_t bytes,
                         GpuBuffer& buffer)
        {
            TimelineValue done;
            const GpuStatus s = _runtime.upload(HostRange { const_cast<void*>(data), bytes }, buffer, 0, done);
            _pending.push_back(done);

            return s;
        }

        GpuStatus download(GpuBuffer& buffer,
                           void* data,
                           std::size_t bytes)
        {
            TimelineValue done;
            const GpuStatus s = _runtime.download(buffer, 0, HostRange { data, bytes }, done);
            _pending.push_back(done);

            return s;
        }

        GpuStatus wait()
        {
            GpuStatus first;
            for (const TimelineValue& done : _pending) {
                GpuStatus s = _runtime.wait(done);
                if (first && !s) {
                    first = std::move(s);
                }
            }
            _pending.clear();
            if (!first) {
                // A device whose loss is latched may still run what it was given.
                _runtime.device().drainQueues();
            }

            return first;
        }

        // Waits as what the transfers read goes out of scope.
        struct Settled {
            Transfers& transfers;

            ~Settled() { transfers.wait(); }
        };

    private:
        GpuRuntime& _runtime;
        std::vector<TimelineValue> _pending;
    };

    std::atomic<int> gQueryPools { 0 };

    // The device's times at the ends of a batch's kernel groups, for GpuLensEntriesUse::gpuMs.
    class GroupClock {
    public:
        static constexpr uint32_t kGroups = std::extent_v<decltype(GpuLensEntriesUse::gpuMs)>;

        // Starts it at what ctx records next, if it is wanted and the device has one.
        GroupClock(GpuRuntime& runtime,
                   GpuRecordContext& ctx,
                   bool wanted)
            : _runtime(runtime)
        {
            if (!wanted || !runtime.transfer().timestampsSupported()) {
                return;
            }
            VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = kGroups + 1;
            const std::shared_ptr<Pool> pool = std::make_shared<Pool>(runtime.device());
            if (vkCreateQueryPool(runtime.device().device(), &info, nullptr, &pool->queries) != VK_SUCCESS) {
                return;
            }
            _queries = pool->queries;
            // The one owner, so that the pool lasts as long as the work that writes to it, whoever stops waiting.
            ctx.hold(pool);
            ctx.resetQueries(_queries, 0, kGroups + 1);
            ctx.writeTimestamp(_queries, 0);
        }

        void end(GpuRecordContext& ctx,
                 uint32_t group) const
        {
            ctx.writeTimestamp(_queries, group + 1);
        }

        // Once the batch is done and while its context lives.
        void read(double* ms) const
        {
            uint64_t ticks[kGroups + 1] = {};
            if (_queries == VK_NULL_HANDLE
                || vkGetQueryPoolResults(_runtime.device().device(), _queries, 0, kGroups + 1, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
                return;
            }
            for (uint32_t i = 0; i < kGroups; ++i) {
                ms[i] += ticks[i + 1] > ticks[i] ? 1e-6 * (double)(ticks[i + 1] - ticks[i]) * _runtime.transfer().timestampPeriodNs() : 0.;
            }
        }

    private:
        struct Pool {
            explicit Pool(GpuDevice& on)
                : device(on)
            {
                gQueryPools.fetch_add(1, std::memory_order_relaxed);
            }

            ~Pool()
            {
                gQueryPools.fetch_sub(1, std::memory_order_relaxed);
                if (!device.hasAbandonedWork()) {
                    vkDestroyQueryPool(device.device(), queries, nullptr);
                }
            }

            Pool(const Pool&) = delete;
            Pool& operator=(const Pool&) = delete;

            GpuDevice& device;
            VkQueryPool queries = VK_NULL_HANDLE;
        };

        GpuRuntime& _runtime;
        VkQueryPool _queries = VK_NULL_HANDLE;
    };

    // A channel's results as they come back.
    class PackedChannel : public Natron::LensTrace::LensGridMeshes {
    public:
        struct Part {
            uint32_t firstItem = 0;
            uint32_t items = 0;
            std::unique_ptr<float[]> values;
        };

        void unpack(uint32_t at,
                    LensGridPoint* pt) const override
        {
            const Part& part = *std::prev(std::upper_bound(parts.begin(), parts.end(), at, [](uint32_t item, const Part& p) { return item < p.firstItem; }));
            const float* values = &part.values[2 * (std::size_t)outVertices * (at - part.firstItem)];
            const auto next = [&](std::vector<float>* to) {
                unpackMesh(*layout, meshN, outVertices == layout->upper, values, to);
                values += 2 * (std::size_t)outVertices * part.items;
            };
            next(&pt->mesh);
            if (slopes) {
                next(&pt->slope);
            }
            if (footprints) {
                next(&pt->footprint);
            }
        }

        std::unique_ptr<uint32_t[]> results, finished;
        std::unique_ptr<float[]> outlines;
        std::vector<Part> parts;
        std::shared_ptr<const MeshLayout> layout;
        int meshN = 0;
        uint32_t outVertices = 0;
        bool slopes = false;
        bool footprints = false;
    };

    // A colour channel's tasks, and where each of them takes its light from.
    struct Channel {
        // Its places are job.tasks from here on.
        std::size_t firstTask = 0;
        uint32_t places = 0;
        // Places of one defocus.
        uint32_t rowPlaces = 1;
        uint32_t fieldSide = 0;
        // The tasks with a base ray, each an entry the device makes.
        std::vector<std::size_t> tasks;
        // An entry a place, kWaits for one that only the build can make, or kNoSource, then every item's place:
        // an item is a place with an entry.
        std::vector<uint32_t> sources;
        // Whether the device can extend the meshes and find their reach.
        bool finish = false;

        uint32_t items() const { return (uint32_t)sources.size() - places; }
    };

    // An entry the lens gives no chief ray holds its neighbour's light, as the build then fills it in: on a
    // square of field positions the nearest one's inwards along the same direction, and else the last one's
    // before it.
    void
    holdLight(const Channel& channel,
              uint32_t* row)
    {
        if (channel.fieldSide == 0) {
            for (uint32_t at = 1; at < channel.rowPlaces; ++at) {
                row[at] = row[at] == kNoSource ? row[at - 1] : row[at];
            }

            return;
        }
        const uint32_t side = channel.fieldSide;
        for (uint32_t ring = 1; ring < side; ++ring) {
            for (uint32_t at = 0; at < side * side; ++at) {
                const uint32_t ix = at % side, iy = at / side;
                for (uint32_t m = ring; m-- > 0 && std::max(ix, iy) == ring && row[at] == kNoSource;) {
                    row[at] = row[std::lround((double)iy * m / ring) * side + std::lround((double)ix * m / ring)];
                }
            }
        }
    }

    Channel
    channelAt(const LensGridJob& job,
              std::size_t firstTask)
    {
        Channel channel;
        channel.firstTask = firstTask;
        const std::size_t positions = (std::size_t)std::max(0, job.fieldPositions), side = (std::size_t)std::max(0, job.fieldSide);
        const double landings = job.meshN > 0 ? (double)kReachSamples * kReachSamples * (job.meshN - 1) * (job.meshN - 1) : 0.;
        // Meshes the kernel's fixed arrays do not hold are left to the build.
        bool finish = job.meshN > 0 && positions > 0 && (side == 0 || side * side == positions) && job.reachTail * landings < kMostLeftOut;
        std::size_t end = firstTask;
        for (; end < job.tasks.size() && job.tasks[end].channel == job.tasks[firstTask].channel; ++end) {
            const LensGridJob::Task& task = job.tasks[end];
            finish = finish && task.u == job.tasks[end - (end - firstTask) % positions].u;
            channel.sources.push_back(task.base ? (uint32_t)channel.tasks.size() : task.chiefFound ? kWaits
                                                                                                   : kNoSource);
            if (task.base) {
                channel.tasks.push_back(end);
            }
        }
        channel.places = (uint32_t)(end - firstTask);
        channel.finish = finish && channel.places % positions == 0;
        if (channel.finish) {
            channel.rowPlaces = (uint32_t)positions;
            channel.fieldSide = (uint32_t)side;
            for (uint32_t row = 0; row < channel.places; row += channel.rowPlaces) {
                holdLight(channel, &channel.sources[row]);
            }
        }
        for (uint32_t place = 0; place < channel.places; ++place) {
            if (channel.sources[place] < kWaits) {
                channel.sources.push_back(place);
            }
        }

        return channel;
    }

    // Whole rows of a channel's items, so that every item's source is in its batch, with what the device still
    // needs of them once the other batches are traced.
    struct Batch {
        uint32_t firstItem = 0;
        uint32_t items = 0;
        uint32_t firstEntry = 0;
        uint32_t entries = 0;
        uint32_t packedVertices = 0;
        GpuBufferHandle heads, meshes, extended;
    };

    std::vector<Batch>
    batchesOf(const Channel& channel,
              std::size_t most)
    {
        std::vector<Batch> batches(1);
        uint32_t item = 0, entry = 0;
        while (item < channel.items()) {
            const uint32_t row = channel.sources[channel.places + item] / channel.rowPlaces;
            uint32_t items = 0, entries = 0;
            for (; item + items < channel.items() && channel.sources[channel.places + item + items] / channel.rowPlaces == row; ++items) {
                // An entry's own place is the first with it.
                entries += channel.sources[channel.sources[channel.places + item + items]] == entry + entries ? 1 : 0;
            }
            if (batches.back().items > 0 && batches.back().items + items > most) {
                batches.emplace_back();
            }
            Batch& batch = batches.back();
            if (batch.items == 0) {
                batch.firstItem = item;
                batch.firstEntry = entry;
            }
            batch.items += items;
            batch.entries += entries;
            item += items;
            entry += entries;
        }

        return batches;
    }

    // Makes the entries of one channel, in batches of at most so many items.
    class ChannelMaker {
    public:
        ChannelMaker(GpuRuntime& runtime,
                     const EntryKernels& kernels,
                     const LensGridJob& job,
                     const Channel& channel,
                     const std::shared_ptr<const MeshLayout>& layout,
                     uint32_t raysPerEntry,
                     std::size_t batchItems,
                     GpuLensEntriesUse* use)
            : _runtime(runtime)
            , _kernels(kernels)
            , _job(job)
            , _channel(channel)
            , _heldLayout(layout)
            , _layout(*layout)
            , _raysPerEntry(raysPerEntry)
            , _batches(batchesOf(channel, batchItems))
            , _use(use)
            , _uploads(runtime)
        {
            const bool symmetric = std::all_of(channel.tasks.begin(), channel.tasks.end(), [&](std::size_t t) { return job.tasks[t].symmetric; });
            _outVertices = symmetric ? _layout.upper : (uint32_t)_layout.vertices.size();
        }

        bool make(std::vector<LensGridPoint>* points,
                  std::string* error,
                  const std::function<bool()>& cancelled)
        {
            Span packing(timer(&GpuLensEntriesUse::packMs));
            // In doubles, as the shaders' own sines may be off by much of a bracket's width.
            std::vector<uint32_t> tables(kDirections);
            for (uint32_t k = 0; k < kSamples; ++k) {
                const double t = 3.14159265358979323846 * k / (kSamples - 1);
                const float towards[2] = { (float)std::cos(t), (float)std::sin(t) };
                std::memcpy(&tables[2 * k], towards, sizeof(towards));
            }
            tables.insert(tables.end(), _layout.vertices.begin(), _layout.vertices.end());
            const std::vector<uint32_t> places = vertexPlaces();
            tables.insert(tables.end(), places.begin(), places.end());
            packing.stop();
            const Transfers::Settled settled { _uploads };
            const std::size_t entries = _channel.tasks.size();
            const struct {
                GpuBufferHandle* buffer;
                std::size_t bytes;
                const std::vector<uint32_t>* data;
            } shared[] = {
                { &_tables, tables.size() * sizeof(uint32_t), &tables },
                { &_sources, _channel.sources.size() * sizeof(uint32_t), &_channel.sources },
                { &_results, entries * kResultWords * sizeof(uint32_t), nullptr },
                { &_outlines, entries * kDirections * sizeof(float), nullptr },
                { &_finished, (std::size_t)_channel.items() * sizeof(uint32_t), nullptr },
            };
            for (const auto& one : shared) {
                if (!acquire(one.bytes, *one.buffer, error)) {
                    return false;
                }
                if (one.data) {
                    const Span uploading(timer(&GpuLensEntriesUse::uploadMs));
                    const GpuStatus s = _uploads.upload(one.data->data(), one.bytes, one.buffer->buffer());
                    if (!s) {
                        return fail(error, "cannot upload the lens table's layout", s);
                    }
                }
            }
            for (std::size_t i = 0; i < _batches.size(); ++i) {
                if (cancelled && cancelled()) {
                    return fail(error, "cancelled");
                }
                if (!trace(i, error, cancelled)) {
                    return false;
                }
            }

            return read(points, error);
        }

    private:
        double* timer(double GpuLensEntriesUse::* ms) const { return _use ? &(_use->*ms) : nullptr; }

        // lensdelta.slang's tables' last part.
        std::vector<uint32_t> vertexPlaces() const
        {
            const int n = _job.meshN;
            std::vector<uint32_t> places((std::size_t)n * n, kNoPlace);
            for (std::size_t k = 0; k < _layout.vertices.size(); ++k) {
                places[_layout.vertices[k]] = (uint32_t)k;
            }
            const double step = 2. / (n - 1);
            for (int v = 0; v < n * n; ++v) {
                const double x = -1. + (v % n) * step, y = -1. + (v / n) * step;
                places[v] |= x * x + y * y <= 1. ? kInStop : 0u;
            }

            return places;
        }

        std::size_t layers() const { return _job.meshN > 0 ? 1 + (_job.slopes ? 1 : 0) + (_job.footprints ? 1 : 0) : 0; }

        std::size_t extendedBytes(const Batch& batch) const { return 2 * layers() * batch.items * _outVertices * sizeof(float); }

        bool acquire(std::size_t bytes,
                     GpuBufferHandle& buffer,
                     std::string* error)
        {
            const Span acquiring(timer(&GpuLensEntriesUse::acquireMs));
            const GpuStatus s = _runtime.acquire(std::max<std::size_t>(bytes, 16), buffer);

            return s ? true : fail(error, "cannot allocate the lens table's buffers", s);
        }

        // Traces a batch and searches out its outlines and meshes; the last one's work ends by finishing the
        // whole channel.
        bool trace(std::size_t at,
                   std::string* error,
                   const std::function<bool()>& cancelled)
        {
            Batch& batch = _batches[at];
            const std::span<const std::size_t> tasks = std::span<const std::size_t>(_channel.tasks).subspan(batch.firstEntry, batch.entries);
            Span packing(timer(&GpuLensEntriesUse::packMs));
            std::vector<EntryHead> heads;
            std::vector<Natron::Optics::DeltaSurface> surfaces;
            std::vector<float> terms;
            std::size_t surfaceCount = 0, termCount = 0;
            for (const std::size_t t : tasks) {
                surfaceCount += _job.tasks[t].base->surfaces.size();
                termCount += _job.tasks[t].base->terms.size();
            }
            heads.reserve(tasks.size());
            surfaces.reserve(surfaceCount);
            terms.reserve(termCount + 1);
            for (const std::size_t t : tasks) {
                const Natron::Optics::DeltaChief& base = *_job.tasks[t].base;
                heads.push_back(entryHead(_job, _job.tasks[t]));
                heads.back().firstSurface = (uint32_t)surfaces.size();
                heads.back().firstPacked = batch.packedVertices;
                batch.packedVertices += _job.tasks[t].symmetric ? _layout.upper : (uint32_t)_layout.vertices.size();
                for (Natron::Optics::DeltaSurface s : base.surfaces) {
                    s.firstTerm += (int32_t)terms.size();
                    surfaces.push_back(s);
                }
                terms.insert(terms.end(), base.terms.begin(), base.terms.end());
            }
            if (terms.empty()) {
                terms.push_back(0.f);
            }
            packing.stop();
            const std::size_t entries = tasks.size(), rays = entries * _raysPerEntry;
            const std::size_t vertices = entries * _job.meshN * _job.meshN, aimed = entries * _layout.vertices.size();
            const bool extras = _job.slopes || _job.footprints;
            const int sweeps = _job.meshN > 0 ? _job.meshPasses : 0;

            // In the kernels' binding order.
            enum class Start {
                Unset,
                Data,
                Zeros,
                // A buffer that outlives the batch.
                Kept,
            };
            const struct {
                void* data;
                std::size_t bytes;
                Start start;
                GpuBufferHandle* kept = nullptr;
            } blocks[] = {
                { heads.data(), heads.size() * sizeof(EntryHead), Start::Data, &batch.heads },
                { surfaces.data(), surfaces.size() * sizeof(Natron::Optics::DeltaSurface), Start::Data },
                { terms.data(), terms.size() * sizeof(float), Start::Data },
                { nullptr, entries * kResultWords * sizeof(uint32_t), Start::Zeros },
                { nullptr, rays * 4 * sizeof(float), Start::Unset },
                { nullptr, rays * sizeof(uint32_t), Start::Unset },
                { nullptr, 0, Start::Kept, &_tables },
                { nullptr, entries * kBuckets * kBuckets * sizeof(uint32_t), Start::Zeros },
                { nullptr, 2 * (std::size_t)(sweeps + 4) * sizeof(uint32_t), Start::Zeros },
                { nullptr, entries * kDirections * 2 * sizeof(float), Start::Unset },
                { nullptr, entries * kDirections * sizeof(float), Start::Unset },
                { nullptr, vertices * sizeof(uint32_t), Start::Zeros },
                { nullptr, vertices * 4 * sizeof(float), Start::Unset },
                { nullptr, vertices * 4 * sizeof(float), Start::Unset },
                { nullptr, extras ? vertices * 4 * sizeof(float) : 0, Start::Unset },
                { nullptr, aimed * sizeof(uint32_t), Start::Unset },
                { nullptr, 2 * layers() * batch.packedVertices * sizeof(float), Start::Unset, &batch.meshes },
                { nullptr, 0, Start::Kept, &_finished },
                { nullptr, 0, Start::Kept, &_sources },
                { nullptr, extendedBytes(batch), Start::Unset, &batch.extended },
            };
            constexpr std::size_t kBlocks = std::size(blocks);
            GpuBufferHandle own[kBlocks];
            const Transfers::Settled settled { _uploads };
            std::vector<GpuBinding> bindings;
            for (std::size_t i = 0; i < kBlocks; ++i) {
                GpuBufferHandle& buffer = blocks[i].kept ? *blocks[i].kept : own[i];
                if (blocks[i].start != Start::Kept && !acquire(blocks[i].bytes, buffer, error)) {
                    return false;
                }
                if (blocks[i].start == Start::Data) {
                    const Span uploading(timer(&GpuLensEntriesUse::uploadMs));
                    const GpuStatus s = _uploads.upload(blocks[i].data, blocks[i].bytes, buffer.buffer());
                    if (!s) {
                        return fail(error, "cannot upload the lens table's chief rays", s);
                    }
                }
                bindings.push_back(GpuBinding::storage((uint32_t)i, buffer.buffer()));
            }

            Span recording(timer(&GpuLensEntriesUse::recordMs));
            std::unique_ptr<GpuRecordContext> ctx;
            GpuStatus s = _runtime.newRecordContext(ctx);
            if (!s) {
                return fail(error, "cannot record the lens table", s);
            }
            if (cancelled) {
                ctx->setAbortCheck(cancelled);
            }
            const GroupClock clock(_runtime, *ctx, _use != nullptr);
            GpuLensEntriesPush push;
            push.entries = (uint32_t)tasks.size();
            push.raysPerEntry = _raysPerEntry;
            push.meshN = (uint32_t)_job.meshN;
            push.vertices = (uint32_t)_layout.vertices.size();
            push.upperVertices = _layout.upper;
            push.wanted = (_job.slopes ? 1u : 0u) | (_job.footprints ? 2u : 0u);
            push.packedVertices = batch.packedVertices;
            const auto dispatch = [&](EntryKernel kernel, const std::array<uint32_t, 3>& threads, uint64_t work) {
                GpuStatus done = ctx->dispatchBindings(_kernels[kernel], bindings, std::as_bytes(std::span(&push, 1)), threads);
                if (done) {
                    ctx->computeBarrier();
                    done = ctx->chargeWork(work);
                }

                return done;
            };
            const auto perEntry = [&](EntryKernel kernel, uint64_t work) {
                return dispatch(kernel, { push.entries * _kernels[kernel]->desc().groupSize[0], 1u, 1u }, work);
            };
            const uint64_t surfacesPerRay = (surfaces.size() + entries - 1) / entries;
            // Threads that take items from a queue until it is empty: enough of them for so many aims, charged as
            // so many.
            const auto search = [&](EntryKernel kernel, uint64_t most, uint64_t charged) {
                const uint64_t size = _kernels[kernel]->desc().groupSize[0];
                const uint64_t groups = std::clamp<uint64_t>(most / (kAimsPerThread * size), std::min<uint64_t>(entries, 64), kMostEntries);

                return dispatch(kernel, { (uint32_t)(groups * size), 1u, 1u }, charged * kAimRays * surfacesPerRay * kSurfaceWork);
            };
            const uint64_t tracing = (uint64_t)_raysPerEntry * surfaces.size() * kSurfaceWork, reading = (uint64_t)rays * kSurfaceWork;
            for (std::size_t i = 0; i < kBlocks && s; ++i) {
                if (blocks[i].start == Start::Zeros && blocks[i].bytes > 0) {
                    s = ctx->fillBuffer(own[i].buffer(), blocks[i].bytes, 0u);
                }
            }
            if (s && at == 0) {
                s = ctx->fillBuffer(_finished.buffer(), (std::size_t)_channel.items() * sizeof(uint32_t), 0u);
            }
            for (int pass = 0; pass < kCoarsePasses && s; ++pass) {
                // Few entries are left to narrow after the first pass.
                s = dispatch(eEntryCoarse, { _raysPerEntry, push.entries, 1u }, pass == 0 ? tracing : tracing / 8);
                if (s) {
                    s = perEntry(eEntryBounds, reading);
                }
                push.narrowed *= 0.25f;
            }
            if (s) {
                s = dispatch(eEntryFine, { _raysPerEntry, push.entries, 1u }, tracing);
            }
            // The tail's bracket narrows to a bin's width at each run.
            for (const EntryKernel kernel : { eEntryMean, eEntryMap, eEntryTail, eEntryTail, eEntryRings, eEntryCut }) {
                if (s) {
                    s = perEntry(kernel, reading);
                }
            }
            clock.end(*ctx, 0);
            // The outlines' centres and radii take counts' first two passes, the meshes the others.
            if (s) {
                s = search(eEntryOutline, entries, entries);
            }
            if (s) {
                s = dispatch(eEntryMarch, { kDirections, push.entries, 1u }, reading);
            }
            if (s) {
                push.phase = 1;
                push.pass = 1;
                s = search(eEntryOutline, entries * kDirections * kDirectionAims, entries * kDirections * kDirectionAims);
            }
            clock.end(*ctx, 1);
            if (s && _job.meshN > 0) {
                push.phase = kPhaseFirst;
                push.pass = 2;
                push.chunk = 4;
                s = search(eEntryAim, aimed, aimed);
                clock.end(*ctx, 2);
                push.chunk = 1;
                for (int sweep = 0; sweep <= sweeps && s; ++sweep) {
                    push.phase = sweep < sweeps ? kPhaseSweep : kPhaseRim;
                    ++push.pass;
                    // The sweeps together aim no vertex twice, and few entries still have any after the first of
                    // them. What is charged beyond that would teach the device to put too much in one submit.
                    const int spent = push.phase == kPhaseRim ? 0 : std::min(sweep, 8);
                    s = perEntry(eEntryPick, (aimed * kSurfaceWork / 8) >> spent);
                    if (s) {
                        s = search(eEntryAim, aimed / 8, (aimed / 8) >> spent);
                    }
                }
                if (s) {
                    s = perEntry(eEntryAgreement, (uint64_t)entries * kAgreementReads * kSurfaceWork);
                }
                if (s) {
                    s = dispatch(eEntryPack, { push.vertices, push.entries, 1u }, aimed);
                }
            }
            if (_job.meshN == 0) {
                clock.end(*ctx, 2);
            }
            clock.end(*ctx, 3);
            for (const std::size_t i : { kResults, kOutlines }) {
                if (s) {
                    const std::size_t bytes = blocks[i].bytes;
                    s = ctx->copyBuffer(own[i].buffer(), 0, (i == kResults ? _results : _outlines).buffer(), bytes / entries * batch.firstEntry, bytes);
                }
            }
            if (s && at + 1 == _batches.size() && _job.meshN > 0) {
                s = finish(*ctx, bindings, push);
            }
            clock.end(*ctx, 4);
            recording.stop();
            if (s) {
                const Span uploading(timer(&GpuLensEntriesUse::uploadMs));
                s = _uploads.wait();
            }
            const Span waiting(timer(&GpuLensEntriesUse::waitMs));
            if (s) {
                if (_use) {
                    _use->batchWork = std::max(_use->batchWork, ctx->largestBatch());
                }
                s = ctx->submitAndWait(30'000'000'000ull, cancelled);
                if (s.result == VK_ERROR_DEVICE_LOST) {
                    // The context lets go of the queries and buffers on a loss, which the device may still be using.
                    _runtime.device().drainQueues();
                }
            }
            if (_use) {
                _use->submits += ctx->batchCount();
                if (s) {
                    clock.read(_use->gpuMs);
                }
            }
            ctx.reset();
            if (!s) {
                return s.aborted || (cancelled && cancelled()) ? fail(error, "cancelled") : fail(error, "cannot trace the lens table", s);
            }

            return true;
        }

        // Extends every batch's meshes and finds their reach, or leaves those as they are that the build has to.
        GpuStatus finish(GpuRecordContext& ctx,
                         std::vector<GpuBinding> bindings,
                         GpuLensEntriesPush push)
        {
            GpuStatus s;
            for (const std::size_t shared : { kResults, kOutlines }) {
                bindings[shared] = GpuBinding::storage((uint32_t)shared, (shared == kResults ? _results : _outlines).buffer());
            }
            push.places = _channel.places;
            push.rowPlaces = _channel.rowPlaces;
            push.fieldSide = _channel.fieldSide;
            push.outVertices = _outVertices;
            push.finish = _channel.finish ? 1 : 0;
            push.tail = (float)_job.reachTail;
            const uint64_t cells = (uint64_t)(_job.meshN - 1) * (_job.meshN - 1);
            for (const Batch& batch : _batches) {
                bindings[kHeads] = GpuBinding::storage((uint32_t)kHeads, batch.heads.buffer());
                bindings[kMeshes] = GpuBinding::storage((uint32_t)kMeshes, batch.meshes.buffer());
                bindings[kExtended] = GpuBinding::storage((uint32_t)kExtended, batch.extended.buffer());
                push.entries = batch.entries;
                push.packedVertices = batch.packedVertices;
                push.firstItem = batch.firstItem;
                push.items = batch.items;
                push.firstEntry = batch.firstEntry;
                for (const EntryKernel kernel : { eEntryExtend, eEntryReach }) {
                    if (!s || (kernel == eEntryReach && !_channel.finish)) {
                        continue;
                    }
                    s = ctx.dispatchBindings(_kernels[kernel], bindings, std::as_bytes(std::span(&push, 1)),
                                             { batch.items * _kernels[kernel]->desc().groupSize[0], 1u, 1u });
                    if (s) {
                        ctx.computeBarrier();
                        s = ctx.chargeWork(batch.items * kSurfaceWork * (kernel == eEntryExtend ? _layout.vertices.size() * kExtendReads : cells * kReachReads));
                    }
                }
            }

            return s;
        }

        bool read(std::vector<LensGridPoint>* points,
                  std::string* error)
        {
            const std::size_t entries = _channel.tasks.size();
            const std::shared_ptr<PackedChannel> read = std::make_shared<PackedChannel>();
            Span downloading(timer(&GpuLensEntriesUse::downloadMs));
            Transfers downloads(_runtime);
            GpuStatus s;
            const auto download = [&](GpuBufferHandle& buffer, auto* to, std::size_t count) {
                using Value = typename std::remove_pointer_t<decltype(to)>::element_type;
                *to = std::make_unique_for_overwrite<Value[]>(count);
                if (s) {
                    s = downloads.download(buffer.buffer(), to->get(), count * sizeof(Value));
                }
                if (_use) {
                    _use->bytesRead += count * sizeof(Value);
                }
            };
            download(_results, &read->results, entries * kResultWords);
            download(_outlines, &read->outlines, entries * kDirections);
            if (_channel.finish) {
                download(_finished, &read->finished, _channel.items());
            }
            for (std::size_t i = 0; i < _batches.size() && _job.meshN > 0; ++i) {
                Batch& batch = _batches[i];
                read->parts.push_back({ batch.firstItem, batch.items, nullptr });
                download(batch.extended, &read->parts.back().values, extendedBytes(batch) / sizeof(float));
            }
            const GpuStatus waited = downloads.wait();
            downloading.stop();
            if (!s || !waited) {
                if (!waited) {
                    // The transfers' own thread may still be copying to this memory.
                    GpuDevice::parkForever(read);
                }

                return fail(error, "cannot read the lens table back", s ? waited : s);
            }

            const Span unpacking(timer(&GpuLensEntriesUse::unpackMs));
            read->layout = _heldLayout;
            read->meshN = _job.meshN;
            read->outVertices = _outVertices;
            read->slopes = _job.slopes;
            read->footprints = _job.footprints;
            for (std::size_t i = 0; i < entries; ++i) {
                const std::size_t t = _channel.tasks[i];
                unpackEntry(_job, _job.tasks[t], &read->results[i * kResultWords], &read->outlines[i * kDirections], &(*points)[t]);
            }
            // The light around a place that holds none is no matter.
            for (uint32_t place = 0; place < _channel.places; ++place) {
                (*points)[_channel.firstTask + place].finished = _channel.finish && _channel.sources[place] == kNoSource;
            }
            for (uint32_t item = 0; item < _channel.items(); ++item) {
                const uint32_t place = _channel.sources[_channel.places + item], source = _channel.sources[place];
                const std::size_t t = _channel.firstTask + place;
                LensGridPoint& pt = (*points)[t];
                pt.finished = _channel.finish && read->finished[item] != kUnfinished;
                const uint32_t* const words = &read->results[source * kResultWords];
                const bool own = _channel.tasks[source] == t;
                if (_job.meshN == 0 || words[kWordMade] == 0 || (!own && (!_channel.finish || words[kWordDraws] == 0))) {
                    continue;
                }
                if (pt.finished) {
                    std::memcpy(&pt.reachMm, &read->finished[item], sizeof(pt.reachMm));
                }
                pt.packed = read;
                pt.packedAt = item;
            }

            return true;
        }

        // Places in the kernels' binding order.
        static constexpr std::size_t kHeads = 0, kResults = 3, kTables = 6, kOutlines = 10, kMeshes = 16, kFinished = 17, kSources = 18, kExtended = 19;

        GpuRuntime& _runtime;
        const EntryKernels& _kernels;
        const LensGridJob& _job;
        const Channel& _channel;
        const std::shared_ptr<const MeshLayout> _heldLayout;
        const MeshLayout& _layout;
        uint32_t _raysPerEntry;
        std::vector<Batch> _batches;
        GpuLensEntriesUse* _use;
        uint32_t _outVertices = 0;
        // Of the whole channel, as the kernels' of the same names.
        GpuBufferHandle _tables, _sources, _results, _outlines, _finished;
        Transfers _uploads;
    };

} // namespace

bool
makeLensEntries(GpuRuntime& runtime,
                const LensGridJob& job,
                std::vector<LensGridPoint>* points,
                std::string* error,
                const std::function<bool()>& cancelled,
                GpuLensEntriesUse* use)
{
    points->clear();
    if (job.grid < 2 || job.grid % 2 != 0 || job.rings < 1 || job.rings > Natron::LensTrace::TracedKernel::kMaxRings) {
        return fail(error, "the grid or the radial profile has an unsupported size");
    }
    if (job.meshN != 0 && (job.meshN < 3 || job.meshN % 2 == 0)) {
        return fail(error, "the spot meshes have no middle row");
    }
    if (job.meshN > kMeshMost) {
        return fail(error, "the spot meshes have too many vertices");
    }
    if (job.terms.phase.active()) {
        return fail(error, "the pupil terms carry a phase image");
    }
    std::vector<LensGridPoint> out(job.tasks.size());
    bool any = false, full = false;
    for (std::size_t t = 0; t < job.tasks.size(); ++t) {
        const LensGridJob::Task& task = job.tasks[t];
        out[t].objectX = task.objectX;
        out[t].objectY = task.objectY;
        out[t].chiefX = task.chiefX;
        out[t].chiefY = task.chiefY;
        if (task.base) {
            any = true;
            full = full || !task.symmetric;
        } else {
            out[t].status = task.chiefFound ? 4 : 1;
        }
    }
    if (!any) {
        return fail(error, "no chief ray of the lens can be followed in single precision");
    }
    EntryKernels kernels;
    for (std::size_t i = 0; i < kEntryKernelCount; ++i) {
        const GpuStatus s = entryKernel(runtime, i, kernels[i]);
        if (!s) {
            return fail(error, "cannot build the lens table's kernels", s);
        }
    }
    const uint32_t grid = (uint32_t)job.grid, raysPerEntry = full ? grid * grid : grid * grid / 2;
    const std::shared_ptr<const MeshLayout> layout = std::make_shared<const MeshLayout>(job.meshN > 0 ? meshLayout(job.meshN) : MeshLayout());
    std::unique_ptr<GpuRecordContext> ctx;
    const GpuStatus recording = runtime.newRecordContext(ctx);
    if (!recording) {
        return fail(error, "cannot record the lens table", recording);
    }
    const uint64_t bytes = std::min<uint64_t>(kEntryBufferBytes, ctx->maxScratchBytes());
    ctx.reset();
    const uint64_t perEntry = std::max<uint64_t>(raysPerEntry, (uint64_t)job.meshN * job.meshN) * 4 * sizeof(float);
    const std::size_t batchItems = (std::size_t)std::clamp<uint64_t>(bytes / perEntry, 1, kMostEntries);
    const uint64_t allocations = use ? runtime.pool().allocationCount() : 0;
    // The entries of one channel have their neighbours in defocus and field among each other.
    for (std::size_t first = 0; first < job.tasks.size();) {
        const Channel channel = channelAt(job, first);
        first += channel.places;
        if (!channel.tasks.empty() && !ChannelMaker(runtime, kernels, job, channel, layout, raysPerEntry, batchItems, use).make(&out, error, cancelled)) {
            return false;
        }
    }
    *points = std::move(out);
    if (use) {
        use->newAllocs += runtime.pool().allocationCount() - allocations;
    }

    return true;
}

bool
lensEntriesReady(GpuRuntime& runtime,
                 std::shared_ptr<void> hold)
{
    EntryBuilds& all = entryBuilds();
    const uint64_t generation = runtime.generation();
    std::lock_guard<std::mutex> lock(all.mutex);
    const auto added = all.builds.try_emplace(generation);
    EntryBuilds::Build& build = added.first->second;
    if (added.second) {
        build.running = true;
        try {
            std::thread(buildEntryKernels, &runtime, generation, std::move(hold)).detach();
        } catch (const std::exception&) {
            build.running = false;
        }
    }

    return build.ready;
}

bool
waitForLensEntries(const GpuRuntime& runtime,
                   std::chrono::milliseconds timeout)
{
    return waitForEntryBuild(runtime, timeout, false);
}

bool
stopLensEntriesBuild(const GpuRuntime& runtime,
                     std::chrono::milliseconds timeout)
{
    return waitForEntryBuild(runtime, timeout, true);
}

bool
lensGridsSupported(const GpuRuntime& runtime)
{
    return runtime.device().info().shaderFloat64;
}

int
lensQueryPoolsForTests()
{
    return gQueryPools.load(std::memory_order_relaxed);
}

bool
intersectLensSurface(GpuRuntime& runtime,
                     const LensGridJob& job,
                     int surface,
                     const std::vector<GpuOpticsRay>& rays,
                     std::vector<GpuOpticsHit>* hits,
                     std::string* error)
{
    constexpr uint32_t kProbeRayWords = 6;
    constexpr uint32_t kProbeHitWords = 7;
    hits->clear();
    if (!lensGridsSupported(runtime)) {
        return fail(error, "the device has no double-precision shaders");
    }
    if (surface < 0 || (std::size_t)surface >= job.surfaces.size() || job.wavelengths <= 0
        || job.ior.size() != job.surfaces.size() * (std::size_t)job.wavelengths) {
        return fail(error, "the surface is not in the lens, or the indices do not match its surfaces");
    }
    if (rays.empty()) {
        return true;
    }

    uint32_t iorOffset = 0;
    std::vector<double> lensWords = packLens(job, &iorOffset);
    std::vector<double> rayWords(rays.size() * kProbeRayWords);
    for (std::size_t i = 0; i < rays.size(); ++i) {
        std::copy(rays[i].position, rays[i].position + 3, rayWords.begin() + i * kProbeRayWords);
        std::copy(rays[i].direction, rays[i].direction + 3, rayWords.begin() + i * kProbeRayWords + 3);
    }
    const auto hitMemory = std::make_shared<std::vector<double>>(rays.size() * kProbeHitWords);
    std::vector<double>& hitWords = *hitMemory;

    GpuBufferHandle lensBuffer, rayBuffer, hitBuffer;
    const struct {
        GpuBufferHandle* handle;
        std::size_t bytes;
    } allocations[] = {
        { &lensBuffer, lensWords.size() * sizeof(double) },
        { &rayBuffer, rayWords.size() * sizeof(double) },
        { &hitBuffer, hitWords.size() * sizeof(double) },
    };
    for (const auto& a : allocations) {
        const GpuStatus s = runtime.acquire(a.bytes, *a.handle);
        if (!s) {
            return fail(error, "cannot allocate the intersection buffers", s);
        }
    }
    GpuStatus s = transfer(runtime, lensBuffer.buffer(), lensWords.data(), lensWords.size() * sizeof(double), true);
    if (s) {
        s = transfer(runtime, rayBuffer.buffer(), rayWords.data(), rayWords.size() * sizeof(double), true);
    }
    if (!s) {
        return fail(error, "cannot upload the lens or the rays", s);
    }

    std::unique_ptr<GpuRecordContext> ctx;
    s = runtime.newRecordContext(ctx);
    if (!s) {
        return fail(error, "cannot record the intersection", s);
    }
    GpuOpticsIntersectPush push;
    push.surfaces = (uint32_t)job.surfaces.size();
    push.wavelengths = (uint32_t)job.wavelengths;
    push.iorOffset = iorOffset;
    push.rayCount = (uint32_t)rays.size();
    push.surface = (uint32_t)surface;
    s = ctx->dispatch(GpuKernelId::optics_intersect, { &lensBuffer.buffer(), &rayBuffer.buffer(), &hitBuffer.buffer() },
                      push, { push.rayCount, 1, 1 });
    if (s) {
        s = ctx->submitAndWait();
    }
    ctx.reset();
    if (!s) {
        return fail(error, "cannot run the intersection", s);
    }
    s = transfer(runtime, hitBuffer.buffer(), hitWords.data(), hitWords.size() * sizeof(double), false);
    if (!s) {
        // The transfers' own thread may still be copying to this memory.
        GpuDevice::parkForever(hitMemory);

        return fail(error, "cannot read the hits back", s);
    }

    hits->resize(rays.size());
    for (std::size_t i = 0; i < rays.size(); ++i) {
        const double* w = &hitWords[i * kProbeHitWords];
        GpuOpticsHit& h = (*hits)[i];
        h.valid = w[0] != 0.;
        std::copy(w + 1, w + 4, h.position);
        std::copy(w + 4, w + 7, h.normal);
    }

    return true;
}

} // namespace gpu

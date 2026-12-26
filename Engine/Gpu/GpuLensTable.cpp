#include "GpuLensTable.h"

#include "GpuBuffer.h"
#include "GpuBufferPool.h"
#include "GpuKernel.h"
#include "GpuRecord.h"
#include "GpuRuntime.h"

#include "Engine/Optics/TraceDelta.h"
#include "Global/FloatingPointExceptions.h"

#include <algorithm>
#include <array>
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

namespace gpu {

namespace {

    using Natron::LensTrace::LensGridJob;
    using Natron::LensTrace::LensGridPoint;

    // Must match lenstable.slang, opticsIntersect.slang and opticsTrace.slang.
    constexpr uint32_t kHeaderWords = 24;
    constexpr uint32_t kSurfaceWords = 12;
    constexpr uint32_t kTaskWords = 17;
    constexpr uint32_t kSolvedWords = 12;
    constexpr uint32_t kRayWords = 6;
    constexpr uint32_t kFlagWords = 3;

    // Tasks a submission: few enough that one batch's rays stay a few tens of MB and a cancel waits
    // for little, enough that a draft table takes a handful.
    constexpr std::size_t kBatchTasks = 256;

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

    // LensTable.cpp's kCoarsePasses.
    constexpr int kCoarsePasses = 8;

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
        GpuKernelId::lensdelta_agreement, GpuKernelId::lensdelta_pack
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
        head.flags = (task.symmetric ? kEntrySymmetric : 0u) | (task.pupil ? kEntryPupil : 0u);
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

    // The header, the surfaces, their coefficients, then the indices; *iorOffset is where those start.
    std::vector<double>
    packLens(const LensGridJob& job,
             uint32_t* iorOffset)
    {
        std::vector<double> words(kHeaderWords + job.surfaces.size() * kSurfaceWords, 0.);
        words[0] = job.imagePlaneZ;
        words[1] = job.sensorZ;
        words[2] = job.stopRadius;
        words[3] = job.entrancePupilZ;
        words[4] = job.focusDistanceMm;
        words[5] = job.focalLengthMm;
        words[6] = job.frontSemiDiameter;
        words[7] = job.reach;
        const Natron::Optics::PupilTerms& t = job.terms;
        const double terms[] = { job.fieldRadiusMm, t.impression, t.impressionPower, t.coma, t.astigmatism, t.fieldCurvature, t.zonalRipple,
                                 t.rippleRings, t.lobes, t.lobeCount, t.lobePower, t.lobeAngle + 3.14159265358979323846, t.caGreenMagenta, t.caRedBlue };
        static_assert(sizeof(terms) / sizeof(double) == kHeaderWords - 10, "the header's terms follow lenstable.slang's kHeader slots");
        std::copy(std::begin(terms), std::end(terms), words.begin() + 8);
        words[kHeaderWords - 2] = job.entrancePupilZX;
        words[kHeaderWords - 1] = job.focalLengthMmX;
        for (std::size_t i = 0; i < job.surfaces.size(); ++i) {
            const LensGridJob::Surface& s = job.surfaces[i];
            const std::size_t base = kHeaderWords + i * kSurfaceWords;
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
        if (s) {
            s = runtime.wait(done);
        }

        return s;
    }

    // Makes the entries of tasks, which index job's tasks, all with a base ray.
    bool
    makeEntryBatch(GpuRuntime& runtime,
                   const EntryKernels& kernels,
                   const LensGridJob& job,
                   std::span<const std::size_t> tasks,
                   uint32_t raysPerEntry,
                   const MeshLayout& layout,
                   std::vector<LensGridPoint>* points,
                   std::string* error,
                   const std::function<bool()>& cancelled)
    {
        std::vector<EntryHead> heads;
        std::vector<Natron::Optics::DeltaSurface> surfaces;
        std::vector<float> terms;
        uint32_t packedVertices = 0;
        for (const std::size_t t : tasks) {
            const Natron::Optics::DeltaChief& base = *job.tasks[t].base;
            heads.push_back(entryHead(job, job.tasks[t]));
            heads.back().firstSurface = (uint32_t)surfaces.size();
            heads.back().firstPacked = packedVertices;
            packedVertices += job.tasks[t].symmetric ? layout.upper : (uint32_t)layout.vertices.size();
            for (Natron::Optics::DeltaSurface s : base.surfaces) {
                s.firstTerm += (int32_t)terms.size();
                surfaces.push_back(s);
            }
            terms.insert(terms.end(), base.terms.begin(), base.terms.end());
        }
        if (terms.empty()) {
            terms.push_back(0.f);
        }
        // In doubles, as the shaders' own sines may be off by much of a bracket's width.
        std::vector<uint32_t> tables(kDirections);
        for (uint32_t k = 0; k < kSamples; ++k) {
            const double t = 3.14159265358979323846 * k / (kSamples - 1);
            const float towards[2] = { (float)std::cos(t), (float)std::sin(t) };
            std::memcpy(&tables[2 * k], towards, sizeof(towards));
        }
        tables.insert(tables.end(), layout.vertices.begin(), layout.vertices.end());
        const std::size_t entries = tasks.size(), rays = entries * raysPerEntry;
        const std::size_t vertices = entries * job.meshN * job.meshN, aimed = entries * layout.vertices.size();
        const bool extras = job.slopes || job.footprints;
        const int sweeps = job.meshN > 0 ? job.meshPasses : 0;
        std::vector<uint32_t> results(entries * kResultWords, 0u);
        std::vector<float> outlines(entries * kDirections);
        std::vector<float> meshes(2 * (std::size_t)packedVertices * (1 + (job.slopes ? 1 : 0) + (job.footprints ? 1 : 0)));

        // In the kernels' binding order; those without data hold what the device alone reads.
        enum class Start {
            Unset,
            Data,
            Zeros,
        };
        const struct {
            void* data;
            std::size_t bytes;
            Start start;
        } blocks[] = {
            { heads.data(), heads.size() * sizeof(EntryHead), Start::Data },
            { surfaces.data(), surfaces.size() * sizeof(Natron::Optics::DeltaSurface), Start::Data },
            { terms.data(), terms.size() * sizeof(float), Start::Data },
            { results.data(), results.size() * sizeof(uint32_t), Start::Zeros },
            { nullptr, rays * 4 * sizeof(float), Start::Unset },
            { nullptr, rays * sizeof(uint32_t), Start::Unset },
            { tables.data(), tables.size() * sizeof(uint32_t), Start::Data },
            { nullptr, entries * kBuckets * kBuckets * sizeof(uint32_t), Start::Zeros },
            { nullptr, 2 * (std::size_t)(sweeps + 4) * sizeof(uint32_t), Start::Zeros },
            { nullptr, entries * kDirections * 2 * sizeof(float), Start::Unset },
            { outlines.data(), outlines.size() * sizeof(float), Start::Unset },
            { nullptr, vertices * sizeof(uint32_t), Start::Zeros },
            { nullptr, vertices * 4 * sizeof(float), Start::Unset },
            { nullptr, vertices * 4 * sizeof(float), Start::Unset },
            { nullptr, extras ? vertices * 4 * sizeof(float) : 0, Start::Unset },
            { nullptr, aimed * sizeof(uint32_t), Start::Unset },
            { meshes.data(), meshes.size() * sizeof(float), Start::Unset },
        };
        constexpr std::size_t kResults = 3, kOutlines = 10, kMeshes = 16;
        constexpr std::size_t kBlocks = std::size(blocks);
        GpuBufferHandle buffers[kBlocks];
        std::vector<GpuBinding> bindings;
        for (std::size_t i = 0; i < kBlocks; ++i) {
            GpuStatus s = runtime.acquire(std::max<std::size_t>(blocks[i].bytes, 16), buffers[i]);
            if (!s) {
                return fail(error, "cannot allocate the lens table's buffers", s);
            }
            if (blocks[i].start == Start::Data) {
                s = transfer(runtime, buffers[i].buffer(), blocks[i].data, blocks[i].bytes, true);
                if (!s) {
                    return fail(error, "cannot upload the lens table's chief rays", s);
                }
            }
            bindings.push_back(GpuBinding::storage((uint32_t)i, buffers[i].buffer()));
        }

        std::unique_ptr<GpuRecordContext> ctx;
        GpuStatus s = runtime.newRecordContext(ctx);
        if (!s) {
            return fail(error, "cannot record the lens table", s);
        }
        if (cancelled) {
            ctx->setAbortCheck(cancelled);
        }
        GpuLensEntriesPush push;
        push.entries = (uint32_t)tasks.size();
        push.raysPerEntry = raysPerEntry;
        push.meshN = (uint32_t)job.meshN;
        push.vertices = (uint32_t)layout.vertices.size();
        push.upperVertices = layout.upper;
        push.wanted = (job.slopes ? 1u : 0u) | (job.footprints ? 2u : 0u);
        push.packedVertices = packedVertices;
        const auto dispatch = [&](EntryKernel kernel, const std::array<uint32_t, 3>& threads, uint64_t work) {
            GpuStatus done = ctx->dispatchBindings(kernels[kernel], bindings, std::as_bytes(std::span(&push, 1)), threads);
            if (done) {
                ctx->computeBarrier();
                done = ctx->chargeWork(work);
            }

            return done;
        };
        const auto perEntry = [&](EntryKernel kernel, uint64_t work) {
            return dispatch(kernel, { push.entries * kernels[kernel]->desc().groupSize[0], 1u, 1u }, work);
        };
        const uint64_t surfacesPerRay = (surfaces.size() + entries - 1) / entries;
        // Threads that take items from a queue until it is empty: enough of them for so many aims, charged as
        // so many.
        const auto search = [&](EntryKernel kernel, uint64_t most, uint64_t charged) {
            const uint64_t size = kernels[kernel]->desc().groupSize[0];
            const uint64_t groups = std::clamp<uint64_t>(most / (kAimsPerThread * size), std::min<uint64_t>(entries, 64), kMostEntries);

            return dispatch(kernel, { (uint32_t)(groups * size), 1u, 1u }, charged * kAimRays * surfacesPerRay * kSurfaceWork);
        };
        const uint64_t tracing = (uint64_t)raysPerEntry * surfaces.size() * kSurfaceWork, reading = (uint64_t)rays * kSurfaceWork;
        for (std::size_t i = 0; i < kBlocks && s; ++i) {
            if (blocks[i].start == Start::Zeros && blocks[i].bytes > 0) {
                s = ctx->fillBuffer(buffers[i].buffer(), blocks[i].bytes, 0u);
            }
        }
        for (int pass = 0; pass < kCoarsePasses && s; ++pass) {
            // Few entries are left to narrow after the first pass.
            s = dispatch(eEntryCoarse, { raysPerEntry, push.entries, 1u }, pass == 0 ? tracing : tracing / 8);
            if (s) {
                s = perEntry(eEntryBounds, reading);
            }
            push.narrowed *= 0.25f;
        }
        if (s) {
            s = dispatch(eEntryFine, { raysPerEntry, push.entries, 1u }, tracing);
        }
        // The tail's bracket narrows to a bin's width at each run.
        for (const EntryKernel kernel : { eEntryMean, eEntryMap, eEntryTail, eEntryTail, eEntryRings, eEntryCut }) {
            if (s) {
                s = perEntry(kernel, reading);
            }
        }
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
        if (s && job.meshN > 0) {
            push.phase = kPhaseFirst;
            push.pass = 2;
            push.chunk = 4;
            s = search(eEntryAim, aimed, aimed);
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
        if (s) {
            s = ctx->submitAndWait(30'000'000'000ull, cancelled);
        }
        ctx.reset();
        if (!s) {
            return fail(error, s.aborted ? "cancelled" : "cannot trace the lens table", s);
        }
        for (const std::size_t i : { kResults, kOutlines, kMeshes }) {
            if (blocks[i].bytes > 0) {
                s = transfer(runtime, buffers[i].buffer(), blocks[i].data, blocks[i].bytes, false);
            }
            if (!s) {
                return fail(error, "cannot read the lens table back", s);
            }
        }
        for (std::size_t i = 0; i < tasks.size(); ++i) {
            LensGridPoint& pt = (*points)[tasks[i]];
            const LensGridJob::Task& task = job.tasks[tasks[i]];
            const uint32_t* const words = &results[i * kResultWords];
            unpackEntry(job, task, words, &outlines[i * kDirections], &pt);
            if (job.meshN == 0 || words[kWordMade] == 0) {
                continue;
            }
            const float* values = meshes.data() + 2 * (std::size_t)heads[i].firstPacked;
            unpackMesh(layout, job.meshN, task.symmetric, values, &pt.mesh);
            if (job.slopes) {
                values += 2 * (std::size_t)packedVertices;
                unpackMesh(layout, job.meshN, task.symmetric, values, &pt.slope);
            }
            if (job.footprints) {
                values += 2 * (std::size_t)packedVertices;
                unpackMesh(layout, job.meshN, task.symmetric, values, &pt.footprint);
            }
        }

        return true;
    }

} // namespace

bool
makeLensEntries(GpuRuntime& runtime,
                const LensGridJob& job,
                std::vector<LensGridPoint>* points,
                std::string* error,
                const std::function<bool()>& cancelled)
{
    points->clear();
    if (job.grid < 2 || job.grid % 2 != 0 || job.rings < 1 || job.rings > Natron::LensTrace::TracedKernel::kMaxRings) {
        return fail(error, "the grid or the radial profile has an unsupported size");
    }
    if (job.meshN != 0 && (job.meshN < 3 || job.meshN % 2 == 0)) {
        return fail(error, "the spot meshes have no middle row");
    }
    if (job.terms.phase.active()) {
        return fail(error, "the pupil terms carry a phase image");
    }
    std::vector<LensGridPoint> out(job.tasks.size());
    std::vector<std::size_t> tasks;
    bool full = false;
    for (std::size_t t = 0; t < job.tasks.size(); ++t) {
        const LensGridJob::Task& task = job.tasks[t];
        out[t].objectX = task.objectX;
        out[t].objectY = task.objectY;
        out[t].chiefX = task.chiefX;
        out[t].chiefY = task.chiefY;
        if (task.base) {
            tasks.push_back(t);
            full = full || !task.symmetric;
        } else {
            out[t].status = task.chiefFound ? 4 : 1;
        }
    }
    if (tasks.empty()) {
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
    const MeshLayout layout = job.meshN > 0 ? meshLayout(job.meshN) : MeshLayout();
    const uint64_t bytes = std::min<uint64_t>(kEntryBufferBytes, runtime.device().info().maxStorageBufferRange);
    const uint64_t perEntry = std::max<uint64_t>(raysPerEntry, (uint64_t)job.meshN * job.meshN) * 4 * sizeof(float);
    const std::size_t batch = (std::size_t)std::clamp<uint64_t>(bytes / perEntry, 1, kMostEntries);
    for (std::size_t first = 0, count = 0; first < tasks.size(); first += count) {
        if (cancelled && cancelled()) {
            return fail(error, "cancelled");
        }
        // A batch holds entries of one channel, whose neighbours in defocus and field are then with them.
        count = 1;
        while (count < batch && first + count < tasks.size() && job.tasks[tasks[first + count]].channel == job.tasks[tasks[first]].channel) {
            ++count;
        }
        const std::span<const std::size_t> some = std::span<const std::size_t>(tasks).subspan(first, count);
        if (!makeEntryBatch(runtime, kernels, job, some, raysPerEntry, layout, &out, error, cancelled)) {
            return false;
        }
    }
    *points = std::move(out);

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

bool
traceLensGrids(GpuRuntime& runtime,
               const LensGridJob& job,
               std::vector<LensGridPoint>* points,
               std::string* error,
               const std::function<bool()>& cancelled)
{
    points->clear();
    if (!lensGridsSupported(runtime)) {
        return fail(error, "the device has no double-precision shaders");
    }
    if (job.surfaces.empty() || job.wavelengths <= 0 || job.grid <= 0
        || job.ior.size() != job.surfaces.size() * (std::size_t)job.wavelengths) {
        return fail(error, "the lens is empty or its indices do not match its surfaces");
    }
    if (job.tasks.empty()) {
        return true;
    }

    uint32_t iorOffset = 0;
    std::vector<double> lensWords = packLens(job, &iorOffset);
    const uint32_t grid = (uint32_t)job.grid;
    const bool fullRows = std::any_of(job.tasks.begin(), job.tasks.end(), [](const LensGridJob::Task& t) { return !t.symmetric; });
    const std::size_t upper = (std::size_t)(grid - grid / 2) * grid;
    const std::size_t perTask = fullRows ? (std::size_t)grid * grid : upper;
    const std::size_t batch = std::min(kBatchTasks, job.tasks.size());
    if (batch * perTask * kRayWords > std::numeric_limits<uint32_t>::max()) {
        return fail(error, "the grid is too large");
    }

    GpuBufferHandle lensBuffer, taskBuffer, solvedBuffer, hitBuffer, rayBuffer, flagBuffer;
    const struct {
        GpuBufferHandle* handle;
        std::size_t bytes;
    } allocations[] = {
        { &lensBuffer, lensWords.size() * sizeof(double) },
        { &taskBuffer, batch * kTaskWords * sizeof(double) },
        { &solvedBuffer, batch * kSolvedWords * sizeof(double) },
        { &hitBuffer, batch * perTask * sizeof(uint32_t) },
        { &rayBuffer, batch * perTask * kRayWords * sizeof(double) },
        { &flagBuffer, batch * perTask * kFlagWords * sizeof(uint32_t) },
    };
    for (const auto& a : allocations) {
        const GpuStatus s = runtime.acquire(a.bytes, *a.handle);
        if (!s) {
            return fail(error, "cannot allocate the lens table's buffers", s);
        }
    }
    GpuStatus s = transfer(runtime, lensBuffer.buffer(), lensWords.data(), lensWords.size() * sizeof(double), true);
    if (!s) {
        return fail(error, "cannot upload the lens", s);
    }

    std::vector<double> taskWords(batch * kTaskWords), solved(batch * kSolvedWords), rays(batch * perTask * kRayWords);
    std::vector<uint32_t> flags(batch * perTask * kFlagWords);
    std::vector<LensGridPoint> out(job.tasks.size());
    for (std::size_t first = 0; first < job.tasks.size(); first += batch) {
        if (cancelled && cancelled()) {
            return fail(error, "cancelled");
        }
        const std::size_t count = std::min(batch, job.tasks.size() - first);
        for (std::size_t t = 0; t < count; ++t) {
            const LensGridJob::Task& task = job.tasks[first + t];
            taskWords[t * kTaskWords + 0] = task.wavelength;
            taskWords[t * kTaskWords + 1] = task.u;
            taskWords[t * kTaskWords + 2] = task.heightMm;
            taskWords[t * kTaskWords + 3] = task.grid ? 1. : 0.;
            taskWords[t * kTaskWords + 4] = task.cosine;
            taskWords[t * kTaskWords + 5] = task.sine;
            taskWords[t * kTaskWords + 6] = task.symmetric ? 1. : 0.;
            taskWords[t * kTaskWords + 7] = task.chiefFound ? 1. : 0.;
            taskWords[t * kTaskWords + 8] = task.objectX;
            taskWords[t * kTaskWords + 9] = task.objectY;
            taskWords[t * kTaskWords + 10] = task.frontX;
            taskWords[t * kTaskWords + 11] = task.frontY;
            taskWords[t * kTaskWords + 12] = task.chiefX;
            taskWords[t * kTaskWords + 13] = task.chiefY;
            taskWords[t * kTaskWords + 14] = task.pupil ? 1. : 0.;
            taskWords[t * kTaskWords + 15] = task.channel;
            taskWords[t * kTaskWords + 16] = task.given ? 1. : 0.;
        }
        s = transfer(runtime, taskBuffer.buffer(), taskWords.data(), count * kTaskWords * sizeof(double), true);
        if (!s) {
            return fail(error, "cannot upload the tasks", s);
        }

        std::unique_ptr<GpuRecordContext> ctx;
        s = runtime.newRecordContext(ctx);
        if (!s) {
            return fail(error, "cannot record the lens table", s);
        }
        if (cancelled) {
            ctx->setAbortCheck(cancelled);
        }
        GpuLensTablePush push;
        push.surfaces = (uint32_t)job.surfaces.size();
        push.wavelengths = (uint32_t)job.wavelengths;
        push.iorOffset = iorOffset;
        push.taskCount = (uint32_t)count;
        push.grid = grid;
        push.fullRows = fullRows ? 1u : 0u;
        const std::initializer_list<const GpuBuffer*> buffers
            = { &lensBuffer.buffer(), &taskBuffer.buffer(), &solvedBuffer.buffer(),
                &hitBuffer.buffer(), &rayBuffer.buffer(), &flagBuffer.buffer() };
        const uint32_t taskThreads = (uint32_t)count;
        const uint32_t rayThreads = (uint32_t)(count * perTask);
        s = ctx->dispatch(GpuKernelId::lenstable_chief, buffers, push, { taskThreads, 1, 1 });
        if (s) {
            ctx->computeBarrier();
            s = ctx->dispatch(GpuKernelId::lenstable_coarse, buffers, push, { rayThreads, 1, 1 });
        }
        if (s) {
            ctx->computeBarrier();
            s = ctx->dispatch(GpuKernelId::lenstable_bounds, buffers, push, { taskThreads, 1, 1 });
        }
        if (s) {
            ctx->computeBarrier();
            s = ctx->dispatch(GpuKernelId::lenstable_fine, buffers, push, { rayThreads, 1, 1 });
        }
        if (s) {
            s = ctx->submitAndWait(30'000'000'000ull, cancelled);
        }
        ctx.reset();
        if (!s) {
            return fail(error, s.aborted ? "cancelled" : "cannot trace the lens table", s);
        }

        s = transfer(runtime, solvedBuffer.buffer(), solved.data(), count * kSolvedWords * sizeof(double), false);
        if (s) {
            s = transfer(runtime, rayBuffer.buffer(), rays.data(), count * perTask * kRayWords * sizeof(double), false);
        }
        if (s) {
            s = transfer(runtime, flagBuffer.buffer(), flags.data(), count * perTask * kFlagWords * sizeof(uint32_t), false);
        }
        if (!s) {
            return fail(error, "cannot read the lens table back", s);
        }

        for (std::size_t t = 0; t < count; ++t) {
            LensGridPoint& pt = out[first + t];
            const double* w = &solved[t * kSolvedWords];
            pt.status = (int)w[0];
            pt.objectX = w[1];
            pt.chiefX = w[2];
            pt.centreX = w[4];
            pt.halfX = w[5];
            pt.halfY = w[6];
            pt.objectY = w[7];
            pt.chiefY = w[8];
            pt.centreY = w[10];
            const LensGridJob::Task& task = job.tasks[first + t];
            if (pt.status != 0 || !task.grid) {
                continue;
            }
            // A symmetric task keeps the upper half of its rows, wherever the dispatch traced them.
            const std::size_t kept = task.symmetric ? upper : perTask, skipped = perTask - kept;
            pt.stopX.resize(kept);
            pt.stopY.resize(kept);
            pt.hitX.resize(kept);
            pt.hitY.resize(kept);
            pt.frontX.resize(kept);
            pt.frontY.resize(kept);
            pt.blocked.resize(kept);
            pt.valid.resize(kept);
            for (std::size_t k = 0; k < kept; ++k) {
                const double* r = &rays[(t * perTask + skipped + k) * kRayWords];
                const uint32_t* f = &flags[(t * perTask + skipped + k) * kFlagWords];
                pt.stopX[k] = r[0];
                pt.stopY[k] = r[1];
                pt.hitX[k] = r[2];
                pt.hitY[k] = r[3];
                pt.frontX[k] = r[4];
                pt.frontY[k] = r[5];
                pt.valid[k] = f[0] != 0 ? 1 : 0;
                pt.blocked[k] = (uint64_t)f[1] | ((uint64_t)f[2] << 32);
            }
        }
    }
    *points = std::move(out);

    return true;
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
    std::vector<double> hitWords(rays.size() * kProbeHitWords);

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

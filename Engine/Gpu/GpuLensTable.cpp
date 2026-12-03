#include "GpuLensTable.h"

#include "GpuBuffer.h"
#include "GpuBufferPool.h"
#include "GpuKernel.h"
#include "GpuRecord.h"
#include "GpuRuntime.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>

namespace gpu {

namespace {

    using Natron::LensTrace::LensGridJob;
    using Natron::LensTrace::LensGridPoint;

    // Must match lenstable.slang, opticsIntersect.slang and opticsTrace.slang.
    constexpr uint32_t kHeaderWords = 8;
    constexpr uint32_t kSurfaceWords = 12;
    constexpr uint32_t kTaskWords = 4;
    constexpr uint32_t kSolvedWords = 8;
    constexpr uint32_t kRayWords = 4;
    constexpr uint32_t kFlagWords = 3;

    // Tasks a submission: few enough that one batch's rays stay a few tens of MB and a cancel waits
    // for little, enough that a draft table takes a handful.
    constexpr std::size_t kBatchTasks = 256;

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
        case LensGridJob::SurfaceKind::Biconic:
            return 4;
        case LensGridJob::SurfaceKind::Toroidal:
            return 5;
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
        for (std::size_t i = 0; i < job.surfaces.size(); ++i) {
            const LensGridJob::Surface& s = job.surfaces[i];
            const std::size_t base = kHeaderWords + i * kSurfaceWords;
            words[base + 0] = kindWord(s.kind);
            words[base + 1] = s.stop ? 1. : 0.;
            words[base + 2] = s.vertexZ;
            // A plane's centre is at infinity; the kernels never read it.
            words[base + 3] = s.kind == LensGridJob::SurfaceKind::Sphere ? s.centreZ : 0.;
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

} // namespace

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
    const std::size_t perTask = (std::size_t)(grid - grid / 2) * grid;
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
            if (pt.status != 0 || !job.tasks[first + t].grid) {
                continue;
            }
            pt.stopX.resize(perTask);
            pt.stopY.resize(perTask);
            pt.hitX.resize(perTask);
            pt.hitY.resize(perTask);
            pt.blocked.resize(perTask);
            pt.valid.resize(perTask);
            for (std::size_t k = 0; k < perTask; ++k) {
                const double* r = &rays[(t * perTask + k) * kRayWords];
                const uint32_t* f = &flags[(t * perTask + k) * kFlagWords];
                pt.stopX[k] = r[0];
                pt.stopY[k] = r[1];
                pt.hitX[k] = r[2];
                pt.hitY[k] = r[3];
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

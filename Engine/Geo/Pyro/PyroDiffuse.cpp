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

#include "PyroDiffuse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

#ifdef NATRON_HAVE_GPU
#include <type_traits>

#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);

// @p x, @p y and @p z are in [-1, 8]; -1 when the tile holding the voxel is inactive.
std::int64_t
cellAt(const std::int32_t* nb,
       int x,
       int y,
       int z)
{
    const int tx = (x < 0) ? -1 : ((x >= kSparseTileDim) ? 1 : 0);
    const int ty = (y < 0) ? -1 : ((y >= kSparseTileDim) ? 1 : 0);
    const int tz = (z < 0) ? -1 : ((z >= kSparseTileDim) ? 1 : 0);
    const std::int32_t slot = nb[sparseTileNeighbourIndex(tx, ty, tz)];
    if (slot < 0) {
        return -1;
    }

    return static_cast<std::int64_t>(slot) * kSparseTileVoxels
        + sparseTileVoxelOffset(x & (kSparseTileDim - 1), y & (kSparseTileDim - 1), z & (kSparseTileDim - 1));
}

const std::int32_t*
neighbourRow(const SparseTileTopology& topology,
             std::int32_t slot)
{
    return topology.neighbours().data() + static_cast<std::size_t>(slot) * kSparseTileNeighbourCount;
}

// Per voxel, 1 where @p stencil is open; empty without a stencil.
std::vector<std::uint8_t>
stencilOpenSet(const float* stencil,
               std::size_t cells)
{
    std::vector<std::uint8_t> open;
    if (stencil) {
        open.resize(cells);
        for (std::size_t i = 0; i < cells; ++i) {
            open[i] = static_cast<std::uint8_t>(pyroStencilOpen(stencil[i]) ? 1 : 0);
        }
    }

    return open;
}

// The voxels solved for are those whose +x, +y and +z neighbours are in active tiles, as
// PyroMultigrid::build() requires of every non-vacuum cell, and that @p open, when not empty, holds.
void
buildDiffusion(const SparseTileField& field,
               double coupling,
               const std::vector<std::uint8_t>& open,
               PyroMultigrid& multigrid)
{
    const SparseTileTopology& topology = field.topology();
    const std::size_t cells = field.tileCount() * kVoxels;
    const std::uint8_t fluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
    std::vector<std::uint8_t> types(cells, static_cast<std::uint8_t>(PyroCellType::eVacuum));
    field.forEachTile([&](std::int32_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::size_t self = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if ((open.empty() || (open[self] != 0u)) && (cellAt(nb, x + 1, y, z) >= 0) && (cellAt(nb, x, y + 1, z) >= 0)
                        && (cellAt(nb, x, y, z + 1) >= 0)) {
                        types[self] = fluid;
                    }
                }
            }
        }
    });
    // A face weighs 1 only between two solved voxels, so nothing crosses the edge of the solved set.
    std::array<std::vector<float>, 3> weights;
    for (std::vector<float>& w : weights) {
        w.assign(cells, 0.f);
    }
    field.forEachTile([&](std::int32_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::size_t self = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if (types[self] != fluid) {
                        continue;
                    }
                    for (int a = 0; a < 3; ++a) {
                        int q[3] = { x, y, z };
                        --q[a];
                        const std::int64_t below = cellAt(nb, q[0], q[1], q[2]);
                        if ((below >= 0) && (types[static_cast<std::size_t>(below)] == fluid)) {
                            weights[static_cast<std::size_t>(a)][self] = 1.f;
                        }
                    }
                }
            }
        }
    });
    PyroMultigridSettings mg;
    mg.diagonalShift = 1.;
    mg.coupling = coupling;
    multigrid.build(topology, std::move(types), std::move(weights), mg);
}

double
diffusionCoupling(const SparseTileField& field,
                  double dt,
                  double rate)
{
    const double h = field.voxelSize();

    return dt * rate / (h * h);
}

PyroSolveSettings
diffusionSolve(const PyroDiffuseSettings& settings,
               const std::function<bool()>& aborted)
{
    PyroSolveSettings solve;
    solve.method = PyroSolveMethod::eMultigridPCG;
    solve.tolerance = settings.tolerance;
    solve.maxIterations = settings.maxIterations;
    solve.aborted = aborted;

    return solve;
}

bool
stopped(const std::function<bool()>& aborted)
{
    return aborted && aborted();
}

struct DiffuseTarget {
    int index = -1;
    int stride = 1;
    double coupling = 0.;
};

DiffuseTarget
diffuseTarget(const SparseTileField& field,
              const PyroDiffuseField& f,
              double dt)
{
    DiffuseTarget t;
    t.index = field.scalarFieldIndex(f.name);
    if (t.index < 0) {
        t.index = field.vectorFieldIndex(f.name);
        t.stride = 3;
    }
    t.coupling = diffusionCoupling(field, dt, f.rate);

    return t;
}

bool
diffuses(const PyroDiffuseField& f,
         double dt)
{
    return (f.rate > 0.) && (dt > 0.);
}

void
mergeStats(PyroSolveStats* into,
           const PyroSolveStats& s)
{
    if (!into) {
        return;
    }
    into->iterations = std::max(into->iterations, s.iterations);
    into->residual = std::max(into->residual, s.residual);
    into->converged = into->converged && s.converged;
    into->removedNetSource = into->removedNetSource || s.removedNetSource;
}

void
resetStats(PyroSolveStats* stats)
{
    if (stats) {
        *stats = PyroSolveStats();
        stats->converged = true;
    }
}

} // anonymous namespace

double
pyroDiffusionForBlur(double perSecond)
{
    return 0.5 * perSecond * perSecond;
}

void
pyroValidateDiffuse(const PyroDiffuseSettings& settings)
{
    for (const PyroDiffuseField& f : settings.fields) {
        if (f.name.empty() || (f.name == kSparseTileVelocityGridName)) {
            throw std::invalid_argument("pyro diffuse: a listed field needs a name other than the velocity's");
        }
        if (!(std::isfinite(f.rate) && (f.rate >= 0.))) {
            throw std::invalid_argument("pyro diffuse: the rate of " + f.name + " must be finite and non-negative");
        }
    }
    if (!(std::isfinite(settings.tolerance) && (settings.tolerance > 0.))) {
        throw std::invalid_argument("pyro diffuse: the tolerance must be finite and positive");
    }
    if (settings.maxIterations < 1) {
        throw std::invalid_argument("pyro diffuse: the solve needs at least one iteration");
    }
}

std::string
pyroDiffuseNote(const SparseTileField& field,
                const PyroDiffuseSettings& settings)
{
    std::string note;
    std::vector<std::string> named;
    for (const PyroDiffuseField& f : settings.fields) {
        if ((field.scalarFieldIndex(f.name) >= 0) || (field.vectorFieldIndex(f.name) >= 0)
            || (std::find(named.begin(), named.end(), f.name) != named.end())) {
            continue;
        }
        named.push_back(f.name);
        if (!note.empty()) {
            note += "; ";
        }
        note += "there is no " + f.name + " field to diffuse";
    }
    const std::string stencil = pyroStencilNote(field, settings.stencil);
    if (!note.empty() && !stencil.empty()) {
        note += '.';
    }
    pyroAppendNote(note, stencil);

    return note;
}

std::string
pyroApplyDiffuse(SparseTileField& field,
                 double dt,
                 const PyroDiffuseSettings& settings,
                 PyroMultigrid& multigrid,
                 PyroSolveStats* stats,
                 const std::function<bool()>& aborted)
{
    resetStats(stats);
    const std::string note = pyroDiffuseNote(field, settings);
    if (field.tileCount() == 0) {
        return note;
    }
    const std::uint8_t fluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
    const std::size_t cells = field.tileCount() * kVoxels;
    const PyroSolveSettings solveSettings = diffusionSolve(settings, aborted);
    std::vector<float> b;
    std::vector<float> x;
    const int stencil = pyroStencilIndex(field, settings.stencil);
    const std::vector<std::uint8_t> open = stencilOpenSet((stencil >= 0) ? field.scalarData(stencil) : nullptr, cells);
    for (const PyroDiffuseField& f : settings.fields) {
        const DiffuseTarget t = diffuseTarget(field, f, dt);
        if ((t.index < 0) || !diffuses(f, dt)) {
            continue;
        }
        if (stopped(aborted)) {
            return note;
        }
        buildDiffusion(field, t.coupling, open, multigrid);
        const std::vector<std::uint8_t>& types = multigrid.level(0).cellTypes;
        float* data = (t.stride == 1) ? field.scalarData(t.index) : field.vectorData(t.index);
        const std::size_t stride = static_cast<std::size_t>(t.stride);
        for (std::size_t c = 0; c < stride; ++c) {
            if (stopped(aborted)) {
                return note;
            }
            b.assign(cells, 0.f);
            float peak = 0.f;
            for (std::size_t i = 0; i < cells; ++i) {
                if (types[i] == fluid) {
                    b[i] = data[i * stride + c];
                    peak = std::max(peak, std::fabs(b[i]));
                }
            }
            if (!(peak > 0.f)) {
                continue;
            }
            PyroSolveSettings solve = solveSettings;
            solve.tolerance *= static_cast<double>(peak);
            mergeStats(stats, multigrid.solve(b, x, solve));
            // A stopped solve's x is only part way, and the frame is thrown away anyway.
            if (stopped(aborted)) {
                return note;
            }
            field.forEachTile([&](std::int32_t slot) {
                const std::size_t begin = static_cast<std::size_t>(slot) * kVoxels;
                for (std::size_t i = begin; i < begin + kVoxels; ++i) {
                    if (types[i] == fluid) {
                        data[i * stride + c] = x[i];
                    }
                }
            });
        }
    }

    return note;
} // pyroApplyDiffuse

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;

// pyro_diffuse.slang's PyroDiffuseParams; 4-byte members only, so no padding.
struct PyroDiffuseParams {
    std::uint32_t count = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t component = 0;
    std::uint32_t scatter = 0;
};

static_assert(std::is_trivially_copyable<PyroDiffuseParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroDiffuseParams) == 16, "must match pyro_diffuse.slang");

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t cells,
          std::uint32_t* groupsX)
{
    const std::uint64_t groups = std::max<std::uint64_t>((cells + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * kThreads, static_cast<std::uint32_t>(y), 1u };
}

gpu::GpuStatus
abortedStatus()
{
    gpu::GpuStatus s;
    s.result = VK_INCOMPLETE;
    s.aborted = true;
    s.message = "pyro diffuse: the solve was aborted";

    return s;
}

gpu::GpuStatus
recordPlanes(gpu::GpuRecordContext& ctx,
             gpu::GpuBuffer& vector,
             const std::array<gpu::GpuBufferHandle, 3>& planes,
             std::uint32_t tiles,
             bool scatter)
{
    for (std::uint32_t c = 0; c < 3; ++c) {
        PyroDiffuseParams p;
        p.count = tiles * static_cast<std::uint32_t>(kVoxels);
        p.component = c;
        p.scatter = scatter ? 1u : 0u;
        const std::array<std::uint32_t, 3> threads = groupGrid(p.count, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_diffuse, { &vector, &planes[c].buffer() }, p, threads); !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
}

} // anonymous namespace

void
PyroDiffuseCache::releaseGpu()
{
    std::lock_guard<std::mutex> lock(mutex);
    releaseGpuLocked();
}

bool
PyroDiffuseCache::releaseGpuIfIdle()
{
    std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    releaseGpuLocked();

    return true;
}

void
PyroDiffuseCache::releaseGpuLocked()
{
    solver.release();
    prepared = false;
    preparedRuntime = nullptr;
    preparedGeneration = 0;
    preparedOpen.clear();
}

gpu::GpuStatus
pyroApplyDiffuseGpu(PyroMicrosolverGpu& recorder,
                    const SparseTileField& field,
                    SparseTileFieldGpu& device,
                    double dt,
                    const PyroDiffuseSettings& settings,
                    PyroDiffuseCache& cache,
                    PyroSolveStats* stats,
                    const std::function<bool()>& aborted)
{
    std::lock_guard<std::mutex> lock(cache.mutex);
    resetStats(stats);
    if (device.tileCount() == 0) {
        return {};
    }
    bool flushed = false;
    gpu::GpuRuntime& runtime = recorder.runtime();
    const PyroSolveSettings solveSettings = diffusionSolve(settings, aborted);
    const std::uint64_t planeBytes = static_cast<std::uint64_t>(device.tileCount()) * kVoxels * sizeof(float);
    const int stencil = pyroStencilIndex(field, settings.stencil);
    std::vector<std::uint8_t> open;
    for (const PyroDiffuseField& f : settings.fields) {
        const DiffuseTarget t = diffuseTarget(field, f, dt);
        if ((t.index < 0) || !diffuses(f, dt)) {
            continue;
        }
        if (stopped(aborted)) {
            return abortedStatus();
        }
        if (!flushed) {
            if (gpu::GpuStatus s = recorder.flush(); !s) {
                return s;
            }
            flushed = true;
            // The stencil may be written by the steps before this one, so it is read where they left it.
            if ((stencil >= 0) && stopped(aborted)) {
                return abortedStatus();
            }
            if (stencil >= 0) {
                const std::size_t cells = static_cast<std::size_t>(device.tileCount()) * kVoxels;
                std::vector<float> values(cells);
                gpu::TimelineValue done;
                if (gpu::GpuStatus s = runtime.download(device.scalarData(stencil), 0, gpu::HostRange { values.data(), cells * sizeof(float) }, done); !s) {
                    return s;
                }
                if (gpu::GpuStatus s = runtime.wait(done); !s) {
                    return s;
                }
                open = stencilOpenSet(values.data(), cells);
            }
        }
        if (!cache.prepared || (cache.preparedTopology != field.topology().identity()) || (cache.preparedRuntime != &runtime)
            || (cache.preparedGeneration != runtime.generation()) || (cache.preparedOpen != open)) {
            cache.prepared = false;
            buildDiffusion(field, t.coupling, open, cache.multigrid);
            if (stopped(aborted)) {
                return abortedStatus();
            }
            if (gpu::GpuStatus s = cache.solver.prepare(runtime, cache.multigrid); !s) {
                return s;
            }
            cache.prepared = true;
            cache.preparedTopology = field.topology().identity();
            cache.preparedRuntime = &runtime;
            cache.preparedGeneration = runtime.generation();
            cache.preparedOpen = open;
        }
        PyroSolveStats solved;
        if (t.stride == 1) {
            const gpu::GpuBuffer& data = device.scalarData(t.index);
            if (gpu::GpuStatus s = cache.solver.solveDevice(runtime, data, data, t.coupling, solveSettings, true, solved); !s) {
                return s;
            }
            mergeStats(stats, solved);
            continue;
        }
        // The solver reads and writes one float per voxel, so each component goes through a plane of its own.
        std::array<gpu::GpuBufferHandle, 3> planes;
        for (gpu::GpuBufferHandle& plane : planes) {
            if (gpu::GpuStatus s = runtime.acquire(planeBytes, plane); !s) {
                return s;
            }
        }
        gpu::GpuBuffer& vector = device.vectorData(t.index);
        if (gpu::GpuStatus s = recordPlanes(recorder.context(), vector, planes, device.tileCount(), false); !s) {
            return s;
        }
        if (gpu::GpuStatus s = recorder.flush(); !s) {
            return s;
        }
        for (const gpu::GpuBufferHandle& plane : planes) {
            const gpu::GpuBuffer& data = plane.buffer();
            if (gpu::GpuStatus s = cache.solver.solveDevice(runtime, data, data, t.coupling, solveSettings, true, solved); !s) {
                return s;
            }
            mergeStats(stats, solved);
        }
        if (gpu::GpuStatus s = recordPlanes(recorder.context(), vector, planes, device.tileCount(), true); !s) {
            return s;
        }
        for (const gpu::GpuBufferHandle& plane : planes) {
            recorder.context().hold(std::make_shared<gpu::GpuBufferHandle>(plane));
        }
    }

    return {};
} // pyroApplyDiffuseGpu

#endif // NATRON_HAVE_GPU

PyroDiffuseStep::PyroDiffuseStep(PyroDiffuseSettings settings,
                                 std::shared_ptr<PyroDiffuseCache> cache)
    : _settings(std::move(settings))
    , _cache(std::move(cache))
{
    pyroValidateDiffuse(_settings);
    if (!_cache) {
        _cache = std::make_shared<PyroDiffuseCache>();
    }
}

std::string
PyroDiffuseStep::note(const SparseTileField& field) const
{
    return pyroDiffuseNote(field, _settings);
}

bool
PyroDiffuseStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroDiffuseStep::applyCpu(SparseTileField& field,
                          const PyroSubstep& sub) const
{
    std::lock_guard<std::mutex> lock(_cache->mutex);
    (void)pyroApplyDiffuse(field, sub.dt, _settings, _cache->multigrid, nullptr, sub.aborted);
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroDiffuseStep::recordGpu(PyroMicrosolverGpu& recorder,
                           const SparseTileField& field,
                           SparseTileFieldGpu& device,
                           const PyroSubstep& sub) const
{
    return pyroApplyDiffuseGpu(recorder, field, device, sub.dt, _settings, *_cache, nullptr, sub.aborted);
}
#endif

NATRON_NAMESPACE_EXIT

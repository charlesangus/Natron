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

#include "PyroPressureGpu.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
constexpr std::uint64_t kVoxels = static_cast<std::uint64_t>(kSparseTileVoxels);
constexpr std::uint64_t kReduceBlock = 512;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;
// pyro_pressure.slang's level table, in int32 words per tile.
constexpr std::uint64_t kTableWordsPerTile = 40 + kVoxels / 4;

// pyro_pressure.slang's control words, then the values only the host reads.
constexpr std::uint32_t kControlActive = 0;
constexpr std::uint32_t kControlIterations = 1;
constexpr std::uint32_t kControlRz = 2;
constexpr std::uint32_t kControlRemoved = 5;
constexpr std::uint32_t kControlTrueResidual = 6;
constexpr std::uint32_t kControlMaxDivergence = 7;
constexpr std::uint32_t kControlPeak = 8;
constexpr std::uint32_t kControlWords = 9;

// The modes of pyro_pressure.slang's entries.
constexpr std::uint32_t kScalarStart = 0;
constexpr std::uint32_t kScalarStore = 1;
constexpr std::uint32_t kScalarAlpha = 2;
constexpr std::uint32_t kScalarCheck = 3;
constexpr std::uint32_t kScalarBeta = 4;
constexpr std::uint32_t kResidual = 0;
constexpr std::uint32_t kApply = 1;
constexpr std::uint32_t kReduceDot = 0;
constexpr std::uint32_t kReduceMaxAbs = 1;
constexpr std::uint32_t kReduceDivergence = 2;
constexpr std::uint32_t kAxpyUpdate = 0;
constexpr std::uint32_t kAxpyDirection = 1;
constexpr std::uint32_t kAxpyAdd = 2;
constexpr std::uint32_t kAxpyMask = 3;
constexpr std::uint32_t kAxpyStore = 4;

// pyro_pressure.slang's PyroPressureParams; scalars only, so the mirror needs no padding.
struct PyroPressureParams {
    std::uint32_t tiles = 0;
    std::uint32_t tilesB = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t guard = 0;
    std::uint32_t mode = 0;
    std::uint32_t colour = 0;
    std::uint32_t axis = 0;
    std::uint32_t count = 0;
    std::uint32_t srcOffset = 0;
    std::uint32_t dstOffset = 0;
    std::uint32_t iterations = 0;
    std::uint32_t maxIterations = 0;
    std::uint32_t regionBase = 0;
    std::uint32_t entries = 0;
    std::uint32_t regions = 0;
    float coupling = 1.f;
    float diagonalShift = 0.f;
    float tolerance = 0.f;
    float hv = 1.f;
    float hv2 = 1.f;
};

static_assert(std::is_trivially_copyable<PyroPressureParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroPressureParams) == 80, "must match pyro_pressure.slang");

gpu::GpuStatus
failure(const std::string& message)
{
    return { VK_ERROR_INITIALIZATION_FAILED, message };
}

std::uint64_t
ceilDiv(std::uint64_t a,
        std::uint64_t b)
{
    return (a + b - 1) / b;
}

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t groups,
          std::uint32_t threadsPerGroup,
          std::uint32_t* groupsX)
{
    groups = std::max<std::uint64_t>(groups, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * threadsPerGroup, static_cast<std::uint32_t>(y), 1u };
}

float
asFloat(std::uint32_t word)
{
    float f;
    std::memcpy(&f, &word, sizeof(f));

    return f;
}

std::vector<std::int32_t>
levelTable(const PyroMultigridLevel& level)
{
    const std::size_t tiles = level.topology.tileCount();
    std::vector<std::int32_t> table(tiles * kTableWordsPerTile, 0);
    const std::vector<std::int32_t>& neighbours = level.topology.neighbours();
    std::copy(neighbours.begin(), neighbours.end(), table.begin());
    const std::vector<SparseTileCoord>& coords = level.topology.coords();
    for (std::size_t s = 0; s < tiles; ++s) {
        table[27 * tiles + 3 * s] = coords[s].x;
        table[27 * tiles + 3 * s + 1] = coords[s].y;
        table[27 * tiles + 3 * s + 2] = coords[s].z;
        table[30 * tiles + s] = s < level.parentSlots.size() ? level.parentSlots[s] : -1;
        for (std::size_t c = 0; c < 8; ++c) {
            const std::size_t at = 8 * s + c;
            table[31 * tiles + at] = at < level.childSlots.size() ? level.childSlots[at] : -1;
        }
        table[39 * tiles + s] = level.tileHasFluid[s] ? 1 : 0;
    }
    std::int32_t* types = table.data() + 40 * tiles;
    for (std::size_t i = 0; i < level.cellTypes.size(); ++i) {
        const std::uint32_t word = static_cast<std::uint32_t>(types[i >> 2]) | (static_cast<std::uint32_t>(level.cellTypes[i]) << (8 * (i & 3)));
        types[i >> 2] = static_cast<std::int32_t>(word);
    }

    return table;
}

// pyro_pressure.slang's region table: per cell the floating region or -1, the (tile, region) pairs
// with a cell in that tile, ordered by tile and then region as the CPU sums them, and the pairs of
// each region.
std::vector<std::int32_t>
regionTable(const PyroMultigrid& multigrid,
            std::uint32_t* entryCount)
{
    const std::vector<std::int32_t>& floating = multigrid.floatingRegions();
    const std::size_t regions = multigrid.floatingRegionCount();
    *entryCount = 0;
    if (regions == 0 || floating.empty()) {
        return {};
    }
    const std::size_t cells = floating.size();
    std::vector<std::int32_t> entryTiles;
    std::vector<std::int32_t> entryRegions;
    std::vector<std::int32_t> inTile;
    for (std::size_t slot = 0; slot * kVoxels < cells; ++slot) {
        inTile.clear();
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (floating[i] >= 0) {
                inTile.push_back(floating[i]);
            }
        }
        std::sort(inTile.begin(), inTile.end());
        inTile.erase(std::unique(inTile.begin(), inTile.end()), inTile.end());
        for (std::int32_t r : inTile) {
            entryTiles.push_back(static_cast<std::int32_t>(slot));
            entryRegions.push_back(r);
        }
    }
    const std::size_t entries = entryTiles.size();
    std::vector<std::int32_t> offsets(regions + 1, 0);
    for (std::int32_t r : entryRegions) {
        ++offsets[static_cast<std::size_t>(r) + 1];
    }
    for (std::size_t r = 0; r < regions; ++r) {
        offsets[r + 1] += offsets[r];
    }
    std::vector<std::int32_t> list(entries);
    std::vector<std::int32_t> next(offsets.begin(), offsets.end() - 1);
    for (std::size_t k = 0; k < entries; ++k) {
        list[static_cast<std::size_t>(next[static_cast<std::size_t>(entryRegions[k])]++)] = static_cast<std::int32_t>(k);
    }

    std::vector<std::int32_t> table(floating);
    table.insert(table.end(), entryTiles.begin(), entryTiles.end());
    table.insert(table.end(), entryRegions.begin(), entryRegions.end());
    table.insert(table.end(), offsets.begin(), offsets.end());
    table.insert(table.end(), list.begin(), list.end());
    *entryCount = static_cast<std::uint32_t>(entries);

    return table;
}

// The partial counts of each pass of a reduction of `count` values to one.
std::vector<std::uint64_t>
reductionPasses(std::uint64_t count)
{
    std::vector<std::uint64_t> passes;
    while (count > 1) {
        count = ceilDiv(count, kReduceBlock);
        passes.push_back(count);
    }

    return passes;
}

struct Upload {
    const void* data = nullptr;
    std::uint64_t bytes = 0;
    gpu::GpuBuffer* buffer = nullptr;
    std::uint64_t offset = 0;
};

gpu::GpuStatus
uploadAll(gpu::GpuRuntime& runtime,
          const std::vector<Upload>& uploads)
{
    gpu::GpuStatus status;
    std::vector<gpu::TimelineValue> pending;
    for (const Upload& u : uploads) {
        if (u.bytes == 0) {
            continue;
        }
        gpu::TimelineValue done;
        status = runtime.upload(gpu::HostRange { const_cast<void*>(u.data), u.bytes }, *u.buffer, u.offset, done);
        if (!status) {
            break;
        }
        pending.push_back(done);
    }
    for (const gpu::TimelineValue& done : pending) {
        const gpu::GpuStatus waited = runtime.wait(done);
        if (status && !waited) {
            status = waited;
        }
    }

    return status;
}

gpu::GpuStatus
downloadFloats(gpu::GpuRuntime& runtime,
               gpu::GpuBuffer& buffer,
               std::vector<float>& out,
               std::uint64_t count)
{
    out.resize(count);
    if (count == 0) {
        return {};
    }
    gpu::TimelineValue done;
    gpu::GpuStatus status = runtime.download(buffer, 0, gpu::HostRange { out.data(), count * sizeof(float) }, done);
    if (!status) {
        return status;
    }

    return runtime.wait(done);
}

} // anonymous namespace

// Records the passes of one command buffer. Every dispatch binds pyro_pressure.slang's full list,
// with an empty buffer where an entry reads nothing, and is followed by a barrier.
class PyroPressureSolverGpu::Recorder {
public:
    struct Bind {
        int levelA = 0;
        int levelB = -1;
        const gpu::GpuBuffer* u = nullptr;
        const gpu::GpuBuffer* v = nullptr;
        const gpu::GpuBuffer* a = nullptr;
        const gpu::GpuBuffer* b = nullptr;
    };

    Recorder(PyroPressureSolverGpu& solver,
             gpu::GpuRecordContext& ctx)
        : _s(solver)
        , _ctx(ctx)
    {
    }

    gpu::GpuRecordContext& context() { return _ctx; }

    PyroPressureParams params(int levelA,
                              int levelB = -1) const
    {
        PyroPressureParams p;
        const DeviceLevel& a = _s._levels[static_cast<std::size_t>(levelA)];
        p.tiles = a.tiles;
        p.tilesB = levelB >= 0 ? _s._levels[static_cast<std::size_t>(levelB)].tiles : a.tiles;
        p.coupling = a.coupling;
        p.diagonalShift = a.diagonalShift;
        p.regionBase = _s._regionBase;
        p.entries = _s._entries;
        p.regions = _s._regions;

        return p;
    }

    gpu::GpuStatus dispatch(gpu::GpuKernelId kernel,
                            const Bind& bind,
                            PyroPressureParams p,
                            std::uint64_t groups,
                            std::uint32_t threadsPerGroup = kThreads)
    {
        const DeviceLevel& a = _s._levels[static_cast<std::size_t>(bind.levelA)];
        const DeviceLevel& b = _s._levels[static_cast<std::size_t>(bind.levelB >= 0 ? bind.levelB : bind.levelA)];
        const gpu::GpuBuffer* empty = &_s._empty.buffer();
        const auto or_ = [empty](const gpu::GpuBuffer* buffer) { return buffer ? buffer : empty; };
        const std::array<const gpu::GpuBuffer*, 10> buffers = { &a.table.buffer(), &a.weights.buffer(), &b.table.buffer(), or_(bind.u), or_(bind.v),
                                                                or_(bind.a), or_(bind.b), &_s._work.buffer(), &_s._controlBuffer.buffer(), &_s._regionTable.buffer() };
        const std::array<std::uint32_t, 3> threads = groupGrid(groups, threadsPerGroup, &p.groupsX);
        gpu::GpuStatus s = _ctx.dispatch(kernel, std::span<const gpu::GpuBuffer* const>(buffers.data(), buffers.size()),
                                         std::as_bytes(std::span(&p, 1)), threads);
        if (s) {
            _ctx.computeBarrier();
            s = _ctx.chargeWork(groups * threadsPerGroup);
        }

        return s;
    }

    std::uint64_t cells(int level) const { return static_cast<std::uint64_t>(_s._levels[static_cast<std::size_t>(level)].tiles) * kVoxels; }

    gpu::GpuStatus zero(const gpu::GpuBuffer& buffer,
                        int level)
    {
        return _ctx.fillBuffer(buffer, std::max<std::uint64_t>(cells(level) * sizeof(float), 4), 0u);
    }

    gpu::GpuStatus smooth(int level,
                          std::uint32_t colour,
                          const gpu::GpuBuffer& b,
                          const gpu::GpuBuffer& x,
                          bool guard)
    {
        PyroPressureParams p = params(level);
        p.colour = colour;
        p.guard = guard;

        return dispatch(gpu::GpuKernelId::pyro_pressure_smooth, { level, -1, &x, nullptr, &b, nullptr }, p, ceilDiv(cells(level) / 2, kThreads));
    }

    gpu::GpuStatus residual(int level,
                            std::uint32_t mode,
                            const gpu::GpuBuffer& out,
                            const gpu::GpuBuffer& x,
                            const gpu::GpuBuffer* b,
                            bool guard)
    {
        PyroPressureParams p = params(level);
        p.mode = mode;
        p.guard = guard;

        return dispatch(gpu::GpuKernelId::pyro_pressure_residual, { level, -1, &out, nullptr, &x, b }, p, ceilDiv(cells(level), kThreads));
    }

    gpu::GpuStatus axpy(std::uint32_t mode,
                        const gpu::GpuBuffer& u,
                        const gpu::GpuBuffer* v,
                        const gpu::GpuBuffer* a,
                        const gpu::GpuBuffer* b,
                        bool guard)
    {
        PyroPressureParams p = params(0);
        p.mode = mode;
        p.guard = guard;
        p.count = static_cast<std::uint32_t>(cells(0));

        return dispatch(gpu::GpuKernelId::pyro_pressure_axpy, { 0, -1, &u, v, a, b }, p, ceilDiv(cells(0), kThreads));
    }

    gpu::GpuStatus scalar(std::uint32_t mode,
                          std::uint32_t src,
                          std::uint32_t dst,
                          std::uint32_t iterations,
                          std::uint32_t maxIterations,
                          float tolerance)
    {
        PyroPressureParams p = params(0);
        p.mode = mode;
        p.srcOffset = src;
        p.dstOffset = dst;
        p.iterations = iterations;
        p.maxIterations = maxIterations;
        p.tolerance = tolerance;

        return dispatch(gpu::GpuKernelId::pyro_pressure_scalar, {}, p, 1, 1);
    }

    // Reduces over level 0's tiles; `at` receives the pyroWork offset of the result.
    gpu::GpuStatus reduce(std::uint32_t mode,
                          const Bind& bind,
                          bool guard,
                          std::uint32_t& at,
                          float hv = 1.f,
                          float hv2 = 1.f)
    {
        PyroPressureParams p = params(0);
        p.mode = mode;
        p.guard = guard;
        p.dstOffset = 0;
        p.hv = hv;
        p.hv2 = hv2;
        gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_pressure_tile_reduce, bind, p, p.tiles);
        std::uint64_t src = 0;
        std::uint64_t count = p.tiles;
        for (std::uint64_t next : reductionPasses(count)) {
            if (!s) {
                return s;
            }
            PyroPressureParams r = params(0);
            r.mode = mode == kReduceDot ? 0u : 1u;
            r.guard = guard;
            r.srcOffset = static_cast<std::uint32_t>(src);
            r.count = static_cast<std::uint32_t>(count);
            r.dstOffset = static_cast<std::uint32_t>(src + count);
            s = dispatch(gpu::GpuKernelId::pyro_pressure_reduce, {}, r, next);
            src += count;
            count = next;
        }
        at = static_cast<std::uint32_t>(src);

        return s;
    }

    gpu::GpuStatus removeMeans(const gpu::GpuBuffer& v,
                               bool flagRemoved,
                               bool guard)
    {
        if (_s._regions == 0) {
            return {};
        }
        PyroPressureParams p = params(0);
        p.guard = guard;
        p.mode = flagRemoved;
        gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_pressure_region_partials, { 0, -1, nullptr, nullptr, &v, nullptr }, p, ceilDiv(_s._entries, kThreads));
        if (s) {
            s = dispatch(gpu::GpuKernelId::pyro_pressure_region_means, {}, p, ceilDiv(_s._regions, kThreads));
        }
        if (s) {
            s = dispatch(gpu::GpuKernelId::pyro_pressure_region_subtract, { 0, -1, &v, nullptr, nullptr, nullptr }, p, ceilDiv(cells(0), kThreads));
        }

        return s;
    }

    // PyroMultigrid::vCycle() from r into z, then the mean removal precondition() adds.
    gpu::GpuStatus precondition(bool guard)
    {
        const int levels = static_cast<int>(_s._levels.size());
        const auto bOf = [&](int l) -> const gpu::GpuBuffer& { return l == 0 ? _s._r.buffer() : _s._levels[static_cast<std::size_t>(l)].b.buffer(); };
        const auto xOf = [&](int l) -> const gpu::GpuBuffer& { return l == 0 ? _s._z.buffer() : _s._levels[static_cast<std::size_t>(l)].x.buffer(); };
        const int nu = std::max(1, _s._settings.smoothingSweeps);
        const int coarsest = std::max(1, _s._settings.coarsestSweeps);
        const auto sweeps = [&](int l, int count, std::uint32_t first) -> gpu::GpuStatus {
            for (int i = 0; i < count; ++i) {
                if (gpu::GpuStatus s = smooth(l, first, bOf(l), xOf(l), guard); !s) {
                    return s;
                }
                if (gpu::GpuStatus s = smooth(l, 1 - first, bOf(l), xOf(l), guard); !s) {
                    return s;
                }
            }

            return {};
        };

        gpu::GpuStatus s = zero(xOf(0), 0);
        for (int l = 0; s && l + 1 < levels; ++l) {
            if (l > 0) {
                s = zero(xOf(l), l);
            }
            if (s) {
                s = sweeps(l, nu, 0);
            }
            const gpu::GpuBuffer& res = _s._levels[static_cast<std::size_t>(l)].residual.buffer();
            if (s) {
                s = residual(l, kResidual, res, xOf(l), &bOf(l), guard);
            }
            if (s) {
                PyroPressureParams p = params(l + 1, l);
                p.guard = guard;
                s = dispatch(gpu::GpuKernelId::pyro_pressure_restrict, { l + 1, l, &bOf(l + 1), nullptr, &res, nullptr }, p, ceilDiv(cells(l + 1), kThreads));
            }
        }
        const int last = levels - 1;
        if (s && last > 0) {
            s = zero(xOf(last), last);
        }
        if (s) {
            s = sweeps(last, coarsest, 0);
        }
        if (s) {
            s = sweeps(last, coarsest, 1);
        }
        for (int l = last; s && l-- > 0;) {
            PyroPressureParams p = params(l, l + 1);
            p.guard = guard;
            s = dispatch(gpu::GpuKernelId::pyro_pressure_prolong, { l, l + 1, &xOf(l), nullptr, &xOf(l + 1), nullptr }, p, ceilDiv(cells(l), kThreads));
            if (s) {
                s = sweeps(l, nu, 1);
            }
        }
        if (s) {
            s = removeMeans(_s._z.buffer(), false, guard);
        }

        return s;
    }

    // b - A x of the level-0 solution into the true-residual buffer, and its max over the fluid
    // cells into the control word the host reads.
    gpu::GpuStatus trueResidual()
    {
        const gpu::GpuBuffer& r = _s._trueResidual.buffer();
        gpu::GpuStatus s = residual(0, kResidual, r, _s._levels[0].x.buffer(), &_s._levels[0].b.buffer(), false);
        std::uint32_t at = 0;
        if (s) {
            s = reduce(kReduceMaxAbs, { 0, -1, nullptr, nullptr, &r, nullptr }, false, at);
        }
        if (s) {
            s = scalar(kScalarStore, at, kControlTrueResidual, 0, 0, 0.f);
        }

        return s;
    }

    // One iteration of the inner CG loop of PyroMultigrid::solve(), each break a cleared active word.
    gpu::GpuStatus iteration(std::uint32_t maxIterations,
                             float tolerance)
    {
        const gpu::GpuBuffer& x = _s._levels[0].x.buffer();
        const gpu::GpuBuffer& r = _s._r.buffer();
        const gpu::GpuBuffer& z = _s._z.buffer();
        const gpu::GpuBuffer& p = _s._p.buffer();
        const gpu::GpuBuffer& ap = _s._ap.buffer();
        std::uint32_t at = 0;
        gpu::GpuStatus s = residual(0, kApply, ap, p, nullptr, true);
        if (s) {
            s = reduce(kReduceDot, { 0, -1, nullptr, nullptr, &p, &ap }, true, at);
        }
        if (s) {
            s = scalar(kScalarAlpha, at, 0, 0, maxIterations, tolerance);
        }
        if (s) {
            s = axpy(kAxpyUpdate, x, &r, &p, &ap, true);
        }
        if (s) {
            s = reduce(kReduceMaxAbs, { 0, -1, nullptr, nullptr, &r, nullptr }, true, at);
        }
        if (s) {
            s = scalar(kScalarCheck, at, 0, 0, maxIterations, tolerance);
        }
        if (s) {
            s = precondition(true);
        }
        if (s) {
            s = reduce(kReduceDot, { 0, -1, nullptr, nullptr, &r, &z }, true, at);
        }
        if (s) {
            s = scalar(kScalarBeta, at, 0, 0, maxIterations, tolerance);
        }
        if (s) {
            s = axpy(kAxpyDirection, p, nullptr, &z, nullptr, true);
        }

        return s;
    }

private:
    PyroPressureSolverGpu& _s;
    gpu::GpuRecordContext& _ctx;
};

void
PyroPressureSolverGpu::release()
{
    _levels.clear();
    _prepared = false;
    _entries = 0;
    _regions = 0;
    _workFloats = 0;
    _regionBase = 0;
    _r = gpu::GpuBufferHandle();
    _z = gpu::GpuBufferHandle();
    _p = gpu::GpuBufferHandle();
    _ap = gpu::GpuBufferHandle();
    _trueResidual = gpu::GpuBufferHandle();
    _work = gpu::GpuBufferHandle();
    _controlBuffer = gpu::GpuBufferHandle();
    _regionTable = gpu::GpuBufferHandle();
    _empty = gpu::GpuBufferHandle();
    _pressure = gpu::GpuBufferHandle();
    _pressureCells = 0;
    _projectUploaded = false;
    _projectRevision = 0;
    _system = gpu::GpuBufferHandle();
    _packed = gpu::GpuBufferHandle();
    _original = gpu::GpuBufferHandle();
}

gpu::GpuStatus
PyroPressureSolverGpu::upload(gpu::GpuRuntime& runtime,
                              const PyroMultigrid& multigrid)
{
    release();
    _settings = multigrid.settings();
    const int levels = multigrid.levelCount();
    const std::uint64_t bindable = runtime.device().info().maxStorageBufferRange;
    const std::uint64_t tiles0 = multigrid.level(0).topology.tileCount();
    const std::uint64_t cells0 = tiles0 * kVoxels;
    if (tiles0 * kTableWordsPerTile >= (std::uint64_t(1) << 31) || cells0 * 4 * sizeof(float) > bindable) {
        return { VK_ERROR_OUT_OF_DEVICE_MEMORY, "pyro pressure: the level-0 tables exceed the largest buffer a kernel may bind" };
    }

    std::vector<std::vector<std::int32_t>> tables(static_cast<std::size_t>(levels));
    std::vector<std::vector<float>> weights(static_cast<std::size_t>(levels));
    std::vector<Upload> uploads;
    const auto acquire = [&](std::uint64_t bytes, gpu::GpuBufferHandle& handle) { return runtime.acquire(std::max(bytes, kMinBufferBytes), handle); };
    gpu::GpuStatus s;
    _levels.resize(static_cast<std::size_t>(levels));
    for (int l = 0; s && l < levels; ++l) {
        const std::size_t li = static_cast<std::size_t>(l);
        const PyroMultigridLevel& level = multigrid.level(l);
        DeviceLevel& d = _levels[li];
        d.tiles = static_cast<std::uint32_t>(level.topology.tileCount());
        d.coupling = level.coupling;
        d.diagonalShift = level.diagonalShift;
        const std::uint64_t cells = level.cellCount();
        tables[li] = levelTable(level);
        std::vector<float>& w = weights[li];
        w.reserve(3 * cells);
        for (const std::vector<float>& plane : level.faceWeights) {
            w.insert(w.end(), plane.begin(), plane.end());
        }
        s = acquire(tables[li].size() * sizeof(std::int32_t), d.table);
        if (s) {
            s = acquire(w.size() * sizeof(float), d.weights);
        }
        if (s) {
            s = acquire(cells * sizeof(float), d.x);
        }
        if (s) {
            s = acquire(cells * sizeof(float), d.b);
        }
        if (s && l + 1 < levels) {
            s = acquire(cells * sizeof(float), d.residual);
        }
        if (s) {
            uploads.push_back({ tables[li].data(), tables[li].size() * sizeof(std::int32_t), &d.table.buffer(), 0 });
            uploads.push_back({ w.data(), w.size() * sizeof(float), &d.weights.buffer(), 0 });
        }
    }

    const std::vector<std::int32_t> regions = regionTable(multigrid, &_entries);
    _regions = _entries > 0 ? static_cast<std::uint32_t>(multigrid.floatingRegionCount()) : 0u;
    std::uint64_t reduction = tiles0;
    for (std::uint64_t pass : reductionPasses(tiles0)) {
        reduction += pass;
    }
    _regionBase = static_cast<std::uint32_t>(reduction);
    _workFloats = reduction + 3 * static_cast<std::uint64_t>(_entries) + _regions;
    for (gpu::GpuBufferHandle* h : { &_r, &_z, &_p, &_ap, &_trueResidual }) {
        if (s) {
            s = acquire(cells0 * sizeof(float), *h);
        }
    }
    if (s) {
        s = acquire(_workFloats * sizeof(float), _work);
    }
    if (s) {
        s = acquire(kControlWords * sizeof(std::uint32_t), _controlBuffer);
    }
    if (s) {
        s = acquire(regions.size() * sizeof(std::int32_t), _regionTable);
    }
    if (s) {
        s = acquire(kMinBufferBytes, _empty);
    }
    if (s) {
        uploads.push_back({ regions.data(), regions.size() * sizeof(std::int32_t), &_regionTable.buffer(), 0 });
        s = uploadAll(runtime, uploads);
    }
    if (!s) {
        release();
    }

    return s;
}

gpu::GpuStatus
PyroPressureSolverGpu::readControl(gpu::GpuRuntime& runtime)
{
    _control.assign(kControlWords, 0u);
    gpu::TimelineValue done;
    gpu::GpuStatus s = runtime.download(_controlBuffer.buffer(), 0, gpu::HostRange { _control.data(), kControlWords * sizeof(std::uint32_t) }, done);
    if (!s) {
        return s;
    }

    return runtime.wait(done);
}

// PyroMultigrid::solve() on the right-hand side in _levels[0].b. The outer passes and their exits
// run on the host from the words read back between command buffers; the inner CG loop runs on the
// device in runs of kIterationsPerRead. `prelude` records into the first command buffer, before
// the solve, and `epilogue` into the last, after it.
gpu::GpuStatus
PyroPressureSolverGpu::run(gpu::GpuRuntime& runtime,
                           const PyroSolveSettings& settings,
                           bool relativeTolerance,
                           PyroSolveStats& stats,
                           const std::function<gpu::GpuStatus(Recorder&)>& prelude,
                           const std::function<gpu::GpuStatus(Recorder&)>& epilogue)
{
    stats = PyroSolveStats();
    double tolerance = std::max(0., settings.tolerance);
    float toleranceF = static_cast<float>(tolerance);
    const int maxIterations = std::max(1, settings.maxIterations);
    const std::uint32_t maxIterationsU = static_cast<std::uint32_t>(maxIterations);
    const std::uint64_t cellBytes = static_cast<std::uint64_t>(_levels[0].tiles) * kVoxels * sizeof(float);
    const gpu::GpuBuffer& x = _levels[0].x.buffer();
    const gpu::GpuBuffer& b = _levels[0].b.buffer();

    const auto submit = [&](const std::function<gpu::GpuStatus(Recorder&)>& record, bool read) -> gpu::GpuStatus {
        // A short wait may never reach submitAndWait()'s own polling, so each batch asks first.
        if (settings.aborted && settings.aborted()) {
            gpu::GpuStatus stopped;
            stopped.result = VK_INCOMPLETE;
            stopped.aborted = true;
            stopped.message = "pyro pressure: the solve was aborted";

            return stopped;
        }
        std::unique_ptr<gpu::GpuRecordContext> ctx;
        gpu::GpuStatus s = runtime.newRecordContext(ctx);
        if (!s) {
            return s;
        }
        Recorder recorder(*this, *ctx);
        s = record(recorder);
        if (s) {
            s = ctx->submitAndWait(30'000'000'000ull, settings.aborted);
        }
        if (s && read) {
            s = readControl(runtime);
        }

        return s;
    };
    // kIterationsPerRead iterations after `start`, split over fenced waits; the host reads the
    // control words once, after the last.
    const auto iterate = [&](const std::function<gpu::GpuStatus(Recorder&)>& start) -> gpu::GpuStatus {
        gpu::GpuStatus r;
        for (int first = 0; r && first < kIterationsPerRead; first += kIterationsPerWait) {
            const int end = std::min(first + kIterationsPerWait, kIterationsPerRead);
            const bool last = end == kIterationsPerRead;
            r = submit([&](Recorder& rec) -> gpu::GpuStatus {
                gpu::GpuStatus q = (first == 0 && start) ? start(rec) : gpu::GpuStatus();
                for (int i = first; q && i < end; ++i) {
                    q = rec.iteration(maxIterationsU, toleranceF);
                }
                if (q && last) {
                    q = rec.trueResidual();
                }

                return q;
            },
                       last);
        }

        return r;
    };
    const auto copyIfAny = [&](Recorder& rec, const gpu::GpuBuffer& src, const gpu::GpuBuffer& dst) -> gpu::GpuStatus {
        return cellBytes > 0 ? rec.context().copyBuffer(src, 0, dst, 0, cellBytes) : gpu::GpuStatus();
    };
    const auto residualNow = [&]() { return static_cast<double>(asFloat(_control[kControlTrueResidual])); };

    gpu::GpuStatus s = submit([&](Recorder& rec) -> gpu::GpuStatus {
        gpu::GpuStatus r = rec.context().fillBuffer(_controlBuffer.buffer(), kControlWords * sizeof(std::uint32_t), 0u);
        if (r && prelude) {
            r = prelude(rec);
        }
        if (r) {
            r = rec.axpy(kAxpyMask, b, nullptr, nullptr, nullptr, false);
        }
        if (r) {
            r = rec.removeMeans(b, true, false);
        }
        std::uint32_t at = 0;
        if (r && relativeTolerance) {
            r = rec.reduce(kReduceMaxAbs, { 0, -1, nullptr, nullptr, &b, nullptr }, false, at);
        }
        if (r && relativeTolerance) {
            r = rec.scalar(kScalarStore, at, kControlPeak, 0, 0, 0.f);
        }
        if (r) {
            r = rec.zero(x, 0);
        }
        if (r) {
            r = rec.trueResidual();
        }

        return r;
    },
                              true);
    if (!s) {
        return s;
    }
    stats.removedNetSource = _control[kControlRemoved] != 0u;
    if (relativeTolerance) {
        tolerance *= static_cast<double>(asFloat(_control[kControlPeak]));
        toleranceF = static_cast<float>(tolerance);
    }

    while (true) {
        stats.residual = residualNow();
        if (stats.residual <= tolerance) {
            stats.converged = true;
            break;
        }
        if (stats.iterations >= maxIterations) {
            break;
        }
        if (settings.method == PyroSolveMethod::eSingleVCycle) {
            if (stats.iterations >= 1) {
                break;
            }
            s = submit([&](Recorder& rec) -> gpu::GpuStatus {
                gpu::GpuStatus r = copyIfAny(rec, _trueResidual.buffer(), _r.buffer());
                if (r) {
                    r = rec.precondition(false);
                }
                if (r) {
                    r = rec.axpy(kAxpyAdd, x, nullptr, &_z.buffer(), nullptr, false);
                }
                if (r) {
                    r = rec.trueResidual();
                }

                return r;
            },
                       true);
            if (!s) {
                return s;
            }
            stats.iterations = 1;
            continue;
        }

        const int before = stats.iterations;
        // The true residual the host just read is the restart's r, as on the CPU.
        s = iterate([&](Recorder& rec) -> gpu::GpuStatus {
            gpu::GpuStatus r = rec.scalar(kScalarStart, 0, 0, static_cast<std::uint32_t>(stats.iterations), maxIterationsU, toleranceF);
            if (r) {
                r = copyIfAny(rec, _trueResidual.buffer(), _r.buffer());
            }
            if (r) {
                r = rec.precondition(true);
            }
            if (r) {
                r = copyIfAny(rec, _z.buffer(), _p.buffer());
            }
            std::uint32_t at = 0;
            if (r) {
                r = rec.reduce(kReduceDot, { 0, -1, nullptr, nullptr, &_r.buffer(), &_z.buffer() }, true, at);
            }
            if (r) {
                r = rec.scalar(kScalarStore, at, kControlRz, 0, 0, 0.f);
            }

            return r;
        });
        while (s && _control[kControlActive] != 0u && static_cast<int>(_control[kControlIterations]) < maxIterations) {
            s = iterate(nullptr);
        }
        if (!s) {
            return s;
        }
        stats.iterations = static_cast<int>(_control[kControlIterations]);
        if (stats.iterations == before) {
            break;
        }
    }

    if (_regions == 0 && !epilogue) {
        return {};
    }
    s = submit([&](Recorder& rec) -> gpu::GpuStatus {
        gpu::GpuStatus r = rec.removeMeans(x, false, false);
        if (r && _regions > 0) {
            r = rec.trueResidual();
        }
        if (r && epilogue) {
            r = epilogue(rec);
        }

        return r;
    },
               true);
    if (s && _regions > 0) {
        stats.residual = residualNow();
        stats.converged = stats.residual <= tolerance;
    }

    return s;
}

gpu::GpuStatus
PyroPressureSolverGpu::solve(gpu::GpuRuntime& runtime,
                             const PyroMultigrid& multigrid,
                             std::vector<float>& b,
                             std::vector<float>& x,
                             const PyroSolveSettings& settings,
                             PyroSolveStats& stats)
{
    stats = PyroSolveStats();
    if (multigrid.levelCount() == 0) {
        x.clear();
        stats.converged = true;

        return {};
    }
    const std::uint64_t cells = multigrid.level(0).cellCount();
    if (b.size() != cells) {
        throw std::invalid_argument("PyroPressureSolverGpu: the right-hand side must hold 512 entries per level-0 tile");
    }
    if (cells == 0) {
        x.clear();
        stats.converged = true;

        return {};
    }
    gpu::GpuStatus s = upload(runtime, multigrid);
    if (s) {
        s = uploadAll(runtime, { { b.data(), cells * sizeof(float), &_levels[0].b.buffer(), 0 } });
    }
    if (s) {
        s = run(runtime, settings, false, stats, nullptr, nullptr);
    }
    if (s) {
        s = downloadFloats(runtime, _levels[0].x.buffer(), x, cells);
    }
    if (s) {
        s = downloadFloats(runtime, _levels[0].b.buffer(), b, cells);
    }

    return s;
}

gpu::GpuStatus
PyroPressureSolverGpu::prepare(gpu::GpuRuntime& runtime,
                               const PyroMultigrid& multigrid)
{
    if (multigrid.levelCount() == 0) {
        release();

        return failure("pyro pressure: the hierarchy has no levels");
    }
    gpu::GpuStatus s = upload(runtime, multigrid);
    _prepared = bool(s);

    return s;
}

gpu::GpuStatus
PyroPressureSolverGpu::solveDevice(gpu::GpuRuntime& runtime,
                                   const gpu::GpuBuffer& b,
                                   const gpu::GpuBuffer& x,
                                   double coupling,
                                   const PyroSolveSettings& settings,
                                   bool relativeTolerance,
                                   PyroSolveStats& stats)
{
    stats = PyroSolveStats();
    if (!_prepared) {
        return failure("pyro pressure: no hierarchy was prepared");
    }
    if (!(coupling > 0.) || !std::isfinite(coupling)) {
        return failure("pyro pressure: the coupling must be finite and positive");
    }
    const std::uint64_t cellBytes = static_cast<std::uint64_t>(_levels[0].tiles) * kVoxels * sizeof(float);
    if (cellBytes == 0) {
        stats.converged = true;

        return {};
    }
    if ((b.size() < cellBytes) || (x.size() < cellBytes)) {
        return failure("pyro pressure: the right-hand side and the solution must hold 512 floats per level-0 tile");
    }
    // In float, as PyroMultigrid::build() derives them.
    float levelCoupling = static_cast<float>(coupling);
    for (DeviceLevel& level : _levels) {
        level.coupling = levelCoupling;
        levelCoupling *= 0.25f;
    }
    const auto load = [&](Recorder& rec) { return rec.context().copyBuffer(b, 0, _levels[0].b.buffer(), 0, cellBytes); };
    const auto store = [&](Recorder& rec) { return rec.axpy(kAxpyStore, x, nullptr, &_levels[0].x.buffer(), nullptr, false); };

    return run(runtime, settings, relativeTolerance, stats, load, store);
}

gpu::GpuStatus
PyroPressureSolverGpu::project(gpu::GpuRuntime& runtime,
                               const SparseTileField& field,
                               SparseTileFieldGpu& device,
                               const PyroPressureSettings& settings,
                               PyroPressureStats& stats)
{
    stats = PyroPressureStats();
    if (!device.isUploaded() || device.velocityTileCount() != field.velocityTileCount()) {
        return failure("pyro pressure: the device field does not hold the field's velocity tiles");
    }
    PyroPressureSystem system = pyroPressureSystem(field, settings);
    const SparseTileTopology& topology = field.velocityTopology();
    _multigrid.build(topology, std::move(system.cellTypes), std::move(system.faceWeights), pyroPressureMultigridSettings(settings));
    const PyroMultigridLevel& level = _multigrid.level(0);
    const std::uint64_t cells = level.cellCount();
    const double hv = field.velocityVoxelSize();
    const double hv2 = hv * hv;

    const std::uint64_t planeBytes = cells * sizeof(float);
    gpu::GpuStatus s;
    if (_projectUploaded && _projectRevision == _multigrid.revision()) {
        // solveDevice() may have replaced the couplings, and the sweep counts may differ.
        _settings = _multigrid.settings();
        for (std::size_t l = 0; l < _levels.size(); ++l) {
            _levels[l].coupling = _multigrid.level(static_cast<int>(l)).coupling;
            _levels[l].diagonalShift = _multigrid.level(static_cast<int>(l)).diagonalShift;
        }
    } else {
        s = upload(runtime, _multigrid);
        if (s && cells > 0) {
            s = runtime.acquire(4 * planeBytes, _system);
            if (s) {
                s = runtime.acquire(3 * planeBytes, _packed);
            }
            if (s) {
                s = runtime.acquire(planeBytes, _original);
            }
            if (s) {
                s = runtime.acquire(planeBytes, _pressure);
            }
        }
        if (!s) {
            release();

            return s;
        }
        _projectUploaded = true;
        _projectRevision = _multigrid.revision();
        _pressureCells = cells;
    }
    stats.fluidCells = level.fluidCells;
    if (cells == 0) {
        stats.converged = true;

        return {};
    }

    s = uploadAll(runtime, { { system.fixedFlux[0].data(), planeBytes, &_system.buffer(), 0 }, { system.fixedFlux[1].data(), planeBytes, &_system.buffer(), planeBytes }, { system.fixedFlux[2].data(), planeBytes, &_system.buffer(), 2 * planeBytes }, { system.goals.data(), planeBytes, &_system.buffer(), 3 * planeBytes } });
    if (!s) {
        release();

        return s;
    }
    gpu::GpuBuffer& systemBuffer = _system.buffer();
    gpu::GpuBuffer& packed = _packed.buffer();
    gpu::GpuBuffer& original = _original.buffer();

    const auto pack = [&](Recorder& rec) -> gpu::GpuStatus {
        gpu::GpuStatus r;
        for (int a = 0; r && a < 3; ++a) {
            r = rec.context().copyBuffer(device.velocityData(a), 0, packed, static_cast<std::uint64_t>(a) * planeBytes, planeBytes);
        }

        return r;
    };
    const auto prelude = [&](Recorder& rec) -> gpu::GpuStatus {
        gpu::GpuStatus r = pack(rec);
        if (r) {
            PyroPressureParams p = rec.params(0);
            p.hv = static_cast<float>(hv);
            p.hv2 = static_cast<float>(hv2);
            r = rec.dispatch(gpu::GpuKernelId::pyro_pressure_rhs, { 0, -1, &original, &_levels[0].b.buffer(), &packed, &systemBuffer }, p,
                             ceilDiv(cells, kThreads));
        }

        return r;
    };
    const auto epilogue = [&](Recorder& rec) -> gpu::GpuStatus {
        const gpu::GpuBuffer& phi = _levels[0].x.buffer();
        gpu::GpuStatus r;
        for (std::uint32_t a = 0; r && a < 3; ++a) {
            PyroPressureParams p = rec.params(0);
            p.axis = a;
            p.hv = static_cast<float>(hv);
            r = rec.dispatch(gpu::GpuKernelId::pyro_pressure_velocity, { 0, -1, &device.velocityData(static_cast<int>(a)), nullptr, &phi, &systemBuffer }, p,
                             ceilDiv(cells, kThreads));
        }
        if (r) {
            r = pack(rec);
        }
        std::uint32_t at = 0;
        if (r) {
            r = rec.reduce(kReduceDivergence, { 0, -1, &original, &_levels[0].b.buffer(), &packed, &systemBuffer }, false, at,
                           static_cast<float>(hv), static_cast<float>(hv2));
        }
        if (r) {
            r = rec.scalar(kScalarStore, at, kControlMaxDivergence, 0, 0, 0.f);
        }
        if (r) {
            PyroPressureParams p = rec.params(0);
            p.count = static_cast<std::uint32_t>(cells);
            p.tolerance = static_cast<float>(settings.timeStep > 0. ? 1. / settings.timeStep : 1.);
            r = rec.dispatch(gpu::GpuKernelId::pyro_pressure_scale, { 0, -1, &_pressure.buffer(), nullptr, &phi, nullptr }, p, ceilDiv(cells, kThreads));
        }

        return r;
    };

    PyroSolveSettings solve;
    solve.method = settings.method;
    solve.tolerance = std::max(0., settings.tolerance) * hv2;
    solve.maxIterations = settings.maxIterations;
    solve.aborted = settings.aborted;
    PyroSolveStats solved;
    s = run(runtime, solve, false, solved, prelude, epilogue);
    if (!s) {
        return s;
    }
    stats.iterations = solved.iterations;
    stats.residual = solved.residual / hv2;
    stats.converged = solved.converged;
    stats.removedNetDivergence = solved.removedNetSource;
    stats.maxDivergence = static_cast<double>(asFloat(_control[kControlMaxDivergence]));

    return {};
}

gpu::GpuStatus
PyroPressureSolverGpu::downloadPressure(gpu::GpuRuntime& runtime,
                                        std::vector<float>& out) const
{
    if (!_pressure) {
        out.clear();

        return {};
    }

    return downloadFloats(runtime, _pressure.buffer(), out, _pressureCells);
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

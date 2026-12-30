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

#ifndef Engine_Geo_Pyro_PyroPressureGpu_h
#define Engine_Geo_Pyro_PyroPressureGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU

#include <cstdint>
#include <functional>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuBufferPool.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief PyroMultigrid::solve() and PyroPressureSolver::project() on the GPU: the same hierarchy,
 * built on the CPU and uploaded as tables, the same V-cycle and CG in float. Each call submits
 * several command buffers and reads back a few words of CG state between them: once after the setup,
 * once per kIterationsPerRead CG iterations, and once at the end, so a solve of n iterations costs
 * about n / kIterationsPerRead + 3 round trips. Between reads, each run of kIterationsPerWait
 * iterations is its own command buffer and fenced wait.
 **/
class PyroPressureSolverGpu {
public:
    static constexpr int kIterationsPerRead = 8;

    /**
     * @brief Every CG iteration records a whole V-cycle, a few hundred dispatches at the default
     * sweeps, and a software device under load can take seconds over each. Bounding the iterations
     * a fenced wait covers keeps a slow device inside the wait's limit; the dispatches, and so the
     * results, are the same as one command buffer per read. chargeWork() alone does not bound it:
     * it counts threads, not dispatches, and never ends a buffer below 2^24 threads, while these
     * dispatches are small enough that their fixed cost on a software device dominates, so a
     * buffer at that floor can hold several iterations.
     **/
    static constexpr int kIterationsPerWait = 1;

    PyroPressureSolverGpu() = default;

    PyroPressureSolverGpu(const PyroPressureSolverGpu&) = delete;

    PyroPressureSolverGpu& operator=(const PyroPressureSolverGpu&) = delete;

    /**
     * @brief As @p multigrid.solve(b, x, settings), with @p b and @p x on the host: @p b is masked
     * and shifted as the CPU does, and @p x receives the solution.
     **/
    gpu::GpuStatus solve(gpu::GpuRuntime& runtime,
                         const PyroMultigrid& multigrid,
                         std::vector<float>& b,
                         std::vector<float>& x,
                         const PyroSolveSettings& settings,
                         PyroSolveStats& stats);

    /**
     * @brief Uploads @p multigrid's hierarchy for solveDevice(). It stays on the device until the
     * next prepare(), solve(), project() or release().
     **/
    gpu::GpuStatus prepare(gpu::GpuRuntime& runtime,
                           const PyroMultigrid& multigrid);

    /** @brief Whether a hierarchy of prepare() is on the device. */
    bool prepared() const { return _prepared; }

    /**
     * @brief As PyroMultigrid::solve() on the hierarchy of the last prepare(), with the right-hand
     * side read from @p b and the solution written to the fluid cells of @p x, whose other entries
     * keep their values; both hold 512 floats per level-0 tile and may be the same buffer. The
     * level-0 coupling becomes @p coupling, each coarser level's a quarter of the finer one's, as
     * PyroMultigrid::build() makes them. With @p relativeTolerance, settings.tolerance is scaled by
     * max |b| over the fluid cells, read back after the setup.
     **/
    gpu::GpuStatus solveDevice(gpu::GpuRuntime& runtime,
                               const gpu::GpuBuffer& b,
                               const gpu::GpuBuffer& x,
                               double coupling,
                               const PyroSolveSettings& settings,
                               bool relativeTolerance,
                               PyroSolveStats& stats);

    /**
     * @brief As PyroPressureSolver::project() on @p device's velocity, which it updates in place.
     * @p field supplies the topology, the solid fraction, the goal divergence and the solid velocity,
     * which must match the upload; its velocity is not read. Throws std::invalid_argument as
     * pyroPressureSystem() does. While the hierarchy stays as PyroMultigrid::build() keeps it, its
     * tables and buffers stay on the device and only the fixed fluxes and goals are uploaded.
     **/
    gpu::GpuStatus project(gpu::GpuRuntime& runtime,
                           const SparseTileField& field,
                           SparseTileFieldGpu& device,
                           const PyroPressureSettings& settings,
                           PyroPressureStats& stats);

    /** @brief The hierarchy of the last project(). */
    const PyroMultigrid& multigrid() const { return _multigrid; }

    /**
     * @brief The pressure of the last project(), per velocity slot and voxel, on the device; 0
     * outside the fluid cells. Valid until the next call or release().
     **/
    gpu::GpuBuffer& pressure() const { return _pressure.buffer(); }

    /** @brief Copies pressure() to the host, as PyroPressureSolver::pressure() holds it. */
    gpu::GpuStatus downloadPressure(gpu::GpuRuntime& runtime,
                                    std::vector<float>& out) const;

    /** @brief Returns every buffer to the pool. */
    void release();

private:
    struct DeviceLevel {
        std::uint32_t tiles = 0;
        float coupling = 1.f;
        float diagonalShift = 0.f;
        gpu::GpuBufferHandle table;
        gpu::GpuBufferHandle weights;
        gpu::GpuBufferHandle x;
        gpu::GpuBufferHandle b;
        gpu::GpuBufferHandle residual;
    };

    class Recorder;

    gpu::GpuStatus upload(gpu::GpuRuntime& runtime,
                          const PyroMultigrid& multigrid);
    gpu::GpuStatus run(gpu::GpuRuntime& runtime,
                       const PyroSolveSettings& settings,
                       bool relativeTolerance,
                       PyroSolveStats& stats,
                       const std::function<gpu::GpuStatus(Recorder&)>& prelude,
                       const std::function<gpu::GpuStatus(Recorder&)>& epilogue);
    gpu::GpuStatus readControl(gpu::GpuRuntime& runtime);

    PyroMultigrid _multigrid;
    PyroMultigridSettings _settings;
    std::vector<DeviceLevel> _levels;
    bool _prepared = false;
    std::uint32_t _entries = 0;
    std::uint32_t _regions = 0;
    std::uint64_t _workFloats = 0;
    std::uint32_t _regionBase = 0;
    std::vector<std::uint32_t> _control;
    // Level 0's solve vectors; _levels[0].x and .b hold x and the right-hand side.
    gpu::GpuBufferHandle _r;
    gpu::GpuBufferHandle _z;
    gpu::GpuBufferHandle _p;
    gpu::GpuBufferHandle _ap;
    gpu::GpuBufferHandle _trueResidual;
    gpu::GpuBufferHandle _work;
    gpu::GpuBufferHandle _controlBuffer;
    gpu::GpuBufferHandle _regionTable;
    gpu::GpuBufferHandle _empty;
    gpu::GpuBufferHandle _pressure;
    std::uint64_t _pressureCells = 0;
    // project()'s upload of _multigrid, kept while its revision stays: the fixed fluxes and goals
    // as four planes, the packed velocity and the unmasked right-hand side.
    bool _projectUploaded = false;
    std::uint64_t _projectRevision = 0;
    gpu::GpuBufferHandle _system;
    gpu::GpuBufferHandle _packed;
    gpu::GpuBufferHandle _original;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Geo_Pyro_PyroPressureGpu_h

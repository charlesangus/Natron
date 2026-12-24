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

#ifndef Engine_Nodes_Fluid_Fluid2DGpu_h
#define Engine_Nodes_Fluid_Fluid2DGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Fluid/Fluid2DAdvect.h"
#include "Engine/Nodes/Fluid/Fluid2DForces.h"
#include "Engine/Nodes/Fluid/Fluid2DPressure.h"
#include "Engine/Nodes/Fluid/Fluid2DSolver.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gpu {
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief A Fluid2DGrid on the device: one buffer per field, each holding at least the floats of
 * the CPU grid's array of the same name in the same layout. fuel and flame may both be null for a
 * grid without fire, whose fire fields are zero and stay so; the functions then skip them.
 **/
struct Fluid2DGpuGrid {
    int width = 0;
    int height = 0;
    const gpu::GpuBuffer* density = nullptr;
    const gpu::GpuBuffer* temperature = nullptr;
    const gpu::GpuBuffer* u = nullptr;
    const gpu::GpuBuffer* v = nullptr;
    const gpu::GpuBuffer* fuel = nullptr;
    const gpu::GpuBuffer* flame = nullptr;

    bool hasFire() const
    {
        return fuel && flame;
    }
};

/*
 * Each function records into ctx the dispatches of the CPU function of the same name in
 * Fluid2DAdvect.h or Fluid2DForces.h, with its parameters and results, followed by a
 * computeBarrier(). Cell-centred inputs are buffers of width x height floats; a null pointer
 * means none, as on the CPU. An empty grid records nothing.
 */

/** @brief fluid2DAdvect() from src into dst, whose buffers must all differ from src's. */
gpu::GpuStatus recordFluid2DAdvect(gpu::GpuRecordContext& ctx,
                                   const Fluid2DGpuGrid& src,
                                   const Fluid2DGpuGrid& dst,
                                   const Fluid2DAdvectParams& params);

/** @brief A fuel source is skipped on a grid without fire. */
gpu::GpuStatus recordFluid2DInjectSources(gpu::GpuRecordContext& ctx,
                                          const Fluid2DGpuGrid& grid,
                                          const gpu::GpuBuffer* sourceDensity,
                                          const gpu::GpuBuffer* sourceTemperature,
                                          const gpu::GpuBuffer* sourceFuel,
                                          const gpu::GpuBuffer* collision,
                                          const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DInjectSources(gpu::GpuRecordContext& ctx,
                                          const Fluid2DGpuGrid& grid,
                                          const gpu::GpuBuffer* sourceDensity,
                                          const gpu::GpuBuffer* sourceTemperature,
                                          const gpu::GpuBuffer* collision);

/**
 * @brief Unlike the CPU, it burns whenever the grid has fire, whatever the fields hold, as the
 * host does not read them. divergence, when not null, receives width x height floats if
 * params.expansion is not zero and is left alone otherwise.
 **/
gpu::GpuStatus recordFluid2DApplyCombustion(gpu::GpuRecordContext& ctx,
                                            const Fluid2DGpuGrid& grid,
                                            const Fluid2DForceParams& params,
                                            const gpu::GpuBuffer* divergence);

gpu::GpuStatus recordFluid2DApplySourceVelocity(gpu::GpuRecordContext& ctx,
                                                const Fluid2DGpuGrid& grid,
                                                const gpu::GpuBuffer* velocityX,
                                                const gpu::GpuBuffer* velocityY,
                                                const gpu::GpuBuffer* weight,
                                                const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyWind(gpu::GpuRecordContext& ctx,
                                      const Fluid2DGpuGrid& grid,
                                      const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyVelocityInput(gpu::GpuRecordContext& ctx,
                                               const Fluid2DGpuGrid& grid,
                                               const gpu::GpuBuffer* inputX,
                                               const gpu::GpuBuffer* inputY,
                                               const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyCollision(gpu::GpuRecordContext& ctx,
                                           const Fluid2DGpuGrid& grid,
                                           const gpu::GpuBuffer* collision,
                                           const gpu::GpuBuffer* colliderX = nullptr,
                                           const gpu::GpuBuffer* colliderY = nullptr);

gpu::GpuStatus recordFluid2DApplyBuoyancy(gpu::GpuRecordContext& ctx,
                                          const Fluid2DGpuGrid& grid,
                                          const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyDissipation(gpu::GpuRecordContext& ctx,
                                             const Fluid2DGpuGrid& grid,
                                             const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyVorticityConfinement(gpu::GpuRecordContext& ctx,
                                                      const Fluid2DGpuGrid& grid,
                                                      const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyTurbulence(gpu::GpuRecordContext& ctx,
                                            const Fluid2DGpuGrid& grid,
                                            const Fluid2DForceParams& params);

/**
 * @brief One level of a packed pressure hierarchy: its Fluid2DPressureLevel's shape and taps, the
 * offsets of its arrays in Fluid2DGpuPressurePack::coefficients, and the offset of its cells in the
 * solve's per-level scratch.
 **/
struct Fluid2DGpuPressureLevel {
    int width = 0;
    int height = 0;
    bool halvedX = false;
    bool halvedY = false;
    float edgeTapX[2] = { 1.f, 1.f };
    float edgeTapY[2] = { 1.f, 1.f };
    std::uint32_t cells = 0;
    std::uint32_t faceX = 0;
    std::uint32_t faceY = 0;
    std::uint32_t invDiagonal = 0;
    std::uint32_t prolongNorm = 0;
    bool active = false;
};

/**
 * @brief A Fluid2DPressureHierarchy as the device reads it. It changes only with the grid's size,
 * boundary and collision, so a solver packs and uploads it once for all the steps that share them.
 *
 * coefficients holds every level's faceX, faceY, invDiagonal and prolongNorm (zeros on the
 * coarsest). labels holds each finest cell's singular component (~0u for none), from members the
 * components' cells grouped by component, from chunks (first member, count) per run of at most 256
 * of them, and from regions (first chunk, chunks, cells) per component.
 **/
struct Fluid2DGpuPressurePack {
    std::vector<Fluid2DGpuPressureLevel> levels;
    std::vector<float> coefficients;
    std::vector<std::uint32_t> labels;
    std::uint32_t totalCells = 0;
    std::uint32_t members = 0;
    std::uint32_t chunks = 0;
    std::uint32_t regions = 0;
    std::uint32_t chunkCount = 0;
    std::uint32_t regionCount = 0;
};

/** @brief Packs hierarchy; returns false when it exceeds the kernels' 32-bit indexing. */
bool fluid2DPackPressureHierarchy(const Fluid2DPressureHierarchy& hierarchy,
                                  Fluid2DGpuPressurePack* pack);

/** @brief A packed hierarchy and the device buffers holding its coefficients and labels. */
struct Fluid2DGpuPressureHierarchy {
    const Fluid2DGpuPressurePack* pack = nullptr;
    const gpu::GpuBuffer* coefficients = nullptr;
    const gpu::GpuBuffer* labels = nullptr;
};

/** @brief Records the upload of pack into scratch buffers of ctx, which out then points at. */
gpu::GpuStatus recordFluid2DUploadPressureHierarchy(gpu::GpuRecordContext& ctx,
                                                    const Fluid2DGpuPressurePack& pack,
                                                    Fluid2DGpuPressureHierarchy* out);

/** @brief The floats of a pressure solve's state buffer; fluid2DGpuPressureResult() reads them. */
constexpr int kFluid2DGpuPressureStateFloats = 10;

/**
 * @brief fluid2DSolvePressure() on the device, rhs and pressure holding the finest level's width x
 * height floats; pressure is the starting guess and receives the last iterate. All
 * params.maxVCycles iterations are recorded and those after the solve stopped return at once, so
 * nothing is read back until the context's work is done; state then holds the result.
 **/
gpu::GpuStatus recordFluid2DSolvePressure(gpu::GpuRecordContext& ctx,
                                          const Fluid2DGpuPressureHierarchy& hierarchy,
                                          const gpu::GpuBuffer& rhs,
                                          const gpu::GpuBuffer& pressure,
                                          const gpu::GpuBuffer& state,
                                          const Fluid2DPressureParams& params);

/** @brief Fluid2DProjectionSources on the device: divergence is width x height floats. */
struct Fluid2DGpuProjectionSources {
    const gpu::GpuBuffer* divergence = nullptr;
    bool keepWallFaces = false;
};

/**
 * @brief fluid2DProjectWithHierarchy() on the device: the grid's u and v are made divergence-free
 * in place (or left with the divergence of sources), its cell fields are not touched. pressure and
 * state are as for recordFluid2DSolvePressure(); the hierarchy must match the grid's size.
 **/
gpu::GpuStatus recordFluid2DProject(gpu::GpuRecordContext& ctx,
                                    const Fluid2DGpuGrid& grid,
                                    const Fluid2DGpuPressureHierarchy& hierarchy,
                                    const gpu::GpuBuffer& pressure,
                                    const gpu::GpuBuffer& state,
                                    const Fluid2DPressureParams& params,
                                    const Fluid2DGpuProjectionSources& sources = Fluid2DGpuProjectionSources());

/** @brief The result a state buffer of kFluid2DGpuPressureStateFloats floats holds. */
Fluid2DPressureResult fluid2DGpuPressureResult(const float* state);

enum Fluid2DGpuStatusEnum {
    eFluid2DGpuDone,
    // The abort check fired; the state is as it was.
    eFluid2DGpuCancelled,
    // The device or the request failed; the state is as it was and the CPU can run the step.
    eFluid2DGpuFailed,
};

/**
 * @brief Fluid2DSolver::step() on the device. The grid goes up, all substeps run in the CPU
 * driver's order, and the grid and the last pressure come back, every step: the state lives in
 * host memory between steps. It keeps the pressure hierarchy, rebuilt under Fluid2DSolver's rule,
 * and the pressure that warm starts the next solve. One per simulation, not safe to call
 * concurrently.
 **/
class Fluid2DGpu {
public:
    Fluid2DGpu() { }

    /**
     * @brief Advances state by dt in params.substeps equal substeps, all recorded into one
     * context, whose submit asks abort between command buffers and while it waits. state is replaced
     * only on eFluid2DGpuDone. On eFluid2DGpuFailed, *error says why when it is not null.
     **/
    Fluid2DGpuStatusEnum step(gpu::GpuRuntime& runtime,
                              Fluid2DGrid* state,
                              const Fluid2DInputs& inputs,
                              const Fluid2DParams& params,
                              float dt,
                              const std::function<bool()>& abort,
                              std::string* error = nullptr);

    /** @brief The last substep's pressure solve; default-constructed before any step. */
    const Fluid2DPressureResult& lastPressure() const { return _lastPressure; }

    /** @brief Drops the hierarchy and the warm start, as after a reset. */
    void reset();

private:
    Fluid2DHierarchyCache _cache;
    Fluid2DGpuPressurePack _pack;
    std::vector<float> _pressure;
    Fluid2DPressureResult _lastPressure;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Fluid_Fluid2DGpu_h

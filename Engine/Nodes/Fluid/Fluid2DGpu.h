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

NATRON_NAMESPACE_ENTER

/**
 * @brief A Fluid2DGrid on the device: one buffer per field, each holding at least the floats of
 * the CPU grid's array of the same name in the same layout.
 **/
struct Fluid2DGpuGrid {
    int width = 0;
    int height = 0;
    const gpu::GpuBuffer* density = nullptr;
    const gpu::GpuBuffer* temperature = nullptr;
    const gpu::GpuBuffer* u = nullptr;
    const gpu::GpuBuffer* v = nullptr;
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

gpu::GpuStatus recordFluid2DInjectSources(gpu::GpuRecordContext& ctx,
                                          const Fluid2DGpuGrid& grid,
                                          const gpu::GpuBuffer* sourceDensity,
                                          const gpu::GpuBuffer* sourceTemperature,
                                          const gpu::GpuBuffer* collision);

gpu::GpuStatus recordFluid2DApplyVelocityInput(gpu::GpuRecordContext& ctx,
                                               const Fluid2DGpuGrid& grid,
                                               const gpu::GpuBuffer* inputX,
                                               const gpu::GpuBuffer* inputY,
                                               const Fluid2DForceParams& params);

gpu::GpuStatus recordFluid2DApplyCollision(gpu::GpuRecordContext& ctx,
                                           const Fluid2DGpuGrid& grid,
                                           const gpu::GpuBuffer* collision);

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

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Fluid_Fluid2DGpu_h

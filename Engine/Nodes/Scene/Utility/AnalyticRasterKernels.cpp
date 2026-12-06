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

#include "AnalyticRasterKernels.h"

#ifdef NATRON_HAVE_GPU

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"

#include "utility_raster_analytic_resolve_spirv.h"
#include "utility_raster_analytic_spirv.h"

NATRON_NAMESPACE_ENTER

static_assert(sizeof(KernelAnalyticParams) == utility_raster_analytic_push_bytes && utility_raster_analytic_storage_buffers == 5,
              "KernelAnalyticParams must match AnalyticParams in Kernels/RasterAnalytic.slang");
static_assert(sizeof(KernelAnalyticResolveParams) == utility_raster_analytic_resolve_push_bytes
                  && utility_raster_analytic_resolve_storage_buffers == 15,
              "KernelAnalyticResolveParams must match AnalyticResolveParams in Kernels/RasterAnalyticResolve.slang");

gpu::GpuRasterDesc
analyticCoverageRasterDesc()
{
    return gpu::GpuRasterDesc {
        utility_raster_analytic_vertex_spirv, utility_raster_analytic_vertex_spirv_words,
        utility_raster_analytic_fragment_spirv, utility_raster_analytic_fragment_spirv_words,
        utility_raster_analytic_entry, utility_raster_analytic_storage_buffers, utility_raster_analytic_push_bytes
    };
}

gpu::GpuKernelDesc
analyticResolveKernelDesc()
{
    return gpu::GpuKernelDesc {
        utility_raster_analytic_resolve_spirv, utility_raster_analytic_resolve_spirv_words, utility_raster_analytic_resolve_entry, utility_raster_analytic_resolve_storage_buffers, utility_raster_analytic_resolve_push_bytes, { utility_raster_analytic_resolve_group_size[0], utility_raster_analytic_resolve_group_size[1], utility_raster_analytic_resolve_group_size[2] }
    };
}

NATRON_NAMESPACE_EXIT

#endif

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

#ifndef Engine_Nodes_Scene_Utility_AnalyticRasterKernels_h
#define Engine_Nodes_Scene_Utility_AnalyticRasterKernels_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRaster.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The draw of Kernels/RasterAnalytic.slang, which takes KernelAnalyticParams and binds the frame, the counts,
 * the keys, the masks and the overflow count, in that order.
 **/
gpu::GpuRasterDesc analyticCoverageRasterDesc();

/**
 * @brief The kernel of Kernels/RasterAnalyticResolve.slang, which takes KernelAnalyticResolveParams and binds the
 * frame, the counts, the keys and the masks the draw wrote, then the rays, weights, hit values and hit ids it
 * writes, in that order.
 **/
gpu::GpuKernelDesc analyticResolveKernelDesc();

NATRON_NAMESPACE_EXIT
#endif

#endif // Engine_Nodes_Scene_Utility_AnalyticRasterKernels_h

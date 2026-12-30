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

#ifndef Engine_Geo_Pyro_PyroFieldKernelGpu_h
#define Engine_Geo_Pyro_PyroFieldKernelGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Global/GlobalDefines.h"

#include "Engine/Geo/Pyro/PyroFieldKernelBinding.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelTypes.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief What a program compiled against PyroFieldKernelBinding hands to a GPU run. The fields of
 * input 0, @P and @ix @iy @iz are per voxel; @Frame, @Time, @TimeInc and ch chf chi chv are
 * uniforms. volumesample, volumesamplev, volumegradient, chs, chramp and every read of Side Input
 * keep the program on the CPU.
 **/
const KernelGpuTarget& pyroFieldKernelGpuTarget();

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records program, whose plan against pyroFieldKernelGpuTarget() runs on the GPU, over the
 * voxels of @p device, the upload of @p field, as pyroFieldKernelRun() runs it on the CPU (threads
 * and aborted unused): the voxels' values are gathered into columns, the plan's shader runs on
 * them, the stored columns are scattered back, and what the run added to @vel at the voxel
 * centres is spread onto the velocity faces. Every field the program writes must be on the
 * device. Compiles plan.source when the pipeline cache lacks it. Ends with a compute barrier.
 *
 * A program with loops is submitted through recorder.flush() so that its runaway flag can be read:
 * an element that runs past its jump budget fails the run. Nothing is written from then on, but
 * when the tiles take more than one chunk, the chunks run before it keep what they wrote.
 **/
gpu::GpuStatus pyroFieldKernelRecordGpu(PyroMicrosolverGpu& recorder,
                                        const KernelProgram& program,
                                        const KernelGpuPlan& plan,
                                        const SparseTileField& field,
                                        SparseTileFieldGpu& device,
                                        const PyroFieldKernelRunOptions& options);
#endif

/** @brief The message of a run that fails because an element of a loop ran past its GPU jump budget. */
extern const char* const kPyroFieldKernelGpuRunawayMessage;

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroFieldKernelGpu_h

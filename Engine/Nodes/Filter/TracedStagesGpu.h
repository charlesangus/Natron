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

#ifndef Engine_Nodes_Filter_TracedStagesGpu_h
#define Engine_Nodes_Filter_TracedStagesGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records the stages' pass of appendTracedStagePass() on the GPU: io.output of io.filtered
 * from source, whose pixels are those of sourceValid and which reads past them by io.edgeMode,
 * resampled with the cubic filter where the stages move each channel and its colour channels
 * vignetted. Fails without a GPU or when a buffer exceeds the kernel's 32-bit indices.
 **/
StatusEnum recordTracedStagesGpu(const PassGpuIO& io,
                                 const LensTrace::LensStages& stages,
                                 const TracedStageGeometry& geometry,
                                 const GpuImageView& source,
                                 const RectI& sourceValid) WARN_UNUSED_RETURN;

/**
 * @brief Records a list ending with the stages' pass on the GPU: defocus, the recorder of the
 * passes before it, over io.output grown by the stages' halo within io.domain into a scratch
 * image, then the stages from it into io.output of io.filtered. Without a defocus the stages read
 * io.source; with stages that leave the image as it is, defocus records alone.
 **/
StatusEnum recordWithTracedStagesGpu(const PassGpuIO& io,
                                     const TracedLensSettings& settings,
                                     const std::shared_ptr<const LensTrace::LensStages>& stages,
                                     const TracedStageGeometry& geometry,
                                     const PassGpuRecorder& defocus) WARN_UNUSED_RETURN;
#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_TracedStagesGpu_h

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

#ifndef Engine_Geo_Pyro_PyroFields_h
#define Engine_Geo_Pyro_PyroFields_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

inline constexpr const char* kPyroSpeedField = "speed";

/**
 * @brief speed = |vel| at each voxel centre, the staggered velocity interpolated there. Does nothing
 * without a speed field.
 **/
void pyroCalculateSpeed(SparseTileField& field);

#ifdef NATRON_HAVE_GPU
/** @brief Records pyroCalculateSpeed() on @p device. */
gpu::GpuStatus pyroCalculateSpeedGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device);
#endif

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroFields_h

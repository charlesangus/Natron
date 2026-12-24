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

#ifndef Engine_Geo_GeoKernelGpuCompile_h
#define Engine_Geo_GeoKernelGpuCompile_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <future>
#include <string>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/** @brief What the GPU compiler made of a kernel's source. */
struct GeoKernelGpuCompile {
    bool compiles = false;
    // Set when the compiler refused the source itself, which it refuses again every time.
    bool rejected = false;
    std::string why;
};

/**
 * @brief Fulfils @p promise with the compile of @p source by the application's GPU runtime, on a
 * thread of its own, which primes the runtime's pipeline cache for the render that runs it. The
 * runtime's teardown waits, within a bound, for the compiles still running on it. Fulfilled at
 * once, as a failure, when the GPU is unavailable. Thread-safe.
 **/
void geoKernelGpuCompileStart(const std::string& source,
                              std::promise<GeoKernelGpuCompile> promise);

/** @brief Holds every later compile back by @p milliseconds before it starts. For tests. */
void geoKernelGpuCompileDelayForTests(int milliseconds);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoKernelGpuCompile_h

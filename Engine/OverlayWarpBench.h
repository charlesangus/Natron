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

#ifndef Engine_OverlayWarpBench_h
#define Engine_OverlayWarpBench_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Measures ways to draw overlays through non-linear warps: a LensDistortion, a SplineWarp,
 * an STMap and all three chained, built from the bundled nodes in an app's project, over Roto-like
 * overlays of 1, 100 and 500 shapes laid out as the GUI roto bench lays them out:
 *   a            exact per-vertex OverlayMapChain::mapPolyline at 4 px tolerance
 *   b            an adaptive displacement grid sampled once, bilinear per vertex
 *   c            the grid as an RG32F texture, displaced in a vertex shader read back through
 *                transform feedback; c_emulated runs the shader's arithmetic on the CPU when no
 *                OpenGL 3 render context is available
 *   d            a, with the polylines spread over the global thread pool
 * and the pen's inverse mapping three ways (Newton through the forward chain, the inverted chain
 * leg by leg, and an inverse grid). Every measurement prints one line on stdout
 *   OVERLAY_WARP_BENCH approach=<a> chain=<c> shapes=<n> metric=<m> value=<v>
 * and every failed accuracy or consistency check one line
 *   OVERLAY_WARP_BENCH_FAIL chain=<c> <what>
 * Main thread only, without the Python GIL held: the chains render their map inputs on other threads.
 **/
namespace OverlayWarpBench {
struct Options {
    // Repeats every timing within a budget and covers 1, 100 and 500 shapes; otherwise each
    // measurement runs once over a single shape, as a correctness check.
    bool full = false;
    // Turns the GPU context pool's rendering on for the session even where the preferences or a
    // software renderer leave it off.
    bool forceGLRendering = false;
    // Counts a missing OpenGL context as a failure instead of falling back to c_emulated.
    bool requireGL = false;
};

const std::vector<std::string>& chainNames();

/**
 * @brief Prints the host lines: hardware threads, global pool threads and the mode.
 **/
void reportHost(const Options& options);

/**
 * @brief Resets app's project to a 2048x1080 format, builds the named chain ("lens", "spline",
 * "stmap" or "all") in it and runs every approach over it. Returns the failed checks.
 **/
std::vector<std::string> runChain(const AppInstancePtr& app,
                                  const std::string& chain,
                                  const Options& options);

/**
 * @brief reportHost() then runChain() for every chain; the project is left reset.
 **/
std::vector<std::string> run(const AppInstancePtr& app,
                             const Options& options);
} // namespace OverlayWarpBench

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlayWarpBench_h

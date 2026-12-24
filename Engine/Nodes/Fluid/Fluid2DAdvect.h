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

#ifndef Engine_Nodes_Fluid_Fluid2DAdvect_h
#define Engine_Nodes_Fluid_Fluid2DAdvect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/NativeEffectBase.h"

NATRON_NAMESPACE_ENTER

/** @brief Plain data, so a step driver can copy it into a GPU push-constant block. */
struct Fluid2DAdvectParams {
    Fluid2DAdvectionEnum scheme = eFluid2DAdvectionSemiLagrangian;
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    // Time step, in the unit the grid's velocities are per.
    float dt = 1.f;
};

/**
 * @brief Carries density, temperature, fuel, flame and both velocity components along the grid's own
 * velocity for one step, every field from the same old velocity. MacCormack and BFECC correct
 * the semi-Lagrangian error with a backward trace and clamp each result to the range of the
 * four source samples it was interpolated from, so they never overshoot. Closed boundaries
 * zero the wall faces afterwards.
 *
 * Rows are banded over the global thread pool, at most maxThreads at once. Returns false when
 * cancel fired, with grid untouched; a result is only ever applied whole.
 **/
bool fluid2DAdvect(Fluid2DGrid* grid,
                   const Fluid2DAdvectParams& params,
                   RenderCancellation& cancel,
                   int maxThreads);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DAdvect_h

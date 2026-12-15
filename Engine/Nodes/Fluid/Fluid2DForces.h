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

#ifndef Engine_Nodes_Fluid_Fluid2DForces_h
#define Engine_Nodes_Fluid_Fluid2DForces_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <type_traits>

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/NativeEffectBase.h"

NATRON_NAMESPACE_ENTER

/** @brief How a velocity input meets the grid's velocity. Stable values, see Fluid2DBoundaryEnum. */
enum Fluid2DVelocityInputEnum {
    eFluid2DVelocityInputAdd = 0,
    eFluid2DVelocityInputSet = 1,
};

/** @brief A collision cell is solid when its mask value is at or above this. */
constexpr float kFluid2DSolidThreshold = .5f;

/**
 * @brief Plain data, so a step driver can embed it and copy it into a GPU push-constant block.
 *
 * Rates are per unit time and strengths are accelerations in cells per unit time squared, so
 * every force scales with dt. Closed boundaries keep the wall faces at zero through every
 * function here that writes velocity.
 **/
struct Fluid2DForceParams {
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    Fluid2DVelocityInputEnum velocityMode = eFluid2DVelocityInputAdd;
    float dt = 1.f;
    // Multiplies the velocity input.
    float velocityScale = 1.f;
    // Upward acceleration per unit of temperature, and downward per unit of density.
    float buoyancy = 0.f;
    float densityWeight = 0.f;
    // Exponential decay rates of density and of temperature.
    float dissipation = 0.f;
    float cooling = 0.f;
    // Vorticity confinement strength.
    float vorticity = 0.f;
    // Curl noise strength, its feature size in cells, its seed and its position in time.
    float turbulence = 0.f;
    float turbulenceScale = 32.f;
    std::uint32_t turbulenceSeed = 0;
    float turbulenceTime = 0.f;
};
static_assert(std::is_trivially_copyable<Fluid2DForceParams>::value, "Fluid2DForceParams is pushed to the GPU");

/*
 * Every function below works on the grid in place, banded over the global thread pool, at most
 * maxThreads at once. Each returns false when cancel fired, with the grid untouched; a result is
 * only ever applied whole. An empty grid is a no-op that returns true.
 *
 * Cell-centred inputs are width x height row-major float arrays; a null pointer means none.
 */

/**
 * @brief Emits sources: density and temperature become the larger of their value and the
 * source, so a steady emitter holds its level instead of piling up. Solid cells of collision
 * (may be null) are left alone.
 **/
bool fluid2DInjectSources(Fluid2DGrid* grid,
                          const float* sourceDensity,
                          const float* sourceTemperature,
                          const float* collision,
                          RenderCancellation& cancel,
                          int maxThreads);

/**
 * @brief Applies a cell-centred velocity input (cells per unit time) to the faces, each face
 * taking the mean of the cells it separates. Add accelerates by velocityScale * dt times the
 * input; Set replaces the face velocity by velocityScale times the input. Does nothing unless
 * both components are given.
 **/
bool fluid2DApplyVelocityInput(Fluid2DGrid* grid,
                               const float* inputX,
                               const float* inputY,
                               const Fluid2DForceParams& params,
                               RenderCancellation& cancel,
                               int maxThreads);

/**
 * @brief Static colliders: clears density and temperature in solid cells and zeroes every face
 * that touches one.
 **/
bool fluid2DApplyCollision(Fluid2DGrid* grid,
                           const float* collision,
                           RenderCancellation& cancel,
                           int maxThreads);

/**
 * @brief v += dt * (buoyancy * temperature - densityWeight * density), with the cell values
 * averaged onto each horizontal face.
 **/
bool fluid2DApplyBuoyancy(Fluid2DGrid* grid,
                          const Fluid2DForceParams& params,
                          RenderCancellation& cancel,
                          int maxThreads);

/** @brief density *= exp(-dissipation * dt) and temperature *= exp(-cooling * dt). */
bool fluid2DApplyDissipation(Fluid2DGrid* grid,
                             const Fluid2DForceParams& params,
                             RenderCancellation& cancel,
                             int maxThreads);

/**
 * @brief Vorticity confinement: pushes the flow around the centres of its swirls, along
 * vorticity times the normalised gradient of |vorticity| rotated a quarter turn, scaled by
 * vorticity strength and dt. Zero where the flow has no vorticity gradient, so a uniform field
 * is untouched.
 **/
bool fluid2DApplyVorticityConfinement(Fluid2DGrid* grid,
                                      const Fluid2DForceParams& params,
                                      RenderCancellation& cancel,
                                      int maxThreads);

/**
 * @brief Adds dt * turbulence times the planar curl of particleNoiseField() sampled at each
 * face, so the added field is divergence-free. The noise has a feature size of turbulenceScale
 * cells and is seeded by turbulenceSeed; turbulenceTime moves it through its fourth dimension.
 **/
bool fluid2DApplyTurbulence(Fluid2DGrid* grid,
                            const Fluid2DForceParams& params,
                            RenderCancellation& cancel,
                            int maxThreads);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DForces_h

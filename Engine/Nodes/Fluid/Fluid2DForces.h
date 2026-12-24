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
#include <vector>

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/NativeEffectBase.h"

NATRON_NAMESPACE_ENTER

/** @brief How a velocity input meets the grid's velocity. Stable values, see Fluid2DBoundaryEnum. */
enum Fluid2DVelocityInputEnum {
    eFluid2DVelocityInputAdd = 0,
    eFluid2DVelocityInputSet = 1,
};

/** @brief How a source image meets its field. Stable values, see Fluid2DBoundaryEnum. */
enum Fluid2DSourceModeEnum {
    // field += scale * dt * source: a steady emitter piles up.
    eFluid2DSourceAdd = 0,
    // field = max(field, scale * source): a steady emitter holds its level.
    eFluid2DSourceMax = 1,
    // field = scale * source wherever the source is above zero.
    eFluid2DSourceReplace = 2,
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
    // How the density, temperature and fuel sources meet their fields, and their scales.
    Fluid2DSourceModeEnum densitySourceMode = eFluid2DSourceMax;
    Fluid2DSourceModeEnum temperatureSourceMode = eFluid2DSourceMax;
    Fluid2DSourceModeEnum fuelSourceMode = eFluid2DSourceMax;
    float densitySourceScale = 1.f;
    float temperatureSourceScale = 1.f;
    float fuelSourceScale = 1.f;
    // Fuel at or above ignitionTemperature burns at burnRate, the fraction exp(-burnRate * dt)
    // of it left after dt. Each unit burned adds heatOutput to the temperature, smokeOutput to
    // the density, and expansion to the divergence the projection leaves; the flame field
    // holds the burn rate, fading over flameLifetime where nothing burns.
    float ignitionTemperature = 0.f;
    float burnRate = 0.f;
    float flameLifetime = 0.f;
    float heatOutput = 0.f;
    float smokeOutput = 0.f;
    float expansion = 0.f;
    // A wind of windX, windY cells per unit time that the velocity relaxes to at windStrength.
    float windX = 0.f;
    float windY = 0.f;
    float windStrength = 0.f;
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
 * @brief Emits sources into density, temperature and fuel, each by its source mode and scale
 * (see Fluid2DSourceModeEnum). Solid cells of collision (may be null) are left alone.
 **/
bool fluid2DInjectSources(Fluid2DGrid* grid,
                          const float* sourceDensity,
                          const float* sourceTemperature,
                          const float* sourceFuel,
                          const float* collision,
                          const Fluid2DForceParams& params,
                          RenderCancellation& cancel,
                          int maxThreads);

/** @brief fluid2DInjectSources() in Max mode at scale one, without fuel. */
bool fluid2DInjectSources(Fluid2DGrid* grid,
                          const float* sourceDensity,
                          const float* sourceTemperature,
                          const float* collision,
                          RenderCancellation& cancel,
                          int maxThreads);

/**
 * @brief Burns the fuel (see Fluid2DForceParams). When divergence is given it is resized to
 * the cells and receives expansion times the burn rate of each, for the projection to leave.
 * The fire fields stay untouched where no fuel burns and no flame is left.
 **/
bool fluid2DApplyCombustion(Fluid2DGrid* grid,
                            const Fluid2DForceParams& params,
                            std::vector<float>* divergence,
                            RenderCancellation& cancel,
                            int maxThreads);

/**
 * @brief Pulls each face towards a cell-centred source velocity (cells per unit time) by the
 * weight of the cells it separates, clamped to [0, 1]: a face of weight one takes the source
 * velocity. Does nothing unless the velocity and the weight are given.
 **/
bool fluid2DApplySourceVelocity(Fluid2DGrid* grid,
                                const float* velocityX,
                                const float* velocityY,
                                const float* weight,
                                const Fluid2DForceParams& params,
                                RenderCancellation& cancel,
                                int maxThreads);

/** @brief velocity = wind + (velocity - wind) * exp(-windStrength * dt). */
bool fluid2DApplyWind(Fluid2DGrid* grid,
                      const Fluid2DForceParams& params,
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
 * @brief Colliders: clears the cell fields in solid cells and sets every face that touches one
 * to the collider velocity there (cells per unit time), the mean when both cells are solid.
 * Without colliderX and colliderY the colliders are static and those faces become zero; a face
 * on the domain edge always does.
 **/
bool fluid2DApplyCollision(Fluid2DGrid* grid,
                           const float* collision,
                           const float* colliderX,
                           const float* colliderY,
                           RenderCancellation& cancel,
                           int maxThreads);

/** @brief fluid2DApplyCollision() with static colliders. */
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

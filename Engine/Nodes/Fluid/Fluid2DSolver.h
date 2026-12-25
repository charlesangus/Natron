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

#ifndef Engine_Nodes_Fluid_Fluid2DSolver_h
#define Engine_Nodes_Fluid_Fluid2DSolver_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <type_traits>
#include <vector>

#include "Engine/Nodes/Fluid/Fluid2DAdvect.h"
#include "Engine/Nodes/Fluid/Fluid2DForces.h"
#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/Fluid/Fluid2DPressure.h"
#include "Engine/Nodes/NativeEffectBase.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Every solver setting in one plain struct, shared by the CPU and GPU step drivers. The
 * per-kernel params structs are built from it, with dt set to the substep.
 *
 * Rates are per unit time and strengths are accelerations in cells per unit time squared, as
 * in Fluid2DForceParams. turbulenceTime is the noise's position at the start of the step; it
 * advances with each substep. The turbulence runs in three bands, each its own noise of its own
 * strength and feature size.
 **/
struct Fluid2DParams {
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    Fluid2DAdvectionEnum advection = eFluid2DAdvectionSemiLagrangian;
    Fluid2DVelocityInputEnum velocityMode = eFluid2DVelocityInputAdd;
    float velocityScale = 1.f;
    float buoyancy = 0.f;
    float densityWeight = 0.f;
    float dissipation = 0.f;
    float cooling = 0.f;
    float vorticity = 0.f;
    float turbulence = 0.f;
    float turbulenceScale = 32.f;
    std::uint32_t turbulenceSeed = 0;
    float turbulenceTime = 0.f;
    float turbulenceMedium = 0.f;
    float turbulenceMediumScale = 8.f;
    float turbulenceSmall = 0.f;
    float turbulenceSmallScale = 2.f;
    Fluid2DSourceModeEnum densitySourceMode = eFluid2DSourceMax;
    Fluid2DSourceModeEnum temperatureSourceMode = eFluid2DSourceMax;
    Fluid2DSourceModeEnum fuelSourceMode = eFluid2DSourceMax;
    float densitySourceScale = 1.f;
    float temperatureSourceScale = 1.f;
    float fuelSourceScale = 1.f;
    float ignitionTemperature = 0.f;
    float burnRate = 0.f;
    float flameLifetime = 0.f;
    float heatOutput = 0.f;
    float smokeOutput = 0.f;
    float expansion = 0.f;
    float windX = 0.f;
    float windY = 0.f;
    float windStrength = 0.f;
    // Multiplies the force input, an acceleration in cells per unit time squared.
    float forceScale = 1.f;
    float tolerance = 1e-4f;
    int maxVCycles = 30;
    int preSmoothing = 2;
    int postSmoothing = 2;
    // Steps per call, each of dt / substeps; at least 1.
    int substeps = 1;

    Fluid2DForceParams forceParams(float dt,
                                   float time) const
    {
        Fluid2DForceParams p;
        p.boundary = boundary;
        p.velocityMode = velocityMode;
        p.dt = dt;
        p.velocityScale = velocityScale;
        p.buoyancy = buoyancy;
        p.densityWeight = densityWeight;
        p.dissipation = dissipation;
        p.cooling = cooling;
        p.vorticity = vorticity;
        p.turbulence = turbulence;
        p.turbulenceScale = turbulenceScale;
        p.turbulenceSeed = turbulenceSeed;
        p.turbulenceTime = time;
        p.densitySourceMode = densitySourceMode;
        p.temperatureSourceMode = temperatureSourceMode;
        p.fuelSourceMode = fuelSourceMode;
        p.densitySourceScale = densitySourceScale;
        p.temperatureSourceScale = temperatureSourceScale;
        p.fuelSourceScale = fuelSourceScale;
        p.ignitionTemperature = ignitionTemperature;
        p.burnRate = burnRate;
        p.flameLifetime = flameLifetime;
        p.heatOutput = heatOutput;
        p.smokeOutput = smokeOutput;
        p.expansion = expansion;
        p.windX = windX;
        p.windY = windY;
        p.windStrength = windStrength;

        return p;
    }

    static constexpr int kTurbulenceBands = 3;

    /**
     * @brief force with the turbulence of band 0 (Turbulence), 1 (medium) or 2 (small); each
     * band's noise is seeded apart from the others'.
     **/
    Fluid2DForceParams turbulenceBand(const Fluid2DForceParams& force,
                                      int band) const
    {
        Fluid2DForceParams p = force;
        if (band == 1) {
            p.turbulence = turbulenceMedium;
            p.turbulenceScale = turbulenceMediumScale;
        } else if (band == 2) {
            p.turbulence = turbulenceSmall;
            p.turbulenceScale = turbulenceSmallScale;
        }
        p.turbulenceSeed = turbulenceSeed + (std::uint32_t)band;

        return p;
    }

    /** @brief force adding the force input at forceScale. */
    Fluid2DForceParams forceInputParams(const Fluid2DForceParams& force) const
    {
        Fluid2DForceParams p = force;
        p.velocityMode = eFluid2DVelocityInputAdd;
        p.velocityScale = forceScale;

        return p;
    }

    Fluid2DAdvectParams advectParams(float dt) const
    {
        Fluid2DAdvectParams p;
        p.scheme = advection;
        p.boundary = boundary;
        p.dt = dt;

        return p;
    }

    Fluid2DPressureParams pressureParams() const
    {
        Fluid2DPressureParams p;
        p.boundary = boundary;
        p.tolerance = tolerance;
        p.maxVCycles = maxVCycles;
        p.preSmoothing = preSmoothing;
        p.postSmoothing = postSmoothing;

        return p;
    }
};
static_assert(std::is_trivially_copyable<Fluid2DParams>::value, "Fluid2DParams is pushed to the GPU");

/**
 * @brief The step's inputs: cell-centred width x height row-major float arrays, any of them
 * null when absent. The dimensions are only checked when some pointer is set, and must then
 * equal the state's. Velocities are in cells per unit time, forces in cells per unit time
 * squared, and each pair needs both components.
 **/
struct Fluid2DInputs {
    int width = 0;
    int height = 0;
    const float* sourceDensity = nullptr;
    const float* sourceTemperature = nullptr;
    const float* sourceFuel = nullptr;
    // The velocity the source imposes, by sourceWeight (see fluid2DApplySourceVelocity()).
    const float* sourceVelocityX = nullptr;
    const float* sourceVelocityY = nullptr;
    const float* sourceWeight = nullptr;
    const float* velocityX = nullptr;
    const float* velocityY = nullptr;
    const float* forceX = nullptr;
    const float* forceY = nullptr;
    // Solid where at or above kFluid2DSolidThreshold.
    const float* collision = nullptr;
    // The colliders' velocity; ignored without collision.
    const float* colliderX = nullptr;
    const float* colliderY = nullptr;

    bool any() const
    {
        return sourceDensity || sourceTemperature || sourceFuel || sourceVelocityX || sourceVelocityY || sourceWeight || velocityX
            || velocityY || forceX || forceY || collision || colliderX || colliderY;
    }

    /** @brief Whether the colliders move: collision with both velocity components. */
    bool movingColliders() const
    {
        return collision && colliderX && colliderY;
    }
};

/**
 * @brief A pressure hierarchy and the key it was built for: the grid size, the boundary and the
 * binarised collision mask.
 **/
struct Fluid2DHierarchyCache {
    Fluid2DPressureHierarchy hierarchy;
    bool valid = false;
    int width = 0;
    int height = 0;
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    // 1 where solid, 0 elsewhere.
    std::vector<float> solid;
};

enum Fluid2DHierarchyStatusEnum {
    eFluid2DHierarchyKept,
    eFluid2DHierarchyRebuilt,
    eFluid2DHierarchyCancelled,
};

/**
 * @brief Rebuilds cache->hierarchy unless it already matches the size, the boundary and the set
 * of cells at or above kFluid2DSolidThreshold in collision (may be null). A rebuild also zeroes
 * the hierarchy's pressure. A rebuild that cancel stops leaves the cache invalid, so the next
 * call builds it again. Both step drivers use this one rule.
 **/
Fluid2DHierarchyStatusEnum fluid2DEnsureHierarchy(Fluid2DHierarchyCache* cache,
                                                  int width,
                                                  int height,
                                                  Fluid2DBoundaryEnum boundary,
                                                  const float* collision,
                                                  RenderCancellation& cancel);

/**
 * @brief Steps a Fluid2DGrid. It owns the pressure hierarchy and the last pressure, which warm
 * starts the next solve; the hierarchy is rebuilt only when the grid size, the boundary or the
 * set of solid cells changes. One solver per simulation, not safe to call concurrently.
 **/
class Fluid2DSolver {
public:
    Fluid2DSolver() { }

    /**
     * @brief Advances state by dt in params.substeps equal substeps. Each runs: inject sources,
     * combustion, source velocity, velocity input, force input, collision, buoyancy, vorticity
     * confinement, turbulence, wind, dissipation and cooling, project, advect, collision again
     * so solids are clean after advection. With moving colliders the collision also runs right
     * before the projection, which then keeps their faces' velocity; the projection leaves the
     * combustion's expansion as divergence.
     *
     * The work happens on a copy of state that replaces it only once every substep has run, so
     * a cancelled step (returns false) or a mismatched input size leaves state exactly as it
     * was; the cost is one grid copy per step. Rows are banded over the global thread pool, at
     * most maxThreads at once.
     **/
    bool step(Fluid2DGrid* state,
              const Fluid2DInputs& inputs,
              const Fluid2DParams& params,
              float dt,
              RenderCancellation& cancel,
              int maxThreads);

    /** @brief The last substep's pressure solve; default-constructed before any step. */
    const Fluid2DPressureResult& lastPressure() const { return _lastPressure; }

    /** @brief Drops the hierarchy and the warm start, as after a reset. */
    void reset();

private:
    Fluid2DHierarchyCache _cache;
    Fluid2DPressureResult _lastPressure;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DSolver_h

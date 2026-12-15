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

#include "Global/Macros.h"

#include "Engine/Nodes/Fluid/Fluid2DSolver.h"

#include <algorithm>
#include <cstddef>

NATRON_NAMESPACE_ENTER

void
Fluid2DSolver::reset()
{
    _cache = Fluid2DHierarchyCache();
    _lastPressure = Fluid2DPressureResult();
}

Fluid2DHierarchyStatusEnum
fluid2DEnsureHierarchy(Fluid2DHierarchyCache* cache,
                       int width,
                       int height,
                       Fluid2DBoundaryEnum boundary,
                       const float* collision,
                       RenderCancellation& cancel)
{
    const std::size_t count = (std::size_t)width * (std::size_t)height;
    std::vector<float> solid(count, 0.f);
    if (collision) {
        for (std::size_t i = 0; i < count; ++i) {
            solid[i] = (collision[i] >= kFluid2DSolidThreshold) ? 1.f : 0.f;
        }
    }
    if (cache->valid && (cache->width == width) && (cache->height == height) && (cache->boundary == boundary) && (cache->solid == solid)) {
        return eFluid2DHierarchyKept;
    }
    cache->valid = false;
    if (!fluid2DBuildPressureHierarchy(width, height, boundary, collision ? solid.data() : nullptr, &cache->hierarchy, &cancel)) {
        return eFluid2DHierarchyCancelled;
    }
    cache->valid = true;
    cache->width = width;
    cache->height = height;
    cache->boundary = boundary;
    cache->solid.swap(solid);

    return eFluid2DHierarchyRebuilt;
}

bool
Fluid2DSolver::step(Fluid2DGrid* state,
                    const Fluid2DInputs& inputs,
                    const Fluid2DParams& params,
                    float dt,
                    RenderCancellation& cancel,
                    int maxThreads)
{
    if ((state->width <= 0) || (state->height <= 0)) {
        return true;
    }
    if (inputs.any() && ((inputs.width != state->width) || (inputs.height != state->height))) {
        return false;
    }
    if (cancel.check()) {
        return false;
    }

    if (fluid2DEnsureHierarchy(&_cache, state->width, state->height, params.boundary, inputs.collision, cancel) == eFluid2DHierarchyCancelled) {
        return false;
    }

    const int substeps = std::max(1, params.substeps);
    const float subDt = dt / (float)substeps;
    const Fluid2DPressureParams pressureParams = params.pressureParams();
    const Fluid2DAdvectParams advectParams = params.advectParams(subDt);
    Fluid2DGrid work = *state;
    Fluid2DPressureResult pressure = _lastPressure;
    for (int s = 0; s < substeps; ++s) {
        const Fluid2DForceParams force = params.forceParams(subDt, params.turbulenceTime + subDt * (float)s);
        if (!fluid2DInjectSources(&work, inputs.sourceDensity, inputs.sourceTemperature, inputs.collision, cancel, maxThreads) || !fluid2DApplyVelocityInput(&work, inputs.velocityX, inputs.velocityY, force, cancel, maxThreads) || !fluid2DApplyCollision(&work, inputs.collision, cancel, maxThreads) || !fluid2DApplyBuoyancy(&work, force, cancel, maxThreads) || !fluid2DApplyVorticityConfinement(&work, force, cancel, maxThreads) || !fluid2DApplyTurbulence(&work, force, cancel, maxThreads) || !fluid2DApplyDissipation(&work, force, cancel, maxThreads) || !fluid2DProjectWithHierarchy(&work, &_cache.hierarchy, pressureParams, cancel, maxThreads, &pressure) || !fluid2DAdvect(&work, advectParams, cancel, maxThreads) || !fluid2DApplyCollision(&work, inputs.collision, cancel, maxThreads)) {
            return false;
        }
    }
    *state = std::move(work);
    _lastPressure = pressure;

    return true;
}

NATRON_NAMESPACE_EXIT

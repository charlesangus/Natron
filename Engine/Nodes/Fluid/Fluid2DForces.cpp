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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Fluid/Fluid2DForces.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

#include "Engine/Nodes/Particles/ParticleNoiseField.h"

NATRON_NAMESPACE_ENTER

namespace {
// Runs fn(j) for every row of a field, banded over the pool. Rows only read buffers no row
// writes and write their own row, so bands never race.
void
forRows(int rows,
        int maxThreads,
        RenderCancellation& cancel,
        const std::function<void(int)>& fn)
{
    const int bands = std::max(1, std::min(rows, std::max(1, maxThreads) * 4));
    parallelForCancellable(bands, maxThreads, cancel, [&](int band) {
        const int j0 = (int)((long long)rows * band / bands);
        const int j1 = (int)((long long)rows * (band + 1) / bands);
        for (int j = j0; j < j1; ++j) {
            if (cancel.check()) {
                return;
            }
            fn(j);
        }
    });
}

// out(i, j) = fn(i, j, in(i, j)) over an nx x ny field; false when cancel fired.
template <typename Fn>
bool
mapField(const std::vector<float>& in,
         std::vector<float>& out,
         int nx,
         int ny,
         RenderCancellation& cancel,
         int maxThreads,
         const Fn& fn)
{
    out.resize(in.size());
    forRows(ny, maxThreads, cancel, [&](int j) {
        for (int i = 0; i < nx; ++i) {
            const std::size_t k = (std::size_t)j * nx + i;
            out[k] = fn(i, j, in[k]);
        }
    });

    return !cancel.check();
}

bool
isSolid(const float* collision,
        int w,
        int i,
        int j)
{
    return collision && (collision[(std::size_t)j * w + i] >= kFluid2DSolidThreshold);
}

// Mean of the two cells either side of u face (i, j); a face on the domain edge has one.
float
cellsToU(const float* cells,
         int w,
         int i,
         int j)
{
    const float* row = cells + (std::size_t)j * w;
    if (i <= 0) {
        return row[0];
    }
    if (i >= w) {
        return row[w - 1];
    }

    return .5f * (row[i - 1] + row[i]);
}

// Mean of the two cells either side of v face (i, j).
float
cellsToV(const float* cells,
         int w,
         int h,
         int i,
         int j)
{
    if (j <= 0) {
        return cells[i];
    }
    if (j >= h) {
        return cells[(std::size_t)(h - 1) * w + i];
    }

    return .5f * (cells[(std::size_t)(j - 1) * w + i] + cells[(std::size_t)j * w + i]);
}

bool
uWall(const Fluid2DForceParams& p,
      int w,
      int i)
{
    return (p.boundary == eFluid2DBoundaryClosed) && ((i == 0) || (i == w));
}

bool
vWall(const Fluid2DForceParams& p,
      int h,
      int j)
{
    return (p.boundary == eFluid2DBoundaryClosed) && ((j == 0) || (j == h));
}

bool
nothingToDo(const Fluid2DGrid* grid)
{
    return (grid->width <= 0) || (grid->height <= 0);
}

// Applies a force that changes the u and v faces: du(i, j) and dv(i, j) give what to add.
template <typename DU, typename DV>
bool
addToFaces(Fluid2DGrid* grid,
           const Fluid2DForceParams& params,
           RenderCancellation& cancel,
           int maxThreads,
           const DU& du,
           const DV& dv)
{
    const int w = grid->width;
    const int h = grid->height;
    std::vector<float> newU, newV;
    if (!mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int j, float cur) {
            return uWall(params, w, i) ? cur : cur + du(i, j);
        })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
               return vWall(params, h, j) ? cur : cur + dv(i, j);
           })) {
        return false;
    }
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
}

float
absVorticity(const std::vector<float>& omega,
             int w,
             int h,
             int i,
             int j)
{
    i = std::min(std::max(i, 0), w - 1);
    j = std::min(std::max(j, 0), h - 1);

    return std::fabs(omega[(std::size_t)j * w + i]);
}

// The confinement acceleration of cell (i, j), before the strength and dt are applied.
void
confinementDirection(const std::vector<float>& omega,
                     int w,
                     int h,
                     int i,
                     int j,
                     float* fx,
                     float* fy)
{
    const float gx = .5f * (absVorticity(omega, w, h, i + 1, j) - absVorticity(omega, w, h, i - 1, j));
    const float gy = .5f * (absVorticity(omega, w, h, i, j + 1) - absVorticity(omega, w, h, i, j - 1));
    const float len = std::sqrt(gx * gx + gy * gy);
    const float inv = (len > 1e-9f) ? 1.f / len : 0.f;
    const float o = omega[(std::size_t)j * w + i];
    *fx = gy * inv * o;
    *fy = -gx * inv * o;
}
} // anonymous namespace

bool
fluid2DInjectSources(Fluid2DGrid* grid,
                     const float* sourceDensity,
                     const float* sourceTemperature,
                     const float* sourceFuel,
                     const float* collision,
                     const Fluid2DForceParams& params,
                     RenderCancellation& cancel,
                     int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const auto inject = [&](std::vector<float>& field,
                            const float* source,
                            Fluid2DSourceModeEnum mode,
                            float scale,
                            std::vector<float>& out) {
        if (!source) {
            return true;
        }
        const float gain = scale * ((mode == eFluid2DSourceAdd) ? params.dt : 1.f);

        return mapField(field, out, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
            if (isSolid(collision, w, i, j)) {
                return cur;
            }
            const float src = source[(std::size_t)j * w + i];
            if (mode == eFluid2DSourceAdd) {
                return cur + gain * src;
            }
            if (mode == eFluid2DSourceReplace) {
                return (src > 0.f) ? gain * src : cur;
            }

            return std::max(cur, gain * src);
        });
    };
    std::vector<float> newDensity, newTemperature, newFuel;
    if (!inject(grid->density, sourceDensity, params.densitySourceMode, params.densitySourceScale, newDensity)
        || !inject(grid->temperature, sourceTemperature, params.temperatureSourceMode, params.temperatureSourceScale, newTemperature)
        || !inject(grid->fuel, sourceFuel, params.fuelSourceMode, params.fuelSourceScale, newFuel)) {
        return false;
    }
    if (sourceDensity) {
        grid->density.swap(newDensity);
    }
    if (sourceTemperature) {
        grid->temperature.swap(newTemperature);
    }
    if (sourceFuel) {
        grid->fuel.swap(newFuel);
    }

    return true;
}

bool
fluid2DInjectSources(Fluid2DGrid* grid,
                     const float* sourceDensity,
                     const float* sourceTemperature,
                     const float* collision,
                     RenderCancellation& cancel,
                     int maxThreads)
{
    return fluid2DInjectSources(grid, sourceDensity, sourceTemperature, nullptr, collision, Fluid2DForceParams(), cancel, maxThreads);
}

bool
fluid2DApplyCombustion(Fluid2DGrid* grid,
                       const Fluid2DForceParams& params,
                       std::vector<float>* divergence,
                       RenderCancellation& cancel,
                       int maxThreads)
{
    if (divergence) {
        divergence->clear();
    }
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const auto anyAbove = [](const std::vector<float>& field) {
        return std::any_of(field.begin(), field.end(), [](float x) { return x > 0.f; });
    };
    const bool burns = (params.burnRate > 0.f) && anyAbove(grid->fuel);
    if (!burns && !anyAbove(grid->flame)) {
        return true;
    }
    const int w = grid->width;
    const int h = grid->height;
    const float burnKeep = std::exp(-params.burnRate * params.dt);
    const float flameKeep = (params.flameLifetime > 0.f) ? std::exp(-params.dt / params.flameLifetime) : 0.f;
    const float invDt = 1.f / params.dt;
    const float ignition = params.ignitionTemperature;
    const std::size_t cells = (std::size_t)w * h;
    std::vector<float> burned(cells, 0.f);
    std::vector<float> newFuel, newTemperature, newDensity, newFlame;
    if (!mapField(grid->fuel, newFuel, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
            const std::size_t k = (std::size_t)j * w + i;
            const bool burning = (params.burnRate > 0.f) && (grid->temperature[k] >= ignition) && (cur > 0.f);
            const float left = cur * burnKeep;
            burned[k] = burning ? cur - left : 0.f;

            return burning ? left : cur;
        })
        || !mapField(grid->temperature, newTemperature, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
               return cur + params.heatOutput * burned[(std::size_t)j * w + i];
           })
        || !mapField(grid->density, newDensity, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
               return cur + params.smokeOutput * burned[(std::size_t)j * w + i];
           })
        || !mapField(grid->flame, newFlame, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
               return std::max(cur * flameKeep, burned[(std::size_t)j * w + i] * invDt);
           })) {
        return false;
    }
    if (divergence && (params.expansion != 0.f)) {
        divergence->resize(cells);
        for (std::size_t k = 0; k < cells; ++k) {
            (*divergence)[k] = params.expansion * (burned[k] * invDt);
        }
    }
    grid->fuel.swap(newFuel);
    grid->temperature.swap(newTemperature);
    grid->density.swap(newDensity);
    grid->flame.swap(newFlame);

    return true;
} // fluid2DApplyCombustion

bool
fluid2DApplySourceVelocity(Fluid2DGrid* grid,
                           const float* velocityX,
                           const float* velocityY,
                           const float* weight,
                           const Fluid2DForceParams& params,
                           RenderCancellation& cancel,
                           int maxThreads)
{
    if (nothingToDo(grid) || !velocityX || !velocityY || !weight) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const auto clamp01 = [](float x) {
        return std::min(std::max(x, 0.f), 1.f);
    };
    std::vector<float> newU, newV;
    if (!mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int j, float cur) {
            if (uWall(params, w, i)) {
                return cur;
            }
            const float a = clamp01(cellsToU(weight, w, i, j));

            return cur + a * (cellsToU(velocityX, w, i, j) - cur);
        })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
               if (vWall(params, h, j)) {
                   return cur;
               }
               const float a = clamp01(cellsToV(weight, w, h, i, j));

               return cur + a * (cellsToV(velocityY, w, h, i, j) - cur);
           })) {
        return false;
    }
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
} // fluid2DApplySourceVelocity

bool
fluid2DApplyWind(Fluid2DGrid* grid,
                 const Fluid2DForceParams& params,
                 RenderCancellation& cancel,
                 int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    if (!(params.windStrength > 0.f)) {
        return true;
    }
    const int w = grid->width;
    const int h = grid->height;
    const float keep = std::exp(-params.windStrength * params.dt);
    std::vector<float> newU, newV;
    if (!mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int, float cur) {
            return uWall(params, w, i) ? cur : params.windX + (cur - params.windX) * keep;
        })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int, int j, float cur) {
               return vWall(params, h, j) ? cur : params.windY + (cur - params.windY) * keep;
           })) {
        return false;
    }
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
}

bool
fluid2DApplyVelocityInput(Fluid2DGrid* grid,
                          const float* inputX,
                          const float* inputY,
                          const Fluid2DForceParams& params,
                          RenderCancellation& cancel,
                          int maxThreads)
{
    if (nothingToDo(grid) || !inputX || !inputY) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const bool set = (params.velocityMode == eFluid2DVelocityInputSet);
    const float k = params.velocityScale * (set ? 1.f : params.dt);
    std::vector<float> newU, newV;
    if (!mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int j, float cur) {
            if (uWall(params, w, i)) {
                return cur;
            }
            const float in = k * cellsToU(inputX, w, i, j);

            return set ? in : cur + in;
        })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
               if (vWall(params, h, j)) {
                   return cur;
               }
               const float in = k * cellsToV(inputY, w, h, i, j);

               return set ? in : cur + in;
           })) {
        return false;
    }
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
}

bool
fluid2DApplyCollision(Fluid2DGrid* grid,
                      const float* collision,
                      const float* colliderX,
                      const float* colliderY,
                      RenderCancellation& cancel,
                      int maxThreads)
{
    if (nothingToDo(grid) || !collision) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const bool moving = colliderX && colliderY;
    const auto clearSolid = [&](int i, int j, float cur) {
        return isSolid(collision, w, i, j) ? 0.f : cur;
    };
    // The velocity of the solid cells a face touches: their mean, or the one solid cell's.
    const auto wall = [](bool solidA, bool solidB, float a, float b) {
        if (solidA && solidB) {
            return .5f * (a + b);
        }

        return solidA ? a : b;
    };
    std::vector<float> newDensity, newTemperature, newFuel, newFlame, newU, newV;
    if (!mapField(grid->density, newDensity, w, h, cancel, maxThreads, clearSolid)
        || !mapField(grid->temperature, newTemperature, w, h, cancel, maxThreads, clearSolid)
        || !mapField(grid->fuel, newFuel, w, h, cancel, maxThreads, clearSolid)
        || !mapField(grid->flame, newFlame, w, h, cancel, maxThreads, clearSolid)
        || !mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int j, float cur) {
               const bool behind = (i > 0) && isSolid(collision, w, i - 1, j);
               const bool ahead = (i < w) && isSolid(collision, w, i, j);
               if (!behind && !ahead) {
                   return cur;
               }
               if (!moving || (i == 0) || (i == w)) {
                   return 0.f;
               }
               const float* row = colliderX + (std::size_t)j * w;

               return wall(behind, ahead, row[i - 1], row[i]);
           })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
               const bool below = (j > 0) && isSolid(collision, w, i, j - 1);
               const bool above = (j < h) && isSolid(collision, w, i, j);
               if (!below && !above) {
                   return cur;
               }
               if (!moving || (j == 0) || (j == h)) {
                   return 0.f;
               }

               return wall(below, above, colliderY[(std::size_t)(j - 1) * w + i], colliderY[(std::size_t)j * w + i]);
           })) {
        return false;
    }
    grid->density.swap(newDensity);
    grid->temperature.swap(newTemperature);
    grid->fuel.swap(newFuel);
    grid->flame.swap(newFlame);
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
} // fluid2DApplyCollision

bool
fluid2DApplyCollision(Fluid2DGrid* grid,
                      const float* collision,
                      RenderCancellation& cancel,
                      int maxThreads)
{
    return fluid2DApplyCollision(grid, collision, nullptr, nullptr, cancel, maxThreads);
}

bool
fluid2DApplyBuoyancy(Fluid2DGrid* grid,
                     const Fluid2DForceParams& params,
                     RenderCancellation& cancel,
                     int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    std::vector<float> newV;
    const bool ok = mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
        if (vWall(params, h, j)) {
            return cur;
        }
        const float t = cellsToV(grid->temperature.data(), w, h, i, j);
        const float d = cellsToV(grid->density.data(), w, h, i, j);

        return cur + params.dt * (params.buoyancy * t - params.densityWeight * d);
    });
    if (!ok) {
        return false;
    }
    grid->v.swap(newV);

    return true;
}

bool
fluid2DApplyDissipation(Fluid2DGrid* grid,
                        const Fluid2DForceParams& params,
                        RenderCancellation& cancel,
                        int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const float densityKeep = std::exp(-params.dissipation * params.dt);
    const float temperatureKeep = std::exp(-params.cooling * params.dt);
    std::vector<float> newDensity, newTemperature;
    if (!mapField(grid->density, newDensity, w, h, cancel, maxThreads, [&](int, int, float cur) { return cur * densityKeep; })
        || !mapField(grid->temperature, newTemperature, w, h, cancel, maxThreads, [&](int, int, float cur) { return cur * temperatureKeep; })) {
        return false;
    }
    grid->density.swap(newDensity);
    grid->temperature.swap(newTemperature);

    return true;
}

bool
fluid2DApplyVorticityConfinement(Fluid2DGrid* grid,
                                 const Fluid2DForceParams& params,
                                 RenderCancellation& cancel,
                                 int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const int w = grid->width;
    const int h = grid->height;
    const float* u = grid->u.data();
    const float* v = grid->v.data();
    const int us = grid->uStride();
    const int vs = grid->vStride();

    // Cell-centred velocity, edge cells clamped for the central differences.
    const auto centreV = [&](int i, int j) {
        i = std::min(std::max(i, 0), w - 1);
        j = std::min(std::max(j, 0), h - 1);

        return .5f * (v[(std::size_t)j * vs + i] + v[(std::size_t)(j + 1) * vs + i]);
    };
    const auto centreU = [&](int i, int j) {
        i = std::min(std::max(i, 0), w - 1);
        j = std::min(std::max(j, 0), h - 1);

        return .5f * (u[(std::size_t)j * us + i] + u[(std::size_t)j * us + i + 1]);
    };

    std::vector<float> omega;
    if (!mapField(grid->density, omega, w, h, cancel, maxThreads, [&](int i, int j, float) {
            return .5f * (centreV(i + 1, j) - centreV(i - 1, j)) - .5f * (centreU(i, j + 1) - centreU(i, j - 1));
        })) {
        return false;
    }

    const float k = params.vorticity * params.dt;
    const auto forceX = [&](int i, int j) {
        float fx, fy;
        confinementDirection(omega, w, h, i, j, &fx, &fy);

        return fx;
    };
    const auto forceY = [&](int i, int j) {
        float fx, fy;
        confinementDirection(omega, w, h, i, j, &fx, &fy);

        return fy;
    };

    return addToFaces(grid, params, cancel, maxThreads, [&](int i, int j) {
                          if (i <= 0) {
                              return k * forceX(0, j);
                          }
                          if (i >= w) {
                              return k * forceX(w - 1, j);
                          }

                          return k * .5f * (forceX(i - 1, j) + forceX(i, j)); }, [&](int i, int j) {
                          if (j <= 0) {
                              return k * forceY(i, 0);
                          }
                          if (j >= h) {
                              return k * forceY(i, h - 1);
                          }

                          return k * .5f * (forceY(i, j - 1) + forceY(i, j)); });
}

bool
fluid2DApplyTurbulence(Fluid2DGrid* grid,
                       const Fluid2DForceParams& params,
                       RenderCancellation& cancel,
                       int maxThreads)
{
    if (nothingToDo(grid)) {
        return true;
    }
    if (cancel.check()) {
        return false;
    }
    if (!(params.turbulenceScale > 0.f) || (params.turbulence == 0.f)) {
        return true;
    }

    ParticleNoiseFieldParams noise;
    noise.noise.seed = params.turbulenceSeed;
    noise.field = eParticleNoiseFieldCurl;
    noise.planar = true;
    const double frequency = 1. / (double)params.turbulenceScale;
    noise.frequency = { frequency, frequency, frequency };
    noise.w = params.turbulenceTime;
    const float k = params.turbulence * params.dt;

    return addToFaces(grid, params, cancel, maxThreads, [&](int i, int j) { return k * particleNoiseField(noise, { (double)i, j + .5, 0. })[0]; }, [&](int i, int j) { return k * particleNoiseField(noise, { i + .5, (double)j, 0. })[1]; });
}

NATRON_NAMESPACE_EXIT

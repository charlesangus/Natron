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
                     const float* collision,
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
    std::vector<float> newDensity, newTemperature;
    if (!mapField(grid->density, newDensity, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
            if (!sourceDensity || isSolid(collision, w, i, j)) {
                return cur;
            }

            return std::max(cur, sourceDensity[(std::size_t)j * w + i]);
        })
        || !mapField(grid->temperature, newTemperature, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
               if (!sourceTemperature || isSolid(collision, w, i, j)) {
                   return cur;
               }

               return std::max(cur, sourceTemperature[(std::size_t)j * w + i]);
           })) {
        return false;
    }
    grid->density.swap(newDensity);
    grid->temperature.swap(newTemperature);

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
    std::vector<float> newDensity, newTemperature, newU, newV;
    if (!mapField(grid->density, newDensity, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
            return isSolid(collision, w, i, j) ? 0.f : cur;
        })
        || !mapField(grid->temperature, newTemperature, w, h, cancel, maxThreads, [&](int i, int j, float cur) {
               return isSolid(collision, w, i, j) ? 0.f : cur;
           })
        || !mapField(grid->u, newU, w + 1, h, cancel, maxThreads, [&](int i, int j, float cur) {
               const bool solid = ((i > 0) && isSolid(collision, w, i - 1, j)) || ((i < w) && isSolid(collision, w, i, j));

               return solid ? 0.f : cur;
           })
        || !mapField(grid->v, newV, w, h + 1, cancel, maxThreads, [&](int i, int j, float cur) {
               const bool solid = ((j > 0) && isSolid(collision, w, i, j - 1)) || ((j < h) && isSolid(collision, w, i, j));

               return solid ? 0.f : cur;
           })) {
        return false;
    }
    grid->density.swap(newDensity);
    grid->temperature.swap(newTemperature);
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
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

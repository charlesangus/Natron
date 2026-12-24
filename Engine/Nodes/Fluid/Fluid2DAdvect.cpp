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

#include "Engine/Nodes/Fluid/Fluid2DAdvect.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {
// Samples of a field laid out like Fluid2DGrid's arrays; sample (i, j) sits at grid position
// (i + ox, j + oy).
struct Field {
    const float* data;
    int nx;
    int ny;
    int stride;
    float ox;
    float oy;
};

struct Velocity {
    Field u;
    Field v;
};

// Beyond the edge Padded reads empty space; the others repeat the edge sample.
inline float
fetch(const Field& f,
      bool emptyOutside,
      int ix,
      int iy)
{
    if ((ix < 0) || (ix >= f.nx) || (iy < 0) || (iy >= f.ny)) {
        if (emptyOutside) {
            return 0.f;
        }
        ix = std::min(std::max(ix, 0), f.nx - 1);
        iy = std::min(std::max(iy, 0), f.ny - 1);
    }

    return f.data[(std::size_t)iy * f.stride + ix];
}

// Bilinear sample at grid position (px, py); lo and hi, if given, receive the range of the four taps.
inline float
sample(const Field& f,
       bool emptyOutside,
       float px,
       float py,
       float* lo,
       float* hi)
{
    const float x = px - f.ox;
    const float y = py - f.oy;
    const float fx0 = std::floor(x);
    const float fy0 = std::floor(y);
    const float tx = x - fx0;
    const float ty = y - fy0;
    const int ix = (int)fx0;
    const int iy = (int)fy0;
    const float a = fetch(f, emptyOutside, ix, iy);
    const float b = fetch(f, emptyOutside, ix + 1, iy);
    const float c = fetch(f, emptyOutside, ix, iy + 1);
    const float d = fetch(f, emptyOutside, ix + 1, iy + 1);
    if (lo) {
        *lo = std::min(std::min(a, b), std::min(c, d));
        *hi = std::max(std::max(a, b), std::max(c, d));
    }

    return (a * (1.f - tx) + b * tx) * (1.f - ty) + (c * (1.f - tx) + d * tx) * ty;
}

inline void
traceTo(const Velocity& vel,
        bool emptyOutside,
        float px,
        float py,
        float dt,
        float* qx,
        float* qy)
{
    *qx = px - dt * sample(vel.u, emptyOutside, px, py, nullptr, nullptr);
    *qy = py - dt * sample(vel.v, emptyOutside, px, py, nullptr, nullptr);
}

// Runs fn(j) for every row of a field, banded over the pool. Rows only read the buffers of
// earlier passes and write their own row, so bands never race.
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

struct Context {
    const Velocity* vel;
    Fluid2DAdvectParams params;
    bool emptyOutside;
    RenderCancellation* cancel;
    int maxThreads;
};

bool
advectField(const Context& ctx,
            const Field& src,
            float* dst)
{
    const int nx = src.nx;
    const int ny = src.ny;
    const float dt = ctx.params.dt;
    const bool empty = ctx.emptyOutside;
    const Velocity& vel = *ctx.vel;
    const std::size_t n = (std::size_t)nx * ny;

    // dst is packed with stride nx, as every intermediate is.
    const auto semiLagrangian = [&](const Field& from, float sign, float* out) {
        forRows(ny, ctx.maxThreads, *ctx.cancel, [&](int j) {
            for (int i = 0; i < nx; ++i) {
                float qx, qy;
                traceTo(vel, empty, i + src.ox, j + src.oy, sign * dt, &qx, &qy);
                out[(std::size_t)j * nx + i] = sample(from, empty, qx, qy, nullptr, nullptr);
            }
        });
    };

    if (ctx.params.scheme == eFluid2DAdvectionSemiLagrangian) {
        semiLagrangian(src, 1.f, dst);

        return !ctx.cancel->check();
    }

    std::vector<float> fwd(n);
    semiLagrangian(src, 1.f, fwd.data());
    if (ctx.cancel->check()) {
        return false;
    }
    const Field fwdField = { fwd.data(), nx, ny, nx, src.ox, src.oy };

    if (ctx.params.scheme == eFluid2DAdvectionMacCormack) {
        forRows(ny, ctx.maxThreads, *ctx.cancel, [&](int j) {
            for (int i = 0; i < nx; ++i) {
                const float px = i + src.ox;
                const float py = j + src.oy;
                float qx, qy, bx, by;
                traceTo(vel, empty, px, py, dt, &qx, &qy);
                traceTo(vel, empty, px, py, -dt, &bx, &by);
                float lo, hi;
                sample(src, empty, qx, qy, &lo, &hi);
                const float back = sample(fwdField, empty, bx, by, nullptr, nullptr);
                const float corrected = fwd[(std::size_t)j * nx + i] + 0.5f * (src.data[(std::size_t)j * src.stride + i] - back);
                dst[(std::size_t)j * nx + i] = std::min(std::max(corrected, lo), hi);
            }
        });

        return !ctx.cancel->check();
    }

    std::vector<float> err(n);
    forRows(ny, ctx.maxThreads, *ctx.cancel, [&](int j) {
        for (int i = 0; i < nx; ++i) {
            float bx, by;
            traceTo(vel, empty, i + src.ox, j + src.oy, -dt, &bx, &by);
            const float back = sample(fwdField, empty, bx, by, nullptr, nullptr);
            const float s = src.data[(std::size_t)j * src.stride + i];
            err[(std::size_t)j * nx + i] = s + 0.5f * (s - back);
        }
    });
    if (ctx.cancel->check()) {
        return false;
    }
    const Field errField = { err.data(), nx, ny, nx, src.ox, src.oy };
    forRows(ny, ctx.maxThreads, *ctx.cancel, [&](int j) {
        for (int i = 0; i < nx; ++i) {
            float qx, qy, lo, hi;
            traceTo(vel, empty, i + src.ox, j + src.oy, dt, &qx, &qy);
            sample(src, empty, qx, qy, &lo, &hi);
            const float v = sample(errField, empty, qx, qy, nullptr, nullptr);
            dst[(std::size_t)j * nx + i] = std::min(std::max(v, lo), hi);
        }
    });

    return !ctx.cancel->check();
}
} // anonymous namespace

bool
fluid2DAdvect(Fluid2DGrid* grid,
              const Fluid2DAdvectParams& params,
              RenderCancellation& cancel,
              int maxThreads)
{
    const int w = grid->width;
    const int h = grid->height;
    if ((w <= 0) || (h <= 0) || cancel.check()) {
        return (w <= 0) || (h <= 0);
    }
    const Field density = { grid->density.data(), w, h, grid->cellStride(), .5f, .5f };
    const Field temperature = { grid->temperature.data(), w, h, grid->cellStride(), .5f, .5f };
    const Field fuel = { grid->fuel.data(), w, h, grid->cellStride(), .5f, .5f };
    const Field flame = { grid->flame.data(), w, h, grid->cellStride(), .5f, .5f };
    const Field uField = { grid->u.data(), w + 1, h, grid->uStride(), 0.f, .5f };
    const Field vField = { grid->v.data(), w, h + 1, grid->vStride(), .5f, 0.f };
    const Velocity vel = { uField, vField };

    Context ctx;
    ctx.vel = &vel;
    ctx.params = params;
    ctx.emptyOutside = (params.boundary == eFluid2DBoundaryPadded);
    ctx.cancel = &cancel;
    ctx.maxThreads = maxThreads;

    std::vector<float> newDensity(grid->cellCount());
    std::vector<float> newTemperature(grid->cellCount());
    // An empty field advects to an empty one, so a sim without fire skips the work.
    const auto allZero = [](const std::vector<float>& field) {
        return std::all_of(field.begin(), field.end(), [](float value) { return value == 0.f; });
    };
    const bool withFuel = !allZero(grid->fuel);
    const bool withFlame = !allZero(grid->flame);
    std::vector<float> newFuel(withFuel ? grid->cellCount() : 0);
    std::vector<float> newFlame(withFlame ? grid->cellCount() : 0);
    std::vector<float> newU(grid->uCount());
    std::vector<float> newV(grid->vCount());
    if (!advectField(ctx, density, newDensity.data()) || !advectField(ctx, temperature, newTemperature.data())
        || (withFuel && !advectField(ctx, fuel, newFuel.data())) || (withFlame && !advectField(ctx, flame, newFlame.data()))
        || !advectField(ctx, uField, newU.data()) || !advectField(ctx, vField, newV.data())) {
        return false;
    }

    if (params.boundary == eFluid2DBoundaryClosed) {
        for (int j = 0; j < h; ++j) {
            newU[(std::size_t)j * grid->uStride()] = 0.f;
            newU[(std::size_t)j * grid->uStride() + w] = 0.f;
        }
        for (int i = 0; i < w; ++i) {
            newV[i] = 0.f;
            newV[(std::size_t)h * grid->vStride() + i] = 0.f;
        }
    }
    grid->density.swap(newDensity);
    grid->temperature.swap(newTemperature);
    if (withFuel) {
        grid->fuel.swap(newFuel);
    }
    if (withFlame) {
        grid->flame.swap(newFlame);
    }
    grid->u.swap(newU);
    grid->v.swap(newV);

    return true;
}

NATRON_NAMESPACE_EXIT

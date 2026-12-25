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

#include "Engine/Nodes/Fluid/Fluid2DPressure.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <vector>

#include "Engine/Nodes/Fluid/Fluid2DForces.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kCoarsestSize = 4;
const int kCoarsestSweeps = 32;
// Below this many cells a level runs on the calling thread; banding it costs more than it saves.
const std::size_t kSerialCells = 4096;

inline bool
isSolid(const float* collision,
        int width,
        int i,
        int j)
{
    return collision && (collision[(std::size_t)j * width + i] >= kFluid2DSolidThreshold);
}

inline bool
stopped(RenderCancellation* cancel)
{
    return cancel && cancel->check();
}

// Runs fn(j) for every row, banded over the pool. Every stage writes only its own rows and reads
// either other arrays or cells of the colour it does not write, so bands never race.
void
forRows(int rows,
        std::size_t cells,
        int maxThreads,
        RenderCancellation& cancel,
        const std::function<void(int)>& fn)
{
    const int threads = (cells < kSerialCells) ? 1 : std::max(1, maxThreads);
    const int bands = std::max(1, std::min(rows, threads * 4));
    parallelForCancellable(bands, threads, cancel, [&](int band) {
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

std::size_t
cellCount(const Fluid2DPressureLevel& level)
{
    return (std::size_t)level.width * (std::size_t)level.height;
}

// The coarse cells a fine cell interpolates from along one axis, with their bilinear weights.
// A tap beyond the near or far end of the coarse grid reads the edge cell scaled by edge[0] or
// edge[1] (Fluid2DPressureLevel::edgeTapX).
struct Taps {
    int c[2];
    float w[2];
};

inline Taps
taps1D(int f,
       bool halved,
       int coarseCount,
       const float edge[2])
{
    Taps t;
    if (!halved) {
        t.c[0] = f;
        t.c[1] = f;
        t.w[0] = 1.f;
        t.w[1] = 0.f;

        return t;
    }
    const int h = f >> 1;
    if (f & 1) {
        t.c[0] = h;
        t.w[0] = .75f;
        t.c[1] = h + 1;
        t.w[1] = .25f;
    } else {
        t.c[0] = h - 1;
        t.w[0] = .25f;
        t.c[1] = h;
        t.w[1] = .75f;
    }
    for (int k = 0; k < 2; ++k) {
        if (t.c[k] < 0) {
            t.c[k] = 0;
            t.w[k] *= edge[0];
        } else if (t.c[k] >= coarseCount) {
            t.c[k] = coarseCount - 1;
            t.w[k] *= edge[1];
        }
    }

    return t;
}

inline float
tapWeight(const Taps& t,
          int c)
{
    return ((t.c[0] == c) ? t.w[0] : 0.f) + ((t.c[1] == c) ? t.w[1] : 0.f);
}

// sum over the faces of cell (i, j) of w * (p(i, j) - p(n)), p beyond the level being 0.
inline float
applyOperator(const Fluid2DPressureLevel& level,
              const float* p,
              int i,
              int j)
{
    const int w = level.width;
    const std::size_t k = (std::size_t)j * w + i;
    const float* const fx = level.faceX.data() + (std::size_t)j * level.faceXStride();
    const float* const fyB = level.faceY.data() + (std::size_t)j * level.faceYStride();
    const float* const fyT = fyB + level.faceYStride();
    const float pc = p[k];
    const float pl = (i > 0) ? p[k - 1] : 0.f;
    const float pr = (i + 1 < w) ? p[k + 1] : 0.f;
    const float pb = (j > 0) ? p[k - w] : 0.f;
    const float pt = (j + 1 < level.height) ? p[k + w] : 0.f;

    return fx[i] * (pc - pl) + fx[i + 1] * (pc - pr) + fyB[i] * (pc - pb) + fyT[i] * (pc - pt);
}

// Rebuilds the inverse diagonal from the couplings and walls off every face of a cell that is
// not active, so an inactive cell never acts as a p = 0 neighbour.
void
finalizeLevel(Fluid2DPressureLevel* level,
              const std::vector<char>& seed,
              RenderCancellation* cancel)
{
    const int w = level->width;
    const int h = level->height;
    const int sx = level->faceXStride();
    const int sy = level->faceYStride();
    std::vector<char> active(cellCount(*level), 0);
    for (int j = 0; j < h; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            const float sum = level->faceX[(std::size_t)j * sx + i] + level->faceX[(std::size_t)j * sx + i + 1]
                + level->faceY[(std::size_t)j * sy + i] + level->faceY[(std::size_t)(j + 1) * sy + i];
            active[k] = seed[k] && (sum > 0.f);
        }
    }
    for (int j = 0; j < h; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i < w; ++i) {
            if (active[(std::size_t)j * w + i]) {
                continue;
            }
            level->faceX[(std::size_t)j * sx + i] = 0.f;
            level->faceX[(std::size_t)j * sx + i + 1] = 0.f;
            level->faceY[(std::size_t)j * sy + i] = 0.f;
            level->faceY[(std::size_t)(j + 1) * sy + i] = 0.f;
        }
    }
    level->invDiagonal.assign(cellCount(*level), 0.f);
    for (int j = 0; j < h; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            const float sum = level->faceX[(std::size_t)j * sx + i] + level->faceX[(std::size_t)j * sx + i + 1]
                + level->faceY[(std::size_t)j * sy + i] + level->faceY[(std::size_t)(j + 1) * sy + i];
            if (active[k] && (sum > 0.f)) {
                level->invDiagonal[k] = 1.f / sum;
            }
        }
    }
    level->correction.assign(cellCount(*level), 0.f);
    level->residual.assign(cellCount(*level), 0.f);
}

void
buildFinest(int width,
            int height,
            Fluid2DBoundaryEnum boundary,
            const float* collision,
            Fluid2DPressureLevel* level,
            RenderCancellation* cancel)
{
    // p = 0 on the edge, half a cell from the centre, doubles the coupling.
    const float edge = (boundary == eFluid2DBoundaryClosed) ? 0.f : 2.f;
    level->width = width;
    level->height = height;
    level->halvedX = false;
    level->halvedY = false;
    const int sx = level->faceXStride();
    const int sy = level->faceYStride();
    level->faceX.assign((std::size_t)sx * height, 0.f);
    level->faceY.assign((std::size_t)sy * (height + 1), 0.f);
    std::vector<char> seed(cellCount(*level), 0);
    for (int j = 0; j < height; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i < width; ++i) {
            seed[(std::size_t)j * width + i] = !isSolid(collision, width, i, j);
        }
    }
    for (int j = 0; j < height; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i <= width; ++i) {
            const bool left = (i > 0) && seed[(std::size_t)j * width + i - 1];
            const bool right = (i < width) && seed[(std::size_t)j * width + i];
            float c = 0.f;
            if ((i == 0) || (i == width)) {
                c = (left || right) ? edge : 0.f;
            } else if (left && right) {
                c = 1.f;
            }
            level->faceX[(std::size_t)j * sx + i] = c;
        }
    }
    for (int j = 0; j <= height; ++j) {
        if (stopped(cancel)) {
            return;
        }
        for (int i = 0; i < width; ++i) {
            const bool below = (j > 0) && seed[(std::size_t)(j - 1) * width + i];
            const bool above = (j < height) && seed[(std::size_t)j * width + i];
            float c = 0.f;
            if ((j == 0) || (j == height)) {
                c = (below || above) ? edge : 0.f;
            } else if (below && above) {
                c = 1.f;
            }
            level->faceY[(std::size_t)j * sy + i] = c;
        }
    }
    finalizeLevel(level, seed, cancel);
}

// A coarse axis keeps the cells whose centre lies inside the domain, so the last centre is at
// most one cell from the far edge and the boundary condition there stays where the fine one is.
int
coarseCount(int extent,
            double spacing)
{
    return std::max(1, (int)std::ceil(extent / spacing - .5));
}

// Distance from the centre of the last of count cells to the far domain edge, in finest cells,
// floored so that a centre almost on the edge pins its cell without an unbounded coupling.
double
farEdgeDistance(int count,
                double spacing,
                int extent)
{
    return std::max(extent - (count - .5) * spacing, .25 * spacing);
}

// Where a tap beyond the far end lands: on a wall, the edge cell's value, so constants stay
// constant; at a Dirichlet edge, the line through the edge cell and 0 on the edge.
float
farEdgeTap(Fluid2DBoundaryEnum boundary,
           int count,
           double spacing,
           int extent)
{
    if (boundary == eFluid2DBoundaryClosed) {
        return 1.f;
    }
    const double d = farEdgeDistance(count, spacing, extent);

    return (float)((d - spacing) / d);
}

// Rediscretises fine on a grid halved along the chosen axes: a coarse face takes the mean of the
// fine faces it covers, scaled by (fine spacing / coarse spacing)^2 across it; a far-edge face
// by the ratio of spacing times distance to the edge instead. spacing is the fine level's, in
// finest cells, and extent the finest size.
void
coarsen(const Fluid2DPressureLevel& fine,
        Fluid2DBoundaryEnum boundary,
        bool halveX,
        bool halveY,
        const double spacing[2],
        const int extent[2],
        Fluid2DPressureLevel* coarse,
        RenderCancellation* cancel)
{
    const int fw = fine.width;
    const int fh = fine.height;
    const int w = halveX ? coarseCount(extent[0], 2. * spacing[0]) : fw;
    const int h = halveY ? coarseCount(extent[1], 2. * spacing[1]) : fh;
    coarse->width = w;
    coarse->height = h;
    coarse->halvedX = halveX;
    coarse->halvedY = halveY;
    const float nearTap = (boundary == eFluid2DBoundaryClosed) ? 1.f : -1.f;
    coarse->edgeTapX[0] = nearTap;
    coarse->edgeTapX[1] = halveX ? farEdgeTap(boundary, w, 2. * spacing[0], extent[0]) : 1.f;
    coarse->edgeTapY[0] = nearTap;
    coarse->edgeTapY[1] = halveY ? farEdgeTap(boundary, h, 2. * spacing[1], extent[1]) : 1.f;
    const int sx = coarse->faceXStride();
    const int sy = coarse->faceYStride();
    coarse->faceX.assign((std::size_t)sx * h, 0.f);
    coarse->faceY.assign((std::size_t)sy * (h + 1), 0.f);

    const float scaleX = halveX ? .25f : 1.f;
    const float scaleY = halveY ? .25f : 1.f;
    const float farX = halveX ? (float)((spacing[0] * farEdgeDistance(fw, spacing[0], extent[0]))
                                        / (2. * spacing[0] * farEdgeDistance(w, 2. * spacing[0], extent[0])))
                              : 1.f;
    const float farY = halveY ? (float)((spacing[1] * farEdgeDistance(fh, spacing[1], extent[1]))
                                        / (2. * spacing[1] * farEdgeDistance(h, 2. * spacing[1], extent[1])))
                              : 1.f;
    for (int j = 0; j < h; ++j) {
        if (stopped(cancel)) {
            return;
        }
        const int r0 = halveY ? 2 * j : j;
        const int r1 = (halveY && (r0 + 1 < fh)) ? r0 + 1 : r0;
        for (int i = 0; i <= w; ++i) {
            const int fi = halveX ? ((i == w) ? fw : 2 * i) : i;
            const float a = fine.faceX[(std::size_t)r0 * fine.faceXStride() + fi];
            const float b = fine.faceX[(std::size_t)r1 * fine.faceXStride() + fi];
            coarse->faceX[(std::size_t)j * sx + i] = .5f * (a + b) * ((i == w) ? farX : scaleX);
        }
    }
    for (int j = 0; j <= h; ++j) {
        if (stopped(cancel)) {
            return;
        }
        const int fj = halveY ? ((j == h) ? fh : 2 * j) : j;
        for (int i = 0; i < w; ++i) {
            const int c0 = halveX ? 2 * i : i;
            const int c1 = (halveX && (c0 + 1 < fw)) ? c0 + 1 : c0;
            const float a = fine.faceY[(std::size_t)fj * fine.faceYStride() + c0];
            const float b = fine.faceY[(std::size_t)fj * fine.faceYStride() + c1];
            coarse->faceY[(std::size_t)j * sy + i] = .5f * (a + b) * ((j == h) ? farY : scaleY);
        }
    }

    std::vector<char> seed(cellCount(*coarse), 0);
    for (int fj = 0; fj < fh; ++fj) {
        if (stopped(cancel)) {
            return;
        }
        for (int fi = 0; fi < fw; ++fi) {
            if (fine.invDiagonal[(std::size_t)fj * fw + fi] > 0.f) {
                const int ci = halveX ? std::min(fi / 2, w - 1) : fi;
                const int cj = halveY ? std::min(fj / 2, h - 1) : fj;
                seed[(std::size_t)cj * w + ci] = 1;
            }
        }
    }
    finalizeLevel(coarse, seed, cancel);
    coarse->rhs.assign(cellCount(*coarse), 0.f);
}

void
buildProlongNorm(Fluid2DPressureLevel* fine,
                 const Fluid2DPressureLevel& coarse,
                 RenderCancellation* cancel)
{
    const int fw = fine->width;
    fine->prolongNorm.assign(cellCount(*fine), 0.f);
    for (int j = 0; j < fine->height; ++j) {
        if (stopped(cancel)) {
            return;
        }
        const Taps ty = taps1D(j, coarse.halvedY, coarse.height, coarse.edgeTapY);
        for (int i = 0; i < fw; ++i) {
            if (fine->invDiagonal[(std::size_t)j * fw + i] == 0.f) {
                continue;
            }
            const Taps tx = taps1D(i, coarse.halvedX, coarse.width, coarse.edgeTapX);
            float full = 0.f;
            float kept = 0.f;
            for (int b = 0; b < 2; ++b) {
                for (int a = 0; a < 2; ++a) {
                    const float wt = std::abs(tx.w[a] * ty.w[b]);
                    full += wt;
                    if (coarse.invDiagonal[(std::size_t)ty.c[b] * coarse.width + tx.c[a]] > 0.f) {
                        kept += wt;
                    }
                }
            }
            if (kept > 0.f) {
                fine->prolongNorm[(std::size_t)j * fw + i] = full / kept;
            }
        }
    }
}

// The solve's stages, each one pass over a level that a compute kernel can mirror.

void
fillZero(float* x,
         int width,
         int height,
         int maxThreads,
         RenderCancellation& cancel)
{
    forRows(height, (std::size_t)width * height, maxThreads, cancel, [&](int j) {
        std::fill(x + (std::size_t)j * width, x + (std::size_t)(j + 1) * width, 0.f);
    });
}

// One red/black Gauss-Seidel half-sweep of A x = b over the cells of one colour.
void
smoothColour(const Fluid2DPressureLevel& level,
             float* x,
             const float* b,
             int colour,
             int maxThreads,
             RenderCancellation& cancel)
{
    const int w = level.width;
    const int h = level.height;
    const float* const invD = level.invDiagonal.data();
    const int sx = level.faceXStride();
    const int sy = level.faceYStride();
    forRows(h, cellCount(level), maxThreads, cancel, [&](int j) {
        const float* const fx = level.faceX.data() + (std::size_t)j * sx;
        const float* const fyB = level.faceY.data() + (std::size_t)j * sy;
        const float* const fyT = fyB + sy;
        for (int i = (j + colour) & 1; i < w; i += 2) {
            const std::size_t k = (std::size_t)j * w + i;
            if (invD[k] == 0.f) {
                continue;
            }
            float s = b[k];
            if (i > 0) {
                s += fx[i] * x[k - 1];
            }
            if (i + 1 < w) {
                s += fx[i + 1] * x[k + 1];
            }
            if (j > 0) {
                s += fyB[i] * x[k - w];
            }
            if (j + 1 < h) {
                s += fyT[i] * x[k + w];
            }
            x[k] = s * invD[k];
        }
    });
}

// Sweep pairs red then black, or black then red when reversed: a colour's half-sweep is its own
// adjoint, so reversed post-smoothing makes the V-cycle a symmetric preconditioner.
bool
smooth(const Fluid2DPressureLevel& level,
       float* x,
       const float* b,
       int pairs,
       bool reversed,
       int maxThreads,
       RenderCancellation& cancel)
{
    const int first = reversed ? 1 : 0;
    for (int n = 0; n < pairs; ++n) {
        smoothColour(level, x, b, first, maxThreads, cancel);
        smoothColour(level, x, b, 1 - first, maxThreads, cancel);
        if (cancel.check()) {
            return false;
        }
    }

    return true;
}

inline float
maxAbs(float m,
       float v)
{
    // NaN must survive the max, so that it never reads as converged.
    const float a = std::abs(v);

    return ((a > m) || std::isnan(a)) ? a : m;
}

float
reduceMax(const std::vector<float>& rowMax)
{
    float m = 0.f;
    for (float v : rowMax) {
        m = maxAbs(m, v);
    }

    return m;
}

// r = b - A x, 0 outside the solve; rowMax, when given, receives each row's max |r|.
void
computeResidual(const Fluid2DPressureLevel& level,
                const float* x,
                const float* b,
                float* r,
                float* rowMax,
                int maxThreads,
                RenderCancellation& cancel)
{
    const int w = level.width;
    const float* const invD = level.invDiagonal.data();
    forRows(level.height, cellCount(level), maxThreads, cancel, [&](int j) {
        float m = 0.f;
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            float v = 0.f;
            if (invD[k] != 0.f) {
                v = b[k] - applyOperator(level, x, i, j);
                m = maxAbs(m, v);
            }
            r[k] = v;
        }
        if (rowMax) {
            rowMax[j] = m;
        }
    });
}

// Full weighting, the transpose of prolongateAndCorrect(): coarse rhs = scale * P^T (fine
// residual), scale being the inverse of the number of fine cells per coarse cell.
void
restrictResidual(const Fluid2DPressureLevel& fine,
                 Fluid2DPressureLevel* coarse,
                 int maxThreads,
                 RenderCancellation& cancel)
{
    const int w = coarse->width;
    const int fw = fine.width;
    const int fh = fine.height;
    const bool hx = coarse->halvedX;
    const bool hy = coarse->halvedY;
    const float scale = (hx ? .5f : 1.f) * (hy ? .5f : 1.f);
    const float* const r = fine.residual.data();
    const float* const norm = fine.prolongNorm.data();
    forRows(coarse->height, cellCount(*coarse), maxThreads, cancel, [&](int j) {
        const int fy0 = hy ? std::max(2 * j - 1, 0) : j;
        const int fy1 = hy ? std::min(2 * j + 2, fh - 1) : j;
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            if (coarse->invDiagonal[k] == 0.f) {
                coarse->rhs[k] = 0.f;
                continue;
            }
            const int fx0 = hx ? std::max(2 * i - 1, 0) : i;
            const int fx1 = hx ? std::min(2 * i + 2, fw - 1) : i;
            float sum = 0.f;
            for (int fy = fy0; fy <= fy1; ++fy) {
                const float wy = tapWeight(taps1D(fy, hy, coarse->height, coarse->edgeTapY), j);
                if (wy == 0.f) {
                    continue;
                }
                for (int fx = fx0; fx <= fx1; ++fx) {
                    const std::size_t fk = (std::size_t)fy * fw + fx;
                    const float wx = tapWeight(taps1D(fx, hx, w, coarse->edgeTapX), i);
                    sum += wx * wy * norm[fk] * r[fk];
                }
            }
            coarse->rhs[k] = scale * sum;
        }
    });
}

// x += P (coarse correction), P being bilinear prolongation.
void
prolongateAndCorrect(const Fluid2DPressureLevel& fine,
                     float* x,
                     const Fluid2DPressureLevel& coarse,
                     int maxThreads,
                     RenderCancellation& cancel)
{
    const int fw = fine.width;
    const int cw = coarse.width;
    const float* const e = coarse.correction.data();
    const float* const norm = fine.prolongNorm.data();
    forRows(fine.height, cellCount(fine), maxThreads, cancel, [&](int j) {
        const Taps ty = taps1D(j, coarse.halvedY, coarse.height, coarse.edgeTapY);
        for (int i = 0; i < fw; ++i) {
            const std::size_t k = (std::size_t)j * fw + i;
            if (norm[k] == 0.f) {
                continue;
            }
            const Taps tx = taps1D(i, coarse.halvedX, cw, coarse.edgeTapX);
            float sum = 0.f;
            for (int b = 0; b < 2; ++b) {
                const float* const row = e + (std::size_t)ty.c[b] * cw;
                sum += ty.w[b] * (tx.w[0] * row[tx.c[0]] + tx.w[1] * row[tx.c[1]]);
            }
            x[k] += norm[k] * sum;
        }
    });
}

// x = M b: one V-cycle from x = 0.
bool
vCycle(Fluid2DPressureHierarchy* hierarchy,
       std::size_t l,
       const float* b,
       float* x,
       const Fluid2DPressureParams& params,
       int maxThreads,
       RenderCancellation& cancel)
{
    Fluid2DPressureLevel& level = hierarchy->levels[l];
    fillZero(x, level.width, level.height, maxThreads, cancel);
    if (l + 1 == hierarchy->levels.size()) {
        // An odd palindrome of half-sweeps, so that the coarsest solve stays symmetric.
        if (!smooth(level, x, b, kCoarsestSweeps, false, maxThreads, cancel)) {
            return false;
        }
        smoothColour(level, x, b, 0, maxThreads, cancel);

        return !cancel.check();
    }
    if (!smooth(level, x, b, params.preSmoothing, false, maxThreads, cancel)) {
        return false;
    }
    computeResidual(level, x, b, level.residual.data(), nullptr, maxThreads, cancel);
    Fluid2DPressureLevel& coarse = hierarchy->levels[l + 1];
    restrictResidual(level, &coarse, maxThreads, cancel);
    if (cancel.check() || !vCycle(hierarchy, l + 1, coarse.rhs.data(), coarse.correction.data(), params, maxThreads, cancel)) {
        return false;
    }
    prolongateAndCorrect(level, x, coarse, maxThreads, cancel);
    if (cancel.check()) {
        return false;
    }

    return smooth(level, x, b, params.postSmoothing, true, maxThreads, cancel);
}

// The sum over the finest cells of a[k] * b[k], in double, rows summed in order so the result
// does not depend on the banding.
double
dot(const Fluid2DPressureLevel& level,
    const float* a,
    const float* b,
    int maxThreads,
    RenderCancellation& cancel)
{
    const int w = level.width;
    std::vector<double> rows(level.height, 0.);
    forRows(level.height, cellCount(level), maxThreads, cancel, [&](int j) {
        double s = 0.;
        for (std::size_t k = (std::size_t)j * w; k < (std::size_t)(j + 1) * w; ++k) {
            s += (double)a[k] * (double)b[k];
        }
        rows[j] = s;
    });
    double s = 0.;
    for (double v : rows) {
        s += v;
    }

    return s;
}

// Subtracts from x its mean over each component that touches no Dirichlet edge: the operator's
// null space, where rounding otherwise grows constants that the coarse levels amplify.
void
removeNullSpace(const Fluid2DPressureHierarchy& hierarchy,
                float* x,
                std::vector<double>* sums,
                int maxThreads,
                RenderCancellation& cancel)
{
    if (hierarchy.singularComponents == 0) {
        return;
    }
    const Fluid2DPressureLevel& level = hierarchy.levels.front();
    const int* const component = hierarchy.component.data();
    const std::size_t n = cellCount(level);
    sums->assign(hierarchy.singularComponents, 0.);
    for (std::size_t k = 0; k < n; ++k) {
        if (component[k] >= 0) {
            (*sums)[component[k]] += x[k];
        }
    }
    std::vector<float> means(hierarchy.singularComponents);
    for (int c = 0; c < hierarchy.singularComponents; ++c) {
        means[c] = (float)((*sums)[c] / (double)hierarchy.componentCells[c]);
    }
    const int w = level.width;
    forRows(level.height, n, maxThreads, cancel, [&](int j) {
        for (std::size_t k = (std::size_t)j * w; k < (std::size_t)(j + 1) * w; ++k) {
            if (component[k] >= 0) {
                x[k] -= means[component[k]];
            }
        }
    });
}

// Labels the finest level's connected active cells, keeping the labels of those components
// that have no coupling to a Dirichlet edge.
void
labelSingularComponents(Fluid2DPressureHierarchy* hierarchy,
                        RenderCancellation* cancel)
{
    const Fluid2DPressureLevel& level = hierarchy->levels.front();
    const int w = level.width;
    const int h = level.height;
    const int sx = level.faceXStride();
    const int sy = level.faceYStride();
    const std::size_t n = cellCount(level);
    std::vector<int> label(n, -1);
    std::vector<std::size_t> stack;
    std::vector<int>& component = hierarchy->component;
    component.assign(n, -1);
    hierarchy->componentCells.clear();
    hierarchy->singularComponents = 0;
    std::vector<std::size_t> members;
    for (std::size_t seed = 0; seed < n; ++seed) {
        if (((seed % (std::size_t)w) == 0) && stopped(cancel)) {
            return;
        }
        if ((level.invDiagonal[seed] == 0.f) || (label[seed] >= 0)) {
            continue;
        }
        bool dirichlet = false;
        members.clear();
        stack.push_back(seed);
        label[seed] = 0;
        while (!stack.empty()) {
            // One component can span the whole grid, so the flood fill polls as often as a row does.
            if (((members.size() % (std::size_t)w) == 0) && stopped(cancel)) {
                return;
            }
            const std::size_t k = stack.back();
            stack.pop_back();
            members.push_back(k);
            const int i = (int)(k % w);
            const int j = (int)(k / w);
            const float left = level.faceX[(std::size_t)j * sx + i];
            const float right = level.faceX[(std::size_t)j * sx + i + 1];
            const float below = level.faceY[(std::size_t)j * sy + i];
            const float above = level.faceY[(std::size_t)(j + 1) * sy + i];
            dirichlet = dirichlet || ((i == 0) && (left > 0.f)) || ((i + 1 == w) && (right > 0.f))
                || ((j == 0) && (below > 0.f)) || ((j + 1 == h) && (above > 0.f));
            const std::size_t next[4] = { k - 1, k + 1, k - w, k + w };
            const bool open[4] = { (i > 0) && (left > 0.f), (i + 1 < w) && (right > 0.f),
                                   (j > 0) && (below > 0.f), (j + 1 < h) && (above > 0.f) };
            for (int e = 0; e < 4; ++e) {
                if (open[e] && (label[next[e]] < 0)) {
                    label[next[e]] = 0;
                    stack.push_back(next[e]);
                }
            }
        }
        if (dirichlet) {
            continue;
        }
        for (std::size_t k : members) {
            component[k] = hierarchy->singularComponents;
        }
        hierarchy->componentCells.push_back(members.size());
        ++hierarchy->singularComponents;
    }
}

// d = z + beta * d.
void
updateDirection(const Fluid2DPressureLevel& level,
                const float* z,
                float beta,
                float* d,
                int maxThreads,
                RenderCancellation& cancel)
{
    const int w = level.width;
    forRows(level.height, cellCount(level), maxThreads, cancel, [&](int j) {
        for (std::size_t k = (std::size_t)j * w; k < (std::size_t)(j + 1) * w; ++k) {
            d[k] = z[k] + beta * d[k];
        }
    });
}

// q = A d, 0 outside the solve.
void
applyToDirection(const Fluid2DPressureLevel& level,
                 const float* d,
                 float* q,
                 int maxThreads,
                 RenderCancellation& cancel)
{
    const int w = level.width;
    const float* const invD = level.invDiagonal.data();
    forRows(level.height, cellCount(level), maxThreads, cancel, [&](int j) {
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            q[k] = (invD[k] != 0.f) ? applyOperator(level, d, i, j) : 0.f;
        }
    });
}

// x += alpha * d and r -= alpha * q; rowMax receives each row's max |r|.
void
step(const Fluid2DPressureLevel& level,
     float alpha,
     const float* d,
     const float* q,
     float* x,
     float* r,
     float* rowMax,
     int maxThreads,
     RenderCancellation& cancel)
{
    const int w = level.width;
    forRows(level.height, cellCount(level), maxThreads, cancel, [&](int j) {
        float m = 0.f;
        for (std::size_t k = (std::size_t)j * w; k < (std::size_t)(j + 1) * w; ++k) {
            x[k] += alpha * d[k];
            r[k] -= alpha * q[k];
            m = maxAbs(m, r[k]);
        }
        rowMax[j] = m;
    });
}

// rhs = the divergence wanted minus the velocity's, faces with no coupling counting as zero
// unless they are kept.
void
computeDivergenceRhs(const Fluid2DGrid& grid,
                     const Fluid2DPressureLevel& level,
                     const Fluid2DProjectionSources& sources,
                     float* rhs,
                     int maxThreads,
                     RenderCancellation& cancel)
{
    const bool keep = sources.keepWallFaces;
    const int w = grid.width;
    const int su = grid.uStride();
    const int sv = grid.vStride();
    const int sx = level.faceXStride();
    const int sy = level.faceYStride();
    forRows(grid.height, grid.cellCount(), maxThreads, cancel, [&](int j) {
        const float* const u = grid.u.data() + (std::size_t)j * su;
        const float* const vB = grid.v.data() + (std::size_t)j * sv;
        const float* const vT = vB + sv;
        const float* const fx = level.faceX.data() + (std::size_t)j * sx;
        const float* const fyB = level.faceY.data() + (std::size_t)j * sy;
        const float* const fyT = fyB + sy;
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * w + i;
            if (level.invDiagonal[k] == 0.f) {
                rhs[k] = 0.f;
                continue;
            }
            const float uL = (keep || (fx[i] > 0.f)) ? u[i] : 0.f;
            const float uR = (keep || (fx[i + 1] > 0.f)) ? u[i + 1] : 0.f;
            const float vb = (keep || (fyB[i] > 0.f)) ? vB[i] : 0.f;
            const float vt = (keep || (fyT[i] > 0.f)) ? vT[i] : 0.f;
            const float b = (uL - uR) + (vb - vt);
            rhs[k] = sources.divergence ? b + sources.divergence[k] : b;
        }
    });
}

// The new face velocities: each coupled face loses coupling * (p ahead - p behind), p beyond the
// edge being 0; the coupling is also the inverse distance between the two pressure samples.
void
computeProjectedVelocity(const Fluid2DGrid& grid,
                         const Fluid2DPressureLevel& level,
                         bool keepWallFaces,
                         const float* p,
                         std::vector<float>* newU,
                         std::vector<float>* newV,
                         int maxThreads,
                         RenderCancellation& cancel)
{
    const int w = grid.width;
    const int h = grid.height;
    const int su = grid.uStride();
    const int sv = grid.vStride();
    forRows(h, grid.uCount(), maxThreads, cancel, [&](int j) {
        const float* const fx = level.faceX.data() + (std::size_t)j * level.faceXStride();
        const float* const row = p + (std::size_t)j * w;
        for (int i = 0; i <= w; ++i) {
            const std::size_t k = (std::size_t)j * su + i;
            const float c = fx[i];
            if (c == 0.f) {
                (*newU)[k] = keepWallFaces ? grid.u[k] : 0.f;
                continue;
            }
            const float behind = (i > 0) ? row[i - 1] : 0.f;
            const float ahead = (i < w) ? row[i] : 0.f;
            (*newU)[k] = grid.u[k] - c * (ahead - behind);
        }
    });
    if (cancel.check()) {
        return;
    }
    forRows(h + 1, grid.vCount(), maxThreads, cancel, [&](int j) {
        const float* const fy = level.faceY.data() + (std::size_t)j * level.faceYStride();
        for (int i = 0; i < w; ++i) {
            const std::size_t k = (std::size_t)j * sv + i;
            const float c = fy[i];
            if (c == 0.f) {
                (*newV)[k] = keepWallFaces ? grid.v[k] : 0.f;
                continue;
            }
            const float behind = (j > 0) ? p[(std::size_t)(j - 1) * w + i] : 0.f;
            const float ahead = (j < h) ? p[(std::size_t)j * w + i] : 0.f;
            (*newV)[k] = grid.v[k] - c * (ahead - behind);
        }
    });
}
} // anonymous namespace

bool
fluid2DBuildPressureHierarchy(int width,
                              int height,
                              Fluid2DBoundaryEnum boundary,
                              const float* collision,
                              Fluid2DPressureHierarchy* hierarchy,
                              RenderCancellation* cancel)
{
    hierarchy->boundary = boundary;
    hierarchy->levels.clear();
    const std::size_t n = ((width > 0) && (height > 0)) ? (std::size_t)width * height : 0;
    hierarchy->pressure.assign(n, 0.f);
    hierarchy->rhs.assign(n, 0.f);
    hierarchy->residual.assign(n, 0.f);
    hierarchy->direction.assign(n, 0.f);
    hierarchy->product.assign(n, 0.f);
    if (n == 0) {
        return true;
    }
    hierarchy->levels.emplace_back();
    buildFinest(width, height, boundary, collision, &hierarchy->levels.back(), cancel);
    if (stopped(cancel)) {
        hierarchy->levels.clear();

        return false;
    }
    labelSingularComponents(hierarchy, cancel);
    if (stopped(cancel)) {
        hierarchy->levels.clear();

        return false;
    }

    // Cell spacing along each axis, in finest cells.
    double spacing[2] = { 1., 1. };
    const int extent[2] = { width, height };
    while (true) {
        const Fluid2DPressureLevel& last = hierarchy->levels.back();
        if ((std::max(last.width, last.height) <= kCoarsestSize)
            || (std::find_if(last.invDiagonal.begin(), last.invDiagonal.end(), [](float d) { return d > 0.f; }) == last.invDiagonal.end())) {
            break;
        }
        // Halving only the finer-spaced axis keeps cells near square, which point smoothing needs.
        const bool halveX = (last.width > 1) && ((spacing[0] <= spacing[1]) || (last.height == 1));
        const bool halveY = (last.height > 1) && ((spacing[1] <= spacing[0]) || (last.width == 1));
        Fluid2DPressureLevel coarse;
        coarsen(last, boundary, halveX, halveY, spacing, extent, &coarse, cancel);
        spacing[0] *= halveX ? 2. : 1.;
        spacing[1] *= halveY ? 2. : 1.;
        buildProlongNorm(&hierarchy->levels.back(), coarse, cancel);
        if (stopped(cancel)) {
            hierarchy->levels.clear();

            return false;
        }
        hierarchy->levels.push_back(std::move(coarse));
    }

    return true;
}

bool
fluid2DSolvePressure(Fluid2DPressureHierarchy* hierarchy,
                     const float* rhs,
                     const Fluid2DPressureParams& params,
                     RenderCancellation& cancel,
                     int maxThreads,
                     Fluid2DPressureResult* result)
{
    if (hierarchy->levels.empty()) {
        if (result) {
            *result = Fluid2DPressureResult();
            result->converged = true;
        }

        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const Fluid2DPressureLevel& fine = hierarchy->levels.front();
    const std::size_t n = cellCount(fine);
    float* const b = hierarchy->rhs.data();
    float* const x = hierarchy->pressure.data();
    float* const r = hierarchy->residual.data();
    float* const d = hierarchy->direction.data();
    float* const q = hierarchy->product.data();
    float* const z = hierarchy->levels.front().correction.data();
    for (std::size_t k = 0; k < n; ++k) {
        const bool in = (fine.invDiagonal[k] != 0.f);
        b[k] = in ? rhs[k] : 0.f;
        x[k] = in ? x[k] : 0.f;
    }
    std::vector<double> sums;
    removeNullSpace(*hierarchy, b, &sums, maxThreads, cancel);

    std::vector<float> rowMax(fine.height, 0.f);
    const float tolerance = params.tolerance;
    const int maxCycles = std::max(0, params.maxVCycles);
    computeResidual(fine, x, b, r, rowMax.data(), maxThreads, cancel);
    float residual = reduceMax(rowMax);
    bool residualIsExact = true;
    // A restart takes z as the direction; it follows any recomputation of r, whose drift from
    // the recursive update would otherwise break the directions' conjugacy.
    bool restart = true;
    double rz = 0.;
    int cycles = 0;
    while (!cancel.check()) {
        if ((residual <= tolerance) || (cycles >= maxCycles)) {
            break;
        }
        if (!vCycle(hierarchy, 0, r, z, params, maxThreads, cancel)) {
            return false;
        }
        removeNullSpace(*hierarchy, z, &sums, maxThreads, cancel);
        ++cycles;
        const double rzNext = dot(fine, r, z, maxThreads, cancel);
        updateDirection(fine, z, restart ? 0.f : (float)(rzNext / rz), d, maxThreads, cancel);
        restart = false;
        rz = rzNext;
        applyToDirection(fine, d, q, maxThreads, cancel);
        const double dq = dot(fine, d, q, maxThreads, cancel);
        if (!(dq > 0.) || !(rz > 0.)) {
            break;
        }
        step(fine, (float)(rz / dq), d, q, x, r, rowMax.data(), maxThreads, cancel);
        residual = reduceMax(rowMax);
        residualIsExact = false;
        if (residual <= tolerance) {
            computeResidual(fine, x, b, r, rowMax.data(), maxThreads, cancel);
            residual = reduceMax(rowMax);
            residualIsExact = true;
            restart = true;
        }
    }
    if (!residualIsExact) {
        computeResidual(fine, x, b, r, rowMax.data(), maxThreads, cancel);
        residual = reduceMax(rowMax);
    }
    if (cancel.check()) {
        return false;
    }
    if (result) {
        result->residual = residual;
        result->vCycles = cycles;
        result->converged = (residual <= tolerance);
    }

    return true;
}

bool
fluid2DProjectWithHierarchy(Fluid2DGrid* grid,
                            Fluid2DPressureHierarchy* hierarchy,
                            const Fluid2DPressureParams& params,
                            RenderCancellation& cancel,
                            int maxThreads,
                            Fluid2DPressureResult* result,
                            const Fluid2DProjectionSources& sources)
{
    if ((grid->width <= 0) || (grid->height <= 0) || hierarchy->levels.empty()) {
        if (result) {
            *result = Fluid2DPressureResult();
            result->converged = true;
        }

        return true;
    }
    if (cancel.check()) {
        return false;
    }
    const Fluid2DPressureLevel& fine = hierarchy->levels.front();
    computeDivergenceRhs(*grid, fine, sources, hierarchy->rhs.data(), maxThreads, cancel);
    if (cancel.check()) {
        return false;
    }
    Fluid2DPressureResult solved;
    if (!fluid2DSolvePressure(hierarchy, hierarchy->rhs.data(), params, cancel, maxThreads, &solved)) {
        return false;
    }
    std::vector<float> newU(grid->uCount());
    std::vector<float> newV(grid->vCount());
    computeProjectedVelocity(*grid, fine, sources.keepWallFaces, hierarchy->pressure.data(), &newU, &newV, maxThreads, cancel);
    if (cancel.check()) {
        return false;
    }
    grid->u.swap(newU);
    grid->v.swap(newV);
    if (result) {
        *result = solved;
    }

    return true;
}

bool
fluid2DProject(Fluid2DGrid* grid,
               const float* collision,
               const Fluid2DPressureParams& params,
               RenderCancellation& cancel,
               int maxThreads,
               Fluid2DPressureResult* result)
{
    Fluid2DPressureHierarchy hierarchy;
    if (!fluid2DBuildPressureHierarchy(grid->width, grid->height, params.boundary, collision, &hierarchy, &cancel)) {
        return false;
    }

    return fluid2DProjectWithHierarchy(grid, &hierarchy, params, cancel, maxThreads, result);
}

float
fluid2DMaxDivergence(const Fluid2DGrid& grid,
                     Fluid2DBoundaryEnum boundary,
                     const float* collision)
{
    const int w = grid.width;
    const int h = grid.height;
    const bool closed = (boundary == eFluid2DBoundaryClosed);
    const auto fluid = [&](int i, int j) {
        return (i >= 0) && (i < w) && (j >= 0) && (j < h) && !isSolid(collision, w, i, j);
    };
    const auto open = [&](int i0, int j0, int i1, int j1) {
        const bool a = fluid(i0, j0);
        const bool b = fluid(i1, j1);
        const bool outside0 = (i0 < 0) || (i0 >= w) || (j0 < 0) || (j0 >= h);
        const bool outside1 = (i1 < 0) || (i1 >= w) || (j1 < 0) || (j1 >= h);
        if (outside0 || outside1) {
            return !closed && (a || b);
        }

        return a && b;
    };
    float m = 0.f;
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            if (!fluid(i, j)) {
                continue;
            }
            const float uL = open(i - 1, j, i, j) ? grid.u[(std::size_t)j * grid.uStride() + i] : 0.f;
            const float uR = open(i, j, i + 1, j) ? grid.u[(std::size_t)j * grid.uStride() + i + 1] : 0.f;
            const float vB = open(i, j - 1, i, j) ? grid.v[(std::size_t)j * grid.vStride() + i] : 0.f;
            const float vT = open(i, j, i, j + 1) ? grid.v[(std::size_t)(j + 1) * grid.vStride() + i] : 0.f;
            const float d = std::abs((uR - uL) + (vT - vB));
            m = ((d > m) || std::isnan(d)) ? d : m;
        }
    }

    return m;
}

NATRON_NAMESPACE_EXIT

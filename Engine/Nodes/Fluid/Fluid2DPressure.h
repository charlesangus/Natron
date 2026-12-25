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

#ifndef Engine_Nodes_Fluid_Fluid2DPressure_h
#define Engine_Nodes_Fluid_Fluid2DPressure_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <type_traits>
#include <vector>

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/NativeEffectBase.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Plain data, so a step driver can embed it and copy it into a GPU push-constant block.
 *
 * The tolerance is absolute, on the largest |divergence| the projection leaves (per unit time),
 * because that residual is exactly what advection then sees, whatever the sources' strength.
 **/
struct Fluid2DPressureParams {
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    float tolerance = 1e-4f;
    // Conjugate-gradient iterations, each preconditioned by one V-cycle.
    int maxVCycles = 30;
    // Red/black Gauss-Seidel sweep pairs before and after each coarse correction. Equal counts
    // keep the V-cycle symmetric, which conjugate gradients rely on.
    int preSmoothing = 2;
    int postSmoothing = 2;
};
static_assert(std::is_trivially_copyable<Fluid2DPressureParams>::value, "Fluid2DPressureParams is pushed to the GPU");

struct Fluid2DPressureResult {
    // The max-norm residual of the iterate kept, equal to the largest |divergence| after projection.
    float residual = 0.f;
    // V-cycles run, one per conjugate-gradient iteration.
    int vCycles = 0;
    bool converged = false;
};

/**
 * @brief One grid of the multigrid hierarchy, as plain row-major arrays with explicit strides so
 * a GPU path can upload them as they are. Cells index j * width + i.
 *
 * The solve is A p = rhs with (A p)(c) = sum over c's faces of w * (p(c) - p(n)), w the face's
 * coupling and n the cell across it. faceX holds (width + 1) x height couplings, stride
 * width + 1, the one at (i, j) joining cells (i - 1, j) and (i, j); faceY holds width x
 * (height + 1), stride width, the one at (i, j) joining (i, j - 1) and (i, j). A coupling of 0
 * is a wall (Neumann). A coupling on the domain edge joins its cell to p = 0 on that edge
 * (Dirichlet), so p beyond the edge reads as 0.
 **/
struct Fluid2DPressureLevel {
    int width = 0;
    int height = 0;
    // Whether this level halves the finer one's width or height; false on the finest level.
    bool halvedX = false;
    bool halvedY = false;
    // Prolongation from this level reads a cell beyond its near (0) or far (1) edge as this times
    // the edge cell: 1 at a wall, and at a Dirichlet edge the extrapolation to 0 on the edge,
    // which for odd sizes need not lie on a cell boundary.
    float edgeTapX[2] = { 1.f, 1.f };
    float edgeTapY[2] = { 1.f, 1.f };
    std::vector<float> faceX;
    std::vector<float> faceY;
    // 1 / the sum of a cell's couplings; 0 marks a cell outside the solve (solid or walled in),
    // whose unknowns stay 0.
    std::vector<float> invDiagonal;
    // Bilinear prolongation from the next coarser level onto a cell skips that level's inactive
    // cells and is rescaled by this, so a constant correction stays constant along walls. Empty
    // on the coarsest level.
    std::vector<float> prolongNorm;
    // The V-cycle's unknown on this level, its right-hand side (unused on the finest level, whose
    // right-hand side is the hierarchy's residual) and its residual.
    std::vector<float> correction;
    std::vector<float> rhs;
    std::vector<float> residual;

    int cellStride() const { return width; }
    int faceXStride() const { return width + 1; }
    int faceYStride() const { return width; }
};

/**
 * @brief The levels finest first. The finest matches the fluid grid cell for cell: faces between
 * two fluid cells couple with 1, faces touching a solid cell are walls, and the domain edge is a
 * wall for Closed and couples with 2 for Open and Padded (p = 0 on the edge, half a cell away).
 * Each coarser level halves the width, the height or both, whichever keeps its cells closest to
 * square, keeping the cells whose centre lies inside the domain, down to at most 4 x 4 cells.
 **/
struct Fluid2DPressureHierarchy {
    Fluid2DBoundaryEnum boundary = eFluid2DBoundaryOpen;
    std::vector<Fluid2DPressureLevel> levels;
    // Finest-level arrays: the solution, kept as the next solve's starting guess, the right-hand
    // side, and the conjugate-gradient residual, search direction and operator times direction.
    std::vector<float> pressure;
    std::vector<float> rhs;
    std::vector<float> residual;
    std::vector<float> direction;
    std::vector<float> product;
    // Per finest cell, the index of its connected component when that component has no coupling
    // to a Dirichlet edge (all of the fluid when Closed, and any pocket walled in by solids),
    // else -1. Such a component's pressure is defined only up to a constant, which the solve
    // pins by keeping its mean at 0, and its rhs must sum to 0, which the solve enforces.
    std::vector<int> component;
    std::vector<std::size_t> componentCells;
    int singularComponents = 0;
};

/**
 * @brief Builds the hierarchy for a width x height grid. collision (width x height row-major,
 * may be null) marks solid cells the way fluid2DApplyCollision() does. The pressure starts at 0.
 * Returns false when cancel (may be null) fired, with the hierarchy left without levels.
 **/
bool fluid2DBuildPressureHierarchy(int width,
                                   int height,
                                   Fluid2DBoundaryEnum boundary,
                                   const float* collision,
                                   Fluid2DPressureHierarchy* hierarchy,
                                   RenderCancellation* cancel = nullptr);

/**
 * @brief Solves A p = rhs on the finest level (rhs width x height; inactive cells are ignored),
 * starting from the hierarchy's pressure and leaving the last iterate there. Conjugate gradients
 * preconditioned by one symmetric V-cycle per iteration (red/black Gauss-Seidel, full-weighting
 * restriction, bilinear prolongation): a plain V-cycle iteration can diverge where a one-cell
 * wall is invisible to the coarse grids, the preconditioned one cannot. Stops once the max-norm
 * residual is at most params.tolerance or after params.maxVCycles iterations; result reports
 * the residual of the iterate kept, recomputed from it. Over each component with no Dirichlet
 * edge (see Fluid2DPressureHierarchy::component) rhs loses its mean first, since only a
 * zero-sum rhs has a solution there. params.boundary is ignored: the hierarchy carries its
 * boundary.
 *
 * Rows are banded over the global thread pool, at most maxThreads at once. Returns false when
 * cancel fired, with the hierarchy's pressure left part-way and result unset.
 **/
bool fluid2DSolvePressure(Fluid2DPressureHierarchy* hierarchy,
                          const float* rhs,
                          const Fluid2DPressureParams& params,
                          RenderCancellation& cancel,
                          int maxThreads,
                          Fluid2DPressureResult* result);

/**
 * @brief What a projection asks beyond a divergence-free velocity. divergence (width x height,
 * may be null) is the divergence each fluid cell is to be left with, in cells per unit time,
 * as gas expanding there; over a component with no Dirichlet edge it loses its mean, as no
 * closed region can grow. keepWallFaces keeps the faces with no coupling at their current
 * velocity and counts them in the divergence, so a moving collider pushes the fluid; without
 * it they end at zero.
 **/
struct Fluid2DProjectionSources {
    const float* divergence = nullptr;
    bool keepWallFaces = false;
};

/**
 * @brief Makes the grid's velocity divergence-free: solves for the pressure whose gradient
 * cancels the divergence, starting from the hierarchy's last pressure, then subtracts that
 * gradient from the face velocities. Faces that touch a solid cell, and the domain walls when
 * Closed, end at zero unless sources keeps them. Without convergence the last iterate is used and result says so.
 *
 * hierarchy must have been built for the grid's size, the same collision and params.boundary;
 * keeping it across steps reuses the previous pressure as the starting guess. Returns false
 * when cancel fired, with the grid's velocity untouched.
 **/
bool fluid2DProjectWithHierarchy(Fluid2DGrid* grid,
                                 Fluid2DPressureHierarchy* hierarchy,
                                 const Fluid2DPressureParams& params,
                                 RenderCancellation& cancel,
                                 int maxThreads,
                                 Fluid2DPressureResult* result,
                                 const Fluid2DProjectionSources& sources = Fluid2DProjectionSources());

/** @brief fluid2DProject() with a hierarchy built for this call from collision (may be null). */
bool fluid2DProject(Fluid2DGrid* grid,
                    const float* collision,
                    const Fluid2DPressureParams& params,
                    RenderCancellation& cancel,
                    int maxThreads,
                    Fluid2DPressureResult* result);

/**
 * @brief The largest |divergence| over the fluid cells, counting faces that touch a solid cell,
 * and the domain walls when Closed, as zero, which is how fluid2DProject() treats them.
 **/
float fluid2DMaxDivergence(const Fluid2DGrid& grid,
                           Fluid2DBoundaryEnum boundary,
                           const float* collision);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DPressure_h

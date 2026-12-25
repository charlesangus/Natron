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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Fluid/Fluid2DForces.h"
#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/Fluid/Fluid2DPressure.h"

NATRON_NAMESPACE_USING

namespace {
const int kThreads = 4;
const float kTolerance = 1e-4f;

float
pseudoRandom(std::uint32_t* state)
{
    *state = *state * 1664525u + 1013904223u;

    return (float)(*state >> 8) / (float)(1u << 24);
}

// Face velocities uniform in [-1, 1]: divergent everywhere.
Fluid2DGrid
randomGrid(int width,
           int height)
{
    Fluid2DGrid grid(width, height);
    std::uint32_t state = 12345u;
    for (float& x : grid.u) {
        x = 2.f * pseudoRandom(&state) - 1.f;
    }
    for (float& x : grid.v) {
        x = 2.f * pseudoRandom(&state) - 1.f;
    }

    return grid;
}

std::vector<float>
blockCollision(int width,
               int height)
{
    std::vector<float> collision((std::size_t)width * height, 0.f);
    for (int j = height / 3; j < 2 * height / 3; ++j) {
        for (int i = width / 4; i < width / 2; ++i) {
            collision[(std::size_t)j * width + i] = 1.f;
        }
    }

    return collision;
}

bool
solidAt(const std::vector<float>& collision,
        int width,
        int i,
        int j)
{
    return !collision.empty() && (collision[(std::size_t)j * width + i] >= kFluid2DSolidThreshold);
}

// The largest |velocity| on a face that touches a solid cell.
float
maxSolidFaceVelocity(const Fluid2DGrid& grid,
                     const std::vector<float>& collision)
{
    const int w = grid.width;
    const int h = grid.height;
    float m = 0.f;
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i <= w; ++i) {
            const bool solid = ((i > 0) && solidAt(collision, w, i - 1, j)) || ((i < w) && solidAt(collision, w, i, j));
            if (solid) {
                m = std::max(m, std::abs(grid.u[(std::size_t)j * grid.uStride() + i]));
            }
        }
    }
    for (int j = 0; j <= h; ++j) {
        for (int i = 0; i < w; ++i) {
            const bool solid = ((j > 0) && solidAt(collision, w, i, j - 1)) || ((j < h) && solidAt(collision, w, i, j));
            if (solid) {
                m = std::max(m, std::abs(grid.v[(std::size_t)j * grid.vStride() + i]));
            }
        }
    }

    return m;
}

float
maxWallVelocity(const Fluid2DGrid& grid)
{
    const int w = grid.width;
    const int h = grid.height;
    float m = 0.f;
    for (int j = 0; j < h; ++j) {
        m = std::max(m, std::abs(grid.u[(std::size_t)j * grid.uStride()]));
        m = std::max(m, std::abs(grid.u[(std::size_t)j * grid.uStride() + w]));
    }
    for (int i = 0; i < w; ++i) {
        m = std::max(m, std::abs(grid.v[i]));
        m = std::max(m, std::abs(grid.v[(std::size_t)h * grid.vStride() + i]));
    }

    return m;
}

// Solves A p = rhs for p = sin(pi x / W) sin(pi y / H), which is 0 on the domain edge, and
// returns the largest error against it at the cell centres.
double
manufacturedError(int width,
                  int height,
                  Fluid2DPressureResult* result)
{
    const double pi = 3.14159265358979323846;
    const double eigenvalue = pi * pi * (1. / ((double)width * width) + 1. / ((double)height * height));
    std::vector<double> exact((std::size_t)width * height);
    std::vector<float> rhs((std::size_t)width * height);
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            const std::size_t k = (std::size_t)j * width + i;
            exact[k] = std::sin(pi * (i + .5) / width) * std::sin(pi * (j + .5) / height);
            rhs[k] = (float)(eigenvalue * exact[k]);
        }
    }
    Fluid2DPressureHierarchy hierarchy;
    fluid2DBuildPressureHierarchy(width, height, eFluid2DBoundaryOpen, nullptr, &hierarchy);
    Fluid2DPressureParams params;
    params.tolerance = 1e-6f;
    params.maxVCycles = 40;
    RenderCancellation cancel([]() { return false; });
    EXPECT_TRUE(fluid2DSolvePressure(&hierarchy, rhs.data(), params, cancel, kThreads, result));
    double error = 0.;
    for (std::size_t k = 0; k < exact.size(); ++k) {
        error = std::max(error, std::abs((double)hierarchy.pressure[k] - exact[k]));
    }

    return error;
}
} // anonymous namespace

TEST(Fluid2DPressureTest, ASolveMatchesAManufacturedSolutionToSecondOrder)
{
    const int sizes[2][2] = { { 64, 64 }, { 61, 47 } };
    for (const auto& size : sizes) {
        Fluid2DPressureResult coarse;
        const double coarseError = manufacturedError(size[0], size[1], &coarse);
        EXPECT_TRUE(coarse.converged);
        EXPECT_LE(coarse.residual, 1e-6f);
        EXPECT_LT(coarseError, 1e-3);

        Fluid2DPressureResult fine;
        const double fineError = manufacturedError(2 * size[0], 2 * size[1], &fine);
        EXPECT_TRUE(fine.converged);
        EXPECT_LT(fineError, .3 * coarseError);
    }
}

class Fluid2DPressureBoundaryTest
    : public ::testing::TestWithParam<Fluid2DBoundaryEnum> {
};

TEST_P(Fluid2DPressureBoundaryTest, ProjectionLeavesNoDivergence)
{
    const Fluid2DBoundaryEnum boundary = GetParam();
    const int sizes[2][2] = { { 64, 64 }, { 61, 47 } };
    for (const auto& size : sizes) {
        for (int withBlock = 0; withBlock < 2; ++withBlock) {
            const int w = size[0];
            const int h = size[1];
            const std::vector<float> collision = withBlock ? blockCollision(w, h) : std::vector<float>();
            const float* const solid = collision.empty() ? nullptr : collision.data();
            Fluid2DGrid grid = randomGrid(w, h);
            ASSERT_GT(fluid2DMaxDivergence(grid, boundary, solid), 1.f);

            Fluid2DPressureParams params;
            params.boundary = boundary;
            params.tolerance = kTolerance;
            RenderCancellation cancel([]() { return false; });
            Fluid2DPressureResult result;
            ASSERT_TRUE(fluid2DProject(&grid, solid, params, cancel, kThreads, &result));
            EXPECT_TRUE(result.converged) << w << "x" << h << " block " << withBlock;
            EXPECT_LE(result.residual, kTolerance);
            EXPECT_LT(fluid2DMaxDivergence(grid, boundary, solid), kTolerance) << w << "x" << h << " block " << withBlock;
            EXPECT_EQ(0.f, maxSolidFaceVelocity(grid, collision));
            if (boundary == eFluid2DBoundaryClosed) {
                EXPECT_EQ(0.f, maxWallVelocity(grid));
            } else {
                EXPECT_GT(maxWallVelocity(grid), 0.f);
            }
        }
    }
}

TEST_P(Fluid2DPressureBoundaryTest, ThinWallsAndAWalledInPocketConverge)
{
    const Fluid2DBoundaryEnum boundary = GetParam();
    const int w = 96;
    const int h = 80;
    std::vector<float> collision((std::size_t)w * h, 0.f);
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            const bool wall = (i == w / 2) && (j > h / 8);
            const bool ring = std::max(std::abs(i - w / 4), std::abs(j - h / 2)) == 8;
            collision[(std::size_t)j * w + i] = (wall || ring) ? 1.f : 0.f;
        }
    }
    Fluid2DGrid grid = randomGrid(w, h);
    Fluid2DPressureParams params;
    params.boundary = boundary;
    params.tolerance = kTolerance;
    params.maxVCycles = 40;
    RenderCancellation cancel([]() { return false; });
    Fluid2DPressureResult result;
    ASSERT_TRUE(fluid2DProject(&grid, collision.data(), params, cancel, kThreads, &result));
    EXPECT_TRUE(result.converged);
    EXPECT_LT(fluid2DMaxDivergence(grid, boundary, collision.data()), kTolerance);
    EXPECT_EQ(0.f, maxSolidFaceVelocity(grid, collision));
}

TEST_P(Fluid2DPressureBoundaryTest, AKeptHierarchyWarmStartsTheNextSolve)
{
    const Fluid2DBoundaryEnum boundary = GetParam();
    const std::vector<float> collision = blockCollision(64, 64);
    Fluid2DPressureHierarchy hierarchy;
    fluid2DBuildPressureHierarchy(64, 64, boundary, collision.data(), &hierarchy);
    const Fluid2DGrid divergent = randomGrid(64, 64);
    Fluid2DPressureParams params;
    params.boundary = boundary;
    params.tolerance = kTolerance;
    RenderCancellation cancel([]() { return false; });
    Fluid2DPressureResult result;
    Fluid2DGrid first = divergent;
    ASSERT_TRUE(fluid2DProjectWithHierarchy(&first, &hierarchy, params, cancel, kThreads, &result));
    ASSERT_TRUE(result.converged);
    EXPECT_GT(result.vCycles, 0);

    Fluid2DGrid second = divergent;
    ASSERT_TRUE(fluid2DProjectWithHierarchy(&second, &hierarchy, params, cancel, kThreads, &result));
    EXPECT_TRUE(result.converged);
    EXPECT_EQ(0, result.vCycles);
    EXPECT_TRUE(first == second);
}

INSTANTIATE_TEST_CASE_P(Boundaries, Fluid2DPressureBoundaryTest,
                        ::testing::Values(eFluid2DBoundaryOpen, eFluid2DBoundaryClosed, eFluid2DBoundaryPadded));

TEST(Fluid2DPressureTest, OneVCycleKeepsTheUnconvergedIterate)
{
    const Fluid2DGrid before = randomGrid(64, 64);
    Fluid2DGrid grid = before;
    Fluid2DPressureParams params;
    params.tolerance = kTolerance;
    params.maxVCycles = 1;
    RenderCancellation cancel([]() { return false; });
    Fluid2DPressureResult result;
    const float* const noCollision = nullptr;
    ASSERT_TRUE(fluid2DProject(&grid, noCollision, params, cancel, kThreads, &result));
    EXPECT_FALSE(result.converged);
    EXPECT_EQ(1, result.vCycles);
    EXPECT_GT(result.residual, kTolerance);

    const float divergence = fluid2DMaxDivergence(grid, params.boundary, nullptr);
    EXPECT_LT(divergence, .5f * fluid2DMaxDivergence(before, params.boundary, nullptr));
    EXPECT_NEAR(result.residual, divergence, 1e-5f);
}

TEST(Fluid2DPressureTest, ACancelledProjectionLeavesTheVelocityUntouched)
{
    const std::vector<float> collision = blockCollision(64, 64);
    const Fluid2DGrid before = randomGrid(64, 64);
    Fluid2DGrid grid = before;
    Fluid2DPressureParams params;
    RenderCancellation cancel([]() { return true; });
    Fluid2DPressureResult result;
    EXPECT_FALSE(fluid2DProject(&grid, collision.data(), params, cancel, kThreads, &result));
    EXPECT_TRUE(before == grid);

    for (int after : { 1, 10, 100, 1000 }) {
        std::atomic<int> checks(0);
        RenderCancellation midway([&checks, after]() { return ++checks > after; });
        EXPECT_FALSE(fluid2DProject(&grid, collision.data(), params, midway, kThreads, &result)) << after;
        EXPECT_TRUE(before == grid) << after;
    }
}

TEST(Fluid2DPressureTest, ACancelledHierarchyBuildStopsWithNoLevels)
{
    const std::vector<float> collision = blockCollision(64, 64);
    Fluid2DPressureHierarchy whole;
    ASSERT_TRUE(fluid2DBuildPressureHierarchy(64, 64, eFluid2DBoundaryClosed, collision.data(), &whole));
    ASSERT_FALSE(whole.levels.empty());

    for (int after : { 0, 1, 10, 100 }) {
        std::atomic<int> checks(0);
        RenderCancellation midway([&checks, after]() { return ++checks > after; });
        Fluid2DPressureHierarchy hierarchy;
        EXPECT_FALSE(fluid2DBuildPressureHierarchy(64, 64, eFluid2DBoundaryClosed, collision.data(), &hierarchy, &midway)) << after;
        EXPECT_TRUE(hierarchy.levels.empty()) << after;
    }
}

namespace {
// u(i+1) - u(i) + v(j+1) - v(j) of every fluid cell, solid faces included as they are.
float
maxDivergenceError(const Fluid2DGrid& grid,
                   const std::vector<float>& collision,
                   const std::vector<float>& wanted)
{
    const int w = grid.width;
    float m = 0.f;
    for (int j = 0; j < grid.height; ++j) {
        for (int i = 0; i < w; ++i) {
            if (solidAt(collision, w, i, j)) {
                continue;
            }
            const std::size_t u = (std::size_t)j * grid.uStride() + i;
            const std::size_t v = (std::size_t)j * grid.vStride() + i;
            const float div = (grid.u[u + 1] - grid.u[u]) + (grid.v[v + grid.vStride()] - grid.v[v]);
            const float want = wanted.empty() ? 0.f : wanted[(std::size_t)j * w + i];
            m = std::max(m, std::abs(div - want));
        }
    }

    return m;
}
} // anonymous namespace

TEST(Fluid2DPressureTest, ADivergenceSourceIsWhatTheProjectionLeaves)
{
    const int w = 64;
    const int h = 48;
    Fluid2DGrid grid = randomGrid(w, h);
    std::vector<float> expansion((std::size_t)w * h, 0.f);
    for (int j = 20; j < 28; ++j) {
        for (int i = 28; i < 36; ++i) {
            expansion[(std::size_t)j * w + i] = .5f;
        }
    }
    Fluid2DPressureHierarchy hierarchy;
    ASSERT_TRUE(fluid2DBuildPressureHierarchy(w, h, eFluid2DBoundaryOpen, nullptr, &hierarchy));
    Fluid2DPressureParams params;
    params.tolerance = 1e-5f;
    params.maxVCycles = 40;
    RenderCancellation cancel([]() { return false; });
    Fluid2DPressureResult result;
    Fluid2DProjectionSources sources;
    sources.divergence = expansion.data();
    ASSERT_TRUE(fluid2DProjectWithHierarchy(&grid, &hierarchy, params, cancel, kThreads, &result, sources));
    EXPECT_TRUE(result.converged);
    EXPECT_LT(maxDivergenceError(grid, std::vector<float>(), expansion), 1e-3f);
    // The expansion pushes outwards: right of the block flows right, left of it flows left.
    EXPECT_GT(grid.u[(std::size_t)24 * grid.uStride() + 36], 0.f);
    EXPECT_LT(grid.u[(std::size_t)24 * grid.uStride() + 28], 0.f);
}

TEST(Fluid2DPressureTest, KeptWallFacesMoveTheFluidAroundAMovingCollider)
{
    const int w = 64;
    const int h = 64;
    const std::vector<float> collision = blockCollision(w, h);
    Fluid2DGrid grid(w, h);
    // A collider moving right at one cell per frame, as fluid2DApplyCollision() leaves its faces.
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i <= w; ++i) {
            const bool solid = ((i > 0) && solidAt(collision, w, i - 1, j)) || ((i < w) && solidAt(collision, w, i, j));
            grid.u[(std::size_t)j * grid.uStride() + i] = solid ? 1.f : 0.f;
        }
    }
    const Fluid2DGrid before = grid;
    Fluid2DPressureHierarchy hierarchy;
    ASSERT_TRUE(fluid2DBuildPressureHierarchy(w, h, eFluid2DBoundaryClosed, collision.data(), &hierarchy));
    Fluid2DPressureParams params;
    params.boundary = eFluid2DBoundaryClosed;
    params.tolerance = kTolerance;
    params.maxVCycles = 40;
    RenderCancellation cancel([]() { return false; });
    Fluid2DPressureResult result;
    Fluid2DProjectionSources sources;
    sources.keepWallFaces = true;
    ASSERT_TRUE(fluid2DProjectWithHierarchy(&grid, &hierarchy, params, cancel, kThreads, &result, sources));
    EXPECT_TRUE(result.converged);
    EXPECT_LT(maxDivergenceError(grid, collision, std::vector<float>()), 1e-3f);
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i <= w; ++i) {
            const bool solid = ((i > 0) && solidAt(collision, w, i - 1, j)) || ((i < w) && solidAt(collision, w, i, j));
            if (solid) {
                const std::size_t k = (std::size_t)j * grid.uStride() + i;
                ASSERT_EQ(before.u[k], grid.u[k]) << i << "," << j;
            }
        }
    }
    // The fluid ahead of the collider is pushed right too.
    EXPECT_GT(grid.u[(std::size_t)(h / 2) * grid.uStride() + w / 2 + 2], 0.f);
}

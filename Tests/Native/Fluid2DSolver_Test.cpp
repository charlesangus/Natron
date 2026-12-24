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
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/Fluid/Fluid2DSolver.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 64;
const int kThreads = 4;

Fluid2DGrid
hotBlob(float variance = 30.f,
        float centreY = 14.f)
{
    Fluid2DGrid grid(kSize, kSize);
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            const float dx = i + .5f - kSize * .5f;
            const float dy = j + .5f - centreY;
            const float w = std::exp(-(dx * dx + dy * dy) / variance);
            grid.density[(std::size_t)j * kSize + i] = w;
            grid.temperature[(std::size_t)j * kSize + i] = w;
        }
    }

    return grid;
}

Fluid2DParams
closedParams()
{
    Fluid2DParams p;
    p.boundary = eFluid2DBoundaryClosed;
    p.buoyancy = .4f;
    p.maxVCycles = 40;

    return p;
}

// A wide, slow blob: bilinear advection's mass error stays under the 1e-3 the conservation
// tests allow.
Fluid2DParams
gentleParams()
{
    Fluid2DParams p = closedParams();
    p.buoyancy = .02f;
    p.advection = eFluid2DAdvectionMacCormack;

    return p;
}

double
totalDensity(const Fluid2DGrid& grid)
{
    double sum = 0.;
    for (float d : grid.density) {
        sum += d;
    }

    return sum;
}

double
centroidY(const Fluid2DGrid& grid)
{
    double sum = 0.;
    double weighted = 0.;
    for (int j = 0; j < grid.height; ++j) {
        for (int i = 0; i < grid.width; ++i) {
            const double d = grid.density[(std::size_t)j * grid.width + i];
            sum += d;
            weighted += d * (j + .5);
        }
    }

    return weighted / sum;
}

bool
allFinite(const Fluid2DGrid& grid)
{
    for (const std::vector<float>* a : { &grid.density, &grid.temperature, &grid.u, &grid.v }) {
        for (float x : *a) {
            if (!std::isfinite(x)) {
                return false;
            }
        }
    }

    return true;
}

float
maxAbs(const std::vector<float>& a)
{
    float m = 0.f;
    for (float x : a) {
        m = std::max(m, std::fabs(x));
    }

    return m;
}
} // anonymous namespace

TEST(Fluid2DSolverTest, ABuoyantBlobRisesEveryStep)
{
    Fluid2DSolver solver;
    Fluid2DGrid grid = hotBlob();
    const Fluid2DParams params = closedParams();
    RenderCancellation cancel([]() { return false; });
    double previous = centroidY(grid);
    const double start = previous;
    for (int k = 0; k < 24; ++k) {
        ASSERT_TRUE(solver.step(&grid, Fluid2DInputs(), params, 1.f, cancel, kThreads));
        const double now = centroidY(grid);
        EXPECT_GE(now, previous - 1e-3) << "step " << k;
        previous = now;
    }
    EXPECT_GT(previous, start + 1.);
    EXPECT_TRUE(allFinite(grid));
}

TEST(Fluid2DSolverTest, ClosedBoundariesConserveDensityWithoutDissipation)
{
    Fluid2DSolver solver;
    Fluid2DGrid grid = hotBlob(120.f, 20.f);
    const Fluid2DParams params = gentleParams();
    RenderCancellation cancel([]() { return false; });
    const double before = totalDensity(grid);
    for (int k = 0; k < 24; ++k) {
        ASSERT_TRUE(solver.step(&grid, Fluid2DInputs(), params, 1.f, cancel, kThreads));
    }
    EXPECT_NEAR(before, totalDensity(grid), before * 1e-3);
}

TEST(Fluid2DSolverTest, DissipationDecaysClosedDensityByItsClosedForm)
{
    Fluid2DSolver solver;
    Fluid2DGrid grid = hotBlob(120.f, 20.f);
    Fluid2DParams params = gentleParams();
    params.dissipation = .05f;
    RenderCancellation cancel([]() { return false; });
    const double before = totalDensity(grid);
    for (int k = 0; k < 10; ++k) {
        ASSERT_TRUE(solver.step(&grid, Fluid2DInputs(), params, 1.f, cancel, kThreads));
    }
    EXPECT_NEAR(before * std::exp(-.5), totalDensity(grid), before * std::exp(-.5) * 2e-3);
}

TEST(Fluid2DSolverTest, ACancelledStepLeavesTheStateUnchanged)
{
    const Fluid2DParams params = closedParams();
    std::vector<float> source((std::size_t)kSize * kSize, 0.f);
    source[(std::size_t)10 * kSize + 20] = 1.f;
    Fluid2DInputs inputs;
    inputs.width = kSize;
    inputs.height = kSize;
    inputs.sourceDensity = source.data();

    std::atomic<int> checks(0);
    {
        Fluid2DSolver solver;
        Fluid2DGrid grid = hotBlob();
        RenderCancellation count([&checks]() { ++checks; return false; });
        ASSERT_TRUE(solver.step(&grid, inputs, params, 1.f, count, 1));
    }
    ASSERT_GT(checks.load(), 8);

    for (int stopAt : { 1, checks.load() / 2, checks.load() - 1 }) {
        Fluid2DSolver solver;
        Fluid2DGrid grid = hotBlob();
        const Fluid2DGrid before = grid;
        std::atomic<int> seen(0);
        RenderCancellation cancel([&seen, stopAt]() { return ++seen >= stopAt; });
        EXPECT_FALSE(solver.step(&grid, inputs, params, 1.f, cancel, 1)) << stopAt;
        EXPECT_TRUE(grid == before) << stopAt;
    }
}

TEST(Fluid2DSolverTest, MismatchedInputSizeLeavesTheStateUnchanged)
{
    Fluid2DSolver solver;
    Fluid2DGrid grid = hotBlob();
    const Fluid2DGrid before = grid;
    std::vector<float> source(16, 1.f);
    Fluid2DInputs inputs;
    inputs.width = 4;
    inputs.height = 4;
    inputs.sourceDensity = source.data();
    RenderCancellation cancel([]() { return false; });
    EXPECT_FALSE(solver.step(&grid, inputs, closedParams(), 1.f, cancel, kThreads));
    EXPECT_TRUE(grid == before);
}

TEST(Fluid2DSolverTest, OneAndTwoSubstepsAreBothStable)
{
    std::vector<float> collision((std::size_t)kSize * kSize, 0.f);
    for (int j = 28; j < 34; ++j) {
        for (int i = 24; i < 40; ++i) {
            collision[(std::size_t)j * kSize + i] = 1.f;
        }
    }
    Fluid2DInputs inputs;
    inputs.width = kSize;
    inputs.height = kSize;
    inputs.collision = collision.data();

    for (int substeps : { 1, 2 }) {
        Fluid2DSolver solver;
        Fluid2DGrid grid = hotBlob();
        Fluid2DParams params = closedParams();
        params.substeps = substeps;
        params.advection = eFluid2DAdvectionMacCormack;
        RenderCancellation cancel([]() { return false; });
        for (int k = 0; k < 24; ++k) {
            ASSERT_TRUE(solver.step(&grid, inputs, params, 1.f, cancel, kThreads)) << substeps;
        }
        EXPECT_TRUE(allFinite(grid)) << substeps;
        EXPECT_LE(maxAbs(grid.density), 1.001f) << substeps;
        EXPECT_LT(maxAbs(grid.u), 10.f) << substeps;
        EXPECT_LT(maxAbs(grid.v), 10.f) << substeps;
        EXPECT_TRUE(solver.lastPressure().converged) << substeps;
        for (int j = 28; j < 34; ++j) {
            for (int i = 24; i < 40; ++i) {
                EXPECT_EQ(0.f, grid.density[(std::size_t)j * kSize + i]);
            }
        }
    }
}

TEST(Fluid2DSolverTest, PressureHierarchySurvivesStepsAndRebuildsOnANewMask)
{
    Fluid2DSolver solver;
    Fluid2DGrid grid = hotBlob();
    const Fluid2DParams params = closedParams();
    RenderCancellation cancel([]() { return false; });
    ASSERT_TRUE(solver.step(&grid, Fluid2DInputs(), params, 1.f, cancel, kThreads));
    const int firstCycles = solver.lastPressure().vCycles;
    EXPECT_GT(firstCycles, 0);
    ASSERT_TRUE(solver.step(&grid, Fluid2DInputs(), params, 1.f, cancel, kThreads));
    EXPECT_TRUE(solver.lastPressure().converged);

    std::vector<float> collision((std::size_t)kSize * kSize, 0.f);
    collision[(std::size_t)40 * kSize + 10] = 1.f;
    Fluid2DInputs inputs;
    inputs.width = kSize;
    inputs.height = kSize;
    inputs.collision = collision.data();
    ASSERT_TRUE(solver.step(&grid, inputs, params, 1.f, cancel, kThreads));
    EXPECT_TRUE(solver.lastPressure().converged);
    EXPECT_TRUE(allFinite(grid));
}

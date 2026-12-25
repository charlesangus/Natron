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
#include <cmath>
#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Fluid/Fluid2DForces.h"
#include "Engine/Nodes/Fluid/Fluid2DGrid.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 48;
const int kThreads = 4;

RenderCancellation&
neverCancel()
{
    static RenderCancellation cancel([]() { return false; });

    return cancel;
}

Fluid2DForceParams
paramsWith(float dt)
{
    Fluid2DForceParams p;
    p.dt = dt;

    return p;
}

double
maxAbsDiff(const std::vector<float>& a,
           const std::vector<float>& b)
{
    double m = 0.;
    for (std::size_t k = 0; k < a.size(); ++k) {
        m = std::max(m, (double)std::fabs(a[k] - b[k]));
    }

    return m;
}

Fluid2DGrid
vortexGrid()
{
    Fluid2DGrid grid(kSize, kSize);
    const float cx = kSize * .5f;
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i <= kSize; ++i) {
            const float dx = i - cx;
            const float dy = j + .5f - cx;
            grid.u[(std::size_t)j * grid.uStride() + i] = -dy * std::exp(-(dx * dx + dy * dy) / 80.f);
        }
    }
    for (int j = 0; j <= kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            const float dx = i + .5f - cx;
            const float dy = j - cx;
            grid.v[(std::size_t)j * grid.vStride() + i] = dx * std::exp(-(dx * dx + dy * dy) / 80.f);
        }
    }

    return grid;
}
} // anonymous namespace

TEST(Fluid2DForcesTest, BuoyancyOnAUniformHotGridLiftsEveryHorizontalFace)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.temperature.begin(), grid.temperature.end(), 2.f);
    Fluid2DForceParams p = paramsWith(.5f);
    p.buoyancy = 3.f;
    ASSERT_TRUE(fluid2DApplyBuoyancy(&grid, p, neverCancel(), kThreads));

    for (float v : grid.v) {
        EXPECT_FLOAT_EQ(3.f, v);
    }
    for (float u : grid.u) {
        EXPECT_EQ(0.f, u);
    }
}

TEST(Fluid2DForcesTest, DensityWeightPullsDownAndBuoyancySplitsAcrossTheFacesOfOneCell)
{
    Fluid2DGrid grid(kSize, kSize);
    const int ci = 20;
    const int cj = 24;
    grid.temperature[(std::size_t)cj * kSize + ci] = 4.f;
    grid.density[(std::size_t)cj * kSize + ci] = 2.f;
    Fluid2DForceParams p = paramsWith(.25f);
    p.buoyancy = 2.f;
    p.densityWeight = 1.5f;
    ASSERT_TRUE(fluid2DApplyBuoyancy(&grid, p, neverCancel(), kThreads));

    // Each of the two faces sees half the cell: .25 * (2 * 2 - 1.5 * 1).
    const float expected = .25f * (2.f * 2.f - 1.5f * 1.f);
    EXPECT_FLOAT_EQ(expected, grid.v[(std::size_t)cj * kSize + ci]);
    EXPECT_FLOAT_EQ(expected, grid.v[(std::size_t)(cj + 1) * kSize + ci]);
    EXPECT_EQ(0.f, grid.v[(std::size_t)(cj + 2) * kSize + ci]);
    EXPECT_EQ(0.f, grid.v[(std::size_t)(cj - 1) * kSize + ci]);
}

TEST(Fluid2DForcesTest, ClosedWallsKeepZeroVelocityUnderEveryForce)
{
    Fluid2DGrid grid = vortexGrid();
    std::fill(grid.temperature.begin(), grid.temperature.end(), 1.f);
    Fluid2DForceParams p = paramsWith(1.f);
    p.boundary = eFluid2DBoundaryClosed;
    p.buoyancy = 1.f;
    p.vorticity = 1.f;
    p.turbulence = 1.f;
    for (int j = 0; j < kSize; ++j) {
        grid.u[(std::size_t)j * grid.uStride()] = 0.f;
        grid.u[(std::size_t)j * grid.uStride() + kSize] = 0.f;
    }
    for (int i = 0; i < kSize; ++i) {
        grid.v[i] = 0.f;
        grid.v[(std::size_t)kSize * grid.vStride() + i] = 0.f;
    }
    ASSERT_TRUE(fluid2DApplyBuoyancy(&grid, p, neverCancel(), kThreads));
    ASSERT_TRUE(fluid2DApplyVorticityConfinement(&grid, p, neverCancel(), kThreads));
    ASSERT_TRUE(fluid2DApplyTurbulence(&grid, p, neverCancel(), kThreads));

    for (int j = 0; j < kSize; ++j) {
        EXPECT_EQ(0.f, grid.u[(std::size_t)j * grid.uStride()]);
        EXPECT_EQ(0.f, grid.u[(std::size_t)j * grid.uStride() + kSize]);
    }
    for (int i = 0; i < kSize; ++i) {
        EXPECT_EQ(0.f, grid.v[i]);
        EXPECT_EQ(0.f, grid.v[(std::size_t)kSize * grid.vStride() + i]);
    }
}

TEST(Fluid2DForcesTest, DissipationAndCoolingFollowTheClosedForm)
{
    Fluid2DGrid grid(kSize, kSize);
    for (std::size_t k = 0; k < grid.cellCount(); ++k) {
        grid.density[k] = 1.f + .01f * (float)(k % 17);
        grid.temperature[k] = 5.f - .02f * (float)(k % 11);
    }
    const Fluid2DGrid start = grid;
    Fluid2DForceParams p = paramsWith(.25f);
    p.dissipation = .8f;
    p.cooling = 1.7f;
    const int steps = 6;
    for (int s = 0; s < steps; ++s) {
        ASSERT_TRUE(fluid2DApplyDissipation(&grid, p, neverCancel(), kThreads));
    }

    const double densityKeep = std::exp(-.8 * .25 * steps);
    const double temperatureKeep = std::exp(-1.7 * .25 * steps);
    for (std::size_t k = 0; k < grid.cellCount(); ++k) {
        EXPECT_NEAR(start.density[k] * densityKeep, grid.density[k], 1e-5 * start.density[k]);
        EXPECT_NEAR(start.temperature[k] * temperatureKeep, grid.temperature[k], 1e-5 * start.temperature[k]);
    }
    EXPECT_EQ(start.u, grid.u);
    EXPECT_EQ(start.v, grid.v);
}

TEST(Fluid2DForcesTest, TurbulenceIsDivergenceFreeOnTheFaces)
{
    Fluid2DGrid grid(kSize, kSize);
    Fluid2DForceParams p = paramsWith(1.f);
    p.turbulence = 1.f;
    p.turbulenceScale = 48.f;
    p.turbulenceSeed = 5u;
    p.turbulenceTime = .3f;
    ASSERT_TRUE(fluid2DApplyTurbulence(&grid, p, neverCancel(), kThreads));

    double maxDiv = 0.;
    double maxSpeed = 0.;
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            const double div = (double)grid.u[(std::size_t)j * grid.uStride() + i + 1] - grid.u[(std::size_t)j * grid.uStride() + i]
                + (double)grid.v[(std::size_t)(j + 1) * grid.vStride() + i] - grid.v[(std::size_t)j * grid.vStride() + i];
            maxDiv = std::max(maxDiv, std::fabs(div));
        }
    }
    for (float u : grid.u) {
        maxSpeed = std::max(maxSpeed, (double)std::fabs(u));
    }
    EXPECT_LT(maxDiv, 1e-4);
    EXPECT_GT(maxSpeed, .05);
}

TEST(Fluid2DForcesTest, TurbulenceScalesWithStrengthAndStepAndFollowsTheSeed)
{
    Fluid2DForceParams p = paramsWith(1.f);
    p.turbulence = 1.f;
    p.turbulenceSeed = 3u;
    Fluid2DGrid a(kSize, kSize), b(kSize, kSize), c(kSize, kSize);
    ASSERT_TRUE(fluid2DApplyTurbulence(&a, p, neverCancel(), kThreads));
    p.turbulence = 2.f;
    p.dt = .5f;
    ASSERT_TRUE(fluid2DApplyTurbulence(&b, p, neverCancel(), kThreads));
    p.dt = 1.f;
    p.turbulenceSeed = 4u;
    ASSERT_TRUE(fluid2DApplyTurbulence(&c, p, neverCancel(), kThreads));

    EXPECT_EQ(a.u, b.u);
    EXPECT_EQ(a.v, b.v);
    EXPECT_GT(maxAbsDiff(a.u, c.u), 1e-3);
}

TEST(Fluid2DForcesTest, ConfinementIsZeroOnAUniformField)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.u.begin(), grid.u.end(), 1.3f);
    std::fill(grid.v.begin(), grid.v.end(), -.7f);
    const Fluid2DGrid start = grid;
    Fluid2DForceParams p = paramsWith(1.f);
    p.vorticity = 5.f;
    ASSERT_TRUE(fluid2DApplyVorticityConfinement(&grid, p, neverCancel(), kThreads));

    EXPECT_EQ(start.u, grid.u);
    EXPECT_EQ(start.v, grid.v);
}

TEST(Fluid2DForcesTest, ConfinementActsOnAVortexOnlyWhenEnabled)
{
    const Fluid2DGrid start = vortexGrid();
    Fluid2DGrid off = start;
    Fluid2DForceParams p = paramsWith(1.f);
    ASSERT_TRUE(fluid2DApplyVorticityConfinement(&off, p, neverCancel(), kThreads));
    EXPECT_EQ(start.u, off.u);
    EXPECT_EQ(start.v, off.v);

    Fluid2DGrid on = start;
    p.vorticity = .5f;
    ASSERT_TRUE(fluid2DApplyVorticityConfinement(&on, p, neverCancel(), kThreads));
    EXPECT_GT(maxAbsDiff(start.u, on.u), 1e-3);

    Fluid2DGrid again = start;
    p.vorticity = 1.f;
    ASSERT_TRUE(fluid2DApplyVorticityConfinement(&again, p, neverCancel(), kThreads));
    double dOn = 0., dAgain = 0.;
    for (std::size_t k = 0; k < start.u.size(); ++k) {
        dOn += std::fabs(on.u[k] - start.u[k]);
        dAgain += std::fabs(again.u[k] - start.u[k]);
    }
    EXPECT_NEAR(2. * dOn, dAgain, 1e-3 * dAgain);
}

TEST(Fluid2DForcesTest, SourcesRaiseButNeverLowerAndSkipSolidCells)
{
    Fluid2DGrid grid(kSize, kSize);
    std::vector<float> srcD(grid.cellCount(), .6f);
    std::vector<float> srcT(grid.cellCount(), 3.f);
    std::vector<float> solid(grid.cellCount(), 0.f);
    grid.density[0] = 2.f;
    solid[1] = 1.f;
    ASSERT_TRUE(fluid2DInjectSources(&grid, srcD.data(), srcT.data(), nullptr, solid.data(), Fluid2DForceParams(), neverCancel(), kThreads));

    EXPECT_EQ(2.f, grid.density[0]);
    EXPECT_EQ(3.f, grid.temperature[0]);
    EXPECT_EQ(0.f, grid.density[1]);
    EXPECT_EQ(0.f, grid.temperature[1]);
    EXPECT_EQ(.6f, grid.density[2]);
    EXPECT_EQ(3.f, grid.temperature[2]);

    Fluid2DGrid densityOnly(kSize, kSize);
    ASSERT_TRUE(fluid2DInjectSources(&densityOnly, srcD.data(), nullptr, nullptr, nullptr, Fluid2DForceParams(), neverCancel(), kThreads));
    EXPECT_EQ(.6f, densityOnly.density[5]);
    EXPECT_EQ(0.f, densityOnly.temperature[5]);
}

TEST(Fluid2DForcesTest, VelocityInputAddsAnAccelerationOrSetsTheVelocity)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.u.begin(), grid.u.end(), 1.f);
    std::vector<float> ix(grid.cellCount(), 2.f);
    std::vector<float> iy(grid.cellCount(), -1.f);
    Fluid2DForceParams p = paramsWith(.5f);
    p.velocityScale = 3.f;
    Fluid2DGrid added = grid;
    ASSERT_TRUE(fluid2DApplyVelocityInput(&added, ix.data(), iy.data(), p, neverCancel(), kThreads));
    for (float u : added.u) {
        EXPECT_FLOAT_EQ(1.f + .5f * 3.f * 2.f, u);
    }
    for (float v : added.v) {
        EXPECT_FLOAT_EQ(.5f * 3.f * -1.f, v);
    }

    p.velocityMode = eFluid2DVelocityInputSet;
    Fluid2DGrid set = grid;
    ASSERT_TRUE(fluid2DApplyVelocityInput(&set, ix.data(), iy.data(), p, neverCancel(), kThreads));
    for (float u : set.u) {
        EXPECT_FLOAT_EQ(6.f, u);
    }
    for (float v : set.v) {
        EXPECT_FLOAT_EQ(-3.f, v);
    }
}

TEST(Fluid2DForcesTest, VelocityInputIsAveragedOntoTheFacesBetweenCells)
{
    Fluid2DGrid grid(kSize, kSize);
    std::vector<float> ix(grid.cellCount(), 0.f);
    std::vector<float> iy(grid.cellCount(), 0.f);
    ix[(std::size_t)10 * kSize + 7] = 4.f;
    Fluid2DForceParams p = paramsWith(1.f);
    ASSERT_TRUE(fluid2DApplyVelocityInput(&grid, ix.data(), iy.data(), p, neverCancel(), kThreads));

    EXPECT_FLOAT_EQ(2.f, grid.u[(std::size_t)10 * grid.uStride() + 7]);
    EXPECT_FLOAT_EQ(2.f, grid.u[(std::size_t)10 * grid.uStride() + 8]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)10 * grid.uStride() + 6]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)9 * grid.uStride() + 7]);
}

TEST(Fluid2DForcesTest, CollisionClearsSolidCellsAndTheirFaces)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.density.begin(), grid.density.end(), 1.f);
    std::fill(grid.temperature.begin(), grid.temperature.end(), 1.f);
    std::fill(grid.u.begin(), grid.u.end(), 1.f);
    std::fill(grid.v.begin(), grid.v.end(), 1.f);
    std::vector<float> solid(grid.cellCount(), 0.f);
    solid[(std::size_t)10 * kSize + 0] = 1.f;
    solid[(std::size_t)20 * kSize + 12] = 1.f;
    ASSERT_TRUE(fluid2DApplyCollision(&grid, solid.data(), nullptr, nullptr, neverCancel(), kThreads));

    EXPECT_EQ(0.f, grid.density[(std::size_t)20 * kSize + 12]);
    EXPECT_EQ(0.f, grid.temperature[(std::size_t)20 * kSize + 12]);
    EXPECT_EQ(1.f, grid.density[(std::size_t)20 * kSize + 13]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)20 * grid.uStride() + 12]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)20 * grid.uStride() + 13]);
    EXPECT_EQ(1.f, grid.u[(std::size_t)20 * grid.uStride() + 11]);
    EXPECT_EQ(0.f, grid.v[(std::size_t)20 * grid.vStride() + 12]);
    EXPECT_EQ(0.f, grid.v[(std::size_t)21 * grid.vStride() + 12]);
    EXPECT_EQ(1.f, grid.v[(std::size_t)22 * grid.vStride() + 12]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)10 * grid.uStride() + 0]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)10 * grid.uStride() + 1]);
}

TEST(Fluid2DForcesTest, ACollisionValueOfExactlyTheThresholdIsSolid)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.density.begin(), grid.density.end(), 1.f);
    std::vector<float> solid(grid.cellCount(), 0.f);
    solid[(std::size_t)5 * kSize + 5] = kFluid2DSolidThreshold;
    solid[(std::size_t)5 * kSize + 9] = std::nextafter(kFluid2DSolidThreshold, 0.f);
    ASSERT_TRUE(fluid2DApplyCollision(&grid, solid.data(), nullptr, nullptr, neverCancel(), kThreads));

    EXPECT_EQ(0.f, grid.density[(std::size_t)5 * kSize + 5]);
    EXPECT_EQ(1.f, grid.density[(std::size_t)5 * kSize + 9]);
}

TEST(Fluid2DForcesTest, ResultsDoNotDependOnTheThreadCount)
{
    Fluid2DGrid one = vortexGrid();
    std::fill(one.temperature.begin(), one.temperature.end(), 1.f);
    Fluid2DGrid many = one;
    Fluid2DForceParams p = paramsWith(.5f);
    p.buoyancy = 1.f;
    p.vorticity = .7f;
    p.turbulence = .4f;
    for (int threads : { 1, 6 }) {
        Fluid2DGrid& g = (threads == 1) ? one : many;
        ASSERT_TRUE(fluid2DApplyBuoyancy(&g, p, neverCancel(), threads));
        ASSERT_TRUE(fluid2DApplyVorticityConfinement(&g, p, neverCancel(), threads));
        ASSERT_TRUE(fluid2DApplyTurbulence(&g, p, neverCancel(), threads));
    }

    EXPECT_TRUE(one == many);
}

TEST(Fluid2DForcesTest, ACancelledForceLeavesTheGridUntouched)
{
    Fluid2DGrid grid = vortexGrid();
    std::fill(grid.temperature.begin(), grid.temperature.end(), 1.f);
    const Fluid2DGrid start = grid;
    Fluid2DForceParams p = paramsWith(1.f);
    p.buoyancy = 1.f;
    p.vorticity = 1.f;
    p.turbulence = 1.f;
    p.dissipation = 1.f;
    std::vector<float> field(grid.cellCount(), 1.f);
    RenderCancellation cancel([]() { return true; });

    EXPECT_FALSE(fluid2DApplyBuoyancy(&grid, p, cancel, kThreads));
    EXPECT_FALSE(fluid2DApplyVorticityConfinement(&grid, p, cancel, kThreads));
    EXPECT_FALSE(fluid2DApplyTurbulence(&grid, p, cancel, kThreads));
    EXPECT_FALSE(fluid2DApplyDissipation(&grid, p, cancel, kThreads));
    EXPECT_FALSE(fluid2DInjectSources(&grid, field.data(), field.data(), nullptr, nullptr, Fluid2DForceParams(), cancel, kThreads));
    EXPECT_FALSE(fluid2DApplyCollision(&grid, field.data(), nullptr, nullptr, cancel, kThreads));
    EXPECT_FALSE(fluid2DApplyVelocityInput(&grid, field.data(), field.data(), p, cancel, kThreads));
    EXPECT_TRUE(grid == start);
}

TEST(Fluid2DForcesTest, SourceModesAddRaiseOrReplaceEachFieldAtItsScale)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.density.begin(), grid.density.end(), .5f);
    std::fill(grid.temperature.begin(), grid.temperature.end(), .5f);
    std::fill(grid.fuel.begin(), grid.fuel.end(), .5f);
    std::vector<float> source(grid.cellCount(), .2f);
    source[3] = 0.f;
    Fluid2DForceParams p = paramsWith(.5f);
    p.densitySourceMode = eFluid2DSourceAdd;
    p.densitySourceScale = 2.f;
    p.temperatureSourceMode = eFluid2DSourceMax;
    p.temperatureSourceScale = 4.f;
    p.fuelSourceMode = eFluid2DSourceReplace;
    p.fuelSourceScale = 1.f;
    ASSERT_TRUE(fluid2DInjectSources(&grid, source.data(), source.data(), source.data(), nullptr, p, neverCancel(), kThreads));

    EXPECT_FLOAT_EQ(.5f + .5f * 2.f * .2f, grid.density[0]);
    EXPECT_FLOAT_EQ(.8f, grid.temperature[0]);
    EXPECT_FLOAT_EQ(.2f, grid.fuel[0]);
    // Where the source is 0, Replace leaves the field and Max cannot lower it.
    EXPECT_FLOAT_EQ(.5f, grid.fuel[3]);
    EXPECT_FLOAT_EQ(.5f, grid.temperature[3]);
    EXPECT_FLOAT_EQ(.5f, grid.density[3]);
}

TEST(Fluid2DForcesTest, FuelAboveIgnitionBurnsAtTheBurnRateIntoFlameHeatSmokeAndExpansion)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.fuel.begin(), grid.fuel.end(), 1.f);
    // The left half is hot enough to ignite, the right half is not.
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i < kSize / 2; ++i) {
            grid.temperature[(std::size_t)j * kSize + i] = 1.f;
        }
    }
    Fluid2DForceParams p = paramsWith(.5f);
    p.ignitionTemperature = .5f;
    p.burnRate = .8f;
    p.flameLifetime = 2.f;
    p.heatOutput = 3.f;
    p.smokeOutput = .25f;
    p.expansion = 2.f;
    std::vector<float> divergence;
    ASSERT_TRUE(fluid2DApplyCombustion(&grid, p, &divergence, neverCancel(), kThreads));
    ASSERT_EQ(grid.cellCount(), divergence.size());

    const float left = std::exp(-.8f * .5f);
    const float burned = 1.f - left;
    const std::size_t hot = (std::size_t)5 * kSize + 3;
    const std::size_t cold = (std::size_t)5 * kSize + kSize - 3;
    EXPECT_FLOAT_EQ(left, grid.fuel[hot]);
    EXPECT_FLOAT_EQ(1.f + 3.f * burned, grid.temperature[hot]);
    EXPECT_FLOAT_EQ(.25f * burned, grid.density[hot]);
    EXPECT_FLOAT_EQ(burned / .5f, grid.flame[hot]);
    EXPECT_FLOAT_EQ(2.f * burned / .5f, divergence[hot]);
    EXPECT_EQ(1.f, grid.fuel[cold]);
    EXPECT_EQ(0.f, grid.flame[cold]);
    EXPECT_EQ(0.f, divergence[cold]);

    // With nothing left to burn the flame fades over its lifetime.
    std::fill(grid.fuel.begin(), grid.fuel.end(), 0.f);
    const float flame = grid.flame[hot];
    ASSERT_TRUE(fluid2DApplyCombustion(&grid, p, &divergence, neverCancel(), kThreads));
    EXPECT_FLOAT_EQ(flame * std::exp(-.5f / 2.f), grid.flame[hot]);
}

TEST(Fluid2DForcesTest, TotalFuelFallsByTheBurnRateEachStep)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.temperature.begin(), grid.temperature.end(), 1.f);
    for (std::size_t k = 0; k < grid.cellCount(); ++k) {
        grid.fuel[k] = (float)(k % 7) * .1f;
    }
    Fluid2DForceParams p = paramsWith(.25f);
    p.ignitionTemperature = .5f;
    p.burnRate = 1.5f;
    auto total = [](const std::vector<float>& field) {
        double sum = 0.;
        for (float x : field) {
            sum += x;
        }

        return sum;
    };
    double expected = total(grid.fuel);
    for (int step = 0; step < 4; ++step) {
        ASSERT_TRUE(fluid2DApplyCombustion(&grid, p, nullptr, neverCancel(), kThreads));
        expected *= std::exp(-1.5 * .25);
        EXPECT_NEAR(expected, total(grid.fuel), 1e-4 * expected) << "step " << step;
    }
}

TEST(Fluid2DForcesTest, MovingCollidersSetTheirFacesToTheirVelocity)
{
    Fluid2DGrid grid(kSize, kSize);
    std::vector<float> solid(grid.cellCount(), 0.f);
    std::vector<float> cx(grid.cellCount(), 0.f);
    std::vector<float> cy(grid.cellCount(), 0.f);
    const std::size_t a = (std::size_t)20 * kSize + 12;
    solid[a] = 1.f;
    solid[a + 1] = 1.f;
    cx[a] = 2.f;
    cx[a + 1] = 4.f;
    cy[a] = -1.f;
    cy[a + 1] = -1.f;
    ASSERT_TRUE(fluid2DApplyCollision(&grid, solid.data(), cx.data(), cy.data(), neverCancel(), kThreads));

    EXPECT_FLOAT_EQ(2.f, grid.u[(std::size_t)20 * grid.uStride() + 12]);
    EXPECT_FLOAT_EQ(3.f, grid.u[(std::size_t)20 * grid.uStride() + 13]);
    EXPECT_FLOAT_EQ(4.f, grid.u[(std::size_t)20 * grid.uStride() + 14]);
    EXPECT_FLOAT_EQ(-1.f, grid.v[(std::size_t)20 * grid.vStride() + 12]);
    EXPECT_FLOAT_EQ(-1.f, grid.v[(std::size_t)21 * grid.vStride() + 13]);
    EXPECT_EQ(0.f, grid.u[(std::size_t)20 * grid.uStride() + 11]);
}

TEST(Fluid2DForcesTest, SourceVelocityPullsTheFacesByTheSourceWeight)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.u.begin(), grid.u.end(), 1.f);
    std::vector<float> vx(grid.cellCount(), 5.f);
    std::vector<float> vy(grid.cellCount(), -2.f);
    std::vector<float> weight(grid.cellCount(), 0.f);
    const std::size_t full = (std::size_t)10 * kSize + 10;
    weight[full] = 3.f;
    weight[full + 1] = 3.f;
    weight[(std::size_t)30 * kSize + 30] = .5f;
    weight[(std::size_t)30 * kSize + 31] = .5f;
    ASSERT_TRUE(fluid2DApplySourceVelocity(&grid, vx.data(), vy.data(), weight.data(), paramsWith(1.f), neverCancel(), kThreads));

    EXPECT_FLOAT_EQ(5.f, grid.u[(std::size_t)10 * grid.uStride() + 11]);
    EXPECT_FLOAT_EQ(1.f + .5f * 4.f, grid.u[(std::size_t)30 * grid.uStride() + 31]);
    EXPECT_EQ(1.f, grid.u[(std::size_t)5 * grid.uStride() + 5]);
}

TEST(Fluid2DForcesTest, WindRelaxesTheVelocityTowardsItself)
{
    Fluid2DGrid grid(kSize, kSize);
    std::fill(grid.u.begin(), grid.u.end(), 1.f);
    Fluid2DForceParams p = paramsWith(.5f);
    p.windX = 3.f;
    p.windY = -1.f;
    p.windStrength = 2.f;
    ASSERT_TRUE(fluid2DApplyWind(&grid, p, neverCancel(), kThreads));
    const float keep = std::exp(-2.f * .5f);
    for (float u : grid.u) {
        EXPECT_FLOAT_EQ(3.f + (1.f - 3.f) * keep, u);
    }
    for (float v : grid.v) {
        EXPECT_FLOAT_EQ(-1.f + 1.f * keep, v);
    }

    Fluid2DGrid calm(kSize, kSize);
    p.windStrength = 0.f;
    ASSERT_TRUE(fluid2DApplyWind(&calm, p, neverCancel(), kThreads));
    EXPECT_TRUE(calm == Fluid2DGrid(kSize, kSize));
}

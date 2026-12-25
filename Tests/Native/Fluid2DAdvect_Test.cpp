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
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Image.h"
#include "Engine/Nodes/Fluid/Fluid2DAdvect.h"
#include "Engine/Nodes/Fluid/Fluid2DGrid.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 64;
const int kThreads = 4;

Fluid2DGrid
blobGrid(float blobX,
         float blobY,
         float velU,
         float velV)
{
    Fluid2DGrid grid(kSize, kSize);
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            const float dx = i + .5f - blobX;
            const float dy = j + .5f - blobY;
            const float value = std::exp(-(dx * dx + dy * dy) / (2.f * 3.f * 3.f));
            grid.density[(std::size_t)j * kSize + i] = value;
            grid.temperature[(std::size_t)j * kSize + i] = 2.f * value;
        }
    }
    std::fill(grid.u.begin(), grid.u.end(), velU);
    std::fill(grid.v.begin(), grid.v.end(), velV);

    return grid;
}

void
centroid(const std::vector<float>& field,
         double* cx,
         double* cy)
{
    double sum = 0., sx = 0., sy = 0.;
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            const double d = field[(std::size_t)j * kSize + i];
            sum += d;
            sx += d * (i + .5);
            sy += d * (j + .5);
        }
    }
    *cx = sx / sum;
    *cy = sy / sum;
}

bool
advect(Fluid2DGrid* grid,
       Fluid2DAdvectionEnum scheme,
       Fluid2DBoundaryEnum boundary,
       float dt)
{
    Fluid2DAdvectParams params;
    params.scheme = scheme;
    params.boundary = boundary;
    params.dt = dt;
    RenderCancellation cancel([]() { return false; });

    return fluid2DAdvect(grid, params, cancel, kThreads);
}

float
pseudoRandom(std::uint32_t* state)
{
    *state = *state * 1664525u + 1013904223u;

    return (float)(*state >> 8) / (float)(1u << 24);
}
} // anonymous namespace

class Fluid2DAdvectSchemeTest
    : public ::testing::TestWithParam<Fluid2DAdvectionEnum> {
};

TEST_P(Fluid2DAdvectSchemeTest, ABlobMovesByTheVelocityTimesTheStep)
{
    Fluid2DGrid grid = blobGrid(20.f, 28.f, 2.f, 1.f);
    ASSERT_TRUE(advect(&grid, GetParam(), eFluid2DBoundaryOpen, 2.75f));

    double cx, cy;
    centroid(grid.density, &cx, &cy);
    EXPECT_NEAR(20. + 5.5, cx, 0.06);
    EXPECT_NEAR(28. + 2.75, cy, 0.06);
    centroid(grid.temperature, &cx, &cy);
    EXPECT_NEAR(20. + 5.5, cx, 0.06);
    EXPECT_NEAR(28. + 2.75, cy, 0.06);
}

TEST_P(Fluid2DAdvectSchemeTest, AWholeCellShiftIsExact)
{
    const Fluid2DGrid before = blobGrid(20.f, 28.f, 1.f, -2.f);
    Fluid2DGrid grid = before;
    ASSERT_TRUE(advect(&grid, GetParam(), eFluid2DBoundaryOpen, 3.f));
    for (int j = 8; j < 56; ++j) {
        for (int i = 8; i < 56; ++i) {
            const float moved = grid.density[(std::size_t)j * kSize + i];
            const float original = before.density[(std::size_t)(j + 6) * kSize + (i - 3)];
            EXPECT_NEAR(original, moved, 1e-5f);
        }
    }
}

TEST_P(Fluid2DAdvectSchemeTest, TheLimiterKeepsValuesInTheSourceRange)
{
    Fluid2DGrid grid(kSize, kSize);
    std::uint32_t state = 12345u;
    for (std::size_t k = 0; k < grid.density.size(); ++k) {
        grid.density[k] = (pseudoRandom(&state) < .5f) ? 0.25f : 0.75f;
        grid.temperature[k] = pseudoRandom(&state);
    }
    // A rotation about the centre, strong enough to trace several cells.
    for (int j = 0; j < kSize; ++j) {
        for (int i = 0; i <= kSize; ++i) {
            grid.u[(std::size_t)j * (kSize + 1) + i] = -0.1f * (j + .5f - kSize / 2);
        }
    }
    for (int j = 0; j <= kSize; ++j) {
        for (int i = 0; i < kSize; ++i) {
            grid.v[(std::size_t)j * kSize + i] = 0.1f * (i + .5f - kSize / 2);
        }
    }
    for (int step = 0; step < 4; ++step) {
        ASSERT_TRUE(advect(&grid, GetParam(), eFluid2DBoundaryOpen, 1.f));
    }
    const std::pair<std::vector<float>::const_iterator, std::vector<float>::const_iterator> d = std::minmax_element(grid.density.begin(), grid.density.end());
    EXPECT_GE(*d.first, 0.25f - 1e-6f);
    EXPECT_LE(*d.second, 0.75f + 1e-6f);
    const std::pair<std::vector<float>::const_iterator, std::vector<float>::const_iterator> t = std::minmax_element(grid.temperature.begin(), grid.temperature.end());
    EXPECT_GE(*t.first, -1e-6f);
    EXPECT_LE(*t.second, 1.f + 1e-6f);
}

TEST_P(Fluid2DAdvectSchemeTest, ClosedWallsHaveNoNormalVelocity)
{
    Fluid2DGrid grid = blobGrid(32.f, 32.f, 1.f, 1.f);
    ASSERT_TRUE(advect(&grid, GetParam(), eFluid2DBoundaryClosed, 1.f));
    for (int j = 0; j < kSize; ++j) {
        EXPECT_EQ(0.f, grid.u[(std::size_t)j * (kSize + 1)]);
        EXPECT_EQ(0.f, grid.u[(std::size_t)j * (kSize + 1) + kSize]);
    }
    for (int i = 0; i < kSize; ++i) {
        EXPECT_EQ(0.f, grid.v[i]);
        EXPECT_EQ(0.f, grid.v[(std::size_t)kSize * kSize + i]);
    }
}

TEST_P(Fluid2DAdvectSchemeTest, PaddedBringsInNothingAndOpenRepeatsTheEdge)
{
    Fluid2DGrid padded(kSize, kSize);
    std::fill(padded.density.begin(), padded.density.end(), 1.f);
    std::fill(padded.u.begin(), padded.u.end(), 1.f);
    Fluid2DGrid open = padded;
    ASSERT_TRUE(advect(&padded, GetParam(), eFluid2DBoundaryPadded, 2.f));
    ASSERT_TRUE(advect(&open, GetParam(), eFluid2DBoundaryOpen, 2.f));
    const std::size_t row = 10 * (std::size_t)kSize;
    EXPECT_NEAR(0.f, padded.density[row], 1e-6f);
    EXPECT_NEAR(1.f, open.density[row], 1e-6f);
    EXPECT_NEAR(1.f, padded.density[row + 5], 1e-6f);
}

INSTANTIATE_TEST_CASE_P(Schemes, Fluid2DAdvectSchemeTest,
                        ::testing::Values(eFluid2DAdvectionSemiLagrangian, eFluid2DAdvectionMacCormack, eFluid2DAdvectionBfecc));

TEST(Fluid2DAdvectTest, MacCormackAndBfeccKeepAPeakSharperThanSemiLagrangian)
{
    double peak[3];
    const Fluid2DAdvectionEnum schemes[3] = { eFluid2DAdvectionSemiLagrangian, eFluid2DAdvectionMacCormack, eFluid2DAdvectionBfecc };
    for (int s = 0; s < 3; ++s) {
        Fluid2DGrid grid = blobGrid(16.f, 32.f, 1.f, 0.f);
        for (int step = 0; step < 8; ++step) {
            ASSERT_TRUE(advect(&grid, schemes[s], eFluid2DBoundaryOpen, 0.5f));
        }
        peak[s] = *std::max_element(grid.density.begin(), grid.density.end());
    }
    EXPECT_GT(peak[1], peak[0]);
    EXPECT_GT(peak[2], peak[0]);
}

TEST(Fluid2DAdvectTest, ACancelledStepLeavesTheGridUntouched)
{
    const Fluid2DGrid before = blobGrid(20.f, 28.f, 2.f, 1.f);
    Fluid2DGrid grid = before;
    Fluid2DAdvectParams params;
    params.scheme = eFluid2DAdvectionBfecc;
    RenderCancellation cancel([]() { return true; });
    EXPECT_FALSE(fluid2DAdvect(&grid, params, cancel, kThreads));
    EXPECT_TRUE(before == grid);
}

TEST(Fluid2DGridTest, PackAndUnpackRoundTripExactly)
{
    Fluid2DGrid grid(13, 7);
    std::uint32_t state = 99u;
    for (std::vector<float>* field : { &grid.density, &grid.temperature, &grid.fuel, &grid.flame, &grid.u, &grid.v }) {
        for (float& value : *field) {
            value = pseudoRandom(&state) * 8.f - 4.f;
        }
    }
    const int origins[2][2] = { { 0, 0 }, { -5, 11 } };
    for (int o = 0; o < 2; ++o) {
        const ImagePtr image = fluid2DPack(grid, origins[o][0], origins[o][1]);
        ASSERT_TRUE(image.get() != nullptr);
        EXPECT_TRUE(fluid2DPackedBounds(13, 7, origins[o][0], origins[o][1]) == image->getBounds());
        EXPECT_EQ(14, image->getBounds().width());
        EXPECT_EQ(16, image->getBounds().height());
        Fluid2DGrid back;
        ASSERT_TRUE(fluid2DUnpack(*image, &back));
        EXPECT_TRUE(grid == back);
    }
}

TEST(Fluid2DGridTest, ASmokeOnlyGridPacksWithoutTheFireBlock)
{
    Fluid2DGrid grid(13, 7);
    std::uint32_t state = 7u;
    for (std::vector<float>* field : { &grid.density, &grid.temperature, &grid.u, &grid.v }) {
        for (float& value : *field) {
            value = pseudoRandom(&state) * 8.f - 4.f;
        }
    }
    const ImagePtr image = fluid2DPack(grid, -3, 4);
    ASSERT_TRUE(image.get() != nullptr);
    EXPECT_TRUE(fluid2DPackedBounds(13, 7, -3, 4, false) == image->getBounds());
    EXPECT_EQ(14, image->getBounds().width());
    EXPECT_EQ(8, image->getBounds().height());
    Fluid2DGrid back;
    ASSERT_TRUE(fluid2DUnpack(*image, &back));
    EXPECT_TRUE(grid == back);

    // Fuel in a single cell brings the fire block back.
    grid.fuel[0] = 0.5f;
    const ImagePtr withFuel = fluid2DPack(grid);
    ASSERT_TRUE(withFuel.get() != nullptr);
    EXPECT_EQ(16, withFuel->getBounds().height());
    ASSERT_TRUE(fluid2DUnpack(*withFuel, &back));
    EXPECT_TRUE(grid == back);
}

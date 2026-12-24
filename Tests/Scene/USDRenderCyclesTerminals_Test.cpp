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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>

#include <gtest/gtest.h>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"

NATRON_NAMESPACE_USING
using namespace CyclesShaderTestUtils;

namespace {
// A render that differs from another by at least this mean per channel changed; one within
// kSameMean of it did not. Cycles renders a scene the same way twice with a fixed seed.
const double kChangedMean = 0.01;
const double kSameMean = 1e-3;
} // anon namespace

class USDRenderCyclesTerminalsTest
    : public CyclesShaderTest {
protected:
    // A diffuse surface displaced by sine bands 0.3 units high, about three across the plane. The
    // material keeps the default Bump method, which only tilts the shading normal: a height with a
    // slope everywhere, unlike a checker's flat steps, changes the shading of the whole plane.
    void displacedPlane(NodePtr* displacement)
    {
        ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
        NodePtr diffuse = shader("cycles_diffuse_bsdf");
        NodePtr wave = shader("cycles_wave_texture");
        *displacement = shader("cycles_displacement");
        ASSERT_TRUE(diffuse && wave && *displacement);
        ASSERT_TRUE(set(diffuse, "color", { 0.8, 0.8, 0.8 }));
        ASSERT_TRUE(set(wave, "scale", { 0.25 }));
        ASSERT_TRUE(set(*displacement, "scale", { 0.3 }));
        ASSERT_TRUE(connect(wave, "fac", *displacement, "height"));
        ASSERT_TRUE(connectTerminal(diffuse, "BSDF", "cycles_surface"));
    }
};

// The Cycles Displacement terminal moves the shading of the plane by the bands, and taking the
// shader off it gives back the plane without it.
TEST_F(USDRenderCyclesTerminalsTest, GoldenDisplacementTerminalChangesTheRenderUntilItIsRemoved)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    NodePtr displacement;
    displacedPlane(&displacement);
    if (HasFatalFailure()) {
        return;
    }
    CyclesRender plain;
    ASSERT_TRUE(render(&plain));

    ASSERT_TRUE(connectTerminal(displacement, "displacement", "cycles_displacement"));
    CyclesRender displaced;
    ASSERT_TRUE(render(&displaced));
    EXPECT_TRUE(displaced.warning.empty()) << displaced.warning;
    EXPECT_GT(meanDifference(plain, displaced), kChangedMean);
    ProjectionTestUtils::matchGoldenCrop(displaced.rgba, RectI(0, 0, kSize, kSize), "cycles-terminals-displacement");

    ASSERT_TRUE(disconnectTerminal("cycles_displacement"));
    CyclesRender removed;
    ASSERT_TRUE(render(&removed));
    EXPECT_LT(meanDifference(plain, removed), kSameMean);
}

// A scatter volume on the Cycles Volume terminal fills the box, whose surface is transparent, and
// taking it off leaves nothing to see.
TEST_F(USDRenderCyclesTerminalsTest, GoldenVolumeTerminalFillsTheBoxUntilItIsRemoved)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kBoxFixture, kBox));
    NodePtr transparent = shader("cycles_transparent_bsdf");
    NodePtr volume = shader("cycles_scatter_volume");
    ASSERT_TRUE(transparent && volume);
    ASSERT_TRUE(set(transparent, "color", { 1., 1., 1. }));
    ASSERT_TRUE(set(volume, "density", { 2. }));
    ASSERT_TRUE(connectTerminal(transparent, "BSDF", "cycles_surface"));

    CyclesRender empty;
    ASSERT_TRUE(render(&empty));
    EXPECT_LT(pixelAt(empty, kSize / 2, kSize / 2)[3], 0.02f);

    ASSERT_TRUE(connectTerminal(volume, "volume", "cycles_volume"));
    CyclesRender filled;
    ASSERT_TRUE(render(&filled));
    EXPECT_TRUE(filled.warning.empty()) << filled.warning;
    EXPECT_GT(pixelAt(filled, kSize / 2, kSize / 2)[3], 0.3f);
    ProjectionTestUtils::matchGoldenCrop(filled.rgba, RectI(0, 0, kSize, kSize), "cycles-terminals-volume");

    ASSERT_TRUE(disconnectTerminal("cycles_volume"));
    CyclesRender removed;
    ASSERT_TRUE(render(&removed));
    EXPECT_LT(meanDifference(empty, removed), kSameMean);
}

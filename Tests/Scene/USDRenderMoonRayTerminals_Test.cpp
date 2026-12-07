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

#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

namespace {
// A render that differs from another by at least this mean per channel changed; one within
// kSameMean of it did not. MoonRay renders a scene the same way twice at a fixed sample count.
const double kChangedMean = 0.01;
const double kSameMean = 1e-3;
} // anon namespace

class USDRenderMoonRayTerminalsTest
    : public MoonRayShaderTest {
protected:
    // A grey DwaBaseMaterial on the plane, and a normal displacement of noise 0.3 units high.
    void displacedPlane(NodePtr* displacement)
    {
        ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
        NodePtr material = shader("DwaBaseMaterial");
        NodePtr noise = shader("NoiseMap_v2");
        *displacement = shader("NormalDisplacement");
        ASSERT_TRUE(material && noise && *displacement);
        ASSERT_TRUE(set(material, "albedo", { 0.8, 0.8, 0.8 }));
        ASSERT_TRUE(set(noise, "frequency_multiplier", { 2. }));
        ASSERT_TRUE(set(*displacement, "height_multiplier", { 0.3 }));
        ASSERT_TRUE(connect(noise, "out", *displacement, "height"));
        ASSERT_TRUE(connectTerminal(material, "out", "moonray_surface"));
    }
};

// The MoonRay Displacement terminal moves the plane's surface by the noise, and taking the shader off
// it gives back the flat plane.
TEST_F(USDRenderMoonRayTerminalsTest, GoldenDisplacementTerminalChangesTheRenderUntilItIsRemoved)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr displacement;
    displacedPlane(&displacement);
    if (HasFatalFailure()) {
        return;
    }
    MoonRayRender plain;
    ASSERT_TRUE(render(&plain));

    ASSERT_TRUE(connectTerminal(displacement, "out", "moonray_displacement"));
    MoonRayRender displaced;
    ASSERT_TRUE(render(&displaced));
    EXPECT_TRUE(displaced.warning.empty()) << displaced.warning;
    EXPECT_GT(meanDifference(plain, displaced), kChangedMean);
    ProjectionTestUtils::matchGoldenCrop(displaced.rgba, RectI(0, 0, kSize, kSize), "moonray-terminals-displacement");

    ASSERT_TRUE(disconnectTerminal("moonray_displacement"));
    MoonRayRender removed;
    ASSERT_TRUE(render(&removed));
    EXPECT_LT(meanDifference(plain, removed), kSameMean);
}

// A volume on the MoonRay Volume terminal of a material with no surface fills the box, and taking
// it off leaves the box without it.
TEST_F(USDRenderMoonRayTerminalsTest, GoldenVolumeTerminalFillsTheBoxUntilItIsRemoved)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kBoxFixture, kBox));
    NodePtr volume = shader("BaseVolume");
    ASSERT_TRUE(bool(volume));
    ASSERT_TRUE(set(volume, "diffuse_color", { 0.9, 0.5, 0.2 }));
    ASSERT_TRUE(set(volume, "attenuation_intensity", { 2. }));
    MoonRayRender empty;
    ASSERT_TRUE(render(&empty));

    ASSERT_TRUE(connectTerminal(volume, "out", "moonray_volume"));
    MoonRayRender filled;
    ASSERT_TRUE(render(&filled));
    EXPECT_TRUE(filled.warning.empty()) << filled.warning;
    EXPECT_GT(meanDifference(empty, filled), kChangedMean);
    EXPECT_GT(pixelAt(filled, kSize / 2, kSize / 2)[3], 0.3f);
    ProjectionTestUtils::matchGoldenCrop(filled.rgba, RectI(0, 0, kSize, kSize), "moonray-terminals-volume");

    ASSERT_TRUE(disconnectTerminal("moonray_volume"));
    MoonRayRender removed;
    ASSERT_TRUE(render(&removed));
    EXPECT_LT(meanDifference(empty, removed), kSameMean);
}

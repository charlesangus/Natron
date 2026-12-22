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

#include "Engine/Nodes/Scene/RenderSettingsPrim.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
GfFrustum
makeFrustum(bool perspective)
{
    GfFrustum f;

    f.SetProjectionType(perspective ? GfFrustum::Perspective : GfFrustum::Orthographic);
    f.SetWindow(GfRange2d(GfVec2d(-2., -1.), GfVec2d(2., 1.)));
    f.SetNearFar(GfRange1d(1., 100.));

    return f;
}

class DataWindowTest : public ::testing::TestWithParam<bool> {
};
} // namespace

TEST_P(DataWindowTest, FullWindowIsFullFrame)
{
    const GfFrustum full = makeFrustum(GetParam());
    RenderSettingsPrim::PixelRect rect;
    GfFrustum narrowed;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::narrowToDataWindow(full, GfVec4f(0.f, 0.f, 1.f, 1.f), GfVec2i(200, 100), &rect, &narrowed, &error));
    EXPECT_EQ(0, rect.xmin);
    EXPECT_EQ(0, rect.ymin);
    EXPECT_EQ(200, rect.xmax);
    EXPECT_EQ(100, rect.ymax);
    EXPECT_EQ(full.GetWindow(), narrowed.GetWindow());
    EXPECT_EQ(full.GetProjectionType(), narrowed.GetProjectionType());
    EXPECT_EQ(full.GetNearFar(), narrowed.GetNearFar());
}

TEST_P(DataWindowTest, CentredHalf)
{
    RenderSettingsPrim::PixelRect rect;
    GfFrustum narrowed;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::narrowToDataWindow(makeFrustum(GetParam()), GfVec4f(0.25f, 0.25f, 0.75f, 0.75f), GfVec2i(200, 100), &rect, &narrowed, &error));
    EXPECT_EQ(50, rect.xmin);
    EXPECT_EQ(25, rect.ymin);
    EXPECT_EQ(150, rect.xmax);
    EXPECT_EQ(75, rect.ymax);
    EXPECT_EQ(100, rect.width());
    EXPECT_EQ(50, rect.height());
    EXPECT_DOUBLE_EQ(-1., narrowed.GetWindow().GetMin()[0]);
    EXPECT_DOUBLE_EQ(-0.5, narrowed.GetWindow().GetMin()[1]);
    EXPECT_DOUBLE_EQ(1., narrowed.GetWindow().GetMax()[0]);
    EXPECT_DOUBLE_EQ(0.5, narrowed.GetWindow().GetMax()[1]);
}

TEST_P(DataWindowTest, FractionalEdgesRoundOutwardAndFrustumFollows)
{
    RenderSettingsPrim::PixelRect rect;
    GfFrustum narrowed;
    std::string error;

    // 0.105 * 100 = 10.5, 0.395 * 100 = 39.5, 0.2 * 200 = 40 on a pixel, 0.601 * 200 = 120.2.
    ASSERT_TRUE(RenderSettingsPrim::narrowToDataWindow(makeFrustum(GetParam()), GfVec4f(0.2f, 0.105f, 0.601f, 0.395f), GfVec2i(200, 100), &rect, &narrowed, &error));
    EXPECT_EQ(40, rect.xmin);
    EXPECT_EQ(10, rect.ymin);
    EXPECT_EQ(121, rect.xmax);
    EXPECT_EQ(40, rect.ymax);
    EXPECT_NEAR(-2. + 4. * (40. / 200.), narrowed.GetWindow().GetMin()[0], 1e-12);
    EXPECT_NEAR(-1. + 2. * (10. / 100.), narrowed.GetWindow().GetMin()[1], 1e-12);
    EXPECT_NEAR(-2. + 4. * (121. / 200.), narrowed.GetWindow().GetMax()[0], 1e-12);
    EXPECT_NEAR(-1. + 2. * (40. / 100.), narrowed.GetWindow().GetMax()[1], 1e-12);
}

TEST_P(DataWindowTest, OverscanReachesPastTheFrame)
{
    RenderSettingsPrim::PixelRect rect;
    GfFrustum narrowed;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::narrowToDataWindow(makeFrustum(GetParam()), GfVec4f(-0.1f, -0.1f, 1.1f, 1.1f), GfVec2i(200, 100), &rect, &narrowed, &error));
    EXPECT_EQ(-20, rect.xmin);
    EXPECT_EQ(-10, rect.ymin);
    EXPECT_EQ(220, rect.xmax);
    EXPECT_EQ(110, rect.ymax);
    EXPECT_NEAR(-2.4, narrowed.GetWindow().GetMin()[0], 1e-12);
    EXPECT_NEAR(-1.2, narrowed.GetWindow().GetMin()[1], 1e-12);
    EXPECT_NEAR(2.4, narrowed.GetWindow().GetMax()[0], 1e-12);
    EXPECT_NEAR(1.2, narrowed.GetWindow().GetMax()[1], 1e-12);
}

TEST_P(DataWindowTest, EmptyAndInvertedAreReported)
{
    const GfVec4f bad[] = { GfVec4f(0.5f, 0.f, 0.5f, 1.f), GfVec4f(0.f, 0.5f, 1.f, 0.5f), GfVec4f(0.8f, 0.f, 0.2f, 1.f), GfVec4f(0.f, 0.9f, 1.f, 0.1f) };

    for (const GfVec4f& ndc : bad) {
        RenderSettingsPrim::PixelRect rect;
        GfFrustum narrowed;
        std::string error;

        EXPECT_FALSE(RenderSettingsPrim::narrowToDataWindow(makeFrustum(GetParam()), ndc, GfVec2i(200, 100), &rect, &narrowed, &error));
        EXPECT_NE(std::string::npos, error.find("Data Window is empty"));
    }
}

INSTANTIATE_TEST_CASE_P(Projections, DataWindowTest, ::testing::Values(false, true));

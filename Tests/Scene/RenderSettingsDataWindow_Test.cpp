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

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

TEST(RenderSettingsDataWindowTest, FullWindowIsFullFrame)
{
    RenderSettingsPrim::PixelRect rect;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::dataWindowPixels(GfVec4f(0.f, 0.f, 1.f, 1.f), GfVec2i(200, 100), &rect, &error));
    EXPECT_EQ(0, rect.xmin);
    EXPECT_EQ(0, rect.ymin);
    EXPECT_EQ(200, rect.xmax);
    EXPECT_EQ(100, rect.ymax);
}

TEST(RenderSettingsDataWindowTest, CentredHalf)
{
    RenderSettingsPrim::PixelRect rect;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::dataWindowPixels(GfVec4f(0.25f, 0.25f, 0.75f, 0.75f), GfVec2i(200, 100), &rect, &error));
    EXPECT_EQ(50, rect.xmin);
    EXPECT_EQ(25, rect.ymin);
    EXPECT_EQ(150, rect.xmax);
    EXPECT_EQ(75, rect.ymax);
    EXPECT_EQ(100, rect.width());
    EXPECT_EQ(50, rect.height());
}

TEST(RenderSettingsDataWindowTest, FractionalEdgesRoundOutward)
{
    RenderSettingsPrim::PixelRect rect;
    std::string error;

    // 0.105 * 100 = 10.5, 0.395 * 100 = 39.5, 0.2 * 200 = 40 on a pixel, 0.601 * 200 = 120.2.
    ASSERT_TRUE(RenderSettingsPrim::dataWindowPixels(GfVec4f(0.2f, 0.105f, 0.601f, 0.395f), GfVec2i(200, 100), &rect, &error));
    EXPECT_EQ(40, rect.xmin);
    EXPECT_EQ(10, rect.ymin);
    EXPECT_EQ(121, rect.xmax);
    EXPECT_EQ(40, rect.ymax);
}

TEST(RenderSettingsDataWindowTest, OverscanReachesPastTheFrame)
{
    RenderSettingsPrim::PixelRect rect;
    std::string error;

    ASSERT_TRUE(RenderSettingsPrim::dataWindowPixels(GfVec4f(-0.1f, -0.1f, 1.1f, 1.1f), GfVec2i(200, 100), &rect, &error));
    EXPECT_EQ(-20, rect.xmin);
    EXPECT_EQ(-10, rect.ymin);
    EXPECT_EQ(220, rect.xmax);
    EXPECT_EQ(110, rect.ymax);
}

TEST(RenderSettingsDataWindowTest, EmptyAndInvertedAreReported)
{
    const GfVec4f bad[] = { GfVec4f(0.5f, 0.f, 0.5f, 1.f), GfVec4f(0.f, 0.5f, 1.f, 0.5f), GfVec4f(0.8f, 0.f, 0.2f, 1.f), GfVec4f(0.f, 0.9f, 1.f, 0.1f) };

    for (const GfVec4f& ndc : bad) {
        RenderSettingsPrim::PixelRect rect;
        std::string error;

        EXPECT_FALSE(RenderSettingsPrim::dataWindowPixels(ndc, GfVec2i(200, 100), &rect, &error));
        EXPECT_NE(std::string::npos, error.find("Data Window is empty"));
    }
}

TEST(RenderSettingsDataWindowTest, WindowFramingPlacesTheWindowInTheFrame)
{
    HydraRender::PixelWindow window;
    window.frameWidth = 200;
    window.frameHeight = 100;
    window.x1 = 50;
    window.y1 = 25;
    window.x2 = 150;
    window.y2 = 75;

    const CameraUtilFraming framing = HydraRender::windowFraming(window);
    EXPECT_EQ(0, framing.dataWindow.GetMinX());
    EXPECT_EQ(0, framing.dataWindow.GetMinY());
    EXPECT_EQ(100, framing.dataWindow.GetWidth());
    EXPECT_EQ(50, framing.dataWindow.GetHeight());
    // The display window is the whole frame, its top row 25 rows above the image's top row.
    EXPECT_FLOAT_EQ(-50.f, framing.displayWindow.GetMin()[0]);
    EXPECT_FLOAT_EQ(-25.f, framing.displayWindow.GetMin()[1]);
    EXPECT_FLOAT_EQ(150.f, framing.displayWindow.GetMax()[0]);
    EXPECT_FLOAT_EQ(75.f, framing.displayWindow.GetMax()[1]);
}

TEST(RenderSettingsDataWindowTest, WindowFramingOfOverscan)
{
    HydraRender::PixelWindow window;
    window.frameWidth = 200;
    window.frameHeight = 100;
    window.x1 = -20;
    window.y1 = -10;
    window.x2 = 220;
    window.y2 = 110;

    const CameraUtilFraming framing = HydraRender::windowFraming(window);
    EXPECT_EQ(240, framing.dataWindow.GetWidth());
    EXPECT_EQ(120, framing.dataWindow.GetHeight());
    EXPECT_FLOAT_EQ(20.f, framing.displayWindow.GetMin()[0]);
    EXPECT_FLOAT_EQ(10.f, framing.displayWindow.GetMin()[1]);
    EXPECT_FLOAT_EQ(220.f, framing.displayWindow.GetMax()[0]);
    EXPECT_FLOAT_EQ(110.f, framing.displayWindow.GetMax()[1]);
}

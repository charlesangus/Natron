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

#include <cmath>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/CameraExposure.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
UsdGeomCamera
defineCamera(const UsdStageRefPtr& stage)
{
    return UsdGeomCamera::Define(stage, SdfPath("/World/Cam"));
}

CameraExposure
readAt(const UsdGeomCamera& camera,
       double time = 0.)
{
    return CameraExposureOps::read(camera, UsdTimeCode(time));
}
} // namespace

TEST(CameraExposureTest, MinusTenStopsScalesByTwoToTheMinusTen)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateExposureAttr().Set(-10.f);

    const CameraExposure exposure = readAt(camera);
    EXPECT_TRUE(exposure.authored);
    EXPECT_NEAR(std::pow(2., -10.), exposure.scale, 1e-9);
    EXPECT_NEAR(-10., exposure.stops, 1e-5);
}

TEST(CameraExposureTest, AllFiveTermsCombineAsTheFormulaSays)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateExposureAttr().Set(1.5f);
    camera.CreateExposureTimeAttr().Set(0.5f);
    camera.CreateExposureIsoAttr().Set(400.f);
    camera.CreateExposureFStopAttr().Set(4.f);
    camera.CreateExposureResponsivityAttr().Set(2.f);

    const double expected = 2. * 0.5 * (400. / 100.) * std::pow(2., 1.5) / (4. * 4.);
    const CameraExposure exposure = readAt(camera);
    EXPECT_TRUE(exposure.authored);
    EXPECT_NEAR(expected, exposure.scale, expected * 1e-5);
    EXPECT_NEAR(std::log2(expected), exposure.stops, 1e-5);
}

TEST(CameraExposureTest, EachTermAloneScalesByItsOwnFactor)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);

    camera.CreateExposureTimeAttr().Set(0.25f);
    EXPECT_NEAR(0.25, readAt(camera).scale, 1e-6);
    camera.GetExposureTimeAttr().Clear();

    camera.CreateExposureIsoAttr().Set(800.f);
    EXPECT_NEAR(8., readAt(camera).scale, 1e-5);
    camera.GetExposureIsoAttr().Clear();

    camera.CreateExposureResponsivityAttr().Set(3.f);
    EXPECT_NEAR(3., readAt(camera).scale, 1e-5);
    camera.GetExposureResponsivityAttr().Clear();

    camera.CreateExposureFStopAttr().Set(2.f);
    EXPECT_NEAR(0.25, readAt(camera).scale, 1e-6);
}

TEST(CameraExposureTest, DepthOfFieldFStopAndShutterChangeNothing)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateExposureAttr().Set(2.f);
    const CameraExposure before = readAt(camera);

    camera.CreateFStopAttr().Set(0.7f);
    camera.CreateShutterOpenAttr().Set(-0.5);
    camera.CreateShutterCloseAttr().Set(0.5);
    const CameraExposure after = readAt(camera);

    EXPECT_TRUE(after.authored);
    EXPECT_NEAR(4., after.scale, 1e-5);
    EXPECT_TRUE(before == after);
}

TEST(CameraExposureTest, DepthOfFieldAttributesAloneAuthorNothing)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateFStopAttr().Set(2.8f);
    camera.CreateShutterOpenAttr().Set(-0.25);
    camera.CreateShutterCloseAttr().Set(0.25);

    const CameraExposure exposure = readAt(camera);
    EXPECT_FALSE(exposure.authored);
    EXPECT_EQ(1., exposure.scale);
    EXPECT_EQ(0., exposure.stops);
}

TEST(CameraExposureTest, NoExposureAttributesGiveScaleOneAndNotAuthored)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);

    const CameraExposure exposure = readAt(camera);
    EXPECT_FALSE(exposure.authored);
    EXPECT_EQ(1., exposure.scale);
    EXPECT_EQ(0., exposure.stops);
}

TEST(CameraExposureTest, AnInvalidCameraGivesScaleOneAndNotAuthored)
{
    const CameraExposure exposure = readAt(UsdGeomCamera());
    EXPECT_FALSE(exposure.authored);
    EXPECT_EQ(1., exposure.scale);
    EXPECT_EQ(0., exposure.stops);
}

TEST(CameraExposureTest, AnExposureFStopOfZeroGivesScaleOne)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateExposureFStopAttr().Set(0.f);

    const CameraExposure exposure = readAt(camera);
    EXPECT_TRUE(exposure.authored);
    EXPECT_EQ(1., exposure.scale);
    EXPECT_EQ(0., exposure.stops);
}

TEST(CameraExposureTest, ANonPositiveScaleGivesScaleOne)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    camera.CreateExposureResponsivityAttr().Set(0.f);

    const CameraExposure exposure = readAt(camera);
    EXPECT_TRUE(exposure.authored);
    EXPECT_EQ(1., exposure.scale);
    EXPECT_EQ(0., exposure.stops);
}

TEST(CameraExposureTest, AnAnimatedValueDiffersPerFrame)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdGeomCamera camera = defineCamera(stage);
    const UsdAttribute attribute = camera.CreateExposureAttr();
    attribute.Set(0.f, UsdTimeCode(1.));
    attribute.Set(-3.f, UsdTimeCode(11.));

    const CameraExposure first = readAt(camera, 1.);
    const CameraExposure last = readAt(camera, 11.);
    const CameraExposure middle = readAt(camera, 6.);
    EXPECT_TRUE(first.authored);
    EXPECT_NEAR(1., first.scale, 1e-6);
    EXPECT_NEAR(0.125, last.scale, 1e-6);
    EXPECT_NEAR(-3., last.stops, 1e-5);
    EXPECT_LT(middle.scale, first.scale);
    EXPECT_GT(middle.scale, last.scale);
}

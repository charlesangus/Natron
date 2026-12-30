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

#include <cmath>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"

NATRON_NAMESPACE_USING

namespace {
constexpr double kTolerance = 1e-6;

struct UvPoint {
    double x;
    double y;
};

UvPoint
map(const PaintThrough::Placement& placement,
    double inputAspect,
    double sessionAspect,
    double u,
    double v)
{
    const PaintThrough::Matrix3 m = PaintThrough::placementToPaintSpace(placement, inputAspect, sessionAspect);
    UvPoint p;
    PaintThrough::applyMatrix(m, u, v, &p.x, &p.y);

    return p;
}

const double kAspects[] = { 1., 16. / 9., 9. / 16. };
} // namespace

TEST(PaintThroughTest, IdentityMapsCentreToPaintSpaceCentre)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const UvPoint p = map(PaintThrough::Placement(), 16. / 9., aspect, 0.5, 0.5);
        EXPECT_NEAR((bounds.x1 + bounds.x2) / 2., p.x, kTolerance);
        EXPECT_NEAR((bounds.y1 + bounds.y2) / 2., p.y, kTolerance);
    }
}

TEST(PaintThroughTest, IdentityFitsInputToViewHeight)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const UvPoint low = map(PaintThrough::Placement(), 2., aspect, 0., 0.);
        const UvPoint high = map(PaintThrough::Placement(), 2., aspect, 1., 1.);
        EXPECT_NEAR(bounds.y1, low.y, kTolerance);
        EXPECT_NEAR(bounds.y2, high.y, kTolerance);
        EXPECT_NEAR(2. * bounds.height(), high.x - low.x, kTolerance);
    }
}

TEST(PaintThroughTest, RotateNinetyDegreesTurnsCornersCounterClockwise)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double cx = (bounds.x1 + bounds.x2) / 2.;
        const double cy = (bounds.y1 + bounds.y2) / 2.;
        const double h = bounds.height();
        PaintThrough::Placement placement;
        placement.rotateDegrees = 90.;
        // The bottom-right corner, (+h, -h/2) from the centre, turns to (+h/2, +w/2).
        const UvPoint p = map(placement, 2., aspect, 1., 0.);
        EXPECT_NEAR(cx + h / 2., p.x, kTolerance);
        EXPECT_NEAR(cy + h, p.y, kTolerance);
    }
}

TEST(PaintThroughTest, ScaleByTwoDoublesDistanceFromCentre)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double cx = (bounds.x1 + bounds.x2) / 2.;
        const double cy = (bounds.y1 + bounds.y2) / 2.;
        const double h = bounds.height();
        PaintThrough::Placement placement;
        placement.scale[0] = 2.;
        placement.scale[1] = 2.;
        const UvPoint p = map(placement, 1., aspect, 1., 1.);
        EXPECT_NEAR(cx + h, p.x, kTolerance);
        EXPECT_NEAR(cy + h, p.y, kTolerance);
    }
}

TEST(PaintThroughTest, TranslateIsInViewHeights)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        PaintThrough::Placement placement;
        placement.translate[0] = 0.25;
        placement.translate[1] = -0.5;
        const UvPoint p = map(placement, 1., aspect, 0.5, 0.5);
        EXPECT_NEAR((bounds.x1 + bounds.x2) / 2. + 0.25 * bounds.height(), p.x, kTolerance);
        EXPECT_NEAR((bounds.y1 + bounds.y2) / 2. - 0.5 * bounds.height(), p.y, kTolerance);
    }
}

TEST(PaintThroughTest, RotatedAndScaledPlacementAgreesAcrossAspects)
{
    PaintThrough::Placement placement;
    placement.rotateDegrees = 90.;
    placement.scale[0] = 2.;
    placement.scale[1] = 2.;
    placement.translate[0] = 0.1;
    placement.translate[1] = -0.2;
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double h = bounds.height();
        const UvPoint p = map(placement, 1., aspect, 1., 0.);
        // Relative to the view's centre and in view heights, the corner lands at the same place:
        // (+h/2, -h/2) scaled by 2 and turned 90 degrees is (+h, +h), then moved.
        EXPECT_NEAR(1. + 0.1, (p.x - (bounds.x1 + bounds.x2) / 2.) / h, 1e-3);
        EXPECT_NEAR(1. - 0.2, (p.y - (bounds.y1 + bounds.y2) / 2.) / h, 1e-3);
    }
}

namespace {
const char* const kProjectorFixture = NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad-projector.usda";
const char* const kProjectorPath = "/World/Projector";

PXR_NS::UsdStageRefPtr
openProjectorStage()
{
    return PXR_NS::UsdStage::Open(kProjectorFixture);
}
}

TEST(PaintThroughProjectionTest, QuadCentreMapsToInputCentreAtFrameOne)
{
    const PXR_NS::UsdStageRefPtr stage = openProjectorStage();
    PaintThrough::Projector projector;
    std::string error;
    ASSERT_TRUE(projector.resolve(stage, kProjectorPath, PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error)) << error;
    const double centre[3] = { 0., 0., 0. };
    double u = -1., v = -1.;
    ASSERT_TRUE(projector.toInput(centre, &u, &v));
    EXPECT_NEAR(0.5, u, 1e-5);
    EXPECT_NEAR(0.5, v, 1e-5);
}

TEST(PaintThroughProjectionTest, MovingCameraMovesTheProjection)
{
    const PXR_NS::UsdStageRefPtr stage = openProjectorStage();
    PaintThrough::Projector projector;
    std::string error;
    ASSERT_TRUE(projector.resolve(stage, kProjectorPath, PXR_NS::UsdTimeCode(10.), 1., PaintThrough::eFitModeFill, &error)) << error;
    const double centre[3] = { 0., 0., 0. };
    double u = -1., v = -1.;
    ASSERT_TRUE(projector.toInput(centre, &u, &v));
    EXPECT_GT(std::abs(u - 0.5), 0.05);
    EXPECT_NEAR(0.5, v, 1e-5);
}

TEST(PaintThroughProjectionTest, PointBehindCameraIsRejected)
{
    const PXR_NS::UsdStageRefPtr stage = openProjectorStage();
    PaintThrough::Projector projector;
    std::string error;
    ASSERT_TRUE(projector.resolve(stage, kProjectorPath, PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error)) << error;
    const double behind[3] = { 0., 0., 20. };
    double u = 0., v = 0.;
    EXPECT_FALSE(projector.toInput(behind, &u, &v));
}

TEST(PaintThroughProjectionTest, PointBehindOrthographicCameraIsRejected)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath("/Ortho"));
    camera.CreateProjectionAttr().Set(PXR_NS::UsdGeomTokens->orthographic);
    camera.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 0., 10.));
    PaintThrough::Projector projector;
    std::string error;
    ASSERT_TRUE(projector.resolve(stage, "/Ortho", PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error)) << error;
    const double front[3] = { 0., 0., 0. };
    double u = -1., v = -1.;
    ASSERT_TRUE(projector.toInput(front, &u, &v));
    EXPECT_NEAR(0.5, u, 1e-5);
    EXPECT_NEAR(0.5, v, 1e-5);
    const double behind[3] = { 0., 0., 20. };
    EXPECT_FALSE(projector.toInput(behind, &u, &v));
}

TEST(PaintThroughProjectionTest, PointOutsideInputIsRejected)
{
    const PXR_NS::UsdStageRefPtr stage = openProjectorStage();
    PaintThrough::Projector projector;
    std::string error;
    ASSERT_TRUE(projector.resolve(stage, kProjectorPath, PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error)) << error;
    const double far[3] = { 100., 0., 0. };
    double u = 0., v = 0.;
    EXPECT_FALSE(projector.toInput(far, &u, &v));
}

TEST(PaintThroughProjectionTest, MissingCameraNamesThePath)
{
    const PXR_NS::UsdStageRefPtr stage = openProjectorStage();
    PaintThrough::Projector projector;
    std::string error;
    EXPECT_FALSE(projector.resolve(stage, "/World/NoSuchCamera", PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error));
    EXPECT_NE(std::string::npos, error.find("/World/NoSuchCamera"));
    error.clear();
    EXPECT_FALSE(projector.resolve(stage, "not a path", PXR_NS::UsdTimeCode(1.), 1., PaintThrough::eFitModeFill, &error));
    EXPECT_NE(std::string::npos, error.find("not a path"));
}

TEST(PaintThroughProjectionTest, BilinearSamplingIsExactAtTexelCentresAndAveragesBetween)
{
    // 2x2: row 0 is (1, 2), row 1 is (3, 4) in the red channel.
    const float image[16] = {
        1.f, 0.f, 0.f, 1.f, 2.f, 0.f, 0.f, 1.f,
        3.f, 0.f, 0.f, 1.f, 4.f, 0.f, 0.f, 1.f
    };
    float out[4];
    PaintThrough::sampleBilinear(image, 2, 2, 0.25f, 0.25f, out);
    EXPECT_FLOAT_EQ(1.f, out[0]);
    PaintThrough::sampleBilinear(image, 2, 2, 0.75f, 0.25f, out);
    EXPECT_FLOAT_EQ(2.f, out[0]);
    PaintThrough::sampleBilinear(image, 2, 2, 0.25f, 0.75f, out);
    EXPECT_FLOAT_EQ(3.f, out[0]);
    PaintThrough::sampleBilinear(image, 2, 2, 0.75f, 0.75f, out);
    EXPECT_FLOAT_EQ(4.f, out[0]);
    PaintThrough::sampleBilinear(image, 2, 2, 0.5f, 0.5f, out);
    EXPECT_FLOAT_EQ(2.5f, out[0]);
    EXPECT_FLOAT_EQ(1.f, out[3]);
    PaintThrough::sampleBilinear(image, 2, 2, 0.f, 0.f, out);
    EXPECT_FLOAT_EQ(1.f, out[0]);
    PaintThrough::sampleBilinear(image, 2, 2, 1.f, 1.f, out);
    EXPECT_FLOAT_EQ(4.f, out[0]);
}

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

#include <array>
#include <cmath>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/FrustumCullTest.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 16> Matrix;

Matrix
identity()
{
    return { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
}

// Row-vector layout; the frame half-width at depth d is d / (2 * focalOverAperture).
Matrix
perspective(double focalOverAperture)
{
    Matrix m {};
    m[0] = focalOverAperture;
    m[5] = focalOverAperture;
    m[8] = -0.5;
    m[9] = -0.5;
    m[10] = 1.;
    m[11] = -1.;

    return m;
}

Matrix
orthographic(double width)
{
    Matrix m {};
    m[0] = 1. / width;
    m[5] = 1. / width;
    m[10] = 1.;
    m[12] = 0.5;
    m[13] = 0.5;
    m[15] = 1.;

    return m;
}

FrustumCullTest
make(const Matrix& cameraToWorld,
     const Matrix& cameraToFrame,
     const FrustumCullParams& params = FrustumCullParams())
{
    // value() throws on a singular matrix, which gtest reports as a failure.
    return FrustumCullTest::create(cameraToWorld, cameraToFrame, params).value();
}

// 10,000 points inside the frame, all at @p distance from a camera at the origin.
std::vector<std::array<double, 3>>
shell(double distance)
{
    std::vector<std::array<double, 3>> points;
    points.reserve(10000);
    for (int i = 0; i < 10000; ++i) {
        const double x = (i % 100 - 50) * 0.008;
        const double y = (i / 100 - 50) * 0.008;
        const double length = std::sqrt(x * x + y * y + 1.);
        points.push_back({ distance * x / length, distance * y / length, -distance / length });
    }

    return points;
}

} // anonymous namespace

TEST(FrustumCullTest, InsideOutsideEachEdgeAndBehind)
{
    const FrustumCullTest test = make(identity(), perspective(1.));

    EXPECT_FALSE(test.culled({ 0., 0., -10. }));
    EXPECT_FALSE(test.culled({ 4.9, -4.9, -10. }));
    EXPECT_TRUE(test.culled({ 5.1, 0., -10. }));
    EXPECT_TRUE(test.culled({ -5.1, 0., -10. }));
    EXPECT_TRUE(test.culled({ 0., 5.1, -10. }));
    EXPECT_TRUE(test.culled({ 0., -5.1, -10. }));
    EXPECT_TRUE(test.culled({ 0., 0., 10. }));
    EXPECT_TRUE(test.culled({ 0., 0., 0. }));
}

TEST(FrustumCullTest, FollowsTheCameraTransform)
{
    // Turned 90 degrees about Y, so the camera looks down -X from (100, 0, 0).
    const Matrix cameraToWorld = { 0., 0., -1., 0., 0., 1., 0., 0., 1., 0., 0., 0., 100., 0., 0., 1. };
    const FrustumCullTest test = make(cameraToWorld, perspective(1.));

    EXPECT_FALSE(test.culled({ 90., 0., 0. }));
    EXPECT_FALSE(test.culled({ 90., 0., 4.9 }));
    EXPECT_TRUE(test.culled({ 90., 0., 5.1 }));
    EXPECT_TRUE(test.culled({ 110., 0., 0. }));
}

TEST(FrustumCullTest, PaddingKeepsPointsJustOutsideTheFrame)
{
    // Frame x 1.049 and 1.06 at depth 10.
    const std::array<double, 3> inPadding = { 5.49, 0., -10. };
    const std::array<double, 3> beyondPadding = { 5.6, 0., -10. };
    FrustumCullParams params;

    EXPECT_TRUE(make(identity(), perspective(1.), params).culled(inPadding));
    params.padding = 0.1;
    const FrustumCullTest padded = make(identity(), perspective(1.), params);
    EXPECT_FALSE(padded.culled(inPadding));
    EXPECT_FALSE(padded.culled({ -5.49, -5.49, -10. }));
    EXPECT_TRUE(padded.culled(beyondPadding));
}

TEST(FrustumCullTest, BackOffsetKeepsPointsBesideTheLens)
{
    const std::array<double, 3> besideLens = { 0.2, 0., 0. };
    FrustumCullParams params;

    EXPECT_TRUE(make(identity(), perspective(1.), params).culled(besideLens));
    params.backOffset = 1.;
    const FrustumCullTest backed = make(identity(), perspective(1.), params);
    EXPECT_FALSE(backed.culled(besideLens));
    EXPECT_TRUE(backed.culled({ 0., 0., 2. }));
}

TEST(FrustumCullTest, DistanceCullsBeyondMax)
{
    FrustumCullParams params;
    params.limit = eFrustumCullLimitDistance;
    params.minDistance = 500.;
    params.maxDistance = 100.;
    const FrustumCullTest test = make(identity(), perspective(1.), params);

    EXPECT_FALSE(test.culled({ 0., 0., -99. }));
    EXPECT_TRUE(test.culled({ 0., 0., -101. }));
}

TEST(FrustumCullTest, DistanceIsMeasuredFromTheCameraNotTheBackedOffApex)
{
    FrustumCullParams params;
    params.limit = eFrustumCullLimitDistance;
    params.maxDistance = 10.;
    params.backOffset = 5.;
    const FrustumCullTest test = make(identity(), perspective(1.), params);

    EXPECT_FALSE(test.culled({ 0., 0., -9.5 }));
    EXPECT_TRUE(test.culled({ 0., 0., -10.5 }));
}

TEST(FrustumCullTest, FalloffAtTheMidpointCullsHalf)
{
    FrustumCullParams params;
    params.limit = eFrustumCullLimitFalloff;
    params.minDistance = 100.;
    params.maxDistance = 200.;
    const FrustumCullTest test = make(identity(), perspective(1.), params);
    const FrustumCullTest again = make(identity(), perspective(1.), params);
    const std::vector<std::array<double, 3>> points = shell(150.);

    int culled = 0;
    for (const std::array<double, 3>& p : points) {
        const bool out = test.culled(p);
        EXPECT_EQ(out, again.culled(p));
        culled += out ? 1 : 0;
    }
    EXPECT_GE(culled, 4800);
    EXPECT_LE(culled, 5200);

    int nearCulled = 0;
    for (const std::array<double, 3>& p : shell(99.)) {
        nearCulled += test.culled(p) ? 1 : 0;
    }
    EXPECT_EQ(0, nearCulled);

    int farCulled = 0;
    for (const std::array<double, 3>& p : shell(201.)) {
        farCulled += test.culled(p) ? 1 : 0;
    }
    EXPECT_EQ(10000, farCulled);
}

TEST(FrustumCullTest, FalloffWithMaxAtOrBelowMinIsAHardCutAtMin)
{
    FrustumCullParams params;
    params.limit = eFrustumCullLimitFalloff;
    params.minDistance = 100.;
    params.maxDistance = 50.;
    const FrustumCullTest test = make(identity(), perspective(1.), params);

    EXPECT_FALSE(test.culled({ 0., 0., -99. }));
    EXPECT_TRUE(test.culled({ 0., 0., -101. }));
}

TEST(FrustumCullTest, FalloffDrawIsUniformInUnitInterval)
{
    double sum = 0.;
    for (const std::array<double, 3>& p : shell(150.)) {
        const double u = FrustumCullTest::falloffDraw(p);
        ASSERT_GE(u, 0.);
        ASSERT_LT(u, 1.);
        sum += u;
    }
    EXPECT_NEAR(0.5, sum / 10000., 0.02);
}

TEST(FrustumCullTest, Orthographic)
{
    const FrustumCullTest test = make(identity(), orthographic(10.));

    EXPECT_FALSE(test.culled({ 4.9, 4.9, -1000. }));
    EXPECT_FALSE(test.culled({ -4.9, 0., -0.01 }));
    EXPECT_TRUE(test.culled({ 5.1, 0., -5. }));
    EXPECT_TRUE(test.culled({ 0., -5.1, -5. }));
    EXPECT_TRUE(test.culled({ 0., 0., 1. }));
}

TEST(FrustumCullTest, SingularCameraIsRejected)
{
    Matrix singular {};

    EXPECT_FALSE(FrustumCullTest::create(singular, perspective(1.), FrustumCullParams()).has_value());
}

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
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <optional>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPinSolve.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 3> Vec3;
typedef std::array<double, 9> Mat3;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

Vec3
normalized(const Vec3& a)
{
    const double n = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

    return { a[0] / n, a[1] / n, a[2] / n };
}

Mat3
multiply(const Mat3& a,
         const Mat3& b)
{
    Mat3 out {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            for (int k = 0; k < 3; ++k) {
                out[r * 3 + c] += a[r * 3 + k] * b[k * 3 + c];
            }
        }
    }

    return out;
}

Mat3
transposed(const Mat3& a)
{
    Mat3 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r * 3 + c] = a[c * 3 + r];
        }
    }

    return out;
}

Mat3
rotationFromAngleAxis(const Vec3& axisAngle)
{
    const double angle = std::sqrt(axisAngle[0] * axisAngle[0] + axisAngle[1] * axisAngle[1] + axisAngle[2] * axisAngle[2]);
    if (angle == 0.) {
        return { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    }
    const double x = axisAngle[0] / angle, y = axisAngle[1] / angle, z = axisAngle[2] / angle;
    const double c = std::cos(angle), s = std::sin(angle), t = 1. - c;

    return { t * x * x + c, t * x * y - s * z, t * x * z + s * y,
             t * x * y + s * z, t * y * y + c, t * y * z - s * x,
             t * x * z - s * y, t * y * z + s * x, t * z * z + c };
}

double
rotationAngle(const Mat3& r)
{
    const double c = std::max(-1., std::min(1., (r[0] + r[4] + r[8] - 1.) * 0.5));

    return std::acos(c);
}

// A camera at eye looking at target, +Y roughly up.
GeoPinCamera
lookAtCamera(const Vec3& eye,
             const Vec3& target)
{
    const Vec3 back = normalized(sub(eye, target));
    const Vec3 right = normalized(cross({ 0., 1., 0. }, back));
    const Vec3 up = cross(back, right);
    GeoPinCamera camera;
    const Vec3 axes[3] = { right, up, back };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            camera.worldToCamera[r * 4 + c] = axes[r][c];
        }
        camera.worldToCamera[r * 4 + 3] = -(axes[r][0] * eye[0] + axes[r][1] * eye[1] + axes[r][2] * eye[2]);
    }
    camera.focalLength = 35.;
    camera.horizontalAperture = 36.;
    camera.imageWidth = 1920;
    camera.imageHeight = 1080;

    return camera;
}

GeoPinCamera
standardCamera()
{
    return lookAtCamera({ 1.5, 2., 9. }, { 0., 0., 0. });
}

Mat3
cameraRotation(const GeoPinCamera& camera)
{
    Mat3 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i * 3 + j] = camera.worldToCamera[i * 4 + j];
        }
    }

    return r;
}

std::vector<Vec3>
randomAnchors(std::mt19937& rng,
              int count)
{
    std::uniform_real_distribution<double> d(-1., 1.);
    std::vector<Vec3> anchors(count);
    for (Vec3& a : anchors) {
        a = { d(rng), d(rng), d(rng) };
    }

    return anchors;
}

std::vector<GeoPin>
pinsFor(const GeoPinCamera& camera,
        const GeoPinPose& truth,
        const std::vector<Vec3>& anchors)
{
    std::vector<GeoPin> pins;
    for (const Vec3& a : anchors) {
        const std::optional<std::array<double, 2>> pixel = geoPinProject(camera, geoPinPoseApply(truth, a));
        EXPECT_TRUE(pixel.has_value());
        GeoPin pin;
        pin.anchor = a;
        pin.pixel = pixel.value_or(std::array<double, 2> { 0., 0. });
        pins.push_back(pin);
    }

    return pins;
}

GeoPinPose
randomPose(std::mt19937& rng,
           double maxAngle,
           double maxOffset)
{
    std::uniform_real_distribution<double> unit(-1., 1.);
    const Vec3 axis = normalized({ unit(rng), unit(rng), unit(rng) });
    const double angle = maxAngle * unit(rng);
    GeoPinPose pose;
    pose.rotation = rotationFromAngleAxis({ axis[0] * angle, axis[1] * angle, axis[2] * angle });
    pose.translation = { maxOffset * unit(rng), maxOffset * unit(rng), maxOffset * unit(rng) };

    return pose;
}

void
expectPoseNear(const GeoPinPose& actual,
               const GeoPinPose& expected,
               double tolerance)
{
    for (int i = 0; i < 9; ++i) {
        EXPECT_NEAR(actual.rotation[i], expected.rotation[i], tolerance) << "rotation " << i;
    }
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(actual.translation[i], expected.translation[i], tolerance) << "translation " << i;
    }
    EXPECT_NEAR(actual.scale, expected.scale, tolerance);
}

} // anon namespace

TEST(GeoPinSolve, ProjectionFollowsThePlateConvention)
{
    GeoPinCamera camera;
    camera.focalLength = 50.;
    camera.horizontalAperture = 20.;
    camera.imageWidth = 2000;
    camera.imageHeight = 1000;

    const std::optional<std::array<double, 2>> centre = geoPinProject(camera, { 0., 0., -10. });
    ASSERT_TRUE(centre.has_value());
    EXPECT_NEAR((*centre)[0], 1000., 1e-9);
    EXPECT_NEAR((*centre)[1], 500., 1e-9);

    // Film x of focal * x / depth = 10 is the right edge of a 20-wide aperture.
    const std::optional<std::array<double, 2>> rightEdge = geoPinProject(camera, { 2., 0., -10. });
    ASSERT_TRUE(rightEdge.has_value());
    EXPECT_NEAR((*rightEdge)[0], 2000., 1e-9);

    // y is up and uses the horizontal scale: the format's aspect, not the vertical aperture.
    const std::optional<std::array<double, 2>> top = geoPinProject(camera, { 0., 1., -10. });
    ASSERT_TRUE(top.has_value());
    EXPECT_NEAR((*top)[1], 1000., 1e-9);

    camera.horizontalApertureOffset = 10.;
    const std::optional<std::array<double, 2>> shifted = geoPinProject(camera, { 0., 0., -10. });
    ASSERT_TRUE(shifted.has_value());
    EXPECT_NEAR((*shifted)[0], 0., 1e-9);

    camera.horizontalApertureOffset = 0.;
    camera.pixelAspect = 2.;
    camera.imageWidth = 1000;
    const std::optional<std::array<double, 2>> squeezedTop = geoPinProject(camera, { 0., 1., -10. });
    ASSERT_TRUE(squeezedTop.has_value());
    EXPECT_NEAR((*squeezedTop)[1], 1000., 1e-9);

    EXPECT_FALSE(geoPinProject(camera, { 0., 0., 1. }).has_value());
}

TEST(GeoPinSolve, ExactPinsRecoverARandomPose)
{
    const GeoPinCamera camera = standardCamera();
    for (unsigned seed = 1; seed <= 10; ++seed) {
        std::mt19937 rng(seed);
        const GeoPinPose truth = randomPose(rng, 0.6, 0.5);
        const std::vector<GeoPin> pins = pinsFor(camera, truth, randomAnchors(rng, 4 + int(seed % 4)));

        const GeoPinSolveResult result = geoPinSolve(camera, pins, GeoPinPose());
        EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged) << "seed " << seed;
        EXPECT_EQ(result.usedPins, int(pins.size()));
        EXPECT_EQ(result.freeParameters, 6);
        expectPoseNear(result.pose, truth, 1e-6);
        EXPECT_LT(result.rmsError, 1e-5);
        for (const GeoPinResidual& pin : result.pins) {
            EXPECT_EQ(pin.status, GeoPinStatus::eUsed);
            EXPECT_LT(pin.error, 1e-5);
        }
    }
}

TEST(GeoPinSolve, OnePinMovesOnlyInTheScreenPlane)
{
    const GeoPinCamera camera = standardCamera();
    GeoPinPose initial;
    initial.rotation = rotationFromAngleAxis({ 0.1, -0.2, 0.3 });
    initial.translation = { 0.2, -0.1, 0.3 };

    GeoPin pin;
    pin.anchor = { 0.5, 0.5, -0.5 };
    const std::optional<std::array<double, 2>> start = geoPinProject(camera, geoPinPoseApply(initial, pin.anchor));
    ASSERT_TRUE(start.has_value());
    pin.pixel = { (*start)[0] + 140., (*start)[1] - 75. };

    const std::vector<GeoPin> pins { pin };
    const GeoPinSolveResult result = geoPinSolve(camera, pins, initial);
    EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged);
    EXPECT_EQ(result.freeParameters, 2);
    EXPECT_LT(result.pins[0].error, 1e-6);
    for (int i = 0; i < 9; ++i) {
        EXPECT_NEAR(result.pose.rotation[i], initial.rotation[i], 1e-12);
    }
    EXPECT_EQ(result.pose.scale, 1.);

    const Mat3 r = cameraRotation(camera);
    const Vec3 move = sub(result.pose.translation, initial.translation);
    const double moveDepth = r[6] * move[0] + r[7] * move[1] + r[8] * move[2];
    EXPECT_NEAR(moveDepth, 0., 1e-9);
    EXPECT_GT(std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]), 0.1);
}

TEST(GeoPinSolve, TwoPinsAddRollAndDepth)
{
    const GeoPinCamera camera = standardCamera();
    const Mat3 r = cameraRotation(camera);
    const GeoPinPose initial;

    // The truth turns about the view axis and moves along it.
    GeoPinPose truth;
    truth.rotation = multiply(transposed(r), multiply(rotationFromAngleAxis({ 0., 0., 0.4 }), r));
    truth.translation = { -r[6] * 1.5, -r[7] * 1.5, -r[8] * 1.5 };

    const std::vector<GeoPin> pins = pinsFor(camera, truth, { { -0.8, 0.3, 0.2 }, { 0.9, -0.4, -0.1 } });
    const GeoPinSolveResult result = geoPinSolve(camera, pins, initial);
    EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged);
    EXPECT_EQ(result.freeParameters, 4);
    EXPECT_LT(result.pins[0].error, 1e-6);
    EXPECT_LT(result.pins[1].error, 1e-6);

    // Only roll: the change seen from the camera keeps the view axis fixed.
    const Mat3 change = multiply(r, multiply(result.pose.rotation, transposed(r)));
    EXPECT_NEAR(change[2], 0., 1e-9);
    EXPECT_NEAR(change[5], 0., 1e-9);
    EXPECT_NEAR(change[8], 1., 1e-9);
    EXPECT_GT(rotationAngle(change), 0.1);
}

TEST(GeoPinSolve, NoisyPinsConverge)
{
    const GeoPinCamera camera = standardCamera();
    std::mt19937 rng(7);
    const GeoPinPose truth = randomPose(rng, 0.4, 0.4);
    std::vector<GeoPin> pins = pinsFor(camera, truth, randomAnchors(rng, 16));
    std::normal_distribution<double> noise(0., 0.5);
    for (GeoPin& pin : pins) {
        pin.pixel[0] += noise(rng);
        pin.pixel[1] += noise(rng);
    }

    const GeoPinSolveResult result = geoPinSolve(camera, pins, GeoPinPose());
    EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged);
    EXPECT_LT(result.rmsError, 1.);
    EXPECT_LT(rotationAngle(multiply(result.pose.rotation, transposed(truth.rotation))), 5e-3);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(result.pose.translation[i], truth.translation[i], 0.05);
    }
}

TEST(GeoPinSolve, UnderConstrainedSolveStaysNearThePrior)
{
    const GeoPinCamera camera = standardCamera();
    GeoPinPose initial;
    initial.rotation = rotationFromAngleAxis({ 0.05, 0.1, -0.05 });

    // Collinear anchors leave the turn about their line free.
    GeoPinPose truth = initial;
    truth.translation = { 0.3, -0.2, 0.25 };
    const std::vector<GeoPin> pins = pinsFor(camera, truth, { { -1., 0., 0. }, { 0., 0., 0. }, { 1., 0., 0. } });

    const GeoPinSolveResult result = geoPinSolve(camera, pins, initial);
    EXPECT_TRUE(result.status == GeoPinSolveStatus::eConverged || result.status == GeoPinSolveStatus::eIterationLimit);
    EXPECT_LT(result.rmsError, 1e-3);
    EXPECT_LT(rotationAngle(multiply(result.pose.rotation, transposed(initial.rotation))), 1e-3);

    // Pins already in place leave the pose alone, scale included.
    GeoPinSolveOptions options;
    options.solveScale = true;
    std::mt19937 rng(3);
    const std::vector<GeoPin> placed = pinsFor(camera, initial, randomAnchors(rng, 3));
    const GeoPinSolveResult still = geoPinSolve(camera, placed, initial, options);
    EXPECT_EQ(still.freeParameters, 6);
    expectPoseNear(still.pose, initial, 1e-9);
}

TEST(GeoPinSolve, ScaleSolveRecoversAUniformScale)
{
    const GeoPinCamera camera = standardCamera();
    const Mat3 r = cameraRotation(camera);
    std::mt19937 rng(11);
    const std::vector<Vec3> anchors = randomAnchors(rng, 10);
    Vec3 centroid { 0., 0., 0. };
    for (const Vec3& a : anchors) {
        for (int i = 0; i < 3; ++i) {
            centroid[i] += a[i] / double(anchors.size());
        }
    }

    // Scaled and turned about the anchors' centroid, then moved parallel to the image plane, so
    // the centroid keeps its depth.
    const GeoPinPose turn = randomPose(rng, 0.3, 0.);
    const Vec3 lateral = { 0.3 * r[0] - 0.2 * r[3], 0.3 * r[1] - 0.2 * r[4], 0.3 * r[2] - 0.2 * r[5] };
    GeoPinPose truth;
    truth.rotation = turn.rotation;
    truth.scale = 1.3;
    for (int i = 0; i < 3; ++i) {
        double turned = 0.;
        for (int k = 0; k < 3; ++k) {
            turned += turn.rotation[i * 3 + k] * centroid[k];
        }
        truth.translation[i] = centroid[i] - truth.scale * turned + lateral[i];
    }
    const std::vector<GeoPin> pins = pinsFor(camera, truth, anchors);

    GeoPinSolveOptions options;
    options.solveScale = true;
    const GeoPinSolveResult result = geoPinSolve(camera, pins, GeoPinPose(), options);
    EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged);
    EXPECT_EQ(result.freeParameters, 6);
    expectPoseNear(result.pose, truth, 1e-6);

    // Without scale, the same image is matched by moving the object nearer instead.
    const GeoPinSolveResult rigid = geoPinSolve(camera, pins, GeoPinPose());
    EXPECT_EQ(rigid.pose.scale, 1.);
    EXPECT_LT(rigid.rmsError, 1e-5);
    const auto depthOf = [&](const GeoPinPose& pose) {
        const std::array<double, 3> p = geoTransformPoint(camera.worldToCamera, geoPinPoseApply(pose, centroid));

        return -p[2];
    };
    EXPECT_NEAR(depthOf(rigid.pose), depthOf(GeoPinPose()) / 1.3, 1e-6);
}

TEST(GeoPinSolve, PinsBehindTheCameraAreExcluded)
{
    const GeoPinCamera camera = standardCamera();
    std::mt19937 rng(5);
    const GeoPinPose truth = randomPose(rng, 0.3, 0.3);
    std::vector<GeoPin> pins = pinsFor(camera, truth, randomAnchors(rng, 5));

    GeoPin behind;
    behind.anchor = { 3., 4., 18. };
    behind.pixel = { 960., 540. };
    pins.insert(pins.begin() + 2, behind);
    GeoPin unweighted = pins[0];
    unweighted.weight = 0.;
    unweighted.pixel = { 0., 0. };
    pins.push_back(unweighted);

    const GeoPinSolveResult result = geoPinSolve(camera, pins, GeoPinPose());
    EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged);
    EXPECT_EQ(result.usedPins, 5);
    ASSERT_EQ(result.pins.size(), pins.size());
    EXPECT_EQ(result.pins[2].status, GeoPinStatus::eBehindCamera);
    EXPECT_TRUE(std::isnan(result.pins[2].error));
    EXPECT_EQ(result.pins.back().status, GeoPinStatus::eInvalid);
    expectPoseNear(result.pose, truth, 1e-6);

    const std::vector<GeoPin> onlyBehind { behind };
    EXPECT_EQ(geoPinSolve(camera, onlyBehind, GeoPinPose()).status, GeoPinSolveStatus::eNoUsablePins);
}

TEST(GeoPinSolve, AbortReturnsTheInitialPose)
{
    const GeoPinCamera camera = standardCamera();
    std::mt19937 rng(9);
    const GeoPinPose truth = randomPose(rng, 0.5, 0.5);
    const std::vector<GeoPin> pins = pinsFor(camera, truth, randomAnchors(rng, 6));
    GeoPinPose initial;
    initial.translation = { 0.1, 0.2, 0.3 };

    std::atomic<bool> abort { true };
    GeoPinSolveOptions options;
    options.abort = &abort;
    const GeoPinSolveResult result = geoPinSolve(camera, pins, initial, options);
    EXPECT_EQ(result.status, GeoPinSolveStatus::eCancelled);
    expectPoseNear(result.pose, initial, 0.);
}

TEST(GeoPinSolve, UnusableCameraIsReported)
{
    GeoPinCamera camera = standardCamera();
    camera.focalLength = 0.;
    const std::vector<GeoPin> pins(3);
    EXPECT_EQ(geoPinSolve(camera, pins, GeoPinPose()).status, GeoPinSolveStatus::eInvalidCamera);
}

namespace {

GeoPinCamera
cameraWithPose(const GeoPinCamera& base,
               const Vec3& eye,
               const Vec3& target,
               double focal)
{
    GeoPinCamera camera = lookAtCamera(eye, target);
    camera.focalLength = focal;
    camera.horizontalAperture = base.horizontalAperture;
    camera.imageWidth = base.imageWidth;
    camera.imageHeight = base.imageHeight;

    return camera;
}

void
expectCameraNear(const GeoPinCamera& actual,
                 const GeoPinCamera& expected,
                 double tolerance)
{
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(actual.worldToCamera[r * 4 + c], expected.worldToCamera[r * 4 + c], tolerance) << "matrix " << r << "," << c;
        }
    }
}

} // anon namespace

TEST(GeoPinSolve, CameraSolveRecoversPoseAndFocalFromSixPins)
{
    for (unsigned seed = 1; seed <= 8; ++seed) {
        std::mt19937 rng(seed);
        const GeoPinCamera base = standardCamera();
        const GeoPinCamera truth = cameraWithPose(base, { 1.5 + 0.3 * seed, 2. - 0.2 * seed, 9. }, { 0.1, -0.2, 0. }, 42.);
        const GeoPinPose object = randomPose(rng, 0.4, 0.3);
        const std::vector<GeoPin> pins = pinsFor(truth, object, randomAnchors(rng, 6));

        GeoPinCamera start = cameraWithPose(base, { 1.2, 2.3, 9.4 }, { 0., 0., 0. }, 35.);
        GeoPinSolveOptions options;
        options.target = GeoPinSolveTarget::eCameraPose;
        options.solveFocal = true;
        const GeoPinSolveResult result = geoPinSolve(start, pins, object, options);
        EXPECT_EQ(result.focal, GeoPinFocalStatus::eSolved) << "seed " << seed;
        EXPECT_EQ(result.freeParameters, 6);
        expectCameraNear(result.camera, truth, 1e-6);
        EXPECT_NEAR(result.camera.focalLength / 42., 1., 1e-3) << "seed " << seed;
        expectPoseNear(result.pose, object, 0.);
        EXPECT_LT(result.rmsError, 1e-5);
    }
}

TEST(GeoPinSolve, CameraSolveHoldsTheFocalWithThreePins)
{
    std::mt19937 rng(5);
    const GeoPinCamera base = standardCamera();
    const GeoPinCamera truth = cameraWithPose(base, { 2., 1.5, 9. }, { 0., 0., 0. }, base.focalLength);
    const GeoPinPose object = randomPose(rng, 0.4, 0.3);
    const std::vector<GeoPin> pins = pinsFor(truth, object, randomAnchors(rng, 3));

    GeoPinSolveOptions options;
    options.target = GeoPinSolveTarget::eCameraPose;
    options.solveFocal = true;
    const GeoPinSolveResult result = geoPinSolve(base, pins, object, options);
    EXPECT_EQ(result.focal, GeoPinFocalStatus::eHeldNeedsMorePins);
    EXPECT_EQ(result.camera.focalLength, base.focalLength);
    EXPECT_EQ(result.freeParameters, 6);
    EXPECT_LT(result.rmsError, 1e-3);
}

TEST(GeoPinSolve, CameraSolveWithoutFocalLeavesItAlone)
{
    std::mt19937 rng(9);
    const GeoPinCamera base = standardCamera();
    const GeoPinCamera truth = cameraWithPose(base, { 2.5, 1., 8.5 }, { 0., 0., 0. }, base.focalLength);
    const GeoPinPose object = randomPose(rng, 0.4, 0.3);
    const std::vector<GeoPin> pins = pinsFor(truth, object, randomAnchors(rng, 5));

    GeoPinSolveOptions options;
    options.target = GeoPinSolveTarget::eCameraPose;
    const GeoPinSolveResult result = geoPinSolve(base, pins, object, options);
    EXPECT_EQ(result.focal, GeoPinFocalStatus::eNotSolved);
    EXPECT_EQ(result.camera.focalLength, base.focalLength);
    expectCameraNear(result.camera, truth, 1e-6);
}

namespace {

// A camera placed like a USDCamera: at eye, turned by X then Y then Z rotations in degrees.
GeoPinCamera
eulerCamera(const Vec3& eye,
            const Vec3& degrees,
            double focal)
{
    const double r[3] = { degrees[0] * M_PI / 180., degrees[1] * M_PI / 180., degrees[2] * M_PI / 180. };
    const Mat3 x = { 1., 0., 0., 0., std::cos(r[0]), -std::sin(r[0]), 0., std::sin(r[0]), std::cos(r[0]) };
    const Mat3 y = { std::cos(r[1]), 0., std::sin(r[1]), 0., 1., 0., -std::sin(r[1]), 0., std::cos(r[1]) };
    const Mat3 z = { std::cos(r[2]), -std::sin(r[2]), 0., std::sin(r[2]), std::cos(r[2]), 0., 0., 0., 1. };
    const Mat3 worldToCamera = transposed(multiply(multiply(z, y), x));
    GeoPinCamera camera;
    for (int i = 0; i < 3; ++i) {
        double t = 0.;
        for (int j = 0; j < 3; ++j) {
            camera.worldToCamera[i * 4 + j] = worldToCamera[i * 3 + j];
            t += worldToCamera[i * 3 + j] * eye[j];
        }
        camera.worldToCamera[i * 4 + 3] = -t;
    }
    camera.focalLength = focal;
    camera.horizontalAperture = 0.36;
    camera.imageWidth = 1920;
    camera.imageHeight = 1080;

    return camera;
}

} // anon namespace

// Pins dragged one at a time from where the lens sees them to where a moved, zoomed camera does,
// solving at every drag step from an earlier result. Part-way, the pins disagree and a flatter
// perspective fits them best, so each solve pushes the focal length to its bound; the bound has to
// stay about the lens for the last, consistent drag to find the camera.
TEST(GeoPinSolve, CameraSolveSeededFromEarlierSolvesKeepsTheLensRange)
{
    const Vec3 anchors[6] = { { 0.3, -0.3, 0.5 }, { -0.25, 0.3, 0.5 }, { 0.2, 0.5, -0.25 }, { -0.1, 0.5, 0. }, { 0.5, -0.3, -0.2 }, { 0.5, 0.25, 0.3 } };
    const GeoPinCamera lens = eulerCamera({ 2., 2., 6. }, { -17.6, 18.4, 0. }, 0.5);
    const GeoPinCamera truth = eulerCamera({ 2.5, 1.6, 6.3 }, { -14., 22., 4. }, 0.425);
    const GeoPinPose object;
    const int steps = 6;
    for (bool fromGestureStart : { false, true }) {
        std::vector<GeoPin> pins(6);
        std::vector<std::array<double, 2>> starts(6);
        std::vector<std::array<double, 2>> targets(6);
        for (int i = 0; i < 6; ++i) {
            const std::optional<std::array<double, 2>> start = geoPinProject(lens, anchors[i]);
            const std::optional<std::array<double, 2>> target = geoPinProject(truth, anchors[i]);
            ASSERT_TRUE(start.has_value() && target.has_value());
            starts[i] = *start;
            targets[i] = *target;
            pins[i].anchor = anchors[i];
            pins[i].pixel = *start;
        }
        GeoPinSolveOptions options;
        options.target = GeoPinSolveTarget::eCameraPose;
        options.solveFocal = true;
        options.focalReference = lens.focalLength;
        GeoPinCamera seed = lens;
        GeoPinSolveResult result;
        for (int i = 0; i < 6; ++i) {
            const GeoPinCamera gestureStart = seed;
            for (int step = 1; step <= steps; ++step) {
                const double a = double(step) / steps;
                pins[i].pixel = { starts[i][0] + a * (targets[i][0] - starts[i][0]), starts[i][1] + a * (targets[i][1] - starts[i][1]) };
                result = geoPinSolve(fromGestureStart ? gestureStart : seed, pins, object, options);
                ASSERT_TRUE((result.status == GeoPinSolveStatus::eConverged) || (result.status == GeoPinSolveStatus::eIterationLimit))
                    << "pin " << i << " step " << step;
                EXPECT_LE(result.camera.focalLength, 10. * lens.focalLength * (1. + 1e-9)) << "pin " << i << " step " << step;
                EXPECT_GE(result.camera.focalLength, 0.1 * lens.focalLength * (1. - 1e-9)) << "pin " << i << " step " << step;
                seed = result.camera;
            }
        }
        EXPECT_EQ(result.status, GeoPinSolveStatus::eConverged) << "from gesture start " << fromGestureStart;
        EXPECT_LT(result.rmsError, 1e-4) << "from gesture start " << fromGestureStart;
        EXPECT_NEAR(result.camera.focalLength / truth.focalLength, 1., 1e-4) << "from gesture start " << fromGestureStart;
        expectCameraNear(result.camera, truth, 1e-4);
    }
}

// A seed whose focal length is already past the bound about the reference starts at the bound.
TEST(GeoPinSolve, CameraSolveClampsASeedOutsideTheLensRange)
{
    const Vec3 anchors[6] = { { 0.3, -0.3, 0.5 }, { -0.25, 0.3, 0.5 }, { 0.2, 0.5, -0.25 }, { -0.1, 0.5, 0. }, { 0.5, -0.3, -0.2 }, { 0.5, 0.25, 0.3 } };
    const GeoPinCamera truth = eulerCamera({ 2.5, 1.6, 6.3 }, { -14., 22., 4. }, 0.425);
    std::vector<GeoPin> pins(6);
    for (int i = 0; i < 6; ++i) {
        const std::optional<std::array<double, 2>> pixel = geoPinProject(truth, anchors[i]);
        ASSERT_TRUE(pixel.has_value());
        pins[i].anchor = anchors[i];
        pins[i].pixel = *pixel;
    }
    GeoPinCamera seed = truth;
    seed.focalLength = 50.;
    GeoPinSolveOptions options;
    options.target = GeoPinSolveTarget::eCameraPose;
    options.solveFocal = true;
    options.focalReference = 0.5;
    const GeoPinSolveResult result = geoPinSolve(seed, pins, GeoPinPose(), options);
    ASSERT_NE(result.status, GeoPinSolveStatus::eFailed);
    EXPECT_LE(result.camera.focalLength, 5. * (1. + 1e-9));
    EXPECT_GE(result.camera.focalLength, 0.05 * (1. - 1e-9));
}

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
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/SceneViewport.h"

NATRON_NAMESPACE_USING

namespace {

const double kTolerance = 1e-6;

struct Vec3 {
    double x, y, z;
};

Vec3
operator-(const Vec3& a,
          const Vec3& b)
{
    return Vec3 { a.x - b.x, a.y - b.y, a.z - b.z };
}

Vec3
operator*(const Vec3& a,
          double s)
{
    return Vec3 { a.x * s, a.y * s, a.z * s };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return Vec3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

Vec3
normalized(const Vec3& a)
{
    return a * (1. / std::sqrt(dot(a, a)));
}

double
radians(double degrees)
{
    return degrees * M_PI / 180.;
}

// A row of a Gf (row-vector) matrix: rows 0 to 2 are the camera's X, Y and Z axes, row 3 its eye.
Vec3
row(const double m[16],
    int i)
{
    return Vec3 { m[i * 4], m[i * 4 + 1], m[i * 4 + 2] };
}

/**
 * @brief The pose of a camera at eye looking along forward, rolled by rollDegrees about it and
 * scaled by scale, as a stage camera's transform may be.
 **/
SceneViewportRenderer::CameraPose
makePose(const Vec3& eye,
         const Vec3& forward,
         bool zUp,
         double rollDegrees,
         double scale,
         bool orthographic,
         double viewHeight,
         double pivotDepth)
{
    const Vec3 worldUp = zUp ? Vec3 { 0., 0., 1. } : Vec3 { 0., 1., 0. };
    const Vec3 back = normalized(forward * -1.);
    const Vec3 right = normalized(cross(worldUp, back));
    const Vec3 up = cross(back, right);
    const double c = std::cos(radians(rollDegrees));
    const double s = std::sin(radians(rollDegrees));
    const Vec3 rolledRight = Vec3 { right.x * c + up.x * s, right.y * c + up.y * s, right.z * c + up.z * s };
    const Vec3 rolledUp = cross(back, rolledRight);
    SceneViewportRenderer::CameraPose pose;
    const Vec3 rows[4] = { rolledRight * scale, rolledUp * scale, back * scale, eye };

    for (int i = 0; i < 4; ++i) {
        pose.cameraToWorld[i * 4] = rows[i].x;
        pose.cameraToWorld[i * 4 + 1] = rows[i].y;
        pose.cameraToWorld[i * 4 + 2] = rows[i].z;
        pose.cameraToWorld[i * 4 + 3] = (i == 3) ? 1. : 0.;
    }
    pose.orthographic = orthographic;
    pose.viewHeight = viewHeight;
    pose.pivotDepth = pivotDepth;

    return pose;
}

// The view height the free camera shows, as getViewPose() reports it.
double
freeViewHeight(const SceneViewportRenderer::FreeCamera& camera)
{
    const double tanHalf = std::tan(radians(camera.fovY) * 0.5);

    return (camera.viewMode == SceneViewportRenderer::eViewModePerspective) ? 2. * tanHalf : 2. * camera.distance * tanHalf;
}

std::string
describe(const Vec3& forward,
         bool zUp,
         bool orthographic)
{
    std::ostringstream text;

    text << (zUp ? "Z-up" : "Y-up") << (orthographic ? " orthographic" : " perspective") << " looking along (" << forward.x << ", " << forward.y
         << ", " << forward.z << ")";

    return text.str();
}

// Directions within the free camera's elevation limits, on every side and above and below.
std::vector<Vec3>
forwardsFor(bool zUp)
{
    std::vector<Vec3> forwards;

    for (double azimuth : { -170., -95., -30., 0., 45., 120., 180. }) {
        for (double elevation : { -80., -35., 0., 20., 75. }) {
            const double ce = std::cos(radians(elevation));
            const double sa = std::sin(radians(azimuth));
            const double ca = std::cos(radians(azimuth));
            const double se = std::sin(radians(elevation));
            forwards.push_back(zUp ? Vec3 { ce * sa, ce * ca, se } : Vec3 { ce * sa, se, -ce * ca });
        }
    }

    return forwards;
}

} // namespace

TEST(SceneViewportCamera, AnUnrolledPoseRoundTripsThroughTheFreeCamera)
{
    const Vec3 eye { 3.5, -2., 7.25 };

    for (bool zUp : { false, true }) {
        for (bool orthographic : { false, true }) {
            for (const Vec3& forward : forwardsFor(zUp)) {
                SCOPED_TRACE(describe(forward, zUp, orthographic));
                const double viewHeight = orthographic ? 6.5 : 0.8;
                const SceneViewportRenderer::CameraPose pose = makePose(eye, forward, zUp, 0., 1., orthographic, viewHeight, 12.);
                const SceneViewportRenderer::FreeCamera camera = SceneViewportRenderer::freeCameraFromPose(pose, zUp);

                EXPECT_EQ(orthographic ? SceneViewportRenderer::eViewModeOrthographic : SceneViewportRenderer::eViewModePerspective, camera.viewMode);
                EXPECT_NEAR(12., camera.distance, kTolerance);
                EXPECT_NEAR(viewHeight, freeViewHeight(camera), kTolerance);
                double rebuilt[16];
                SceneViewportRenderer::freeCameraToWorld(camera, zUp, rebuilt);
                for (int i = 0; i < 16; ++i) {
                    EXPECT_NEAR(pose.cameraToWorld[i], rebuilt[i], kTolerance) << "element " << i;
                }
            }
        }
    }
}

TEST(SceneViewportCamera, ThePivotLiesAtThePivotDepthAheadOfTheEye)
{
    const Vec3 eye { -4., 1.5, 9. };
    const Vec3 forward = normalized(Vec3 { 0.3, -0.2, -1. });
    const SceneViewportRenderer::CameraPose pose = makePose(eye, forward, false, 0., 1., false, 0.6, 5.);
    const SceneViewportRenderer::FreeCamera camera = SceneViewportRenderer::freeCameraFromPose(pose, false);
    const Vec3 expected = Vec3 { eye.x + forward.x * 5., eye.y + forward.y * 5., eye.z + forward.z * 5. };

    EXPECT_NEAR(expected.x, camera.pivot[0], kTolerance);
    EXPECT_NEAR(expected.y, camera.pivot[1], kTolerance);
    EXPECT_NEAR(expected.z, camera.pivot[2], kTolerance);
}

TEST(SceneViewportCamera, AScaledCameraHandsOffItsEyeAndDirection)
{
    const Vec3 eye { 1., 2., 3. };
    const Vec3 forward = normalized(Vec3 { -1., -0.5, -2. });
    const SceneViewportRenderer::CameraPose scaled = makePose(eye, forward, false, 0., 2.5, false, 0.7, 4.);
    const SceneViewportRenderer::CameraPose unscaled = makePose(eye, forward, false, 0., 1., false, 0.7, 4.);
    double rebuilt[16];

    SceneViewportRenderer::freeCameraToWorld(SceneViewportRenderer::freeCameraFromPose(scaled, false), false, rebuilt);
    for (int i = 0; i < 16; ++i) {
        EXPECT_NEAR(unscaled.cameraToWorld[i], rebuilt[i], kTolerance) << "element " << i;
    }
}

TEST(SceneViewportCamera, ARolledCameraHandsOffWithItsRollDropped)
{
    const double rollDegrees = 25.;

    for (bool zUp : { false, true }) {
        SCOPED_TRACE(zUp ? "Z-up" : "Y-up");
        const Vec3 eye { 2., 3., 4. };
        const Vec3 forward = normalized(zUp ? Vec3 { 0.4, 1., -0.3 } : Vec3 { 0.4, -0.3, -1. });
        const SceneViewportRenderer::CameraPose pose = makePose(eye, forward, zUp, rollDegrees, 1., false, 0.8, 6.);
        double rebuilt[16];

        SceneViewportRenderer::freeCameraToWorld(SceneViewportRenderer::freeCameraFromPose(pose, zUp), zUp, rebuilt);
        const Vec3 eyeDelta = row(rebuilt, 3) - row(pose.cameraToWorld, 3);
        EXPECT_NEAR(0., std::sqrt(dot(eyeDelta, eyeDelta)), kTolerance);
        EXPECT_NEAR(1., dot(row(rebuilt, 2), row(pose.cameraToWorld, 2)), kTolerance);
        // The one snap a rolled camera shows at the first move: its whole roll.
        const double residualRoll = std::acos(std::max(-1., std::min(1., dot(row(rebuilt, 1), row(pose.cameraToWorld, 1))))) * 180. / M_PI;
        EXPECT_NEAR(rollDegrees, residualRoll, kTolerance);
    }
}

TEST(SceneViewportCamera, TumblingKeepsAHandedOffOrthographicView)
{
    SceneViewportRenderer renderer;
    SceneViewportRenderer::FreeCamera camera;

    camera.viewMode = SceneViewportRenderer::eViewModeOrthographic;
    camera.azimuth = 30.;
    camera.elevation = 10.;
    renderer.setFreeCamera(camera);
    renderer.tumble(15., 5.);
    EXPECT_EQ(SceneViewportRenderer::eViewModeOrthographic, renderer.getViewMode());
    EXPECT_NEAR(45., renderer.getFreeCamera().azimuth, kTolerance);
    EXPECT_NEAR(15., renderer.getFreeCamera().elevation, kTolerance);

    renderer.setViewMode(SceneViewportRenderer::eViewModeFront);
    renderer.tumble(15., 5.);
    EXPECT_EQ(SceneViewportRenderer::eViewModePerspective, renderer.getViewMode()) << "an axis view still turns to perspective";
}

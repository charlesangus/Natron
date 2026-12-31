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

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1d.h>
#include <pxr/base/gf/range2d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>

#include "Global/Macros.h"

#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Utility/UtilityDicing.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const int kImageSize = 1000;

// A camera at the origin looking down -z with a 60 degree field of view, so that one unit across at
// distance d covers 0.5 * 1000 / tan(30 degrees) / d, about 866 / d, pixels.
UtilityDicingCamera
perspectiveCamera()
{
    GfFrustum frustum;

    frustum.SetPerspective(60., 1., 0.1, 1000.);

    UtilityDicingCamera camera;

    camera.viewProjections.push_back(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix());
    camera.width = kImageSize;
    camera.height = kImageSize;

    return camera;
}

// Twenty units across the image whatever the distance: 50 pixels a unit.
UtilityDicingCamera
orthographicCamera()
{
    GfFrustum frustum;

    frustum.SetProjectionType(GfFrustum::Orthographic);
    frustum.SetWindow(GfRange2d(GfVec2d(-10., -10.), GfVec2d(10., 10.)));
    frustum.SetNearFar(GfRange1d(0.1, 1000.));

    UtilityDicingCamera camera;

    camera.viewProjections.push_back(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix());
    camera.width = kImageSize;
    camera.height = kImageSize;
    camera.orthographic = true;

    return camera;
}

// One unit long, across the view at depth z and x to the side.
UtilityDicingMeshSample
edgeAt(double z,
       double x = 0.)
{
    UtilityDicingMeshSample sample;

    sample.points = VtVec3fArray { GfVec3f(static_cast<float>(x - 0.5), 0.f, static_cast<float>(z)), GfVec3f(static_cast<float>(x + 0.5), 0.f, static_cast<float>(z)) };

    return sample;
}

const VtVec2iArray kOneEdge = { GfVec2i(0, 1) };

int
rateOf(const std::vector<UtilityDicingMeshSample>& samples,
       const UtilityDicingCamera* camera,
       const UtilityDicingSettings& settings = UtilityDicingSettings())
{
    const std::vector<int> rates = UtilityDicing::edgeRates(kOneEdge, samples, camera, settings);

    EXPECT_EQ(1u, rates.size());

    return rates.empty() ? -1 : rates[0];
}

bool
powerOfTwo(int rate)
{
    return rate > 0 && (rate & (rate - 1)) == 0;
}
} // anon namespace

TEST(NatronUtilityDicing, RatesRoundUpToPowersOfTwoWithinTheMaxLevel)
{
    EXPECT_EQ(1, UtilityDicing::quantize(0.3, 12));
    EXPECT_EQ(1, UtilityDicing::quantize(1., 12));
    EXPECT_EQ(2, UtilityDicing::quantize(1.01, 12));
    EXPECT_EQ(8, UtilityDicing::quantize(5., 12));
    EXPECT_EQ(8, UtilityDicing::quantize(8., 12));
    EXPECT_EQ(16, UtilityDicing::quantize(1e9, 4));
    EXPECT_EQ(1, UtilityDicing::quantize(100., 0));
    EXPECT_EQ(1, UtilityDicing::quantize(100., -3));
}

// 866 / 5 is about 173 pixels, so 256 segments; 866 / 50 is about 17, so 32.
TEST(NatronUtilityDicing, PixelRatesFallWithDistance)
{
    const UtilityDicingCamera camera = perspectiveCamera();

    EXPECT_EQ(256, rateOf({ edgeAt(-5.) }, &camera));
    EXPECT_EQ(32, rateOf({ edgeAt(-50.) }, &camera));

    int previous = 1 << 30;

    for (double z = -2.; z > -500.; z *= 1.5) {
        const int rate = rateOf({ edgeAt(z) }, &camera);

        EXPECT_TRUE(powerOfTwo(rate)) << rate;
        EXPECT_LE(rate, previous) << "at depth " << z;
        previous = rate;
    }
    EXPECT_LT(previous, 256);
}

TEST(NatronUtilityDicing, TheRateAndTheMeshMultiplierScaleTheSegmentLength)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingSettings settings;

    settings.multiplier = 2.f;
    EXPECT_EQ(128, rateOf({ edgeAt(-5.) }, &camera, settings));
    settings.multiplier = 1.f;
    settings.rate = 4.f;
    EXPECT_EQ(64, rateOf({ edgeAt(-5.) }, &camera, settings));
}

TEST(NatronUtilityDicing, TheMaxLevelCapsTheRate)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingSettings settings;

    settings.maxLevel = 3;
    EXPECT_EQ(8, rateOf({ edgeAt(-5.) }, &camera, settings));
    settings.maxLevel = 0;
    EXPECT_EQ(1, rateOf({ edgeAt(-5.) }, &camera, settings));
}

// Out of view, the edge dices offscreenScale times coarser than in view at the same distance from
// the eye: 5 units behind, 173 / 4 pixels is about 43, so 64 segments; about 99.6 units to the side,
// 8.7 pixels, so 16 segments in view and 4 out of it.
TEST(NatronUtilityDicing, OffscreenEdgesAreDicedCoarser)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingSettings settings;

    settings.offscreenScale = 4.f;
    EXPECT_EQ(256, rateOf({ edgeAt(-5.) }, &camera, settings));
    EXPECT_EQ(4, rateOf({ edgeAt(-5., 100.) }, &camera, settings));
    EXPECT_EQ(64, rateOf({ edgeAt(5.) }, &camera, settings));
    settings.offscreenScale = 1.f;
    EXPECT_EQ(16, rateOf({ edgeAt(-5., 100.) }, &camera, settings));
    EXPECT_EQ(256, rateOf({ edgeAt(5.) }, &camera, settings));
}

// An edge running from behind the camera to in front of it is as near as its nearest point in view,
// not as near as the middle of its ends, which here is the eye. On the ground a unit below the eye,
// the 60 degree view first sees it at depth 1 / tan(30 degrees), about 1.73: 20 units there are about
// 10000 pixels, so 16384 segments.
TEST(NatronUtilityDicing, AnEdgeCrossingTheEyePlaneIsMeasuredWhereItIsSeen)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingMeshSample ground;
    UtilityDicingSettings settings;

    ground.points = VtVec3fArray { GfVec3f(0.f, -1.f, 10.f), GfVec3f(0.f, -1.f, -10.f) };
    settings.maxLevel = 20;
    EXPECT_EQ(16384, rateOf({ ground }, &camera, settings));
}

// A receding edge is measured at its near end: from depth 1 to 101, 100 units at 866 pixels each,
// 131072 segments; the middle of its ends, at 51, would give 2048.
TEST(NatronUtilityDicing, ARecedingEdgeIsMeasuredAtItsNearEnd)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingMeshSample receding;
    UtilityDicingSettings settings;

    receding.points = VtVec3fArray { GfVec3f(0.f, 0.f, -1.f), GfVec3f(0.f, 0.f, -101.f) };
    settings.maxLevel = 20;
    EXPECT_EQ(131072, rateOf({ receding }, &camera, settings));
}

// A wall a unit in front of the camera, 200 units square, fills the view while its four edges are
// all outside it. Given the face, its edges are measured at the wall's depth in view, 1: 200 units at
// 866 pixels each, 262144 segments. Edge by edge, each is offscreen about 100 units away: 200 * 8.66
// / 4 pixels, 512 segments.
TEST(NatronUtilityDicing, AFaceInViewKeepsItsEdgesOnscreen)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingMeshSample wall;
    UtilityDicingSettings settings;
    UtilityDicingTopology topology;
    const VtVec2iArray edges = { GfVec2i(0, 1), GfVec2i(1, 2), GfVec2i(3, 2), GfVec2i(0, 3) };

    wall.points = VtVec3fArray { GfVec3f(-100.f, -100.f, -1.f), GfVec3f(100.f, -100.f, -1.f), GfVec3f(100.f, 100.f, -1.f), GfVec3f(-100.f, 100.f, -1.f) };
    topology.faceSizes = VtIntArray { 4 };
    topology.faceEdges = VtIntArray { 0, 1, 2, 3 };
    topology.diced = { 1 };
    topology.edgeVertices = edges;
    settings.maxLevel = 30;
    settings.offscreenScale = 4.f;

    const std::vector<int> byFace = UtilityDicing::edgeRates(edges, { wall }, &camera, settings, &topology);
    const std::vector<int> byEdge = UtilityDicing::edgeRates(edges, { wall }, &camera, settings);

    ASSERT_EQ(4u, byFace.size());
    ASSERT_EQ(4u, byEdge.size());
    for (std::size_t e = 0; e < 4; ++e) {
        EXPECT_EQ(262144, byFace[e]) << "edge " << e;
        EXPECT_EQ(512, byEdge[e]) << "edge " << e;
    }

    // A hole is not diced, so it does not keep its edges onscreen.
    topology.diced = { 0 };

    const std::vector<int> hole = UtilityDicing::edgeRates(edges, { wall }, &camera, settings, &topology);

    ASSERT_EQ(4u, hole.size());
    EXPECT_EQ(512, hole[0]);

    // Turned away to face down +z, behind the camera, it is out of view however large.
    for (GfVec3f& p : wall.points) {
        p[2] = 1.f;
    }

    const std::vector<int> behind = UtilityDicing::edgeRates(edges, { wall }, &camera, settings, &topology);

    ASSERT_EQ(4u, behind.size());
    EXPECT_EQ(512, behind[0]);
}

// An edge that crosses the view is in view, though both its ends are outside it.
TEST(NatronUtilityDicing, AnEdgeSpanningTheViewIsOnscreen)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingMeshSample wide;
    UtilityDicingSettings settings;

    wide.points = VtVec3fArray { GfVec3f(-100.f, 0.f, -5.f), GfVec3f(100.f, 0.f, -5.f) };
    settings.maxLevel = 30;
    settings.offscreenScale = 1024.f;

    // 200 units at 173 pixels each is about 34641 segments, so 65536; offscreen it would be 64.
    EXPECT_EQ(65536, rateOf({ wide }, &camera, settings));
}

TEST(NatronUtilityDicing, OrthographicRatesIgnoreDistance)
{
    const UtilityDicingCamera camera = orthographicCamera();

    EXPECT_EQ(64, rateOf({ edgeAt(-5.) }, &camera));
    EXPECT_EQ(64, rateOf({ edgeAt(-500.) }, &camera));
}

TEST(NatronUtilityDicing, ObjectSpaceAndNoCameraMeasureTheMeshItself)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingMeshSample sample;
    UtilityDicingSettings settings;

    // Three units long, scaled up tenfold by its transform, which object space does not see.
    sample.points = VtVec3fArray { GfVec3f(0.f, 0.f, -5.f), GfVec3f(3.f, 0.f, -5.f) };
    sample.transform.SetScale(10.);
    settings.rate = 0.5f;
    settings.space = UtilityDicingSpace::Object;
    EXPECT_EQ(8, rateOf({ sample }, &camera, settings));

    settings.space = UtilityDicingSpace::Pixel;
    EXPECT_EQ(8, rateOf({ sample }, nullptr, settings));

    UtilityDicingCamera unsized = camera;

    unsized.width = 0;
    EXPECT_EQ(8, rateOf({ sample }, &unsized, settings));
}

TEST(NatronUtilityDicing, MotionTakesTheFinestRateOverTheShutter)
{
    const UtilityDicingCamera camera = perspectiveCamera();

    EXPECT_EQ(256, rateOf({ edgeAt(-50.), edgeAt(-5.) }, &camera));
    EXPECT_EQ(256, rateOf({ edgeAt(-5.), edgeAt(-50.) }, &camera));

    // The camera moving in from 50 units away to 5 over the shutter.
    GfFrustum frustum;

    frustum.SetPerspective(60., 1., 0.1, 1000.);
    frustum.SetPosition(GfVec3d(0., 0., 45.));

    UtilityDicingCamera moving = camera;

    moving.viewProjections.insert(moving.viewProjections.begin(), frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix());
    EXPECT_EQ(256, rateOf({ edgeAt(-5.) }, &moving));
    moving.viewProjections.erase(moving.viewProjections.begin() + 1);
    EXPECT_EQ(32, rateOf({ edgeAt(-5.) }, &moving));
}

TEST(NatronUtilityDicing, EdgesOutsideThePointsAreLeftAtOne)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    const VtVec2iArray edges = { GfVec2i(0, 1), GfVec2i(0, 7) };
    const std::vector<int> rates = UtilityDicing::edgeRates(edges, { edgeAt(-5.) }, &camera, UtilityDicingSettings());

    ASSERT_EQ(2u, rates.size());
    EXPECT_EQ(256, rates[0]);
    EXPECT_EQ(1, rates[1]);
}

// A quad diced 2 by 4 is 16 triangles; a Loop triangle at rate 4 is 16; a Catmull-Clark triangle at
// rate 4 is three 2 by 2 quads, 24 triangles; a hole adds none.
TEST(NatronUtilityDicing, TheTriangleEstimateFollowsTheRates)
{
    UtilityDicingTopology quad;

    quad.faceSizes = VtIntArray { 4, 4 };
    quad.faceEdges = VtIntArray { 0, 1, 2, 3, 0, 1, 2, 3 };
    quad.diced = { 1, 0 };
    EXPECT_EQ(16u, UtilityDicing::estimateTriangles(quad, { 2, 4, 2, 4 }));

    UtilityDicingTopology triangle;

    triangle.faceSizes = VtIntArray { 3 };
    triangle.faceEdges = VtIntArray { 0, 1, 2 };
    triangle.diced = { 1 };
    EXPECT_EQ(24u, UtilityDicing::estimateTriangles(triangle, { 4, 4, 4 }));
    triangle.loop = true;
    EXPECT_EQ(16u, UtilityDicing::estimateTriangles(triangle, { 4, 4, 4 }));
}

// Boxes beside the camera reaching behind it, as in a scatter around it: what of each is in view is
// no nearer than w = 0.5 * tan(60 degrees), so a unit there covers 866 / 0.866 = 1000 pixels, and what
// is out of view no nearer the eye than 0.5. Only a box holding the eye reaches the floor edgeRates
// measures at.
TEST(NatronUtilityDicing, BoxesReachingBehindTheEyeAreBoundedWhereTheyAreSeen)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    const UtilityDicingBound bound(camera, 4.f);
    const GfRange3d beside(GfVec3d(0.5, -0.5, -2.), GfVec3d(1.5, 0.5, 1.));
    const int maxLevel = UtilityDicingSettings().maxLevel;

    for (int i = 0; i < 100; ++i) {
        GfMatrix4d around;

        around.SetRotate(GfRotation(GfVec3d(0., 0., 1.), 90. * (i % 4)));
        around.SetTranslateOnly(GfVec3d(0., 0., -0.01 * i));

        const double ppu = bound(beside, around);

        EXPECT_TRUE(std::isfinite(ppu));
        EXPECT_NEAR(1000., ppu, 1.);
        EXPECT_LT(UtilityDicing::quantize(ppu, maxLevel), 1 << maxLevel);
    }
    EXPECT_NEAR(1000., UtilityDicing::pixelsPerUnitBound(beside, GfMatrix4d(1.), camera, 4.f), 1.);
    EXPECT_TRUE(std::isfinite(bound(GfRange3d(GfVec3d(-1.), GfVec3d(1.)), GfMatrix4d(1.))));
}

// Every point of a box, as edgeRates would measure an edge there pointing the way the transform
// stretches most, covers no more pixels a unit than the bound. The shear stretches most along neither
// axis, and the rotated scales, the box beside the eye and the one offscreen cover the other cases.
TEST(NatronUtilityDicing, TheInstanceBoundCoversEveryPointOfTheBox)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    const float offscreenScale = 4.f;
    const UtilityDicingBound bound(camera, offscreenScale);
    const GfMatrix4d& viewProjection = camera.viewProjections[0];
    const double pixelsPerUnit = 0.5 * kImageSize * GfVec3d(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0]).GetLength();
    const GfMatrix4d shear(1., 0., 0., 0.,
                           0.9, 0.43, 0., 0.,
                           0., 0., 1.2, 0.,
                           0., 0., -10., 1.);
    GfMatrix4d scale;
    GfMatrix4d rotate;
    GfMatrix4d translate;

    scale.SetScale(GfVec3d(0.3, 2., 1.));
    rotate.SetRotate(GfRotation(GfVec3d(1., 1., 0.), 40.));
    translate.SetTranslate(GfVec3d(0.5, -0.5, -6.));

    struct Box {
        GfRange3d bounds;
        GfMatrix4d transform;
    };
    const GfRange3d unit(GfVec3d(-0.5), GfVec3d(0.5));
    const std::vector<Box> boxes = {
        { GfRange3d(GfVec3d(-0.01), GfVec3d(0.01)), shear },
        { unit, shear },
        { unit, scale * rotate * translate },
        { unit, rotate * scale * translate },
        { GfRange3d(GfVec3d(0.5, -0.5, -2.), GfVec3d(1.5, 0.5, 1.)), rotate },
        { unit, GfMatrix4d(1.).SetTranslate(GfVec3d(30., 0., -5.)) },
    };
    const int steps = 6;
    const int directions = 2000;

    for (const Box& box : boxes) {
        double stretch = 0.;

        for (int k = 0; k < directions; ++k) {
            const double z = 1. - 2. * (k + 0.5) / directions;
            const double r = std::sqrt(1. - z * z);
            const double phi = 2.39996322972865332 * k;

            stretch = std::max(stretch, box.transform.TransformDir(GfVec3d(r * std::cos(phi), r * std::sin(phi), z)).GetLength());
        }

        const double most = bound(box.bounds, box.transform);

        for (int i = 0; i <= steps; ++i) {
            for (int j = 0; j <= steps; ++j) {
                for (int k = 0; k <= steps; ++k) {
                    const GfVec3d t(double(i) / steps, double(j) / steps, double(k) / steps);
                    const GfVec3d local = box.bounds.GetMin() + GfCompMult(t, box.bounds.GetSize());
                    const GfVec3d world = box.transform.Transform(local);
                    const GfVec4d clip = GfVec4d(world[0], world[1], world[2], 1.) * viewProjection;
                    const bool inView = clip[3] > 1e-6 && std::fabs(clip[0]) <= clip[3] && std::fabs(clip[1]) <= clip[3];
                    const double measured = inView ? pixelsPerUnit * stretch / clip[3]
                                                   : pixelsPerUnit * stretch / std::max(1e-6, world.GetLength()) / offscreenScale;

                    EXPECT_GE(most * (1. + 1e-9), measured);
                }
            }
        }
    }
}

// A plane 3 units below the frame, 5 units out, whose in-view tests displacement can pad.
TEST(NatronUtilityDicing, DisplacementPadsTheInViewTestOfEdgesAndFaces)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    UtilityDicingSettings settings;
    UtilityDicingMeshSample plane;

    plane.points = VtVec3fArray { GfVec3f(-0.5f, -8.f, -5.f), GfVec3f(0.5f, -8.f, -5.f), GfVec3f(0.5f, -8.f, -6.f), GfVec3f(-0.5f, -8.f, -6.f) };

    UtilityDicingTopology topology;

    topology.faceSizes = VtIntArray { 4 };
    topology.faceEdges = VtIntArray { 0, 1, 2, 3 };
    topology.diced = { 1 };

    const VtVec2iArray edges = { GfVec2i(0, 1), GfVec2i(1, 2), GfVec2i(2, 3), GfVec2i(3, 0) };
    const auto rates = [&](float bound, bool withTopology) {
        settings.displacementBound = bound;

        return UtilityDicing::edgeRates(edges, { plane }, &camera, settings, withTopology ? &topology : nullptr);
    };

    for (const bool withTopology : { false, true }) {
        const std::vector<int> still = rates(0.f, withTopology);
        const std::vector<int> reaching = rates(6.f, withTopology);
        const std::vector<int> far = rates(2.f, withTopology);

        ASSERT_EQ(4u, still.size());
        EXPECT_EQ(still, far);
        EXPECT_EQ(still, rates(-1.f, withTopology));
        for (std::size_t e = 0; e < still.size(); ++e) {
            EXPECT_GT(reaching[e], still[e]);
        }
        EXPECT_EQ(reaching, rates(std::numeric_limits<float>::infinity(), withTopology));
    }

    settings.offscreenScale = 1.f;

    const std::vector<int> onscreen = rates(0.f, false);

    settings.offscreenScale = 4.f;
    EXPECT_EQ(onscreen[0], rates(6.f, false)[0]);
}

TEST(NatronUtilityDicing, DisplacementPadsTheInstanceBoundsInViewTest)
{
    const UtilityDicingCamera camera = perspectiveCamera();
    const GfRange3d box(GfVec3d(-0.5), GfVec3d(0.5));
    GfMatrix4d below;
    GfMatrix4d scaled;

    below.SetTranslate(GfVec3d(0., -8., -5.));
    scaled.SetScale(GfVec3d(2.));
    scaled.SetTranslateOnly(GfVec3d(0., -8., -5.));

    const double still = UtilityDicingBound(camera, 4.f)(box, below);

    EXPECT_EQ(still, UtilityDicingBound(camera, 4.f, 0.f)(box, below));
    EXPECT_EQ(still, UtilityDicingBound(camera, 4.f, 1.f)(box, below));
    EXPECT_GT(UtilityDicingBound(camera, 4.f, 6.f)(box, below), still);
    EXPECT_EQ(UtilityDicingBound(camera, 4.f, 6.f)(box, below), UtilityDicingBound(camera, 4.f, std::numeric_limits<float>::infinity())(box, below));
    EXPECT_EQ(UtilityDicing::pixelsPerUnitBound(box, below, camera, 4.f, 6.f), UtilityDicingBound(camera, 4.f, 6.f)(box, below));

    // The bound is in the mesh's units, so a transform that doubles lengths doubles what it reaches.
    EXPECT_GT(UtilityDicingBound(camera, 4.f, 3.f)(box, scaled), UtilityDicingBound(camera, 4.f)(box, scaled));
    EXPECT_EQ(UtilityDicingBound(camera, 4.f, 1.f)(box, scaled), UtilityDicingBound(camera, 4.f)(box, scaled));
}

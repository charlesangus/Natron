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
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

// Before Qt's OpenGL headers.
#include "Gui/SceneGizmo.h"
#include "Gui/SceneViewport.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QThreadPool>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoEdit.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Scene/GeoTexturePaint.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDCube.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Nodes/Scene/USDVolume.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneTransformWidget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_USING

using namespace SceneGizmo;

namespace {
const int kSize = 256;

// A camera at eye looking at the origin, Y up, with a 45 degree vertical field of view over
// kSize x kSize pixels.
View
cameraAt(const PXR_NS::GfVec3d& eye)
{
    PXR_NS::GfMatrix4d lookAt;

    lookAt.SetLookAt(eye, PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0., 1., 0.));
    PXR_NS::GfFrustum frustum;
    frustum.SetPositionAndRotationFromMatrix(lookAt.GetInverse());
    frustum.SetPerspective(45., 1., 0.1, 1000.);

    return View(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), kSize, kSize);
}

// 10 units out on +Z, as the scene viewer's free camera at azimuth and elevation 0.
View
frontView()
{
    return cameraAt(PXR_NS::GfVec3d(0., 0., 10.));
}

// Up and to the side, so that no axis points at the camera and no ring or plane is edge-on.
View
obliqueView()
{
    return cameraAt(PXR_NS::GfVec3d(6., 5., 8.));
}

// One pixel at the depth of the origin, in world units.
const double kPixel = 2. * 10. * std::tan(22.5 * M_PI / 180.) / kSize;

PXR_NS::GfVec2d
pixelOf(const View& view,
        const PXR_NS::GfVec3d& world)
{
    PXR_NS::GfVec2d p;

    EXPECT_TRUE(project(view, world, &p));

    return p;
}

Frame
identityFrame()
{
    return computeFrame(PXR_NS::GfMatrix4d(1.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
}

void
expectVecNear(const PXR_NS::GfVec3d& expected,
              const PXR_NS::GfVec3d& actual,
              double tolerance)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], tolerance) << "component " << i;
    }
}
} // anonymous namespace

TEST(SceneGizmo, ProjectsAndCastsRaysThroughTheView)
{
    const View view = frontView();
    const PXR_NS::GfVec2d centre = pixelOf(view, PXR_NS::GfVec3d(0.));

    EXPECT_NEAR(128., centre[0], 1e-6);
    EXPECT_NEAR(128., centre[1], 1e-6);
    // Up in the world is up on screen, which is a smaller pixel row.
    const PXR_NS::GfVec2d up = pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.));
    EXPECT_NEAR(128. - 1. / kPixel, up[1], 1e-6);
    PXR_NS::GfVec2d behind;
    EXPECT_FALSE(project(view, PXR_NS::GfVec3d(0., 0., 20.), &behind));

    PXR_NS::GfVec3d origin, direction;
    pickRay(view, PXR_NS::GfVec2d(128., 128.), &origin, &direction);
    expectVecNear(PXR_NS::GfVec3d(0., 0., -1.), direction, 1e-9);
    EXPECT_NEAR(kPixel, worldSizeOfPixel(view, PXR_NS::GfVec3d(0.)), 1e-9);
    // Twice as far, twice as large.
    EXPECT_NEAR(2. * kPixel, worldSizeOfPixel(view, PXR_NS::GfVec3d(0., 0., -10.)), 1e-9);
    EXPECT_NEAR(kHandleLengthPixels * kPixel, getHandleLength(view, identityFrame()), 1e-9);
}

TEST(SceneGizmo, TheFrameFollowsTheOpSpaceThePivotAndTheRotation)
{
    // Doubles, then moves by (1, 2, 3).
    PXR_NS::GfMatrix4d space;
    space.SetScale(2.);
    space = space * PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(1., 2., 3.));

    const Frame frame = computeFrame(space, PXR_NS::GfVec3d(1., 0., 0.), PXR_NS::GfVec3d(0., 0., 90.), PXR_NS::GfVec3d(0., 1., 0.), eSceneRotateOrderXYZ);
    // The pivot (0, 1, 0) moved by (1, 0, 0), doubled, then moved by (1, 2, 3).
    expectVecNear(PXR_NS::GfVec3d(3., 4., 3.), frame.origin, 1e-9);
    // A unit of translate along X is two world units along X.
    expectVecNear(PXR_NS::GfVec3d(2., 0., 0.), frame.axes[0], 1e-9);
    expectVecNear(PXR_NS::GfVec3d(0., 0., 2.), frame.axes[2], 1e-9);
    // The quarter turn about Z takes the prim's X to Y before the space doubles it.
    expectVecNear(PXR_NS::GfVec3d(0., 2., 0.), frame.scaleAxes[0], 1e-9);
    expectVecNear(PXR_NS::GfVec3d(-2., 0., 0.), frame.scaleAxes[1], 1e-9);
}

TEST(SceneGizmo, TheOpSpaceIsTheOpsBeforeItOverTheParent)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomXform parent = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/P"));
    parent.AddTranslateOp().Set(PXR_NS::GfVec3d(10., 0., 0.));
    PXR_NS::UsdGeomXform child = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/P/C"));
    child.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 5., 0.));
    PXR_NS::GfMatrix4d opMatrix;
    opMatrix.SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d(0., 0., 1.), 90.));
    child.AddTransformOp(PXR_NS::UsdGeomXformOp::PrecisionDouble, PXR_NS::TfToken("T")).Set(opMatrix);
    child.AddScaleOp().Set(PXR_NS::GfVec3f(2.f));
    const std::string opName = "xformOp:transform:T";

    PXR_NS::GfMatrix4d space;
    ASSERT_TRUE(computeOpSpace(child.GetPrim(), opName, 0., &space));
    // The scale comes after the op in the order, so it applies first and is not in the space.
    expectVecNear(PXR_NS::GfVec3d(10., 5., 0.), space.Transform(PXR_NS::GfVec3d(0.)), 1e-9);
    expectVecNear(PXR_NS::GfVec3d(1., 0., 0.), space.TransformDir(PXR_NS::GfVec3d(1., 0., 0.)), 1e-9);
    // What the op and the ops after it do, placed by the space, is the prim's world transform.
    PXR_NS::GfMatrix4d scale;
    scale.SetScale(2.);
    const PXR_NS::GfMatrix4d world = child.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(0.));
    EXPECT_TRUE(PXR_NS::GfIsClose(world, scale * opMatrix * space, 1e-9));

    EXPECT_FALSE(computeOpSpace(child.GetPrim(), "xformOp:transform:Missing", 0., &space));
    EXPECT_FALSE(computeOpSpace(stage->GetPrimAtPath(PXR_NS::SdfPath("/Nowhere")), opName, 0., &space));

    // A reset drops the parent.
    child.SetResetXformStack(true);
    ASSERT_TRUE(computeOpSpace(child.GetPrim(), opName, 0., &space));
    expectVecNear(PXR_NS::GfVec3d(0., 5., 0.), space.Transform(PXR_NS::GfVec3d(0.)), 1e-9);
}

TEST(SceneGizmo, PixelsPickTheHandleDrawnUnderThem)
{
    const View view = frontView();
    const Frame frame = identityFrame();
    const std::vector<HandleShape> shapes = buildHandles(frame, getHandleLength(view, frame));

    ASSERT_EQ((std::size_t)kNumHandles, shapes.size());
    for (HandleKindEnum kind : { eHandleKindTranslate, eHandleKindRotate, eHandleKindScale }) {
        for (int axis = 0; axis < 3; ++axis) {
            const int handle = makeHandle(kind, axis);
            EXPECT_EQ(kind, getHandleKind(handle));
            EXPECT_EQ(axis, getHandleAxis(handle));
        }
    }
    PXR_NS::GfVec2d p;
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindTranslate, 0), &p));
    EXPECT_NEAR(128. + 0.95 * kHandleLengthPixels, p[0], 1e-6);
    EXPECT_EQ(makeHandle(eHandleKindTranslate, 0), hitTest(view, shapes, p));
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindTranslate, 1), &p));
    EXPECT_EQ(makeHandle(eHandleKindTranslate, 1), hitTest(view, shapes, p + PXR_NS::GfVec2d(3., 0.)));
    // The box sits on the X arrow, and wins over it.
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindScale, 0), &p));
    EXPECT_EQ(makeHandle(eHandleKindScale, 0), hitTest(view, shapes, p));
    // The ring about Z faces the camera.
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindRotate, 2), &p));
    EXPECT_EQ(makeHandle(eHandleKindRotate, 2), hitTest(view, shapes, p));
    EXPECT_EQ(kNoHandle, hitTest(view, shapes, PXR_NS::GfVec2d(5., 5.)));
    EXPECT_EQ(kNoHandle, hitTest(view, shapes, PXR_NS::GfVec2d(128. + 0.95 * kHandleLengthPixels, 128. + 2. * kHitTolerancePixels)));
}

TEST(SceneGizmo, DragsMapToKnobChanges)
{
    const View view = frontView();
    const Frame frame = identityFrame();
    double change = 0.;

    // An arrow: world units along the axis, in translate units.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindTranslate, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(2.5, 0., 0.)), &change));
    EXPECT_NEAR(1.5, change, 1e-6);
    // Moving across the arrow does nothing.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindTranslate, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)), &change));
    EXPECT_NEAR(0., change, 1e-6);
    // In a space that doubles, a world unit is half a translate unit.
    PXR_NS::GfMatrix4d doubling;
    doubling.SetScale(2.);
    const Frame doubled = computeFrame(doubling, PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    ASSERT_TRUE(computeDragChange(view, doubled, makeHandle(eHandleKindTranslate, 1), pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(0., 3., 0.)), &change));
    EXPECT_NEAR(1., change, 1e-6);
    // The Z arrow points at the camera, so there is no line on screen to drag along.
    EXPECT_FALSE(computeDragChange(view, frame, makeHandle(eHandleKindTranslate, 2), PXR_NS::GfVec2d(128., 128.), PXR_NS::GfVec2d(140., 128.), &change));

    // A ring: degrees about its axis, counter-clockwise seen from the axis's tip.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindRotate, 2), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.)), &change));
    EXPECT_NEAR(90., change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindRotate, 2), pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)), &change));
    EXPECT_NEAR(-45., change, 1e-6);
    // The ring about Y is edge-on from here: the ray through the centre lies in its plane.
    EXPECT_FALSE(computeDragChange(view, frame, makeHandle(eHandleKindRotate, 1), PXR_NS::GfVec2d(128., 128.), PXR_NS::GfVec2d(140., 128.), &change));

    // A box: the ratio of the distances from the origin along its axis.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindScale, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(3., 0., 0.)), &change));
    EXPECT_NEAR(3., change, 1e-6);
    // Through the origin and beyond, the scale stops short of zero.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindScale, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(-1., 0., 0.)), &change));
    EXPECT_DOUBLE_EQ(0.001, change);
    // Moving across the box's axis leaves the scale as it was.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindScale, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)), &change));
    EXPECT_NEAR(1., change, 1e-6);
    // The box follows the rotated axis: after a quarter turn about Z, X scales along world Y.
    const Frame turned = computeFrame(PXR_NS::GfMatrix4d(1.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0., 0., 90.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    ASSERT_TRUE(computeDragChange(view, turned, makeHandle(eHandleKindScale, 0), pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(0., 2., 0.)), &change));
    EXPECT_NEAR(2., change, 1e-6);

    EXPECT_FALSE(computeDragChange(view, frame, kNoHandle, PXR_NS::GfVec2d(0.), PXR_NS::GfVec2d(1.), &change));
}

TEST(SceneGizmo, EveryCombinedPartIsPickedAloneWhereItIsAimedAt)
{
    const View view = obliqueView();
    const Frame frame = identityFrame();
    const std::vector<HandleShape> shapes = buildHandles(frame, getHandleLength(view, frame), eLayoutCombined);

    ASSERT_EQ((std::size_t)kNumAllHandles, shapes.size());
    EXPECT_EQ((std::size_t)kNumHandles, buildHandles(frame, getHandleLength(view, frame)).size());
    for (int handle = 0; handle < kNumAllHandles; ++handle) {
        PXR_NS::GfVec2d p;
        ASSERT_TRUE(getHandlePixel(view, frame, handle, &p, eLayoutCombined)) << "handle " << handle;
        EXPECT_EQ(handle, hitTest(view, shapes, p)) << "handle " << handle;
    }
    // The centre box covers the origin, ahead of the arrows and planes that meet there.
    EXPECT_EQ(kUniformScaleHandle, hitTest(view, shapes, pixelOf(view, PXR_NS::GfVec3d(0.))));
    EXPECT_EQ(kNoHandle, hitTest(view, shapes, PXR_NS::GfVec2d(2., 2.)));
    // The single layout has no planes or centre box to aim at.
    PXR_NS::GfVec2d p;
    EXPECT_FALSE(getHandlePixel(view, frame, kUniformScaleHandle, &p));
    EXPECT_FALSE(getHandlePixel(view, frame, makeHandle(eHandleKindPlane, 0), &p));

    // A larger handle size spreads the parts out with the handles; perspective keeps it from
    // being exactly twice as far on screen.
    PXR_NS::GfVec2d small, large;
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindScale, 0), &small, eLayoutCombined));
    ASSERT_TRUE(getHandlePixel(view, frame, makeHandle(eHandleKindScale, 0), &large, eLayoutCombined, 2.));
    const PXR_NS::GfVec2d centre = pixelOf(view, PXR_NS::GfVec3d(0.));
    EXPECT_GT((large - centre).GetLength(), 1.5 * (small - centre).GetLength());
    const std::vector<HandleShape> larger = buildHandles(frame, getHandleLength(view, frame, 2.), eLayoutCombined);
    EXPECT_EQ(makeHandle(eHandleKindScale, 0), hitTest(view, larger, large));
    EXPECT_NEAR(2. * getHandleLength(view, frame), getHandleLength(view, frame, 2.), 1e-9);
}

TEST(SceneGizmo, CombinedPartsDragAsTheirSingleModeTools)
{
    const View view = frontView();
    const Frame frame = identityFrame();
    double change = 0.;
    double second = 0.;

    // The arrows, rings and boxes measure a drag the same way in either layout.
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindTranslate, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(2.5, 0., 0.)), &change));
    EXPECT_NEAR(1.5, change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindRotate, 2), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(0., 1., 0.)), &change));
    EXPECT_NEAR(90., change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, makeHandle(eHandleKindScale, 0), pixelOf(view, PXR_NS::GfVec3d(1., 0., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(3., 0., 0.)), &change));
    EXPECT_NEAR(3., change, 1e-6);

    // The plane across Z moves along X, then Y.
    const int plane = makeHandle(eHandleKindPlane, 2);
    ASSERT_TRUE(computeDragChange(view, frame, plane, pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(2.5, 0.5, 0.)), &change, &second));
    EXPECT_NEAR(1.5, change, 1e-6);
    EXPECT_NEAR(-0.5, second, 1e-6);
    EXPECT_FALSE(computeDragChange(view, frame, plane, pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)),
                                   pixelOf(view, PXR_NS::GfVec3d(2.5, 0.5, 0.)), &change));
    // In a space that doubles, a world unit is half a translate unit on both axes.
    PXR_NS::GfMatrix4d doubling;
    doubling.SetScale(2.);
    const Frame doubled = computeFrame(doubling, PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    ASSERT_TRUE(computeDragChange(view, doubled, plane, pixelOf(view, PXR_NS::GfVec3d(0.)),
                                  pixelOf(view, PXR_NS::GfVec3d(2., 4., 0.)), &change, &second));
    EXPECT_NEAR(1., change, 1e-6);
    EXPECT_NEAR(2., second, 1e-6);

    // The centre box grows half again for half a handle length right or up, and shrinks down.
    const PXR_NS::GfVec2d press(128., 128.);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(45., 0.), &change));
    EXPECT_NEAR(1.5, change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(0., -45.), &change));
    EXPECT_NEAR(1.5, change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(0., 45.), &change));
    EXPECT_NEAR(0.5, change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(0., 1000.), &change));
    EXPECT_DOUBLE_EQ(0.001, change);
}

TEST(SceneGizmo, SnapRoundsDragsToTheGridOrToIncrements)
{
    const View view = frontView();
    const Frame frame = identityFrame();
    const int arrowX = makeHandle(eHandleKindTranslate, 0);
    const int ringZ = makeHandle(eHandleKindRotate, 2);
    const int boxX = makeHandle(eHandleKindScale, 0);
    const int plane = makeHandle(eHandleKindPlane, 2);
    const PXR_NS::GfVec3d unitX(1., 0., 0.);
    const PXR_NS::GfVec3d at22(std::cos(22. * M_PI / 180.), std::sin(22. * M_PI / 180.), 0.);
    double change = 0.;
    double second = 0.;

    SnapSettings grid;
    grid.mode = eSnapModeGrid;
    grid.gridSpacing = 0.25;
    grid.translateStep = 1.;
    grid.rotateStep = 15.;
    grid.scaleStep = 0.1;
    SnapSettings increments = grid;
    increments.mode = eSnapModeIncrements;
    increments.translateStep = 0.25;
    SnapSettings none = grid;
    none.mode = eSnapModeNone;

    ASSERT_TRUE(computeDragChange(view, frame, arrowX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(1.37, 0., 0.)), &change, nullptr, none));
    EXPECT_NEAR(0.37, change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, arrowX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(1.37, 0., 0.)), &change, nullptr, grid));
    EXPECT_NEAR(0.25, change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, arrowX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(1.37, 0., 0.)), &change, nullptr, increments));
    EXPECT_NEAR(0.25, change, 1e-9);

    // The grid holds the world position, not the offset: from 0.1, a 0.37 drag reaches 0.5.
    const Frame moved = computeFrame(PXR_NS::GfMatrix4d(1.), PXR_NS::GfVec3d(0.1, 0., 0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    ASSERT_TRUE(computeDragChange(view, moved, arrowX, pixelOf(view, PXR_NS::GfVec3d(1.1, 0., 0.)), pixelOf(view, PXR_NS::GfVec3d(1.47, 0., 0.)), &change, nullptr, grid));
    EXPECT_NEAR(0.4, change, 1e-9);
    // Increments step the offset instead.
    ASSERT_TRUE(computeDragChange(view, moved, arrowX, pixelOf(view, PXR_NS::GfVec3d(1.1, 0., 0.)), pixelOf(view, PXR_NS::GfVec3d(1.47, 0., 0.)), &change, nullptr, increments));
    EXPECT_NEAR(0.25, change, 1e-9);

    // A Local axis at 45 degrees stops where it passes closest to the grid point nearest the drag:
    // the origin is dragged to (0.92, 0.92), so it stops at (1, 1).
    SnapSettings unitGrid = grid;
    unitGrid.gridSpacing = 1.;
    PXR_NS::GfMatrix4d turning;
    turning.SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d(0., 0., 1.), 45.));
    const Frame turned = computeFrame(turning, PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    ASSERT_NEAR(1., turned.axes[0].GetLength(), 1e-9);
    const PXR_NS::GfVec3d diagonal = PXR_NS::GfVec3d(1., 1., 0.).GetNormalized();
    ASSERT_TRUE(computeDragChange(view, turned, arrowX, pixelOf(view, diagonal), pixelOf(view, diagonal * 2.3), &change, nullptr, unitGrid));
    EXPECT_NEAR(std::sqrt(2.), change, 1e-9);

    // The plane across Z lands both of its axes on the grid, or steps both.
    SnapSettings halfGrid = grid;
    halfGrid.gridSpacing = 0.5;
    ASSERT_TRUE(computeDragChange(view, frame, plane, pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)), pixelOf(view, PXR_NS::GfVec3d(2.4, 0.3, 0.)), &change, &second, halfGrid));
    EXPECT_NEAR(1.5, change, 1e-9);
    EXPECT_NEAR(-0.5, second, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, plane, pixelOf(view, PXR_NS::GfVec3d(1., 1., 0.)), pixelOf(view, PXR_NS::GfVec3d(2.4, 0.3, 0.)), &change, &second, increments));
    EXPECT_NEAR(1.5, change, 1e-9);
    EXPECT_NEAR(-0.75, second, 1e-9);

    // Rotate and scale step only with increments.
    ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at22), &change, nullptr, grid));
    EXPECT_NEAR(22., change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at22), &change, nullptr, increments));
    EXPECT_NEAR(15., change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, boxX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(1.23, 0., 0.)), &change, nullptr, grid));
    EXPECT_NEAR(1.23, change, 1e-6);
    ASSERT_TRUE(computeDragChange(view, frame, boxX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(1.23, 0., 0.)), &change, nullptr, increments));
    EXPECT_NEAR(1.2, change, 1e-9);
    // A factor never steps down to nothing.
    ASSERT_TRUE(computeDragChange(view, frame, boxX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(0.02, 0., 0.)), &change, nullptr, increments));
    EXPECT_NEAR(0.1, change, 1e-9);
    const PXR_NS::GfVec2d press(128., 128.);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(45., 0.), &change, nullptr, increments));
    EXPECT_NEAR(1.5, change, 1e-9);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(40., 0.), &change, nullptr, increments));
    EXPECT_NEAR(1.4, change, 1e-9);

    // A step finer than the smallest factor does not lower that floor.
    SnapSettings tiny = increments;
    tiny.scaleStep = 1e-6;
    ASSERT_TRUE(computeDragChange(view, frame, boxX, pixelOf(view, unitX), pixelOf(view, PXR_NS::GfVec3d(0.0001, 0., 0.)), &change, nullptr, tiny));
    EXPECT_NEAR(0.001, change, 1e-12);
    ASSERT_TRUE(computeDragChange(view, frame, kUniformScaleHandle, press, press + PXR_NS::GfVec2d(0., 1000.), &change, nullptr, tiny));
    EXPECT_NEAR(0.001, change, 1e-12);
}

TEST(SceneGizmo, ARingKeepsTurningPastHalfATurn)
{
    const View view = frontView();
    const Frame frame = identityFrame();
    const int ringZ = makeHandle(eHandleKindRotate, 2);
    const PXR_NS::GfVec3d unitX(1., 0., 0.);
    const auto at = [](double degrees) {
        return PXR_NS::GfVec3d(std::cos(degrees * M_PI / 180.), std::sin(degrees * M_PI / 180.), 0.);
    };
    SnapSettings increments;
    increments.mode = eSnapModeIncrements;
    increments.rotateStep = 15.;
    double change = 0.;

    ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at(190.)), &change, nullptr, increments));
    EXPECT_NEAR(-165., change, 1e-9);

    RotateTrack track;
    for (double degrees : { 90., 170., 190., 260. }) {
        ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at(degrees)), &change, nullptr, increments, &track));
        EXPECT_NEAR(std::round(degrees / 15.) * 15., change, 1e-9);
    }
    ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at(170.)), &change, nullptr, increments, &track));
    EXPECT_NEAR(165., change, 1e-9);

    RotateTrack clockwise;
    for (double degrees : { -90., -170., -190., -260. }) {
        ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at(degrees)), &change, nullptr, increments, &clockwise));
        EXPECT_NEAR(std::round(degrees / 15.) * 15., change, 1e-9);
    }
    // The same pixel again, as a modifier change measures it, leaves the turn where it was.
    ASSERT_TRUE(computeDragChange(view, frame, ringZ, pixelOf(view, unitX), pixelOf(view, at(-260.)), &change, nullptr, increments, &clockwise));
    EXPECT_NEAR(-255., change, 1e-9);
}

TEST(SceneGizmo, TheWidgetsDeltasMoveInPlanesAndScaleFromTheOrigin)
{
    Frame frame = identityFrame();
    frame.origin = PXR_NS::GfVec3d(1., 0., 0.);

    const PXR_NS::GfMatrix4d move = SceneTransformWidget::computeDelta(frame, makeHandle(eHandleKindPlane, 2), 1., 2.);
    expectVecNear(PXR_NS::GfVec3d(1., 2., 0.), move.Transform(PXR_NS::GfVec3d(0.)), 1e-9);
    const PXR_NS::GfMatrix4d across = SceneTransformWidget::computeDelta(frame, makeHandle(eHandleKindPlane, 0), 1., 2.);
    expectVecNear(PXR_NS::GfVec3d(0., 1., 2.), across.Transform(PXR_NS::GfVec3d(0.)), 1e-9);
    const PXR_NS::GfMatrix4d grow = SceneTransformWidget::computeDelta(frame, kUniformScaleHandle, 2.);
    expectVecNear(PXR_NS::GfVec3d(1., 0., 0.), grow.Transform(PXR_NS::GfVec3d(1., 0., 0.)), 1e-9);
    expectVecNear(PXR_NS::GfVec3d(3., 2., 2.), grow.Transform(PXR_NS::GfVec3d(2., 1., 1.)), 1e-9);
}

TEST(SceneGizmo, ParentSpacePointsAlongTheParentsAxes)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    // The parent turns a quarter about Z, then moves by (10, 0, 0).
    PXR_NS::UsdGeomXform parent = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/P"));
    parent.AddTranslateOp().Set(PXR_NS::GfVec3d(10., 0., 0.));
    parent.AddRotateZOp().Set(90.f);
    // The child moves by (0, 5, 0) in the parent after turning a quarter about its own X.
    PXR_NS::UsdGeomXform child = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/P/C"));
    child.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 5., 0.));
    child.AddRotateXOp().Set(90.f);
    const std::vector<PXR_NS::UsdPrim> prims = { child.GetPrim() };

    Frame parentFrame;
    ASSERT_TRUE(SceneTransformWidget::computeFrame(prims, 0., SceneTransform::eSpaceParent, SceneTransform::ePivotCurrentPrim, &parentFrame));
    expectVecNear(PXR_NS::GfVec3d(5., 0., 0.), parentFrame.origin, 1e-6);
    expectVecNear(PXR_NS::GfVec3d(0., 1., 0.), parentFrame.axes[0], 1e-6);
    expectVecNear(PXR_NS::GfVec3d(-1., 0., 0.), parentFrame.axes[1], 1e-6);
    expectVecNear(PXR_NS::GfVec3d(0., 0., 1.), parentFrame.axes[2], 1e-6);
    for (int i = 0; i < 3; ++i) {
        expectVecNear(parentFrame.axes[i], parentFrame.rotateAxes[i], 1e-9);
        expectVecNear(parentFrame.axes[i], parentFrame.scaleAxes[i], 1e-9);
    }

    // The child's own turn shows in Local space only.
    Frame localFrame;
    ASSERT_TRUE(SceneTransformWidget::computeFrame(prims, 0., SceneTransform::eSpaceLocal, SceneTransform::ePivotCurrentPrim, &localFrame));
    expectVecNear(PXR_NS::GfVec3d(0., 1., 0.), localFrame.axes[0], 1e-6);
    expectVecNear(PXR_NS::GfVec3d(0., 0., 1.), localFrame.axes[1], 1e-6);
    Frame worldFrame;
    ASSERT_TRUE(SceneTransformWidget::computeFrame(prims, 0., SceneTransform::eSpaceWorld, SceneTransform::ePivotCurrentPrim, &worldFrame));
    expectVecNear(PXR_NS::GfVec3d(1., 0., 0.), worldFrame.axes[0], 1e-9);

    // An edited pivot puts the origin where it was left, and falls back to the prim's without one.
    const PXR_NS::GfVec3d edited(1., 2., 3.);
    Frame editedFrame;
    ASSERT_TRUE(SceneTransformWidget::computeFrame(prims, 0., SceneTransform::eSpaceParent, SceneTransform::ePivotEdited, &editedFrame, &edited));
    expectVecNear(edited, editedFrame.origin, 1e-9);
    ASSERT_TRUE(SceneTransformWidget::computeFrame(prims, 0., SceneTransform::eSpaceParent, SceneTransform::ePivotEdited, &editedFrame));
    expectVecNear(PXR_NS::GfVec3d(5., 0., 0.), editedFrame.origin, 1e-6);

    // A prim under the root has the world for its parent.
    PXR_NS::UsdGeomXform top = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Top"));
    top.AddRotateZOp().Set(90.f);
    ASSERT_TRUE(SceneTransformWidget::computeFrame({ top.GetPrim() }, 0., SceneTransform::eSpaceParent, SceneTransform::ePivotCurrentPrim, &parentFrame));
    expectVecNear(PXR_NS::GfVec3d(1., 0., 0.), parentFrame.axes[0], 1e-9);
    EXPECT_FALSE(SceneTransformWidget::computeFrame({}, 0., SceneTransform::eSpaceParent, SceneTransform::ePivotCurrentPrim, &parentFrame));
}

namespace {
// A camera 10 units from the origin along eye's direction, looking at the origin.
View
viewFrom(const PXR_NS::GfVec3d& eye)
{
    const PXR_NS::GfVec3d direction = eye.GetNormalized();
    const PXR_NS::GfVec3d up = (std::abs(direction[1]) < 0.9) ? PXR_NS::GfVec3d(0., 1., 0.) : PXR_NS::GfVec3d(1., 0., 0.);
    PXR_NS::GfMatrix4d lookAt;

    lookAt.SetLookAt(direction * 10., PXR_NS::GfVec3d(0.), up);
    PXR_NS::GfFrustum frustum;
    frustum.SetPositionAndRotationFromMatrix(lookAt.GetInverse());
    frustum.SetPerspective(45., 1., 0.1, 1000.);

    return View(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), kSize, kSize);
}

const SceneRotateOrderEnum kAllRotateOrders[] = {
    eSceneRotateOrderXYZ, eSceneRotateOrderXZY, eSceneRotateOrderYXZ, eSceneRotateOrderYZX, eSceneRotateOrderZXY, eSceneRotateOrderZYX
};
} // anonymous namespace

TEST(SceneGizmo, RotateOrdersComposeAsUsdRotateOps)
{
    const PXR_NS::GfVec3d rotate(30., -45., 60.);

    for (SceneRotateOrderEnum order : kAllRotateOrders) {
        // The orders are listed as USD lists its three-angle rotate ops.
        const PXR_NS::UsdGeomXformOp::Type type = (PXR_NS::UsdGeomXformOp::Type)(PXR_NS::UsdGeomXformOp::TypeRotateXYZ + (int)order);
        const PXR_NS::GfMatrix4d expected = PXR_NS::UsdGeomXformOp::GetOpTransform(type, PXR_NS::VtValue(rotate));
        EXPECT_TRUE(PXR_NS::GfIsClose(expected, SceneNodeAuthoring::composeRotationMatrix(rotate, order), 1e-9)) << "order " << (int)order;
    }
}

TEST(SceneGizmo, RotationsDecomposeBackToTheirRotateValues)
{
    const PXR_NS::GfVec3d values[] = {
        PXR_NS::GfVec3d(30., -45., 60.),
        PXR_NS::GfVec3d(-170., 20., 95.),
        PXR_NS::GfVec3d(10., 90., -25.), // gimbal lock for the orders whose middle axis is Y
        PXR_NS::GfVec3d(0., 0., 0.),
    };

    for (SceneRotateOrderEnum order : kAllRotateOrders) {
        for (const PXR_NS::GfVec3d& rotate : values) {
            const PXR_NS::GfMatrix4d rotation = SceneNodeAuthoring::composeRotationMatrix(rotate, order);
            const PXR_NS::GfVec3d decomposed = SceneNodeAuthoring::decomposeRotationMatrix(rotation, order, rotate);
            EXPECT_TRUE(PXR_NS::GfIsClose(rotation, SceneNodeAuthoring::composeRotationMatrix(decomposed, order), 1e-9))
                << "order " << (int)order << " rotate " << rotate[0] << " " << rotate[1] << " " << rotate[2];
        }
        // Away from gimbal lock the values closest to the hint are the values composed.
        const PXR_NS::GfVec3d rotate(30., -45., 60.);
        expectVecNear(rotate, SceneNodeAuthoring::decomposeRotationMatrix(SceneNodeAuthoring::composeRotationMatrix(rotate, order), order, rotate), 1e-7);
        // A hint a full turn away on X keeps the value near it rather than in -180..180.
        const PXR_NS::GfVec3d turned(390., -45., 60.);
        expectVecNear(turned, SceneNodeAuthoring::decomposeRotationMatrix(SceneNodeAuthoring::composeRotationMatrix(rotate, order), order, PXR_NS::GfVec3d(385., -40., 62.)), 1e-7);
    }
}

TEST(SceneGizmo, EachRingTurnsThePrimAboutItselfThroughItsOwnAngle)
{
    // A quarter turn about Y in XYZ order carries the X angle's axis to -Z: the X ring faces Z.
    const Frame quarter = computeFrame(PXR_NS::GfMatrix4d(1.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0., 90., 0.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    expectVecNear(PXR_NS::GfVec3d(0., 0., -1.), quarter.rotateAxes[0], 1e-9);
    expectVecNear(PXR_NS::GfVec3d(0., 1., 0.), quarter.rotateAxes[1], 1e-9);
    expectVecNear(PXR_NS::GfVec3d(0., 0., 1.), quarter.rotateAxes[2], 1e-9);

    const PXR_NS::GfVec3d rotates[] = {
        PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0., 90., 0.), PXR_NS::GfVec3d(30., -45., 60.), PXR_NS::GfVec3d(120., 75., -150.), PXR_NS::GfVec3d(-20., 10., 85.)
    };
    const double kTurn = 5.;

    for (SceneRotateOrderEnum order : kAllRotateOrders) {
        for (const PXR_NS::GfVec3d& rotate : rotates) {
            const Frame frame = computeFrame(PXR_NS::GfMatrix4d(1.), PXR_NS::GfVec3d(0.), rotate, PXR_NS::GfVec3d(0.), order);
            const PXR_NS::GfMatrix4d before = SceneNodeAuthoring::composeRotationMatrix(rotate, order);
            const double length = 1.;
            const std::vector<HandleShape> shapes = buildHandles(frame, length);

            for (int axis = 0; axis < 3; ++axis) {
                const std::string where = "order " + std::to_string((int)order) + " rotate (" + std::to_string(rotate[0]) + ", " + std::to_string(rotate[1]) + ", " + std::to_string(rotate[2]) + ") axis " + std::to_string(axis);
                const PXR_NS::GfVec3d n = frame.rotateAxes[axis].GetNormalized();
                // The ring is drawn about the axis its drag is measured about.
                const HandleShape& ring = shapes[axis * 3 + 1];
                ASSERT_EQ(makeHandle(eHandleKindRotate, axis), ring.handle);
                for (const PXR_NS::GfVec3d& p : ring.points) {
                    EXPECT_NEAR(0., PXR_NS::GfDot(p - frame.origin, n), 1e-9) << where;
                }
                // A small drag along the ring, seen from near its axis so the ring faces the camera.
                const View view = viewFrom(n + PXR_NS::GfVec3d(0.2, 0.3, 0.1));
                const PXR_NS::GfVec3d start = ring.points[0];
                const PXR_NS::GfVec3d end = PXR_NS::GfMatrix4d(1.).SetRotate(PXR_NS::GfRotation(n, kTurn)).Transform(start);
                double change = 0.;
                ASSERT_TRUE(computeDragChange(view, frame, ring.handle, pixelOf(view, start), pixelOf(view, end), &change)) << where;
                EXPECT_NEAR(kTurn, change, 1e-6) << where;

                // The viewer adds the change to the ring's own component only; the prim then
                // turns about the drawn ring's axis, after its rotation.
                PXR_NS::GfVec3d after = rotate;
                after[axis] += change;
                const PXR_NS::GfMatrix4d expected = before * PXR_NS::GfMatrix4d(1.).SetRotate(PXR_NS::GfRotation(n, change));
                EXPECT_TRUE(PXR_NS::GfIsClose(expected, SceneNodeAuthoring::composeRotationMatrix(after, order), 1e-9)) << where;
            }
        }
    }
}

// ---------------------------------------------------------------------------

namespace {
void
sendMouse(QWidget* widget,
          QEvent::Type type,
          const QPointF& pos,
          Qt::MouseButton button,
          Qt::MouseButtons buttons)
{
    QMouseEvent event(type, pos, widget->mapToGlobal(pos), button, buttons, Qt::NoModifier);

    QCoreApplication::sendEvent(widget, &event);
}
} // anonymous namespace

// The scene viewer's handles for a USDEditTransform, driven by mouse events on the widget: no GL is
// needed to pick and drag them, only to draw them.
class SceneGizmoDragTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
        _prim = create(PLUGINID_NATRON_USDXFORMPRIM);
        _transform = create(PLUGINID_NATRON_USDEDITTRANSFORM);
        ASSERT_TRUE(_prim && _transform);
        KnobString* primPath = dynamic_cast<KnobString*>(_prim->getKnobByName(kSceneParamPrimPath).get());
        KnobString* pattern = dynamic_cast<KnobString*>(_transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());
        ASSERT_TRUE(primPath && pattern);
        primPath->setValue(std::string("/Thing"));
        pattern->setValue(std::string("/Thing"));
        ASSERT_TRUE(_transform->connectInput(_prim, 0));
        _effect = dynamic_cast<USDEditTransform*>(_transform->getEffectInstance().get());
        ASSERT_TRUE(_effect != NULL);
        _translate = _effect->getTransformKnobs().translate.lock();
        ASSERT_TRUE(bool(_translate));
        _viewport.reset(new SceneViewport);
        _viewport->resize(kSize, kSize);
        _viewport->setUndoHistory(&_history);
        NodePtr transform = _transform;
        _viewport->setTransformNodeProvider([transform]() {
            return transform;
        });
        _viewport->setTransformTool(SceneTransform::eToolNodeHandle);
        showScene();
        SceneViewportRenderer::FreeCamera camera;
        camera.distance = 10.;
        camera.fovY = 45.;
        _viewport->getRenderer().setFreeCamera(camera);
        _viewport->refreshTransformHandles();
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->getRenderer().holdStageForTests(false);
        }
        _viewport.reset();
        _history.clear();
        _translate.reset();
        SceneQueryPool::instance().releaseIdle();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, _app->getProject());

        return _app->createNode(args);
    }

    // Evaluates node, the transform by default, and shows its scene at frame 1, as the viewer does
    // after an edit.
    void showScene(const NodePtr& node = NodePtr())
    {
        ScenePayload payload;
        std::string error;
        const NodePtr shown = node ? node : _transform;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  shown->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        _viewport->setScene(payload, 1., 24.);
        // The viewport's worker syncs its stage, which the handles are placed from. The load thread
        // then commits the loads the draw policy asks for under the viewer lock, held exclusively,
        // and a hit test meanwhile answers busy with no handle, as a press defers.
        const auto settled = [this]() {
            return _viewport->isSceneSynced() && !_viewport->isDrawPolicyPending() && !_viewport->getRenderer().hasOutstandingStageLoads();
        };
        QElapsedTimer timer;
        timer.start();
        while (!settled() && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        ASSERT_TRUE(_viewport->isSceneSynced());
        ASSERT_FALSE(_viewport->isDrawPolicyPending());
        ASSERT_FALSE(_viewport->getRenderer().hasOutstandingStageLoads());
        ASSERT_TRUE(_viewport->getError().isEmpty()) << _viewport->getError().toStdString();
    }

    // The hit test only try-locks the stage and answers busy while any reader or writer holds it,
    // which a background reader can do again after the scene has synced.
    int hitTestUntilNotBusy(const QPointF& press, bool* busy)
    {
        QElapsedTimer timer;
        timer.start();
        int handle = kNoHandle;
        do {
            *busy = false;
            handle = _viewport->getRenderer().hitTestTransformHandles(press.x() + 0.5, press.y() + 0.5, kSize, kSize, busy);
            if (*busy) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
        } while (*busy && (timer.elapsed() < 30000));
        return handle;
    }

    // The prims the selection's handles sit on, as a press would take them, waiting out a reader.
    bool selectionTargets(SceneTransformDrag* drag)
    {
        QElapsedTimer timer;
        timer.start();
        bool busy = false;
        bool found = false;
        do {
            busy = false;
            found = _viewport->getRenderer().getSelectionTransformPrims(1., drag, &busy);
            if (busy) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
        } while (busy && (timer.elapsed() < 30000));

        return found;
    }

    // A drag whose press, move or release found the stage held is written once the holder lets go
    // and the viewport hears of it, an event-loop turn or more after the release.
    void waitForDeferredInput()
    {
        QElapsedTimer timer;
        timer.start();
        while (_viewport->hasDeferredInput() && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        EXPECT_FALSE(_viewport->hasDeferredInput()) << deferredInputState();
    }

    // What the viewport made of the last press it deferred, for failure messages.
    std::string deferredInputState() const
    {
        return QString::fromUtf8("deferred %1, last outcome \"%2\", dragged handle %3")
            .arg(_viewport->property("natronSceneDeferredClicks").toInt())
            .arg(_viewport->property("natronSceneDeferredClickOutcome").toString())
            .arg(_viewport->property("natronSceneDraggedHandle").toInt())
            .toStdString();
    }

    QPointF handlePixel(int handle)
    {
        double x = 0., y = 0.;

        EXPECT_TRUE(_viewport->getRenderer().getTransformHandlePixel(handle, kSize, kSize, &x, &y));

        // Widget coordinates: the viewport's pixels are device pixels, a ratio of 1 here.
        return QPointF(std::floor(x), std::floor(y));
    }

    AppInstancePtr _app;
    NodePtr _prim, _transform;
    USDEditTransform* _effect = NULL;
    KnobDoublePtr _translate;
    UndoHistory _history;
    std::unique_ptr<SceneViewport> _viewport;
};

// natronSceneTransformNodes follows the selected nodes provider, under the transform tools only.
TEST_F(SceneGizmoDragTest, TheSelectedNodesArePublishedAsTheyResolve)
{
    std::vector<NodePtr> selection;
    NodePtr viewed = _transform;
    _viewport->setViewedNodeProvider([viewed]() {
        return viewed;
    });
    _viewport->setSelectedNodesProvider([&selection]() {
        return selection;
    });
    _viewport->setTransformTool(SceneTransform::eToolTranslate);
    const auto published = [this]() {
        return _viewport->property("natronSceneTransformNodes").toList();
    };

    _viewport->refreshTransformHandles();
    EXPECT_TRUE(published().isEmpty());

    selection = { _prim };
    _viewport->refreshTransformHandles();
    ASSERT_EQ(1, published().size());
    const QVariantList entry = published().front().toList();
    ASSERT_EQ(4, entry.size());
    EXPECT_EQ(QString::fromStdString(_prim->getFullyQualifiedName()), entry[0].toString());
    EXPECT_EQ(QString::fromUtf8("draggable"), entry[1].toString());
    EXPECT_EQ(QString::fromUtf8("/Thing"), entry[2].toString());
    EXPECT_TRUE(entry[3].toString().isEmpty());

    // The last selected node comes last.
    selection = { _prim, _transform };
    _viewport->refreshTransformHandles();
    ASSERT_EQ(2, published().size());
    EXPECT_EQ(QString::fromStdString(_transform->getFullyQualifiedName()), published().back().toList().value(0).toString());

    // The Select tool resolves nothing.
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(published().isEmpty());

    _viewport->setTransformTool(SceneTransform::eToolTransform);
    selection.clear();
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(published().isEmpty());
    _viewport->setSelectedNodesProvider(std::function<std::vector<NodePtr>()>());
}

TEST_F(SceneGizmoDragTest, DraggingAnArrowSetsTranslateAsOneUndoableEdit)
{
    ASSERT_TRUE(_viewport->getRenderer().hasTransformHandles());
    std::string primPath, opName;
    ASSERT_TRUE(_effect->getHandleTarget(_viewport->getRenderer().getSyncedPayload(), &primPath, &opName));
    EXPECT_EQ(std::string("/Thing"), primPath);

    const QPointF press = handlePixel(makeHandle(eHandleKindTranslate, 0));
    bool busy = false;
    EXPECT_EQ(makeHandle(eHandleKindTranslate, 0), hitTestUntilNotBusy(press, &busy));
    EXPECT_FALSE(busy);
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(10., 0.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(20., 3.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, press + QPointF(20., 3.), Qt::LeftButton, Qt::NoButton);
    waitForDeferredInput();

    // Twenty pixels at the depth of the origin, along X only.
    const double moved = 20. * kPixel;
    EXPECT_NEAR(moved, _translate->getValue(0), 0.05 * moved) << deferredInputState();
    EXPECT_DOUBLE_EQ(0., _translate->getValue(1));
    EXPECT_DOUBLE_EQ(0., _translate->getValue(2));
    // Both moves are one edit.
    ASSERT_EQ(1, _history.count()) << deferredInputState();

    // The drag reaches the scene: the prim moves by the dragged amount.
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              _transform->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
        << error;
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage)) << error;
        const PXR_NS::GfMatrix4d world = PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/Thing"))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.));
        EXPECT_NEAR(_translate->getValue(0), world.ExtractTranslation()[0], 1e-9);
    }

    _history.undo();
    EXPECT_DOUBLE_EQ(0., _translate->getValue(0));
    _history.redo();
    EXPECT_NEAR(moved, _translate->getValue(0), 0.05 * moved);

    // A second drag is a second edit.
    showScene();
    _viewport->refreshTransformHandles();
    const QPointF again = handlePixel(makeHandle(eHandleKindTranslate, 0));
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, again, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, again + QPointF(-10., 0.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, again + QPointF(-10., 0.), Qt::LeftButton, Qt::NoButton);
    waitForDeferredInput();
    EXPECT_EQ(2, _history.count()) << deferredInputState();
    EXPECT_NEAR(10. * kPixel, _translate->getValue(0), 0.1 * moved);
    _history.undo();
    EXPECT_NEAR(moved, _translate->getValue(0), 0.05 * moved);
}

TEST_F(SceneGizmoDragTest, ADragPressedWhileTheStageIsHeldIsStillOneEdit)
{
    ASSERT_TRUE(_viewport->getRenderer().hasTransformHandles());
    const QPointF press = handlePixel(makeHandle(eHandleKindTranslate, 0));

    // Pressed, dragged and released before the holder lets go, as a quick drag under load is.
    _viewport->getRenderer().holdStageForTests(true);
    bool busy = false;
    EXPECT_EQ(kNoHandle, _viewport->getRenderer().hitTestTransformHandles(press.x() + 0.5, press.y() + 0.5, kSize, kSize, &busy));
    EXPECT_TRUE(busy);
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(10., 0.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(20., 3.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, press + QPointF(20., 3.), Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(0, _history.count());
    EXPECT_DOUBLE_EQ(0., _translate->getValue(0));

    EXPECT_TRUE(_viewport->hasDeferredInput());

    // The hold lets go without a word, so the stage-free wake is what replays the drag.
    const U64 wakesBefore = _viewport->getRenderer().getStageFreeWakeCount();
    _viewport->getRenderer().holdStageForTests(false);
    waitForDeferredInput();
    EXPECT_GT(_viewport->getRenderer().getStageFreeWakeCount(), wakesBefore);
    const double moved = 20. * kPixel;
    EXPECT_NEAR(moved, _translate->getValue(0), 0.05 * moved) << deferredInputState();
    EXPECT_DOUBLE_EQ(0., _translate->getValue(1));
    EXPECT_DOUBLE_EQ(0., _translate->getValue(2));
    ASSERT_EQ(1, _history.count()) << deferredInputState();
    _history.undo();
    EXPECT_DOUBLE_EQ(0., _translate->getValue(0));
}

TEST_F(SceneGizmoDragTest, AnAnimatedEditKeysTheFrameAndItsUndoRemovesTheKey)
{
    ASSERT_FALSE(_translate->isAnimated(0));
    std::vector<SceneKnobEdit> edits;
    for (int d = 0; d < _translate->getDimension(); ++d) {
        SceneKnobEdit edit = makeSceneKnobEdit(_translate, d, 3., _translate->getValueAtTime(3., d));
        edit.animated = true;
        edit.hadKey = false;
        edits.push_back(edit);
    }
    _history.openStep(QString::fromUtf8("Key"));
    applySceneKnobEdits(_transform, 3., edits, &_history, QString::fromUtf8("Key"));
    _history.closeStep();

    for (int d = 0; d < _translate->getDimension(); ++d) {
        EXPECT_TRUE(_translate->isAnimated(d));
        EXPECT_GE(_translate->getKeyFrameIndex(ViewSpec::current(), d, 3.), 0);
    }
    ASSERT_EQ(1, _history.count());
    _history.undo();
    for (int d = 0; d < _translate->getDimension(); ++d) {
        EXPECT_FALSE(_translate->isAnimated(d));
    }
}

TEST_F(SceneGizmoDragTest, OnlyTheNodeHandleToolDrawsTheNodesHandles)
{
    ASSERT_TRUE(_viewport->getRenderer().hasTransformHandles());
    for (int tool : { SceneTransform::eToolSelect, SceneTransform::eToolTranslate, SceneTransform::eToolRotate, SceneTransform::eToolScale }) {
        _viewport->setTransformTool(tool);
        EXPECT_EQ(tool, _viewport->getTransformTool());
        EXPECT_FALSE(_viewport->getRenderer().hasTransformHandles()) << "tool " << tool;
    }
    _viewport->setTransformTool(SceneTransform::eToolNodeHandle);
    EXPECT_EQ(int(SceneTransform::eToolNodeHandle), _viewport->getTransformTool());
    EXPECT_TRUE(_viewport->getRenderer().hasTransformHandles());

    // Without a node being edited the tool cannot be chosen.
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->setTransformNodeProvider([]() {
        return NodePtr();
    });
    _viewport->setTransformTool(SceneTransform::eToolNodeHandle);
    EXPECT_EQ(int(SceneTransform::eToolSelect), _viewport->getTransformTool());

    // A paint node's painting is its node handle, which has no transform handles.
    NodePtr usdPaint = create(PLUGINID_NATRON_USDTEXTUREPAINT);
    NodePtr geoPaint = create(PLUGINID_NATRON_GEOTEXTUREPAINT);
    ASSERT_TRUE(usdPaint && geoPaint);
    EXPECT_TRUE(_viewport->drawsHandleOf(usdPaint));
    EXPECT_TRUE(_viewport->drawsHandleOf(geoPaint));
    _viewport->setTransformNodeProvider([usdPaint]() {
        return usdPaint;
    });
    EXPECT_TRUE(_viewport->offersTransformTool(SceneTransform::eToolNodeHandle));
    _viewport->setTransformTool(SceneTransform::eToolNodeHandle);
    EXPECT_EQ(int(SceneTransform::eToolNodeHandle), _viewport->getTransformTool());
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(_viewport->getRenderer().hasTransformHandles());

    // A USDTexturePaint paints a stage, which geometry is not shown as.
    _viewport->setGeometryContext(true);
    EXPECT_FALSE(_viewport->drawsHandleOf(usdPaint));
    EXPECT_TRUE(_viewport->drawsHandleOf(geoPaint));
    _viewport->setGeometryContext(false);
}

// A selected USDEditTransform draws its op's handles under each moving tool, filtered by the tool
// and in place of the selection's, and a drag of them writes it, its panel closed.
TEST_F(SceneGizmoDragTest, ASelectedEditTransformShowsItsOwnHandlesUnderEachTool)
{
    NodePtr transform = _transform;
    std::vector<NodePtr> selection = { transform };
    _viewport->setTransformNodeProvider([]() {
        return NodePtr();
    });
    _viewport->setViewedNodeProvider([transform]() {
        return transform;
    });
    _viewport->setSelectedNodesProvider([&selection]() {
        return selection;
    });
    _viewport->selectPaths(QStringList { QString::fromUtf8("/Thing") });
    const int tools[] = { SceneTransform::eToolTranslate, SceneTransform::eToolRotate, SceneTransform::eToolScale, SceneTransform::eToolTransform };
    for (int tool : tools) {
        SCOPED_TRACE(testing::Message() << "tool " << tool);
        _viewport->setTransformTool(tool);
        _viewport->refreshTransformHandles();
        EXPECT_TRUE(_viewport->getRenderer().hasTransformHandles());
        EXPECT_FALSE(_viewport->getRenderer().hasSelectionHandles());
        std::vector<int> handles;
        std::vector<double> pixels, frame;
        bool busy = false;
        ASSERT_TRUE(_viewport->getRenderer().getDrawnTransformHandles(kSize, kSize, &handles, &pixels, &frame, &busy));
        EXPECT_FALSE(handles.empty());
        for (int handle : handles) {
            EXPECT_TRUE(SceneTransformWidget::isToolHandle((SceneTransform::ToolEnum)tool, handle)) << "handle " << handle;
        }
    }

    _viewport->setTransformTool(SceneTransform::eToolTranslate);
    _viewport->refreshTransformHandles();
    const QPointF press = handlePixel(makeHandle(eHandleKindTranslate, 0));
    bool busy = false;
    EXPECT_EQ(makeHandle(eHandleKindTranslate, 0), hitTestUntilNotBusy(press, &busy));
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(20., 3.), Qt::NoButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, press + QPointF(20., 3.), Qt::LeftButton, Qt::NoButton);
    waitForDeferredInput();
    const double moved = 20. * kPixel;
    EXPECT_NEAR(moved, _translate->getValue(0), 0.05 * moved) << deferredInputState();
    EXPECT_EQ(1, _history.count());

    // K keys the node whose op handles are shown, there being no selection handles to key.
    EXPECT_FALSE(_translate->isAnimated(0));
    EXPECT_TRUE(_viewport->keyTransforms());
    EXPECT_TRUE(_translate->isAnimated(0));
    EXPECT_EQ(2, _history.count());

    // Selected but matching no prim, it has no handles to show, and the picked prim alone gets
    // none.
    KnobString* pattern = dynamic_cast<KnobString*>(_transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());
    ASSERT_TRUE(pattern != nullptr);
    pattern->setValue(std::string("/Elsewhere"));
    showScene();
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(_viewport->getRenderer().hasSelectionHandles());
    pattern->setValue(std::string("/Thing"));
    showScene();

    // Persistent keeps the node's op handles, deselected or not.
    _viewport->refreshTransformHandles();
    _viewport->setTransformPersistent(true);
    selection.clear();
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(_viewport->getRenderer().hasTransformHandles());
    EXPECT_FALSE(_viewport->getRenderer().hasSelectionHandles());
    _viewport->setTransformPersistent(false);
    selection = { transform };

    // Not selected, the node's handles are the Node Handle tool's alone again, and the picked prim
    // alone gets no selection handles.
    selection.clear();
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(_viewport->getRenderer().hasSelectionHandles());
    _viewport->setSelectedNodesProvider(std::function<std::vector<NodePtr>()>());
}

TEST_F(SceneGizmoDragTest, NoHandlesWithoutAMatchOrANode)
{
    // A click away from the handles does not edit.
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, QPointF(5., 5.), Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, QPointF(5., 5.), Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(0, _history.count());

    // A pattern that matches nothing names no target.
    KnobString* pattern = dynamic_cast<KnobString*>(_transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());
    pattern->setValue(std::string("/Elsewhere"));
    showScene();
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(_viewport->getRenderer().hasTransformHandles());

    // Nor does a viewer with no node.
    pattern->setValue(std::string("/Thing"));
    showScene();
    _viewport->setTransformNodeProvider([]() {
        return NodePtr();
    });
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(_viewport->getRenderer().hasTransformHandles());
}

// Which node the viewer's transform handles edit for a prim of a cube read through a USDEditTransform.
class SceneTransformOwnerTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
        CreateNodeArgs cubeArgs(PLUGINID_NATRON_USDCUBE, _app->getProject());
        _cube = _app->createNode(cubeArgs);
        CreateNodeArgs transformArgs(PLUGINID_NATRON_USDEDITTRANSFORM, _app->getProject());
        _transform = _app->createNode(transformArgs);
        ASSERT_TRUE(_cube && _transform);
        KnobString* primPath = dynamic_cast<KnobString*>(_cube->getKnobByName(kSceneParamPrimPath).get());
        ASSERT_TRUE(primPath != NULL);
        primPath->setValue(std::string("/Box"));
        ASSERT_TRUE(_transform->connectInput(_cube, 0));
    }

    void TearDown() override
    {
        SceneQueryPool::instance().releaseIdle();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    void setPattern(const std::string& pattern)
    {
        KnobString* knob = dynamic_cast<KnobString*>(_transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(pattern);
    }

    void setMode(const char* id)
    {
        KnobChoice* mode = dynamic_cast<KnobChoice*>(_transform->getKnobByName(kUSDEditTransformParamMode).get());

        ASSERT_TRUE(mode != NULL);
        mode->setValueFromID(id, 0);
    }

    void evaluate()
    {
        ScenePayload payload;
        std::string error;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _transform->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
    }

    AppInstancePtr _app;
    NodePtr _cube, _transform;
};

TEST_F(SceneTransformOwnerTest, AReplaceTransformOwnsThePrimsItsTypePredicateSelects)
{
    setMode("replace");
    setPattern("//{isa:Mesh}");
    evaluate();
    EXPECT_EQ(_transform, findSceneTransformOwner(_transform, "/Box", SceneEvaluationContext()));

    // A predicate the mesh fails leaves the cube's own transform as the owner.
    setPattern("//{isa:Camera}");
    evaluate();
    EXPECT_EQ(_cube, findSceneTransformOwner(_transform, "/Box", SceneEvaluationContext()));

    // A pattern edited since the last evaluation is judged on the scene that evaluation read.
    setPattern("/Box{isa:Mesh}");
    EXPECT_EQ(_transform, findSceneTransformOwner(_transform, "/Box", SceneEvaluationContext()));

    // An Append-mode transform composes over the cube's, which stays the owner.
    setMode("append");
    evaluate();
    EXPECT_EQ(_cube, findSceneTransformOwner(_transform, "/Box", SceneEvaluationContext()));
}

TEST_F(SceneTransformOwnerTest, AReplaceTransformUpstreamOfAGraftOwnsTheGraftedPrim)
{
    CreateNodeArgs graftArgs(PLUGINID_NATRON_USDXFORMPRIM, _app->getProject());
    NodePtr graft = _app->createNode(graftArgs);
    ASSERT_TRUE(bool(graft));
    KnobString* graftPath = dynamic_cast<KnobString*>(graft->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(graftPath != NULL);
    graftPath->setValue(std::string("/Grp"));
    ASSERT_TRUE(graft->connectInput(_transform, 0));
    setMode("replace");
    setPattern("/Box");

    const SceneLoadSetPtr loadSet = std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>({ { "/", SceneLoadSet::eRuleNone }, { "/Grp/Box", SceneLoadSet::eRuleAll } }));
    const SceneEvaluationContext viewer(SceneEvaluationContext::makeId(), loadSet, std::make_shared<SceneLoadReach>());
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              graft->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), viewer), &payload, &error))
        << error;

    // A later evaluation of the transform alone, on a cube moved away, matches nothing, so only
    // the viewer's own result, under the id the graft mapped its context to, finds the prim.
    KnobString* cubePath = dynamic_cast<KnobString*>(_cube->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(cubePath != NULL);
    cubePath->setValue(std::string("/Other"));
    evaluate();

    EXPECT_EQ(_transform, findSceneTransformOwner(graft, "/Grp/Box", SceneEvaluationContext(viewer.id, viewer.loadSet)));
}

namespace {

const PXR_NS::GfVec3d kOwnerDragMove(1., -2., 0.5);

// A drag moving prim by kOwnerDragMove in the world.
SceneTransformDrag
makeOwnerDrag(const SceneTransformPrim& prim)
{
    SceneTransformDrag drag;

    SceneTransformWidget::storeMatrix(PXR_NS::GfMatrix4d(1.).SetTranslate(kOwnerDragMove), drag.delta);
    drag.prims.push_back(prim);
    drag.tool = SceneTransform::eToolTranslate;
    drag.frame = 1.;

    return drag;
}

// Commits drag through the owner target to the scene viewed is the end of, showing shown.
bool
commitOwnerDrag(const NodePtr& viewed,
                const ScenePayload& shown,
                const SceneTransformDrag& drag)
{
    SceneTransformOwnerTarget::Context context;

    context.viewedNode = [viewed]() {
        return viewed;
    };
    context.shownScene = [shown]() {
        return shown;
    };
    SceneTransformOwnerTarget target(context);

    return target.commit(drag);
}

PXR_NS::GfVec3d
getTranslate(const NodePtr& node)
{
    KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(kSceneParamTranslate).get());

    if (!knob) {
        ADD_FAILURE() << node->getScriptName_mt_safe() << " has no translate knob";

        return PXR_NS::GfVec3d(0.);
    }

    return PXR_NS::GfVec3d(knob->getValue(0), knob->getValue(1), knob->getValue(2));
}

/**
 * Evaluates node, the viewed node, describes its prim at primPath as the 3D view does at the start
 * of a drag, and commits a move of it: the owner's translate knob must take the move, and no
 * USDEditTransform be added.
 **/
void
checkOwnerTakesTheDrag(const AppInstancePtr& app,
                       const NodePtr& node,
                       const std::string& primPath)
{
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
        << error;
    SceneTransformPrim described;
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage)) << error;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(primPath));
        ASSERT_TRUE(prim.IsValid()) << primPath;
        PXR_NS::UsdGeomXformCache xforms(PXR_NS::UsdTimeCode(1.));
        SceneTransformWidget::describePrim(prim, &xforms, 1., &described);
    }
    ASSERT_FALSE(described.ops.empty()) << primPath;

    const PXR_NS::GfVec3d before = getTranslate(node);
    const std::size_t nodeCount = app->getProject()->getNodes().size();
    EXPECT_TRUE(commitOwnerDrag(node, payload, makeOwnerDrag(described)));
    const PXR_NS::GfVec3d after = getTranslate(node);
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(before[d] + kOwnerDragMove[d], after[d], 1e-9) << primPath << " dimension " << d;
    }
    EXPECT_EQ(nodeCount, app->getProject()->getNodes().size());
}

NodePtr
createSceneNode(const AppInstancePtr& app,
                const char* pluginId,
                const std::string& primPath)
{
    CreateNodeArgs args(pluginId, app->getProject());
    NodePtr node = app->createNode(args);
    if (!node) {
        ADD_FAILURE() << "cannot create " << pluginId;

        return node;
    }
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(kSceneParamPrimPath).get());
    if (!knob) {
        ADD_FAILURE() << pluginId << " has no prim path knob";

        return NodePtr();
    }
    knob->setValue(primPath);

    return node;
}

} // namespace

// A selected card owns the selection's handles under the four moving tools, and none under Select.
TEST_F(SceneGizmoDragTest, ASelectedCardOwnsTheHandlesUnderTheMovingTools)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    std::vector<NodePtr> selection;
    _viewport->setViewedNodeProvider([card]() {
        return card;
    });
    _viewport->setSelectedNodesProvider([&selection]() {
        return selection;
    });
    showScene(card);

    // A prim picked with no node selected and not targeted has no handles.
    _viewport->selectPaths(QStringList { QString::fromUtf8("/Card") });
    _viewport->setTransformTool(SceneTransform::eToolTranslate);
    _viewport->refreshTransformHandles();
    SceneTransformDrag drag;
    EXPECT_FALSE(selectionTargets(&drag));
    EXPECT_FALSE(_viewport->getRenderer().hasSelectionHandles());
    _viewport->selectPaths(QStringList());

    selection = { card };
    const int tools[] = { SceneTransform::eToolTranslate, SceneTransform::eToolRotate, SceneTransform::eToolScale, SceneTransform::eToolTransform };
    for (int tool : tools) {
        SCOPED_TRACE(testing::Message() << "tool " << tool);
        _viewport->setTransformTool(tool);
        _viewport->refreshTransformHandles();
        EXPECT_TRUE(_viewport->getRenderer().hasSelectionHandles());
        SceneTransformDrag targets;
        ASSERT_TRUE(selectionTargets(&targets));
        ASSERT_EQ(1u, targets.prims.size());
        EXPECT_EQ(std::string("/Card"), targets.prims.front().path);
        EXPECT_TRUE(targets.prims.front().node.lock() == card);
    }

    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->refreshTransformHandles();
    SceneTransformDrag none;
    EXPECT_FALSE(selectionTargets(&none));
    _viewport->setSelectedNodesProvider(std::function<std::vector<NodePtr>()>());
}

// The edit target, not the picked prims, owns the selection's handles, each prim moved by the node
// that places it.
class SceneEditTargetTest
    : public SceneGizmoDragTest {
protected:
    void SetUp() override
    {
        SceneGizmoDragTest::SetUp();
        if (HasFatalFailure()) {
            return;
        }
        _card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
        ASSERT_TRUE(bool(_card));
        NodePtr card = _card;
        _viewport->setViewedNodeProvider([card]() {
            return card;
        });
        _viewport->setSelectedNodesProvider([this]() {
            return _selection;
        });
        showScene(card);
        _viewport->setTransformTool(SceneTransform::eToolTranslate);
        _viewport->refreshTransformHandles();
        const auto primHit = [this](const QPoint&) {
            return _hit;
        };
        const auto componentsHit = [this](const QPoint&) {
            return _componentsHit;
        };
        _viewport->setPickOverrideForTests(primHit, componentsHit);
        // As the node graph does, the owners become the selected nodes, and a target without one
        // leaves the selection as it is.
        _viewport->setEditTargetHandler([this](const std::vector<NodePtr>& owners, const NodePtr& opened) {
            _told.push_back(owners);
            _opened.push_back(opened);
            if (!owners.empty()) {
                _selection = owners;
            }
        });
    }

    // A double click as Qt delivers it: press, release, double click, release.
    void doubleClick(const QPointF& pos)
    {
        sendMouse(_viewport.get(), QEvent::MouseButtonPress, pos, Qt::LeftButton, Qt::LeftButton);
        sendMouse(_viewport.get(), QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
        sendMouse(_viewport.get(), QEvent::MouseButtonDblClick, pos, Qt::LeftButton, Qt::LeftButton);
        sendMouse(_viewport.get(), QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
        waitForDeferredInput();
        _viewport->refreshTransformHandles();
    }

    void click(const QPointF& pos)
    {
        sendMouse(_viewport.get(), QEvent::MouseButtonPress, pos, Qt::LeftButton, Qt::LeftButton);
        sendMouse(_viewport.get(), QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
        waitForDeferredInput();
        _viewport->refreshTransformHandles();
    }

    static QStringList paths(std::initializer_list<const char*> names)
    {
        QStringList list;
        for (const char* name : names) {
            list.push_back(QString::fromUtf8(name));
        }

        return list;
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->setSelectedNodesProvider(std::function<std::vector<NodePtr>()>());
            _viewport->setEditTargetHandler(std::function<void(const std::vector<NodePtr>&, const NodePtr&)>());
            _viewport->setPickOverrideForTests(std::function<QString(const QPoint&)>(), std::function<GeoComponentSelection(const QPoint&)>());
        }
        _selection.clear();
        _card.reset();
        SceneGizmoDragTest::TearDown();
    }

    QStringList publishedTarget() const
    {
        return _viewport->property("natronSceneEditTarget").toStringList();
    }

    NodePtr _card;
    std::vector<NodePtr> _selection;
    // What a click picks, and what the edit target handler was told.
    QString _hit;
    GeoComponentSelection _componentsHit;
    std::vector<std::vector<NodePtr>> _told;
    std::vector<NodePtr> _opened;
};

TEST_F(SceneEditTargetTest, APickedPrimAloneHasNoHandlesButATargetedOneDoes)
{
    _viewport->selectPaths(QStringList { QString::fromUtf8("/Card") });
    _viewport->refreshTransformHandles();
    SceneTransformDrag drag;
    EXPECT_FALSE(selectionTargets(&drag));

    _viewport->setEditTarget(QStringList { QString::fromUtf8("/Card") });
    _viewport->refreshTransformHandles();
    ASSERT_TRUE(selectionTargets(&drag));
    ASSERT_EQ(1u, drag.prims.size());
    EXPECT_EQ(std::string("/Card"), drag.prims.front().path);
    EXPECT_TRUE(drag.prims.front().node.lock() == _card);
    EXPECT_EQ(QStringList { QString::fromUtf8("/Card") }, publishedTarget());

    _viewport->clearEditTarget();
    _viewport->refreshTransformHandles();
    EXPECT_FALSE(selectionTargets(&drag));
    EXPECT_TRUE(publishedTarget().isEmpty());
}

TEST_F(SceneEditTargetTest, SelectingOtherNodesDropsTheEditTarget)
{
    _viewport->setEditTarget(QStringList { QString::fromUtf8("/Card") });
    _viewport->refreshTransformHandles();
    SceneTransformDrag drag;
    ASSERT_TRUE(selectionTargets(&drag));

    // The same set of nodes, here none, keeps it.
    _viewport->refreshTransformHandles();
    EXPECT_EQ(QStringList { QString::fromUtf8("/Card") }, _viewport->getEditTarget());

    // A node not in the viewed scene has no handles of its own, so none are left.
    _selection = { _prim };
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());
    EXPECT_TRUE(publishedTarget().isEmpty());
    EXPECT_FALSE(selectionTargets(&drag));

    // Kept while the selection stays the set it was when targeted.
    _viewport->setEditTarget(QStringList { QString::fromUtf8("/Card") });
    _viewport->refreshTransformHandles();
    EXPECT_EQ(QStringList { QString::fromUtf8("/Card") }, _viewport->getEditTarget());
    _selection.clear();
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());
}

TEST_F(SceneEditTargetTest, PersistentHandlesKeepTheEditTarget)
{
    _viewport->setEditTarget(QStringList { QString::fromUtf8("/Card") });
    _viewport->refreshTransformHandles();
    _viewport->setTransformPersistent(true);
    _selection = { _prim };
    _viewport->refreshTransformHandles();
    EXPECT_EQ(QStringList { QString::fromUtf8("/Card") }, _viewport->getEditTarget());
    SceneTransformDrag drag;
    ASSERT_TRUE(selectionTargets(&drag));
    ASSERT_EQ(1u, drag.prims.size());
    EXPECT_EQ(std::string("/Card"), drag.prims.front().path);
    EXPECT_TRUE(drag.prims.front().node.lock() == _card);

    _viewport->setTransformPersistent(false);
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());
    EXPECT_FALSE(selectionTargets(&drag));
}

// A double click targets the prim it hits and tells the handler its owner, under the Select tool
// too, which it leaves on; a single click only selects.
TEST_F(SceneEditTargetTest, ADoubleClickTargetsOnePrim)
{
    const QPointF corner(5., 5.);
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _hit = QString::fromUtf8("/Card");
    click(corner);
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());
    EXPECT_TRUE(_told.empty());

    doubleClick(corner);
    EXPECT_EQ((int)SceneTransform::eToolSelect, _viewport->getRenderer().getTransformTool());
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
    EXPECT_EQ(paths({ "/Card" }), _viewport->getEditTarget());
    ASSERT_EQ(1u, _told.size());
    ASSERT_EQ(1u, _told.front().size());
    EXPECT_TRUE(_told.front().front() == _card);
    EXPECT_TRUE(_opened.front() == _card);
    SceneTransformDrag drag;
    EXPECT_FALSE(selectionTargets(&drag));

    _viewport->setTransformTool(SceneTransform::eToolTranslate);
    _viewport->refreshTransformHandles();
    ASSERT_TRUE(selectionTargets(&drag));
    ASSERT_EQ(1u, drag.prims.size());
    EXPECT_EQ(std::string("/Card"), drag.prims.front().path);
    EXPECT_TRUE(drag.prims.front().node.lock() == _card);
}

TEST_F(SceneEditTargetTest, ADoubleClickOnOneOfThreeSelectedPrimsTargetsAllThree)
{
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->selectPaths(paths({ "/X", "/Card", "/Y" }));
    _hit = QString::fromUtf8("/Card");
    doubleClick(QPointF(5., 5.));
    EXPECT_EQ(paths({ "/X", "/Y", "/Card" }), _viewport->getSelection());
    EXPECT_EQ(paths({ "/X", "/Y", "/Card" }), _viewport->getEditTarget());
    ASSERT_EQ(1u, _told.size());
    // The prims no node places have no owner to select.
    ASSERT_EQ(1u, _told.front().size());
    EXPECT_TRUE(_told.front().front() == _card);
    EXPECT_TRUE(_opened.front() == _card);
}

TEST_F(SceneEditTargetTest, ADoubleClickOutsideTheSelectionTargetsThePrimAlone)
{
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->selectPaths(paths({ "/X", "/Y" }));
    _hit = QString::fromUtf8("/Card");
    doubleClick(QPointF(5., 5.));
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
    EXPECT_EQ(paths({ "/Card" }), _viewport->getEditTarget());
}

TEST_F(SceneEditTargetTest, ADoubleClickOnEmptySpaceClearsTheTarget)
{
    _viewport->setTransformTool(SceneTransform::eToolSelect);
    _viewport->setEditTarget(paths({ "/Card" }));
    _viewport->selectPaths(paths({ "/Card" }));
    _hit.clear();
    doubleClick(QPointF(5., 5.));
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());
    EXPECT_TRUE(publishedTarget().isEmpty());
    EXPECT_TRUE(_viewport->getSelection().isEmpty());
    EXPECT_TRUE(_told.empty());
    EXPECT_EQ((int)SceneTransform::eToolSelect, _viewport->getRenderer().getTransformTool());
}

// Hover picks run off the main thread: a test runner takes each job a hover would post to the
// render thread, and runs it when the test says.
class SceneHoverAsyncTest
    : public SceneEditTargetTest {
protected:
    void SetUp() override
    {
        SceneEditTargetTest::SetUp();
        if (HasFatalFailure()) {
            return;
        }
        _viewport->setTransformTool(SceneTransform::eToolSelect);
        _viewport->refreshTransformHandles();
        const auto primHit = [this](const QPoint&) {
            ++_picks;

            return _hit;
        };
        const auto componentsHit = [this](const QPoint&) {
            ++_componentPicks;

            return _componentsHit;
        };
        _viewport->setPickOverrideForTests(primHit, componentsHit);
        _viewport->setHoverPickRunnerForTests([this](std::function<void()> job) {
            _jobs.push_back(std::move(job));
        });
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->setHoverPickRunnerForTests(std::function<void(std::function<void()>)>());
            _viewport->setFrameStartProbeForTests(std::function<void()>());
            _viewport->setGeometryContext(false);
        }
        _jobs.clear();
        SceneEditTargetTest::TearDown();
    }

    void hover(const QPointF& pos)
    {
        sendMouse(_viewport.get(), QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton);
    }

    // Turns the event loop until done() or a timeout, and returns done().
    bool processUntil(const std::function<bool()>& done)
    {
        QElapsedTimer timer;
        timer.start();
        while (!done() && (timer.elapsed() < 10000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }

        return done();
    }

    // Turns the event loop for ms, long past the hover interval.
    void settle(int ms)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
    }

    bool waitForJobs(std::size_t count)
    {
        return processUntil([this, count]() {
            return _jobs.size() >= count;
        });
    }

    // Runs the oldest job held, as the render thread would.
    void runJob()
    {
        ASSERT_FALSE(_jobs.empty());
        std::function<void()> job = std::move(_jobs.front());
        _jobs.erase(_jobs.begin());
        job();
    }

    QString hoverText() const
    {
        return _viewport->property("natronSceneHover").toString();
    }

    qulonglong hoverPickWaits() const
    {
        return _viewport->property("natronSceneHoverPickWaits").toULongLong();
    }

    qulonglong hoverPicksPosted() const
    {
        return _viewport->property("natronSceneHoverPicksPosted").toULongLong();
    }

    qulonglong hoverPicksApplied() const
    {
        return _viewport->property("natronSceneHoverPicksApplied").toULongLong();
    }

    int _picks = 0;
    int _componentPicks = 0;
    std::vector<std::function<void()>> _jobs;
};

TEST_F(SceneHoverAsyncTest, PickHoverReturnsBeforeThePickRuns)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    EXPECT_EQ(1u, _jobs.size()) << "one pick is in flight at a time";
    EXPECT_EQ(0, _picks) << "the job has not run";
    EXPECT_TRUE(hoverText().isEmpty());

    hover(QPointF(6., 5.));
    settle(200);
    EXPECT_EQ(1u, _jobs.size()) << "a move while a pick is in flight posts none";
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, TheResultShowsOnceTheJobRuns)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    runJob();
    EXPECT_EQ(1, _picks);
    EXPECT_TRUE(processUntil([this]() {
        return hoverText() == QString::fromUtf8("/Card");
    })) << hoverText().toStdString();
    EXPECT_TRUE(_jobs.empty()) << "the position picked is not picked again";
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, AResultForAPositionLeftIsDropped)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    hover(QPointF(20., 5.));
    runJob();
    ASSERT_TRUE(waitForJobs(1)) << "the new position is picked once the stale pick is back";
    EXPECT_TRUE(hoverText().isEmpty()) << "the stale result is not shown";

    _hit = QString::fromUtf8("/Other");
    runJob();
    EXPECT_TRUE(processUntil([this]() {
        return hoverText() == QString::fromUtf8("/Other");
    })) << hoverText().toStdString();
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, AResultForAViewChangedInFlightIsPickedAgain)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    const qulonglong posted = hoverPicksPosted();
    SceneViewportRenderer::FreeCamera camera = _viewport->getRenderer().getFreeCamera();
    camera.distance *= 2.;
    _viewport->getRenderer().setFreeCamera(camera);
    runJob();
    ASSERT_TRUE(waitForJobs(1)) << "the pointer's position is picked again in the new view";
    EXPECT_TRUE(hoverText().isEmpty()) << "the old view's result is not shown";
    EXPECT_EQ(posted + 1, hoverPicksPosted());

    const qulonglong applied = hoverPicksApplied();
    _hit = QString::fromUtf8("/Other");
    runJob();
    EXPECT_TRUE(processUntil([this]() {
        return hoverText() == QString::fromUtf8("/Other");
    })) << hoverText().toStdString();
    EXPECT_EQ(applied + 1, hoverPicksApplied());
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, ComponentHoverReturnsBeforeThePickRuns)
{
    _viewport->setGeometryContext(true);
    _viewport->setGeoPickMode(eGeoComponentPrimitives);
    _componentsHit.type = eGeoComponentPrimitives;
    _componentsHit.elements.push_back(1);
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    EXPECT_EQ(1u, _jobs.size()) << "one pick is in flight at a time";
    EXPECT_EQ(0, _componentPicks) << "the job has not run";
    EXPECT_EQ(0, _picks) << "a component hover picks no prim";
    EXPECT_TRUE(hoverText().isEmpty());

    hover(QPointF(6., 5.));
    settle(200);
    EXPECT_EQ(1u, _jobs.size()) << "a move while a pick is in flight posts none";

    runJob();
    EXPECT_EQ(1, _componentPicks);
    ASSERT_TRUE(waitForJobs(1)) << "the position the pointer moved to is picked once the stale pick is back";
    runJob();
    EXPECT_EQ(2, _componentPicks);
    settle(200);
    EXPECT_TRUE(_jobs.empty()) << "the position picked is not picked again";
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, AClickDuringAHoverPickWaitsForItThenSelects)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, QPointF(5., 5.), Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, QPointF(5., 5.), Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(_viewport->hasDeferredInput()) << "the click waits for the hover pick";
    EXPECT_TRUE(_viewport->getSelection().isEmpty());
    EXPECT_EQ(0, _picks) << "the click did not pick ahead of the hover pick";

    runJob();
    waitForDeferredInput();
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
    EXPECT_TRUE(hoverText().isEmpty()) << "the press dropped the hover result";
    EXPECT_EQ(0u, hoverPickWaits());
}

TEST_F(SceneHoverAsyncTest, AClickDeferredBehindAHoverPickRunsBeforeAFrameCanStart)
{
    _hit = QString::fromUtf8("/Card");
    hover(QPointF(5., 5.));
    ASSERT_TRUE(waitForJobs(1));
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, QPointF(5., 5.), Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, QPointF(5., 5.), Qt::LeftButton, Qt::NoButton);
    ASSERT_TRUE(_viewport->hasDeferredInput());

    std::vector<bool> clickWaiting;
    _viewport->setFrameStartProbeForTests([this, &clickWaiting]() {
        clickWaiting.push_back(_viewport->hasDeferredInput());
    });
    runJob();
    waitForDeferredInput();
    _viewport->setFrameStartProbeForTests(std::function<void()>());
    EXPECT_FALSE(clickWaiting.empty()) << "the hover pick's return lets a frame start";
    EXPECT_TRUE(std::find(clickWaiting.begin(), clickWaiting.end(), true) == clickWaiting.end())
        << "a frame could start while the click still waited, and would have held it until the frame ended";
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
}

TEST_F(SceneHoverAsyncTest, ADoubleClickDuringAHoverPickTargetsThePrim)
{
    const QPointF corner(5., 5.);
    _hit = QString::fromUtf8("/Card");
    hover(corner);
    ASSERT_TRUE(waitForJobs(1));
    sendMouse(_viewport.get(), QEvent::MouseButtonPress, corner, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, corner, Qt::LeftButton, Qt::NoButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonDblClick, corner, Qt::LeftButton, Qt::LeftButton);
    sendMouse(_viewport.get(), QEvent::MouseButtonRelease, corner, Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(_viewport->hasDeferredInput());
    EXPECT_TRUE(_viewport->getEditTarget().isEmpty());

    runJob();
    waitForDeferredInput();
    EXPECT_EQ(paths({ "/Card" }), _viewport->getSelection());
    EXPECT_EQ(paths({ "/Card" }), _viewport->getEditTarget());
    ASSERT_EQ(1u, _told.size());
    ASSERT_EQ(1u, _told.front().size());
    EXPECT_TRUE(_told.front().front() == _card);
    EXPECT_TRUE(hoverText().isEmpty());
}

// In the geometry context a double click targets the picked components for the GeoTransform that
// groups exactly them, or for one the release of a drag inserts.
class SceneEditGeoTargetTest
    : public SceneEditTargetTest {
protected:
    void SetUp() override
    {
        SceneEditTargetTest::SetUp();
        if (HasFatalFailure()) {
            return;
        }
        _source = createUnconnected(PLUGINID_NATRON_GEOPRIMITIVE);
        _grouped = createUnconnected(PLUGINID_NATRON_GEOTRANSFORM);
        ASSERT_TRUE(_source && _grouped);
        ASSERT_TRUE(_grouped->connectInput(_source, 0));
        KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(_grouped->getKnobByName(kGeoTransformParamGroup));
        KnobChoicePtr groupType = std::dynamic_pointer_cast<KnobChoice>(_grouped->getKnobByName(kGeoTransformParamGroupType));
        ASSERT_TRUE(group && groupType);
        group->setValue(std::string("1"));
        groupType->setValueFromID("primitives", 0);
        view(_grouped);
        _viewport->setGeometryContext(true);
        showGeometry();
        _viewport->setGeoPickMode(eGeoComponentPrimitives);
        _viewport->setTransformTool(SceneTransform::eToolTranslate);
        _viewport->refreshTransformHandles();
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->setGeometryContext(false);
        }
        _source.reset();
        _grouped.reset();
        _layer.reset();
        _detail.reset();
        SceneEditTargetTest::TearDown();
    }

    NodePtr createUnconnected(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, _app->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

        return _app->createNode(args);
    }

    void view(const NodePtr& node)
    {
        _viewport->setViewedNodeProvider([node]() {
            return node;
        });
    }

    // A cube of six primitives served as the geometry the view shows.
    void showGeometry()
    {
        GeoShapeParams params;
        params.shape = eGeoShapeCube;
        params.cubeSubdivisions = { 1, 1, 1 };
        GeoDetailBuilder builder;
        buildGeoShape(params, builder);
        _detail = std::make_shared<const GeoDetail>(builder.finish());
        _layer = std::make_shared<GeoViewerLayer>("SceneEditGeoTargetTest");
        _layer->serve(_detail);
        _viewport->setScene(ScenePayload().withGeometry(_layer), 1., 24.);
        QElapsedTimer timer;
        timer.start();
        while (!(_viewport->isSceneSynced() && _viewport->shownDetail()) && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        ASSERT_TRUE(_viewport->isSceneSynced());
        ASSERT_TRUE(bool(_viewport->shownDetail()));
    }

    // Drags the X translate handle and returns the GeoTransform the drag inserted, if any.
    NodePtr dragInsertsGeoTransform()
    {
        const NodesList before = _app->getProject()->getNodes();
        const QPointF press = handlePixel(makeHandle(eHandleKindTranslate, 0));
        bool busy = false;
        EXPECT_EQ(makeHandle(eHandleKindTranslate, 0), hitTestUntilNotBusy(press, &busy));
        sendMouse(_viewport.get(), QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
        sendMouse(_viewport.get(), QEvent::MouseMove, press + QPointF(20., 3.), Qt::NoButton, Qt::LeftButton);
        sendMouse(_viewport.get(), QEvent::MouseButtonRelease, press + QPointF(20., 3.), Qt::LeftButton, Qt::NoButton);
        waitForDeferredInput();

        NodePtr created;
        for (const NodePtr& node : _app->getProject()->getNodes()) {
            if ((node->getPluginID() == PLUGINID_NATRON_GEOTRANSFORM) && (std::find(before.begin(), before.end(), node) == before.end())) {
                created = node;
            }
        }

        return created;
    }

    static GeoComponentSelection primitive(GeoIndex index)
    {
        GeoComponentSelection selection;
        selection.type = eGeoComponentPrimitives;
        selection.elements.push_back(index);

        return selection;
    }

    NodePtr _source, _grouped;
    GeoDetailConstPtr _detail;
    std::shared_ptr<GeoViewerLayer> _layer;
};

TEST_F(SceneEditGeoTargetTest, ASinglePickShowsNoHandles)
{
    _componentsHit = primitive(1);
    click(QPointF(5., 5.));
    EXPECT_TRUE(_viewport->getComponentSelection() == primitive(1));
    EXPECT_FALSE(_viewport->getRenderer().hasGeoHandles());
    EXPECT_TRUE(_told.empty());
}

TEST_F(SceneEditGeoTargetTest, ADoubleClickTargetsTheGeoTransformGroupingThePick)
{
    _componentsHit = primitive(1);
    doubleClick(QPointF(5., 5.));
    EXPECT_TRUE(_viewport->getComponentSelection() == primitive(1));
    ASSERT_EQ(1u, _told.size());
    ASSERT_EQ(1u, _told.front().size());
    EXPECT_TRUE(_told.front().front() == _grouped);
    EXPECT_TRUE(_opened.front() == _grouped);
    EXPECT_TRUE(_viewport->getRenderer().hasGeoHandles());
}

TEST_F(SceneEditGeoTargetTest, WithoutAGroupingGeoTransformADragInsertsOneInOneStep)
{
    _componentsHit = primitive(2);
    doubleClick(QPointF(5., 5.));
    ASSERT_EQ(1u, _told.size());
    EXPECT_TRUE(_told.front().empty());
    ASSERT_TRUE(_viewport->getRenderer().hasGeoHandles());

    const NodePtr created = dragInsertsGeoTransform();
    ASSERT_TRUE(bool(created)) << deferredInputState();
    EXPECT_TRUE(created->getInput(0) == _grouped);
    EXPECT_TRUE(geoTransformGroupMatches(created, _detail.get(), primitive(2)));
    EXPECT_FALSE(geoTransformGroupMatches(created, _detail.get(), primitive(1)));
    EXPECT_EQ(1, _history.count());
}

// The GeoTransform an earlier double click selected stays selected in the graph, but the new
// target, which it does not group, gets a GeoTransform of its own.
TEST_F(SceneEditGeoTargetTest, ATargetBeatsAGeoTransformSelectedInTheGraph)
{
    _componentsHit = primitive(1);
    doubleClick(QPointF(5., 5.));
    ASSERT_EQ(1u, _selection.size());
    ASSERT_TRUE(_selection.front() == _grouped);

    _componentsHit = primitive(2);
    doubleClick(QPointF(5., 5.));
    ASSERT_EQ(2u, _told.size());
    EXPECT_TRUE(_told.back().empty());
    ASSERT_EQ(1u, _selection.size());
    EXPECT_TRUE(_selection.front() == _grouped);
    ASSERT_TRUE(_viewport->getRenderer().hasGeoHandles());

    const NodePtr created = dragInsertsGeoTransform();
    ASSERT_TRUE(bool(created)) << deferredInputState();
    EXPECT_TRUE(created->getInput(0) == _grouped);
    EXPECT_TRUE(geoTransformGroupMatches(created, _detail.get(), primitive(2)));
    EXPECT_TRUE(geoTransformGroupMatches(_grouped, _detail.get(), primitive(1)));
    EXPECT_EQ(1, _history.count());
}

// With no target, a GeoTransform selected in the graph shows its handles.
TEST_F(SceneEditGeoTargetTest, WithoutATargetTheSelectedGeoTransformShowsHandles)
{
    _selection = { _grouped };
    _viewport->refreshTransformHandles();
    EXPECT_TRUE(_viewport->getRenderer().hasGeoHandles());
}

// A viewed GeoEdit's picked components have handles of their own, which a single click shows.
TEST_F(SceneEditGeoTargetTest, AViewedGeoEditsPickedComponentsDragAfterASingleClick)
{
    NodePtr edit = createUnconnected(PLUGINID_NATRON_GEOEDIT);
    ASSERT_TRUE(bool(edit));
    ASSERT_TRUE(edit->connectInput(_source, 0));
    view(edit);
    _viewport->refreshTransformHandles();
    _componentsHit = primitive(1);
    click(QPointF(5., 5.));
    EXPECT_TRUE(_viewport->getComponentSelection() == primitive(1));
    EXPECT_TRUE(_viewport->getRenderer().hasComponentHandles());
    EXPECT_TRUE(_told.empty());
}

// A file camera whose transform the file drives shows no handles, even on its picked prim, and
// says to turn on Edit Transform; once it is on, the camera owns the handles.
TEST_F(SceneGizmoDragTest, AFileCameraShowsNoHandlesUntilEditTransformIsOn)
{
    NodePtr camera = createSceneNode(_app, PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(bool(camera));
    KnobFile* file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
    KnobBool* readFromFile = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamReadFromFile).get());
    KnobBool* editTransform = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamEditTransform).get());
    ASSERT_TRUE(file != NULL);
    ASSERT_TRUE(readFromFile != NULL);
    ASSERT_TRUE(editTransform != NULL);
    file->setValue(std::string(NATRON_TESTS_FIXTURES_DIR "/scene-camera-tracked.usda"));
    readFromFile->setValue(true);
    editTransform->setValue(false);
    std::vector<NodePtr> selection = { camera };
    _viewport->setViewedNodeProvider([camera]() {
        return camera;
    });
    _viewport->setSelectedNodesProvider([&selection]() {
        return selection;
    });
    showScene(camera);
    _viewport->selectPaths(QStringList { QString::fromUtf8("/Cam") });
    _viewport->setTransformTool(SceneTransform::eToolTranslate);
    _viewport->refreshTransformHandles();
    QCoreApplication::processEvents();

    SceneTransformDrag drag;
    EXPECT_FALSE(selectionTargets(&drag));
    const QString message = _viewport->property("natronSceneTransformMessage").toString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Edit Transform"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromStdString(camera->getLabel()))) << message.toStdString();

    editTransform->setValue(true);
    showScene(camera);
    _viewport->refreshTransformHandles();
    ASSERT_TRUE(selectionTargets(&drag));
    ASSERT_EQ(1u, drag.prims.size());
    EXPECT_TRUE(drag.prims.front().node.lock() == camera);
    _viewport->setSelectedNodesProvider(std::function<std::vector<NodePtr>()>());
}

TEST_F(SceneTransformOwnerTest, ADragOnACubeWritesItsKnobs)
{
    checkOwnerTakesTheDrag(_app, _cube, "/Box");
}

TEST_F(SceneTransformOwnerTest, ADragOnACardWritesItsKnobs)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    checkOwnerTakesTheDrag(_app, card, "/Card");
}

TEST_F(SceneTransformOwnerTest, ADragOnACameraWritesItsKnobs)
{
    NodePtr camera = createSceneNode(_app, PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(bool(camera));
    checkOwnerTakesTheDrag(_app, camera, "/Cam");
}

TEST_F(SceneTransformOwnerTest, ADragOnALightWritesItsKnobs)
{
    NodePtr light = createSceneNode(_app, PLUGINID_NATRON_USDLIGHT, "/Light");
    ASSERT_TRUE(bool(light));
    checkOwnerTakesTheDrag(_app, light, "/Light");
}

// A volume needs a grid file to author its prim, so the prim is described by hand as USDVolume
// authors it: one matrix op, placed by the world.
TEST_F(SceneTransformOwnerTest, ADragOnASingleMatrixVolumeWritesItsKnobs)
{
    NodePtr volume = createSceneNode(_app, PLUGINID_NATRON_USDVOLUME, "/Vol");
    ASSERT_TRUE(bool(volume));
    SceneTransformPrim prim;
    prim.path = "/Vol";
    SceneTransformWidget::storeMatrix(PXR_NS::GfMatrix4d(1.), prim.world);
    SceneTransformWidget::storeMatrix(PXR_NS::GfMatrix4d(1.), prim.parentToWorld);
    SceneTransformOp op;
    op.name = PXR_NS::UsdGeomXformOp::GetOpName(PXR_NS::UsdGeomXformOp::TypeTransform).GetString();
    SceneTransformWidget::storeMatrix(PXR_NS::GfMatrix4d(1.), op.space);
    prim.ops.push_back(op);

    const PXR_NS::GfVec3d before = getTranslate(volume);
    const std::size_t nodeCount = _app->getProject()->getNodes().size();
    EXPECT_TRUE(commitOwnerDrag(volume, ScenePayload(), makeOwnerDrag(prim)));
    const PXR_NS::GfVec3d after = getTranslate(volume);
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(before[d] + kOwnerDragMove[d], after[d], 1e-9) << "dimension " << d;
    }
    EXPECT_EQ(nodeCount, _app->getProject()->getNodes().size());
}

namespace {

NodePtr
createPlainNode(const AppInstancePtr& app,
                const char* pluginId)
{
    CreateNodeArgs args(pluginId, app->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr node = app->createNode(args);
    if (!node) {
        ADD_FAILURE() << "cannot create " << pluginId;
    }

    return node;
}

void
expectTarget(const SceneNodeTarget& target,
             SceneNodeTargetStatusEnum status,
             const std::string& primPath)
{
    EXPECT_EQ((int)status, (int)target.status);
    EXPECT_EQ(primPath, target.primPath);
}

} // namespace

TEST_F(SceneTransformOwnerTest, ACardViewedDirectlyIsDraggableAtItsPrimPath)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    expectTarget(resolveSceneNodeTarget(card, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Card");
}

TEST_F(SceneTransformOwnerTest, ACardUnderAnXformIsDraggableAtItsGraftedPath)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    NodePtr xform = createSceneNode(_app, PLUGINID_NATRON_USDXFORMPRIM, "/Grp");
    ASSERT_TRUE(card && xform);
    ASSERT_TRUE(xform->connectInput(card, 0));
    expectTarget(resolveSceneNodeTarget(xform, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Grp/Card");
    // The Xform is a transform node of its own, at the path it defines.
    expectTarget(resolveSceneNodeTarget(xform, xform, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Grp");

    // A disabled Xform grafts nothing, so the card keeps its own path.
    xform->setNodeDisabled(true);
    expectTarget(resolveSceneNodeTarget(xform, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Card");
    expectTarget(resolveSceneNodeTarget(xform, xform, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
}

TEST_F(SceneTransformOwnerTest, ACardThroughAMergeIsDraggable)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    NodePtr merge = createPlainNode(_app, PLUGINID_NATRON_USDMERGE);
    ASSERT_TRUE(card && merge);
    ASSERT_TRUE(merge->connectInput(_cube, 0));
    ASSERT_TRUE(merge->connectInput(card, 1));
    expectTarget(resolveSceneNodeTarget(merge, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Card");
    expectTarget(resolveSceneNodeTarget(merge, _cube, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Box");
    // A merge has no transform of its own.
    expectTarget(resolveSceneNodeTarget(merge, merge, SceneEvaluationContext()), eSceneNodeTargetNoTransform, "");
}

TEST_F(SceneTransformOwnerTest, ACardHiddenOnOneBranchIsDraggableByTheOther)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    // An Xform with no Prim Path maps no input prim to its output.
    NodePtr hiding = createSceneNode(_app, PLUGINID_NATRON_USDXFORMPRIM, "");
    NodePtr merge = createPlainNode(_app, PLUGINID_NATRON_USDMERGE);
    ASSERT_TRUE(card && hiding && merge);
    ASSERT_TRUE(hiding->connectInput(card, 0));
    ASSERT_TRUE(merge->connectInput(hiding, 0));
    ASSERT_TRUE(merge->connectInput(card, 1));
    expectTarget(resolveSceneNodeTarget(hiding, card, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
    expectTarget(resolveSceneNodeTarget(merge, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Card");
}

TEST_F(SceneTransformOwnerTest, ACardWithOnlyTranslateDisabledIsLocked)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    KnobIPtr translate = card->getKnobByName(kSceneParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setAllDimensionsEnabled(false);
    expectTarget(resolveSceneNodeTarget(card, card, SceneEvaluationContext()), eSceneNodeTargetLocked, "/Card");
}

TEST_F(SceneTransformOwnerTest, ACardInsideAGroupIsFoundFromOutsideIt)
{
    CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, _app->getProject());
    groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr group = _app->createNode(groupArgs);
    ASSERT_TRUE(bool(group));
    NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(bool(collection));
    CreateNodeArgs cardArgs(PLUGINID_NATRON_USDCARD, collection);
    cardArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr card = _app->createNode(cardArgs);
    CreateNodeArgs outputArgs(PLUGINID_NATRON_OUTPUT, collection);
    outputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr output = _app->createNode(outputArgs);
    ASSERT_TRUE(card && output);
    KnobString* primPath = dynamic_cast<KnobString*>(card->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);
    primPath->setValue(std::string("/Card"));
    ASSERT_TRUE(output->connectInput(card, 0));
    NodePtr xform = createSceneNode(_app, PLUGINID_NATRON_USDXFORMPRIM, "/Grp");
    ASSERT_TRUE(bool(xform));
    ASSERT_TRUE(xform->connectInput(group, 0));

    expectTarget(resolveSceneNodeTarget(xform, card, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Grp/Card");
}

TEST_F(SceneTransformOwnerTest, ADisabledOrUnconnectedCardIsNotInTheScene)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    NodePtr xform = createSceneNode(_app, PLUGINID_NATRON_USDXFORMPRIM, "/Grp");
    ASSERT_TRUE(card && xform);

    expectTarget(resolveSceneNodeTarget(xform, card, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
    expectTarget(resolveSceneNodeTarget(_transform, card, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");

    ASSERT_TRUE(xform->connectInput(card, 0));
    card->setNodeDisabled(true);
    expectTarget(resolveSceneNodeTarget(xform, card, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
    expectTarget(resolveSceneNodeTarget(card, card, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
}

TEST_F(SceneTransformOwnerTest, AReplaceTransformDownstreamReplacesTheNodesTransform)
{
    setMode("replace");
    setPattern("/Box");
    evaluate();
    const SceneNodeTarget target = resolveSceneNodeTarget(_transform, _cube, SceneEvaluationContext());
    expectTarget(target, eSceneNodeTargetReplaced, "/Box");
    EXPECT_EQ(_transform, target.replacedBy);

    // The USDEditTransform itself is only asked to be upstream and enabled.
    expectTarget(resolveSceneNodeTarget(_transform, _transform, SceneEvaluationContext()), eSceneNodeTargetDraggable, "");
    _transform->setNodeDisabled(true);
    expectTarget(resolveSceneNodeTarget(_transform, _transform, SceneEvaluationContext()), eSceneNodeTargetNotInScene, "");
}

TEST_F(SceneTransformOwnerTest, AnAppendTransformDownstreamLeavesTheNodeDraggable)
{
    setMode("append");
    setPattern("/Box");
    evaluate();
    const SceneNodeTarget target = resolveSceneNodeTarget(_transform, _cube, SceneEvaluationContext());
    expectTarget(target, eSceneNodeTargetDraggable, "/Box");
    EXPECT_FALSE(bool(target.replacedBy));
}

TEST_F(SceneTransformOwnerTest, AFileCameraIsLockedUntilEditTransformIsOn)
{
    NodePtr camera = createSceneNode(_app, PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(bool(camera));
    KnobFile* file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
    KnobBool* readFromFile = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamReadFromFile).get());
    KnobBool* editTransform = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamEditTransform).get());
    ASSERT_TRUE(file != NULL);
    ASSERT_TRUE(readFromFile != NULL);
    ASSERT_TRUE(editTransform != NULL);
    expectTarget(resolveSceneNodeTarget(camera, camera, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Cam");

    file->setValue(std::string(NATRON_TESTS_FIXTURES_DIR "/scene-camera-tracked.usda"));
    readFromFile->setValue(true);
    editTransform->setValue(false);
    expectTarget(resolveSceneNodeTarget(camera, camera, SceneEvaluationContext()), eSceneNodeTargetLocked, "/Cam");

    editTransform->setValue(true);
    expectTarget(resolveSceneNodeTarget(camera, camera, SceneEvaluationContext()), eSceneNodeTargetDraggable, "/Cam");
}

namespace {

/**
 * Describes the prim at primPath of viewed's scene, evaluated into *payload, as the 3D view does
 * at the start of a drag, naming node as the node the drag writes.
 **/
bool
describeNamedPrim(const NodePtr& viewed,
                  const std::string& primPath,
                  const NodePtr& node,
                  ScenePayload* payload,
                  SceneTransformPrim* described)
{
    std::string error;
    if (viewed->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) != EffectInstance::eRenderRoIRetCodeOk) {
        ADD_FAILURE() << error;

        return false;
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(*payload, SceneLoadSet::everything(), &error);
    PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        ADD_FAILURE() << error;

        return false;
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(primPath));
    if (!prim.IsValid()) {
        ADD_FAILURE() << "no prim at " << primPath;

        return false;
    }
    PXR_NS::UsdGeomXformCache xforms(PXR_NS::UsdTimeCode(1.));
    SceneTransformWidget::describePrim(prim, &xforms, 1., described);
    described->node = node;

    return !described->ops.empty();
}

SceneTransformOwnerTarget::Context
makeHistoryContext(const NodePtr& viewed,
                   const ScenePayload& shown,
                   UndoHistory* history)
{
    SceneTransformOwnerTarget::Context context;

    context.viewedNode = [viewed]() {
        return viewed;
    };
    context.shownScene = [shown]() {
        return shown;
    };
    context.undoHistory = [history]() {
        return history;
    };

    return context;
}

void
expectTranslate(const PXR_NS::GfVec3d& expected,
                const NodePtr& node)
{
    const PXR_NS::GfVec3d actual = getTranslate(node);

    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(expected[d], actual[d], 1e-9) << node->getScriptName_mt_safe() << " dimension " << d;
    }
}

} // namespace

// A drag naming the card writes the card and nothing else, in one undo step.
TEST_F(SceneTransformOwnerTest, ADragNamingACardWritesItAlone)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    ScenePayload payload;
    SceneTransformPrim prim;
    ASSERT_TRUE(describeNamedPrim(card, "/Card", card, &payload, &prim));
    UndoHistory history;
    SceneTransformOwnerTarget::Context context = makeHistoryContext(card, payload, &history);
    // An open edit node gets no prims here, which must not hide the card's write.
    const NodePtr open = _transform;
    context.openEditNode = [open]() {
        return open;
    };
    SceneTransformOwnerTarget target(context);

    const PXR_NS::GfVec3d before = getTranslate(card);
    const std::size_t nodeCount = _app->getProject()->getNodes().size();
    EXPECT_TRUE(target.commit(makeOwnerDrag(prim)));
    expectTranslate(before + kOwnerDragMove, card);
    EXPECT_EQ(nodeCount, _app->getProject()->getNodes().size());
    EXPECT_EQ(1, history.count());

    history.undo();
    expectTranslate(before, card);
    EXPECT_EQ(nodeCount, _app->getProject()->getNodes().size());
}

TEST_F(SceneTransformOwnerTest, ADragNamingTwoNodesWritesBothInOneUndoStep)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    NodePtr merge = createPlainNode(_app, PLUGINID_NATRON_USDMERGE);
    ASSERT_TRUE(card && merge);
    ASSERT_TRUE(merge->connectInput(_cube, 0));
    ASSERT_TRUE(merge->connectInput(card, 1));
    ScenePayload payload;
    SceneTransformPrim cubePrim, cardPrim;
    ASSERT_TRUE(describeNamedPrim(merge, "/Box", _cube, &payload, &cubePrim));
    ASSERT_TRUE(describeNamedPrim(merge, "/Card", card, &payload, &cardPrim));
    SceneTransformDrag drag = makeOwnerDrag(cubePrim);
    drag.prims.push_back(cardPrim);
    UndoHistory history;
    SceneTransformOwnerTarget target(makeHistoryContext(merge, payload, &history));

    const PXR_NS::GfVec3d cubeBefore = getTranslate(_cube);
    const PXR_NS::GfVec3d cardBefore = getTranslate(card);
    const std::size_t nodeCount = _app->getProject()->getNodes().size();
    EXPECT_TRUE(target.commit(drag));
    expectTranslate(cubeBefore + kOwnerDragMove, _cube);
    expectTranslate(cardBefore + kOwnerDragMove, card);
    EXPECT_EQ(nodeCount, _app->getProject()->getNodes().size());
    EXPECT_EQ(1, history.count());

    history.undo();
    expectTranslate(cubeBefore, _cube);
    expectTranslate(cardBefore, card);
}

TEST_F(SceneTransformOwnerTest, KeyingADragNamingACardKeysTheCard)
{
    NodePtr card = createSceneNode(_app, PLUGINID_NATRON_USDCARD, "/Card");
    ASSERT_TRUE(bool(card));
    ScenePayload payload;
    SceneTransformPrim prim;
    ASSERT_TRUE(describeNamedPrim(card, "/Card", card, &payload, &prim));
    UndoHistory history;
    SceneTransformOwnerTarget target(makeHistoryContext(card, payload, &history));
    KnobDouble* translate = dynamic_cast<KnobDouble*>(card->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    EXPECT_FALSE(translate->isAnimated(0));

    EXPECT_TRUE(target.keyTransforms(makeOwnerDrag(prim)));
    EXPECT_TRUE(translate->isAnimated(0));
    EXPECT_EQ(0, translate->getKeyFrameIndex(ViewSpec::current(), 0, 1.));
}

// The first drag of a prim read from a file inserts a USDEditTransform; the next drag, with that
// node open and viewed as the drag leaves it, writes the same node instead of adding another.
TEST_F(SceneTransformOwnerTest, ASecondDragOfAnUnownedPrimReusesTheInsertedEditNode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QString::fromUtf8("thing.usda"));
    {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("#usda 1.0\n"
                   "def Xform \"Thing\"\n"
                   "{\n"
                   "    double3 xformOp:translate = (0, 0, 0)\n"
                   "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                   "}\n");
    }
    CreateNodeArgs readArgs(PLUGINID_NATRON_USDREAD, _app->getProject());
    NodePtr reader = _app->createNode(readArgs);
    ASSERT_TRUE(bool(reader));
    KnobFile* fileKnob = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(fileKnob != NULL);
    fileKnob->setValue(path.toStdString());

    NodePtr viewed = reader;
    NodePtr open;
    ScenePayload shown;
    SceneTransformOwnerTarget::Context context;
    context.viewedNode = [&viewed]() {
        return viewed;
    };
    context.openEditNode = [&open]() {
        return open;
    };
    context.shownScene = [&shown]() {
        return shown;
    };
    SceneTransformOwnerTarget target(context);

    SceneTransformPrim prim;
    ASSERT_TRUE(describeNamedPrim(reader, "/Thing", NodePtr(), &shown, &prim));
    const NodesList nodesBefore = _app->getProject()->getNodes();
    EXPECT_TRUE(target.commit(makeOwnerDrag(prim)));
    const NodesList nodesAfter = _app->getProject()->getNodes();
    ASSERT_EQ(nodesBefore.size() + 1, nodesAfter.size());
    NodePtr inserted;
    for (const NodePtr& node : nodesAfter) {
        if (std::find(nodesBefore.begin(), nodesBefore.end(), node) == nodesBefore.end()) {
            inserted = node;
        }
    }
    ASSERT_TRUE(bool(inserted));
    ASSERT_EQ(std::string(PLUGINID_NATRON_USDEDITTRANSFORM), inserted->getPluginID());
    EXPECT_EQ(reader, inserted->getInput(0));
    expectTranslate(kOwnerDragMove, inserted);

    viewed = inserted;
    open = inserted;
    shown = ScenePayload();
    ASSERT_TRUE(describeNamedPrim(inserted, "/Thing", NodePtr(), &shown, &prim));
    EXPECT_TRUE(target.commit(makeOwnerDrag(prim)));
    EXPECT_EQ(nodesAfter.size(), _app->getProject()->getNodes().size());
    expectTranslate(kOwnerDragMove * 2., inserted);
    KnobString* pattern = dynamic_cast<KnobString*>(inserted->getKnobByName(kUSDEditTransformParamPrimPattern).get());
    ASSERT_TRUE(pattern != NULL);
    EXPECT_EQ(std::string("/Thing"), pattern->getValue());
}

namespace {

SceneTransformDrag
makeIdentityDrag(std::size_t primCount)
{
    SceneTransformDrag drag;

    for (int i = 0; i < 16; ++i) {
        drag.delta[i] = (i % 5 == 0) ? 1. : 0.;
    }
    drag.prims.resize(primCount);

    return drag;
}

std::array<double, 16>
identityArray()
{
    std::array<double, 16> m;

    for (int i = 0; i < 16; ++i) {
        m[i] = (i % 5 == 0) ? 1. : 0.;
    }

    return m;
}

} // namespace

TEST(SceneTransformIdentityDragTest, AnIdentityDeltaIsIdentity)
{
    EXPECT_TRUE(isIdentityDrag(makeIdentityDrag(1)));
}

TEST(SceneTransformIdentityDragTest, FloatNoiseIsIdentity)
{
    SceneTransformDrag drag = makeIdentityDrag(1);

    drag.delta[12] = 1e-12;
    drag.delta[0] = 1. + 1e-12;
    drag.uniformScale = 1. + 1e-12;
    EXPECT_TRUE(isIdentityDrag(drag));
}

TEST(SceneTransformIdentityDragTest, ASmallTranslationIsNotIdentity)
{
    SceneTransformDrag drag = makeIdentityDrag(1);

    drag.delta[12] = 1e-6;
    EXPECT_FALSE(isIdentityDrag(drag));
}

TEST(SceneTransformIdentityDragTest, AUniformScaleOffOneIsNotIdentity)
{
    SceneTransformDrag drag = makeIdentityDrag(1);

    drag.uniformScale = 1.0001;
    EXPECT_FALSE(isIdentityDrag(drag));
}

TEST(SceneTransformIdentityDragTest, PerPrimDeltasAreIdentityOnlyWhenEveryPrimIs)
{
    SceneTransformDrag drag = makeIdentityDrag(2);

    drag.primDeltas.push_back(identityArray());
    drag.primDeltas.push_back(identityArray());
    EXPECT_TRUE(isIdentityDrag(drag));
    drag.primDeltas[1][13] = 0.5;
    EXPECT_FALSE(isIdentityDrag(drag));
}

TEST(SceneTransformIdentityDragTest, PerPrimDeltasOverrideTheSharedDelta)
{
    SceneTransformDrag drag = makeIdentityDrag(1);

    drag.delta[12] = 3.;
    drag.primDeltas.push_back(identityArray());
    EXPECT_TRUE(isIdentityDrag(drag));
}

TEST(SceneTransformIdentityDragTest, PrimsPastThePerPrimDeltasTakeTheSharedDelta)
{
    SceneTransformDrag drag = makeIdentityDrag(2);

    drag.delta[12] = 3.;
    drag.primDeltas.push_back(identityArray());
    EXPECT_FALSE(isIdentityDrag(drag));
    EXPECT_TRUE(isIdentityPrimDelta(drag, 0));
    EXPECT_FALSE(isIdentityPrimDelta(drag, 1));
}

TEST(SceneTransformIdentityDragTest, OnlyTheMovedPrimsOfAMixedDragChange)
{
    SceneTransformDrag drag = makeIdentityDrag(3);

    drag.primDeltas.push_back(identityArray());
    drag.primDeltas.push_back(identityArray());
    drag.primDeltas.push_back(identityArray());
    drag.primDeltas[1][12] = 0.5;
    EXPECT_FALSE(isIdentityDrag(drag));
    EXPECT_TRUE(isIdentityPrimDelta(drag, 0));
    EXPECT_FALSE(isIdentityPrimDelta(drag, 1));
    EXPECT_TRUE(isIdentityPrimDelta(drag, 2));
}

TEST(SceneTransformIdentityDragTest, AUniformScaleChangesEveryPrim)
{
    SceneTransformDrag drag = makeIdentityDrag(2);

    drag.primDeltas.push_back(identityArray());
    drag.uniformScale = 2.;
    EXPECT_FALSE(isIdentityPrimDelta(drag, 0));
    EXPECT_FALSE(isIdentityPrimDelta(drag, 1));
}

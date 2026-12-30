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
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneOverlayBindings.h"
#include "Engine/Nodes/Scene/SceneOverlayMaps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneTriangleBvh.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/OverlayPath.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// A camera on +Z, 50 mm over a 36x18 mm aperture, frames 2x1 units at the origin from here.
const double kDistance = 50. / 18.;

template <typename K>
K*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<K*>(node->getKnobByName(name).get());
}

Point
point(double x,
      double y)
{
    Point p;
    p.x = x;
    p.y = y;

    return p;
}

// The 2x1 card at the origin facing +Z, with uvs 0..1 across it.
SceneTriangleBvhConstPtr
buildCard()
{
    SceneTriangleBvh::Mesh mesh;
    mesh.path = PXR_NS::SdfPath("/Card");
    mesh.points = PXR_NS::VtVec3fArray { PXR_NS::GfVec3f(-1.f, -0.5f, 0.f), PXR_NS::GfVec3f(1.f, -0.5f, 0.f), PXR_NS::GfVec3f(1.f, 0.5f, 0.f), PXR_NS::GfVec3f(-1.f, 0.5f, 0.f) };
    mesh.faceVertexCounts = PXR_NS::VtIntArray { 4 };
    mesh.faceVertexIndices = PXR_NS::VtIntArray { 0, 1, 2, 3 };
    mesh.uvs = PXR_NS::VtVec2fArray { PXR_NS::GfVec2f(0.f, 0.f), PXR_NS::GfVec2f(1.f, 0.f), PXR_NS::GfVec2f(1.f, 1.f), PXR_NS::GfVec2f(0.f, 1.f) };
    mesh.uvInterpolation = SceneTriangleBvh::eUvInterpolationVertex;

    return SceneTriangleBvh::build(std::vector<SceneTriangleBvh::Mesh>(1, mesh));
}

// The binding of an image projected through the camera above, on a stage of its own.
SceneOverlayBinding
projectionBinding()
{
    SceneOverlayBinding binding;
    binding.kind = SceneOverlayBinding::eKindProjection;
    binding.prims.push_back(PXR_NS::SdfPath("/Card"));
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath("/Cam"));
    camera.GetFocalLengthAttr().Set(50.f);
    camera.GetHorizontalApertureAttr().Set(36.f);
    camera.GetVerticalApertureAttr().Set(18.f);
    camera.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 0., kDistance));
    std::string error;
    binding.projectorResolved = SceneProjectionCameras::computeProjector(stage, PXR_NS::SdfPath("/Cam"), PXR_NS::UsdTimeCode::Default(), 2., HydraRender::eFitModeFill, &binding.worldToProjector, &binding.projectorOrigin, &error);
    EXPECT_TRUE(binding.projectorResolved) << error;

    return binding;
}

const RectD kPlate(0., 0., 2000., 1000.);

void
expectNear(const PXR_NS::GfVec3d& expected,
           const OverlayPointMap::SurfacePoint& actual,
           double tolerance)
{
    EXPECT_NEAR(expected[0], actual.x, tolerance);
    EXPECT_NEAR(expected[1], actual.y, tolerance);
    EXPECT_NEAR(expected[2], actual.z, tolerance);
}
} // anonymous namespace

class SceneOverlayMapsTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneOverlayMaps::clear();
        SceneTriangleBvhCache::clear();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    void createFormat()
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));
    }

    NodePtr createCamera(double x,
                         double z,
                         double yRotation)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        EXPECT_TRUE(bool(node));
        if (node) {
            getKnob<KnobDouble>(node, kUSDCameraParamFocalLength)->setValue(50.);
            getKnob<KnobDouble>(node, kUSDCameraParamHorizontalAperture)->setValue(36.);
            getKnob<KnobDouble>(node, kUSDCameraParamVerticalAperture)->setValue(18.);
            getKnob<KnobDouble>(node, kSceneParamTranslate)->setValue(x, ViewSpec::all(), 0);
            getKnob<KnobDouble>(node, kSceneParamTranslate)->setValue(z, ViewSpec::all(), 2);
            getKnob<KnobDouble>(node, kSceneParamRotate)->setValue(yRotation, ViewSpec::all(), 1);
        }

        return node;
    }

    /**
     * Constant -> Roto -> USDProject3D through a camera framing the card -> USDCard, merged with
     * renderCamera into a USDRender: the route from the Roto to the render, prepared once the
     * hierarchies are built.
     **/
    OverlayPointMap::PreparedSurfacePathConstPtr prepareProjectedRender(const NodePtr& renderCamera,
                                                                        const NodePtr& projectionCamera)
    {
        NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
        NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        EXPECT_TRUE(bool(plate) && bool(roto) && bool(projector) && bool(card) && bool(merge) && bool(render));
        if (!plate || !roto || !projector || !card || !merge || !render) {
            return OverlayPointMap::PreparedSurfacePathConstPtr();
        }
        EXPECT_TRUE(roto->connectInput(plate, 0));
        EXPECT_TRUE(projector->connectInput(roto, kUSDProject3DInputImage));
        EXPECT_TRUE(projector->connectInput(projectionCamera, kUSDProject3DInputCamera));
        EXPECT_TRUE(card->connectInput(projector, 0));
        EXPECT_TRUE(merge->connectInput(card, 0));
        EXPECT_TRUE(merge->connectInput(renderCamera, 1));
        EXPECT_TRUE(render->connectInput(merge, 0));

        const OverlayPathResult result = resolveOverlayPath(render->getEffectInstance().get(), roto, 1., ViewIdx(0), true);
        EXPECT_EQ(OverlayPathRelation::eDownstream, result.relation);
        EXPECT_TRUE(bool(result.surface));
        if (!result.surface) {
            return OverlayPointMap::PreparedSurfacePathConstPtr();
        }
        EXPECT_EQ(projector->getEffectInstance(), result.surface->consumer.lock());
        EXPECT_EQ(kUSDProject3DInputImage, result.surface->inputNb);
        EXPECT_EQ(render->getEffectInstance(), result.surface->render.lock());

        std::string error;
        OverlayPointMap::PreparedSurfacePathConstPtr path = SceneOverlayMaps::prepare(*result.surface, ViewIdx(0), &error);
        for (int attempt = 0; path && !path->settled() && (attempt < 4); ++attempt) {
            EXPECT_TRUE(SceneTriangleBvhCache::waitForBuilds(30000));
            path = SceneOverlayMaps::prepare(*result.surface, ViewIdx(0), &error);
        }
        EXPECT_TRUE(bool(path)) << error;
        EXPECT_TRUE(path && path->settled());
        EXPECT_TRUE(path && path->hasView());
        if (path) {
            EXPECT_EQ(path, SceneOverlayMaps::preparedIfReady(*result.surface, ViewIdx(0)));
        }

        return path;
    }
};

// A plate corner projected onto the card the camera frames lands on the card's corner, and comes
// back from it.
TEST_F(SceneOverlayMapsTest, APlateCornerProjectsOntoTheCardCornerAndBack)
{
    const OverlayPointMap::PreparedSurfaceLegConstPtr leg = SceneOverlayMaps::projectionLeg(projectionBinding(), kPlate, buildCard());
    ASSERT_TRUE(bool(leg));
    EXPECT_TRUE(leg->settled());

    // A hair inside, as an exact corner sits on the edges of the card's triangles.
    const Point corner = point(1e-7, 1e-7);
    std::vector<OverlayPointMap::SurfacePoint> surface;
    ASSERT_EQ(OverlayPointMap::eMapped, leg->toSurface(corner, &surface));
    ASSERT_EQ((std::size_t)1, surface.size());
    expectNear(PXR_NS::GfVec3d(-1., -0.5, 0.), surface[0], 1e-6);

    Point back;
    ASSERT_EQ(OverlayPointMap::eMapped, leg->fromSurface(surface[0], &back));
    EXPECT_NEAR(corner.x, back.x, 1e-6);
    EXPECT_NEAR(corner.y, back.y, 1e-6);

    // The same corner picked by a ray from elsewhere.
    const OverlayPointMap::PreparedSurfacePath path(OverlayPointMap::PreparedSurfacePath::Part(), leg, OverlayPointMap::PreparedViewLegConstPtr(), OverlayPointMap::PreparedSurfacePath::Part());
    OverlayPointMap::SurfaceRay ray;
    ray.origin[0] = 3.;
    ray.origin[1] = 1.;
    ray.origin[2] = 4.;
    ray.dir[0] = surface[0].x - 3.;
    ray.dir[1] = surface[0].y - 1.;
    ray.dir[2] = surface[0].z - 4.;
    Point picked;
    ASSERT_EQ(OverlayPointMap::eMapped, path.invertRay(ray, &picked));
    EXPECT_NEAR(corner.x, picked.x, 1e-6);
    EXPECT_NEAR(corner.y, picked.y, 1e-6);

    // Outside the cropped plate nothing projects.
    EXPECT_EQ(OverlayPointMap::eUnmappable, leg->toSurface(point(-10., 500.), &surface));
}

TEST_F(SceneOverlayMapsTest, AUvMappedPlaneShowsTheImageCentreAtItsCentre)
{
    SceneOverlayBinding binding;
    binding.kind = SceneOverlayBinding::eKindUv;
    binding.primvar = "st";
    const OverlayPointMap::PreparedSurfaceLegConstPtr leg = SceneOverlayMaps::uvLeg(binding, kPlate, buildCard());
    ASSERT_TRUE(bool(leg));

    std::vector<OverlayPointMap::SurfacePoint> surface;
    ASSERT_EQ(OverlayPointMap::eMapped, leg->toSurface(point(1000., 500.), &surface));
    // The centre lies on the edge the card's two triangles share, and counts once.
    ASSERT_EQ((std::size_t)1, surface.size());
    expectNear(PXR_NS::GfVec3d(0., 0., 0.), surface[0], 1e-6);

    Point back;
    ASSERT_EQ(OverlayPointMap::eMapped, leg->fromSurface(surface[0], &back));
    EXPECT_NEAR(1000., back.x, 1e-6);
    EXPECT_NEAR(500., back.y, 1e-6);

    // No place a texture repeats at is nearer than another, so none is drawn faint.
    EXPECT_FALSE(leg->firstIsNearest());
    EXPECT_TRUE(SceneOverlayMaps::projectionLeg(projectionBinding(), kPlate, buildCard())->firstIsNearest());
}

TEST_F(SceneOverlayMapsTest, ALegIsPendingUntilItsHierarchyIsBuilt)
{
    const OverlayPointMap::PreparedSurfaceLegConstPtr leg = SceneOverlayMaps::projectionLeg(projectionBinding(), kPlate, SceneTriangleBvhConstPtr());
    ASSERT_TRUE(bool(leg));
    EXPECT_FALSE(leg->settled());
    std::vector<OverlayPointMap::SurfacePoint> surface;
    EXPECT_EQ(OverlayPointMap::ePending, leg->toSurface(point(1000., 500.), &surface));

    SceneOverlayBinding geometrySpace = projectionBinding();
    geometrySpace.projectionSpace = 1;
    EXPECT_EQ(OverlayPointMap::eUnmappable, SceneOverlayMaps::projectionLeg(geometrySpace, kPlate, buildCard())->toSurface(point(1000., 500.), &surface));
}

// Rendered through the camera that projects it, a square drawn on the plate stays where it is.
TEST_F(SceneOverlayMapsTest, RenderedThroughTheProjectionCameraTheCornersMapToThemselves)
{
    createFormat();
    NodePtr camera = createCamera(0., kDistance, 0.);
    ASSERT_TRUE(bool(camera));
    const OverlayPointMap::PreparedSurfacePathConstPtr path = prepareProjectedRender(camera, camera);
    ASSERT_TRUE(bool(path));

    const Point square[] = { point(500., 250.), point(1500., 250.), point(1500., 750.), point(500., 750.) };
    for (const Point& corner : square) {
        std::vector<OverlayPointMap::ViewPoint> shown;
        ASSERT_EQ(OverlayPointMap::eMapped, path->mapPoint(corner, &shown));
        ASSERT_EQ((std::size_t)1, shown.size());
        EXPECT_NEAR(corner.x, shown[0].point.x, 0.5);
        EXPECT_NEAR(corner.y, shown[0].point.y, 0.5);
        EXPECT_FALSE(shown[0].hidden);
        EXPECT_TRUE(shown[0].nearest);

        Point back;
        ASSERT_EQ(OverlayPointMap::eMapped, path->invertPoint(shown[0].point, &back));
        EXPECT_NEAR(corner.x, back.x, 0.5);
        EXPECT_NEAR(corner.y, back.y, 0.5);
    }
}

// Rendered through a camera turned 45 degrees about the card, the corners land where that camera
// sees the card's points.
TEST_F(SceneOverlayMapsTest, RenderedThroughATurnedCameraTheCornersMapToItsProjection)
{
    createFormat();
    const double distance = 4.;
    const double angle = M_PI / 4.;
    NodePtr projectionCamera = createCamera(0., kDistance, 0.);
    NodePtr renderCamera = createCamera(distance * std::sin(angle), distance * std::cos(angle), 45.);
    ASSERT_TRUE(bool(projectionCamera) && bool(renderCamera));
    const OverlayPointMap::PreparedSurfacePathConstPtr path = prepareProjectedRender(renderCamera, projectionCamera);
    ASSERT_TRUE(bool(path));

    const Point square[] = { point(500., 250.), point(1500., 250.), point(1500., 750.), point(500., 750.) };
    for (const Point& corner : square) {
        // On the card, 2x1 across the plate, then into the turned camera's frame.
        const PXR_NS::GfVec3d world(corner.x / 1000. - 1., corner.y / 1000. - 0.5, 0.);
        const PXR_NS::GfVec3d offset = world - PXR_NS::GfVec3d(distance * std::sin(angle), 0., distance * std::cos(angle));
        const double x = offset[0] * std::cos(angle) - offset[2] * std::sin(angle);
        const double y = offset[1];
        const double z = offset[0] * std::sin(angle) + offset[2] * std::cos(angle);
        const double expectedX = (0.5 + 50. * x / -z / 36.) * 2000.;
        const double expectedY = (0.5 + 50. * y / -z / 18.) * 1000.;

        std::vector<OverlayPointMap::ViewPoint> shown;
        ASSERT_EQ(OverlayPointMap::eMapped, path->mapPoint(corner, &shown));
        ASSERT_EQ((std::size_t)1, shown.size());
        EXPECT_NEAR(expectedX, shown[0].point.x, 0.5);
        EXPECT_NEAR(expectedY, shown[0].point.y, 0.5);
        EXPECT_FALSE(shown[0].hidden);

        Point back;
        ASSERT_EQ(OverlayPointMap::eMapped, path->invertPoint(shown[0].point, &back));
        EXPECT_NEAR(corner.x, back.x, 0.5);
        EXPECT_NEAR(corner.y, back.y, 0.5);
    }
}

// A new plate image changes the scene's content but not its meshes, so the hierarchy is not built again.
TEST_F(SceneOverlayMapsTest, ANewImageOnTheSameGeometryReusesTheHierarchy)
{
    createFormat();
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr camera = createCamera(0., kDistance, 0.);
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(bool(plate) && bool(camera) && bool(projector) && bool(card));
    ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
    ASSERT_TRUE(card->connectInput(projector, 0));
    KnobColor* color = getKnob<KnobColor>(plate, kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    const std::vector<PXR_NS::SdfPath> prims(1, PXR_NS::SdfPath("/" + card->getScriptName_mt_safe()));

    const auto buildFor = [&card, &prims](ScenePayload* payload) {
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, card->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error)) << error;
        const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(*payload, 1., 24.));
        SceneTriangleBvhConstPtr bvh = SceneTriangleBvhCache::get(*payload, SceneLoadSet::everything(), time, prims, std::string(), std::function<void()>());
        if (!bvh) {
            EXPECT_TRUE(SceneTriangleBvhCache::waitForBuilds(30000));
            bvh = SceneTriangleBvhCache::get(*payload, SceneLoadSet::everything(), time, prims, std::string(), std::function<void()>());
        }

        return bvh;
    };

    color->setValue(0.25, ViewSpec::all(), 0);
    ScenePayload before;
    const SceneTriangleBvhConstPtr first = buildFor(&before);
    ASSERT_TRUE(bool(first));
    EXPECT_LT((std::size_t)0, first->getTriangleCount());

    color->setValue(0.75, ViewSpec::all(), 0);
    ScenePayload after;
    const SceneTriangleBvhConstPtr second = buildFor(&after);
    EXPECT_NE(before.getContentHash(), after.getContentHash());
    EXPECT_EQ(first.get(), second.get());
}

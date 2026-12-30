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

#include <array>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoPinSolve.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPin.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// /World moves by (1, 0, 0) and /World/Cube, a unit cube of six quads, by (0, 0.5, 0) of its own.
const char* const kCubeScene = "#usda 1.0\n"
                               "(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                               "def Xform \"World\"\n{\n"
                               "    double3 xformOp:translate = (1, 0, 0)\n"
                               "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "    def Mesh \"Cube\"\n    {\n"
                               "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                               "        int[] faceVertexIndices = [0, 1, 3, 2, 4, 6, 7, 5, 0, 4, 5, 1, 2, 3, 7, 6, 0, 2, 6, 4, 1, 5, 7, 3]\n"
                               "        point3f[] points = [(-0.5, -0.5, -0.5), (0.5, -0.5, -0.5), (-0.5, 0.5, -0.5), (0.5, 0.5, -0.5), "
                               "(-0.5, -0.5, 0.5), (0.5, -0.5, 0.5), (-0.5, 0.5, 0.5), (0.5, 0.5, 0.5)]\n"
                               "        double3 xformOp:translate = (0, 0.5, 0)\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "    }\n}\n";
const char* const kCubePath = "/World/Cube";

std::vector<GeoPinEntry>
cubePins()
{
    const std::array<std::array<double, 2>, 6> uvs = { {
        { 0.3, 0.4 },
        { 0.7, 0.2 },
        { 0.5, 0.5 },
        { 0.2, 0.8 },
        { 0.6, 0.6 },
        { 0.4, 0.1 },
    } };
    std::vector<GeoPinEntry> pins;
    for (std::size_t i = 0; i < uvs.size(); ++i) {
        GeoPinEntry pin;
        pin.id = (int)i + 1;
        pin.primitive = (GeoIndex)i;
        pin.uv = uvs[i];
        pins.push_back(pin);
    }

    return pins;
}

class GeoPinSceneTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "geoPinScene640x480", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        SceneQueryPool::instance().releaseIdle();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    static GeoPinNode* effectOf(const NodePtr& node)
    {
        return dynamic_cast<GeoPinNode*>(node->getEffectInstance().get());
    }

    NodePtr makeCamera()
    {
        NodePtr camera = make(PLUGINID_NATRON_USDCAMERA);
        EXPECT_TRUE(bool(camera));
        if (camera) {
            KnobDouble* translate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
            EXPECT_TRUE(translate != NULL);
            if (translate) {
                translate->setValue(8., ViewSpec::all(), 2);
            }
        }

        return camera;
    }

    // kCubeScene read from a file, pinned by a GeoPin on /World/Cube through a camera at z = 8.
    void makeSetup()
    {
        ASSERT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("cube.usda"));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(kCubeScene);
        file.close();

        _reader = make(PLUGINID_NATRON_USDREAD);
        ASSERT_TRUE(bool(_reader));
        KnobFile* fileKnob = dynamic_cast<KnobFile*>(_reader->getKnobByName(kUSDReadParamFile).get());
        ASSERT_TRUE(fileKnob != NULL);
        fileKnob->setValue(path.toStdString());

        _pin = make(PLUGINID_NATRON_GEOPIN);
        ASSERT_TRUE(bool(_pin));
        KnobString* primPath = dynamic_cast<KnobString*>(_pin->getKnobByName(kGeoPinParamPrimPath).get());
        ASSERT_TRUE(primPath != NULL);
        primPath->setValue(kCubePath);

        NodePtr camera = makeCamera();
        ASSERT_TRUE(bool(camera));
        connectNodes(_reader, _pin, kGeoPinInputSource, true);
        connectNodes(camera, _pin, kGeoPinInputCamera, true);
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    QTemporaryDir _dir;
    std::vector<NodePtr> _nodes;
    NodePtr _reader;
    NodePtr _pin;
};

} // anon namespace

TEST_F(GeoPinSceneTest, PinnedPrimEndsAtTheSolvedWorldTransform)
{
    makeSetup();
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);

    GeoTransformParams target;
    target.translate = { 0.3, -0.4, 0.5 };
    target.rotate = { 15., -10., 20. };
    const std::optional<GeoMatrix4> targetMatrix = GeoTransform::matrix(target);
    ASSERT_TRUE(targetMatrix.has_value());

    std::vector<GeoPinEntry> pins = cubePins();
    GeoPinCamera camera;
    std::vector<std::optional<std::array<double, 3>>> anchors;
    std::string error;
    ASSERT_TRUE(effect->getSolveCamera(1., ViewIdx(0), &camera, &error)) << error;
    ASSERT_TRUE(effect->getAnchors(1., ViewIdx(0), pins, &anchors, &error)) << error;
    ASSERT_EQ(pins.size(), anchors.size());
    for (std::size_t i = 0; i < pins.size(); ++i) {
        ASSERT_TRUE(anchors[i].has_value()) << "pin " << pins[i].id;
        const std::optional<std::array<double, 2>> pixel = geoPinProject(camera, geoTransformPoint(*targetMatrix, *anchors[i]));
        ASSERT_TRUE(pixel.has_value()) << "pin " << pins[i].id;
        pins[i].keys[1.] = *pixel;
    }
    effect->setPins(pins);

    std::string report;
    ASSERT_TRUE(effect->solveFrame(1., &report, &error)) << error;
    EXPECT_TRUE(report.empty()) << report;

    PXR_NS::UsdStageRefPtr stage = composed(_pin);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(_pin->hasPersistentMessage());
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(kCubePath));
    ASSERT_TRUE(prim.IsValid());

    // The op goes after the prim's own, named after the node.
    PXR_NS::VtTokenArray order;
    ASSERT_TRUE(PXR_NS::UsdGeomXformable(prim).GetXformOpOrderAttr().Get(&order));
    ASSERT_EQ((std::size_t)2, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:translate"), order[0]);
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform:" + _pin->getScriptName_mt_safe()), order[1]);

    // Every corner lands where the target transform puts it in the prim's space, under the prim's
    // own move and its parent's.
    const PXR_NS::GfMatrix4d toWorld = PXR_NS::UsdGeomXformable(prim).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.));
    PXR_NS::VtVec3fArray points;
    ASSERT_TRUE(PXR_NS::UsdGeomMesh(prim).GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ((std::size_t)8, points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const std::array<double, 3> local = { points[i][0], points[i][1], points[i][2] };
        std::array<double, 3> expected = geoTransformPoint(*targetMatrix, local);
        expected[0] += 1.;
        expected[1] += 0.5;
        const PXR_NS::GfVec3d got = toWorld.Transform(PXR_NS::GfVec3d(local[0], local[1], local[2]));
        for (int d = 0; d < 3; ++d) {
            EXPECT_NEAR(expected[d], got[d], 1e-4) << "corner " << i << " axis " << d;
        }
    }

    // The input scene is left as it was.
    PXR_NS::UsdStageRefPtr input = composed(_reader);
    ASSERT_TRUE(bool(input));
    const PXR_NS::GfVec3d inputTranslation = PXR_NS::UsdGeomXformable(input->GetPrimAtPath(PXR_NS::SdfPath(kCubePath))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
    EXPECT_NEAR(1., inputTranslation[0], 1e-9);
    EXPECT_NEAR(0.5, inputTranslation[1], 1e-9);
    EXPECT_NEAR(0., inputTranslation[2], 1e-9);
}

TEST_F(GeoPinSceneTest, EmptyPrimPathPassesTheSceneThrough)
{
    makeSetup();
    KnobString* primPath = dynamic_cast<KnobString*>(_pin->getKnobByName(kGeoPinParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);
    primPath->setValue("");
    KnobDouble* translate = dynamic_cast<KnobDouble*>(_pin->getKnobByName(kGeoPinParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    translate->setValue(5., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composed(_pin);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(kCubePath));
    ASSERT_TRUE(prim.IsValid());
    PXR_NS::VtTokenArray order;
    ASSERT_TRUE(PXR_NS::UsdGeomXformable(prim).GetXformOpOrderAttr().Get(&order));
    EXPECT_EQ((std::size_t)1, order.size());
}

TEST_F(GeoPinSceneTest, NativeSourceStillCooksGeometry)
{
    NodePtr cube = make(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(cube));
    KnobChoice* type = dynamic_cast<KnobChoice*>(cube->getKnobByName(kGeoPrimitiveParamType).get());
    ASSERT_TRUE(type != NULL);
    type->setValue((int)eGeoShapeCube);
    _pin = make(PLUGINID_NATRON_GEOPIN);
    ASSERT_TRUE(bool(_pin));
    NodePtr camera = makeCamera();
    ASSERT_TRUE(bool(camera));
    connectNodes(cube, _pin, kGeoPinInputSource, true);
    connectNodes(camera, _pin, kGeoPinInputCamera, true);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(_pin->getKnobByName(kGeoPinParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    translate->setValue(2., ViewSpec::all(), 1);

    GeoDetailConstPtr input;
    GeoDetailConstPtr output;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, cube->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &input, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _pin->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &output, &error)) << error;
    ASSERT_TRUE(input && output);
    ASSERT_EQ(input->pointCount(), output->pointCount());
    for (GeoIndex i = 0; i < input->pointCount(); ++i) {
        const std::array<double, 3> a = input->pointPosition(input->pointMap().offsetFromIndex(i));
        const std::array<double, 3> b = output->pointPosition(output->pointMap().offsetFromIndex(i));
        EXPECT_NEAR(a[0], b[0], 1e-9);
        EXPECT_NEAR(a[1] + 2., b[1], 1e-9);
        EXPECT_NEAR(a[2], b[2], 1e-9);
    }
}

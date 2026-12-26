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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoPinSolve.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPin.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kCameraDistance = 8.;

GeoTransformParams
targetParams(const std::array<double, 3>& translate,
             const std::array<double, 3>& rotate)
{
    GeoTransformParams params;
    params.translate = translate;
    params.rotate = rotate;

    return params;
}

// Points on every face of the cube, so the solve sees depth across the whole object.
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

class GeoPinTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "geoPin640x480", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        destroyNodes();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // A blocking destroy: a queued one would leave the nodes active with no event loop to run it.
    void destroyNodes()
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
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

    // A cube at the origin seen by a camera cameraDistance back along +Z, both feeding a GeoPin.
    void makeSetup(bool withCamera,
                   double cameraDistance = kCameraDistance)
    {
        _cube = make(PLUGINID_NATRON_GEOPRIMITIVE);
        ASSERT_TRUE(bool(_cube));
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_cube->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(bool(type));
        type->setValue((int)eGeoShapeCube);

        _pin = make(PLUGINID_NATRON_GEOPIN);
        ASSERT_TRUE(bool(_pin));
        connectNodes(_cube, _pin, kGeoPinInputSource, true);

        if (withCamera) {
            _camera = make(PLUGINID_NATRON_USDCAMERA);
            ASSERT_TRUE(bool(_camera));
            KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kSceneParamTranslate));
            ASSERT_TRUE(bool(translate));
            translate->setValue(cameraDistance, ViewSpec::all(), 2);
            connectNodes(_camera, _pin, kGeoPinInputCamera, true);
        }
    }

    GeoDetailConstPtr cook(const NodePtr& node,
                           double frame)
    {
        GeoDetailConstPtr detail;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0), false), &detail, &error);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << node->getScriptName_mt_safe() << " at " << frame << ": " << error;

        return detail;
    }

    // Keys every pin at frame where the target transform puts its anchor on the plate.
    void keyPins(double frame,
                 const GeoTransformParams& target,
                 std::vector<GeoPinEntry>* pins)
    {
        GeoPinNode* effect = effectOf(_pin);
        ASSERT_TRUE(effect != NULL);
        GeoPinCamera camera;
        std::string error;
        ASSERT_TRUE(effect->getSolveCamera(frame, ViewIdx(0), &camera, &error)) << error;
        std::vector<std::optional<std::array<double, 3>>> anchors;
        ASSERT_TRUE(effect->getAnchors(frame, ViewIdx(0), *pins, &anchors, &error)) << error;
        ASSERT_EQ(pins->size(), anchors.size());
        const std::optional<GeoMatrix4> matrix = GeoTransform::matrix(target);
        ASSERT_TRUE(matrix.has_value());
        for (std::size_t i = 0; i < pins->size(); ++i) {
            ASSERT_TRUE(anchors[i].has_value()) << "pin " << (*pins)[i].id;
            const std::optional<std::array<double, 2>> pixel = geoPinProject(camera, geoTransformPoint(*matrix, *anchors[i]));
            ASSERT_TRUE(pixel.has_value()) << "pin " << (*pins)[i].id;
            (*pins)[i].keys[frame] = *pixel;
        }
    }

    // The cooked points against the cube moved by the target transform.
    void expectCookedMatches(double frame,
                             const GeoTransformParams& target)
    {
        const GeoDetailConstPtr input = cook(_cube, frame);
        const GeoDetailConstPtr output = cook(_pin, frame);
        ASSERT_TRUE(input && output);
        ASSERT_EQ(input->pointCount(), output->pointCount());
        const std::optional<GeoMatrix4> matrix = GeoTransform::matrix(target);
        ASSERT_TRUE(matrix.has_value());
        for (GeoIndex i = 0; i < input->pointCount(); ++i) {
            const std::array<double, 3> expected = geoTransformPoint(*matrix, input->pointPosition(input->pointMap().offsetFromIndex(i)));
            const std::array<double, 3> got = output->pointPosition(output->pointMap().offsetFromIndex(i));
            for (int d = 0; d < 3; ++d) {
                EXPECT_NEAR(expected[d], got[d], 1e-4) << "point " << i << " axis " << d << " at frame " << frame;
            }
        }
    }

    // Keys every pin at frame where camera puts its anchor, the surface staying where Source puts it.
    void keyPinsThrough(double frame,
                        const GeoPinCamera& camera,
                        std::vector<GeoPinEntry>* pins)
    {
        GeoPinNode* effect = effectOf(_pin);
        ASSERT_TRUE(effect != NULL);
        std::vector<std::optional<std::array<double, 3>>> anchors;
        std::string error;
        ASSERT_TRUE(effect->getAnchors(frame, ViewIdx(0), *pins, &anchors, &error)) << error;
        ASSERT_EQ(pins->size(), anchors.size());
        for (std::size_t i = 0; i < pins->size(); ++i) {
            ASSERT_TRUE(anchors[i].has_value()) << "pin " << (*pins)[i].id;
            const std::optional<std::array<double, 2>> pixel = geoPinProject(camera, *anchors[i]);
            ASSERT_TRUE(pixel.has_value()) << "pin " << (*pins)[i].id;
            (*pins)[i].keys[frame] = *pixel;
        }
    }

    std::vector<NodePtr> _nodes;
    NodePtr _cube;
    NodePtr _camera;
    NodePtr _pin;
};

} // anon namespace

TEST_F(GeoPinTest, SolvesKnownTransformAndCooksIt)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    const GeoTransformParams target = targetParams({ 0.4, -0.3, 0.6 }, { 12., -18., 7. });
    std::vector<GeoPinEntry> pins = cubePins();
    keyPins(1., target, &pins);
    effect->setPins(pins);

    std::string report;
    std::string error;
    ASSERT_TRUE(effect->solveFrame(1., &report, &error)) << error;
    EXPECT_TRUE(report.empty()) << report;

    const GeoTransformParams solved = effect->getTransformParams(1., ViewSpec(0));
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(target.translate[d], solved.translate[d], 1e-4) << "translate " << d;
        EXPECT_NEAR(target.rotate[d], solved.rotate[d], 1e-3) << "rotate " << d;
    }
    EXPECT_NEAR(1., solved.uniformScale, 1e-12);
    expectCookedMatches(1., target);
}

TEST_F(GeoPinTest, KeysInterpolateBetweenSolvedFrames)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    const GeoTransformParams first = targetParams({ -0.5, 0.2, 0. }, { 0., 10., 0. });
    const GeoTransformParams last = targetParams({ 0.5, 0.2, 0.4 }, { 0., -10., 5. });
    std::vector<GeoPinEntry> pins = cubePins();
    keyPins(1., first, &pins);
    keyPins(11., last, &pins);
    effect->setPins(pins);

    std::string report;
    std::string error;
    ASSERT_TRUE(effect->solveKeyedFrames(&report, &error)) << error;
    EXPECT_TRUE(report.empty()) << report;

    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamTranslate));
    ASSERT_TRUE(bool(translate));
    EXPECT_EQ(2, translate->getKeyFramesCount(ViewSpec(0), 0));

    const GeoTransformParams middle = effect->getTransformParams(6., ViewSpec(0));
    EXPECT_GT(middle.translate[0], first.translate[0] + 0.1);
    EXPECT_LT(middle.translate[0], last.translate[0] - 0.1);
    EXPECT_NEAR(0.2, middle.translate[1], 1e-4);
    EXPECT_GT(middle.rotate[1], last.rotate[1]);
    EXPECT_LT(middle.rotate[1], first.rotate[1]);

    expectCookedMatches(1., first);
    expectCookedMatches(11., last);
    expectCookedMatches(6., middle);

    effect->removeKey(11.);
    EXPECT_EQ(1, translate->getKeyFramesCount(ViewSpec(0), 0));
    for (const GeoPinEntry& pin : effect->getPins()) {
        EXPECT_TRUE(pin.keyAt(11.) == NULL) << "pin " << pin.id;
        EXPECT_TRUE(pin.keyAt(1.) != NULL) << "pin " << pin.id;
    }
}

TEST_F(GeoPinTest, PinsOnMissingPrimitivesAreDropped)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    const GeoTransformParams target = targetParams({ 0.1, 0., 0. }, { 0., 0., 0. });
    std::vector<GeoPinEntry> pins = cubePins();
    keyPins(1., target, &pins);
    GeoPinEntry gone;
    gone.id = 42;
    gone.primitive = 1000;
    gone.keys[1.] = { 10., 10. };
    pins.push_back(gone);
    effect->setPins(pins);

    std::string report;
    std::string error;
    ASSERT_TRUE(effect->solveFrame(1., &report, &error)) << error;
    EXPECT_NE(std::string::npos, report.find("42")) << report;
    const std::vector<GeoPinEntry> kept = effect->getPins();
    EXPECT_EQ(pins.size() - 1, kept.size());
    for (const GeoPinEntry& pin : kept) {
        EXPECT_NE(42, pin.id);
    }
}

TEST_F(GeoPinTest, PinsBehindTheCameraAreLeftOut)
{
    // The camera sits inside the cube, so the pins on the faces behind it cannot be seen.
    const double cameraDistance = 0.05;
    makeSetup(true, cameraDistance);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    std::vector<GeoPinEntry> pins = cubePins();
    std::vector<std::optional<std::array<double, 3>>> anchors;
    GeoPinCamera camera;
    std::string error;
    ASSERT_TRUE(effect->getAnchors(1., ViewIdx(0), pins, &anchors, &error)) << error;
    ASSERT_TRUE(effect->getSolveCamera(1., ViewIdx(0), &camera, &error)) << error;
    std::vector<int> behind;
    for (std::size_t i = 0; i < pins.size(); ++i) {
        ASSERT_TRUE(anchors[i].has_value());
        const std::optional<std::array<double, 2>> pixel = geoPinProject(camera, *anchors[i]);
        if (pixel) {
            pins[i].keys[1.] = *pixel;
        } else {
            pins[i].keys[1.] = { 320., 240. };
            behind.push_back(pins[i].id);
        }
    }
    ASSERT_FALSE(behind.empty());
    ASSERT_LT(behind.size(), pins.size());
    effect->setPins(pins);

    std::string report;
    ASSERT_TRUE(effect->solveFrame(1., &report, &error)) << error;
    EXPECT_NE(std::string::npos, report.find("behind")) << report;
    for (int id : behind) {
        EXPECT_NE(std::string::npos, report.find(std::to_string(id))) << report;
    }
    EXPECT_EQ(pins.size(), effect->getPins().size());
    const GeoTransformParams solved = effect->getTransformParams(1., ViewSpec(0));
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(0., solved.translate[d], 1e-6) << "translate " << d;
        EXPECT_NEAR(0., solved.rotate[d], 1e-4) << "rotate " << d;
    }
    EXPECT_EQ(report, effect->getSolveReport());
}

TEST_F(GeoPinTest, NoCameraIsAnError)
{
    makeSetup(false);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    std::vector<GeoPinEntry> pins = cubePins();
    for (GeoPinEntry& pin : pins) {
        pin.keys[1.] = { 320., 240. };
    }
    effect->setPins(pins);

    std::string report;
    std::string error;
    EXPECT_FALSE(effect->solveFrame(1., &report, &error));
    EXPECT_NE(std::string::npos, error.find("camera")) << error;

    GeoDetailConstPtr detail;
    std::string cookError;
    const EffectInstance::RenderRoIRetCode code = _pin->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, &cookError);
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code);
}

TEST_F(GeoPinTest, PinTableEncodesAndDecodes)
{
    std::vector<GeoPinEntry> pins = cubePins();
    pins[0].keys[1.] = { 12.5, -3.25 };
    pins[0].keys[24.5] = { 640., 0.125 };
    pins[3].keys[7.] = { 1e-3, 1e5 };

    std::vector<GeoPinEntry> decoded;
    std::string error;
    ASSERT_TRUE(GeoPinNode::decodePins(GeoPinNode::encodePins(pins), &decoded, &error)) << error;
    ASSERT_EQ(pins.size(), decoded.size());
    for (std::size_t i = 0; i < pins.size(); ++i) {
        EXPECT_EQ(pins[i].id, decoded[i].id);
        EXPECT_EQ(pins[i].primitive, decoded[i].primitive);
        EXPECT_EQ(pins[i].uv, decoded[i].uv);
        EXPECT_EQ(pins[i].keys, decoded[i].keys);
    }

    EXPECT_FALSE(GeoPinNode::decodePins("{\"pins\": 3}", &decoded, &error));
    EXPECT_FALSE(GeoPinNode::decodePins("not json", &decoded, &error));
}

TEST_F(GeoPinTest, PinTableAndKeysSurviveSaveAndLoad)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    const GeoTransformParams target = targetParams({ 0.2, 0.1, -0.3 }, { 5., 15., -5. });
    std::vector<GeoPinEntry> pins = cubePins();
    keyPins(3., target, &pins);
    effect->setPins(pins);
    std::string report;
    std::string error;
    ASSERT_TRUE(effect->solveFrame(3., &report, &error)) << error;
    const GeoTransformParams solved = effect->getTransformParams(3., ViewSpec(0));
    const std::string pinName = _pin->getFullyQualifiedName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QString savedPath;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("geoPin.ntp"), &savedPath));

    _nodes.clear();
    _cube.reset();
    _camera.reset();
    _pin.reset();
    project->reset(false, true);
    const QFileInfo info(savedPath);
    ASSERT_TRUE(project->loadProject(info.absolutePath() + QLatin1Char('/'), info.fileName()));

    NodePtr loaded = getApp()->getNodeByFullySpecifiedName(pinName);
    ASSERT_TRUE(bool(loaded));
    GeoPinNode* loadedEffect = effectOf(loaded);
    ASSERT_TRUE(loadedEffect != NULL);
    const std::vector<GeoPinEntry> loadedPins = loadedEffect->getPins();
    ASSERT_EQ(pins.size(), loadedPins.size());
    for (std::size_t i = 0; i < pins.size(); ++i) {
        EXPECT_EQ(pins[i].id, loadedPins[i].id);
        EXPECT_EQ(pins[i].primitive, loadedPins[i].primitive);
        EXPECT_EQ(pins[i].uv, loadedPins[i].uv);
        EXPECT_EQ(pins[i].keys, loadedPins[i].keys);
    }
    const GeoTransformParams reloaded = loadedEffect->getTransformParams(3., ViewSpec(0));
    for (int d = 0; d < 3; ++d) {
        EXPECT_DOUBLE_EQ(solved.translate[d], reloaded.translate[d]);
        EXPECT_DOUBLE_EQ(solved.rotate[d], reloaded.rotate[d]);
    }
}

TEST_F(GeoPinTest, CameraModeSolvesKnownCameraAndOutputsIt)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobBoolPtr solveFocal = std::dynamic_pointer_cast<KnobBool>(_pin->getKnobByName(kGeoPinParamSolveFocalLength));
    ASSERT_TRUE(mode && solveFocal);
    mode->setValue((int)eGeoPinModeCamera);
    solveFocal->setValue(true);
    EXPECT_TRUE(effect->producesSceneData());

    GeoPinCamera input;
    std::string error;
    ASSERT_TRUE(effect->getSolveCamera(1., ViewIdx(0), &input, &error)) << error;
    const std::array<double, 3> targetTranslate = { 0.6, -0.4, 6.5 };
    const std::array<double, 3> targetRotate = { -3., 5., 2. };
    const GeoMatrix4 targetCameraToWorld = geoComposeTransform(targetTranslate, targetRotate, { 1., 1., 1. }, { 0., 0., 0. }, eGeoRotateOrderXYZ);
    const std::optional<GeoMatrix4> targetWorldToCamera = geoMatrixInverse(targetCameraToWorld);
    ASSERT_TRUE(targetWorldToCamera.has_value());
    GeoPinCamera target = input;
    target.worldToCamera = *targetWorldToCamera;
    target.focalLength = input.focalLength * 0.8;

    std::vector<GeoPinEntry> pins = cubePins();
    keyPinsThrough(1., target, &pins);
    effect->setPins(pins);

    std::string report;
    ASSERT_TRUE(effect->solveFrame(1., &report, &error)) << error;
    EXPECT_TRUE(report.empty()) << report;

    KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraTranslate));
    KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraRotate));
    KnobDoublePtr focalLength = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamFocalLength));
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamTranslate));
    ASSERT_TRUE(cameraTranslate && cameraRotate && focalLength && translate);
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(targetTranslate[d], cameraTranslate->getValueAtTime(1., d), 1e-3) << "camera translate " << d;
        EXPECT_NEAR(targetRotate[d], cameraRotate->getValueAtTime(1., d), 1e-2) << "camera rotate " << d;
    }
    const double millimetres = effect->getMillimetresPerCameraUnit();
    EXPECT_NEAR(target.focalLength * millimetres, focalLength->getValueAtTime(1., 0), 1e-2 * millimetres);
    EXPECT_EQ(0, translate->getKeyFramesCount(ViewSpec(0), 0));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              _pin->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
        << error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    ASSERT_TRUE(lease.isValid()) << error;
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath("/cameras/geopin_cam")));
    ASSERT_TRUE(bool(camera));
    const PXR_NS::GfCamera gf = camera.GetCamera(PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(payload, 1., getApp()->getProjectFrameRate())));
    const GeoMatrix4 cameraToWorld = geoMatrixFromUsd(gf.GetTransform());
    for (std::size_t i = 0; i < cameraToWorld.size(); ++i) {
        EXPECT_NEAR(targetCameraToWorld[i], cameraToWorld[i], 1e-3) << "camera to world " << i;
    }
    EXPECT_NEAR(target.focalLength, gf.GetFocalLength(), 1e-2);
    EXPECT_NEAR(input.horizontalAperture, gf.GetHorizontalAperture(), 1e-4);

    // Too few pins for the focal length: it is held at the solved key, and the report says so.
    std::vector<GeoPinEntry> few(pins.begin(), pins.begin() + 3);
    for (GeoPinEntry& pin : few) {
        pin.keys.clear();
    }
    GeoPinCamera moved = target;
    moved.worldToCamera = geoMatrixMultiply(geoComposeTransform({ 0.05, 0., 0. }, { 0., 0., 0. }, { 1., 1., 1. }, { 0., 0., 0. }, eGeoRotateOrderXYZ), target.worldToCamera);
    keyPinsThrough(2., moved, &few);
    effect->setPins(few);
    ASSERT_TRUE(effect->solveFrame(2., &report, &error)) << error;
    EXPECT_NE(std::string::npos, report.find("focal length was held")) << report;
    EXPECT_EQ(1, focalLength->getKeyFramesCount(ViewSpec(0), 0));
}

namespace {

bool
cameraAt(const NodePtr& node,
         double frame,
         double framesPerSecond,
         PXR_NS::GfCamera* out,
         std::string* error)
{
    ScenePayload payload;
    if (node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, error) != EffectInstance::eRenderRoIRetCodeOk) {
        return false;
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), error);
    if (!lease.isValid()) {
        return false;
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        return false;
    }
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        const PXR_NS::UsdGeomCamera camera(prim);
        if (camera) {
            *out = camera.GetCamera(PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(payload, frame, framesPerSecond)));

            return true;
        }
    }
    *error = "no camera prim";

    return false;
}

} // namespace

TEST_F(GeoPinTest, ExportCameraMatchesTheOutputCamera)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobChoicePtr rotateOrder = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamCameraRotateOrder));
    KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraTranslate));
    KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraRotate));
    KnobDoublePtr focalLength = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamFocalLength));
    ASSERT_TRUE(mode && rotateOrder && cameraTranslate && cameraRotate && focalLength);
    mode->setValue((int)eGeoPinModeCamera);
    rotateOrder->setValue((int)eGeoRotateOrderZXY);

    const double frames[] = { 1., 4. };
    const std::array<double, 3> translates[] = { { 0.6, -0.4, 6.5 }, { -1.2, 0.3, 5.1 } };
    const std::array<double, 3> rotates[] = { { -3., 5., 2. }, { 7., -12., 4. } };
    const double focals[] = { 40., 65. };
    for (int i = 0; i < 2; ++i) {
        for (int d = 0; d < 3; ++d) {
            cameraTranslate->setValueAtTimeFromPlugin(frames[i], translates[i][d], ViewSpec::all(), d);
            cameraRotate->setValueAtTimeFromPlugin(frames[i], rotates[i][d], ViewSpec::all(), d);
        }
        focalLength->setValueAtTimeFromPlugin(frames[i], focals[i], ViewSpec::all(), 0);
    }

    NodePtr exported;
    std::string error;
    ASSERT_TRUE(effect->exportCamera(&exported, &error)) << error;
    ASSERT_TRUE(bool(exported));
    _nodes.push_back(exported);
    EXPECT_EQ(std::string(PLUGINID_NATRON_USDCAMERA), exported->getPluginID());

    for (double frame : frames) {
        PXR_NS::GfCamera pinCamera;
        PXR_NS::GfCamera exportedCamera;
        ASSERT_TRUE(cameraAt(_pin, frame, getApp()->getProjectFrameRate(), &pinCamera, &error)) << error;
        ASSERT_TRUE(cameraAt(exported, frame, getApp()->getProjectFrameRate(), &exportedCamera, &error)) << error;
        const GeoMatrix4 expected = geoMatrixFromUsd(pinCamera.GetTransform());
        const GeoMatrix4 actual = geoMatrixFromUsd(exportedCamera.GetTransform());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_NEAR(expected[i], actual[i], 1e-4) << "frame " << frame << " matrix " << i;
        }
        EXPECT_NEAR(pinCamera.GetFocalLength(), exportedCamera.GetFocalLength(), 1e-3) << "frame " << frame;
        EXPECT_NEAR(pinCamera.GetHorizontalAperture(), exportedCamera.GetHorizontalAperture(), 1e-3) << "frame " << frame;
        EXPECT_NEAR(pinCamera.GetVerticalAperture(), exportedCamera.GetVerticalAperture(), 1e-3) << "frame " << frame;
    }
}

// The input lens animates over frames no camera knob is keyed at; the export has to follow it there.
TEST_F(GeoPinTest, ExportCameraFollowsAnAnimatedInputLens)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobDoublePtr aperture = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kUSDCameraParamHorizontalAperture));
    KnobDoublePtr lensFocal = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kUSDCameraParamFocalLength));
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraTranslate));
    KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraRotate));
    ASSERT_TRUE(aperture && lensFocal && mode && cameraTranslate && cameraRotate);
    mode->setValue((int)eGeoPinModeCamera);
    aperture->setValueAtTimeFromPlugin(1., 20., ViewSpec::all(), 0);
    aperture->setValueAtTimeFromPlugin(20., 36., ViewSpec::all(), 0);
    lensFocal->setValueAtTimeFromPlugin(1., 30., ViewSpec::all(), 0);
    lensFocal->setValueAtTimeFromPlugin(20., 60., ViewSpec::all(), 0);
    const double frames[] = { 1., 4. };
    for (double frame : frames) {
        for (int d = 0; d < 3; ++d) {
            cameraTranslate->setValueAtTimeFromPlugin(frame, d == 2 ? 6. + frame : 0.1 * frame, ViewSpec::all(), d);
            cameraRotate->setValueAtTimeFromPlugin(frame, frame, ViewSpec::all(), d);
        }
    }

    NodePtr exported;
    std::string error;
    ASSERT_TRUE(effect->exportCamera(&exported, &error)) << error;
    ASSERT_TRUE(bool(exported));
    _nodes.push_back(exported);

    for (double frame : { 1., 4., 9., 15. }) {
        PXR_NS::GfCamera pinCamera;
        PXR_NS::GfCamera exportedCamera;
        ASSERT_TRUE(cameraAt(_pin, frame, getApp()->getProjectFrameRate(), &pinCamera, &error)) << error;
        ASSERT_TRUE(cameraAt(exported, frame, getApp()->getProjectFrameRate(), &exportedCamera, &error)) << error;
        EXPECT_NEAR(pinCamera.GetFocalLength(), exportedCamera.GetFocalLength(), 1e-3) << "frame " << frame;
        EXPECT_NEAR(pinCamera.GetHorizontalAperture(), exportedCamera.GetHorizontalAperture(), 1e-3) << "frame " << frame;
    }
    PXR_NS::GfCamera early;
    PXR_NS::GfCamera late;
    ASSERT_TRUE(cameraAt(exported, 9., getApp()->getProjectFrameRate(), &early, &error)) << error;
    ASSERT_TRUE(cameraAt(exported, 15., getApp()->getProjectFrameRate(), &late, &error)) << error;
    EXPECT_LT(early.GetHorizontalAperture(), late.GetHorizontalAperture());
}

TEST_F(GeoPinTest, FocalLengthIsInMillimetresAndAboveZero)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobDoublePtr focalLength = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamFocalLength));
    KnobDoublePtr lensFocal = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kUSDCameraParamFocalLength));
    ASSERT_TRUE(mode && focalLength && lensFocal);
    EXPECT_GT(focalLength->getMinimum(0), 0.);
    mode->setValue((int)eGeoPinModeCamera);

    GeoPinSetup setup;
    std::string error;
    ASSERT_TRUE(effect->getSetup(1., ViewIdx(0), &setup, &error)) << error;
    const double inputFocal = setup.camera.focalLength;

    // The same millimetres on both nodes give the same lens.
    focalLength->setValueAtTimeFromPlugin(1., lensFocal->getValueAtTime(1., 0), ViewSpec::all(), 0);
    ASSERT_TRUE(effect->getSetup(1., ViewIdx(0), &setup, &error)) << error;
    EXPECT_NEAR(inputFocal, setup.camera.focalLength, 1e-9 * inputFocal);

    focalLength->setValueAtTimeFromPlugin(1., 2. * lensFocal->getValueAtTime(1., 0), ViewSpec::all(), 0);
    ASSERT_TRUE(effect->getSetup(1., ViewIdx(0), &setup, &error)) << error;
    EXPECT_NEAR(2. * inputFocal, setup.camera.focalLength, 1e-9 * inputFocal);
}

TEST_F(GeoPinTest, WireOfASurfaceHoldsEachEdgeOnce)
{
    makeSetup(false);
    const GeoDetailConstPtr cube = cook(_cube, 1.);
    ASSERT_TRUE(bool(cube));
    const GeoPinWire wire = GeoPinNode::wireOf(*cube);
    ASSERT_GE(wire.points.size(), 8u);
    ASSERT_GE(wire.edges.size(), 12u);
    std::set<std::pair<std::uint32_t, std::uint32_t>> seen;
    double length = -1.;
    for (const std::array<std::uint32_t, 2>& edge : wire.edges) {
        ASSERT_LT(edge[0], wire.points.size());
        ASSERT_LT(edge[1], wire.points.size());
        EXPECT_NE(edge[0], edge[1]);
        EXPECT_TRUE(seen.insert(std::make_pair(std::min(edge[0], edge[1]), std::max(edge[0], edge[1]))).second);
        const std::array<double, 3>& a = wire.points[edge[0]];
        const std::array<double, 3>& b = wire.points[edge[1]];
        const double d = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
        // A cube's polygon edges all have one length; a diagonal would mean a face was split.
        if (length < 0.) {
            length = d;
        }
        EXPECT_NEAR(length, d, 1e-6) << "edge " << edge[0] << "-" << edge[1];
    }
}

TEST_F(GeoPinTest, ExportCameraWithoutKeysIsRefused)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    ASSERT_TRUE(bool(mode));
    mode->setValue((int)eGeoPinModeCamera);

    const std::size_t nodesBefore = _pin->getGroup()->getNodes().size();
    NodePtr exported;
    std::string error;
    EXPECT_FALSE(effect->exportCamera(&exported, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(bool(exported));
    EXPECT_EQ(nodesBefore, _pin->getGroup()->getNodes().size());
}

// Each mode reads its own rotate order, so changing one never reinterprets the other mode's keyed angles.
TEST_F(GeoPinTest, CameraRotateOrderIsApartFromRotateOrder)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobChoicePtr rotateOrder = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamRotateOrder));
    KnobChoicePtr cameraRotateOrder = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamCameraRotateOrder));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamRotate));
    KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraTranslate));
    KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraRotate));
    ASSERT_TRUE(mode && rotateOrder && cameraRotateOrder && rotate && cameraTranslate && cameraRotate);

    EXPECT_FALSE(rotateOrder->getIsSecret());
    EXPECT_TRUE(cameraRotateOrder->getIsSecret());
    mode->setValue((int)eGeoPinModeCamera);
    EXPECT_TRUE(rotateOrder->getIsSecret());
    EXPECT_FALSE(cameraRotateOrder->getIsSecret());

    const double frame = 1.;
    const std::array<double, 3> angles = { 20., -35., 50. };
    for (int d = 0; d < 3; ++d) {
        rotate->setValueAtTimeFromPlugin(frame, angles[d], ViewSpec::all(), d);
        cameraTranslate->setValueAtTimeFromPlugin(frame, 0.5 * d, ViewSpec::all(), d);
        cameraRotate->setValueAtTimeFromPlugin(frame, angles[d], ViewSpec::all(), d);
    }
    const GeoPinCameraParams before = effect->getCameraParams(frame, ViewSpec(0));
    ASSERT_TRUE(before.cameraToWorld.has_value());
    const GeoRotateOrderEnum geometryOrder = effect->getTransformParams(frame, ViewSpec(0)).rotateOrder;

    rotateOrder->setValue((int)eGeoRotateOrderZYX);
    const GeoPinCameraParams afterGeometryOrder = effect->getCameraParams(frame, ViewSpec(0));
    ASSERT_TRUE(afterGeometryOrder.cameraToWorld.has_value());
    for (std::size_t i = 0; i < before.cameraToWorld->size(); ++i) {
        EXPECT_EQ((*before.cameraToWorld)[i], (*afterGeometryOrder.cameraToWorld)[i]) << "matrix " << i;
    }

    cameraRotateOrder->setValue((int)eGeoRotateOrderYZX);
    EXPECT_EQ(eGeoRotateOrderZYX, effect->getTransformParams(frame, ViewSpec(0)).rotateOrder);
    EXPECT_NE(geometryOrder, effect->getTransformParams(frame, ViewSpec(0)).rotateOrder);
    const GeoPinCameraParams afterCameraOrder = effect->getCameraParams(frame, ViewSpec(0));
    ASSERT_TRUE(afterCameraOrder.cameraToWorld.has_value());
    double largest = 0.;
    for (std::size_t i = 0; i < before.cameraToWorld->size(); ++i) {
        largest = std::max(largest, std::fabs((*before.cameraToWorld)[i] - (*afterCameraOrder.cameraToWorld)[i]));
    }
    EXPECT_GT(largest, 1e-3);
}

// Six pins placed where the lens sees them, then dragged one at a time, in steps, to where a moved
// and zoomed camera sees them, each step solved and keyed the way the viewer tool's drag does it,
// from the camera the knobs held when the drag began. Part-dragged pins disagree, so the middle
// solves run the focal length to its bound; the bound has to stay about the lens, or the steps
// ratchet the camera far out and the last, consistent drag cannot bring it back.
TEST_F(GeoPinTest, CameraModeDraggedPinsSolveTheCamera)
{
    getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 1920, 1080, "geoPin1920x1080", 1.));
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobDoublePtr lensTranslate = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kSceneParamTranslate));
    KnobDoublePtr lensRotate = std::dynamic_pointer_cast<KnobDouble>(_camera->getKnobByName(kSceneParamRotate));
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    KnobBoolPtr solveFocal = std::dynamic_pointer_cast<KnobBool>(_pin->getKnobByName(kGeoPinParamSolveFocalLength));
    KnobDoublePtr cameraTranslate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraTranslate));
    KnobDoublePtr cameraRotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamCameraRotate));
    KnobDoublePtr focalLength = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamFocalLength));
    ASSERT_TRUE(lensTranslate && lensRotate && mode && solveFocal && cameraTranslate && cameraRotate && focalLength);
    const std::array<double, 3> startTranslate = { 2., 2., 6. };
    const std::array<double, 3> startRotate = { -17.6, 18.4, 0. };
    for (int d = 0; d < 3; ++d) {
        lensTranslate->setValue(startTranslate[d], ViewSpec::all(), d);
        lensRotate->setValue(startRotate[d], ViewSpec::all(), d);
    }
    mode->setValue((int)eGeoPinModeCamera);
    solveFocal->setValue(true);

    const double frame = 1.;
    GeoPinSetup setup;
    std::string error;
    ASSERT_TRUE(effect->getSetup(frame, ViewIdx(0), &setup, &error)) << error;
    ASSERT_EQ(eGeoPinModeCamera, setup.mode);
    const GeoPinCamera lens = setup.camera;
    const GeoTransformParams params = effect->getSurfaceParams(frame, ViewSpec(0));
    const double millimetres = effect->getMillimetresPerCameraUnit();

    const std::array<double, 3> targetTranslate = { 2.5, 1.6, 6.3 };
    const std::array<double, 3> targetRotate = { -14., 22., 4. };
    const std::optional<GeoMatrix4> targetWorldToCamera = geoMatrixInverse(geoComposeTransform(targetTranslate, targetRotate, { 1., 1., 1. }, { 0., 0., 0. }, eGeoRotateOrderXYZ));
    ASSERT_TRUE(targetWorldToCamera.has_value());
    GeoPinCamera target = lens;
    target.worldToCamera = *targetWorldToCamera;
    target.focalLength = lens.focalLength * 0.85;

    const std::array<std::array<double, 3>, 6> anchors = { {
        { 0.3, -0.3, 0.5 },
        { -0.25, 0.3, 0.5 },
        { 0.2, 0.5, -0.25 },
        { -0.1, 0.5, 0. },
        { 0.5, -0.3, -0.2 },
        { 0.5, 0.25, 0.3 },
    } };
    std::vector<GeoPinEntry> pins;
    std::vector<std::array<double, 2>> starts;
    std::vector<std::array<double, 2>> targets;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
        const std::optional<std::array<double, 2>> start = geoPinProject(lens, anchors[i]);
        const std::optional<std::array<double, 2>> end = geoPinProject(target, anchors[i]);
        ASSERT_TRUE(start.has_value() && end.has_value()) << "pin " << i;
        GeoPinEntry pin;
        pin.id = (int)i + 1;
        ASSERT_TRUE(GeoPinNode::pickSurface(setup, params, *start, &pin.primitive, &pin.uv)) << "pin " << i;
        const std::optional<std::array<double, 3>> anchor = GeoPinNode::anchorOf(*setup.surface, params, pin);
        ASSERT_TRUE(anchor.has_value()) << "pin " << i;
        for (int d = 0; d < 3; ++d) {
            ASSERT_NEAR(anchors[i][d], (*anchor)[d], 1e-6) << "pin " << i << " axis " << d;
        }
        pin.keys[frame] = *start;
        pins.push_back(pin);
        starts.push_back(*start);
        targets.push_back(*end);
    }

    const int steps = 6;
    GeoPinSolveResult result;
    for (std::size_t i = 0; i < pins.size(); ++i) {
        GeoPinSetup gesture = setup;
        gesture.camera = GeoPinNode::cameraOf(setup, effect->getCameraParams(frame, ViewSpec(0)));
        for (int step = 1; step <= steps; ++step) {
            const double a = double(step) / steps;
            pins[i].keys[frame] = { starts[i][0] + a * (targets[i][0] - starts[i][0]), starts[i][1] + a * (targets[i][1] - starts[i][1]) };
            std::vector<int> solvedIds;
            std::vector<int> goneIds;
            result = GeoPinNode::solvePins(gesture, params, false, true, pins, nullptr, &solvedIds, &goneIds);
            ASSERT_TRUE((result.status == GeoPinSolveStatus::eConverged) || (result.status == GeoPinSolveStatus::eIterationLimit))
                << "pin " << i << " step " << step;
            ASSERT_TRUE(effect->applyCamera(frame, gesture.toWorld, result)) << "pin " << i << " step " << step;
            EXPECT_LE(focalLength->getValueAtTime(frame, 0), 10. * lens.focalLength * millimetres * (1. + 1e-9)) << "pin " << i << " step " << step;
        }
        effect->setPins(pins);
    }

    EXPECT_EQ(GeoPinSolveStatus::eConverged, result.status);
    EXPECT_LT(result.rmsError, 0.05);
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(targetTranslate[d], cameraTranslate->getValueAtTime(frame, d), 5e-3) << "camera translate " << d;
        EXPECT_NEAR(targetRotate[d], cameraRotate->getValueAtTime(frame, d), 0.1) << "camera rotate " << d;
    }
    EXPECT_NEAR(0.85, focalLength->getValueAtTime(frame, 0) / (lens.focalLength * millimetres), 1e-3);
}

namespace {

void
keyVector(const KnobDoublePtr& knob,
          double frame,
          const std::array<double, 3>& values)
{
    for (int d = 0; d < 3; ++d) {
        knob->setValueAtTimeFromPlugin(frame, values[d], ViewSpec::all(), d);
    }
}

bool
primToWorldAt(const NodePtr& node,
              double frame,
              double framesPerSecond,
              const std::string& path,
              PXR_NS::GfMatrix4d* out,
              std::string* error)
{
    ScenePayload payload;
    if (node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, error) != EffectInstance::eRenderRoIRetCodeOk) {
        return false;
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), error);
    if (!lease.isValid()) {
        return false;
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        return false;
    }
    const PXR_NS::UsdGeomXformable prim(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    if (!prim) {
        *error = "no xformable prim at " + path;

        return false;
    }
    *out = prim.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(payload, frame, framesPerSecond)));

    return true;
}

} // namespace

// The knobs are keyed at different frames each, so the export has to follow each one's curve.
TEST_F(GeoPinTest, ExportTransformMatchesTheOutputGeometry)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamTranslate));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamRotate));
    KnobDoublePtr scale = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamScale));
    KnobDoublePtr uniformScale = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamUniformScale));
    KnobDoublePtr pivot = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamPivot));
    KnobChoicePtr rotateOrder = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamRotateOrder));
    KnobBoolPtr solveScale = std::dynamic_pointer_cast<KnobBool>(_pin->getKnobByName(kGeoPinParamSolveScale));
    ASSERT_TRUE(translate && rotate && scale && uniformScale && pivot && rotateOrder && solveScale);
    solveScale->setValue(true);
    rotateOrder->setValue((int)eGeoRotateOrderZXY);
    keyVector(translate, 1., { 0.4, -0.3, 0.6 });
    keyVector(translate, 5., { -0.2, 0.5, -0.4 });
    keyVector(rotate, 1., { 12., -18., 7. });
    keyVector(rotate, 3., { -4., 9., 22. });
    keyVector(rotate, 5., { 30., 2., -11. });
    uniformScale->setValueAtTimeFromPlugin(1., 0.8, ViewSpec::all(), 0);
    uniformScale->setValueAtTimeFromPlugin(5., 1.3, ViewSpec::all(), 0);
    for (int d = 0; d < 3; ++d) {
        scale->setValue(1. + 0.25 * d, ViewSpec::all(), d);
        pivot->setValue(0.1 * (d + 1), ViewSpec::all(), d);
    }

    NodePtr exported;
    std::string error;
    ASSERT_TRUE(effect->exportTransform(&exported, &error)) << error;
    ASSERT_TRUE(bool(exported));
    _nodes.push_back(exported);
    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOTRANSFORM), exported->getPluginID());
    EXPECT_TRUE(exported->getInput(0) == _cube);

    KnobDoublePtr exportedRotate = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(kGeoTransformParamRotate));
    KnobDoublePtr exportedScale = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(kGeoTransformParamScale));
    KnobChoicePtr exportedOrder = std::dynamic_pointer_cast<KnobChoice>(exported->getKnobByName(kGeoTransformParamRotateOrder));
    ASSERT_TRUE(exportedRotate && exportedScale && exportedOrder);
    EXPECT_EQ(3, exportedRotate->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_EQ(0, exportedScale->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_EQ((int)eGeoRotateOrderZXY, exportedOrder->getValue());

    for (double frame : { 1., 2., 3., 4.5, 5., 8. }) {
        const GeoDetailConstPtr expected = cook(_pin, frame);
        const GeoDetailConstPtr actual = cook(exported, frame);
        ASSERT_TRUE(expected && actual);
        ASSERT_EQ(expected->pointCount(), actual->pointCount());
        for (GeoIndex i = 0; i < expected->pointCount(); ++i) {
            const std::array<double, 3> e = expected->pointPosition(expected->pointMap().offsetFromIndex(i));
            const std::array<double, 3> a = actual->pointPosition(actual->pointMap().offsetFromIndex(i));
            for (int d = 0; d < 3; ++d) {
                EXPECT_NEAR(e[d], a[d], 1e-9) << "point " << i << " axis " << d << " at frame " << frame;
            }
        }
    }
}

TEST_F(GeoPinTest, ExportTransformWithoutKeysIsStatic)
{
    makeSetup(true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamTranslate));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamRotate));
    ASSERT_TRUE(translate && rotate);
    for (int d = 0; d < 3; ++d) {
        translate->setValue(0.3 - 0.2 * d, ViewSpec::all(), d);
        rotate->setValue(5. + 10. * d, ViewSpec::all(), d);
    }

    NodePtr exported;
    std::string error;
    ASSERT_TRUE(effect->exportTransform(&exported, &error)) << error;
    ASSERT_TRUE(bool(exported));
    _nodes.push_back(exported);
    KnobDoublePtr exportedTranslate = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(kGeoTransformParamTranslate));
    ASSERT_TRUE(bool(exportedTranslate));
    for (int d = 0; d < 3; ++d) {
        EXPECT_EQ(0, exportedTranslate->getKeyFramesCount(ViewSpec(0), d));
        EXPECT_DOUBLE_EQ(translate->getValue(d), exportedTranslate->getValue(d));
    }
    const GeoDetailConstPtr expected = cook(_pin, 1.);
    const GeoDetailConstPtr actual = cook(exported, 1.);
    ASSERT_TRUE(expected && actual);
    ASSERT_EQ(expected->pointCount(), actual->pointCount());
    for (GeoIndex i = 0; i < expected->pointCount(); ++i) {
        const std::array<double, 3> e = expected->pointPosition(expected->pointMap().offsetFromIndex(i));
        const std::array<double, 3> a = actual->pointPosition(actual->pointMap().offsetFromIndex(i));
        for (int d = 0; d < 3; ++d) {
            EXPECT_NEAR(e[d], a[d], 1e-9) << "point " << i << " axis " << d;
        }
    }

    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamMode));
    ASSERT_TRUE(bool(mode));
    mode->setValue((int)eGeoPinModeCamera);
    const std::size_t nodesBefore = _pin->getGroup()->getNodes().size();
    NodePtr refused;
    EXPECT_FALSE(effect->exportTransform(&refused, &error));
    EXPECT_FALSE(bool(refused));
    EXPECT_EQ(nodesBefore, _pin->getGroup()->getNodes().size());
}

// The Source prim already has its own transform, so the exported op has to act under it as GeoPin's does.
TEST_F(GeoPinTest, ExportTransformMatchesTheOutputPrim)
{
    NodePtr xform = make(PLUGINID_NATRON_USDXFORMPRIM);
    ASSERT_TRUE(bool(xform));
    KnobStringPtr xformPath = std::dynamic_pointer_cast<KnobString>(xform->getKnobByName(kSceneParamPrimPath));
    KnobDoublePtr xformTranslate = std::dynamic_pointer_cast<KnobDouble>(xform->getKnobByName(kSceneParamTranslate));
    KnobDoublePtr xformRotate = std::dynamic_pointer_cast<KnobDouble>(xform->getKnobByName(kSceneParamRotate));
    ASSERT_TRUE(xformPath && xformTranslate && xformRotate);
    xformPath->setValue(std::string("/Thing"));
    for (int d = 0; d < 3; ++d) {
        xformTranslate->setValue(1. + d, ViewSpec::all(), d);
        xformRotate->setValue(15. * (d + 1), ViewSpec::all(), d);
    }
    _pin = make(PLUGINID_NATRON_GEOPIN);
    ASSERT_TRUE(bool(_pin));
    connectNodes(xform, _pin, kGeoPinInputSource, true);
    _camera = make(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(_camera));
    connectNodes(_camera, _pin, kGeoPinInputCamera, true);
    GeoPinNode* effect = effectOf(_pin);
    ASSERT_TRUE(effect != NULL);

    KnobStringPtr primPath = std::dynamic_pointer_cast<KnobString>(_pin->getKnobByName(kGeoPinParamPrimPath));
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamTranslate));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamRotate));
    KnobDoublePtr scale = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamScale));
    KnobDoublePtr uniformScale = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamUniformScale));
    KnobDoublePtr pivot = std::dynamic_pointer_cast<KnobDouble>(_pin->getKnobByName(kGeoPinParamPivot));
    KnobChoicePtr rotateOrder = std::dynamic_pointer_cast<KnobChoice>(_pin->getKnobByName(kGeoPinParamRotateOrder));
    ASSERT_TRUE(primPath && translate && rotate && scale && uniformScale && pivot && rotateOrder);

    NodePtr exported;
    std::string error;
    EXPECT_FALSE(effect->exportTransform(&exported, &error));
    EXPECT_FALSE(bool(exported));

    primPath->setValue(std::string("/Thing"));
    rotateOrder->setValue((int)eGeoRotateOrderYZX);
    keyVector(translate, 1., { 0.4, -0.3, 0.6 });
    keyVector(translate, 6., { -0.7, 0.2, 1.1 });
    keyVector(rotate, 1., { 12., -18., 7. });
    keyVector(rotate, 6., { -20., 35., 4. });
    keyVector(scale, 1., { 1.3, 0.8, 1.1 });
    keyVector(scale, 6., { 0.9, 1.4, 0.6 });
    uniformScale->setValueAtTimeFromPlugin(1., 1.2, ViewSpec::all(), 0);
    uniformScale->setValueAtTimeFromPlugin(6., 0.7, ViewSpec::all(), 0);
    for (int d = 0; d < 3; ++d) {
        pivot->setValue(0.5 - 0.3 * d, ViewSpec::all(), d);
    }

    ASSERT_TRUE(effect->exportTransform(&exported, &error)) << error;
    ASSERT_TRUE(bool(exported));
    _nodes.push_back(exported);
    EXPECT_EQ(std::string(PLUGINID_NATRON_USDEDITTRANSFORM), exported->getPluginID());
    EXPECT_TRUE(exported->getInput(0) == xform);
    KnobStringPtr pattern = std::dynamic_pointer_cast<KnobString>(exported->getKnobByName(kUSDEditTransformParamPrimPattern));
    KnobDoublePtr exportedTranslate = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(kSceneParamTranslate));
    KnobDoublePtr exportedScale = std::dynamic_pointer_cast<KnobDouble>(exported->getKnobByName(kSceneParamScale));
    ASSERT_TRUE(pattern && exportedTranslate && exportedScale);
    EXPECT_EQ(std::string("/Thing"), pattern->getValue());
    EXPECT_EQ(2, exportedTranslate->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_EQ(2, exportedScale->getKeyFramesCount(ViewSpec(0), 1));

    const double framesPerSecond = getApp()->getProjectFrameRate();
    for (double frame : { 1., 2.5, 4., 6. }) {
        PXR_NS::GfMatrix4d expected;
        PXR_NS::GfMatrix4d actual;
        ASSERT_TRUE(primToWorldAt(_pin, frame, framesPerSecond, "/Thing", &expected, &error)) << error;
        ASSERT_TRUE(primToWorldAt(exported, frame, framesPerSecond, "/Thing", &actual, &error)) << error;
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(expected[r][c], actual[r][c], 1e-9) << "frame " << frame << " element " << r << "," << c;
            }
        }
    }
}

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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDConstraint.h"
#include "Engine/Nodes/Scene/USDCube.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDInline.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
KnobDouble*
getDoubleKnob(const NodePtr& node,
              const char* name)
{
    return dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
}

KnobBool*
getBoolKnob(const NodePtr& node,
            const char* name)
{
    return dynamic_cast<KnobBool*>(node->getKnobByName(name).get());
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = getBoolKnob(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setChoice(const NodePtr& node,
          const char* name,
          const char* id)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValueFromID(id, 0);
}

std::string
getMessage(const NodePtr& node,
           int* type)
{
    *type = -1;
    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    QString message;
    node->getPersistentMessage(&message, type, false);

    return message.toStdString();
}

PXR_NS::GfMatrix4d
worldMatrix(const PXR_NS::UsdStageRefPtr& stage,
            const char* path,
            double timeCode)
{
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    EXPECT_TRUE(bool(xformable)) << path;
    if (!xformable) {
        return PXR_NS::GfMatrix4d(1.);
    }

    return xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(timeCode));
}

void
expectNear(const PXR_NS::GfVec3d& expected,
           const PXR_NS::GfVec3d& actual)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-6) << "component " << i;
    }
}

// The rows of the matrix's upper 3x3 block: its rotation, scale and shear.
void
expectSameBasis(const PXR_NS::GfMatrix4d& expected,
                const PXR_NS::GfMatrix4d& actual)
{
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            EXPECT_NEAR(expected[row][column], actual[row][column], 1e-6) << "row " << row << " column " << column;
        }
    }
}
} // anonymous namespace

class USDConstraintTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluateStatus(const NodePtr& node,
                                                           ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    static ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    /**
     * @brief /World holding /World/Cube, moved by 2 along Y and turned 45 degrees about Y, and
     * /World/Rig, moved along X by keyframes from 0 at frame 1 to 19 at frame 20; and a
     * USDConstraint reading them that constrains /World/Cube to /World/Rig.
     **/
    void buildGraph()
    {
        _world = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        _cube = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCUBE));
        _rig = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
        ASSERT_TRUE(_world && _cube && _rig && _constraint);
        setString(_world, kSceneParamPrimPath, "/World");
        setString(_cube, kSceneParamPrimPath, "/Cube");
        setString(_rig, kSceneParamPrimPath, "/Rig");
        KnobDouble* cubeTranslate = getDoubleKnob(_cube, kSceneParamTranslate);
        KnobDouble* cubeRotate = getDoubleKnob(_cube, kSceneParamRotate);
        _rigTranslate = getDoubleKnob(_rig, kSceneParamTranslate);
        ASSERT_TRUE(cubeTranslate != NULL);
        ASSERT_TRUE(cubeRotate != NULL);
        ASSERT_TRUE(_rigTranslate != NULL);
        cubeTranslate->setValue(2., ViewSpec::all(), 1);
        cubeRotate->setValue(45., ViewSpec::all(), 1);
        _rigTranslate->setValueAtTime(1., 0., ViewSpec::all(), 0);
        _rigTranslate->setValueAtTime(20., 19., ViewSpec::all(), 0);
        ASSERT_TRUE(_world->connectInput(_cube, 0));
        ASSERT_TRUE(_world->connectInput(_rig, 1));
        ASSERT_TRUE(_constraint->connectInput(_world, kUSDConstraintInputScene));
        setString(_constraint, kUSDConstraintParamPrimPattern, "/World/Cube");
        setString(_constraint, kUSDConstraintParamTargetPrim, "/World/Rig");
    }

    std::string opName() const
    {
        return "xformOp:transform:" + _constraint->getScriptName_mt_safe();
    }

    PXR_NS::GfVec3d rigAt(double frame) const
    {
        return PXR_NS::GfVec3d(_rigTranslate->getValueAtTime(frame, 0), 0., 0.);
    }

    NodePtr _world, _cube, _rig, _constraint;
    KnobDouble* _rigTranslate = NULL;
};

TEST_F(USDConstraintTest, TheCubeFollowsTheAnimatedTarget)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamMaintainOffset, false);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));

    PXR_NS::VtTokenArray order;
    ASSERT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cube"))).GetXformOpOrderAttr().Get(&order));
    ASSERT_GE(order.size(), (std::size_t)2);
    EXPECT_NE(PXR_NS::UsdGeomXformOpTypes->resetXformStack, order[0]);
    EXPECT_EQ(PXR_NS::TfToken(opName()), order[order.size() - 1]);

    for (double frame : { 1., 10., 20. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d cube = worldMatrix(stage, "/World/Cube", frame);
        expectNear(rigAt(frame), cube.ExtractTranslation());
        // The target is not turned, so neither is the cube.
        expectSameBasis(PXR_NS::GfMatrix4d(1.), cube);
    }
}

TEST_F(USDConstraintTest, PositionOnlyKeepsTheCubesRotation)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamMaintainOffset, false);
    setBool(_constraint, kUSDConstraintParamRotation, false);
    setBool(_constraint, kUSDConstraintParamScale, false);
    setBool(_constraint, kUSDConstraintParamShear, false);

    PXR_NS::UsdStageRefPtr source = SceneOps::compose(evaluate(_world));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfMatrix4d sourceCube = worldMatrix(source, "/World/Cube", 1.);
    // The cube's own turn is not the identity, so keeping it is observable.
    EXPECT_GT(std::abs(sourceCube[0][2]), 0.5);
    for (double frame : { 1., 10., 20. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d cube = worldMatrix(stage, "/World/Cube", frame);
        expectNear(rigAt(frame), cube.ExtractTranslation());
        expectSameBasis(sourceCube, cube);
    }
}

TEST_F(USDConstraintTest, MaintainOffsetHoldsTheReferenceFrameOffset)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamMaintainOffset, true);
    KnobDouble* referenceFrame = getDoubleKnob(_constraint, kUSDConstraintParamReferenceFrame);
    ASSERT_TRUE(referenceFrame != NULL);
    referenceFrame->setValue(1.);

    PXR_NS::UsdStageRefPtr source = SceneOps::compose(evaluate(_world));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfMatrix4d sourceCube = worldMatrix(source, "/World/Cube", 1.);
    for (double frame : { 1., 10., 20. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d cube = worldMatrix(stage, "/World/Cube", frame);
        // At Reference Frame the cube stays where it is, then moves as the target moves.
        expectNear(sourceCube.ExtractTranslation() + rigAt(frame) - rigAt(1.), cube.ExtractTranslation());
        expectSameBasis(sourceCube, cube);
    }
}

TEST_F(USDConstraintTest, ARelativeOffsetLagsBehindTheTarget)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamMaintainOffset, false);
    setBool(_constraint, kUSDConstraintParamRelativeOffset, true);
    setChoice(_constraint, kUSDConstraintParamOffsetMethod, "byFrame");
    KnobDouble* offsetFrame = getDoubleKnob(_constraint, kUSDConstraintParamOffsetFrame);
    ASSERT_TRUE(offsetFrame != NULL);
    offsetFrame->setValue(-5.);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    for (double frame : { 10., 20. }) {
        SCOPED_TRACE(frame);
        expectNear(rigAt(frame - 5.), worldMatrix(stage, "/World/Cube", frame).ExtractTranslation());
    }
}

TEST_F(USDConstraintTest, AStaticTargetAuthorsADefaultAndNoTimeSamples)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamMaintainOffset, false);
    _rigTranslate->removeAnimation(ViewSpec::all(), 0);
    _rigTranslate->setValue(3., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute op = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cube")).GetAttribute(PXR_NS::TfToken(opName()));
    ASSERT_TRUE(bool(op));
    EXPECT_TRUE(op.HasAuthoredValue());
    EXPECT_EQ((std::size_t)0, op.GetNumTimeSamples());
    expectNear(PXR_NS::GfVec3d(3., 0., 0.), worldMatrix(stage, "/World/Cube", 1.).ExtractTranslation());
}

TEST_F(USDConstraintTest, AMissingTargetPassesTheSceneThroughWithAWarning)
{
    buildGraph();
    setString(_constraint, kUSDConstraintParamTargetPrim, "/World/Missing");

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    int type = -1;
    const std::string message = getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, message.find("/World/Missing")) << message;
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cube")).HasAttribute(PXR_NS::TfToken(opName())));
}

TEST_F(USDConstraintTest, ATargetUnderAMatchedPrimIsAnError)
{
    buildGraph();
    setString(_constraint, kUSDConstraintParamPrimPattern, "/World");

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateStatus(_constraint, &payload));
    int type = -1;
    const std::string message = getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(std::string::npos, message.find("/World/Rig")) << message;
    EXPECT_NE(std::string::npos, message.find("/World ")) << message;
}

TEST_F(USDConstraintTest, SecondInputReadsTheTargetInputsStage)
{
    NodePtr cube = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCUBE));
    NodePtr rig = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
    ASSERT_TRUE(cube && rig && _constraint);
    setString(cube, kSceneParamPrimPath, "/Cube");
    setString(rig, kSceneParamPrimPath, "/Rig");
    _rigTranslate = getDoubleKnob(rig, kSceneParamTranslate);
    ASSERT_TRUE(_rigTranslate != NULL);
    _rigTranslate->setValue(7., ViewSpec::all(), 2);
    ASSERT_TRUE(_constraint->connectInput(cube, kUSDConstraintInputScene));
    setString(_constraint, kUSDConstraintParamPrimPattern, "/Cube");
    setString(_constraint, kUSDConstraintParamTargetPrim, "/Rig");
    setChoice(_constraint, kUSDConstraintParamTargetSource, "secondInput");
    setBool(_constraint, kUSDConstraintParamMaintainOffset, false);

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateStatus(_constraint, &payload));
    int type = -1;
    EXPECT_EQ(std::string("Target Source is Second Input but the Target input is not connected"), getMessage(_constraint, &type));

    ASSERT_TRUE(_constraint->connectInput(rig, kUSDConstraintInputTarget));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));
    // The target is not merged into the output.
    EXPECT_FALSE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/Rig"))));
    expectNear(PXR_NS::GfVec3d(0., 0., 7.), worldMatrix(stage, "/Cube", 1.).ExtractTranslation());
}

TEST_F(USDConstraintTest, HideTargetMakesTheTargetInvisible)
{
    buildGraph();
    setBool(_constraint, kUSDConstraintParamHideTarget, true);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomImageable rig(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Rig")));
    ASSERT_TRUE(bool(rig));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, rig.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));

    setBool(_constraint, kUSDConstraintParamHideTarget, false);
    stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomImageable shown(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Rig")));
    ASSERT_TRUE(bool(shown));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, shown.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
}

TEST_F(USDConstraintTest, HideTargetLeavesTheFirstInputAloneWithSecondInput)
{
    buildGraph();
    // The Target input holds a prim at the same path as the first input's /World/Rig.
    NodePtr otherWorld = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    NodePtr otherRig = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(otherWorld && otherRig);
    setString(otherWorld, kSceneParamPrimPath, "/World");
    setString(otherRig, kSceneParamPrimPath, "/Rig");
    ASSERT_TRUE(otherWorld->connectInput(otherRig, 0));
    ASSERT_TRUE(_constraint->connectInput(otherWorld, kUSDConstraintInputTarget));
    setChoice(_constraint, kUSDConstraintParamTargetSource, "secondInput");
    setBool(_constraint, kUSDConstraintParamHideTarget, true);

    ScenePayload payload = evaluate(_constraint);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomImageable rig(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Rig")));
    ASSERT_TRUE(bool(rig));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, rig.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
}

TEST_F(USDConstraintTest, EditingTypeResetsMaintainOffsetToTheTypesDefault)
{
    _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
    ASSERT_TRUE(bool(_constraint));
    KnobBool* maintainOffset = getBoolKnob(_constraint, kUSDConstraintParamMaintainOffset);
    ASSERT_TRUE(maintainOffset != NULL);
    EXPECT_TRUE(maintainOffset->getValue());

    setChoice(_constraint, kUSDConstraintParamType, "followPath");
    EXPECT_FALSE(maintainOffset->getValue());
    setChoice(_constraint, kUSDConstraintParamType, "parent");
    EXPECT_TRUE(maintainOffset->getValue());
}

TEST_F(USDConstraintTest, ALoadedProjectKeepsItsSavedMaintainOffset)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
    ASSERT_TRUE(bool(_constraint));
    setChoice(_constraint, kUSDConstraintParamType, "followPath");
    setBool(_constraint, kUSDConstraintParamMaintainOffset, true);
    const std::string name = _constraint->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("constraint.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    _constraint.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(loaded != nullptr);
    KnobChoice* type = dynamic_cast<KnobChoice*>(loaded->getKnobByName(kUSDConstraintParamType).get());
    ASSERT_TRUE(type != NULL);
    EXPECT_EQ(std::string("followPath"), type->getActiveEntry().id);
    KnobBool* maintainOffset = getBoolKnob(loaded, kUSDConstraintParamMaintainOffset);
    ASSERT_TRUE(maintainOffset != NULL);
    EXPECT_TRUE(maintainOffset->getValue());
}

class USDConstraintAimTest
    : public USDConstraintTest {
protected:
    NodePtr makePrim(const char* id,
                     const char* path)
    {
        NodePtr node = createNode(QString::fromUtf8(id));
        EXPECT_TRUE(bool(node)) << id;
        if (node) {
            setString(node, kSceneParamPrimPath, path);
        }

        return node;
    }

    static void setVector(const NodePtr& node,
                          const char* name,
                          double x,
                          double y,
                          double z)
    {
        KnobDouble* knob = getDoubleKnob(node, name);

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
        knob->setValue(z, ViewSpec::all(), 2);
    }

    /// /World holding the given prims, aimed at by an Aim USDConstraint matching /World/Cam.
    void buildAim(const NodePtr& source,
                  const std::vector<NodePtr>& others)
    {
        _world = makePrim(PLUGINID_NATRON_USDXFORMPRIM, "/World");
        _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
        ASSERT_TRUE(_world && _constraint && source);
        int input = 0;
        ASSERT_TRUE(_world->connectInput(source, input++));
        for (const NodePtr& node : others) {
            ASSERT_TRUE(_world->connectInput(node, input++));
        }
        ASSERT_TRUE(_constraint->connectInput(_world, kUSDConstraintInputScene));
        setChoice(_constraint, kUSDConstraintParamType, "aim");
        setString(_constraint, kUSDConstraintParamPrimPattern, "/World/Cam");
    }

    static PXR_NS::GfVec3d axisInWorld(const PXR_NS::GfMatrix4d& world,
                                       const PXR_NS::GfVec3d& axis)
    {
        return world.TransformDir(axis).GetNormalized();
    }
};

TEST_F(USDConstraintAimTest, ACameraKeepsAnAnimatedSphereOnItsNegativeZAxis)
{
    NodePtr camera = makePrim(PLUGINID_NATRON_USDCAMERA, "/Cam");
    NodePtr ball = makePrim(PLUGINID_NATRON_USDSPHERE, "/Ball");
    ASSERT_TRUE(camera && ball);
    setVector(camera, kSceneParamTranslate, 0., 1., 0.);
    KnobDouble* ballTranslate = getDoubleKnob(ball, kSceneParamTranslate);
    ASSERT_TRUE(ballTranslate != NULL);
    ballTranslate->setValueAtTime(1., 10., ViewSpec::all(), 0);
    ballTranslate->setValueAtTime(20., -10., ViewSpec::all(), 0);
    ballTranslate->setValue(3., ViewSpec::all(), 1);
    ballTranslate->setValue(-10., ViewSpec::all(), 2);
    buildAim(camera, { ball });
    setString(_constraint, kUSDConstraintParamTargetPrim, "/World/Ball");

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));
    for (double frame : { 1., 7., 13., 20. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d cam = worldMatrix(stage, "/World/Cam", frame);
        const PXR_NS::GfVec3d toBall = (worldMatrix(stage, "/World/Ball", frame).ExtractTranslation() - cam.ExtractTranslation()).GetNormalized();
        expectNear(toBall, axisInWorld(cam, PXR_NS::GfVec3d(0., 0., -1.)));
        expectNear(PXR_NS::GfVec3d(0., 1., 0.), cam.ExtractTranslation());
    }
}

TEST_F(USDConstraintAimTest, AFromPrimitiveUpKeepsTheLightsYTowardsTheUpPrim)
{
    NodePtr light = makePrim(PLUGINID_NATRON_USDLIGHT, "/Cam");
    NodePtr ball = makePrim(PLUGINID_NATRON_USDSPHERE, "/Ball");
    NodePtr upPrim = makePrim(PLUGINID_NATRON_USDXFORMPRIM, "/Up");
    ASSERT_TRUE(light && ball && upPrim);
    setVector(ball, kSceneParamTranslate, 0., 0., -10.);
    setVector(upPrim, kSceneParamTranslate, 5., 5., 0.);
    buildAim(light, { ball, upPrim });
    setString(_constraint, kUSDConstraintParamTargetPrim, "/World/Ball");
    setChoice(_constraint, kUSDConstraintParamUpVectorMode, "fromPrimitive");
    setString(_constraint, kUSDConstraintParamUpPrim, "/World/Up");

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfMatrix4d lightWorld = worldMatrix(stage, "/World/Cam", 1.);
    expectNear(PXR_NS::GfVec3d(0., 0., -1.), axisInWorld(lightWorld, PXR_NS::GfVec3d(0., 0., -1.)));
    expectNear(PXR_NS::GfVec3d(5., 5., 0.).GetNormalized(), axisInWorld(lightWorld, PXR_NS::GfVec3d(0., 1., 0.)));
}

TEST_F(USDConstraintAimTest, AnAnimatedTargetPositionAuthorsTimeSamples)
{
    NodePtr camera = makePrim(PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(camera != nullptr);
    buildAim(camera, {});
    setChoice(_constraint, kUSDConstraintParamTargetSource, "position");
    KnobDouble* position = getDoubleKnob(_constraint, kUSDConstraintParamTargetPosition);
    ASSERT_TRUE(position != NULL);
    position->setValueAtTime(1., 10., ViewSpec::all(), 0);
    position->setValueAtTime(20., -10., ViewSpec::all(), 0);
    position->setValue(-10., ViewSpec::all(), 2);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));
    const PXR_NS::UsdAttribute op = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam")).GetAttribute(PXR_NS::TfToken(opName()));
    ASSERT_TRUE(bool(op));
    EXPECT_GT(op.GetNumTimeSamples(), (std::size_t)1);
    for (double frame : { 1., 10., 20. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d point(position->getValueAtTime(frame, 0), 0., -10.);
        expectNear(point.GetNormalized(), axisInWorld(worldMatrix(stage, "/World/Cam", frame), PXR_NS::GfVec3d(0., 0., -1.)));
    }
}

TEST_F(USDConstraintAimTest, ADegenerateFrameWarnsAndKeepsThePriorOrientation)
{
    NodePtr camera = makePrim(PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(camera != nullptr);
    buildAim(camera, {});
    setChoice(_constraint, kUSDConstraintParamTargetSource, "position");
    KnobDouble* position = getDoubleKnob(_constraint, kUSDConstraintParamTargetPosition);
    ASSERT_TRUE(position != NULL);
    // The camera is at the origin, so frame 2 puts the target on it.
    position->setValueAtTime(1., 5., ViewSpec::all(), 0);
    position->setValueAtTime(2., 0., ViewSpec::all(), 0);
    position->setValueAtTime(3., -5., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(stage));
    int type = -1;
    const std::string message = getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, message.find("/World/Cam")) << message;
    EXPECT_NE(std::string::npos, message.find("frames 2 (")) << message;
    expectNear(PXR_NS::GfVec3d(1., 0., 0.), axisInWorld(worldMatrix(stage, "/World/Cam", 1.), PXR_NS::GfVec3d(0., 0., -1.)));
    expectSameBasis(worldMatrix(stage, "/World/Cam", 1.), worldMatrix(stage, "/World/Cam", 2.));
    expectNear(PXR_NS::GfVec3d(-1., 0., 0.), axisInWorld(worldMatrix(stage, "/World/Cam", 3.), PXR_NS::GfVec3d(0., 0., -1.)));
}

TEST_F(USDConstraintAimTest, ParallelLookAxesAreAnError)
{
    NodePtr camera = makePrim(PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(camera != nullptr);
    buildAim(camera, {});
    setChoice(_constraint, kUSDConstraintParamTargetSource, "position");
    setChoice(_constraint, kUSDConstraintParamLookUpAxis, "positiveZ");

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateStatus(_constraint, &payload));
    int type = -1;
    getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
}

TEST_F(USDConstraintAimTest, TargetSourcePositionIsAnErrorForParent)
{
    NodePtr camera = makePrim(PLUGINID_NATRON_USDCAMERA, "/Cam");
    ASSERT_TRUE(camera != nullptr);
    buildAim(camera, {});
    setChoice(_constraint, kUSDConstraintParamType, "parent");
    setChoice(_constraint, kUSDConstraintParamTargetSource, "position");

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateStatus(_constraint, &payload));
    int type = -1;
    getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
}

class USDConstraintFollowTest
    : public USDConstraintTest {
protected:
    /// A linear curve /Path from the origin to (10, 0, 0), a NurbsCurves prim /Nurbs and a cube /Card
    /// with the given transform lines, and a Follow Path USDConstraint on /Card with Position keyed 0
    /// at frame 1 to 1 at frame 25.
    void buildFollow(const std::string& cardTransform)
    {
        _inline = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));
        _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
        ASSERT_TRUE(_inline && _constraint);
        KnobString* source = dynamic_cast<KnobString*>(_inline->getKnobByName(kUSDInlineParamUSDSource).get());
        ASSERT_TRUE(source != NULL);
        source->setValue("#usda 1.0\n"
                         "def BasisCurves \"Path\" {\n"
                         "    uniform token type = \"linear\"\n"
                         "    int[] curveVertexCounts = [2]\n"
                         "    point3f[] points = [(0, 0, 0), (10, 0, 0)]\n"
                         "}\n"
                         "def NurbsCurves \"Nurbs\" {\n"
                         "}\n"
                         "def Cube \"Card\" {\n"
                         + cardTransform + "}\n");
        ASSERT_TRUE(_constraint->connectInput(_inline, kUSDConstraintInputScene));
        setChoice(_constraint, kUSDConstraintParamType, "followPath");
        setBool(_constraint, kUSDConstraintParamMaintainOffset, false);
        setString(_constraint, kUSDConstraintParamPrimPattern, "/Card");
        setString(_constraint, kUSDConstraintParamTargetPrim, "/Path");
        KnobDouble* position = getDoubleKnob(_constraint, kUSDConstraintParamPathPosition);
        ASSERT_TRUE(position != NULL);
        position->setValueAtTime(1., 0., ViewSpec::all(), 0);
        position->setValueAtTime(25., 1., ViewSpec::all(), 0);
    }

    PXR_NS::UsdStageRefPtr composeOutput()
    {
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_constraint));
        EXPECT_TRUE(bool(stage));

        return stage;
    }

    NodePtr _inline, _constraint;
};

TEST_F(USDConstraintFollowTest, ACardSitsAtTheStartMiddleAndEndOfTheCurve)
{
    buildFollow("");
    PXR_NS::UsdStageRefPtr stage = composeOutput();
    ASSERT_TRUE(bool(stage));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));

    expectNear(PXR_NS::GfVec3d(0., 0., 0.), worldMatrix(stage, "/Card", 1.).ExtractTranslation());
    expectNear(PXR_NS::GfVec3d(5., 0., 0.), worldMatrix(stage, "/Card", 13.).ExtractTranslation());
    expectNear(PXR_NS::GfVec3d(10., 0., 0.), worldMatrix(stage, "/Card", 25.).ExtractTranslation());
}

TEST_F(USDConstraintFollowTest, AlongPathPointsNegativeZAlongTheTangent)
{
    buildFollow("");
    PXR_NS::UsdStageRefPtr stage = composeOutput();
    ASSERT_TRUE(bool(stage));

    for (double frame : { 1., 13., 25. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d card = worldMatrix(stage, "/Card", frame);
        expectNear(PXR_NS::GfVec3d(1., 0., 0.), card.TransformDir(PXR_NS::GfVec3d(0., 0., -1.)).GetNormalized());
        expectNear(PXR_NS::GfVec3d(0., 1., 0.), card.TransformDir(PXR_NS::GfVec3d(0., 1., 0.)).GetNormalized());
    }
}

TEST_F(USDConstraintFollowTest, RollBanksTheCardAboutItsDirectionOfTravel)
{
    buildFollow("");
    KnobDouble* roll = getDoubleKnob(_constraint, kUSDConstraintParamRoll);
    ASSERT_TRUE(roll != NULL);
    roll->setValue(30., ViewSpec::all(), 0);
    PXR_NS::UsdStageRefPtr stage = composeOutput();
    ASSERT_TRUE(bool(stage));

    const PXR_NS::GfMatrix4d card = worldMatrix(stage, "/Card", 13.);
    expectNear(PXR_NS::GfVec3d(1., 0., 0.), card.TransformDir(PXR_NS::GfVec3d(0., 0., -1.)).GetNormalized());
    const double banked = card.TransformDir(PXR_NS::GfVec3d(0., 1., 0.)).GetNormalized() * PXR_NS::GfVec3d(0., 1., 0.);
    EXPECT_NEAR(std::cos(30. * M_PI / 180.), banked, 1e-6);
}

TEST_F(USDConstraintFollowTest, LookAtModeNoneKeepsTheCardsRotation)
{
    buildFollow("    double3 xformOp:rotateXYZ = (0, 45, 0)\n    uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n");
    setChoice(_constraint, kUSDConstraintParamLookAtMode, "none");
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_inline));
    PXR_NS::UsdStageRefPtr stage = composeOutput();
    ASSERT_TRUE(bool(input) && bool(stage));

    const PXR_NS::GfMatrix4d original = worldMatrix(input, "/Card", 1.);
    for (double frame : { 1., 13., 25. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfMatrix4d card = worldMatrix(stage, "/Card", frame);
        expectSameBasis(original, card);
        EXPECT_NEAR(10. * (frame - 1.) / 24., card.ExtractTranslation()[0], 1e-6);
    }
}

TEST_F(USDConstraintFollowTest, MaintainOffsetKeepsTheReferenceFrameOffset)
{
    buildFollow("    double3 xformOp:translate = (0, 2, 0)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n");
    setChoice(_constraint, kUSDConstraintParamLookAtMode, "none");
    setBool(_constraint, kUSDConstraintParamMaintainOffset, true);
    KnobDouble* reference = getDoubleKnob(_constraint, kUSDConstraintParamReferenceFrame);
    ASSERT_TRUE(reference != NULL);
    reference->setValue(1., ViewSpec::all(), 0);
    PXR_NS::UsdStageRefPtr stage = composeOutput();
    ASSERT_TRUE(bool(stage));

    expectNear(PXR_NS::GfVec3d(0., 2., 0.), worldMatrix(stage, "/Card", 1.).ExtractTranslation());
    expectNear(PXR_NS::GfVec3d(5., 2., 0.), worldMatrix(stage, "/Card", 13.).ExtractTranslation());
    expectNear(PXR_NS::GfVec3d(10., 2., 0.), worldMatrix(stage, "/Card", 25.).ExtractTranslation());
}

TEST_F(USDConstraintFollowTest, ANurbsCurvesTargetIsAnError)
{
    buildFollow("");
    setString(_constraint, kUSDConstraintParamTargetPrim, "/Nurbs");

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateStatus(_constraint, &payload));
    int type = -1;
    const std::string message = getMessage(_constraint, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(std::string::npos, message.find("NurbsCurves")) << message;
}

/**
 * @brief /World, moved along Z, holding /World/Cam, moved and turned, with /World/Cam/Child under
 * it, and the target /World/Ball; a USDEditTransform appending Translate (2, 0, 0) on /World/Cam,
 * and after it an Aim USDConstraint on /World/Cam looking at /World/Ball.
 **/
class USDConstraintUpstreamEditTest
    : public USDConstraintTest {
protected:
    void build(const std::string& camScale)
    {
        _inline = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));
        _edit = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        _constraint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONSTRAINT));
        ASSERT_TRUE(_inline && _edit && _constraint);
        KnobString* source = dynamic_cast<KnobString*>(_inline->getKnobByName(kUSDInlineParamUSDSource).get());
        ASSERT_TRUE(source != NULL);
        std::string camOps = "        double3 xformOp:translate = (0, 1, 0)\n"
                             "        double3 xformOp:rotateXYZ = (0, 30, 0)\n";
        if (camScale.empty()) {
            camOps += "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n";
        } else {
            camOps += "        double3 xformOp:scale = " + camScale + "\n";
            camOps += "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\", \"xformOp:scale\"]\n";
        }
        const std::string head = "#usda 1.0\n"
                                 "def Xform \"World\" {\n"
                                 "    double3 xformOp:translate = (0, 0, 3)\n"
                                 "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                 "    def Xform \"Cam\" {\n";
        const std::string tail = "        def Xform \"Child\" {\n"
                                 "            double3 xformOp:translate = (1, 0, 0)\n"
                                 "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                 "        }\n"
                                 "    }\n"
                                 "    def Sphere \"Ball\" {\n"
                                 "        double3 xformOp:translate = (5, 0, -5)\n"
                                 "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                 "    }\n"
                                 "}\n";
        source->setValue(head + camOps + tail);
        setString(_edit, kUSDEditTransformParamPrimPattern, "/World/Cam");
        _editTranslate = getDoubleKnob(_edit, kSceneParamTranslate);
        ASSERT_TRUE(_editTranslate != NULL);
        _editTranslate->setValue(2., ViewSpec::all(), 0);
        ASSERT_TRUE(_edit->connectInput(_inline, 0));
        ASSERT_TRUE(_constraint->connectInput(_edit, kUSDConstraintInputScene));
        setChoice(_constraint, kUSDConstraintParamType, "aim");
        setString(_constraint, kUSDConstraintParamPrimPattern, "/World/Cam");
        setString(_constraint, kUSDConstraintParamTargetPrim, "/World/Ball");
    }

    static PXR_NS::VtTokenArray opOrder(const PXR_NS::UsdStageRefPtr& stage,
                                        const char* path)
    {
        PXR_NS::VtTokenArray order;

        EXPECT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetXformOpOrderAttr().Get(&order)) << path;

        return order;
    }

    /**
     * @brief The space the viewer places an op's handles in: the ops before it in the order, applied in
     * reverse over the parent's world transform unless the prim resets the stack.
     **/
    static bool opSpace(const PXR_NS::UsdStageRefPtr& stage,
                        const char* path,
                        const PXR_NS::TfToken& name,
                        PXR_NS::GfMatrix4d* space)
    {
        const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
        bool resets = false;
        const std::vector<PXR_NS::UsdGeomXformOp> ops = xformable.GetOrderedXformOps(&resets);
        std::size_t index = ops.size();
        for (std::size_t i = 0; i < ops.size(); ++i) {
            if (ops[i].GetOpName() == name) {
                index = i;
                break;
            }
        }
        if (index == ops.size()) {
            return false;
        }
        const PXR_NS::UsdTimeCode time(1.);
        PXR_NS::GfMatrix4d result(1.);
        for (std::size_t i = index; i > 0; --i) {
            result = result * ops[i - 1].GetOpTransform(time);
        }
        if (!resets) {
            PXR_NS::UsdGeomXformCache cache(time);
            result = result * cache.GetParentToWorldTransform(xformable.GetPrim());
        }
        *space = result;

        return true;
    }

    // Where the aimed prim's -Z axis should point: from its own position to the ball.
    static PXR_NS::GfVec3d towardsBall(const PXR_NS::UsdStageRefPtr& stage,
                                       const char* path)
    {
        return (worldMatrix(stage, "/World/Ball", 1.).ExtractTranslation() - worldMatrix(stage, path, 1.).ExtractTranslation()).GetNormalized();
    }

    NodePtr _inline, _edit;
    KnobDouble* _editTranslate = NULL;
};

TEST_F(USDConstraintUpstreamEditTest, TheUpstreamOpsKeepTheirPlaceAndSpaceAfterAnAim)
{
    build(std::string());
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_edit));
    PXR_NS::UsdStageRefPtr output = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(input) && bool(output));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));

    const PXR_NS::VtTokenArray before = opOrder(input, "/World/Cam");
    const PXR_NS::VtTokenArray after = opOrder(output, "/World/Cam");
    ASSERT_EQ((std::size_t)3, before.size());
    ASSERT_EQ(before.size() + 1, after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(before[i], after[i]) << "op " << i;
    }
    EXPECT_EQ(PXR_NS::TfToken(opName()), after[before.size()]);

    // The edit's op, the last before the constraint's, sits in the same space on both stages.
    const PXR_NS::TfToken editOp = before[before.size() - 1];
    PXR_NS::GfMatrix4d inputSpace, outputSpace;
    ASSERT_TRUE(opSpace(input, "/World/Cam", editOp, &inputSpace));
    ASSERT_TRUE(opSpace(output, "/World/Cam", editOp, &outputSpace));
    EXPECT_TRUE(PXR_NS::GfIsClose(inputSpace, outputSpace, 1e-9));

    // The aim turns the prim about where the edit put it.
    const PXR_NS::GfMatrix4d cam = worldMatrix(output, "/World/Cam", 1.);
    expectNear(worldMatrix(input, "/World/Cam", 1.).ExtractTranslation(), cam.ExtractTranslation());
    expectNear(towardsBall(output, "/World/Cam"), cam.TransformDir(PXR_NS::GfVec3d(0., 0., -1.)).GetNormalized());
}

TEST_F(USDConstraintUpstreamEditTest, EditingTheUpstreamTranslateMovesTheAimedPrim)
{
    build(std::string());
    PXR_NS::UsdStageRefPtr first = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(first));
    const PXR_NS::GfVec3d start = worldMatrix(first, "/World/Cam", 1.).ExtractTranslation();

    _editTranslate->setValue(4., ViewSpec::all(), 0);
    _editTranslate->setValue(-1., ViewSpec::all(), 2);
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_edit));
    PXR_NS::UsdStageRefPtr output = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(input) && bool(output));

    const PXR_NS::GfVec3d moved = worldMatrix(input, "/World/Cam", 1.).ExtractTranslation();
    EXPECT_GT((moved - start).GetLength(), 1.);
    const PXR_NS::GfMatrix4d cam = worldMatrix(output, "/World/Cam", 1.);
    expectNear(moved, cam.ExtractTranslation());
    expectNear(towardsBall(output, "/World/Cam"), cam.TransformDir(PXR_NS::GfVec3d(0., 0., -1.)).GetNormalized());
}

TEST_F(USDConstraintUpstreamEditTest, AnAimedChildOfAnAimedPrimKeepsItsOwnPosition)
{
    build(std::string());
    setString(_constraint, kUSDConstraintParamPrimPattern, "/World/Cam /World/Cam/Child");
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_edit));
    PXR_NS::UsdStageRefPtr output = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(input) && bool(output));
    int type = -1;
    EXPECT_EQ(std::string(), getMessage(_constraint, &type));

    for (const char* path : { "/World/Cam", "/World/Cam/Child" }) {
        SCOPED_TRACE(path);
        const PXR_NS::GfMatrix4d world = worldMatrix(output, path, 1.);
        expectNear(worldMatrix(input, path, 1.).ExtractTranslation(), world.ExtractTranslation());
        expectNear(towardsBall(output, path), world.TransformDir(PXR_NS::GfVec3d(0., 0., -1.)).GetNormalized());
    }
}

// A determinant of 1e-18 still inverts exactly: only a world the change cannot undo needs the reset.
TEST_F(USDConstraintUpstreamEditTest, ATinyScaledPrimKeepsItsOwnOps)
{
    build("(1e-06, 1e-06, 1e-06)");
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_edit));
    PXR_NS::UsdStageRefPtr output = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(input) && bool(output));

    const PXR_NS::VtTokenArray order = opOrder(output, "/World/Cam");
    ASSERT_GE(order.size(), (std::size_t)2);
    EXPECT_NE(PXR_NS::UsdGeomXformOpTypes->resetXformStack, order[0]);
    EXPECT_EQ(PXR_NS::TfToken(opName()), order[order.size() - 1]);
    expectNear(worldMatrix(input, "/World/Cam", 1.).ExtractTranslation(), worldMatrix(output, "/World/Cam", 1.).ExtractTranslation());
}

TEST_F(USDConstraintUpstreamEditTest, AZeroScaledPrimIsConstrainedBehindAReset)
{
    build("(0, 0, 0)");
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(_edit));
    PXR_NS::UsdStageRefPtr output = SceneOps::compose(evaluate(_constraint));
    ASSERT_TRUE(bool(input) && bool(output));

    const PXR_NS::VtTokenArray order = opOrder(output, "/World/Cam");
    ASSERT_EQ((std::size_t)2, order.size());
    EXPECT_EQ(PXR_NS::UsdGeomXformOpTypes->resetXformStack, order[0]);
    EXPECT_EQ(PXR_NS::TfToken(opName()), order[1]);
    expectNear(worldMatrix(input, "/World/Cam", 1.).ExtractTranslation(), worldMatrix(output, "/World/Cam", 1.).ExtractTranslation());
}

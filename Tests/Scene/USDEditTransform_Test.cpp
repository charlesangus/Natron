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

#include <memory>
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
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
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

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

PXR_NS::GfVec3d
worldTranslation(const PXR_NS::UsdStageRefPtr& stage,
                 const char* path,
                 double timeCode)
{
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    EXPECT_TRUE(bool(xformable)) << path;

    return xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(timeCode)).ExtractTranslation();
}

PXR_NS::VtTokenArray
getOpOrder(const PXR_NS::UsdStageRefPtr& stage,
           const char* path)
{
    PXR_NS::VtTokenArray order;

    EXPECT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetXformOpOrderAttr().Get(&order)) << path;

    return order;
}

USDEditTransform::Matrix16
translation16(double x,
              double y,
              double z)
{
    PXR_NS::GfMatrix4d m(1.);

    m.SetTranslate(PXR_NS::GfVec3d(x, y, z));
    USDEditTransform::Matrix16 ret;
    const double* data = m.GetArray();
    for (std::size_t i = 0; i < ret.size(); ++i) {
        ret[i] = data[i];
    }

    return ret;
}

USDEditTransform::PrimTransform
staticEntry(const char* path,
            const USDEditTransform::Matrix16& matrix)
{
    USDEditTransform::PrimTransform entry;

    entry.path = path;
    entry.keys.resize(1);
    entry.keys[0].matrix = matrix;

    return entry;
}
} // anonymous namespace

class USDEditTransformTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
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
     * @brief /World (an Xform moved by 100 along X) holding /World/A, scaled by 2 and moved along
     * X by keyframes from 0 at frame 1 to 10 at frame 11, and /World/B, moved by 3 along Y, each
     * grafted under /World from a node of its own; and a USDEditTransform reading them.
     **/
    void buildGraph()
    {
        _world = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        _a = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        _b = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        _transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        ASSERT_TRUE(_world && _a && _b && _transform);
        setString(_world, kSceneParamPrimPath, "/World");
        setString(_a, kSceneParamPrimPath, "/A");
        setString(_b, kSceneParamPrimPath, "/B");
        getDoubleKnob(_world, kSceneParamTranslate)->setValue(100., ViewSpec::all(), 0);
        KnobDouble* aTranslate = getDoubleKnob(_a, kSceneParamTranslate);
        ASSERT_TRUE(aTranslate != NULL);
        aTranslate->setValueAtTime(1., 0., ViewSpec::all(), 0);
        aTranslate->setValueAtTime(11., 10., ViewSpec::all(), 0);
        getDoubleKnob(_a, kSceneParamUniformScale)->setValue(2.);
        getDoubleKnob(_b, kSceneParamTranslate)->setValue(3., ViewSpec::all(), 1);
        ASSERT_TRUE(_world->connectInput(_a, 0));
        ASSERT_TRUE(_world->connectInput(_b, 1));
        ASSERT_TRUE(_transform->connectInput(_world, 0));
        _aTranslate = aTranslate;
    }

    std::string opName() const
    {
        return "xformOp:transform:" + _transform->getScriptName_mt_safe();
    }

    void setMode(const char* id)
    {
        KnobChoice* mode = dynamic_cast<KnobChoice*>(_transform->getKnobByName(kUSDEditTransformParamMode).get());

        ASSERT_TRUE(mode != NULL);
        mode->setValueFromID(id, 0);
    }

    NodePtr _world, _a, _b, _transform;
    KnobDouble* _aTranslate = NULL;
};

TEST_F(USDEditTransformTest, AppendComposesOverTheAnimatedInputOps)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(5., ViewSpec::all(), 1);

    const ScenePayload payload = evaluate(_transform);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(_transform->hasPersistentMessage());

    // The node's op goes after the input's op, which keeps its time samples.
    const PXR_NS::VtTokenArray order = getOpOrder(stage, "/World/A");
    ASSERT_EQ((std::size_t)2, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform"), order[0]);
    EXPECT_EQ(PXR_NS::TfToken(opName()), order[1]);
    EXPECT_LT((std::size_t)1, stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetAttribute(PXR_NS::TfToken("xformOp:transform")).GetNumTimeSamples());

    // It acts in A's local space, under A's scale of 2 and A's animated move, under /World.
    for (double frame : { 1., 6., 11. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d t = worldTranslation(stage, "/World/A", frame);
        EXPECT_NEAR(100. + _aTranslate->getValueAtTime(frame, 0), t[0], 1e-6);
        EXPECT_NEAR(10., t[1], 1e-6);
        EXPECT_NEAR(0., t[2], 1e-6);
    }
    // B is not matched.
    EXPECT_EQ((std::size_t)1, getOpOrder(stage, "/World/B").size());
}

TEST_F(USDEditTransformTest, ReplaceDiscardsTheInputOpsAndTheParentTransform)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A");
    setMode("replace");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(5., ViewSpec::all(), 1);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtTokenArray order = getOpOrder(stage, "/World/A");
    ASSERT_EQ((std::size_t)2, order.size());
    EXPECT_EQ(PXR_NS::UsdGeomXformOpTypes->resetXformStack, order[0]);
    EXPECT_EQ(PXR_NS::TfToken(opName()), order[1]);
    EXPECT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A"))).GetResetXformStack());
    for (double frame : { 1., 11. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d t = worldTranslation(stage, "/World/A", frame);
        EXPECT_NEAR(0., t[0], 1e-6);
        EXPECT_NEAR(5., t[1], 1e-6);
        EXPECT_NEAR(0., t[2], 1e-6);
    }
}

TEST_F(USDEditTransformTest, AWildcardAuthorsTheOpOnEveryMatch)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/*");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 2);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    for (const char* path : { "/World/A", "/World/B" }) {
        SCOPED_TRACE(path);
        const PXR_NS::VtTokenArray order = getOpOrder(stage, path);
        ASSERT_FALSE(order.empty());
        EXPECT_EQ(PXR_NS::TfToken(opName()), order.back());
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(path)).GetAttribute(PXR_NS::TfToken(opName())).HasAuthoredValue());
    }
    // /World itself is not a child of /World.
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).HasAttribute(PXR_NS::TfToken(opName())));
    EXPECT_NEAR(1., worldTranslation(stage, "/World/B", 1.)[2], 1e-6);

    // The handles act on the first match.
    USDEditTransform* effect = dynamic_cast<USDEditTransform*>(_transform->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    std::string primPath, op;
    ASSERT_TRUE(effect->getHandleTarget(&primPath, &op));
    EXPECT_EQ(std::string("/World/A"), primPath);
    EXPECT_EQ(opName(), op);
}

TEST_F(USDEditTransformTest, ZeroMatchesWarnAndPassTheSceneThrough)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/Nowhere/*");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(5., ViewSpec::all(), 0);

    const ScenePayload input = evaluate(_world);
    const ScenePayload output = evaluate(_transform);
    EXPECT_TRUE(output.isSameStack(input));
    EXPECT_EQ(input.getStackHash(), output.getStackHash());
    EXPECT_EQ(input.getNumLayers(), output.getNumLayers());
    ASSERT_TRUE(_transform->hasPersistentMessage());
    QString message;
    int type = 0;
    _transform->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Nowhere/*"))) << message.toStdString();

    // A pattern that matches clears the warning.
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/B");
    (void)evaluate(_transform);
    EXPECT_FALSE(_transform->hasPersistentMessage());
}

TEST_F(USDEditTransformTest, TheOpFollowsARename)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/B");
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken(opName()), getOpOrder(stage, "/World/B").back());

    _transform->setScriptName("Lift");
    stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform:Lift"), getOpOrder(stage, "/World/B").back());
}

TEST_F(USDEditTransformTest, TheMatrixTurnsAndScalesAboutThePivot)
{
    using SceneNodeAuthoring::composeTransformMatrix;
    // A quarter turn about Z through (1, 0, 0) takes (2, 0, 0) to (1, 1, 0); then the move.
    const PXR_NS::GfMatrix4d turn = composeTransformMatrix(PXR_NS::GfVec3d(0., 0., 5.), PXR_NS::GfVec3d(0., 0., 90.),
                                                           PXR_NS::GfVec3d(1.), PXR_NS::GfVec3d(1., 0., 0.), eSceneRotateOrderXYZ);
    const PXR_NS::GfVec3d turned = turn.Transform(PXR_NS::GfVec3d(2., 0., 0.));
    EXPECT_NEAR(1., turned[0], 1e-9);
    EXPECT_NEAR(1., turned[1], 1e-9);
    EXPECT_NEAR(5., turned[2], 1e-9);
    // The pivot itself only moves.
    const PXR_NS::GfVec3d pivot = turn.Transform(PXR_NS::GfVec3d(1., 0., 0.));
    EXPECT_NEAR(1., pivot[0], 1e-9);
    EXPECT_NEAR(0., pivot[1], 1e-9);
    // Scaling by 3 about (1, 1, 1).
    const PXR_NS::GfMatrix4d scale = composeTransformMatrix(PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(3.),
                                                            PXR_NS::GfVec3d(1.), eSceneRotateOrderXYZ);
    const PXR_NS::GfVec3d scaled = scale.Transform(PXR_NS::GfVec3d(2., 1., 1.));
    EXPECT_NEAR(4., scaled[0], 1e-9);
    EXPECT_NEAR(1., scaled[1], 1e-9);
    // XYZ turns about X first: (0, 1, 0) goes to (0, 0, 1), which a quarter turn about Y then
    // takes to (1, 0, 0).
    const PXR_NS::GfMatrix4d xyz = composeTransformMatrix(PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(90., 90., 0.),
                                                          PXR_NS::GfVec3d(1.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    const PXR_NS::GfVec3d ordered = xyz.Transform(PXR_NS::GfVec3d(0., 1., 0.));
    EXPECT_NEAR(1., ordered[0], 1e-9);
    EXPECT_NEAR(0., ordered[1], 1e-9);
    EXPECT_NEAR(0., ordered[2], 1e-9);
}

TEST_F(USDEditTransformTest, PatternsSelectPrimsThroughPathExpressions)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World/Geo/Box"));
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World/Geo/Ball"));
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World/Lights/Key"));
    stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Geo/Ball")).SetActive(false);

    std::vector<PXR_NS::SdfPath> paths;
    std::string error;
    ASSERT_TRUE(SceneOps::selectPrims(stage, "/World/*/B*  /World/Lights/Key /World/Geo/Box", &paths, &error)) << error;
    // Inactive prims do not match, and each prim is listed once.
    ASSERT_EQ((std::size_t)2, paths.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Geo/Box"), paths[0]);
    EXPECT_EQ(PXR_NS::SdfPath("/World/Lights/Key"), paths[1]);
    EXPECT_TRUE(SceneOps::selectPrims(stage, "   ", &paths, &error));
    EXPECT_TRUE(paths.empty());
    EXPECT_FALSE(SceneOps::selectPrims(stage, "World/Geo", &paths, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(USDEditTransformTest, PrimTransformsSurviveEncodingExactly)
{
    std::vector<USDEditTransform::PrimTransform> entries;
    PXR_NS::GfMatrix4d turned(1.);
    turned.SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d(1., 2., 3.), 37.));
    turned.SetTranslateOnly(PXR_NS::GfVec3d(0.1, -1. / 3., 1e-17));
    USDEditTransform::Matrix16 odd;
    for (std::size_t i = 0; i < odd.size(); ++i) {
        odd[i] = turned.GetArray()[i];
    }
    entries.push_back(staticEntry("/World/A", odd));
    USDEditTransform::PrimTransform animated;
    animated.path = "/World/B";
    animated.relative = true;
    animated.animated = true;
    USDEditTransform::setPrimTransformKey(&animated, 11., translation16(0., 10., 0.));
    USDEditTransform::setPrimTransformKey(&animated, 1., translation16(0., 0., 0.));
    entries.push_back(animated);

    const std::string text = USDEditTransform::encodePrimTransforms(entries);
    std::size_t unreadable = 99;
    const std::vector<USDEditTransform::PrimTransform> decoded = USDEditTransform::decodePrimTransforms(text, &unreadable);
    EXPECT_EQ((std::size_t)0, unreadable);
    ASSERT_EQ((std::size_t)2, decoded.size());
    EXPECT_EQ(std::string("/World/A"), decoded[0].path);
    EXPECT_FALSE(decoded[0].relative);
    EXPECT_FALSE(decoded[0].animated);
    ASSERT_EQ((std::size_t)1, decoded[0].keys.size());
    EXPECT_TRUE(odd == decoded[0].keys[0].matrix);
    EXPECT_EQ(std::string("/World/B"), decoded[1].path);
    EXPECT_TRUE(decoded[1].relative);
    EXPECT_TRUE(decoded[1].animated);
    ASSERT_EQ((std::size_t)2, decoded[1].keys.size());
    EXPECT_EQ(1., decoded[1].keys[0].frame);
    EXPECT_EQ(11., decoded[1].keys[1].frame);
    EXPECT_EQ(text, USDEditTransform::encodePrimTransforms(decoded));

    // Between keys the matrix is interpolated; outside them the nearest key holds.
    EXPECT_NEAR(5., USDEditTransform::evaluatePrimTransform(decoded[1], 6.)[13], 1e-12);
    EXPECT_NEAR(10., USDEditTransform::evaluatePrimTransform(decoded[1], 20.)[13], 1e-12);
    EXPECT_NEAR(0., USDEditTransform::evaluatePrimTransform(decoded[1], -3.)[13], 1e-12);

    // A row that does not parse is counted and skipped.
    const std::vector<USDEditTransform::PrimTransform> partial = USDEditTransform::decodePrimTransforms(text + ";World/C - 1 2", &unreadable);
    EXPECT_EQ((std::size_t)1, unreadable);
    EXPECT_EQ((std::size_t)2, partial.size());
    // A key that disagrees with its entry on relative is not read.
    const std::vector<USDEditTransform::PrimTransform> mixed = USDEditTransform::decodePrimTransforms(text + ";/World/B = 20 1 0 0 0 1 0 0 0 1 0 0 0", &unreadable);
    EXPECT_EQ((std::size_t)1, unreadable);
    ASSERT_EQ((std::size_t)2, mixed.size());
    EXPECT_EQ((std::size_t)2, mixed[1].keys.size());
    EXPECT_TRUE(USDEditTransform::decodePrimTransforms("", &unreadable).empty());
    EXPECT_EQ((std::size_t)0, unreadable);
}

TEST_F(USDEditTransformTest, APrimWithAnEntryTakesItsOwnMatrix)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/*");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 2);
    std::vector<USDEditTransform::PrimTransform> entries;
    entries.push_back(staticEntry("/World/A", translation16(0., 7., 0.)));
    entries.push_back(staticEntry("/World/Nowhere", translation16(9., 9., 9.)));
    setString(_transform, kUSDEditTransformParamPrimTransforms, USDEditTransform::encodePrimTransforms(entries));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(_transform->hasPersistentMessage());
    // A's entry acts in A's local space, scaled by 2, in place of the shared move along Z.
    for (double frame : { 1., 6., 11. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d a = worldTranslation(stage, "/World/A", frame);
        EXPECT_NEAR(100. + _aTranslate->getValueAtTime(frame, 0), a[0], 1e-6);
        EXPECT_NEAR(14., a[1], 1e-6);
        EXPECT_NEAR(0., a[2], 1e-6);
        // B has no entry and takes the shared values.
        const PXR_NS::GfVec3d b = worldTranslation(stage, "/World/B", frame);
        EXPECT_NEAR(100., b[0], 1e-6);
        EXPECT_NEAR(3., b[1], 1e-6);
        EXPECT_NEAR(1., b[2], 1e-6);
    }
    // A single matrix authors no time samples.
    const PXR_NS::UsdAttribute op = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetAttribute(PXR_NS::TfToken(opName()));
    EXPECT_TRUE(op.HasAuthoredValue());
    EXPECT_EQ((std::size_t)0, op.GetNumTimeSamples());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Nowhere")).IsValid());

    // In Replace mode an entry places its prim in world space.
    setMode("replace");
    stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfVec3d a = worldTranslation(stage, "/World/A", 6.);
    EXPECT_NEAR(0., a[0], 1e-6);
    EXPECT_NEAR(7., a[1], 1e-6);
    EXPECT_NEAR(0., a[2], 1e-6);
    EXPECT_NEAR(1., worldTranslation(stage, "/World/B", 6.)[2], 1e-6);
    EXPECT_NEAR(0., worldTranslation(stage, "/World/B", 6.)[1], 1e-6);
}

TEST_F(USDEditTransformTest, AnAnimatedEntryAuthorsTimeSamples)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A /World/B");
    setMode("replace");
    USDEditTransform::PrimTransform animated;
    animated.path = "/World/A";
    animated.animated = true;
    USDEditTransform::setPrimTransformKey(&animated, 1., translation16(0., 0., 0.));
    USDEditTransform::setPrimTransformKey(&animated, 11., translation16(0., 10., 0.));
    setString(_transform, kUSDEditTransformParamPrimTransforms,
              USDEditTransform::encodePrimTransforms(std::vector<USDEditTransform::PrimTransform>(1, animated)));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    EXPECT_LT((std::size_t)1, stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetAttribute(PXR_NS::TfToken(opName())).GetNumTimeSamples());
    EXPECT_EQ((std::size_t)0, stage->GetPrimAtPath(PXR_NS::SdfPath("/World/B")).GetAttribute(PXR_NS::TfToken(opName())).GetNumTimeSamples());
    for (double frame : { 1., 6., 11. }) {
        SCOPED_TRACE(frame);
        EXPECT_NEAR(frame - 1., worldTranslation(stage, "/World/A", frame)[1], 1e-6);
    }
}

TEST_F(USDEditTransformTest, AnEmptyTableChangesNothing)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/*");
    getDoubleKnob(_transform, kSceneParamTranslate)->setValue(2., ViewSpec::all(), 0);
    const ScenePayload before = evaluate(_transform);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(before);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfMatrix4d shared = SceneNodeAuthoring::composeTransformMatrix(PXR_NS::GfVec3d(2., 0., 0.), PXR_NS::GfVec3d(0.),
                                                                                 PXR_NS::GfVec3d(1.), PXR_NS::GfVec3d(0.), eSceneRotateOrderXYZ);
    for (const char* path : { "/World/A", "/World/B" }) {
        SCOPED_TRACE(path);
        PXR_NS::GfMatrix4d authored;
        ASSERT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(path)).GetAttribute(PXR_NS::TfToken(opName())).Get(&authored));
        EXPECT_TRUE(PXR_NS::GfIsClose(shared, authored, 1e-12));
    }

    // An edit of the table re-authors the layer; clearing it gives back the same scene.
    setString(_transform, kUSDEditTransformParamPrimTransforms,
              USDEditTransform::encodePrimTransforms(std::vector<USDEditTransform::PrimTransform>(1, staticEntry("/World/B", translation16(0., 0., 4.)))));
    const ScenePayload edited = evaluate(_transform);
    EXPECT_NE(before.getStackHash(), edited.getStackHash());
    stage = SceneOps::compose(edited);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(4., worldTranslation(stage, "/World/B", 1.)[2], 1e-6);
    setString(_transform, kUSDEditTransformParamPrimTransforms, "");
    EXPECT_EQ(before.getStackHash(), evaluate(_transform).getStackHash());
}

TEST_F(USDEditTransformTest, PrimTransformsSurviveSaveAndLoad)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/*");
    std::vector<USDEditTransform::PrimTransform> entries;
    entries.push_back(staticEntry("/World/A", translation16(0., 7., 0.)));
    entries.push_back(staticEntry("/World/B", translation16(0., 0., -2.5)));
    const std::string text = USDEditTransform::encodePrimTransforms(entries);
    setString(_transform, kUSDEditTransformParamPrimTransforms, text);
    const std::string name = _transform->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("primTransforms.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    _world.reset();
    _a.reset();
    _b.reset();
    _transform.reset();
    _aTranslate = NULL;
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobString* table = dynamic_cast<KnobString*>(loaded->getKnobByName(kUSDEditTransformParamPrimTransforms).get());
    ASSERT_TRUE(table != NULL);
    EXPECT_EQ(text, table->getValue());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(loaded));
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(14., worldTranslation(stage, "/World/A", 1.)[1], 1e-6);
    EXPECT_NEAR(-2.5, worldTranslation(stage, "/World/B", 1.)[2], 1e-6);
}

// A smooth move and a full turn, which keys of the composed matrix at the curves' keys alone
// would lose.
TEST_F(USDEditTransformTest, ASeededEntryKeepsTheSharedMotionAtEveryFrame)
{
    buildGraph();
    KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
    ASSERT_TRUE(bool(range));
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(11, ViewSpec::all(), 1);
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A");
    KnobDouble* translate = getDoubleKnob(_transform, kSceneParamTranslate);
    KnobDouble* rotate = getDoubleKnob(_transform, kSceneParamRotate);
    ASSERT_TRUE(translate != NULL);
    ASSERT_TRUE(rotate != NULL);
    const std::shared_ptr<USDEditTransform> edit = std::dynamic_pointer_cast<USDEditTransform>(_transform->getEffectInstance());
    ASSERT_TRUE(bool(edit));

    // Static shared values seed an entry that replaces them with their own matrix.
    translate->setValue(3., ViewSpec::all(), 1);
    const USDEditTransform::PrimTransform still = edit->seedPrimTransform("/World/A", 4.);
    EXPECT_FALSE(still.relative);
    EXPECT_FALSE(still.animated);
    ASSERT_EQ((std::size_t)1, still.keys.size());
    EXPECT_TRUE(edit->getSharedMatrixAt(4.) == still.keys[0].matrix);

    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(6., 2., ViewSpec::all(), 0);
    translate->setValueAtTime(11., 10., ViewSpec::all(), 0);
    rotate->setValueAtTime(1., 0., ViewSpec::all(), 1);
    rotate->setValueAtTime(11., 360., ViewSpec::all(), 1);
    const USDEditTransform::PrimTransform seed = edit->seedPrimTransform("/World/A", 4.);
    EXPECT_TRUE(seed.relative);
    EXPECT_FALSE(seed.animated);
    ASSERT_EQ((std::size_t)1, seed.keys.size());
    EXPECT_TRUE(USDEditTransform::PrimTransformKey().matrix == seed.keys[0].matrix);
    setString(_transform, kUSDEditTransformParamPrimTransforms,
              USDEditTransform::encodePrimTransforms(std::vector<USDEditTransform::PrimTransform>(1, seed)));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute op = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetAttribute(PXR_NS::TfToken(opName()));
    for (int frame = 1; frame <= 11; ++frame) {
        SCOPED_TRACE(frame);
        const USDEditTransform::Matrix16 shared = edit->getSharedMatrixAt(frame);
        const USDEditTransform::Matrix16 composed = USDEditTransform::composePrimTransform(seed, shared, frame);
        PXR_NS::GfMatrix4d authored;
        ASSERT_TRUE(op.Get(&authored, PXR_NS::UsdTimeCode(frame)));
        for (std::size_t i = 0; i < shared.size(); ++i) {
            EXPECT_NEAR(shared[i], composed[i], 1e-9) << i;
            EXPECT_NEAR(shared[i], authored.GetArray()[i], 1e-9) << i;
        }
    }
}

TEST_F(USDEditTransformTest, ARelativeEntryAppliesAfterTheSharedValues)
{
    buildGraph();
    setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A /World/B");
    KnobDouble* translate = getDoubleKnob(_transform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 2);
    translate->setValueAtTime(11., 10., ViewSpec::all(), 2);
    USDEditTransform::PrimTransform entry = staticEntry("/World/A", translation16(0., 7., 0.));
    entry.relative = true;
    setString(_transform, kUSDEditTransformParamPrimTransforms,
              USDEditTransform::encodePrimTransforms(std::vector<USDEditTransform::PrimTransform>(1, entry)));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(_transform));
    ASSERT_TRUE(bool(stage));
    // A follows the shared move along Z, its entry adding 7 along Y in A's space, scaled by 2.
    for (double frame : { 1., 4., 6., 11. }) {
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d a = worldTranslation(stage, "/World/A", frame);
        EXPECT_NEAR(100. + _aTranslate->getValueAtTime(frame, 0), a[0], 1e-6);
        EXPECT_NEAR(14., a[1], 1e-6);
        EXPECT_NEAR(2. * translate->getValueAtTime(frame, 2), a[2], 1e-6);
        const PXR_NS::GfVec3d b = worldTranslation(stage, "/World/B", frame);
        EXPECT_NEAR(translate->getValueAtTime(frame, 2), b[2], 1e-6);
    }
    EXPECT_LT((std::size_t)1, stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetAttribute(PXR_NS::TfToken(opName())).GetNumTimeSamples());
}

TEST_F(USDEditTransformTest, IndexPrimTransformsFindsEachEntryByPath)
{
    std::vector<USDEditTransform::PrimTransform> entries;
    for (int i = 0; i < 50; ++i) {
        entries.push_back(staticEntry(("/World/P" + std::to_string(i)).c_str(), translation16(i, 0., 0.)));
    }
    const std::unordered_map<std::string, std::size_t> index = USDEditTransform::indexPrimTransforms(entries);
    ASSERT_EQ(entries.size(), index.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::unordered_map<std::string, std::size_t>::const_iterator it = index.find(entries[i].path);
        ASSERT_TRUE(it != index.end());
        EXPECT_EQ(i, it->second);
    }
    EXPECT_TRUE(index.find("/World/Nowhere") == index.end());
}

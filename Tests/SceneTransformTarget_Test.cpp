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
#include <memory>
#include <string>
#include <vector>

#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneTransformWidget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kTargetSetting = "viewer3DTransformTarget";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
getString(const NodePtr& node,
          const char* name)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    EXPECT_TRUE(knob != NULL) << name;

    return knob ? knob->getValue() : std::string();
}

KnobDouble*
getDoubleKnob(const NodePtr& node,
              const char* name)
{
    return dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
}

std::array<double, 16>
worldMove(double x,
          double y,
          double z)
{
    PXR_NS::GfMatrix4d m(1.);

    m.SetTranslate(PXR_NS::GfVec3d(x, y, z));
    std::array<double, 16> ret;
    SceneTransformWidget::storeMatrix(m, ret.data());

    return ret;
}

class SceneTransformTargetTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
        _target = std::dynamic_pointer_cast<KnobChoice>(appPTR->getCurrentSettings()->getKnobByName(kTargetSetting));
        ASSERT_TRUE(bool(_target));
        _savedTarget = _target->getValue();
        _target->setValue((int)Settings::eViewer3DTransformTargetOpenEdit);
    }

    void TearDown() override
    {
        if (_target) {
            _target->setValue(_savedTarget);
        }
        _policy.reset();
        _history.clear();
        _world.reset();
        _transform.reset();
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

    /**
     * @brief /World (moved by 100 along X) holding /World/A, /World/B (moved by 3 along Y) and
     * /World/C, and a USDEditTransform matching all three, whose panel counts as open.
     **/
    void buildGraph()
    {
        _world = create(PLUGINID_NATRON_USDXFORMPRIM);
        NodePtr a = create(PLUGINID_NATRON_USDXFORMPRIM);
        NodePtr b = create(PLUGINID_NATRON_USDXFORMPRIM);
        NodePtr c = create(PLUGINID_NATRON_USDXFORMPRIM);
        _transform = create(PLUGINID_NATRON_USDEDITTRANSFORM);
        ASSERT_TRUE(_world && a && b && c && _transform);
        setString(_world, kSceneParamPrimPath, "/World");
        setString(a, kSceneParamPrimPath, "/A");
        setString(b, kSceneParamPrimPath, "/B");
        setString(c, kSceneParamPrimPath, "/C");
        getDoubleKnob(_world, kSceneParamTranslate)->setValue(100., ViewSpec::all(), 0);
        getDoubleKnob(b, kSceneParamTranslate)->setValue(3., ViewSpec::all(), 1);
        ASSERT_TRUE(_world->connectInput(a, 0));
        ASSERT_TRUE(_world->connectInput(b, 1));
        ASSERT_TRUE(_world->connectInput(c, 2));
        ASSERT_TRUE(_transform->connectInput(_world, 0));
        setString(_transform, kUSDEditTransformParamPrimPattern, "/World/A /World/B /World/C");

        SceneTransformPolicyTarget::Context context;
        NodePtr transform = _transform;
        context.viewedNode = [transform]() {
            return transform;
        };
        context.openEditNode = [transform]() {
            return transform;
        };
        context.evaluationContext = []() {
            return SceneEvaluationContext();
        };
        UndoHistory* history = &_history;
        context.undoHistory = [history]() {
            return history;
        };
        _policy.reset(new SceneTransformPolicyTarget(context));
    }

    PXR_NS::UsdStageRefPtr evaluate(double frame = 1.)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _transform->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    PXR_NS::GfVec3d worldTranslation(const char* path,
                                     double frame = 1.)
    {
        PXR_NS::UsdStageRefPtr stage = evaluate(frame);

        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return PXR_NS::GfVec3d(0.);
        }
        const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
        EXPECT_TRUE(bool(xformable)) << path;

        return xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(frame)).ExtractTranslation();
    }

    /**
     * @brief A translate drag of paths at frame as the viewer starts it on the node's current
     * output, by delta, or each prim by its own world move when primDeltas is not empty.
     **/
    SceneTransformDrag makeDrag(const std::vector<const char*>& paths,
                                const std::array<double, 16>& delta,
                                const std::vector<std::array<double, 16>>& primDeltas,
                                double frame = 1.)
    {
        SceneTransformDrag drag;
        PXR_NS::UsdStageRefPtr stage = evaluate(frame);

        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return drag;
        }
        PXR_NS::UsdGeomXformCache xforms { PXR_NS::UsdTimeCode(frame) };
        for (const char* path : paths) {
            SceneTransformPrim prim;
            SceneTransformWidget::describePrim(stage->GetPrimAtPath(PXR_NS::SdfPath(path)), &xforms, frame, &prim);
            drag.prims.push_back(prim);
        }
        std::copy(delta.begin(), delta.end(), drag.delta);
        drag.primDeltas = primDeltas;
        drag.tool = SceneTransform::eToolTranslate;
        drag.frame = frame;

        return drag;
    }

    void expectAt(const char* path,
                  double x,
                  double y,
                  double z,
                  double frame = 1.)
    {
        SCOPED_TRACE(path);
        SCOPED_TRACE(frame);
        const PXR_NS::GfVec3d t = worldTranslation(path, frame);
        EXPECT_NEAR(x, t[0], 1e-9);
        EXPECT_NEAR(y, t[1], 1e-9);
        EXPECT_NEAR(z, t[2], 1e-9);
    }

    AppInstancePtr _app;
    KnobChoicePtr _target;
    int _savedTarget = 0;
    NodePtr _world, _transform;
    UndoHistory _history;
    std::unique_ptr<SceneTransformPolicyTarget> _policy;
};
} // namespace

TEST_F(SceneTransformTargetTest, DifferentMovesGoToOneNodeAsOneUndoableEdit)
{
    buildGraph();
    expectAt("/World/A", 100., 0., 0.);
    expectAt("/World/B", 100., 3., 0.);

    std::vector<std::array<double, 16>> moves;
    moves.push_back(worldMove(1., 0., 0.));
    moves.push_back(worldMove(0., 2., 0.));
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A", "/World/B" }, worldMove(0., 2., 0.), moves)));
    EXPECT_EQ(1, _history.count());

    // Each prim moves by its own amount; the shared values stay at rest, and C with them.
    expectAt("/World/A", 101., 0., 0.);
    expectAt("/World/B", 100., 5., 0.);
    expectAt("/World/C", 100., 0., 0.);
    const std::vector<USDEditTransform::PrimTransform> table = USDEditTransform::decodePrimTransforms(getString(_transform, kUSDEditTransformParamPrimTransforms));
    ASSERT_EQ((std::size_t)2, table.size());
    EXPECT_EQ(std::string("/World/A"), table[0].path);
    EXPECT_EQ(std::string("/World/B"), table[1].path);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(0., getDoubleKnob(_transform, kSceneParamTranslate)->getValue(i));
    }

    // One undo takes both back.
    _history.undo();
    EXPECT_EQ(std::string(), getString(_transform, kUSDEditTransformParamPrimTransforms));
    expectAt("/World/A", 100., 0., 0.);
    expectAt("/World/B", 100., 3., 0.);
    _history.redo();
    expectAt("/World/A", 101., 0., 0.);
    expectAt("/World/B", 100., 5., 0.);
}

TEST_F(SceneTransformTargetTest, ASharedDragMovesThePrimsWithoutEntries)
{
    buildGraph();
    std::vector<std::array<double, 16>> moves;
    moves.push_back(worldMove(1., 0., 0.));
    moves.push_back(worldMove(0., 2., 0.));
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A", "/World/B" }, worldMove(0., 2., 0.), moves)));
    const std::string table = getString(_transform, kUSDEditTransformParamPrimTransforms);

    // A drag of one amount on C writes the shared values, which leave A and B on their entries.
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/C" }, worldMove(0., 0., 4.), std::vector<std::array<double, 16>>())));
    EXPECT_EQ(2, _history.count());
    EXPECT_NEAR(4., getDoubleKnob(_transform, kSceneParamTranslate)->getValue(2), 1e-9);
    EXPECT_EQ(table, getString(_transform, kUSDEditTransformParamPrimTransforms));
    expectAt("/World/C", 100., 0., 4.);
    expectAt("/World/A", 101., 0., 0.);
    expectAt("/World/B", 100., 5., 0.);

    // A drag of one amount on A moves A's entry, not the shared values.
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A" }, worldMove(0., 0., -1.), std::vector<std::array<double, 16>>())));
    EXPECT_NEAR(4., getDoubleKnob(_transform, kSceneParamTranslate)->getValue(2), 1e-9);
    expectAt("/World/A", 101., 0., -1.);
    expectAt("/World/C", 100., 0., 4.);
    _history.undo();
    expectAt("/World/A", 101., 0., 0.);
}

TEST_F(SceneTransformTargetTest, ADragOfOneAmountKeepsTheTableEmpty)
{
    buildGraph();
    std::vector<std::array<double, 16>> same;
    same.push_back(worldMove(0., 1., 0.));
    same.push_back(worldMove(0., 1., 0.));
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A", "/World/B" }, worldMove(0., 1., 0.), same)));
    EXPECT_EQ(std::string(), getString(_transform, kUSDEditTransformParamPrimTransforms));
    EXPECT_NEAR(1., getDoubleKnob(_transform, kSceneParamTranslate)->getValue(1), 1e-9);
    expectAt("/World/A", 100., 1., 0.);
    expectAt("/World/B", 100., 4., 0.);
    expectAt("/World/C", 100., 1., 0.);
}

TEST_F(SceneTransformTargetTest, KeyTransformKeysAStaticEntryWhereItIs)
{
    buildGraph();
    USDEditTransform::PrimTransform entry;
    entry.path = "/World/A";
    USDEditTransform::setPrimTransformKey(&entry, 1., worldMove(0., 7., 0.));
    const std::string before = USDEditTransform::encodePrimTransforms(std::vector<USDEditTransform::PrimTransform>(1, entry));
    setString(_transform, kUSDEditTransformParamPrimTransforms, before);
    expectAt("/World/A", 100., 7., 0.);

    ASSERT_TRUE(_policy->keyTransforms(makeDrag({ "/World/A" }, worldMove(0., 0., 0.), std::vector<std::array<double, 16>>())));
    EXPECT_EQ(1, _history.count());
    const std::vector<USDEditTransform::PrimTransform> table = USDEditTransform::decodePrimTransforms(getString(_transform, kUSDEditTransformParamPrimTransforms));
    ASSERT_EQ((std::size_t)1, table.size());
    EXPECT_EQ(std::string("/World/A"), table[0].path);
    EXPECT_TRUE(table[0].animated);
    ASSERT_EQ((std::size_t)1, table[0].keys.size());
    EXPECT_EQ(1., table[0].keys[0].frame);
    const std::array<double, 16> expected = worldMove(0., 7., 0.);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i], table[0].keys[0].matrix[i], 1e-12) << i;
    }
    expectAt("/World/A", 100., 7., 0.);
    EXPECT_TRUE(getDoubleKnob(_transform, kSceneParamTranslate)->isAnimated(0));

    _history.undo();
    EXPECT_EQ(before, getString(_transform, kUSDEditTransformParamPrimTransforms));
    EXPECT_FALSE(getDoubleKnob(_transform, kSceneParamTranslate)->isAnimated(0));
    expectAt("/World/A", 100., 7., 0.);
}

TEST_F(SceneTransformTargetTest, AnEditOfAPrimOnAnAnimatedNodeMovesItAtEveryFrame)
{
    buildGraph();
    KnobDouble* translate = getDoubleKnob(_transform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(11., 10., ViewSpec::all(), 0);
    const auto along = [translate](double frame) {
        return 100. + translate->getValueAtTime(frame, 0);
    };

    // Different moves at frame 6 give A and B entries that keep the shared motion.
    std::vector<std::array<double, 16>> moves;
    moves.push_back(worldMove(0., 1., 0.));
    moves.push_back(worldMove(0., 2., 0.));
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A", "/World/B" }, worldMove(0., 2., 0.), moves, 6.)));
    const std::vector<USDEditTransform::PrimTransform> table = USDEditTransform::decodePrimTransforms(getString(_transform, kUSDEditTransformParamPrimTransforms));
    ASSERT_EQ((std::size_t)2, table.size());
    for (const USDEditTransform::PrimTransform& entry : table) {
        SCOPED_TRACE(entry.path);
        EXPECT_TRUE(entry.relative);
        EXPECT_FALSE(entry.animated);
    }
    for (double frame : { 1., 5., 6., 7., 11. }) {
        expectAt("/World/A", along(frame), 1., 0., frame);
        expectAt("/World/B", along(frame), 5., 0., frame);
        expectAt("/World/C", along(frame), 0., 0., frame);
    }

    // A later edit of A at frame 6 alone moves it at the frames either side as well.
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/A" }, worldMove(0., 0., 2.), std::vector<std::array<double, 16>>(), 6.)));
    for (double frame : { 1., 5., 6., 7., 11. }) {
        expectAt("/World/A", along(frame), 1., 2., frame);
        expectAt("/World/B", along(frame), 5., 0., frame);
    }

    // C has no entry, but changing the shared values would move A and B: C gets an entry.
    ASSERT_TRUE(_policy->commit(makeDrag({ "/World/C" }, worldMove(0., 0., -3.), std::vector<std::array<double, 16>>(), 6.)));
    EXPECT_EQ((std::size_t)3, USDEditTransform::decodePrimTransforms(getString(_transform, kUSDEditTransformParamPrimTransforms)).size());
    EXPECT_EQ(0., translate->getValueAtTime(6., 2));
    EXPECT_EQ(2, translate->getKeyFramesCount(ViewSpec::current(), 0));
    for (double frame : { 5., 6., 7. }) {
        expectAt("/World/C", along(frame), 0., -3., frame);
        expectAt("/World/A", along(frame), 1., 2., frame);
        expectAt("/World/B", along(frame), 5., 0., frame);
    }
    EXPECT_EQ(3, _history.count());
}

namespace {
PXR_NS::GfMatrix4d
placed(double angle,
       const PXR_NS::GfVec3d& axis,
       const PXR_NS::GfVec3d& translation)
{
    PXR_NS::GfMatrix4d m(1.);
    m.SetRotate(PXR_NS::GfRotation(axis, angle));
    m.SetTranslateOnly(translation);

    return m;
}

void
expectMatricesNear(const PXR_NS::GfMatrix4d& expected,
                   const PXR_NS::GfMatrix4d& actual)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[r][c], actual[r][c], 1e-9) << "at row " << r << ", column " << c;
        }
    }
}
} // anonymous namespace

TEST(SceneDropDeltaTest, TheWorldDeltaTakesTheOldWorldToTheNew)
{
    const PXR_NS::GfMatrix4d from = placed(30., PXR_NS::GfVec3d(0., 1., 0.), PXR_NS::GfVec3d(2., 5., -1.));
    const PXR_NS::GfMatrix4d to = placed(75., PXR_NS::GfVec3d(1., 0., 0.), PXR_NS::GfVec3d(2., 0.5, -1.));
    double fromValues[16];
    double toValues[16];
    double delta[16];
    SceneTransformWidget::storeMatrix(from, fromValues);
    SceneTransformWidget::storeMatrix(to, toValues);

    ASSERT_TRUE(computeSceneWorldDelta(fromValues, toValues, delta));
    // A drag moves each prim's world W to W * delta.
    expectMatricesNear(to, from * SceneTransformWidget::loadMatrix(delta));
}

TEST(SceneDropDeltaTest, AFlatWorldHasNoDelta)
{
    PXR_NS::GfMatrix4d flat(1.);
    flat.SetScale(PXR_NS::GfVec3d(1., 0., 1.));
    double fromValues[16];
    double toValues[16];
    double delta[16];
    SceneTransformWidget::storeMatrix(flat, fromValues);
    SceneTransformWidget::storeMatrix(PXR_NS::GfMatrix4d(1.), toValues);

    EXPECT_FALSE(computeSceneWorldDelta(fromValues, toValues, delta));
}

TEST(SceneDropDeltaTest, TheInstanceDeltaMovesTheInstanceAsTheWorldDeltaDoes)
{
    const PXR_NS::GfMatrix4d instancerWorld = placed(45., PXR_NS::GfVec3d(0., 0., 1.), PXR_NS::GfVec3d(-3., 1., 4.));
    const PXR_NS::GfMatrix4d instanceLocal = placed(10., PXR_NS::GfVec3d(0., 1., 0.), PXR_NS::GfVec3d(1., 2., 3.));
    const PXR_NS::GfMatrix4d worldDelta = placed(0., PXR_NS::GfVec3d(0., 1., 0.), PXR_NS::GfVec3d(0., -2.5, 0.));
    double instancerValues[16];
    double deltaValues[16];
    double local[16];
    SceneTransformWidget::storeMatrix(instancerWorld, instancerValues);
    SceneTransformWidget::storeMatrix(worldDelta, deltaValues);

    ASSERT_TRUE(computeSceneInstanceDelta(instancerValues, deltaValues, local));
    // A recorded move turns the instance's transform L into L * local, in its instancer's space.
    expectMatricesNear(instanceLocal * instancerWorld * worldDelta, instanceLocal * SceneTransformWidget::loadMatrix(local) * instancerWorld);
}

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
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QStringList>
#include <QThreadPool>
#include <QUndoCommand>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDModifyPointInstances.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/Settings.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include "Gui/PythonUndoRecorder.h"
#include "Gui/SceneArrange.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneTransformWidget.h"
#include "Gui/SceneViewport.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 256;

/**
 * Five unit cubes and five instances of a unit cube, both at x = -6, -4.5, 0, 1, 6 and y = 0 to 4;
 * three unit cubes a0 to a2 whose translations are sampled at frames 1 and 10, and an instancer
 * anim of two instances whose positions are.
 **/
const char* const kScene = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                           "def Xform \"World\"\n{\n"
                           "    def Cube \"c0\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate = (-6, 0, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"c1\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate = (-4.5, 1, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"c2\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate = (0, 2, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"c3\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate = (1, 3, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"c4\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate = (6, 4, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def PointInstancer \"inst\"\n    {\n"
                           "        rel prototypes = </World/Proto>\n"
                           "        int[] protoIndices = [0, 0, 0, 0, 0]\n"
                           "        int64[] ids = [5, 6, 7, 8, 9]\n"
                           "        point3f[] positions = [(-6, 0, 0), (-4.5, 1, 0), (0, 2, 0), (1, 3, 0), (6, 4, 0)]\n"
                           "    }\n"
                           "    def Cube \"a0\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate.timeSamples = { 1: (-2, 1, 0), 10: (-2, 6, 0) }\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"a1\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate.timeSamples = { 1: (2, 3, 0), 10: (2, 3, 5) }\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Cube \"a2\"\n    {\n        double size = 1\n"
                           "        double3 xformOp:translate.timeSamples = { 1: (4, 6, 0), 10: (4, 6, -4) }\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def PointInstancer \"anim\"\n    {\n"
                           "        rel prototypes = </World/Proto>\n"
                           "        int[] protoIndices = [0, 0]\n"
                           "        int64[] ids = [20, 21]\n"
                           "        point3f[] positions.timeSamples = { 1: [(10, 0, 0), (12, 3, 0)], 10: [(10, 5, 0), (12, 8, 0)] }\n"
                           "    }\n"
                           "    def Cube \"Proto\"\n    {\n        double size = 1\n    }\n"
                           "}\n";

const double kX[] = { -6., -4.5, 0., 1., 6. };
const double kY[] = { 0., 1., 2., 3., 4. };

SceneArrange::Command
alignCommand(int axis,
             SceneArrange::AlignEdgeEnum edge)
{
    SceneArrange::Command command;
    command.kind = SceneArrange::eKindAlign;
    command.axis = axis;
    command.edge = edge;

    return command;
}

SceneArrange::Command
distributeCommand(int axis)
{
    SceneArrange::Command command;
    command.kind = SceneArrange::eKindDistribute;
    command.axis = axis;
    command.distributeBy = SceneArrange::eDistributeCentres;

    return command;
}

SceneArrange::Command
randomizeCommand(std::uint64_t seed)
{
    SceneArrange::Command command;
    command.kind = SceneArrange::eKindRandomize;
    command.translateRange[0] = 2.;
    command.translateRange[2] = 2.;
    command.seed = seed;

    return command;
}

// The index in kX/kY of the cube at path, or -1.
int
cubeIndex(const std::string& path)
{
    for (int i = 0; i < 5; ++i) {
        if (path == "/World/c" + std::to_string(i)) {
            return i;
        }
    }

    return -1;
}

// Each recorded instance move by key, as a translation.
std::map<std::int64_t, std::array<double, 3>>
recordedMoves(const std::string& text)
{
    std::map<std::int64_t, std::array<double, 3>> moves;
    for (const USDModifyPointInstances::RecordedEdit& edit : USDModifyPointInstances::decodeRecordedEdits(text)) {
        EXPECT_EQ(std::string("/World/inst"), edit.instancer);
        EXPECT_FALSE(edit.duplicate);
        moves[edit.key] = { edit.delta[12], edit.delta[13], edit.delta[14] };
    }

    return moves;
}
} // anonymous namespace

class SceneArrangeViewportTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(_app != nullptr);
        _app->getProject()->reset(false, true);
        _history.reset(new UndoHistory);
        _app->setUndoRecorder(std::make_shared<PythonUndoRecorder>(_history.get(), _app));
        AppInstanceWPtr app = _app;
        _history->setReplayHook([app](bool replaying) {
            AppInstancePtr locked = app.lock();
            if (locked) {
                locked->setReplayingUndo(replaying);
            }
        });
        if (SettingsPtr settings = appPTR->getCurrentSettings()) {
            _level = (int)settings->getViewer3DSelectionLevel();
        }
        setProjectRange(1, 1);

        static std::atomic<int> counter(0);
        _file = std::filesystem::temp_directory_path()
            / ("scene_arrange_viewport_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(_file);
            file << kScene;
        }
        _read = create(PLUGINID_NATRON_USDREAD);
        ASSERT_TRUE(_read != nullptr);
        const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(_read->getKnobByName(kUSDReadParamFile));
        ASSERT_TRUE(file != nullptr);
        file->setValue(_file.string());
        _modify = create(PLUGINID_NATRON_USDMODIFYPOINTINSTANCES);
        ASSERT_TRUE(_modify != nullptr);
        ASSERT_TRUE(_modify->connectInput(_read, 0));
        _editor = dynamic_cast<USDModifyPointInstances*>(_modify->getEffectInstance().get());
        ASSERT_TRUE(_editor != nullptr);
        _edits = _editor->getRecordedEditsKnob();
        ASSERT_TRUE(_edits != nullptr);

        _viewport.reset(new SceneViewport);
        _viewport->resize(kSize, kSize);
        _viewport->setUndoHistory(_history.get());
        _recorder = std::make_shared<SceneTransformRecorder>();
        _viewport->setTransformTarget(_recorder);
        NodePtr modify = _modify;
        _viewport->setInstanceEditNodeProvider([modify]() {
            return modify;
        });
        showScene();
        ASSERT_EQ(0, _history->count());
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->getRenderer().holdStageForTests(false);
            _viewport->setSelectionLevel(_level);
        }
        _viewport.reset();
        _recorder.reset();
        if (_app) {
            _app->setUndoRecorder(UndoRecorderPtr());
        }
        // Entries hold the nodes they touch, which must go before the project resets.
        if (_history) {
            _history->setReplayHook(std::function<void(bool)>());
            _history->clear();
        }
        _edits.reset();
        _editor = nullptr;
        _modify.reset();
        _read.reset();
        SceneQueryPool::instance().releaseIdle();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        _history.reset();
        QThreadPool::globalInstance()->waitForDone();
        std::error_code ignored;
        std::filesystem::remove(_file, ignored);
    }

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, _app->getProject());

        return _app->createNode(args);
    }

    void setProjectRange(int first,
                         int last)
    {
        const std::shared_ptr<KnobInt> range = std::dynamic_pointer_cast<KnobInt>(_app->getProject()->getKnobByName("frameRange"));
        ASSERT_TRUE(range != nullptr);
        range->setValues(first, last, ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
    }

    void showScene()
    {
        ScenePayload payload;
        std::string error;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _modify->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        _viewport->setScene(payload, 1., 24.);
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

    void select(bool prims,
                bool instances,
                int level)
    {
        _viewport->setSelectionLevel(level);
        QStringList paths;
        for (int i = 0; i < 5; ++i) {
            if (prims) {
                paths.push_back(QString::fromUtf8("/World/c%1").arg(i));
            }
            if (instances) {
                paths.push_back(QString::fromUtf8("/World/inst<%1>").arg(i));
            }
        }
        _viewport->setSelection(paths);
    }

    // The stage is only try-locked, and a background reader can hold it after the scene synced;
    // nothing is written when the read finds it busy, so trying again is safe.
    bool arrange(const SceneArrange::Command& command,
                 bool reroll = false)
    {
        const QString busy = QString::fromUtf8("The scene is busy: nothing was arranged");
        QElapsedTimer timer;
        timer.start();
        bool wrote = false;
        do {
            _viewport->setProperty("natronSceneTransformMessage", QString());
            wrote = reroll ? _viewport->rerollSelection(command) : _viewport->arrangeSelection(command);
            if (message() == busy) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
        } while ((message() == busy) && (timer.elapsed() < 30000));

        return wrote;
    }

    QString message() const
    {
        return _viewport->property("natronSceneTransformMessage").toString();
    }

    QString lastText() const
    {
        const QUndoCommand* last = _history->getLastCommand();

        return last ? last->text() : QString();
    }

    AppInstancePtr _app;
    std::unique_ptr<UndoHistory> _history;
    std::filesystem::path _file;
    NodePtr _read, _modify;
    USDModifyPointInstances* _editor = nullptr;
    KnobStringPtr _edits;
    std::shared_ptr<SceneTransformRecorder> _recorder;
    std::unique_ptr<SceneViewport> _viewport;
    int _level = 0;
};

TEST_F(SceneArrangeViewportTest, AlignMinYWritesOnePerPrimEntryForEachMovedPrim)
{
    select(true, false, (int)Settings::eViewer3DSelectionLevelPrims);
    arrange(alignCommand(1, SceneArrange::eAlignMin));

    ASSERT_EQ(1, _recorder->getCount()) << message().toStdString();
    const SceneTransformDrag& drag = _recorder->getLast();
    // c0 already sits on the lowest bottom, so it is not written.
    ASSERT_EQ(4u, drag.prims.size());
    ASSERT_EQ(drag.prims.size(), drag.primDeltas.size());
    for (std::size_t k = 0; k < drag.prims.size(); ++k) {
        const int i = cubeIndex(drag.prims[k].path);
        ASSERT_GE(i, 1) << drag.prims[k].path;
        EXPECT_NEAR(kY[i], drag.prims[k].world[13], 1e-9) << drag.prims[k].path;
        EXPECT_NEAR(-kY[i], drag.primDeltas[k][13], 1e-9) << drag.prims[k].path;
        EXPECT_NEAR(0., drag.primDeltas[k][12], 1e-9) << drag.prims[k].path;
        EXPECT_NEAR(1., drag.primDeltas[k][0], 1e-9) << drag.prims[k].path;
    }
    EXPECT_NEAR(1., drag.frame, 1e-9);
    // Nothing else is pushed around the recorder's write.
    EXPECT_EQ(0, _history->count());
}

TEST_F(SceneArrangeViewportTest, DistributeXByCentresMovesOnlyTheInnerPrims)
{
    select(true, false, (int)Settings::eViewer3DSelectionLevelPrims);
    arrange(distributeCommand(0));

    ASSERT_EQ(1, _recorder->getCount()) << message().toStdString();
    const SceneTransformDrag& drag = _recorder->getLast();
    std::map<std::string, double> moved;
    for (std::size_t k = 0; k < drag.prims.size(); ++k) {
        moved[drag.prims[k].path] = drag.primDeltas[k][12];
    }
    // -6, -4.5, 0, 1, 6 become -6, -3, 0, 3, 6.
    ASSERT_EQ(2u, moved.size());
    EXPECT_NEAR(1.5, moved["/World/c1"], 1e-9);
    EXPECT_NEAR(2., moved["/World/c3"], 1e-9);
}

TEST_F(SceneArrangeViewportTest, AlignAndDistributeNeedTwoItemsButRandomizeWorksOnOne)
{
    _viewport->setSelectionLevel((int)Settings::eViewer3DSelectionLevelPrims);
    _viewport->setSelection(QStringList { QString::fromUtf8("/World/c2") });
    EXPECT_FALSE(arrange(alignCommand(0, SceneArrange::eAlignMax)));
    EXPECT_FALSE(arrange(distributeCommand(0)));
    EXPECT_EQ(0, _recorder->getCount());
    EXPECT_FALSE(message().isEmpty());

    arrange(randomizeCommand(1));
    ASSERT_EQ(1, _recorder->getCount()) << message().toStdString();
    ASSERT_EQ(1u, _recorder->getLast().prims.size());
    EXPECT_EQ(std::string("/World/c2"), _recorder->getLast().prims[0].path);
}

TEST_F(SceneArrangeViewportTest, AlignMinYOnInstancesIsOneUndoableRecordedEdit)
{
    select(false, true, (int)Settings::eViewer3DSelectionLevelInstances);
    const std::string before = _edits->getValue();
    EXPECT_TRUE(arrange(alignCommand(1, SceneArrange::eAlignMin))) << message().toStdString();

    EXPECT_EQ(0, _recorder->getCount());
    ASSERT_EQ(1, _history->count());
    EXPECT_EQ(QString::fromUtf8("Align Min Y"), lastText());
    const std::map<std::int64_t, std::array<double, 3>> moves = recordedMoves(_edits->getValue());
    // Instance 5 already sits on the lowest bottom; the others are keyed by their ids.
    ASSERT_EQ(4u, moves.size()) << _edits->getValue();
    for (int i = 1; i < 5; ++i) {
        const auto found = moves.find(5 + i);
        ASSERT_TRUE(found != moves.end()) << i;
        EXPECT_NEAR(0., found->second[0], 1e-6) << i;
        EXPECT_NEAR(-kY[i], found->second[1], 1e-6) << i;
        EXPECT_NEAR(0., found->second[2], 1e-6) << i;
    }

    _history->undo();
    EXPECT_EQ(before, _edits->getValue());
}

TEST_F(SceneArrangeViewportTest, MixedSelectionWritesPrimsAndInstancesInOneStep)
{
    select(true, true, (int)Settings::eViewer3DSelectionLevelInstances);
    EXPECT_TRUE(arrange(distributeCommand(0))) << message().toStdString();

    ASSERT_EQ(1, _recorder->getCount());
    // Prims and instances share each x, so distributing all ten by centres moves the inner ones.
    EXPECT_FALSE(_recorder->getLast().prims.empty());
    ASSERT_EQ(1, _history->count());
    EXPECT_EQ(QString::fromUtf8("Distribute X"), lastText());
    EXPECT_FALSE(recordedMoves(_edits->getValue()).empty()) << _edits->getValue();
}

TEST_F(SceneArrangeViewportTest, InstancesWithoutAnEditorWriteNothing)
{
    // At the prims level no instance editor is open, so the picked instances cannot be written.
    select(true, true, (int)Settings::eViewer3DSelectionLevelPrims);
    const std::string before = _edits->getValue();

    EXPECT_FALSE(arrange(alignCommand(1, SceneArrange::eAlignMin)));
    EXPECT_EQ(0, _recorder->getCount());
    EXPECT_EQ(0, _history->count());
    EXPECT_EQ(before, _edits->getValue());
    EXPECT_FALSE(message().isEmpty());
}

TEST_F(SceneArrangeViewportTest, InstancesWithoutRecordedTransformsWriteNothing)
{
    const KnobBoolPtr enable = std::dynamic_pointer_cast<KnobBool>(_modify->getKnobByName(kUSDModifyPointInstancesParamEnableTransform));
    ASSERT_TRUE(enable != nullptr);
    enable->setValue(false);
    ASSERT_FALSE(_editor->recordsTransforms());
    select(false, true, (int)Settings::eViewer3DSelectionLevelInstances);
    const std::string before = _edits->getValue();

    EXPECT_FALSE(arrange(alignCommand(1, SceneArrange::eAlignMin)));
    EXPECT_EQ(0, _recorder->getCount());
    EXPECT_EQ(0, _history->count());
    EXPECT_EQ(before, _edits->getValue());
    EXPECT_FALSE(message().isEmpty());
}

TEST_F(SceneArrangeViewportTest, RerollReplacesTheLastRandomizeInPlace)
{
    select(false, true, (int)Settings::eViewer3DSelectionLevelInstances);
    const std::string before = _edits->getValue();

    EXPECT_TRUE(arrange(randomizeCommand(1))) << message().toStdString();
    ASSERT_EQ(1, _history->count());
    const std::string first = _edits->getValue();
    EXPECT_NE(before, first);

    EXPECT_TRUE(arrange(randomizeCommand(2), true)) << message().toStdString();
    ASSERT_EQ(1, _history->count());
    EXPECT_EQ(QString::fromUtf8("Randomize"), lastText());
    const std::string second = _edits->getValue();
    EXPECT_NE(first, second);
    // The second draw starts from where the first did, not from the first's result.
    const std::map<std::int64_t, std::array<double, 3>> moves = recordedMoves(second);
    ASSERT_EQ(5u, moves.size()) << second;
    for (const std::pair<const std::int64_t, std::array<double, 3>>& move : moves) {
        EXPECT_LE(std::abs(move.second[0]), 2. + 1e-6) << move.first;
        EXPECT_NEAR(0., move.second[1], 1e-6) << move.first;
        EXPECT_LE(std::abs(move.second[2]), 2. + 1e-6) << move.first;
    }

    _history->undo();
    EXPECT_EQ(before, _edits->getValue());
}

namespace {
const char* const kTargetSetting = "viewer3DTransformTarget";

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
} // anonymous namespace

// Arranges through the viewer's real write path, into a USDEditTransform whose panel is open.
class SceneArrangeAnimatedTest
    : public SceneArrangeViewportTest {
protected:
    void SetUp() override
    {
        SceneArrangeViewportTest::SetUp();
        if (HasFatalFailure()) {
            return;
        }
        _target = std::dynamic_pointer_cast<KnobChoice>(appPTR->getCurrentSettings()->getKnobByName(kTargetSetting));
        ASSERT_TRUE(_target != nullptr);
        _savedTarget = _target->getValue();
        _target->setValue((int)Settings::eViewer3DTransformTargetOpenEdit);
        setProjectRange(1, 10);

        _edit = create(PLUGINID_NATRON_USDEDITTRANSFORM);
        ASSERT_TRUE(_edit != nullptr);
        ASSERT_TRUE(_edit->connectInput(_modify, 0));
        SceneTransformPolicyTarget::Context context;
        NodeWPtr edit = _edit;
        context.viewedNode = [edit]() {
            return edit.lock();
        };
        context.openEditNode = [edit]() {
            return edit.lock();
        };
        context.evaluationContext = []() {
            return SceneEvaluationContext();
        };
        UndoHistory* history = _history.get();
        context.undoHistory = [history]() {
            return history;
        };
        _policy = std::make_shared<SceneTransformPolicyTarget>(context);
        _viewport->setTransformTarget(_policy);
    }

    void TearDown() override
    {
        if (_viewport) {
            _viewport->setTransformTarget(_recorder);
        }
        _policy.reset();
        if (_target) {
            _target->setValue(_savedTarget);
        }
        _edit.reset();
        SceneArrangeViewportTest::TearDown();
    }

    PXR_NS::UsdStageRefPtr evaluate(const NodePtr& node,
                                    double frame)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    PXR_NS::GfVec3d primAt(const char* path,
                           double frame)
    {
        const PXR_NS::UsdStageRefPtr stage = evaluate(_edit, frame);
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return PXR_NS::GfVec3d(0.);
        }
        const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
        EXPECT_TRUE(bool(xformable)) << path;

        return xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(frame)).ExtractTranslation();
    }

    PXR_NS::GfVec3d instanceAt(std::size_t index,
                               double frame)
    {
        const PXR_NS::UsdStageRefPtr stage = evaluate(_modify, frame);
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return PXR_NS::GfVec3d(0.);
        }
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/anim")));
        PXR_NS::VtMatrix4dArray transforms;
        const PXR_NS::UsdTimeCode time(frame);
        EXPECT_TRUE(instancer && instancer.ComputeInstanceTransformsAtTime(&transforms, time, time));
        EXPECT_LT(index, transforms.size());
        if (index >= transforms.size()) {
            return PXR_NS::GfVec3d(0.);
        }

        return transforms.cdata()[index].ExtractTranslation();
    }

    // The handle drag of path alone by delta at frame, as the viewer commits it.
    bool handleDrag(const char* path,
                    const std::array<double, 16>& delta,
                    double frame)
    {
        const PXR_NS::UsdStageRefPtr stage = evaluate(_edit, frame);
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return false;
        }
        SceneTransformDrag drag;
        PXR_NS::UsdGeomXformCache xforms { PXR_NS::UsdTimeCode(frame) };
        SceneTransformPrim prim;
        SceneTransformWidget::describePrim(stage->GetPrimAtPath(PXR_NS::SdfPath(path)), &xforms, frame, &prim);
        drag.prims.push_back(prim);
        std::copy(delta.begin(), delta.end(), drag.delta);
        drag.tool = SceneTransform::eToolTranslate;
        drag.frame = frame;

        return _policy->commit(drag);
    }

    KnobChoicePtr _target;
    int _savedTarget = 0;
    NodePtr _edit;
    std::shared_ptr<SceneTransformPolicyTarget> _policy;
};

TEST_F(SceneArrangeAnimatedTest, TimeSampledPrimsMoveAsAHandleDragMovesThem)
{
    _viewport->setSelectionLevel((int)Settings::eViewer3DSelectionLevelPrims);
    _viewport->setSelection(QStringList { QString::fromUtf8("/World/a0"), QString::fromUtf8("/World/a1"), QString::fromUtf8("/World/a2") });
    // At frame 1 the bottoms are 0.5, 2.5 and 5.5: a1 moves by -2 and a2 by -5, a0 stays.
    ASSERT_TRUE(arrange(alignCommand(1, SceneArrange::eAlignMin))) << message().toStdString();
    ASSERT_EQ(1, _history->count());
    const KnobStringPtr table = std::dynamic_pointer_cast<KnobString>(_edit->getKnobByName(kUSDEditTransformParamPrimTransforms));
    ASSERT_TRUE(table != nullptr);
    EXPECT_EQ((std::size_t)2, USDEditTransform::decodePrimTransforms(table->getValue()).size()) << table->getValue();
    const PXR_NS::GfVec3d arranged[2][2] = { { primAt("/World/a1", 1.), primAt("/World/a1", 10.) },
                                             { primAt("/World/a2", 1.), primAt("/World/a2", 10.) } };
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(PXR_NS::GfVec3d(2., 1., 0.)[d], arranged[0][0][d], 1e-9) << d;
        EXPECT_NEAR(PXR_NS::GfVec3d(2., 1., 5.)[d], arranged[0][1][d], 1e-9) << d;
        EXPECT_NEAR(PXR_NS::GfVec3d(4., 1., 0.)[d], arranged[1][0][d], 1e-9) << d;
        EXPECT_NEAR(PXR_NS::GfVec3d(4., 1., -4.)[d], arranged[1][1][d], 1e-9) << d;
        EXPECT_NEAR(PXR_NS::GfVec3d(-2., 6., 0.)[d], primAt("/World/a0", 10.)[d], 1e-9) << d;
    }

    // Each prim dragged alone by its arranged move lands where the arrange put it, at both frames.
    const char* const paths[2] = { "/World/a1", "/World/a2" };
    const double moves[2] = { -2., -5. };
    for (int k = 0; k < 2; ++k) {
        SCOPED_TRACE(paths[k]);
        _history->undo();
        ASSERT_TRUE(handleDrag(paths[k], worldMove(0., moves[k], 0.), 1.));
        for (int d = 0; d < 3; ++d) {
            EXPECT_NEAR(arranged[k][0][d], primAt(paths[k], 1.)[d], 1e-9) << d;
            EXPECT_NEAR(arranged[k][1][d], primAt(paths[k], 10.)[d], 1e-9) << d;
        }
    }
}

TEST_F(SceneArrangeAnimatedTest, AnimatedInstancesMoveAsAHandleDragMovesThem)
{
    _viewport->setSelectionLevel((int)Settings::eViewer3DSelectionLevelInstances);
    _viewport->setSelection(QStringList { QString::fromUtf8("/World/anim<0>"), QString::fromUtf8("/World/anim<1>") });
    const std::string before = _edits->getValue();
    // At frame 1 the bottoms are -0.5 and 2.5: instance 21 moves by -3.
    ASSERT_TRUE(arrange(alignCommand(1, SceneArrange::eAlignMin))) << message().toStdString();
    ASSERT_EQ(1, _history->count());

    // What the handle drag of instance 21 alone by the same move records.
    USDModifyPointInstances::InstanceDelta step;
    step.key = 21;
    step.kind = USDModifyPointInstances::eInstanceDeltaMove;
    step.delta = worldMove(0., -3., 0.);
    const std::vector<USDModifyPointInstances::RecordedEdit> dragged
        = USDModifyPointInstances::mergeInstanceDeltas(USDModifyPointInstances::decodeRecordedEdits(before), "/World/anim", { step });
    const std::vector<USDModifyPointInstances::RecordedEdit> written = USDModifyPointInstances::decodeRecordedEdits(_edits->getValue());
    ASSERT_EQ(dragged.size(), written.size()) << _edits->getValue();
    for (std::size_t k = 0; k < written.size(); ++k) {
        EXPECT_EQ(dragged[k].instancer, written[k].instancer) << k;
        EXPECT_EQ(dragged[k].key, written[k].key) << k;
        EXPECT_EQ(dragged[k].duplicate, written[k].duplicate) << k;
        for (int i = 0; i < 16; ++i) {
            EXPECT_NEAR(dragged[k].delta[i], written[k].delta[i], 1e-6) << k << " " << i;
        }
    }

    const PXR_NS::GfVec3d expected[2][2] = { { PXR_NS::GfVec3d(10., 0., 0.), PXR_NS::GfVec3d(10., 5., 0.) },
                                             { PXR_NS::GfVec3d(12., 0., 0.), PXR_NS::GfVec3d(12., 5., 0.) } };
    const double frames[2] = { 1., 10. };
    for (std::size_t i = 0; i < 2; ++i) {
        for (int f = 0; f < 2; ++f) {
            SCOPED_TRACE(frames[f]);
            const PXR_NS::GfVec3d at = instanceAt(i, frames[f]);
            for (int d = 0; d < 3; ++d) {
                EXPECT_NEAR(expected[i][f][d], at[d], 1e-6) << i << " " << d;
            }
        }
    }
}

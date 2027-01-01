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

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKeyed.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
class KeyedStepRecorder
    : public UndoRecorderI {
public:
    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
    }

    int depth = 0;
    std::uint64_t serial = 0;
    std::vector<UndoCommandPtr> commands;
};
} // namespace

class CurveNetKeyedTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* rate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(rate != nullptr);
        rate->setValue(24.);

        CreateNodeArgs args(PLUGINID_CURVE_KEYED, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        node->setScriptName("Keys");
        keyed = dynamic_cast<CurveNetKeyed*>(node->getEffectInstance().get());
        ASSERT_TRUE(keyed != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->setUndoRecorder(UndoRecorderPtr());
        keyed = nullptr;
        node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    static void setRange(CurveNetNode* e,
                         double start,
                         double end)
    {
        KnobChoice* range = dynamic_cast<KnobChoice*>(e->getAttributeKnob(kCurveNetNodeParamRange).get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)CurveNetRangeMode::Custom);
        dynamic_cast<KnobDouble*>(e->getAttributeKnob("start").get())->setValue(start);
        dynamic_cast<KnobDouble*>(e->getAttributeKnob("end").get())->setValue(end);
    }

    static bool cookOf(CurveNetNode* e,
                       CurveNetSampleSet* set,
                       std::string* error)
    {
        CurveNetCookSettings settings;
        if (!e->resolveCookSettings(&settings, error)) {
            return false;
        }

        return e->cook(CurveNetCookContext(settings, std::vector<CurveNetSampleSetConstPtr>()), set, error);
    }

    // Two curves: a keyed 0 at frame 0 and 10 at frame 10, b keyed 3 at frame 5.
    void setTwoCurves()
    {
        std::string error;
        ASSERT_TRUE(keyed->setKeys({ { "a", { { 0., 0. }, { 10., 10. } } }, { "b", { { 5., 3. } } } }, &error)) << error;
    }

    void expectTwoCurves(CurveNetKeyed* e)
    {
        setRange(e, 0., 10.);
        CurveNetSampleSet set;
        std::string error;
        ASSERT_TRUE(cookOf(e, &set, &error)) << error;
        ASSERT_EQ(2u, set.curveCount());
        ASSERT_TRUE(set.find("a") != nullptr);
        ASSERT_TRUE(set.find("b") != nullptr);
        ASSERT_EQ(11u, set.find("a")->sampleCount());
        EXPECT_DOUBLE_EQ(0., set.find("a")->samples()[0]);
        EXPECT_NEAR(5., set.find("a")->samples()[5], 1e-9);
        EXPECT_DOUBLE_EQ(10., set.find("a")->samples()[10]);
        EXPECT_DOUBLE_EQ(3., set.find("b")->samples()[0]);
        EXPECT_DOUBLE_EQ(3., set.find("b")->samples()[10]);
    }

    std::shared_ptr<KeyedStepRecorder> record()
    {
        std::shared_ptr<KeyedStepRecorder> recorder = std::make_shared<KeyedStepRecorder>();
        getApp()->setUndoRecorder(recorder);

        return recorder;
    }

    void undoAll(const std::shared_ptr<KeyedStepRecorder>& recorder)
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }

    void redoAll(const std::shared_ptr<KeyedStepRecorder>& recorder)
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }

    NodePtr node;
    CurveNetKeyed* keyed = nullptr;
};

TEST_F(CurveNetKeyedTest, KeysBecomeCurves)
{
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(keyed->resolveCookSettings(&settings, &error)) << error;
    EXPECT_TRUE(settings.unbounded);

    setTwoCurves();
    EXPECT_EQ((std::vector<std::string> { "a", "b" }), keyed->getCurveNames());
    ASSERT_TRUE(bool(keyed->getCurveKnob("a")));
    EXPECT_TRUE(keyed->getCurveKnob("a")->isAnimated(0));
    expectTwoCurves(keyed);
}

TEST_F(CurveNetKeyedTest, InvalidNamesMakeNothing)
{
    std::string error;
    EXPECT_FALSE(keyed->addCurves({ "ok", "1x" }, &error));
    EXPECT_NE(std::string::npos, error.find("1x")) << error;
    EXPECT_FALSE(keyed->addCurves({ kCurveNetNodeParamExportPrefix }, &error));
    EXPECT_FALSE(keyed->setKeys({ { kCurveNetNodeParamRange, { { 1., 1. } } } }, &error));
    EXPECT_TRUE(keyed->getCurveNames().empty());
}

TEST_F(CurveNetKeyedTest, RemoveAndClearKeys)
{
    std::string error;
    ASSERT_TRUE(keyed->setKeys({ { "a", { { 0., 1. }, { 5., 2. }, { 10., 3. } } } }, &error)) << error;
    EXPECT_TRUE(keyed->removeKeys("a", 4., 11.));
    const KnobDoublePtr a = keyed->getCurveKnob("a");
    ASSERT_TRUE(bool(a));
    EXPECT_EQ(1, a->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_FALSE(keyed->removeKeys("missing", 0., 1.));

    EXPECT_TRUE(keyed->clearCurve("a"));
    EXPECT_FALSE(a->isAnimated(0));
    EXPECT_DOUBLE_EQ(0., a->getValue(0));

    EXPECT_TRUE(keyed->removeCurve("a"));
    EXPECT_TRUE(keyed->getCurveNames().empty());

    setTwoCurves();
    keyed->clear();
    EXPECT_TRUE(keyed->getCurveNames().empty());
}

TEST_F(CurveNetKeyedTest, CurvesSurviveSaveLoad)
{
    setTwoCurves();
    ProjectPtr project = getApp()->getProject();
    keyed = nullptr;
    node.reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-keyed.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    node = project->getNodeByName("Keys");
    ASSERT_TRUE(bool(node));
    keyed = dynamic_cast<CurveNetKeyed*>(node->getEffectInstance().get());
    ASSERT_TRUE(keyed != nullptr);
    EXPECT_EQ((std::vector<std::string> { "a", "b" }), keyed->getCurveNames());
    expectTwoCurves(keyed);
}

TEST_F(CurveNetKeyedTest, SetKeysUndoesAndRedoes)
{
    const std::shared_ptr<KeyedStepRecorder> making = record();
    setTwoCurves();
    EXPECT_EQ(0, making->depth);
    ASSERT_FALSE(making->commands.empty());
    undoAll(making);
    EXPECT_TRUE(keyed->getCurveNames().empty());
    redoAll(making);
    EXPECT_EQ((std::vector<std::string> { "a", "b" }), keyed->getCurveNames());
    expectTwoCurves(keyed);

    const std::shared_ptr<KeyedStepRecorder> editing = record();
    std::string error;
    ASSERT_TRUE(keyed->setKeys({ { "a", { { 20., -4. } } } }, &error)) << error;
    ASSERT_TRUE(bool(keyed->getCurveKnob("a")));
    EXPECT_EQ(3, keyed->getCurveKnob("a")->getKeyFramesCount(ViewIdx(0), 0));
    undoAll(editing);
    EXPECT_EQ(2, keyed->getCurveKnob("a")->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_DOUBLE_EQ(10., keyed->getCurveKnob("a")->getValueAtTime(20., 0));
    redoAll(editing);
    EXPECT_DOUBLE_EQ(-4., keyed->getCurveKnob("a")->getValueAtTime(20., 0));

    const std::shared_ptr<KeyedStepRecorder> removing = record();
    EXPECT_TRUE(keyed->removeCurve("b"));
    EXPECT_EQ((std::vector<std::string> { "a" }), keyed->getCurveNames());
    undoAll(removing);
    ASSERT_EQ((std::vector<std::string> { "a", "b" }), keyed->getCurveNames());
    EXPECT_DOUBLE_EQ(3., keyed->getCurveKnob("b")->getValueAtTime(7., 0));
}

TEST_F(CurveNetKeyedTest, CookFollowsCurveListEdits)
{
    setRange(keyed, 0., 10.);
    CurveNetSampleSet empty;
    std::string error;
    ASSERT_TRUE(cookOf(keyed, &empty, &error)) << error;
    EXPECT_EQ(0u, empty.curveCount());

    const std::shared_ptr<KeyedStepRecorder> making = record();
    setTwoCurves();
    expectTwoCurves(keyed);

    const std::shared_ptr<KeyedStepRecorder> removing = record();
    ASSERT_TRUE(keyed->removeCurve("b"));
    CurveNetSampleSet one;
    ASSERT_TRUE(cookOf(keyed, &one, &error)) << error;
    EXPECT_EQ(1u, one.curveCount());
    EXPECT_TRUE(one.find("a") != nullptr);
    EXPECT_TRUE(one.find("b") == nullptr);

    undoAll(removing);
    expectTwoCurves(keyed);

    keyed->clear();
    CurveNetSampleSet cleared;
    ASSERT_TRUE(cookOf(keyed, &cleared, &error)) << error;
    EXPECT_EQ(0u, cleared.curveCount());

    undoAll(making);
    CurveNetSampleSet undone;
    ASSERT_TRUE(cookOf(keyed, &undone, &error)) << error;
    EXPECT_EQ(0u, undone.curveCount());
}

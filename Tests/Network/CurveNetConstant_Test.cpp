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

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::ProjectPtr;
using NATRON_NAMESPACE::UndoCommandPtr;
using NATRON_NAMESPACE::UndoRecorderI;
using NATRON_NAMESPACE::UndoReplayGuard;
using NATRON_NAMESPACE::UndoStepGuard;
using NATRON_NAMESPACE::UndoTouched;

namespace {
// Keeps what is recorded inside an open step.
class StepRecorder
    : public UndoRecorderI {
public:
    StepRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
    {
    }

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

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
};

std::string
nameKnobOf(int row)
{
    return "row" + std::to_string(row) + "Name";
}

std::string
valueKnobOf(int row)
{
    return "row" + std::to_string(row) + "Value";
}
} // namespace

class CurveNetConstant
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* rate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(rate != nullptr);
        rate->setValue(24.);

        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_CONSTANT, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        useEffectOf(node);
        setRange(effect, 0., 60.);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->setUndoRecorder(NATRON_NAMESPACE::UndoRecorderPtr());
        effect = nullptr;
        node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void useEffectOf(const NodePtr& n)
    {
        effect = dynamic_cast<CurveNetNode*>(n->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
    }

    static void setRange(CurveNetNode* e,
                         double start,
                         double end)
    {
        KnobChoice* range = dynamic_cast<KnobChoice*>(e->getAttributeKnob("curveRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)NATRON_NAMESPACE::CurveNetRangeMode::Custom);
        dynamic_cast<KnobDouble*>(e->getAttributeKnob("start").get())->setValue(start);
        dynamic_cast<KnobDouble*>(e->getAttributeKnob("end").get())->setValue(end);
    }

    static KnobInt* rowCount(const NodePtr& n)
    {
        return dynamic_cast<KnobInt*>(n->getKnobByName("rowCount").get());
    }

    static KnobString* rowName(const NodePtr& n,
                               int row)
    {
        return dynamic_cast<KnobString*>(n->getKnobByName(nameKnobOf(row)).get());
    }

    static KnobDouble* rowValue(const NodePtr& n,
                                int row)
    {
        return dynamic_cast<KnobDouble*>(n->getKnobByName(valueKnobOf(row)).get());
    }

    void setRow(int row,
                const std::string& name,
                double value)
    {
        ASSERT_TRUE(rowName(node, row) != nullptr) << row;
        rowName(node, row)->setValue(name);
        rowValue(node, row)->setValue(value);
    }

    static bool cookOf(CurveNetNode* e,
                       CurveNetSampleSet* set,
                       std::string* error,
                       const std::vector<CurveNetSampleSetConstPtr>& inputs = std::vector<CurveNetSampleSetConstPtr>())
    {
        CurveNetCookSettings settings;
        if (!e->resolveCookSettings(&settings, error)) {
            return false;
        }

        return e->cook(CurveNetCookContext(settings, inputs), set, error);
    }

    bool cook(CurveNetSampleSet* set,
              std::string* error)
    {
        return cookOf(effect, set, error);
    }

    NodePtr node;
    CurveNetNode* effect = nullptr;
};

TEST_F(CurveNetConstant, RowsBecomeCurves)
{
    ASSERT_TRUE(rowCount(node) != nullptr);
    EXPECT_EQ(1, rowCount(node)->getValue());
    rowCount(node)->setValue(2);
    setRow(1, "a", 1.5);
    setRow(2, "b", -2.);

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(&set, &error)) << error;
    ASSERT_EQ(2u, set.curveCount());
    const CurveNetSampleSet::SampledCurve* a = set.find("a");
    const CurveNetSampleSet::SampledCurve* b = set.find("b");
    ASSERT_TRUE(a != nullptr);
    ASSERT_TRUE(b != nullptr);
    ASSERT_EQ(61u, a->sampleCount());
    for (std::size_t i = 0; i < 61; ++i) {
        EXPECT_EQ(1.5, a->samples()[i]);
        EXPECT_EQ(-2., b->samples()[i]);
    }

    rowCount(node)->setValue(0);
    CurveNetSampleSet none;
    ASSERT_TRUE(cook(&none, &error)) << error;
    EXPECT_EQ(0u, none.curveCount());
}

TEST_F(CurveNetConstant, PatternSharesValue)
{
    rowCount(node)->setValue(2);
    setRow(1, "t[xyz]", 2.);
    setRow(2, "s", 5.);
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(&set, &error)) << error;
    ASSERT_EQ(4u, set.curveCount());
    const char* const expectedNames[] = { "tx", "ty", "tz", "s" };
    const double expectedValues[] = { 2., 2., 2., 5. };
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_EQ(expectedNames[c], set.curve(c).name());
        EXPECT_EQ(expectedValues[c], set.curve(c).samples()[30]);
    }
}

TEST_F(CurveNetConstant, AnimatedValueSampledPerFrame)
{
    setRow(1, "a", 0.);
    KnobDouble* value = rowValue(node, 1);
    value->setValueAtTime(0., 1., NATRON_NAMESPACE::ViewSpec::all(), 0);
    value->setValueAtTime(20., 9., NATRON_NAMESPACE::ViewSpec::all(), 0);
    value->setValueAtTime(60., -3., NATRON_NAMESPACE::ViewSpec::all(), 0);
    ASSERT_TRUE(value->isAnimated(0));

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(&set, &error)) << error;
    const CurveNetSampleSet::SampledCurve& curve = set.curve(0);
    ASSERT_EQ(61u, curve.sampleCount());
    for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
        const double frame = curve.frameAtIndex((double)i);
        EXPECT_EQ(value->getValueAtTime(frame, 0), curve.samples()[i]) << frame;
    }
    EXPECT_EQ(1., curve.samples()[0]);
    EXPECT_EQ(9., curve.samples()[20]);
    EXPECT_EQ(-3., curve.samples()[60]);
    EXPECT_NE(curve.samples()[0], curve.samples()[10]);
}

TEST_F(CurveNetConstant, DuplicateNameError)
{
    rowCount(node)->setValue(2);
    setRow(1, "x", 1.);
    setRow(2, "x", 2.);
    CurveNetSampleSet set;
    std::string error;
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("\"x\"")) << error;
    EXPECT_EQ(0u, set.curveCount());

    setRow(2, "y", 2.);
    CurveNetSampleSet fixed;
    EXPECT_TRUE(cook(&fixed, &error)) << error;

    setRow(2, "[xy]", 2.);
    CurveNetSampleSet viaPattern;
    EXPECT_FALSE(cook(&viaPattern, &error));
    EXPECT_NE(std::string::npos, error.find("\"x\"")) << error;
}

TEST_F(CurveNetConstant, RowsSurviveSaveLoadAndUndo)
{
    ProjectPtr project = getApp()->getProject();
    rowCount(node)->setValue(3);
    setRow(1, "a", 1.);
    setRow(2, "t[xy]", 2.);
    setRow(3, "c", 0.);
    rowValue(node, 3)->setValueAtTime(0., 1., NATRON_NAMESPACE::ViewSpec::all(), 0);
    rowValue(node, 3)->setValueAtTime(60., 7., NATRON_NAMESPACE::ViewSpec::all(), 0);
    const std::string scriptName = node->getScriptName();
    node.reset();
    effect = nullptr;

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-constant.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(scriptName);
    ASSERT_TRUE(bool(loaded));
    ASSERT_TRUE(rowCount(loaded) != nullptr);
    EXPECT_EQ(3, rowCount(loaded)->getValue());
    ASSERT_TRUE(rowName(loaded, 3) != nullptr);
    EXPECT_TRUE(rowName(loaded, 4) == nullptr);
    EXPECT_EQ("t[xy]", rowName(loaded, 2)->getValue());
    CurveNetNode* loadedEffect = dynamic_cast<CurveNetNode*>(loaded->getEffectInstance().get());
    ASSERT_TRUE(loadedEffect != nullptr);
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cookOf(loadedEffect, &set, &error)) << error;
    ASSERT_EQ(4u, set.curveCount());
    EXPECT_EQ(1., set.find("a")->samples()[10]);
    EXPECT_EQ(2., set.find("ty")->samples()[10]);
    EXPECT_EQ(1., set.find("c")->samples()[0]);
    EXPECT_EQ(7., set.find("c")->samples()[60]);

    // Undoing a lowered row count brings the row back with its name and animation.
    node = loaded;
    effect = loadedEffect;
    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);
    {
        UndoStepGuard step(getApp(), "test");
        rowCount(node)->setValue(1);
    }
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_TRUE(rowName(node, 2) == nullptr);
    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_EQ(3, rowCount(node)->getValue());
    ASSERT_TRUE(rowName(node, 3) != nullptr);
    EXPECT_EQ("t[xy]", rowName(node, 2)->getValue());
    EXPECT_EQ("c", rowName(node, 3)->getValue());
    EXPECT_TRUE(rowValue(node, 3)->isAnimated(0));
    EXPECT_EQ(7., rowValue(node, 3)->getValueAtTime(60., 0));
    CurveNetSampleSet undone;
    ASSERT_TRUE(cook(&undone, &error)) << error;
    EXPECT_EQ(4u, undone.curveCount());
    recorder->commands.clear();
}

TEST_F(CurveNetConstant, AddsToMatchingInputCurve)
{
    setRow(1, "a", 2.);
    CurveNetSampleSet input;
    std::string error;
    CurveNetDescription same;
    same.name = "a";
    same.startFrame = 0.;
    same.sampleRate = 24.;
    same.fps = 24.;
    same.samples.assign(61, 5.);
    ASSERT_TRUE(input.addCurve(std::move(same), &error)) << error;
    const CurveNetSampleSetConstPtr inputPtr(new CurveNetSampleSet(std::move(input)));

    CurveNetSampleSet set;
    ASSERT_TRUE(cookOf(effect, &set, &error, std::vector<CurveNetSampleSetConstPtr>(1, inputPtr))) << error;
    ASSERT_EQ(1u, set.curveCount());
    EXPECT_EQ(7., set.curve(0).samples()[12]);
}

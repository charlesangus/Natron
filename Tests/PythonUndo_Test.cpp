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

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

// Keeps what is recorded, the way the window's history would within one step.
class CollectingRecorder
    : public UndoRecorderI {
public:
    CollectingRecorder()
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
                        const UndoTouched& touched) OVERRIDE FINAL
    {
        commands.push_back(command);
        NodePtr node = touched.nodes.empty() ? NodePtr() : touched.nodes.front();
        if (!node && !touched.knobs.empty()) {
            // A knob-only record is attributed to its holder's node, as the real recorder's scope does.
            EffectInstance* effect = dynamic_cast<EffectInstance*>(touched.knobs.front()->getHolder());
            node = effect ? effect->getNode() : NodePtr();
        }
        touchedNodes.push_back(node);
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
    std::vector<NodePtr> touchedNodes;
};

class PythonUndo
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        recorder = std::make_shared<CollectingRecorder>();
        getApp()->setUndoRecorder(recorder);
    }

    virtual void TearDown() OVERRIDE
    {
        // Records of removed or undone nodes destroy them, which must happen before the reset.
        recorder->commands.clear();
        recorder->touchedNodes.clear();
        getApp()->setUndoRecorder(UndoRecorderPtr());
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createBlur()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
        // Whatever node creation recorded is not under test.
        recorder->commands.clear();
        recorder->touchedNodes.clear();

        return node;
    }

    std::string py(const NodePtr& node) const
    {
        return getApp()->getAppIDString() + "." + node->getFullyQualifiedName();
    }

    // Runs script as one step, the way the Script Editor does.
    bool runStep(const std::string& script)
    {
        UndoStepGuard step(getApp(), "test");

        return run(script);
    }

    bool run(const std::string& script)
    {
        std::string error;
        std::string output;
        bool ok = interpretPythonScript(script, &error, &output);
        if (!ok) {
            ADD_FAILURE() << script << "\n"
                          << error;
        }

        return ok;
    }

    // Without a recorder the destroy is not blocking: while render threads are still winding down it
    // completes from a queued signal, so the events must run before the node can be expected gone.
    void waitUntilDestroyed(const NodeWPtr& weak,
                            const std::string& name)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
            NodePtr pending = weak.lock();
            if (getApp()->getProject()->getNodeByName(name) == nullptr && (!pending || !pending->isActivated())) {
                return;
            }
            pending.reset();
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void undoAll()
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }

    void redoAll()
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }

    static KnobDoublePtr sizeOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kBlurParamSize));
    }

    static KnobBoolPtr cropOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kBlurParamCropToFormat));
    }

    std::shared_ptr<CollectingRecorder> recorder;
};
} // anon namespace

TEST_F(PythonUndo, DestroyMarksTheLostLiveTextureAndUndoClearsIt)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    ASSERT_TRUE(constant && material);
    recorder->commands.clear();
    recorder->touchedNodes.clear();
    ASSERT_TRUE(material->connectInput(constant, kUSDPreviewSurfaceInputDiffuseColor));
    const KnobStringPtr deleted = std::dynamic_pointer_cast<KnobString>(material->getKnobByName(kSceneParamDeletedTextureSources));
    ASSERT_TRUE(deleted != nullptr);
    const std::string name = constant->getFullyQualifiedName();

    ASSERT_TRUE(runStep(py(constant) + ".destroy()\n"));
    EXPECT_FALSE(material->getInput(kUSDPreviewSurfaceInputDiffuseColor));
    EXPECT_NE(std::string::npos, deleted->getValue().find(name)) << deleted->getValue();

    undoAll();
    EXPECT_EQ(constant, material->getInput(kUSDPreviewSurfaceInputDiffuseColor));
    EXPECT_TRUE(deleted->getValue().empty()) << deleted->getValue();

    redoAll();
    EXPECT_NE(std::string::npos, deleted->getValue().find(name)) << deleted->getValue();

    undoAll();
    EXPECT_TRUE(deleted->getValue().empty()) << deleted->getValue();
}

TEST_F(PythonUndo, DestroyKeepsTheNodeAndUndoReconnectsIt)
{
    NodePtr input = createBlur();
    NodePtr removed = createBlur();
    NodePtr output = createBlur();
    ASSERT_TRUE(input && removed && output);
    ASSERT_TRUE(removed->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(removed, 0));
    NodeWPtr weakRemoved = removed;
    const std::string removedPy = py(removed);
    removed.reset();

    ASSERT_TRUE(runStep(removedPy + ".destroy()\n"));
    ASSERT_EQ((std::size_t)1, recorder->commands.size());
    NodePtr kept = weakRemoved.lock();
    ASSERT_TRUE(kept != nullptr);
    EXPECT_FALSE(kept->isActivated());
    // Destroying reconnects the output to the removed node's input.
    EXPECT_EQ(input, output->getInput(0));

    undoAll();
    EXPECT_TRUE(kept->isActivated());
    EXPECT_EQ(kept, output->getInput(0));
    EXPECT_EQ(input, kept->getInput(0));

    redoAll();
    EXPECT_FALSE(kept->isActivated());
    EXPECT_EQ(input, output->getInput(0));

    undoAll();
    EXPECT_TRUE(kept->isActivated());
    EXPECT_EQ(kept, output->getInput(0));
}

TEST_F(PythonUndo, WithoutARecorderDestroyDestroys)
{
    NodePtr node = createBlur();
    ASSERT_TRUE(node != nullptr);
    getApp()->setUndoRecorder(UndoRecorderPtr());
    const std::string name = node->getScriptName();
    NodeWPtr weak = node;
    const std::string nodePy = py(node);
    node.reset();

    ASSERT_TRUE(runStep(nodePy + ".destroy()\n"));
    EXPECT_TRUE(recorder->commands.empty());

    waitUntilDestroyed(weak, name);
    EXPECT_FALSE(getApp()->getProject()->getNodeByName(name) != nullptr);
    NodePtr still = weak.lock();
    EXPECT_TRUE(!still || !still->isActivated());
}

// Without a recorder a live node's destroy completes from its watcher. Once its processing has
// quit, the destroy completes before it returns, so the inputs are checked without running events.
TEST_F(PythonUndo, WithoutARecorderDestroyOfAQuitNodeReconnectsTheOutputAtOnce)
{
    NodePtr input = createBlur();
    NodePtr removed = createBlur();
    NodePtr output = createBlur();
    ASSERT_TRUE(input && removed && output);
    ASSERT_TRUE(removed->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(removed, 0));
    getApp()->setUndoRecorder(UndoRecorderPtr());
    removed->quitAnyProcessing_blocking(false);
    ASSERT_TRUE(removed->areAllProcessingThreadsQuit());
    NodeWPtr weak = removed;
    const std::string removedPy = py(removed);
    removed.reset();

    ASSERT_TRUE(run(removedPy + ".destroy()\n"));
    NodePtr still = weak.lock();
    EXPECT_TRUE(!still || !still->isActivated());
    EXPECT_EQ(input, output->getInput(0));
}

TEST_F(PythonUndo, WithoutARecorderDestroyFalseOfAQuitNodeLeavesTheOutputDisconnected)
{
    NodePtr input = createBlur();
    NodePtr removed = createBlur();
    NodePtr output = createBlur();
    ASSERT_TRUE(input && removed && output);
    ASSERT_TRUE(removed->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(removed, 0));
    getApp()->setUndoRecorder(UndoRecorderPtr());
    removed->quitAnyProcessing_blocking(false);
    ASSERT_TRUE(removed->areAllProcessingThreadsQuit());
    NodeWPtr weak = removed;
    const std::string removedPy = py(removed);
    removed.reset();

    ASSERT_TRUE(run(removedPy + ".destroy(False)\n"));
    NodePtr still = weak.lock();
    EXPECT_TRUE(!still || !still->isActivated());
    EXPECT_FALSE(output->getInput(0));
}

TEST_F(PythonUndo, WithoutARecorderDestroyOfAQuitUnfedNodeLeavesTheOutputDisconnected)
{
    NodePtr removed = createBlur();
    NodePtr output = createBlur();
    ASSERT_TRUE(removed && output);
    ASSERT_TRUE(output->connectInput(removed, 0));
    getApp()->setUndoRecorder(UndoRecorderPtr());
    removed->quitAnyProcessing_blocking(false);
    ASSERT_TRUE(removed->areAllProcessingThreadsQuit());
    NodeWPtr weak = removed;
    const std::string removedPy = py(removed);
    removed.reset();

    ASSERT_TRUE(run(removedPy + ".destroy()\n"));
    NodePtr still = weak.lock();
    EXPECT_TRUE(!still || !still->isActivated());
    EXPECT_FALSE(output->getInput(0));
}

TEST_F(PythonUndo, WithoutARecorderDeferredDestroyReconnectsTheOutput)
{
    NodePtr input = createBlur();
    NodePtr removed = createBlur();
    NodePtr output = createBlur();
    ASSERT_TRUE(input && removed && output);
    ASSERT_TRUE(removed->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(removed, 0));
    getApp()->setUndoRecorder(UndoRecorderPtr());
    const std::string name = removed->getScriptName();
    NodeWPtr weak = removed;
    const std::string removedPy = py(removed);
    removed.reset();

    ASSERT_TRUE(run(removedPy + ".destroy()\n"));
    waitUntilDestroyed(weak, name);
    EXPECT_FALSE(getApp()->getProject()->getNodeByName(name) != nullptr);
    EXPECT_EQ(input, output->getInput(0));
}

TEST_F(PythonUndo, CreateNodeUndoesAndRedoes)
{
    const std::string script = "n = " + getApp()->getAppIDString() + ".createNode(\"" PLUGINID_NATRON_BLUR "\")\n";
    ASSERT_TRUE(runStep(script));
    ASSERT_EQ((std::size_t)1, recorder->commands.size());
    NodePtr created = recorder->touchedNodes.front();
    ASSERT_TRUE(created != nullptr);
    EXPECT_TRUE(created->isActivated());

    undoAll();
    EXPECT_FALSE(created->isActivated());
    redoAll();
    EXPECT_TRUE(created->isActivated());
}

TEST_F(PythonUndo, ConnectAndRenameAreRestored)
{
    NodePtr a = createBlur();
    NodePtr b = createBlur();
    ASSERT_TRUE(a && b);
    const std::string name = b->getScriptName();
    const std::string label = b->getLabel();
    const std::string bPy = py(b);

    ASSERT_TRUE(runStep(bPy + ".connectInput(0, " + py(a) + ")\n" + bPy + ".setLabel(\"Renamed label\")\n" + bPy + ".setScriptName(\"Renamed\")\n"));
    EXPECT_EQ(a, b->getInput(0));
    EXPECT_EQ(std::string("Renamed"), b->getScriptName());

    undoAll();
    EXPECT_FALSE(b->getInput(0) != nullptr);
    EXPECT_EQ(name, b->getScriptName());
    EXPECT_EQ(label, b->getLabel());

    redoAll();
    EXPECT_EQ(a, b->getInput(0));
    EXPECT_EQ(std::string("Renamed"), b->getScriptName());
    EXPECT_EQ(std::string("Renamed label"), b->getLabel());
}

TEST_F(PythonUndo, ValuesKeyframesExpressionsAndLinksAreRestoredExactly)
{
    NodePtr target = createBlur();
    NodePtr source = createBlur();
    ASSERT_TRUE(target && source);
    KnobDoublePtr size = sizeOf(target);
    KnobBoolPtr crop = cropOf(target);
    ASSERT_TRUE(size && crop);
    const double before0 = size->getValue(0);
    const double before1 = size->getValue(1);
    const bool cropBefore = crop->getValue(0);
    const std::string t = py(target);

    ASSERT_TRUE(runStep(t + ".size.setValue(3.0, 0)\n" + t + ".size.setValueAtTime(1.0, 1, 0)\n" + t + ".size.setValueAtTime(2.0, 10, 0)\n" + t + ".size.setExpression(\"4.5\", False, 1)\n" + t + ".getParam(\"" kBlurParamCropToFormat "\").linkTo(" + py(source) + ".getParam(\"" kBlurParamCropToFormat "\"), 0, 0)\n"));
    ASSERT_EQ(2, size->getKeyFramesCount(ViewSpec::current(), 0));
    ASSERT_EQ(std::string("4.5"), size->getExpression(1));
    ASSERT_TRUE(crop->isLinked(0));

    undoAll();
    EXPECT_EQ(0, size->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_EQ(before0, size->getValue(0));
    EXPECT_EQ(before1, size->getValue(1));
    EXPECT_TRUE(size->getExpression(1).empty());
    EXPECT_FALSE(crop->isLinked(0));
    EXPECT_EQ(cropBefore, crop->getValue(0));

    redoAll();
    EXPECT_EQ(2, size->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_EQ(std::string("4.5"), size->getExpression(1));
    EXPECT_TRUE(crop->isLinked(0));

    undoAll();
    EXPECT_EQ(0, size->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_FALSE(crop->isLinked(0));
}

// Undoing an unlink links the knob back with the shared value; redoing it unlinks it again with the
// value it had of its own.
TEST_F(PythonUndo, UnlinkingAndRelinkingAreRestoredExactly)
{
    NodePtr target = createBlur();
    NodePtr source = createBlur();
    ASSERT_TRUE(target && source);
    KnobDoublePtr size = sizeOf(target);
    KnobDoublePtr sourceSize = sizeOf(source);
    ASSERT_TRUE(size && sourceSize);
    ASSERT_TRUE(size->linkTo(-1, sourceSize, -1));
    sourceSize->setValue(7.0, ViewSpec::all(), 0);
    ASSERT_EQ(7.0, size->getValue(0));

    const std::string t = py(target);
    ASSERT_TRUE(runStep(t + ".size.unlink()\n" + t + ".size.setValue(2.0, 0)\n"));
    ASSERT_FALSE(size->isLinked(0));
    ASSERT_EQ(2.0, size->getValue(0));
    ASSERT_EQ(7.0, sourceSize->getValue(0));

    undoAll();
    EXPECT_TRUE(size->isLinked(0));
    EXPECT_EQ(7.0, size->getValue(0));
    sourceSize->setValue(8.0, ViewSpec::all(), 0);
    EXPECT_EQ(8.0, size->getValue(0));

    redoAll();
    EXPECT_FALSE(size->isLinked(0));
    EXPECT_TRUE(size->hasRelinkableGroups());
    EXPECT_EQ(2.0, size->getValue(0));
    EXPECT_EQ(8.0, sourceSize->getValue(0));

    recorder->commands.clear();
    ASSERT_TRUE(runStep(t + ".size.relink()\n"));
    EXPECT_TRUE(size->isLinked(0));
    EXPECT_EQ(8.0, size->getValue(0));

    undoAll();
    EXPECT_FALSE(size->isLinked(0));
    EXPECT_EQ(2.0, size->getValue(0));
}

// Undoing a Python edit of a linked knob restores the value it had in every knob of the group, and the
// knobs stay linked.
TEST_F(PythonUndo, UndoingAnEditOfALinkedKnobRestoresTheWholeGroup)
{
    NodePtr target = createBlur();
    NodePtr source = createBlur();
    NodePtr other = createBlur();
    ASSERT_TRUE(target && source && other);
    KnobDoublePtr size = sizeOf(target);
    KnobDoublePtr sourceSize = sizeOf(source);
    KnobDoublePtr otherSize = sizeOf(other);
    ASSERT_TRUE(size && sourceSize && otherSize);
    ASSERT_TRUE(size->linkTo(-1, sourceSize, -1));
    ASSERT_TRUE(otherSize->linkTo(-1, sourceSize, -1));
    sourceSize->setValue(7.0, ViewSpec::all(), 0);
    ASSERT_EQ(7.0, otherSize->getValue(0));

    ASSERT_TRUE(runStep(py(target) + ".size.setValue(3.0, 0)\n"));
    ASSERT_EQ(3.0, sourceSize->getValue(0));
    ASSERT_EQ(3.0, otherSize->getValue(0));

    undoAll();
    EXPECT_TRUE(size->isLinked(0));
    EXPECT_EQ(7.0, size->getValue(0));
    EXPECT_EQ(7.0, sourceSize->getValue(0));
    EXPECT_EQ(7.0, otherSize->getValue(0));
    sourceSize->setValue(8.0, ViewSpec::all(), 0);
    EXPECT_EQ(8.0, size->getValue(0));
    EXPECT_EQ(8.0, otherSize->getValue(0));

    redoAll();
    EXPECT_EQ(3.0, size->getValue(0));
    EXPECT_EQ(3.0, sourceSize->getValue(0));
    EXPECT_EQ(3.0, otherSize->getValue(0));
}

TEST_F(PythonUndo, AKeyframeLoopIsOneRecord)
{
    NodePtr node = createBlur();
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(runStep("for i in range(100):\n    " + py(node) + ".size.setValueAtTime(float(i), i, 0)\n"));
    EXPECT_EQ((std::size_t)1, recorder->commands.size());
    EXPECT_EQ(100, sizeOf(node)->getKeyFramesCount(ViewSpec::current(), 0));

    undoAll();
    EXPECT_EQ(0, sizeOf(node)->getKeyFramesCount(ViewSpec::current(), 0));
}

TEST_F(PythonUndo, EachStepRecordsTheKnobAgain)
{
    NodePtr node = createBlur();
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(runStep(py(node) + ".size.setValue(2.0, 0)\n"));
    ASSERT_TRUE(runStep(py(node) + ".size.setValue(5.0, 0)\n"));
    ASSERT_EQ((std::size_t)2, recorder->commands.size());

    UndoReplayGuard replaying(getApp());
    recorder->commands.back()->undo();
    EXPECT_EQ(2.0, sizeOf(node)->getValue(0));
}

TEST_F(PythonUndo, UserParamsRoundTrip)
{
    NodePtr node = createBlur();
    ASSERT_TRUE(node != nullptr);
    const std::string n = py(node);

    ASSERT_TRUE(runStep(n + ".createDoubleParam(\"pyUndoParam\", \"Py Undo Param\")\n" + n + ".refreshUserParamsGUI()\n"));
    ASSERT_TRUE(node->getKnobByName("pyUndoParam") != nullptr);
    undoAll();
    EXPECT_FALSE(node->getKnobByName("pyUndoParam") != nullptr);
    redoAll();
    ASSERT_TRUE(node->getKnobByName("pyUndoParam") != nullptr);

    recorder->commands.clear();
    ASSERT_TRUE(runStep(n + ".removeParam(" + n + ".getParam(\"pyUndoParam\"))\n"));
    EXPECT_FALSE(node->getKnobByName("pyUndoParam") != nullptr);
    undoAll();
    EXPECT_TRUE(node->getKnobByName("pyUndoParam") != nullptr);
}

TEST_F(PythonUndo, NothingIsRecordedOutsideAStepUnderSuppressionOrWhileCreatingANodeTree)
{
    NodePtr node = createBlur();
    ASSERT_TRUE(node != nullptr);
    const std::string script = py(node) + ".size.setValue(6.0, 0)\n";

    ASSERT_TRUE(run(script));
    EXPECT_TRUE(recorder->commands.empty());

    {
        UndoStepGuard step(getApp(), "test");
        UndoSuppressGuard suppressed(getApp());
        ASSERT_TRUE(run(script));
    }
    EXPECT_TRUE(recorder->commands.empty());

    {
        // What PyPlugs and toolsets run while they build their nodes.
        UndoStepGuard step(getApp(), "test");
        CreatingNodeTreeFlag_RAII creating(getApp());
        ASSERT_TRUE(run(script));
    }
    EXPECT_TRUE(recorder->commands.empty());
}

// A Python write to a shape's own parameter is recorded in its step for the shape's node, on a
// selected and an unselected shape alike, and undoing the step gives the shape its value back.
TEST_F(PythonUndo, AShapeParameterWriteUndoesInOneStep)
{
    NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_TRUE(bool(roto));
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_TRUE(bool(context));
    BezierPtr selected = context->makeSquare(0., 0., 10., context->getTimelineCurrentTime());
    BezierPtr unselected = context->makeSquare(30., 0., 10., context->getTimelineCurrentTime());
    ASSERT_TRUE(selected && unselected);
    ASSERT_TRUE(selected->setScriptName("selectedShape"));
    ASSERT_TRUE(unselected->setScriptName("unselectedShape"));
    context->clearSelection(RotoItem::eSelectionReasonOther);
    context->select(selected, RotoItem::eSelectionReasonOther);
    KnobDoublePtr shown = std::dynamic_pointer_cast<KnobDouble>(roto->getKnobByName("opacity"));
    ASSERT_TRUE(bool(shown));
    recorder->commands.clear();
    recorder->touchedNodes.clear();
    const std::string shapes = "r = " + py(roto) + ".getRotoContext()\n";

    ASSERT_TRUE(runStep(shapes + "r.getItemByName(\"selectedShape\").getParam(\"opacity\").set(0.25)\n"));
    EXPECT_DOUBLE_EQ(0.25, selected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(1., unselected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.25, shown->getValue());
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_EQ(roto, recorder->touchedNodes.front());
    undoAll();
    EXPECT_DOUBLE_EQ(1., selected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(1., shown->getValue());
    redoAll();
    EXPECT_DOUBLE_EQ(0.25, selected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(1., unselected->getOpacityKnob()->getValue());

    recorder->commands.clear();
    recorder->touchedNodes.clear();
    ASSERT_TRUE(runStep(shapes + "r.getItemByName(\"unselectedShape\").getParam(\"opacity\").set(0.5)\n"));
    EXPECT_DOUBLE_EQ(0.5, unselected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.25, selected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.25, shown->getValue());
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_EQ(roto, recorder->touchedNodes.front());
    undoAll();
    EXPECT_DOUBLE_EQ(1., unselected->getOpacityKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.25, selected->getOpacityKnob()->getValue());
    redoAll();
    EXPECT_DOUBLE_EQ(0.5, unselected->getOpacityKnob()->getValue());
    context->clearSelection(RotoItem::eSelectionReasonOther);
}

// A write through a shape's own accessor is one undo step on the roto node, as one through
// getParam() is.
TEST_F(PythonUndo, AShapeAccessorWriteUndoesInOneStep)
{
    NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_TRUE(bool(roto));
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_TRUE(bool(context));
    BezierPtr shape = context->makeSquare(0., 0., 10., context->getTimelineCurrentTime());
    ASSERT_TRUE(bool(shape));
    ASSERT_TRUE(shape->setScriptName("accessedShape"));
    context->clearSelection(RotoItem::eSelectionReasonOther);
    const double feather = shape->getFeatherKnob()->getValue();
    recorder->commands.clear();
    recorder->touchedNodes.clear();
    const std::string item = "b = " + py(roto) + ".getRotoContext().getItemByName(\"accessedShape\")\n";

    ASSERT_TRUE(runStep(item + "b.getOpacityParam().set(0.25)\n"));
    EXPECT_DOUBLE_EQ(0.25, shape->getOpacityKnob()->getValue());
    ASSERT_EQ(1u, recorder->commands.size());
    ASSERT_EQ(1u, recorder->touchedNodes.size());
    EXPECT_EQ(roto, recorder->touchedNodes.front());
    undoAll();
    EXPECT_DOUBLE_EQ(1., shape->getOpacityKnob()->getValue());
    redoAll();
    EXPECT_DOUBLE_EQ(0.25, shape->getOpacityKnob()->getValue());

    recorder->commands.clear();
    recorder->touchedNodes.clear();
    ASSERT_NE(7.5, feather);
    ASSERT_TRUE(runStep(item + "b.getFeatherDistanceParam().set(7.5)\n"));
    EXPECT_DOUBLE_EQ(7.5, shape->getFeatherKnob()->getValue());
    ASSERT_EQ(1u, recorder->commands.size());
    undoAll();
    EXPECT_DOUBLE_EQ(feather, shape->getFeatherKnob()->getValue());
    EXPECT_DOUBLE_EQ(0.25, shape->getOpacityKnob()->getValue());
}

// A rejected expression clears the Roto node's previous one, and undoing the step gives it back whole.
TEST_F(PythonUndo, UndoingARejectedRotoNodeExpressionRestoresThePreviousOne)
{
    NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_TRUE(bool(roto));
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_TRUE(bool(context));
    BezierPtr shape = context->makeSquare(0., 0., 10., context->getTimelineCurrentTime());
    ASSERT_TRUE(bool(shape));
    context->select(shape, RotoItem::eSelectionReasonOther);
    const std::string param = py(roto) + ".getParam('opacity')";
    KnobIPtr nodeKnob = roto->getKnobByName("opacity");
    ASSERT_TRUE(bool(nodeKnob));

    ASSERT_TRUE(runStep("assert " + param + ".setExpression('0.5', False, 0)\n"));
    ASSERT_EQ(std::string("0.5"), nodeKnob->getExpression(0));
    recorder->commands.clear();
    recorder->touchedNodes.clear();

    const std::uint64_t serialBefore = recorder->serial;
    ASSERT_TRUE(runStep("assert not " + param + ".setExpression('this is not python', False, 0)\n"));
    ASSERT_NE(std::string("0.5"), nodeKnob->getExpression(0));
    // One undo step holds a command per knob changed: the node's and the selected shape's.
    EXPECT_EQ(serialBefore + 1, recorder->serial);
    ASSERT_EQ(2u, recorder->commands.size());
    EXPECT_EQ(roto, recorder->touchedNodes.front());
    EXPECT_EQ(roto, recorder->touchedNodes.back());

    undoAll();
    EXPECT_EQ(std::string("0.5"), nodeKnob->getExpression(0));
    EXPECT_EQ(std::string("0.5"), shape->getOpacityKnob()->getExpression(0));
    context->clearSelection(RotoItem::eSelectionReasonOther);
}

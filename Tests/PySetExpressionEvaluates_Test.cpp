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

#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QObject>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

/*
 * A Python setExpression evaluates the change like the GUI's expression edit: the node's
 * onParamChanged callback runs as a user edit and its content hash moves. Value-changed callbacks
 * are not held back by beginChanges(), as for setValue; only the render request is, and it
 * comes once, from the outermost endChanges().
 */
class PySetExpressionEvaluatesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    std::string py(const NodePtr& node) const
    {
        return getApp()->getAppIDString() + "." + node->getFullyQualifiedName();
    }

    void run(const std::string& script)
    {
        std::string error, output;

        EXPECT_TRUE(interpretPythonScript(script, &error, &output)) << script << "\n"
                                                                    << error;
    }

    NodePtr createConstantWithCallback()
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        if (!constant) {
            return constant;
        }
        run("m424_calls = []\n"
            "def m424_param_changed(thisParam, thisNode, thisGroup, app, userEdited):\n"
            "    m424_calls.append((thisParam.getScriptName(), userEdited))\n"
            + py(constant) + ".getParam('onParamChanged').setValue('m424_param_changed')\n"
                             "del m424_calls[:]\n");

        return constant;
    }

    // The engine must outlive the connection, so it is handed back to the caller.
    RenderEnginePtr countRenderRequests(const NodePtr& source,
                                        QObject* receiver,
                                        int* renderRequests)
    {
        NodePtr viewerNode = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
        if (!viewerNode) {
            return RenderEnginePtr();
        }
        connectNodes(source, viewerNode, 0, true);
        ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get());
        if (!viewer) {
            return RenderEnginePtr();
        }
        RenderEnginePtr engine = viewer->getRenderEngine();
        if (engine) {
            QObject::connect(engine.get(), &RenderEngine::currentFrameRenderRequestPosted, receiver, [renderRequests]() { ++*renderRequests; }, Qt::DirectConnection);
        }

        return engine;
    }
};

TEST_F(PySetExpressionEvaluatesTest, SetAndClearFromPythonEvaluateOnceAsUserEdits)
{
    NodePtr constant = createConstantWithCallback();
    ASSERT_TRUE(constant != nullptr);

    constant->refreshHashNow();
    const U64 original = constant->getContentHash();

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('0.25', False, 0)\n"
                                "assert m424_calls == [('" kConstantParamColor "', False)], m424_calls\n");
    constant->refreshHashNow();
    const U64 withExpression = constant->getContentHash();
    EXPECT_NE(original, withExpression);

    run("del m424_calls[:]\n"
        "assert c.setExpression('', False, 0)\n"
        "assert m424_calls == [('" kConstantParamColor "', False)], m424_calls\n");
    constant->refreshHashNow();
    EXPECT_EQ(original, constant->getContentHash());
}

TEST_F(PySetExpressionEvaluatesTest, SettingTheSameExpressionAgainLeavesTheHash)
{
    NodePtr constant = createConstantWithCallback();
    ASSERT_TRUE(constant != nullptr);

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('frame * 0.0 + 0.5', False, 1)\n");
    constant->refreshHashNow();
    const U64 first = constant->getContentHash();

    run("assert c.setExpression('frame * 0.0 + 0.5', False, 1)\n");
    constant->refreshHashNow();
    EXPECT_EQ(first, constant->getContentHash());
}

TEST_F(PySetExpressionEvaluatesTest, ABeginEndChangesBatchRequestsOneRenderAtTheEnd)
{
    NodePtr constant = createConstantWithCallback();
    NodePtr viewerNode = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
    ASSERT_TRUE(constant != nullptr);
    ASSERT_TRUE(viewerNode != nullptr);
    connectNodes(constant, viewerNode, 0, true);

    ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get());
    ASSERT_TRUE(viewer != nullptr);
    RenderEnginePtr engine = viewer->getRenderEngine();
    ASSERT_TRUE(engine != nullptr);

    int renderRequests = 0;
    QObject receiver;
    QObject::connect(engine.get(), &RenderEngine::currentFrameRenderRequestPosted, &receiver, [&renderRequests]() { ++renderRequests; }, Qt::DirectConnection);

    run("n = " + py(constant) + "\n"
                                "c = n.getParam('" kConstantParamColor "')\n"
                                "n.beginChanges()\n"
                                "c.setValue(0.1, 0)\n"
                                "c.setValue(0.2, 1)\n"
                                "c.setValue(0.3, 2)\n"
                                "m424_set_value_calls = len(m424_calls)\n"
                                "n.endChanges()\n"
                                "del m424_calls[:]\n");
    const int setValueRenderRequests = renderRequests;
    EXPECT_EQ(1, setValueRenderRequests);

    renderRequests = 0;
    run("n.beginChanges()\n"
        "assert c.setExpression('0.1', False, 0)\n"
        "assert c.setExpression('0.2', False, 1)\n"
        "assert c.setExpression('0.3', False, 2)\n"
        "m424_expression_calls = len(m424_calls)\n");
    EXPECT_EQ(0, renderRequests);
    run("n.endChanges()\n");
    EXPECT_EQ(1, renderRequests);
    run("assert m424_expression_calls == m424_set_value_calls, (m424_expression_calls, m424_set_value_calls)\n");
}

TEST_F(PySetExpressionEvaluatesTest, AnInvalidExpressionThatReplacesOneStillEvaluates)
{
    NodePtr constant = createConstantWithCallback();
    ASSERT_TRUE(constant != nullptr);

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('0.75', False, 0)\n"
                                "del m424_calls[:]\n"
                                "assert not c.setExpression('this is not python', False, 0)\n"
                                "assert m424_calls == [('" kConstantParamColor "', False)], m424_calls\n"
                                "del m424_calls[:]\n"
                                "assert not c.setExpression('this is not python', False, 0)\n"
                                "assert m424_calls == [], m424_calls\n");
}

TEST_F(PySetExpressionEvaluatesTest, RestoringAnExpressionStaysSilent)
{
    NodePtr constant = createConstantWithCallback();
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(color != nullptr);

    color->restoreExpression(0, "0.5", false);
    EXPECT_EQ(std::string("0.5"), color->getExpression(0));
    run("assert m424_calls == [], m424_calls\n");
}

TEST_F(PySetExpressionEvaluatesTest, RepeatingASetOrAClearIsANoOp)
{
    NodePtr constant = createConstantWithCallback();
    ASSERT_TRUE(constant != nullptr);
    int renderRequests = 0;
    QObject receiver;
    RenderEnginePtr engine = countRenderRequests(constant, &receiver, &renderRequests);
    ASSERT_TRUE(engine != nullptr);

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('0.25', False, 0)\n"
                                "del m424_calls[:]\n");
    EXPECT_GE(renderRequests, 1);

    renderRequests = 0;
    run("assert c.setExpression('0.25', False, 0)\n"
        "assert m424_calls == [], m424_calls\n");
    EXPECT_EQ(0, renderRequests);

    run("assert c.setExpression('', False, 1)\n"
        "assert m424_calls == [], m424_calls\n");
    EXPECT_EQ(0, renderRequests);

    run("assert c.setExpression('', False, 0)\n"
        "del m424_calls[:]\n");
    renderRequests = 0;
    run("assert c.setExpression('', False, 0)\n"
        "assert m424_calls == [], m424_calls\n");
    EXPECT_EQ(0, renderRequests);
}

TEST_F(PySetExpressionEvaluatesTest, InputOnlyKnobOnlyAndMixedBatchesEachRequestOneRender)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr other = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(constant != nullptr);
    ASSERT_TRUE(other != nullptr);
    ASSERT_TRUE(grade != nullptr);
    int renderRequests = 0;
    QObject receiver;
    RenderEnginePtr engine = countRenderRequests(grade, &receiver, &renderRequests);
    ASSERT_TRUE(engine != nullptr);

    run("g = " + py(grade) + "\n"
                             "a = "
        + py(constant) + "\n"
                         "b = "
        + py(other) + "\n"
                      "p = g.getParam('" kGradeParamBlackPoint "')\n");

    renderRequests = 0;
    run("g.beginChanges()\n"
        "assert g.connectInput(0, a)\n");
    EXPECT_EQ(0, renderRequests);
    run("g.endChanges()\n");
    EXPECT_EQ(1, renderRequests);

    renderRequests = 0;
    run("g.beginChanges()\n"
        "assert p.setExpression('0.1', False, 0)\n");
    EXPECT_EQ(0, renderRequests);
    run("g.endChanges()\n");
    EXPECT_EQ(1, renderRequests);

    renderRequests = 0;
    run("g.beginChanges()\n"
        "g.disconnectInput(0)\n"
        "assert g.connectInput(0, b)\n"
        "assert p.setExpression('0.2', False, 0)\n");
    EXPECT_EQ(0, renderRequests);
    run("g.endChanges()\n");
    EXPECT_EQ(1, renderRequests);
}

TEST_F(PySetExpressionEvaluatesTest, AnExpressionOnTheRotoNodeReachesTheSelectedShapesAndKeepsTheirKeys)
{
    NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_TRUE(roto != nullptr);
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_TRUE(bool(context));
    BezierPtr a = context->makeSquare(0., 0., 10., context->getTimelineCurrentTime());
    BezierPtr b = context->makeSquare(30., 0., 10., context->getTimelineCurrentTime());
    BezierPtr outside = context->makeSquare(60., 0., 10., context->getTimelineCurrentTime());
    ASSERT_TRUE(a && b && outside);
    context->clearSelection(RotoItem::eSelectionReasonOther);
    a->getOpacityKnob()->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    a->getOpacityKnob()->setValueAtTime(10., 0.8, ViewSpec::all(), 0);
    b->getOpacityKnob()->setValueAtTime(5., 0.5, ViewSpec::all(), 0);
    context->select(a, RotoItem::eSelectionReasonOther);
    context->select(b, RotoItem::eSelectionReasonOther);

    int renderRequests = 0;
    QObject receiver;
    RenderEnginePtr engine = countRenderRequests(roto, &receiver, &renderRequests);
    ASSERT_TRUE(engine != nullptr);

    renderRequests = 0;
    run("assert " + py(roto) + ".getParam('opacity').setExpression('0.5', False, 0)\n");
    EXPECT_EQ(std::string("0.5"), a->getOpacityKnob()->getExpression(0));
    EXPECT_EQ(std::string("0.5"), b->getOpacityKnob()->getExpression(0));
    EXPECT_TRUE(outside->getOpacityKnob()->getExpression(0).empty());
    EXPECT_EQ(2, a->getOpacityKnob()->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_EQ(1, b->getOpacityKnob()->getKeyFramesCount(ViewSpec::current(), 0));
    KeyFrame key;
    EXPECT_TRUE(a->getOpacityKnob()->getCurve(ViewSpec(0), 0, true)->getKeyFrameWithTime(10., &key));
    EXPECT_DOUBLE_EQ(0.8, key.getValue());
    EXPECT_TRUE(b->getOpacityKnob()->getCurve(ViewSpec(0), 0, true)->getKeyFrameWithTime(5., &key));
    EXPECT_DOUBLE_EQ(0.5, key.getValue());
    EXPECT_GE(renderRequests, 1);
    context->clearSelection(RotoItem::eSelectionReasonOther);
}

namespace {

// The dimensions of `listener` that listen to `source`, with the dimensions of `source` read.
std::map<int, std::set<int>>
listeningDimensions(const KnobIPtr& source,
                    const KnobIPtr& listener)
{
    std::map<int, std::set<int>> ret;
    KnobI::ListenerDimsMap listeners;
    source->getListeners(listeners);
    for (KnobI::ListenerDimsMap::const_iterator it = listeners.begin(); it != listeners.end(); ++it) {
        if (it->first.lock() != listener) {
            continue;
        }
        for (std::size_t i = 0; i < it->second.size(); ++i) {
            if (it->second[i].isListening) {
                std::set<int>& read = ret[(int)i];
                for (std::size_t t = 0; t < it->second[i].targets.size(); ++t) {
                    read.insert(it->second[i].targets[t].first);
                }
            }
        }
    }

    return ret;
}

// The dimensions of `knob` that listen to another dimension of `knob`, with the dimensions read.
std::map<int, std::set<int>>
selfListeningDimensions(const KnobIPtr& knob)
{
    return listeningDimensions(knob, knob);
}

} // namespace

TEST_F(PySetExpressionEvaluatesTest, ADimensionFollowsAnotherDimensionOfItsKnob)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "c.setValue(0.1, 0)\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0)', False, 1)\n"
                                "assert abs(c.getValue(1) - 0.1) < 1e-9, c.getValue(1)\n");
    const std::map<int, std::set<int>> listening = selfListeningDimensions(color);
    ASSERT_EQ(1u, listening.size());
    ASSERT_EQ(1u, listening.count(1));
    EXPECT_EQ(1u, listening.find(1)->second.size());
    EXPECT_EQ(1u, listening.find(1)->second.count(0));

    run("c.setValue(0.3, 0)\n"
        "assert abs(c.getValue(1) - 0.3) < 1e-9, c.getValue(1)\n"
        "c.setValue(0.5, 0)\n"
        "assert abs(c.getValue(1) - 0.5) < 1e-9, c.getValue(1)\n"
        "c.setValue(0.7, 0)\n"
        "assert abs(c.getValue(1) - 0.7) < 1e-9, c.getValue(1)\n");
}

TEST_F(PySetExpressionEvaluatesTest, ADimensionReadingItselfRegistersNoListener)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0) + 1', False, 0)\n"
                                "c.getValue(0)\n");
    EXPECT_TRUE(selfListeningDimensions(color).empty());
}

TEST_F(PySetExpressionEvaluatesTest, ADimensionFollowsTheExpressionOfAnotherDimension)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(source != nullptr);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);

    // The stored value of dimension 0 differs from its expression's result, so a read of the
    // stored value shows.
    run("s = " + py(source) + ".getParam('" kConstantParamColor "')\n"
                              "c = "
        + py(constant) + ".getParam('" kConstantParamColor "')\n"
                         "s.setValue(0.2, 0)\n"
                         "c.setValue(0.9, 0)\n"
                         "assert c.setExpression('"
        + source->getScriptName() + "." kConstantParamColor ".getValue(0)', False, 0)\n"
                                    "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0)', False, 1)\n"
                                    "assert abs(c.getValue(1) - 0.2) < 1e-9, c.getValue(1)\n"
                                    "s.setValue(0.6, 0)\n"
                                    "assert abs(c.getValue(1) - 0.6) < 1e-9, c.getValue(1)\n"
                                    "s.setValue(0.4, 0)\n"
                                    "assert abs(c.getValue(0) - 0.4) < 1e-9, c.getValue(0)\n"
                                    "assert abs(c.getValue(1) - 0.4) < 1e-9, c.getValue(1)\n");
}

TEST_F(PySetExpressionEvaluatesTest, ADimensionReadsAnotherViewOfItself)
{
    getApp()->getProject()->createProjectViews(std::vector<std::string>(1, "Right"));
    ASSERT_EQ(2, getApp()->getProject()->getProjectViewsCount());
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(source != nullptr);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    KnobDoubleBase* colorValues = dynamic_cast<KnobDoubleBase*>(color.get());
    ASSERT_TRUE(colorValues != nullptr);

    // Outside a render the expression's reads are at the main view, so the right view reads the
    // main view of the dimension it computes.
    run("s = " + py(source) + ".getParam('" kConstantParamColor "')\n"
                              "c = "
        + py(constant) + ".getParam('" kConstantParamColor "')\n"
                         "s.setValue(0.2, 0)\n"
                         "c.setValue(0.9, 0)\n"
                         "assert c.setExpression('"
        + source->getScriptName() + "." kConstantParamColor ".getValue(0) if view == 0 else thisNode." kConstantParamColor ".getValue(0) * 2', False, 0)\n");
    EXPECT_NEAR(0.2, colorValues->getValue(0, ViewSpec(0)), 1e-9);
    EXPECT_NEAR(0.4, colorValues->getValue(0, ViewSpec(1)), 1e-9);
    // Reads found while evaluating are registered from the event loop.
    QCoreApplication::processEvents();

    KnobI::ListenerDimsMap listeners;
    color->getListeners(listeners);
    KnobI::ListenerDimsMap::const_iterator self = listeners.find(color);
    ASSERT_TRUE(self != listeners.end());
    ASSERT_TRUE(self->second[0].isListening);
    EXPECT_TRUE(self->second[0].isExpr);
    ASSERT_EQ(1u, self->second[0].targets.size());
    EXPECT_EQ(0, self->second[0].targets[0].first);
    EXPECT_EQ(0, self->second[0].targets[0].second);

    run("s.setValue(0.3, 0)\n");
    EXPECT_NEAR(0.3, colorValues->getValue(0, ViewSpec(0)), 1e-9);
    EXPECT_NEAR(0.6, colorValues->getValue(0, ViewSpec(1)), 1e-9);
}

TEST_F(PySetExpressionEvaluatesTest, TwoDimensionsReadingEachOtherTerminateWhenTheirSourceChanges)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(source != nullptr);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    // Whichever dimension the cycle is entered at reads the other's stored value, 0, so
    // dimension 0 is the source's value either way.
    run("s = " + py(source) + ".getParam('" kConstantParamColor "')\n"
                              "c = "
        + py(constant) + ".getParam('" kConstantParamColor "')\n"
                         "c.setValue(0., 0)\n"
                         "c.setValue(0., 1)\n"
                         "assert c.setExpression('"
        + source->getScriptName() + "." kConstantParamColor ".getValue(0) + thisNode." kConstantParamColor ".getValue(1)', False, 0)\n"
                                    "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0)', False, 1)\n"
                                    "c.getValue(0)\n"
                                    "c.getValue(1)\n"
                                    "s.setValue(0.4, 0)\n"
                                    "assert abs(c.getValue(0) - 0.4) < 1e-9, c.getValue(0)\n"
                                    "c.getValue(1)\n");
    EXPECT_FALSE(color->getExpression(0).empty());
    EXPECT_FALSE(color->getExpression(1).empty());
}

TEST_F(PySetExpressionEvaluatesTest, AKnobReadingItsOwnDimensionWalksToItsNode)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0) * 2', False, 1)\n"
                                "c.getValue(1)\n");
    ASSERT_EQ(1u, selfListeningDimensions(color).count(1));

    std::set<NodePtr> fromKnob;
    color->getAllExpressionDependenciesRecursive(fromKnob);
    EXPECT_EQ(1u, fromKnob.size());
    EXPECT_EQ(1u, fromKnob.count(constant));

    EffectInstancePtr effect = constant->getEffectInstance();
    ASSERT_TRUE(effect != nullptr);
    std::set<NodePtr> fromNode;
    effect->getAllExpressionDependenciesRecursive(fromNode);
    EXPECT_EQ(1u, fromNode.count(constant));
}

TEST_F(PySetExpressionEvaluatesTest, TwoNodesReadingEachOtherWalkToBoth)
{
    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(first != nullptr);
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(second != nullptr);
    KnobIPtr firstColor = first->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(firstColor));

    run("a = " + py(first) + ".getParam('" kConstantParamColor "')\n"
                             "b = "
        + py(second) + ".getParam('" kConstantParamColor "')\n"
                       "assert a.setExpression('"
        + second->getScriptName() + "." kConstantParamColor ".getValue(0)', False, 0)\n"
                                    "assert b.setExpression('"
        + first->getScriptName() + "." kConstantParamColor ".getValue(0)', False, 0)\n"
                                   "a.getValue(0)\n"
                                   "b.getValue(0)\n");

    std::set<NodePtr> fromKnob;
    firstColor->getAllExpressionDependenciesRecursive(fromKnob);
    EXPECT_EQ(2u, fromKnob.size());
    EXPECT_EQ(1u, fromKnob.count(first));
    EXPECT_EQ(1u, fromKnob.count(second));

    EffectInstancePtr effect = first->getEffectInstance();
    ASSERT_TRUE(effect != nullptr);
    std::set<NodePtr> fromNode;
    effect->getAllExpressionDependenciesRecursive(fromNode);
    EXPECT_EQ(2u, fromNode.size());
    EXPECT_EQ(1u, fromNode.count(first));
    EXPECT_EQ(1u, fromNode.count(second));
}

TEST_F(PySetExpressionEvaluatesTest, ADimensionFollowsTwoDimensionsOfItsKnob)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "c.setValue(0.1, 0)\n"
                                "c.setValue(0.2, 1)\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0) + thisNode." kConstantParamColor ".getValue(1)', False, 2)\n"
                                "assert abs(c.getValue(2) - 0.3) < 1e-9, c.getValue(2)\n");
    const std::map<int, std::set<int>> listening = selfListeningDimensions(color);
    ASSERT_EQ(1u, listening.count(2));
    EXPECT_EQ(2u, listening.find(2)->second.size());
    EXPECT_EQ(1u, listening.find(2)->second.count(0));
    EXPECT_EQ(1u, listening.find(2)->second.count(1));

    // Dimension 0 is read first, so its registration is the one a later read used to replace.
    run("c.setValue(0.5, 0)\n"
        "assert abs(c.getValue(2) - 0.7) < 1e-9, c.getValue(2)\n"
        "c.setValue(0.4, 1)\n"
        "assert abs(c.getValue(2) - 0.9) < 1e-9, c.getValue(2)\n");
}

TEST_F(PySetExpressionEvaluatesTest, ADimensionFollowsTwoDimensionsOfAnotherKnob)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(source != nullptr);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr sourceColor = source->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(sourceColor));
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("s = " + py(source) + ".getParam('" kConstantParamColor "')\n"
                              "c = "
        + py(constant) + ".getParam('" kConstantParamColor "')\n"
                         "s.setValue(0.5, 0)\n"
                         "s.setValue(0.4, 1)\n"
                         "assert c.setExpression('"
        + source->getScriptName() + "." kConstantParamColor ".getValue(0) * "
        + source->getScriptName() + "." kConstantParamColor ".getValue(1)', False, 0)\n"
                                    "assert abs(c.getValue(0) - 0.2) < 1e-9, c.getValue(0)\n");
    const std::map<int, std::set<int>> listening = listeningDimensions(sourceColor, color);
    ASSERT_EQ(1u, listening.count(0));
    EXPECT_EQ(2u, listening.find(0)->second.size());
    EXPECT_EQ(1u, listening.find(0)->second.count(0));
    EXPECT_EQ(1u, listening.find(0)->second.count(1));

    run("s.setValue(0.25, 0)\n"
        "assert abs(c.getValue(0) - 0.1) < 1e-9, c.getValue(0)\n"
        "s.setValue(0.8, 1)\n"
        "assert abs(c.getValue(0) - 0.2) < 1e-9, c.getValue(0)\n");
}

TEST_F(PySetExpressionEvaluatesTest, AnExpressionNoLongerReadingADimensionStopsListeningToIt)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(constant != nullptr);
    KnobIPtr color = constant->getKnobByName(kConstantParamColor);
    ASSERT_TRUE(bool(color));

    run("c = " + py(constant) + ".getParam('" kConstantParamColor "')\n"
                                "c.setValue(0.1, 0)\n"
                                "c.setValue(0.2, 1)\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0) + thisNode." kConstantParamColor ".getValue(1)', False, 2)\n"
                                "c.getValue(2)\n"
                                "assert c.setExpression('thisNode." kConstantParamColor ".getValue(0) * 2', False, 2)\n"
                                "assert abs(c.getValue(2) - 0.2) < 1e-9, c.getValue(2)\n");
    // Reads found while evaluating are registered from the event loop.
    QCoreApplication::processEvents();
    const std::map<int, std::set<int>> listening = selfListeningDimensions(color);
    ASSERT_EQ(1u, listening.count(2));
    EXPECT_EQ(1u, listening.find(2)->second.size());
    EXPECT_EQ(1u, listening.find(2)->second.count(0));

    run("c.setValue(0.3, 0)\n"
        "assert abs(c.getValue(2) - 0.6) < 1e-9, c.getValue(2)\n"
        "c.setValue(0.9, 1)\n"
        "assert abs(c.getValue(2) - 0.6) < 1e-9, c.getValue(2)\n");
}

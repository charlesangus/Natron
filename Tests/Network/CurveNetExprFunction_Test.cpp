/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <chrono>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kExprFunctionTestPluginID = "test.natron.network.CurveNetExprFunction";

// Cooks one curve, "out", every sample the gain.
class ExprFunctionTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new ExprFunctionTestNode(node);
    }

    explicit ExprFunctionTestNode(NodePtr node)
        : CurveNetNode(node)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        CurveNetKnobValues gain;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error)) {
            return false;
        }
        CurveNetDescription curve = context.describeCurve("out");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            curve.samples.push_back(gain[i]);
        }

        return out->addCurve(std::move(curve), error);
    }
};

void
registerExprFunctionTestPluginOnce()
{
    static std::once_flag once;
    std::call_once(once, []() {
        NetworkNodeLayout layout;
        layout.pluginId = kExprFunctionTestPluginID;
        layout.label = "Test Curve Expression Function Node";
        layout.grouping = "Test/Network";
        layout.targets = { kCurveNetTarget };
        layout.pages = { "Main" };
        NetworkAttribute gain;
        gain.name = "gain";
        gain.label = "Gain";
        gain.page = "Main";
        gain.knob = NetworkKnobKind::Double;
        gain.defaults = { 1. };
        layout.attributes = { gain };
        OutputPortDescriptor out;
        out.name = "out";
        out.type = kCurveNetPortType;
        out.typeClass = PortTypeClass::Curve;
        layout.outputs = { out };
        CurveNetNode::addCurvePage(&layout);
        layout.buildEffect = &ExprFunctionTestNode::build;
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}
} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetExprFunctionTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerExprFunctionTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(10, ViewSpec::all(), 1);
        move = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Move");
        ASSERT_TRUE(bool(move));
        translate = move->getKnobByName(kTransformNodeParamTranslate);
        ASSERT_TRUE(bool(translate));
        net = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        ASSERT_TRUE(bool(net));
        gen = makeGen("Gen", 2., insideOf(net));
        ASSERT_TRUE(bool(gen));
    }

    virtual void TearDown() OVERRIDE
    {
        translate.reset();
        move.reset();
        gen.reset();
        net.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    CurveNetExports& exports()
    {
        return *getApp()->getCurveNetExports();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (pluginId == PLUGINID_NATRON_GROUP) {
            args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        }
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    NodePtr makeGen(const std::string& name,
                    double gain,
                    const NodeCollectionPtr& collection)
    {
        const NodePtr node = create(kExprFunctionTestPluginID, collection, name);
        if (node) {
            gainOf(node)->setValue(gain);
        }

        return node;
    }

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    static KnobDouble* gainOf(const NodePtr& node)
    {
        CurveNetNode* const effect = dynamic_cast<CurveNetNode*>(node->getEffectInstance().get());

        return effect ? dynamic_cast<KnobDouble*>(effect->getAttributeKnob("gain").get()) : nullptr;
    }

    static NodePtr outputOf(const NodePtr& network)
    {
        CurveNetwork* const effect = dynamic_cast<CurveNetwork*>(network->getEffectInstance().get());

        return effect ? effect->getResultNode() : NodePtr();
    }

    static KnobDouble* asDouble(const KnobIPtr& knob)
    {
        return dynamic_cast<KnobDouble*>(knob.get());
    }

    double x(double time) const
    {
        return asDouble(translate)->getValueAtTime(time, 0);
    }

    double y(double time) const
    {
        return asDouble(translate)->getValueAtTime(time, 1);
    }

    // Exports "out" of node to one dimension of knob.
    void exportTo(const NodePtr& node,
                  const KnobIPtr& knob,
                  int dimension)
    {
        exports().setExporter(node, [knob, dimension](const CurveNetSampleSet*) {
            CurveNetExports::Binding binding;
            CurveNetExports::Target target;
            target.curve = "out";
            target.knob = knob;
            target.dimension = dimension;
            binding.targets.push_back(target);

            return binding;
        });
    }

    static void setExpression(const KnobIPtr& knob,
                              int dimension,
                              const std::string& expression)
    {
        knob->setExpression(dimension, expression, false, false);
    }

    static std::list<NodePtr> readsOf(const KnobIPtr& knob,
                                      int dimension)
    {
        std::list<NodePtr> sources;
        const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(knob.get());
        if (helper) {
            helper->getCurveNetReads(dimension, &sources);
        }

        return sources;
    }

    static std::string expressionError(const KnobIPtr& knob,
                                       int dimension)
    {
        std::string error;
        if (knob->isExpressionValid(dimension, &error)) {
            return std::string();
        }

        return error.empty() ? std::string("invalid") : error;
    }

    static bool run(const std::string& script,
                    std::string* error)
    {
        std::string output;

        return NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, error, &output);
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    void animateGain(const NodePtr& node)
    {
        gainOf(node)->setValueAtTime(1., 1., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
        gainOf(node)->setValueAtTime(10., 19., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    }

    NodePtr move;
    KnobIPtr translate;
    NodePtr net;
    NodePtr gen;
};

TEST_F(CurveNetExprFunctionTest, MatchesExportAtSubFrames)
{
    animateGain(gen);
    exportTo(gen, translate, 0);
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");

    ASSERT_TRUE(pumpUntil([&]() { return (x(3.) != 0.) && (y(3.) == x(3.)); }));
    EXPECT_NE(x(2.), x(2.5));
    for (double time : { 1., 2.25, 2.5, 4.75, 9.5, 10. }) {
        EXPECT_DOUBLE_EQ(x(time), y(time)) << time;
    }
    EXPECT_TRUE(expressionError(translate, 1).empty()) << expressionError(translate, 1);
}

TEST_F(CurveNetExprFunctionTest, OutputShortForm)
{
    const NodePtr output = outputOf(net);
    ASSERT_TRUE(bool(output));
    ASSERT_TRUE(output->connectInput(gen, 0));
    setExpression(translate, 1, "curveNet(\"Net/out\")");

    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 2.; }));
    std::list<NodePtr> reads = readsOf(translate, 1);
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(output, reads.front());

    gainOf(gen)->setValue(5.);
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 5.; }));
}

TEST_F(CurveNetExprFunctionTest, FrameArgument)
{
    animateGain(gen);
    exportTo(gen, translate, 0);
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\", frame=frame - 1.5)");

    ASSERT_TRUE(pumpUntil([&]() { return (x(4.) != 0.) && (y(5.5) == x(4.)); }));
    EXPECT_DOUBLE_EQ(x(2.25), y(3.75));
    EXPECT_DOUBLE_EQ(x(8.), y(9.5));

    const KnobIPtr rotate = move->getKnobByName(kTransformNodeParamRotate);
    ASSERT_TRUE(bool(rotate));
    setExpression(rotate, 0, "curveNet(\"Net/Gen/out\", 6)");
    ASSERT_TRUE(pumpUntil([&]() { return asDouble(rotate)->getValueAtTime(2., 0) == x(6.); }));
    EXPECT_DOUBLE_EQ(x(6.), asDouble(rotate)->getValueAtTime(9., 0));
}

TEST_F(CurveNetExprFunctionTest, UnknownPathRaisesNameError)
{
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 2.; }));

    const std::vector<std::pair<std::string, std::string>> cases = {
        { "Nope/Gen/out", "no curve network named Nope" },
        { "Net/Nope/out", "has no curve node named Nope" },
        { "Net/Gen/nope", "has no curve named nope" },
    };
    for (const std::pair<std::string, std::string>& c : cases) {
        std::string error;
        EXPECT_FALSE(run("NatronEngine_curveNet(\"" + c.first + "\")\n", &error)) << c.first;
        EXPECT_NE(std::string::npos, error.find("NameError")) << c.first << error;
        EXPECT_NE(std::string::npos, error.find(c.second)) << c.first << error;
    }

    std::string error;
    EXPECT_FALSE(run("NatronEngine_curveNet(\"Net\")\n", &error));
    EXPECT_NE(std::string::npos, error.find("ValueError")) << error;

    const KnobIPtr rotate = move->getKnobByName(kTransformNodeParamRotate);
    ASSERT_TRUE(bool(rotate));
    setExpression(rotate, 0, "curveNet(\"Nope/Gen/out\")");
    const std::string invalid = expressionError(rotate, 0);
    EXPECT_NE(std::string::npos, invalid.find("Nope")) << invalid;

    setExpression(rotate, 0, "thisParam.curve(frame, dimension) + curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return asDouble(rotate)->getValueAtTime(3., 0) == 2.; }));
    EXPECT_TRUE(expressionError(rotate, 0).empty()) << expressionError(rotate, 0);
}

TEST_F(CurveNetExprFunctionTest, GroupQualifiedNetwork)
{
    const NodePtr group = create(PLUGINID_NATRON_GROUP, getApp()->getProject(), "Grp");
    ASSERT_TRUE(bool(group));
    const NodePtr innerNet = create(PLUGINID_NATRON_CURVENETWORK, insideOf(group), "Net");
    ASSERT_TRUE(bool(innerNet));
    const NodePtr innerGen = makeGen("Gen", 7., insideOf(innerNet));
    ASSERT_TRUE(bool(innerGen));
    const NodePtr innerMove = create(PLUGINID_NATRON_TRANSFORM, insideOf(group), "InnerMove");
    ASSERT_TRUE(bool(innerMove));
    const KnobIPtr innerTranslate = innerMove->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(innerTranslate));

    setExpression(innerTranslate, 0, "curveNet(\"Net/Gen/out\")");
    setExpression(innerTranslate, 1, "curveNet(\"app.Net/Gen/out\")");
    setExpression(translate, 0, "curveNet(\"Grp.Net/Gen/out\")");
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");

    ASSERT_TRUE(pumpUntil([&]() {
        return (asDouble(innerTranslate)->getValueAtTime(3., 0) == 7.) && (asDouble(innerTranslate)->getValueAtTime(3., 1) == 2.) && (x(3.) == 7.) && (y(3.) == 2.);
    }));
    std::list<NodePtr> reads = readsOf(innerTranslate, 0);
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(innerGen, reads.front());
}

TEST_F(CurveNetExprFunctionTest, HashMovesOnRecook)
{
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 2.; }));
    pumpPosted();
    const U64 before = translate->getDimensionContentHash(1);
    const U64 untouched = translate->getDimensionContentHash(0);
    EXPECT_EQ(before, translate->getDimensionContentHash(1));

    gainOf(gen)->setValue(4.);
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 4.; }));
    EXPECT_NE(before, translate->getDimensionContentHash(1));
    EXPECT_EQ(untouched, translate->getDimensionContentHash(0));
}

TEST_F(CurveNetExprFunctionTest, CachedFrameInvalidatedOnPublish)
{
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 2.; }));
    EXPECT_EQ(2., y(3.));

    // y at frame 3 is cached; only the publish can move it.
    gainOf(gen)->setValue(6.);
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 6.; }));
    EXPECT_EQ(6., y(8.25));
}

TEST_F(CurveNetExprFunctionTest, DynamicPathRegistered)
{
    setExpression(translate, 1, "curveNet(\"Net/\" + \"Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return !readsOf(translate, 1).empty() && (y(3.) == 2.); }));
    std::list<NodePtr> reads = readsOf(translate, 1);
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(gen, reads.front());

    gainOf(gen)->setValue(3.);
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 3.; }));
}

TEST_F(CurveNetExprFunctionTest, ReadOfDrivingNetworkRefused)
{
    exportTo(gen, translate, 0);
    ASSERT_TRUE(pumpUntil([&]() { return x(3.) == 2.; }));
    pumpPosted();

    setExpression(translate, 0, "curveNet(\"Net/Gen/out\")");
    pumpPosted();
    std::string error = expressionError(translate, 0);
    EXPECT_NE(std::string::npos, error.find("cycle")) << error;
    EXPECT_NE(std::string::npos, error.find("drives the parameter")) << error;
    EXPECT_TRUE(readsOf(translate, 0).empty());

    const NodePtr inner = makeGen("Inner", 1., insideOf(net));
    ASSERT_TRUE(bool(inner));
    const KnobIPtr innerGain = inner->getKnobByName("gain");
    ASSERT_TRUE(bool(innerGain));
    setExpression(innerGain, 0, "curveNet(\"Net/Gen/out\")");
    pumpPosted();
    error = expressionError(innerGain, 0);
    EXPECT_NE(std::string::npos, error.find("cycle")) << error;
    EXPECT_NE(std::string::npos, error.find("inside")) << error;

    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return y(3.) == 2.; }));
    EXPECT_TRUE(expressionError(translate, 1).empty()) << expressionError(translate, 1);
}

TEST_F(CurveNetExprFunctionTest, ClearExpressionReleasesPin)
{
    const KnobIPtr rotate = move->getKnobByName(kTransformNodeParamRotate);
    ASSERT_TRUE(bool(rotate));
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    setExpression(rotate, 0, "curveNet(\"Net/Gen/out\")");
    ASSERT_TRUE(pumpUntil([&]() { return (y(3.) == 2.) && (asDouble(rotate)->getValueAtTime(3., 0) == 2.); }));
    ASSERT_EQ(1u, readsOf(translate, 1).size());

    translate->clearExpression(1, true);
    pumpPosted();
    EXPECT_TRUE(readsOf(translate, 1).empty());
    const U64 cleared = translate->getDimensionContentHash(1);

    // rotate still reads Gen, so Gen recooks; the cleared dimension must not follow it.
    gainOf(gen)->setValue(8.);
    ASSERT_TRUE(pumpUntil([&]() { return asDouble(rotate)->getValueAtTime(3., 0) == 8.; }));
    pumpPosted();
    EXPECT_EQ(cleared, translate->getDimensionContentHash(1));
    EXPECT_EQ(0., y(3.));
}

TEST_F(CurveNetExprFunctionTest, BlockingRenderWaitCoversCurveNetSources)
{
    setExpression(translate, 1, "curveNet(\"Net/Gen/out\")");
    ASSERT_EQ(1u, readsOf(translate, 1).size());

    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    std::string error;
    ASSERT_TRUE(exports().waitForDrivenValues([limit]() { return std::chrono::steady_clock::now() > limit; }, &error)) << error;
    const CurveNetReadPins::PinConstPtr pin = getApp()->getCurveNetReadPins()->pin(gen);
    ASSERT_TRUE(bool(pin->set));
    EXPECT_EQ(gen->getContentHash(), pin->cookHash);
}

TEST_F(CurveNetExprFunctionTest, ReadThroughAnotherKnobRefusedAtTheEdit)
{
    const KnobIPtr rotate = move->getKnobByName(kTransformNodeParamRotate);
    ASSERT_TRUE(bool(rotate));
    setExpression(translate, 0, "thisNode.rotate.get()");
    exportTo(gen, translate, 0);
    ASSERT_TRUE(pumpUntil([&]() { return x(3.) == 2.; }));
    pumpPosted();
    ASSERT_TRUE(bool(exports().getExporter(*translate, 0)));

    setExpression(rotate, 0, "curveNet(\"Net/Gen/out\")");
    pumpPosted();
    EXPECT_FALSE(bool(exports().getExporter(*translate, 0)));
    const std::string message = exports().getMessage(gen);
    EXPECT_NE(std::string::npos, message.find("cycle")) << message;
}

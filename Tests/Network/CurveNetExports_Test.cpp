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

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/ThreadPool.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kExportsTestPluginID = "test.natron.network.CurveNetExports";

// Cooks one curve, "out", every sample the gain.
class ExportsTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new ExportsTestNode(node);
    }

    explicit ExportsTestNode(NodePtr node)
        : CurveNetNode(node)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        ++cooks;
        while (holding.load() && !context.isCancelled()) {
            QThread::msleep(1);
        }
        if (context.isCancelled()) {
            return false;
        }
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

    std::atomic<int> cooks { 0 };

    // While set, a cook waits for its cancelling.
    std::atomic<bool> holding { false };
};

void
registerExportsTestPluginOnce()
{
    static std::once_flag once;
    std::call_once(once, []() {
        NetworkNodeLayout layout;
        layout.pluginId = kExportsTestPluginID;
        layout.label = "Test Curve Exports Node";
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
        layout.buildEffect = &ExportsTestNode::build;
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}
} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetExportsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerExportsTestPluginOnce();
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
    }

    virtual void TearDown() OVERRIDE
    {
        translate.reset();
        move.reset();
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
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    NodePtr makeExporter(const std::string& name,
                         double gain,
                         const NodeCollectionPtr& collection = NodeCollectionPtr())
    {
        const NodePtr node = create(kExportsTestPluginID, collection ? collection : NodeCollectionPtr(getApp()->getProject()), name);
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

    KnobDouble* translateKnob() const
    {
        return dynamic_cast<KnobDouble*>(translate.get());
    }

    // Exports "out" of node to every given dimension.
    void exportTo(const NodePtr& node,
                  const std::vector<std::pair<KnobIPtr, int>>& dimensions)
    {
        exports().setExporter(node, [dimensions](const CurveNetSampleSet*) {
            CurveNetExports::Binding binding;
            for (const std::pair<KnobIPtr, int>& dimension : dimensions) {
                CurveNetExports::Target target;
                target.curve = "out";
                target.knob = dimension.first;
                target.dimension = dimension.second;
                binding.targets.push_back(target);
            }

            return binding;
        });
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

    bool translateXIs(double value) const
    {
        return translateKnob()->getValueAtTime(3., 0) == value;
    }

    NodePtr move;
    KnobIPtr translate;
};

TEST_F(CurveNetExportsTest, OverridesAndRestores)
{
    translateKnob()->setValue(-4., ViewSpec::all(), 0);
    const NodePtr exporter = makeExporter("Exporter", 2.5);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });

    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(2.5); }));
    EXPECT_EQ(exporter, exports().getExporter(*translate, 0));
    EXPECT_EQ(exporter, getApp()->getCurveNetKnobDrivers()->getDriver(*translate, 0));
    EXPECT_TRUE(exports().getMessage(exporter).empty());
    EXPECT_EQ(0., translateKnob()->getValueAtTime(3., 1));

    gainOf(exporter)->setValue(6.);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(6.); }));

    exports().removeExporter(exporter);
    // Without the event loop: no reader may see an undriven dimension still giving the export.
    EXPECT_TRUE(translateXIs(-4.));
    EXPECT_FALSE(bool(dynamic_cast<KnobHelper*>(translate.get())->getValueOverride(0)));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*translate, 0)));
    pumpPosted();
    EXPECT_TRUE(translateXIs(-4.));
    EXPECT_FALSE(bool(exports().getExporter(*translate, 0)));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*translate, 0)));
}

// A match-move from one track: the solved translation is the track's motion since the reference
// frame, solved at every driven frame though the driven center has no keys.
TEST_F(CurveNetExportsTest, DrivesTrackCenterTransform)
{
    const NodePtr tracker = create(PLUGINID_NATRON_TRACKER, getApp()->getProject(), "Follow");
    ASSERT_TRUE(bool(tracker));
    const TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    const KnobChoicePtr transformType = std::dynamic_pointer_cast<KnobChoice>(tracker->getKnobByName("transformType"));
    const KnobChoicePtr motionType = std::dynamic_pointer_cast<KnobChoice>(tracker->getKnobByName("motionType"));
    const KnobBoolPtr autoSolve = std::dynamic_pointer_cast<KnobBool>(tracker->getKnobByName("autoComputeransform"));
    const KnobDoublePtr solved = std::dynamic_pointer_cast<KnobDouble>(tracker->getKnobByName("translate"));
    ASSERT_TRUE(transformType && motionType && autoSolve && solved);
    transformType->setValue(0);
    motionType->setValue(2);
    autoSolve->setValue(true);
    ASSERT_EQ(1, context->getTransformReferenceFrame());

    const TrackMarkerPtr spot = context->createMarker();
    ASSERT_TRUE(bool(spot));
    const KnobDoublePtr center = spot->getCenterKnob();
    center->setValueAtTime(1., 10., ViewSpec::all(), 0);
    center->setValueAtTime(1., 10., ViewSpec::all(), 1);
    center->setValueAtTime(5., 18., ViewSpec::all(), 0);
    center->setValueAtTime(5., 14., ViewSpec::all(), 1);
    context->solveTransformParams();
    ASSERT_TRUE(pumpUntil([&]() { return (solved->getKeyFramesCount(ViewSpec(0), 0) == 2) && (std::abs(solved->getValueAtTime(5., 0) - 8.) < 1e-6); }));

    const NodePtr exporter = makeExporter("Exporter", 1.);
    ASSERT_TRUE(bool(exporter));
    gainOf(exporter)->setValueAtTime(1., 2., ViewSpec::all(), 0);
    gainOf(exporter)->setValueAtTime(10., 20., ViewSpec::all(), 0);
    exportTo(exporter, { std::make_pair(KnobIPtr(center), 0), std::make_pair(KnobIPtr(center), 1) });
    // The key curve between the two gain keys need not be linear: compare with the center read.
    const auto motion = [&](double frame, int dimension) { return center->getValueAtTime(frame, dimension) - center->getValueAtTime(1., dimension); };
    ASSERT_TRUE(pumpUntil([&]() { return (solved->getKeyFramesCount(ViewSpec(0), 0) == 10) && (std::abs(center->getValueAtTime(1., 0) - 2.) < 1e-9) && (std::abs(solved->getValueAtTime(7., 0) - motion(7., 0)) < 1e-6); }));
    EXPECT_EQ(exporter, exports().getExporter(*center, 0));
    EXPECT_EQ(2, center->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_NEAR(20., center->getValueAtTime(10., 1), 1e-9);
    for (const double frame : { 2., 4., 6., 9., 10. }) {
        EXPECT_NEAR(motion(frame, 0), solved->getValueAtTime(frame, 0), 1e-6) << frame;
        EXPECT_NEAR(motion(frame, 1), solved->getValueAtTime(frame, 1), 1e-6) << frame;
    }
    EXPECT_GT(motion(9., 0), motion(4., 0));

    exports().removeExporter(exporter);
    ASSERT_TRUE(pumpUntil([&]() { return (solved->getKeyFramesCount(ViewSpec(0), 0) == 2) && (std::abs(solved->getValueAtTime(5., 0) - 8.) < 1e-6); }));
    EXPECT_NEAR(4., solved->getValueAtTime(5., 1), 1e-6);
}

TEST_F(CurveNetExportsTest, DrivesBezierTranslateRender)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const BezierPtr shape = context->makeSquare(0., 0., 10., 1.);
    ASSERT_TRUE(shape != nullptr);
    const KnobIPtr shift = shape->getKnobByName("translate");
    KnobDouble* const shiftKnob = dynamic_cast<KnobDouble*>(shift.get());
    ASSERT_TRUE(shiftKnob != nullptr);

    roto->refreshHashNow();
    const U64 before = roto->getHashValue();
    const RectD boxBefore = shape->getBoundingBox(3., false);

    const NodePtr exporter = makeExporter("Exporter", 25.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(shift, 0) });
    ASSERT_TRUE(pumpUntil([&]() { return shiftKnob->getValueAtTime(3., 0) == 25.; }));
    EXPECT_EQ(exporter, exports().getExporter(*shift, 0));
    EXPECT_TRUE(exports().getMessage(exporter).empty()) << exports().getMessage(exporter);
    EXPECT_EQ(0., shiftKnob->getValueAtTime(3., 1));

    roto->refreshHashNow();
    EXPECT_NE(before, roto->getHashValue());
    const RectD boxAfter = shape->getBoundingBox(3., false);
    EXPECT_DOUBLE_EQ(boxBefore.x1 + 25., boxAfter.x1);
    EXPECT_DOUBLE_EQ(boxBefore.x2 + 25., boxAfter.x2);
    EXPECT_DOUBLE_EQ(boxBefore.y1, boxAfter.y1);

    exports().removeExporter(exporter);
    pumpPosted();
    EXPECT_DOUBLE_EQ(boxBefore.x1, shape->getBoundingBox(3., false).x1);
}

TEST_F(CurveNetExportsTest, ExportOffRestoresItemKeys)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const BezierPtr shape = roto->getCurveContext()->makeSquare(0., 0., 10., 1.);
    ASSERT_TRUE(shape != nullptr);
    const KnobIPtr shift = shape->getKnobByName("translate");
    KnobDouble* const shiftKnob = dynamic_cast<KnobDouble*>(shift.get());
    ASSERT_TRUE(shiftKnob != nullptr);
    shiftKnob->setValueAtTime(1., 10., ViewSpec::all(), 0);
    shiftKnob->setValueAtTime(10., 100., ViewSpec::all(), 0);

    const NodePtr exporter = makeExporter("Exporter", 3.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(shift, 0) });
    ASSERT_TRUE(pumpUntil([&]() { return shiftKnob->getValueAtTime(10., 0) == 3.; }));
    EXPECT_EQ(3., shiftKnob->getValueAtTime(1., 0));

    exports().removeExporter(exporter);
    EXPECT_FALSE(bool(shiftKnob->getValueOverride(0)));
    EXPECT_EQ(100., shiftKnob->getValueAtTime(10., 0));
    pumpPosted();
    EXPECT_EQ(10., shiftKnob->getValueAtTime(1., 0));
    EXPECT_EQ(100., shiftKnob->getValueAtTime(10., 0));
    EXPECT_EQ(2, shiftKnob->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_FALSE(bool(exports().getExporter(*shift, 0)));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*shift, 0)));
}

TEST_F(CurveNetExportsTest, LaterInBoardOrderWinsWarnsBoth)
{
    const NodePtr first = makeExporter("First", 2.);
    const NodePtr second = makeExporter("Second", 5.);
    ASSERT_TRUE(first && second);
    exportTo(second, { std::make_pair(translate, 0) });
    exportTo(first, { std::make_pair(translate, 0) });

    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(5.); }));
    pumpPosted();
    EXPECT_EQ(second, exports().getExporter(*translate, 0));
    const std::string loser = exports().getMessage(first);
    const std::string winner = exports().getMessage(second);
    EXPECT_NE(std::string::npos, loser.find("Second")) << loser;
    EXPECT_NE(std::string::npos, loser.find("wins")) << loser;
    EXPECT_NE(std::string::npos, winner.find("First")) << winner;
    EXPECT_NE(std::string::npos, winner.find("Move.translate.x")) << winner;

    exports().removeExporter(second);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(2.); }));
    pumpPosted();
    EXPECT_TRUE(exports().getMessage(first).empty()) << exports().getMessage(first);
}

TEST_F(CurveNetExportsTest, LinkReadingNetworkRefused)
{
    const NodePtr exporter = makeExporter("Exporter", 3.);
    ASSERT_TRUE(bool(exporter));
    KnobIPtr gain = exporter->getKnobByName("gain");
    ASSERT_TRUE(bool(gain));
    translateKnob()->setValue(-1., ViewSpec::all(), 1);
    ASSERT_TRUE(translate->slaveTo(0, gain, 0));
    exportTo(exporter, { std::make_pair(translate, 0), std::make_pair(translate, 1) });

    ASSERT_TRUE(pumpUntil([&]() { return translateKnob()->getValueAtTime(3., 1) == 3.; }));
    pumpPosted();
    EXPECT_FALSE(bool(exports().getExporter(*translate, 0)));
    const std::string message = exports().getMessage(exporter);
    EXPECT_NE(std::string::npos, message.find("Move.translate.x")) << message;
    EXPECT_NE(std::string::npos, message.find("cycle")) << message;
}

TEST_F(CurveNetExportsTest, TargetInsideNetworkRefused)
{
    const NodePtr net = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(net));
    const NodePtr exporter = makeExporter("Exporter", 3., insideOf(net));
    const NodePtr inner = makeExporter("Inner", 1., insideOf(net));
    ASSERT_TRUE(exporter && inner);
    const KnobIPtr innerGain = inner->getKnobByName("gain");
    exportTo(exporter, { std::make_pair(innerGain, 0), std::make_pair(translate, 0) });

    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(3.); }));
    pumpPosted();
    EXPECT_FALSE(bool(exports().getExporter(*innerGain, 0)));
    EXPECT_EQ(1., gainOf(inner)->getValueAtTime(3., 0));
    const std::string message = exports().getMessage(exporter);
    EXPECT_NE(std::string::npos, message.find("Net.Inner.gain")) << message;
    EXPECT_NE(std::string::npos, message.find("inside the network")) << message;
}

TEST_F(CurveNetExportsTest, DeleteNetworkUndrivesUndoRestores)
{
    const NodePtr net = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(net));
    const NodePtr exporter = makeExporter("Exporter", 7., insideOf(net));
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));

    net->deactivate(std::list<NodePtr>(), true, false, true, false);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(0.); }));
    EXPECT_FALSE(bool(exports().getExporter(*translate, 0)));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*translate, 0)));

    net->activate(std::list<NodePtr>(), true, false);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));
    EXPECT_EQ(exporter, getApp()->getCurveNetKnobDrivers()->getDriver(*translate, 0));
}

TEST_F(CurveNetExportsTest, SubscribersHearBindingsNotPublishes)
{
    int calls = 0;
    const CurveNetExports::Subscription subscription = exports().subscribe([&calls]() { ++calls; });
    ASSERT_TRUE(bool(subscription));
    const NodePtr exporter = makeExporter("Exporter", 2.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });

    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(2.); }));
    pumpPosted();
    EXPECT_GT(calls, 0);
    std::vector<CurveNetExports::Driven> driven = exports().getDriven();
    ASSERT_EQ(1u, driven.size());
    EXPECT_EQ(translate, driven[0].knob);
    EXPECT_EQ(0, driven[0].dimension);
    EXPECT_EQ(exporter, driven[0].exporter);

    calls = 0;
    gainOf(exporter)->setValue(4.);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(4.); }));
    pumpPosted();
    EXPECT_EQ(0, calls);

    exportTo(exporter, { std::make_pair(translate, 1) });
    ASSERT_TRUE(pumpUntil([&]() { return translateKnob()->getValueAtTime(3., 1) == 4.; }));
    pumpPosted();
    EXPECT_GT(calls, 0);
    driven = exports().getDriven();
    ASSERT_EQ(1u, driven.size());
    EXPECT_EQ(1, driven[0].dimension);

    calls = 0;
    exports().removeExporter(exporter);
    EXPECT_GT(calls, 0);
    EXPECT_TRUE(exports().getDriven().empty());
}

TEST_F(CurveNetExportsTest, SubscribersHearUndoOfANetworkDeletionOnceDriven)
{
    const NodePtr net = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(net));
    const NodePtr exporter = makeExporter("Exporter", 7., insideOf(net));
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));
    pumpPosted();

    int calls = 0;
    bool sawDriven = false;
    const CurveNetExports::Subscription subscription = exports().subscribe([&]() {
        ++calls;
        sawDriven = bool(exports().getExporter(*translate, 0));
    });
    net->deactivate(std::list<NodePtr>(), true, false, true, false);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(0.); }));
    pumpPosted();
    EXPECT_GT(calls, 0);
    EXPECT_FALSE(sawDriven);

    calls = 0;
    net->activate(std::list<NodePtr>(), true, false);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));
    pumpPosted();
    EXPECT_GT(calls, 0);
    EXPECT_TRUE(sawDriven);
}

TEST_F(CurveNetExportsTest, HashFollowsPublish)
{
    const NodePtr exporter = makeExporter("Exporter", 2.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(2.); }));
    const U64 before = move->getContentHash();

    gainOf(exporter)->setValue(9.);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(9.); }));
    EXPECT_NE(before, move->getContentHash());
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// A render thread reading one value of a knob for its render.
class DrivenValueReader
    : public QThread,
      public AbortableThread {
public:
    DrivenValueReader(const KnobIPtr& knob,
                      const AbortableRenderInfoPtr& render,
                      int dimension = 0)
        : QThread()
        , AbortableThread(this)
        , _knob(knob)
        , _render(render)
        , _dimension(dimension)
    {
    }

    double value() const { return _value.load(); }

private:
    virtual void run() OVERRIDE FINAL
    {
        setAbortInfo(false, _render, EffectInstancePtr());
        _value.store(dynamic_cast<KnobDouble*>(_knob.get())->getValueAtTime(3., _dimension));
        clearAbortInfo();
    }

    const KnobIPtr _knob;
    const AbortableRenderInfoPtr _render;
    const int _dimension;
    std::atomic<double> _value { -1. };
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

TEST_F(CurveNetExportsTest, BackgroundRenderSeesDrivenValueOnFirstFrame)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });

    std::string error;
    ASSERT_TRUE(exports().waitForDrivenValues([]() { return false; }, &error)) << error;
    EXPECT_TRUE(translateXIs(7.));

    gainOf(exporter)->setValue(9.);
    ASSERT_TRUE(exports().waitForDrivenValues([]() { return false; }, &error)) << error;
    EXPECT_TRUE(translateXIs(9.));
}

TEST_F(CurveNetExportsTest, InteractiveRenderWaitsForFirstCookAndCancelsPromptly)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    exports().flush();

    DrivenValueReader waiting(translate, AbortableRenderInfo::create(true, 0));
    waiting.start();
    ASSERT_TRUE(pumpUntil([&]() { return waiting.isFinished(); }));
    EXPECT_EQ(7., waiting.value());

    // Once a set is pinned a render reads it, the one the knob's hash folds, without waiting for
    // the edit's.
    gainOf(exporter)->setValue(11.);
    exports().flush();
    DrivenValueReader pinned(translate, AbortableRenderInfo::create(true, 0));
    pinned.start();
    ASSERT_TRUE(pinned.wait(5000));
    EXPECT_EQ(7., pinned.value());
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(11.); }));

    const NodePtr second = makeExporter("Second", 5.);
    ASSERT_TRUE(bool(second));
    exportTo(second, { std::make_pair(translate, 1) });
    exports().flush();
    const AbortableRenderInfoPtr render = AbortableRenderInfo::create(true, 0);
    DrivenValueReader cancelled(translate, render, 1);
    cancelled.start();
    // Without the event loop nothing publishes, so only the abort can end the wait.
    QThread::msleep(50);
    EXPECT_FALSE(cancelled.isFinished());
    QElapsedTimer sinceAbort;
    sinceAbort.start();
    render->setAborted();
    ASSERT_TRUE(cancelled.wait(5000));
    EXPECT_LT(sinceAbort.elapsed(), 500);
    ASSERT_TRUE(pumpUntil([&]() { return translateKnob()->getValueAtTime(3., 1) == 5.; }));
}

TEST_F(CurveNetExportsTest, FirstCookWaitFollowsAnEditMeanwhile)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    exports().flush();

    DrivenValueReader waiting(translate, AbortableRenderInfo::create(true, 0));
    waiting.start();
    QThread::msleep(20);
    gainOf(exporter)->setValue(9.);
    ASSERT_TRUE(pumpUntil([&]() { return waiting.isFinished(); }));
    EXPECT_EQ(9., waiting.value());
}

// A render reading a set cooked before the export stopped must not find its frames again under
// the hash of a fresh export of the same node.
TEST_F(CurveNetExportsTest, ExportedAgainNeverRepeatsAHash)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(bool(exporter));
    exportTo(exporter, { std::make_pair(translate, 0) });
    exports().flush();
    const U64 firstEmpty = translate->getDimensionContentHash(0);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));
    pumpPosted();
    const U64 firstSet = translate->getDimensionContentHash(0);

    exports().removeExporter(exporter);
    pumpPosted();
    exportTo(exporter, { std::make_pair(translate, 0) });
    exports().flush();
    const U64 againEmpty = translate->getDimensionContentHash(0);
    EXPECT_NE(firstEmpty, againEmpty);
    EXPECT_NE(firstSet, againEmpty);
    ASSERT_TRUE(pumpUntil([&]() { return translateXIs(7.); }));
    pumpPosted();
    const U64 againSet = translate->getDimensionContentHash(0);
    EXPECT_NE(firstEmpty, againSet);
    EXPECT_NE(firstSet, againSet);
}

namespace {

ExportsTestNode*
exportsTestNodeOf(const NodePtr& node)
{
    return node ? dynamic_cast<ExportsTestNode*>(node->getEffectInstance().get()) : nullptr;
}

} // namespace

TEST_F(CurveNetExportsTest, UserCancelFailsDrivenRender)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(exportsTestNodeOf(exporter) != nullptr);
    exportTo(exporter, { std::make_pair(translate, 0) });
    std::string error;
    ASSERT_TRUE(exports().waitForDrivenValues([]() { return false; }, &error)) << error;
    ASSERT_TRUE(translateXIs(7.));

    ExportsTestNode* const effect = exportsTestNodeOf(exporter);
    effect->holding.store(true);
    const int cooks = effect->cooks.load();
    gainOf(exporter)->setValue(9.);
    ASSERT_TRUE(pumpUntil([&]() { return effect->cooks.load() > cooks; }));

    // Cancelled while the render waits, the wait fails rather than render the previous values.
    CurveNetCookScheduler* const scheduler = getApp()->getCurveNetCookScheduler();
    QTimer::singleShot(20, qApp, [scheduler, exporter]() { scheduler->cancelByUser(exporter); });
    error.clear();
    EXPECT_FALSE(exports().waitForDrivenValues([]() { return false; }, &error));
    EXPECT_NE(std::string::npos, error.find(exporter->getFullyQualifiedName()));
    EXPECT_NE(std::string::npos, error.find("cancelled"));
    EXPECT_TRUE(scheduler->published(exporter).cancelled);

    // The cancel stands: the next render fails at once too.
    error.clear();
    EXPECT_FALSE(exports().waitForDrivenValues([]() { return false; }, &error));
    EXPECT_NE(std::string::npos, error.find(exporter->getFullyQualifiedName()));
    effect->holding.store(false);
}

TEST_F(CurveNetExportsTest, EditAfterCancelRendersAgain)
{
    const NodePtr exporter = makeExporter("Exporter", 7.);
    ASSERT_TRUE(exportsTestNodeOf(exporter) != nullptr);
    exportTo(exporter, { std::make_pair(translate, 0) });
    std::string error;
    ASSERT_TRUE(exports().waitForDrivenValues([]() { return false; }, &error)) << error;

    ExportsTestNode* const effect = exportsTestNodeOf(exporter);
    effect->holding.store(true);
    const int cooks = effect->cooks.load();
    gainOf(exporter)->setValue(9.);
    ASSERT_TRUE(pumpUntil([&]() { return effect->cooks.load() > cooks; }));
    CurveNetCookScheduler* const scheduler = getApp()->getCurveNetCookScheduler();
    scheduler->cancelByUser(exporter);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler->published(exporter).cancelled; }));
    EXPECT_FALSE(exports().waitForDrivenValues([]() { return false; }, &error));

    effect->holding.store(false);
    gainOf(exporter)->setValue(11.);
    error.clear();
    ASSERT_TRUE(exports().waitForDrivenValues([]() { return false; }, &error)) << error;
    EXPECT_TRUE(translateXIs(11.));
    EXPECT_FALSE(scheduler->published(exporter).cancelled);
}

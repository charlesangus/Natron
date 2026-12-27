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

#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoLayer.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::BezierPtr;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookScheduler;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetFetchNaming;
using NATRON_NAMESPACE::CurveNetKnobDrivers;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetRangeMode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::KeyFrame;
using NATRON_NAMESPACE::KeyframeTypeEnum;
using NATRON_NAMESPACE::KnobBoolPtr;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobChoicePtr;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobDoublePtr;
using NATRON_NAMESPACE::KnobI;
using NATRON_NAMESPACE::KnobIntPtr;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::KnobStringPtr;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::ProjectPtr;
using NATRON_NAMESPACE::RotoCurveContextPtr;
using NATRON_NAMESPACE::RotoItem;
using NATRON_NAMESPACE::RotoLayerPtr;
using NATRON_NAMESPACE::ViewIdx;
using NATRON_NAMESPACE::ViewSpec;

typedef std::vector<std::string> Names;

class CurveNetFetch
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        fetch = create(PLUGINID_CURVE_FETCH, getApp()->getProject(), "Fetch");
        ASSERT_TRUE(effectOf(fetch) != nullptr);
        setRange(fetch, 1., 10.);
        move = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Move");
        ASSERT_TRUE(bool(move));
    }

    virtual void TearDown() OVERRIDE
    {
        fetch.reset();
        move.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginId, collection);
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

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    static CurveNetNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobDoublePtr number(const NodePtr& node,
                                const std::string& name)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
    }

    static KnobStringPtr text(const NodePtr& node,
                              const std::string& attribute)
    {
        return std::dynamic_pointer_cast<KnobString>(effectOf(node)->getAttributeKnob(attribute));
    }

    static void setChoice(const NodePtr& node,
                          const std::string& attribute,
                          int index)
    {
        KnobChoice* const knob = dynamic_cast<KnobChoice*>(effectOf(node)->getAttributeKnob(attribute).get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(index);
    }

    static void setRange(const NodePtr& node,
                         double start,
                         double end)
    {
        setChoice(node, kCurveNetNodeParamRange, (int)CurveNetRangeMode::Custom);
        KnobDouble* const first = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamStart).get());
        KnobDouble* const last = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamEnd).get());
        ASSERT_TRUE(first && last);
        first->setValue(start);
        last->setValue(end);
    }

    static void setKnobs(const NodePtr& node,
                         const std::string& paths)
    {
        ASSERT_TRUE(bool(text(node, kCurveNetFetchParamKnobs)));
        text(node, kCurveNetFetchParamKnobs)->setValue(paths);
    }

    static std::string knobsOf(const NodePtr& node)
    {
        return text(node, kCurveNetFetchParamKnobs)->getValue();
    }

    static bool cook(const NodePtr& node,
                     CurveNetSampleSet* set,
                     std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effectOf(node)->cook(CurveNetCookContext(settings), set, error);
    }

    // The names of the curves cooked, or the error alone.
    static Names cookedNames(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        if (!cook(node, &set, &error)) {
            return Names(1, "error: " + error);
        }
        Names names;
        for (std::size_t i = 0; i < set.curveCount(); ++i) {
            names.push_back(set.curve(i).name());
        }

        return names;
    }

    static double firstValue(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(node, &set, &error)) << error;

        return (set.curveCount() > 0) ? set.curve(0).samples().front() : -1000.;
    }

    static std::string errorOf(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_FALSE(cook(node, &set, &error));

        return error;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    // The limit only ends a test that would hang.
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

    static void deactivate(const NodePtr& node)
    {
        node->deactivate(std::list<NodePtr>(), true, false, true, false);
    }

    static void activate(const NodePtr& node)
    {
        node->activate(std::list<NodePtr>(), true, false);
    }

    CurveNetKnobDrivers& drivers()
    {
        return *getApp()->getCurveNetKnobDrivers();
    }

    // A Fetch Knob in a new network of its own.
    NodePtr createInNetwork(const std::string& network,
                            const std::string& name)
    {
        const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), network);
        const NodePtr node = container ? create(PLUGINID_CURVE_FETCH, insideOf(container), name) : NodePtr();
        EXPECT_TRUE(effectOf(node) != nullptr);
        if (node) {
            setRange(node, 1., 10.);
        }

        return node;
    }

    // A node in the same group as other.
    NodePtr createBeside(const NodePtr& other,
                         const std::string& pluginId,
                         const std::string& name)
    {
        return create(pluginId, other->getGroup(), name);
    }

    static bool isRead(const KnobIPtr& target,
                       const NodePtr& fetchNode)
    {
        KnobI::ListenerDimsMap listeners;
        target->getListeners(listeners);
        const KnobI::ListenerDimsMap::const_iterator found = listeners.find(text(fetchNode, kCurveNetFetchParamKnobs));
        if (found == listeners.end()) {
            return false;
        }
        for (const NATRON_NAMESPACE::KnobI::ListenerDim& dimension : found->second) {
            if (dimension.isListening) {
                return true;
            }
        }

        return false;
    }

    static bool dependsOnAnything(const KnobIPtr& knob)
    {
        std::list<std::pair<NATRON_NAMESPACE::KnobIWPtr, int>> read;

        return knob->getExpressionDependencies(0, read) && !read.empty();
    }

    NodePtr fetch;
    NodePtr move;
};

TEST_F(CurveNetFetch, TransformCurvesExactAtIntegerFrames)
{
    const KnobDoublePtr translate = number(move, kTransformNodeParamTranslate);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr scale = number(move, kTransformNodeParamScale);
    ASSERT_TRUE(translate && rotate && scale);

    const KeyframeTypeEnum types[] = {
        NATRON_NAMESPACE::eKeyframeTypeConstant,
        NATRON_NAMESPACE::eKeyframeTypeLinear,
        NATRON_NAMESPACE::eKeyframeTypeSmooth,
        NATRON_NAMESPACE::eKeyframeTypeCatmullRom,
        NATRON_NAMESPACE::eKeyframeTypeCubic,
        NATRON_NAMESPACE::eKeyframeTypeHorizontal,
    };
    struct Animated {
        KnobDoublePtr knob;
        int dimension;
        double size;
    };
    const Animated animated[] = { { translate, 0, 137.3 }, { translate, 1, -41.7 }, { rotate, 0, 73.1 }, { scale, 0, 1.9 } };
    int first = 0;
    for (const Animated& a : animated) {
        for (int k = 0; k < 7; ++k) {
            const double time = 1. + 41.5 * k;
            a.knob->setValueAtTime(time, a.size * (0.3 + ((k * 5) % 7) / 7.), ViewSpec::all(), a.dimension);
            KeyFrame key;
            ASSERT_TRUE(a.knob->setInterpolationAtTime(NATRON_NAMESPACE::eCurveChangeReasonInternal, ViewSpec::all(), a.dimension, time, types[(k + first) % 6], &key));
        }
        ++first;
    }
    ASSERT_NO_THROW(scale->setExpression(1, "frame * 0.013 + 0.7", false, true));

    setRange(fetch, 1., 250.);
    setKnobs(fetch, "Move.translate Move.rotate Move.scale");
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;

    const Names expectedNames = { "translate_x", "translate_y", "rotate", "scale_x", "scale_y" };
    const Animated expected[] = { { translate, 0, 0. }, { translate, 1, 0. }, { rotate, 0, 0. }, { scale, 0, 0. }, { scale, 1, 0. } };
    ASSERT_EQ(expectedNames.size(), set.curveCount());
    for (std::size_t c = 0; c < expectedNames.size(); ++c) {
        EXPECT_EQ(expectedNames[c], set.curve(c).name());
        ASSERT_EQ(250u, set.curve(c).sampleCount());
        for (int frame = 1; frame <= 250; ++frame) {
            const double value = expected[c].knob->getValueAtTime(frame, expected[c].dimension, ViewIdx(0));
            EXPECT_EQ(value, set.curve(c).samples()[frame - 1]) << expectedNames[c] << " frame " << frame;
            EXPECT_EQ(value, set.curve(c).sample(frame)) << expectedNames[c] << " frame " << frame;
        }
    }
}

TEST_F(CurveNetFetch, LinkedKnobReadsItsMaster)
{
    const NodePtr master = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Master");
    ASSERT_TRUE(bool(master));
    const KnobDoublePtr source = number(master, kTransformNodeParamTranslate);
    const KnobDoublePtr linked = number(move, kTransformNodeParamTranslate);
    source->setValueAtTime(1., 3., ViewSpec::all(), 1);
    source->setValueAtTime(10., 21.7, ViewSpec::all(), 1);
    ASSERT_TRUE(linked->slaveTo(0, source, 1));

    setKnobs(fetch, "Move.translate.x");
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;
    ASSERT_EQ(1u, set.curveCount());
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_EQ(source->getValueAtTime(frame, 1, ViewIdx(0)), set.curve(0).samples()[frame - 1]) << frame;
    }

    const U64 hash = fetch->getContentHash();
    source->setValueAtTime(10., 30., ViewSpec::all(), 1);
    EXPECT_NE(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, ConvertsIntBoolAndChoice)
{
    const NATRON_NAMESPACE::EffectInstancePtr effect = move->getEffectInstance();
    const KnobIntPtr count = effect->createIntKnob("count", "Count", 1);
    const KnobBoolPtr enabled = effect->createBoolKnob("enabled", "Enabled");
    const KnobChoicePtr order = std::dynamic_pointer_cast<KnobChoice>(move->getKnobByName(kTransformNodeParamSkewOrder));
    ASSERT_TRUE(count && enabled && order);
    count->setValue(-7);
    enabled->setValue(true);
    order->setValue(1);

    setKnobs(fetch, "Move.count Move.enabled Move.skewOrder");
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;
    ASSERT_EQ(3u, set.curveCount());
    EXPECT_EQ(std::vector<double>(10, -7.), set.curve(0).samples());
    EXPECT_EQ(std::vector<double>(10, 1.), set.curve(1).samples());
    EXPECT_EQ(std::vector<double>(10, 1.), set.curve(2).samples());
}

TEST_F(CurveNetFetch, AnimatedIntAndBoolMatchTheirKnobs)
{
    const NATRON_NAMESPACE::EffectInstancePtr effect = move->getEffectInstance();
    const KnobIntPtr count = effect->createIntKnob("count", "Count", 1);
    const KnobBoolPtr enabled = effect->createBoolKnob("enabled", "Enabled");
    ASSERT_TRUE(count && enabled);
    count->setValueAtTime(1., -3, ViewSpec::all(), 0);
    count->setValueAtTime(10., 8, ViewSpec::all(), 0);
    enabled->setValueAtTime(1., false, ViewSpec::all(), 0);
    enabled->setValueAtTime(10., true, ViewSpec::all(), 0);

    setKnobs(fetch, "Move.count Move.enabled");
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;
    ASSERT_EQ(2u, set.curveCount());
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_EQ((double)count->getValueAtTime(frame, 0, ViewIdx(0)), set.curve(0).samples()[frame - 1]) << frame;
        EXPECT_EQ(enabled->getValueAtTime(frame, 0, ViewIdx(0)) ? 1. : 0., set.curve(1).samples()[frame - 1]) << frame;
    }
}

TEST_F(CurveNetFetch, KeyEditRekeys)
{
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    rotate->setValueAtTime(1., 5., ViewSpec::all(), 0);
    setKnobs(fetch, "Move.rotate");
    EXPECT_EQ(5., firstValue(fetch));

    U64 hash = fetch->getContentHash();
    rotate->setValueAtTime(1., 6., ViewSpec::all(), 0);
    EXPECT_NE(hash, fetch->getContentHash());
    EXPECT_EQ(6., firstValue(fetch));

    hash = fetch->getContentHash();
    rotate->setValueAtTime(10., 60., ViewSpec::all(), 0);
    EXPECT_NE(hash, fetch->getContentHash());

    hash = fetch->getContentHash();
    number(move, kTransformNodeParamSkewX)->setValue(2.);
    EXPECT_EQ(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, Wildcard)
{
    setKnobs(fetch, "Move.skew?");
    EXPECT_EQ(Names({ "skewX", "skewY" }), cookedNames(fetch));
    setKnobs(fetch, "Move.skew*");
    EXPECT_EQ(Names({ "skewX", "skewY", "skewOrder" }), cookedNames(fetch));
    setKnobs(fetch, "Move.scal*.y");
    EXPECT_EQ(Names({ "scale_y" }), cookedNames(fetch));

    setKnobs(fetch, "Move.nothing*");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Move.nothing*"));
    setKnobs(fetch, "Mo*.rotate");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Mo*.rotate"));

    // A button matches the pattern but holds no value over time.
    setKnobs(fetch, "Move.*Center");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Move.*Center"));
}

TEST_F(CurveNetFetch, WildcardNoticesNewKnob)
{
    ASSERT_TRUE(bool(move->getEffectInstance()->createDoubleKnob("extraA", "Extra A", 1)));
    setKnobs(fetch, "Move.extra*");
    EXPECT_EQ(Names({ "extraA" }), cookedNames(fetch));
    ASSERT_TRUE(bool(move->getEffectInstance()->createDoubleKnob("extraB", "Extra B", 1)));
    number(move, "extraB")->setValue(2.);
    pumpPosted();
    EXPECT_EQ(Names({ "extraA", "extraB" }), cookedNames(fetch));
}

TEST_F(CurveNetFetch, MissingKnobErrorNamesIt)
{
    EXPECT_EQ(Names(), cookedNames(fetch));

    for (const std::string& path : Names({ "Move.nothing", "Nobody.rotate", "Move.translate.q", "Move", "Move..rotate" })) {
        setKnobs(fetch, "Move.rotate " + path);
        EXPECT_NE(std::string::npos, errorOf(fetch).find("\"" + path + "\"")) << path;
    }

    ASSERT_TRUE(bool(move->getEffectInstance()->createStringKnob("note", "Note")));
    setKnobs(fetch, "Move.note");
    EXPECT_EQ("\"Move.note\" is not a number", errorOf(fetch));
}

TEST_F(CurveNetFetch, FailingExpressionNamesThePath)
{
    ASSERT_NO_THROW(number(move, kTransformNodeParamRotate)->setExpression(0, "[4., 5.][0 if frame != 3 else 9]", false, false));
    setKnobs(fetch, "Move.rotate");
    const std::string error = errorOf(fetch);
    EXPECT_NE(std::string::npos, error.find("Move.rotate")) << error;
    EXPECT_NE(std::string::npos, error.find("frame 3")) << error;
}

TEST_F(CurveNetFetch, ExpressionOnKnobsIsAnError)
{
    setKnobs(fetch, "Move.rotate");
    ASSERT_NO_THROW(text(fetch, kCurveNetFetchParamKnobs)->setExpression(0, "'Move.scale'", false, false));
    pumpPosted();
    const std::string error = errorOf(fetch);
    EXPECT_NE(std::string::npos, error.find("expression")) << error;

    text(fetch, kCurveNetFetchParamKnobs)->clearExpression(0, true);
    pumpPosted();
    setKnobs(fetch, "Move.rotate");
    EXPECT_EQ(Names({ "rotate" }), cookedNames(fetch));
}

TEST_F(CurveNetFetch, NamingModes)
{
    setKnobs(fetch, "Move.translate Move.rotate");
    EXPECT_EQ(Names({ "translate_x", "translate_y", "rotate" }), cookedNames(fetch));

    setChoice(fetch, kCurveNetFetchParamCurveNames, (int)CurveNetFetchNaming::NodeAndKnob);
    EXPECT_EQ(Names({ "Move_translate_x", "Move_translate_y", "Move_rotate" }), cookedNames(fetch));

    setChoice(fetch, kCurveNetFetchParamCurveNames, (int)CurveNetFetchNaming::Custom);
    text(fetch, kCurveNetFetchParamCustomNames)->setValue("t[xy] angle");
    EXPECT_EQ(Names({ "tx", "ty", "angle" }), cookedNames(fetch));
    text(fetch, kCurveNetFetchParamCustomNames)->setValue("t[xy]");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("2 names for 3"));
}

TEST_F(CurveNetFetch, DuplicateNamesAreAnError)
{
    ASSERT_TRUE(bool(create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other")));
    setKnobs(fetch, "Move.rotate Other.rotate");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("'rotate'"));
    setChoice(fetch, kCurveNetFetchParamCurveNames, (int)CurveNetFetchNaming::NodeAndKnob);
    EXPECT_EQ(Names({ "Move_rotate", "Other_rotate" }), cookedNames(fetch));
}

TEST_F(CurveNetFetch, NearestGroupWins)
{
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(container));
    const NodePtr inner = create(PLUGINID_CURVE_FETCH, insideOf(container), "Inner");
    ASSERT_TRUE(effectOf(inner) != nullptr);
    setRange(inner, 1., 2.);
    number(move, kTransformNodeParamRotate)->setValue(4.);

    setKnobs(inner, "Move.rotate");
    EXPECT_EQ(4., firstValue(inner));

    // A sibling of the same name as a node of the project.
    const NodePtr sibling = create(PLUGINID_CURVE_FETCH, insideOf(container), "Shared");
    const NodePtr outer = create(PLUGINID_CURVE_FETCH, getApp()->getProject(), "Shared");
    ASSERT_TRUE(effectOf(sibling) && effectOf(outer));
    setRange(sibling, 11., 12.);
    setRange(outer, 21., 22.);
    setKnobs(inner, "Shared.start");
    EXPECT_EQ(11., firstValue(inner));
    setKnobs(inner, "Net.Shared.start");
    EXPECT_EQ(11., firstValue(inner));
    setKnobs(inner, "app.Shared.start");
    EXPECT_EQ(21., firstValue(inner));
}

TEST_F(CurveNetFetch, FollowsRename)
{
    const NodePtr group = create(PLUGINID_NATRON_GROUP, getApp()->getProject(), "Box");
    ASSERT_TRUE(bool(group));
    const NodePtr inside = create(PLUGINID_NATRON_TRANSFORM, insideOf(group), "Deep");
    ASSERT_TRUE(bool(inside));
    number(inside, kTransformNodeParamSkewX)->setValue(9.);

    setKnobs(fetch, "Box.Deep.skewX  Move.translate.x\tMove.rot*");
    const Names names = { "skewX", "translate_x", "rotate" };
    EXPECT_EQ(names, cookedNames(fetch));

    move->setScriptName("Shifted");
    EXPECT_EQ("Box.Deep.skewX  Shifted.translate.x\tShifted.rot*", knobsOf(fetch));
    inside->setScriptName("Deeper");
    EXPECT_EQ("Box.Deeper.skewX  Shifted.translate.x\tShifted.rot*", knobsOf(fetch));
    group->setScriptName("Crate");
    EXPECT_EQ("Crate.Deeper.skewX  Shifted.translate.x\tShifted.rot*", knobsOf(fetch));
    EXPECT_EQ(names, cookedNames(fetch));
    EXPECT_EQ(9., firstValue(fetch));

    const U64 hash = fetch->getContentHash();
    number(inside, kTransformNodeParamSkewX)->setValue(10.);
    EXPECT_NE(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, DeletionIsAnErrorAndUndoRestoresTheKey)
{
    setKnobs(fetch, "Move.rotate");
    const U64 hash = fetch->getContentHash();

    deactivate(move);
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Move.rotate"));
    EXPECT_NE(hash, fetch->getContentHash());
    pumpPosted();
    EXPECT_EQ("Move.rotate", knobsOf(fetch));

    activate(move);
    EXPECT_EQ(Names({ "rotate" }), cookedNames(fetch));
    EXPECT_EQ(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, DeletedUserKnobIsAnError)
{
    const KnobDoublePtr extra = move->getEffectInstance()->createDoubleKnob("extra", "Extra", 1);
    ASSERT_TRUE(bool(extra));
    setKnobs(fetch, "Move.extra Move.rotate");
    EXPECT_EQ(Names({ "extra", "rotate" }), cookedNames(fetch));
    move->getEffectInstance()->deleteKnob(extra.get(), false);
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Move.extra"));
    pumpPosted();
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Move.extra"));
}

TEST_F(CurveNetFetch, ItemRenameRewritesPath)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const RotoLayerPtr layer = context->addLayer();
    ASSERT_TRUE(layer != nullptr);
    ASSERT_TRUE(layer->setScriptName("Outer"));
    const BezierPtr shape = context->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(shape != nullptr);
    ASSERT_TRUE(shape->setScriptName("Blob"));
    KnobDouble* const translate = dynamic_cast<KnobDouble*>(shape->getKnobByName("translate").get());
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(4., ViewSpec::all(), 0);

    setKnobs(fetch, "Mask.Outer.Blob.translate.x Mask.Blob.translate.y");
    EXPECT_EQ(Names({ "translate_x", "translate_y" }), cookedNames(fetch));
    EXPECT_EQ(4., firstValue(fetch));

    ASSERT_TRUE(shape->setScriptName("Spot"));
    EXPECT_EQ("Mask.Outer.Spot.translate.x Mask.Spot.translate.y", knobsOf(fetch));
    ASSERT_TRUE(layer->setScriptName("Shell"));
    EXPECT_EQ("Mask.Shell.Spot.translate.x Mask.Spot.translate.y", knobsOf(fetch));
    roto->setScriptName("Matte");
    EXPECT_EQ("Matte.Shell.Spot.translate.x Matte.Spot.translate.y", knobsOf(fetch));
    EXPECT_EQ(Names({ "translate_x", "translate_y" }), cookedNames(fetch));

    const U64 hash = fetch->getContentHash();
    translate->setValue(7., ViewSpec::all(), 0);
    EXPECT_NE(hash, fetch->getContentHash());
    EXPECT_EQ(7., firstValue(fetch));
}

TEST_F(CurveNetFetch, ItemDeleteErrorsUndoRestores)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, getApp()->getProject(), "Mask");
    ASSERT_TRUE(bool(roto));
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(context != nullptr);
    const BezierPtr shape = context->makeSquare(0., 0., 10., 0.);
    ASSERT_TRUE(shape != nullptr);
    const RotoLayerPtr layer = shape->getParentLayer();
    ASSERT_TRUE(layer != nullptr);
    const std::string path = "Mask." + shape->getScriptName() + ".opacity";
    setKnobs(fetch, path);
    EXPECT_EQ(Names({ "opacity" }), cookedNames(fetch));
    const U64 hash = fetch->getContentHash();

    context->removeItem(shape, RotoItem::eSelectionReasonOther);
    EXPECT_NE(std::string::npos, errorOf(fetch).find(path));
    EXPECT_NE(hash, fetch->getContentHash());
    pumpPosted();
    EXPECT_EQ(path, knobsOf(fetch));

    context->addItem(layer, 0, shape, RotoItem::eSelectionReasonOther);
    EXPECT_EQ(Names({ "opacity" }), cookedNames(fetch));
    EXPECT_EQ(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, NodeCreatedLaterIsFound)
{
    setKnobs(fetch, "Later.rotate");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Later.rotate"));
    ASSERT_TRUE(bool(create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Later")));
    pumpPosted();
    EXPECT_EQ(Names({ "rotate" }), cookedNames(fetch));
}

TEST_F(CurveNetFetch, SaveLoadKeepsKey)
{
    const ProjectPtr project = getApp()->getProject();
    number(move, kTransformNodeParamRotate)->setValueAtTime(1., 5., ViewSpec::all(), 0);
    number(move, kTransformNodeParamRotate)->setValueAtTime(10., 8., ViewSpec::all(), 0);
    setKnobs(fetch, "Move.rotate Move.trans*");
    setChoice(fetch, kCurveNetFetchParamCurveNames, (int)CurveNetFetchNaming::NodeAndKnob);
    const Names names = cookedNames(fetch);
    ASSERT_LT(2u, names.size());
    const U64 hash = fetch->getContentHash();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("fetch.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));
    fetch.reset();
    move.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    // The saved fetch comes before the node it reads.
    fetch = project->getNodeByName("Fetch");
    move = project->getNodeByName("Move");
    ASSERT_TRUE(effectOf(fetch) && move);
    EXPECT_EQ("Move.rotate Move.trans*", knobsOf(fetch));
    EXPECT_EQ(hash, fetch->getContentHash());
    EXPECT_EQ(names, cookedNames(fetch));
    EXPECT_EQ(5., firstValue(fetch));
    number(move, kTransformNodeParamRotate)->setValueAtTime(1., 6., ViewSpec::all(), 0);
    EXPECT_NE(hash, fetch->getContentHash());
}

TEST_F(CurveNetFetch, CycleTerminates)
{
    const NodePtr other = create(PLUGINID_CURVE_FETCH, getApp()->getProject(), "Other");
    ASSERT_TRUE(effectOf(other) != nullptr);
    setRange(other, 1., 2.);
    setKnobs(fetch, "Other.knobs Other.start");
    setKnobs(other, "Fetch.knobs Fetch.start");
    (void)fetch->getContentHash();
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Other.knobs"));
    other->setScriptName("Renamed");
    EXPECT_EQ("Renamed.knobs Renamed.start", knobsOf(fetch));

    setKnobs(fetch, "Renamed.start");
    setKnobs(other, "Fetch.start");
    number(fetch, "start")->setValue(2.);
    EXPECT_EQ(2., firstValue(other));
    EXPECT_EQ(1., firstValue(fetch));
    pumpPosted();
}

TEST_F(CurveNetFetch, CookOnAWorkerSurvivesDeletion)
{
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(container));
    const NodePtr inner = create(PLUGINID_CURVE_FETCH, insideOf(container), "Inner");
    ASSERT_TRUE(effectOf(inner) != nullptr);
    setRange(inner, 1., 20000.);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    rotate->setValueAtTime(1., 5., ViewSpec::all(), 0);
    rotate->setValueAtTime(20000., 9., ViewSpec::all(), 0);
    setKnobs(inner, "Move.rotate");

    CurveNetCookScheduler& scheduler = *getApp()->getCurveNetCookScheduler();
    const std::unique_ptr<CurveNetCookScheduler::Subscription> subscription = scheduler.subscribe(inner, []() { });
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler.published(inner).cooking && scheduler.published(inner).set; }));
    ASSERT_EQ(1u, scheduler.published(inner).set->curveCount());
    EXPECT_EQ(5., scheduler.published(inner).set->curve(0).samples().front());

    // The new cook is started, or about to be, when the node goes for good.
    rotate->setValueAtTime(1., 6., ViewSpec::all(), 0);
    pumpPosted();
    move->destroyNode(true, false);
    move.reset();
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler.published(inner).cooking && !scheduler.published(inner).error.empty(); }));
    EXPECT_NE(std::string::npos, scheduler.published(inner).error.find("Move.rotate"));
}

TEST_F(CurveNetFetch, WorkerDoesNotDestroyTheNode)
{
    setKnobs(fetch, "Move.rotate");
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effectOf(fetch)->resolveCookSettings(&settings, &error)) << error;
    CurveNetSampleSet set;
    bool cooked = false;
    std::thread worker([&]() {
        cooked = effectOf(fetch)->cook(CurveNetCookContext(settings), &set, &error);
    });
    worker.join();
    ASSERT_TRUE(cooked) << error;

    // What the cook held goes from the event loop, and at once when the cooks are quit.
    const NATRON_NAMESPACE::NodeWPtr weak = move;
    QThread* destroyedOn = nullptr;
    QObject::connect(move.get(), &QObject::destroyed, [&destroyedOn]() { destroyedOn = QThread::currentThread(); });
    move->destroyNode(true, false);
    move.reset();
    fetch->getEffectInstance()->quitBackgroundWork(true);
    ASSERT_TRUE(pumpUntil([&]() { return weak.expired(); }));
    EXPECT_EQ(qApp->thread(), destroyedOn);
}

TEST_F(CurveNetFetch, DrivenKnobRefusedNamingKnob)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    const NodePtr wave = createBeside(inner, PLUGINID_CURVE_WAVE, "Wave");
    ASSERT_TRUE(inner && wave);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr translate = number(move, kTransformNodeParamTranslate);
    rotate->setValue(4.);

    setKnobs(inner, "Move.rotate");
    EXPECT_EQ(4., firstValue(inner));
    ASSERT_TRUE(isRead(rotate, inner));

    // The two nodes are not connected: the network as a whole drives the parameter.
    drivers().setDriven(wave, { { rotate, 0 }, { translate, 1 } });
    EXPECT_EQ("Fetching Move.rotate forms a cycle: this network drives it", errorOf(inner));
    EXPECT_FALSE(isRead(rotate, inner));

    setKnobs(inner, "Move.translate");
    EXPECT_EQ("Fetching Move.translate.y forms a cycle: this network drives it", errorOf(inner));
    EXPECT_FALSE(isRead(translate, inner));

    // The other dimension is no part of the cycle.
    setKnobs(inner, "Move.translate.x");
    EXPECT_EQ(Names(1, "translate_x"), cookedNames(inner));
    EXPECT_TRUE(isRead(translate, inner));

    // Nor is anything one for a fetch outside the network.
    setKnobs(fetch, "Move.rotate");
    EXPECT_EQ(4., firstValue(fetch));
}

TEST_F(CurveNetFetch, ExpressionCycleRefused)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    const NodePtr other = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other");
    ASSERT_TRUE(inner && other);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr read = number(other, kTransformNodeParamRotate);
    drivers().setDriven(inner, { { rotate, 0 } });
    ASSERT_NO_THROW(read->setExpression(0, "Move.rotate.get() + 1", false, true));
    ASSERT_TRUE(dependsOnAnything(read));

    setKnobs(inner, "Other.rotate");
    EXPECT_EQ("Fetching Other.rotate forms a cycle: it depends on Move.rotate, which this network drives", errorOf(inner));
    EXPECT_FALSE(isRead(read, inner));

    // Without a driver, through an expression that reads what the node fetches.
    const KnobDoublePtr length = number(move, kTransformNodeParamTranslate);
    ASSERT_NO_THROW(length->setExpression(0, "len(Fetch.knobs.get())", false, true));
    ASSERT_TRUE(dependsOnAnything(length));
    setKnobs(fetch, "Move.translate.x");
    EXPECT_EQ("Fetching Move.translate.x forms a cycle: it depends on this node", errorOf(fetch));
    setKnobs(fetch, "Move.translate.y");
    EXPECT_EQ(0., firstValue(fetch));
}

TEST_F(CurveNetFetch, CycleThroughCurveNetReadRefused)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    const NodePtr wave = createBeside(inner, PLUGINID_CURVE_WAVE, "Wave");
    const NodePtr other = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other");
    ASSERT_TRUE(inner && wave && other);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr read = number(other, kTransformNodeParamRotate);

    // Set before the fetch, which the read itself would refuse after.
    ASSERT_NO_THROW(rotate->setExpression(0, "curveNet(\"Net/Wave/out\")", false, false));
    pumpPosted();
    std::list<NodePtr> reads;
    rotate->getCurveNetReads(0, &reads);
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(wave, reads.front());

    setKnobs(inner, "Move.rotate");
    EXPECT_EQ("Fetching Move.rotate forms a cycle: it reads this network through curveNet()", errorOf(inner));
    EXPECT_FALSE(isRead(rotate, inner));

    ASSERT_NO_THROW(read->setExpression(0, "Move.rotate.get() + 1", false, true));
    ASSERT_TRUE(dependsOnAnything(read));
    setKnobs(inner, "Other.rotate");
    EXPECT_EQ("Fetching Other.rotate forms a cycle: it depends on Move.rotate, which reads this network through curveNet()", errorOf(inner));
    EXPECT_FALSE(isRead(read, inner));

    // A fetch outside the network closes no cycle.
    setKnobs(fetch, "Other.rotate");
    EXPECT_TRUE(isRead(read, fetch));
}

TEST_F(CurveNetFetch, MetadataCycleRefused)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    const NodePtr other = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other");
    ASSERT_TRUE(inner && other);
    const KnobDoublePtr read = number(other, kTransformNodeParamRotate);
    ASSERT_NO_THROW(read->setExpression(0, "int(Move.metadata('exr/tag', 1) or 0)", false, true));
    std::list<NodePtr> sources;
    read->getMetadataDependencies(0, &sources);
    ASSERT_EQ(1u, sources.size());

    setKnobs(inner, "Other.rotate");
    EXPECT_EQ(0., firstValue(inner));

    // The hash of a node covers all its parameters.
    drivers().setDriven(inner, { { number(move, kTransformNodeParamScale), 0 } });
    EXPECT_EQ("Fetching Other.rotate forms a cycle: it depends on Move.scale.x, which this network drives", errorOf(inner));
}

TEST_F(CurveNetFetch, CycleAddedLaterDetected)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    const NodePtr other = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other");
    ASSERT_TRUE(inner && other);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr read = number(other, kTransformNodeParamRotate);
    const std::string refused = "Fetching Other.rotate forms a cycle: it depends on Move.rotate, which this network drives";
    drivers().setDriven(inner, { { rotate, 0 } });
    rotate->setValue(7.);
    read->setValue(3.);
    setKnobs(inner, "Other.rotate");
    EXPECT_EQ(3., firstValue(inner));

    // An expression, then a link, made on the fetched parameter and taken away again.
    ASSERT_NO_THROW(read->setExpression(0, "Move.rotate.get()", false, true));
    pumpPosted();
    EXPECT_EQ(refused, errorOf(inner));
    read->clearExpression(0, true);
    pumpPosted();
    EXPECT_EQ(Names(1, "rotate"), cookedNames(inner));
    EXPECT_TRUE(isRead(read, inner));

    ASSERT_TRUE(read->slaveTo(0, rotate, 0));
    pumpPosted();
    EXPECT_EQ(refused, errorOf(inner));
    read->unSlave(0, false);
    pumpPosted();
    EXPECT_EQ(Names(1, "rotate"), cookedNames(inner));

    // A driver is noticed before setDriven() returns.
    drivers().setDriven(inner, { { rotate, 0 }, { read, 0 } });
    EXPECT_EQ("Fetching Other.rotate forms a cycle: this network drives it", errorOf(inner));
    drivers().setDriven(inner, {});
    EXPECT_EQ(Names(1, "rotate"), cookedNames(inner));
    EXPECT_EQ(0u, drivers().size());
}

TEST_F(CurveNetFetch, RetargetClearsError)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    ASSERT_TRUE(bool(inner));
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    drivers().setDriven(inner, { { rotate, 0 } });
    setKnobs(inner, "Move.rotate");
    pumpPosted();
    EXPECT_NE(std::string::npos, errorOf(inner).find("Move.rotate"));
    pumpPosted();
    EXPECT_NE(std::string::npos, errorOf(inner).find("Move.rotate"));

    setKnobs(inner, "Move.scale.x");
    EXPECT_EQ(1., firstValue(inner));
    pumpPosted();
    EXPECT_EQ(1., firstValue(inner));
}

TEST_F(CurveNetFetch, OtherNetworksKnobAllowed)
{
    const NodePtr first = createInNetwork("NetA", "First");
    const NodePtr second = createInNetwork("NetB", "Second");
    const NodePtr other = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other");
    ASSERT_TRUE(first && second && other);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr driven = number(other, kTransformNodeParamRotate);
    rotate->setValue(5.);
    drivers().setDriven(first, { { rotate, 0 } });
    drivers().setDriven(second, { { driven, 0 } });

    setKnobs(second, "Move.rotate");
    EXPECT_EQ(5., firstValue(second));
    EXPECT_TRUE(isRead(rotate, second));

    // Reading back what that network drives makes a cycle of the two, refused in both.
    setKnobs(first, "Other.rotate");
    EXPECT_EQ("Fetching Other.rotate forms a cycle: it depends on Move.rotate, which this network drives", errorOf(first));
    pumpPosted();
    EXPECT_EQ("Fetching Move.rotate forms a cycle: it depends on Other.rotate, which this network drives", errorOf(second));
    EXPECT_FALSE(isRead(rotate, second));
    EXPECT_FALSE(isRead(driven, first));

    // Ending it on one side frees the other.
    setKnobs(first, "Move.scale.x");
    pumpPosted();
    EXPECT_EQ(5., firstValue(second));
    EXPECT_TRUE(isRead(rotate, second));
}

TEST_F(CurveNetFetch, RefusalDoesNotHangHash)
{
    // Each network drives a parameter and fetches the one before twice, which makes as many ways
    // through as 2 to the number of layers.
    const int layers = 24;
    std::vector<NodePtr> moves;
    std::vector<NodePtr> fetches;
    for (int i = 0; i < layers; ++i) {
        const std::string index = std::to_string(i);
        const NodePtr layerMove = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Layer" + index);
        const NodePtr one = createInNetwork("Net" + index, "One");
        const NodePtr two = one ? createBeside(one, PLUGINID_CURVE_FETCH, "Two") : NodePtr();
        ASSERT_TRUE(layerMove && one && two);
        if (i > 0) {
            setKnobs(one, "Layer" + std::to_string(i - 1) + ".rotate");
            setKnobs(two, "Layer" + std::to_string(i - 1) + ".rotate");
        }
        drivers().setDriven(one, { { number(layerMove, kTransformNodeParamRotate), 0 } });
        moves.push_back(layerMove);
        fetches.push_back(one);
    }
    const std::string last = "Layer" + std::to_string(layers - 1) + ".rotate";
    setKnobs(fetch, last);
    EXPECT_EQ(0., firstValue(fetch));

    // Now the first network reads the last one, and every fetch is part of a cycle but the one
    // outside.
    setKnobs(fetches.front(), last);
    pumpPosted();
    for (const NodePtr& node : fetches) {
        (void)node->getContentHash();
        EXPECT_NE(std::string::npos, errorOf(node).find("forms a cycle"));
    }
    EXPECT_EQ(0., firstValue(fetch));
    const U64 before = fetch->getContentHash();
    number(moves.back(), kTransformNodeParamRotate)->setValue(1.);
    pumpPosted();
    EXPECT_NE(before, fetch->getContentHash());
    EXPECT_EQ(1., firstValue(fetch));
}

TEST_F(CurveNetFetch, RefusedTargetIsFollowed)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    ASSERT_TRUE(bool(inner));
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    drivers().setDriven(inner, { { rotate, 0 } });
    setKnobs(inner, "Move.rotate");
    ASSERT_FALSE(isRead(rotate, inner));

    move->setScriptName("Moved");
    EXPECT_EQ("Moved.rotate", knobsOf(inner));
    EXPECT_EQ("Fetching Moved.rotate forms a cycle: this network drives it", errorOf(inner));

    deactivate(move);
    pumpPosted();
    EXPECT_EQ("There is no parameter \"Moved.rotate\"", errorOf(inner));
    activate(move);
    pumpPosted();
    EXPECT_EQ("Fetching Moved.rotate forms a cycle: this network drives it", errorOf(inner));
}

TEST_F(CurveNetFetch, DriverEntriesFollowTheirNodesAndKnobs)
{
    const NodePtr inner = createInNetwork("Net", "Inner");
    NodePtr wave = createBeside(inner, PLUGINID_CURVE_WAVE, "Wave");
    NodePtr noise = createBeside(inner, PLUGINID_CURVE_NOISE, "Noise");
    ASSERT_TRUE(inner && wave && noise);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    const KnobDoublePtr scale = number(move, kTransformNodeParamScale);
    KnobDoublePtr extra = move->getEffectInstance()->createDoubleKnob("extra", "Extra", 1);
    ASSERT_TRUE(bool(extra));

    std::vector<CurveNetKnobDrivers::Dimension> changed;
    int calls = 0;
    CurveNetKnobDrivers::Subscription subscription = drivers().subscribe([&](const std::vector<CurveNetKnobDrivers::Dimension>& dimensions) {
        changed = dimensions;
        ++calls;
    });
    drivers().setDriven(wave, { { rotate, 0 }, { scale, -1 }, { extra, 0 }, { rotate, 5 }, { KnobIPtr(), 0 } });
    EXPECT_EQ(1, calls);
    EXPECT_EQ(4u, changed.size());
    EXPECT_EQ(4u, drivers().size());
    EXPECT_EQ(wave, drivers().getDriver(*scale, 1));
    drivers().setDriven(wave, { { rotate, 0 }, { scale, -1 }, { extra, 0 } });
    EXPECT_EQ(1, calls);

    // The last to declare a dimension has it.
    drivers().setDriven(noise, { { scale, 0 } });
    ASSERT_EQ(1u, changed.size());
    EXPECT_TRUE(changed[0] == CurveNetKnobDrivers::Dimension(scale.get(), 0));
    EXPECT_EQ(noise, drivers().getDriver(*scale, 0));
    EXPECT_EQ(wave, drivers().getDriver(*scale, 1));

    // Deleting the driver frees what it drives, and undoing that takes it again.
    setKnobs(inner, "Move.rotate");
    EXPECT_NE(std::string::npos, errorOf(inner).find("forms a cycle"));
    deactivate(wave);
    EXPECT_FALSE(bool(drivers().getDriver(*rotate, 0)));
    EXPECT_EQ(4u, drivers().size());
    EXPECT_EQ(Names(1, "rotate"), cookedNames(inner));
    activate(wave);
    EXPECT_EQ(wave, drivers().getDriver(*rotate, 0));
    EXPECT_NE(std::string::npos, errorOf(inner).find("forms a cycle"));

    // A deleted parameter is gone for good.
    move->getEffectInstance()->deleteKnob(extra.get(), false);
    extra.reset();
    ASSERT_TRUE(pumpUntil([&]() { return drivers().size() == 3u; }));

    // So is a destroyed node.
    const int callsBefore = calls;
    const NATRON_NAMESPACE::NodeWPtr weak = noise;
    noise->destroyNode(true, false);
    noise.reset();
    ASSERT_TRUE(pumpUntil([&]() { return weak.expired() && (drivers().size() == 2u); }));
    EXPECT_EQ(callsBefore + 1, calls);
    EXPECT_FALSE(bool(drivers().getDriver(*scale, 0)));

    subscription.reset();
    drivers().setDriven(wave, {});
    EXPECT_EQ(callsBefore + 1, calls);
    EXPECT_EQ(0u, drivers().size());
}

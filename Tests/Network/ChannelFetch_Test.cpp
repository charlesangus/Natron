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
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Channel/ChannelCookScheduler.h"
#include "Engine/Nodes/Network/Channel/ChannelFetch.h"
#include "Engine/Nodes/Network/Channel/ChannelNetwork.h"
#include "Engine/Nodes/Network/Channel/ChannelNode.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::ChannelCookContext;
using NATRON_NAMESPACE::ChannelCookScheduler;
using NATRON_NAMESPACE::ChannelCookSettings;
using NATRON_NAMESPACE::ChannelFetchNaming;
using NATRON_NAMESPACE::ChannelNode;
using NATRON_NAMESPACE::ChannelRangeMode;
using NATRON_NAMESPACE::ChannelSampleSet;
using NATRON_NAMESPACE::KeyFrame;
using NATRON_NAMESPACE::KeyframeTypeEnum;
using NATRON_NAMESPACE::KnobBoolPtr;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobChoicePtr;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobDoublePtr;
using NATRON_NAMESPACE::KnobIntPtr;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::KnobStringPtr;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::ProjectPtr;
using NATRON_NAMESPACE::ViewIdx;
using NATRON_NAMESPACE::ViewSpec;

typedef std::vector<std::string> Names;

class ChannelFetch
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        fetch = create(PLUGINID_CHANNEL_FETCH, getApp()->getProject(), "Fetch");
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

    static ChannelNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ChannelNode*>(node->getEffectInstance().get()) : nullptr;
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
        setChoice(node, kChannelNodeParamRange, (int)ChannelRangeMode::Custom);
        KnobDouble* const first = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kChannelNodeParamStart).get());
        KnobDouble* const last = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kChannelNodeParamEnd).get());
        ASSERT_TRUE(first && last);
        first->setValue(start);
        last->setValue(end);
    }

    static void setKnobs(const NodePtr& node,
                         const std::string& paths)
    {
        ASSERT_TRUE(bool(text(node, kChannelFetchParamKnobs)));
        text(node, kChannelFetchParamKnobs)->setValue(paths);
    }

    static std::string knobsOf(const NodePtr& node)
    {
        return text(node, kChannelFetchParamKnobs)->getValue();
    }

    static bool cook(const NodePtr& node,
                     ChannelSampleSet* set,
                     std::string* error)
    {
        ChannelCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effectOf(node)->cook(ChannelCookContext(settings), set, error);
    }

    // The names of the channels cooked, or the error alone.
    static Names cookedNames(const NodePtr& node)
    {
        ChannelSampleSet set;
        std::string error;
        if (!cook(node, &set, &error)) {
            return Names(1, "error: " + error);
        }
        Names names;
        for (std::size_t i = 0; i < set.channelCount(); ++i) {
            names.push_back(set.channel(i).name());
        }

        return names;
    }

    static double firstValue(const NodePtr& node)
    {
        ChannelSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(node, &set, &error)) << error;

        return (set.channelCount() > 0) ? set.channel(0).samples().front() : -1000.;
    }

    static std::string errorOf(const NodePtr& node)
    {
        ChannelSampleSet set;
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

    NodePtr fetch;
    NodePtr move;
};

TEST_F(ChannelFetch, TransformCurvesExactAtIntegerFrames)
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
    ChannelSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;

    const Names expectedNames = { "translate_x", "translate_y", "rotate", "scale_x", "scale_y" };
    const Animated expected[] = { { translate, 0, 0. }, { translate, 1, 0. }, { rotate, 0, 0. }, { scale, 0, 0. }, { scale, 1, 0. } };
    ASSERT_EQ(expectedNames.size(), set.channelCount());
    for (std::size_t c = 0; c < expectedNames.size(); ++c) {
        EXPECT_EQ(expectedNames[c], set.channel(c).name());
        ASSERT_EQ(250u, set.channel(c).sampleCount());
        for (int frame = 1; frame <= 250; ++frame) {
            const double value = expected[c].knob->getValueAtTime(frame, expected[c].dimension, ViewIdx(0));
            EXPECT_EQ(value, set.channel(c).samples()[frame - 1]) << expectedNames[c] << " frame " << frame;
            EXPECT_EQ(value, set.channel(c).sample(frame)) << expectedNames[c] << " frame " << frame;
        }
    }
}

TEST_F(ChannelFetch, LinkedKnobReadsItsMaster)
{
    const NodePtr master = create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Master");
    ASSERT_TRUE(bool(master));
    const KnobDoublePtr source = number(master, kTransformNodeParamTranslate);
    const KnobDoublePtr linked = number(move, kTransformNodeParamTranslate);
    source->setValueAtTime(1., 3., ViewSpec::all(), 1);
    source->setValueAtTime(10., 21.7, ViewSpec::all(), 1);
    ASSERT_TRUE(linked->slaveTo(0, source, 1));

    setKnobs(fetch, "Move.translate.x");
    ChannelSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;
    ASSERT_EQ(1u, set.channelCount());
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_EQ(source->getValueAtTime(frame, 1, ViewIdx(0)), set.channel(0).samples()[frame - 1]) << frame;
    }

    const U64 hash = fetch->getContentHash();
    source->setValueAtTime(10., 30., ViewSpec::all(), 1);
    EXPECT_NE(hash, fetch->getContentHash());
}

TEST_F(ChannelFetch, ConvertsIntBoolAndChoice)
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
    ChannelSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(fetch, &set, &error)) << error;
    ASSERT_EQ(3u, set.channelCount());
    EXPECT_EQ(std::vector<double>(10, -7.), set.channel(0).samples());
    EXPECT_EQ(std::vector<double>(10, 1.), set.channel(1).samples());
    EXPECT_EQ(std::vector<double>(10, 1.), set.channel(2).samples());
}

TEST_F(ChannelFetch, KeyEditRekeys)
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

TEST_F(ChannelFetch, Wildcard)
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

TEST_F(ChannelFetch, WildcardNoticesNewKnob)
{
    ASSERT_TRUE(bool(move->getEffectInstance()->createDoubleKnob("extraA", "Extra A", 1)));
    setKnobs(fetch, "Move.extra*");
    EXPECT_EQ(Names({ "extraA" }), cookedNames(fetch));
    ASSERT_TRUE(bool(move->getEffectInstance()->createDoubleKnob("extraB", "Extra B", 1)));
    number(move, "extraB")->setValue(2.);
    pumpPosted();
    EXPECT_EQ(Names({ "extraA", "extraB" }), cookedNames(fetch));
}

TEST_F(ChannelFetch, MissingKnobErrorNamesIt)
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

TEST_F(ChannelFetch, FailingExpressionNamesThePath)
{
    ASSERT_NO_THROW(number(move, kTransformNodeParamRotate)->setExpression(0, "[4., 5.][0 if frame != 3 else 9]", false, false));
    setKnobs(fetch, "Move.rotate");
    const std::string error = errorOf(fetch);
    EXPECT_NE(std::string::npos, error.find("Move.rotate")) << error;
    EXPECT_NE(std::string::npos, error.find("frame 3")) << error;
}

TEST_F(ChannelFetch, ExpressionOnKnobsIsAnError)
{
    setKnobs(fetch, "Move.rotate");
    ASSERT_NO_THROW(text(fetch, kChannelFetchParamKnobs)->setExpression(0, "'Move.scale'", false, false));
    pumpPosted();
    const std::string error = errorOf(fetch);
    EXPECT_NE(std::string::npos, error.find("expression")) << error;

    text(fetch, kChannelFetchParamKnobs)->clearExpression(0, true);
    pumpPosted();
    setKnobs(fetch, "Move.rotate");
    EXPECT_EQ(Names({ "rotate" }), cookedNames(fetch));
}

TEST_F(ChannelFetch, NamingModes)
{
    setKnobs(fetch, "Move.translate Move.rotate");
    EXPECT_EQ(Names({ "translate_x", "translate_y", "rotate" }), cookedNames(fetch));

    setChoice(fetch, kChannelFetchParamChannelNames, (int)ChannelFetchNaming::NodeAndKnob);
    EXPECT_EQ(Names({ "Move_translate_x", "Move_translate_y", "Move_rotate" }), cookedNames(fetch));

    setChoice(fetch, kChannelFetchParamChannelNames, (int)ChannelFetchNaming::Custom);
    text(fetch, kChannelFetchParamCustomNames)->setValue("t[xy] angle");
    EXPECT_EQ(Names({ "tx", "ty", "angle" }), cookedNames(fetch));
    text(fetch, kChannelFetchParamCustomNames)->setValue("t[xy]");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("2 names for 3"));
}

TEST_F(ChannelFetch, DuplicateNamesAreAnError)
{
    ASSERT_TRUE(bool(create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Other")));
    setKnobs(fetch, "Move.rotate Other.rotate");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("'rotate'"));
    setChoice(fetch, kChannelFetchParamChannelNames, (int)ChannelFetchNaming::NodeAndKnob);
    EXPECT_EQ(Names({ "Move_rotate", "Other_rotate" }), cookedNames(fetch));
}

TEST_F(ChannelFetch, NearestGroupWins)
{
    const NodePtr container = create(PLUGINID_NATRON_CHANNELNETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(container));
    const NodePtr inner = create(PLUGINID_CHANNEL_FETCH, insideOf(container), "Inner");
    ASSERT_TRUE(effectOf(inner) != nullptr);
    setRange(inner, 1., 2.);
    number(move, kTransformNodeParamRotate)->setValue(4.);

    setKnobs(inner, "Move.rotate");
    EXPECT_EQ(4., firstValue(inner));

    // A sibling of the same name as a node of the project.
    const NodePtr sibling = create(PLUGINID_CHANNEL_FETCH, insideOf(container), "Shared");
    const NodePtr outer = create(PLUGINID_CHANNEL_FETCH, getApp()->getProject(), "Shared");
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

TEST_F(ChannelFetch, FollowsRename)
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

TEST_F(ChannelFetch, DeletionIsAnErrorAndUndoRestoresTheKey)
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

TEST_F(ChannelFetch, DeletedUserKnobIsAnError)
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

TEST_F(ChannelFetch, NodeCreatedLaterIsFound)
{
    setKnobs(fetch, "Later.rotate");
    EXPECT_NE(std::string::npos, errorOf(fetch).find("Later.rotate"));
    ASSERT_TRUE(bool(create(PLUGINID_NATRON_TRANSFORM, getApp()->getProject(), "Later")));
    pumpPosted();
    EXPECT_EQ(Names({ "rotate" }), cookedNames(fetch));
}

TEST_F(ChannelFetch, SaveLoadKeepsKey)
{
    const ProjectPtr project = getApp()->getProject();
    number(move, kTransformNodeParamRotate)->setValueAtTime(1., 5., ViewSpec::all(), 0);
    number(move, kTransformNodeParamRotate)->setValueAtTime(10., 8., ViewSpec::all(), 0);
    setKnobs(fetch, "Move.rotate Move.trans*");
    setChoice(fetch, kChannelFetchParamChannelNames, (int)ChannelFetchNaming::NodeAndKnob);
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

TEST_F(ChannelFetch, CycleTerminates)
{
    const NodePtr other = create(PLUGINID_CHANNEL_FETCH, getApp()->getProject(), "Other");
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

TEST_F(ChannelFetch, CookOnAWorkerSurvivesDeletion)
{
    const NodePtr container = create(PLUGINID_NATRON_CHANNELNETWORK, getApp()->getProject(), "Net");
    ASSERT_TRUE(bool(container));
    const NodePtr inner = create(PLUGINID_CHANNEL_FETCH, insideOf(container), "Inner");
    ASSERT_TRUE(effectOf(inner) != nullptr);
    setRange(inner, 1., 20000.);
    const KnobDoublePtr rotate = number(move, kTransformNodeParamRotate);
    rotate->setValueAtTime(1., 5., ViewSpec::all(), 0);
    rotate->setValueAtTime(20000., 9., ViewSpec::all(), 0);
    setKnobs(inner, "Move.rotate");

    ChannelCookScheduler& scheduler = *getApp()->getChannelCookScheduler();
    const std::unique_ptr<ChannelCookScheduler::Subscription> subscription = scheduler.subscribe(inner, []() { });
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler.published(inner).cooking && scheduler.published(inner).set; }));
    ASSERT_EQ(1u, scheduler.published(inner).set->channelCount());
    EXPECT_EQ(5., scheduler.published(inner).set->channel(0).samples().front());

    // The new cook is started, or about to be, when the node goes for good.
    rotate->setValueAtTime(1., 6., ViewSpec::all(), 0);
    pumpPosted();
    move->destroyNode(true, false);
    move.reset();
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler.published(inner).cooking && !scheduler.published(inner).error.empty(); }));
    EXPECT_NE(std::string::npos, scheduler.published(inner).error.find("Move.rotate"));
}

TEST_F(ChannelFetch, WorkerDoesNotDestroyTheNode)
{
    setKnobs(fetch, "Move.rotate");
    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effectOf(fetch)->resolveCookSettings(&settings, &error)) << error;
    ChannelSampleSet set;
    bool cooked = false;
    std::thread worker([&]() {
        cooked = effectOf(fetch)->cook(ChannelCookContext(settings), &set, &error);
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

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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "CountingTestEffect.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageSample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CountingTestRegistry;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookScheduler;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetImageSampleMode;
using NATRON_NAMESPACE::CurveNetImageSampleStatistic;
using NATRON_NAMESPACE::CurveNetKnobDrivers;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetRangeMode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::Format;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobDoubleBase;
using NATRON_NAMESPACE::KnobDoublePtr;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::KnobStringPtr;
using NATRON_NAMESPACE::Node;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::ProjectPtr;
using NATRON_NAMESPACE::ViewSpec;

namespace {
const int kSize = 64;
const double kTolerance = 1e-5;
// Far longer than the cancel may take, so that only the cancel ends the render in time.
const qint64 kSlowRenderMs = 20000;
} // namespace

class CurveNetImageSample
    : public BaseTest {
protected:
    typedef NATRON_NAMESPACE::CurveNetImageSample Effect;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        const ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "curveNetImageSample64", 1.));
        NATRON_NAMESPACE::appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        NATRON_NAMESPACE::appPTR->clearAllCaches();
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
        EXPECT_TRUE(node != nullptr) << pluginId;
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    NodePtr createProject(const std::string& pluginId,
                          const std::string& name)
    {
        return create(pluginId, getApp()->getProject(), name);
    }

    NodePtr createIn(const NodePtr& group,
                     const std::string& pluginId,
                     const std::string& name)
    {
        return group ? create(pluginId, insideOf(group), name) : NodePtr();
    }

    // An Image Sample over frames 1 to 3, in a new network of its own.
    NodePtr createSampler(const std::string& network,
                          const std::string& name)
    {
        const NodePtr sampler = createIn(createProject(PLUGINID_NATRON_CURVENETWORK, network), PLUGINID_CURVE_IMAGE_SAMPLE, name);
        EXPECT_TRUE(effectOf(sampler) != nullptr);
        if (effectOf(sampler)) {
            setRange(sampler, 1., 3.);
        }

        return sampler;
    }

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    static Effect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<Effect*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobIPtr attribute(const NodePtr& node,
                              const std::string& name)
    {
        return effectOf(node)->getAttributeKnob(name);
    }

    static void setSource(const NodePtr& node,
                          const std::string& path)
    {
        KnobString* const source = dynamic_cast<KnobString*>(attribute(node, kCurveNetImageSampleParamSource).get());
        ASSERT_TRUE(source != nullptr);
        source->setValue(path);
    }

    static std::string sourceText(const NodePtr& node)
    {
        KnobString* const source = dynamic_cast<KnobString*>(attribute(node, kCurveNetImageSampleParamSource).get());

        return source ? source->getValue() : std::string("<no source knob>");
    }

    static void setChoice(const NodePtr& node,
                          const std::string& name,
                          int index)
    {
        KnobChoice* const knob = dynamic_cast<KnobChoice*>(attribute(node, name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(index);
    }

    static KnobDouble* pairOf(const NodePtr& node,
                              const std::string& name)
    {
        return dynamic_cast<KnobDouble*>(attribute(node, name).get());
    }

    static void setPair(const NodePtr& node,
                        const std::string& name,
                        double x,
                        double y)
    {
        KnobDouble* const knob = pairOf(node, name);
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
    }

    static void setRange(const NodePtr& node,
                         double start,
                         double end)
    {
        setChoice(node, kCurveNetNodeParamRange, (int)CurveNetRangeMode::Custom);
        KnobDouble* const first = dynamic_cast<KnobDouble*>(attribute(node, kCurveNetNodeParamStart).get());
        KnobDouble* const last = dynamic_cast<KnobDouble*>(attribute(node, kCurveNetNodeParamEnd).get());
        ASSERT_TRUE(first && last);
        first->setValue(start);
        last->setValue(end);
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

    static std::vector<std::string> cookedNames(const CurveNetSampleSet& set)
    {
        std::vector<std::string> names;
        for (std::size_t i = 0; i < set.curveCount(); ++i) {
            names.push_back(set.curve(i).name());
        }

        return names;
    }

    // The samples of the curve name, empty when it was not cooked.
    static std::vector<double> samplesOf(const CurveNetSampleSet& set,
                                         const std::string& name)
    {
        const auto* const curve = set.find(name);

        return curve ? curve->samples() : std::vector<double>();
    }

    static std::string errorOf(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_FALSE(cook(node, &set, &error));

        return error;
    }

    static std::vector<NodePtr> hashSourcesOf(const NodePtr& node)
    {
        std::vector<NodePtr> sources;
        effectOf(node)->appendExtraHashSources(&sources);

        return sources;
    }

    static bool hashesFrom(const NodePtr& node,
                           const NodePtr& source)
    {
        const std::vector<NodePtr> sources = hashSourcesOf(node);

        return std::find(sources.begin(), sources.end(), source) != sources.end();
    }

    static std::vector<NodePtr> cookDependenciesOf(const NodePtr& node)
    {
        std::vector<NodePtr> nodes;
        effectOf(node)->appendCookDependencies(&nodes);

        return nodes;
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

    CurveNetKnobDrivers& drivers()
    {
        return *getApp()->getCurveNetKnobDrivers();
    }

    CurveNetCookScheduler& scheduler()
    {
        return *getApp()->getCurveNetCookScheduler();
    }

    static KnobIPtr knobOf(const NodePtr& node,
                           const std::string& name)
    {
        return node->getKnobByName(name);
    }

    static void setAll(const NodePtr& node,
                       const std::string& name,
                       double value)
    {
        KnobDoubleBase* const knob = dynamic_cast<KnobDoubleBase*>(node->getKnobByName(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        for (int d = 0; d < knob->getDimension(); ++d) {
            knob->setValue(value, ViewSpec::all(), d);
        }
    }

    // Black at x = 0 to white at x = 64: pixel x reads (x + 0.5) / 64 in every channel.
    NodePtr createRamp(const std::string& name)
    {
        const NodePtr ramp = createProject(PLUGINID_NATRON_RAMP, name);
        if (!ramp) {
            return NodePtr();
        }
        const bool set = NATRON_NAMESPACE::setKnobValues(ramp, kRampParamPoint0, { 0., 0. }) && NATRON_NAMESPACE::setKnobValues(ramp, kRampParamPoint1, { (double)kSize, 0. }) && NATRON_NAMESPACE::setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 0. }) && NATRON_NAMESPACE::setKnobValues(ramp, kRampParamColor1, { 1., 1., 1., 1. });
        EXPECT_TRUE(set);

        return set ? ramp : NodePtr();
    }

    NodePtr createConstant(const std::string& name,
                           const std::vector<double>& rgba)
    {
        const NodePtr constant = createProject(PLUGINID_NATRON_CONSTANT, name);
        if (!constant || !NATRON_NAMESPACE::setKnobValues(constant, kConstantParamColor, rgba)) {
            return NodePtr();
        }

        return constant;
    }
};

TEST_F(CurveNetImageSample, ResolvesSiblingAndProjectPaths)
{
    const NodePtr group = createProject(PLUGINID_NATRON_GROUP, "Shot");
    const NodePtr sampler = createIn(group, PLUGINID_CURVE_IMAGE_SAMPLE, "Sampler");
    const NodePtr inner = createIn(group, PLUGINID_NATRON_CONSTANT, "Plate");
    const NodePtr outer = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr other = createConstant("Other", { 1., 1., 1., 1. });
    ASSERT_TRUE(effectOf(sampler) != nullptr);
    ASSERT_TRUE(inner && outer && other);

    setSource(sampler, "Plate");
    EXPECT_TRUE(hashesFrom(sampler, inner));
    EXPECT_FALSE(hashesFrom(sampler, outer));

    setSource(sampler, "app.Plate");
    EXPECT_TRUE(hashesFrom(sampler, outer));
    EXPECT_FALSE(hashesFrom(sampler, inner));

    setSource(sampler, "Other");
    EXPECT_TRUE(hashesFrom(sampler, other));

    setSource(sampler, "Shot.Plate");
    EXPECT_TRUE(hashesFrom(sampler, inner));

    setSource(sampler, "Nowhere");
    EXPECT_FALSE(hashesFrom(sampler, other));
    EXPECT_EQ("There is no node named Nowhere", errorOf(sampler));
}

TEST_F(CurveNetImageSample, UpstreamEditMovesHash)
{
    const NodePtr plate = createConstant("Plate", { 0.5, 0.5, 0.5, 1. });
    const NodePtr upstream = createProject(PLUGINID_NATRON_GRADE, "Upstream");
    const NodePtr sampled = createProject(PLUGINID_NATRON_GRADE, "Sampled");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && upstream && sampled && sampler);
    ASSERT_TRUE(upstream->connectInput(plate, 0));
    ASSERT_TRUE(sampled->connectInput(upstream, 0));
    setSource(sampler, "Sampled");
    pumpPosted();

    const U64 before = sampler->getContentHash();
    setAll(upstream, kGradeParamMultiply, 2.);
    pumpPosted();
    const U64 after = sampler->getContentHash();
    EXPECT_NE(before, after);

    // An edit to a node the source does not read leaves the hash alone.
    const NodePtr unrelated = createProject(PLUGINID_NATRON_GRADE, "Unrelated");
    ASSERT_TRUE(bool(unrelated));
    pumpPosted();
    const U64 settled = sampler->getContentHash();
    setAll(unrelated, kGradeParamMultiply, 3.);
    pumpPosted();
    EXPECT_EQ(settled, sampler->getContentHash());
}

TEST_F(CurveNetImageSample, UpstreamEditMarksNode)
{
    const NodePtr plate = createConstant("Plate", { 0.5, 0.5, 0.5, 1. });
    const NodePtr upstream = createProject(PLUGINID_NATRON_GRADE, "Upstream");
    const NodePtr sampled = createProject(PLUGINID_NATRON_GRADE, "Sampled");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && upstream && sampled && sampler);
    ASSERT_TRUE(upstream->connectInput(plate, 0));
    ASSERT_TRUE(sampled->connectInput(upstream, 0));
    setSource(sampler, "Sampled");

    const auto subscription = scheduler().subscribe(sampler, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(sampler).cooking && (scheduler().published(sampler).set != nullptr); }));
    const CurveNetSampleSetConstPtr first = scheduler().published(sampler).set;
    ASSERT_NEAR(0.5, samplesOf(*first, "r").front(), kTolerance);

    std::atomic<int> marks(0);
    const std::unique_ptr<Node::HashMarkObserver> observer = Node::observeHashMarks([&marks]() { ++marks; });
    ASSERT_TRUE(observer != nullptr);
    setAll(upstream, kGradeParamMultiply, 2.);
    ASSERT_TRUE(pumpUntil([&]() {
        const CurveNetCookScheduler::Published published = scheduler().published(sampler);

        return !published.cooking && published.set && (published.set != first);
    }));
    EXPECT_GT(marks.load(), 0);
    EXPECT_NEAR(1., samplesOf(*scheduler().published(sampler).set, "r").front(), kTolerance);
}

TEST_F(CurveNetImageSample, RenameRewritesSource)
{
    const NodePtr group = createProject(PLUGINID_NATRON_GROUP, "Shot");
    const NodePtr plate = createIn(group, PLUGINID_NATRON_CONSTANT, "Plate");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && sampler);

    setSource(sampler, "Shot.Plate");
    ASSERT_TRUE(hashesFrom(sampler, plate));

    plate->setScriptName("Background");
    pumpPosted();
    EXPECT_EQ("Shot.Background", sourceText(sampler));
    EXPECT_TRUE(hashesFrom(sampler, plate));

    group->setScriptName("Scene");
    pumpPosted();
    EXPECT_EQ("Scene.Background", sourceText(sampler));
    EXPECT_TRUE(hashesFrom(sampler, plate));
}

TEST_F(CurveNetImageSample, DeletedSourceErrors)
{
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && sampler);
    setSource(sampler, "Plate");
    ASSERT_TRUE(hashesFrom(sampler, plate));

    deactivate(plate);
    pumpPosted();
    EXPECT_FALSE(hashesFrom(sampler, plate));
    EXPECT_EQ("There is no node named Plate", errorOf(sampler));
    EXPECT_EQ("Plate", sourceText(sampler));
}

TEST_F(CurveNetImageSample, NodeWithoutImageErrors)
{
    const NodePtr rows = createProject(PLUGINID_CURVE_CONSTANT, "Rows");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(rows && sampler);

    setSource(sampler, "Rows");
    EXPECT_EQ("Rows has no image", errorOf(sampler));
    EXPECT_FALSE(hashesFrom(sampler, rows));

    setSource(sampler, "Net");
    EXPECT_EQ("Net has no image", errorOf(sampler));

    setSource(sampler, "Net.Sampler");
    EXPECT_EQ("Net.Sampler has no image", errorOf(sampler));
}

TEST_F(CurveNetImageSample, RegionMeanOfAnimatedConstant)
{
    const NodePtr plate = createConstant("Plate", { 0., 0., 0., 0. });
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && sampler);
    KnobDoubleBase* const color = dynamic_cast<KnobDoubleBase*>(plate->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != nullptr);
    for (int frame = 1; frame <= 3; ++frame) {
        for (int c = 0; c < 4; ++c) {
            color->setValueAtTime(frame, 0.25 * frame + 0.0625 * c, ViewSpec::all(), c);
        }
    }

    setSource(sampler, "Plate");
    // The region takes the source's format when the source is first set.
    EXPECT_EQ(0., pairOf(sampler, kCurveNetImageSampleParamBottomLeft)->getValue(0));
    EXPECT_EQ((double)kSize, pairOf(sampler, kCurveNetImageSampleParamSize)->getValue(0));
    EXPECT_EQ((double)kSize, pairOf(sampler, kCurveNetImageSampleParamSize)->getValue(1));

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(sampler, &set, &error)) << error;
    EXPECT_EQ((std::vector<std::string> { "r", "g", "b", "a" }), cookedNames(set));
    const char* const names[] = { "r", "g", "b", "a" };
    for (int c = 0; c < 4; ++c) {
        const std::vector<double> samples = samplesOf(set, names[c]);
        ASSERT_EQ(3u, samples.size()) << names[c];
        for (int frame = 1; frame <= 3; ++frame) {
            EXPECT_NEAR(0.25 * frame + 0.0625 * c, samples[frame - 1], kTolerance) << names[c] << " at " << frame;
        }
    }
}

TEST_F(CurveNetImageSample, PixelOfRamp)
{
    const NodePtr ramp = createRamp("Ramp");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(ramp && sampler);
    setSource(sampler, "Ramp");
    // The pixel starts at the centre of the format.
    EXPECT_EQ(kSize / 2., pairOf(sampler, kCurveNetImageSampleParamPixel)->getValue(0));

    setChoice(sampler, kCurveNetImageSampleParamMode, (int)CurveNetImageSampleMode::Pixel);
    setPair(sampler, kCurveNetImageSampleParamPixel, 10.3, 5.);
    // A pixel reads as itself whatever the statistic.
    setChoice(sampler, kCurveNetImageSampleParamStatistic, (int)CurveNetImageSampleStatistic::Maximum);

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(sampler, &set, &error)) << error;
    for (const char* name : { "r", "g", "b", "a" }) {
        const std::vector<double> samples = samplesOf(set, name);
        ASSERT_EQ(3u, samples.size()) << name;
        for (double value : samples) {
            EXPECT_NEAR(10.5 / kSize, value, kTolerance) << name;
        }
    }
}

TEST_F(CurveNetImageSample, MinMaxOfRamp)
{
    const NodePtr ramp = createRamp("Ramp");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(ramp && sampler);
    setSource(sampler, "Ramp");
    setPair(sampler, kCurveNetImageSampleParamBottomLeft, 0., 0.);
    setPair(sampler, kCurveNetImageSampleParamSize, 16., 8.);

    const std::pair<CurveNetImageSampleStatistic, double> expected[] = {
        { CurveNetImageSampleStatistic::Mean, 8. / kSize },
        { CurveNetImageSampleStatistic::Minimum, 0.5 / kSize },
        { CurveNetImageSampleStatistic::Maximum, 15.5 / kSize },
    };
    for (const auto& statistic : expected) {
        setChoice(sampler, kCurveNetImageSampleParamStatistic, (int)statistic.first);
        CurveNetSampleSet set;
        std::string error;
        ASSERT_TRUE(cook(sampler, &set, &error)) << error;
        const std::vector<double> samples = samplesOf(set, "g");
        ASSERT_EQ(3u, samples.size());
        EXPECT_NEAR(statistic.second, samples.front(), kTolerance) << (int)statistic.first;
    }
}

TEST_F(CurveNetImageSample, LuminanceCurve)
{
    const NodePtr plate = createConstant("Plate", { 0.2, 0.4, 0.6, 1. });
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && sampler);
    setSource(sampler, "Plate");
    KnobBool* const luminance = dynamic_cast<KnobBool*>(attribute(sampler, kCurveNetImageSampleParamLuminance).get());
    ASSERT_TRUE(luminance != nullptr);
    luminance->setValue(true);

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(sampler, &set, &error)) << error;
    EXPECT_EQ((std::vector<std::string> { "lum" }), cookedNames(set));
    const std::vector<double> samples = samplesOf(set, "lum");
    ASSERT_EQ(3u, samples.size());
    EXPECT_NEAR(0.2126729 * 0.2 + 0.7151522 * 0.4 + 0.0721750 * 0.6, samples.front(), kTolerance);

    // Average weighs the three channels equally.
    KnobChoice* const math = dynamic_cast<KnobChoice*>(sampler->getEffectInstance()->getKnobByName(kColorMathParamLuminanceMath).get());
    ASSERT_TRUE(math != nullptr);
    const std::vector<NATRON_NAMESPACE::ChoiceOption> entries = math->getEntries_mt_safe();
    int average = -1;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id == "average") {
            average = (int)i;
        }
    }
    ASSERT_GE(average, 0);
    math->setValue(average);
    CurveNetSampleSet averaged;
    ASSERT_TRUE(cook(sampler, &averaged, &error)) << error;
    EXPECT_NEAR(0.4, samplesOf(averaged, "lum").front(), kTolerance);
}

TEST_F(CurveNetImageSample, AnimatedRegionFollowsKeys)
{
    const NodePtr ramp = createRamp("Ramp");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(ramp && sampler);
    setSource(sampler, "Ramp");
    setPair(sampler, kCurveNetImageSampleParamSize, 16., 8.);
    KnobDouble* const bottomLeft = pairOf(sampler, kCurveNetImageSampleParamBottomLeft);
    ASSERT_TRUE(bottomLeft != nullptr);
    bottomLeft->setValue(0., ViewSpec::all(), 1);
    bottomLeft->setValueAtTime(1., 0., ViewSpec::all(), 0);
    bottomLeft->setValueAtTime(3., 32., ViewSpec::all(), 0);

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(sampler, &set, &error)) << error;
    const std::vector<double> samples = samplesOf(set, "r");
    ASSERT_EQ(3u, samples.size());
    // Columns x to x + 15 average (x + 8) / 64.
    EXPECT_NEAR(8. / kSize, samples[0], kTolerance);
    EXPECT_NEAR(40. / kSize, samples[2], kTolerance);
    EXPECT_GT(samples[1], samples[0]);
    EXPECT_LT(samples[1], samples[2]);
}

TEST_F(CurveNetImageSample, CancelKeepsPreviousSet)
{
    CountingTestRegistry::reset();
    const NodePtr plate = createConstant("Plate", { 0.5, 0.5, 0.5, 1. });
    const NodePtr grade = createProject(PLUGINID_NATRON_GRADE, "Grade");
    const NodePtr slow = createNode(QString::fromUtf8(kTestPluginIDCounting), -1);
    if (slow) {
        slow->setScriptName("Slow");
    }
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && grade && slow && sampler);
    ASSERT_TRUE(grade->connectInput(plate, 0));
    ASSERT_TRUE(slow->connectInput(grade, 0));

    std::atomic<bool> isSlow(false);
    std::atomic<bool> rendering(false);
    CountingTestRegistry::setRenderHook([&isSlow, &rendering](const Node* node) {
        if (!isSlow) {
            return;
        }
        rendering = true;
        QElapsedTimer timer;
        timer.start();
        while (!node->aborted() && (timer.elapsed() < kSlowRenderMs)) {
            QThread::msleep(5);
        }
    });

    setSource(sampler, "Slow");
    const auto subscription = scheduler().subscribe(sampler, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(sampler).cooking && (scheduler().published(sampler).set != nullptr); }));
    const U64 goodHash = sampler->getContentHash();
    const CurveNetSampleSetConstPtr good = scheduler().published(sampler).set;
    ASSERT_TRUE(scheduler().published(sampler).error.empty()) << scheduler().published(sampler).error;

    isSlow = true;
    setAll(grade, kGradeParamMultiply, 2.);
    ASSERT_TRUE(pumpUntil([&]() { return rendering.load(); }));
    QElapsedTimer cancelling;
    cancelling.start();
    scheduler().cancelByUser(sampler);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(sampler).cancelled; }));
    EXPECT_LT(cancelling.elapsed(), kSlowRenderMs / 2);

    const CurveNetCookScheduler::Published published = scheduler().published(sampler);
    EXPECT_FALSE(published.cooking);
    EXPECT_TRUE(published.error.empty()) << published.error;
    EXPECT_EQ(good, published.set);
    EXPECT_EQ(goodHash, published.hash);
    EXPECT_EQ(good, scheduler().cache().lookup(goodHash));
    EXPECT_NE(goodHash, sampler->getContentHash());
}

TEST_F(CurveNetImageSample, RangeAndRateFromCurvePage)
{
    const NodePtr plate = createConstant("Plate", { 0., 0., 0., 1. });
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && sampler);
    KnobDoubleBase* const color = dynamic_cast<KnobDoubleBase*>(plate->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != nullptr);
    color->setValueAtTime(1., 0.1, ViewSpec::all(), 0);
    color->setValueAtTime(2., 0.2, ViewSpec::all(), 0);
    color->setValueAtTime(3., 0.3, ViewSpec::all(), 0);
    setSource(sampler, "Plate");

    KnobBool* const overrideRate = dynamic_cast<KnobBool*>(attribute(sampler, kCurveNetNodeParamOverrideSampleRate).get());
    KnobDouble* const rate = dynamic_cast<KnobDouble*>(attribute(sampler, kCurveNetNodeParamSampleRate).get());
    ASSERT_TRUE(overrideRate && rate);
    overrideRate->setValue(true);
    rate->setValue(48.);

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(sampler, &set, &error)) << error;
    const std::vector<double> samples = samplesOf(set, "r");
    // Frames 1, 1.5, 2, 2.5 and 3.
    ASSERT_EQ(5u, samples.size());
    EXPECT_NEAR(0.1, samples[0], kTolerance);
    EXPECT_NEAR(0.2, samples[2], kTolerance);
    EXPECT_NEAR(0.3, samples[4], kTolerance);
    EXPECT_EQ(1., set.find("r")->startFrame());
}

TEST_F(CurveNetImageSample, DrivenUpstreamKnobRefused)
{
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr move = createProject(PLUGINID_NATRON_TRANSFORM, "Move");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && move && sampler);
    ASSERT_TRUE(move->connectInput(plate, 0));
    const NodePtr driver = createIn(getApp()->getProject()->getNodeByName("Net"), PLUGINID_CURVE_WAVE, "Driver");
    ASSERT_TRUE(bool(driver));
    const KnobIPtr rotate = knobOf(move, kTransformNodeParamRotate);
    ASSERT_TRUE(bool(rotate));

    drivers().setDriven(driver, { { rotate, 0 } });
    pumpPosted();
    setSource(sampler, "Move");
    EXPECT_EQ("Move.rotate is driven by this network, which samples Move", errorOf(sampler));
    EXPECT_FALSE(hashesFrom(sampler, move));
    EXPECT_TRUE(cookDependenciesOf(sampler).empty());

    // The source's own upstream is not driven.
    setSource(sampler, "Plate");
    EXPECT_TRUE(hashesFrom(sampler, plate));
}

TEST_F(CurveNetImageSample, CycleClearsWhenDriverReleased)
{
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr move = createProject(PLUGINID_NATRON_TRANSFORM, "Move");
    const NodePtr sampler = createSampler("Net", "Sampler");
    ASSERT_TRUE(plate && move && sampler);
    ASSERT_TRUE(move->connectInput(plate, 0));
    const NodePtr net = getApp()->getProject()->getNodeByName("Net");
    const NodePtr driver = createIn(net, PLUGINID_CURVE_WAVE, "Driver");
    ASSERT_TRUE(bool(driver));
    const KnobIPtr rotate = knobOf(move, kTransformNodeParamRotate);

    setSource(sampler, "Move");
    ASSERT_TRUE(hashesFrom(sampler, move));

    drivers().setDriven(driver, { { rotate, 0 } });
    pumpPosted();
    EXPECT_EQ("Move.rotate is driven by this network, which samples Move", errorOf(sampler));
    EXPECT_FALSE(hashesFrom(sampler, move));

    drivers().setDriven(driver, {});
    pumpPosted();
    EXPECT_TRUE(hashesFrom(sampler, move));
    CurveNetSampleSet set;
    std::string error;
    EXPECT_TRUE(cook(sampler, &set, &error)) << error;
    EXPECT_EQ(4u, set.curveCount());
}

TEST_F(CurveNetImageSample, ForeignDriverCookedFirst)
{
    CountingTestRegistry::reset();
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr grade = createProject(PLUGINID_NATRON_GRADE, "Grade");
    const NodePtr move = createProject(PLUGINID_NATRON_TRANSFORM, "Move");
    const NodePtr probe = createNode(QString::fromUtf8(kTestPluginIDCounting), -1);
    if (probe) {
        probe->setScriptName("Probe");
    }
    const NodePtr sampler = createSampler("Net", "Sampler");
    const NodePtr other = createProject(PLUGINID_NATRON_CURVENETWORK, "Other");
    const NodePtr driver = createIn(other, PLUGINID_CURVE_WAVE, "Driver");
    const NodePtr read = createIn(other, PLUGINID_CURVE_WAVE, "Read");
    ASSERT_TRUE(plate && grade && move && probe && sampler && driver && read);
    ASSERT_TRUE(grade->connectInput(plate, 0));
    ASSERT_TRUE(move->connectInput(grade, 0));
    ASSERT_TRUE(probe->connectInput(move, 0));
    const KnobIPtr multiply = knobOf(grade, kGradeParamMultiply);
    const KnobIPtr rotate = knobOf(move, kTransformNodeParamRotate);
    ASSERT_TRUE(multiply && rotate);

    setSource(sampler, "Probe");
    EXPECT_TRUE(cookDependenciesOf(sampler).empty());

    drivers().setDriven(driver, { { multiply, 0 } });
    ASSERT_NO_THROW(rotate->setExpression(0, "curveNet(\"Other/Read/out\")", false, false));
    pumpPosted();

    const std::vector<NodePtr> dependencies = cookDependenciesOf(sampler);
    const std::set<NodePtr> met(dependencies.begin(), dependencies.end());
    EXPECT_EQ(2u, dependencies.size());
    EXPECT_EQ(1u, met.count(driver));
    EXPECT_EQ(1u, met.count(read));
    EXPECT_TRUE(hashesFrom(sampler, probe));

    // The render inside the sampler's cook is the only one of Probe, so each one must find both
    // dependencies already cooked.
    CurveNetCookScheduler* const cooks = &scheduler();
    const Node* const probed = probe.get();
    const std::shared_ptr<std::atomic<int>> renders = std::make_shared<std::atomic<int>>(0);
    const std::shared_ptr<std::atomic<int>> rendersBeforeDependencies = std::make_shared<std::atomic<int>>(0);
    CountingTestRegistry::setRenderHook([cooks, probed, driver, read, renders, rendersBeforeDependencies](const Node* node) {
        if (node != probed) {
            return;
        }
        ++*renders;
        if (!cooks->lookup(driver) || !cooks->lookup(read)) {
            ++*rendersBeforeDependencies;
        }
    });
    const auto subscription = scheduler().subscribe(sampler, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(sampler).cooking && (scheduler().published(sampler).set != nullptr); }));
    CountingTestRegistry::setRenderHook(CountingTestRegistry::RenderHook());
    EXPECT_TRUE(scheduler().published(sampler).error.empty()) << scheduler().published(sampler).error;
    EXPECT_GT(renders->load(), 0);
    EXPECT_EQ(0, rendersBeforeDependencies->load());
    EXPECT_TRUE(scheduler().lookup(driver) != nullptr);
    EXPECT_TRUE(scheduler().lookup(read) != nullptr);
}

TEST_F(CurveNetImageSample, ForeignExportEditRecooks)
{
    KnobInt* const range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
    ASSERT_TRUE(range != nullptr);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(3, ViewSpec::all(), 1);
    const NodePtr plate = createConstant("Plate", { 0.5, 0.5, 0.5, 1. });
    const NodePtr grade = createProject(PLUGINID_NATRON_GRADE, "Grade");
    const NodePtr sampler = createSampler("Net", "Sampler");
    const NodePtr other = createProject(PLUGINID_NATRON_CURVENETWORK, "Other");
    const NodePtr rows = createIn(other, PLUGINID_CURVE_CONSTANT, "Rows");
    const NodePtr exporter = createIn(other, PLUGINID_CURVE_EXPORT, "Exporter");
    ASSERT_TRUE(plate && grade && sampler && rows && exporter);
    ASSERT_TRUE(grade->connectInput(plate, 0));
    ASSERT_TRUE(exporter->connectInput(rows, 0));
    KnobInt* const count = dynamic_cast<KnobInt*>(rows->getKnobByName(kCurveNetConstantParamRowCount).get());
    ASSERT_TRUE(count != nullptr);
    count->setValue(1);
    KnobString* const rowName = dynamic_cast<KnobString*>(rows->getKnobByName("row1Name").get());
    KnobDouble* const rowValue = dynamic_cast<KnobDouble*>(rows->getKnobByName("row1Value").get());
    ASSERT_TRUE(rowName && rowValue);
    rowName->setValue("gain");
    rowValue->setValue(1.5);

    KnobDoubleBase* const multiply = dynamic_cast<KnobDoubleBase*>(grade->getKnobByName(kGradeParamMultiply).get());
    KnobChoice* const match = dynamic_cast<KnobChoice*>(exporter->getKnobByName(kCurveNetExportParamMatch).get());
    KnobString* const targets = dynamic_cast<KnobString*>(exporter->getKnobByName(kCurveNetExportParamTargets).get());
    ASSERT_TRUE(multiply && match && targets);
    match->setValue((int)NATRON_NAMESPACE::CurveNetExportMatch::InOrder);
    targets->setValue("Grade." + multiply->getName() + "." + multiply->getDimensionName(0));
    ASSERT_TRUE(pumpUntil([&]() { return multiply->getValueAtTime(2., 0) == 1.5; }));

    setSource(sampler, "Grade");
    const std::vector<NodePtr> dependencies = cookDependenciesOf(sampler);
    ASSERT_EQ(1u, dependencies.size());
    EXPECT_EQ(exporter, dependencies.front());

    const auto subscription = scheduler().subscribe(sampler, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(sampler).cooking && (scheduler().published(sampler).set != nullptr); }));
    ASSERT_TRUE(scheduler().published(sampler).error.empty()) << scheduler().published(sampler).error;
    const CurveNetSampleSetConstPtr first = scheduler().published(sampler).set;
    const U64 firstHash = scheduler().published(sampler).hash;
    ASSERT_NEAR(0.75, samplesOf(*first, "r").front(), kTolerance);

    // Nothing links the sampler's hash to the exporter's network by hand: the edit reaches it
    // through the driven knob once the exporter publishes.
    rowValue->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() {
        const CurveNetCookScheduler::Published now = scheduler().published(sampler);
        return !now.cooking && now.set && (now.hash != firstHash) && (multiply->getValueAtTime(2., 0) == 2.);
    }));
    const CurveNetCookScheduler::Published published = scheduler().published(sampler);
    EXPECT_TRUE(published.error.empty()) << published.error;
    EXPECT_EQ(sampler->getContentHash(), published.hash);
    const std::vector<double> samples = samplesOf(*published.set, "r");
    EXPECT_FALSE(samples.empty());
    for (double value : samples) {
        EXPECT_NEAR(1., value, kTolerance);
    }
}

TEST_F(CurveNetImageSample, RefusalIndependentOfLoadOrder)
{
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr moveA = createProject(PLUGINID_NATRON_TRANSFORM, "MoveA");
    const NodePtr moveB = createProject(PLUGINID_NATRON_TRANSFORM, "MoveB");
    const NodePtr samplerA = createSampler("NetA", "SamplerA");
    const NodePtr samplerB = createSampler("NetB", "SamplerB");
    ASSERT_TRUE(plate && moveA && moveB && samplerA && samplerB);
    ASSERT_TRUE(moveA->connectInput(plate, 0));
    ASSERT_TRUE(moveB->connectInput(plate, 0));
    const NodePtr driverA = createIn(getApp()->getProject()->getNodeByName("NetA"), PLUGINID_CURVE_WAVE, "DriverA");
    const NodePtr driverB = createIn(getApp()->getProject()->getNodeByName("NetB"), PLUGINID_CURVE_WAVE, "DriverB");
    ASSERT_TRUE(driverA && driverB);
    drivers().setDriven(driverA, { { knobOf(moveA, kTransformNodeParamRotate), 0 } });
    drivers().setDriven(driverB, { { knobOf(moveB, kTransformNodeParamRotate), 0 } });
    pumpPosted();

    // Each network samples what the other drives: a cycle through both samplers.
    const std::string errorA = "MoveA.rotate is driven by this network, which samples MoveB";
    const std::string errorB = "MoveB.rotate is driven by this network, which samples MoveA";
    for (int order = 0; order < 2; ++order) {
        setSource(samplerA, "");
        setSource(samplerB, "");
        pumpPosted();
        if (order == 0) {
            setSource(samplerA, "MoveB");
            pumpPosted();
            setSource(samplerB, "MoveA");
        } else {
            setSource(samplerB, "MoveA");
            pumpPosted();
            setSource(samplerA, "MoveB");
        }
        pumpPosted();
        EXPECT_EQ(errorA, errorOf(samplerA)) << "order " << order;
        EXPECT_EQ(errorB, errorOf(samplerB)) << "order " << order;
        EXPECT_FALSE(hashesFrom(samplerA, moveB)) << "order " << order;
        EXPECT_FALSE(hashesFrom(samplerB, moveA)) << "order " << order;
    }
}

TEST_F(CurveNetImageSample, ExportToSampledKnobRefused)
{
    KnobInt* const range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
    ASSERT_TRUE(range != nullptr);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(3, ViewSpec::all(), 1);
    const NodePtr plate = createConstant("Plate", { 1., 1., 1., 1. });
    const NodePtr move = createProject(PLUGINID_NATRON_TRANSFORM, "Move");
    const NodePtr sampler = createSampler("Net", "Sampler");
    const NodePtr net = getApp()->getProject()->getNodeByName("Net");
    const NodePtr rows = createIn(net, PLUGINID_CURVE_CONSTANT, "Rows");
    const NodePtr exporter = createIn(net, PLUGINID_CURVE_EXPORT, "Exporter");
    ASSERT_TRUE(plate && move && sampler && rows && exporter);
    ASSERT_TRUE(move->connectInput(plate, 0));
    ASSERT_TRUE(exporter->connectInput(rows, 0));
    KnobInt* const count = dynamic_cast<KnobInt*>(rows->getKnobByName(kCurveNetConstantParamRowCount).get());
    ASSERT_TRUE(count != nullptr);
    count->setValue(1);
    KnobString* const rowName = dynamic_cast<KnobString*>(rows->getKnobByName("row1Name").get());
    KnobDouble* const rowValue = dynamic_cast<KnobDouble*>(rows->getKnobByName("row1Value").get());
    ASSERT_TRUE(rowName && rowValue);
    rowName->setValue("rotate");
    rowValue->setValue(4.);

    setSource(sampler, "Move");
    ASSERT_TRUE(hashesFrom(sampler, move));

    KnobString* const targets = dynamic_cast<KnobString*>(exporter->getKnobByName(kCurveNetExportParamTargets).get());
    ASSERT_TRUE(targets != nullptr);
    KnobDouble* const rotate = dynamic_cast<KnobDouble*>(move->getKnobByName(kTransformNodeParamRotate).get());
    ASSERT_TRUE(rotate != nullptr);
    targets->setValue("Move.rotate");
    ASSERT_TRUE(pumpUntil([&]() { return drivers().getDriver(*rotate, 0) == exporter; }));
    pumpPosted();

    EXPECT_EQ("Move.rotate is driven by this network, which samples Move", errorOf(sampler));
    EXPECT_FALSE(hashesFrom(sampler, move));

    targets->setValue("");
    ASSERT_TRUE(pumpUntil([&]() { return !drivers().getDriver(*rotate, 0); }));
    pumpPosted();
    EXPECT_TRUE(hashesFrom(sampler, move));
}

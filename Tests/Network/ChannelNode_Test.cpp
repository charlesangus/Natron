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

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Channel/ChannelNode.h"
#include "Engine/Nodes/Network/Channel/ChannelPortTypes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kChannelTestPluginID = "test.natron.network.ChannelNode";

// Cooks "gain", its knob over the samples, and "in", the first channel of its input.
class ChannelTestNode
    : public ChannelNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new ChannelTestNode(node);
    }

    explicit ChannelTestNode(NodePtr node)
        : ChannelNode(node)
    {
    }

    virtual bool cook(const ChannelCookContext& context,
                      ChannelSampleSet* out,
                      std::string* error) OVERRIDE
    {
        ChannelKnobValues gain;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error)) {
            return false;
        }
        gainReads = gain.values.size();

        ChannelDescription gainChannel = context.describeChannel("gain");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            if (i % kChannelCookCancelInterval == 0) {
                context.setProgress((double)i / context.sampleCount());
                if (context.isCancelled()) {
                    return false;
                }
            }
            gainChannel.samples.push_back(gain[i]);
            ++samplesCooked;
        }
        if (!out->addChannel(std::move(gainChannel), error)) {
            return false;
        }
        if (const ChannelSampleSetConstPtr input = context.input(0)) {
            ChannelDescription inChannel = context.describeChannel("in");
            for (std::size_t i = 0; i < context.sampleCount(); ++i) {
                inChannel.samples.push_back(input->channel(0).sample(context.sampleFrame(i)));
            }

            return out->addChannel(std::move(inChannel), error);
        }

        return true;
    }

    std::size_t gainReads = 0;
    std::size_t samplesCooked = 0;
};

NetworkNodeLayout
channelTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kChannelTestPluginID;
    layout.label = "Test Channel Node";
    layout.grouping = "Test/Network";
    layout.targets = { kChannelTarget };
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
    out.type = kChannelPortType;
    out.typeClass = PortTypeClass::Channel;
    layout.outputs = { out };
    ChannelNode::addChannelPage(&layout);
    layout.buildEffect = &ChannelTestNode::build;

    return layout;
}

void
registerChannelTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(channelTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class ChannelNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerChannelTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setFrameRate(24.);
        setProjectRange(1, 50);

        CreateNodeArgs args(kChannelTestPluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        effect = dynamic_cast<ChannelTestNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        effect = nullptr;
        node.reset();
        setFrameRate(24.);
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void setFrameRate(double fps)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(fps);
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(first, ViewSpec::all(), 0);
        knob->setValue(last, ViewSpec::all(), 1);
    }

    KnobDouble* number(const std::string& name)
    {
        return dynamic_cast<KnobDouble*>(effect->getAttributeKnob(name).get());
    }

    void setCustomRange(double start,
                        double end)
    {
        KnobChoice* range = dynamic_cast<KnobChoice*>(effect->getAttributeKnob(kChannelNodeParamRange).get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)ChannelRangeMode::Custom);
        ASSERT_TRUE(number(kChannelNodeParamStart) != nullptr);
        ASSERT_TRUE(number(kChannelNodeParamEnd) != nullptr);
        number(kChannelNodeParamStart)->setValue(start);
        number(kChannelNodeParamEnd)->setValue(end);
    }

    void setSampleRate(double rate)
    {
        KnobBool* overrideRate = dynamic_cast<KnobBool*>(effect->getAttributeKnob(kChannelNodeParamOverrideSampleRate).get());
        ASSERT_TRUE(overrideRate != nullptr);
        overrideRate->setValue(true);
        ASSERT_TRUE(number(kChannelNodeParamSampleRate) != nullptr);
        number(kChannelNodeParamSampleRate)->setValue(rate);
    }

    NodePtr node;
    ChannelTestNode* effect = nullptr;
};

TEST_F(ChannelNodeTest, ChannelPageKnobs)
{
    const std::vector<std::pair<std::string, std::string>> labels = {
        { "channelRange", "Channel Range" },
        { "start", "Start" },
        { "end", "End" },
        { "overrideSampleRate", "Override Sample Rate" },
        { "sampleRate", "Sample Rate" },
        { "interpolation", "Interpolation" },
        { "extendLeft", "Extend Left" },
        { "extendRight", "Extend Right" },
        { "defaultValue", "Default Value" },
    };
    for (const std::pair<std::string, std::string>& expected : labels) {
        const KnobIPtr knob = effect->getAttributeKnob(expected.first);
        ASSERT_TRUE(bool(knob)) << expected.first;
        EXPECT_EQ(expected.second, knob->getLabel());
        EXPECT_FALSE(knob->isAnimationEnabled()) << expected.first;
    }
    EXPECT_TRUE(effect->getAttributeKnob("gain")->isAnimationEnabled());

    EXPECT_FALSE(number(kChannelNodeParamStart)->isEnabled(0));
    EXPECT_FALSE(number(kChannelNodeParamSampleRate)->isEnabled(0));
    setCustomRange(1., 2.);
    setSampleRate(48.);
    EXPECT_TRUE(number(kChannelNodeParamStart)->isEnabled(0));
    EXPECT_TRUE(number(kChannelNodeParamEnd)->isEnabled(0));
    EXPECT_TRUE(number(kChannelNodeParamSampleRate)->isEnabled(0));
}

TEST_F(ChannelNodeTest, ProjectRangeResolves)
{
    setFrameRate(25.);
    setProjectRange(11, 30);
    EXPECT_TRUE(effect->dependsOnProjectFrameRange());

    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(11., settings.startFrame);
    EXPECT_EQ(30., settings.endFrame);
    EXPECT_EQ(25., settings.fps);
    EXPECT_EQ(25., settings.sampleRate);
    EXPECT_EQ(20u, settings.sampleCount);
    EXPECT_EQ(ChannelInterpolation::Linear, settings.interpolation);
    EXPECT_EQ(ChannelExtend::Hold, settings.extendLeft);
    EXPECT_EQ(ChannelExtend::Hold, settings.extendRight);
    EXPECT_EQ(0., settings.defaultValue);

    ChannelSampleSet set;
    ASSERT_TRUE(effect->cook(ChannelCookContext(settings), &set, &error)) << error;
    ASSERT_EQ(1u, set.channelCount());
    EXPECT_EQ(20u, set.channel(0).sampleCount());
    EXPECT_EQ(30., set.channel(0).endFrame());
}

TEST_F(ChannelNodeTest, CustomRangeAndRate)
{
    setCustomRange(10., 20.);
    setSampleRate(48.);

    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(10., settings.startFrame);
    EXPECT_EQ(20., settings.endFrame);
    EXPECT_EQ(24., settings.fps);
    EXPECT_EQ(48., settings.sampleRate);
    EXPECT_EQ(21u, settings.sampleCount);
    EXPECT_EQ(10.5, ChannelCookContext(settings).sampleFrame(1));

    ChannelSampleSet set;
    ASSERT_TRUE(effect->cook(ChannelCookContext(settings), &set, &error)) << error;
    EXPECT_EQ(20., set.channel(0).endFrame());

    setCustomRange(7., 7.);
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(1u, settings.sampleCount);
}

TEST_F(ChannelNodeTest, UnevenRangeEndsOnTheNextSample)
{
    setCustomRange(1., 10.);
    setSampleRate(10.);

    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    ASSERT_EQ(5u, settings.sampleCount);
    const ChannelCookContext context(settings);
    EXPECT_LT(context.sampleFrame(3), 10.);
    EXPECT_NEAR(10.6, context.sampleFrame(4), 1e-12);

    ChannelSampleSet set;
    ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
    for (std::size_t i = 0; i < settings.sampleCount; ++i) {
        EXPECT_EQ(set.channel(0).frameAtIndex((double)i), context.sampleFrame(i));
    }
}

TEST_F(ChannelNodeTest, ProjectRangeChangeChangesHash)
{
    const U64 before = node->getContentHash();
    setProjectRange(1, 60);
    const U64 after = node->getContentHash();
    EXPECT_NE(before, after);
    setProjectRange(1, 50);
    EXPECT_EQ(before, node->getContentHash());
}

TEST_F(ChannelNodeTest, CustomRangeIgnoresProjectRange)
{
    setCustomRange(10., 20.);
    EXPECT_FALSE(effect->dependsOnProjectFrameRange());

    const U64 before = node->getContentHash();
    setProjectRange(3, 60);
    EXPECT_EQ(before, node->getContentHash());

    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(10., settings.startFrame);
    EXPECT_EQ(20., settings.endFrame);

    number(kChannelNodeParamEnd)->setValue(21.);
    EXPECT_NE(before, node->getContentHash());
}

TEST_F(ChannelNodeTest, FrameRateChangeChangesHash)
{
    setCustomRange(10., 20.);
    const U64 before = node->getContentHash();
    setFrameRate(30.);
    EXPECT_NE(before, node->getContentHash());
}

TEST_F(ChannelNodeTest, AnimatedValueReadPerSample)
{
    KnobDouble* gain = number("gain");
    ASSERT_TRUE(gain != nullptr);
    setCustomRange(1., 5.);
    setSampleRate(48.);
    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    const ChannelCookContext context(settings);
    ASSERT_EQ(9u, context.sampleCount());

    {
        ChannelSampleSet set;
        ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
        EXPECT_EQ(1u, effect->gainReads);
        EXPECT_EQ(std::vector<double>(9, 1.), set.channel(0).samples());
    }

    gain->setValueAtTime(1., 10., ViewSpec::all(), 0);
    gain->setValueAtTime(5., 50., ViewSpec::all(), 0);
    {
        ChannelSampleSet set;
        bool cooked = false;
        std::thread worker([&]() {
            cooked = effect->cook(context, &set, &error);
        });
        worker.join();
        ASSERT_TRUE(cooked) << error;
        EXPECT_EQ(9u, effect->gainReads);
        const std::vector<double>& samples = set.channel(0).samples();
        ASSERT_EQ(9u, samples.size());
        EXPECT_EQ(10., samples.front());
        EXPECT_EQ(50., samples.back());
        for (std::size_t i = 0; i < samples.size(); ++i) {
            EXPECT_EQ(gain->getValueAtTime(context.sampleFrame(i)), samples[i]) << i;
        }
    }

    gain->removeAnimation(ViewSpec::all(), 0);
    ASSERT_NO_THROW(gain->setExpression(0, "frame * 2", false, true));
    {
        ChannelSampleSet set;
        ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
        EXPECT_EQ(9u, effect->gainReads);
        EXPECT_EQ(2., set.channel(0).samples().front());
        EXPECT_EQ(10., set.channel(0).samples().back());
    }
}

TEST_F(ChannelNodeTest, FailingExpressionReportsTheFrame)
{
    KnobDouble* gain = number("gain");
    ASSERT_TRUE(gain != nullptr);
    setCustomRange(1., 4.);
    ASSERT_NO_THROW(gain->setExpression(0, "[4., 5.][0 if frame != 3 else 9]", false, false));

    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    ChannelSampleSet set;
    EXPECT_FALSE(effect->cook(ChannelCookContext(settings), &set, &error));
    EXPECT_NE(std::string::npos, error.find("gain")) << error;
    EXPECT_NE(std::string::npos, error.find("frame 3")) << error;

    // The frames that succeeded are still good once the failing one is out of the range.
    setCustomRange(1., 2.);
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    ChannelSampleSet shorter;
    ASSERT_TRUE(effect->cook(ChannelCookContext(settings), &shorter, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 4., 4. }), shorter.channel(0).samples());
}

TEST_F(ChannelNodeTest, CancelStopsCook)
{
    setCustomRange(1., 100000.);
    ChannelCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    const auto cancelOnProgress = [&](double fraction) {
        if (fraction > 0.) {
            cancelled->store(true);
        }
    };
    const ChannelCookContext context(settings, {}, cancelled, cancelOnProgress);
    ChannelSampleSet set;
    EXPECT_FALSE(effect->cook(context, &set, &error));
    EXPECT_TRUE(context.isCancelled());
    EXPECT_EQ((std::size_t)kChannelCookCancelInterval, effect->samplesCooked);
    EXPECT_TRUE(error.empty()) << error;

    // Reading the knob stops too, before a sample is cooked.
    effect->samplesCooked = 0;
    EXPECT_FALSE(effect->cook(context, &set, &error));
    EXPECT_EQ(0u, effect->samplesCooked);
    EXPECT_TRUE(error.empty()) << error;
}

TEST_F(ChannelNodeTest, InputsKeepTheirOwnRangeAndRate)
{
    ChannelDescription description;
    description.name = "ramp";
    description.startFrame = 3.;
    description.sampleRate = 12.;
    description.fps = 24.;
    description.samples = { 0., 2., 4. };
    ChannelSampleSet ramp;
    std::string error;
    ASSERT_TRUE(ramp.addChannel(std::move(description), &error)) << error;
    const ChannelSampleSetConstPtr input = std::make_shared<const ChannelSampleSet>(std::move(ramp));

    setCustomRange(1., 9.);
    ChannelCookSettings settings;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    const ChannelCookContext context(settings, { input, nullptr });
    EXPECT_EQ(2u, context.inputCount());
    EXPECT_EQ(input, context.input(0));
    EXPECT_FALSE(bool(context.input(1)));
    EXPECT_FALSE(bool(context.input(2)));

    ChannelSampleSet set;
    ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
    const ChannelSampleSet::Channel* in = set.find("in");
    ASSERT_TRUE(in != nullptr);
    EXPECT_EQ(1., in->startFrame());
    EXPECT_EQ(24., in->sampleRate());
    const std::vector<double> expected = { 0., 0., 0., 1., 2., 3., 4., 4., 4. };
    EXPECT_EQ(expected, in->samples());
}

TEST_F(ChannelNodeTest, BadRangeReportsError)
{
    ChannelCookSettings settings;
    settings.sampleCount = 77;
    std::string error;

    setCustomRange(20., 10.);
    EXPECT_FALSE(effect->resolveCookSettings(&settings, &error));
    EXPECT_NE(std::string::npos, error.find("before it starts")) << error;
    EXPECT_FALSE(effect->resolveCookSettings(&settings, nullptr));

    setCustomRange(10., 20.);
    for (double rate : { 0., -24. }) {
        error.clear();
        setSampleRate(rate);
        EXPECT_FALSE(effect->resolveCookSettings(&settings, &error)) << rate;
        EXPECT_NE(std::string::npos, error.find("sample rate")) << error;
    }

    setSampleRate(24.);
    EXPECT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    settings.sampleCount = 77;

    error.clear();
    setFrameRate(0.);
    EXPECT_FALSE(effect->resolveCookSettings(&settings, &error));
    EXPECT_NE(std::string::npos, error.find("project frame rate")) << error;
    EXPECT_EQ(77u, settings.sampleCount);
}

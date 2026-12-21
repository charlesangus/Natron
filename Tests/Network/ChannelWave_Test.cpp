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

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Channel/ChannelNode.h"
#include "Engine/Nodes/Network/Channel/ChannelWave.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::ChannelCookContext;
using NATRON_NAMESPACE::ChannelCookSettings;
using NATRON_NAMESPACE::ChannelDescription;
using NATRON_NAMESPACE::ChannelNode;
using NATRON_NAMESPACE::ChannelSampleSet;
using NATRON_NAMESPACE::ChannelSampleSetConstPtr;
using NATRON_NAMESPACE::ChannelWaveType;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodePtr;

namespace {
const double kPi = 3.14159265358979323846;

struct WaveParams {
    ChannelWaveType type = ChannelWaveType::Sine;
    double period = 1.;
    double phase = 0.;
    double bias = 0.;
    double offset = 0.;
    double amplitude = 1.;
    double decayRate = 0.;
    double rampSlope = 0.;
};

// The documented formula, written out from the header's description and not from the kernel.
double
expectedWave(const WaveParams& w,
             double seconds)
{
    const double x = seconds / w.period + w.phase;
    const double q = x - std::floor(x);
    const double d = (1. + w.bias) / 2.;
    const bool inFirstHalf = q < d;
    const double p = inFirstHalf ? 0.5 * q / d : 0.5 + 0.5 * (q - d) / (1. - d);
    double shape = 0.;
    switch (w.type) {
    case ChannelWaveType::Constant:
        shape = 1.;
        break;
    case ChannelWaveType::Sine:
        shape = std::sin(2. * kPi * p);
        break;
    case ChannelWaveType::Gaussian:
        shape = std::exp(-32. * (p - 0.5) * (p - 0.5));
        break;
    case ChannelWaveType::Triangle:
        shape = (p < 0.25) ? 4. * p : ((p < 0.75) ? 2. - 4. * p : 4. * p - 4.);
        break;
    case ChannelWaveType::Square:
        shape = inFirstHalf ? 1. : -1.;
        break;
    case ChannelWaveType::Pulse:
        shape = inFirstHalf ? 1. : 0.;
        break;
    }

    return (shape + w.offset) * w.amplitude * std::exp(-w.decayRate * seconds) + w.rampSlope * seconds;
}
} // namespace

class ChannelWave
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setFrameRate(24.);

        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CHANNEL_WAVE, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        effect = dynamic_cast<ChannelNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
        setRange(0., 60.);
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

    KnobDouble* number(const std::string& name)
    {
        return dynamic_cast<KnobDouble*>(effect->getAttributeKnob(name).get());
    }

    void setNumber(const std::string& name,
                   double value)
    {
        ASSERT_TRUE(number(name) != nullptr) << name;
        number(name)->setValue(value);
    }

    void setRange(double start,
                  double end)
    {
        KnobChoice* range = dynamic_cast<KnobChoice*>(effect->getAttributeKnob("channelRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)NATRON_NAMESPACE::ChannelRangeMode::Custom);
        setNumber("start", start);
        setNumber("end", end);
    }

    void setSampleRate(double rate)
    {
        KnobBool* overrideRate = dynamic_cast<KnobBool*>(effect->getAttributeKnob("overrideSampleRate").get());
        ASSERT_TRUE(overrideRate != nullptr);
        overrideRate->setValue(true);
        setNumber("sampleRate", rate);
    }

    void setType(ChannelWaveType type)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(effect->getAttributeKnob("waveType").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue((int)type);
    }

    void setChannelName(const std::string& pattern)
    {
        KnobString* knob = dynamic_cast<KnobString*>(effect->getAttributeKnob("channelName").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(pattern);
    }

    void apply(const WaveParams& w)
    {
        setType(w.type);
        setNumber("period", w.period);
        setNumber("phase", w.phase);
        setNumber("bias", w.bias);
        setNumber("offset", w.offset);
        setNumber("amplitude", w.amplitude);
        setNumber("decayRate", w.decayRate);
        setNumber("rampSlope", w.rampSlope);
    }

    bool cook(ChannelSampleSet* set,
              std::string* error,
              const std::vector<ChannelSampleSetConstPtr>& inputs = std::vector<ChannelSampleSetConstPtr>())
    {
        ChannelCookSettings settings;
        if (!effect->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effect->cook(ChannelCookContext(settings, inputs), set, error);
    }

    // Cooks "wave" and compares each sample with the formula at the sample's time.
    void expectMatchesFormula(const WaveParams& w)
    {
        apply(w);
        ChannelSampleSet set;
        std::string error;
        ASSERT_TRUE(cook(&set, &error)) << error;
        ASSERT_EQ(1u, set.channelCount());
        const NATRON_NAMESPACE::ChannelSampleSet::Channel& channel = set.channel(0);
        EXPECT_EQ("wave", channel.name());
        ASSERT_EQ(61u, channel.sampleCount());
        for (std::size_t i = 0; i < channel.sampleCount(); ++i) {
            const double frame = channel.frameAtIndex((double)i);
            EXPECT_NEAR(expectedWave(w, frame / 24.), channel.samples()[i], 1e-12) << "frame " << frame;
        }
    }

    // With no phase shift and a period of 1 s at 24 fps, no other control: sample f is at cycle position f / 24.
    double defaultsAtFrame(ChannelWaveType type,
                           int frame)
    {
        WaveParams w;
        w.type = type;
        apply(w);
        ChannelSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(&set, &error)) << error;

        return set.channel(0).samples()[frame];
    }

    NodePtr node;
    ChannelNode* effect = nullptr;
};

TEST_F(ChannelWave, ConstantMatchesFormula)
{
    WaveParams w;
    w.type = ChannelWaveType::Constant;
    w.offset = 0.5;
    w.amplitude = 3.;
    w.decayRate = 0.4;
    w.rampSlope = 0.25;
    expectMatchesFormula(w);
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Constant, 0));
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Constant, 17));
}

TEST_F(ChannelWave, SineMatchesFormula)
{
    WaveParams w;
    w.phase = 0.13;
    w.bias = 0.2;
    w.offset = 0.1;
    w.amplitude = 2.;
    expectMatchesFormula(w);
    EXPECT_EQ(0., defaultsAtFrame(ChannelWaveType::Sine, 0));
    EXPECT_NEAR(1., defaultsAtFrame(ChannelWaveType::Sine, 6), 1e-12);
    EXPECT_NEAR(-1., defaultsAtFrame(ChannelWaveType::Sine, 18), 1e-12);
}

TEST_F(ChannelWave, GaussianMatchesFormula)
{
    WaveParams w;
    w.type = ChannelWaveType::Gaussian;
    w.period = 0.7;
    w.phase = 0.4;
    w.bias = -0.3;
    w.amplitude = 1.5;
    expectMatchesFormula(w);
    EXPECT_NEAR(std::exp(-8.), defaultsAtFrame(ChannelWaveType::Gaussian, 0), 1e-12);
    EXPECT_NEAR(1., defaultsAtFrame(ChannelWaveType::Gaussian, 12), 1e-12);
}

TEST_F(ChannelWave, TriangleMatchesFormula)
{
    WaveParams w;
    w.type = ChannelWaveType::Triangle;
    w.period = 1.3;
    w.phase = 0.9;
    w.bias = 0.45;
    w.offset = -0.2;
    expectMatchesFormula(w);
    EXPECT_EQ(0., defaultsAtFrame(ChannelWaveType::Triangle, 0));
    EXPECT_NEAR(1., defaultsAtFrame(ChannelWaveType::Triangle, 6), 1e-12);
    EXPECT_NEAR(0., defaultsAtFrame(ChannelWaveType::Triangle, 12), 1e-12);
    EXPECT_NEAR(-1., defaultsAtFrame(ChannelWaveType::Triangle, 18), 1e-12);
}

TEST_F(ChannelWave, SquareMatchesFormula)
{
    WaveParams w;
    w.type = ChannelWaveType::Square;
    w.period = 0.8;
    w.phase = 0.05;
    w.bias = 0.3;
    w.amplitude = 4.;
    expectMatchesFormula(w);
    // A sample on a jump reads the later side: high from frame 0, low from frame 12, high again
    // from frame 24.
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Square, 0));
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Square, 11));
    EXPECT_EQ(-1., defaultsAtFrame(ChannelWaveType::Square, 12));
    EXPECT_EQ(-1., defaultsAtFrame(ChannelWaveType::Square, 23));
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Square, 24));
}

TEST_F(ChannelWave, PulseMatchesFormula)
{
    WaveParams w;
    w.type = ChannelWaveType::Pulse;
    w.period = 0.5;
    w.phase = 0.7;
    w.bias = -0.6;
    w.offset = 0.25;
    expectMatchesFormula(w);
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Pulse, 0));
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Pulse, 11));
    EXPECT_EQ(0., defaultsAtFrame(ChannelWaveType::Pulse, 12));
    EXPECT_EQ(0., defaultsAtFrame(ChannelWaveType::Pulse, 23));
    EXPECT_EQ(1., defaultsAtFrame(ChannelWaveType::Pulse, 24));
}

TEST_F(ChannelWave, PeriodInSecondsFollowsFrameRate)
{
    // A period of one second is a quarter second to the sine's peak, whatever the frame rate.
    const std::vector<std::pair<double, double>> peaks = { { 24., 6. }, { 32., 8. }, { 48., 12. } };
    for (const std::pair<double, double>& rate : peaks) {
        setFrameRate(rate.first);
        setRange(0., 2. * rate.first);
        apply(WaveParams());
        ChannelSampleSet set;
        std::string error;
        ASSERT_TRUE(cook(&set, &error)) << error;
        const ChannelSampleSet::Channel& channel = set.channel(0);
        EXPECT_NEAR(1., channel.sample(rate.second), 1e-12) << rate.first;
        EXPECT_NEAR(0., channel.sample(rate.first), 1e-12) << rate.first;
        EXPECT_NEAR(-1., channel.sample(rate.first + 3. * rate.second), 1e-12) << rate.first;
    }
}

TEST_F(ChannelWave, PhaseBiasDecayRamp)
{
    // A quarter cycle of phase puts the sine's peak at time 0.
    WaveParams w;
    w.phase = 0.25;
    apply(w);
    ChannelSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(&set, &error)) << error;
    EXPECT_NEAR(1., set.channel(0).samples()[0], 1e-12);

    // A bias of 0.5 makes a square high for the first three quarters of the cycle: frames 0 to 17.
    w = WaveParams();
    w.type = ChannelWaveType::Square;
    w.bias = 0.5;
    apply(w);
    ChannelSampleSet square;
    ASSERT_TRUE(cook(&square, &error)) << error;
    EXPECT_EQ(1., square.channel(0).samples()[17]);
    EXPECT_EQ(-1., square.channel(0).samples()[18]);

    // Offset, then amplitude, then decay, then ramp: at 1 s, (1 + 1) * 2 * exp(-0.5) + 3.
    w = WaveParams();
    w.type = ChannelWaveType::Constant;
    w.offset = 1.;
    w.amplitude = 2.;
    w.decayRate = 0.5;
    w.rampSlope = 3.;
    apply(w);
    ChannelSampleSet chain;
    ASSERT_TRUE(cook(&chain, &error)) << error;
    EXPECT_NEAR(4. * std::exp(-0.5) + 3., chain.channel(0).samples()[24], 1e-12);
    EXPECT_NEAR(4., chain.channel(0).samples()[0], 1e-12);
}

TEST_F(ChannelWave, HigherSampleRateAgreesAtIntegerFrames)
{
    WaveParams w;
    w.type = ChannelWaveType::Triangle;
    w.phase = 0.1;
    w.decayRate = 0.2;
    apply(w);
    ChannelSampleSet base;
    std::string error;
    ASSERT_TRUE(cook(&base, &error)) << error;

    setSampleRate(96.);
    ChannelSampleSet fast;
    ASSERT_TRUE(cook(&fast, &error)) << error;
    ASSERT_EQ(4u * 60u + 1u, fast.channel(0).sampleCount());
    for (int frame = 0; frame <= 60; ++frame) {
        EXPECT_EQ(base.channel(0).sample((double)frame), fast.channel(0).sample((double)frame)) << frame;
    }
}

TEST_F(ChannelWave, ZeroPeriodError)
{
    const double periods[] = { 0., -1. };
    for (const double period : periods) {
        setNumber("period", period);
        ChannelSampleSet set;
        std::string error;
        EXPECT_FALSE(cook(&set, &error)) << period;
        EXPECT_NE(std::string::npos, error.find("period")) << error;
        EXPECT_EQ(0u, set.channelCount());
    }
}

TEST_F(ChannelWave, BiasOutsideTheOpenIntervalError)
{
    setNumber("bias", 1.);
    ChannelSampleSet set;
    std::string error;
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("bias")) << error;
}

TEST_F(ChannelWave, ChannelNamesMakeOneChannelEach)
{
    setChannelName("t[xyz] s");
    ChannelSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(&set, &error)) << error;
    ASSERT_EQ(4u, set.channelCount());
    const char* const expectedNames[] = { "tx", "ty", "tz", "s" };
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_EQ(expectedNames[c], set.channel(c).name());
        EXPECT_EQ(set.channel(0).samples(), set.channel(c).samples());
    }

    setChannelName("a a");
    ChannelSampleSet duplicated;
    EXPECT_FALSE(cook(&duplicated, &error));
    EXPECT_NE(std::string::npos, error.find("\"a\"")) << error;
}

TEST_F(ChannelWave, AddsToMatchingInputChannel)
{
    ChannelSampleSet input;
    std::string error;
    ChannelDescription same;
    same.name = "wave";
    same.startFrame = 0.;
    same.sampleRate = 24.;
    same.fps = 24.;
    same.samples.assign(61, 5.);
    ASSERT_TRUE(input.addChannel(std::move(same), &error)) << error;
    ChannelDescription other;
    other.name = "other";
    other.startFrame = 0.;
    other.sampleRate = 24.;
    other.fps = 24.;
    other.samples.assign(61, 7.);
    ASSERT_TRUE(input.addChannel(std::move(other), &error)) << error;
    const ChannelSampleSetConstPtr inputPtr(new ChannelSampleSet(std::move(input)));

    ChannelSampleSet set;
    ASSERT_TRUE(cook(&set, &error, std::vector<ChannelSampleSetConstPtr>(1, inputPtr))) << error;
    ASSERT_EQ(2u, set.channelCount());
    const ChannelSampleSet::Channel* wave = set.find("wave");
    const ChannelSampleSet::Channel* passed = set.find("other");
    ASSERT_TRUE(wave != nullptr);
    ASSERT_TRUE(passed != nullptr);
    for (std::size_t i = 0; i < 61; ++i) {
        EXPECT_NEAR(5. + expectedWave(WaveParams(), (double)i / 24.), wave->samples()[i], 1e-12);
        EXPECT_EQ(7., passed->samples()[i]);
    }
}

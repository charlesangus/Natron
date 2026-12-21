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
#include <cmath>
#include <cstddef>
#include <cstdint>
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
#include "Engine/Nodes/Network/Channel/ChannelNoise.h"
#include "Engine/Noise.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::ChannelCookContext;
using NATRON_NAMESPACE::ChannelCookSettings;
using NATRON_NAMESPACE::ChannelDescription;
using NATRON_NAMESPACE::ChannelNode;
using NATRON_NAMESPACE::ChannelNoiseConstraint;
using NATRON_NAMESPACE::ChannelNoiseType;
using NATRON_NAMESPACE::ChannelSampleSet;
using NATRON_NAMESPACE::ChannelSampleSetConstPtr;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodePtr;

namespace {
const std::uint64_t kGolden = 0x9E3779B97F4A7C15ULL;

// The hash and noise functions of the header's description, written out again.
std::uint64_t
mix(std::uint64_t x)
{
    std::uint64_t z = x + kGolden;

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;

    return z ^ (z >> 31);
}

std::uint64_t
channelHash(const std::string& name,
            std::int64_t seed)
{
    std::uint64_t fnv = 0xCBF29CE484222325ULL;
    for (const char c : name) {
        fnv ^= (std::uint64_t)(unsigned char)c;
        fnv *= 0x100000001B3ULL;
    }

    return mix(fnv ^ mix((std::uint64_t)seed));
}

double
unit(std::uint64_t h,
     std::int64_t n)
{
    return (double)(mix(h ^ mix((std::uint64_t)n)) >> 11) / 4503599627370496. - 1.;
}

double
offsetOf(std::uint64_t h)
{
    return (double)(h & 0xFFFFF) + (double)((h >> 20) & 0xFFFFF) / 1048576.;
}

double
gradient(double x)
{
    double out = 0.;
    NATRON_NAMESPACE::Noise<1, 1, double>(&x, &out);

    return out;
}

double
hermiteAt(std::uint64_t h,
          double u)
{
    const std::int64_t j = (std::int64_t)std::floor(u);
    const double p = u - (double)j;
    return (2. * p * p * p - 3. * p * p + 1.) * unit(h, 2 * j) + (p * p * p - 2. * p * p + p) * unit(h, 2 * j + 1) + (-2. * p * p * p + 3. * p * p) * unit(h, 2 * j + 2) + (p * p * p - p * p) * unit(h, 2 * j + 3);
}

double
mean(const std::vector<double>& v)
{
    double sum = 0.;
    for (const double x : v) {
        sum += x;
    }

    return sum / (double)v.size();
}
} // namespace

class ChannelNoise
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* rate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(rate != nullptr);
        rate->setValue(24.);

        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CHANNEL_NOISE, getApp()->getProject());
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
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void setNumber(const std::string& name,
                   double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setInteger(const std::string& name,
                    int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setChoice(const std::string& name,
                   int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setNormalize(bool on)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(effect->getAttributeKnob("normalize").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(on);
    }

    void setType(ChannelNoiseType type)
    {
        setChoice("noiseType", (int)type);
    }

    void setRange(double start,
                  double end)
    {
        setChoice("channelRange", (int)NATRON_NAMESPACE::ChannelRangeMode::Custom);
        setNumber("start", start);
        setNumber("end", end);
    }

    void setChannelName(const std::string& pattern)
    {
        KnobString* knob = dynamic_cast<KnobString*>(effect->getAttributeKnob("channelName").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(pattern);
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

    // The samples of the channel named name, cooked with the given pattern.
    std::vector<double> samplesOf(const std::string& pattern,
                                  const std::string& name)
    {
        setChannelName(pattern);
        ChannelSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(&set, &error)) << error;
        const ChannelSampleSet::Channel* channel = set.find(name);
        EXPECT_TRUE(channel != nullptr) << name;

        return channel ? channel->samples() : std::vector<double>();
    }

    std::vector<double> cookOne(const std::string& name = "noise")
    {
        return samplesOf(name, name);
    }

    NodePtr node;
    ChannelNode* effect = nullptr;
};

TEST_F(ChannelNoise, SparseMatchesFormula)
{
    setNumber("period", 0.4);
    setInteger("seed", 7);
    const std::vector<double> samples = cookOne();
    ASSERT_EQ(61u, samples.size());
    const std::uint64_t h = channelHash("noise", 7);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(gradient((double)i / 24. / 0.4 + offsetOf(h)), samples[i]) << i;
    }
}

TEST_F(ChannelNoise, HermiteMatchesFormula)
{
    setType(ChannelNoiseType::Hermite);
    setNumber("period", 0.25);
    setInteger("seed", -3);
    const std::vector<double> samples = cookOne("h");
    const std::uint64_t h = channelHash("h", -3);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_NEAR(hermiteAt(h, (double)i / 24. / 0.25), samples[i], 1e-12) << i;
    }
    // Every whole period holds the random value of its cell.
    EXPECT_NEAR(unit(h, 0), samples[0], 1e-12);
    EXPECT_NEAR(unit(h, 2), samples[6], 1e-12);
}

TEST_F(ChannelNoise, HarmonicSummationMatchesFormula)
{
    setType(ChannelNoiseType::HarmonicSummation);
    setNumber("period", 0.8);
    setInteger("harmonics", 4);
    setNumber("harmonicSpread", 2.5);
    setNumber("roughness", 0.6);
    const std::vector<double> samples = cookOne();
    const std::uint64_t h = channelHash("noise", 1);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double u = (double)i / 24. / 0.8;
        double sum = 0.;
        for (int k = 0; k < 4; ++k) {
            sum += std::pow(0.6, k) * gradient(u * std::pow(2.5, k) + offsetOf(h) + 1000. * k);
        }
        EXPECT_NEAR(sum, samples[i], 1e-12) << i;
    }

    setInteger("harmonics", 1);
    const std::vector<double> single = cookOne();
    setType(ChannelNoiseType::Sparse);
    EXPECT_EQ(cookOne(), single);
}

TEST_F(ChannelNoise, RandomMatchesFormula)
{
    setType(ChannelNoiseType::Random);
    const std::vector<double> samples = cookOne("r");
    const std::uint64_t h = channelHash("r", 1);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(unit(h, (std::int64_t)i), samples[i]) << i;
        EXPECT_GE(samples[i], -1.);
        EXPECT_LT(samples[i], 1.);
    }
}

TEST_F(ChannelNoise, BrownianMatchesFormula)
{
    setType(ChannelNoiseType::Brownian);
    setNumber("period", 2.);
    const std::vector<double> samples = cookOne("b");
    const std::uint64_t h = channelHash("b", 1);
    double walk = 0.;
    EXPECT_EQ(0., samples[0]);
    for (std::size_t i = 1; i < samples.size(); ++i) {
        walk += std::sqrt(3.) * unit(h, (std::int64_t)i) * std::sqrt((1. / 24.) / 2.);
        EXPECT_NEAR(walk, samples[i], 1e-12) << i;
    }
}

TEST_F(ChannelNoise, ExponentKeepsTheSign)
{
    setType(ChannelNoiseType::Random);
    const std::vector<double> base = cookOne("r");
    setNumber("exponent", 3.);
    const std::vector<double> cubed = cookOne("r");
    for (std::size_t i = 0; i < base.size(); ++i) {
        EXPECT_NEAR(std::copysign(std::pow(std::fabs(base[i]), 3.), base[i]), cubed[i], 1e-12) << i;
    }
}

TEST_F(ChannelNoise, IntegralsAreTrapezoidSums)
{
    setType(ChannelNoiseType::Random);
    setNumber("period", 0.5);
    const std::vector<double> base = cookOne("r");
    setInteger("integrals", 1);
    const std::vector<double> once = cookOne("r");
    EXPECT_EQ(0., once[0]);
    double sum = 0.;
    for (std::size_t i = 1; i < base.size(); ++i) {
        sum += (base[i - 1] + base[i]) / 2. * (1. / 24.) / 0.5;
        EXPECT_NEAR(sum, once[i], 1e-12) << i;
    }
    setInteger("integrals", 2);
    const std::vector<double> twice = cookOne("r");
    double outer = 0.;
    EXPECT_EQ(0., twice[0]);
    for (std::size_t i = 1; i < once.size(); ++i) {
        outer += (once[i - 1] + once[i]) / 2. * (1. / 24.) / 0.5;
        EXPECT_NEAR(outer, twice[i], 1e-12) << i;
    }
}

TEST_F(ChannelNoise, DeterministicAcrossThreadCounts)
{
    // A cook of one channel runs on one thread, a cook of many shares them out.
    const ChannelNoiseType types[] = { ChannelNoiseType::Sparse, ChannelNoiseType::Hermite, ChannelNoiseType::HarmonicSummation, ChannelNoiseType::Brownian, ChannelNoiseType::Random };
    setInteger("integrals", 1);
    setNormalize(true);
    setRange(0., 400.);
    for (const ChannelNoiseType type : types) {
        setType(type);
        setChannelName("n[1-24]");
        ChannelSampleSet many;
        ChannelSampleSet again;
        std::string error;
        ASSERT_TRUE(cook(&many, &error)) << error;
        ASSERT_TRUE(cook(&again, &error)) << error;
        ASSERT_EQ(24u, many.channelCount());
        for (std::size_t c = 0; c < many.channelCount(); ++c) {
            const std::string name = many.channel(c).name();
            EXPECT_EQ(many.channel(c).samples(), again.find(name)->samples()) << (int)type << " " << name;
            EXPECT_EQ(many.channel(c).samples(), samplesOf(name, name)) << (int)type << " " << name;
        }
    }
}

TEST_F(ChannelNoise, SeedAndNameDecorrelate)
{
    setType(ChannelNoiseType::Random);
    setRange(0., 1999.);
    const std::vector<double> a = cookOne("a");
    const std::vector<double> b = cookOne("b");
    EXPECT_EQ(a, cookOne("a"));
    EXPECT_NE(a, b);
    setInteger("seed", 2);
    const std::vector<double> otherSeed = cookOne("a");
    EXPECT_NE(a, otherSeed);

    // Independent noise has a correlation near 0: within 5 standard errors of 1 / sqrt(n).
    const auto correlation = [](const std::vector<double>& x, const std::vector<double>& y) {
        const double mx = mean(x);
        const double my = mean(y);
        double sxy = 0., sxx = 0., syy = 0.;
        for (std::size_t i = 0; i < x.size(); ++i) {
            sxy += (x[i] - mx) * (y[i] - my);
            sxx += (x[i] - mx) * (x[i] - mx);
            syy += (y[i] - my) * (y[i] - my);
        }

        return sxy / std::sqrt(sxx * syy);
    };
    const double limit = 5. / std::sqrt((double)a.size());
    EXPECT_LT(std::fabs(correlation(a, b)), limit);
    EXPECT_LT(std::fabs(correlation(a, otherSeed)), limit);

    setType(ChannelNoiseType::Sparse);
    setInteger("seed", 1);
    EXPECT_NE(cookOne("a"), cookOne("b"));
}

TEST_F(ChannelNoise, AddingChannelKeepsOthers)
{
    const ChannelNoiseType types[] = { ChannelNoiseType::Sparse, ChannelNoiseType::Hermite, ChannelNoiseType::HarmonicSummation, ChannelNoiseType::Brownian, ChannelNoiseType::Random };
    for (const ChannelNoiseType type : types) {
        setType(type);
        const std::vector<double> a = samplesOf("a c", "a");
        const std::vector<double> c = samplesOf("a c", "c");
        EXPECT_EQ(a, samplesOf("a b c", "a")) << (int)type;
        EXPECT_EQ(c, samplesOf("a b c", "c")) << (int)type;
        EXPECT_EQ(c, samplesOf("c a", "c")) << (int)type;
    }
}

TEST_F(ChannelNoise, AddsToInput)
{
    setChannelName("noise");
    ChannelSampleSet alone;
    std::string error;
    ASSERT_TRUE(cook(&alone, &error)) << error;

    ChannelSampleSet input;
    ChannelDescription same;
    same.name = "noise";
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
    const ChannelSampleSet::Channel* noise = set.find("noise");
    const ChannelSampleSet::Channel* passed = set.find("other");
    ASSERT_TRUE(noise != nullptr);
    ASSERT_TRUE(passed != nullptr);
    for (std::size_t i = 0; i < 61; ++i) {
        EXPECT_EQ(alone.channel(0).samples()[i] + 5., noise->samples()[i]);
        EXPECT_EQ(7., passed->samples()[i]);
    }
}

TEST_F(ChannelNoise, NormalizedRange)
{
    const ChannelNoiseType types[] = { ChannelNoiseType::Sparse, ChannelNoiseType::Hermite, ChannelNoiseType::Brownian, ChannelNoiseType::Random };
    setNormalize(true);
    setNumber("amplitude", 2.);
    for (const ChannelNoiseType type : types) {
        setType(type);
        const std::vector<double> samples = cookOne();
        EXPECT_NEAR(-2., *std::min_element(samples.begin(), samples.end()), 1e-12) << (int)type;
        EXPECT_NEAR(2., *std::max_element(samples.begin(), samples.end()), 1e-12) << (int)type;
    }
}

TEST_F(ChannelNoise, ConstraintsMet)
{
    const ChannelNoiseType types[] = { ChannelNoiseType::Sparse, ChannelNoiseType::Brownian, ChannelNoiseType::Random };
    setNumber("amplitude", 3.);
    setNumber("startValue", 0.25);
    setNumber("endValue", -0.5);
    setNumber("meanValue", 0.75);
    for (const ChannelNoiseType type : types) {
        setType(type);
        setChoice("constraint", (int)ChannelNoiseConstraint::None);
        const std::vector<double> unconstrained = cookOne();

        setChoice("constraint", (int)ChannelNoiseConstraint::Start);
        const std::vector<double> start = cookOne();
        EXPECT_NEAR(0.25, start.front(), 1e-12) << (int)type;
        EXPECT_NEAR(unconstrained[10] - unconstrained[0], start[10] - start[0], 1e-12) << (int)type;

        setChoice("constraint", (int)ChannelNoiseConstraint::StartAndEnd);
        const std::vector<double> both = cookOne();
        EXPECT_NEAR(0.25, both.front(), 1e-12) << (int)type;
        EXPECT_NEAR(-0.5, both.back(), 1e-12) << (int)type;

        setChoice("constraint", (int)ChannelNoiseConstraint::Mean);
        const std::vector<double> centred = cookOne();
        EXPECT_NEAR(0.75, mean(centred), 1e-12) << (int)type;
        EXPECT_NEAR(unconstrained[10] - unconstrained[0], centred[10] - centred[0], 1e-12) << (int)type;
    }
}

TEST_F(ChannelNoise, RangeKeepsTheValuesAtSharedFrames)
{
    const ChannelNoiseType types[] = { ChannelNoiseType::Sparse, ChannelNoiseType::Hermite, ChannelNoiseType::HarmonicSummation, ChannelNoiseType::Random };
    for (const ChannelNoiseType type : types) {
        setType(type);
        setRange(0., 60.);
        const std::vector<double> wide = cookOne();
        setRange(20., 80.);
        const std::vector<double> shifted = cookOne();
        ASSERT_EQ(61u, shifted.size());
        for (std::size_t frame = 20; frame <= 60; ++frame) {
            EXPECT_EQ(wide[frame], shifted[frame - 20]) << (int)type << " frame " << frame;
        }
    }

    // A walk keeps its steps but not its height; the other cases do not keep their values.
    setType(ChannelNoiseType::Brownian);
    setRange(0., 60.);
    const std::vector<double> walk = cookOne();
    setRange(20., 80.);
    const std::vector<double> later = cookOne();
    for (std::size_t frame = 21; frame <= 60; ++frame) {
        EXPECT_NEAR(walk[frame] - walk[frame - 1], later[frame - 20] - later[frame - 21], 1e-12) << frame;
    }
    EXPECT_NE(walk[30], later[10]);

    setType(ChannelNoiseType::Sparse);
    setNormalize(true);
    setRange(0., 60.);
    const std::vector<double> normalizedWide = cookOne();
    setRange(20., 80.);
    const std::vector<double> normalizedShifted = cookOne();
    EXPECT_NE(normalizedWide[30], normalizedShifted[10]);
}

TEST_F(ChannelNoise, InvalidSettingsError)
{
    ChannelSampleSet set;
    std::string error;

    setNumber("period", 0.);
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("period")) << error;
    setNumber("period", 1.);

    setNumber("exponent", 0.);
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("exponent")) << error;
    setNumber("exponent", 1.);

    setNumber("harmonicSpread", 0.);
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("spread")) << error;
    setNumber("harmonicSpread", 2.);

    setChannelName("a a");
    EXPECT_FALSE(cook(&set, &error));
    EXPECT_NE(std::string::npos, error.find("\"a\"")) << error;
    EXPECT_EQ(0u, set.channelCount());
}

TEST_F(ChannelNoise, KnobsFollowTheTypeAndConstraint)
{
    const auto enabled = [this](const char* name) {
        const NATRON_NAMESPACE::KnobIPtr knob = effect->getAttributeKnob(name);
        EXPECT_TRUE(bool(knob)) << name;

        return knob && knob->isEnabled(0);
    };

    setType(ChannelNoiseType::Sparse);
    EXPECT_FALSE(enabled("harmonics"));
    EXPECT_FALSE(enabled("harmonicSpread"));
    EXPECT_FALSE(enabled("roughness"));
    EXPECT_TRUE(enabled("period"));
    EXPECT_FALSE(enabled("startValue"));
    EXPECT_FALSE(enabled("endValue"));
    EXPECT_FALSE(enabled("meanValue"));

    setType(ChannelNoiseType::HarmonicSummation);
    EXPECT_TRUE(enabled("harmonics"));
    EXPECT_TRUE(enabled("harmonicSpread"));
    EXPECT_TRUE(enabled("roughness"));

    setType(ChannelNoiseType::Random);
    EXPECT_FALSE(enabled("harmonics"));
    EXPECT_FALSE(enabled("period"));
    setInteger("integrals", 1);
    EXPECT_TRUE(enabled("period"));
    setInteger("integrals", 0);
    EXPECT_FALSE(enabled("period"));
    setType(ChannelNoiseType::Brownian);
    EXPECT_TRUE(enabled("period"));

    setChoice("constraint", (int)ChannelNoiseConstraint::Start);
    EXPECT_TRUE(enabled("startValue"));
    EXPECT_FALSE(enabled("endValue"));
    EXPECT_FALSE(enabled("meanValue"));
    setChoice("constraint", (int)ChannelNoiseConstraint::StartAndEnd);
    EXPECT_TRUE(enabled("startValue"));
    EXPECT_TRUE(enabled("endValue"));
    EXPECT_FALSE(enabled("meanValue"));
    setChoice("constraint", (int)ChannelNoiseConstraint::Mean);
    EXPECT_FALSE(enabled("startValue"));
    EXPECT_FALSE(enabled("endValue"));
    EXPECT_TRUE(enabled("meanValue"));
    setChoice("constraint", (int)ChannelNoiseConstraint::None);
    EXPECT_FALSE(enabled("meanValue"));
}

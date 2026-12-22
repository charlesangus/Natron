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
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFilter.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetFilterType;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetUnits;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::NodePtr;

namespace {
CurveNetDescription
makeCurve(const std::string& name,
          const std::vector<double>& samples,
          double sampleRate = 24.,
          double startFrame = 0.)
{
    CurveNetDescription description;
    description.name = name;
    description.startFrame = startFrame;
    description.sampleRate = sampleRate;
    description.fps = 24.;
    description.samples = samples;

    return description;
}
} // namespace

class CurveNetFilter
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_FILTER);
        ASSERT_TRUE(effect != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        effect = nullptr;
        nodes.clear();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    CurveNetNode* create(const char* pluginID)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        if (!node) {
            return nullptr;
        }
        nodes.push_back(node);

        return dynamic_cast<CurveNetNode*>(node->getEffectInstance().get());
    }

    void setNumber(const std::string& name,
                   double value,
                   int dimension = 0,
                   CurveNetNode* on = nullptr)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>((on ? on : effect)->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value, NATRON_NAMESPACE::ViewSpec::all(), dimension);
    }

    void setUpDown(const std::string& name,
                   double up,
                   double down)
    {
        setNumber(name, up, 0);
        setNumber(name, down, 1);
    }

    void setChoice(const std::string& name,
                   int value,
                   CurveNetNode* on = nullptr)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>((on ? on : effect)->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void setSwitch(const std::string& name,
                   bool value)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(effect->getAttributeKnob(name).get());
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

    bool cook(std::vector<CurveNetDescription> curves,
              CurveNetSampleSet* out,
              std::string* error,
              CurveNetNode* on = nullptr)
    {
        std::shared_ptr<CurveNetSampleSet> input = std::make_shared<CurveNetSampleSet>();
        for (CurveNetDescription& curve : curves) {
            if (!input->addCurve(std::move(curve), error)) {
                return false;
            }
        }
        CurveNetNode* node = on ? on : effect;
        CurveNetCookSettings settings;
        if (!node->resolveCookSettings(&settings, error)) {
            return false;
        }
        const std::vector<CurveNetSampleSetConstPtr> inputs = { input };

        return node->cook(CurveNetCookContext(settings, inputs), out, error);
    }

    // Cooks one curve named "tx" and returns its samples, failing the test on an error.
    std::vector<double> cookSamples(const std::vector<double>& samples,
                                    double sampleRate = 24.,
                                    CurveNetNode* on = nullptr)
    {
        CurveNetSampleSet out;
        std::string error;
        const bool cooked = cook({ makeCurve("tx", samples, sampleRate) }, &out, &error, on);
        EXPECT_TRUE(cooked) << error;
        if (!cooked || (out.curveCount() != 1)) {
            ADD_FAILURE() << "no curve cooked";

            return std::vector<double>();
        }

        return out.curve(0).samples();
    }

    std::vector<NodePtr> nodes;
    CurveNetNode* effect = nullptr;
};

namespace {
// Gaussian weights for taps -radius to radius with sigma = width / 6, scaled to add up to 1.
std::vector<double>
referenceGaussian(double width,
                  int radius,
                  bool leftHalf)
{
    const double sigma = width / 6.;
    std::vector<double> weights;
    double sum = 0.;
    for (int j = -radius; j <= (leftHalf ? 0 : radius); ++j) {
        weights.push_back(std::exp(-(double)(j * j) / (2. * sigma * sigma)));
        sum += weights.back();
    }
    for (double& weight : weights) {
        weight /= sum;
    }

    return weights;
}

std::vector<double>
impulse(std::size_t count,
        std::size_t at)
{
    std::vector<double> samples(count, 0.);
    samples[at] = 1.;

    return samples;
}
} // namespace

TEST_F(CurveNetFilter, BoxOfConstantIsConstant)
{
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetFilterParamFilterWidth, 5.);
    for (const CurveNetFilterType type : { CurveNetFilterType::Box, CurveNetFilterType::LeftHalfBox, CurveNetFilterType::Gaussian }) {
        setChoice(kCurveNetFilterParamType, (int)type);
        const std::vector<double> out = cookSamples(std::vector<double>(30, 3.));
        ASSERT_EQ(30u, out.size());
        for (std::size_t i = 0; i < out.size(); ++i) {
            EXPECT_NEAR(3., out[i], 1e-12) << "type " << (int)type << " sample " << i;
        }
    }
}

TEST_F(CurveNetFilter, GaussianMatchesReferenceWeights)
{
    // Width 6 samples: sigma 1 and taps -3 to 3.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetFilterParamFilterWidth, 6.);
    const std::vector<double> weights = referenceGaussian(6., 3, false);
    const std::vector<double> out = cookSamples(impulse(41, 20));
    ASSERT_EQ(41u, out.size());
    for (int i = 0; i < 41; ++i) {
        const int j = i - 20;
        const double expected = (std::abs(j) <= 3) ? weights[j + 3] : 0.;
        EXPECT_NEAR(expected, out[i], 1e-15) << "sample " << i;
    }

    // The default width is 0.1 s: 2.4 samples at 24 per second, so sigma 0.4 and taps -2 to 2.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Seconds);
    setNumber(kCurveNetFilterParamFilterWidth, 0.1);
    const std::vector<double> narrow = referenceGaussian(2.4, 2, false);
    const std::vector<double> defaults = cookSamples(impulse(41, 20));
    for (int i = 0; i < 41; ++i) {
        const int j = i - 20;
        const double expected = (std::abs(j) <= 2) ? narrow[j + 2] : 0.;
        EXPECT_NEAR(expected, defaults[i], 1e-15) << "sample " << i;
    }
}

TEST_F(CurveNetFilter, LeftHalfIsCausal)
{
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetFilterParamFilterWidth, 6.);

    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::LeftHalfGaussian);
    const std::vector<double> weights = referenceGaussian(6., 3, true);
    const std::vector<double> gaussian = cookSamples(impulse(41, 20));
    ASSERT_EQ(41u, gaussian.size());
    for (int i = 0; i < 41; ++i) {
        // Sample i reads taps i - 3 to i, so the impulse at 20 reaches samples 20 to 23.
        const int lag = i - 20;
        const double expected = ((lag >= 0) && (lag <= 3)) ? weights[3 - lag] : 0.;
        EXPECT_NEAR(expected, gaussian[i], 1e-15) << "sample " << i;
    }

    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::LeftHalfBox);
    const std::vector<double> box = cookSamples(impulse(41, 20));
    ASSERT_EQ(41u, box.size());
    for (int i = 0; i < 41; ++i) {
        const int lag = i - 20;
        EXPECT_NEAR(((lag >= 0) && (lag <= 3)) ? 0.25 : 0., box[i], 1e-15) << "sample " << i;
    }
}

TEST_F(CurveNetFilter, DespikeRemovesSingleSpike)
{
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::Despike);
    setNumber(kCurveNetFilterParamFilterWidth, 3.);
    setNumber(kCurveNetFilterParamSpikeTolerance, 0.1);
    std::vector<double> samples(30, 1.);
    samples[10] = 6.;
    samples[20] = 1.05;
    const std::vector<double> out = cookSamples(samples);
    ASSERT_EQ(30u, out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        // The spike goes; the bump within the tolerance stays.
        EXPECT_EQ((i == 20) ? 1.05 : 1., out[i]) << "sample " << i;
    }
}

TEST_F(CurveNetFilter, EffectZeroIsIdentity)
{
    std::vector<double> samples;
    for (int i = 0; i < 50; ++i) {
        samples.push_back(std::sin(0.3 * i) + ((i % 7) == 0 ? 2. : 0.));
    }
    setNumber(kCurveNetFilterParamEffect, 0.);
    for (int type = 0; type <= (int)CurveNetFilterType::Despike; ++type) {
        setChoice(kCurveNetFilterParamType, type);
        EXPECT_EQ(samples, cookSamples(samples)) << "type " << type;
    }

    // Half the effect lands halfway between the curve and the filtered curve.
    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::Gaussian);
    setNumber(kCurveNetFilterParamEffect, 1.);
    const std::vector<double> full = cookSamples(samples);
    setNumber(kCurveNetFilterParamEffect, 0.5);
    const std::vector<double> half = cookSamples(samples);
    ASSERT_EQ(samples.size(), half.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_NEAR(0.5 * (samples[i] + full[i]), half[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetFilter, PassesCompose)
{
    std::vector<double> samples;
    for (int i = 0; i < 60; ++i) {
        samples.push_back(std::cos(0.21 * i) * (1. + 0.01 * i));
    }
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetFilterParamFilterWidth, 5.);
    for (const CurveNetFilterType type : { CurveNetFilterType::Gaussian, CurveNetFilterType::Box, CurveNetFilterType::Sharpen }) {
        setChoice(kCurveNetFilterParamType, (int)type);
        setInteger(kCurveNetFilterParamPasses, 1);
        const std::vector<double> twiceOver = cookSamples(cookSamples(samples));
        setInteger(kCurveNetFilterParamPasses, 2);
        const std::vector<double> twoPasses = cookSamples(samples);
        ASSERT_EQ(twiceOver.size(), twoPasses.size());
        for (std::size_t i = 0; i < twoPasses.size(); ++i) {
            EXPECT_NEAR(twiceOver[i], twoPasses[i], 1e-12) << "type " << (int)type << " sample " << i;
        }
    }

    // Edge Detect is the curve minus its Gaussian, Sharpen the curve plus that edge.
    setInteger(kCurveNetFilterParamPasses, 1);
    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::Gaussian);
    const std::vector<double> smooth = cookSamples(samples);
    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::EdgeDetect);
    const std::vector<double> edge = cookSamples(samples);
    setChoice(kCurveNetFilterParamType, (int)CurveNetFilterType::Sharpen);
    const std::vector<double> sharp = cookSamples(samples);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_NEAR(samples[i] - smooth[i], edge[i], 1e-12) << "sample " << i;
        EXPECT_NEAR(samples[i] + edge[i], sharp[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetFilter, CycledCurveFiltersSeamlessly)
{
    // One whole period of a cosine, ending on the sample it starts with, cycled: the filtered ends
    // match the middle of an unbroken wave.
    const int period = 48;
    std::vector<double> samples;
    for (int i = 0; i <= period; ++i) {
        samples.push_back(std::cos(2. * 3.14159265358979323846 * i / period));
    }
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetFilterParamFilterWidth, 9.);
    CurveNetDescription cycled = makeCurve("tx", samples);
    cycled.extendLeft = NATRON_NAMESPACE::CurveNetExtend::Cycle;
    cycled.extendRight = NATRON_NAMESPACE::CurveNetExtend::Cycle;
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cook({ cycled }, &out, &error)) << error;
    const std::vector<double>& filtered = out.curve(0).samples();
    ASSERT_EQ(samples.size(), filtered.size());
    // A symmetric kernel scales a sampled cosine by one factor everywhere.
    const double gain = filtered[period / 2] / samples[period / 2];
    for (int i = 0; i <= period; ++i) {
        EXPECT_NEAR(gain * samples[i], filtered[i], 1e-12) << "sample " << i;
    }

    // Cycle set on the Curve page pads the same way for an input that holds its ends.
    setChoice(kCurveNetNodeParamExtendLeft, 1 + (int)NATRON_NAMESPACE::CurveNetExtend::Cycle);
    setChoice(kCurveNetNodeParamExtendRight, 1 + (int)NATRON_NAMESPACE::CurveNetExtend::Cycle);
    CurveNetSampleSet overridden;
    ASSERT_TRUE(cook({ makeCurve("tx", samples) }, &overridden, &error)) << error;
    ASSERT_EQ(1u, overridden.curveCount());
    EXPECT_EQ(filtered, overridden.curve(0).samples());
}

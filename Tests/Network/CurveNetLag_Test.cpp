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
#include "Engine/Nodes/Network/CurveNet/CurveNetLag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetLagMethod;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetUnits;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::KnobString;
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

class CurveNetLag
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_LAG);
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

    void setScope(const std::string& pattern)
    {
        KnobString* knob = dynamic_cast<KnobString*>(effect->getAttributeKnob(kCurveNetOperatorParamScope).get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(pattern);
    }

    std::vector<NodePtr> nodes;
    CurveNetNode* effect = nullptr;
};

namespace {
std::vector<double>
step(std::size_t count,
     std::size_t at,
     double before,
     double after)
{
    std::vector<double> samples(count, before);
    for (std::size_t i = at; i < count; ++i) {
        samples[i] = after;
    }

    return samples;
}
} // namespace

TEST_F(CurveNetLag, StepMatchesClosedForm)
{
    const double lag = 0.1;
    setUpDown(kCurveNetLagParamLag, lag, lag);
    for (const double rate : { 24., 48. }) {
        const double x0 = 0.25, x1 = 2.;
        const std::vector<double> out = cookSamples(step(60, 5, x0, x1), rate);
        ASSERT_EQ(60u, out.size()) << "rate " << rate;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (i < 5) {
                EXPECT_EQ(x0, out[i]) << "rate " << rate << " sample " << i;
                continue;
            }
            // t runs from the last sample before the step.
            const double t = (double)(i - 4) / rate;
            EXPECT_NEAR(x1 + (x0 - x1) * std::exp(-t * std::log(10.) / lag), out[i], 1e-12) << "rate " << rate << " sample " << i;
        }
    }
}

TEST_F(CurveNetLag, UpDownAsymmetric)
{
    // Up in 0.1 s, down in 0.5 s, so rising covers far more of the jump in the same time.
    setUpDown(kCurveNetLagParamLag, 0.1, 0.5);
    std::vector<double> pulse = step(80, 1, 0., 1.);
    for (std::size_t i = 40; i < pulse.size(); ++i) {
        pulse[i] = 0.;
    }
    const std::vector<double> out = cookSamples(pulse);
    ASSERT_EQ(80u, out.size());
    const double up = std::exp(-std::log(10.) / (0.1 * 24.));
    const double down = std::exp(-std::log(10.) / (0.5 * 24.));
    for (std::size_t i = 1; i < 40; ++i) {
        EXPECT_NEAR(1. - std::pow(up, (double)i), out[i], 1e-12) << "sample " << i;
    }
    for (std::size_t i = 40; i < out.size(); ++i) {
        EXPECT_NEAR(out[39] * std::pow(down, (double)(i - 39)), out[i], 1e-12) << "sample " << i;
    }
    EXPECT_GT(out[6], 0.99);
    EXPECT_GT(out[39 + 6], 0.3);

    // Lag Amplitude moves up away from 0: a fall to -1 is up, the return to 0 is down.
    setChoice(kCurveNetLagParamMethod, (int)CurveNetLagMethod::LagAmplitude);
    std::vector<double> negative = pulse;
    for (double& value : negative) {
        value = -value;
    }
    const std::vector<double> mirrored = cookSamples(negative);
    ASSERT_EQ(out.size(), mirrored.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        EXPECT_NEAR(-out[i], mirrored[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetLag, ClampSlopeLimitsVelocity)
{
    setUpDown(kCurveNetLagParamLag, 0., 0.);
    setSwitch(kCurveNetLagParamClampSlope, true);
    // 2 per second up and 4 down: 1/12 and 1/6 per sample at 24 samples a second.
    setUpDown(kCurveNetLagParamMaxSlope, 2., 4.);
    std::vector<double> pulse = step(60, 1, 0., 1.);
    for (std::size_t i = 30; i < pulse.size(); ++i) {
        pulse[i] = 0.;
    }
    const std::vector<double> out = cookSamples(pulse);
    ASSERT_EQ(60u, out.size());
    for (std::size_t i = 1; i < 30; ++i) {
        EXPECT_NEAR(std::min(1., i / 12.), out[i], 1e-12) << "sample " << i;
    }
    for (std::size_t i = 30; i < out.size(); ++i) {
        EXPECT_NEAR(std::max(0., 1. - (i - 29) / 6.), out[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetLag, ClampAccelerationLimits)
{
    setUpDown(kCurveNetLagParamLag, 0., 0.);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setSwitch(kCurveNetLagParamClampAcceleration, true);
    setUpDown(kCurveNetLagParamMaxAcceleration, 0.01, 0.01);
    const std::vector<double> out = cookSamples(step(100, 1, 0., 1.));
    ASSERT_EQ(100u, out.size());
    // Speed grows by 0.01 a sample from rest.
    EXPECT_NEAR(0.01, out[1], 1e-15);
    EXPECT_NEAR(0.03, out[2], 1e-15);
    EXPECT_NEAR(0.06, out[3], 1e-15);
    double speed = 0.;
    for (std::size_t i = 1; i < out.size(); ++i) {
        const double next = out[i] - out[i - 1];
        EXPECT_LE(std::abs(next - speed), 0.01 + 1e-12) << "sample " << i;
        speed = next;
    }

    // With both clamps the speed also stays under Max Slope.
    setSwitch(kCurveNetLagParamClampSlope, true);
    setUpDown(kCurveNetLagParamMaxSlope, 0.05, 0.05);
    const std::vector<double> both = cookSamples(step(100, 1, 0., 1.));
    speed = 0.;
    for (std::size_t i = 1; i < both.size(); ++i) {
        const double next = both[i] - both[i - 1];
        EXPECT_LE(std::abs(next), 0.05 + 1e-12) << "sample " << i;
        EXPECT_LE(std::abs(next - speed), 0.01 + 1e-12) << "sample " << i;
        speed = next;
    }
}

TEST_F(CurveNetLag, MagnitudeMixedRangesError)
{
    setChoice(kCurveNetLagParamMethod, (int)CurveNetLagMethod::LagMagnitude);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeCurve("tx", step(20, 3, 0., 1.)), makeCurve("ty", step(30, 3, 0., 1.)) }, &out, &error));
    EXPECT_NE(std::string::npos, error.find("tx")) << error;
    EXPECT_NE(std::string::npos, error.find("ty")) << error;

    EXPECT_FALSE(cook({ makeCurve("tx", step(20, 3, 0., 1.)), makeCurve("ty", step(20, 3, 0., 1.), 48.) }, &out, &error));

    // Out of scope, a curve on another range does not count.
    setScope("t?");
    CurveNetSampleSet scoped;
    ASSERT_TRUE(cook({ makeCurve("tx", step(20, 3, 0., 1.)), makeCurve("ty", step(20, 3, 0., -1.)), makeCurve("rz", { 1. }) }, &scoped, &error))
        << error;
    ASSERT_EQ(3u, scoped.curveCount());
    EXPECT_EQ(std::vector<double>({ 1. }), scoped.curve(2).samples());
    // Only the up lag applies.
    const double up = std::exp(-std::log(10.) / (0.1 * 24.));
    for (std::size_t i = 3; i < 20; ++i) {
        const double expected = 1. - std::pow(up, (double)(i - 2));
        EXPECT_NEAR(expected, scoped.curve(0).samples()[i], 1e-12) << "sample " << i;
        EXPECT_NEAR(-expected, scoped.curve(1).samples()[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetLag, MagnitudeClampsVectorLength)
{
    setChoice(kCurveNetLagParamMethod, (int)CurveNetLagMethod::LagMagnitude);
    setUpDown(kCurveNetLagParamLag, 0., 0.);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setSwitch(kCurveNetLagParamClampSlope, true);
    setUpDown(kCurveNetLagParamMaxSlope, 0.05, 1.);
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cook({ makeCurve("tx", step(150, 1, 0., 3.)), makeCurve("ty", step(150, 1, 0., 4.)) }, &out, &error)) << error;
    ASSERT_EQ(2u, out.curveCount());
    const std::vector<double>& x = out.curve(0).samples();
    const std::vector<double>& y = out.curve(1).samples();
    ASSERT_EQ(150u, x.size());
    ASSERT_EQ(150u, y.size());
    // The diagonal move of length 5 goes at 0.05 a sample along (0.6, 0.8), not 0.05 on each axis.
    for (std::size_t i = 1; i < x.size(); ++i) {
        EXPECT_NEAR(std::min(3., 0.03 * i), x[i], 1e-12) << "sample " << i;
        EXPECT_NEAR(std::min(4., 0.04 * i), y[i], 1e-12) << "sample " << i;
    }

    setSwitch(kCurveNetLagParamClampSlope, false);
    setSwitch(kCurveNetLagParamClampAcceleration, true);
    setUpDown(kCurveNetLagParamMaxAcceleration, 0.01, 1.);
    CurveNetSampleSet accelerated;
    ASSERT_TRUE(cook({ makeCurve("tx", step(150, 1, 0., 3.)), makeCurve("ty", step(150, 1, 0., 4.)) }, &accelerated, &error)) << error;
    ASSERT_EQ(2u, accelerated.curveCount());
    const std::vector<double>& ax = accelerated.curve(0).samples();
    const std::vector<double>& ay = accelerated.curve(1).samples();
    ASSERT_EQ(150u, ax.size());
    ASSERT_EQ(150u, ay.size());
    EXPECT_NEAR(0.006, ax[1], 1e-15);
    EXPECT_NEAR(0.008, ay[1], 1e-15);
    double speedX = 0., speedY = 0.;
    for (std::size_t i = 1; i < ax.size(); ++i) {
        const double nextX = ax[i] - ax[i - 1];
        const double nextY = ay[i] - ay[i - 1];
        EXPECT_LE(std::hypot(nextX - speedX, nextY - speedY), 0.01 + 1e-12) << "sample " << i;
        EXPECT_NEAR(ax[i] * 4., ay[i] * 3., 1e-12) << "sample " << i;
        speedX = nextX;
        speedY = nextY;
    }
}

TEST_F(CurveNetLag, ZeroLagIsIdentity)
{
    setUpDown(kCurveNetLagParamLag, 0., 0.);
    std::vector<double> samples;
    for (int i = 0; i < 70; ++i) {
        samples.push_back(std::sin(0.4 * i) * 3. + 1e-9 * i);
    }
    for (int method = 0; method <= (int)CurveNetLagMethod::LagMagnitude; ++method) {
        setChoice(kCurveNetLagParamMethod, method);
        EXPECT_EQ(samples, cookSamples(samples)) << "method " << method;
    }
}

TEST_F(CurveNetLag, OvershootSwingsPast)
{
    setUpDown(kCurveNetLagParamOvershoot, 1., 1.);
    const std::vector<double> out = cookSamples(step(60, 1, 0., 1.));
    ASSERT_EQ(60u, out.size());
    const double a = std::exp(-std::log(10.) / (0.1 * 24.));
    double peak = 0.;
    for (std::size_t i = 1; i < out.size(); ++i) {
        // The first lag gives y = 1 - a^i, the second y2 = 1 - a^i - i (1 - a) a^i.
        const double y = 1. - std::pow(a, (double)i);
        const double y2 = 1. - std::pow(a, (double)i) - (double)i * (1. - a) * std::pow(a, (double)i);
        EXPECT_NEAR(y + (y - y2), out[i], 1e-12) << "sample " << i;
        peak = std::max(peak, out[i]);
    }
    EXPECT_GT(peak, 1.);
    EXPECT_NEAR(1., out.back(), 1e-6);
}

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
#include "Engine/Nodes/Network/CurveNet/CurveNetLimit.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetLimitType;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetQuantize;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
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

class CurveNetLimit
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_LIMIT);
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
void
expectSamples(const std::vector<double>& expected,
              const std::vector<double>& actual,
              const char* what)
{
    ASSERT_EQ(expected.size(), actual.size()) << what;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_DOUBLE_EQ(expected[i], actual[i]) << what << " sample " << i;
    }
}
} // namespace

TEST_F(CurveNetLimit, ClampLoopZigzag)
{
    const std::vector<double> input = { -3., -1.5, -1., -0.5, 0., 0.5, 1., 1.5, 2.5, 3. };

    setChoice(kCurveNetLimitParamType, (int)CurveNetLimitType::Clamp);
    expectSamples({ -1., -1., -1., -0.5, 0., 0.5, 1., 1., 1., 1. }, cookSamples(input), "clamp");

    setChoice(kCurveNetLimitParamType, (int)CurveNetLimitType::Loop);
    expectSamples({ -1., 0.5, -1., -0.5, 0., 0.5, -1., -0.5, 0.5, -1. }, cookSamples(input), "loop");

    setChoice(kCurveNetLimitParamType, (int)CurveNetLimitType::Zigzag);
    expectSamples({ 1., -0.5, -1., -0.5, 0., 0.5, 1., 0.5, -0.5, -1. }, cookSamples(input), "zigzag");

    // Swapped limits read as the same interval.
    setNumber(kCurveNetLimitParamMaximum, -1.);
    setNumber(kCurveNetLimitParamMinimum, 1.);
    setChoice(kCurveNetLimitParamType, (int)CurveNetLimitType::Clamp);
    expectSamples({ -1., -1., -1., -0.5, 0., 0.5, 1., 1., 1., 1. }, cookSamples(input), "swapped clamp");
}

TEST_F(CurveNetLimit, PositiveOnly)
{
    setSwitch(kCurveNetLimitParamPositiveOnly, true);
    expectSamples({ 2., 0.5, 0.25, 0. }, cookSamples({ -2., 0.5, -0.25, 0. }), "positive");

    // The sign goes before the limits apply.
    setChoice(kCurveNetLimitParamType, (int)CurveNetLimitType::Clamp);
    setNumber(kCurveNetLimitParamMinimum, 0.);
    setNumber(kCurveNetLimitParamMaximum, 1.);
    expectSamples({ 1., 0.5, 0.25, 0. }, cookSamples({ -2., 0.5, -0.25, 0. }), "positive then clamp");
}

TEST_F(CurveNetLimit, Normalize)
{
    setSwitch(kCurveNetLimitParamNormalize, true);
    expectSamples({ -1., 0., 1., -0.5 }, cookSamples({ 2., 4., 6., 3. }), "normalize");
    expectSamples({ 0., 0., 0. }, cookSamples({ 3., 3., 3. }), "flat");

    // Normalize runs before Positive Only.
    setSwitch(kCurveNetLimitParamPositiveOnly, true);
    expectSamples({ 1., 0., 1., 0.5 }, cookSamples({ 2., 4., 6., 3. }), "normalize then positive");
}

TEST_F(CurveNetLimit, QuantizeValueAndIndex)
{
    setChoice(kCurveNetLimitParamQuantizeValue, (int)CurveNetQuantize::Floor);
    setNumber(kCurveNetLimitParamValueStep, 0.5);
    setNumber(kCurveNetLimitParamValueOffset, 0.25);
    expectSamples({ 0.75, -0.25, 0.25, 1.25 }, cookSamples({ 0.95, -0.2, 0.25, 1.5 }), "floor");
    setChoice(kCurveNetLimitParamQuantizeValue, (int)CurveNetQuantize::Ceiling);
    expectSamples({ 1.25, 0.25, 0.25, 1.75 }, cookSamples({ 0.95, -0.2, 0.25, 1.5 }), "ceiling");
    setChoice(kCurveNetLimitParamQuantizeValue, (int)CurveNetQuantize::Round);
    expectSamples({ 0.75, -0.25, 0.25, 1.75 }, cookSamples({ 0.95, -0.2, 0.25, 1.6 }), "round");
    setChoice(kCurveNetLimitParamQuantizeValue, (int)CurveNetQuantize::Off);

    const std::vector<double> ramp = { 0., 10., 20., 30., 40., 50., 60., 70., 80. };
    setChoice(kCurveNetOperatorParamUnits, (int)NATRON_NAMESPACE::CurveNetUnits::Samples);
    setNumber(kCurveNetLimitParamIndexStep, 3.);
    setChoice(kCurveNetLimitParamQuantizeIndex, (int)CurveNetQuantize::Floor);
    expectSamples({ 0., 0., 0., 30., 30., 30., 60., 60., 60. }, cookSamples(ramp), "index floor");
    // Past the last sample the curve holds.
    setChoice(kCurveNetLimitParamQuantizeIndex, (int)CurveNetQuantize::Ceiling);
    expectSamples({ 0., 30., 30., 30., 60., 60., 60., 80., 80. }, cookSamples(ramp), "index ceiling");
    // Slope set on the Curve page carries the ramp on past the last sample instead.
    setChoice(kCurveNetNodeParamExtendRight, 1 + (int)NATRON_NAMESPACE::CurveNetExtend::Slope);
    expectSamples({ 0., 30., 30., 30., 60., 60., 60., 90., 90. }, cookSamples(ramp), "index ceiling with Curve page slope");
    setChoice(kCurveNetNodeParamExtendRight, 0);
    setNumber(kCurveNetLimitParamIndexOffset, 1.);
    setChoice(kCurveNetLimitParamQuantizeIndex, (int)CurveNetQuantize::Floor);
    expectSamples({ 0., 10., 10., 10., 40., 40., 40., 70., 70. }, cookSamples(ramp), "index floor with offset");

    // In seconds at 24 samples a second, a step of 0.125 s is 3 samples.
    setChoice(kCurveNetOperatorParamUnits, (int)NATRON_NAMESPACE::CurveNetUnits::Seconds);
    setNumber(kCurveNetLimitParamIndexStep, 0.125);
    setNumber(kCurveNetLimitParamIndexOffset, 0.);
    expectSamples({ 0., 0., 0., 30., 30., 30., 60., 60., 60. }, cookSamples(ramp), "index floor in seconds");

    // The index steps first, then the values: 30 and 60 floor to 25 and 50.
    setChoice(kCurveNetLimitParamQuantizeValue, (int)CurveNetQuantize::Floor);
    setNumber(kCurveNetLimitParamValueStep, 25.);
    setNumber(kCurveNetLimitParamValueOffset, 0.);
    expectSamples({ 0., 0., 0., 25., 25., 25., 50., 50., 50. }, cookSamples(ramp), "index then value");

    setNumber(kCurveNetLimitParamValueStep, 0.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeCurve("tx", ramp) }, &out, &error));
    EXPECT_EQ("The value step must be above 0", error);
}

TEST_F(CurveNetLimit, OffIsBitIdentical)
{
    std::vector<double> samples;
    for (int i = 0; i < 200; ++i) {
        samples.push_back(std::sin(0.37 * i) * 1e3 + 1e-7 * i);
    }
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cook({ makeCurve("tx", samples), makeCurve("ty", { 1., 2. }) }, &out, &error)) << error;
    ASSERT_EQ(2u, out.curveCount());
    EXPECT_EQ(samples, out.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 1., 2. }), out.curve(1).samples());
    EXPECT_EQ("tx", out.curve(0).name());
    EXPECT_EQ(0., out.curve(0).startFrame());
    EXPECT_EQ(24., out.curve(0).sampleRate());
}

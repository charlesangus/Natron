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
#include "Engine/Nodes/Network/CurveNet/CurveNetArea.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSlope.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetAreaOrder;
using NATRON_NAMESPACE::CurveNetAreaUnitValues;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetSlopeMethod;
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

class CurveNetArea
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_AREA);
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

TEST_F(CurveNetArea, ConstantIntegratesToRamp)
{
    const std::vector<double> area = cookSamples(std::vector<double>(25, 2.));
    ASSERT_EQ(25u, area.size());
    for (std::size_t i = 0; i < area.size(); ++i) {
        EXPECT_NEAR(2. * i / 24., area[i], 1e-12) << "sample " << i;
    }
    setNumber(kCurveNetAreaParamFirstConstant, 1.5);
    const std::vector<double> shifted = cookSamples(std::vector<double>(25, 2.));
    ASSERT_EQ(25u, shifted.size());
    for (std::size_t i = 0; i < shifted.size(); ++i) {
        EXPECT_NEAR(1.5 + 2. * i / 24., shifted[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetArea, SecondOrderWithConstants)
{
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setChoice(kCurveNetAreaParamOrder, (int)CurveNetAreaOrder::Second);
    setNumber(kCurveNetAreaParamFirstConstant, 3.);
    setNumber(kCurveNetAreaParamSecondConstant, 5.);
    setNumber(kCurveNetAreaParamThirdConstant, 100.);
    const std::vector<double> area = cookSamples(std::vector<double>(20, 1.));
    ASSERT_EQ(20u, area.size());
    for (std::size_t i = 0; i < area.size(); ++i) {
        const double t = (double)i;
        // The first pass gives t + 3, the second t^2 / 2 + 3 t + 5; the third constant is unused.
        EXPECT_NEAR(t * t / 2. + 3. * t + 5., area[i], 1e-12) << "sample " << i;
    }
    setChoice(kCurveNetAreaParamOrder, (int)CurveNetAreaOrder::Third);
    const std::vector<double> third = cookSamples(std::vector<double>(20, 1.));
    ASSERT_EQ(20u, third.size());
    for (std::size_t i = 0; i < third.size(); ++i) {
        const double t = (double)i;
        // The trapezoidal rule over t^2 / 2 adds t / 12 to the exact t^3 / 6.
        EXPECT_NEAR(t * t * t / 6. + t / 12. + 1.5 * t * t + 5. * t + 100., third[i], 1e-9) << "sample " << i;
    }
}

TEST_F(CurveNetArea, RangeLimits)
{
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setChoice(kCurveNetAreaParamUnitValues, (int)CurveNetAreaUnitValues::RelativeToStartEnd);
    setNumber(kCurveNetAreaParamStart, 2.);
    setNumber(kCurveNetAreaParamEnd, -2.);
    EXPECT_EQ(std::vector<double>({ 0., 0., 0., 1., 2., 3., 4., 5., 5., 5. }), cookSamples(std::vector<double>(10, 1.)));

    // Absolute frames 3 to 6 on a curve starting at frame 1 are samples 2 to 5.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setChoice(kCurveNetAreaParamUnitValues, (int)CurveNetAreaUnitValues::Absolute);
    setNumber(kCurveNetAreaParamStart, 3.);
    setNumber(kCurveNetAreaParamEnd, 6.);
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cook({ makeCurve("tx", std::vector<double>(10, 1.), 24., 1.) }, &out, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 0., 0., 0., 1., 2., 3., 3., 3., 3., 3. }), out.curve(0).samples());

    // Limits beyond the curve are kept inside it.
    setNumber(kCurveNetAreaParamStart, -50.);
    setNumber(kCurveNetAreaParamEnd, 50.);
    CurveNetSampleSet wide;
    ASSERT_TRUE(cook({ makeCurve("tx", std::vector<double>(5, 1.), 24., 1.) }, &wide, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 0., 1., 2., 3., 4. }), wide.curve(0).samples());

    // An end before the start integrates nothing.
    setNumber(kCurveNetAreaParamStart, 6.);
    setNumber(kCurveNetAreaParamEnd, 3.);
    setNumber(kCurveNetAreaParamFirstConstant, 0.5);
    CurveNetSampleSet reversed;
    ASSERT_TRUE(cook({ makeCurve("tx", std::vector<double>(10, 1.), 24., 1.) }, &reversed, &error)) << error;
    EXPECT_EQ(std::vector<double>(10, 0.5), reversed.curve(0).samples());
}

TEST_F(CurveNetArea, SlopeOfAreaRoundTrip)
{
    CurveNetNode* slope = create(PLUGINID_CURVE_SLOPE);
    ASSERT_TRUE(slope != nullptr);
    setChoice(kCurveNetSlopeParamMethod, (int)CurveNetSlopeMethod::PreviousAndNext, slope);

    std::vector<double> ramp;
    for (int i = 0; i < 48; ++i) {
        ramp.push_back(1. + 0.5 * i);
    }
    const std::vector<double> area = cookSamples(ramp);
    const std::vector<double> back = cookSamples(area, 24., slope);
    ASSERT_EQ(ramp.size(), back.size());
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        EXPECT_NEAR(ramp[i], back[i], 1e-9) << "sample " << i;
    }
}

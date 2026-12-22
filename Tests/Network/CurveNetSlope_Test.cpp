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
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSlope.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetSlopeMethod;
using NATRON_NAMESPACE::CurveNetSlopeType;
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

class CurveNetSlope
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_SLOPE);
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

TEST_F(CurveNetSlope, RampGivesConstant)
{
    std::vector<double> ramp;
    for (int i = 0; i < 30; ++i) {
        ramp.push_back(2. * i - 5.);
    }
    for (int method = 0; method <= (int)CurveNetSlopeMethod::PreviousAndNext; ++method) {
        setChoice(kCurveNetSlopeParamMethod, method);
        const std::vector<double> slope = cookSamples(ramp);
        ASSERT_EQ(ramp.size(), slope.size());
        for (std::size_t i = 0; i < slope.size(); ++i) {
            // 2 per sample at 24 samples a second.
            EXPECT_NEAR(48., slope[i], 1e-12) << "method " << method << " sample " << i;
        }
    }
    // At 48 samples a second and 24 fps, 2 per sample is 4 per frame.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    const std::vector<double> perFrame = cookSamples(ramp, 48.);
    ASSERT_EQ(ramp.size(), perFrame.size());
    for (std::size_t i = 0; i < perFrame.size(); ++i) {
        EXPECT_NEAR(4., perFrame[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetSlope, ParabolaAcceleration)
{
    // x = 576 t^2 at 24 samples a second: slope 1152 t, acceleration 1152, and nothing beyond.
    std::vector<double> parabola;
    for (int i = 0; i < 40; ++i) {
        parabola.push_back((double)i * i);
    }
    setChoice(kCurveNetSlopeParamType, (int)CurveNetSlopeType::Slope);
    const std::vector<double> slope = cookSamples(parabola);
    ASSERT_EQ(parabola.size(), slope.size());
    for (std::size_t i = 0; i < slope.size(); ++i) {
        EXPECT_NEAR(48. * i, slope[i], 1e-9) << "sample " << i;
    }
    setChoice(kCurveNetSlopeParamType, (int)CurveNetSlopeType::Acceleration);
    const std::vector<double> acceleration = cookSamples(parabola);
    ASSERT_EQ(parabola.size(), acceleration.size());
    for (std::size_t i = 0; i < acceleration.size(); ++i) {
        EXPECT_NEAR(1152., acceleration[i], 1e-9) << "sample " << i;
    }
    setChoice(kCurveNetSlopeParamType, (int)CurveNetSlopeType::AccelerationOfSlope);
    const std::vector<double> third = cookSamples(parabola);
    ASSERT_EQ(parabola.size(), third.size());
    for (std::size_t i = 0; i < third.size(); ++i) {
        EXPECT_NEAR(0., third[i], 1e-9) << "sample " << i;
    }
}

TEST_F(CurveNetSlope, MethodsDifferAtEnds)
{
    const std::vector<double> parabola = { 0., 1., 4., 9., 16. };
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);

    setChoice(kCurveNetSlopeParamMethod, (int)CurveNetSlopeMethod::PreviousAndCurrent);
    EXPECT_EQ(std::vector<double>({ 1., 1., 3., 5., 7. }), cookSamples(parabola));
    setChoice(kCurveNetSlopeParamMethod, (int)CurveNetSlopeMethod::CurrentAndNext);
    EXPECT_EQ(std::vector<double>({ 1., 3., 5., 7., 7. }), cookSamples(parabola));
    setChoice(kCurveNetSlopeParamMethod, (int)CurveNetSlopeMethod::PreviousAndNext);
    EXPECT_EQ(std::vector<double>({ 0., 2., 4., 6., 8. }), cookSamples(parabola));

    EXPECT_EQ(std::vector<double>({ 3., 3. }), cookSamples({ 1., 4. }));
    EXPECT_EQ(std::vector<double>({ 0. }), cookSamples({ 7. }));
}

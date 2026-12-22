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
#include "Engine/Nodes/Network/CurveNet/CurveNetSpring.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetSpringInputEffect;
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

class CurveNetSpring
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        effect = create(PLUGINID_CURVE_SPRING);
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
// Position from rest at 0 under a unit position step held from t = 0, solved by hand.
double
unitStepResponse(double k,
                 double m,
                 double c,
                 double t)
{
    const double mu = -c / (2. * m);
    const double delta = mu * mu - k / m;
    if (delta < 0.) {
        const double w = std::sqrt(-delta);

        return 1. - std::exp(mu * t) * (std::cos(w * t) - (mu / w) * std::sin(w * t));
    }
    if (delta > 0.) {
        const double r = std::sqrt(delta);

        return 1. - std::exp(mu * t) * (std::cosh(r * t) - (mu / r) * std::sinh(r * t));
    }

    return 1. - std::exp(mu * t) * (1. - mu * t);
}
} // namespace

TEST_F(CurveNetSpring, StepMatchesClosedFormUnderdamped)
{
    setSwitch(kCurveNetSpringParamInitialFromCurve, false);
    setNumber(kCurveNetSpringParamDampingConstant, 2.);
    for (const double rate : { 24., 60. }) {
        const std::vector<double> out = cookSamples(std::vector<double>(100, 1.), rate);
        ASSERT_EQ(100u, out.size());
        for (std::size_t i = 0; i < out.size(); ++i) {
            EXPECT_NEAR(unitStepResponse(100., 1., 2., i / rate), out[i], 1e-12) << "rate " << rate << " sample " << i;
        }
    }
}

TEST_F(CurveNetSpring, CriticallyDamped)
{
    setSwitch(kCurveNetSpringParamInitialFromCurve, false);
    setNumber(kCurveNetSpringParamDampingConstant, 20.);
    const std::vector<double> out = cookSamples(std::vector<double>(100, 1.));
    ASSERT_EQ(100u, out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = i / 24.;
        EXPECT_NEAR(1. - std::exp(-10. * t) * (1. + 10. * t), out[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetSpring, Overdamped)
{
    setSwitch(kCurveNetSpringParamInitialFromCurve, false);
    setNumber(kCurveNetSpringParamSpringConstant, 50.);
    setNumber(kCurveNetSpringParamMass, 2.);
    setNumber(kCurveNetSpringParamDampingConstant, 30.);
    const std::vector<double> out = cookSamples(std::vector<double>(100, 1.));
    ASSERT_EQ(100u, out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        EXPECT_NEAR(unitStepResponse(50., 2., 30., i / 24.), out[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetSpring, ForceInput)
{
    setSwitch(kCurveNetSpringParamInitialFromCurve, false);
    setChoice(kCurveNetSpringParamInputEffect, (int)CurveNetSpringInputEffect::Force);
    setNumber(kCurveNetSpringParamDampingConstant, 2.);
    // A force of 50 on a spring of 100 settles at 0.5, along the same path scaled by half.
    const std::vector<double> out = cookSamples(std::vector<double>(100, 50.));
    ASSERT_EQ(100u, out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        EXPECT_NEAR(0.5 * unitStepResponse(100., 1., 2., i / 24.), out[i], 1e-12) << "sample " << i;
    }

    // Without a spring and damping, a force of 4 on a mass of 2 accelerates it at 2: x = t^2.
    setNumber(kCurveNetSpringParamSpringConstant, 0.);
    setNumber(kCurveNetSpringParamMass, 2.);
    setNumber(kCurveNetSpringParamDampingConstant, 0.);
    const std::vector<double> free = cookSamples(std::vector<double>(100, 4.));
    for (std::size_t i = 0; i < free.size(); ++i) {
        const double t = i / 24.;
        EXPECT_NEAR(t * t, free[i], 1e-12) << "sample " << i;
    }

    // With damping 1 the speed tends to 4: x = 4 (t - 2 (1 - exp(-t / 2))).
    setNumber(kCurveNetSpringParamDampingConstant, 1.);
    const std::vector<double> damped = cookSamples(std::vector<double>(100, 4.));
    for (std::size_t i = 0; i < damped.size(); ++i) {
        const double t = i / 24.;
        EXPECT_NEAR(4. * (t - 2. * (1. - std::exp(-t / 2.))), damped[i], 1e-12) << "sample " << i;
    }
}

TEST_F(CurveNetSpring, InitialConditions)
{
    // From the curve, a still input keeps the mass still on it.
    const std::vector<double> still = cookSamples(std::vector<double>(50, 3.));
    ASSERT_EQ(50u, still.size());
    for (std::size_t i = 0; i < still.size(); ++i) {
        EXPECT_NEAR(3., still[i], 1e-12) << "sample " << i;
    }

    // A force input starts at rest where the first force holds it.
    setChoice(kCurveNetSpringParamInputEffect, (int)CurveNetSpringInputEffect::Force);
    const std::vector<double> held = cookSamples(std::vector<double>(50, 50.));
    for (std::size_t i = 0; i < held.size(); ++i) {
        EXPECT_NEAR(0.5, held[i], 1e-12) << "sample " << i;
    }
    setChoice(kCurveNetSpringParamInputEffect, (int)CurveNetSpringInputEffect::Position);

    // With no spring and no damping the mass coasts: from the curve it starts at 1 at the input's
    // first slope, 0.5 a sample or 12 a second, whatever the input does next.
    setNumber(kCurveNetSpringParamSpringConstant, 0.);
    setNumber(kCurveNetSpringParamDampingConstant, 0.);
    std::vector<double> input(50, 7.);
    input[0] = 1.;
    input[1] = 1.5;
    const std::vector<double> coasting = cookSamples(input);
    for (std::size_t i = 0; i < coasting.size(); ++i) {
        EXPECT_NEAR(1. + 12. * (i / 24.), coasting[i], 1e-12) << "sample " << i;
    }

    // Off, it starts at Initial Position with Initial Speed.
    setSwitch(kCurveNetSpringParamInitialFromCurve, false);
    setNumber(kCurveNetSpringParamInitialPosition, 2.);
    setNumber(kCurveNetSpringParamInitialSpeed, 3.);
    const std::vector<double> given = cookSamples(input);
    for (std::size_t i = 0; i < given.size(); ++i) {
        EXPECT_NEAR(2. + 3. * (i / 24.), given[i], 1e-12) << "sample " << i;
    }

    setNumber(kCurveNetSpringParamMass, 0.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeCurve("tx", input) }, &out, &error));
    EXPECT_EQ("The mass of the curve tx must be above 0", error);
}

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
#include "Engine/Nodes/Network/CurveNet/CurveNetResampling.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetStretch.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetExtend;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetResampleMethod;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetUnits;
using NATRON_NAMESPACE::CurveNetUnitValues;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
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

std::shared_ptr<CurveNetSampleSet>
makeSet(std::vector<CurveNetDescription> curves)
{
    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
    for (CurveNetDescription& curve : curves) {
        std::string error;
        EXPECT_TRUE(set->addCurve(std::move(curve), &error)) << error;
    }

    return set;
}
} // namespace

class CurveNetStretch
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_STRETCH, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(node != nullptr);
        effect = dynamic_cast<CurveNetNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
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

    void setChoice(const std::string& name,
                   int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(effect->getAttributeKnob(name).get());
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

    void setText(const std::string& name,
                 const std::string& value)
    {
        KnobString* knob = dynamic_cast<KnobString*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    bool cook(const std::vector<CurveNetSampleSetConstPtr>& inputs,
              CurveNetSampleSet* out,
              std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effect->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effect->cook(CurveNetCookContext(settings, inputs), out, error);
    }

    // Cooks curves, failing the test on an error.
    void cookCurves(std::vector<CurveNetDescription> curves,
                    CurveNetSampleSet* out)
    {
        std::string error;
        const bool cooked = cook({ makeSet(std::move(curves)) }, out, &error);
        EXPECT_TRUE(cooked) << error;
    }

    // Cooks one curve, failing the test on an error, and returns the cooked one; null when none.
    const CurveNetSampleSet::SampledCurve* cookOne(const CurveNetDescription& curve,
                                                   CurveNetSampleSet* out)
    {
        cookCurves({ curve }, out);
        if (out->curveCount() != 1) {
            ADD_FAILURE() << "no curve cooked";

            return nullptr;
        }

        return &out->curve(0);
    }

    NodePtr node;
    CurveNetNode* effect = nullptr;
};

namespace {
std::vector<double>
ramp(std::size_t count)
{
    std::vector<double> values(count);
    for (std::size_t i = 0; i < count; ++i) {
        values[i] = (double)i;
    }

    return values;
}
} // namespace

TEST_F(CurveNetStretch, DoubleLength)
{
    setNumber(kCurveNetStretchParamLengthScale, 2.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* longer = cookOne(makeCurve("tx", ramp(5), 24., 1.), &out);
        ASSERT_TRUE(longer != nullptr);
        EXPECT_EQ(std::vector<double>({ 0., 0.5, 1., 1.5, 2., 2.5, 3., 3.5, 4. }), longer->samples());
        EXPECT_EQ(1., longer->startFrame());
        EXPECT_EQ(24., longer->sampleRate());
    }

    // Moving End by the curve's length gives the same curve as Length Scale 2.
    setNumber(kCurveNetStretchParamLengthScale, 1.);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetStretchParamEnd, 4.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* longer = cookOne(makeCurve("tx", ramp(5), 24., 1.), &out);
        ASSERT_TRUE(longer != nullptr);
        EXPECT_EQ(std::vector<double>({ 0., 0.5, 1., 1.5, 2., 2.5, 3., 3.5, 4. }), longer->samples());
        EXPECT_EQ(1., longer->startFrame());
    }

    // An absolute interval moves the start too.
    setChoice(kCurveNetStretchParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setNumber(kCurveNetStretchParamStart, 10.);
    setNumber(kCurveNetStretchParamEnd, 18.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* moved = cookOne(makeCurve("tx", ramp(5), 24., 1.), &out);
        ASSERT_TRUE(moved != nullptr);
        EXPECT_EQ(std::vector<double>({ 0., 0.5, 1., 1.5, 2., 2.5, 3., 3.5, 4. }), moved->samples());
        EXPECT_DOUBLE_EQ(10., moved->startFrame());
    }

    // Constant Area halves the values when the length doubles.
    setChoice(kCurveNetResamplingParamMethod, (int)CurveNetResampleMethod::ConstantArea);
    setNumber(kCurveNetStretchParamStart, 0.);
    setNumber(kCurveNetStretchParamEnd, 7.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* area = cookOne(makeCurve("tx", { 2., 6., -4., 8. }), &out);
        ASSERT_TRUE(area != nullptr);
        EXPECT_EQ(std::vector<double>({ 1., 1., 3., 3., -2., -2., 4., 4. }), area->samples());
    }

    setNumber(kCurveNetStretchParamLengthScale, -1.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeSet({ makeCurve("tx", ramp(5)) }) }, &out, &error));
    EXPECT_NE(std::string::npos, error.find("Length Scale")) << error;
}

TEST_F(CurveNetStretch, Reverse)
{
    setSwitch(kCurveNetStretchParamReverseInterval, true);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* reversed = cookOne(makeCurve("tx", { 0.1, -0.3, 7e-12, 5. }, 48., 2.5), &out);
        ASSERT_TRUE(reversed != nullptr);
        EXPECT_EQ(std::vector<double>({ 5., 7e-12, -0.3, 0.1 }), reversed->samples());
        EXPECT_EQ(2.5, reversed->startFrame());
        EXPECT_EQ(48., reversed->sampleRate());
    }

    // Reversing after a stretch reverses the stretched samples.
    setNumber(kCurveNetStretchParamLengthScale, 2.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* reversed = cookOne(makeCurve("tx", ramp(3)), &out);
        ASSERT_TRUE(reversed != nullptr);
        EXPECT_EQ(std::vector<double>({ 2., 1.5, 1., 0.5, 0. }), reversed->samples());
    }

    // Curves outside Scope pass through.
    setText(kCurveNetOperatorParamScope, "ty");
    CurveNetSampleSet out;
    cookCurves({ makeCurve("tx", ramp(3)), makeCurve("ty", ramp(3)) }, &out);
    ASSERT_EQ(2u, out.curveCount());
    EXPECT_EQ(ramp(3), out.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 2., 1.5, 1., 0.5, 0. }), out.curve(1).samples());
}

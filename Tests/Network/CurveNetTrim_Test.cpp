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
#include "Engine/Nodes/Network/CurveNet/CurveNetTrim.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetExtend;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetTrimDiscard;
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

class CurveNetTrim
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_TRIM, getApp()->getProject());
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

TEST_F(CurveNetTrim, ExteriorKeepsRange)
{
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* whole = cookOne(makeCurve("tx", { 0.1, -0.3, 7e-12 }, 48., 2.5), &out);
        ASSERT_TRUE(whole != nullptr);
        EXPECT_EQ(std::vector<double>({ 0.1, -0.3, 7e-12 }), whole->samples());
        EXPECT_EQ(2.5, whole->startFrame());
    }

    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetTrimParamStart, 2.);
    setNumber(kCurveNetTrimParamEnd, -3.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* cut = cookOne(makeCurve("tx", ramp(10), 24., 1.), &out);
        ASSERT_TRUE(cut != nullptr);
        EXPECT_EQ(std::vector<double>({ 2., 3., 4., 5., 6. }), cut->samples());
        EXPECT_DOUBLE_EQ(3., cut->startFrame());
    }

    // An interval past the ends lengthens the curve through its extend modes.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setChoice(kCurveNetTrimParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setNumber(kCurveNetTrimParamStart, -2.);
    setNumber(kCurveNetTrimParamEnd, 5.);
    CurveNetDescription curve = makeCurve("tx", { 10., 11., 12., 13. });
    curve.extendLeft = CurveNetExtend::Slope;
    curve.extendRight = CurveNetExtend::Hold;
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* longer = cookOne(curve, &out);
        ASSERT_TRUE(longer != nullptr);
        EXPECT_EQ(std::vector<double>({ 8., 9., 10., 11., 12., 13., 13., 13. }), longer->samples());
        EXPECT_DOUBLE_EQ(-2., longer->startFrame());
        EXPECT_EQ(CurveNetExtend::Slope, longer->extendLeft());
    }
}

TEST_F(CurveNetTrim, InteriorJoins)
{
    setChoice(kCurveNetTrimParamDiscard, (int)CurveNetTrimDiscard::Interior);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetTrimParamStart, 3.);
    setNumber(kCurveNetTrimParamEnd, -3.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* joined = cookOne(makeCurve("tx", ramp(10), 24., 4.), &out);
        ASSERT_TRUE(joined != nullptr);
        EXPECT_EQ(std::vector<double>({ 0., 1., 2., 7., 8., 9. }), joined->samples());
        EXPECT_DOUBLE_EQ(4., joined->startFrame());
    }

    // Cutting the head starts the curve at its first sample kept.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setChoice(kCurveNetTrimParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setNumber(kCurveNetTrimParamStart, -5.);
    setNumber(kCurveNetTrimParamEnd, 2.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* tail = cookOne(makeCurve("tx", ramp(10)), &out);
        ASSERT_TRUE(tail != nullptr);
        EXPECT_EQ(std::vector<double>({ 3., 4., 5., 6., 7., 8., 9. }), tail->samples());
        EXPECT_DOUBLE_EQ(3., tail->startFrame());
    }

    // An interval outside the curve removes nothing.
    setNumber(kCurveNetTrimParamStart, 20.);
    setNumber(kCurveNetTrimParamEnd, 30.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* kept = cookOne(makeCurve("tx", ramp(10)), &out);
        ASSERT_TRUE(kept != nullptr);
        EXPECT_EQ(ramp(10), kept->samples());
        EXPECT_EQ(0., kept->startFrame());
    }
}

TEST_F(CurveNetTrim, RelativeUnits)
{
    // A quarter second is 12 samples at 48 per second, an eighth 6.
    setNumber(kCurveNetTrimParamStart, 0.25);
    setNumber(kCurveNetTrimParamEnd, -0.125);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* cut = cookOne(makeCurve("tx", ramp(48), 48.), &out);
        ASSERT_TRUE(cut != nullptr);
        ASSERT_EQ(30u, cut->sampleCount());
        EXPECT_EQ(12., cut->samples().front());
        EXPECT_EQ(41., cut->samples().back());
        EXPECT_DOUBLE_EQ(6., cut->startFrame());
    }

    // Two frames are four samples at 48 per second.
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setNumber(kCurveNetTrimParamStart, 2.);
    setNumber(kCurveNetTrimParamEnd, -2.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* cut = cookOne(makeCurve("tx", ramp(48), 48.), &out);
        ASSERT_TRUE(cut != nullptr);
        ASSERT_EQ(40u, cut->sampleCount());
        EXPECT_EQ(4., cut->samples().front());
        EXPECT_EQ(43., cut->samples().back());
    }

    setNumber(kCurveNetTrimParamStart, 30.);
    setNumber(kCurveNetTrimParamEnd, -30.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeSet({ makeCurve("tx", ramp(48), 48.) }) }, &out, &error));
    EXPECT_NE(std::string::npos, error.find("End is before Start")) << error;
}

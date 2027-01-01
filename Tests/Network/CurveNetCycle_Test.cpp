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
#include <cstring>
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
#include "Engine/Nodes/Network/CurveNet/CurveNetCycle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetCycleBlendMethod;
using NATRON_NAMESPACE::CurveNetCycleShape;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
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

class CurveNetCycle
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_CYCLE, getApp()->getProject());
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
ramp(std::size_t count,
     double step = 1.)
{
    std::vector<double> values(count);
    for (std::size_t i = 0; i < count; ++i) {
        values[i] = (double)i * step;
    }

    return values;
}
} // namespace

TEST_F(CurveNetCycle, TwoAfterRepeatsBitIdentical)
{
    const std::vector<double> x = { 0.1, -0.7, 1e-300, 3.25, -0., 0.3 };
    setNumber(kCurveNetCycleParamCyclesAfter, 2.);
    CurveNetSampleSet out;
    const CurveNetSampleSet::SampledCurve* cycled = cookOne(makeCurve("tx", x, 48., 7.), &out);
    ASSERT_TRUE(cycled != nullptr);
    const std::size_t lastIndex = x.size() - 1;
    ASSERT_EQ(3 * lastIndex + 1, cycled->sampleCount());
    EXPECT_EQ(7., cycled->startFrame());
    EXPECT_EQ(48., cycled->sampleRate());
    const std::vector<double>& y = cycled->samples();
    for (std::size_t w = 0; w < y.size(); ++w) {
        const std::size_t j = (w <= lastIndex) ? w : (w - 1) % lastIndex + 1;
        EXPECT_EQ(0, std::memcmp(&y[w], &x[j], sizeof(double))) << w;
    }

    // The default of no cycles leaves the curve as it is.
    setNumber(kCurveNetCycleParamCyclesAfter, 0.);
    CurveNetSampleSet unchanged;
    cycled = cookOne(makeCurve("tx", x, 48., 7.), &unchanged);
    ASSERT_TRUE(cycled != nullptr);
    EXPECT_EQ(x, cycled->samples());
    EXPECT_EQ(7., cycled->startFrame());
}

TEST_F(CurveNetCycle, Mirror)
{
    const std::vector<double> x = { 1., 2., 4., 8. };
    setSwitch(kCurveNetCycleParamMirrorCycles, true);
    setNumber(kCurveNetCycleParamCyclesBefore, 1.);
    setNumber(kCurveNetCycleParamCyclesAfter, 2.);
    CurveNetSampleSet out;
    const CurveNetSampleSet::SampledCurve* cycled = cookOne(makeCurve("tx", x, 24., 10.), &out);
    ASSERT_TRUE(cycled != nullptr);
    EXPECT_EQ(std::vector<double>({ 8., 4., 2., 1., 2., 4., 8., 4., 2., 1., 2., 4., 8. }), cycled->samples());
    EXPECT_DOUBLE_EQ(7., cycled->startFrame());
}

TEST_F(CurveNetCycle, FractionalCycles)
{
    const std::vector<double> x = ramp(11);
    setNumber(kCurveNetCycleParamCyclesBefore, 0.3);
    setNumber(kCurveNetCycleParamCyclesAfter, 0.5);
    CurveNetSampleSet out;
    const CurveNetSampleSet::SampledCurve* cycled = cookOne(makeCurve("tx", x, 48., 0.), &out);
    ASSERT_TRUE(cycled != nullptr);
    EXPECT_EQ(std::vector<double>({ 7., 8., 9., 0., 1., 2., 3., 4., 5., 6., 7., 8., 9., 10., 1., 2., 3., 4., 5. }),
              cycled->samples());
    // Three samples at 48 per second are a frame and a half.
    EXPECT_DOUBLE_EQ(-1.5, cycled->startFrame());
}

TEST_F(CurveNetCycle, BlendRegionContinuous)
{
    // A rising ramp jumps back down by 1 at every seam unless it is blended.
    const std::vector<double> x = ramp(201, 1. / 200.);
    setNumber(kCurveNetCycleParamCyclesAfter, 1.);
    setSwitch(kCurveNetCycleParamBlendStartToEnd, true);
    setChoice(kCurveNetCycleParamBlendMethod, (int)CurveNetCycleBlendMethod::PreserveLength);
    setChoice(kCurveNetCycleParamShape, (int)CurveNetCycleShape::EaseInEaseOut);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetCycleParamRegion, 100.);
    CurveNetSampleSet out;
    const CurveNetSampleSet::SampledCurve* cycled = cookOne(makeCurve("tx", x), &out);
    ASSERT_TRUE(cycled != nullptr);
    const std::vector<double>& y = cycled->samples();
    ASSERT_EQ(401u, y.size());
    EXPECT_EQ(0., y[0]);
    EXPECT_NEAR(0., y[200], 1e-12);
    EXPECT_NEAR(0., y[400], 1e-12);
    EXPECT_EQ(x[50], y[50]);
    EXPECT_EQ(x[50], y[250]);
    for (std::size_t w = 1; w < y.size(); ++w) {
        EXPECT_LE(std::abs(y[w] - y[w - 1]), 0.011) << w;
    }
    for (std::size_t w = 2; w < y.size(); ++w) {
        EXPECT_LE(std::abs(y[w] - 2. * y[w - 1] + y[w - 2]), 1e-3) << w;
    }

    // Overlap Sequences shortens each cycle by Region and still meets without a jump.
    setChoice(kCurveNetCycleParamBlendMethod, (int)CurveNetCycleBlendMethod::OverlapSequences);
    setNumber(kCurveNetCycleParamRegion, 50.);
    CurveNetSampleSet overlapped;
    cycled = cookOne(makeCurve("tx", x), &overlapped);
    ASSERT_TRUE(cycled != nullptr);
    const std::vector<double>& z = cycled->samples();
    ASSERT_EQ(301u, z.size());
    EXPECT_EQ(x[100], z[100]);
    for (std::size_t w = 1; w < z.size(); ++w) {
        EXPECT_LE(std::abs(z[w] - z[w - 1]), 0.035) << w;
    }

    // Insert Blend Region lengthens each cycle by Region.
    setChoice(kCurveNetCycleParamBlendMethod, (int)CurveNetCycleBlendMethod::InsertBlendRegion);
    setChoice(kCurveNetCycleParamShape, (int)CurveNetCycleShape::Cubic);
    CurveNetSampleSet inserted;
    cycled = cookOne(makeCurve("tx", x), &inserted);
    ASSERT_TRUE(cycled != nullptr);
    const std::vector<double>& v = cycled->samples();
    ASSERT_EQ(501u, v.size());
    EXPECT_EQ(x, std::vector<double>(v.begin(), v.begin() + 201));
    EXPECT_EQ(0., v[250]);
    EXPECT_EQ(x[50], v[300]);
}

TEST_F(CurveNetCycle, StepAccumulates)
{
    setSwitch(kCurveNetCycleParamStep, true);
    setText(kCurveNetCycleParamStepScope, "tx");
    setNumber(kCurveNetCycleParamCyclesBefore, 1.);
    setNumber(kCurveNetCycleParamCyclesAfter, 2.);
    CurveNetSampleSet out;
    cookCurves({ makeCurve("tx", ramp(11)), makeCurve("ty", ramp(11)) }, &out);
    ASSERT_EQ(2u, out.curveCount());
    const std::vector<double>& stepped = out.curve(0).samples();
    ASSERT_EQ(41u, stepped.size());
    for (std::size_t k = 0; k < stepped.size(); ++k) {
        EXPECT_EQ((double)k - 10., stepped[k]) << k;
    }
    EXPECT_EQ(-10., out.curve(0).startFrame());

    const std::vector<double>& repeated = out.curve(1).samples();
    ASSERT_EQ(41u, repeated.size());
    EXPECT_EQ(0., repeated[0]);
    EXPECT_EQ(9., repeated[9]);
    EXPECT_EQ(0., repeated[10]);
    EXPECT_EQ(10., repeated[20]);
    EXPECT_EQ(1., repeated[21]);
    EXPECT_EQ(10., repeated[40]);
}

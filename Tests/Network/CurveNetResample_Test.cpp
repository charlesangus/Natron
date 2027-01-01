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
#include "Engine/Nodes/Network/CurveNet/CurveNetResample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetResampling.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetExtend;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetResampleKind;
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

class CurveNetResample
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_RESAMPLE, getApp()->getProject());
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

TEST_F(CurveNetResample, EachMethod)
{
    const std::vector<double> halves({ 0., 0.5, 1., 1.5, 2., 2.5, 3., 3.5, 4. });

    setChoice(kCurveNetResampleParamMethod, (int)CurveNetResampleKind::SameRateNewInterval);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetResampleParamEnd, 4.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", ramp(5)), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(halves, curve->samples());
        EXPECT_EQ(24., curve->sampleRate());
        EXPECT_EQ(0., curve->startFrame());
    }

    setChoice(kCurveNetResampleParamMethod, (int)CurveNetResampleKind::NewRateSameTimeRange);
    setNumber(kCurveNetResampleParamSampleRate, 48.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", ramp(5), 24., 3.), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(halves, curve->samples());
        EXPECT_EQ(48., curve->sampleRate());
        EXPECT_EQ(3., curve->startFrame());
        EXPECT_DOUBLE_EQ(7., curve->endFrame());
    }

    setChoice(kCurveNetResampleParamMethod, (int)CurveNetResampleKind::NewRateSameIndexRange);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", ramp(5), 24., 3.), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(ramp(5), curve->samples());
        EXPECT_EQ(48., curve->sampleRate());
        EXPECT_EQ(3., curve->startFrame());
        EXPECT_DOUBLE_EQ(5., curve->endFrame());
    }

    // Frames 2 to 6 at 48 per second are steps 4 to 12 from frame 0.
    setChoice(kCurveNetResampleParamMethod, (int)CurveNetResampleKind::NewRateNewInterval);
    setChoice(kCurveNetResampleParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setNumber(kCurveNetResampleParamStart, 2.);
    setNumber(kCurveNetResampleParamEnd, 6.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", ramp(5)), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(halves, curve->samples());
        EXPECT_EQ(48., curve->sampleRate());
        EXPECT_DOUBLE_EQ(2., curve->startFrame());
        EXPECT_DOUBLE_EQ(6., curve->endFrame());
    }

    // The same samples at twice the rate cover half the time, so Constant Area doubles them to keep
    // the area over time.
    setChoice(kCurveNetResampleParamMethod, (int)CurveNetResampleKind::NewRateSameIndexRange);
    setChoice(kCurveNetResamplingParamMethod, (int)CurveNetResampleMethod::ConstantArea);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", { 1., 2., 3. }), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(std::vector<double>({ 2., 4., 6. }), curve->samples());
    }

    setNumber(kCurveNetResampleParamSampleRate, 0.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeSet({ makeCurve("tx", ramp(5)) }) }, &out, &error));
    EXPECT_NE(std::string::npos, error.find("Sample Rate")) << error;
}

TEST_F(CurveNetResample, SameRateSameRangeBitIdentical)
{
    const std::vector<double> values({ 0.1, -0.3, 7e-12, 5., 1e300, -2.5e-300, 0. });
    const CurveNetResampleKind kinds[] = { CurveNetResampleKind::SameRateNewInterval, CurveNetResampleKind::NewRateSameTimeRange };
    const CurveNetResampleMethod methods[] = {
        CurveNetResampleMethod::NoInterpolation,
        CurveNetResampleMethod::Linear,
        CurveNetResampleMethod::Cubic,
        CurveNetResampleMethod::PulsePreserve,
        CurveNetResampleMethod::ConstantArea,
    };

    setNumber(kCurveNetResampleParamSampleRate, 30.);
    for (CurveNetResampleKind kind : kinds) {
        setChoice(kCurveNetResampleParamMethod, (int)kind);
        for (CurveNetResampleMethod method : methods) {
            setChoice(kCurveNetResamplingParamMethod, (int)method);
            CurveNetSampleSet out;
            const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("tx", values, 30., 1.5), &out);
            ASSERT_TRUE(curve != nullptr);
            EXPECT_EQ(values, curve->samples()) << (int)kind << " " << (int)method;
            EXPECT_EQ(1.5, curve->startFrame());
            EXPECT_EQ(30., curve->sampleRate());
        }
    }
}

TEST_F(CurveNetResample, CycleCorrection)
{
    setNumber(kCurveNetResampleParamSampleRate, 48.);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("rz", { 350., 10. }), &out);
        ASSERT_TRUE(curve != nullptr);
        EXPECT_EQ(std::vector<double>({ 350., 180., 10. }), curve->samples());
    }

    setSwitch(kCurveNetResampleParamCorrectForCycles, true);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("rz", { 350., 10. }), &out);
        ASSERT_TRUE(curve != nullptr);
        ASSERT_EQ(3u, curve->sampleCount());
        EXPECT_EQ(350., curve->samples()[0]);
        EXPECT_NEAR(0., std::remainder(curve->samples()[1], 360.), 1e-9);
        EXPECT_EQ(10., curve->samples()[2]);
    }

    // Values that wrap several times stay in the input's own range.
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("rz", { 300., 60., 180., 300., 60. }), &out);
        ASSERT_TRUE(curve != nullptr);
        ASSERT_EQ(9u, curve->sampleCount());
        const std::vector<double> expected({ 300., 0., 60., 120., 180., 240., 300., 0., 60. });
        for (std::size_t k = 0; k < expected.size(); ++k) {
            EXPECT_NEAR(0., std::remainder(curve->samples()[k] - expected[k], 360.), 1e-9) << k;
            EXPECT_GE(curve->samples()[k], -1e-9) << k;
            EXPECT_LE(curve->samples()[k], 360. + 1e-9) << k;
        }
    }

    // Radians wrap at two pi.
    const double pi = 3.14159265358979323846;
    setNumber(kCurveNetResampleParamCycleLength, 2. * pi);
    {
        CurveNetSampleSet out;
        const CurveNetSampleSet::SampledCurve* curve = cookOne(makeCurve("rz", { 3., -3. }), &out);
        ASSERT_TRUE(curve != nullptr);
        ASSERT_EQ(3u, curve->sampleCount());
        EXPECT_NEAR(0., std::remainder(curve->samples()[1] - pi, 2. * pi), 1e-9);
    }

    setNumber(kCurveNetResampleParamCycleLength, 0.);
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cook({ makeSet({ makeCurve("rz", { 350., 10. }) }) }, &out, &error));
    EXPECT_NE(std::string::npos, error.find("Cycle Length")) << error;
}

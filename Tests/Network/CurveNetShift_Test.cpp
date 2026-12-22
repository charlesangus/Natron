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
#include "Engine/Nodes/Network/CurveNet/CurveNetShift.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::CurveNetShiftReference;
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

class CurveNetShift
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        NATRON_NAMESPACE::CreateNodeArgs args(PLUGINID_CURVE_SHIFT, getApp()->getProject());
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

TEST_F(CurveNetShift, SamplesBitIdenticalStartMoves)
{
    const std::vector<double> samples = { 0.1, 0.7, -3., 2.5, 1e-300 };
    setNumber(kCurveNetShiftParamStart, 0.5);
    setText(kCurveNetOperatorParamScope, "tx");
    CurveNetSampleSet out;
    cookCurves({ makeCurve("tx", samples, 48., 5.), makeCurve("ty", samples, 48., 5.) }, &out);
    ASSERT_EQ(2u, out.curveCount());
    EXPECT_EQ("tx", out.curve(0).name());
    EXPECT_DOUBLE_EQ(17., out.curve(0).startFrame());
    EXPECT_EQ(samples, out.curve(0).samples());
    EXPECT_EQ(48., out.curve(0).sampleRate());
    EXPECT_EQ(24., out.curve(0).fps());
    EXPECT_EQ(5., out.curve(1).startFrame());
    EXPECT_EQ(samples, out.curve(1).samples());

    // Absolute places the first sample at Start, a time from frame 0.
    setChoice(kCurveNetShiftParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setNumber(kCurveNetShiftParamStart, -1.);
    CurveNetSampleSet absolute;
    const CurveNetSampleSet::SampledCurve* moved = cookOne(makeCurve("tx", samples, 48., 5.), &absolute);
    ASSERT_TRUE(moved != nullptr);
    EXPECT_DOUBLE_EQ(-24., moved->startFrame());
    EXPECT_EQ(samples, moved->samples());
}

TEST_F(CurveNetShift, EndReference)
{
    const std::vector<double> samples(11, 1.);
    setChoice(kCurveNetShiftParamReference, (int)CurveNetShiftReference::EndPosition);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setChoice(kCurveNetShiftParamUnitValues, (int)CurveNetUnitValues::Absolute);
    setNumber(kCurveNetShiftParamEnd, 100.);
    // Start is ignored with End Position.
    setNumber(kCurveNetShiftParamStart, 7.);
    CurveNetSampleSet out;
    cookCurves({ makeCurve("tx", samples, 24., 0.), makeCurve("ty", samples, 48., 0.) }, &out);
    ASSERT_EQ(2u, out.curveCount());
    EXPECT_DOUBLE_EQ(90., out.curve(0).startFrame());
    EXPECT_DOUBLE_EQ(100., out.curve(0).endFrame());
    // Ten steps at 48 samples per second last five frames.
    EXPECT_DOUBLE_EQ(95., out.curve(1).startFrame());
    EXPECT_DOUBLE_EQ(100., out.curve(1).endFrame());
    EXPECT_EQ(samples, out.curve(1).samples());

    setChoice(kCurveNetShiftParamUnitValues, (int)CurveNetUnitValues::RelativeToStartEnd);
    setNumber(kCurveNetShiftParamEnd, -2.);
    CurveNetSampleSet relative;
    const CurveNetSampleSet::SampledCurve* moved = cookOne(makeCurve("tx", samples, 24., 3.), &relative);
    ASSERT_TRUE(moved != nullptr);
    EXPECT_DOUBLE_EQ(1., moved->startFrame());
    EXPECT_DOUBLE_EQ(11., moved->endFrame());
}

TEST_F(CurveNetShift, ScrollOffset)
{
    const std::vector<double> samples = { 4., 3., 2. };
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    setNumber(kCurveNetShiftParamScrollOffset, 3.);
    CurveNetSampleSet out;
    const CurveNetSampleSet::SampledCurve* moved = cookOne(makeCurve("tx", samples, 24., 10.), &out);
    ASSERT_TRUE(moved != nullptr);
    EXPECT_DOUBLE_EQ(13., moved->startFrame());
    EXPECT_EQ(samples, moved->samples());

    // Scroll Offset adds to what Start places.
    setNumber(kCurveNetShiftParamStart, -5.);
    CurveNetSampleSet both;
    moved = cookOne(makeCurve("tx", samples, 24., 10.), &both);
    ASSERT_TRUE(moved != nullptr);
    EXPECT_DOUBLE_EQ(8., moved->startFrame());

    // Six samples at 48 samples per second are three frames.
    setNumber(kCurveNetShiftParamStart, 0.);
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Samples);
    setNumber(kCurveNetShiftParamScrollOffset, 6.);
    CurveNetSampleSet samplesUnits;
    moved = cookOne(makeCurve("tx", samples, 48., 10.), &samplesUnits);
    ASSERT_TRUE(moved != nullptr);
    EXPECT_DOUBLE_EQ(13., moved->startFrame());
}

TEST_F(CurveNetShift, ReferenceInputInterval)
{
    // Shown, the reference port takes input 1.
    ASSERT_TRUE(effect->showPort(kCurveNetShiftParamReferenceInput));
    setChoice(kCurveNetOperatorParamUnits, (int)CurveNetUnits::Frames);
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", { 1., 2., 3. }, 24., 50.) });
    const CurveNetSampleSetConstPtr reference = makeSet({ makeCurve("a", std::vector<double>(5, 0.), 24., 10.),
                                                          makeCurve("b", std::vector<double>(3, 0.), 24., 20.) });
    std::string error;
    CurveNetSampleSet out;
    ASSERT_TRUE(cook({ input, reference }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    EXPECT_DOUBLE_EQ(10., out.curve(0).startFrame());

    // The reference interval ends at frame 22, the last sample of b.
    setChoice(kCurveNetShiftParamReference, (int)CurveNetShiftReference::EndPosition);
    CurveNetSampleSet byEnd;
    ASSERT_TRUE(cook({ input, reference }, &byEnd, &error)) << error;
    ASSERT_EQ(1u, byEnd.curveCount());
    EXPECT_DOUBLE_EQ(22., byEnd.curve(0).endFrame());

    // An empty reference leaves each curve's own interval.
    CurveNetSampleSet unreferenced;
    ASSERT_TRUE(cook({ input, std::make_shared<const CurveNetSampleSet>() }, &unreferenced, &error)) << error;
    ASSERT_EQ(1u, unreferenced.curveCount());
    EXPECT_DOUBLE_EQ(50., unreferenced.curve(0).startFrame());
}

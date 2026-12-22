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

#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMath.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWrangle.h"
#include "Engine/Project.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CreateNodeArgs;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetNode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::KnobButton;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobInt;
using NATRON_NAMESPACE::NodePtr;

class CurveNetWrangle
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_WRANGLE; }

    void pressCreateParameters()
    {
        KnobButton* button = dynamic_cast<KnobButton*>(effect->getKnobByName(kCurveNetWrangleParamCreateParameters).get());
        ASSERT_TRUE(button != nullptr);
        EXPECT_TRUE(button->trigger());
    }
};

// The kernel's V is single precision: samples a float holds exactly match Math bitwise, the others round to
// the float product and lie within float rounding of Math.
TEST_F(CurveNetWrangle, VTimesTwoEqualsMathMultiplyBitwise)
{
    const std::vector<double> samples = { 0.15625, -0., -3.75, 65536.5, (double)(1.f / 3.f), 1e-30f, -7., 0.1, 1. / 3., 1e-300 };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", samples, 48., 3.), makeCurve("ty", samples) });

    setText(kCurveNetWrangleParamSnippet, "@V *= 2;");
    CurveNetSampleSet wrangled;
    cookOk({ input }, &wrangled);

    CreateNodeArgs args(PLUGINID_CURVE_MATH, getApp()->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    const NodePtr mathNode = getApp()->createNode(args);
    ASSERT_TRUE(mathNode != nullptr);
    CurveNetNode* math = dynamic_cast<CurveNetNode*>(mathNode->getEffectInstance().get());
    ASSERT_TRUE(math != nullptr);
    KnobDouble* multiply = dynamic_cast<KnobDouble*>(math->getAttributeKnob(kCurveNetMathParamMultiply).get());
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValue(2.);
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(math->resolveCookSettings(&settings, &error)) << error;
    CurveNetSampleSet multiplied;
    ASSERT_TRUE(math->cook(CurveNetCookContext(settings, { input }), &multiplied, &error)) << error;

    ASSERT_EQ(namesOf(multiplied), namesOf(wrangled));
    for (std::size_t c = 0; c < wrangled.curveCount(); ++c) {
        const std::vector<double>& expected = multiplied.curve(c).samples();
        const std::vector<double>& actual = wrangled.curve(c).samples();
        ASSERT_EQ(expected.size(), actual.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if (double(float(samples[i])) == samples[i]) {
                EXPECT_EQ(0, std::memcmp(&expected[i], &actual[i], sizeof(double))) << c << " " << i;
            } else {
                EXPECT_EQ(float(samples[i]) * 2.f, float(actual[i])) << c << " " << i;
                EXPECT_NE(expected[i], actual[i]) << c << " " << i;
                EXPECT_LE(std::abs(expected[i] - actual[i]), std::abs(expected[i]) * FLT_EPSILON + FLT_MIN) << c << " " << i;
            }
        }
        EXPECT_EQ(multiplied.curve(c).sampleRate(), wrangled.curve(c).sampleRate());
        EXPECT_EQ(multiplied.curve(c).startFrame(), wrangled.curve(c).startFrame());
    }
}

TEST_F(CurveNetWrangle, CompileErrorReported)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", { 1., 2. }) });

    setText(kCurveNetWrangleParamSnippet, "@V *= 2;\n@V = ;");
    std::string error = cookError({ input });
    EXPECT_EQ(0u, error.find("line 2, column ")) << error;

    setText(kCurveNetWrangleParamSnippet, "@P = 1;");
    error = cookError({ input });
    EXPECT_EQ(0u, error.find("line 1, column ")) << error;
    EXPECT_NE(std::string::npos, error.find("no attribute 'P'")) << error;

    setText(kCurveNetWrangleParamSnippet, "@V = chf(\"missing\");");
    error = cookError({ input });
    EXPECT_EQ(0u, error.find("line 1, column ")) << error;
    EXPECT_NE(std::string::npos, error.find("missing")) << error;

    setText(kCurveNetWrangleParamSnippet, "  \n");
    CurveNetSampleSet out;
    cookOk({ input }, &out);
    ASSERT_EQ(1u, out.curveCount());
    EXPECT_EQ(std::vector<double>({ 1., 2. }), out.curve(0).samples());
}

TEST_F(CurveNetWrangle, CreateParametersAddsKnobs)
{
    setText(kCurveNetWrangleParamSnippet, "@V = @V * chf(\"gain\") + chi(\"lift\");");
    pressCreateParameters();

    KnobDouble* gain = dynamic_cast<KnobDouble*>(effect->getKnobByName("gain").get());
    ASSERT_TRUE(gain != nullptr);
    EXPECT_TRUE(gain->isUserKnob());
    KnobInt* lift = dynamic_cast<KnobInt*>(effect->getKnobByName("lift").get());
    ASSERT_TRUE(lift != nullptr);
    EXPECT_TRUE(lift->isUserKnob());

    NATRON_NAMESPACE::CurveNetWrangle* wrangle = dynamic_cast<NATRON_NAMESPACE::CurveNetWrangle*>(effect);
    ASSERT_TRUE(wrangle != nullptr);
    EXPECT_TRUE(wrangle->createParameters().empty());

    gain->setValue(3.);
    lift->setValue(2);
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("tx", { 1., -0.5, 4. }) }) }, &out);
    ASSERT_EQ(1u, out.curveCount());
    EXPECT_EQ(std::vector<double>({ 5., 0.5, 14. }), out.curve(0).samples());
}

TEST_F(CurveNetWrangle, ScopeLimitsCurves)
{
    setText(kCurveNetWrangleParamSnippet, "@V += 1;");
    setText(kCurveNetOperatorParamScope, "t?");
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("tx", { 1., 2. }), makeCurve("rx", { 1., 2. }), makeCurve("ty", { 0.5 }) }) }, &out);

    ASSERT_EQ((std::vector<std::string> { "tx", "rx", "ty" }), namesOf(out));
    EXPECT_EQ(std::vector<double>({ 2., 3. }), out.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 1., 2. }), out.curve(1).samples());
    EXPECT_EQ(std::vector<double>({ 1.5 }), out.curve(2).samples());
}

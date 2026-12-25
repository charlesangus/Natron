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

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExpression.h"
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
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodePtr;

class CurveNetExpression
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_EXPRESSION; }

    void setExpression(int number,
                       const std::string& text)
    {
        setText(kCurveNetExpressionParamExpressionPrefix + std::to_string(number), text);
    }
};

TEST_F(CurveNetExpression, RoundRobin)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1. }), makeCurve("b", { 1. }), makeCurve("skip", { 1. }),
                                                      makeCurve("c", { 1. }), makeCurve("d", { 1. }), makeCurve("e", { 1. }),
                                                      makeCurve("f", { 1. }), makeCurve("g", { 1. }) });
    setText(kCurveNetOperatorParamScope, "?");
    setExpression(1, "@V + 10");
    setExpression(2, "@V + 20");
    setExpression(3, "@V + 30");

    // The defaults: one expression for every curve.
    CurveNetSampleSet single;
    cookOk({ input }, &single);
    ASSERT_EQ(namesOf(*input), namesOf(single));
    for (std::size_t c = 0; c < single.curveCount(); ++c) {
        EXPECT_EQ(single.curve(c).name() == "skip" ? 1. : 11., single.curve(c).samples()[0]) << single.curve(c).name();
    }

    setInt(kCurveNetExpressionParamExpressionCount, 3);
    CurveNetSampleSet three;
    cookOk({ input }, &three);
    // Scoped curves a b c d e f g take 1 2 3 1 2 3 1; skip is not counted.
    const std::vector<double> expectedThree = { 11., 21., 1., 31., 11., 21., 31., 11. };
    ASSERT_EQ(expectedThree.size(), three.curveCount());
    for (std::size_t c = 0; c < expectedThree.size(); ++c) {
        EXPECT_EQ(expectedThree[c], three.curve(c).samples()[0]) << three.curve(c).name();
    }

    setInt(kCurveNetExpressionParamCurvesPerExpression, 2);
    setInt(kCurveNetExpressionParamExpressionCount, 2);
    CurveNetSampleSet paired;
    cookOk({ input }, &paired);
    // Two curves per expression over two expressions: 1 1 2 2 1 1 2.
    const std::vector<double> expectedPaired = { 11., 11., 1., 21., 21., 11., 11., 21. };
    ASSERT_EQ(expectedPaired.size(), paired.curveCount());
    for (std::size_t c = 0; c < expectedPaired.size(); ++c) {
        EXPECT_EQ(expectedPaired[c], paired.curve(c).samples()[0]) << paired.curve(c).name();
    }
}

TEST_F(CurveNetExpression, MatchesWrangle)
{
    const std::string expression = "@V * 2 + @opinput1_V - @Time + curveSample(0, curveName(), @I + 1) * 0.25";
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", { 0.5, -1.25, 3., 8.5 }, 24., 2.), makeCurve("ty", { 4., 2. }, 48.) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("tx", { 1., 3., 5., 7., 9., 11. }) });
    setExpression(1, expression);
    CurveNetSampleSet expressed;
    cookOk({ input, second }, &expressed);

    CreateNodeArgs args(PLUGINID_CURVE_WRANGLE, getApp()->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    const NodePtr wrangleNode = getApp()->createNode(args);
    ASSERT_TRUE(wrangleNode != nullptr);
    CurveNetNode* wrangle = dynamic_cast<CurveNetNode*>(wrangleNode->getEffectInstance().get());
    ASSERT_TRUE(wrangle != nullptr);
    KnobString* snippet = dynamic_cast<KnobString*>(wrangle->getAttributeKnob(kCurveNetWrangleParamSnippet).get());
    ASSERT_TRUE(snippet != nullptr);
    snippet->setValue("@V = " + expression + ";");
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(wrangle->resolveCookSettings(&settings, &error)) << error;
    CurveNetSampleSet wrangled;
    ASSERT_TRUE(wrangle->cook(CurveNetCookContext(settings, { input, second }), &wrangled, &error)) << error;

    ASSERT_EQ(namesOf(wrangled), namesOf(expressed));
    for (std::size_t c = 0; c < wrangled.curveCount(); ++c) {
        const std::vector<double>& expected = wrangled.curve(c).samples();
        const std::vector<double>& actual = expressed.curve(c).samples();
        ASSERT_EQ(expected.size(), actual.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(0, std::memcmp(&expected[i], &actual[i], sizeof(double))) << c << " " << i;
        }
    }
    EXPECT_NE(input->curve(0).samples(), expressed.curve(0).samples());
}

TEST_F(CurveNetExpression, BadExpressionErrorNamesIndex)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1. }), makeCurve("b", { 1. }) });
    setInt(kCurveNetExpressionParamExpressionCount, 2);
    setExpression(2, "@V + @P");
    std::string error = cookError({ input });
    EXPECT_EQ(0u, error.find("expression 2: line 1, column ")) << error;
    EXPECT_NE(std::string::npos, error.find("no attribute 'P'")) << error;

    // Columns count from the start of the expression, not of the snippet it is wrapped in.
    setExpression(2, "@V + +");
    error = cookError({ input });
    EXPECT_EQ(0u, error.find("expression 2: line ")) << error;

    // Only the expressions in use are compiled.
    setInt(kCurveNetExpressionParamExpressionCount, 1);
    CurveNetSampleSet out;
    cookOk({ input }, &out);
    ASSERT_EQ(2u, out.curveCount());
    EXPECT_EQ(std::vector<double>({ 1. }), out.curve(1).samples());
}

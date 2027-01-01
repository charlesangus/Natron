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

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/Nodes/Network/CurveNet/CurveNetMath.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetMathCombine;
using NATRON_NAMESPACE::CurveNetMathMatchBy;
using NATRON_NAMESPACE::CurveNetMathMatchFailure;
using NATRON_NAMESPACE::CurveNetMathOp;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;

class CurveNetMath
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_MATH; }
};

TEST_F(CurveNetMath, MultiplyByTwoExact)
{
    const std::vector<double> samples = { 0.1, -0., 1e-310, -3.75, 1e300, 1. / 3. };
    setNumber(kCurveNetMathParamMultiply, 2.);
    setText(kCurveNetOperatorParamScope, "tx");
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("tx", samples, 48., 3.), makeCurve("ty", samples) }) }, &out);
    ASSERT_EQ((std::vector<std::string> { "tx", "ty" }), namesOf(out));
    ASSERT_EQ(samples.size(), out.curve(0).samples().size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double expected = samples[i] * 2.;
        EXPECT_EQ(0, std::memcmp(&expected, &out.curve(0).samples()[i], sizeof(double))) << i;
    }
    EXPECT_EQ(48., out.curve(0).sampleRate());
    EXPECT_EQ(3., out.curve(0).startFrame());
    EXPECT_EQ(samples, out.curve(1).samples());
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetMath, CombineInputsByName)
{
    const CurveNetSampleSetConstPtr first = makeSet({ makeCurve("tx", { 1., 2. }), makeCurve("ty", { 3., 4. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("ty", { 10., 20. }), makeCurve("tx", { 100., 200. }) });

    CurveNetSampleSet off;
    cookOk({ first, second }, &off);
    EXPECT_EQ((std::vector<double> { 1., 2. }), off.curve(0).samples());

    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Add);
    CurveNetSampleSet added;
    cookOk({ first, second }, &added);
    ASSERT_EQ((std::vector<std::string> { "tx", "ty" }), namesOf(added));
    EXPECT_EQ((std::vector<double> { 101., 202. }), added.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 13., 24. }), added.curve(1).samples());

    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Subtract);
    setChoice(kCurveNetMathParamPostOp, (int)CurveNetMathOp::Negate);
    CurveNetSampleSet subtracted;
    cookOk({ first, second }, &subtracted);
    EXPECT_EQ((std::vector<double> { 99., 198. }), subtracted.curve(0).samples());

    // A third input shown through in2 joins the average.
    setChoice(kCurveNetMathParamPostOp, (int)CurveNetMathOp::Off);
    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Average);
    showPort("in2");
    CurveNetSampleSet averaged;
    cookOk({ first, second, makeSet({ makeCurve("tx", { 9., 7. }), makeCurve("ty", { 2., 3. }) }) }, &averaged);
    EXPECT_EQ((std::vector<double> { 110. / 3., 209. / 3. }), averaged.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 5., 9. }), averaged.curve(1).samples());
}

TEST_F(CurveNetMath, CombineCurvesLength)
{
    setChoice(kCurveNetMathParamCombineCurves, (int)CurveNetMathCombine::Length);
    setText(kCurveNetOperatorParamScope, "a b");
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("keep", { 8., 8. }), makeCurve("a", { 3., 0. }), makeCurve("b", { 4., -2. }) }) }, &out);
    ASSERT_EQ((std::vector<std::string> { "keep", "a" }), namesOf(out));
    EXPECT_EQ((std::vector<double> { 8., 8. }), out.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 5., 2. }), out.curve(1).samples());

    // Pre Op comes before the combination.
    setChoice(kCurveNetMathParamCombineCurves, (int)CurveNetMathCombine::Add);
    setChoice(kCurveNetMathParamPreOp, (int)CurveNetMathOp::Square);
    CurveNetSampleSet squared;
    cookOk({ makeSet({ makeCurve("a", { 3., 0. }), makeCurve("b", { 4., -2. }) }) }, &squared);
    ASSERT_EQ(1u, squared.curveCount());
    EXPECT_EQ((std::vector<double> { 25., 4. }), squared.curve(0).samples());
}

TEST_F(CurveNetMath, RangeMapping)
{
    setNumber(kCurveNetMathParamFromRange, 0., 0);
    setNumber(kCurveNetMathParamFromRange, 10., 1);
    setNumber(kCurveNetMathParamToRange, 100., 0);
    setNumber(kCurveNetMathParamToRange, 200., 1);
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("a", { 5., -10., 10. }) }) }, &out);
    ASSERT_EQ(1u, out.curveCount());
    EXPECT_DOUBLE_EQ(150., out.curve(0).samples()[0]);
    EXPECT_DOUBLE_EQ(0., out.curve(0).samples()[1]);
    EXPECT_DOUBLE_EQ(200., out.curve(0).samples()[2]);

    // Pre Add, Multiply and Post Add come before the mapping.
    setNumber(kCurveNetMathParamPreAdd, 1.);
    setNumber(kCurveNetMathParamMultiply, 2.);
    setNumber(kCurveNetMathParamPostAdd, -2.);
    CurveNetSampleSet scaled;
    cookOk({ makeSet({ makeCurve("a", { 5. }) }) }, &scaled);
    EXPECT_DOUBLE_EQ(200., scaled.curve(0).samples()[0]);

    setNumber(kCurveNetMathParamFromRange, 10., 0);
    const std::string error = cookError({ makeSet({ makeCurve("a", { 5. }) }) });
    EXPECT_NE(std::string::npos, error.find("From Range")) << error;
}

TEST_F(CurveNetMath, MatchFailureModes)
{
    const CurveNetSampleSetConstPtr first = makeSet({ makeCurve("tx", { 1. }), makeCurve("ty", { 2. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("tx", { 10. }) });
    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Add);

    const std::string error = cookError({ first, second });
    EXPECT_NE(std::string::npos, error.find("in1")) << error;
    EXPECT_NE(std::string::npos, error.find("ty")) << error;

    setChoice(kCurveNetMathParamMatchFailure, (int)CurveNetMathMatchFailure::Warning);
    CurveNetSampleSet warned;
    cookOk({ first, second }, &warned);
    ASSERT_EQ(2u, warned.curveCount());
    EXPECT_EQ((std::vector<double> { 11. }), warned.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 2. }), warned.curve(1).samples());
    EXPECT_EQ(1u, warnings.size());

    setChoice(kCurveNetMathParamMatchFailure, (int)CurveNetMathMatchFailure::Ignore);
    CurveNetSampleSet ignored;
    cookOk({ first, second }, &ignored);
    EXPECT_EQ(2u, ignored.curveCount());
    EXPECT_TRUE(warnings.empty());

    // By number, the shorter input repeats its curves; the output follows the longest input.
    setChoice(kCurveNetMathParamMatchBy, (int)CurveNetMathMatchBy::CurveNumber);
    setChoice(kCurveNetMathParamMatchFailure, (int)CurveNetMathMatchFailure::Warning);
    CurveNetSampleSet numbered;
    cookOk({ second, makeSet({ makeCurve("a", { 1. }), makeCurve("b", { 2. }), makeCurve("c", { 3. }) }) }, &numbered);
    ASSERT_EQ((std::vector<std::string> { "tx", "b", "c" }), namesOf(numbered));
    EXPECT_EQ((std::vector<double> { 11. }), numbered.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 12. }), numbered.curve(1).samples());
    EXPECT_EQ((std::vector<double> { 13. }), numbered.curve(2).samples());
    EXPECT_EQ(1u, warnings.size());
}

TEST_F(CurveNetMath, DivideByZeroWarns)
{
    CurveNetDescription numerator = makeCurve("a", { 1., 2., 0. });
    numerator.defaultValue = 7.;
    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Divide);
    CurveNetSampleSet out;
    cookOk({ makeSet({ numerator }), makeSet({ makeCurve("a", { 0., 4., 0. }) }) }, &out);
    ASSERT_EQ(1u, out.curveCount());
    EXPECT_EQ((std::vector<double> { 7., 0.5, 7. }), out.curve(0).samples());
    ASSERT_EQ(1u, warnings.size());
    EXPECT_NE(std::string::npos, warnings[0].find("a")) << warnings[0];

    setChoice(kCurveNetMathParamCombineInputs, (int)CurveNetMathCombine::Off);
    setChoice(kCurveNetMathParamPreOp, (int)CurveNetMathOp::Root);
    CurveNetSampleSet root;
    cookOk({ makeSet({ makeCurve("a", { 4., -1. }) }) }, &root);
    EXPECT_EQ((std::vector<double> { 2., 0. }), root.curve(0).samples());
    EXPECT_EQ(1u, warnings.size());
}

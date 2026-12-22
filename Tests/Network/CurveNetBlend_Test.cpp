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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/Nodes/Network/CurveNet/CurveNetBlend.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetBlendMethod;
using NATRON_NAMESPACE::CurveNetBlendRotation;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;

class CurveNetBlend
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_BLEND; }

    // A rotation triple named <prefix>rx, <prefix>ry, <prefix>rz.
    static std::vector<NATRON_NAMESPACE::CurveNetDescription> rotation(const std::string& prefix,
                                                                       const std::vector<double>& x,
                                                                       const std::vector<double>& y,
                                                                       const std::vector<double>& z)
    {
        return { makeCurve(prefix + "rx", x), makeCurve(prefix + "ry", y), makeCurve(prefix + "rz", z) };
    }

    static void expectNear(const std::vector<double>& expected,
                           const std::vector<double>& actual,
                           const std::string& what)
    {
        ASSERT_EQ(expected.size(), actual.size()) << what;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_NEAR(expected[i], actual[i], 1e-9) << what << " sample " << i;
        }
    }
};

TEST_F(CurveNetBlend, ProportionalNormalises)
{
    const CurveNetSampleSetConstPtr weights = makeSet({ makeCurve("w1", { 1., 0., 0., 2. }), makeCurve("w2", { 3., 0., 1., 2. }) });
    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", { 0., 5., 0., 10. }), makeCurve("ty", { 7., 7., 7., 7. }) });
    const CurveNetSampleSetConstPtr source = makeSet({ makeCurve("tx", { 8., 9., 4., 20. }), makeCurve("ty", { 1., 1., 1., 1. }) });
    setText(kCurveNetOperatorParamScope, "tx");

    CurveNetSampleSet out;
    cookOk({ weights, base, source }, &out);
    ASSERT_EQ((std::vector<std::string> { "tx", "ty" }), namesOf(out));
    // 1:3 gives a quarter of the base, weights summing to 0 give the base, and 2:2 the mean.
    expectNear({ 6., 5., 4., 15. }, out.curve(0).samples(), "tx");
    EXPECT_EQ((std::vector<double> { 7., 7., 7., 7. }), out.curve(1).samples());

    setText(kCurveNetOperatorParamScope, "*");
    CurveNetSampleSet scaled;
    cookOk({ makeSet({ makeCurve("w1", { 0.5 }), makeCurve("w2", { 0.5 }) }), base, source }, &scaled);
    ASSERT_EQ(2u, scaled.curveCount());
    expectNear({ 4. }, scaled.curve(0).samples(), "tx scaled");
    expectNear({ 4. }, scaled.curve(1).samples(), "ty scaled");
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetBlend, DifferenceFromBase)
{
    setChoice(kCurveNetBlendParamMethod, (int)CurveNetBlendMethod::Difference);
    showPort("in3");
    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", { 10., 10., 10., 10. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("tx", { 20., 20., 20., 20. }) });
    const CurveNetSampleSetConstPtr third = makeSet({ makeCurve("tx", { 6., 6., 6., 6. }) });
    const CurveNetSampleSetConstPtr weights = makeSet({ makeCurve("w1", { 5., 5., 5., 5. }),
                                                        makeCurve("w2", { 0., 1., 0.5, 2. }),
                                                        makeCurve("w3", { 0., 0., 1., -1. }) });

    CurveNetSampleSet out;
    cookOk({ weights, base, second, third }, &out);
    // The base's own weight has no effect; each other source adds its difference times its weight.
    expectNear({ 10., 20., 11., 34. }, out.curve(0).samples(), "tx");

    setSwitch(kCurveNetBlendParamOmitFirstWeight, true);
    CurveNetSampleSet omitted;
    cookOk({ makeSet({ makeCurve("w2", { 0., 1., 0.5, 2. }), makeCurve("w3", { 0., 0., 1., -1. }) }), base, second, third }, &omitted);
    expectNear({ 10., 20., 11., 34. }, omitted.curve(0).samples(), "tx omitted");

    setChoice(kCurveNetBlendParamMethod, (int)CurveNetBlendMethod::Proportional);
    CurveNetSampleSet proportional;
    cookOk({ makeSet({ makeCurve("w1", { 1. }), makeCurve("w2", { 1. }) }), base, second, third }, &proportional);
    // Omit First Weight Curve is for Difference only.
    expectNear({ 15. }, proportional.curve(0).samples(), "tx proportional");
}

TEST_F(CurveNetBlend, ShortestPathNoFlip)
{
    const CurveNetSampleSetConstPtr weights = makeSet({ makeCurve("w1", { 1., 1., 1. }), makeCurve("w2", { 1., 1., 1. }) });
    std::vector<NATRON_NAMESPACE::CurveNetDescription> baseCurves = rotation("a_", { 0., 0., 0. }, { 0., 0., 0. }, { 170., 175., 178. });
    std::vector<NATRON_NAMESPACE::CurveNetDescription> sourceCurves = rotation("a_", { 0., 0., 0. }, { 0., 0., 0. }, { -160., -165., -170. });
    for (NATRON_NAMESPACE::CurveNetDescription& curve : rotation("b_", { 0., 0., 0. }, { 0., 0., 0. }, { 170., 180., 190. })) {
        baseCurves.push_back(curve);
        sourceCurves.push_back(curve);
    }
    const CurveNetSampleSetConstPtr base = makeSet(baseCurves);
    const CurveNetSampleSetConstPtr source = makeSet(sourceCurves);

    CurveNetSampleSet euler;
    cookOk({ weights, base, source }, &euler);
    // Angle by angle, 170 and -160 average to 5: the long way round.
    expectNear({ 5., 5., 4. }, euler.curve(2).samples(), "a_rz euler");

    for (int choice : { (int)CurveNetBlendRotation::ShortestPathLinear, (int)CurveNetBlendRotation::ShortestPathFastLinear }) {
        setChoice(kCurveNetBlendParamRotationBlending, choice);
        CurveNetSampleSet out;
        cookOk({ weights, base, source }, &out);
        ASSERT_EQ((std::vector<std::string> { "a_rx", "a_ry", "a_rz", "b_rx", "b_ry", "b_rz" }), namesOf(out));
        const std::string what = "choice " + std::to_string(choice);
        // 170 and 200 meet at 185, the first sample within (-180, 180] and the rest kept near it.
        expectNear({ -175., -175., -176. }, out.curve(2).samples(), what + " a_rz");
        expectNear({ 0., 0., 0. }, out.curve(0).samples(), what + " a_rx");
        expectNear({ 0., 0., 0. }, out.curve(1).samples(), what + " a_ry");
        // A curve passing 180 keeps going instead of jumping to -170.
        expectNear({ 170., 180., 190. }, out.curve(5).samples(), what + " b_rz");
        expectNear({ 0., 0., 0. }, out.curve(3).samples(), what + " b_rx");
    }
}

TEST_F(CurveNetBlend, RotationHintPicksBranch)
{
    setChoice(kCurveNetBlendParamRotationBlending, (int)CurveNetBlendRotation::ShortestPathLinear);
    const CurveNetSampleSetConstPtr weights = makeSet({ makeCurve("w1", { 1., 1. }), makeCurve("w2", { 0., 0. }) });
    const CurveNetSampleSetConstPtr base = makeSet(rotation("", { 0., 0. }, { 0., 0. }, { 10., 20. }));
    const CurveNetSampleSetConstPtr source = makeSet(rotation("", { 0., 0. }, { 0., 0. }, { 0., 0. }));

    CurveNetSampleSet plain;
    cookOk({ weights, base, source }, &plain);
    ASSERT_EQ((std::vector<std::string> { "rx", "ry", "rz" }), namesOf(plain));
    expectNear({ 10., 20. }, plain.curve(2).samples(), "rz without hint");

    setSwitch(kCurveNetBlendParamUseRotationHint, true);
    setNumber(kCurveNetBlendParamRotationHint, 360., 2);
    CurveNetSampleSet turned;
    cookOk({ weights, base, source }, &turned);
    expectNear({ 370., 380. }, turned.curve(2).samples(), "rz near a whole turn");

    // (0, 0, 10) is also (180, 180, 190): a hint near the second picks it, and the rest follow.
    setNumber(kCurveNetBlendParamRotationHint, 170., 0);
    setNumber(kCurveNetBlendParamRotationHint, 170., 1);
    setNumber(kCurveNetBlendParamRotationHint, 170., 2);
    CurveNetSampleSet mirrored;
    cookOk({ weights, base, source }, &mirrored);
    expectNear({ 180., 180. }, mirrored.curve(0).samples(), "rx mirrored");
    expectNear({ 180., 180. }, mirrored.curve(1).samples(), "ry mirrored");
    expectNear({ 190., 200. }, mirrored.curve(2).samples(), "rz mirrored");
}

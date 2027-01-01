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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSwitch.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;

class CurveNetSwitch
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_SWITCH; }
};

TEST_F(CurveNetSwitch, IndexPicksInputBitIdentical)
{
    const std::vector<double> samples = { 0.1, 1e-310, -7.25, 3e300 };
    const CurveNetSampleSetConstPtr a = makeSet({ makeCurve("a", { 1. }) });
    const CurveNetSampleSetConstPtr b = makeSet({ makeCurve("b", samples, 30., -2.), makeCurve("b2", { 5. }) });
    const CurveNetSampleSetConstPtr c = makeSet({ makeCurve("c", { 3. }) });
    const CurveNetSampleSetConstPtr d = makeSet({ makeCurve("d", { 4. }) });

    CurveNetSampleSet first;
    cookOk({ a, b }, &first);
    EXPECT_EQ(std::vector<std::string> { "a" }, namesOf(first));
    EXPECT_TRUE(warnings.empty());

    setInt(kCurveNetSwitchParamIndex, 1);
    CurveNetSampleSet second;
    cookOk({ a, b }, &second);
    ASSERT_EQ((std::vector<std::string> { "b", "b2" }), namesOf(second));
    EXPECT_EQ(samples, second.curve(0).samples());
    EXPECT_EQ(30., second.curve(0).sampleRate());
    EXPECT_EQ(-2., second.curve(0).startFrame());

    // in3 is shown before in2, so it takes input number 2 and in2 takes 3.
    showPort("in3");
    showPort("in2");
    setInt(kCurveNetSwitchParamIndex, 3);
    CurveNetSampleSet third;
    cookOk({ a, b, d, c }, &third);
    EXPECT_EQ(std::vector<std::string> { "d" }, namesOf(third));

    setInt(kCurveNetSwitchParamIndex, 9);
    CurveNetSampleSet clamped;
    cookOk({ a, b, d, c }, &clamped);
    EXPECT_EQ(std::vector<std::string> { "d" }, namesOf(clamped));
    EXPECT_EQ(1u, warnings.size());

    setInt(kCurveNetSwitchParamIndex, -3);
    CurveNetSampleSet below;
    cookOk({ a, b, d, c }, &below);
    EXPECT_EQ(std::vector<std::string> { "a" }, namesOf(below));
    EXPECT_EQ(1u, warnings.size());

    setInt(kCurveNetSwitchParamIndex, 1);
    CurveNetSampleSet unconnected;
    cookOk({ a, nullptr, d, c }, &unconnected);
    EXPECT_EQ(0u, unconnected.curveCount());
}

TEST_F(CurveNetSwitch, FirstInputIsIndex)
{
    const CurveNetSampleSetConstPtr b = makeSet({ makeCurve("b", { 2. }) });
    const CurveNetSampleSetConstPtr c = makeSet({ makeCurve("c", { 3. }) });
    setSwitch(kCurveNetSwitchParamFirstInputIsIndex, true);
    setInt(kCurveNetSwitchParamIndex, 0);
    showPort("in2");

    // The index curve is 1.7 at frame 1, which rounds down to 1 and picks in2.
    CurveNetSampleSet picked;
    cookOk({ makeSet({ makeCurve("index", { 0., 1.7, 1.7 }) }), b, c }, &picked);
    EXPECT_EQ(std::vector<std::string> { "c" }, namesOf(picked));
    EXPECT_TRUE(warnings.empty());

    CurveNetSampleSet zero;
    cookOk({ makeSet({ makeCurve("index", { 0.9, 0.9 }) }), b, c }, &zero);
    EXPECT_EQ(std::vector<std::string> { "b" }, namesOf(zero));

    CurveNetSampleSet noIndex;
    cookOk({ makeSet({}), b, c }, &noIndex);
    EXPECT_EQ(std::vector<std::string> { "b" }, namesOf(noIndex));
    EXPECT_EQ(1u, warnings.size());
}

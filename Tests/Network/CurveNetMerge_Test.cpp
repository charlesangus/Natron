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

#include "Engine/Nodes/Network/CurveNet/CurveNetAlign.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMerge.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetAlign;
using NATRON_NAMESPACE::CurveNetMergeDuplicates;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;

class CurveNetMerge
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_MERGE; }
};

TEST_F(CurveNetMerge, UniqueNames)
{
    const std::vector<double> samples = { 0.3, -2.5, 1e-300 };
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("tx", { 1., 1., 1. }), makeCurve("tx1", { 2., 2., 2. }) }),
             makeSet({ makeCurve("tx", samples), makeCurve("ty", { 4., 4., 4. }) }) },
           &out);
    ASSERT_EQ((std::vector<std::string> { "tx", "tx1", "tx2", "ty" }), namesOf(out));
    EXPECT_EQ(samples, out.curve(2).samples());
    EXPECT_EQ((std::vector<double> { 2., 2., 2. }), out.curve(1).samples());
}

TEST_F(CurveNetMerge, KeepFirstKeepLast)
{
    const CurveNetSampleSetConstPtr first = makeSet({ makeCurve("a", { 1., 1. }), makeCurve("b", { 2., 2. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("a", { 10., 10. }), makeCurve("c", { 30., 30. }) });

    setChoice(kCurveNetMergeParamDuplicates, (int)CurveNetMergeDuplicates::KeepFirst);
    CurveNetSampleSet keepFirst;
    cookOk({ first, second }, &keepFirst);
    ASSERT_EQ((std::vector<std::string> { "a", "b", "c" }), namesOf(keepFirst));
    EXPECT_EQ((std::vector<double> { 1., 1. }), keepFirst.curve(0).samples());

    setChoice(kCurveNetMergeParamDuplicates, (int)CurveNetMergeDuplicates::KeepLast);
    CurveNetSampleSet keepLast;
    cookOk({ first, second }, &keepLast);
    ASSERT_EQ((std::vector<std::string> { "b", "a", "c" }), namesOf(keepLast));
    EXPECT_EQ((std::vector<double> { 10., 10. }), keepLast.curve(1).samples());

    setChoice(kCurveNetMergeParamDuplicates, (int)CurveNetMergeDuplicates::OverrideExisting);
    CurveNetSampleSet overridden;
    cookOk({ first, second }, &overridden);
    ASSERT_EQ((std::vector<std::string> { "a", "b" }), namesOf(overridden));
    EXPECT_EQ((std::vector<double> { 10., 10. }), overridden.curve(0).samples());
    EXPECT_EQ((std::vector<double> { 2., 2. }), overridden.curve(1).samples());
}

TEST_F(CurveNetMerge, AlignStretch)
{
    // a covers frames 0 to 1 and b frames 10 to 14, both at 24 samples per second.
    const CurveNetSampleSetConstPtr a = makeSet({ makeCurve("a", { 0., 1. }) });
    const CurveNetSampleSetConstPtr b = makeSet({ makeCurve("b", { 0., 1., 2., 3., 4. }, 24., 10.) });

    CurveNetSampleSet extended;
    cookOk({ a, b }, &extended);
    ASSERT_EQ(2u, extended.curveCount());
    EXPECT_EQ(0., extended.curve(1).startFrame());
    EXPECT_EQ(15u, extended.curve(1).samples().size());
    EXPECT_EQ(1., extended.curve(0).samples()[7]);
    EXPECT_EQ(4., extended.curve(1).samples()[14]);

    setChoice(kCurveNetAlignParamAlign, (int)CurveNetAlign::StretchToMinMax);
    CurveNetSampleSet stretched;
    cookOk({ a, b }, &stretched);
    ASSERT_EQ(2u, stretched.curveCount());
    ASSERT_EQ(15u, stretched.curve(0).samples().size());
    ASSERT_EQ(15u, stretched.curve(1).samples().size());
    EXPECT_EQ(0., stretched.curve(0).startFrame());
    EXPECT_NEAR(0.5, stretched.curve(0).samples()[7], 1e-12);
    EXPECT_NEAR(1., stretched.curve(0).samples()[14], 1e-12);
    EXPECT_NEAR(0., stretched.curve(1).samples()[0], 1e-12);
    EXPECT_NEAR(2., stretched.curve(1).samples()[7], 1e-12);
}

TEST_F(CurveNetMerge, ThreeInputsOrder)
{
    // in3 is shown before in2, so input number 2 is in3; the output still follows the port names.
    showPort("in3");
    showPort("in2");
    CurveNetSampleSet out;
    cookOk({ makeSet({ makeCurve("a", { 1. }) }), makeSet({ makeCurve("b", { 2. }) }), makeSet({ makeCurve("d", { 4. }) }),
             makeSet({ makeCurve("c", { 3. }) }) },
           &out);
    EXPECT_EQ((std::vector<std::string> { "a", "b", "c", "d" }), namesOf(out));

    CurveNetSampleSet gap;
    cookOk({ makeSet({ makeCurve("a", { 1. }) }), nullptr, makeSet({ makeCurve("d", { 4. }) }), nullptr }, &gap);
    EXPECT_EQ((std::vector<std::string> { "a", "d" }), namesOf(gap));
}

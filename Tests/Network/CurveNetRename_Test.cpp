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

#include "Engine/Nodes/Network/CurveNet/CurveNetRename.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetSampleSet;

class CurveNetRename
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_RENAME; }
};

TEST_F(CurveNetRename, PatternRanges)
{
    const std::vector<double> samples = { 0.25, -1., 3e10 };
    const std::vector<NATRON_NAMESPACE::CurveNetDescription> curves = {
        makeCurve("tz", samples, 48., 3.),
        makeCurve("tx", { 1. }),
        makeCurve("ty", { 2. }),
        makeCurve("rx", { 4. }),
    };

    // An empty Rename To passes everything through.
    CurveNetSampleSet same;
    cookOk({ makeSet(curves) }, &same);
    EXPECT_EQ((std::vector<std::string> { "tz", "tx", "ty", "rx" }), namesOf(same));

    // The names go to the matched curves in input order, not in the order of Rename From.
    setText(kCurveNetRenameParamFrom, "t[zyx]");
    setText(kCurveNetRenameParamTo, "pos[1-3]");
    CurveNetSampleSet ranges;
    cookOk({ makeSet(curves) }, &ranges);
    ASSERT_EQ((std::vector<std::string> { "pos1", "pos2", "pos3", "rx" }), namesOf(ranges));
    EXPECT_EQ(samples, ranges.curve(0).samples());
    EXPECT_EQ(48., ranges.curve(0).sampleRate());
    EXPECT_EQ(3., ranges.curve(0).startFrame());
    EXPECT_EQ(std::vector<double> { 2. }, ranges.curve(2).samples());

    setText(kCurveNetRenameParamFrom, "*x");
    setText(kCurveNetRenameParamTo, "a[xy]");
    CurveNetSampleSet wildcard;
    cookOk({ makeSet(curves) }, &wildcard);
    EXPECT_EQ((std::vector<std::string> { "tz", "ax", "ty", "ay" }), namesOf(wildcard));

    setText(kCurveNetRenameParamTo, "a b c");
    const std::string error = cookError({ makeSet(curves) });
    EXPECT_NE(std::string::npos, error.find("matches 2 curves")) << error;

    std::vector<std::string> matched;
    std::string patternError;
    EXPECT_TRUE(NATRON_NAMESPACE::CurveNetRename::matchFrom("c[1-2] b?", { "b1", "c2", "x", "c1" }, &matched, &patternError));
    EXPECT_EQ((std::vector<std::string> { "b1", "c2", "c1" }), matched);
    EXPECT_FALSE(NATRON_NAMESPACE::CurveNetRename::matchFrom("c[1-", { "c1" }, &matched, &patternError));
}

TEST_F(CurveNetRename, DuplicateErrors)
{
    const std::vector<NATRON_NAMESPACE::CurveNetDescription> curves = { makeCurve("tx", { 1. }), makeCurve("ty", { 2. }) };

    setText(kCurveNetRenameParamFrom, "tx");
    setText(kCurveNetRenameParamTo, "ty");
    std::string error = cookError({ makeSet(curves) });
    EXPECT_NE(std::string::npos, error.find("\"ty\"")) << error;

    setText(kCurveNetRenameParamFrom, "*");
    setText(kCurveNetRenameParamTo, "a a");
    error = cookError({ makeSet(curves) });
    EXPECT_NE(std::string::npos, error.find("\"a\"")) << error;

    // Swapping two names is no clash.
    setText(kCurveNetRenameParamTo, "ty tx");
    CurveNetSampleSet swapped;
    cookOk({ makeSet(curves) }, &swapped);
    ASSERT_EQ((std::vector<std::string> { "ty", "tx" }), namesOf(swapped));
    EXPECT_EQ(std::vector<double> { 1. }, swapped.curve(0).samples());
}

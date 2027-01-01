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

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/Nodes/Network/CurveNet/CurveNetDelete.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetDeleteMode;
using NATRON_NAMESPACE::CurveNetDeleteSelect;
using NATRON_NAMESPACE::CurveNetDeleteValue;
using NATRON_NAMESPACE::CurveNetSampleSet;

class CurveNetDelete
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_DELETE; }

    std::vector<std::string> kept()
    {
        // a0 and a3 are constant and within 0 to 1, a1 and a4 partly within, a2 outside.
        CurveNetSampleSet out;
        cookOk({ makeSet({ makeCurve("a0", { 0.5, 0.5 }), makeCurve("a1", { 0.5, 2. }), makeCurve("a2", { 2., 3. }),
                           makeCurve("a3", { 1., 1. }), makeCurve("a4", { -1., 0. }) }) },
               &out);

        return namesOf(out);
    }
};

TEST_F(CurveNetDelete, EachSelectMode)
{
    typedef std::vector<std::string> Names;

    EXPECT_EQ((Names { "a0", "a1", "a2", "a3", "a4" }), kept());

    setText(kCurveNetDeleteParamCurveNames, "a1 a3");
    EXPECT_EQ((Names { "a0", "a2", "a4" }), kept());
    setChoice(kCurveNetDeleteParamDelete, (int)CurveNetDeleteMode::NonScopedCurves);
    EXPECT_EQ((Names { "a1", "a3" }), kept());

    setChoice(kCurveNetDeleteParamDelete, (int)CurveNetDeleteMode::ScopedCurves);
    setChoice(kCurveNetDeleteParamSelectCurves, (int)CurveNetDeleteSelect::ByNumbers);
    setText(kCurveNetDeleteParamCurveNumbers, "4-0:2");
    EXPECT_EQ((Names { "a1", "a3" }), kept());
    setText(kCurveNetDeleteParamCurveNumbers, "1,3");
    EXPECT_EQ((Names { "a0", "a2", "a4" }), kept());

    setChoice(kCurveNetDeleteParamSelectCurves, (int)CurveNetDeleteSelect::ByNames);
    setText(kCurveNetDeleteParamCurveNames, "*");
    setChoice(kCurveNetDeleteParamCurveValue, (int)CurveNetDeleteValue::CompletelyWithinRange);
    EXPECT_EQ((Names { "a1", "a2", "a4" }), kept());
    setChoice(kCurveNetDeleteParamCurveValue, (int)CurveNetDeleteValue::PartiallyWithinRange);
    EXPECT_EQ((Names { "a2" }), kept());
    setChoice(kCurveNetDeleteParamCurveValue, (int)CurveNetDeleteValue::CompletelyOutsideRange);
    EXPECT_EQ((Names { "a0", "a1", "a3", "a4" }), kept());
    setNumber(kCurveNetDeleteParamValueRange, 1.5, 0);
    setNumber(kCurveNetDeleteParamValueRange, 2.5, 1);
    EXPECT_EQ((Names { "a1", "a2" }), kept());

    setChoice(kCurveNetDeleteParamCurveValue, (int)CurveNetDeleteValue::Off);
    setSwitch(kCurveNetDeleteParamSelectConstant, true);
    EXPECT_EQ((Names { "a1", "a2", "a4" }), kept());

    setChoice(kCurveNetDeleteParamSelectCurves, (int)CurveNetDeleteSelect::ByNumbers);
    setText(kCurveNetDeleteParamCurveNumbers, "1-");
    (void)cookError({ makeSet({ makeCurve("a0", { 0. }) }) });
    setText(kCurveNetDeleteParamCurveNumbers, "0-4:0");
    (void)cookError({ makeSet({ makeCurve("a0", { 0. }) }) });
}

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

#include <gtest/gtest.h>

#include "KnobExpressionTestHelpers.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

using namespace KnobExpressionTestHelpers;

class KnobExpressionCallTest
    : public KnobExpressionTestBase {
protected:
    // The Python path of the function the expression of the knob's first dimension is called by.
    std::string functionPath(const NodePtr& node,
                             const std::string& knobName) const
    {
        return getApp()->getAppIDString() + "." + node->getFullyQualifiedName() + "." + knobName + ".expression0";
    }
};

// Each frame evaluates the function the expression defined, called directly; a rename of the
// node the expression belongs to defines it again under the new name.
TEST_F(KnobExpressionCallTest, EvaluatesAcrossFramesAndARename)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    KnobDoubleBasePtr mix = doubleKnob(holder, "mix");
    ASSERT_TRUE(offset != nullptr);
    ASSERT_TRUE(mix != nullptr);
    mix->setValue(0.5, ViewSpec::all(), 0);
    ASSERT_NO_THROW(offset->setExpression(0, "frame * 2 + thisNode.mix.get()", false, true));

    const U64 scriptsBefore = KnobHelper::getExpressionScriptsRunCount();
    const double frames[] = { 1., 2.5, 10. };
    for (double frame : frames) {
        EXPECT_DOUBLE_EQ(frame * 2 + 0.5, readAt(offset, frame));
    }
    EXPECT_EQ(0u, KnobHelper::getExpressionScriptsRunCount() - scriptsBefore);

    ASSERT_NO_THROW(holder->setScriptName("RenamedHolder"));
    ASSERT_EQ(std::string("RenamedHolder"), holder->getScriptName_mt_safe());
    // Frames not read before, so no result kept from the old name can answer.
    const double framesAfterRename[] = { 3., 4.5, 20. };
    for (double frame : framesAfterRename) {
        EXPECT_DOUBLE_EQ(frame * 2 + 0.5, readAt(offset, frame));
    }
    std::string error;
    EXPECT_TRUE(offset->isExpressionValid(0, &error)) << error;
    EXPECT_EQ(0u, KnobHelper::getExpressionScriptsRunCount() - scriptsBefore);
}

TEST_F(KnobExpressionCallTest, ClearedExpressionFunctionIsNotCalled)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    ASSERT_TRUE(offset != nullptr);

    run("calls_seen = []\n");
    ASSERT_NO_THROW(offset->setExpression(0, "calls_seen.append(frame) or frame", false, true));
    EXPECT_DOUBLE_EQ(5., readAt(offset, 5.));
    run("assert len(calls_seen) > 0\n");

    offset->clearExpression(0, true);
    EXPECT_TRUE(offset->getExpression(0).empty());
    offset->setValue(0.25, ViewSpec::all(), 0);
    run("calls_before = len(calls_seen)\n");
    const U64 scriptsBefore = KnobHelper::getExpressionScriptsRunCount();
    EXPECT_DOUBLE_EQ(0.25, readAt(offset, 6.));
    EXPECT_DOUBLE_EQ(0.25, readAt(offset, 7.));
    run("assert len(calls_seen) == calls_before, calls_seen\n");
    EXPECT_EQ(0u, KnobHelper::getExpressionScriptsRunCount() - scriptsBefore);
}

// A single-line expression is returned by its function, which needs no "ret" of its own, and an
// evaluation leaves the "ret" of __main__ alone.
TEST_F(KnobExpressionCallTest, SingleLineExpressionIsReturnedDirectly)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "frame * 2", false, true));
    run("assert 'ret' not in " + functionPath(holder, "offset") + ".__code__.co_varnames\n"
                                                                  "ret = 'untouched'\n");
    const U64 scriptsBefore = KnobHelper::getExpressionScriptsRunCount();
    EXPECT_DOUBLE_EQ(6., readAt(offset, 3.));
    EXPECT_DOUBLE_EQ(9., readAt(offset, 4.5));
    EXPECT_EQ(0u, KnobHelper::getExpressionScriptsRunCount() - scriptsBefore);
    run("assert ret == 'untouched', ret\n");
}

TEST_F(KnobExpressionCallTest, SingleLineExpressionWithATrailingComment)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "frame * 2  # twice the frame", false, true));
    run("assert 'ret' not in " + functionPath(holder, "offset") + ".__code__.co_varnames\n");
    EXPECT_DOUBLE_EQ(6., readAt(offset, 3.));
    EXPECT_DOUBLE_EQ(8., readAt(offset, 4.));

    // A '#' inside a string starts no comment.
    ASSERT_NO_THROW(offset->setExpression(0, "len('#') + frame  # plus one", false, true));
    run("assert 'ret' not in " + functionPath(holder, "offset") + ".__code__.co_varnames\n");
    EXPECT_DOUBLE_EQ(6., readAt(offset, 5.));
    EXPECT_DOUBLE_EQ(7., readAt(offset, 6.));
}

TEST_F(KnobExpressionCallTest, MultiLineExpressionReturnsItsRet)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "a = frame * 3\nret = a + 1", true, true));
    EXPECT_TRUE(offset->isExpressionUsingRetVariable(0));
    run("assert 'ret' in " + functionPath(holder, "offset") + ".__code__.co_varnames\n"
                                                              "ret = 'untouched'\n");
    const U64 scriptsBefore = KnobHelper::getExpressionScriptsRunCount();
    EXPECT_DOUBLE_EQ(7., readAt(offset, 2.));
    EXPECT_DOUBLE_EQ(13., readAt(offset, 4.));
    EXPECT_EQ(0u, KnobHelper::getExpressionScriptsRunCount() - scriptsBefore);
    run("assert ret == 'untouched', ret\n");
}

// Single lines that mean something else after "return" than after "ret = " keep their meaning.
TEST_F(KnobExpressionCallTest, SingleLineStatementsKeepTheirMeaning)
{
    NodePtr holder = createNamedNode(getApp(), kGradePluginID, "Holder");
    ASSERT_TRUE(holder != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(holder, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "frame * 2; 0", false, true));
    EXPECT_DOUBLE_EQ(6., readAt(offset, 3.));

    ASSERT_NO_THROW(offset->setExpression(0, "a = frame + 1", false, true));
    EXPECT_DOUBLE_EQ(5., readAt(offset, 4.));

    ASSERT_NO_THROW(offset->setExpression(0, "frame if frame <= 5 else 0", false, true));
    EXPECT_DOUBLE_EQ(5., readAt(offset, 5.));
    EXPECT_DOUBLE_EQ(0., readAt(offset, 6.));
}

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

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/Channel/ChannelNamePattern.h"

NATRON_NAMESPACE_ENTER

namespace {

std::vector<std::string>
expandOk(const std::string& pattern)
{
    std::vector<std::string> names;
    std::string error;
    EXPECT_TRUE(expandChannelNames(pattern, &names, &error)) << pattern << ": " << error;

    return names;
}

std::string
expandError(const std::string& pattern)
{
    std::vector<std::string> names(1, "untouched");
    std::string error;
    EXPECT_FALSE(expandChannelNames(pattern, &names, &error)) << pattern;
    EXPECT_EQ(std::vector<std::string>(1, "untouched"), names) << pattern;

    return error;
}

typedef std::vector<std::string> Names;

} // namespace

TEST(ChannelNamePattern, ExpandsListsRangesAndSteps)
{
    EXPECT_EQ((Names { "tx", "ty", "tx", "ty", "tz", "chan1", "chan2", "chan3", "chan4", "c1", "c3", "c5", "c7", "c9" }),
              expandOk("tx ty t[xyz] chan[1-4] c[1-9:2]"));
    EXPECT_EQ((Names { "tx", "ty", "tz" }), expandOk("t[xyz]"));
    EXPECT_EQ((Names { "tx", "ty", "tz" }), expandOk("  tx\tty\n tz \r\n"));
    EXPECT_EQ((Names { "c4", "c3", "c2", "c1" }), expandOk("c[4-1]"));
    EXPECT_EQ((Names { "c9", "c7", "c5", "c3", "c1" }), expandOk("c[9-1:2]"));
    EXPECT_EQ((Names { "c1", "c4", "c7" }), expandOk("c[1-8:3]"));
    EXPECT_EQ((Names { "c5" }), expandOk("c[5]"));
    EXPECT_EQ((Names { "c5" }), expandOk("c[5-5]"));
    EXPECT_EQ((Names { "c08", "c09", "c10", "c11" }), expandOk("c[08-11]"));
    EXPECT_EQ((Names { "c001", "c002", "c003" }), expandOk("c[001-3]"));
    EXPECT_EQ((Names { "c9", "c10", "c11" }), expandOk("c[9-11]"));
    EXPECT_EQ((Names { "ca", "cb", "cc", "cx", "c_" }), expandOk("c[a-cx_]"));
    EXPECT_EQ((Names { "cc", "cb", "ca" }), expandOk("c[c-a]"));
    EXPECT_EQ((Names { "cB", "cC" }), expandOk("c[B-C]"));
    EXPECT_TRUE(expandOk("").empty());
    EXPECT_TRUE(expandOk(" \t\n").empty());
}

TEST(ChannelNamePattern, NestedBracketsKeepOrder)
{
    EXPECT_EQ((Names { "mx1", "mx2", "my1", "my2" }), expandOk("m[xy][1-2]"));
    EXPECT_EQ((Names { "a1b1", "a1b2", "a2b1", "a2b2" }), expandOk("a[1-2]b[1-2]"));
    EXPECT_EQ((Names { "r0g", "r0b", "r1g", "r1b" }), expandOk("r[0-1][gb]"));
    EXPECT_EQ((Names { "ax", "ay", "b1", "b2" }), expandOk("a[xy] b[1-2]"));
    // The result is ordered by token, then by group, and keeps repeats.
    EXPECT_EQ((Names { "a", "a" }), expandOk("a a"));
    EXPECT_EQ((Names { "tx", "ty", "tx" }), expandOk("t[xy] tx"));
    EXPECT_EQ((Names { "tx", "tx" }), expandOk("t[xx]"));
    EXPECT_EQ((Names { "_a", "_b" }), expandOk("_[ab]"));
    EXPECT_EQ((Names { "x", "y" }), expandOk("[xy]"));
}

TEST(ChannelNamePattern, MalformedReportsError)
{
    EXPECT_NE(std::string::npos, expandError("tx t[xy").find("t[xy"));
    EXPECT_NE(std::string::npos, expandError("tx t[x[y]]").find("[x"));
    EXPECT_NE(std::string::npos, expandError("tx ty]").find("ty]"));
    EXPECT_NE(std::string::npos, expandError("ok c[]").find("[]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1-]").find("[1-]"));
    EXPECT_NE(std::string::npos, expandError("ok c[-3]").find("[-3]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1-4:0]").find("[1-4:0]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1:2]").find("[1:2]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1-4:]").find("[1-4:]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1-4-5]").find("[1-4-5]"));
    EXPECT_NE(std::string::npos, expandError("ok c[a-1]").find("[a-1]"));
    EXPECT_NE(std::string::npos, expandError("ok c[a-Z]").find("[a-Z]"));
    EXPECT_NE(std::string::npos, expandError("ok c[x1]").find("[x1]"));
    EXPECT_NE(std::string::npos, expandError("ok c[a-]").find("[a-]"));
    EXPECT_NE(std::string::npos, expandError("ok c[1-99999999999999999999]").find("99999999999999999999"));
    // Names that are not script identifiers.
    EXPECT_NE(std::string::npos, expandError("ok 1abc").find("1abc"));
    EXPECT_NE(std::string::npos, expandError("ok [1-3]").find("[1-3]"));
    EXPECT_NE(std::string::npos, expandError("ok a-b").find("a-b"));
    EXPECT_NE(std::string::npos, expandError("ok a.b").find("a.b"));
    EXPECT_NE(std::string::npos, expandError("ok caf\xc3\xa9").find("caf"));
    EXPECT_NE(std::string::npos, expandError("ok c[a-b]*").find("c[a-b]*"));
    EXPECT_NE(std::string::npos, expandError("ok [Nn]one").find("None"));
    EXPECT_NE(std::string::npos, expandError("ok i[fs]").find("if"));
    // A valid token followed by a bad one still yields no list; the error names the bad one.
    EXPECT_NE(std::string::npos, expandError("good[1-3] bad[").find("bad["));
}

TEST(ChannelNamePattern, HugeExpansionReportsOverflow)
{
    const std::string max = "18446744073709551615";
    // 2^64 names across two groups: overflows the count.
    EXPECT_FALSE(expandError("c[0-" + max + "][0-" + max + "]").empty());
    // One group holding exactly 2^64 values cannot be counted either.
    EXPECT_FALSE(expandError("c[0-" + max + "]").empty());
    // Fits 64 bits but exceeds what a vector can index.
    EXPECT_FALSE(expandError("c[1-4000000000][1-4000000000]").empty());
    // Several large groups multiplied.
    EXPECT_FALSE(expandError("c[1-4000000000][1-4000000000][1-4000000000]").empty());
    // Totals are summed across tokens.
    EXPECT_FALSE(expandError("a[0-" + max + ":2] b[0-" + max + ":2]").empty());
    // A step as wide as the range is one name, however big the bounds.
    EXPECT_EQ((Names { "c0", "c18446744073709551615" }), expandOk("c[0-" + max + ":" + max + "]"));
    // Hundreds of thousands of names are not capped.
    EXPECT_EQ((std::size_t)(1000 * 300), expandOk("c[1-1000][1-300]").size());
}

TEST(ChannelNamePattern, WildcardMatch)
{
    const Names names = { "tx", "ty", "tz", "rx", "chan1", "chan22", "chan", "Tx", "tx" };
    EXPECT_EQ((Names { "tx", "ty", "tz", "tx" }), matchChannelNames("t?", names));
    EXPECT_EQ((Names { "chan1", "chan22", "chan" }), matchChannelNames("chan*", names));
    EXPECT_EQ((Names { "chan1" }), matchChannelNames("chan?", names));
    EXPECT_EQ((Names { "tx", "rx", "Tx", "tx" }), matchChannelNames("?x", names));
    EXPECT_EQ(names, matchChannelNames("*", names));
    EXPECT_EQ((Names { "chan22" }), matchChannelNames("*2*2", names));
    // Several tokens select the union, in the order of the names.
    EXPECT_EQ((Names { "ty", "rx" }), matchChannelNames("rx ty", names));
    EXPECT_TRUE(matchChannelNames("", names).empty());
    EXPECT_TRUE(matchChannelNames("t", names).empty());
    EXPECT_TRUE(matchChannelNames("*", Names()).empty());
    // Case sensitive; brackets are plain characters here.
    EXPECT_EQ((Names { "Tx" }), matchChannelNames("T*", names));
    EXPECT_TRUE(matchChannelNames("t[xy]", names).empty());
    EXPECT_EQ((Names { "t[xy]" }), matchChannelNames("t[xy]", Names(1, "t[xy]")));
}

TEST(ChannelNamePattern, WildcardMatchIsNotExponential)
{
    const std::string name(20000, 'a');
    const Names names(1, name);
    // No 'b' anywhere: a backtracking matcher would try every split of the stars.
    EXPECT_TRUE(matchChannelNames("*a*a*a*a*a*a*a*a*a*a*a*a*b", names).empty());
    EXPECT_TRUE(matchChannelNames("*a*a*a*a*a*a*a*a*a*a*a*a*b", Names(1, name + "c")).empty());
    EXPECT_EQ(1u, matchChannelNames("*a*a*a*a*a*a*a*a*a*a*a*a*", names).size());
    EXPECT_EQ(1u, matchChannelNames("*a*a*a*b", Names(1, name + "b")).size());
}

NATRON_NAMESPACE_EXIT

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

#include <gtest/gtest.h>

#include "Gui/AnchorPickerMatch.h"

NATRON_NAMESPACE_USING

namespace {
std::vector<std::string>
labels(const char* a,
       const char* b = nullptr,
       const char* c = nullptr)
{
    std::vector<std::string> out;

    out.push_back(a);
    if (b) {
        out.push_back(b);
    }
    if (c) {
        out.push_back(c);
    }

    return out;
}
}

TEST(AnchorPickerMatch, SubsequenceMatchesIgnoringCase)
{
    EXPECT_TRUE(anchorPickerMatch("bgp", "BG_Plate").matched);
    EXPECT_TRUE(anchorPickerMatch("BGP", "bg_plate").matched);
    EXPECT_FALSE(anchorPickerMatch("pgb", "BG_Plate").matched);
    EXPECT_FALSE(anchorPickerMatch("z", "BG_Plate").matched);
}

TEST(AnchorPickerMatch, NonAsciiMatchesByCodePointIgnoringCase)
{
    EXPECT_TRUE(anchorPickerMatch("\xc3\xa9"
                                  "cl",
                                  "\xc3\x89"
                                  "CLAIR")
                    .matched);
    EXPECT_TRUE(anchorPickerMatch("\xc3\xa9"
                                  "cl",
                                  "\xc3\x89"
                                  "CLAIR")
                    .contiguous);
    EXPECT_FALSE(anchorPickerMatch("\xa9", "\xc3\xa9").matched);

    const AnchorPickerMatch gap = anchorPickerMatch("ab", "a\xc3\xa9"
                                                          "b");
    EXPECT_TRUE(gap.matched);
    EXPECT_EQ(1u, gap.gaps);
}

TEST(AnchorPickerMatch, ContiguousAndPrefix)
{
    const AnchorPickerMatch prefix = anchorPickerMatch("bg", "BG_Plate");
    const AnchorPickerMatch inner = anchorPickerMatch("plate", "BG_Plate");
    const AnchorPickerMatch spread = anchorPickerMatch("bpl", "BG_Plate");

    EXPECT_TRUE(prefix.contiguous);
    EXPECT_TRUE(prefix.prefix);
    EXPECT_TRUE(inner.contiguous);
    EXPECT_FALSE(inner.prefix);
    EXPECT_FALSE(spread.contiguous);
    EXPECT_TRUE(spread.prefix);
    EXPECT_EQ(2u, spread.gaps);
}

TEST(AnchorPickerMatch, RankContiguousThenPrefixThenGaps)
{
    // Contiguous but not a prefix, a prefix with two gaps, and a prefix with one.
    const std::vector<std::string> names = labels("xab", "axxb", "axb");
    const std::vector<std::size_t> order = anchorPickerRank("ab", names);

    ASSERT_EQ(3u, order.size());
    EXPECT_EQ(0u, order[0]);
    EXPECT_EQ(2u, order[1]);
    EXPECT_EQ(1u, order[2]);
}

TEST(AnchorPickerMatch, PrefixBeatsInnerWhenBothContiguous)
{
    const std::vector<std::string> names = labels("my_sky", "sky_dome");
    const std::vector<std::size_t> order = anchorPickerRank("sky", names);

    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(1u, order[0]);
    EXPECT_EQ(0u, order[1]);
}

TEST(AnchorPickerMatch, NonMatchesAreDropped)
{
    const std::vector<std::string> names = labels("alpha", "beta", "alpine");
    const std::vector<std::size_t> order = anchorPickerRank("alp", names);

    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(0u, order[0]);
    EXPECT_EQ(2u, order[1]);
}

TEST(AnchorPickerMatch, EmptyFilterKeepsEveryLabelInOrder)
{
    const std::vector<std::string> names = labels("c", "a", "b");
    const std::vector<std::size_t> order = anchorPickerRank("", names);

    ASSERT_EQ(3u, order.size());
    EXPECT_EQ(0u, order[0]);
    EXPECT_EQ(1u, order[1]);
    EXPECT_EQ(2u, order[2]);
}

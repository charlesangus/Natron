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

#include "Gui/NodeGraphViewHistory.h"

NATRON_NAMESPACE_USING

TEST(NodeGraphViewHistory, BackOnEmptyIsNoOp)
{
    NodeGraphViewHistory h;
    NodeGraphViewState out(7., 8., 9.);

    EXPECT_FALSE(h.back(NodeGraphViewState(1., 1., 1.), &out));
    EXPECT_FALSE(h.forward(&out));
    EXPECT_EQ(7., out.centerX);
}

TEST(NodeGraphViewHistory, BackThenForwardReturnsToLiveView)
{
    NodeGraphViewHistory h;
    h.push(NodeGraphViewState(1., 0., 1.));
    h.push(NodeGraphViewState(2., 0., 1.));
    NodeGraphViewState out;

    ASSERT_TRUE(h.back(NodeGraphViewState(3., 0., 2.), &out));
    EXPECT_EQ(2., out.centerX);
    ASSERT_TRUE(h.back(out, &out));
    EXPECT_EQ(1., out.centerX);
    EXPECT_FALSE(h.back(out, &out));

    ASSERT_TRUE(h.forward(&out));
    EXPECT_EQ(2., out.centerX);
    ASSERT_TRUE(h.forward(&out));
    EXPECT_EQ(3., out.centerX);
    EXPECT_EQ(2., out.zoom);
    EXPECT_FALSE(h.forward(&out));
}

TEST(NodeGraphViewHistory, PushAfterBackDropsForwardEntries)
{
    NodeGraphViewHistory h;
    h.push(NodeGraphViewState(1., 0., 1.));
    h.push(NodeGraphViewState(2., 0., 1.));
    NodeGraphViewState out;

    ASSERT_TRUE(h.back(NodeGraphViewState(3., 0., 1.), &out));
    h.push(NodeGraphViewState(2.5, 0., 1.));

    EXPECT_FALSE(h.forward(&out));
    ASSERT_TRUE(h.back(NodeGraphViewState(4., 0., 1.), &out));
    EXPECT_EQ(2.5, out.centerX);
    ASSERT_TRUE(h.back(out, &out));
    EXPECT_EQ(1., out.centerX);
}

TEST(NodeGraphViewHistory, KeepsOnlyTheLatestEntries)
{
    NodeGraphViewHistory h;
    for (int i = 0; i < 60; ++i) {
        h.push(NodeGraphViewState(i, 0., 1.));
    }
    EXPECT_EQ(NodeGraphViewHistory::kMaxEntries, h.size());

    NodeGraphViewState out;
    NodeGraphViewState live(100., 0., 1.);
    int steps = 0;
    ASSERT_TRUE(h.back(live, &out));
    EXPECT_EQ(59., out.centerX);
    ++steps;
    while (h.back(out, &out)) {
        ++steps;
    }
    EXPECT_EQ(49, steps);
    EXPECT_EQ(11., out.centerX);
}

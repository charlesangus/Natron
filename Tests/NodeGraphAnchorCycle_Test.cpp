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

#include "Gui/NodeGraphAnchorCycle.h"

NATRON_NAMESPACE_USING

namespace {
AnchorCyclePoint
point(double x,
      double y)
{
    AnchorCyclePoint p;

    p.x = x;
    p.y = y;

    return p;
}
}

TEST(NodeGraphAnchorCycle, OrderIsByYThenX)
{
    std::vector<AnchorCyclePoint> points;
    points.push_back(point(50., 100.));
    points.push_back(point(10., 200.));
    points.push_back(point(5., 100.));
    const std::vector<std::size_t> order = anchorCycleOrder(points);

    ASSERT_EQ(3u, order.size());
    EXPECT_EQ(2u, order[0]);
    EXPECT_EQ(0u, order[1]);
    EXPECT_EQ(1u, order[2]);
}

TEST(NodeGraphAnchorCycle, EqualPointsKeepGivenOrder)
{
    std::vector<AnchorCyclePoint> points(3, point(1., 1.));
    const std::vector<std::size_t> order = anchorCycleOrder(points);

    ASSERT_EQ(3u, order.size());
    EXPECT_EQ(0u, order[0]);
    EXPECT_EQ(1u, order[1]);
    EXPECT_EQ(2u, order[2]);
}

TEST(NodeGraphAnchorCycle, OrderOfNothingIsEmpty)
{
    EXPECT_TRUE(anchorCycleOrder(std::vector<AnchorCyclePoint>()).empty());
}

TEST(NodeGraphAnchorCycle, NextWrapsBackToAnchor)
{
    // An anchor and two links.
    EXPECT_EQ(1u, anchorCycleNext(0, 3));
    EXPECT_EQ(2u, anchorCycleNext(1, 3));
    EXPECT_EQ(0u, anchorCycleNext(2, 3));
}

TEST(NodeGraphAnchorCycle, AnchorWithoutLinksStaysOnAnchor)
{
    EXPECT_EQ(0u, anchorCycleNext(0, 1));
    EXPECT_EQ(0u, anchorCycleNext(0, 0));
}

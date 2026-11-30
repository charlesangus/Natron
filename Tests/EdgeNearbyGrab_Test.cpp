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

#include "Gui/Edge.h"

NATRON_NAMESPACE_USING

namespace {
EdgeNearbyCandidate
makeCandidate(const QPointF& p1,
              const QPointF& p2,
              bool isDangling)
{
    EdgeNearbyCandidate candidate;

    candidate.line = QLineF(p1, p2);
    candidate.isDangling = isDangling;

    return candidate;
}
} // anonymous namespace

TEST(EdgeNearbyGrab, Dist2ToSegmentClampsToTheNearestEndpoint)
{
    QLineF line(QPointF(0, 0), QPointF(10, 0));

    EXPECT_DOUBLE_EQ(25., Edge::dist2ToSegment(line, QPointF(-5, 0)));
    EXPECT_DOUBLE_EQ(25., Edge::dist2ToSegment(line, QPointF(15, 0)));
}

TEST(EdgeNearbyGrab, Dist2ToSegmentIsThePerpendicularDistanceInTheMiddle)
{
    QLineF line(QPointF(0, 0), QPointF(10, 0));

    EXPECT_DOUBLE_EQ(9., Edge::dist2ToSegment(line, QPointF(5, 3)));
}

TEST(EdgeNearbyGrab, PicksTheNearerOfTwoEdgesWithinRadius)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(0, 10), QPointF(10, 10), false)); // 10 away
    candidates.push_back(makeCandidate(QPointF(0, 2), QPointF(10, 2), false)); // 2 away

    int nearest = pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.);

    EXPECT_EQ(1, nearest);
}

TEST(EdgeNearbyGrab, SkipsAnEdgeOutsideItsOwnRadius)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(0, 30), QPointF(10, 30), false));

    int nearest = pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.);

    EXPECT_EQ(-1, nearest);
}

TEST(EdgeNearbyGrab, ADanglingEdgeGetsTheLargerRadius)
{
    std::vector<EdgeNearbyCandidate> candidates;

    // 15 away: beyond a connected pipe's radius, but within a dangling edge's (no source or no destination, output stubs included).
    candidates.push_back(makeCandidate(QPointF(0, 15), QPointF(10, 15), true));

    EXPECT_EQ(-1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 10., 10.));
    EXPECT_EQ(0, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 10., 18.));
}

TEST(EdgeNearbyGrab, ACandidateOnItsNubBeatsANearerPipe)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(5, -10), QPointF(5, 10), false)); // 0 away
    candidates.push_back(makeCandidate(QPointF(0, 4), QPointF(10, 4), true)); // 4 away
    candidates[1].onNub = true;

    EXPECT_EQ(1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, ACandidateOnItsNubStillNeedsToBeWithinItsRadius)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(5, -10), QPointF(5, 10), false));
    candidates.push_back(makeCandidate(QPointF(0, 30), QPointF(10, 30), true));
    candidates[1].onNub = true;

    EXPECT_EQ(0, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, ADotRingIsPickedInItsHitAreaWhateverItsLine)
{
    std::vector<EdgeNearbyCandidate> candidates;

    // A ring's line is a point at the Dot's centre, here further away than either radius.
    candidates.push_back(makeCandidate(QPointF(5, 40), QPointF(5, 40), true));
    candidates[0].isDotRing = true;

    EXPECT_EQ(-1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
    candidates[0].onNub = true;
    EXPECT_EQ(0, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, ADotRingInItsHitAreaBeatsAPipeWithinReach)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(5, 0), QPointF(5, 0), true));
    candidates[0].isDotRing = true;
    candidates[0].onNub = true;
    candidates.push_back(makeCandidate(QPointF(0, 1), QPointF(10, 1), false)); // 1 away

    EXPECT_EQ(0, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
    candidates[0].onNub = false;
    EXPECT_EQ(1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, ANubBeatsADotRing)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(5, 0), QPointF(5, 0), true));
    candidates[0].isDotRing = true;
    candidates[0].onNub = true;
    candidates.push_back(makeCandidate(QPointF(0, 8), QPointF(10, 8), true));
    candidates[1].onNub = true;

    EXPECT_EQ(1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, APressOnADotInputArrowheadPicksItOverNearerPipes)
{
    std::vector<EdgeNearbyCandidate> candidates;

    // The Dot's output pipes leave from its centre, nearer the press than the input's line.
    candidates.push_back(makeCandidate(QPointF(0, 0), QPointF(40, 0), false));
    candidates.push_back(makeCandidate(QPointF(0, 0), QPointF(0, 40), false));
    candidates.push_back(makeCandidate(QPointF(-10, -6), QPointF(-60, -30), false));
    candidates[2].onArrowhead = true;
    candidates.push_back(makeCandidate(QPointF(0, 0), QPointF(0, 0), true));
    candidates[3].isDotRing = true;
    candidates[3].onNub = true;

    EXPECT_EQ(2, pickNearestEdgeCandidate(QPointF(-9, -2), candidates, 16., 32.));
}

TEST(EdgeNearbyGrab, AnArrowheadPicksItsPipeBeyondTheGrabRadius)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(0, 40), QPointF(100, 40), false));

    EXPECT_EQ(-1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
    candidates[0].onArrowhead = true;
    EXPECT_EQ(0, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, ANubStillBeatsAnArrowhead)
{
    std::vector<EdgeNearbyCandidate> candidates;

    candidates.push_back(makeCandidate(QPointF(0, 0), QPointF(10, 0), false));
    candidates[0].onArrowhead = true;
    candidates.push_back(makeCandidate(QPointF(0, 8), QPointF(10, 8), true));
    candidates[1].onNub = true;

    EXPECT_EQ(1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

TEST(EdgeNearbyGrab, NoCandidatesReturnsNone)
{
    std::vector<EdgeNearbyCandidate> candidates;

    EXPECT_EQ(-1, pickNearestEdgeCandidate(QPointF(5, 0), candidates, 20., 20.));
}

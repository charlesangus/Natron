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

#include <cmath>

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

DotRingGeometry
makeRing(bool hasGap,
         double gapAngle)
{
    DotRingGeometry ring;

    ring.centre = QPointF(100., 100.);
    ring.innerRadius = 7.5;
    ring.outerRadius = 35.;
    ring.hasGap = hasGap;
    ring.gapAngle = gapAngle;

    return ring;
}

// The point radius from the ring's centre in the direction angle (radians, y down).
QPointF
ringPoint(const DotRingGeometry& ring,
          double angle,
          double radius)
{
    return ring.centre + QPointF(std::cos(angle), std::sin(angle)) * radius;
}

double
degrees(double d)
{
    return d * M_PI / 180.;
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

TEST(EdgeNearbyGrab, ADotRingGapFacesItsInputSource)
{
    double angle = 0.;

    ASSERT_TRUE(dotRingGapAngle(QPointF(100., 100.), QPointF(100., 0.), &angle));
    EXPECT_NEAR(-M_PI / 2., angle, 1e-12);
    ASSERT_TRUE(dotRingGapAngle(QPointF(100., 100.), QPointF(300., 100.), &angle));
    EXPECT_NEAR(0., angle, 1e-12);
    EXPECT_FALSE(dotRingGapAngle(QPointF(100., 100.), QPointF(100., 100.), &angle));
}

TEST(EdgeNearbyGrab, ADotRingWithoutAGapIsAWholeAnnulus)
{
    const DotRingGeometry ring = makeRing(false, 0.);

    for (int i = 0; i < 16; ++i) {
        const double a = degrees(22.5 * i);
        EXPECT_TRUE(isPointInDotRingHitArea(ring, ringPoint(ring, a, 20.))) << "direction " << 22.5 * i;
        EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, a, 5.))) << "on the disk, direction " << 22.5 * i;
        EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, a, 40.))) << "past the reach, direction " << 22.5 * i;
    }
}

TEST(EdgeNearbyGrab, ADotRingGapLeavesThirtyPercentOfTheCircleOpenAroundTheInput)
{
    const double up = -M_PI / 2.;
    const DotRingGeometry ring = makeRing(true, up);
    const double halfGapDegrees = 180. * kDotRingGapFraction;

    EXPECT_DOUBLE_EQ(54., halfGapDegrees);
    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, up, 20.)));
    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, up + degrees(halfGapDegrees - 2.), 20.)));
    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, up - degrees(halfGapDegrees - 2.), 20.)));
    EXPECT_TRUE(isPointInDotRingHitArea(ring, ringPoint(ring, up + degrees(halfGapDegrees + 2.), 20.)));
    EXPECT_TRUE(isPointInDotRingHitArea(ring, ringPoint(ring, up - degrees(halfGapDegrees + 2.), 20.)));
    EXPECT_TRUE(isPointInDotRingHitArea(ring, ringPoint(ring, -up, 20.)));
    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, -up, 5.)));
}

TEST(EdgeNearbyGrab, ADotRingGapWrapsAcrossTheAngleSeam)
{
    const DotRingGeometry ring = makeRing(true, M_PI);

    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, degrees(170.), 20.)));
    EXPECT_FALSE(isPointInDotRingHitArea(ring, ringPoint(ring, degrees(-170.), 20.)));
    EXPECT_TRUE(isPointInDotRingHitArea(ring, ringPoint(ring, 0., 20.)));
}

TEST(EdgeNearbyGrab, ADotRingHitPathMatchesItsHitTest)
{
    const double gaps[] = { degrees(-90.), degrees(30.), degrees(180.) };

    for (int g = -1; g < 3; ++g) {
        const DotRingGeometry ring = makeRing(g >= 0, (g >= 0) ? gaps[g] : 0.);
        const QPainterPath path = dotRingHitPath(ring);
        for (double x = 60.; x <= 140.; x += 1.5) {
            for (double y = 60.; y <= 140.; y += 1.5) {
                const QPointF p(x, y);
                const QPointF d = p - ring.centre;
                const double r = std::sqrt(d.x() * d.x() + d.y() * d.y());
                // The path's arcs are flattened to curves, so points right on a border can differ.
                if ((std::abs(r - ring.innerRadius) < 1.) || (std::abs(r - ring.outerRadius) < 1.)) {
                    continue;
                }
                if (ring.hasGap) {
                    const double fromGap = std::abs(std::remainder(std::atan2(d.y(), d.x()) - ring.gapAngle, 2. * M_PI));
                    if (std::abs(fromGap - M_PI * kDotRingGapFraction) * r < 1.) {
                        continue;
                    }
                }
                EXPECT_EQ(isPointInDotRingHitArea(ring, p), path.contains(p)) << "gap " << g << " at " << x << ", " << y;
            }
        }
    }
}

TEST(EdgeNearbyGrab, ADotRingArcStopsAtItsGap)
{
    const double up = -M_PI / 2.;
    const double radius = 13.;
    const DotRingGeometry ring = makeRing(true, up);
    const QPainterPath arc = dotRingArcPath(ring, radius);

    // QPainterPath stores arcs as Bezier segments, whose length overshoots the true arc slightly.
    EXPECT_NEAR(2. * M_PI * radius * (1. - kDotRingGapFraction), arc.length(), 0.005 * 2. * M_PI * radius * (1. - kDotRingGapFraction));
    for (int i = 0; i <= 100; ++i) {
        const QPointF d = arc.pointAtPercent(i / 100.) - ring.centre;
        const double fromGap = std::abs(std::remainder(std::atan2(d.y(), d.x()) - up, 2. * M_PI));
        EXPECT_GE(fromGap, M_PI * kDotRingGapFraction - 1e-3) << "point " << i;
        EXPECT_NEAR(radius, std::sqrt(d.x() * d.x() + d.y() * d.y()), 0.05) << "point " << i;
    }

    const QPainterPath circle = dotRingArcPath(makeRing(false, 0.), radius);
    EXPECT_NEAR(2. * M_PI * radius, circle.length(), 0.005 * 2. * M_PI * radius);
}

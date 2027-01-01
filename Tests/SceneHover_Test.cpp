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

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Gui/SceneHover.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 3> P;

// Points 0-3 a unit square in z = 0, point 4 off it; primitive 0 the square, 1 an open polyline
// through points 0, 1 and 4, and 2 a packed copy of a two-point detail moved by (10, 0, 0).
GeoDetail
makeDetail()
{
    GeoDetailBuilder inner;
    const GeoOffset ip = inner.appendPoints(2);
    inner.setPointPosition(ip, 0., 0., 0.);
    inner.setPointPosition(ip + 1, 1., 2., 3.);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());

    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    const P positions[] = { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 1., 0. }, { 0., 1., 0. }, { 2., 0., 5. }, { 0., 0., 0. } };
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(first + i, positions[i][0], positions[i][1], positions[i][2]);
    }
    const GeoOffset square[] = { first, first + 1, first + 2, first + 3 };
    const GeoOffset line[] = { first, first + 1, first + 4 };
    b.appendPrimitive(eGeoPrimitivePolygon, square);
    b.appendPrimitive(eGeoPrimitivePolyline, line);
    GeoMatrix4 moved = geoMatrixIdentity();
    moved[3] = 10.;
    geoAppendPackedGeometry(b, first + 5, contained, moved);

    return b.finish();
}

GeoComponentSelection
selection(GeoComponentEnum type,
          std::vector<GeoIndex> elements,
          std::vector<GeoEdge> edges = {})
{
    GeoComponentSelection s;
    s.type = type;
    s.elements = std::move(elements);
    s.edges = std::move(edges);

    return s;
}

} // namespace

TEST(SceneHoverShape, PointsAreMarkersAtTheirPositions)
{
    const GeoDetail detail = makeDetail();
    const SceneHoverShape shape = sceneHoverShape(detail, selection(eGeoComponentPoints, { 2, 4, 99 }));

    EXPECT_EQ(shape.points, (std::vector<P> { { 1., 1., 0. }, { 2., 0., 5. } })) << "index 99 is not in the detail";
    EXPECT_TRUE(shape.segments.empty());
    EXPECT_TRUE(shape.counts.empty());
}

TEST(SceneHoverShape, EdgesAreSegmentsBetweenTheirEnds)
{
    const GeoDetail detail = makeDetail();
    const SceneHoverShape shape = sceneHoverShape(detail, selection(eGeoComponentEdges, {}, { GeoEdge(1, 2), GeoEdge(3, 42) }));

    EXPECT_EQ(shape.segments, (std::vector<P> { { 1., 0., 0. }, { 1., 1., 0. } }));
    EXPECT_TRUE(shape.points.empty());
}

TEST(SceneHoverShape, PolygonsAreFilledAndOutlinedPolylinesOnlyOutlined)
{
    const GeoDetail detail = makeDetail();
    const SceneHoverShape square = sceneHoverShape(detail, selection(eGeoComponentPrimitives, { 0 }));

    ASSERT_EQ(square.counts, (std::vector<int> { 4 }));
    EXPECT_EQ(square.corners, (std::vector<P> { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 1., 0. }, { 0., 1., 0. } }));
    EXPECT_EQ(square.segments.size(), 8u) << "four sides, closed back to the first corner";
    EXPECT_EQ(square.segments.back(), (P { 0., 0., 0. }));

    const SceneHoverShape line = sceneHoverShape(detail, selection(eGeoComponentPrimitives, { 1 }));
    EXPECT_TRUE(line.counts.empty()) << "an open polyline has no face";
    EXPECT_EQ(line.segments, (std::vector<P> { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 0., 0. }, { 2., 0., 5. } }));
}

TEST(SceneHoverShape, PackedPrimitivesAreTheirWorldBounds)
{
    const GeoDetail detail = makeDetail();
    const SceneHoverShape shape = sceneHoverShape(detail, selection(eGeoComponentPrimitives, { 2 }));

    EXPECT_TRUE(shape.points.empty());
    EXPECT_TRUE(shape.counts.empty());
    ASSERT_EQ(shape.segments.size(), 24u) << "the twelve edges of a box";
    P low { 1e9, 1e9, 1e9 }, high { -1e9, -1e9, -1e9 };
    for (const P& p : shape.segments) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p[i]);
            high[i] = std::max(high[i], p[i]);
        }
    }
    EXPECT_EQ(low, (P { 10., 0., 0. }));
    EXPECT_EQ(high, (P { 11., 2., 3. }));
}

TEST(SceneHoverShape, ObjectsHaveNoComponentShape)
{
    const GeoDetail detail = makeDetail();

    EXPECT_TRUE(sceneHoverShape(detail, selection(eGeoComponentObjects, { 0 })).empty());
    EXPECT_TRUE(sceneHoverShape(detail, selection(eGeoComponentPoints, {})).empty());
}

TEST(SceneHoverShape, BoxSegmentsRunAlongTheAxes)
{
    const std::vector<P> box = sceneHoverBoxSegments({ 0., 0., 0. }, { 1., 2., 3. });

    ASSERT_EQ(box.size(), 24u);
    for (std::size_t i = 0; i < box.size(); i += 2) {
        int differing = 0;
        for (int axis = 0; axis < 3; ++axis) {
            differing += (box[i][axis] != box[i + 1][axis]) ? 1 : 0;
        }
        EXPECT_EQ(differing, 1) << "segment " << i / 2;
    }
    EXPECT_TRUE(sceneHoverBoxSegments({ 1., 0., 0. }, { 0., 1., 1. }).empty()) << "an empty box";
}

TEST(SceneHoverThrottle, PicksAtOnceThenAtMostOncePerInterval)
{
    SceneHoverThrottle throttle(50);

    EXPECT_EQ(throttle.moved(10, 10, 1000), 0) << "the first pick is not held back";
    EXPECT_TRUE(throttle.due(1000));
    throttle.picked(1000);
    EXPECT_FALSE(throttle.isOwed());

    EXPECT_EQ(throttle.moved(12, 10, 1020), 30);
    EXPECT_FALSE(throttle.due(1020));
    EXPECT_EQ(throttle.moved(14, 10, 1030), 20) << "the newest position waits out the same interval";
    EXPECT_TRUE(throttle.due(1050));
    EXPECT_EQ(throttle.x(), 14);
    throttle.picked(1050);

    EXPECT_EQ(throttle.moved(14, 10, 1200), -1) << "the position picked last is not picked again";
}

TEST(SceneHoverThrottle, ASlowPickStretchesTheInterval)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(0, 0, 0);
    throttle.picked(0, 200);
    EXPECT_EQ(throttle.interval(), 400);
    EXPECT_EQ(throttle.moved(1, 0, 100), 300);
    throttle.picked(400, 5000);
    EXPECT_EQ(throttle.interval(), 1000) << "never more than a second";
    throttle.moved(2, 0, 1400);
    throttle.picked(1400, 1);
    EXPECT_EQ(throttle.interval(), 50);
}

TEST(SceneHoverThrottle, NothingIsPickedWhileSuspended)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.picked(0);
    throttle.moved(6, 5, 10);
    throttle.suspend();
    EXPECT_FALSE(throttle.isOwed()) << "a press drops the pick owed";
    EXPECT_EQ(throttle.moved(30, 30, 100), -1) << "a drag picks nothing";
    EXPECT_FALSE(throttle.due(200));
    EXPECT_EQ(throttle.invalidate(200), -1);

    EXPECT_EQ(throttle.resume(30, 30, 300), 0) << "the release picks where it is";
    EXPECT_FALSE(throttle.isSuspended());
    EXPECT_TRUE(throttle.due(300));
}

TEST(SceneHoverThrottle, LeavingForgetsAndInvalidatingPicksAgain)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.picked(0);
    EXPECT_EQ(throttle.invalidate(100), 0) << "a new pick mode picks again under the resting pointer";
    throttle.picked(100);

    throttle.left();
    EXPECT_EQ(throttle.invalidate(200), -1) << "nothing is picked for a pointer outside the view";
    EXPECT_EQ(throttle.moved(5, 5, 300), 0) << "coming back picks the same position again";
}

TEST(SceneHoverThrottle, ABusyPickIsTriedAgainAfterAnInterval)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    EXPECT_EQ(throttle.retryDelay(0), 50);
    EXPECT_TRUE(throttle.isOwed()) << "the pick stays owed until it runs";
}

TEST(SceneHoverThrottle, OnlyOnePickIsInFlight)
{
    SceneHoverThrottle throttle(50);

    EXPECT_EQ(throttle.moved(5, 5, 0), 0);
    ASSERT_TRUE(throttle.due(0));
    const unsigned long long ticket = throttle.sent(0);
    EXPECT_TRUE(throttle.isInFlight());
    EXPECT_FALSE(throttle.isOwed());
    EXPECT_FALSE(throttle.due(500)) << "nothing is owed";

    EXPECT_EQ(throttle.moved(5, 5, 10), -1) << "the position in flight is not asked for again";
    EXPECT_EQ(throttle.moved(8, 5, 20), -1) << "the arrival schedules the next pick";
    EXPECT_TRUE(throttle.isOwed());
    EXPECT_FALSE(throttle.due(500)) << "not while one is in flight";
    EXPECT_EQ(throttle.untilDue(500), -1);

    EXPECT_FALSE(throttle.arrived(ticket, 30, 30));
    EXPECT_FALSE(throttle.isInFlight());
    EXPECT_FALSE(throttle.due(50)) << "twice the pick's cost has not passed";
    EXPECT_TRUE(throttle.due(60));
}

TEST(SceneHoverThrottle, AResultForAPositionLeftIsStale)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    unsigned long long ticket = throttle.sent(0);
    EXPECT_TRUE(throttle.arrived(ticket, 20, 20)) << "the pointer is still where it was picked";
    EXPECT_FALSE(throttle.isOwed());
    EXPECT_EQ(throttle.moved(5, 5, 100), -1) << "a current result counts as picked";

    throttle.moved(6, 5, 100);
    ticket = throttle.sent(100);
    throttle.moved(7, 5, 110);
    EXPECT_FALSE(throttle.arrived(ticket, 120, 20)) << "the pointer moved on";

    throttle.moved(7, 5, 200);
    ticket = throttle.sent(200);
    throttle.left();
    EXPECT_FALSE(throttle.arrived(ticket, 220, 20)) << "the pointer left the view";
    EXPECT_FALSE(throttle.isOwed()) << "nothing is owed for a pointer outside the view";
}

TEST(SceneHoverThrottle, InvalidatingOrSuspendingMakesTheInFlightPickStale)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    unsigned long long ticket = throttle.sent(0);
    EXPECT_EQ(throttle.invalidate(10), -1) << "the arrival schedules the pick again";
    EXPECT_FALSE(throttle.arrived(ticket, 20, 20)) << "the scene changed under the pick";
    EXPECT_TRUE(throttle.isOwed());
    EXPECT_TRUE(throttle.due(50));

    ticket = throttle.sent(50);
    throttle.suspend();
    EXPECT_FALSE(throttle.arrived(ticket, 60, 10)) << "a press came while the pick ran";
    EXPECT_FALSE(throttle.isOwed());
    EXPECT_FALSE(throttle.due(500));
    EXPECT_EQ(throttle.resume(5, 5, 500), 0) << "the release picks again where it is";
}

TEST(SceneHoverThrottle, AStaleResultLeavesThePickOwed)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    const unsigned long long ticket = throttle.sent(0);
    throttle.moved(9, 9, 10);
    EXPECT_FALSE(throttle.arrived(ticket, 200, 200));
    EXPECT_TRUE(throttle.isOwed());
    EXPECT_EQ(throttle.x(), 9);
    EXPECT_EQ(throttle.interval(), 400) << "the cost still paces the next pick";
    EXPECT_EQ(throttle.untilDue(300), 100);
    EXPECT_FALSE(throttle.due(300));
    EXPECT_TRUE(throttle.due(400)) << "the interval runs from when the pick started";

    const unsigned long long next = throttle.sent(400);
    EXPECT_NE(next, ticket);
    EXPECT_TRUE(throttle.arrived(next, 410, 10));
    EXPECT_FALSE(throttle.isOwed());
}

TEST(SceneHoverThrottle, ABusyResultInARowWaitsLongerEachTime)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    EXPECT_EQ(throttle.arrivedBusy(10, 10), 50);
    EXPECT_TRUE(throttle.isOwed()) << "the position is owed again";
    EXPECT_FALSE(throttle.due(59));
    EXPECT_TRUE(throttle.due(60));

    throttle.sent(60);
    EXPECT_EQ(throttle.arrivedBusy(70, 10), 100);
    EXPECT_FALSE(throttle.due(169));
    EXPECT_EQ(throttle.retryDelay(70), 100);
    throttle.moved(6, 6, 80);
    EXPECT_FALSE(throttle.due(169)) << "a move waits out the back-off too";
    EXPECT_TRUE(throttle.due(170));

    throttle.sent(170);
    EXPECT_EQ(throttle.arrivedBusy(180, 10), 200);
    for (int i = 0; i < 8; ++i) {
        throttle.sent(10000 * (i + 1));
        EXPECT_LE(throttle.arrivedBusy(10000 * (i + 1) + 10, 10), 1000) << "the wait is capped";
    }
}

TEST(SceneHoverThrottle, APickThatRunsEndsTheBusyStreak)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    EXPECT_EQ(throttle.arrivedBusy(10, 10), 50);
    throttle.sent(60);
    EXPECT_EQ(throttle.arrivedBusy(70, 10), 100);
    const unsigned long long third = throttle.sent(170);
    EXPECT_TRUE(throttle.arrived(third, 180, 10));
    EXPECT_FALSE(throttle.isOwed());

    EXPECT_EQ(throttle.moved(9, 9, 180), 40) << "the interval alone paces the next pick";
    throttle.sent(220);
    EXPECT_EQ(throttle.arrivedBusy(230, 10), 50) << "a new streak starts at one interval";
}

TEST(SceneHoverThrottle, ABusyResultOwesNothingOnceThePointerLeft)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    throttle.left();
    EXPECT_EQ(throttle.arrivedBusy(10, 10), -1);
    EXPECT_FALSE(throttle.isOwed());
    EXPECT_FALSE(throttle.isInFlight());
}

TEST(SceneHoverThrottle, LeavingEndsTheBusyStreak)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    EXPECT_EQ(throttle.arrivedBusy(10, 10), 50);
    throttle.sent(60);
    EXPECT_EQ(throttle.arrivedBusy(70, 10), 100);
    throttle.sent(170);
    EXPECT_EQ(throttle.arrivedBusy(180, 10), 200);
    throttle.left();

    EXPECT_EQ(throttle.moved(5, 5, 300), 0) << "coming back waits out no back-off";
    EXPECT_TRUE(throttle.due(300));
    throttle.sent(300);
    EXPECT_EQ(throttle.arrivedBusy(310, 10), 50) << "a new streak starts at one interval";
}

TEST(SceneHoverThrottle, ABusyResultAfterLeavingStartsNoStreak)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    EXPECT_EQ(throttle.arrivedBusy(10, 10), 50);
    throttle.sent(60);
    throttle.left();
    EXPECT_EQ(throttle.arrivedBusy(70, 10), -1);

    EXPECT_EQ(throttle.moved(5, 5, 200), 0);
    throttle.sent(200);
    EXPECT_EQ(throttle.arrivedBusy(210, 10), 50) << "the streak starts again at one interval";
}

TEST(SceneHoverThrottle, SuspendingEndsTheBusyStreak)
{
    SceneHoverThrottle throttle(50);

    throttle.moved(5, 5, 0);
    throttle.sent(0);
    EXPECT_EQ(throttle.arrivedBusy(10, 10), 50);
    throttle.sent(60);
    EXPECT_EQ(throttle.arrivedBusy(70, 10), 100);
    throttle.suspend();

    EXPECT_EQ(throttle.resume(5, 5, 130), 0) << "the release picks at once, with no back-off";
    EXPECT_TRUE(throttle.due(130));
    throttle.sent(130);
    EXPECT_EQ(throttle.arrivedBusy(140, 10), 50) << "a new streak starts at one interval";
}

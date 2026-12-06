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

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoHalfEdge.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<GeoOffset> Polygon;

GeoDetail
build(GeoIndex pointCount,
      const std::vector<Polygon>& polygons)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(pointCount);
    for (const Polygon& polygon : polygons) {
        std::vector<GeoOffset> points;
        for (GeoOffset p : polygon) {
            points.push_back(first + p);
        }
        builder.appendPrimitive(eGeoPrimitivePolygon, points);
    }
    return builder.finish();
}

GeoDetail
grid(int n)
{
    std::vector<Polygon> polygons;
    const int row = n + 1;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int a = y * row + x;
            polygons.push_back({ a, a + 1, a + row + 1, a + row });
        }
    }
    return build(GeoIndex(row * row), polygons);
}

std::size_t
countIf(const GeoHalfEdge& view,
        bool (*predicate)(const GeoHalfEdge::HalfEdge&))
{
    std::size_t n = 0;
    for (const GeoHalfEdge::HalfEdge& h : view.halfEdges()) {
        if (predicate(h)) {
            ++n;
        }
    }
    return n;
}

bool
isBoundary(const GeoHalfEdge::HalfEdge& h)
{
    return h.isBoundary();
}

bool
isNonManifold(const GeoHalfEdge::HalfEdge& h)
{
    return h.isNonManifold();
}

bool
isTwinned(const GeoHalfEdge::HalfEdge& h)
{
    return h.twin != GeoHalfEdge::kNone;
}

} // namespace

TEST(GeoHalfEdgeTest, ACubeIsClosedAndFullyTwinned)
{
    const GeoDetail detail = build(8, { { 0, 3, 2, 1 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } });
    const GeoHalfEdge view(detail);
    EXPECT_EQ(24u, view.halfEdgeCount());
    EXPECT_EQ(12u, view.edgeCount());
    EXPECT_EQ(24u, countIf(view, isTwinned));
    EXPECT_EQ(0u, countIf(view, isBoundary));
    EXPECT_EQ(0u, countIf(view, isNonManifold));
    EXPECT_FALSE(view.hasNonManifold());
    for (std::size_t i = 0; i < view.halfEdgeCount(); ++i) {
        const GeoHalfEdge::HalfEdge& h = view.halfEdge(GeoHalfEdge::Id(i));
        const GeoHalfEdge::HalfEdge& twin = view.halfEdge(h.twin);
        EXPECT_EQ(GeoHalfEdge::Id(i), twin.twin);
        EXPECT_EQ(h.source, twin.target);
        EXPECT_EQ(h.target, twin.source);
        EXPECT_EQ(h.edge, twin.edge);
        EXPECT_EQ(GeoHalfEdge::Id(i), view.halfEdge(h.next).prev);
        EXPECT_EQ(h.target, view.halfEdge(h.next).source);
    }
    for (GeoOffset p = 0; p < 8; ++p) {
        EXPECT_EQ(3u, view.outgoing(p).size());
    }
}

TEST(GeoHalfEdgeTest, AGridFlagsItsBoundary)
{
    const GeoDetail detail = grid(2);
    const GeoHalfEdge view(detail);
    EXPECT_EQ(16u, view.halfEdgeCount());
    EXPECT_EQ(12u, view.edgeCount());
    EXPECT_EQ(8u, countIf(view, isBoundary));
    EXPECT_EQ(8u, countIf(view, isTwinned));
    EXPECT_EQ(0u, countIf(view, isNonManifold));
    for (const GeoHalfEdge::HalfEdge& h : view.halfEdges()) {
        EXPECT_NE(h.isBoundary(), h.twin != GeoHalfEdge::kNone);
    }
}

TEST(GeoHalfEdgeTest, ThreeTrianglesOnOneEdgeAreNonManifold)
{
    const GeoDetail detail = build(5, { { 0, 1, 2 }, { 1, 0, 3 }, { 0, 1, 4 } });
    const GeoHalfEdge view(detail);
    EXPECT_EQ(9u, view.halfEdgeCount());
    EXPECT_EQ(7u, view.edgeCount());
    EXPECT_EQ(3u, countIf(view, isNonManifold));
    EXPECT_EQ(0u, countIf(view, isTwinned));
    EXPECT_TRUE(view.hasNonManifold());
    for (const GeoHalfEdge::HalfEdge& h : view.halfEdges()) {
        if (h.isNonManifold()) {
            EXPECT_FALSE(h.isBoundary());
            EXPECT_EQ(GeoHalfEdge::kNone, h.twin);
        }
    }
}

TEST(GeoHalfEdgeTest, ABowtieHasANonManifoldPointButNoNonManifoldEdge)
{
    const GeoDetail detail = build(5, { { 0, 1, 2 }, { 0, 3, 4 } });
    const GeoHalfEdge view(detail);
    EXPECT_EQ(6u, view.halfEdgeCount());
    EXPECT_EQ(6u, view.edgeCount());
    EXPECT_EQ(0u, countIf(view, isNonManifold));
    EXPECT_EQ(6u, countIf(view, isBoundary));
    EXPECT_EQ(2u, view.outgoing(0).size());
    EXPECT_TRUE(view.hasNonManifold());
    EXPECT_EQ(1u, view.nonManifoldPointCount());
    EXPECT_TRUE(view.isNonManifoldPoint(0));
    for (GeoOffset p = 1; p < 5; ++p) {
        EXPECT_FALSE(view.isNonManifoldPoint(p)) << p;
    }
}

TEST(GeoHalfEdgeTest, TwoClosedFansMeetingAtAnApexAreNonManifold)
{
    // Two square pyramids, apex to apex at point 0: every edge is twinned, yet the apex joins two
    // separate closed fans.
    const GeoDetail detail = build(9, { { 0, 1, 2 }, { 0, 2, 3 }, { 0, 3, 4 }, { 0, 4, 1 }, { 1, 4, 3, 2 }, { 0, 6, 5 }, { 0, 7, 6 }, { 0, 8, 7 }, { 0, 5, 8 }, { 5, 6, 7, 8 } });
    const GeoHalfEdge view(detail);
    EXPECT_EQ(0u, countIf(view, isNonManifold));
    EXPECT_EQ(view.halfEdgeCount(), countIf(view, isTwinned));
    EXPECT_TRUE(view.hasNonManifold());
    EXPECT_TRUE(view.isNonManifoldPoint(0));
    EXPECT_EQ(1u, view.nonManifoldPointCount());
}

TEST(GeoHalfEdgeTest, ManifoldMeshesHaveNoNonManifoldPoints)
{
    const GeoDetail detail = grid(3);
    const GeoHalfEdge view(detail);
    EXPECT_EQ(0u, view.nonManifoldPointCount());
    EXPECT_FALSE(view.hasNonManifold());
}

TEST(GeoHalfEdgeTest, InconsistentWindingIsNonManifold)
{
    const GeoDetail detail = build(6, { { 0, 1, 4, 3 }, { 0, 1, 2, 5 } });
    const GeoHalfEdge view(detail);
    EXPECT_EQ(2u, countIf(view, isNonManifold));
    EXPECT_EQ(0u, countIf(view, isTwinned));
    EXPECT_TRUE(view.hasNonManifold());
}

TEST(GeoHalfEdgeTest, SkipsNonPolygonsAndTombstones)
{
    GeoDetailBuilder builder(grid(2));
    builder.appendPoints(2);
    const GeoOffset extra = builder.detail().pointMap().offsetSize() - 2;
    const std::vector<GeoOffset> line { extra, extra + 1 };
    builder.appendPrimitive(eGeoPrimitivePolyline, line);
    const GeoOffset first = builder.detail().primitiveMap().offsetFromIndex(0);
    builder.deletePrimitives(std::vector<GeoOffset> { first });
    const GeoDetail detail = builder.finish();

    const GeoHalfEdge view(detail);
    EXPECT_EQ(12u, view.halfEdgeCount());
    for (const GeoHalfEdge::HalfEdge& h : view.halfEdges()) {
        EXPECT_NE(first, h.primitive);
        EXPECT_EQ(std::int32_t(h.vertex), std::int32_t(view.halfEdge(view.halfEdgeOfVertex(h.vertex)).vertex));
    }
}

TEST(GeoHalfEdgeTest, TheCachedViewIsReusedUntilTopologyChanges)
{
    const GeoDetail detail = grid(2);
    const std::shared_ptr<const GeoHalfEdge> first = detail.halfEdges();
    EXPECT_EQ(first, detail.halfEdges());
    const GeoDetail copy = detail;
    EXPECT_EQ(first, copy.halfEdges());

    GeoDetailBuilder builder(detail);
    builder.setPointPosition(0, 1., 2., 3.);
    const GeoDetail moved = builder.finish();
    EXPECT_EQ(first, moved.halfEdges());

    GeoDetailBuilder editor(detail);
    editor.deletePrimitives(std::vector<GeoOffset> { detail.primitiveMap().offsetFromIndex(0) });
    const GeoDetail edited = editor.finish();
    const std::shared_ptr<const GeoHalfEdge> second = edited.halfEdges();
    EXPECT_NE(first, second);
    EXPECT_EQ(12u, second->halfEdgeCount());
    EXPECT_EQ(16u, first->halfEdgeCount());
}

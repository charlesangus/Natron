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
#include <chrono>
#include <cmath>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPlanarSurface.h"

NATRON_NAMESPACE_USING

namespace {

using Points = std::vector<GeoPlanarPoint>;

double
strokeArea(double radius, double length, int resolution)
{
    return 2. * radius * length + resolution * radius * radius * std::sin(M_PI / resolution);
}

std::size_t
holeCount(const GeoPlanarRegion& region)
{
    std::size_t count = 0;
    for (const GeoPlanarPolygon& polygon : region) {
        count += polygon.holes.size();
    }

    return count;
}

bool
ringContains(const GeoPlanarRing& ring, const GeoPlanarPoint& p)
{
    bool inside = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        if ((ring[i][1] > p[1]) != (ring[j][1] > p[1])) {
            const double x = ring[i][0] + (p[1] - ring[i][1]) * (ring[j][0] - ring[i][0]) / (ring[j][1] - ring[i][1]);
            if (p[0] < x) {
                inside = !inside;
            }
        }
    }

    return inside;
}

double
orient(const GeoPlanarPoint& a, const GeoPlanarPoint& b, const GeoPlanarPoint& c)
{
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

struct Edge {
    GeoPlanarPoint a;
    GeoPlanarPoint b;
    double minX;
    double maxX;
};

// Edges of any two rings, or two edges of one ring, that cross through each other's interiors.
std::size_t
properCrossings(const GeoPlanarRegion& region)
{
    std::vector<Edge> edges;
    for (const GeoPlanarPolygon& polygon : region) {
        std::vector<const GeoPlanarRing*> rings { &polygon.outer };
        for (const GeoPlanarRing& hole : polygon.holes) {
            rings.push_back(&hole);
        }
        for (const GeoPlanarRing* ring : rings) {
            for (std::size_t i = 0; i < ring->size(); ++i) {
                const GeoPlanarPoint& a = (*ring)[i];
                const GeoPlanarPoint& b = (*ring)[(i + 1) % ring->size()];
                edges.push_back(Edge { a, b, std::min(a[0], b[0]), std::max(a[0], b[0]) });
            }
        }
    }
    std::sort(edges.begin(), edges.end(), [](const Edge& l, const Edge& r) { return l.minX < r.minX; });
    std::size_t crossings = 0;
    const double eps = 1e-9;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        for (std::size_t j = i + 1; (j < edges.size()) && (edges[j].minX <= edges[i].maxX); ++j) {
            const Edge& e = edges[i];
            const Edge& f = edges[j];
            const double o1 = orient(e.a, e.b, f.a);
            const double o2 = orient(e.a, e.b, f.b);
            const double o3 = orient(f.a, f.b, e.a);
            const double o4 = orient(f.a, f.b, e.b);
            if ((((o1 > eps) && (o2 < -eps)) || ((o1 < -eps) && (o2 > eps))) && (((o3 > eps) && (o4 < -eps)) || ((o3 < -eps) && (o4 > eps)))) {
                ++crossings;
            }
        }
    }

    return crossings;
}

GeoPlanarRegion
paint(const GeoPlanarRegion& surface, const Points& points, double radius, int resolution = 8)
{
    return geoPlanarUnion(surface, geoPlanarStrokeOutline(points, radius, resolution));
}

GeoPlanarRegion
erase(const GeoPlanarRegion& surface, const Points& points, double radius, int resolution = 8)
{
    return geoPlanarSubtract(surface, geoPlanarStrokeOutline(points, radius, resolution));
}

} // anonymous namespace

TEST(GeoPlanarSurface, StraightStrokeIsRectangleAndTwoCaps)
{
    for (int resolution : { 4, 8, 16 }) {
        const GeoPlanarRegion region = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 10., 0. } }, 1., resolution);
        ASSERT_EQ(region.size(), 1u);
        EXPECT_EQ(region[0].holes.size(), 0u);
        EXPECT_NEAR(geoPlanarRegionArea(region), strokeArea(1., 10., resolution), 1e-4);
    }
    const GeoPlanarRegion through = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 2.5, 0. }, { 6., 0. }, { 10., 0. } }, 2.);
    ASSERT_EQ(through.size(), 1u);
    EXPECT_NEAR(geoPlanarRegionArea(through), strokeArea(2., 10., 8), 1e-4);
}

TEST(GeoPlanarSurface, SinglePointIsDisc)
{
    const GeoPlanarRegion disc = paint(GeoPlanarRegion(), Points { { 3., 4. } }, 2.);
    ASSERT_EQ(disc.size(), 1u);
    EXPECT_NEAR(geoPlanarRegionArea(disc), 8. * 4. * std::sin(M_PI / 8.), 1e-9);
    EXPECT_TRUE(geoPlanarRegionContains(disc, GeoPlanarPoint { 3., 4. }));
}

TEST(GeoPlanarSurface, ClosePointsAreDropped)
{
    const Points thinned = geoPlanarStrokeThin(Points { { 0., 0. }, { 0.05, 0. }, { 0.09, 0. }, { 0.5, 0. }, { 0.55, 0. } }, 1.);
    ASSERT_EQ(thinned.size(), 2u);
    EXPECT_EQ(thinned[0], (GeoPlanarPoint { 0., 0. }));
    EXPECT_EQ(thinned[1], (GeoPlanarPoint { 0.55, 0. }));
    EXPECT_EQ(geoPlanarStrokeThin(Points { { 1., 1. }, { 1.01, 1. } }, 1.).size(), 1u);
}

TEST(GeoPlanarSurface, OverlappingStrokesGiveUnionArea)
{
    GeoPlanarRegion surface = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 10., 0. } }, 1.);
    surface = paint(surface, Points { { 5., -5. }, { 5., 5. } }, 1.);
    ASSERT_EQ(surface.size(), 1u);
    EXPECT_EQ(holeCount(surface), 0u);
    EXPECT_NEAR(geoPlanarRegionArea(surface), 2. * strokeArea(1., 10., 8) - 4., 1e-4);
}

TEST(GeoPlanarSurface, EraseThroughMiddleSplits)
{
    GeoPlanarRegion surface = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 10., 0. } }, 1.);
    surface = erase(surface, Points { { 5., -3. }, { 5., 3. } }, 1.);
    EXPECT_EQ(surface.size(), 2u);
    EXPECT_EQ(holeCount(surface), 0u);
    EXPECT_NEAR(geoPlanarRegionArea(surface), strokeArea(1., 10., 8) - 4., 1e-4);
    EXPECT_FALSE(geoPlanarRegionContains(surface, GeoPlanarPoint { 5., 0. }));
    EXPECT_TRUE(geoPlanarRegionContains(surface, GeoPlanarPoint { 2., 0. }));
}

TEST(GeoPlanarSurface, EraseOnEmptySpaceChangesNothing)
{
    EXPECT_TRUE(erase(GeoPlanarRegion(), Points { { 0., 0. }, { 1., 0. } }, 1.).empty());
    const GeoPlanarRegion surface = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 10., 0. } }, 1.);
    const GeoPlanarRegion erased = erase(surface, Points { { 0., 20. }, { 10., 20. } }, 1.);
    EXPECT_NEAR(geoPlanarRegionArea(erased), geoPlanarRegionArea(surface), 1e-9);
}

TEST(GeoPlanarSurface, RingKeepsItsHole)
{
    const GeoPlanarRegion ring = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 10., 0. }, { 10., 10. }, { 0., 10. }, { 0., 0. } }, 1.);
    ASSERT_EQ(ring.size(), 1u);
    ASSERT_EQ(ring[0].holes.size(), 1u);
    EXPECT_NEAR(std::fabs(geoPlanarRingArea(ring[0].holes[0])), 64., 1e-6);
    EXPECT_GT(geoPlanarRingArea(ring[0].outer), 0.);
    EXPECT_LT(geoPlanarRingArea(ring[0].holes[0]), 0.);
    EXPECT_FALSE(geoPlanarRegionContains(ring, GeoPlanarPoint { 5., 5. }));
    EXPECT_TRUE(geoPlanarRegionContains(ring, GeoPlanarPoint { 5., 0. }));

    const GeoPlanarRing bridged = geoPlanarBridgeHoles(ring[0]);
    EXPECT_EQ(bridged.size(), ring[0].outer.size() + ring[0].holes[0].size() + 2);
    EXPECT_NEAR(geoPlanarRingArea(bridged), geoPlanarRegionArea(ring), 1e-9);
    const GeoPlanarRegion back = geoPlanarFromRings(std::vector<GeoPlanarRing> { bridged });
    ASSERT_EQ(back.size(), 1u);
    EXPECT_EQ(back[0].holes.size(), 1u);
    EXPECT_NEAR(geoPlanarRegionArea(back), geoPlanarRegionArea(ring), 1e-9);
}

TEST(GeoPlanarSurface, SelfCrossingStrokeIsFilledOnce)
{
    const Points points { { 0., 0. }, { 10., 0. }, { 5., 5. }, { 5., -5. } };
    const GeoPlanarRegion region = paint(GeoPlanarRegion(), points, 2.);
    ASSERT_EQ(region.size(), 1u);
    EXPECT_EQ(holeCount(region), 0u);
    EXPECT_TRUE(geoPlanarRegionContains(region, GeoPlanarPoint { 5., 0. }));
    double pieces = 0.;
    for (const GeoPlanarRing& piece : geoPlanarStrokePieces(points, 2., 8)) {
        pieces += geoPlanarRingArea(piece);
    }
    EXPECT_LT(geoPlanarRegionArea(region), pieces);
}

TEST(GeoPlanarSurface, BridgedPolygonsWithManyHoles)
{
    GeoPlanarRegion surface = paint(GeoPlanarRegion(), Points { { 0., 0. }, { 40., 0. } }, 10.);
    for (int i = 0; i < 6; ++i) {
        surface = erase(surface, Points { { 3. + 6. * i, (i % 2) ? 2. : -2. } }, 1.5);
    }
    ASSERT_EQ(surface.size(), 1u);
    ASSERT_EQ(surface[0].holes.size(), 6u);
    const GeoPlanarRing bridged = geoPlanarBridgeHoles(surface[0]);
    EXPECT_NEAR(geoPlanarRingArea(bridged), geoPlanarRegionArea(surface), 1e-6);
    const GeoPlanarRegion back = geoPlanarFromRings(std::vector<GeoPlanarRing> { bridged });
    ASSERT_EQ(back.size(), 1u);
    EXPECT_EQ(back[0].holes.size(), 6u);
    EXPECT_NEAR(geoPlanarRegionArea(back), geoPlanarRegionArea(surface), 1e-6);
}

TEST(GeoPlanarSurface, PlaneFrameIsRightHanded)
{
    std::array<double, 3> n, u, v;
    ASSERT_TRUE(geoPlanarFrame(std::array<double, 3> { 0., 2., 0. }, &n, &u, &v));
    const std::array<double, 3> cross { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(cross[i], n[i], 1e-12);
    }
    EXPECT_NEAR(n[1], 1., 1e-12);
    EXPECT_FALSE(geoPlanarFrame(std::array<double, 3> { 0., 0., 0. }, &n, &u, &v));
}

TEST(GeoPlanarSurface, RandomStrokesStayValid)
{
    std::mt19937 rng(1116);
    std::uniform_real_distribution<double> unit(0., 1.);
    const int resolution = 8;

    struct Stroke {
        Points points;
        double radius;
        bool erase;
    };
    std::vector<Stroke> strokes;
    for (int s = 0; s < 200; ++s) {
        Stroke stroke;
        stroke.radius = 1.5 + 2.5 * unit(rng);
        stroke.erase = (unit(rng) < 0.2);
        GeoPlanarPoint p { 100. * unit(rng), 100. * unit(rng) };
        const int count = 2 + int(unit(rng) * 4.);
        for (int k = 0; k < count; ++k) {
            stroke.points.push_back(p);
            p = GeoPlanarPoint { p[0] + 30. * (unit(rng) - 0.5), p[1] + 30. * (unit(rng) - 0.5) };
        }
        strokes.push_back(stroke);
    }

    GeoPlanarRegion surface;
    double lastMs = 0.;
    for (const Stroke& stroke : strokes) {
        const GeoPlanarRegion outline = geoPlanarStrokeOutline(stroke.points, stroke.radius, resolution);
        const auto start = std::chrono::steady_clock::now();
        surface = stroke.erase ? geoPlanarSubtract(surface, outline) : geoPlanarUnion(surface, outline);
        lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    EXPECT_LT(lastMs, 100.);
    ASSERT_FALSE(surface.empty());

    EXPECT_EQ(properCrossings(surface), 0u);
    for (const GeoPlanarPolygon& polygon : surface) {
        EXPECT_GT(geoPlanarRingArea(polygon.outer), 0.);
        for (const GeoPlanarRing& hole : polygon.holes) {
            EXPECT_LT(geoPlanarRingArea(hole), 0.);
        }
    }

    const double lo = -70.;
    const double step = 0.25;
    const int cells = 960;
    std::vector<char> covered(std::size_t(cells) * cells, 0);
    for (const Stroke& stroke : strokes) {
        for (const GeoPlanarRing& piece : geoPlanarStrokePieces(stroke.points, stroke.radius, resolution)) {
            double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
            for (const GeoPlanarPoint& p : piece) {
                minX = std::min(minX, p[0]);
                minY = std::min(minY, p[1]);
                maxX = std::max(maxX, p[0]);
                maxY = std::max(maxY, p[1]);
            }
            const int i0 = std::max(0, int(std::floor((minX - lo) / step)));
            const int i1 = std::min(cells - 1, int(std::ceil((maxX - lo) / step)));
            const int j0 = std::max(0, int(std::floor((minY - lo) / step)));
            const int j1 = std::min(cells - 1, int(std::ceil((maxY - lo) / step)));
            for (int j = j0; j <= j1; ++j) {
                for (int i = i0; i <= i1; ++i) {
                    const GeoPlanarPoint sample { lo + (i + 0.5) * step, lo + (j + 0.5) * step };
                    if (ringContains(piece, sample)) {
                        covered[std::size_t(j) * cells + i] = stroke.erase ? 0 : 1;
                    }
                }
            }
        }
    }
    std::size_t count = 0;
    for (char c : covered) {
        count += (c != 0);
    }
    const double sampled = double(count) * step * step;
    EXPECT_NEAR(geoPlanarRegionArea(surface), sampled, 0.01 * sampled);
}

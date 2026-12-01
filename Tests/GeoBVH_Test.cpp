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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 3> Vec3;

class Random {
public:
    explicit Random(std::uint32_t seed)
        : _state(seed)
    {
    }

    double next()
    {
        _state = _state * 1664525u + 1013904223u;
        return double(_state >> 8) / double(1u << 24);
    }

    Vec3 inBox(double size)
    {
        const double x = next() * size;
        const double y = next() * size;
        const double z = next() * size;
        return { x, y, z };
    }

    Vec3 direction()
    {
        for (;;) {
            const Vec3 d { 2. * next() - 1., 2. * next() - 1., 2. * next() - 1. };
            const double len2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
            if (len2 > 0.01 && len2 <= 1.) {
                return d;
            }
        }
    }

private:
    std::uint32_t _state;
};

Vec3
sub(const Vec3& a, const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

double
dot(const Vec3& a, const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a, const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
gap(const Vec3& a, const Vec3& b)
{
    const Vec3 d = sub(a, b);
    return std::sqrt(dot(d, d));
}

struct Soup {
    GeoDetail detail;
    std::vector<std::array<Vec3, 3>> triangles;
};

Soup
makeSoup(std::size_t count, std::uint32_t seed)
{
    Random random(seed);
    Soup soup;
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(3 * count));
    std::vector<GeoOffset> points;
    for (std::size_t t = 0; t < count; ++t) {
        const Vec3 base = random.inBox(10.);
        std::array<Vec3, 3> tri;
        for (int c = 0; c < 3; ++c) {
            const Vec3 offset = random.inBox(1.5);
            // P is stored as float32, so the brute-force reference must see the same rounded corners the BVH reads.
            tri[std::size_t(c)] = { double(float(base[0] + offset[0] - 0.75)), double(float(base[1] + offset[1] - 0.75)),
                                    double(float(base[2] + offset[2] - 0.75)) };
            const GeoOffset point = first + GeoOffset(3 * t) + c;
            builder.setPointPosition(point, tri[std::size_t(c)][0], tri[std::size_t(c)][1], tri[std::size_t(c)][2]);
            points.push_back(point);
        }
        soup.triangles.push_back(tri);
    }
    const std::vector<std::int32_t> counts(count, 3);
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, points);
    soup.detail = builder.finish();
    return soup;
}

bool
bruteRay(const std::array<Vec3, 3>& p, const Vec3& origin, const Vec3& direction, double& t)
{
    const Vec3 e1 = sub(p[1], p[0]);
    const Vec3 e2 = sub(p[2], p[0]);
    const Vec3 n = cross(e1, e2);
    const double denom = dot(n, direction);
    if (denom == 0.) {
        return false;
    }
    t = dot(n, sub(p[0], origin)) / denom;
    if (t < 0.) {
        return false;
    }
    const Vec3 q { origin[0] + t * direction[0], origin[1] + t * direction[1], origin[2] + t * direction[2] };
    for (int k = 0; k < 3; ++k) {
        const Vec3& a = p[std::size_t(k)];
        const Vec3& b = p[std::size_t((k + 1) % 3)];
        if (dot(cross(sub(b, a), sub(q, a)), n) < 0.) {
            return false;
        }
    }
    return true;
}

Vec3
closestOnSegment(const Vec3& a, const Vec3& b, const Vec3& q)
{
    const Vec3 ab = sub(b, a);
    const double s = std::clamp(dot(sub(q, a), ab) / dot(ab, ab), 0., 1.);
    return { a[0] + s * ab[0], a[1] + s * ab[1], a[2] + s * ab[2] };
}

double
bruteDistance(const std::array<Vec3, 3>& p, const Vec3& q)
{
    const Vec3 n = cross(sub(p[1], p[0]), sub(p[2], p[0]));
    const double along = dot(sub(q, p[0]), n) / dot(n, n);
    const Vec3 onPlane { q[0] - along * n[0], q[1] - along * n[1], q[2] - along * n[2] };
    bool inside = true;
    for (int k = 0; k < 3 && inside; ++k) {
        const Vec3& a = p[std::size_t(k)];
        const Vec3& b = p[std::size_t((k + 1) % 3)];
        inside = dot(cross(sub(b, a), sub(onPlane, a)), n) >= 0.;
    }
    if (inside) {
        return gap(onPlane, q);
    }
    double best = std::numeric_limits<double>::infinity();
    for (int k = 0; k < 3; ++k) {
        best = std::min(best, gap(closestOnSegment(p[std::size_t(k)], p[std::size_t((k + 1) % 3)], q), q));
    }
    return best;
}

GeoDetail
polygons(const std::vector<std::vector<Vec3>>& outlines)
{
    GeoDetailBuilder builder;
    for (const std::vector<Vec3>& outline : outlines) {
        const GeoOffset first = builder.appendPoints(GeoIndex(outline.size()));
        std::vector<GeoOffset> points;
        for (std::size_t k = 0; k < outline.size(); ++k) {
            builder.setPointPosition(first + GeoOffset(k), outline[k][0], outline[k][1], outline[k][2]);
            points.push_back(first + GeoOffset(k));
        }
        builder.appendPrimitive(eGeoPrimitivePolygon, points);
    }
    return builder.finish();
}

} // namespace

TEST(GeoBVHTest, RayHitsMatchBruteForceOnRandomTriangles)
{
    const Soup soup = makeSoup(20000, 17u);
    const GeoBVH bvh(soup.detail);
    ASSERT_EQ(soup.triangles.size(), bvh.triangleCount());

    Random random(23u);
    int hits = 0;
    std::vector<GeoBVH::Hit> all;
    for (int r = 0; r < 300; ++r) {
        const Vec3 origin = random.inBox(10.);
        const Vec3 direction = random.direction();
        GeoIndex expected = -1;
        double expectedT = std::numeric_limits<double>::infinity();
        std::size_t expectedCount = 0;
        for (std::size_t k = 0; k < soup.triangles.size(); ++k) {
            double t;
            if (!bruteRay(soup.triangles[k], origin, direction, t)) {
                continue;
            }
            ++expectedCount;
            if (t < expectedT) {
                expectedT = t;
                expected = GeoIndex(k);
            }
        }
        const GeoBVH::Hit hit = bvh.intersect(origin, direction);
        ASSERT_EQ(expected, hit.primitive) << "ray " << r;
        bvh.intersectAll(origin, direction, std::numeric_limits<double>::infinity(), all);
        EXPECT_EQ(expectedCount, all.size()) << "ray " << r;
        if (expected < 0) {
            continue;
        }
        ++hits;
        EXPECT_NEAR(expectedT, hit.distance, 1e-9) << "ray " << r;
        const Vec3 along { origin[0] + hit.distance * direction[0], origin[1] + hit.distance * direction[1],
                           origin[2] + hit.distance * direction[2] };
        EXPECT_NEAR(0., gap(along, hit.position), 1e-9) << "ray " << r;
        Vec3 atUV;
        ASSERT_TRUE(bvh.position(hit.primitive, hit.uv, atUV));
        EXPECT_NEAR(0., gap(atUV, hit.position), 1e-9) << "ray " << r;
        ASSERT_FALSE(all.empty());
        EXPECT_EQ(expected, all.front().primitive);
        for (std::size_t k = 1; k < all.size(); ++k) {
            EXPECT_LE(all[k - 1].distance, all[k].distance);
        }

        const GeoBVH::Hit short_ = bvh.intersect(origin, direction, expectedT * 0.5);
        if (short_.primitive >= 0) {
            EXPECT_LE(short_.distance, expectedT * 0.5);
        }
    }
    EXPECT_GT(hits, 50);
}

TEST(GeoBVHTest, ClosestPointsMatchBruteForceOnRandomTriangles)
{
    const Soup soup = makeSoup(20000, 31u);
    const std::shared_ptr<const GeoBVH> bvh = GeoBVH::forDetail(soup.detail);
    ASSERT_NE(nullptr, bvh.get());

    Random random(41u);
    for (int q = 0; q < 300; ++q) {
        const Vec3 p = random.inBox(12.);
        GeoIndex expected = -1;
        double expectedD = std::numeric_limits<double>::infinity();
        for (std::size_t k = 0; k < soup.triangles.size(); ++k) {
            const double d = bruteDistance(soup.triangles[k], p);
            if (d < expectedD) {
                expectedD = d;
                expected = GeoIndex(k);
            }
        }
        const GeoBVH::Hit hit = bvh->closest(p);
        ASSERT_EQ(expected, hit.primitive) << "query " << q;
        EXPECT_NEAR(expectedD, hit.distance, 1e-9) << "query " << q;
        EXPECT_NEAR(expectedD, gap(hit.position, p), 1e-9) << "query " << q;
        Vec3 atUV;
        ASSERT_TRUE(bvh->position(hit.primitive, hit.uv, atUV));
        EXPECT_NEAR(0., gap(atUV, hit.position), 1e-9) << "query " << q;

        EXPECT_EQ(-1, bvh->closest(p, expectedD * 0.99).primitive) << "query " << q;
        EXPECT_EQ(expected, bvh->closest(p, expectedD * 1.01).primitive) << "query " << q;
    }
}

TEST(GeoBVHTest, AConcavePolygonIsHitOnlyInsideItsOutline)
{
    // An L in the XY plane: the square [1, 2] x [1, 2] is its notch.
    const GeoDetail detail = polygons({ { { 0., 0., 0. }, { 2., 0., 0. }, { 2., 1., 0. }, { 1., 1., 0. }, { 1., 2., 0. }, { 0., 2., 0. } } });
    const GeoBVH bvh(detail);
    ASSERT_EQ(4u, bvh.triangleCount());

    EXPECT_EQ(-1, bvh.intersect({ 1.5, 1.5, 1. }, { 0., 0., -1. }).primitive);
    for (const Vec3& inside : { Vec3 { 0.5, 0.5, 1. }, Vec3 { 1.5, 0.5, 1. }, Vec3 { 0.5, 1.5, 1. } }) {
        const GeoBVH::Hit hit = bvh.intersect(inside, { 0., 0., -1. });
        ASSERT_EQ(0, hit.primitive);
        EXPECT_NEAR(1., hit.distance, 1e-12);
        Vec3 atUV;
        ASSERT_TRUE(bvh.position(0, hit.uv, atUV));
        EXPECT_NEAR(0., gap(atUV, hit.position), 1e-12);
    }
    const GeoBVH::Hit notch = bvh.closest({ 1.75, 1.5, 0. });
    ASSERT_EQ(0, notch.primitive);
    EXPECT_NEAR(0.5, notch.distance, 1e-12);
}

TEST(GeoBVHTest, AConcavePolygonFacingYIsHitOnlyInsideItsOutline)
{
    // An L in the XZ plane: the square [1, 2] x [1, 2] is its notch.
    const GeoDetail detail = polygons({ { { 0., 0., 0. }, { 2., 0., 0. }, { 2., 0., 1. }, { 1., 0., 1. }, { 1., 0., 2. }, { 0., 0., 2. } } });
    const GeoBVH bvh(detail);
    ASSERT_EQ(4u, bvh.triangleCount());

    EXPECT_EQ(-1, bvh.intersect({ 1.5, 1., 1.5 }, { 0., -1., 0. }).primitive);
    for (const Vec3& inside : { Vec3 { 0.5, 1., 0.5 }, Vec3 { 1.5, 1., 0.5 }, Vec3 { 0.5, 1., 1.5 } }) {
        const GeoBVH::Hit hit = bvh.intersect(inside, { 0., -1., 0. });
        ASSERT_EQ(0, hit.primitive);
        EXPECT_NEAR(1., hit.distance, 1e-12);
    }
}

TEST(GeoBVHTest, PrimitiveUVPlacesTriangleAndQuadCornersOnTheUnitSquare)
{
    const GeoDetail detail = polygons({ { { 0., 0., 0. }, { 2., 0., 0. }, { 0., 3., 0. } },
                                        { { 5., 0., 0. }, { 6., 0., 0. }, { 6., 1., 1. }, { 5., 1., 1. } } });
    const GeoBVH bvh(detail);
    Vec3 p;
    ASSERT_TRUE(bvh.position(0, { 1., 0. }, p));
    EXPECT_NEAR(0., gap(p, { 2., 0., 0. }), 1e-12);
    ASSERT_TRUE(bvh.position(0, { 0., 1. }, p));
    EXPECT_NEAR(0., gap(p, { 0., 3., 0. }), 1e-12);
    ASSERT_TRUE(bvh.position(0, { 0.25, 0.25 }, p));
    EXPECT_NEAR(0., gap(p, { 0.5, 0.75, 0. }), 1e-12);
    ASSERT_TRUE(bvh.position(1, { 0., 0. }, p));
    EXPECT_NEAR(0., gap(p, { 5., 0., 0. }), 1e-12);
    ASSERT_TRUE(bvh.position(1, { 1., 1. }, p));
    EXPECT_NEAR(0., gap(p, { 6., 1., 1. }), 1e-12);
    ASSERT_TRUE(bvh.position(1, { 0.5, 0.5 }, p));
    EXPECT_NEAR(0., gap(p, { 5.5, 0.5, 0.5 }), 1e-12);

    std::array<GeoOffset, 3> vertices;
    std::array<double, 3> weights;
    ASSERT_TRUE(bvh.vertexWeights(1, { 1., 0. }, vertices, weights));
    double sum = 0.;
    for (std::size_t k = 0; k < 3; ++k) {
        sum += weights[k];
        if (weights[k] > 0.5) {
            EXPECT_EQ(detail.primitiveVertices(detail.primitiveMap().offsetFromIndex(1)).start + 1, vertices[k]);
        }
    }
    EXPECT_NEAR(1., sum, 1e-12);
    EXPECT_FALSE(bvh.vertexWeights(2, { 0., 0. }, vertices, weights));
    EXPECT_FALSE(bvh.vertexWeights(-1, { 0., 0. }, vertices, weights));
}

TEST(GeoBVHTest, AGroupLimitsTheSearchToItsPrimitives)
{
    const GeoDetail source = polygons({ { { 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. } },
                                        { { 0., 0., 5. }, { 1., 0., 5. }, { 0., 1., 5. } } });
    GeoDetailBuilder builder(source);
    builder.addGroup(eGeoAttribClassPrimitive, "far").add(source.primitiveMap().offsetFromIndex(1));
    const GeoDetail detail = builder.finish();
    const GeoElementGroup* far = detail.findGroup(eGeoAttribClassPrimitive, "far");
    ASSERT_NE(nullptr, far);

    const GeoBVH bvh(detail);
    EXPECT_EQ(0, bvh.closest({ 0.2, 0.2, 1. }).primitive);
    const GeoBVH::Hit hit = bvh.closest({ 0.2, 0.2, 1. }, std::numeric_limits<double>::infinity(), far);
    EXPECT_EQ(1, hit.primitive);
    EXPECT_NEAR(4., hit.distance, 1e-12);
    EXPECT_EQ(1, bvh.intersect({ 0.2, 0.2, -1. }, { 0., 0., 1. }, std::numeric_limits<double>::infinity(), far).primitive);
}

TEST(GeoBVHTest, GeometryWithoutPolygonsAlwaysMisses)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(3);
    builder.setPointPosition(first + 1, 1., 0., 0.);
    builder.setPointPosition(first + 2, 0., 1., 0.);
    const GeoOffset line[] = { first, first + 1, first + 2 };
    builder.appendPrimitive(eGeoPrimitivePolyline, line);
    const GeoDetail detail = builder.finish();

    for (const GeoDetail* d : { &detail, static_cast<const GeoDetail*>(nullptr) }) {
        const GeoDetail empty;
        const GeoBVH bvh(d ? *d : empty);
        EXPECT_EQ(0u, bvh.triangleCount());
        EXPECT_EQ(-1, bvh.intersect({ 0.2, 0.2, 1. }, { 0., 0., -1. }).primitive);
        EXPECT_EQ(-1, bvh.closest({ 0.2, 0.2, 1. }).primitive);
        std::vector<GeoBVH::Hit> all;
        bvh.intersectAll({ 0.2, 0.2, 1. }, { 0., 0., -1. }, 10., all);
        EXPECT_TRUE(all.empty());
        Vec3 p;
        EXPECT_FALSE(bvh.position(0, { 0., 0. }, p));
    }
}

TEST(GeoBVHTest, TheDetailCachesItsBVHUntilPMoves)
{
    const Soup soup = makeSoup(100, 3u);
    const std::shared_ptr<const GeoBVH> bvh = GeoBVH::forDetail(soup.detail);
    EXPECT_EQ(bvh.get(), GeoBVH::forDetail(soup.detail).get());
    const GeoDetail copy = soup.detail;
    EXPECT_EQ(bvh.get(), GeoBVH::forDetail(copy).get());

    GeoDetailBuilder builder(soup.detail);
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "mass", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    const GeoDetail withAttribute = builder.finish();
    EXPECT_EQ(bvh.get(), GeoBVH::forDetail(withAttribute).get());

    GeoDetailBuilder mover(soup.detail);
    mover.setPointPosition(0, 100., 100., 100.);
    const GeoDetail moved = mover.finish();
    const std::shared_ptr<const GeoBVH> rebuilt = GeoBVH::forDetail(moved);
    EXPECT_NE(bvh.get(), rebuilt.get());
    EXPECT_EQ(0, rebuilt->closest({ 100., 100., 100. }).primitive);
}

TEST(GeoBVHTest, ARayAlongMinusXFromTwoHitsTheUnitSphereAtOne)
{
    GeoShapeParams params;
    params.shape = eGeoShapeSphere;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    const GeoDetail sphere = builder.finish();
    const GeoBVH bvh(sphere);

    const GeoBVH::Hit hit = bvh.intersect({ 2., 0., 0. }, { -1., 0., 0. });
    ASSERT_GE(hit.primitive, 0);
    EXPECT_NEAR(1., hit.position[0], 0.01);
    EXPECT_NEAR(1., hit.distance, 0.01);

    std::vector<GeoBVH::Hit> all;
    bvh.intersectAll({ 2., 0., 0. }, { -1., 0., 0. }, std::numeric_limits<double>::infinity(), all);
    ASSERT_GE(all.size(), 2u);
    EXPECT_NEAR(1., all.front().position[0], 0.01);
    EXPECT_NEAR(-1., all.back().position[0], 0.01);

    const GeoBVH::Hit closest = bvh.closest({ 2., 0., 0. });
    ASSERT_GE(closest.primitive, 0);
    EXPECT_NEAR(1., closest.distance, 0.01);
}

TEST(GeoBVHTest, FarthestHitFindsTheFarCrossingOfAFoldedPolygon)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    builder.setPointPosition(first, 0., 0., 0.);
    builder.setPointPosition(first + 1, 1., 0.2, 0.);
    builder.setPointPosition(first + 2, 1., 1., 2.);
    builder.setPointPosition(first + 3, 1., 0.4, 3.);
    const GeoOffset quad[] = { first, first + 1, first + 2, first + 3 };
    builder.appendPrimitive(eGeoPrimitivePolygon, quad);
    const GeoDetail detail = builder.finish();
    const GeoBVH bvh(detail);

    const GeoBVH::Hit nearest = bvh.intersect({ 0.9, 0.6, 10. }, { 0., 0., -1. });
    const GeoBVH::Hit farthest = bvh.intersectFarthest({ 0.9, 0.6, 10. }, { 0., 0., -1. });
    ASSERT_GE(nearest.primitive, 0);
    ASSERT_GE(farthest.primitive, 0);
    EXPECT_NEAR(2.3, nearest.position[2], 1e-6);
    EXPECT_NEAR(1.05, farthest.position[2], 1e-6);
    EXPECT_EQ(-1, bvh.intersectFarthest({ 5., 5., 10. }, { 0., 0., -1. }).primitive);
}

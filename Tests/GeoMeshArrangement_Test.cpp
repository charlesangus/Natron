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

#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <vector>

#include <gtest/gtest.h>

#include <exact_predicates.h>

#include "Engine/Geo/GeoMeshArrangement.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<double, 3> Vec3;

/** @brief Unit cubes at @p origins with outward faces; cube i is operand i. */
GeoDetail
cubes(const std::vector<Vec3>& origins)
{
    GeoDetailBuilder builder;
    const int faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (const Vec3& o : origins) {
        const GeoOffset first = builder.appendPoints(8);
        for (int i = 0; i < 8; ++i) {
            builder.setPointPosition(first + i, o[0] + (i & 1), o[1] + ((i >> 1) & 1), o[2] + ((i >> 2) & 1));
        }
        for (const auto& f : faces) {
            counts.push_back(4);
            for (int c : f) {
                corners.push_back(first + c);
            }
        }
    }
    const GeoOffset firstPrim = builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttributeDesc desc;
    desc.name = "operand";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& operand = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    for (std::size_t i = 0; i < counts.size(); ++i) {
        operand.set<std::int32_t>(std::size_t(firstPrim) + i, std::int32_t(i / 6));
    }

    return builder.finish();
}

bool
everyEdgeEven(const GeoMeshArrangement& a)
{
    for (const GeoMeshArrangement::Edge& e : a.edges) {
        if (e.triangleCount % 2 != 0) {
            return false;
        }
    }

    return true;
}

/** @brief Number of connected seam components; @p allDegreeTwo tells whether every seam point has two seam edges. */
int
seamComponents(const GeoMeshArrangement& a,
               bool& allDegreeTwo)
{
    std::map<std::int32_t, std::vector<std::int32_t>> adjacency;
    for (const GeoMeshArrangement::Edge& e : a.edges) {
        if (e.seam) {
            adjacency[e.points[0]].push_back(e.points[1]);
            adjacency[e.points[1]].push_back(e.points[0]);
        }
    }
    allDegreeTwo = true;
    for (const auto& entry : adjacency) {
        allDegreeTwo = allDegreeTwo && entry.second.size() == 2;
    }
    std::set<std::int32_t> seen;
    int components = 0;
    for (const auto& entry : adjacency) {
        if (seen.count(entry.first)) {
            continue;
        }
        ++components;
        std::vector<std::int32_t> stack(1, entry.first);
        while (!stack.empty()) {
            const std::int32_t p = stack.back();
            stack.pop_back();
            if (!seen.insert(p).second) {
                continue;
            }
            for (std::int32_t q : adjacency[p]) {
                stack.push_back(q);
            }
        }
    }

    return components;
}

/** @brief Edges of one output triangle that pass through the interior of another, decided exactly. */
int
crossingCount(const GeoMeshArrangement& a)
{
    int crossings = 0;
    for (std::size_t i = 0; i < a.triangles.size(); ++i) {
        const auto& t = a.triangles[i].points;
        for (std::size_t j = 0; j < a.triangles.size(); ++j) {
            if (i == j) {
                continue;
            }
            const auto& u = a.triangles[j].points;
            const double* u0 = a.points[std::size_t(u[0])].data();
            const double* u1 = a.points[std::size_t(u[1])].data();
            const double* u2 = a.points[std::size_t(u[2])].data();
            for (int k = 0; k < 3; ++k) {
                const double* p = a.points[std::size_t(t[std::size_t(k)])].data();
                const double* q = a.points[std::size_t(t[std::size_t((k + 1) % 3)])].data();
                const double sp = pred_orient3d(u0, u1, u2, p);
                const double sq = pred_orient3d(u0, u1, u2, q);
                if (!((sp > 0. && sq < 0.) || (sp < 0. && sq > 0.))) {
                    continue;
                }
                const double o0 = pred_orient3d(p, q, u0, u1);
                const double o1 = pred_orient3d(p, q, u1, u2);
                const double o2 = pred_orient3d(p, q, u2, u0);
                if ((o0 > 0. && o1 > 0. && o2 > 0.) || (o0 < 0. && o1 < 0. && o2 < 0.)) {
                    ++crossings;
                }
            }
        }
    }

    return crossings;
}

/** @brief Random triangles; odd seeds put corners on a coarse grid to provoke degenerate contacts. */
GeoMeshArrangementInput
randomTriangles(unsigned seed,
                int count)
{
    std::mt19937 rng(seed);
    auto coordinate = [&]() {
        return seed % 2 ? double(rng() % 8) / 4. : double(rng()) / 4294967296.;
    };
    GeoMeshArrangementInput input;
    for (int t = 0; t < count; ++t) {
        GeoMeshArrangementInput::Triangle tri;
        for (int c = 0; c < 3; ++c) {
            tri.points[std::size_t(c)] = std::int32_t(input.positions.size());
            const double x = coordinate();
            const double y = coordinate();
            const double z = coordinate();
            input.positions.push_back({ x, y, z });
        }
        tri.operand = t % 2;
        input.triangles.push_back(tri);
    }

    return input;
}

bool
identical(const GeoMeshArrangement& a,
          const GeoMeshArrangement& b)
{
    if (a.points != b.points || a.triangles.size() != b.triangles.size() || a.edges.size() != b.edges.size() || a.patches != b.patches) {
        return false;
    }
    for (std::size_t t = 0; t < a.triangles.size(); ++t) {
        if (a.triangles[t].points != b.triangles[t].points || a.triangles[t].weights != b.triangles[t].weights || a.triangles[t].sourceTriangle != b.triangles[t].sourceTriangle) {
            return false;
        }
    }
    for (std::size_t e = 0; e < a.edges.size(); ++e) {
        if (a.edges[e].points != b.edges[e].points || a.edges[e].seam != b.edges[e].seam || a.edges[e].triangleCount != b.edges[e].triangleCount) {
            return false;
        }
    }

    return true;
}
} // namespace

TEST(GeoMeshArrangement, InputTriangulatesQuadsAndReadsOperand)
{
    const GeoMeshArrangementInput input = geoMeshArrangementInput(cubes({ { 0., 0., 0. }, { 3., 0., 0. } }));
    EXPECT_EQ(input.positions.size(), 16u);
    ASSERT_EQ(input.triangles.size(), 24u);
    EXPECT_EQ(input.triangles.front().operand, 0);
    EXPECT_EQ(input.triangles.back().operand, 1);
    EXPECT_EQ(input.triangles[0].primitive, input.triangles[1].primitive);
}

TEST(GeoMeshArrangement, DisjointCubesPassThrough)
{
    const GeoMeshArrangement a = geoMeshArrangement(geoMeshArrangementInput(cubes({ { 0., 0., 0. }, { 3., 0., 0. } })));
    EXPECT_EQ(a.triangles.size(), 24u);
    EXPECT_EQ(a.points.size(), 16u);
    EXPECT_TRUE(everyEdgeEven(a));
    for (const GeoMeshArrangement::Edge& e : a.edges) {
        EXPECT_FALSE(e.seam);
    }
    EXPECT_EQ(a.patchCount, 2);
}

TEST(GeoMeshArrangement, OverlappingCubesAreWatertightWithOneSeamLoop)
{
    const GeoMeshArrangement a = geoMeshArrangement(geoMeshArrangementInput(cubes({ { 0., 0., 0. }, { 0.5, 0.5, 0.5 } })));
    EXPECT_EQ(a.failedTriangles, 0);
    EXPECT_EQ(a.degenerateTriangles, 0);
    EXPECT_TRUE(everyEdgeEven(a));
    bool allDegreeTwo = false;
    EXPECT_EQ(seamComponents(a, allDegreeTwo), 1);
    EXPECT_TRUE(allDegreeTwo);
    EXPECT_EQ(crossingCount(a), 0);
    // Each cube's surface splits into the part inside the other cube and the part outside it.
    EXPECT_EQ(a.patchCount, 4);
    for (const GeoMeshArrangement::Triangle& t : a.triangles) {
        for (const auto& w : t.weights) {
            EXPECT_NEAR(w[0] + w[1] + w[2], 1., 1e-12);
        }
    }
}

TEST(GeoMeshArrangement, CoplanarOverlapLeavesNoSlivers)
{
    const GeoMeshArrangement a = geoMeshArrangement(geoMeshArrangementInput(cubes({ { 0., 0., 0. }, { 0.5, 0., 0. } })));
    EXPECT_EQ(a.failedTriangles, 0);
    EXPECT_TRUE(everyEdgeEven(a));
    ASSERT_FALSE(a.triangles.empty());
    for (std::size_t t = 0; t < a.triangles.size(); ++t) {
        EXPECT_GE(a.triangleArea(std::int32_t(t)), 1e-12);
    }
    EXPECT_EQ(crossingCount(a), 0);
}

class GeoMeshArrangementFuzz
    : public ::testing::TestWithParam<unsigned> {
};

TEST_P(GeoMeshArrangementFuzz, NoOutputTrianglesCross)
{
    const GeoMeshArrangementInput input = randomTriangles(GetParam(), 24);
    GeoMeshArrangementOptions options;
    options.maxThreads = 1;
    const GeoMeshArrangement a = geoMeshArrangement(input, options);
    EXPECT_EQ(a.failedTriangles, 0);
    EXPECT_EQ(crossingCount(a), 0);
}

TEST_P(GeoMeshArrangementFuzz, ResultDoesNotDependOnThreadsOrPairSearch)
{
    const GeoMeshArrangementInput input = randomTriangles(GetParam(), 24);
    GeoMeshArrangementOptions serial;
    serial.maxThreads = 1;
    GeoMeshArrangementOptions threaded;
    threaded.maxThreads = 4;
    GeoMeshArrangementOptions brute;
    brute.maxThreads = 3;
    brute.bruteForcePairs = true;
    const GeoMeshArrangement a = geoMeshArrangement(input, serial);
    EXPECT_TRUE(identical(a, geoMeshArrangement(input, threaded)));
    EXPECT_TRUE(identical(a, geoMeshArrangement(input, brute)));
}

INSTANTIATE_TEST_CASE_P(Seeds, GeoMeshArrangementFuzz, ::testing::Values(1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u));

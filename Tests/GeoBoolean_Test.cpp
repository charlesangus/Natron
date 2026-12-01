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
#include <cstdint>
#include <map>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoBoolean.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_USING

static_assert(GeoBoolean::kNodeSpec.outputKind == eDataKindGeometry, "GeoBoolean produces geometry");

namespace {

typedef std::array<double, 3> Vec3;

void
appendBox(GeoDetailBuilder& builder,
          const Vec3& lo,
          const Vec3& hi)
{
    const GeoOffset first = builder.appendPoints(8);
    for (int i = 0; i < 8; ++i) {
        builder.setPointPosition(first + i, (i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]);
    }
    const int faces[6][4] = {
        { 0, 2, 3, 1 },
        { 4, 5, 7, 6 },
        { 0, 1, 5, 4 },
        { 2, 6, 7, 3 },
        { 0, 4, 6, 2 },
        { 1, 3, 7, 5 },
    };
    std::vector<std::int32_t> counts(6, 4);
    std::vector<GeoOffset> corners;
    for (const auto& face : faces) {
        for (int c : face) {
            corners.push_back(first + c);
        }
    }
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
}

GeoDetailConstPtr
box(const Vec3& lo,
    const Vec3& hi)
{
    GeoDetailBuilder builder;
    appendBox(builder, lo, hi);

    return std::make_shared<const GeoDetail>(builder.finish());
}

std::vector<GeoOffset>
polygonPoints(const GeoDetail& d,
              GeoOffset prim)
{
    const GeoVertexRange range = d.primitiveVertices(prim);
    std::vector<GeoOffset> pts;
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        pts.push_back(d.vertexPoint(v));
    }

    return pts;
}

std::vector<GeoOffset>
livePrimitives(const GeoDetail& d)
{
    std::vector<GeoOffset> prims;
    d.primitiveMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        prims.push_back(offset);
    });

    return prims;
}

double
signedVolume(const GeoDetail& d,
             const std::vector<GeoOffset>& prims)
{
    double volume = 0.;
    for (GeoOffset prim : prims) {
        const std::vector<GeoOffset> pts = polygonPoints(d, prim);
        const Vec3 p0 = d.pointPosition(pts[0]);
        for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
            const Vec3 p1 = d.pointPosition(pts[i]);
            const Vec3 p2 = d.pointPosition(pts[i + 1]);
            volume += (p0[0] * (p1[1] * p2[2] - p1[2] * p2[1]) + p0[1] * (p1[2] * p2[0] - p1[0] * p2[2]) + p0[2] * (p1[0] * p2[1] - p1[1] * p2[0])) / 6.;
        }
    }

    return volume;
}

double
signedVolume(const GeoDetail& d)
{
    return signedVolume(d, livePrimitives(d));
}

double
area(const GeoDetail& d,
     GeoOffset prim)
{
    const std::vector<GeoOffset> pts = polygonPoints(d, prim);
    Vec3 n = { 0., 0., 0. };
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const Vec3 a = d.pointPosition(pts[i]);
        const Vec3 b = d.pointPosition(pts[(i + 1) % pts.size()]);
        n[0] += a[1] * b[2] - a[2] * b[1];
        n[1] += a[2] * b[0] - a[0] * b[2];
        n[2] += a[0] * b[1] - a[1] * b[0];
    }

    return 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

// Closed and consistently wound: every directed edge is matched by exactly one reversed edge.
bool
isClosed(const GeoDetail& d,
         const std::vector<GeoOffset>& prims)
{
    std::map<std::pair<GeoOffset, GeoOffset>, int> directed;
    for (GeoOffset prim : prims) {
        const std::vector<GeoOffset> pts = polygonPoints(d, prim);
        for (std::size_t i = 0; i < pts.size(); ++i) {
            ++directed[{ pts[i], pts[(i + 1) % pts.size()] }];
        }
    }
    for (const auto& [edge, count] : directed) {
        const auto reverse = directed.find({ edge.second, edge.first });
        if (count != 1 || reverse == directed.end() || reverse->second != 1) {
            return false;
        }
    }

    return !directed.empty();
}

bool
isClosed(const GeoDetail& d)
{
    return isClosed(d, livePrimitives(d));
}

// Primitives grouped by the points they share.
std::vector<std::vector<GeoOffset>>
components(const GeoDetail& d)
{
    const std::vector<GeoOffset> prims = livePrimitives(d);
    std::vector<std::size_t> parent(prims.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&](std::size_t x) {
        while (parent[x] != x) {
            x = parent[x] = parent[parent[x]];
        }

        return x;
    };
    std::map<GeoOffset, std::size_t> owner;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        for (GeoOffset pt : polygonPoints(d, prims[i])) {
            const auto [it, inserted] = owner.try_emplace(pt, i);
            if (!inserted) {
                parent[find(i)] = find(it->second);
            }
        }
    }
    std::map<std::size_t, std::vector<GeoOffset>> byRoot;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        byRoot[find(i)].push_back(prims[i]);
    }
    std::vector<std::vector<GeoOffset>> out;
    for (auto& [root, members] : byRoot) {
        out.push_back(std::move(members));
    }

    return out;
}

GeoDetail
run(const GeoDetailConstPtr& a,
    const GeoDetailConstPtr& b,
    const GeoBooleanParams& p)
{
    GeoDetail out;
    std::string error;
    std::vector<std::string> warnings;
    std::vector<std::string> notes;
    EXPECT_TRUE(GeoBoolean::apply(a, b, p, &out, &error, &warnings, &notes)) << error;
    for (const std::string& w : warnings) {
        ADD_FAILURE() << "unexpected warning: " << w;
    }

    return out;
}

GeoBooleanParams
operation(GeoBooleanOperationEnum op)
{
    GeoBooleanParams p;
    p.operation = op;

    return p;
}

const double kTolerance = 1e-4;

const GeoDetailConstPtr&
unitCube()
{
    static const GeoDetailConstPtr cube = box({ 0., 0., 0. }, { 1., 1., 1. });

    return cube;
}

const GeoDetailConstPtr&
offsetCube()
{
    static const GeoDetailConstPtr cube = box({ 0.5, 0.5, 0.5 }, { 1.5, 1.5, 1.5 });

    return cube;
}

} // namespace

TEST(GeoBoolean, UnionOfOffsetCubes)
{
    const GeoDetail out = run(unitCube(), offsetCube(), operation(eGeoBooleanOperationUnion));
    EXPECT_NEAR(signedVolume(out), 1.875, kTolerance);
    EXPECT_TRUE(isClosed(out));
}

TEST(GeoBoolean, UnionWithoutDetriangulating)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationUnion);
    p.detriangulate = eGeoBooleanDetriangulateNone;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    EXPECT_NEAR(signedVolume(out), 1.875, kTolerance);
    EXPECT_TRUE(isClosed(out));
    for (GeoOffset prim : livePrimitives(out)) {
        EXPECT_EQ(out.primitiveVertices(prim).count, 3);
    }
}

TEST(GeoBoolean, IntersectOfOffsetCubes)
{
    const GeoDetail out = run(unitCube(), offsetCube(), operation(eGeoBooleanOperationIntersect));
    EXPECT_NEAR(signedVolume(out), 0.125, kTolerance);
    EXPECT_TRUE(isClosed(out));
}

TEST(GeoBoolean, SubtractOfOffsetCubes)
{
    const GeoDetail out = run(unitCube(), offsetCube(), operation(eGeoBooleanOperationSubtract));
    EXPECT_NEAR(signedVolume(out), 0.875, kTolerance);
    EXPECT_TRUE(isClosed(out));
}

TEST(GeoBoolean, ShatterBothGivesThreeClosedPieces)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationShatter);
    p.shatter = eGeoBooleanShatterBoth;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    const std::vector<std::vector<GeoOffset>> pieces = components(out);
    ASSERT_EQ(pieces.size(), 3u);
    double total = 0.;
    for (const std::vector<GeoOffset>& piece : pieces) {
        EXPECT_TRUE(isClosed(out, piece));
        const double v = signedVolume(out, piece);
        EXPECT_TRUE(std::abs(v - 0.875) < kTolerance || std::abs(v - 0.125) < kTolerance) << v;
        total += v;
    }
    EXPECT_NEAR(total, 1.875, kTolerance);
}

TEST(GeoBoolean, SurfaceIsCutByASolidWithInterpolatedUv)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    const double corners[4][2] = { { -2., -2. }, { 2., -2. }, { 2., 2. }, { -2., 2. } };
    for (int i = 0; i < 4; ++i) {
        builder.setPointPosition(first + i, corners[i][0], corners[i][1], 0.1);
    }
    const std::int32_t counts[] = { 4 };
    const GeoOffset quad[] = { first, first + 1, first + 2, first + 3 };
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, quad);
    GeoAttributeDesc uvDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, false };
    GeoAttribute& uv = builder.addAttribute(eGeoAttribClassVertex, uvDesc);
    for (std::size_t v = 0; v < 4; ++v) {
        const float st[2] = { float((corners[v][0] + 2.) / 4.), float((corners[v][1] + 2.) / 4.) };
        uv.setTuple<float>(v, std::span<const float>(st, 2));
    }
    const GeoDetailConstPtr grid = std::make_shared<const GeoDetail>(builder.finish());

    GeoBooleanParams p = operation(eGeoBooleanOperationIntersect);
    p.aTreatAs = eGeoBooleanTreatAsSurface;
    const GeoDetail out = run(grid, box({ -0.5, -0.5, -0.5 }, { 0.5, 0.5, 0.5 }), p);

    const GeoAttribute* outUv = out.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(outUv != nullptr);
    double total = 0.;
    for (GeoOffset prim : livePrimitives(out)) {
        total += area(out, prim);
        const GeoVertexRange range = out.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            const Vec3 pos = out.pointPosition(out.vertexPoint(v));
            EXPECT_NEAR(pos[2], 0.1, 1e-5);
            EXPECT_LE(std::abs(pos[0]), 0.5 + 1e-5);
            EXPECT_LE(std::abs(pos[1]), 0.5 + 1e-5);
            double st[2] = { 0., 0. };
            geoReadNumeric(*outUv, std::size_t(v), std::span<double>(st, 2));
            EXPECT_NEAR(st[0], (pos[0] + 2.) / 4., 1e-5);
            EXPECT_NEAR(st[1], (pos[1] + 2.) / 4., 1e-5);
        }
    }
    EXPECT_NEAR(total, 1., kTolerance);
}

TEST(GeoBoolean, CustomKeepsTheInnermostOfNestedBoxes)
{
    GeoDetailBuilder builder;
    appendBox(builder, { -3., -3., -3. }, { 3., 3., 3. });
    appendBox(builder, { -2., -2., -2. }, { 2., 2., 2. });
    appendBox(builder, { -1., -1., -1. }, { 1., 1., 1. });
    const GeoDetailConstPtr nested = std::make_shared<const GeoDetail>(builder.finish());

    GeoBooleanParams p = operation(eGeoBooleanOperationCustom);
    p.aDepthMin = 3;
    p.outputPiecesMatching = eGeoBooleanPiecesMatchingA;
    const GeoDetail out = run(nested, nullptr, p);
    EXPECT_NEAR(signedVolume(out), 8., kTolerance);
    EXPECT_TRUE(isClosed(out));
}

TEST(GeoBoolean, EmptyB)
{
    const GeoDetailConstPtr empty = std::make_shared<const GeoDetail>(GeoDetail());

    const GeoDetail united = run(unitCube(), empty, operation(eGeoBooleanOperationUnion));
    EXPECT_NEAR(signedVolume(united), 1., kTolerance);
    EXPECT_TRUE(isClosed(united));

    const GeoDetail subtracted = run(unitCube(), empty, operation(eGeoBooleanOperationSubtract));
    EXPECT_NEAR(signedVolume(subtracted), 1., kTolerance);

    const GeoDetail intersected = run(unitCube(), empty, operation(eGeoBooleanOperationIntersect));
    EXPECT_EQ(intersected.primitiveCount(), 0);
}

TEST(GeoBoolean, OutsideGroupHoldsTheUncutFacesOfA)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationUnion);
    p.aOutsideB = true;
    p.bOutsideA = true;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    const GeoElementGroup* aOutside = out.findGroup(eGeoAttribClassPrimitive, p.aOutsideBName);
    const GeoElementGroup* bOutside = out.findGroup(eGeoAttribClassPrimitive, p.bOutsideAName);
    ASSERT_TRUE(aOutside != nullptr);
    ASSERT_TRUE(bOutside != nullptr);
    double aArea = 0.;
    double bArea = 0.;
    for (GeoOffset prim : livePrimitives(out)) {
        EXPECT_TRUE(aOutside->contains(prim) != bOutside->contains(prim));
        (aOutside->contains(prim) ? aArea : bArea) += area(out, prim);
    }
    // Each cube keeps three whole faces and three faces less a quarter.
    EXPECT_NEAR(aArea, 5.25, kTolerance);
    EXPECT_NEAR(bArea, 5.25, kTolerance);
}

namespace {

// The A-B seam of unitCube() and offsetCube(): a hexagon of six edges 0.5 long.
const Vec3 kSeamLoop[6] = {
    { 1., .5, .5 },
    { 1., .5, 1. },
    { .5, .5, 1. },
    { .5, 1., 1. },
    { .5, 1., .5 },
    { 1., 1., .5 },
};

double
distanceToSeam(const Vec3& p)
{
    double best = 1e30;
    for (int i = 0; i < 6; ++i) {
        const Vec3& a = kSeamLoop[i];
        const Vec3& b = kSeamLoop[(i + 1) % 6];
        Vec3 ab = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
        const Vec3 ap = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
        const double len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
        const double t = std::clamp((ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2, 0., 1.);
        const double dx = ap[0] - t * ab[0];
        const double dy = ap[1] - t * ab[1];
        const double dz = ap[2] - t * ab[2];
        best = std::min(best, std::sqrt(dx * dx + dy * dy + dz * dz));
    }

    return best;
}

std::size_t
pointsOnSeam(const GeoDetail& d)
{
    std::size_t count = 0;
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (distanceToSeam(d.pointPosition(offset)) < 1e-5) {
            ++count;
        }
    });

    return count;
}

GeoBooleanParams
unionWithoutCleanup()
{
    GeoBooleanParams p = operation(eGeoBooleanOperationUnion);
    p.assumeSeamPolygonsAreFlat = false;
    p.collapseTinySeamAdjacentEdges = false;
    p.uniquePointsAlongSeams = false;

    return p;
}

} // namespace

TEST(GeoBoolean, SeamOfOffsetCubesIsOneClosedPolyline)
{
    const GeoDetail out = run(unitCube(), offsetCube(), operation(eGeoBooleanOperationSeam));
    const std::vector<GeoOffset> prims = livePrimitives(out);
    ASSERT_EQ(prims.size(), std::size_t(1));
    const std::vector<GeoOffset> pts = polygonPoints(out, prims[0]);
    ASSERT_GE(pts.size(), std::size_t(7));
    EXPECT_EQ(pts.front(), pts.back());
    double length = 0.;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        const Vec3 a = out.pointPosition(pts[i]);
        const Vec3 b = out.pointPosition(pts[i + 1]);
        length += std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
        EXPECT_LT(distanceToSeam(a), 1e-5);
    }
    EXPECT_NEAR(length, 3., 1e-4);
}

TEST(GeoBoolean, SeamHonoursTheSeamKinds)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationSeam);
    p.generateABSeams = false;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    EXPECT_TRUE(livePrimitives(out).empty());
}

TEST(GeoBoolean, DetectGroupsAndListsTheCrossingFaces)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationDetect);
    p.axbList = true;
    p.axaList = true;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    EXPECT_EQ(livePrimitives(out).size(), std::size_t(6));
    const GeoElementGroup* axb = out.findGroup(eGeoAttribClassPrimitive, p.axbPolygonsName);
    const GeoElementGroup* axa = out.findGroup(eGeoAttribClassPrimitive, p.axaPolygonsName);
    ASSERT_TRUE(axb != nullptr);
    ASSERT_TRUE(axa != nullptr);
    EXPECT_TRUE(axa->empty());
    const GeoAttribute* list = out.findAttribute(eGeoAttribClassPrimitive, p.axbListName);
    ASSERT_TRUE(list != nullptr);
    // The faces of A at the high ends cross the faces of B at its low ends.
    const std::map<GeoOffset, std::vector<std::int32_t>> expected = {
        { 1, { 2, 4 } },
        { 3, { 0, 4 } },
        { 5, { 0, 2 } },
    };
    for (GeoOffset prim = 0; prim < 6; ++prim) {
        std::vector<std::int32_t> numbers;
        list->getArray<std::int32_t>(std::size_t(prim), numbers);
        const auto found = expected.find(prim);
        EXPECT_EQ(axb->contains(prim), found != expected.end());
        EXPECT_EQ(numbers, found != expected.end() ? found->second : std::vector<std::int32_t>());
    }
}

TEST(GeoBoolean, DetectOnOneInputGroupsBothSides)
{
    GeoDetailBuilder builder;
    appendBox(builder, { 0., 0., 0. }, { 1., 1., 1. });
    appendBox(builder, { 0.5, 0.5, 0.5 }, { 1.5, 1.5, 1.5 });
    const GeoDetailConstPtr both = std::make_shared<const GeoDetail>(builder.finish());
    GeoBooleanParams p = operation(eGeoBooleanOperationDetect);
    p.aGroup = "0-5";
    p.bGroup = "6-11";
    p.axbList = true;
    const GeoDetail out = run(both, nullptr, p);
    const GeoElementGroup* axb = out.findGroup(eGeoAttribClassPrimitive, p.axbPolygonsName);
    ASSERT_TRUE(axb != nullptr);
    const GeoAttribute* list = out.findAttribute(eGeoAttribClassPrimitive, p.axbListName);
    ASSERT_TRUE(list != nullptr);
    // A's high-end faces 1, 3, 5 cross B's low-end faces 6 + 0, 6 + 2, 6 + 4.
    const std::map<GeoOffset, std::vector<std::int32_t>> expected = {
        { 1, { 8, 10 } },
        { 3, { 6, 10 } },
        { 5, { 6, 8 } },
        { 6, { 3, 5 } },
        { 8, { 1, 5 } },
        { 10, { 1, 3 } },
    };
    for (GeoOffset prim = 0; prim < 12; ++prim) {
        std::vector<std::int32_t> numbers;
        list->getArray<std::int32_t>(std::size_t(prim), numbers);
        const auto found = expected.find(prim);
        EXPECT_EQ(axb->contains(prim), found != expected.end()) << prim;
        EXPECT_EQ(numbers, found != expected.end() ? found->second : std::vector<std::int32_t>()) << prim;
    }
}

TEST(GeoBoolean, EveryModeNotesTheNonPolygons)
{
    GeoDetailBuilder builder;
    appendBox(builder, { 0., 0., 0. }, { 1., 1., 1. });
    const std::int32_t counts[] = { 2 };
    const GeoOffset line[] = { 0, 7 };
    builder.appendPrimitives(eGeoPrimitivePolyline, counts, line);
    const GeoDetailConstPtr withLine = std::make_shared<const GeoDetail>(builder.finish());
    const GeoBooleanOperationEnum operations[] = { eGeoBooleanOperationUnion, eGeoBooleanOperationSeam, eGeoBooleanOperationDetect };
    for (const GeoBooleanOperationEnum op : operations) {
        GeoDetail out;
        std::string error;
        std::vector<std::string> warnings;
        std::vector<std::string> notes;
        EXPECT_TRUE(GeoBoolean::apply(withLine, offsetCube(), operation(op), &out, &error, &warnings, &notes)) << error;
        const bool noted = std::any_of(notes.begin(), notes.end(), [](const std::string& n) { return n.find("not polygons") != std::string::npos; });
        EXPECT_TRUE(noted) << int(op);
    }
}

TEST(GeoBoolean, ResolveKeepsEveryCutFace)
{
    GeoBooleanParams p = operation(eGeoBooleanOperationResolve);
    p.detriangulate = eGeoBooleanDetriangulateNone;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    double total = 0.;
    for (GeoOffset prim : livePrimitives(out)) {
        EXPECT_EQ(out.primitiveVertices(prim).count, 3);
        total += area(out, prim);
    }
    EXPECT_NEAR(total, 12., kTolerance);
    EXPECT_GT(livePrimitives(out).size(), std::size_t(12));
}

TEST(GeoBoolean, UniquePointsAlongSeamsDoublesTheSeamPoints)
{
    const GeoDetail shared = run(unitCube(), offsetCube(), unionWithoutCleanup());
    GeoBooleanParams p = unionWithoutCleanup();
    p.uniquePointsAlongSeams = true;
    const GeoDetail split = run(unitCube(), offsetCube(), p);
    const std::size_t onSeam = pointsOnSeam(shared);
    EXPECT_GE(onSeam, std::size_t(6));
    EXPECT_EQ(pointsOnSeam(split), 2 * onSeam);
    EXPECT_EQ(std::size_t(split.pointCount()), std::size_t(shared.pointCount()) + onSeam);
    EXPECT_NEAR(signedVolume(split), 1.875, kTolerance);
}

TEST(GeoBoolean, SeamEdgeGroupsHoldTheCrossingEdges)
{
    GeoBooleanParams p = unionWithoutCleanup();
    p.abSeams = true;
    p.aaSeams = true;
    const GeoDetail out = run(unitCube(), offsetCube(), p);
    const GeoEdgeGroup* ab = out.findEdgeGroup(p.abSeamsName);
    const GeoEdgeGroup* aa = out.findEdgeGroup(p.aaSeamsName);
    ASSERT_TRUE(ab != nullptr);
    ASSERT_TRUE(aa != nullptr);
    EXPECT_TRUE(aa->empty());
    EXPECT_GE(ab->size(), std::size_t(6));
    for (const GeoEdge& edge : ab->edges()) {
        EXPECT_LT(distanceToSeam(out.pointPosition(edge.p0)), 1e-5);
        EXPECT_LT(distanceToSeam(out.pointPosition(edge.p1)), 1e-5);
    }
}

TEST(GeoBoolean, NearlyAlignedCubesLeaveNoTinyEdges)
{
    const GeoDetailConstPtr nudged = box({ 1e-7, 1e-7, 1e-7 }, { 1. + 1e-7, 1. + 1e-7, 1. + 1e-7 });
    GeoBooleanParams p = operation(eGeoBooleanOperationUnion);
    p.edgeLengthThreshold = 1e-5;
    const GeoDetail out = run(unitCube(), nudged, p);
    EXPECT_NEAR(signedVolume(out), 1., 1e-3);
    ASSERT_FALSE(livePrimitives(out).empty());
    for (GeoOffset prim : livePrimitives(out)) {
        const std::vector<GeoOffset> pts = polygonPoints(out, prim);
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const Vec3 a = out.pointPosition(pts[i]);
            const Vec3 b = out.pointPosition(pts[(i + 1) % pts.size()]);
            const double length = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
            EXPECT_GE(length, 1e-5 * 0.99);
        }
    }
}

TEST(GeoBoolean, OpenSolidWarns)
{
    GeoDetailBuilder builder;
    appendBox(builder, { 0., 0., 0. }, { 1., 1., 1. });
    const GeoOffset top[] = { 1 };
    builder.deletePrimitives(top, false);
    const GeoDetailConstPtr open = std::make_shared<const GeoDetail>(builder.finish());
    GeoDetail out;
    std::string error;
    std::vector<std::string> warnings;
    EXPECT_TRUE(GeoBoolean::apply(open, offsetCube(), operation(eGeoBooleanOperationUnion), &out, &error, &warnings, nullptr));
    ASSERT_FALSE(warnings.empty());
    EXPECT_NE(warnings[0].find("Problem primitives"), std::string::npos) << warnings[0];
}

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
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"

NATRON_NAMESPACE_USING

namespace {

/**
 * Two quads side by side and a loose point:
 *
 *   3 --- 4 --- 5
 *   | q0  | q1  |      6 (loose)
 *   0 --- 1 --- 2
 *
 * Groups: points "left" = 0 1 3 4, points "corner" = 0, primitives "right" = q1, vertices
 * "vtx" = every vertex of q1 and q0's vertex on point 0, edges "seam" = 1-4, edges "ring" =
 * every edge of q1. Primitive attribute "piece" is 0 on q0 and 1 on q1.
 **/
struct Fixture {
    GeoDetail detail;
    GeoOffset q0 = 0;
    GeoOffset q1 = 0;
};

Fixture
makeFixture()
{
    Fixture f;
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(7);
    const double xy[7][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 5, 5 } };
    for (GeoOffset i = 0; i < 7; ++i) {
        builder.setPointPosition(first + i, xy[i][0], xy[i][1], 0.);
    }
    const std::array<GeoOffset, 4> left = { 0, 1, 4, 3 };
    const std::array<GeoOffset, 4> right = { 1, 2, 5, 4 };
    f.q0 = builder.appendPrimitive(eGeoPrimitivePolygon, left);
    f.q1 = builder.appendPrimitive(eGeoPrimitivePolygon, right);

    GeoElementGroup& leftPoints = builder.addGroup(eGeoAttribClassPoint, "left");
    for (GeoOffset p : { 0, 1, 3, 4 }) {
        leftPoints.add(p);
    }
    builder.addGroup(eGeoAttribClassPoint, "corner").add(GeoOffset(0));
    builder.addGroup(eGeoAttribClassPrimitive, "right").add(f.q1);

    const GeoVertexRange r0 = builder.detail().primitiveVertices(f.q0);
    const GeoVertexRange r1 = builder.detail().primitiveVertices(f.q1);
    GeoElementGroup& vtx = builder.addGroup(eGeoAttribClassVertex, "vtx");
    for (GeoOffset i = 0; i < r1.count; ++i) {
        vtx.add(r1.start + i);
    }
    vtx.add(r0.start);

    builder.addEdgeGroup("seam").add(1, 4);
    GeoEdgeGroup& ring = builder.addEdgeGroup("ring");
    ring.add(1, 2);
    ring.add(2, 5);
    ring.add(4, 5);
    ring.add(1, 4);

    GeoAttributeDesc piece;
    piece.name = "piece";
    piece.storage = eGeoStorageInt32;
    GeoAttribute& pieces = builder.addAttribute(eGeoAttribClassPrimitive, piece);
    pieces.set<std::int32_t>(std::size_t(f.q0), 0);
    pieces.set<std::int32_t>(std::size_t(f.q1), 1);

    f.detail = builder.finish();

    return f;
}

GeoGroupSelectionRules
rulesOf(std::vector<GeoSelectionClassEnum> classes,
        GeoSelectionClassEnum fallback)
{
    GeoGroupSelectionRules rules;
    rules.classes = std::move(classes);
    rules.fallback = fallback;

    return rules;
}

const GeoGroupSelectionRules kPointsPrimitivesEdges = rulesOf({ eGeoSelectionClassPoints, eGeoSelectionClassPrimitives, eGeoSelectionClassEdges },
                                                              eGeoSelectionClassPrimitives);
const GeoGroupSelectionRules kAllClasses = rulesOf({ eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives, eGeoSelectionClassEdges },
                                                   eGeoSelectionClassPrimitives);

GeoGroupSelection
resolve(const Fixture& f,
        const std::string& pattern,
        std::optional<GeoSelectionClassEnum> type,
        const GeoGroupSelectionRules& rules = kAllClasses)
{
    GeoGroupSelection selection;
    std::string error;
    EXPECT_TRUE(geoResolveGroupSelection(f.detail, pattern, type, rules, &selection, &error)) << pattern << ": " << error;

    return selection;
}

std::vector<GeoOffset>
offsets(const GeoElementMask& mask)
{
    return geoMaskedOffsets(mask);
}

std::vector<GeoOffset>
verticesOf(const Fixture& f,
           GeoOffset prim)
{
    std::vector<GeoOffset> out;
    const GeoVertexRange r = f.detail.primitiveVertices(prim);
    for (GeoOffset i = 0; i < r.count; ++i) {
        out.push_back(r.start + i);
    }

    return out;
}

// The vertices of q0 and q1 that sit on the points, ascending.
std::vector<GeoOffset>
verticesOnPoints(const Fixture& f,
                 const std::vector<GeoOffset>& points)
{
    std::vector<GeoOffset> out;
    for (GeoOffset prim : { f.q0, f.q1 }) {
        for (GeoOffset v : verticesOf(f, prim)) {
            if (std::find(points.begin(), points.end(), f.detail.vertexPoint(v)) != points.end()) {
                out.push_back(v);
            }
        }
    }
    std::sort(out.begin(), out.end());

    return out;
}

std::vector<GeoEdge>
edgesOf(std::initializer_list<std::array<GeoOffset, 2>> pairs)
{
    std::vector<GeoEdge> out;
    for (const std::array<GeoOffset, 2>& p : pairs) {
        out.push_back(GeoEdge(p[0], p[1]));
    }
    std::sort(out.begin(), out.end());

    return out;
}

} // anonymous namespace

TEST(GeoGroupSelection, BlankGroupSelectsEveryElementOfEachClass)
{
    const Fixture f = makeFixture();
    for (const std::string pattern : { std::string(), std::string("   ") }) {
        const GeoGroupSelection s = resolve(f, pattern, eGeoSelectionClassPoints);
        EXPECT_TRUE(s.everything());
        EXPECT_EQ((std::vector<GeoOffset> { 0, 1, 2, 3, 4, 5, 6 }), offsets(s.points(f.detail)));
        EXPECT_EQ((std::vector<GeoOffset> { f.q0, f.q1 }), offsets(s.primitives(f.detail)));
        EXPECT_EQ(std::size_t(8), offsets(s.vertices(f.detail)).size());
        EXPECT_EQ(std::size_t(7), s.edges(f.detail).size());
        EXPECT_EQ((GeoElementMask { 1 }), s.elements(f.detail, eGeoAttribClassDetail));
    }
}

TEST(GeoGroupSelection, PointGroupSelectsPrimitivesWhosePointsAreAllInIt)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "left", eGeoSelectionClassPoints);
    EXPECT_FALSE(s.everything());
    EXPECT_EQ(eGeoSelectionClassPoints, s.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { 0, 1, 3, 4 }), offsets(s.points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { f.q0 }), offsets(s.primitives(f.detail)));
    EXPECT_EQ(verticesOnPoints(f, { 0, 1, 3, 4 }), offsets(s.vertices(f.detail)));
    EXPECT_EQ(edgesOf({ { 0, 1 }, { 1, 4 }, { 3, 4 }, { 0, 3 } }), s.edges(f.detail));

    const GeoGroupSelection corner = resolve(f, "corner", eGeoSelectionClassPoints);
    EXPECT_TRUE(offsets(corner.primitives(f.detail)).empty());
    EXPECT_TRUE(corner.edges(f.detail).empty());
}

TEST(GeoGroupSelection, PrimitiveGroupSelectsAllItsPointsVerticesAndEdges)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "right", eGeoSelectionClassPrimitives);
    EXPECT_EQ((std::vector<GeoOffset> { f.q1 }), offsets(s.primitives(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { 1, 2, 4, 5 }), offsets(s.points(f.detail)));
    EXPECT_EQ(verticesOf(f, f.q1), offsets(s.vertices(f.detail)));
    EXPECT_EQ(edgesOf({ { 1, 2 }, { 2, 5 }, { 4, 5 }, { 1, 4 } }), s.edges(f.detail));
}

TEST(GeoGroupSelection, VertexGroupSelectsItsPointsAndWholePrimitives)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "vtx", eGeoSelectionClassVertices);
    EXPECT_EQ(eGeoSelectionClassVertices, s.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { 0, 1, 2, 4, 5 }), offsets(s.points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { f.q1 }), offsets(s.primitives(f.detail)));
    EXPECT_EQ(edgesOf({ { 0, 1 }, { 1, 2 }, { 2, 5 }, { 4, 5 }, { 1, 4 } }), s.edges(f.detail));
}

TEST(GeoGroupSelection, EdgeGroupSelectsEndpointsAndPrimitivesWhoseEdgesAreAllInIt)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection seam = resolve(f, "seam", eGeoSelectionClassEdges);
    EXPECT_EQ(edgesOf({ { 1, 4 } }), seam.edges(f.detail));
    EXPECT_EQ((std::vector<GeoOffset> { 1, 4 }), offsets(seam.points(f.detail)));
    EXPECT_EQ(verticesOnPoints(f, { 1, 4 }), offsets(seam.vertices(f.detail)));
    EXPECT_TRUE(offsets(seam.primitives(f.detail)).empty());

    const GeoGroupSelection ring = resolve(f, "ring", eGeoSelectionClassEdges);
    EXPECT_EQ((std::vector<GeoOffset> { f.q1 }), offsets(ring.primitives(f.detail)));
}

TEST(GeoGroupSelection, GuessReadsTheClassTheGroupNames)
{
    const Fixture f = makeFixture();
    EXPECT_EQ(eGeoSelectionClassPoints, resolve(f, "left", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassPrimitives, resolve(f, "right", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassVertices, resolve(f, "vtx", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassEdges, resolve(f, "seam", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassEdges, resolve(f, "p0-1-4", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassPrimitives, resolve(f, "@piece==1", std::nullopt).groupClass());
    EXPECT_EQ(eGeoSelectionClassPrimitives, resolve(f, "^!right", std::nullopt).groupClass());

    const GeoGroupSelection numbers = resolve(f, "0", std::nullopt);
    EXPECT_EQ(eGeoSelectionClassPrimitives, numbers.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { f.q0 }), offsets(numbers.primitives(f.detail)));

    const GeoGroupSelectionRules pointsFirst = rulesOf({ eGeoSelectionClassPoints, eGeoSelectionClassEdges }, eGeoSelectionClassPoints);
    EXPECT_EQ(eGeoSelectionClassPoints, resolve(f, "0-2", std::nullopt, pointsFirst).groupClass());
    EXPECT_EQ(eGeoSelectionClassEdges, resolve(f, "seam", std::nullopt, pointsFirst).groupClass());
}

TEST(GeoGroupSelection, GuessedClassTheNodeDoesNotTakeReadsAsFallback)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "vtx", std::nullopt, kPointsPrimitivesEdges);
    EXPECT_EQ(eGeoSelectionClassPrimitives, s.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { f.q1 }), offsets(s.primitives(f.detail)));
}

TEST(GeoGroupSelection, GuessMixingClassesIsAnErrorOnlyWhenTheNodeOffersAChoice)
{
    const Fixture f = makeFixture();
    GeoGroupSelection s;
    std::string error;
    EXPECT_FALSE(geoResolveGroupSelection(f.detail, "left right", std::nullopt, kPointsPrimitivesEdges, &s, &error));
    EXPECT_FALSE(error.empty());

    const GeoGroupSelectionRules pointsOnly = rulesOf({ eGeoSelectionClassPoints }, eGeoSelectionClassPoints);
    error.clear();
    EXPECT_TRUE(geoResolveGroupSelection(f.detail, "corner right", std::nullopt, pointsOnly, &s, &error)) << error;
    EXPECT_EQ((std::vector<GeoOffset> { 0, 1, 2, 4, 5 }), offsets(s.points(f.detail)));
}

TEST(GeoGroupSelection, SeveralClassesWithoutAMenuAreGuessed)
{
    const Fixture f = makeFixture();
    const GeoGroupSelectionRules primitivesEdges = rulesOf({ eGeoSelectionClassPrimitives, eGeoSelectionClassEdges }, eGeoSelectionClassPrimitives);
    EXPECT_EQ(eGeoSelectionClassEdges, resolve(f, "seam", std::nullopt, primitivesEdges).groupClass());
    EXPECT_EQ(eGeoSelectionClassEdges, resolve(f, "p1-4", std::nullopt, primitivesEdges).groupClass());
    EXPECT_EQ(eGeoSelectionClassPrimitives, resolve(f, "right", std::nullopt, primitivesEdges).groupClass());
    EXPECT_EQ(eGeoSelectionClassPrimitives, resolve(f, "1", std::nullopt, primitivesEdges).groupClass());

    const GeoGroupSelection points = resolve(f, "left", std::nullopt, primitivesEdges);
    EXPECT_EQ(eGeoSelectionClassPrimitives, points.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { f.q0 }), offsets(points.primitives(f.detail)));

    GeoGroupSelection mixed;
    std::string error;
    EXPECT_FALSE(geoResolveGroupSelection(f.detail, "right seam", std::nullopt, primitivesEdges, &mixed, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoGroupSelection, TermsOfAnotherClassThanTheGroupTypeAreConverted)
{
    const Fixture f = makeFixture();
    EXPECT_EQ((std::vector<GeoOffset> { 1, 2, 4, 5 }), offsets(resolve(f, "right", eGeoSelectionClassPoints).points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { f.q0 }), offsets(resolve(f, "left", eGeoSelectionClassPrimitives).primitives(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { 1, 4 }), offsets(resolve(f, "seam", eGeoSelectionClassPoints).points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { 1, 2, 4, 5 }), offsets(resolve(f, "@piece==1", eGeoSelectionClassPoints).points(f.detail)));
    EXPECT_EQ(edgesOf({ { 0, 1 }, { 1, 4 }, { 3, 4 }, { 0, 3 } }), resolve(f, "left", eGeoSelectionClassEdges).edges(f.detail));

    EXPECT_EQ((std::vector<GeoOffset> { 0, 3, 6 }), offsets(resolve(f, "* ^right", eGeoSelectionClassPoints).points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { 0, 3, 6 }), offsets(resolve(f, "!right", eGeoSelectionClassPoints).points(f.detail)));
    EXPECT_EQ((std::vector<GeoOffset> { 0, 1, 2, 4, 5 }), offsets(resolve(f, "corner right", eGeoSelectionClassPoints).points(f.detail)));
}

TEST(GeoGroupSelection, GroupTypeOutsideTheRulesReadsAsFallback)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "left", eGeoSelectionClassVertices, kPointsPrimitivesEdges);
    EXPECT_EQ(eGeoSelectionClassPrimitives, s.groupClass());
    EXPECT_EQ((std::vector<GeoOffset> { f.q0 }), offsets(s.primitives(f.detail)));
}

TEST(GeoGroupSelection, UnknownGroupSelectsNothing)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "missing", eGeoSelectionClassPoints);
    EXPECT_FALSE(s.everything());
    EXPECT_TRUE(offsets(s.points(f.detail)).empty());
    EXPECT_TRUE(offsets(s.primitives(f.detail)).empty());
}

TEST(GeoGroupSelection, UnselectedElementsAreUntouched)
{
    const Fixture f = makeFixture();
    const GeoGroupSelection s = resolve(f, "right", std::nullopt);
    const GeoElementMask moved = s.points(f.detail);
    GeoDetailBuilder builder(f.detail);
    f.detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        if (moved[std::size_t(p)]) {
            const std::array<double, 3> at = f.detail.pointPosition(p);
            builder.setPointPosition(p, at[0], at[1], at[2] + 1.);
        }
    });
    const GeoDetail out = builder.finish();
    f.detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::array<double, 3> before = f.detail.pointPosition(p);
        const std::array<double, 3> after = out.pointPosition(p);
        EXPECT_EQ(before[2] + (moved[std::size_t(p)] ? 1. : 0.), after[2]) << "point " << p;
        EXPECT_EQ(before[0], after[0]);
        EXPECT_EQ(before[1], after[1]);
    });
    for (GeoOffset p : { 0, 3, 6 }) {
        EXPECT_FALSE(moved[std::size_t(p)]) << "point " << p;
    }
}

TEST(GeoGroupSelection, ClassIdsRoundTrip)
{
    for (GeoSelectionClassEnum cls : { eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives, eGeoSelectionClassEdges }) {
        GeoSelectionClassEnum back = eGeoSelectionClassPoints;
        EXPECT_TRUE(geoSelectionClassFromId(geoSelectionClassId(cls), &back));
        EXPECT_EQ(cls, back);
    }
    GeoSelectionClassEnum unused = eGeoSelectionClassPoints;
    EXPECT_FALSE(geoSelectionClassFromId("guess", &unused));
}

TEST(GeoGroupSelection, LabelsAreReadableScriptNames)
{
    EXPECT_EQ(std::string("Group"), geoKnobLabelFromScriptName("group"));
    EXPECT_EQ(std::string("Group Type"), geoKnobLabelFromScriptName("groupType"));
    EXPECT_EQ(std::string("Source Group Type"), geoKnobLabelFromScriptName("sourceGroupType"));
    EXPECT_EQ(std::string("A Group"), geoKnobLabelFromScriptName("aGroup"));
    EXPECT_EQ(std::string("Hard Points Group"), geoKnobLabelFromScriptName("hardPointsGroup"));
}

TEST(GeoGroupSelection, SelectGroupAsReadsOneClassAndConverts)
{
    const Fixture f = makeFixture();
    const auto selected = [&](const std::string& pattern, GeoSelectionClassEnum cls) {
        GeoElementMask mask;
        std::string error;
        EXPECT_TRUE(geoSelectGroupAs(f.detail, pattern, cls, &mask, &error)) << pattern << ": " << error;
        std::vector<GeoOffset> offsets;
        for (std::size_t i = 0; i < mask.size(); ++i) {
            if (mask[i]) {
                offsets.push_back(GeoOffset(i));
            }
        }

        return offsets;
    };
    EXPECT_EQ(std::vector<GeoOffset>({ 0, 1, 2, 3, 4, 5, 6 }), selected("", eGeoSelectionClassPoints));
    EXPECT_EQ(std::vector<GeoOffset>({ 1, 2, 4, 5 }), selected("right", eGeoSelectionClassPoints));
    EXPECT_EQ(std::vector<GeoOffset>({ 1, 4 }), selected("seam", eGeoSelectionClassPoints));
    EXPECT_EQ(std::vector<GeoOffset>({ f.q0 }), selected("left", eGeoSelectionClassPrimitives));
    EXPECT_EQ(std::vector<GeoOffset>({ f.q0, f.q1 }), selected("", eGeoSelectionClassPrimitives));
    EXPECT_TRUE(selected("nowhere", eGeoSelectionClassPoints).empty());
    EXPECT_TRUE(selected("nowhere", eGeoSelectionClassPrimitives).empty());
}

TEST(GeoGroupSelection, AttributeClassesMapToSelectionClasses)
{
    EXPECT_EQ(eGeoSelectionClassPoints, geoSelectionClassOf(eGeoAttribClassPoint));
    EXPECT_EQ(eGeoSelectionClassVertices, geoSelectionClassOf(eGeoAttribClassVertex));
    EXPECT_EQ(eGeoSelectionClassPrimitives, geoSelectionClassOf(eGeoAttribClassPrimitive));
    EXPECT_EQ(eGeoSelectionClassPoints, geoSelectionClassOf(eGeoAttribClassDetail));
}

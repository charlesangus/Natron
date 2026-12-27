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
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoGroup.h"

NATRON_NAMESPACE_USING

namespace {
GeoDetail
detailWithPoints(GeoIndex count)
{
    GeoDetailBuilder builder;
    builder.appendPoints(count);

    return builder.finish();
}

GeoDetail
detailWithEdges(GeoIndex count,
                const std::vector<GeoEdge>& edges)
{
    GeoDetailBuilder builder;
    builder.appendPoints(count);
    for (const GeoEdge& e : edges) {
        const GeoOffset pts[2] = { e.p0, e.p1 };
        builder.appendPrimitive(eGeoPrimitivePolyline, pts);
    }

    return builder.finish();
}

GeoElementMask
maskOfNumbers(const GeoDetail& d,
              GeoAttribClassEnum cls,
              const std::vector<GeoIndex>& numbers)
{
    const GeoIndexMap& map = d.indexMap(cls);
    GeoElementMask mask(std::size_t(map.offsetSize()), 0);
    for (GeoIndex n : numbers) {
        mask[std::size_t(map.offsetFromIndex(n))] = 1;
    }

    return mask;
}

GeoElementMask
decode(const GeoDetail& d,
       GeoAttribClassEnum cls,
       const std::string& pattern)
{
    GeoElementMask mask;
    std::string error;
    EXPECT_TRUE(geoSelectElements(d, cls, pattern, &mask, &error)) << error;

    return mask;
}

std::vector<GeoEdge>
decodeEdges(const GeoDetail& d,
            const std::string& pattern)
{
    std::set<GeoEdge> edges;
    std::string error;
    EXPECT_TRUE(geoSelectEdges(d, pattern, &edges, &error)) << error;

    return std::vector<GeoEdge>(edges.begin(), edges.end());
}

// Random polylines, then holes in the point and primitive maps.
GeoDetail
bigDetailWithHoles(std::mt19937& rng)
{
    const GeoIndex n = 10000;
    GeoDetailBuilder builder;
    builder.appendPoints(n);
    std::uniform_int_distribution<GeoOffset> pick(0, n - 1);
    for (int i = 0; i < n; ++i) {
        const GeoOffset pts[2] = { pick(rng), pick(rng) };
        if (pts[0] != pts[1]) {
            builder.appendPrimitive(eGeoPrimitivePolyline, pts);
        }
    }
    std::vector<GeoOffset> deadPrims;
    for (GeoOffset p = 0; p < builder.detail().primitiveMap().offsetSize(); p += 37) {
        deadPrims.push_back(p);
    }
    builder.deletePrimitives(deadPrims);
    std::vector<GeoOffset> deadPoints;
    for (GeoOffset p = 5; p < n; p += 53) {
        deadPoints.push_back(p);
    }
    builder.deletePoints(deadPoints);

    return builder.finish();
}

GeoElementMask
randomMask(const GeoDetail& d,
           GeoAttribClassEnum cls,
           std::mt19937& rng,
           double density)
{
    const GeoIndexMap& map = d.indexMap(cls);
    std::bernoulli_distribution take(density);
    GeoElementMask mask(std::size_t(map.offsetSize()), 0);
    map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) { mask[std::size_t(offset)] = take(rng) ? 1 : 0; });

    return mask;
}
} // namespace

TEST(GeoOpUtilsTest, RunsAndStridesCoalesce)
{
    const GeoDetail d = detailWithPoints(30);
    EXPECT_EQ("0-9 14", geoEncodePattern(d, eGeoAttribClassPoint, maskOfNumbers(d, eGeoAttribClassPoint, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 14 })));
    EXPECT_EQ("0-6:2", geoEncodePattern(d, eGeoAttribClassPoint, maskOfNumbers(d, eGeoAttribClassPoint, { 0, 2, 4, 6 })));
    EXPECT_EQ("3 7", geoEncodePattern(d, eGeoAttribClassPoint, maskOfNumbers(d, eGeoAttribClassPoint, { 3, 7 })));
    EXPECT_EQ("0-2 4-8:2", geoEncodePattern(d, eGeoAttribClassPoint, maskOfNumbers(d, eGeoAttribClassPoint, { 0, 1, 2, 4, 6, 8 })));
}

TEST(GeoOpUtilsTest, PickedNumbersWriteTheShortestRangesAndReadBack)
{
    const GeoDetail d = detailWithPoints(30);
    const GeoElementMask picked = maskOfNumbers(d, eGeoAttribClassPoint, { 0, 1, 2, 5, 7, 8, 9 });
    const std::string pattern = geoEncodePattern(d, eGeoAttribClassPoint, picked);
    EXPECT_EQ("0-2 5 7-9", pattern);
    EXPECT_EQ(picked, decode(d, eGeoAttribClassPoint, pattern));
}

TEST(GeoOpUtilsTest, FullSelectionIsStar)
{
    const GeoDetail d = detailWithPoints(30);
    std::vector<GeoIndex> all;
    for (GeoIndex i = 0; i < 30; ++i) {
        all.push_back(i);
    }
    EXPECT_EQ("*", geoEncodePattern(d, eGeoAttribClassPoint, maskOfNumbers(d, eGeoAttribClassPoint, all)));
}

TEST(GeoOpUtilsTest, FullSelectionWithoutCollapseIsExplicit)
{
    const GeoDetail d = detailWithPoints(4);
    const GeoElementMask all = maskOfNumbers(d, eGeoAttribClassPoint, { 0, 1, 2, 3 });
    EXPECT_EQ("0-3", geoEncodePattern(d, eGeoAttribClassPoint, all, false, false));
    EXPECT_EQ(all, decode(d, eGeoAttribClassPoint, "0-3"));
    EXPECT_EQ("*", geoEncodePattern(d, eGeoAttribClassPoint, all));
}

TEST(GeoOpUtilsTest, EmptySetRoundTrips)
{
    const GeoDetail d = detailWithPoints(30);
    const GeoElementMask none(30, 0);
    const std::string nothing = geoEncodePattern(d, eGeoAttribClassPoint, none);
    EXPECT_EQ("^*", nothing);
    EXPECT_EQ(none, decode(d, eGeoAttribClassPoint, nothing));

    const std::string everything = geoEncodePattern(d, eGeoAttribClassPoint, none, true);
    EXPECT_EQ("", everything);
    EXPECT_EQ(GeoElementMask(30, 1), decode(d, eGeoAttribClassPoint, everything));

    EXPECT_EQ("^*", geoEncodeEdgePattern(d, {}));
    EXPECT_TRUE(decodeEdges(d, "^*").empty());
    EXPECT_EQ("", geoEncodeEdgePattern(d, {}, true));
}

TEST(GeoOpUtilsTest, RandomElementSetsRoundTripOverTombstones)
{
    std::mt19937 rng(1234);
    const GeoDetail d = bigDetailWithHoles(rng);
    ASSERT_GT(d.pointMap().tombstoneCount(), 0);
    ASSERT_GT(d.primitiveMap().tombstoneCount(), 0);
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassVertex }) {
        for (double density : { 0.02, 0.3, 0.5, 0.97 }) {
            const GeoElementMask mask = randomMask(d, cls, rng, density);
            EXPECT_EQ(mask, decode(d, cls, geoEncodePattern(d, cls, mask))) << "class " << cls << " density " << density;
        }
    }
}

TEST(GeoOpUtilsTest, RandomEdgeSetsRoundTripOverTombstones)
{
    std::mt19937 rng(99);
    const GeoDetail d = bigDetailWithHoles(rng);
    std::vector<GeoEdge> all;
    {
        std::set<GeoEdge> unique;
        geoForEachEdge(d, [&](const GeoEdge& e, GeoOffset /*prim*/) { unique.insert(e); });
        all.assign(unique.begin(), unique.end());
    }
    ASSERT_GT(all.size(), 1000u);
    for (double density : { 0.02, 0.4, 1.0 }) {
        std::bernoulli_distribution take(density);
        std::vector<GeoEdge> selected;
        for (const GeoEdge& e : all) {
            if (take(rng)) {
                selected.push_back(e);
            }
        }
        EXPECT_EQ(selected, decodeEdges(d, geoEncodeEdgePattern(d, selected))) << "density " << density;
    }
}

TEST(GeoOpUtilsTest, ClosedEdgeLoopIsOnePath)
{
    const std::vector<GeoEdge> loop = { GeoEdge(3, 4), GeoEdge(4, 5), GeoEdge(5, 6), GeoEdge(6, 3) };
    const GeoDetail d = detailWithEdges(10, loop);
    const std::string pattern = geoEncodeEdgePattern(d, loop);
    EXPECT_EQ("p3-4-5-6-3", pattern);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(3, 4), GeoEdge(3, 6), GeoEdge(4, 5), GeoEdge(5, 6) }), decodeEdges(d, pattern));
}

TEST(GeoOpUtilsTest, OpenChainsAndBranchesUseFewPaths)
{
    const GeoDetail d = detailWithPoints(10);
    EXPECT_EQ("p0-1-2 p5-6", geoEncodeEdgePattern(d, std::vector<GeoEdge>({ GeoEdge(5, 6), GeoEdge(1, 2), GeoEdge(0, 1) })));
    const std::vector<GeoEdge> star = { GeoEdge(0, 1), GeoEdge(0, 2), GeoEdge(0, 3) };
    const std::string pattern = geoEncodeEdgePattern(d, star);
    EXPECT_EQ(std::vector<GeoEdge>(star), decodeEdges(detailWithEdges(10, star), pattern));
}

TEST(GeoOpUtilsTest, PointPathSelectsOnlyRealEdges)
{
    const GeoDetail d = detailWithEdges(10, { GeoEdge(0, 1), GeoEdge(1, 2) });
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(0, 1), GeoEdge(1, 2) }), decodeEdges(d, "p0-1-2"));
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(0, 1) }), decodeEdges(d, "p0-1-5"));
    EXPECT_TRUE(decodeEdges(d, "p0-5").empty());
    EXPECT_TRUE(decodeEdges(d, "p0-2 p7-99").empty());
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(1, 2) }), decodeEdges(d, "* ^p0-1"));
}

std::string
editedEdges(const GeoDetail& d,
            const std::string& pattern,
            const std::vector<GeoEdge>& add,
            const std::vector<GeoEdge>& remove)
{
    std::string out;
    std::string error;
    EXPECT_TRUE(geoEditEdgePattern(d, pattern, add, remove, &out, &error)) << error;

    return out;
}

TEST(GeoOpUtilsTest, EditEdgePatternRewritesEncodedPatterns)
{
    const GeoDetail d = detailWithEdges(10, { GeoEdge(0, 1), GeoEdge(1, 2), GeoEdge(2, 3), GeoEdge(5, 6) });
    EXPECT_EQ("p1-2", editedEdges(d, "", { GeoEdge(1, 2) }, {}));
    EXPECT_EQ("p0-1-2", editedEdges(d, "p1-2", { GeoEdge(0, 1) }, {}));
    EXPECT_EQ("p0-1 p2-3", editedEdges(d, "p0-1-2-3", {}, { GeoEdge(1, 2) }));
    EXPECT_EQ("", editedEdges(d, "p1-2", {}, { GeoEdge(1, 2) }));
}

TEST(GeoOpUtilsTest, EditEdgePatternKeepsOtherTerms)
{
    GeoDetailBuilder builder;
    builder.appendPoints(6);
    for (int i = 0; i < 5; ++i) {
        const GeoOffset pts[2] = { i, i + 1 };
        builder.appendPrimitive(eGeoPrimitivePolyline, pts);
    }
    builder.addEdgeGroup("rim").add(std::vector<GeoEdge>({ GeoEdge(0, 1), GeoEdge(1, 2) }));
    const GeoDetail d = builder.finish();
    const std::string cut = editedEdges(d, "rim", { GeoEdge(3, 4) }, {});
    EXPECT_EQ("rim p3-4", cut);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(0, 1), GeoEdge(1, 2), GeoEdge(3, 4) }), decodeEdges(d, cut));
    const std::string sewn = editedEdges(d, "rim", {}, { GeoEdge(0, 1) });
    EXPECT_EQ("rim ^p0-1", sewn);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(1, 2) }), decodeEdges(d, sewn));
    EXPECT_EQ("", editedEdges(d, "rim", {}, { GeoEdge(0, 1), GeoEdge(1, 2) }));
}

TEST(GeoOpUtilsTest, EditEdgePatternIgnoresNonEdgesAndNoOps)
{
    const GeoDetail d = detailWithEdges(10, { GeoEdge(0, 1), GeoEdge(1, 2) });
    EXPECT_EQ(" p0-1 ", editedEdges(d, " p0-1 ", { GeoEdge(0, 1), GeoEdge(4, 7) }, { GeoEdge(1, 2) }));
    EXPECT_EQ("p0-1", editedEdges(d, "p0-1", { GeoEdge(1, 2) }, { GeoEdge(1, 2) }));
    std::string out;
    std::string error;
    EXPECT_FALSE(geoEditEdgePattern(d, "p0-", {}, {}, &out, &error));
    EXPECT_FALSE(error.empty());
}

namespace {
struct SubsetFixture {
    std::vector<std::int32_t> top = { 0, 1, 2, 3, 4 };
    std::vector<std::int32_t> topRim = { 5, 6 };
    std::vector<std::int32_t> bottom = { 7, 8, 9, 10 };

    std::vector<GeoNamedElementGroup> groups() const
    {
        return { { "top", top }, { "topRim", topRim }, { "bottom", bottom } };
    }

    // Selected rows of a 20-row domain.
    std::vector<int> select(const std::string& pattern, std::string* error = nullptr, bool allowAttributes = false) const
    {
        const std::vector<GeoNamedElementGroup> g = groups();
        GeoElementMask mask;
        std::string localError;
        std::vector<int> rows;
        if (!geoSelectElementsInDomain(20, g, pattern, &mask, error ? error : &localError, allowAttributes)) {
            return { -1 };
        }
        for (std::size_t i = 0; i < mask.size(); ++i) {
            if (mask[i]) {
                rows.push_back(int(i));
            }
        }

        return rows;
    }
};
} // namespace

TEST(GeoOpUtilsTest, DomainNumbersAndRanges)
{
    const SubsetFixture f;
    EXPECT_EQ((std::vector<int> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 14 }), f.select("0-9 14"));
    EXPECT_EQ((std::vector<int> { 0, 2, 4, 6, 8, 10, 12, 14, 16, 18 }), f.select("0-100:2"));
    EXPECT_EQ(20u, f.select("").size());
}

TEST(GeoOpUtilsTest, DomainNamedGroups)
{
    const SubsetFixture f;
    EXPECT_EQ((std::vector<int> { 0, 1, 2, 3, 4, 5, 6 }), f.select("top*"));
    EXPECT_EQ((std::vector<int> { 0, 1, 2, 3, 4, 7, 8, 9, 10 }), f.select("top bottom"));
    EXPECT_EQ((std::vector<int> { 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19 }), f.select("* ^top"));
    EXPECT_TRUE(f.select("nothingHere").empty());
}

TEST(GeoOpUtilsTest, DomainRefusesAttributeTests)
{
    const SubsetFixture f;
    std::string error;
    EXPECT_EQ((std::vector<int> { -1 }), f.select("@P.y>0", &error));
    EXPECT_NE(std::string::npos, error.find("Attribute tests are not supported on USD prims"));
    error.clear();
    EXPECT_EQ((std::vector<int> { -1 }), f.select("0-3 !@P.y>0", &error));
    EXPECT_FALSE(error.empty());
}

namespace {

// Five points and four triangles; primitive group "top" holds primitives 1 and 2, point group "pin" holds point 4.
GeoDetail
detailWithGroups()
{
    GeoDetailBuilder builder;
    builder.appendPoints(5);
    const GeoOffset tris[4][3] = { { 0, 1, 2 }, { 1, 2, 3 }, { 2, 3, 4 }, { 0, 3, 4 } };
    for (const auto& tri : tris) {
        builder.appendPrimitive(eGeoPrimitivePolygon, tri);
    }
    GeoElementGroup& top = builder.addGroup(eGeoAttribClassPrimitive, "top");
    top.add(1);
    top.add(2);
    builder.addGroup(eGeoAttribClassPoint, "pin").add(4);

    return builder.finish();
}

std::vector<int>
selected(const GeoDetail& detail,
         GeoAttribClassEnum cls,
         const std::string& pattern)
{
    GeoElementMask mask;
    std::string error;
    EXPECT_TRUE(geoSelectElements(detail, cls, pattern, &mask, &error)) << pattern << ": " << error;
    std::vector<int> rows;
    for (std::size_t i = 0; i < mask.size(); ++i) {
        if (mask[i]) {
            rows.push_back(int(i));
        }
    }

    return rows;
}

} // namespace

TEST(GeoOpUtilsTest, GroupMembershipComparesLikeAnAttribute)
{
    const GeoDetail d = detailWithGroups();
    const GeoAttribClassEnum prim = eGeoAttribClassPrimitive;
    EXPECT_EQ((std::vector<int> { 1, 2 }), selected(d, prim, "@group_top=1"));
    EXPECT_EQ((std::vector<int> { 1, 2 }), selected(d, prim, "@group_top == 1"));
    EXPECT_EQ((std::vector<int> { 0, 3 }), selected(d, prim, "@group_top!=1"));
    EXPECT_EQ((std::vector<int> { 0, 3 }), selected(d, prim, "@group_top=0"));
    EXPECT_EQ((std::vector<int> { 1, 2 }), selected(d, prim, "@group_top>0"));
    EXPECT_EQ((std::vector<int> { 0, 3 }), selected(d, prim, "!@group_top=1"));
    EXPECT_EQ((std::vector<int> {}), selected(d, prim, "@group_missing=1"));
    EXPECT_EQ((std::vector<int> { 4 }), selected(d, eGeoAttribClassPoint, "@group_pin=1"));
    EXPECT_EQ((std::vector<int> {}), selected(d, eGeoAttribClassPoint, "@group_top=1"));

    std::vector<int> pinVertices;
    d.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        if (d.vertexPoint(vertex) == 4) {
            pinVertices.push_back(int(vertex));
        }
    });
    EXPECT_EQ(pinVertices, selected(d, eGeoAttribClassVertex, "@group_pin=1"));
}

TEST(GeoOpUtilsTest, ARealGroupAttributeWinsOverTheGroup)
{
    GeoDetailBuilder builder(detailWithGroups());
    GeoAttributeDesc desc;
    desc.name = "group_top";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& a = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    a.set<std::int32_t>(0, 1);
    a.set<std::int32_t>(3, 1);
    const GeoDetail d = builder.finish();
    EXPECT_EQ((std::vector<int> { 0, 3 }), selected(d, eGeoAttribClassPrimitive, "@group_top=1"));
    EXPECT_EQ((std::vector<int> { 1, 2 }), selected(d, eGeoAttribClassPrimitive, "top"));
}

TEST(GeoOpUtils, GuessGroupTypeReadsGroupMembershipTerms)
{
    const GeoDetail d = detailWithGroups();
    GeoGroupSelectionRules rules;
    rules.classes = { eGeoSelectionClassPoints, eGeoSelectionClassEdges, eGeoSelectionClassPrimitives };
    rules.fallback = eGeoSelectionClassPoints;
    GeoGroupSelection selection;
    std::string error;
    ASSERT_TRUE(geoResolveGroupSelection(d, "@group_top=1", std::nullopt, rules, &selection, &error)) << error;
    EXPECT_EQ(eGeoSelectionClassPrimitives, selection.groupClass());
    rules.fallback = eGeoSelectionClassPrimitives;
    ASSERT_TRUE(geoResolveGroupSelection(d, "@group_pin=1", std::nullopt, rules, &selection, &error)) << error;
    EXPECT_EQ(eGeoSelectionClassPoints, selection.groupClass());
}

TEST(GeoOpUtils, GuessGroupTypeFindsAVertexGroupByItsExactName)
{
    GeoDetailBuilder builder;
    builder.appendPoints(3);
    const GeoOffset tri[] = { 0, 1, 2 };
    builder.appendPrimitive(eGeoPrimitivePolygon, tri);
    builder.addGroup(eGeoAttribClassVertex, "seam").add(0);
    const GeoDetail d = builder.finish();
    GeoGroupSelectionRules rules;
    rules.classes = { eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives };
    rules.fallback = eGeoSelectionClassPoints;
    GeoGroupSelection selection;
    std::string error;
    ASSERT_TRUE(geoResolveGroupSelection(d, "@group_seam=1", std::nullopt, rules, &selection, &error)) << error;
    EXPECT_EQ(eGeoSelectionClassVertices, selection.groupClass());
}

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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoAttribReduce.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribPromote.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribPromote::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribPromote produces geometry");

namespace {
// A 2x2 grid of quads: nine points, four quads.
GeoDetail
smallGrid()
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { 2., 2. };
    p.gridRows = 2;
    p.gridColumns = 2;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

GeoDetail
withFloatAttribute(const GeoDetail& input,
                   GeoAttribClassEnum cls,
                   const std::string& name,
                   const std::vector<float>& values)
{
    GeoDetailBuilder builder(input);
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& a = builder.addAttribute(cls, desc);
    for (std::size_t i = 0; i < a.size(); ++i) {
        a.set<float>(i, values[i % values.size()]);
    }

    return builder.finish();
}

struct Result {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    GeoDetail detail;
};

Result
run(const GeoDetail& input,
    const GeoAttribPromoteParams& params)
{
    Result r;
    GeoDetailBuilder builder(input);
    r.ok = GeoAttribPromote::promoteAttributes(builder, params, &r.error, &r.warnings);
    r.detail = builder.finish();

    return r;
}

GeoAttribPromoteParams
pointToPrimitive(const std::string& name,
                 GeoReduceMethodEnum method)
{
    GeoAttribPromoteParams p;
    p.originalName = name;
    p.originalClass = eGeoAttribClassPoint;
    p.newClass = eGeoAttribClassPrimitive;
    p.method = method;

    return p;
}

std::vector<GeoOffset>
primitivePoints(const GeoDetail& d,
                GeoOffset prim)
{
    std::vector<GeoOffset> points;
    const GeoVertexRange range = d.primitiveVertices(prim);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        points.push_back(d.vertexPoint(v));
    }

    return points;
}

// Reduces the five points of a detail whose attribute holds {3, 1, 4, 1, 5}, optionally over a subset.
struct Crafted {
    GeoAttribute source;
    std::vector<double> weights = { 1., 2., 3., 4., 5. };

    Crafted()
    {
        GeoDetailBuilder builder;
        builder.appendPoints(5);
        GeoAttributeDesc desc;
        desc.name = "v";
        desc.storage = eGeoStorageFloat32;
        GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
        const float values[] = { 3.f, 1.f, 4.f, 1.f, 5.f };
        for (std::size_t i = 0; i < 5; ++i) {
            a.set<float>(i, values[i]);
        }
        source = a;
    }

    GeoAttribute reduce(GeoReduceMethodEnum method,
                        const std::vector<std::size_t>& sources,
                        const std::vector<double>& w,
                        std::size_t* winner = nullptr) const
    {
        std::string error;
        const std::optional<GeoAttributeDesc> desc = geoReduceDesc(source.desc(), method, &error);
        EXPECT_TRUE(desc.has_value()) << error;
        GeoAttribute dst(desc.value_or(source.desc()), 1);
        std::size_t localWinner = kGeoReduceNoWinner;
        EXPECT_TRUE(geoReduceInto(source, sources, w, method, dst, 0, winner ? winner : &localWinner, &error)) << error;

        return dst;
    }

    float scalar(GeoReduceMethodEnum method,
                 std::size_t* winner = nullptr) const
    {
        return reduce(method, { 0, 1, 2, 3, 4 }, weights, winner).get<float>(0);
    }

    std::vector<float> array(GeoReduceMethodEnum method,
                             const std::vector<double>& w) const
    {
        const GeoAttribute a = reduce(method, { 0, 1, 2, 3, 4 }, w);
        EXPECT_TRUE(a.isArray());
        std::vector<float> out;
        a.getArray<float>(0, out);

        return out;
    }
};
} // anonymous namespace

TEST(GeoAttribReduceTest, EveryMethodOnOneSet)
{
    const Crafted c;
    std::size_t winner = 0;
    EXPECT_FLOAT_EQ(5.f, c.scalar(eGeoReduceMaximum, &winner));
    EXPECT_EQ(std::size_t(4), winner);
    EXPECT_FLOAT_EQ(1.f, c.scalar(eGeoReduceMinimum, &winner));
    EXPECT_EQ(std::size_t(1), winner);
    EXPECT_FLOAT_EQ(2.8f, c.scalar(eGeoReduceAverage, &winner));
    EXPECT_EQ(kGeoReduceNoWinner, winner);
    EXPECT_FLOAT_EQ(1.f, c.scalar(eGeoReduceMode, &winner));
    EXPECT_EQ(std::size_t(1), winner);
    EXPECT_FLOAT_EQ(3.f, c.scalar(eGeoReduceMedian, &winner));
    EXPECT_EQ(std::size_t(0), winner);
    EXPECT_FLOAT_EQ(14.f, c.scalar(eGeoReduceSum));
    EXPECT_FLOAT_EQ(52.f, c.scalar(eGeoReduceSumOfSquares));
    EXPECT_NEAR(std::sqrt(10.4), c.scalar(eGeoReduceRootMeanSquare), 1e-5);
    EXPECT_FLOAT_EQ(3.f, c.scalar(eGeoReduceFirstMatch, &winner));
    EXPECT_EQ(std::size_t(0), winner);
    EXPECT_FLOAT_EQ(5.f, c.scalar(eGeoReduceLastMatch, &winner));
    EXPECT_EQ(std::size_t(4), winner);
    EXPECT_NEAR(46. / 15., c.scalar(eGeoReduceWeightedAverage), 1e-5);
    EXPECT_FLOAT_EQ(46.f, c.scalar(eGeoReduceWeightedSum));
    EXPECT_FLOAT_EQ(3.f, c.scalar(eGeoReduceMinimumWeight, &winner));
    EXPECT_EQ(std::size_t(0), winner);
    EXPECT_FLOAT_EQ(5.f, c.scalar(eGeoReduceMaximumWeight, &winner));
    EXPECT_EQ(std::size_t(4), winner);

    EXPECT_EQ((std::vector<float> { 3.f, 1.f, 4.f, 1.f, 5.f }), c.array(eGeoReduceArrayOfAll, c.weights));
    EXPECT_EQ((std::vector<float> { 3.f, 1.f, 4.f, 5.f }), c.array(eGeoReduceUniqueValues, c.weights));
    EXPECT_EQ((std::vector<float> { 3.f, 1.f, 4.f, 1.f, 5.f }), c.array(eGeoReduceConcatenate, c.weights));
    EXPECT_EQ((std::vector<float> { 5.f, 1.f, 4.f, 1.f, 3.f }), c.array(eGeoReduceConcatenateInWeightOrder, { 5., 4., 3., 2., 1. }));
}

TEST(GeoAttribReduceTest, EvenMedianIsTheMeanOfTheMiddleTwo)
{
    const Crafted c;
    std::size_t winner = 0;
    const GeoAttribute a = c.reduce(eGeoReduceMedian, { 0, 1, 2, 3 }, {}, &winner);
    EXPECT_FLOAT_EQ(2.f, a.get<float>(0));
    EXPECT_EQ(std::size_t(3), winner);
}

TEST(GeoAttribReduceTest, NoSourcesLeaveTheDefault)
{
    const Crafted c;
    const GeoAttribute a = c.reduce(eGeoReduceSum, {}, {});
    EXPECT_FLOAT_EQ(0.f, a.get<float>(0));
}

TEST(GeoAttribReduceTest, IntegersKeepTheirStorageExceptForAverages)
{
    GeoDetailBuilder builder;
    builder.appendPoints(3);
    GeoAttributeDesc desc;
    desc.name = "n";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
    a.set<std::int32_t>(0, 2);
    a.set<std::int32_t>(1, 7);
    a.set<std::int32_t>(2, 4);
    const GeoAttribute src = a;
    const std::vector<std::size_t> all = { 0, 1, 2 };
    std::string error;

    const std::optional<GeoAttributeDesc> maxDesc = geoReduceDesc(src.desc(), eGeoReduceMaximum, &error);
    ASSERT_TRUE(maxDesc.has_value());
    EXPECT_EQ(eGeoStorageInt32, maxDesc->storage);
    GeoAttribute maxOut(*maxDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceMaximum, maxOut, 0, nullptr, &error)) << error;
    EXPECT_EQ(7, maxOut.get<std::int32_t>(0));

    const std::optional<GeoAttributeDesc> avgDesc = geoReduceDesc(src.desc(), eGeoReduceAverage, &error);
    ASSERT_TRUE(avgDesc.has_value());
    EXPECT_EQ(eGeoStorageFloat32, avgDesc->storage);
    GeoAttribute avgOut(*avgDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceAverage, avgOut, 0, nullptr, &error)) << error;
    EXPECT_FLOAT_EQ(13.f / 3.f, avgOut.get<float>(0));
}

TEST(GeoAttribReduceTest, StringsTakeOnlyTheSelectionAndArrayMethods)
{
    GeoDetailBuilder builder;
    builder.appendPoints(4);
    GeoAttributeDesc desc;
    desc.name = "s";
    desc.storage = eGeoStorageString;
    GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
    const char* const names[] = { "b", "a", "b", "c" };
    for (std::size_t i = 0; i < 4; ++i) {
        a.setString(i, names[i]);
    }
    const GeoAttribute src = a;
    const std::vector<std::size_t> all = { 0, 1, 2, 3 };
    std::string error;

    const std::optional<GeoAttributeDesc> modeDesc = geoReduceDesc(src.desc(), eGeoReduceMode, &error);
    ASSERT_TRUE(modeDesc.has_value());
    GeoAttribute mode(*modeDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceMode, mode, 0, nullptr, &error)) << error;
    EXPECT_EQ("b", std::string(mode.getString(0)));

    const std::optional<GeoAttributeDesc> uniqueDesc = geoReduceDesc(src.desc(), eGeoReduceUniqueValues, &error);
    ASSERT_TRUE(uniqueDesc.has_value());
    GeoAttribute unique(*uniqueDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceUniqueValues, unique, 0, nullptr, &error)) << error;
    std::vector<std::string> values;
    unique.getStringArray(0, values);
    EXPECT_EQ((std::vector<std::string> { "b", "a", "c" }), values);

    EXPECT_FALSE(geoReduceDesc(src.desc(), eGeoReduceSum, &error).has_value());
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(geoReduceDesc(src.desc(), eGeoReduceConcatenate, &error).has_value());
}

TEST(GeoAttribReduceTest, DictsMergeKeysWithTheLaterSourceWinning)
{
    GeoDetailBuilder builder;
    builder.appendPoints(3);
    GeoAttributeDesc desc;
    desc.name = "d";
    desc.storage = eGeoStorageDict;
    GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
    a.setDict(0, GeoDict::make({ { "a", GeoDictValue(1) } }));
    a.setDict(1, GeoDict::make({ { "a", GeoDictValue(2) }, { "b", GeoDictValue(3) } }));
    a.setDict(2, GeoDict::make({ { "c", GeoDictValue(4) } }));
    const GeoAttribute src = a;
    const std::vector<std::size_t> all = { 0, 1, 2 };
    std::string error;

    const std::optional<GeoAttributeDesc> avgDesc = geoReduceDesc(src.desc(), eGeoReduceAverage, &error);
    ASSERT_TRUE(avgDesc.has_value());
    GeoAttribute merged(*avgDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceAverage, merged, 0, nullptr, &error)) << error;
    const GeoDictConstPtr m = merged.getDict(0);
    ASSERT_EQ(std::size_t(3), m->size());
    EXPECT_EQ(2, m->find("a")->asInt());
    EXPECT_EQ(3, m->find("b")->asInt());
    EXPECT_EQ(4, m->find("c")->asInt());

    const std::optional<GeoAttributeDesc> firstDesc = geoReduceDesc(src.desc(), eGeoReduceFirstMatch, &error);
    ASSERT_TRUE(firstDesc.has_value());
    GeoAttribute first(*firstDesc, 1);
    ASSERT_TRUE(geoReduceInto(src, all, {}, eGeoReduceFirstMatch, first, 0, nullptr, &error)) << error;
    EXPECT_EQ(std::size_t(1), first.getDict(0)->size());
}

TEST(GeoAttribPromoteTest, PointToPrimitiveAverageMatchesHandValues)
{
    const GeoDetail grid = smallGrid();
    ASSERT_EQ(GeoIndex(9), grid.pointCount());
    ASSERT_EQ(GeoIndex(4), grid.primitiveCount());

    const Result ones = run(withFloatAttribute(grid, eGeoAttribClassPoint, "v", { 1.f }), pointToPrimitive("v", eGeoReduceAverage));
    ASSERT_TRUE(ones.ok) << ones.error;
    const GeoAttribute* onesOut = ones.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    ASSERT_NE(nullptr, onesOut);
    ones.detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_FLOAT_EQ(1.f, onesOut->get<float>(std::size_t(prim)));
    });
    EXPECT_EQ(nullptr, ones.detail.findAttribute(eGeoAttribClassPoint, "v"));

    std::vector<float> values;
    for (int i = 0; i < 9; ++i) {
        values.push_back(float(i * i));
    }
    const Result r = run(withFloatAttribute(grid, eGeoAttribClassPoint, "v", values), pointToPrimitive("v", eGeoReduceAverage));
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    ASSERT_NE(nullptr, out);
    grid.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        double sum = 0.;
        const std::vector<GeoOffset> points = primitivePoints(grid, prim);
        EXPECT_EQ(std::size_t(4), points.size());
        for (const GeoOffset p : points) {
            sum += values[std::size_t(p)];
        }
        EXPECT_FLOAT_EQ(float(sum / 4.), out->get<float>(std::size_t(prim)));
    });
}

TEST(GeoAttribPromoteTest, PrimitiveToPointGathersTheUsingPrimitives)
{
    const GeoDetail grid = smallGrid();
    const GeoDetail input = withFloatAttribute(grid, eGeoAttribClassPrimitive, "q", { 1.f, 2.f, 3.f, 4.f });
    GeoAttribPromoteParams p;
    p.originalName = "q";
    p.originalClass = eGeoAttribClassPrimitive;
    p.newClass = eGeoAttribClassPoint;
    p.method = eGeoReduceSum;
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPoint, "q");
    ASSERT_NE(nullptr, out);
    double all = 0.;
    r.detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        double expected = 0.;
        grid.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const std::vector<GeoOffset> points = primitivePoints(grid, prim);
            if (std::find(points.begin(), points.end(), point) != points.end()) {
                expected += double(prim) + 1.;
            }
        });
        EXPECT_FLOAT_EQ(float(expected), out->get<float>(std::size_t(point)));
        all += expected;
    });
    EXPECT_DOUBLE_EQ(4. * (1. + 2. + 3. + 4.), all);
}

TEST(GeoAttribPromoteTest, ArrayOfAllAndUniqueValuesMakeArrays)
{
    const GeoDetail input = withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 7.f, 7.f, 2.f });
    const Result all = run(input, pointToPrimitive("v", eGeoReduceArrayOfAll));
    ASSERT_TRUE(all.ok) << all.error;
    const GeoAttribute* a = all.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    ASSERT_NE(nullptr, a);
    EXPECT_TRUE(a->isArray());
    const Result unique = run(input, pointToPrimitive("v", eGeoReduceUniqueValues));
    ASSERT_TRUE(unique.ok) << unique.error;
    const GeoAttribute* u = unique.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    ASSERT_NE(nullptr, u);
    EXPECT_TRUE(u->isArray());
    all.detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(std::size_t(4), a->arrayLength(std::size_t(prim)));
        std::vector<float> values;
        u->getArray<float>(std::size_t(prim), values);
        std::set<float> distinct(values.begin(), values.end());
        EXPECT_EQ(distinct.size(), values.size());
        EXPECT_LE(values.size(), std::size_t(3));
    });
}

TEST(GeoAttribPromoteTest, APieceAttributeAveragesPerPiece)
{
    const GeoDetail grid = smallGrid();
    std::vector<float> values;
    for (int i = 0; i < 9; ++i) {
        values.push_back(float(i));
    }
    GeoDetailBuilder builder(withFloatAttribute(grid, eGeoAttribClassPoint, "v", values));
    GeoAttributeDesc desc;
    desc.name = "name";
    desc.storage = eGeoStorageString;
    GeoAttribute& names = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    names.setString(0, "a");
    names.setString(1, "a");
    names.setString(2, "b");
    names.setString(3, "b");
    const GeoDetail input = builder.finish();

    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceAverage);
    p.usePieceAttribute = true;
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    ASSERT_NE(nullptr, out);
    std::map<std::string, std::set<GeoOffset>> pieces;
    for (GeoOffset prim = 0; prim < 4; ++prim) {
        const std::vector<GeoOffset> points = primitivePoints(grid, prim);
        pieces[prim < 2 ? "a" : "b"].insert(points.begin(), points.end());
    }
    for (GeoOffset prim = 0; prim < 4; ++prim) {
        const std::set<GeoOffset>& points = pieces[prim < 2 ? "a" : "b"];
        double sum = 0.;
        for (const GeoOffset point : points) {
            sum += double(point);
        }
        EXPECT_FLOAT_EQ(float(sum / double(points.size())), out->get<float>(std::size_t(prim)));
    }
    EXPECT_FLOAT_EQ(out->get<float>(0), out->get<float>(1));
    EXPECT_FLOAT_EQ(out->get<float>(2), out->get<float>(3));
}

TEST(GeoAttribPromoteTest, AMissingPieceAttributeIsAnError)
{
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceAverage);
    p.usePieceAttribute = true;
    const Result r = run(withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 1.f }), p);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(GeoAttribPromoteTest, TheIndexAttributeNamesTheMaximumPoint)
{
    const GeoDetail grid = smallGrid();
    std::vector<float> values;
    for (int i = 0; i < 9; ++i) {
        values.push_back(float((i * 5) % 9));
    }
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceMaximum);
    p.useIndexAttribute = true;
    const Result r = run(withFloatAttribute(grid, eGeoAttribClassPoint, "v", values), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    const GeoAttribute* index = r.detail.findAttribute(eGeoAttribClassPrimitive, "index");
    ASSERT_NE(nullptr, out);
    ASSERT_NE(nullptr, index);
    grid.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        GeoOffset best = -1;
        for (const GeoOffset point : primitivePoints(grid, prim)) {
            if (best < 0 || values[std::size_t(point)] > values[std::size_t(best)]) {
                best = point;
            }
        }
        EXPECT_EQ(std::int32_t(best), index->get<std::int32_t>(std::size_t(prim)));
        EXPECT_FLOAT_EQ(values[std::size_t(best)], out->get<float>(std::size_t(prim)));
    });
}

TEST(GeoAttribPromoteTest, GlobsRenameByTheMatchedPart)
{
    std::string name;
    ASSERT_TRUE(GeoAttribPromote::renameByPattern("instance*", "my*instance", "instanceA", &name));
    EXPECT_EQ("myAinstance", name);
    ASSERT_TRUE(GeoAttribPromote::renameByPattern("a?_*", "*_*", "ab_cd", &name));
    EXPECT_EQ("b_cd", name);
    EXPECT_FALSE(GeoAttribPromote::renameByPattern("instance*", "x*", "other", &name));

    GeoDetail input = withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "instanceA", { 1.f });
    input = withFloatAttribute(input, eGeoAttribClassPoint, "instanceB", { 3.f });
    GeoAttribPromoteParams p = pointToPrimitive("instance*", eGeoReduceMaximum);
    p.changeNewName = true;
    p.newName = "my*instance";
    const Result r = run(input, p);
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_NE(nullptr, r.detail.findAttribute(eGeoAttribClassPrimitive, "myAinstance"));
    ASSERT_NE(nullptr, r.detail.findAttribute(eGeoAttribClassPrimitive, "myBinstance"));
    EXPECT_FLOAT_EQ(3.f, r.detail.findAttribute(eGeoAttribClassPrimitive, "myBinstance")->get<float>(0));
    EXPECT_EQ(nullptr, r.detail.findAttribute(eGeoAttribClassPoint, "instanceA"));

    p.newName = "same";
    const Result clash = run(input, p);
    EXPECT_FALSE(clash.ok);
}

TEST(GeoAttribPromoteTest, KeepingTheOriginalLeavesItInPlace)
{
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceMaximum);
    p.deleteOriginal = false;
    const Result r = run(withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 1.f }), p);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(nullptr, r.detail.findAttribute(eGeoAttribClassPoint, "v"));
    EXPECT_NE(nullptr, r.detail.findAttribute(eGeoAttribClassPrimitive, "v"));
}

TEST(GeoAttribPromoteTest, VertexToPointOfTheSameNameAlwaysDeletesTheOriginal)
{
    GeoAttribPromoteParams p;
    p.originalName = "w";
    p.originalClass = eGeoAttribClassVertex;
    p.newClass = eGeoAttribClassPoint;
    p.method = eGeoReduceAverage;
    p.deleteOriginal = false;
    const Result r = run(withFloatAttribute(smallGrid(), eGeoAttribClassVertex, "w", { 2.f }), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPoint, "w");
    ASSERT_NE(nullptr, out);
    EXPECT_FLOAT_EQ(2.f, out->get<float>(0));
    EXPECT_EQ(nullptr, r.detail.findAttribute(eGeoAttribClassVertex, "w"));

    p.changeNewName = true;
    p.newName = "w2";
    const Result renamed = run(withFloatAttribute(smallGrid(), eGeoAttribClassVertex, "w", { 2.f }), p);
    ASSERT_TRUE(renamed.ok) << renamed.error;
    EXPECT_NE(nullptr, renamed.detail.findAttribute(eGeoAttribClassVertex, "w"));
    EXPECT_NE(nullptr, renamed.detail.findAttribute(eGeoAttribClassPoint, "w2"));
}

TEST(GeoAttribPromoteTest, TheSameClassWithoutAPieceWarnsAndChangesNothing)
{
    const GeoDetail input = withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 1.f });
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceAverage);
    p.newClass = eGeoAttribClassPoint;
    const Result r = run(input, p);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(std::size_t(1), r.warnings.size());
    EXPECT_EQ(input.contentHash(), r.detail.contentHash());
}

TEST(GeoAttribPromoteTest, EverythingToTheDetailSums)
{
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceSum);
    p.newClass = eGeoAttribClassDetail;
    const Result r = run(withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 2.f }), p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassDetail, "v");
    ASSERT_NE(nullptr, out);
    EXPECT_FLOAT_EQ(18.f, out->get<float>(0));
}

TEST(GeoAttribPromoteTest, AMethodAStringCannotTakeIsAnError)
{
    GeoDetailBuilder builder(smallGrid());
    GeoAttributeDesc desc;
    desc.name = "s";
    desc.storage = eGeoStorageString;
    builder.addAttribute(eGeoAttribClassPoint, desc);
    const Result r = run(builder.finish(), pointToPrimitive("s", eGeoReduceSum));
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(GeoAttribPromoteTest, AnIndexNameEqualToAPromotedNameIsAnError)
{
    GeoAttribPromoteParams p = pointToPrimitive("index", eGeoReduceMaximum);
    p.useIndexAttribute = true;
    const Result single = run(withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "index", { 1.f, 2.f }), p);
    EXPECT_FALSE(single.ok);
    EXPECT_NE(std::string::npos, single.error.find("index"));

    GeoDetail input = withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "a", { 1.f });
    input = withFloatAttribute(input, eGeoAttribClassPoint, "id_a", { 2.f });
    p = pointToPrimitive("a id_a", eGeoReduceMaximum);
    p.useIndexAttribute = true;
    p.indexAttribute = "id";
    const Result several = run(input, p);
    EXPECT_FALSE(several.ok);
    EXPECT_NE(std::string::npos, several.error.find("id_a"));

    p.indexAttribute = "winner";
    const Result apart = run(input, p);
    ASSERT_TRUE(apart.ok) << apart.error;
    EXPECT_NE(nullptr, apart.detail.findAttribute(eGeoAttribClassPrimitive, "a"));
    EXPECT_NE(nullptr, apart.detail.findAttribute(eGeoAttribClassPrimitive, "id_a"));
    EXPECT_NE(nullptr, apart.detail.findAttribute(eGeoAttribClassPrimitive, "winner_a"));
    EXPECT_NE(nullptr, apart.detail.findAttribute(eGeoAttribClassPrimitive, "winner_id_a"));
}

TEST(GeoAttribPromoteTest, AnIndexNameEqualToThePieceAttributeIsAnError)
{
    GeoDetailBuilder builder(withFloatAttribute(smallGrid(), eGeoAttribClassPoint, "v", { 1.f }));
    GeoAttributeDesc desc;
    desc.name = "piece";
    desc.storage = eGeoStorageInt32;
    builder.addAttribute(eGeoAttribClassPrimitive, desc);
    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceMaximum);
    p.usePieceAttribute = true;
    p.pieceAttribute = "piece";
    p.useIndexAttribute = true;
    p.indexAttribute = "piece";
    const Result r = run(builder.finish(), p);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(GeoAttribPromoteTest, TombstonedPointsKeepHolesAndIndexInDenseOrder)
{
    const GeoDetail grid = smallGrid();
    std::vector<float> values;
    for (int i = 0; i < 9; ++i) {
        values.push_back(float(i));
    }
    GeoDetailBuilder builder(withFloatAttribute(grid, eGeoAttribClassPoint, "v", values));
    const GeoOffset firstPrim = grid.primitiveMap().offsetFromIndex(0);
    const std::vector<GeoOffset> deleted = { firstPrim };
    builder.deletePrimitives(deleted, true);
    const GeoDetail holed = builder.finish();
    ASSERT_LT(GeoOffset(0), holed.pointMap().tombstoneCount());

    GeoAttribPromoteParams p = pointToPrimitive("v", eGeoReduceMaximum);
    p.useIndexAttribute = true;
    const Result r = run(holed, p);
    ASSERT_TRUE(r.ok) << r.error;
    const GeoAttribute* out = r.detail.findAttribute(eGeoAttribClassPrimitive, "v");
    const GeoAttribute* index = r.detail.findAttribute(eGeoAttribClassPrimitive, "index");
    ASSERT_NE(nullptr, out);
    ASSERT_NE(nullptr, index);
    EXPECT_EQ(holed.primitiveMap().offsetSize(), r.detail.primitiveMap().offsetSize());
    holed.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        GeoOffset best = -1;
        for (const GeoOffset point : primitivePoints(holed, prim)) {
            if (best < 0 || values[std::size_t(point)] > values[std::size_t(best)]) {
                best = point;
            }
        }
        EXPECT_EQ(std::int32_t(holed.pointMap().indexFromOffset(best)), index->get<std::int32_t>(std::size_t(prim)));
        EXPECT_FLOAT_EQ(values[std::size_t(best)], out->get<float>(std::size_t(prim)));
    });
}

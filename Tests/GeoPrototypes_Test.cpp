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
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoPrototypes.h"

NATRON_NAMESPACE_USING

static_assert(GeoPrototypes::kNodeSpec.outputKind == eDataKindGeometry, "GeoPrototypes produces geometry");

namespace {

// Four triangles in the XY plane; triangle k is k + 1 wide and carries the name pk and path /pk.
GeoDetail
fourPrototypes()
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(12);
    std::vector<GeoOffset> corners;
    for (int k = 0; k < 4; ++k) {
        const double width = k + 1.;
        builder.setPointPosition(first + 3 * k, 0., 0., 0.);
        builder.setPointPosition(first + 3 * k + 1, width, 0., 0.);
        builder.setPointPosition(first + 3 * k + 2, 0., 1., 0.);
        for (int c = 0; c < 3; ++c) {
            corners.push_back(first + 3 * k + c);
        }
    }
    const std::int32_t counts[4] = { 3, 3, 3, 3 };
    const GeoOffset prim = builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& name = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "name", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    GeoAttribute& path = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "path", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    for (int k = 0; k < 4; ++k) {
        name.setString(std::size_t(prim + k), "p" + std::to_string(k));
        path.setString(std::size_t(prim + k), "/p" + std::to_string(k));
    }

    return builder.finish();
}

GeoDetail
pointRow(int count,
         bool withIds = false)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    GeoAttribute* id = withIds ? &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false }) : nullptr;
    for (int i = 0; i < count; ++i) {
        builder.setPointPosition(first + i, 0., 100. * i, 0.);
        if (id) {
            id->set<std::int32_t>(std::size_t(first + i), 1000 + i);
        }
    }

    return builder.finish();
}

GeoDetail
assigned(const GeoDetail& points,
         const GeoDetail& prototypes,
         const GeoPrototypesParams& params,
         std::vector<std::string>* warnings = nullptr,
         bool* ok = nullptr)
{
    GeoDetailBuilder builder(points);
    std::string error;
    const bool result = geoPrototypes(builder, prototypes, params, &error, warnings);
    if (ok) {
        *ok = result;
    } else {
        EXPECT_TRUE(result) << error;
    }

    return builder.finish();
}

std::vector<int>
ints(const GeoDetail& detail,
     const std::string& name)
{
    std::vector<int> out;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        out.push_back(attribute->get<std::int32_t>(std::size_t(o)));
    });

    return out;
}

// Points named by @p names, each with an index of -1.
GeoDetail
namedPoints(const std::vector<std::string>& names)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints((GeoIndex)names.size());
    GeoAttribute& name = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "name", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    GeoAttribute& index = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "index", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    for (std::size_t i = 0; i < names.size(); ++i) {
        builder.setPointPosition(first + (GeoOffset)i, 0., 100. * (double)i, 0.);
        name.setString(std::size_t(first) + i, names[i]);
        index.set<std::int32_t>(std::size_t(first) + i, -1);
    }

    return builder.finish();
}
} // anonymous namespace

TEST(GeoPrototypesTest, RandomSpreadsEvenly)
{
    const std::vector<int> values = ints(assigned(pointRow(10000), fourPrototypes(), GeoPrototypesParams()), "index");
    ASSERT_EQ(values.size(), 10000u);
    std::map<int, int> counts;
    for (int v : values) {
        ++counts[v];
    }
    ASSERT_EQ(counts.size(), 4u);
    for (int k = 0; k < 4; ++k) {
        EXPECT_NEAR(counts[k] / 10000., 0.25, 0.02) << k;
    }
}

TEST(GeoPrototypesTest, PrototypesGroupLimitsTheChoice)
{
    GeoPrototypesParams p;
    p.rows[0].prototypesGroup = "1-2";
    std::map<int, int> counts;
    for (int v : ints(assigned(pointRow(1000), fourPrototypes(), p), "index")) {
        ++counts[v];
    }
    ASSERT_EQ(counts.size(), 2u);
    EXPECT_GT(counts[1], 0);
    EXPECT_GT(counts[2], 0);
}

TEST(GeoPrototypesTest, RandomFollowsIdNotPointNumber)
{
    const GeoDetail points = pointRow(200, true);
    const std::vector<int> full = ints(assigned(points, fourPrototypes(), GeoPrototypesParams()), "index");

    GeoDetailBuilder thinner(points);
    std::vector<GeoOffset> doomed;
    thinner.detail().pointMap().forEachLive([&](GeoIndex i, GeoOffset o) {
        if (i % 2 == 0) {
            doomed.push_back(o);
        }
    });
    thinner.deletePoints(doomed);
    const std::vector<int> half = ints(assigned(thinner.finish(), fourPrototypes(), GeoPrototypesParams()), "index");
    ASSERT_EQ(half.size(), 100u);
    for (std::size_t i = 0; i < half.size(); ++i) {
        EXPECT_EQ(half[i], full[2 * i + 1]) << i;
    }
}

TEST(GeoPrototypesTest, MatchingByNameWritesTheIndex)
{
    GeoPrototypesParams p;
    p.rows[0].prototypeIndex = eGeoPrototypesPrototypeIndexName;
    p.rows[0].prototypeAttribute = "name";
    std::vector<std::string> warnings;
    const GeoDetail out = assigned(namedPoints({ "p2", "p0", "nope", "p3", "elm" }), fourPrototypes(), p, &warnings);
    EXPECT_EQ(ints(out, "index"), std::vector<int>({ 2, 0, -1, 3, -1 }));
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find(" 2 "), std::string::npos) << warnings[0];
}

TEST(GeoPrototypesTest, NameOutsideTheGroupIsUnmatched)
{
    GeoPrototypesParams p;
    p.rows[0].prototypesGroup = "0-1";
    p.rows[0].prototypeIndex = eGeoPrototypesPrototypeIndexName;
    p.rows[0].prototypeAttribute = "name";
    std::vector<std::string> warnings;
    const GeoDetail out = assigned(namedPoints({ "p1", "p3" }), fourPrototypes(), p, &warnings);
    EXPECT_EQ(ints(out, "index"), std::vector<int>({ 1, -1 }));
    EXPECT_EQ(warnings.size(), 1u);
}

TEST(GeoPrototypesTest, WritesNameAndPath)
{
    GeoPrototypesParams p;
    GeoPrototypesRow index;
    GeoPrototypesRow name;
    name.pointIndex = eGeoPrototypesPointIndexName;
    name.pointAttribute = "name";
    GeoPrototypesRow path;
    path.pointIndex = eGeoPrototypesPointIndexPath;
    path.pointAttribute = "path";
    p.rows = { index, name, path };
    const GeoDetail out = assigned(pointRow(50), fourPrototypes(), p);
    const std::vector<int> numbers = ints(out, "index");
    const GeoAttribute* names = out.findAttribute(eGeoAttribClassPoint, "name");
    const GeoAttribute* paths = out.findAttribute(eGeoAttribClassPoint, "path");
    ASSERT_NE(names, nullptr);
    ASSERT_NE(paths, nullptr);
    std::size_t i = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        const std::string expected = "p" + std::to_string(numbers[i++]);
        EXPECT_EQ(std::string(names->getString(std::size_t(o))), expected);
        EXPECT_EQ(std::string(paths->getString(std::size_t(o))), "/" + expected);
    });
}

TEST(GeoPrototypesTest, MatchingByIndexAndLaterRowsWin)
{
    GeoDetailBuilder builder(pointRow(4));
    GeoAttribute& want = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "want", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    const std::int32_t wanted[4] = { 3, 1, 7, 0 };
    std::size_t i = 0;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        want.set<std::int32_t>(std::size_t(o), wanted[i++]);
    });
    const GeoDetail points = builder.finish();

    GeoPrototypesParams p;
    GeoPrototypesRow first;
    first.prototypesGroup = "2";
    GeoPrototypesRow second;
    second.pointsGroup = "0-1";
    second.prototypeIndex = eGeoPrototypesPrototypeIndexIndex;
    second.prototypeAttribute = "want";
    p.rows = { first, second };
    std::vector<std::string> warnings;
    EXPECT_EQ(ints(assigned(points, fourPrototypes(), p, &warnings), "index"), std::vector<int>({ 3, 1, 2, 2 }));
    EXPECT_TRUE(warnings.empty());
}

TEST(GeoPrototypesTest, EmptyPrototypesGroupWarns)
{
    GeoPrototypesParams p;
    std::vector<std::string> warnings;
    GeoDetailBuilder none;
    const GeoDetail out = assigned(namedPoints({ "a", "b", "c" }), none.finish(), p, &warnings);
    EXPECT_EQ(ints(out, "index"), std::vector<int>({ -1, -1, -1 }));
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find('3'), std::string::npos) << warnings[0];
}

TEST(GeoPrototypesTest, MissingAttributesFail)
{
    GeoPrototypesParams p;
    p.rows[0].prototypeIndex = eGeoPrototypesPrototypeIndexName;
    p.rows[0].prototypeAttribute = "species";
    bool ok = true;
    assigned(pointRow(3), fourPrototypes(), p, nullptr, &ok);
    EXPECT_FALSE(ok);

    GeoPrototypesParams q;
    q.rows[0].prototypeIndex = eGeoPrototypesPrototypeIndexIndex;
    q.rows[0].prototypeAttribute = "variant";
    ok = true;
    assigned(pointRow(3), fourPrototypes(), q, nullptr, &ok);
    EXPECT_FALSE(ok);
}

TEST(GeoPrototypesTest, ResultDrivesCopyToPoints)
{
    const GeoDetailConstPtr prototypes = std::make_shared<const GeoDetail>(fourPrototypes());
    const GeoDetail points = assigned(pointRow(40), *prototypes, GeoPrototypesParams());
    const std::vector<int> chosen = ints(points, "index");

    GeoCopyToPointsParams params;
    params.usePieceAttribute = true;
    params.pieceAttribute = "index";
    params.useTargetOrientations = false;
    GeoDetailBuilder out;
    std::string error;
    ASSERT_TRUE(copyGeometryToPoints(prototypes, points, params, out, &error)) << error;
    const GeoDetail copies = out.finish();
    ASSERT_EQ(copies.primitiveCount(), 40);

    // Each copy sits on its own point, 100 apart in Y, and its width names the prototype copied.
    std::map<int, std::array<double, 2>> extent;
    copies.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        const std::array<double, 3> pos = copies.pointPosition(o);
        const int point = (int)std::lround(pos[1] / 100.);
        auto found = extent.find(point);
        if (found == extent.end()) {
            extent[point] = { pos[0], pos[0] };
        } else {
            found->second = { std::min(found->second[0], pos[0]), std::max(found->second[1], pos[0]) };
        }
    });
    ASSERT_EQ(extent.size(), 40u);
    for (int i = 0; i < 40; ++i) {
        EXPECT_NEAR(extent[i][1] - extent[i][0], chosen[std::size_t(i)] + 1., 1e-6) << i;
    }
}

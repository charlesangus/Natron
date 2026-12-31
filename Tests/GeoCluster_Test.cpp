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
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"
#include "Engine/Nodes/Geometry/GeoCluster.h"

NATRON_NAMESPACE_USING

static_assert(GeoCluster::kNodeSpec.outputKind == eDataKindGeometry, "GeoCluster produces geometry");

namespace {

double
unit(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

GeoDetail
scattered(int count,
          double extent)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    for (int i = 0; i < count; ++i) {
        builder.setPointPosition(first + i, extent * unit(geoRandomBits(11, i, 0)), 0., extent * unit(geoRandomBits(11, i, 1)));
    }

    return builder.finish();
}

// A row of points 0.01 apart along X, so neighbours sit well inside one clump of size 1.
GeoDetail
line(int count)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    for (int i = 0; i < count; ++i) {
        builder.setPointPosition(first + i, 0.01 * i, 0., 0.);
    }

    return builder.finish();
}

GeoDetail
clustered(const GeoDetail& source,
          const GeoClusterParams& params,
          bool* ok = nullptr,
          std::string* error = nullptr)
{
    GeoDetailBuilder builder(source);
    const bool result = geoCluster(builder, params, error);
    if (ok) {
        *ok = result;
    }

    return builder.finish();
}

std::vector<int>
indices(const GeoDetail& detail,
        const std::string& name = "index")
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

GeoClusterParams
rows(std::initializer_list<double> probabilities)
{
    GeoClusterParams p;
    p.rows.clear();
    for (double probability : probabilities) {
        GeoClusterRow row;
        row.probability = probability;
        p.rows.push_back(row);
    }

    return p;
}
} // anonymous namespace

TEST(GeoClusterTest, SharesFollowTheProbabilities)
{
    const int count = 100000;
    const GeoDetail source = scattered(count, 100.);
    for (double roughness : { 0., 0.7 }) {
        GeoClusterParams p = rows({ 1., 2., 1. });
        p.roughness = roughness;
        const std::vector<int> values = indices(clustered(source, p));
        ASSERT_EQ(values.size(), (std::size_t)count);
        std::map<int, int> counts;
        for (int v : values) {
            ++counts[v];
        }
        EXPECT_EQ(counts.size(), 3u);
        EXPECT_NEAR(counts[0] / (double)count, 0.25, 0.03) << roughness;
        EXPECT_NEAR(counts[1] / (double)count, 0.50, 0.03) << roughness;
        EXPECT_NEAR(counts[2] / (double)count, 0.25, 0.03) << roughness;
    }
}

TEST(GeoClusterTest, ZeroProbabilityRowsGetNothing)
{
    const GeoDetail source = scattered(20000, 100.);
    const std::vector<int> values = indices(clustered(source, rows({ 0., 1., 0., 1. })));
    for (int v : values) {
        EXPECT_TRUE(v == 1 || v == 3) << v;
    }
}

TEST(GeoClusterTest, NeighboursShareAValue)
{
    const std::vector<int> values = indices(clustered(line(10000), rows({ 1., 1. })));
    ASSERT_EQ(values.size(), 10000u);
    int changes = 0;
    for (std::size_t i = 1; i < values.size(); ++i) {
        changes += values[i] != values[i - 1];
    }
    // Independent coin flips would change about 5000 times along 100 units.
    EXPECT_LT(changes, 500);
    EXPECT_GT(changes, 0);
}

TEST(GeoClusterTest, BlurFraysTheEdges)
{
    const GeoDetail source = line(10000);
    GeoClusterParams p = rows({ 1., 1. });
    p.blurRadius = 0.5;
    const std::vector<int> sharp = indices(clustered(source, rows({ 1., 1. })));
    const std::vector<int> blurred = indices(clustered(source, p));
    int sharpChanges = 0;
    int blurredChanges = 0;
    for (std::size_t i = 1; i < sharp.size(); ++i) {
        sharpChanges += sharp[i] != sharp[i - 1];
        blurredChanges += blurred[i] != blurred[i - 1];
    }
    EXPECT_GT(blurredChanges, 2 * sharpChanges);

    p.blurAmount = 0.;
    EXPECT_EQ(indices(clustered(source, p)), sharp);
}

TEST(GeoClusterTest, ResultIsRepeatable)
{
    const GeoDetail source = scattered(5000, 20.);
    const GeoClusterParams p = rows({ 1., 3. });
    EXPECT_EQ(indices(clustered(source, p)), indices(clustered(source, p)));
}

TEST(GeoClusterTest, GroupLimitsTheWrittenPoints)
{
    const GeoDetail source = scattered(100, 20.);
    GeoClusterParams p = rows({ 0., 1. });
    p.group = "0-9";
    const std::vector<int> values = indices(clustered(source, p));
    ASSERT_EQ(values.size(), 100u);
    for (std::size_t i = 0; i < values.size(); ++i) {
        EXPECT_EQ(values[i], i < 10 ? 1 : 0) << i;
    }
}

TEST(GeoClusterTest, StringRowsWriteTheirValues)
{
    const GeoDetail source = scattered(5000, 50.);
    GeoClusterParams p = rows({ 1., 1. });
    p.attribute = "name";
    p.attributeType = eGeoClusterAttributeString;
    p.rows[0].value = "oak";
    p.rows[1].value = "birch";
    const GeoDetail out = clustered(source, p);
    const GeoAttribute* name = out.findAttribute(eGeoAttribClassPoint, "name");
    ASSERT_NE(name, nullptr);
    EXPECT_EQ(name->storage(), eGeoStorageString);
    std::map<std::string, int> counts;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        ++counts[std::string(name->getString(std::size_t(o)))];
    });
    EXPECT_EQ(counts.size(), 2u);
    EXPECT_GT(counts["oak"], 1000);
    EXPECT_GT(counts["birch"], 1000);
}

TEST(GeoClusterTest, VisualizeColoursEachValueAlike)
{
    const GeoDetail source = scattered(2000, 20.);
    GeoClusterParams p = rows({ 1., 1., 1. });
    p.visualize = true;
    const GeoDetail out = clustered(source, p);
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    const GeoAttribute* index = out.findAttribute(eGeoAttribClassPoint, "index");
    ASSERT_NE(cd, nullptr);
    ASSERT_NE(index, nullptr);
    std::map<int, std::array<float, 3>> colours;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        const std::array<float, 3> c = { cd->get<float>(std::size_t(o), 0), cd->get<float>(std::size_t(o), 1), cd->get<float>(std::size_t(o), 2) };
        const int v = index->get<std::int32_t>(std::size_t(o));
        const auto found = colours.find(v);
        if (found == colours.end()) {
            colours[v] = c;
        } else {
            EXPECT_EQ(found->second, c);
        }
    });
    ASSERT_EQ(colours.size(), 3u);
    EXPECT_NE(colours[0], colours[1]);
    EXPECT_NE(colours[1], colours[2]);
}

TEST(GeoClusterTest, BadSettingsFail)
{
    const GeoDetail source = scattered(10, 1.);
    bool ok = true;
    std::string error;
    clustered(source, rows({ 0., 0. }), &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(error.empty());

    ok = true;
    clustered(source, rows({}), &ok, &error);
    EXPECT_FALSE(ok);

    GeoClusterParams p = rows({ 1. });
    p.attribute = "P";
    p.attributeType = eGeoClusterAttributeString;
    ok = true;
    error.clear();
    clustered(source, p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("P"), std::string::npos);
}

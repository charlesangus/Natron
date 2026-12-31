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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"
#include "Engine/Nodes/Geometry/GeoPrune.h"

NATRON_NAMESPACE_USING

static_assert(GeoPrune::kNodeSpec.outputKind == eDataKindGeometry, "GeoPrune produces geometry");

namespace {

double
unit(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

// count points scattered over a 100-unit square in the XZ plane, each with an int id and a mask
// of maskValue, or i / count when maskValue is negative.
GeoDetail
scattered(int count,
          double maskValue)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    GeoAttribute& mask = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "mask", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    GeoAttribute& id = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    for (int i = 0; i < count; ++i) {
        const GeoOffset o = first + i;
        builder.setPointPosition(o, 100. * unit(geoRandomBits(7, i, 0)), 0., 100. * unit(geoRandomBits(7, i, 1)));
        mask.set<float>(std::size_t(o), maskValue < 0. ? (float)i / (float)count : (float)maskValue);
        id.set<std::int32_t>(std::size_t(o), i);
    }

    return builder.finish();
}

GeoDetail
pruned(const GeoDetail& source,
       const GeoPruneParams& params,
       bool* ok = nullptr,
       std::string* error = nullptr)
{
    GeoDetailBuilder builder(source);
    const bool result = geoPrune(builder, params, error);
    if (ok) {
        *ok = result;
    }

    return builder.finish();
}

std::set<std::int32_t>
keptIds(const GeoDetail& detail)
{
    std::set<std::int32_t> ids;
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, "id");
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        ids.insert(id->get<std::int32_t>(std::size_t(o)));
    });

    return ids;
}
} // anonymous namespace

TEST(GeoPruneTest, RandomKeepsTheMaskShare)
{
    const GeoDetail source = scattered(100000, 0.3);
    GeoPruneParams p;
    const GeoDetail out = pruned(source, p);
    EXPECT_NEAR((double)out.pointCount() / 100000., 0.3, 0.01);
}

TEST(GeoPruneTest, NoiseKeepsTheMaskShare)
{
    const GeoDetail source = scattered(100000, 0.3);
    GeoPruneParams p;
    p.method = eGeoPruneMethodNoise;
    const GeoDetail out = pruned(source, p);
    EXPECT_NEAR((double)out.pointCount() / 100000., 0.3, 0.03);
}

TEST(GeoPruneTest, ZeroRemovesAndOneKeeps)
{
    for (GeoPruneMethodEnum method : { eGeoPruneMethodRandom, eGeoPruneMethodNoise }) {
        GeoPruneParams p;
        p.method = method;
        EXPECT_EQ(pruned(scattered(5000, 0.), p).pointCount(), 0);
        EXPECT_EQ(pruned(scattered(5000, 1.), p).pointCount(), 5000);
    }
}

TEST(GeoPruneTest, ThresholdKeepsExactlyThePointsAbove)
{
    const int count = 1000;
    const GeoDetail source = scattered(count, -1.);
    GeoPruneParams p;
    p.method = eGeoPruneMethodThreshold;
    p.threshold = 0.5;
    const std::set<std::int32_t> kept = keptIds(pruned(source, p));
    for (int i = 0; i < count; ++i) {
        EXPECT_EQ(kept.count(i) == 1, (float)i / (float)count > 0.5f) << i;
    }
}

TEST(GeoPruneTest, GroupLimitsThePrunedPoints)
{
    const GeoDetail source = scattered(100, 0.);
    GeoPruneParams p;
    p.group = "0-49";
    const std::set<std::int32_t> kept = keptIds(pruned(source, p));
    EXPECT_EQ(kept.size(), 50u);
    EXPECT_EQ(*kept.begin(), 50);
}

TEST(GeoPruneTest, UpstreamDeletionKeepsTheRestsChoice)
{
    for (GeoPruneMethodEnum method : { eGeoPruneMethodRandom, eGeoPruneMethodNoise }) {
        const GeoDetail source = scattered(5000, 0.5);
        GeoPruneParams p;
        p.method = method;
        const std::set<std::int32_t> full = keptIds(pruned(source, p));

        GeoDetailBuilder thinner(source);
        std::vector<GeoOffset> doomed;
        thinner.detail().pointMap().forEachLive([&](GeoIndex i, GeoOffset o) {
            if (i % 3 == 0) {
                doomed.push_back(o);
            }
        });
        thinner.deletePoints(doomed);
        const std::set<std::int32_t> reduced = keptIds(pruned(thinner.finish(), p));

        ASSERT_FALSE(reduced.empty());
        for (int i = 0; i < 5000; ++i) {
            if (i % 3 != 0) {
                EXPECT_EQ(full.count(i), reduced.count(i)) << i;
            }
        }
    }
}

TEST(GeoPruneTest, MissingAttributesFailAndRemoveNothing)
{
    const GeoDetail source = scattered(100, 0.);
    GeoPruneParams p;
    p.attribute = "density";
    bool ok = true;
    std::string error;
    const GeoDetail out = pruned(source, p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("density"), std::string::npos);
    EXPECT_EQ(out.pointCount(), 100);

    GeoPruneParams seed;
    seed.seedAttribute = "rest";
    ok = true;
    error.clear();
    EXPECT_EQ(pruned(source, seed, &ok, &error).pointCount(), 100);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("rest"), std::string::npos);

    seed.method = eGeoPruneMethodThreshold;
    ok = false;
    pruned(source, seed, &ok, &error);
    EXPECT_TRUE(ok);
}

TEST(GeoPruneTest, PrimitivesLoseOnlyPrunedPoints)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(6);
    GeoAttribute& mask = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "mask", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    for (int i = 0; i < 6; ++i) {
        builder.setPointPosition(first + i, (double)i, 0., 0.);
    }
    // The first line keeps three of its four points; the second loses both of its.
    const float masks[6] = { 1.f, 0.f, 1.f, 1.f, 0.f, 0.f };
    for (int i = 0; i < 6; ++i) {
        mask.set<float>(std::size_t(first + i), masks[i]);
    }
    const std::array<GeoOffset, 4> line = { first, first + 1, first + 2, first + 3 };
    const std::array<GeoOffset, 2> pair = { first + 4, first + 5 };
    builder.appendPrimitive(eGeoPrimitivePolyline, line);
    builder.appendPrimitive(eGeoPrimitivePolyline, pair);
    GeoPruneParams p;
    const GeoDetail out = pruned(builder.finish(), p);
    EXPECT_EQ(out.pointCount(), 3);
    ASSERT_EQ(out.primitiveCount(), 1);
    EXPECT_EQ(out.vertexCount(), 3);
}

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
#include <map>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribBlur.h"
#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribNoise::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribNoise produces geometry");
static_assert(GeoAttribBlur::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribBlur produces geometry");
static_assert(GeoAttribRandomize::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribRandomize produces geometry");

namespace {
constexpr int kRows = 10;

// A unit grid in the XZ plane centred on the origin, (kRows + 1)^2 points.
GeoDetail
gridDetail()
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { 1., 1. };
    params.gridRows = kRows;
    params.gridColumns = kRows;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

std::vector<GeoOffset>
livePoints(const GeoDetail& detail)
{
    std::vector<GeoOffset> points;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });

    return points;
}

std::vector<float>
valuesOf(const GeoDetail& detail,
         const std::string& name,
         int component = 0)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    std::vector<float> values;
    if (attribute == nullptr) {
        return values;
    }
    for (GeoOffset p : livePoints(detail)) {
        values.push_back(attribute->get<float>((std::size_t)p, component));
    }

    return values;
}

GeoDetail
noised(const GeoDetail& source,
       const GeoAttribNoiseParams& params,
       bool* ok = nullptr,
       std::string* error = nullptr)
{
    GeoDetailBuilder builder(source);
    const bool result = geoAttribNoise(builder, params, error);
    if (ok) {
        *ok = result;
    }

    return builder.finish();
}

GeoAttribNoiseParams
noiseParams()
{
    GeoAttribNoiseParams p;
    p.attributes = "n";
    p.frequency = { 3.7, 3.7, 3.7 };

    return p;
}

double
maxDifference(const std::vector<float>& a,
              const std::vector<float>& b)
{
    double worst = 0.;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        worst = std::max(worst, (double)std::fabs(a[i] - b[i]));
    }

    return worst;
}

bool
allFinite(const std::vector<float>& v)
{
    for (float f : v) {
        if (!std::isfinite(f)) {
            return false;
        }
    }

    return true;
}
} // anonymous namespace

TEST(GeoAttribNoiseTest, DeterministicPerSeed)
{
    const GeoDetail grid = gridDetail();
    GeoAttribNoiseParams p = noiseParams();
    p.seed = 3;
    const std::vector<float> a = valuesOf(noised(grid, p), "n");
    const std::vector<float> b = valuesOf(noised(grid, p), "n");
    ASSERT_EQ((std::size_t)((kRows + 1) * (kRows + 1)), a.size());
    EXPECT_EQ(a, b);
    EXPECT_GT(maxDifference(a, std::vector<float>(a.size(), 0.f)), 0.01);

    p.seed = 4;
    EXPECT_GT(maxDifference(a, valuesOf(noised(grid, p), "n")), 0.01);
}

TEST(GeoAttribNoiseTest, ChangesWithOffsetAndTime)
{
    const GeoDetail grid = gridDetail();
    GeoAttribNoiseParams p = noiseParams();
    const std::vector<float> base = valuesOf(noised(grid, p), "n");

    GeoAttribNoiseParams moved = p;
    moved.offset = { 0.37, 0., 0. };
    EXPECT_GT(maxDifference(base, valuesOf(noised(grid, moved), "n")), 0.01);

    GeoAttribNoiseParams animated = p;
    animated.animationSpeed = 0.3;
    animated.time = 5.;
    EXPECT_GT(maxDifference(base, valuesOf(noised(grid, animated), "n")), 0.01);
    animated.time = 0.;
    EXPECT_EQ(base, valuesOf(noised(grid, animated), "n"));
}

TEST(GeoAttribNoiseTest, TypesRangesAndOperations)
{
    const GeoDetail grid = gridDetail();
    for (GeoAttribNoiseTypeEnum type : { eGeoAttribNoisePerlin, eGeoAttribNoiseSimplex, eGeoAttribNoiseWorley, eGeoAttribNoiseCurl }) {
        GeoAttribNoiseParams p = noiseParams();
        p.noiseType = type;
        p.size = 3;
        p.fractal = eGeoAttribNoiseFractalFBm;
        bool ok = false;
        const GeoDetail out = noised(grid, p, &ok);
        ASSERT_TRUE(ok) << (int)type;
        for (int c = 0; c < 3; ++c) {
            EXPECT_TRUE(allFinite(valuesOf(out, "n", c))) << (int)type;
        }
    }

    GeoAttribNoiseParams positive = noiseParams();
    positive.range = eGeoAttribNoisePositive;
    for (float v : valuesOf(noised(grid, positive), "n")) {
        EXPECT_GE(v, 0.f);
        EXPECT_LE(v, 1.f);
    }

    GeoAttribNoiseParams set = noiseParams();
    const GeoDetail once = noised(grid, set);
    GeoAttribNoiseParams add = set;
    add.operation = eGeoAttribNoiseAdd;
    const std::vector<float> doubled = valuesOf(noised(once, add), "n");
    const std::vector<float> single = valuesOf(once, "n");
    for (std::size_t i = 0; i < single.size(); ++i) {
        EXPECT_NEAR(2. * single[i], doubled[i], 1e-5);
    }
}

TEST(GeoAttribNoiseTest, IntegerAttributesRoundAndTextFails)
{
    GeoDetailBuilder builder(gridDetail());
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "count", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "label", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    const GeoDetail source = builder.finish();

    GeoAttribNoiseParams p = noiseParams();
    p.attributes = "count";
    p.amplitude = 10.;
    bool ok = false;
    const GeoDetail out = noised(source, p, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* count = out.findAttribute(eGeoAttribClassPoint, "count");
    ASSERT_TRUE(count != nullptr);
    bool anyNonZero = false;
    for (GeoOffset o : livePoints(out)) {
        anyNonZero = anyNonZero || count->get<std::int32_t>((std::size_t)o) != 0;
    }
    EXPECT_TRUE(anyNonZero);

    p.attributes = "label";
    std::string error;
    noised(source, p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(std::string::npos, error.find("label"));
}

namespace {
std::array<double, 2>
xzOf(const GeoDetail& detail,
     GeoOffset p)
{
    const std::array<double, 3> q = detail.pointPosition(p);

    return { q[0], q[2] };
}

GeoOffset
pointAt(const GeoDetail& detail,
        double x,
        double z)
{
    for (GeoOffset p : livePoints(detail)) {
        const std::array<double, 2> q = xzOf(detail, p);
        if (std::fabs(q[0] - x) < 1e-6 && std::fabs(q[1] - z) < 1e-6) {
            return p;
        }
    }

    return -1;
}

GeoDetail
deltaGrid(GeoOffset* centre)
{
    GeoDetailBuilder builder(gridDetail());
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "v", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    *centre = pointAt(builder.detail(), 0., 0.);
    builder.attributeForWriting(eGeoAttribClassPoint, "v")->set<float>((std::size_t)*centre, 1.f);

    return builder.finish();
}
} // anonymous namespace

TEST(GeoAttribBlurTest, ConnectivityConservesSumAndSpreadsSymmetrically)
{
    GeoOffset centre = -1;
    const GeoDetail source = deltaGrid(&centre);
    ASSERT_GE(centre, 0);

    GeoAttribBlurParams p;
    p.attributes = "v";
    p.iterations = 3;
    p.stepSize = 0.5;
    GeoDetailBuilder builder(source);
    std::string error;
    ASSERT_TRUE(geoAttribBlur(builder, p, &error)) << error;
    const GeoDetail out = builder.finish();

    const GeoAttribute* v = out.findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_TRUE(v != nullptr);
    double sum = 0.;
    int touched = 0;
    for (GeoOffset o : livePoints(out)) {
        const float value = v->get<float>((std::size_t)o);
        sum += value;
        touched += value > 0.f ? 1 : 0;
        EXPECT_GE(value, 0.f);
    }
    EXPECT_NEAR(1., sum, 1e-5);
    EXPECT_GT(touched, 5);
    EXPECT_LT(v->get<float>((std::size_t)centre), 1.f);

    for (GeoOffset o : livePoints(out)) {
        const std::array<double, 2> q = xzOf(out, o);
        const float value = v->get<float>((std::size_t)o);
        const GeoOffset mirrorX = pointAt(out, -q[0], q[1]);
        const GeoOffset mirrorZ = pointAt(out, q[0], -q[1]);
        const GeoOffset swapped = pointAt(out, q[1], q[0]);
        ASSERT_GE(mirrorX, 0);
        ASSERT_GE(mirrorZ, 0);
        ASSERT_GE(swapped, 0);
        EXPECT_NEAR(value, v->get<float>((std::size_t)mirrorX), 1e-6);
        EXPECT_NEAR(value, v->get<float>((std::size_t)mirrorZ), 1e-6);
        EXPECT_NEAR(value, v->get<float>((std::size_t)swapped), 1e-6);
    }
}

TEST(GeoAttribBlurTest, ProximityAndPinning)
{
    GeoOffset centre = -1;
    const GeoDetail source = deltaGrid(&centre);

    GeoAttribBlurParams proximity;
    proximity.attributes = "v";
    proximity.mode = eGeoAttribBlurProximity;
    proximity.proximityRadius = 0.12;
    proximity.maxPoints = 8;
    GeoDetailBuilder builder(source);
    std::string error;
    ASSERT_TRUE(geoAttribBlur(builder, proximity, &error)) << error;
    const GeoDetail out = builder.finish();
    EXPECT_LT(out.findAttribute(eGeoAttribClassPoint, "v")->get<float>((std::size_t)centre), 1.f);

    GeoAttribBlurParams pinned;
    pinned.attributes = "v";
    pinned.pinBorderPoints = true;
    pinned.iterations = 4;
    GeoDetailBuilder pinnedBuilder(gridDetail());
    GeoAttribute& ramp = pinnedBuilder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "v", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    for (GeoOffset o : livePoints(pinnedBuilder.detail())) {
        const double x = pinnedBuilder.detail().pointPosition(o)[0];
        ramp.set<float>((std::size_t)o, (float)(x * x));
    }
    const GeoDetail rampDetail = pinnedBuilder.finish();
    GeoDetailBuilder blurBuilder(rampDetail);
    ASSERT_TRUE(geoAttribBlur(blurBuilder, pinned, &error)) << error;
    const GeoDetail blurred = blurBuilder.finish();
    const GeoOffset corner = pointAt(blurred, -0.5, -0.5);
    ASSERT_GE(corner, 0);
    EXPECT_EQ(rampDetail.findAttribute(eGeoAttribClassPoint, "v")->get<float>((std::size_t)corner),
              blurred.findAttribute(eGeoAttribClassPoint, "v")->get<float>((std::size_t)corner));
    const GeoOffset middle = pointAt(blurred, 0., 0.);
    ASSERT_GE(middle, 0);
    EXPECT_GT(blurred.findAttribute(eGeoAttribClassPoint, "v")->get<float>((std::size_t)middle), 1e-4f);

    GeoAttribBlurParams missing;
    missing.attributes = "nothing";
    GeoDetailBuilder missingBuilder(source);
    EXPECT_FALSE(geoAttribBlur(missingBuilder, missing, &error));
    EXPECT_NE(std::string::npos, error.find("nothing"));
}

TEST(GeoAttribBlurTest, DictAttributeFails)
{
    GeoDetailBuilder base(gridDetail());
    GeoAttributeDesc desc;
    desc.name = "meta";
    desc.storage = eGeoStorageDict;
    base.addAttribute(eGeoAttribClassPoint, desc);
    GeoDetailBuilder builder(base.finish());
    GeoAttribBlurParams p;
    p.attributes = "meta";
    std::string error;
    EXPECT_FALSE(geoAttribBlur(builder, p, &error));
    EXPECT_NE(std::string::npos, error.find("dict"));
}

TEST(GeoAttribRandomizeTest, DirectionsAndOrientationsAreUnitLength)
{
    const GeoDetail grid = gridDetail();
    for (GeoAttribRandomizeDistributionEnum kind : { eGeoAttribRandomizeDirection, eGeoAttribRandomizeOrientation }) {
        GeoAttribRandomizeParams p;
        p.attribute = "r";
        p.distribution = kind;
        p.seed = 11;
        GeoDetailBuilder builder(grid);
        std::string error;
        ASSERT_TRUE(geoAttribRandomize(builder, p, &error)) << error;
        const GeoDetail out = builder.finish();
        const GeoAttribute* r = out.findAttribute(eGeoAttribClassPoint, "r");
        ASSERT_TRUE(r != nullptr);
        const int count = kind == eGeoAttribRandomizeDirection ? 3 : 4;
        ASSERT_EQ(count, r->tupleSize());
        double meanX = 0.;
        for (GeoOffset o : livePoints(out)) {
            double lengthSquared = 0.;
            for (int c = 0; c < count; ++c) {
                const double v = r->get<float>((std::size_t)o, c);
                lengthSquared += v * v;
            }
            EXPECT_NEAR(1., std::sqrt(lengthSquared), 1e-5);
            meanX += r->get<float>((std::size_t)o, 0);
        }
        EXPECT_LT(std::fabs(meanX / (double)livePoints(out).size()), 0.3);
    }
}

TEST(GeoAttribRandomizeTest, UnitDistributionsRejectAnAttributeOfTheWrongTupleSize)
{
    GeoDetailBuilder base(gridDetail());
    base.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "r", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false });
    const GeoDetail grid = base.finish();
    for (GeoAttribRandomizeDistributionEnum kind : { eGeoAttribRandomizeDirection, eGeoAttribRandomizeOrientation }) {
        GeoAttribRandomizeParams p;
        p.attribute = "r";
        p.distribution = kind;
        GeoDetailBuilder builder(grid);
        std::string error;
        EXPECT_FALSE(geoAttribRandomize(builder, p, &error));
        EXPECT_NE(std::string::npos, error.find("\"r\""));
    }
}

TEST(GeoAttribRandomizeTest, UniformStaysInRange)
{
    GeoAttribRandomizeParams p;
    p.attribute = "r";
    p.dimensions = 2;
    p.minimum = -2.;
    p.maximum = 5.;
    GeoDetailBuilder builder(gridDetail());
    std::string error;
    ASSERT_TRUE(geoAttribRandomize(builder, p, &error)) << error;
    const GeoDetail out = builder.finish();
    for (int c = 0; c < 2; ++c) {
        for (float v : valuesOf(out, "r", c)) {
            EXPECT_GE(v, -2.f);
            EXPECT_LT(v, 5.f);
        }
    }
}

TEST(GeoAttribRandomizeTest, IdKeepsValuesWhenOtherPointsAreDeleted)
{
    GeoDetailBuilder builder(gridDetail());
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    GeoAttribute* id = builder.attributeForWriting(eGeoAttribClassPoint, "id");
    std::int32_t next = 100;
    for (GeoOffset o : livePoints(builder.detail())) {
        id->set<std::int32_t>((std::size_t)o, next++);
    }
    const GeoDetail source = builder.finish();

    GeoAttribRandomizeParams p;
    p.attribute = "r";
    p.seed = 5;
    auto valuesById = [](const GeoDetail& detail) {
        std::map<std::int32_t, float> byId;
        const GeoAttribute* ids = detail.findAttribute(eGeoAttribClassPoint, "id");
        const GeoAttribute* r = detail.findAttribute(eGeoAttribClassPoint, "r");
        for (GeoOffset o : livePoints(detail)) {
            byId[ids->get<std::int32_t>((std::size_t)o)] = r->get<float>((std::size_t)o);
        }

        return byId;
    };

    GeoDetailBuilder full(source);
    std::string error;
    ASSERT_TRUE(geoAttribRandomize(full, p, &error)) << error;
    const std::map<std::int32_t, float> before = valuesById(full.detail());

    GeoDetailBuilder reduced(source);
    std::vector<GeoOffset> doomed;
    const std::vector<GeoOffset> points = livePoints(reduced.detail());
    for (std::size_t i = 0; i < points.size(); i += 3) {
        doomed.push_back(points[i]);
    }
    reduced.deletePoints(doomed, eGeoPointDeleteDegenerate);
    ASSERT_TRUE(geoAttribRandomize(reduced, p, &error)) << error;
    const std::map<std::int32_t, float> after = valuesById(reduced.detail());

    ASSERT_LT(after.size(), before.size());
    ASSERT_FALSE(after.empty());
    for (const auto& [key, value] : after) {
        ASSERT_TRUE(before.count(key) == 1);
        EXPECT_EQ(before.at(key), value);
    }

    GeoAttribRandomizeParams other = p;
    other.seed = 6;
    GeoDetailBuilder reseeded(source);
    ASSERT_TRUE(geoAttribRandomize(reseeded, other, &error)) << error;
    EXPECT_NE(before, valuesById(reseeded.detail()));
}

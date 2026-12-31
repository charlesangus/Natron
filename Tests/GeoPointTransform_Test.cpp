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
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"
#include "Engine/Nodes/Geometry/GeoPointTransform.h"
#include "Engine/Nodes/Geometry/GeoPrune.h"

NATRON_NAMESPACE_USING

static_assert(GeoPointTransform::kNodeSpec.outputKind == eDataKindGeometry, "GeoPointTransform produces geometry");

namespace {

typedef std::array<double, 3> V3;

constexpr double kTilt = 0.5235987755982988; // 30 degrees

double
dot(const V3& a,
    const V3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

double
length(const V3& a)
{
    return std::sqrt(dot(a, a));
}

// A 20x20 grid 0.5 apart in a plane tilted 30 degrees about X, each point with that plane's N.
GeoDetail
tiltedGrid(bool withNormals = true)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(400);
    GeoAttribute* n = withNormals ? &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false }) : nullptr;
    for (int i = 0; i < 400; ++i) {
        const double u = 0.5 * (i % 20);
        const double w = 0.5 * (i / 20);
        builder.setPointPosition(first + i, u, -w * std::sin(kTilt), w * std::cos(kTilt));
        if (n) {
            n->set<float>(std::size_t(first + i), 0.f, 0);
            n->set<float>(std::size_t(first + i), (float)std::cos(kTilt), 1);
            n->set<float>(std::size_t(first + i), (float)std::sin(kTilt), 2);
        }
    }

    return builder.finish();
}

GeoDetail
transformed(const GeoDetail& source,
            const GeoPointTransformParams& params,
            std::vector<std::string>* warnings = nullptr)
{
    GeoDetailBuilder builder(source);
    std::string error;
    EXPECT_TRUE(geoPointTransform(builder, params, &error, warnings)) << error;

    return builder.finish();
}

std::vector<V3>
vectors(const GeoDetail& detail,
        const char* name)
{
    std::vector<V3> out;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        V3 v = { 0., 0., 0. };
        for (int c = 0; c < std::min(3, attribute->tupleSize()); ++c) {
            v[std::size_t(c)] = attribute->get<float>(std::size_t(o), c);
        }
        out.push_back(v);
    });

    return out;
}

std::vector<V3>
positions(const GeoDetail& detail)
{
    std::vector<V3> out;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        out.push_back(detail.pointPosition(o));
    });

    return out;
}

void
expectNear(const V3& a,
           const V3& b,
           double tolerance)
{
    EXPECT_NEAR(a[0], b[0], tolerance);
    EXPECT_NEAR(a[1], b[1], tolerance);
    EXPECT_NEAR(a[2], b[2], tolerance);
}

// count points scattered over a 100-unit square in the XZ plane, each with a mask of maskValue.
GeoDetail
scatteredWithMask(int count,
                  float maskValue)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    GeoAttribute& mask = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "mask", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    for (int i = 0; i < count; ++i) {
        const GeoOffset o = first + i;
        const double x = (double)(geoRandomBits(11, i, 0) >> 11) * (100. / 9007199254740992.);
        const double z = (double)(geoRandomBits(11, i, 1) >> 11) * (100. / 9007199254740992.);
        builder.setPointPosition(o, x, 0., z);
        mask.set<float>(std::size_t(o), maskValue);
    }

    return builder.finish();
}

void
expectFramesValid(const GeoDetail& detail)
{
    const std::vector<V3> n = vectors(detail, "N");
    const std::vector<V3> up = vectors(detail, "up");
    ASSERT_EQ(n.size(), up.size());
    for (std::size_t i = 0; i < n.size(); ++i) {
        EXPECT_NEAR(length(n[i]), 1., 1e-5);
        EXPECT_NEAR(length(up[i]), 1., 1e-5);
        EXPECT_NEAR(dot(n[i], up[i]), 0., 1e-5);
    }
}
} // anonymous namespace

TEST(GeoPointTransformTest, DirectionBlendsFromNormalToUp)
{
    const GeoDetail grid = tiltedGrid();
    const V3 normal = { 0., std::cos(kTilt), std::sin(kTilt) };
    const V3 halfway = { 0., (std::cos(kTilt) + 1.) / length({ 0., std::cos(kTilt) + 1., std::sin(kTilt) }),
                         std::sin(kTilt) / length({ 0., std::cos(kTilt) + 1., std::sin(kTilt) }) };
    const std::array<std::pair<double, V3>, 4> cases = { { { 0., normal }, { 1., { 0., 1., 0. } }, { 0.5, halfway }, { -1., { 0., -1., 0. } } } };
    for (const auto& c : cases) {
        GeoPointTransformParams p;
        p.direction = c.first;
        const GeoDetail out = transformed(grid, p);
        for (const V3& up : vectors(out, "up")) {
            expectNear(up, c.second, 1e-5);
        }
        expectFramesValid(out);
    }
}

TEST(GeoPointTransformTest, MissingNormalWarnsAndUsesUp)
{
    std::vector<std::string> warnings;
    GeoPointTransformParams p;
    const GeoDetail out = transformed(tiltedGrid(false), p, &warnings);
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find("400"), std::string::npos) << warnings[0];
    for (const V3& up : vectors(out, "up")) {
        expectNear(up, { 0., 1., 0. }, 1e-6);
    }
    expectFramesValid(out);

    warnings.clear();
    p.direction = 1.;
    transformed(tiltedGrid(false), p, &warnings);
    EXPECT_TRUE(warnings.empty());
}

TEST(GeoPointTransformTest, NormalAlongForwardReferenceStaysFinite)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(2);
    GeoAttribute& n = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
    GeoAttribute& up = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "up", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false });
    for (int i = 0; i < 2; ++i) {
        n.set<float>(std::size_t(first + i), 1.f, 2);
        up.set<float>(std::size_t(first + i), 1.f, 2);
    }
    const GeoDetail source = builder.finish();
    for (bool initialize : { true, false }) {
        GeoPointTransformParams p;
        p.initializeDirection = initialize;
        expectFramesValid(transformed(source, p));
    }
}

TEST(GeoPointTransformTest, InitializeOffKeepsTheIncomingFrame)
{
    GeoPointTransformParams first;
    first.direction = 0.;
    const GeoDetail oriented = transformed(tiltedGrid(), first);
    GeoPointTransformParams p;
    p.initializeDirection = false;
    const GeoDetail out = transformed(oriented, p);
    const std::vector<V3> before = vectors(oriented, "up");
    const std::vector<V3> after = vectors(out, "up");
    const std::vector<V3> beforeN = vectors(oriented, "N");
    const std::vector<V3> afterN = vectors(out, "N");
    for (std::size_t i = 0; i < before.size(); ++i) {
        expectNear(after[i], before[i], 1e-6);
        expectNear(afterN[i], beforeN[i], 1e-6);
    }
}

TEST(GeoPointTransformTest, OrientIsReplacedByNAndUp)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(2);
    GeoAttribute& orient = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "orient", eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion, false });
    // 90 degrees about X: +Y goes to +Z and +Z to -Y.
    const float h = (float)std::sqrt(0.5);
    for (int i = 0; i < 2; ++i) {
        orient.set<float>(std::size_t(first + i), h, 0);
        orient.set<float>(std::size_t(first + i), h, 3);
    }
    builder.setPointPosition(first + 1, 5., 0., 0.);
    GeoPointTransformParams p;
    p.initializeDirection = false;
    p.group = "0";
    const GeoDetail out = transformed(builder.finish(), p);
    EXPECT_EQ(out.findAttribute(eGeoAttribClassPoint, "orient"), nullptr);
    const std::vector<V3> up = vectors(out, "up");
    const std::vector<V3> n = vectors(out, "N");
    for (int i = 0; i < 2; ++i) {
        expectNear(up[std::size_t(i)], { 0., 0., 1. }, 1e-6);
        expectNear(n[std::size_t(i)], { 0., -1., 0. }, 1e-6);
    }
}

TEST(GeoPointTransformTest, TranslateYMovesAlongUp)
{
    const GeoDetail grid = tiltedGrid();
    GeoPointTransformParams p;
    p.translate = { 0., 1., 0. };
    const GeoDetail out = transformed(grid, p);
    const std::vector<V3> before = positions(grid);
    const std::vector<V3> after = positions(out);
    const std::vector<V3> up = vectors(out, "up");
    for (std::size_t i = 0; i < before.size(); ++i) {
        expectNear({ after[i][0] - before[i][0], after[i][1] - before[i][1], after[i][2] - before[i][2] }, up[i], 1e-5);
    }
}

TEST(GeoPointTransformTest, RotationStepGivesFourHeadings)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(500);
    for (int i = 0; i < 500; ++i) {
        builder.setPointPosition(first + i, 0.37 * i, 0., 0.11 * i);
    }
    const GeoDetail source = builder.finish();
    GeoPointTransformParams p;
    p.direction = 1.;
    p.rotationVariance = { 0., 360., 0. };
    p.rotationStep = { 0., 90., 0. };
    const GeoDetail out = transformed(source, p);
    std::set<std::array<long, 3>> headings;
    for (const V3& n : vectors(out, "N")) {
        headings.insert({ std::lround(n[0] * 1000.), std::lround(n[1] * 1000.), std::lround(n[2] * 1000.) });
    }
    EXPECT_EQ(headings.size(), 4u);
    for (const V3& up : vectors(out, "up")) {
        expectNear(up, { 0., 1., 0. }, 1e-6);
    }
}

TEST(GeoPointTransformTest, ScaleLockRatios)
{
    const GeoDetail grid = tiltedGrid();
    GeoPointTransformParams xz;
    xz.lockRatio = eGeoPointTransformLockRatioXZ;
    xz.scaleVarianceXZY = { 1., 2. };
    const std::vector<V3> scales = vectors(transformed(grid, xz), "scale");
    ASSERT_EQ(scales.size(), 400u);
    bool anyDiffer = false;
    for (const V3& s : scales) {
        EXPECT_EQ(s[0], s[2]);
        EXPECT_GE(s[0], 1.);
        EXPECT_LE(s[0], 2.);
        EXPECT_GE(s[1], 1.);
        EXPECT_LE(s[1], 3.);
        anyDiffer = anyDiffer || s[0] != s[1];
    }
    EXPECT_TRUE(anyDiffer);

    GeoPointTransformParams xyz;
    xyz.scale = 2.;
    xyz.scaleVariance = 1.;
    const GeoDetail out = transformed(grid, xyz);
    EXPECT_EQ(out.findAttribute(eGeoAttribClassPoint, "scale"), nullptr);
    const GeoAttribute* pscale = out.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_NE(pscale, nullptr);
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
        const float v = pscale->get<float>(std::size_t(o));
        EXPECT_GE(v, 2.f);
        EXPECT_LE(v, 4.f);
    });
}

TEST(GeoPointTransformTest, ZeroRampGivesTheMinimum)
{
    const GeoDetail grid = tiltedGrid();
    GeoPointTransformParams p;
    p.direction = 1.;
    p.translateVariance = { 2., 4., 6. };
    p.translateUseRamp = true;
    p.translateRamp = [](double) { return 0.; };
    p.lockRatio = eGeoPointTransformLockRatioNone;
    p.scaleVarianceXYZ = { 1., 1., 1. };
    p.scaleUseRamp = true;
    p.scaleRamp = [](double) { return 0.; };
    const GeoDetail out = transformed(grid, p);
    const std::vector<V3> before = positions(grid);
    const std::vector<V3> after = positions(out);
    for (std::size_t i = 0; i < before.size(); ++i) {
        // Up is +Y, forward +Z and side +X here.
        expectNear({ after[i][0] - before[i][0], after[i][1] - before[i][1], after[i][2] - before[i][2] }, { -1., -2., -3. }, 1e-5);
    }
    for (const V3& s : vectors(out, "scale")) {
        expectNear(s, { 1., 1., 1. }, 0.);
    }
}

TEST(GeoPointTransformTest, SnapToSurfaceStaysOnTheHills)
{
    const double spacing = 0.1;
    const int side = 60;
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(side * side);
    GeoAttribute& n = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
    const auto height = [](double x, double z) {
        return 0.5 * std::sin(x) * std::cos(z);
    };
    for (int i = 0; i < side * side; ++i) {
        const double x = spacing * (i % side);
        const double z = spacing * (i / side);
        builder.setPointPosition(first + i, x, height(x, z), z);
        n.set<float>(std::size_t(first + i), 1.f, 1);
    }
    const GeoDetail hills = builder.finish();
    const std::vector<V3> surface = positions(hills);

    GeoPointTransformParams p;
    p.translateVariance = { 1., 0., 1. };
    p.snapToSurface = true;
    p.maximumPoints = 4;
    p.maximumDistance = 1.;
    const std::vector<V3> snapped = positions(transformed(hills, p));
    int moved = 0;
    for (std::size_t i = 0; i < snapped.size(); ++i) {
        double nearest = std::numeric_limits<double>::infinity();
        for (const V3& s : surface) {
            const V3 d = { snapped[i][0] - s[0], snapped[i][1] - s[1], snapped[i][2] - s[2] };
            nearest = std::min(nearest, length(d));
        }
        EXPECT_LT(nearest, spacing) << i;
        moved += length({ snapped[i][0] - surface[i][0], snapped[i][1] - surface[i][1], snapped[i][2] - surface[i][2] }) > spacing;
    }
    EXPECT_GT(moved, (int)snapped.size() / 2);
}

TEST(GeoPointTransformTest, SnapWithoutNeighboursKeepsThePosition)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(1);
    builder.setPointPosition(first, 1., 2., 3.);
    GeoPointTransformParams p;
    p.direction = 1.;
    p.translate = { 5., 1., 0. };
    p.snapToSurface = true;
    const std::vector<V3> out = positions(transformed(builder.finish(), p));
    ASSERT_EQ(out.size(), 1u);
    expectNear(out[0], { 1., 3., 3. }, 1e-6);
}

TEST(GeoPointTransformTest, VisualizeNoiseWritesTheRandomNumbers)
{
    for (GeoPointTransformMethodEnum method : { eGeoPointTransformMethodRandom, eGeoPointTransformMethodNoise }) {
        GeoPointTransformParams p;
        p.method = method;
        p.visualizeNoise = true;
        const std::vector<V3> cd = vectors(transformed(tiltedGrid(), p), "Cd");
        ASSERT_EQ(cd.size(), 400u);
        std::set<float> distinct;
        for (const V3& c : cd) {
            for (double v : c) {
                EXPECT_GE(v, 0.);
                EXPECT_LE(v, 1.);
                distinct.insert((float)v);
            }
        }
        EXPECT_GT(distinct.size(), 100u);
    }
}

TEST(GeoPointTransformTest, MissingSeedAttributeFails)
{
    GeoDetailBuilder builder(tiltedGrid());
    GeoPointTransformParams p;
    p.seedAttribute = "rest";
    std::string error;
    EXPECT_FALSE(geoPointTransform(builder, p, &error));
    EXPECT_NE(error.find("rest"), std::string::npos);
}

TEST(GeoPointTransformTest, PrunedPointsKeepTheFullScaleRange)
{
    const std::pair<GeoPruneMethodEnum, GeoPointTransformMethodEnum> methods[] = {
        { eGeoPruneMethodRandom, eGeoPointTransformMethodRandom },
        { eGeoPruneMethodNoise, eGeoPointTransformMethodNoise },
    };
    for (const auto& [pruneMethod, transformMethod] : methods) {
        GeoDetailBuilder builder(scatteredWithMask(40000, 0.3f));
        GeoPruneParams prune;
        prune.method = pruneMethod;
        std::string error;
        ASSERT_TRUE(geoPrune(builder, prune, &error)) << error;
        GeoPointTransformParams p;
        p.method = transformMethod;
        p.scaleVariance = 1.;
        const GeoDetail out = transformed(builder.finish(), p);
        const GeoAttribute* pscale = out.findAttribute(eGeoAttribClassPoint, "pscale");
        ASSERT_NE(pscale, nullptr);
        ASSERT_GT(out.pointCount(), 10000);
        double sum = 0.;
        int belowMask = 0;
        out.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
            const double r = (double)pscale->get<float>(std::size_t(o)) - 1.;
            sum += r;
            belowMask += r < 0.3 ? 1 : 0;
        });
        const double count = (double)out.pointCount();
        EXPECT_NEAR(sum / count, 0.5, 0.02) << (int)pruneMethod;
        EXPECT_NEAR(belowMask / count, 0.3, 0.02) << (int)pruneMethod;
    }
}

TEST(GeoPointTransformTest, MissingUpAttributeFails)
{
    for (const char* name : { "missing", "N1" }) {
        GeoDetailBuilder builder(tiltedGrid());
        GeoAttribute& narrow = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N1", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
        narrow.set<float>(0, 1.f);
        GeoPointTransformParams p;
        p.useUpAttribute = true;
        p.upAttribute = name;
        std::string error;
        EXPECT_FALSE(geoPointTransform(builder, p, &error));
        EXPECT_NE(error.find(name), std::string::npos) << error;
    }
}

TEST(GeoPointTransformTest, InitializeOffDoesNotWarnAboutNormals)
{
    std::vector<std::string> warnings;
    GeoPointTransformParams p;
    p.initializeDirection = false;
    expectFramesValid(transformed(tiltedGrid(false), p, &warnings));
    EXPECT_TRUE(warnings.empty());
}

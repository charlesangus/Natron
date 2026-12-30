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
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativePluginIdentity.h"

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/Pyro/PyroRasterize.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Pyro/VolumeRasterizeAttributes.h"

NATRON_NAMESPACE_USING

namespace {

struct TestPoint {
    std::array<double, 3> p { 0., 0., 0. };
    float pscale = 1.f;
    float density = 1.f;
    float temperature = 0.f;
    std::array<float, 3> v { 0.f, 0.f, 0.f };
};

GeoDetail
makePoints(const std::vector<TestPoint>& points)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(GeoIndex(points.size()));
    GeoAttributeDesc scalar;
    scalar.storage = eGeoStorageFloat32;
    scalar.tupleSize = 1;
    scalar.name = "pscale";
    GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, scalar);
    scalar.name = "density";
    GeoAttribute& density = b.addAttribute(eGeoAttribClassPoint, scalar);
    scalar.name = "temperature";
    GeoAttribute& temperature = b.addAttribute(eGeoAttribClassPoint, scalar);
    GeoAttributeDesc vector;
    vector.name = "v";
    vector.storage = eGeoStorageFloat32;
    vector.tupleSize = 3;
    vector.typeInfo = eGeoTypeInfoVector;
    GeoAttribute& velocity = b.addAttribute(eGeoAttribClassPoint, vector);
    for (std::size_t i = 0; i < points.size(); ++i) {
        const GeoOffset point = first + GeoOffset(i);
        const TestPoint& t = points[i];
        b.setPointPosition(point, t.p[0], t.p[1], t.p[2]);
        pscale.set<float>(std::size_t(point), t.pscale);
        density.set<float>(std::size_t(point), t.density);
        temperature.set<float>(std::size_t(point), t.temperature);
        for (int k = 0; k < 3; ++k) {
            velocity.set<float>(std::size_t(point), t.v[std::size_t(k)], k);
        }
    }

    return b.finish();
}

GeoVDBGridBaseConstPtr
findGrid(const GeoVDBConvertResult& result,
         const std::string& name)
{
    for (const GeoVDBConvertGrid& g : result.grids) {
        if (g.name == name) {
            return g.grid;
        }
    }

    return GeoVDBGridBaseConstPtr();
}

openvdb::FloatGrid::ConstPtr
floatGrid(const GeoVDBConvertResult& result,
          const std::string& name)
{
    return openvdb::gridConstPtrCast<openvdb::FloatGrid>(findGrid(result, name));
}

double
integral(const openvdb::FloatGrid& grid)
{
    const double h = grid.voxelSize()[0];
    double sum = 0.;
    for (openvdb::FloatGrid::ValueOnCIter it = grid.cbeginValueOn(); it; ++it) {
        sum += double(*it);
    }

    return sum * h * h * h;
}

double
valueAt(const openvdb::FloatGrid& grid,
        double x,
        double y,
        double z)
{
    const double h = grid.voxelSize()[0];
    const openvdb::Coord ijk(int(std::lround(x / h)), int(std::lround(y / h)), int(std::lround(z / h)));

    return double(grid.getConstAccessor().getValue(ijk));
}

PyroRasterizeParams
densityParams(PyroRasterizeFilterEnum filter,
              double voxelSize)
{
    PyroRasterizeParams p;
    p.filter = filter;
    p.voxelSize = voxelSize;

    return p;
}

GeoVDBConvertResult
rasterize(const GeoDetail& points,
          const PyroRasterizeParams& params)
{
    GeoVDBConvertResult result;
    std::string error;
    EXPECT_TRUE(pyroRasterize(points, params, &result, &error)) << error;

    return result;
}

/** Simpson's rule over the radius of a sphere of radius 1 whose profile is @p profile(s^2). */
template <typename F>
double
radialIntegral(F profile)
{
    const int n = 2000;
    double sum = 0.;
    for (int i = 0; i <= n; ++i) {
        const double s = double(i) / double(n);
        const double f = profile(s * s) * 4. * M_PI * s * s;
        const double w = (i == 0 || i == n) ? 1. : (i % 2 ? 4. : 2.);
        sum += w * f;
    }

    return sum / (3. * double(n));
}

} // anonymous namespace

TEST(VolumeRasterize, BoxPointIntegratesToItsSphereAndReadsOneInside)
{
    const double r = 0.5;
    TestPoint t;
    t.p = { 0.013, 0.021, -0.007 };
    t.pscale = float(r);
    const GeoVDBConvertResult result = rasterize(makePoints({ t }), densityParams(ePyroRasterizeFilterBox, 0.05));
    const openvdb::FloatGrid::ConstPtr density = floatGrid(result, "density");
    ASSERT_TRUE(density != nullptr);
    const double expected = 4. / 3. * M_PI * r * r * r;
    EXPECT_NEAR(integral(*density), expected, 0.02 * expected);
    EXPECT_NEAR(valueAt(*density, 0., 0., 0.), 1., 0.02);
    EXPECT_EQ(0., valueAt(*density, 0.6, 0., 0.));
}

TEST(VolumeRasterize, GaussianPointIntegratesToItsFilterVolume)
{
    const double r = 0.4;
    const double tail = std::exp(-4.);
    const double numeric = r * r * r * radialIntegral([&](double s2) {
                               return (std::exp(-4. * s2) - tail) / (1. - tail);
                           });
    EXPECT_NEAR(pyroRasterizeFilterVolume(ePyroRasterizeFilterGaussian, r), numeric, 1e-6 * numeric);

    TestPoint t;
    t.p = { -0.031, 0.002, 0.017 };
    t.pscale = float(r);
    const GeoVDBConvertResult result = rasterize(makePoints({ t }), densityParams(ePyroRasterizeFilterGaussian, 0.05));
    const openvdb::FloatGrid::ConstPtr density = floatGrid(result, "density");
    ASSERT_TRUE(density != nullptr);
    EXPECT_NEAR(integral(*density), numeric, 0.02 * numeric);
    EXPECT_GT(valueAt(*density, 0., 0., 0.), valueAt(*density, 0.25, 0., 0.));
}

TEST(VolumeRasterize, SmallPointKeepsItsTotalWhenWidenedToTheMinimumFilterSize)
{
    const double r = 0.01;
    TestPoint t;
    t.p = { 0.02, 0.01, 0. };
    t.pscale = float(r);
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.minimumFilterSize = 2.;
    const GeoVDBConvertResult result = rasterize(makePoints({ t }), p);
    const openvdb::FloatGrid::ConstPtr density = floatGrid(result, "density");
    ASSERT_TRUE(density != nullptr);
    const double expected = 4. / 3. * M_PI * r * r * r;
    EXPECT_NEAR(integral(*density), expected, 0.02 * expected);
    EXPECT_GT(density->activeVoxelCount(), openvdb::Index64(8));
}

TEST(VolumeRasterize, CubicSplinePointAddsOneVoxelOfDensity)
{
    TestPoint t;
    t.p = { 0.011, -0.023, 0.04 };
    const double h = 0.05;
    const GeoVDBConvertResult result = rasterize(makePoints({ t }), densityParams(ePyroRasterizeFilterCubicSpline, h));
    const openvdb::FloatGrid::ConstPtr density = floatGrid(result, "density");
    ASSERT_TRUE(density != nullptr);
    EXPECT_NEAR(integral(*density), h * h * h, 1e-3 * h * h * h);
    EXPECT_NEAR(pyroRasterizeFilterVolume(ePyroRasterizeFilterCubicSpline, 2. * h), h * h * h, 1e-12);
}

TEST(VolumeRasterize, VelocityBlurStretchesTheSplatAlongV)
{
    TestPoint t;
    t.pscale = 0.25f;
    t.v = { 24.f, 0.f, 0.f };
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.shutter = 1.;
    p.shutterOffset = 0.;
    p.blurSamples = 5;
    p.framesPerSecond = 24.;
    const GeoDetail points = makePoints({ t });

    const openvdb::FloatGrid::ConstPtr still = floatGrid(rasterize(points, p), "density");
    ASSERT_TRUE(still != nullptr);
    EXPECT_EQ(0., valueAt(*still, 0.6, 0., 0.));

    p.velocityBlur = true;
    const openvdb::FloatGrid::ConstPtr blurred = floatGrid(rasterize(points, p), "density");
    ASSERT_TRUE(blurred != nullptr);
    EXPECT_GT(valueAt(*blurred, 0.6, 0., 0.), 0.);
    EXPECT_GT(valueAt(*blurred, -0.6, 0., 0.), 0.);
    EXPECT_EQ(0., valueAt(*blurred, 0., 0.4, 0.));
    EXPECT_NEAR(integral(*blurred), integral(*still), 0.02 * integral(*still));
}

TEST(VolumeRasterize, ShutterOffsetMovesTheBlurIntervalAheadOfTheFrame)
{
    TestPoint t;
    t.pscale = 0.1f;
    t.v = { 24.f, 0.f, 0.f };
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.velocityBlur = true;
    p.shutter = 1.;
    p.shutterOffset = 1.;
    p.framesPerSecond = 24.;
    const openvdb::FloatGrid::ConstPtr density = floatGrid(rasterize(makePoints({ t }), p), "density");
    ASSERT_TRUE(density != nullptr);
    EXPECT_GT(valueAt(*density, 0.75, 0., 0.), 0.);
    EXPECT_EQ(0., valueAt(*density, -0.3, 0., 0.));
}

TEST(VolumeRasterize, AverageAndMaximumRulesCombineOverlappingPoints)
{
    TestPoint a;
    a.p = { -0.125, 0., 0. };
    a.pscale = 0.375f;
    a.temperature = 1.f;
    TestPoint b = a;
    b.p = { 0.125, 0., 0. };
    b.temperature = 3.f;
    // Binary fractions keep the two spheres the same voxel count, so the two points weigh the same.
    const GeoDetail points = makePoints({ a, b });
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.0625);
    p.attributes = "density temperature";

    const openvdb::FloatGrid::ConstPtr average = floatGrid(rasterize(points, p), "temperature");
    ASSERT_TRUE(average != nullptr);
    EXPECT_NEAR(valueAt(*average, 0., 0., 0.), 2., 1e-5);
    EXPECT_NEAR(valueAt(*average, -0.4375, 0., 0.), 1., 1e-5);

    PyroRasterizeRule maximum;
    maximum.attributes = "temp*";
    maximum.method = ePyroRasterizeMethodMaximum;
    p.rules.push_back(maximum);
    const openvdb::FloatGrid::ConstPtr largest = floatGrid(rasterize(points, p), "temperature");
    ASSERT_TRUE(largest != nullptr);
    EXPECT_NEAR(valueAt(*largest, 0., 0., 0.), 3., 1e-5);
    EXPECT_NEAR(valueAt(*largest, -0.4375, 0., 0.), 1., 1e-5);
}

TEST(VolumeRasterize, CoveredAverageFadesWhereCoverageIsBelowOne)
{
    TestPoint t;
    t.pscale = 0.3f;
    t.density = 0.25f;
    t.temperature = 4.f;
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.attributes = "density temperature";
    const GeoDetail points = makePoints({ t });
    EXPECT_NEAR(valueAt(*floatGrid(rasterize(points, p), "temperature"), 0., 0., 0.), 4., 1e-4);
    p.normalizeByClampedCoverage = true;
    EXPECT_NEAR(valueAt(*floatGrid(rasterize(points, p), "temperature"), 0., 0., 0.), 1., 0.05);
}

TEST(VolumeRasterize, CoverageScaleScalesTheCoverageVolume)
{
    TestPoint t;
    t.p = { 0.012, -0.004, 0.009 };
    t.pscale = 0.3f;
    t.density = 0.5f;
    const GeoDetail points = makePoints({ t });
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterGaussian, 0.05);
    const openvdb::FloatGrid::ConstPtr unscaled = floatGrid(rasterize(points, p), "density");
    ASSERT_TRUE(unscaled != nullptr);
    p.coverageScale = 2.;
    const openvdb::FloatGrid::ConstPtr scaled = floatGrid(rasterize(points, p), "density");
    ASSERT_TRUE(scaled != nullptr);
    const double before = integral(*unscaled);
    EXPECT_GT(before, 0.);
    EXPECT_NEAR(integral(*scaled), 2. * before, 1e-5 * before);
    EXPECT_NEAR(valueAt(*scaled, 0., 0., 0.), 2. * valueAt(*unscaled, 0., 0., 0.), 1e-5);
}

TEST(VolumeRasterize, StochasticPicksOneOfTheOverlappingValues)
{
    TestPoint a;
    a.p = { -0.05, 0., 0. };
    a.pscale = 0.3f;
    a.temperature = 1.f;
    TestPoint b = a;
    b.p = { 0.05, 0., 0. };
    b.temperature = 3.f;
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterGaussian, 0.05);
    p.attributes = "temperature";
    PyroRasterizeRule stochastic;
    stochastic.attributes = "temperature";
    stochastic.method = ePyroRasterizeMethodStochastic;
    p.rules.push_back(stochastic);
    const openvdb::FloatGrid::ConstPtr grid = floatGrid(rasterize(makePoints({ a, b }), p), "temperature");
    ASSERT_TRUE(grid != nullptr);
    int ones = 0;
    int threes = 0;
    for (openvdb::FloatGrid::ValueOnCIter it = grid->cbeginValueOn(); it; ++it) {
        const float v = *it;
        EXPECT_TRUE(v == 1.f || v == 3.f) << v;
        ones += v == 1.f;
        threes += v == 3.f;
    }
    EXPECT_GT(ones, 0);
    EXPECT_GT(threes, 0);
}

TEST(VolumeRasterize, VelocityBecomesAVectorGridAndVisibleVolumesPicksTheFog)
{
    TestPoint t;
    t.v = { 1.f, 2.f, 3.f };
    t.pscale = 0.2f;
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.attributes = "density temperature v";
    const GeoVDBConvertResult result = rasterize(makePoints({ t }), p);
    ASSERT_EQ(3u, result.grids.size());
    EXPECT_EQ("density", result.grids[0].name);
    EXPECT_EQ("temperature", result.grids[1].name);
    EXPECT_EQ("v", result.grids[2].name);
    const openvdb::Vec3fGrid::ConstPtr v = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(findGrid(result, "v"));
    ASSERT_TRUE(v != nullptr);
    EXPECT_EQ(openvdb::VEC_CONTRAVARIANT_RELATIVE, v->getVectorType());
    const openvdb::Vec3f centre = v->getConstAccessor().getValue(openvdb::Coord(0, 0, 0));
    EXPECT_NEAR(2., double(centre.y()), 1e-5);
    EXPECT_EQ(openvdb::GRID_FOG_VOLUME, findGrid(result, "density")->getGridClass());
    EXPECT_EQ(openvdb::GRID_UNKNOWN, findGrid(result, "temperature")->getGridClass());
}

TEST(VolumeRasterize, SourceAttributeLimitsWhichVolumesAPointFeeds)
{
    TestPoint a;
    a.p = { -0.5, 0., 0. };
    a.pscale = 0.2f;
    a.temperature = 1.f;
    TestPoint b = a;
    b.p = { 0.5, 0., 0. };
    GeoDetailBuilder builder(makePoints({ a, b }));
    GeoAttributeDesc desc;
    desc.name = "name";
    desc.storage = eGeoStorageString;
    GeoAttribute& name = builder.addAttribute(eGeoAttribClassPoint, desc);
    name.setString(0, "density");
    name.setString(1, "temperature");
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.attributes = "density temperature";
    p.useSourceAttribute = true;
    const GeoVDBConvertResult result = rasterize(builder.finish(), p);
    const openvdb::FloatGrid::ConstPtr density = floatGrid(result, "density");
    const openvdb::FloatGrid::ConstPtr temperature = floatGrid(result, "temperature");
    ASSERT_TRUE(density != nullptr);
    ASSERT_TRUE(temperature != nullptr);
    EXPECT_GT(valueAt(*density, -0.5, 0., 0.), 0.);
    EXPECT_EQ(0., valueAt(*density, 0.5, 0., 0.));
    EXPECT_EQ(0., valueAt(*temperature, -0.5, 0., 0.));
    EXPECT_NEAR(valueAt(*temperature, 0.5, 0., 0.), 1., 1e-5);
}

TEST(VolumeRasterize, GroupSelectsThePointsToSplat)
{
    TestPoint a;
    a.p = { -0.5, 0., 0. };
    a.pscale = 0.2f;
    TestPoint b = a;
    b.p = { 0.5, 0., 0. };
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterBox, 0.05);
    p.group = "1";
    const openvdb::FloatGrid::ConstPtr density = floatGrid(rasterize(makePoints({ a, b }), p), "density");
    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(0., valueAt(*density, -0.5, 0., 0.));
    EXPECT_GT(valueAt(*density, 0.5, 0., 0.), 0.);
}

TEST(VolumeRasterize, ResultDoesNotDependOnPointOrder)
{
    std::vector<TestPoint> points;
    for (int i = 0; i < 40; ++i) {
        TestPoint t;
        t.p = { 0.03 * double(i % 7), 0.05 * double(i % 5), 0.02 * double(i % 3) };
        t.pscale = 0.1f + 0.01f * float(i % 4);
        t.temperature = float(i);
        points.push_back(t);
    }
    std::vector<TestPoint> reversed(points.rbegin(), points.rend());
    PyroRasterizeParams p = densityParams(ePyroRasterizeFilterGaussian, 0.05);
    p.attributes = "density";
    const openvdb::FloatGrid::ConstPtr forward = floatGrid(rasterize(makePoints(points), p), "density");
    const openvdb::FloatGrid::ConstPtr backward = floatGrid(rasterize(makePoints(reversed), p), "density");
    ASSERT_TRUE(forward != nullptr);
    ASSERT_TRUE(backward != nullptr);
    EXPECT_EQ(forward->activeVoxelCount(), backward->activeVoxelCount());
    for (openvdb::FloatGrid::ValueOnCIter it = forward->cbeginValueOn(); it; ++it) {
        EXPECT_NEAR(double(*it), double(backward->getConstAccessor().getValue(it.getCoord())), 1e-6);
    }
}

TEST(VolumeRasterize, BadVoxelSizeAndAbortFail)
{
    const GeoDetail points = makePoints({ TestPoint() });
    GeoVDBConvertResult result;
    std::string error;
    PyroRasterizeParams p;
    p.voxelSize = 0.;
    EXPECT_FALSE(pyroRasterize(points, p, &result, &error));
    EXPECT_FALSE(error.empty());

    p.voxelSize = 0.1;
    error.clear();
    EXPECT_FALSE(pyroRasterize(points, p, &result, &error, []() {
        return true;
    }));
    EXPECT_EQ("aborted", error);
}

class VolumeRasterizeAttributesTest
    : public BaseTest {
};

TEST_F(VolumeRasterizeAttributesTest, RegisteredIdentityAndKnobDefaults)
{
    expectNativeIdentity(PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES, 1, "VolumeRasterizeAttributes");
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES));
    ASSERT_TRUE(node != nullptr);

    const KnobStringPtr attributes = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kVolumeRasterizeParamAttributes));
    ASSERT_TRUE(attributes != nullptr);
    EXPECT_EQ("density", attributes->getValue());
    const KnobChoicePtr filter = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kVolumeRasterizeParamFilter));
    ASSERT_TRUE(filter != nullptr);
    EXPECT_EQ(int(ePyroRasterizeFilterGaussian), filter->getValue());
    const KnobDoublePtr voxelSize = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kVolumeRasterizeParamVoxelSize));
    ASSERT_TRUE(voxelSize != nullptr);
    EXPECT_DOUBLE_EQ(0.1, voxelSize->getValue());
    const KnobIntPtr blurSamples = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kVolumeRasterizeParamBlurSamples));
    ASSERT_TRUE(blurSamples != nullptr);
    EXPECT_EQ(5, blurSamples->getValue());
    const KnobIntPtr rules = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kVolumeRasterizeParamAttributeRules));
    ASSERT_TRUE(rules != nullptr);
    EXPECT_EQ(0, rules->getValue());
    EXPECT_TRUE(node->getKnobByName(kVolumeRasterizeParamVisibleVolumes) != nullptr);
    EXPECT_TRUE(node->getKnobByName(kVolumeRasterizeParamNormalizeByClampedCoverage) != nullptr);
}

TEST_F(VolumeRasterizeAttributesTest, PrimitiveGroupSplatsOnlyThatPrimitivesPoints)
{
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES));
    ASSERT_TRUE(node != nullptr);
    const KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kVolumeRasterizeParamGroup));
    ASSERT_TRUE(group != nullptr);
    group->setValue(std::string("right"));
    const std::shared_ptr<VolumeRasterizeAttributes> effect = std::dynamic_pointer_cast<VolumeRasterizeAttributes>(node->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    const PyroRasterizeParams p = effect->readParams(0., ViewIdx(0));
    EXPECT_EQ("right", p.group);

    const double xs[8] = { -2., -1., -1., -2., 1., 2., 2., 1. };
    const double ys[8] = { 0., 0., 1., 1., 0., 0., 1., 1. };
    std::vector<TestPoint> points;
    for (int i = 0; i < 8; ++i) {
        TestPoint t;
        t.p = { xs[i], ys[i], 0. };
        t.pscale = 0.2f;
        points.push_back(t);
    }
    GeoDetailBuilder builder(makePoints(points));
    const std::array<GeoOffset, 4> left = { 0, 1, 2, 3 };
    const std::array<GeoOffset, 4> right = { 4, 5, 6, 7 };
    builder.appendPrimitive(eGeoPrimitivePolygon, left);
    const GeoOffset q1 = builder.appendPrimitive(eGeoPrimitivePolygon, right);
    builder.addGroup(eGeoAttribClassPrimitive, "right").add(q1);

    const openvdb::FloatGrid::ConstPtr density = floatGrid(rasterize(builder.finish(), p), "density");
    ASSERT_TRUE(density != nullptr);
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(0., valueAt(*density, xs[i], ys[i], 0.)) << "left point " << i;
    }
    for (int i = 4; i < 8; ++i) {
        EXPECT_GT(valueAt(*density, xs[i], ys[i], 0.), 0.) << "right point " << i;
    }
}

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
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoConnectivityNode.h"
#include "Engine/Nodes/Geometry/GeoMeasure.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSort.h"

NATRON_NAMESPACE_USING

static_assert(GeoMeasure::kNodeSpec.outputKind == eDataKindGeometry, "GeoMeasure produces geometry");
static_assert(GeoConnectivityNode::kNodeSpec.outputKind == eDataKindGeometry, "Connectivity produces geometry");
static_assert(GeoSort::kNodeSpec.outputKind == eDataKindGeometry, "GeoSort produces geometry");

namespace {
GeoDetail
cube()
{
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    params.cubeSize = { 1., 1., 1. };
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
sphere(double radius)
{
    GeoShapeParams params;
    params.shape = eGeoShapeSphere;
    params.sphereRadius = radius;
    params.sphereRows = 40;
    params.sphereColumns = 40;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
grid()
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { 1., 1. };
    params.gridRows = 6;
    params.gridColumns = 6;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
threeCubes()
{
    const GeoDetailConstPtr one = std::make_shared<const GeoDetail>(cube());
    const std::vector<GeoDetailConstPtr> inputs = { one, one, one };

    return GeoMerge::merge(inputs, nullptr);
}

std::vector<GeoOffset>
liveOffsets(const GeoDetail& detail,
            GeoAttribClassEnum cls)
{
    std::vector<GeoOffset> out;
    detail.indexMap(cls).forEachLive([&](GeoIndex, GeoOffset o) {
        out.push_back(o);
    });

    return out;
}

GeoDetail
measured(const GeoDetail& source,
         const GeoMeasureParams& params,
         bool* ok = nullptr)
{
    GeoDetailBuilder builder(source);
    std::string error;
    const bool result = geoMeasure(builder, params, &error);
    if (ok) {
        *ok = result;
    }

    return builder.finish();
}

GeoDetail
connected(const GeoDetail& source,
          const GeoConnectivityNodeParams& params,
          bool* ok = nullptr)
{
    GeoDetailBuilder builder(source);
    std::string error;
    const bool result = geoComputeConnectivity(builder, params, &error);
    if (ok) {
        *ok = result;
    }

    return builder.finish();
}

GeoDetail
sorted(const GeoDetail& source,
       const GeoSortParams& params,
       bool* ok = nullptr)
{
    GeoDetail out;
    std::string error;
    const bool result = geoSort(source, params, &out, &error);
    if (ok) {
        *ok = result;
    }

    return out;
}

// Gives every point and primitive an integer attribute holding its original number.
GeoDetail
withIds(const GeoDetail& source)
{
    GeoDetailBuilder builder(source);
    GeoAttributeDesc desc;
    desc.storage = eGeoStorageInt32;
    desc.name = "id";
    GeoAttribute& pointIds = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (GeoOffset p : liveOffsets(source, eGeoAttribClassPoint)) {
        pointIds.set<std::int32_t>((std::size_t)p, (std::int32_t)p);
    }
    GeoAttribute& primitiveIds = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    for (GeoOffset p : liveOffsets(source, eGeoAttribClassPrimitive)) {
        primitiveIds.set<std::int32_t>((std::size_t)p, (std::int32_t)p);
    }
    GeoElementGroup& group = builder.addGroup(eGeoAttribClassPoint, "picked");
    group.add(2);
    group.add(7);
    group.add(30);

    return builder.finish();
}

std::vector<std::array<double, 3>>
primitiveCorners(const GeoDetail& detail,
                 GeoOffset prim)
{
    std::vector<std::array<double, 3>> corners;
    const GeoVertexRange range = detail.primitiveVertices(prim);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        corners.push_back(detail.pointPosition(detail.vertexPoint(v)));
    }

    return corners;
}
// Adds an empty dict attribute named "meta" to the class.
GeoDetail
withDict(const GeoDetail& source,
         GeoAttribClassEnum cls)
{
    GeoDetailBuilder builder(source);
    GeoAttributeDesc desc;
    desc.storage = eGeoStorageDict;
    desc.name = "meta";
    builder.addAttribute(cls, desc);

    return builder.finish();
}
} // anonymous namespace

TEST(GeoMeasureTest, UnitCubeHasAreaSixAndVolumeOne)
{
    GeoMeasureParams params;
    params.measure = eGeoMeasureArea;
    params.accumulate = eGeoMeasureAccumulateDetail;
    bool ok = false;
    GeoDetail out = measured(cube(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* area = out.findAttribute(eGeoAttribClassDetail, "area");
    ASSERT_NE(area, nullptr);
    EXPECT_NEAR(area->get<float>(0), 6., 1e-5);

    params.measure = eGeoMeasureVolume;
    out = measured(cube(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* volume = out.findAttribute(eGeoAttribClassDetail, "volume");
    ASSERT_NE(volume, nullptr);
    EXPECT_NEAR(std::fabs(volume->get<float>(0)), 1., 1e-5);

    params.measure = eGeoMeasurePerimeter;
    params.accumulate = eGeoMeasureAccumulateElement;
    out = measured(cube(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* perimeter = out.findAttribute(eGeoAttribClassPrimitive, "perimeter");
    ASSERT_NE(perimeter, nullptr);
    double squaresArea = 0.;
    for (GeoOffset prim : liveOffsets(out, eGeoAttribClassPrimitive)) {
        const double side = perimeter->get<float>((std::size_t)prim) / 4.;
        EXPECT_GT(side, 0.);
        squaresArea += side * side;
    }
    EXPECT_NEAR(squaresArea, 6., 1e-4);
}

TEST(GeoMeasureTest, PerPieceSumsEachCubeSeparately)
{
    GeoMeasureParams params;
    params.measure = eGeoMeasureArea;
    params.accumulate = eGeoMeasureAccumulatePiece;
    bool ok = false;
    const GeoDetail out = measured(threeCubes(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* area = out.findAttribute(eGeoAttribClassPrimitive, "area");
    ASSERT_NE(area, nullptr);
    for (GeoOffset prim : liveOffsets(out, eGeoAttribClassPrimitive)) {
        EXPECT_NEAR(area->get<float>((std::size_t)prim), 6., 1e-4);
    }
}

TEST(GeoMeasureTest, SphereMeanCurvatureIsOneOverRadius)
{
    for (const double radius : { 1., 2.5 }) {
        GeoMeasureParams params;
        params.elementType = eGeoMeasureElementPoints;
        params.measure = eGeoMeasureCurvature;
        params.curvatureType = eGeoMeasureCurvatureMean;
        bool ok = false;
        const GeoDetail out = measured(sphere(radius), params, &ok);
        ASSERT_TRUE(ok);
        const GeoAttribute* curvature = out.findAttribute(eGeoAttribClassPoint, "curvature");
        ASSERT_NE(curvature, nullptr);
        std::vector<double> values;
        for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
            if (std::fabs(out.pointPosition(p)[1]) < 0.7 * radius) {
                values.push_back(std::fabs((double)curvature->get<float>((std::size_t)p)));
            }
        }
        ASSERT_FALSE(values.empty());
        std::sort(values.begin(), values.end());
        EXPECT_NEAR(values[values.size() / 2] * radius, 1., 0.1);
    }
}

TEST(GeoMeasureTest, SphereGaussianCurvatureIsOneOverRadiusSquared)
{
    GeoMeasureParams params;
    params.elementType = eGeoMeasureElementPoints;
    params.measure = eGeoMeasureCurvature;
    params.curvatureType = eGeoMeasureCurvatureGaussian;
    bool ok = false;
    const GeoDetail out = measured(sphere(2.), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* curvature = out.findAttribute(eGeoAttribClassPoint, "curvature");
    ASSERT_NE(curvature, nullptr);
    std::vector<double> values;
    for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
        if (std::fabs(out.pointPosition(p)[1]) < 1.4) {
            values.push_back((double)curvature->get<float>((std::size_t)p));
        }
    }
    ASSERT_FALSE(values.empty());
    std::sort(values.begin(), values.end());
    EXPECT_NEAR(values[values.size() / 2] * 4., 1., 0.1);
}

TEST(GeoMeasureTest, GradientOfHeightPointsUp)
{
    GeoMeasureParams params;
    params.elementType = eGeoMeasureElementPoints;
    params.measure = eGeoMeasureGradient;
    params.attribute = "P.x";
    bool ok = false;
    const GeoDetail out = measured(grid(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* gradient = out.findAttribute(eGeoAttribClassPoint, "gradient");
    ASSERT_NE(gradient, nullptr);
    ASSERT_EQ(gradient->tupleSize(), 3);
    for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
        EXPECT_NEAR(gradient->get<float>((std::size_t)p, 0), 1., 1e-4);
        EXPECT_NEAR(gradient->get<float>((std::size_t)p, 1), 0., 1e-4);
        EXPECT_NEAR(gradient->get<float>((std::size_t)p, 2), 0., 1e-4);
    }
}

TEST(GeoMeasureTest, MissingAttributeFails)
{
    GeoMeasureParams params;
    params.measure = eGeoMeasureLaplacian;
    params.attribute = "nothing";
    bool ok = true;
    measured(grid(), params, &ok);
    EXPECT_FALSE(ok);
}

TEST(GeoMeasureTest, DictAttributeFails)
{
    GeoMeasureParams pieces;
    pieces.measure = eGeoMeasureArea;
    pieces.accumulate = eGeoMeasureAccumulatePiece;
    pieces.pieceAttribute = "meta";
    GeoDetailBuilder piecesBuilder(withDict(threeCubes(), eGeoAttribClassPrimitive));
    std::string error;
    EXPECT_FALSE(geoMeasure(piecesBuilder, pieces, &error));
    EXPECT_NE(std::string::npos, error.find("dict"));

    GeoMeasureParams laplacian;
    laplacian.measure = eGeoMeasureLaplacian;
    laplacian.attribute = "meta";
    GeoDetailBuilder laplacianBuilder(withDict(grid(), eGeoAttribClassPoint));
    error.clear();
    EXPECT_FALSE(geoMeasure(laplacianBuilder, laplacian, &error));
    EXPECT_NE(std::string::npos, error.find("dict"));
}

TEST(GeoConnectivityNodeTest, ThreeMergedCubesGetClassesZeroToTwo)
{
    const GeoDetail source = threeCubes();
    for (const GeoConnectivityConnectionEnum connection : { eGeoConnectivitySharedPoints, eGeoConnectivitySharedEdges }) {
        GeoConnectivityNodeParams params;
        params.type = eGeoConnectivityTypePrimitive;
        params.primitiveConnection = connection;
        bool ok = false;
        const GeoDetail out = connected(source, params, &ok);
        ASSERT_TRUE(ok);
        const GeoAttribute* classes = out.findAttribute(eGeoAttribClassPrimitive, "class");
        ASSERT_NE(classes, nullptr);
        std::set<std::int32_t> seen;
        const std::vector<GeoOffset> prims = liveOffsets(out, eGeoAttribClassPrimitive);
        for (GeoOffset prim : prims) {
            seen.insert(classes->get<std::int32_t>((std::size_t)prim));
        }
        EXPECT_EQ(seen, (std::set<std::int32_t> { 0, 1, 2 }));
        EXPECT_EQ(classes->get<std::int32_t>((std::size_t)prims.front()), 0);
        EXPECT_EQ(classes->get<std::int32_t>((std::size_t)prims.back()), 2);
    }
}

TEST(GeoConnectivityNodeTest, PointClassesAndStringAttribute)
{
    GeoConnectivityNodeParams params;
    params.type = eGeoConnectivityTypePoint;
    params.attributeType = eGeoConnectivityAttributeString;
    params.attribute = "piece";
    params.prefix = "box";
    bool ok = false;
    const GeoDetail out = connected(threeCubes(), params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* names = out.findAttribute(eGeoAttribClassPoint, "piece");
    ASSERT_NE(names, nullptr);
    std::set<std::string> seen;
    for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
        seen.insert(std::string(names->getString((std::size_t)p)));
    }
    EXPECT_EQ(seen, (std::set<std::string> { "box0", "box1", "box2" }));
}

TEST(GeoConnectivityNodeTest, UVConnectivityNeedsTheAttribute)
{
    GeoConnectivityNodeParams params;
    params.useUVConnectivity = true;
    params.uvAttribute = "missing";
    bool ok = true;
    connected(cube(), params, &ok);
    EXPECT_FALSE(ok);

    params.uvAttribute = "uv";
    const GeoDetail out = connected(cube(), params, &ok);
    EXPECT_TRUE(ok);
    EXPECT_NE(out.findAttribute(eGeoAttribClassPrimitive, "class"), nullptr);
}

TEST(GeoSortTest, SortingByPositionXOrdersPointsAndPrimitivesFollow)
{
    const GeoDetail source = withIds(grid());
    GeoSortParams params;
    params.pointSort = eGeoSortByAttribute;
    params.pointAttribute = "P";
    params.pointComponent = 0;
    bool ok = false;
    const GeoDetail out = sorted(source, params, &ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(out.pointCount(), source.pointCount());
    ASSERT_EQ(out.primitiveCount(), source.primitiveCount());

    const GeoAttribute* ids = out.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(ids, nullptr);
    double lastX = -1e30;
    for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
        const double x = out.pointPosition(p)[0];
        EXPECT_LE(lastX, x);
        lastX = x;
        const GeoOffset old = ids->get<std::int32_t>((std::size_t)p);
        EXPECT_EQ(out.pointPosition(p), source.pointPosition(old));
    }

    const GeoAttribute* primitiveIds = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(primitiveIds, nullptr);
    for (GeoOffset prim : liveOffsets(out, eGeoAttribClassPrimitive)) {
        const GeoOffset old = primitiveIds->get<std::int32_t>((std::size_t)prim);
        EXPECT_EQ(primitiveCorners(out, prim), primitiveCorners(source, old));
    }

    const GeoElementGroup* picked = out.findGroup(eGeoAttribClassPoint, "picked");
    ASSERT_NE(picked, nullptr);
    std::set<std::int32_t> members;
    picked->forEachLiveMember(out.pointMap(), [&](GeoIndex, GeoOffset p) {
        members.insert(ids->get<std::int32_t>((std::size_t)p));
    });
    EXPECT_EQ(members, (std::set<std::int32_t> { 2, 7, 30 }));
}

TEST(GeoSortTest, NaNKeysSortAfterEveryNumberAndKeepTheirOrder)
{
    const GeoDetail base = withIds(grid());
    GeoDetailBuilder builder(base);
    GeoAttributeDesc desc;
    desc.storage = eGeoStorageFloat32;
    desc.name = "key";
    GeoAttribute& key = builder.addAttribute(eGeoAttribClassPoint, desc);
    const std::vector<GeoOffset> live = liveOffsets(base, eGeoAttribClassPoint);
    for (GeoOffset p : live) {
        key.set<float>((std::size_t)p, p % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : (float)(100 - p));
    }
    const GeoDetail source = builder.finish();

    GeoSortParams params;
    params.pointSort = eGeoSortByAttribute;
    params.pointAttribute = "key";
    params.pointComponent = 0;
    bool ok = false;
    const GeoDetail out = sorted(source, params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* ids = out.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(ids, nullptr);
    std::vector<std::int32_t> order;
    for (GeoOffset p : liveOffsets(out, eGeoAttribClassPoint)) {
        order.push_back(ids->get<std::int32_t>((std::size_t)p));
    }
    std::vector<std::int32_t> expected;
    for (std::size_t i = live.size(); i-- > 0;) {
        if (live[i] % 3 != 0) {
            expected.push_back((std::int32_t)live[i]);
        }
    }
    for (GeoOffset p : live) {
        if (p % 3 == 0) {
            expected.push_back((std::int32_t)p);
        }
    }
    EXPECT_EQ(expected, order);
}

TEST(GeoSortTest, ReverseReversesBothClasses)
{
    const GeoDetail source = withIds(grid());
    GeoSortParams params;
    params.pointSort = eGeoSortReverse;
    params.reversePrimitives = true;
    bool ok = false;
    const GeoDetail out = sorted(source, params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* ids = out.findAttribute(eGeoAttribClassPoint, "id");
    const GeoAttribute* primitiveIds = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(ids, nullptr);
    ASSERT_NE(primitiveIds, nullptr);
    const std::int32_t points = (std::int32_t)source.pointCount();
    const std::int32_t prims = (std::int32_t)source.primitiveCount();
    for (std::int32_t i = 0; i < points; ++i) {
        EXPECT_EQ(ids->get<std::int32_t>((std::size_t)i), points - 1 - i);
    }
    for (std::int32_t i = 0; i < prims; ++i) {
        EXPECT_EQ(primitiveIds->get<std::int32_t>((std::size_t)i), prims - 1 - i);
    }
}

TEST(GeoSortTest, ShiftAndRandomAreDeterministicPermutations)
{
    const GeoDetail source = withIds(grid());
    GeoSortParams params;
    params.pointSort = eGeoSortShift;
    params.pointOffset = 3;
    bool ok = false;
    GeoDetail out = sorted(source, params, &ok);
    ASSERT_TRUE(ok);
    const GeoAttribute* ids = out.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(ids, nullptr);
    const std::int32_t points = (std::int32_t)source.pointCount();
    for (std::int32_t i = 0; i < points; ++i) {
        EXPECT_EQ(ids->get<std::int32_t>((std::size_t)i), (i + 3) % points);
    }

    params = GeoSortParams();
    params.pointSort = eGeoSortRandom;
    params.primitiveSort = eGeoSortRandom;
    params.seed = 5;
    const GeoDetail a = sorted(source, params, &ok);
    const GeoDetail b = sorted(source, params, &ok);
    EXPECT_EQ(a.contentHash(), b.contentHash());
    std::set<std::int32_t> seen;
    const GeoAttribute* randomIds = a.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(randomIds, nullptr);
    for (GeoOffset p : liveOffsets(a, eGeoAttribClassPoint)) {
        seen.insert(randomIds->get<std::int32_t>((std::size_t)p));
    }
    EXPECT_EQ((std::int32_t)seen.size(), points);
}

TEST(GeoSortTest, MissingAttributeFails)
{
    GeoSortParams params;
    params.primitiveSort = eGeoSortByAttribute;
    params.primitiveAttribute = "nothing";
    bool ok = true;
    sorted(grid(), params, &ok);
    EXPECT_FALSE(ok);
}

TEST(GeoSortTest, DictAttributeFails)
{
    GeoSortParams params;
    params.primitiveSort = eGeoSortByAttribute;
    params.primitiveAttribute = "meta";
    GeoDetail out;
    std::string error;
    EXPECT_FALSE(geoSort(withDict(grid(), eGeoAttribClassPrimitive), params, &out, &error));
    EXPECT_NE(std::string::npos, error.find("dict"));
}

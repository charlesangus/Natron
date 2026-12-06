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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoEdit.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"

NATRON_NAMESPACE_USING

static_assert(GeoEdit::kNodeSpec.outputKind == eDataKindGeometry, "GeoEdit produces geometry");

namespace {
GeoDetail
shape(GeoShapeEnum which)
{
    GeoShapeParams p;
    p.shape = which;
    p.sphereRows = 8;
    p.sphereColumns = 8;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

std::array<double, 3>
positionOf(const GeoDetail& d,
           GeoIndex point)
{
    return d.pointPosition(d.pointMap().offsetFromIndex(point));
}

std::array<double, 3>
vertexN(const GeoDetail& d,
        GeoOffset v)
{
    const GeoAttribute* n = d.findAttribute(eGeoAttribClassVertex, "N");
    if (!n) {
        ADD_FAILURE() << "no vertex N";

        return { 0., 0., 0. };
    }

    return { n->get<float>(std::size_t(v), 0), n->get<float>(std::size_t(v), 1), n->get<float>(std::size_t(v), 2) };
}

GeoEditData
roundTrip(const GeoEditData& data)
{
    GeoEditData decoded;
    std::string error;
    EXPECT_TRUE(GeoEditData::decode(data.encode(), &decoded, &error)) << error;

    return decoded;
}
} // namespace

TEST(GeoEditTest, EncodingRoundTripsExactly)
{
    GeoEditData data;
    data.pointCount = 1000000000000LL;
    data.primitiveCount = 7;
    data.pointOffsets[0] = { 0.1, -1e-300, 1. / 3. };
    data.pointOffsets[42] = { 12345.6789, 0., -0. };
    GeoMatrix4 m = geoMatrixIdentity();
    m[3] = 0.30000000000000004;
    m[7] = -2.5e17;
    m[1] = 1e-7;
    data.primitiveTransforms[3] = m;

    const GeoEditData decoded = roundTrip(data);
    EXPECT_EQ(data, decoded);
    EXPECT_EQ(data.encode(), decoded.encode());

    EXPECT_EQ(std::string(), GeoEditData().encode());
    GeoEditData empty;
    std::string error;
    EXPECT_TRUE(GeoEditData::decode("", &empty, &error));
    EXPECT_TRUE(empty.empty());
}

TEST(GeoEditTest, MalformedEncodingIsRefused)
{
    GeoEditData data;
    std::string error;
    for (const char* text : { "2;8 6;p 0 1 2 3", "1;8", "1;8 6;p 0 1 2", "1;8 6;q 0 1 2 3", "1;8 6;p -1 1 2 3", "1;8 6;p 0 1 2 x", "1;8 6;x 0 1 2 3" }) {
        error.clear();
        EXPECT_FALSE(GeoEditData::decode(text, &data, &error)) << text;
        EXPECT_FALSE(error.empty()) << text;
        EXPECT_TRUE(data.empty()) << text;
    }
}

TEST(GeoEditTest, MovesExactlyTheListedPoints)
{
    const GeoDetail input = shape(eGeoShapeGrid);
    ASSERT_GT(input.pointCount(), 5);
    GeoEditData data;
    data.pointCount = input.pointCount();
    data.primitiveCount = input.primitiveCount();
    data.pointOffsets[1] = { 0.5, 0., 0. };
    data.pointOffsets[4] = { 0., -1., 2. };
    const GeoEditData decoded = roundTrip(data);

    GeoDetailBuilder builder(input);
    std::string warning;
    ASSERT_TRUE(GeoEdit::apply(builder, decoded, &warning));
    EXPECT_TRUE(warning.empty());
    const GeoDetail out = builder.finish();

    ASSERT_EQ(input.pointCount(), out.pointCount());
    for (GeoIndex i = 0; i < input.pointCount(); ++i) {
        const std::array<double, 3> a = positionOf(input, i);
        const std::array<double, 3> b = positionOf(out, i);
        const auto it = data.pointOffsets.find(i);
        const std::array<double, 3> offset = (it == data.pointOffsets.end()) ? std::array<double, 3> { 0., 0., 0. } : it->second;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(a[c] + offset[c], b[c], 1e-6) << "point " << i << " axis " << c;
        }
    }
}

TEST(GeoEditTest, PackedPrimitiveEditMovesItsTransformOnly)
{
    const GeoDetailConstPtr inner = std::make_shared<const GeoDetail>(shape(eGeoShapeCube));
    GeoMatrix4 place = geoMatrixIdentity();
    place[3] = 5.;
    GeoDetailBuilder source;
    const GeoOffset pivot = source.appendPoints(1);
    source.setPointPosition(pivot, 5., 0., 0.);
    const GeoOffset prim = geoAppendPackedGeometry(source, pivot, inner, place);
    const GeoDetail input = source.finish();

    GeoComponentSelection selection;
    selection.type = eGeoComponentPrimitives;
    selection.elements = { input.primitiveMap().indexFromOffset(prim) };
    const GeoEditTargets targets = GeoEdit::targets(input, selection);
    EXPECT_TRUE(targets.points.empty());
    ASSERT_EQ(1u, targets.packedPrimitives.size());
    GeoEditData data;
    GeoEdit::translate(&data, input, targets, { 0., 2., 0. });
    EXPECT_TRUE(data.pointOffsets.empty());

    GeoDetailBuilder builder(input);
    ASSERT_TRUE(GeoEdit::apply(builder, roundTrip(data), nullptr));
    const GeoDetail out = builder.finish();

    const GeoMatrix4 got = geoPackedTransform(out, prim);
    GeoMatrix4 expected = place;
    expected[7] += 2.;
    for (int i = 0; i < 16; ++i) {
        EXPECT_NEAR(expected[i], got[i], 1e-12) << "element " << i;
    }
    EXPECT_EQ(input.pointPosition(pivot), out.pointPosition(pivot));
}

TEST(GeoEditTest, OtherCountsSkipEveryEditAndWarn)
{
    const GeoDetail cube = shape(eGeoShapeCube);
    GeoEditData data;
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements = { 0, 1 };
    GeoEdit::translate(&data, cube, GeoEdit::targets(cube, selection), { 1., 1., 1. });
    EXPECT_TRUE(data.matches(cube));

    const GeoDetail sphere = shape(eGeoShapeSphere);
    ASSERT_NE(cube.pointCount(), sphere.pointCount());
    EXPECT_FALSE(data.matches(sphere));
    GeoDetailBuilder builder(sphere);
    std::string warning;
    EXPECT_FALSE(GeoEdit::apply(builder, data, &warning));
    const GeoDetail out = builder.finish();

    EXPECT_NE(std::string::npos, warning.find(std::to_string(cube.pointCount()))) << warning;
    EXPECT_NE(std::string::npos, warning.find(std::to_string(sphere.pointCount()))) << warning;
    EXPECT_NE(std::string::npos, warning.find(std::to_string(cube.primitiveCount()))) << warning;
    EXPECT_NE(std::string::npos, warning.find(std::to_string(sphere.primitiveCount()))) << warning;
    for (GeoIndex i = 0; i < sphere.pointCount(); ++i) {
        EXPECT_EQ(positionOf(sphere, i), positionOf(out, i)) << "point " << i;
    }
    EXPECT_EQ(sphere.position().values().page(0).get(), out.position().values().page(0).get()) << "P stays shared";
}

TEST(GeoEditTest, NormalsAreComputedAgain)
{
    const GeoDetail input = shape(eGeoShapeCube);
    ASSERT_NE(nullptr, input.findAttribute(eGeoAttribClassVertex, "N"));
    GeoEditData data;
    data.pointCount = input.pointCount();
    data.primitiveCount = input.primitiveCount();
    data.pointOffsets[0] = { 0., 0., 3. };

    GeoDetailBuilder builder(input);
    ASSERT_TRUE(GeoEdit::apply(builder, data, nullptr));
    const GeoDetail out = builder.finish();

    GeoDetailBuilder reference(input);
    const GeoOffset p0 = input.pointMap().offsetFromIndex(0);
    const std::array<double, 3> p = input.pointPosition(p0);
    reference.setPointPosition(p0, p[0], p[1], p[2] + 3.);
    GeoNormalsParams normals;
    normals.target = eGeoNormalsTargetVertices;
    std::string error;
    ASSERT_TRUE(GeoNormals::computeNormals(reference, normals, &error)) << error;
    const GeoDetail expected = reference.finish();

    bool changed = false;
    out.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const std::array<double, 3> got = vertexN(out, v);
        const std::array<double, 3> want = vertexN(expected, v);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(want[c], got[c], 1e-6) << "vertex " << v;
        }
        changed = changed || (got != vertexN(input, v));
    });
    EXPECT_TRUE(changed);
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "N"));
}

TEST(GeoEditTest, SelectionsTargetTheirPointsAndDragsAccumulate)
{
    const GeoDetail cube = shape(eGeoShapeCube);

    GeoComponentSelection edges;
    edges.type = eGeoComponentEdges;
    edges.edges = { GeoEdge(0, 1) };
    const GeoEditTargets edgeTargets = GeoEdit::targets(cube, edges);
    EXPECT_EQ((std::vector<GeoIndex> { 0, 1 }), edgeTargets.points);

    GeoComponentSelection prims;
    prims.type = eGeoComponentPrimitives;
    prims.elements = { 0 };
    const GeoEditTargets primTargets = GeoEdit::targets(cube, prims);
    const GeoOffset prim0 = cube.primitiveMap().offsetFromIndex(0);
    std::set<GeoIndex> expected;
    const GeoVertexRange range = cube.primitiveVertices(prim0);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        expected.insert(cube.pointMap().indexFromOffset(cube.vertexPoint(v)));
    }
    EXPECT_EQ(std::vector<GeoIndex>(expected.begin(), expected.end()), primTargets.points);
    EXPECT_TRUE(primTargets.packedPrimitives.empty());

    std::array<double, 3> centre;
    ASSERT_TRUE(GeoEdit::centre(cube, edgeTargets, &centre));
    const std::array<double, 3> a = positionOf(cube, 0);
    const std::array<double, 3> b = positionOf(cube, 1);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR((a[c] + b[c]) * 0.5, centre[c], 1e-9);
    }

    GeoEditData data;
    GeoEdit::translate(&data, cube, edgeTargets, { 1., 0., 0. });
    GeoEdit::translate(&data, cube, edgeTargets, { 0.5, 0., 0. });
    ASSERT_EQ(2u, data.pointOffsets.size());
    EXPECT_EQ((std::array<double, 3> { 1.5, 0., 0. }), data.pointOffsets[0]);
    EXPECT_EQ((std::array<double, 3> { 1.5, 0., 0. }), data.pointOffsets[1]);
    EXPECT_EQ(cube.pointCount(), data.pointCount);
    EXPECT_EQ(cube.primitiveCount(), data.primitiveCount);

    GeoComponentSelection none;
    none.type = eGeoComponentPoints;
    none.elements = { -1, cube.pointCount() };
    EXPECT_TRUE(GeoEdit::targets(cube, none).empty());
    EXPECT_FALSE(GeoEdit::centre(cube, GeoEdit::targets(cube, none), &centre));
}

namespace {
GeoDetail
applied(const GeoDetail& input,
        const GeoEditData& data)
{
    GeoDetailBuilder builder(input);
    std::string warning;
    EXPECT_TRUE(GeoEdit::apply(builder, data, &warning)) << warning;

    return builder.finish();
}

// Points only, at the given positions.
GeoDetail
pointCloud(const std::vector<std::array<double, 3>>& positions)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(positions.size()));
    for (std::size_t i = 0; i < positions.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), positions[i][0], positions[i][1], positions[i][2]);
    }

    return builder.finish();
}

GeoComponentSelection
pointSelection(std::vector<GeoIndex> points)
{
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements = std::move(points);

    return selection;
}

GeoMatrix4
scaleAbout(const std::array<double, 3>& pivot,
           double s)
{
    GeoMatrix4 m = geoMatrixIdentity();
    for (int c = 0; c < 3; ++c) {
        m[c * 4 + c] = s;
        m[c * 4 + 3] = pivot[c] * (1. - s);
    }

    return m;
}

double
absDot(const std::array<double, 3>& a,
       const std::array<double, 3>& b)
{
    return std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
}
} // anonymous namespace

TEST(GeoEditTest, RotateAboutPivotMovesTheSelectedPointsExactly)
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { 2., 2. };
    p.gridRows = 2;
    p.gridColumns = 2;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    const GeoDetail input = builder.finish();
    ASSERT_GT(input.pointCount(), 3);

    // 90 degrees about Y through the pivot: (x, z) - pivot turns to (z, -x).
    const std::array<double, 3> pivot { 0.5, 0., 0.25 };
    GeoMatrix4 rotate = geoMatrixIdentity();
    rotate[0] = 0.;
    rotate[2] = 1.;
    rotate[8] = -1.;
    rotate[10] = 0.;
    rotate[3] = pivot[0] - pivot[2];
    rotate[11] = pivot[2] + pivot[0];

    GeoEditTargets targets;
    targets.points = { 0, 2 };
    GeoEditData data;
    GeoEdit::transform(&data, input, targets, rotate);
    ASSERT_EQ(2u, data.pointOffsets.size());
    EXPECT_EQ(data, roundTrip(data));

    const GeoDetail out = applied(input, roundTrip(data));
    for (GeoIndex i = 0; i < input.pointCount(); ++i) {
        const std::array<double, 3> a = positionOf(input, i);
        std::array<double, 3> expected = a;
        if ((i == 0) || (i == 2)) {
            expected = { pivot[0] + (a[2] - pivot[2]), a[1], pivot[2] - (a[0] - pivot[0]) };
        }
        EXPECT_EQ(expected, positionOf(out, i)) << "point " << i;
    }
}

TEST(GeoEditTest, WeightsScaleTheOffsets)
{
    const GeoDetail input = pointCloud({ { 1., 0., 0. }, { 2., 0., 0. }, { 4., 0., 0. } });
    GeoEditTargets targets;
    targets.points = { 0, 1, 2 };
    targets.pointWeights = { 1., 0.5, 0. };

    GeoEditData scaled;
    GeoEdit::transform(&scaled, input, targets, scaleAbout({ 0., 0., 0. }, 2.));
    EXPECT_EQ((std::array<double, 3> { 1., 0., 0. }), scaled.pointOffsets[0]);
    EXPECT_EQ((std::array<double, 3> { 1., 0., 0. }), scaled.pointOffsets[1]);
    EXPECT_EQ((std::array<double, 3> { 0., 0., 0. }), scaled.pointOffsets[2]);
}

TEST(GeoEditTest, ByConnectivityScalesEachPieceAboutItsOwnCentre)
{
    GeoShapeParams p;
    p.shape = eGeoShapeCube;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    const GeoIndex perCube = builder.detail().pointCount();
    buildGeoShape(p, builder);
    const std::array<double, 3> shift { 5., 1., 0. };
    for (GeoIndex i = perCube; i < 2 * perCube; ++i) {
        const GeoOffset o = builder.detail().pointMap().offsetFromIndex(i);
        const std::array<double, 3> a = builder.detail().pointPosition(o);
        builder.setPointPosition(o, a[0] + shift[0], a[1] + shift[1], a[2] + shift[2]);
    }
    const GeoDetail input = builder.finish();
    ASSERT_EQ(2 * perCube, input.pointCount());

    std::vector<GeoIndex> all;
    for (GeoIndex i = 0; i < input.pointCount(); ++i) {
        all.push_back(i);
    }
    GeoEditOptions options;
    options.space = eGeoEditSpaceLocalFrameByConnectivity;
    const GeoComponentSelection lead = pointSelection({ perCube });
    const std::vector<GeoEditIsland> islands = GeoEdit::islands(input, pointSelection(all), options, &lead);
    ASSERT_EQ(2u, islands.size());
    // The piece picked last comes first, so the handle sits on it.
    EXPECT_EQ(perCube, islands[0].targets.points.front());
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(shift[c], islands[0].frame.origin[c], 1e-6);
        EXPECT_NEAR(0., islands[1].frame.origin[c], 1e-6);
    }

    GeoEditData data;
    GeoEdit::transformIslands(&data, input, islands, islands[0].frame, scaleAbout(islands[0].frame.origin, 2.));
    const GeoDetail out = applied(input, data);
    for (GeoIndex i = 0; i < input.pointCount(); ++i) {
        const std::array<double, 3> centre = (i < perCube) ? std::array<double, 3> { 0., 0., 0. } : shift;
        const std::array<double, 3> a = positionOf(input, i);
        const std::array<double, 3> b = positionOf(out, i);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(centre[c] + 2. * (a[c] - centre[c]), b[c], 1e-5) << "point " << i << " axis " << c;
        }
    }
}

TEST(GeoEditTest, OrientedBoundingBoxFindsTheAxesOfARotatedBox)
{
    GeoShapeParams p;
    p.shape = eGeoShapeCube;
    p.cubeSize = { 1., 2., 3. };
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    // 30 degrees about Z, then moved.
    const double c = std::cos(M_PI / 6.);
    const double s = std::sin(M_PI / 6.);
    const std::array<double, 3> centre { 1., -2., 0.5 };
    for (GeoIndex i = 0; i < builder.detail().pointCount(); ++i) {
        const GeoOffset o = builder.detail().pointMap().offsetFromIndex(i);
        const std::array<double, 3> a = builder.detail().pointPosition(o);
        builder.setPointPosition(o, c * a[0] - s * a[1] + centre[0], s * a[0] + c * a[1] + centre[1], a[2] + centre[2]);
    }
    const GeoDetail input = builder.finish();

    std::vector<GeoIndex> all;
    for (GeoIndex i = 0; i < input.pointCount(); ++i) {
        all.push_back(i);
    }
    GeoEditOptions options;
    options.space = eGeoEditSpaceLocalFrame;
    options.frameMethod = eGeoEditFrameMethodOrientedBoundingBox;
    const std::vector<GeoEditIsland> islands = GeoEdit::islands(input, pointSelection(all), options);
    ASSERT_EQ(1u, islands.size());
    const GeoEditFrame& frame = islands[0].frame;
    // Longest extent first: the box's Z (3), then its Y (2), then its X (1).
    EXPECT_NEAR(1., absDot(frame.axes[0], { 0., 0., 1. }), 1e-6);
    EXPECT_NEAR(1., absDot(frame.axes[1], { -s, c, 0. }), 1e-6);
    EXPECT_NEAR(1., absDot(frame.axes[2], { c, s, 0. }), 1e-6);
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(centre[k], frame.origin[k], 1e-5);
    }
}

TEST(GeoEditTest, ADegenerateLocalFrameUsesTheWorldAxes)
{
    const GeoDetail input = pointCloud({ { 3., 4., 5. } });
    for (GeoEditFrameMethodEnum method : { eGeoEditFrameMethodComponent, eGeoEditFrameMethodNormal, eGeoEditFrameMethodOrientedBoundingBox }) {
        GeoEditOptions options;
        options.space = eGeoEditSpaceLocalFrame;
        options.frameMethod = method;
        const std::vector<GeoEditIsland> islands = GeoEdit::islands(input, pointSelection({ 0 }), options);
        ASSERT_EQ(1u, islands.size());
        EXPECT_EQ(GeoEditFrame().axes, islands[0].frame.axes) << "method " << int(method);
        EXPECT_EQ((std::array<double, 3> { 3., 4., 5. }), islands[0].frame.origin);
    }
}

TEST(GeoEditTest, SoftRadiusLinearMovesAPointHalfwayOutHalfAsFar)
{
    const GeoDetail input = pointCloud({ { 0., 0., 0. }, { 0.5, 0., 0. }, { 2., 0., 0. } });
    GeoEditOptions options;
    options.softRadius = 1.;
    options.falloff = eGeoEditFalloffLinear;
    const std::vector<GeoEditIsland> islands = GeoEdit::islands(input, pointSelection({ 0 }), options);
    ASSERT_EQ(1u, islands.size());
    EXPECT_EQ((std::vector<GeoIndex> { 0, 1 }), islands[0].targets.points);

    GeoEditData data;
    GeoMatrix4 up = geoMatrixIdentity();
    up[7] = 1.;
    GeoEdit::transformIslands(&data, input, islands, islands[0].frame, up);
    EXPECT_EQ((std::array<double, 3> { 0., 1., 0. }), data.pointOffsets[0]);
    EXPECT_EQ((std::array<double, 3> { 0., 0.5, 0. }), data.pointOffsets[1]);
    EXPECT_EQ(0u, data.pointOffsets.count(2));

    EXPECT_EQ(1., GeoEdit::falloffWeight(eGeoEditFalloffCubic, 0.));
    EXPECT_EQ(0., GeoEdit::falloffWeight(eGeoEditFalloffMetaball, 1.));
    EXPECT_GT(GeoEdit::falloffWeight(eGeoEditFalloffQuadratic, 0.7), GeoEdit::falloffWeight(eGeoEditFalloffCubic, 0.7));
}

TEST(GeoEditTest, PeakMovesPointsAlongN)
{
    GeoDetailBuilder builder(shape(eGeoShapeSphere));
    GeoNormalsParams normals;
    normals.target = eGeoNormalsTargetPoints;
    std::string error;
    ASSERT_TRUE(GeoNormals::computeNormals(builder, normals, &error)) << error;
    const GeoDetail input = builder.finish();
    const GeoAttribute* n = input.findAttribute(eGeoAttribClassPoint, "N");
    ASSERT_TRUE(n != nullptr);

    const GeoIndex point = 10;
    GeoEditTargets targets;
    targets.points = { point };
    GeoEditData data;
    GeoEdit::peak(&data, input, targets, GeoEdit::peakNormals(input, targets), 0.25);
    ASSERT_EQ(1u, data.pointOffsets.size());
    const GeoOffset o = input.pointMap().offsetFromIndex(point);
    std::array<double, 3> expected { n->get<float>(std::size_t(o), 0), n->get<float>(std::size_t(o), 1), n->get<float>(std::size_t(o), 2) };
    const double length = std::sqrt(expected[0] * expected[0] + expected[1] * expected[1] + expected[2] * expected[2]);
    ASSERT_GT(length, 0.5);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(0.25 * expected[c] / length, data.pointOffsets[point][c], 1e-6);
    }

    // Without N, normals come from the polygons: a grid faces +Y.
    const GeoDetail grid = shape(eGeoShapeGrid);
    GeoEditData flat;
    GeoEdit::peak(&flat, grid, targets, GeoEdit::peakNormals(grid, targets), 0.5);
    ASSERT_EQ(1u, flat.pointOffsets.size());
    EXPECT_NEAR(0., flat.pointOffsets[point][0], 1e-6);
    EXPECT_NEAR(0.5, flat.pointOffsets[point][1], 1e-6);
    EXPECT_NEAR(0., flat.pointOffsets[point][2], 1e-6);
}

TEST(GeoEditTest, PeakNormalsWithoutNMatchComputedN)
{
    const GeoDetail bare = shape(eGeoShapeSphere);
    GeoDetailBuilder builder(bare);
    GeoNormalsParams normals;
    normals.target = eGeoNormalsTargetPoints;
    std::string error;
    ASSERT_TRUE(GeoNormals::computeNormals(builder, normals, &error)) << error;
    const GeoDetail withN = builder.finish();

    GeoEditTargets targets;
    for (GeoIndex i = 0; i < bare.pointCount(); ++i) {
        targets.points.push_back(i);
    }
    EXPECT_EQ(GeoEdit::peakNormals(withN, targets), GeoEdit::peakNormals(bare, targets));
}

TEST(GeoEditTest, SoftRadiusLeavesOutPointsAtTheRadius)
{
    const GeoDetail input = pointCloud({ { 0., 0., 0. }, { 1., 0., 0. }, { 0.5, 0., 0. } });
    GeoEditOptions options;
    options.softRadius = 1.;
    options.falloff = eGeoEditFalloffLinear;
    const std::vector<GeoEditIsland> islands = GeoEdit::islands(input, pointSelection({ 0 }), options);
    ASSERT_EQ(1u, islands.size());
    EXPECT_EQ((std::vector<GeoIndex> { 0, 2 }), islands[0].targets.points);
    EXPECT_EQ((std::vector<double> { 1., 0.5 }), islands[0].targets.pointWeights);
}

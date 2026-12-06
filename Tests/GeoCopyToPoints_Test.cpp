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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoCopyToPoints::kNodeSpec.outputKind == eDataKindGeometry, "GeoCopyToPoints produces geometry");

namespace {
constexpr int kTargets = 100;

GeoDetailConstPtr
unitCube()
{
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    params.cubeSubdivisions = { 1, 1, 1 };
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    GeoElementGroup& top = builder.addGroup(eGeoAttribClassPrimitive, "all");
    builder.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        top.add(primitive);
    });

    return std::make_shared<const GeoDetail>(builder.finish());
}

// Points along X, every one with N = +X, pscale 2 and a Cd to copy.
GeoDetail
targetPoints()
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(kTargets);
    GeoAttribute& n = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
    GeoAttribute& pscale = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "pscale", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    GeoAttribute& cd = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false });
    for (int i = 0; i < kTargets; ++i) {
        const GeoOffset point = first + i;
        builder.setPointPosition(point, 10. * i, 0., 0.);
        const float x[3] = { 1.f, 0.f, 0.f };
        n.setTuple<float>((std::size_t)point, std::span<const float>(x, 3));
        pscale.set<float>((std::size_t)point, 2.f);
        const float colour[3] = { (float)i, 0.5f, 0.25f };
        cd.setTuple<float>((std::size_t)point, std::span<const float>(colour, 3));
    }

    return builder.finish();
}

GeoDetail
copy(const GeoDetailConstPtr& source,
     const GeoDetail& target,
     const GeoCopyToPointsParams& params)
{
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(copyGeometryToPoints(source, target, params, out, &error)) << error;

    return out.finish();
}

// +Z turned onto +X by the shortest rotation: (x, y, z) -> (z, y, -x).
std::array<double, 3>
expectedPosition(const std::array<double, 3>& p,
                 int copyIndex)
{
    return { 10. * copyIndex + 2. * p[2], 2. * p[1], -2. * p[0] };
}

GeoAttribute&
addFloats(GeoDetailBuilder& builder,
          GeoAttribClassEnum cls,
          const char* name,
          int size,
          GeoTypeInfoEnum typeInfo = eGeoTypeInfoNone)
{
    return builder.addAttribute(cls, GeoAttributeDesc { name, eGeoStorageFloat32, size, typeInfo, false });
}

void
setFloats(GeoAttribute& attribute,
          GeoOffset offset,
          std::initializer_list<float> values)
{
    attribute.setTuple<float>((std::size_t)offset, std::span<const float>(values.begin(), values.size()));
}

// Points at @p positions, with whatever @p setup adds.
GeoDetail
pointsAt(const std::vector<std::array<double, 3>>& positions,
         const std::function<void(GeoDetailBuilder&, GeoOffset)>& setup)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints((GeoIndex)positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        builder.setPointPosition(first + (GeoOffset)i, positions[i][0], positions[i][1], positions[i][2]);
    }
    setup(builder, first);

    return builder.finish();
}

GeoDetailConstPtr
shared(GeoDetail detail)
{
    return std::make_shared<const GeoDetail>(std::move(detail));
}

std::array<double, 3>
moved(const GeoDetail& target,
      const std::array<double, 3>& p)
{
    return geoTransformPoint(geoCopyPointTransform(target, target.pointMap().offsetFromIndex(0), true, nullptr), p);
}

void
expectNear(const std::array<double, 3>& expected,
           const std::array<double, 3>& actual)
{
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(expected[k], actual[k], 1e-5) << "component " << k;
    }
}

std::array<double, 3>
pointFloats(const GeoDetail& detail,
            const char* name,
            GeoIndex point)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);
    EXPECT_TRUE(a != nullptr) << name;
    if (!a) {
        return { 0., 0., 0. };
    }
    const std::size_t offset = (std::size_t)detail.pointMap().offsetFromIndex(point);

    return { a->get<float>(offset, 0), a->get<float>(offset, 1), a->get<float>(offset, 2) };
}

// Two triangles, the second 10 higher on Y, and a point no primitive uses. With @p pieceName,
// a primitive integer attribute of that name numbers the triangles 0 and 1.
GeoDetailConstPtr
twoTriangles(const char* pieceName)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(7);
    for (int i = 0; i < 6; ++i) {
        builder.setPointPosition(first + i, (i % 3) == 1 ? 1. : 0., ((i % 3) == 2 ? 1. : 0.) + (i >= 3 ? 10. : 0.), 0.);
    }
    builder.setPointPosition(first + 6, 0., 0., 5.);
    const std::int32_t counts[2] = { 3, 3 };
    const GeoOffset corners[6] = { first, first + 1, first + 2, first + 3, first + 4, first + 5 };
    const GeoOffset primitive = builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    if (pieceName) {
        GeoAttribute& piece = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { pieceName, eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
        piece.set<std::int32_t>((std::size_t)primitive, 0);
        piece.set<std::int32_t>((std::size_t)(primitive + 1), 1);
    }

    return shared(builder.finish());
}

// Target points along X, 100 apart, each with an integer variant.
GeoDetail
variantTargets(const std::vector<std::int32_t>& variants)
{
    std::vector<std::array<double, 3>> positions;
    for (std::size_t i = 0; i < variants.size(); ++i) {
        positions.push_back({ 100. * (double)i, 0., 0. });
    }

    return pointsAt(positions, [&variants](GeoDetailBuilder& b, GeoOffset first) {
        GeoAttribute& variant = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "variant", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
        for (std::size_t i = 0; i < variants.size(); ++i) {
            variant.set<std::int32_t>((std::size_t)(first + (GeoOffset)i), variants[i]);
        }
    });
}

// One source point at @p position with a point Cd of 0.5 when @p withCd, and a point group g.
GeoDetailConstPtr
sourcePoint(const std::array<double, 3>& position,
            bool withCd)
{
    return shared(pointsAt({ position }, [withCd](GeoDetailBuilder& b, GeoOffset point) {
        if (withCd) {
            setFloats(addFloats(b, eGeoAttribClassPoint, "Cd", 3, eGeoTypeInfoColour), point, { 0.5f, 0.5f, 0.5f });
        }
        b.addGroup(eGeoAttribClassPoint, "g").add(point);
    }));
}

// Triangles numbered 0..count-1 by the primitive integer attribute "variant", 10 higher on Y each.
GeoDetailConstPtr
numberedTriangles(int count)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(3 * count);
    std::vector<std::int32_t> counts((std::size_t)count, 3);
    std::vector<GeoOffset> corners;
    for (int t = 0; t < count; ++t) {
        builder.setPointPosition(first + 3 * t, 0., 10. * t, 0.);
        builder.setPointPosition(first + 3 * t + 1, 1., 10. * t, 0.);
        builder.setPointPosition(first + 3 * t + 2, 0., 10. * t + 1., 0.);
        for (int k = 0; k < 3; ++k) {
            corners.push_back(first + 3 * t + k);
        }
    }
    const GeoOffset primitive = builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& piece = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "variant", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    for (int t = 0; t < count; ++t) {
        piece.set<std::int32_t>((std::size_t)(primitive + t), t);
    }

    return shared(builder.finish());
}

// Two target points, 5 apart on X, with their own usdmaterialpath.
GeoDetail
materialTargets()
{
    return pointsAt({ { 0., 0., 0. }, { 5., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset first) {
        GeoAttribute& material = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "usdmaterialpath", eGeoStorageString, 1, eGeoTypeInfoNone, false });
        material.setString((std::size_t)first, "/materials/red");
        material.setString((std::size_t)(first + 1), "/materials/blue");
    });
}
} // anonymous namespace

TEST(GeoCopyToPoints, ExpandedCopiesAreOrientedAndScaled)
{
    const GeoDetailConstPtr cube = unitCube();
    const GeoDetail target = targetPoints();
    const GeoDetail out = copy(cube, target, GeoCopyToPointsParams());

    ASSERT_EQ(kTargets * cube->pointCount(), out.pointCount());
    ASSERT_EQ(kTargets * cube->primitiveCount(), out.primitiveCount());
    ASSERT_EQ(kTargets * cube->vertexCount(), out.vertexCount());

    const GeoIndex perCopy = cube->pointCount();
    for (int c : { 0, 1, 57, kTargets - 1 }) {
        for (GeoIndex i = 0; i < perCopy; ++i) {
            const std::array<double, 3> expected = expectedPosition(cube->pointPosition(cube->pointMap().offsetFromIndex(i)), c);
            const std::array<double, 3> got = out.pointPosition(out.pointMap().offsetFromIndex(c * perCopy + i));
            for (int k = 0; k < 3; ++k) {
                EXPECT_NEAR(expected[k], got[k], 1e-5);
            }
        }
    }

    // The cube's normals turn with it and stay unit length.
    const GeoAttribute* srcN = cube->findAttribute(eGeoAttribClassVertex, "N");
    const GeoAttribute* outN = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_NE(nullptr, srcN);
    ASSERT_NE(nullptr, outN);
    for (GeoIndex v = 0; v < cube->vertexCount(); ++v) {
        const std::size_t s = (std::size_t)cube->vertexMap().offsetFromIndex(v);
        const std::size_t o = (std::size_t)out.vertexMap().offsetFromIndex(5 * cube->vertexCount() + v);
        EXPECT_NEAR(srcN->get<float>(s, 2), outN->get<float>(o, 0), 1e-5);
        EXPECT_NEAR(srcN->get<float>(s, 1), outN->get<float>(o, 1), 1e-5);
        EXPECT_NEAR(-srcN->get<float>(s, 0), outN->get<float>(o, 2), 1e-5);
    }

    // Target Cd lands on the points of each copy; the placing attributes do not.
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(nullptr, cd);
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "pscale"));
    EXPECT_FLOAT_EQ(57.f, cd->get<float>((std::size_t)out.pointMap().offsetFromIndex(57 * perCopy), 0));

    // Source groups follow every copy.
    const GeoElementGroup* all = out.findGroup(eGeoAttribClassPrimitive, "all");
    ASSERT_NE(nullptr, all);
    EXPECT_EQ(out.primitiveCount(), all->countLive(out.primitiveMap()));
}

TEST(GeoCopyToPoints, PackedCopiesShareOneDetail)
{
    const GeoDetailConstPtr cube = unitCube();
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.packAndInstance = true;
    const GeoDetail out = copy(cube, target, params);

    ASSERT_EQ(kTargets, out.primitiveCount());
    ASSERT_EQ(kTargets, out.pointCount());
    ASSERT_EQ(1u, out.sharedDetails().size());
    EXPECT_EQ(cube.get(), out.sharedDetails()[0].get());

    int c = 0;
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        EXPECT_EQ(eGeoPrimitivePackedGeometry, out.primitiveType(primitive));
        EXPECT_EQ(cube.get(), geoPackedDetail(out, primitive).get());
        const GeoMatrix4 m = geoPackedTransform(out, primitive);
        const std::array<double, 3> corner = geoTransformPoint(m, { 0.5, 0.5, 0.5 });
        const std::array<double, 3> expected = expectedPosition({ 0.5, 0.5, 0.5 }, c);
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(expected[k], corner[k], 1e-6);
        }
        ++c;
    });
    EXPECT_EQ(kTargets, c);
}

TEST(GeoCopyToPoints, TransformWithoutOrientations)
{
    const GeoDetail target = targetPoints();
    const GeoMatrix4 m = geoCopyPointTransform(target, target.pointMap().offsetFromIndex(3), false, nullptr);
    const std::array<double, 3> p = geoTransformPoint(m, { 1., 2., 3. });
    EXPECT_NEAR(31., p[0], 1e-9);
    EXPECT_NEAR(2., p[1], 1e-9);
    EXPECT_NEAR(3., p[2], 1e-9);
}

TEST(GeoCopyToPoints, GroupPatternsSelectSourceAndTarget)
{
    const GeoDetailConstPtr cube = unitCube();
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.sourceGroup = "0-1";
    params.targetGroup = "!0-9";
    const GeoDetail out = copy(cube, target, params);
    EXPECT_EQ(2 * (kTargets - 10), out.primitiveCount());

    params.sourceGroup = "all ^0-1";
    params.targetGroup = "0-9";
    EXPECT_EQ((cube->primitiveCount() - 2) * 10, copy(cube, target, params).primitiveCount());
}

TEST(GeoCopyToPoints, TransformTranslationIsIgnored)
{
    const GeoDetail target = pointsAt({ { 1., 2., 3. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "transform", 16), p, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 100, 100, 100, 1 });
    });
    expectNear({ 1., 2., 3. }, moved(target, { 0., 0., 0. }));
    expectNear({ 2., 2., 3. }, moved(target, { 1., 0., 0. }));
}

TEST(GeoCopyToPoints, TransformOverridesOrientAndPscale)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "transform", 9), p, { 2, 0, 0, 0, 3, 0, 0, 0, 4 });
        setFloats(addFloats(b, eGeoAttribClassPoint, "orient", 4), p, { 0.f, 0.f, 0.70710678f, 0.70710678f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "pscale", 1), p, { 10.f });
    });
    expectNear({ 2., 3., 4. }, moved(target, { 1., 1., 1. }));
}

TEST(GeoCopyToPoints, RotTurnsAfterNormalAlignment)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "N", 3, eGeoTypeInfoNormal), p, { 1.f, 0.f, 0.f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "rot", 4), p, { 0.70710678f, 0.f, 0.f, 0.70710678f });
    });
    expectNear({ 1., 0., 0. }, moved(target, { 0., 0., 1. }));
    expectNear({ 0., 0., 1. }, moved(target, { 0., 1., 0. }));
}

TEST(GeoCopyToPoints, TransAndPivotPlaceTheCopy)
{
    const GeoDetail target = pointsAt({ { 10., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "trans", 3), p, { 0.f, 5.f, 0.f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "pivot", 3), p, { 1.f, 0.f, 0.f });
    });
    expectNear({ 10., 5., 0. }, moved(target, { 1., 0., 0. }));
    expectNear({ 9., 5., 0. }, moved(target, { 0., 0., 0. }));
}

TEST(GeoCopyToPoints, ZeroUpUsesShortestRotation)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "N", 3, eGeoTypeInfoNormal), p, { 1.f, 0.f, 0.f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "up", 3, eGeoTypeInfoVector), p, { 0.f, 0.f, 0.f });
    });
    expectNear({ 1., 0., 0. }, moved(target, { 0., 0., 1. }));
    expectNear({ 0., 1., 0. }, moved(target, { 0., 1., 0. }));
}

TEST(GeoCopyToPoints, VertexNormalsOrientAheadOfVelocity)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(3);
    builder.setPointPosition(first, 0., 0., 0.);
    builder.setPointPosition(first + 1, 10., 0., 0.);
    builder.setPointPosition(first + 2, 0., 10., 0.);
    const std::int32_t counts[1] = { 3 };
    const GeoOffset corners[3] = { first, first + 1, first + 2 };
    const GeoOffset primitive = builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& n = addFloats(builder, eGeoAttribClassVertex, "N", 3, eGeoTypeInfoNormal);
    const GeoVertexRange vertices = builder.detail().primitiveVertices(primitive);
    for (GeoOffset k = 0; k < vertices.count; ++k) {
        setFloats(n, vertices.start + k, { 0.f, 1.f, 0.f });
    }
    GeoAttribute& v = addFloats(builder, eGeoAttribClassPoint, "v", 3, eGeoTypeInfoVector);
    for (GeoOffset k = 0; k < 3; ++k) {
        setFloats(v, first + k, { 1.f, 0.f, 0.f });
    }
    const GeoDetail target = builder.finish();

    const GeoDetail out = copy(sourcePoint({ 0., 0., 1. }, false), target, GeoCopyToPointsParams());
    ASSERT_EQ(3, (int)out.pointCount());
    expectNear({ 0., 1., 0. }, out.pointPosition(out.pointMap().offsetFromIndex(0)));
    expectNear({ 10., 1., 0. }, out.pointPosition(out.pointMap().offsetFromIndex(1)));
}

TEST(GeoCopyToPoints, SourceGroupTypeSelectsPointsOrPrimitives)
{
    const GeoDetailConstPtr source = twoTriangles(nullptr);
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder&, GeoOffset) { });
    GeoCopyToPointsParams params;
    params.sourceGroup = "0-2 6";
    params.sourceGroupType = eGeoCopySourceGroupTypePoints;
    GeoDetail out = copy(source, target, params);
    EXPECT_EQ(1, (int)out.primitiveCount());
    EXPECT_EQ(4, (int)out.pointCount());

    params.sourceGroup = "1";
    params.sourceGroupType = eGeoCopySourceGroupTypePrimitives;
    out = copy(source, target, params);
    EXPECT_EQ(1, (int)out.primitiveCount());
    EXPECT_EQ(3, (int)out.pointCount());

    params.sourceGroup = "0-2";
    params.sourceGroupType = eGeoCopySourceGroupTypeGuess;
    out = copy(source, target, params);
    EXPECT_EQ(2, (int)out.primitiveCount());
    EXPECT_EQ(6, (int)out.pointCount());
}

TEST(GeoCopyToPoints, ExpandedVelocityAddsSpinAroundTheCopy)
{
    const GeoDetailConstPtr source = shared(pointsAt({ { 1., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "v", 3, eGeoTypeInfoVector), p, { 1.f, 0.f, 0.f });
    }));
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "v", 3, eGeoTypeInfoVector), p, { 0.f, 0.f, 2.f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "w", 3, eGeoTypeInfoVector), p, { 0.f, 0.f, 3.f });
    });
    const GeoDetail out = copy(source, target, GeoCopyToPointsParams());
    ASSERT_EQ(1, (int)out.pointCount());
    expectNear({ 1., 0., 0. }, out.pointPosition(out.pointMap().offsetFromIndex(0)));
    expectNear({ 1., 3., 2. }, pointFloats(out, "v", 0));
}

TEST(GeoCopyToPoints, PackedCopiesCarryVelocityAndDisplayMode)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. }, { 5., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset first) {
        GeoAttribute& v = addFloats(b, eGeoAttribClassPoint, "v", 3, eGeoTypeInfoVector);
        GeoAttribute& w = addFloats(b, eGeoAttribClassPoint, "w", 3, eGeoTypeInfoVector);
        for (GeoOffset k = 0; k < 2; ++k) {
            setFloats(v, first + k, { 1.f, 2.f, 3.f });
            setFloats(w, first + k, { 0.f, 0.f, 1.f });
        }
    });
    GeoCopyToPointsParams params;
    params.packAndInstance = true;
    params.displayAs = eGeoCopyDisplayAsBox;
    const GeoDetail out = copy(unitCube(), target, params);
    ASSERT_EQ(2, (int)out.primitiveCount());
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, "v") == nullptr);
    const GeoAttribute* v = out.findAttribute(eGeoAttribClassPrimitive, "v");
    const GeoAttribute* w = out.findAttribute(eGeoAttribClassPrimitive, "w");
    const GeoAttribute* lod = out.findAttribute(eGeoAttribClassPrimitive, kGeoViewportLodAttr);
    ASSERT_TRUE(v != nullptr);
    ASSERT_TRUE(w != nullptr);
    ASSERT_TRUE(lod != nullptr);
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        EXPECT_FLOAT_EQ(2.f, v->get<float>((std::size_t)primitive, 1));
        EXPECT_FLOAT_EQ(1.f, w->get<float>((std::size_t)primitive, 2));
        EXPECT_EQ("box", std::string(lod->getString((std::size_t)primitive)));
    });
}

TEST(GeoCopyToPoints, PivotIsRemovedBeforeTheOrientTurns)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "pivot", 3), p, { 1.f, 0.f, 0.f });
        setFloats(addFloats(b, eGeoAttribClassPoint, "orient", 4), p, { 0.f, 0.f, 0.70710678f, 0.70710678f });
    });
    expectNear({ 0., 0., 0. }, moved(target, { 1., 0., 0. }));
    expectNear({ 0., -1., 0. }, moved(target, { 0., 0., 0. }));
    expectNear({ -1., 0., 0. }, moved(target, { 1., 1., 0. }));
}

TEST(GeoCopyToPoints, PieceAttributeSkipsTargetsWithoutAPiece)
{
    const GeoDetail target = variantTargets({ 2, 0, 1, 1, 9 });
    GeoCopyToPointsParams params;
    params.usePieceAttribute = true;
    const GeoDetail out = copy(numberedTriangles(3), target, params);
    ASSERT_EQ(4, (int)out.primitiveCount());
    ASSERT_EQ(12, (int)out.pointCount());
    const double pieceOfCopy[4] = { 2., 0., 1., 1. };
    for (int c = 0; c < 4; ++c) {
        expectNear({ 100. * c, 10. * pieceOfCopy[c], 0. }, out.pointPosition(out.pointMap().offsetFromIndex(3 * c)));
    }

    params.packAndInstance = true;
    params.pivot = eGeoCopyPivotOrigin;
    const GeoDetail packed = copy(numberedTriangles(3), target, params);
    EXPECT_EQ(4, (int)packed.primitiveCount());
    ASSERT_EQ(3u, packed.sharedDetails().size());
    for (const GeoDetailConstPtr& piece : packed.sharedDetails()) {
        EXPECT_EQ(1, (int)piece->primitiveCount());
    }
}

TEST(GeoCopyToPoints, MaterialPathsFollowTheirTargetPoint)
{
    const GeoDetail target = materialTargets();
    const std::vector<std::string> expected = { "/materials/red", "/materials/blue" };
    for (bool packed : { false, true }) {
        GeoCopyToPointsParams params;
        params.packAndInstance = packed;
        const GeoDetail out = copy(unitCube(), target, params);
        const GeoAttribute* material = out.findAttribute(eGeoAttribClassPrimitive, "usdmaterialpath");
        ASSERT_TRUE(material != nullptr) << "packed " << packed;
        ASSERT_EQ(packed ? 2 : 2 * (int)unitCube()->primitiveCount(), (int)out.primitiveCount());
        const int perCopy = (int)out.primitiveCount() / 2;
        for (int k = 0; k < (int)out.primitiveCount(); ++k) {
            const GeoOffset primitive = out.primitiveMap().offsetFromIndex(k);
            EXPECT_EQ(expected[(std::size_t)(k / perCopy)], std::string(material->getString((std::size_t)primitive))) << "packed " << packed << " primitive " << k;
        }
    }
}

TEST(GeoCopyToPoints, EveryDisplayAsValueLandsOnThePackedPrimitives)
{
    const GeoDetail target = targetPoints();
    const std::pair<GeoCopyDisplayAsEnum, const char*> modes[] = {
        { eGeoCopyDisplayAsFull, "full" },
        { eGeoCopyDisplayAsPoints, "points" },
        { eGeoCopyDisplayAsBox, "box" },
        { eGeoCopyDisplayAsCentroid, "centroid" },
        { eGeoCopyDisplayAsHidden, "hidden" },
    };
    for (const auto& mode : modes) {
        GeoCopyToPointsParams params;
        params.packAndInstance = true;
        params.displayAs = mode.first;
        const GeoDetail out = copy(unitCube(), target, params);
        ASSERT_EQ(kTargets, (int)out.primitiveCount());
        const GeoAttribute* lod = out.findAttribute(eGeoAttribClassPrimitive, kGeoViewportLodAttr);
        ASSERT_TRUE(lod != nullptr) << mode.second;
        out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
            EXPECT_EQ(mode.second, std::string(lod->getString((std::size_t)primitive)));
        });
    }
}

TEST(GeoCopyToPoints, AnEmptyPatternSelectsNothing)
{
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.targetAttributes = { GeoCopyAttributeRule { true, "", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
    const GeoDetail out = copy(unitCube(), target, params);
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, "Cd") == nullptr);

    params.targetAttributes = { GeoCopyAttributeRule { true, "Cd", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy },
                                GeoCopyAttributeRule { true, "", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
    EXPECT_TRUE(copy(unitCube(), target, params).findAttribute(eGeoAttribClassPoint, "Cd") != nullptr);

    const std::vector<GeoCopyAttributeRule> fresh = geoCopyAttributeRulesFromTable({ KnobAttributeRules::defaultRow() });
    ASSERT_EQ(1u, fresh.size());
    params.targetAttributes = fresh;
    EXPECT_TRUE(copy(unitCube(), target, params).findAttribute(eGeoAttribClassPoint, "Cd") == nullptr);
}

TEST(GeoCopyToPoints, ATargetVThatIsNotAVectorStaysWithTheRules)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        setFloats(addFloats(b, eGeoAttribClassPoint, "v", 1), p, { 7.f });
    });
    GeoCopyToPointsParams params;
    params.targetAttributes = { GeoCopyAttributeRule { true, "*", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
    const GeoDetail out = copy(unitCube(), target, params);
    const GeoAttribute* v = out.findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_TRUE(v != nullptr);
    EXPECT_FLOAT_EQ(7.f, v->get<float>((std::size_t)out.pointMap().offsetFromIndex(0), 0));
}

TEST(GeoCopyToPoints, DisplayAsNamesEveryMode)
{
    EXPECT_STREQ("full", geoCopyDisplayAsName(eGeoCopyDisplayAsFull));
    EXPECT_STREQ("points", geoCopyDisplayAsName(eGeoCopyDisplayAsPoints));
    EXPECT_STREQ("box", geoCopyDisplayAsName(eGeoCopyDisplayAsBox));
    EXPECT_STREQ("centroid", geoCopyDisplayAsName(eGeoCopyDisplayAsCentroid));
    EXPECT_STREQ("hidden", geoCopyDisplayAsName(eGeoCopyDisplayAsHidden));
}

TEST(GeoCopyToPoints, PieceAttributePicksPieces)
{
    for (const char* sourceAttribute : { "variant", (const char*)nullptr }) {
        const GeoDetail target = variantTargets({ 1, 0, 5 });
        GeoCopyToPointsParams params;
        params.usePieceAttribute = true;
        const GeoDetail out = copy(twoTriangles(sourceAttribute), target, params);
        ASSERT_EQ(2, (int)out.primitiveCount());
        ASSERT_EQ(6, (int)out.pointCount());
        expectNear({ 0., 10., 0. }, out.pointPosition(out.pointMap().offsetFromIndex(0)));
        expectNear({ 100., 0., 0. }, out.pointPosition(out.pointMap().offsetFromIndex(3)));
    }
}

TEST(GeoCopyToPoints, PackedPiecesShareOneDetailEach)
{
    const GeoDetail target = variantTargets({ 0, 1, 0, 1 });
    GeoCopyToPointsParams params;
    params.usePieceAttribute = true;
    params.packAndInstance = true;
    params.pivot = eGeoCopyPivotOrigin;
    const GeoDetail out = copy(twoTriangles("variant"), target, params);
    EXPECT_EQ(4, (int)out.primitiveCount());
    ASSERT_EQ(2u, out.sharedDetails().size());
    EXPECT_EQ(1, (int)out.sharedDetails()[0]->primitiveCount());
    EXPECT_EQ(1, (int)out.sharedDetails()[1]->primitiveCount());
}

TEST(GeoCopyToPoints, MissingPieceAttributeFails)
{
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.usePieceAttribute = true;
    GeoDetailBuilder out;
    std::string error;
    EXPECT_FALSE(copyGeometryToPoints(twoTriangles("variant"), target, params, out, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoCopyToPoints, ArithmeticRulesCombineWithTheSource)
{
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.targetAttributes = { GeoCopyAttributeRule { true, "Cd", eGeoCopyApplyToPoints, eGeoCopyApplyMethodMultiply } };
    GeoDetail out = copy(sourcePoint({ 0., 0., 0. }, true), target, params);
    expectNear({ 2., 0.25, 0.125 }, pointFloats(out, "Cd", 4));

    params.targetAttributes[0].method = eGeoCopyApplyMethodAdd;
    out = copy(sourcePoint({ 0., 0., 0. }, true), target, params);
    expectNear({ 4.5, 1., 0.75 }, pointFloats(out, "Cd", 4));

    params.targetAttributes[0].method = eGeoCopyApplyMethodSubtract;
    out = copy(sourcePoint({ 0., 0., 0. }, false), target, params);
    expectNear({ -4., -0.5, -0.25 }, pointFloats(out, "Cd", 4));
}

TEST(GeoCopyToPoints, LaterRuleOverridesEarlier)
{
    const GeoDetail target = targetPoints();
    GeoCopyToPointsParams params;
    params.targetAttributes = { GeoCopyAttributeRule { true, "Cd", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy },
                                GeoCopyAttributeRule { true, "C?", eGeoCopyApplyToPrimitives, eGeoCopyApplyMethodCopy },
                                GeoCopyAttributeRule { false, "Cd", eGeoCopyApplyToVertices, eGeoCopyApplyMethodCopy } };
    const GeoDetail out = copy(unitCube(), target, params);
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, "Cd") == nullptr);
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassVertex, "Cd") == nullptr);
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPrimitive, "Cd");
    ASSERT_TRUE(cd != nullptr);
    const GeoOffset last = out.primitiveMap().offsetFromIndex((GeoIndex)out.primitiveCount() - 1);
    EXPECT_FLOAT_EQ((float)(kTargets - 1), cd->get<float>((std::size_t)last, 0));
}

TEST(GeoCopyToPoints, GroupRulesCombineMemberships)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset first) {
        GeoElementGroup& g = b.addGroup(eGeoAttribClassPoint, "g");
        g.add(first);
        g.add(first + 2);
    });
    const struct {
        GeoCopyApplyMethodEnum method;
        bool members[4];
    } cases[] = {
        { eGeoCopyApplyMethodCopy, { true, false, true, false } },
        { eGeoCopyApplyMethodMultiply, { true, false, true, false } },
        { eGeoCopyApplyMethodAdd, { true, true, true, true } },
        { eGeoCopyApplyMethodSubtract, { false, true, false, true } },
    };
    for (const auto& c : cases) {
        GeoCopyToPointsParams params;
        params.targetAttributes = { GeoCopyAttributeRule { true, "g", eGeoCopyApplyToPoints, c.method } };
        const GeoDetail out = copy(sourcePoint({ 0., 0., 0. }, false), target, params);
        const GeoElementGroup* g = out.findGroup(eGeoAttribClassPoint, "g");
        ASSERT_TRUE(g != nullptr);
        for (GeoIndex k = 0; k < 4; ++k) {
            EXPECT_EQ(c.members[k], g->contains(out.pointMap().offsetFromIndex(k))) << "method " << (int)c.method << " copy " << k;
        }
    }
}

TEST(GeoCopyToPoints, MaterialPathsLandOnPrimitives)
{
    const GeoDetail target = pointsAt({ { 0., 0., 0. } }, [](GeoDetailBuilder& b, GeoOffset p) {
        b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "shop_materialpath", eGeoStorageString, 1, eGeoTypeInfoNone, false })
            .setString((std::size_t)p, "/materials/red");
    });
    for (bool packed : { false, true }) {
        GeoCopyToPointsParams params;
        params.packAndInstance = packed;
        params.targetAttributes = { GeoCopyAttributeRule { true, "shop_materialpath", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
        GeoDetail out = copy(unitCube(), target, params);
        EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, "shop_materialpath") == nullptr);
        const GeoAttribute* material = out.findAttribute(eGeoAttribClassPrimitive, "shop_materialpath");
        ASSERT_TRUE(material != nullptr) << "packed " << packed;
        out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
            EXPECT_EQ("/materials/red", std::string(material->getString((std::size_t)primitive)));
        });

        params.targetAttributes = { GeoCopyAttributeRule { true, "Cd", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
        out = copy(unitCube(), target, params);
        EXPECT_TRUE(out.findAttribute(eGeoAttribClassPrimitive, "shop_materialpath") != nullptr);

        params.targetAttributes = { GeoCopyAttributeRule { true, "* ^shop_materialpath", eGeoCopyApplyToPoints, eGeoCopyApplyMethodCopy } };
        out = copy(unitCube(), target, params);
        EXPECT_TRUE(out.findAttribute(eGeoAttribClassPrimitive, "shop_materialpath") == nullptr);
    }
}

TEST(GeoCopyToPoints, AttributeRulesRoundTripThroughTheTable)
{
    const std::vector<GeoCopyAttributeRule> rules = { GeoCopyAttributeRule { false, "Cd Alpha", eGeoCopyApplyToVertices, eGeoCopyApplyMethodSubtract },
                                                      GeoCopyAttributeRule { true, "*", eGeoCopyApplyToPrimitives, eGeoCopyApplyMethodNothing } };
    const std::vector<GeoCopyAttributeRule> back = geoCopyAttributeRulesFromTable(geoCopyAttributeRulesToTable(rules));
    ASSERT_EQ(rules.size(), back.size());
    for (std::size_t i = 0; i < rules.size(); ++i) {
        EXPECT_EQ(rules[i].enabled, back[i].enabled);
        EXPECT_EQ(rules[i].attributes, back[i].attributes);
        EXPECT_EQ(rules[i].applyTo, back[i].applyTo);
        EXPECT_EQ(rules[i].method, back[i].method);
    }
}

class GeoCopyToPointsNodeTest
    : public BaseTest {
};

TEST_F(GeoCopyToPointsNodeTest, ResetAttributesRestoresTheDefaultRule)
{
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOCOPYTOPOINTS));
    ASSERT_TRUE(node != nullptr);
    const KnobAttributeRulesPtr rules = std::dynamic_pointer_cast<KnobAttributeRules>(node->getKnobByName(kGeoCopyToPointsParamTargetAttributes));
    const KnobButtonPtr reset = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kGeoCopyToPointsParamResetAttributes));
    ASSERT_TRUE(rules != nullptr);
    ASSERT_TRUE(reset != nullptr);
    const std::list<std::vector<std::string>> defaults = geoCopyAttributeRulesToTable(geoCopyDefaultAttributeRules());

    std::list<std::vector<std::string>> table;
    rules->getTable(&table);
    EXPECT_EQ(defaults, table);

    rules->setTable({ { "on", "Cd", "primitives", "add" }, { "off", "*", "vertices", "nothing" } });
    table.clear();
    rules->getTable(&table);
    EXPECT_EQ(2u, table.size());

    reset->trigger();
    table.clear();
    rules->getTable(&table);
    EXPECT_EQ(defaults, table);
}

namespace {
class GeoCopyToPointsNodeTest
    : public BaseTest {
};
} // namespace

TEST_F(GeoCopyToPointsNodeTest, InputsAreLabelledPrototypeThenPoints)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOCOPYTOPOINTS));
    ASSERT_TRUE(node != nullptr);

    EXPECT_EQ(2, node->getNInputs());
    EXPECT_EQ(std::string("Prototype"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Points"), node->getInputLabel(1));
}

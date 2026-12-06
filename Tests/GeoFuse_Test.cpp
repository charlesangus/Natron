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
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoFuse.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_USING

static_assert(GeoFuse::kNodeSpec.outputKind == eDataKindGeometry, "GeoFuse produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

GeoDetail
pointsAndPolygons(const std::vector<Vec3>& points,
                  const std::vector<std::vector<GeoOffset>>& polygons)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
    }
    for (const std::vector<GeoOffset>& polygon : polygons) {
        std::vector<GeoOffset> offsets;
        for (const GeoOffset p : polygon) {
            offsets.push_back(first + p);
        }
        builder.appendPrimitive(eGeoPrimitivePolygon, offsets);
    }

    return builder.finish();
}

bool
fuse(GeoDetail& detail,
     const GeoFuseParams& params,
     const GeoDetail* target = nullptr,
     std::string* error = nullptr)
{
    GeoDetailBuilder builder(detail);
    std::string localError;
    std::vector<std::string> warnings;
    if (!GeoFuse::fusePoints(builder, target, params, error ? error : &localError, &warnings)) {
        if (!error) {
            ADD_FAILURE() << "fusePoints failed: " << localError;
        }

        return false;
    }
    detail = builder.finish();

    return true;
}

Vec3
positionOf(const GeoDetail& detail,
           std::size_t number)
{
    const std::size_t offset = geoLiveOffsets(detail.pointMap())[number];
    const GeoAttribute& p = detail.position();
    Vec3 v;
    for (int c = 0; c < 3; ++c) {
        v[std::size_t(c)] = p.storage() == eGeoStorageFloat64 ? p.get<double>(offset, c) : double(p.get<float>(offset, c));
    }

    return v;
}

std::vector<std::vector<GeoOffset>>
polygonPoints(const GeoDetail& detail)
{
    std::vector<std::vector<GeoOffset>> out;
    for (const std::size_t prim : geoLiveOffsets(detail.primitiveMap())) {
        const GeoVertexRange range = detail.primitiveVertices(GeoOffset(prim));
        std::vector<GeoOffset> points;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            points.push_back(detail.vertexPoint(v));
        }
        out.push_back(points);
    }

    return out;
}

std::int32_t
intAttribute(const GeoDetail& detail,
             const std::string& name,
             std::size_t number)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);
    EXPECT_TRUE(a != nullptr);

    return a ? a->get<std::int32_t>(geoLiveOffsets(detail.pointMap())[number]) : -2;
}
} // anonymous namespace

TEST(GeoFuse, TwoGridsSharingAnEdgeShareItsPoints)
{
    // Two strips of two quads each; the right strip's left edge repeats the left strip's right edge.
    const std::vector<Vec3> points = {
        { 0., 0., 0. },
        { 1., 0., 0. },
        { 2., 0., 0. },
        { 0., 1., 0. },
        { 1., 1., 0. },
        { 2., 1., 0. },
        { 2., 0., 0. },
        { 3., 0., 0. },
        { 4., 0., 0. },
        { 2.0001, 1., 0. },
        { 3., 1., 0. },
        { 4., 1., 0. },
    };
    GeoDetail detail = pointsAndPolygons(points, { { 0, 1, 4, 3 }, { 1, 2, 5, 4 }, { 6, 7, 10, 9 }, { 7, 8, 11, 10 } });

    GeoFuseParams params;
    ASSERT_TRUE(fuse(detail, params));

    EXPECT_EQ(detail.pointCount(), 10);
    EXPECT_EQ(detail.primitiveCount(), 4);
    const std::vector<std::vector<GeoOffset>> polygons = polygonPoints(detail);
    ASSERT_EQ(polygons.size(), 4u);
    const std::set<GeoOffset> leftOfRight(polygons[2].begin(), polygons[2].end());
    EXPECT_TRUE(leftOfRight.count(polygons[1][1]) == 1);
    EXPECT_TRUE(leftOfRight.count(polygons[1][2]) == 1);
    std::set<GeoOffset> used;
    for (const std::vector<GeoOffset>& polygon : polygons) {
        EXPECT_EQ(polygon.size(), 4u);
        used.insert(polygon.begin(), polygon.end());
    }
    EXPECT_EQ(used.size(), 10u);
    EXPECT_NEAR(positionOf(detail, 5)[0], 2.00005, 1e-6);
}

TEST(GeoFuse, DistanceZeroFusesOnlyExactDuplicates)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0., 0., 0. }, { 1., 0., 0. }, { 1.0001, 0., 0. }, { 0., 0., 0. } }, {});

    GeoFuseParams params;
    params.snapDistance = 0.;
    params.useSnappedDestinationAttribute = true;
    ASSERT_TRUE(fuse(detail, params));

    EXPECT_EQ(detail.pointCount(), 3);
    EXPECT_EQ(positionOf(detail, 1)[0], 1.);
    EXPECT_NEAR(positionOf(detail, 2)[0], 1.0001, 1e-6);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 0), 0);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 1), -1);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 2), -1);
}

TEST(GeoFuse, ClosestAndLeastPickDifferentTargets)
{
    const GeoDetail target = pointsAndPolygons({ { 0., 0., 0. }, { 0.9, 0., 0. } }, {});
    const GeoDetail source = pointsAndPolygons({ { 0.8, 0., 0. } }, {});

    GeoFuseParams params;
    params.snapDistance = 1.;
    params.useSnappedDestinationAttribute = true;

    GeoDetail least = source;
    params.snapUsing = eGeoFuseUsingLeastTargetPointNumber;
    ASSERT_TRUE(fuse(least, params, &target));
    EXPECT_NEAR(positionOf(least, 0)[0], 0., 1e-6);
    EXPECT_EQ(intAttribute(least, "snapped_to", 0), 0);

    GeoDetail closest = source;
    params.snapUsing = eGeoFuseUsingClosestTargetPoint;
    ASSERT_TRUE(fuse(closest, params, &target));
    EXPECT_NEAR(positionOf(closest, 0)[0], 0.9, 1e-6);
    EXPECT_EQ(intAttribute(closest, "snapped_to", 0), 1);

    EXPECT_EQ(target.pointCount(), 2);
}

TEST(GeoFuse, LeastTargetChainsWithinOneGeometry)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0.6, 0., 0. }, { 1.2, 0., 0. }, { 5., 0., 0. } }, {});

    GeoFuseParams params;
    params.snapDistance = 0.7;
    params.outputPositions = 1;
    GeoDetail least = detail;
    ASSERT_TRUE(fuse(least, params));
    EXPECT_EQ(least.pointCount(), 2);
    EXPECT_EQ(positionOf(least, 0)[0], 0.);
}

TEST(GeoFuse, MatchAttributeKeepsPiecesApart)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } }, {});
    {
        GeoDetailBuilder builder(detail);
        GeoAttributeDesc desc;
        desc.name = "name";
        desc.storage = eGeoStorageString;
        GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
        const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
        a.setString(offsets[0], "a");
        a.setString(offsets[1], "b");
        a.setString(offsets[2], "a");
        detail = builder.finish();
    }

    GeoFuseParams params;
    GeoDetail unmatched = detail;
    ASSERT_TRUE(fuse(unmatched, params));
    EXPECT_EQ(unmatched.pointCount(), 1);

    params.useMatchAttribute = true;
    GeoDetail matched = detail;
    ASSERT_TRUE(fuse(matched, params));
    ASSERT_EQ(matched.pointCount(), 2);
    const GeoAttribute* name = matched.findAttribute(eGeoAttribClassPoint, "name");
    ASSERT_TRUE(name != nullptr);
    const std::vector<std::size_t> offsets = geoLiveOffsets(matched.pointMap());
    EXPECT_EQ(name->getString(offsets[0]), "a");
    EXPECT_EQ(name->getString(offsets[1]), "b");

    params.matchCondition = eGeoFuseMatchUnequal;
    GeoDetail unequal = detail;
    ASSERT_TRUE(fuse(unequal, params));
    EXPECT_EQ(unequal.pointCount(), 1);
}

TEST(GeoFuse, DegenerateTrianglesAreRemoved)
{
    const std::vector<Vec3> points = {
        { 0., 0., 0. },
        { 0., 0., 0. },
        { 1., 0., 0. },
        { 5., 0., 0. },
        { 6., 0., 0. },
        { 6., 1., 0. },
        { 5., 1., 0. },
    };
    GeoDetail detail = pointsAndPolygons(points, { { 0, 1, 2 }, { 3, 4, 5, 6 } });

    GeoFuseParams params;
    GeoDetail removed = detail;
    ASSERT_TRUE(fuse(removed, params));
    EXPECT_EQ(removed.primitiveCount(), 1);
    EXPECT_EQ(removed.pointCount(), 4);

    params.removeDegenerateUnusedPoints = false;
    GeoDetail keptPoints = detail;
    ASSERT_TRUE(fuse(keptPoints, params));
    EXPECT_EQ(keptPoints.primitiveCount(), 1);
    EXPECT_EQ(keptPoints.pointCount(), 6);

    params.removeDegenerate = false;
    GeoDetail kept = detail;
    ASSERT_TRUE(fuse(kept, params));
    EXPECT_EQ(kept.primitiveCount(), 2);
}

TEST(GeoFuse, RepeatedVerticesAreDropped)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 1., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. } }, { { 0, 1, 2, 3 } });

    GeoFuseParams params;
    ASSERT_TRUE(fuse(detail, params));
    EXPECT_EQ(detail.primitiveCount(), 1);
    EXPECT_EQ(detail.vertexCount(), 3);
    EXPECT_EQ(detail.pointCount(), 3);
}

TEST(GeoFuse, KeepFusedPointsLeavesThemUnused)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 1., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. } }, { { 0, 1, 3 }, { 2, 3, 0 } });

    GeoFuseParams params;
    params.keepFusedPoints = true;
    params.useSnappedPointsGroup = true;
    ASSERT_TRUE(fuse(detail, params));
    EXPECT_EQ(detail.pointCount(), 4);
    const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPoint, "snapped_points");
    ASSERT_TRUE(group != nullptr);
    const std::vector<std::size_t> offsets = geoLiveOffsets(detail.pointMap());
    EXPECT_FALSE(group->contains(GeoOffset(offsets[0])));
    EXPECT_TRUE(group->contains(GeoOffset(offsets[1])));
    EXPECT_TRUE(group->contains(GeoOffset(offsets[2])));
    for (const std::vector<GeoOffset>& polygon : polygonPoints(detail)) {
        for (const GeoOffset p : polygon) {
            EXPECT_NE(p, GeoOffset(offsets[2]));
        }
    }
}

TEST(GeoFuse, GridSpacingSnapsToMultiples)
{
    GeoDetail detail = pointsAndPolygons({ { 0.12, 0.01, 0. }, { 0.27, 0., 0. }, { 0.74, 0., 0. }, { 1.31, 0., 0. } }, {});
    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToGrid;
    params.gridSpacing = { 0.5, 0.5, 0.5 };
    params.gridTolerance = 100.;
    ASSERT_TRUE(fuse(detail, params));
    ASSERT_EQ(detail.pointCount(), 3);
    EXPECT_EQ(positionOf(detail, 0), (Vec3 { 0., 0., 0. }));
    EXPECT_EQ(positionOf(detail, 1), (Vec3 { 0.5, 0., 0. }));
    EXPECT_EQ(positionOf(detail, 2), (Vec3 { 1.5, 0., 0. }));
}

TEST(GeoFuse, GridOffsetMovesTheLines)
{
    GeoDetail detail = pointsAndPolygons({ { 0.3, 0., 0. } }, {});
    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToGrid;
    params.gridSpacing = { 0.5, 0.5, 0.5 };
    params.gridOffset = { 0.25, 0., 0. };
    params.gridTolerance = 100.;
    ASSERT_TRUE(fuse(detail, params));
    EXPECT_EQ(positionOf(detail, 0)[0], 0.25);
}

TEST(GeoFuse, GridLinesSpanTheBoundingBox)
{
    GeoDetail lines = pointsAndPolygons({ { 0., 0., 0. }, { 1., 1., 1. }, { 0.3, 0.3, 0.3 } }, {});
    GeoDetail power = lines;
    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToGrid;
    params.gridTolerance = 100.;

    params.gridType = eGeoFuseGridLines;
    params.gridLines = { 3, 3, 3 };
    ASSERT_TRUE(fuse(lines, params));
    ASSERT_EQ(lines.pointCount(), 3);
    EXPECT_EQ(positionOf(lines, 2), (Vec3 { 0.5, 0.5, 0.5 }));

    params.gridType = eGeoFuseGridPowerOf2Lines;
    params.gridPower2 = { 2, 2, 2 };
    ASSERT_TRUE(fuse(power, params));
    ASSERT_EQ(power.pointCount(), 3);
    for (std::size_t a = 0; a < 3; ++a) {
        EXPECT_NEAR(positionOf(power, 2)[a], 1. / 3., 1e-6);
    }
}

TEST(GeoFuse, GridRoundingDownAndUp)
{
    const std::vector<Vec3> points = { { 0.8, 0., 0. }, { -0.2, 0., 0. } };
    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToGrid;
    params.gridSpacing = { 0.5, 0.5, 0.5 };
    params.gridTolerance = 100.;

    GeoDetail down = pointsAndPolygons(points, {});
    params.gridRounding = eGeoFuseGridRoundDown;
    ASSERT_TRUE(fuse(down, params));
    EXPECT_EQ(positionOf(down, 0)[0], 0.5);
    EXPECT_EQ(positionOf(down, 1)[0], -0.5);

    GeoDetail up = pointsAndPolygons(points, {});
    params.gridRounding = eGeoFuseGridRoundUp;
    ASSERT_TRUE(fuse(up, params));
    EXPECT_EQ(positionOf(up, 0)[0], 1.);
    EXPECT_EQ(positionOf(up, 1)[0], 0.);

    GeoDetail nearest = pointsAndPolygons(points, {});
    params.gridRounding = eGeoFuseGridRoundNearest;
    ASSERT_TRUE(fuse(nearest, params));
    EXPECT_EQ(positionOf(nearest, 0)[0], 1.);
    EXPECT_EQ(positionOf(nearest, 1)[0], 0.);
}

TEST(GeoFuse, GridToleranceLeavesFarPointsAlone)
{
    GeoDetail detail = pointsAndPolygons({ { 0.02, 0., 0. }, { 0.4, 0., 0. } }, {});
    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToGrid;
    params.gridSpacing = { 0.5, 0.5, 0.5 };
    params.gridTolerance = 10.;
    ASSERT_TRUE(fuse(detail, params));
    ASSERT_EQ(detail.pointCount(), 2);
    EXPECT_EQ(positionOf(detail, 0)[0], 0.);
    EXPECT_NEAR(positionOf(detail, 1)[0], 0.4, 1e-6);
}

TEST(GeoFuse, SpecifiedPointsFollowTheAttribute)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } }, {});
    {
        GeoDetailBuilder builder(detail);
        GeoAttributeDesc desc;
        desc.name = "snap_to";
        desc.storage = eGeoStorageInt32;
        GeoAttribute& a = builder.addAttribute(eGeoAttribClassPoint, desc);
        const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
        const std::int32_t values[] = { -1, 0, 1, 99 };
        for (std::size_t i = 0; i < 4; ++i) {
            a.set<std::int32_t>(offsets[i], values[i]);
        }
        detail = builder.finish();
    }

    GeoFuseParams params;
    params.snapTo = eGeoFuseSnapToSpecifiedPoints;
    params.fuseSnappedPoints = false;
    GeoDetail moved = detail;
    ASSERT_TRUE(fuse(moved, params));
    EXPECT_EQ(positionOf(moved, 1), (Vec3 { 0., 0., 0. }));
    EXPECT_EQ(positionOf(moved, 2), (Vec3 { 0., 0., 0. }));
    EXPECT_EQ(positionOf(moved, 3), (Vec3 { 3., 0., 0. }));

    params.fuseSnappedPoints = true;
    GeoDetail fused = detail;
    ASSERT_TRUE(fuse(fused, params));
    ASSERT_EQ(fused.pointCount(), 2);
    EXPECT_EQ(positionOf(fused, 1), (Vec3 { 3., 0., 0. }));

    params.targetPointsAttribute = "missing";
    std::string error;
    GeoDetail unchanged = detail;
    EXPECT_FALSE(fuse(unchanged, params, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoFuse, AttributesToSnapAverageAndConcatenate)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0., 0., 0. }, { 5., 0., 0. } }, {});
    {
        GeoDetailBuilder builder(detail);
        GeoAttributeDesc cdDesc;
        cdDesc.name = "Cd";
        cdDesc.storage = eGeoStorageFloat32;
        cdDesc.tupleSize = 3;
        GeoAttribute& cd = builder.addAttribute(eGeoAttribClassPoint, cdDesc);
        GeoAttributeDesc tagDesc;
        tagDesc.name = "tag";
        tagDesc.storage = eGeoStorageFloat32;
        GeoAttribute& tag = builder.addAttribute(eGeoAttribClassPoint, tagDesc);
        const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
        cd.set<float>(offsets[0], 1.f, 0);
        cd.set<float>(offsets[1], 1.f, 1);
        cd.set<float>(offsets[2], 0.25f, 2);
        for (std::size_t i = 0; i < 3; ++i) {
            tag.set<float>(offsets[i], float(i + 1));
        }
        detail = builder.finish();
    }

    GeoFuseParams params;
    GeoFuseAttributeSnap average;
    average.pointAttributes = "Cd";
    params.attributesToSnap.push_back(average);
    GeoFuseAttributeSnap concatenate;
    concatenate.outputValues = 14;
    concatenate.pointAttributes = "tag";
    params.attributesToSnap.push_back(concatenate);
    ASSERT_TRUE(fuse(detail, params));
    ASSERT_EQ(detail.pointCount(), 2);

    const std::vector<std::size_t> offsets = geoLiveOffsets(detail.pointMap());
    const GeoAttribute* cd = detail.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_TRUE(cd != nullptr);
    EXPECT_EQ(cd->get<float>(offsets[0], 0), 0.5f);
    EXPECT_EQ(cd->get<float>(offsets[0], 1), 0.5f);
    EXPECT_EQ(cd->get<float>(offsets[0], 2), 0.f);
    EXPECT_EQ(cd->get<float>(offsets[1], 2), 0.25f);

    const GeoAttribute* tag = detail.findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(tag != nullptr);
    EXPECT_TRUE(tag->isArray());
    std::vector<float> values;
    tag->getArray<float>(offsets[0], values);
    ASSERT_EQ(values.size(), std::size_t(2));
    EXPECT_EQ(values[0], 1.f);
    EXPECT_EQ(values[1], 2.f);
    tag->getArray<float>(offsets[1], values);
    ASSERT_EQ(values.size(), std::size_t(1));
    EXPECT_EQ(values[0], 3.f);
}

TEST(GeoFuse, GroupPropagationIntersectDiffersFromUnion)
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0., 0., 0. }, { 5., 0., 0. } }, {});
    {
        GeoDetailBuilder builder(detail);
        const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
        GeoElementGroup& g = builder.addGroup(eGeoAttribClassPoint, "g");
        g.add(GeoOffset(offsets[1]));
        detail = builder.finish();
    }

    const struct {
        GeoFuseGroupPropagationEnum propagation;
        bool expected;
    } cases[] = {
        { eGeoFuseGroupUnion, true },
        { eGeoFuseGroupLeastPointNumber, false },
        { eGeoFuseGroupGreatestPointNumber, true },
        { eGeoFuseGroupIntersect, false },
        { eGeoFuseGroupMostCommon, true },
    };
    for (const auto& c : cases) {
        GeoFuseParams params;
        GeoFuseGroupSnap entry;
        entry.propagation = c.propagation;
        entry.pointGroupNames = "g";
        params.groupsToSnap.push_back(entry);
        GeoDetail result = detail;
        ASSERT_TRUE(fuse(result, params));
        ASSERT_EQ(result.pointCount(), 2);
        const GeoElementGroup* group = result.findGroup(eGeoAttribClassPoint, "g");
        ASSERT_TRUE(group != nullptr);
        const std::vector<std::size_t> offsets = geoLiveOffsets(result.pointMap());
        EXPECT_EQ(group->contains(GeoOffset(offsets[0])), c.expected) << int(c.propagation);
        EXPECT_FALSE(group->contains(GeoOffset(offsets[1])));
    }
}

namespace {
GeoDetail
taggedPair()
{
    GeoDetail detail = pointsAndPolygons({ { 0., 0., 0. }, { 0.0005, 0., 0. } }, {});
    GeoDetailBuilder builder(detail);
    GeoAttributeDesc tagDesc;
    tagDesc.name = "tag";
    tagDesc.storage = eGeoStorageFloat32;
    GeoAttribute& tag = builder.addAttribute(eGeoAttribClassPoint, tagDesc);
    const std::vector<std::size_t> offsets = geoLiveOffsets(builder.detail().pointMap());
    tag.set<float>(offsets[0], 1.f);
    tag.set<float>(offsets[1], 3.f);
    builder.addGroup(eGeoAttribClassPoint, "g").add(GeoOffset(offsets[1]));

    return builder.finish();
}

GeoFuseParams
snapSecondOntoFirst(bool modifyTarget)
{
    GeoFuseParams params;
    params.group = "1";
    params.useTargetGroup = true;
    params.targetGroup = "0";
    params.modifyTarget = modifyTarget;
    params.fuseSnappedPoints = false;
    GeoFuseAttributeSnap average;
    average.pointAttributes = "tag";
    params.attributesToSnap.push_back(average);
    GeoFuseGroupSnap groups;
    groups.propagation = eGeoFuseGroupUnion;
    groups.pointGroupNames = "g";
    params.groupsToSnap.push_back(groups);

    return params;
}

float
tagOf(const GeoDetail& detail,
      std::size_t number)
{
    const GeoAttribute* tag = detail.findAttribute(eGeoAttribClassPoint, "tag");
    EXPECT_TRUE(tag != nullptr);

    return tag ? tag->get<float>(geoLiveOffsets(detail.pointMap())[number]) : -1.f;
}

bool
inGroupG(const GeoDetail& detail,
         std::size_t number)
{
    const GeoElementGroup* g = detail.findGroup(eGeoAttribClassPoint, "g");
    EXPECT_TRUE(g != nullptr);

    return g && g->contains(GeoOffset(geoLiveOffsets(detail.pointMap())[number]));
}
} // anonymous namespace

TEST(GeoFuse, ModifyTargetOffLeavesTheTargetsAttributesAndGroups)
{
    GeoDetail detail = taggedPair();
    ASSERT_TRUE(fuse(detail, snapSecondOntoFirst(false)));
    ASSERT_EQ(detail.pointCount(), 2);
    EXPECT_EQ(positionOf(detail, 0)[0], 0.);
    EXPECT_EQ(tagOf(detail, 0), 1.f);
    EXPECT_EQ(tagOf(detail, 1), 2.f);
    EXPECT_FALSE(inGroupG(detail, 0));
    EXPECT_TRUE(inGroupG(detail, 1));
}

TEST(GeoFuse, ModifyTargetOnGivesTheTargetTheSnappedValues)
{
    GeoDetail detail = taggedPair();
    ASSERT_TRUE(fuse(detail, snapSecondOntoFirst(true)));
    ASSERT_EQ(detail.pointCount(), 2);
    EXPECT_EQ(tagOf(detail, 0), 2.f);
    EXPECT_EQ(tagOf(detail, 1), 2.f);
    EXPECT_TRUE(inGroupG(detail, 0));
    EXPECT_TRUE(inGroupG(detail, 1));
}

TEST(GeoFuse, ModifyTargetIsIgnoredWithATargetGeometry)
{
    const GeoDetail target = pointsAndPolygons({ { 0., 0., 0. } }, {});
    const GeoDetail source = pointsAndPolygons({ { 0.0005, 0., 0. }, { 5., 0., 0. } }, {});
    GeoFuseParams off;
    off.useSnappedDestinationAttribute = true;
    GeoFuseParams on = off;
    on.modifyTarget = true;
    GeoDetail withOff = source;
    GeoDetail withOn = source;
    ASSERT_TRUE(fuse(withOff, off, &target));
    ASSERT_TRUE(fuse(withOn, on, &target));
    ASSERT_EQ(withOff.pointCount(), withOn.pointCount());
    for (std::size_t i = 0; i < std::size_t(withOff.pointCount()); ++i) {
        EXPECT_EQ(positionOf(withOff, i), positionOf(withOn, i)) << i;
        EXPECT_EQ(intAttribute(withOff, "snapped_to", i), intAttribute(withOn, "snapped_to", i)) << i;
    }
    EXPECT_EQ(positionOf(withOn, 0)[0], 0.);
    EXPECT_EQ(intAttribute(withOn, "snapped_to", 0), 0);
    EXPECT_EQ(target.pointCount(), 1);
    EXPECT_EQ(positionOf(target, 0)[0], 0.);
}

TEST(GeoFuse, TombstonedPointsKeepDenseNumbers)
{
    GeoDetail detail = pointsAndPolygons({ { 9., 0., 0. }, { 0., 0., 0. }, { 5., 0., 0. }, { 0., 0., 0. } }, {});
    {
        GeoDetailBuilder builder(detail);
        const GeoOffset first = GeoOffset(geoLiveOffsets(builder.detail().pointMap())[0]);
        builder.deletePoints(std::span<const GeoOffset>(&first, 1));
        detail = builder.finish();
    }
    ASSERT_GT(detail.pointMap().tombstoneCount(), GeoOffset(0));
    ASSERT_EQ(detail.pointCount(), 3);

    GeoFuseParams params;
    params.fuseSnappedPoints = false;
    params.useSnappedDestinationAttribute = true;
    ASSERT_TRUE(fuse(detail, params));
    ASSERT_EQ(detail.pointCount(), 3);
    EXPECT_EQ(positionOf(detail, 1)[0], 5.);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 0), 0);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 1), -1);
    EXPECT_EQ(intAttribute(detail, "snapped_to", 2), 0);
}

TEST(GeoFuse, MillionPointCloudIsThreadCountIndependent)
{
    const int side = 100;
    std::vector<Vec3> points;
    points.reserve(std::size_t(side) * side * side);
    std::uint32_t state = 12345u;
    const auto jitter = [&state]() {
        state = state * 1664525u + 1013904223u;
        return (double(state >> 8) / double(1u << 24) - 0.5) * 0.008;
    };
    for (int z = 0; z < side; ++z) {
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                points.push_back({ x * 0.01 + jitter(), y * 0.01 + jitter(), z * 0.01 + jitter() });
            }
        }
    }
    const GeoDetail input = pointsAndPolygons(points, {});

    GeoFuseParams params;
    params.snapDistance = 0.003;
    params.useSnappedPointsGroup = true;
    params.useSnappedDestinationAttribute = true;

    GeoDetail serial = input;
    {
        AppTLS::ThreadBudgetScope budget(1);
        ASSERT_TRUE(fuse(serial, params));
    }
    GeoDetail parallel = input;
    {
        AppTLS::ThreadBudgetScope budget(8);
        ASSERT_TRUE(fuse(parallel, params));
    }

    EXPECT_LT(serial.pointCount(), input.pointCount());
    EXPECT_EQ(serial.pointCount(), parallel.pointCount());
    EXPECT_EQ(serial.contentHash(), parallel.contentHash());
}

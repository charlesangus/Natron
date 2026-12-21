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
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribCreate.h"
#include "Engine/Nodes/Geometry/GeoDelete.h"
#include "Engine/Nodes/Geometry/GeoPeak.h"
#include "Engine/Nodes/Geometry/GeoPolyExtrude.h"
#include "Engine/Nodes/Geometry/GeoPolyReduce.h"
#include "Engine/Nodes/Geometry/GeoRemesh.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"

NATRON_NAMESPACE_USING

namespace {

/**
 * Two quads side by side and a loose point:
 *
 *   3 --- 4 --- 5
 *   | q0  | q1  |      6 (loose)
 *   0 --- 1 --- 2
 *
 * Point groups "left" = 0 1 3 4 and "corner" = 0, primitive group "right" = q1.
 **/
GeoDetail
twoQuads()
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(7);
    const double xy[7][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 5, 5 } };
    for (GeoOffset i = 0; i < 7; ++i) {
        builder.setPointPosition(first + i, xy[i][0], xy[i][1], 0.);
    }
    const std::array<GeoOffset, 4> left = { 0, 1, 4, 3 };
    const std::array<GeoOffset, 4> right = { 1, 2, 5, 4 };
    builder.appendPrimitive(eGeoPrimitivePolygon, left);
    const GeoOffset q1 = builder.appendPrimitive(eGeoPrimitivePolygon, right);
    GeoElementGroup& leftPoints = builder.addGroup(eGeoAttribClassPoint, "left");
    for (GeoOffset p : { 0, 1, 3, 4 }) {
        leftPoints.add(p);
    }
    builder.addGroup(eGeoAttribClassPoint, "corner").add(GeoOffset(0));
    builder.addGroup(eGeoAttribClassPrimitive, "right").add(q1);

    return builder.finish();
}

/** The same two quads without the loose point, with point group "middle" = 1 4 on their shared edge. */
GeoDetail
twoJoinedQuads()
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(6);
    const double xy[6][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } };
    for (GeoOffset i = 0; i < 6; ++i) {
        builder.setPointPosition(first + i, xy[i][0], xy[i][1], 0.);
    }
    const std::array<GeoOffset, 4> left = { 0, 1, 4, 3 };
    const std::array<GeoOffset, 4> right = { 1, 2, 5, 4 };
    builder.appendPrimitive(eGeoPrimitivePolygon, left);
    builder.appendPrimitive(eGeoPrimitivePolygon, right);
    GeoElementGroup& middle = builder.addGroup(eGeoAttribClassPoint, "middle");
    middle.add(GeoOffset(1));
    middle.add(GeoOffset(4));

    return builder.finish();
}

// The live point positions in index order, and the live primitive count.
struct GeometryShape {
    std::vector<std::array<double, 3>> points;
    GeoIndex primitives = 0;
};

GeometryShape
shapeOf(const GeoDetail& detail)
{
    GeometryShape out;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        out.points.push_back(detail.pointPosition(p));
    });
    out.primitives = detail.primitiveCount();

    return out;
}

void
expectSameShape(const GeometryShape& a,
                const GeometryShape& b)
{
    ASSERT_EQ(a.points.size(), b.points.size());
    EXPECT_EQ(a.primitives, b.primitives);
    for (std::size_t i = 0; i < a.points.size(); ++i) {
        for (std::size_t k = 0; k < 3; ++k) {
            EXPECT_EQ(a.points[i][k], b.points[i][k]) << "point " << i;
        }
    }
}

std::vector<GeoOffset>
movedPoints(const GeoDetail& before,
            const GeoDetail& after)
{
    std::vector<GeoOffset> moved;
    before.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::array<double, 3> a = before.pointPosition(p);
        const std::array<double, 3> b = after.pointPosition(p);
        if (std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 1e-9) {
            moved.push_back(p);
        }
    });

    return moved;
}

enum GroupProbeEnum {
    eGroupProbeTransform,
    eGroupProbeAttribCreate,
    eGroupProbePeak,
    eGroupProbeDelete,
    eGroupProbePyroSource,
};

// What the node changed: moved or written points, deleted primitives for GeoDelete, or the points
// PyroSource keeps.
bool
runProbe(GroupProbeEnum probe,
         const GeoDetail& source,
         const std::string& group,
         std::vector<GeoOffset>* affected,
         std::string* error)
{
    // PyroSource builds its output from nothing; the others edit a copy of their input.
    GeoDetailBuilder builder = probe == eGroupProbePyroSource ? GeoDetailBuilder() : GeoDetailBuilder(source);
    bool ok = false;
    switch (probe) {
    case eGroupProbeTransform: {
        GeoTransformParams params;
        params.group = group;
        params.translate = { 0., 0., 1. };
        ok = GeoTransform::apply(builder, params, error);
        break;
    }
    case eGroupProbeAttribCreate: {
        GeoAttribCreateParams params;
        params.group = group;
        GeoAttribCreateEntry entry;
        entry.name = "probe";
        entry.cls = eGeoAttribCreateClassPoint;
        entry.type = eGeoAttribCreateTypeFloat;
        entry.size = 1;
        entry.value = { 1., 0., 0., 0. };
        params.entries.push_back(entry);
        std::vector<std::string> warnings;
        ok = GeoAttribCreate::createAttributes(builder, params, error, &warnings);
        break;
    }
    case eGroupProbePeak: {
        GeoPeakParams params;
        params.group = group;
        params.distance = 0.5;
        ok = GeoPeak::peak(builder, params, error);
        break;
    }
    case eGroupProbeDelete: {
        GeoDeleteParams params;
        params.group = group;
        ok = GeoDelete::deleteElements(builder, params, error);
        break;
    }
    case eGroupProbePyroSource: {
        PyroSourceParams params;
        params.group = group;
        params.mode = ePyroSourceModeKeepInput;
        ok = pyroSourceGeometry(source, nullptr, params, builder, nullptr, error);
        break;
    }
    }
    if (!ok) {
        return false;
    }
    const GeoDetail out = builder.finish();
    affected->clear();
    switch (probe) {
    case eGroupProbeTransform:
    case eGroupProbePeak:
        *affected = movedPoints(source, out);
        break;
    case eGroupProbeAttribCreate: {
        const GeoAttribute* written = out.findAttribute(eGeoAttribClassPoint, "probe");
        if (!written) {
            *error = "no probe attribute";

            return false;
        }
        out.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
            if (written->get<float>(std::size_t(p)) == 1.f) {
                affected->push_back(p);
            }
        });
        break;
    }
    case eGroupProbeDelete:
        source.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            bool alive = false;
            out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset kept) {
                alive = alive || kept == prim;
            });
            if (!alive) {
                affected->push_back(prim);
            }
        });
        break;
    case eGroupProbePyroSource:
        source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
            bool kept = false;
            out.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset o) {
                kept = kept || out.pointPosition(o) == source.pointPosition(p);
            });
            if (kept) {
                affected->push_back(p);
            }
        });
        break;
    }

    return true;
}

struct GroupCase {
    const char* node;
    GroupProbeEnum probe;
    const char* group;
    std::vector<GeoOffset> affected;
};

void
PrintTo(const GroupCase& c,
        std::ostream* os)
{
    *os << c.node << " with group \"" << c.group << "\"";
}

const std::vector<GeoOffset> kEveryPoint = { 0, 1, 2, 3, 4, 5, 6 };
const std::vector<GeoOffset> kQuadPoints = { 0, 1, 2, 3, 4, 5 };
const std::vector<GeoOffset> kLeftPoints = { 0, 1, 3, 4 };
const std::vector<GeoOffset> kRightPoints = { 1, 2, 4, 5 };
const std::vector<GeoOffset> kNone = {};

// Blank selects everything, a point group its points, a primitive group (converted for the
// points-only Peak) the points of its primitives, and an unknown name nothing.
const std::vector<GroupCase> kGroupCases = {
    { "GeoTransform", eGroupProbeTransform, "", kEveryPoint },
    { "GeoTransform", eGroupProbeTransform, "left", kLeftPoints },
    { "GeoTransform", eGroupProbeTransform, "corner", { 0 } },
    { "GeoTransform", eGroupProbeTransform, "right", kRightPoints },
    { "GeoTransform", eGroupProbeTransform, "nowhere", kNone },
    { "GeoAttribCreate", eGroupProbeAttribCreate, "", kEveryPoint },
    { "GeoAttribCreate", eGroupProbeAttribCreate, "left", kLeftPoints },
    { "GeoAttribCreate", eGroupProbeAttribCreate, "corner", { 0 } },
    { "GeoAttribCreate", eGroupProbeAttribCreate, "right", kRightPoints },
    { "GeoAttribCreate", eGroupProbeAttribCreate, "nowhere", kNone },
    // The loose point has no normal to move along.
    { "GeoPeak", eGroupProbePeak, "", kQuadPoints },
    { "GeoPeak", eGroupProbePeak, "left", kLeftPoints },
    { "GeoPeak", eGroupProbePeak, "corner", { 0 } },
    { "GeoPeak", eGroupProbePeak, "right", kRightPoints },
    { "GeoPeak", eGroupProbePeak, "nowhere", kNone },
    // Deleting a point deletes every primitive using it.
    { "GeoDelete", eGroupProbeDelete, "", { 0, 1 } },
    { "GeoDelete", eGroupProbeDelete, "left", { 0, 1 } },
    { "GeoDelete", eGroupProbeDelete, "corner", { 0 } },
    { "GeoDelete", eGroupProbeDelete, "right", { 1 } },
    { "GeoDelete", eGroupProbeDelete, "nowhere", kNone },
    { "PyroSource", eGroupProbePyroSource, "", kEveryPoint },
    { "PyroSource", eGroupProbePyroSource, "left", kLeftPoints },
    { "PyroSource", eGroupProbePyroSource, "corner", { 0 } },
    { "PyroSource", eGroupProbePyroSource, "right", kRightPoints },
    { "PyroSource", eGroupProbePyroSource, "nowhere", kNone },
};

class GeoGroupNodesTest
    : public ::testing::TestWithParam<GroupCase> {
};

} // anonymous namespace

TEST_P(GeoGroupNodesTest, TheGroupSelectsTheSameElementsInEveryNode)
{
    const GroupCase& c = GetParam();
    const GeoDetail source = twoQuads();
    std::vector<GeoOffset> affected;
    std::string error;
    ASSERT_TRUE(runProbe(c.probe, source, c.group, &affected, &error)) << error;
    EXPECT_EQ(c.affected, affected);
}

INSTANTIATE_TEST_CASE_P(SharedGroupCases, GeoGroupNodesTest, ::testing::ValuesIn(kGroupCases));

namespace {

enum SecondaryGroupEnum {
    eSecondaryRemeshHardPoints,
    eSecondaryRemeshHardEdges,
    eSecondaryPolyReduceLockPoints,
    eSecondaryPolyReduceLockEdges,
    eSecondaryPolyExtrudeSplit,
};

bool
runSecondary(SecondaryGroupEnum which,
             const std::string& group,
             GeometryShape* shape,
             std::string* error)
{
    GeoDetailBuilder builder(twoJoinedQuads());
    std::string info;
    bool ok = false;
    switch (which) {
    case eSecondaryRemeshHardPoints:
    case eSecondaryRemeshHardEdges: {
        GeoRemeshParams params;
        (which == eSecondaryRemeshHardPoints ? params.hardPointsGroup : params.hardEdgesGroup) = group;
        params.targetSize = 0.5;
        ok = geoRemesh(builder, nullptr, params, error, &info);
        break;
    }
    case eSecondaryPolyReduceLockPoints:
    case eSecondaryPolyReduceLockEdges: {
        GeoPolyReduceParams params;
        (which == eSecondaryPolyReduceLockPoints ? params.lockPoints : params.lockEdges) = group;
        ok = geoPolyReduce(builder, params, error, &info);
        break;
    }
    case eSecondaryPolyExtrudeSplit: {
        GeoPolyExtrudeParams params;
        params.divideInto = eGeoExtrudeDivideConnectedComponents;
        params.useSplitGroup = true;
        params.splitGroup = group;
        params.distance = 1.;
        std::vector<std::string> warnings;
        ok = GeoPolyExtrude::extrude(builder, nullptr, params, error, &warnings);
        break;
    }
    }
    if (!ok) {
        return false;
    }
    *shape = shapeOf(builder.finish());

    return true;
}

class GeoSecondaryGroupTest
    : public ::testing::TestWithParam<SecondaryGroupEnum> {
};

} // anonymous namespace

TEST_P(GeoSecondaryGroupTest, BlankSelectsNothingLikeAnUnknownName)
{
    GeometryShape blank;
    GeometryShape unknown;
    std::string error;
    ASSERT_TRUE(runSecondary(GetParam(), "", &blank, &error)) << error;
    ASSERT_TRUE(runSecondary(GetParam(), "nowhere", &unknown, &error)) << error;
    expectSameShape(blank, unknown);
}

INSTANTIATE_TEST_CASE_P(SecondaryGroups, GeoSecondaryGroupTest,
                        ::testing::Values(eSecondaryRemeshHardPoints, eSecondaryRemeshHardEdges, eSecondaryPolyReduceLockPoints,
                                          eSecondaryPolyReduceLockEdges, eSecondaryPolyExtrudeSplit));

TEST(GeoSecondaryGroup, PolyExtrudeSplitGroupConvertsAPointGroupToItsEdges)
{
    GeometryShape unsplit;
    GeometryShape byPath;
    GeometryShape byPoints;
    std::string error;
    ASSERT_TRUE(runSecondary(eSecondaryPolyExtrudeSplit, "", &unsplit, &error)) << error;
    ASSERT_TRUE(runSecondary(eSecondaryPolyExtrudeSplit, "p1-4", &byPath, &error)) << error;
    ASSERT_TRUE(runSecondary(eSecondaryPolyExtrudeSplit, "middle", &byPoints, &error)) << error;
    // Split apart, each quad gets its own walls along the shared edge.
    EXPECT_GT(byPath.primitives, unsplit.primitives);
    expectSameShape(byPath, byPoints);
}

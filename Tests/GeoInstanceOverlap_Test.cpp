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
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoInstanceOverlap.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(GeoInstanceOverlap::kNodeSpec.outputKind == eDataKindGeometry, "GeoInstanceOverlap produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
length(const Vec3& v)
{
    return std::sqrt(dot(v, v));
}

// Appends a box of six quads from lo to hi.
void
appendBox(GeoDetailBuilder& b,
          const Vec3& lo,
          const Vec3& hi)
{
    const GeoOffset first = b.appendPoints(8);
    for (int i = 0; i < 8; ++i) {
        b.setPointPosition(first + i, (i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]);
    }
    const int faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    std::vector<std::int32_t> counts(6, 4);
    std::vector<GeoOffset> corners;
    for (const auto& face : faces) {
        for (int k = 0; k < 4; ++k) {
            corners.push_back(first + face[k]);
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
}

GeoDetailConstPtr
box(const Vec3& lo,
    const Vec3& hi)
{
    GeoDetailBuilder b;
    appendBox(b, lo, hi);

    return std::make_shared<const GeoDetail>(b.finish());
}

const Vec3 kBoxALo { -0.5, -0.5, -0.5 };
const Vec3 kBoxAHi { 0.5, 0.5, 0.5 };
const Vec3 kBoxBLo { -0.25, -0.25, -1. };
const Vec3 kBoxBHi { 0.25, 0.25, 1. };

// Both boxes in one detail, their primitives tagged variant 0 and 1, for GeoCopyToPoints' pieces.
GeoDetailConstPtr
bothBoxes()
{
    GeoDetailBuilder b;
    appendBox(b, kBoxALo, kBoxAHi);
    appendBox(b, kBoxBLo, kBoxBHi);
    GeoAttribute& variant = b.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "variant", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    for (GeoOffset p = 0; p < 12; ++p) {
        const std::int32_t value = p < 6 ? 0 : 1;
        variant.setTuple<std::int32_t>((std::size_t)p, std::span<const std::int32_t>(&value, 1));
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

GeoDetail
plane(double size)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, size, 0., 0.);
    b.setPointPosition(first + 2, size, size, 0.);
    b.setPointPosition(first + 3, 0., size, 0.);
    const std::int32_t count = 4;
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitives(eGeoPrimitivePolygon, std::span<const std::int32_t>(&count, 1), corners);

    return b.finish();
}

// A 10 x 10 square in x and y, rising 5 in z along y.
GeoDetail
ramp()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 10., 0., 0.);
    b.setPointPosition(first + 2, 10., 10., 5.);
    b.setPointPosition(first + 3, 0., 10., 5.);
    const std::int32_t count = 4;
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitives(eGeoPrimitivePolygon, std::span<const std::int32_t>(&count, 1), corners);

    return b.finish();
}

// Points scattered over a surface with a random pscale, orient and variant 0 or 1.
GeoDetail
scatteredPoints(const GeoDetail& surface,
                int count = 1000)
{
    GeoScatterParams params;
    params.count = count;
    params.seed = 7;
    GeoDetailBuilder scattered;
    std::string error;
    EXPECT_TRUE(scatterGeometry(surface, params, scattered, &error)) << error;

    scattered.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "pscale", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    scattered.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "orient", eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion, false });
    scattered.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "variant", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    GeoAttribute& pscale = *scattered.attributeForWriting(eGeoAttribClassPoint, "pscale");
    GeoAttribute& orient = *scattered.attributeForWriting(eGeoAttribClassPoint, "orient");
    GeoAttribute& variant = *scattered.attributeForWriting(eGeoAttribClassPoint, "variant");
    std::mt19937 random(11);
    std::uniform_real_distribution<float> size(0.2f, 0.8f);
    std::normal_distribution<float> gauss(0.f, 1.f);
    std::vector<GeoOffset> points;
    scattered.detail().pointMap().forEachLive([&points](GeoIndex, GeoOffset point) {
        points.push_back(point);
    });
    for (std::size_t i = 0; i < points.size(); ++i) {
        const std::size_t offset = (std::size_t)points[i];
        const float s = size(random);
        const float q[4] = { gauss(random), gauss(random), gauss(random), gauss(random) };
        const std::int32_t v = (std::int32_t)(i % 2);
        pscale.setTuple<float>(offset, std::span<const float>(&s, 1));
        orient.setTuple<float>(offset, std::span<const float>(q, 4));
        variant.setTuple<std::int32_t>(offset, std::span<const std::int32_t>(&v, 1));
    }

    return scattered.finish();
}

// One copied box: its corners, face normals and edge directions.
struct CopiedBox {
    std::vector<Vec3> corners;
    std::vector<Vec3> axes;
    std::vector<Vec3> edges;
    Vec3 lo { 0., 0., 0. };
    Vec3 hi { 0., 0., 0. };
};

void
addDirection(std::vector<Vec3>& directions,
             const Vec3& d)
{
    const double l = length(d);
    if (!(l > 1e-12)) {
        return;
    }
    const Vec3 u { d[0] / l, d[1] / l, d[2] / l };
    for (const Vec3& e : directions) {
        if (length(cross(e, u)) < 1e-6) {
            return;
        }
    }
    directions.push_back(u);
}

// Every six consecutive quads of a GeoCopyToPoints of boxes are one copy.
std::vector<CopiedBox>
copiedBoxes(const GeoDetail& copies)
{
    std::vector<GeoOffset> primitives;
    copies.primitiveMap().forEachLive([&primitives](GeoIndex, GeoOffset primitive) {
        primitives.push_back(primitive);
    });
    EXPECT_EQ(0u, primitives.size() % 6);
    std::vector<CopiedBox> boxes(primitives.size() / 6);
    for (std::size_t c = 0; c < boxes.size(); ++c) {
        CopiedBox& b = boxes[c];
        for (std::size_t f = 0; f < 6; ++f) {
            const GeoVertexRange range = copies.primitiveVertices(primitives[c * 6 + f]);
            EXPECT_EQ(4, range.count);
            std::array<Vec3, 4> quad;
            for (GeoOffset k = 0; k < 4; ++k) {
                quad[(std::size_t)k] = copies.pointPosition(copies.vertexPoint(range.start + k));
                b.corners.push_back(quad[(std::size_t)k]);
            }
            addDirection(b.edges, sub(quad[1], quad[0]));
            addDirection(b.edges, sub(quad[2], quad[1]));
            addDirection(b.axes, cross(sub(quad[1], quad[0]), sub(quad[2], quad[1])));
        }
        b.lo = b.hi = b.corners.front();
        for (const Vec3& p : b.corners) {
            for (int a = 0; a < 3; ++a) {
                b.lo[a] = std::min(b.lo[a], p[a]);
                b.hi[a] = std::max(b.hi[a], p[a]);
            }
        }
    }

    return boxes;
}

// Separating axis test over both boxes' face normals and every pair of their edges.
bool
intersect(const CopiedBox& a,
          const CopiedBox& b,
          double tolerance)
{
    for (int k = 0; k < 3; ++k) {
        if ((a.hi[k] < b.lo[k] + tolerance) || (b.hi[k] < a.lo[k] + tolerance)) {
            return false;
        }
    }
    std::vector<Vec3> axes = a.axes;
    axes.insert(axes.end(), b.axes.begin(), b.axes.end());
    for (const Vec3& ea : a.edges) {
        for (const Vec3& eb : b.edges) {
            const Vec3 c = cross(ea, eb);
            if (length(c) > 1e-9) {
                axes.push_back(c);
            }
        }
    }
    for (const Vec3& axis : axes) {
        const double l = length(axis);
        double aMin = 1e300, aMax = -1e300, bMin = 1e300, bMax = -1e300;
        for (const Vec3& p : a.corners) {
            const double t = dot(p, axis) / l;
            aMin = std::min(aMin, t);
            aMax = std::max(aMax, t);
        }
        for (const Vec3& p : b.corners) {
            const double t = dot(p, axis) / l;
            bMin = std::min(bMin, t);
            bMax = std::max(bMax, t);
        }
        if ((aMax < bMin + tolerance) || (bMax < aMin + tolerance)) {
            return false;
        }
    }

    return true;
}

std::vector<GeoDetailConstPtr>
twoBoxPrototypes()
{
    return { box(kBoxALo, kBoxAHi), box(kBoxBLo, kBoxBHi) };
}

GeoDetail
copyBoxes(const GeoDetail& points)
{
    GeoCopyToPointsParams params;
    params.usePieceAttribute = true;
    params.pieceAttribute = "variant";
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(copyGeometryToPoints(bothBoxes(), points, params, out, &error)) << error;

    return out.finish();
}

std::size_t
intersectingPairs(const std::vector<CopiedBox>& boxes)
{
    std::size_t pairs = 0;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        for (std::size_t j = i + 1; j < boxes.size(); ++j) {
            if (intersect(boxes[i], boxes[j], 1e-5)) {
                ++pairs;
            }
        }
    }

    return pairs;
}

std::vector<Vec3>
positionsOf(const GeoDetail& detail)
{
    std::vector<Vec3> positions;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        positions.push_back(detail.pointPosition(point));
    });

    return positions;
}
} // anonymous namespace

TEST(GeoInstanceOverlap, RemoveLeavesNoIntersectingCopies)
{
    const GeoDetail surface = plane(10.);
    const GeoDetail scattered = scatteredPoints(surface);
    ASSERT_EQ(1000, scattered.pointCount());
    const std::vector<CopiedBox> before = copiedBoxes(copyBoxes(scattered));
    ASSERT_EQ(1000u, before.size());
    EXPECT_GT(intersectingPairs(before), 100u);

    GeoDetailBuilder points { GeoDetail(scattered) };
    GeoInstanceOverlapParams params;
    params.priority = InstanceOverlap::Priority::Descending;
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    ASSERT_TRUE(removeGeoInstanceOverlaps(points, prototypes, nullptr, params, &report, &error)) << error;
    const GeoDetail kept = points.finish();

    EXPECT_GT(report.removed, 0u);
    EXPECT_EQ(0u, report.unmatched);
    EXPECT_EQ((GeoIndex)(1000 - report.removed), kept.pointCount());
    EXPECT_GT(kept.pointCount(), 50);
    const std::vector<CopiedBox> after = copiedBoxes(copyBoxes(kept));
    ASSERT_EQ((std::size_t)kept.pointCount(), after.size());
    EXPECT_EQ(0u, intersectingPairs(after));
}

TEST(GeoInstanceOverlap, OutputGroupKeepsEveryPoint)
{
    const GeoDetail surface = plane(10.);
    const GeoDetail scattered = scatteredPoints(surface);
    GeoDetailBuilder points { GeoDetail(scattered) };
    GeoInstanceOverlapParams params;
    params.outputGroup = "overlapping";
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    ASSERT_TRUE(removeGeoInstanceOverlaps(points, prototypes, nullptr, params, &report, &error)) << error;
    const GeoDetail result = points.finish();

    EXPECT_EQ(scattered.pointCount(), result.pointCount());
    const GeoElementGroup* group = result.findGroup(eGeoAttribClassPoint, "overlapping");
    ASSERT_NE(nullptr, group);
    std::size_t members = 0;
    result.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        members += group->contains(point) ? 1 : 0;
    });
    EXPECT_GT(report.removed, 0u);
    EXPECT_EQ(report.removed, members);
}

// 100 copies cover about a third of the 10 x 10 surface, so pushing has the room to part most pairs.
TEST(GeoInstanceOverlap, PushKeepsPointsOnTheSurface)
{
    const GeoDetail surface = plane(10.);
    const GeoDetail scattered = scatteredPoints(surface, 100);
    GeoDetailBuilder points { GeoDetail(scattered) };
    GeoInstanceOverlapParams params;
    params.mode = InstanceOverlap::Mode::Push;
    params.iterations = 20;
    params.leftoverAction = InstanceOverlap::LeftoverAction::Keep;
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    ASSERT_TRUE(removeGeoInstanceOverlaps(points, prototypes, &surface, params, &report, &error)) << error;
    const GeoDetail result = points.finish();

    EXPECT_GT(report.moved, 0u);
    EXPECT_EQ(0u, report.removed);
    EXPECT_EQ(scattered.pointCount(), result.pointCount());
    const std::size_t before = intersectingPairs(copiedBoxes(copyBoxes(scattered)));
    const std::size_t after = intersectingPairs(copiedBoxes(copyBoxes(result)));
    EXPECT_GT(before, 10u);
    EXPECT_LT(after * 2, before);
    if (after > 0) {
        EXPECT_GT(report.leftovers, 0u);
    }
    result.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const Vec3 p = result.pointPosition(point);
        EXPECT_NEAR(0., p[2], 1e-5);
        EXPECT_GE(p[0], -1e-5);
        EXPECT_LE(p[0], 10. + 1e-5);
        EXPECT_GE(p[1], -1e-5);
        EXPECT_LE(p[1], 10. + 1e-5);
    });
}

TEST(GeoInstanceOverlap, PushKeepsPointsOnASlope)
{
    const GeoDetail surface = ramp();
    const GeoDetail scattered = scatteredPoints(surface, 100);
    GeoDetailBuilder points { GeoDetail(scattered) };
    GeoInstanceOverlapParams params;
    params.mode = InstanceOverlap::Mode::Push;
    params.iterations = 20;
    params.leftoverAction = InstanceOverlap::LeftoverAction::Keep;
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    ASSERT_TRUE(removeGeoInstanceOverlaps(points, prototypes, &surface, params, &report, &error)) << error;
    const GeoDetail result = points.finish();

    EXPECT_GT(report.moved, 0u);
    EXPECT_EQ(0u, report.removed);
    EXPECT_EQ(scattered.pointCount(), result.pointCount());
    const std::size_t before = intersectingPairs(copiedBoxes(copyBoxes(scattered)));
    const std::size_t after = intersectingPairs(copiedBoxes(copyBoxes(result)));
    EXPECT_GT(before, 10u);
    EXPECT_LT(after * 2, before);
    // The ramp is the plane 2 z = y.
    result.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const Vec3 p = result.pointPosition(point);
        EXPECT_NEAR(0., (2. * p[2] - p[1]) / std::sqrt(5.), 1e-5);
        EXPECT_GE(p[0], -1e-5);
        EXPECT_LE(p[0], 10. + 1e-5);
        EXPECT_GE(p[1], -1e-5);
        EXPECT_LE(p[1], 10. + 1e-5);
    });
}

TEST(GeoInstanceOverlap, PushThenRemoveLeavesNoIntersectingCopies)
{
    const GeoDetail surface = plane(10.);
    const GeoDetail scattered = scatteredPoints(surface);
    GeoDetailBuilder points { GeoDetail(scattered) };
    GeoInstanceOverlapParams params;
    params.mode = InstanceOverlap::Mode::Push;
    params.iterations = 5;
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    ASSERT_TRUE(removeGeoInstanceOverlaps(points, prototypes, &surface, params, &report, &error)) << error;
    const GeoDetail result = points.finish();

    EXPECT_GT(report.moved, 0u);
    EXPECT_LE(report.removed, report.leftovers);
    EXPECT_EQ((GeoIndex)(scattered.pointCount() - (GeoIndex)report.removed), result.pointCount());
    const std::vector<CopiedBox> after = copiedBoxes(copyBoxes(result));
    ASSERT_EQ((std::size_t)result.pointCount(), after.size());
    EXPECT_EQ(0u, intersectingPairs(after));
}

TEST(GeoInstanceOverlap, AttributePriorityNeedsTheAttribute)
{
    const GeoDetail surface = plane(10.);
    GeoDetailBuilder points { GeoDetail(scatteredPoints(surface)) };
    GeoInstanceOverlapParams params;
    params.priority = InstanceOverlap::Priority::Ascending;
    params.priorityAttribute = "missing";
    std::string error;
    const std::vector<GeoDetailConstPtr> prototypes = twoBoxPrototypes();
    EXPECT_FALSE(removeGeoInstanceOverlaps(points, prototypes, nullptr, params, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

class GeoInstanceOverlapNodeTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginId)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginId));
        EXPECT_TRUE(node != NULL) << pluginId;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A GeoPrimitive of the given shape, with every component of the size knob set to size.
    NodePtr primitive(GeoShapeEnum shape,
                      const char* sizeKnob,
                      int dimensions,
                      double size)
    {
        NodePtr node = make(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!node) {
            return node;
        }
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPrimitiveParamType));
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(sizeKnob));
        EXPECT_TRUE(type != NULL);
        EXPECT_TRUE(knob != NULL) << sizeKnob;
        if (type && knob) {
            type->setValue((int)shape);
            for (int d = 0; d < dimensions; ++d) {
                knob->setValue(size, ViewSpec::all(), d);
            }
        }

        return node;
    }

    GeoDetailConstPtr pull(const NodePtr& node)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1.,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, &error))
            << error;

        return detail;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(GeoInstanceOverlapNodeTest, CooksTheConnectedPrototypesAndSurface)
{
    const NodePtr grid = primitive(eGeoShapeGrid, kGeoPrimitiveParamGridSize, 2, 10.);
    const NodePtr small = primitive(eGeoShapeCube, kGeoPrimitiveParamCubeSize, 3, 0.5);
    const NodePtr large = primitive(eGeoShapeCube, kGeoPrimitiveParamCubeSize, 3, 1.5);
    const NodePtr scatter = make(PLUGINID_NATRON_GEOSCATTER);
    const NodePtr overlap = make(PLUGINID_NATRON_GEOINSTANCEOVERLAP);
    ASSERT_TRUE(grid && small && large && scatter && overlap);
    connectNodes(grid, scatter, 0, true);
    KnobIntPtr count = std::dynamic_pointer_cast<KnobInt>(scatter->getKnobByName(kGeoScatterParamCount));
    KnobDoublePtr pscale = std::dynamic_pointer_cast<KnobDouble>(scatter->getKnobByName(kGeoScatterParamPscale));
    ASSERT_TRUE(count != NULL);
    ASSERT_TRUE(pscale != NULL);
    count->setValue(400);
    pscale->setValue(1.);
    connectNodes(scatter, overlap, 0, true);
    connectNodes(grid, overlap, 1, true);
    connectNodes(small, overlap, 3, true);

    const GeoDetailConstPtr scattered = pull(scatter);
    const GeoDetailConstPtr surface = pull(grid);
    const GeoDetailConstPtr smallCube = pull(small);
    const GeoDetailConstPtr largeCube = pull(large);
    ASSERT_TRUE(scattered && surface && smallCube && largeCube);
    ASSERT_EQ(400, scattered->pointCount());

    // Prototype1 alone is connected, so it is the first prototype every point copies.
    const GeoDetailConstPtr smallOut = pull(overlap);
    ASSERT_TRUE(smallOut != NULL);
    GeoDetailBuilder expected { GeoDetail(*scattered) };
    GeoInstanceOverlapReport report;
    std::string error;
    const std::vector<GeoDetailConstPtr> smallPrototypes { smallCube };
    ASSERT_TRUE(removeGeoInstanceOverlaps(expected, smallPrototypes, nullptr, GeoInstanceOverlapParams(), &report, &error)) << error;
    const GeoDetail expectedSmall = expected.finish();
    EXPECT_GT(report.removed, 0u);
    EXPECT_EQ(expectedSmall.pointCount(), smallOut->pointCount());
    EXPECT_EQ(positionsOf(expectedSmall), positionsOf(*smallOut));
    for (const char* name : { "pscale", "N" }) {
        EXPECT_EQ(scattered->findAttribute(eGeoAttribClassPoint, name) != nullptr, smallOut->findAttribute(eGeoAttribClassPoint, name) != nullptr) << name;
    }

    connectNodes(large, overlap, 2, true);
    const GeoDetailConstPtr largeOut = pull(overlap);
    ASSERT_TRUE(largeOut != NULL);
    EXPECT_LT(largeOut->pointCount(), smallOut->pointCount());

    KnobDoublePtr padding = std::dynamic_pointer_cast<KnobDouble>(overlap->getKnobByName(kGeoInstanceOverlapParamPadding));
    ASSERT_TRUE(padding != NULL);
    padding->setValue(1.);
    const GeoDetailConstPtr padded = pull(overlap);
    ASSERT_TRUE(padded != NULL);
    EXPECT_LT(padded->pointCount(), largeOut->pointCount());

    padding->setValue(0.);
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(overlap->getKnobByName(kGeoInstanceOverlapParamMode));
    KnobChoicePtr leftovers = std::dynamic_pointer_cast<KnobChoice>(overlap->getKnobByName(kGeoInstanceOverlapParamLeftoverAction));
    ASSERT_TRUE(mode != NULL);
    ASSERT_TRUE(leftovers != NULL);
    mode->setValue((int)InstanceOverlap::Mode::Push);
    leftovers->setValue((int)InstanceOverlap::LeftoverAction::Keep);
    const GeoDetailConstPtr pushed = pull(overlap);
    ASSERT_TRUE(pushed != NULL);
    ASSERT_EQ(scattered->pointCount(), pushed->pointCount());
    EXPECT_NE(positionsOf(*scattered), positionsOf(*pushed));
    Vec3 lo = positionsOf(*surface).front();
    Vec3 hi = lo;
    for (const Vec3& p : positionsOf(*surface)) {
        for (int a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], p[a]);
            hi[a] = std::max(hi[a], p[a]);
        }
    }
    EXPECT_NEAR(lo[1], hi[1], 1e-6);
    for (const Vec3& p : positionsOf(*pushed)) {
        EXPECT_NEAR(lo[1], p[1], 1e-4);
        EXPECT_GE(p[0], lo[0] - 1e-4);
        EXPECT_LE(p[0], hi[0] + 1e-4);
        EXPECT_GE(p[2], lo[2] - 1e-4);
        EXPECT_LE(p[2], hi[2] + 1e-4);
    }
}

TEST_F(GeoInstanceOverlapNodeTest, KnobsAndInputs)
{
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOINSTANCEOVERLAP));
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string("Points"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Surface"), node->getInputLabel(1));
    EXPECT_EQ(std::string("Prototype0"), node->getInputLabel(2));
    for (const char* name : { kGeoInstanceOverlapParamShape, kGeoInstanceOverlapParamPadding, kGeoInstanceOverlapParamUpAxis,
                              kGeoInstanceOverlapParamMode, kGeoInstanceOverlapParamPriority, kGeoInstanceOverlapParamPriorityAttribute,
                              kGeoInstanceOverlapParamSeed, kGeoInstanceOverlapParamIterations, kGeoInstanceOverlapParamLeftoverAction,
                              kGeoInstanceOverlapParamOutputGroup }) {
        EXPECT_TRUE(node->getKnobByName(name) != nullptr) << name;
    }
}

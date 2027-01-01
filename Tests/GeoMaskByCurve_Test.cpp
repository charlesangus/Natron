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

#include <Python.h>

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMaskByCurve.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 3> Vec3;

// Rotation by 35 degrees about X, then 20 about Z.
Vec3
tilted(const Vec3& p)
{
    const double a = 35. * M_PI / 180.;
    const double b = 20. * M_PI / 180.;
    const Vec3 r = { p[0], std::cos(a) * p[1] - std::sin(a) * p[2], std::sin(a) * p[1] + std::cos(a) * p[2] };

    return { std::cos(b) * r[0] - std::sin(b) * r[1], std::sin(b) * r[0] + std::cos(b) * r[1], r[2] };
}

void
addLoop(GeoDetailBuilder& builder,
        const std::vector<Vec3>& corners,
        bool tilt,
        GeoPrimitiveTypeEnum type = eGeoPrimitivePolygon)
{
    const GeoOffset first = builder.appendPoints((GeoIndex)corners.size());
    std::vector<GeoOffset> points;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const Vec3 p = tilt ? tilted(corners[i]) : corners[i];
        builder.setPointPosition(first + (GeoOffset)i, p[0], p[1], p[2]);
        points.push_back(first + (GeoOffset)i);
    }
    if (type == eGeoPrimitivePolyline) {
        points.push_back(first);
    }
    builder.appendPrimitive(type, std::span<const GeoOffset>(points.data(), points.size()));
}

std::vector<Vec3>
square(double half)
{
    return { Vec3 { -half, 0., -half }, Vec3 { half, 0., -half }, Vec3 { half, 0., half }, Vec3 { -half, 0., half } };
}

GeoMaskCurveSet
squareSet(double half,
          bool tilt = false,
          bool forceOpen = false)
{
    GeoDetailBuilder builder;
    // Float positions would round the tilted corners by about 1e-7, more than the tilt tests allow.
    builder.setPointPrecision64(true);
    addLoop(builder, square(half), tilt);
    const GeoDetail detail = builder.finish();

    return geoMaskCurveSet(detail, forceOpen);
}

typedef GeoMaskCurveSet::Point2 Point2;

double
bruteSegmentDistance(const Point2& p,
                     const Point2& a,
                     const Point2& b)
{
    const double dx = b[0] - a[0];
    const double dy = b[1] - a[1];
    const double len2 = dx * dx + dy * dy;
    const double t = (len2 > 0.) ? std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len2, 0., 1.) : 0.;
    const double ex = p[0] - (a[0] + t * dx);
    const double ey = p[1] - (a[1] + t * dy);

    return std::sqrt(ex * ex + ey * ey);
}

// Every segment for every point, as the mask is defined.
double
bruteCurveValue(const GeoMaskCurveSet& set,
                const GeoMaskCurveParams& params,
                const Vec3& position)
{
    const Point2 p = set.project(position);
    const auto distance = [&p](const std::vector<std::vector<Point2>>& lines) {
        double best = std::numeric_limits<double>::infinity();
        for (const std::vector<Point2>& line : lines) {
            for (std::size_t i = 1; i < line.size(); ++i) {
                best = std::min(best, bruteSegmentDistance(p, line[i - 1], line[i]));
            }
        }

        return best;
    };
    bool inside = false;
    for (const std::vector<Point2>& loop : set.closed) {
        for (std::size_t i = 1; i < loop.size(); ++i) {
            const Point2& a = loop[i - 1];
            const Point2& b = loop[i];
            if (((a[1] > p[1]) != (b[1] > p[1])) && (p[0] < a[0] + (p[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1]))) {
                inside = !inside;
            }
        }
    }
    const double dc = distance(set.closed);
    const double sd = std::max(inside ? dc : -dc, params.thickness - distance(set.open));
    if (!(params.radius > 0.)) {
        return (sd >= 0.) ? 1. : 0.;
    }

    return std::clamp((sd + params.offset * params.radius) / params.radius, 0., 1.);
}

TEST(GeoMaskByCurve, IndexMatchesEverySegmentTest)
{
    GeoMaskCurveSet set;
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        return (double)(state >> 11) * (1. / 9007199254740992.);
    };
    for (int loop = 0; loop < 3; ++loop) {
        std::vector<Point2> line;
        const double cx = 4. * loop - 4.;
        for (int i = 0; i < 400; ++i) {
            const double a = 2. * M_PI * i / 400.;
            const double r = 1.5 + 0.4 * std::sin(7. * a + loop) + 0.05 * next();
            line.push_back({ cx + r * std::cos(a), r * std::sin(a) });
        }
        line.push_back(line.front());
        set.closed.push_back(line);
    }
    for (int k = 0; k < 2; ++k) {
        std::vector<Point2> line;
        for (int i = 0; i < 300; ++i) {
            line.push_back({ -6. + 0.04 * i, 3. * k - 1.5 + 0.3 * std::sin(0.2 * i) });
        }
        set.open.push_back(line);
    }
    set.open.push_back({ Point2 { 9., 9. }, Point2 { 9., 9. } });

    GeoMaskCurveParams params;
    params.thickness = 0.2;
    params.radius = 0.5;
    params.offset = 0.5;
    const GeoMaskCurveIndex index(set);
    for (int i = 0; i < 4000; ++i) {
        const Vec3 p = { -12. + 24. * next(), 0., -12. + 24. * next() };
        EXPECT_NEAR(bruteCurveValue(set, params, p), index.value(params, p), 1e-12) << p[0] << ", " << p[2];
    }
    params.radius = 0.;
    for (int i = 0; i < 2000; ++i) {
        const Vec3 p = { -8. + 16. * next(), 0., -5. + 10. * next() };
        EXPECT_EQ(bruteCurveValue(set, params, p), index.value(params, p)) << p[0] << ", " << p[2];
    }
}

TEST(GeoMaskByCurve, ClosedSquareHardEdge)
{
    const GeoMaskCurveSet set = squareSet(1.);
    ASSERT_EQ(1u, set.closed.size());
    EXPECT_TRUE(set.open.empty());
    const GeoMaskCurveParams params;
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 0., 0., 0. }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 0.9, 0., -0.9 }));
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 1.1, 0., 0. }));
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 3., 0., 3. }));
}

TEST(GeoMaskByCurve, ClosedPolylineCountsAsClosed)
{
    GeoDetailBuilder builder;
    addLoop(builder, square(1.), false, eGeoPrimitivePolyline);
    const GeoDetail detail = builder.finish();
    const GeoMaskCurveSet set = geoMaskCurveSet(detail, false);
    ASSERT_EQ(1u, set.closed.size());
    EXPECT_EQ(1., geoMaskCurveValue(set, GeoMaskCurveParams(), Vec3 { 0., 0., 0. }));
}

TEST(GeoMaskByCurve, SquareInsideASquareIsAHole)
{
    GeoDetailBuilder builder;
    addLoop(builder, square(2.), false);
    addLoop(builder, square(1.), false);
    const GeoDetail detail = builder.finish();
    const GeoMaskCurveSet set = geoMaskCurveSet(detail, false);
    const GeoMaskCurveParams params;
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 0., 0., 0. }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 1.5, 0., 0. }));
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 2.5, 0., 0. }));
}

TEST(GeoMaskByCurve, SharedEdgeIsNoEdge)
{
    // Two squares side by side share the edge x = 0, running along it in opposite directions, as
    // the triangles of a triangulated area or the two sides of a cut into a hole do.
    GeoDetailBuilder builder;
    addLoop(builder, { Vec3 { -2., 0., -1. }, Vec3 { 0., 0., -1. }, Vec3 { 0., 0., 1. }, Vec3 { -2., 0., 1. } }, false);
    addLoop(builder, { Vec3 { 0., 0., -1. }, Vec3 { 2., 0., -1. }, Vec3 { 2., 0., 1. }, Vec3 { 0., 0., 1. } }, false);
    const GeoDetail detail = builder.finish();
    const GeoMaskCurveSet set = geoMaskCurveSet(detail, false);
    GeoMaskCurveParams params;
    params.radius = 1.;
    params.offset = 0.;
    EXPECT_NEAR(1., geoMaskCurveValue(set, params, Vec3 { 0.01, 0., 0. }), 1e-9);
    EXPECT_NEAR(1., geoMaskCurveValue(set, params, Vec3 { -0.01, 0., 0. }), 1e-9);
    EXPECT_NEAR(0.5, geoMaskCurveValue(set, params, Vec3 { 0.01, 0., 0.5 }), 1e-6);
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 0., 0., 1.5 }));
}

TEST(GeoMaskByCurve, RadiusFallsOffOutsideOrInside)
{
    const GeoMaskCurveSet set = squareSet(1.);
    GeoMaskCurveParams params;
    params.radius = 1.;
    params.offset = 1.;
    EXPECT_NEAR(1., geoMaskCurveValue(set, params, Vec3 { 1., 0., 0. }), 1e-9);
    EXPECT_NEAR(0.5, geoMaskCurveValue(set, params, Vec3 { 1.5, 0., 0. }), 1e-9);
    EXPECT_NEAR(0., geoMaskCurveValue(set, params, Vec3 { 2., 0., 0. }), 1e-9);
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 3., 0., 0. }));

    params.offset = 0.;
    const GeoMaskCurveSet big = squareSet(2.);
    EXPECT_NEAR(1., geoMaskCurveValue(big, params, Vec3 { 1., 0., 0. }), 1e-9);
    EXPECT_NEAR(0.5, geoMaskCurveValue(big, params, Vec3 { 1.5, 0., 0. }), 1e-9);
    EXPECT_NEAR(0., geoMaskCurveValue(big, params, Vec3 { 2., 0., 0. }), 1e-9);
}

TEST(GeoMaskByCurve, OpenLineWithThicknessMasksABand)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(2);
    builder.setPointPosition(first, -3., 0., 0.);
    builder.setPointPosition(first + 1, 3., 0., 0.);
    const GeoOffset points[] = { first, first + 1 };
    builder.appendPrimitive(eGeoPrimitivePolyline, std::span<const GeoOffset>(points, 2));
    const GeoDetail detail = builder.finish();
    const GeoMaskCurveSet set = geoMaskCurveSet(detail, false);
    ASSERT_EQ(1u, set.open.size());
    GeoMaskCurveParams params;
    params.thickness = 0.5;
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 0., 0., 0. }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 1., 0., 0.45 }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { -1., 0., -0.45 }));
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 1., 0., 0.55 }));
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { -1., 0., -0.55 }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 0., 5., 0.2 }));
}

TEST(GeoMaskByCurve, TiltedCopyGivesTheSameMask)
{
    const GeoMaskCurveSet flat = squareSet(1.);
    const GeoMaskCurveSet tilt = squareSet(1., true);
    GeoMaskCurveParams params;
    params.radius = 0.7;
    params.offset = 0.5;
    for (int i = -6; i <= 6; ++i) {
        for (int j = -6; j <= 6; ++j) {
            const Vec3 p = { 0.3 * i, 0., 0.3 * j };
            EXPECT_NEAR(geoMaskCurveValue(flat, params, p), geoMaskCurveValue(tilt, params, tilted(p)), 1e-9) << i << " " << j;
        }
    }
}

TEST(GeoMaskByCurve, ForceOpenLeavesNothingInside)
{
    const GeoMaskCurveSet set = squareSet(1., false, true);
    EXPECT_TRUE(set.closed.empty());
    ASSERT_EQ(1u, set.open.size());
    const GeoMaskCurveParams params;
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 0., 0., 0. }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 1., 0., 0. }));
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { -1., 0., -1. }));
}

TEST(GeoMaskByCurve, ClosedBezierCircleIsFlattened)
{
    const double k = 0.5522847498;
    const std::vector<Vec3> controls = {
        { 1., 0., 0. },
        { 1., 0., k },
        { k, 0., 1. },
        { 0., 0., 1. },
        { -k, 0., 1. },
        { -1., 0., k },
        { -1., 0., 0. },
        { -1., 0., -k },
        { -k, 0., -1. },
        { 0., 0., -1. },
        { k, 0., -1. },
        { 1., 0., -k },
    };
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints((GeoIndex)controls.size());
    std::vector<GeoOffset> points;
    for (std::size_t i = 0; i < controls.size(); ++i) {
        builder.setPointPosition(first + (GeoOffset)i, controls[i][0], controls[i][1], controls[i][2]);
        points.push_back(first + (GeoOffset)i);
    }
    const std::int32_t counts[] = { (std::int32_t)controls.size() };
    builder.appendBezierCurves(4, true, std::span<const std::int32_t>(counts, 1), std::span<const GeoOffset>(points.data(), points.size()));
    const GeoDetail detail = builder.finish();
    const GeoMaskCurveSet set = geoMaskCurveSet(detail, false);
    ASSERT_EQ(1u, set.closed.size());
    EXPECT_GT(set.closed[0].size(), 100u);
    GeoMaskCurveParams params;
    params.radius = 0.5;
    params.offset = 0.;
    EXPECT_EQ(1., geoMaskCurveValue(set, params, Vec3 { 0., 0., 0. }));
    const double d = std::sqrt(0.5);
    EXPECT_NEAR(0.5, geoMaskCurveValue(set, params, Vec3 { 0.75 * d, 0., 0.75 * d }), 2e-3);
    EXPECT_EQ(0., geoMaskCurveValue(set, params, Vec3 { 1.2, 0., 0. }));
}

TEST(GeoMaskByCurve, NoCurvesIsEmpty)
{
    const GeoDetail detail;
    EXPECT_TRUE(geoMaskCurveSet(detail, false).empty());
}

class GeoMaskByCurveTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(GeoMaskByCurveTest, MissingCurvesLeaveTheMaskAtZero)
{
    NodePtr grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(grid));
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(grid->getKnobByName(kGeoPrimitiveParamType));
    ASSERT_TRUE(bool(type));
    type->setValue((int)eGeoShapeGrid);
    NodePtr mask = make(PLUGINID_NATRON_GEOMASKBYCURVE);
    ASSERT_TRUE(bool(mask));
    connectNodes(grid, mask, 0, true);

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, mask->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, &error)) << error;
    ASSERT_TRUE(bool(detail));
    const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPoint, kGeoMaskDefaultAttribute);
    ASSERT_TRUE(attribute != nullptr);
    std::size_t count = 0;
    detail->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        EXPECT_EQ(0.f, attribute->get<float>(offset));
        ++count;
    });
    EXPECT_GT(count, 0u);
}

} // anonymous namespace

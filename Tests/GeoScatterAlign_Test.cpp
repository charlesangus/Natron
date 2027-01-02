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
#include <memory>
#include <span>
#include <string>
#include <utility>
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
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatterAlign.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(GeoScatterAlign::kNodeSpec.outputKind == eDataKindGeometry, "GeoScatterAlign produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

// A unit grid of quads in the XY plane from (0, 0) to (1, 1), with vertex N = +Z.
GeoDetail
xyGrid(int cells)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            b.setPointPosition(first + j * (cells + 1) + i, (double)i / cells, (double)j / cells, 0.);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + 1, p + cells + 2, p + cells + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttributeDesc nDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false };
    GeoAttribute& n = b.addAttribute(eGeoAttribClassVertex, nDesc);
    for (std::size_t v = 0; v < corners.size(); ++v) {
        const float up[3] = { 0.f, 0.f, 1.f };
        n.setTuple<float>(v, std::span<const float>(up, 3));
    }

    return b.finish();
}

// Latitude bands of a unit sphere, without the pole caps, with point N = P.
GeoDetail
sphereBands()
{
    const int rings = 10;
    const int segments = 24;
    const double pi = 3.14159265358979323846;
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((rings + 1) * segments));
    GeoAttributeDesc nDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false };
    GeoAttribute& n = b.addAttribute(eGeoAttribClassPoint, nDesc);
    for (int j = 0; j <= rings; ++j) {
        const double lat = (-75. + 150. * j / rings) * pi / 180.;
        for (int i = 0; i < segments; ++i) {
            const double lon = 2. * pi * i / segments;
            const double x = std::cos(lat) * std::cos(lon);
            const double y = std::sin(lat);
            const double z = -std::cos(lat) * std::sin(lon);
            const GeoOffset p = first + j * segments + i;
            b.setPointPosition(p, x, y, z);
            const float v[3] = { (float)x, (float)y, (float)z };
            n.setTuple<float>((std::size_t)p, std::span<const float>(v, 3));
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < rings; ++j) {
        for (int i = 0; i < segments; ++i) {
            const int k = (i + 1) % segments;
            counts.push_back(4);
            corners.insert(corners.end(), { first + j * segments + i, first + j * segments + k, first + (j + 1) * segments + k, first + (j + 1) * segments + i });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

GeoDetail
pointCloud(const std::vector<Vec3>& points,
           float pscale = 0.f)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, points[i][0], points[i][1], points[i][2]);
    }
    if (pscale > 0.f) {
        GeoAttributeDesc desc { "pscale", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
        GeoAttribute& a = b.addAttribute(eGeoAttribClassPoint, desc);
        for (std::size_t i = 0; i < points.size(); ++i) {
            a.set<float>((std::size_t)(first + (GeoOffset)i), pscale);
        }
    }

    return b.finish();
}

GeoDetail
align(const GeoDetail* surface,
      const GeoDetail* constraints,
      const GeoScatterAlignParams& params)
{
    GeoDetail out;
    std::string error;
    EXPECT_TRUE(scatterAlignGeometry(surface, constraints, params, &out, &error)) << error;

    return out;
}

std::vector<Vec3>
positions(const GeoDetail& d)
{
    std::vector<Vec3> out;
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(d.pointPosition(offset));
    });

    return out;
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

Vec3
unit(const Vec3& v)
{
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

    return { v[0] / l, v[1] / l, v[2] / l };
}

Vec3
pointVector(const GeoDetail& d,
            const char* name,
            GeoIndex point)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);
    EXPECT_TRUE(a != NULL) << name;
    if (!a) {
        return { 0., 0., 0. };
    }
    const std::size_t offset = (std::size_t)d.pointMap().offsetFromIndex(point);

    return { a->get<float>(offset, 0), a->get<float>(offset, 1), a->get<float>(offset, 2) };
}

// v turned by the point's orient quaternion, stored x, y, z, w.
Vec3
oriented(const GeoDetail& d,
         GeoIndex point,
         const Vec3& v)
{
    const GeoAttribute* q = d.findAttribute(eGeoAttribClassPoint, "orient");
    EXPECT_TRUE(q != NULL);
    if (!q) {
        return v;
    }
    EXPECT_EQ(4, q->desc().tupleSize);
    const std::size_t offset = (std::size_t)d.pointMap().offsetFromIndex(point);
    const Vec3 u { q->get<float>(offset, 0), q->get<float>(offset, 1), q->get<float>(offset, 2) };
    const double w = q->get<float>(offset, 3);
    const Vec3 t { 2. * (u[1] * v[2] - u[2] * v[1]), 2. * (u[2] * v[0] - u[0] * v[2]), 2. * (u[0] * v[1] - u[1] * v[0]) };

    return { v[0] + w * t[0] + (u[1] * t[2] - u[2] * t[1]),
             v[1] + w * t[1] + (u[2] * t[0] - u[0] * t[2]),
             v[2] + w * t[2] + (u[0] * t[1] - u[1] * t[0]) };
}

void
expectNear(const Vec3& expected,
           const Vec3& got,
           double tolerance,
           const std::string& what)
{
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], got[i], tolerance) << what << " component " << i;
    }
}
} // namespace

TEST(GeoScatterAlign, RemoveOverlappingKeepsPointsTheSpacingApart)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterAlignParams params;
    params.pointCountMethod = eGeoScatterAlignCountBySpacing;
    params.spacing = 0.1;
    params.removeOverlapping = true;
    params.overlapTolerance = 0.;
    const GeoDetail out = align(&grid, nullptr, params);
    const std::vector<Vec3> p = positions(out);
    EXPECT_GT(p.size(), 20u);
    for (std::size_t i = 0; i < p.size(); ++i) {
        EXPECT_NEAR(0., p[i][2], 1e-6);
        for (std::size_t j = i + 1; j < p.size(); ++j) {
            EXPECT_GE(distance(p[i], p[j]), 0.1 - 1e-6) << i << " " << j;
        }
    }
    const GeoAttribute* radius = out.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_TRUE(radius != NULL);
    EXPECT_NEAR(0.05, radius->get<float>((std::size_t)out.pointMap().offsetFromIndex(0), 0), 1e-6);
}

TEST(GeoScatterAlign, TheSameInputsGiveTheSamePoints)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterAlignParams params;
    params.minRadius = 0.05;
    params.maxRadius = 0.1;
    const std::vector<Vec3> first = positions(align(&grid, nullptr, params));
    EXPECT_FALSE(first.empty());
    EXPECT_EQ(first, positions(align(&grid, nullptr, params)));
    params.globalSeed = 3;
    EXPECT_NE(first, positions(align(&grid, nullptr, params)));
}

TEST(GeoScatterAlign, ScatterAroundKeepsPointsNearTheConstraintPoints)
{
    const GeoDetail grid = xyGrid(4);
    const Vec3 centre { 0.5, 0.5, 0. };
    const GeoDetail constraints = pointCloud({ centre }, 0.1f);
    GeoScatterAlignParams params;
    params.mode = eGeoScatterAlignModeScatterAroundPoints;
    params.minRadius = 0.01;
    params.maxRadius = 0.02;
    params.scatterRadiusScale = 2.;
    const std::vector<Vec3> p = positions(align(&grid, &constraints, params));
    EXPECT_GT(p.size(), 10u);
    for (const Vec3& q : p) {
        EXPECT_LE(distance(q, centre), 0.2 + 1e-6);
    }
}

TEST(GeoScatterAlign, ScatterAroundNeedsBothInputs)
{
    const GeoDetail grid = xyGrid(2);
    const GeoDetail constraints = pointCloud({ { 0.5, 0.5, 0. } });
    GeoScatterAlignParams params;
    params.mode = eGeoScatterAlignModeScatterAroundPoints;
    {
        GeoDetail out;
        std::string error;
        EXPECT_FALSE(scatterAlignGeometry(nullptr, &constraints, params, &out, &error));
        EXPECT_FALSE(error.empty());
    }
    {
        GeoDetail out;
        std::string error;
        EXPECT_FALSE(scatterAlignGeometry(&grid, nullptr, params, &out, &error));
        EXPECT_FALSE(error.empty());
    }
    params.mode = eGeoScatterAlignModeScatterOnSurface;
    {
        GeoDetail out;
        std::string error;
        EXPECT_FALSE(scatterAlignGeometry(nullptr, nullptr, params, &out, &error));
        EXPECT_FALSE(error.empty());
    }
}

TEST(GeoScatterAlign, AddAttributesWorksWithoutASurface)
{
    const std::vector<Vec3> points { { 0., 0., 0. }, { 1., 2., 3. }, { -1., 0.5, 4. }, { 2., 2., 2. }, { 0., -3., 1. } };
    const GeoDetail cloud = pointCloud(points);
    GeoScatterAlignParams params;
    params.mode = eGeoScatterAlignModeAddAttributes;
    params.tagName = "rocks";
    const GeoDetail out = align(nullptr, &cloud, params);
    ASSERT_EQ((GeoIndex)points.size(), out.pointCount());
    EXPECT_EQ(points, positions(out));
    const GeoAttribute* radius = out.findAttribute(eGeoAttribClassPoint, "pscale");
    const GeoAttribute* tag = out.findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(radius != NULL);
    ASSERT_TRUE(tag != NULL);
    for (GeoIndex i = 0; i < out.pointCount(); ++i) {
        const std::size_t offset = (std::size_t)out.pointMap().offsetFromIndex(i);
        const double r = radius->get<float>(offset, 0);
        EXPECT_GE(r, params.minRadius - 1e-6);
        EXPECT_LE(r, params.maxRadius + 1e-6);
        EXPECT_EQ("rocks", std::string(tag->getString(offset)));
        expectNear({ 0., 1., 0. }, oriented(out, i, { 0., 1., 0. }), 1e-5, "up");
    }
}

TEST(GeoScatterAlign, OrientTakesTheUpAxisOntoTheNormal)
{
    GeoScatterAlignParams params;
    params.minRadius = 0.05;
    params.maxRadius = 0.1;
    {
        const GeoDetail grid = xyGrid(4);
        const GeoDetail out = align(&grid, nullptr, params);
        ASSERT_GT(out.pointCount(), 0);
        for (GeoIndex i = 0; i < out.pointCount(); ++i) {
            expectNear({ 0., 0., 1. }, oriented(out, i, { 0., 1., 0. }), 1e-5, "grid point " + std::to_string(i));
        }
    }
    {
        const GeoDetail sphere = sphereBands();
        const GeoDetail out = align(&sphere, nullptr, params);
        ASSERT_GT(out.pointCount(), 0);
        for (GeoIndex i = 0; i < out.pointCount(); ++i) {
            expectNear(unit(pointVector(out, "N", i)), oriented(out, i, { 0., 1., 0. }), 1e-4, "sphere point " + std::to_string(i));
        }
    }
}

TEST(GeoScatterAlign, TheSpinTurnsAroundTheNormal)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterAlignParams params;
    params.minRadius = 0.05;
    params.maxRadius = 0.1;
    params.targetForwardVector = eGeoScatterAlignTargetX;
    params.minAngle = 0.;
    params.maxAngle = 0.;
    {
        const GeoDetail out = align(&grid, nullptr, params);
        ASSERT_GT(out.pointCount(), 0);
        for (GeoIndex i = 0; i < out.pointCount(); ++i) {
            expectNear({ 0., 0., 1. }, oriented(out, i, { 0., 1., 0. }), 1e-5, "up");
            expectNear({ 1., 0., 0. }, oriented(out, i, { 0., 0., 1. }), 1e-5, "forward");
        }
    }
    params.offsetAngle = 90.;
    {
        const GeoDetail out = align(&grid, nullptr, params);
        ASSERT_GT(out.pointCount(), 0);
        for (GeoIndex i = 0; i < out.pointCount(); ++i) {
            expectNear({ 0., 0., 1. }, oriented(out, i, { 0., 1., 0. }), 1e-5, "up");
            expectNear({ 0., 1., 0. }, oriented(out, i, { 0., 0., 1. }), 1e-5, "forward");
        }
    }
}

TEST(GeoScatterAlign, CopiesStandAlongTheSphereNormals)
{
    const GeoDetail sphere = sphereBands();
    GeoScatterAlignParams params;
    params.minRadius = 0.1;
    params.maxRadius = 0.2;
    const GeoDetail target = align(&sphere, nullptr, params);
    ASSERT_GT(target.pointCount(), 0);

    GeoDetailBuilder line;
    const GeoOffset first = line.appendPoints(2);
    line.setPointPosition(first, 0., 0., 0.);
    line.setPointPosition(first + 1, 0., 1., 0.);
    const std::vector<std::int32_t> counts { 2 };
    const std::vector<GeoOffset> corners { first, first + 1 };
    line.appendPrimitives(eGeoPrimitivePolyline, counts, corners);
    const GeoDetailConstPtr source = std::make_shared<const GeoDetail>(line.finish());

    GeoDetailBuilder builder;
    std::string error;
    ASSERT_TRUE(copyGeometryToPoints(source, target, GeoCopyToPointsParams(), builder, &error)) << error;
    const GeoDetail out = builder.finish();
    ASSERT_EQ(2 * target.pointCount(), out.pointCount());
    for (GeoIndex c = 0; c < target.pointCount(); ++c) {
        const Vec3 base = out.pointPosition(out.pointMap().offsetFromIndex(2 * c));
        const Vec3 tip = out.pointPosition(out.pointMap().offsetFromIndex(2 * c + 1));
        expectNear(target.pointPosition(target.pointMap().offsetFromIndex(c)), base, 1e-5, "base " + std::to_string(c));
        const Vec3 along { tip[0] - base[0], tip[1] - base[1], tip[2] - base[2] };
        expectNear(unit(pointVector(target, "N", c)), unit(along), 1e-4, "copy " + std::to_string(c));
    }
}

class GeoScatterAlignNodeTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _grid = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_grid != NULL);
        _nodes.push_back(_grid);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_grid->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeGrid);
    }

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        _grid.reset();
        BaseTest::TearDown();
    }

    NodePtr createAlign()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOSCATTERALIGN));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        connectNodes(_grid, node, 0, true);

        return node;
    }

    template <typename K>
    static std::shared_ptr<K> knob(const NodePtr& node,
                                   const char* name)
    {
        return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    NodePtr _grid;
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoScatterAlignNodeTest, KnobsMatchTheParameterDefaults)
{
    NodePtr node = createAlign();
    ASSERT_TRUE(node != NULL);
    const GeoScatterAlignParams d;

    const std::pair<const char*, bool> toggles[] = {
        { kGeoScatterAlignParamUseDensityAttribute, d.useDensityAttribute },
        { kGeoScatterAlignParamUseMinimumSpacing, d.useMinimumSpacing },
        { kGeoScatterAlignParamBlendNormals, d.blendNormals },
        { kGeoScatterAlignParamScaleBlendByAttribute, d.scaleBlendByAttribute },
        { kGeoScatterAlignParamScaleConeByAttribute, d.scaleConeByAttribute },
        { kGeoScatterAlignParamRoundRotationAroundNormal, d.roundRotationAroundNormal },
        { kGeoScatterAlignParamScaleOffsetAngleByAttribute, d.scaleOffsetAngleByAttribute },
        { kGeoScatterAlignParamRemapUsingDistributionRamp, d.remapUsingDistributionRamp },
        { kGeoScatterAlignParamAddScatterNoise, d.addScatterNoise },
        { kGeoScatterAlignParamRemoveOverlapping, d.removeOverlapping },
        { kGeoScatterAlignParamAvoidConstraintPoints, d.avoidConstraintPoints },
        { kGeoScatterAlignParamUseEmergencyLimit, d.useEmergencyLimit },
        { kGeoScatterAlignParamUsePrimNumAttribute, d.usePrimNumAttribute },
        { kGeoScatterAlignParamUsePrimUVWAttribute, d.usePrimUVWAttribute },
        { kGeoScatterAlignParamOutputRadiusAttribute, d.outputRadiusAttribute },
        { kGeoScatterAlignParamOutputOrientAttribute, d.outputOrientAttribute },
        { kGeoScatterAlignParamMatchGroups, d.matchGroups },
    };
    for (const auto& [name, value] : toggles) {
        KnobBoolPtr k = knob<KnobBool>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, int> integers[] = {
        { kGeoScatterAlignParamGlobalSeed, d.globalSeed },
        { kGeoScatterAlignParamTotalPoints, d.totalPoints },
        { kGeoScatterAlignParamRelaxIterations, d.relaxIterations },
        { kGeoScatterAlignParamEmergencyLimit, d.emergencyLimit },
    };
    for (const auto& [name, value] : integers) {
        KnobIntPtr k = knob<KnobInt>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, double> numbers[] = {
        { kGeoScatterAlignParamScatterRadiusScale, d.scatterRadiusScale },
        { kGeoScatterAlignParamCoverage, d.coverage },
        { kGeoScatterAlignParamMinRadius, d.minRadius },
        { kGeoScatterAlignParamMaxRadius, d.maxRadius },
        { kGeoScatterAlignParamUniformScale, d.uniformScale },
        { kGeoScatterAlignParamDensityScale, d.densityScale },
        { kGeoScatterAlignParamSpacing, d.spacing },
        { kGeoScatterAlignParamMinimumSpacing, d.minimumSpacing },
        { kGeoScatterAlignParamAmount, d.amount },
        { kGeoScatterAlignParamMaxRandomConeAngle, d.maxRandomConeAngle },
        { kGeoScatterAlignParamMinAngle, d.minAngle },
        { kGeoScatterAlignParamMaxAngle, d.maxAngle },
        { kGeoScatterAlignParamRoundToMultipleOf, d.roundToMultipleOf },
        { kGeoScatterAlignParamOffsetAngle, d.offsetAngle },
        { kGeoScatterAlignParamRoughness, d.roughness },
        { kGeoScatterAlignParamAmplitude, d.amplitude },
        { kGeoScatterAlignParamElementSize, d.elementSize },
        { kGeoScatterAlignParamOverlapTolerance, d.overlapTolerance },
        { kGeoScatterAlignParamRadiusScale, d.radiusScale },
    };
    for (const auto& [name, value] : numbers) {
        KnobDoublePtr k = knob<KnobDouble>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, std::array<double, 3>> vectors[] = {
        { kGeoScatterAlignParamCustomNormalVector, d.customNormalVector },
        { kGeoScatterAlignParamCustomForwardDirection, d.customForwardDirection },
        { kGeoScatterAlignParamCustomForwardVector, d.customForwardVector },
        { kGeoScatterAlignParamCustomTarget, d.customTarget },
    };
    for (const auto& [name, value] : vectors) {
        KnobDoublePtr k = knob<KnobDouble>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        ASSERT_EQ(3, k->getDimension()) << name;
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(value[(std::size_t)i], k->getValue(i)) << name << " " << i;
        }
    }
    const std::pair<const char*, std::string> strings[] = {
        { kGeoScatterAlignParamGroup, d.group },
        { kGeoScatterAlignParamPointGroup, d.pointGroup },
        { kGeoScatterAlignParamTagName, d.tagName },
        { kGeoScatterAlignParamScatterAroundGroup, d.scatterAroundGroup },
        { kGeoScatterAlignParamCoverageAttribute, d.coverageAttribute },
        { kGeoScatterAlignParamDensityAttribute, d.densityAttribute },
        { kGeoScatterAlignParamSpacingAttribute, d.spacingAttribute },
        { kGeoScatterAlignParamTargetForwardAttribute, d.targetForwardAttribute },
        { kGeoScatterAlignParamBlendTargetAttribute, d.blendTargetAttribute },
        { kGeoScatterAlignParamBlendAttribute, d.blendAttribute },
        { kGeoScatterAlignParamConeAngleAttribute, d.coneAngleAttribute },
        { kGeoScatterAlignParamOffsetAngleAttribute, d.offsetAngleAttribute },
        { kGeoScatterAlignParamConstraintPointGroup, d.constraintPointGroup },
        { kGeoScatterAlignParamPrimNumAttribute, d.primNumAttribute },
        { kGeoScatterAlignParamPrimUVWAttribute, d.primUVWAttribute },
        { kGeoScatterAlignParamRadiusAttribute, d.radiusAttribute },
        { kGeoScatterAlignParamOrientAttribute, d.orientAttribute },
        { kGeoScatterAlignParamSurfacePointAttributes, d.surfacePointAttributes },
        { kGeoScatterAlignParamSurfaceVertexAttributes, d.surfaceVertexAttributes },
        { kGeoScatterAlignParamSurfacePrimitiveAttributes, d.surfacePrimitiveAttributes },
        { kGeoScatterAlignParamSurfaceDetailAttributes, d.surfaceDetailAttributes },
    };
    for (const auto& [name, value] : strings) {
        KnobStringPtr k = knob<KnobString>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, std::pair<int, int>> choices[] = {
        { kGeoScatterAlignParamMode, { (int)d.mode, 3 } },
        { kGeoScatterAlignParamCoverageScaleMode, { (int)d.coverageScaleMode, 2 } },
        { kGeoScatterAlignParamPointCountMethod, { (int)d.pointCountMethod, 4 } },
        { kGeoScatterAlignParamSpacingScaleMode, { (int)d.spacingScaleMode, 2 } },
        { kGeoScatterAlignParamNormalDirection, { (int)d.normalDirection, 4 } },
        { kGeoScatterAlignParamForwardDirection, { (int)d.forwardDirection, 4 } },
        { kGeoScatterAlignParamTargetForwardVector, { (int)d.targetForwardVector, 6 } },
        { kGeoScatterAlignParamBlendNormalsWith, { (int)d.blendNormalsWith, 5 } },
    };
    for (const auto& [name, value] : choices) {
        KnobChoicePtr k = knob<KnobChoice>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value.first, k->getValue()) << name;
        EXPECT_EQ(value.second, k->getNumEntries()) << name;
    }
    EXPECT_TRUE(knob<KnobParametric>(node, kGeoScatterAlignParamRotationDistributionRamp) != NULL);
}

TEST_F(GeoScatterAlignNodeTest, TheNodeTagsItsPointsWithItsName)
{
    NodePtr node = createAlign();
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr out;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &out, &error)) << error;
    ASSERT_TRUE(out != NULL);
    ASSERT_GT(out->pointCount(), 0);
    const GeoAttribute* tag = out->findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(tag != NULL);
    EXPECT_EQ(node->getScriptName_mt_safe(), std::string(tag->getString((std::size_t)out->pointMap().offsetFromIndex(0))));
    EXPECT_TRUE(out->findAttribute(eGeoAttribClassPoint, "pscale") != NULL);
    EXPECT_TRUE(out->findAttribute(eGeoAttribClassPoint, "orient") != NULL);
}

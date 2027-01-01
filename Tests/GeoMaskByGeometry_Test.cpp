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

#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoWindingNumber.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMaskByGeometry.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::array<double, 3> Vec3;

GeoDetail
shape(GeoShapeEnum which,
      const Vec3& shift = Vec3 { 0., 0., 0. })
{
    GeoShapeParams params;
    params.shape = which;
    params.sphereRadius = 1.;
    params.gridSize = { 4., 4. };
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    builder.detail().pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        const Vec3 p = builder.detail().pointPosition(offset);
        builder.setPointPosition(offset, p[0] + shift[0], p[1] + shift[1], p[2] + shift[2]);
    });

    return builder.finish();
}

double
valueAt(const GeoMaskGeometryTarget& target,
        GeoMaskGeometryMethodEnum method,
        double radius,
        const Vec3& p,
        GeoMaskGeometryTreatAsEnum treatAs = eGeoMaskGeometrySolid)
{
    GeoMaskGeometryParams params;
    params.method = method;
    params.radius = radius;
    params.treatAs = treatAs;

    return geoMaskGeometryValue(target, params, p);
}

TEST(GeoMaskByGeometry, WindingNumberOfATetrahedron)
{
    const std::vector<Vec3> points = { Vec3 { 0., 0., 0. }, Vec3 { 1., 0., 0. }, Vec3 { 0., 1., 0. }, Vec3 { 0., 0., 1. } };
    const std::vector<std::array<std::int32_t, 3>> triangles = {
        { 0, 2, 1 },
        { 0, 1, 3 },
        { 0, 3, 2 },
        { 1, 2, 3 },
    };
    const std::span<const Vec3> p(points.data(), points.size());
    const std::span<const std::array<std::int32_t, 3>> t(triangles.data(), triangles.size());
    EXPECT_NEAR(1., std::abs(geoWindingNumber(p, t, Vec3 { 0.1, 0.1, 0.1 })), 1e-12);
    EXPECT_NEAR(0., geoWindingNumber(p, t, Vec3 { 2., 2., 2. }), 1e-12);
}

TEST(GeoMaskByGeometry, OutsideHardEdgeOnAUnitSphere)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(shape(eGeoShapeSphere), &warnings);
    ASSERT_FALSE(target.empty());
    EXPECT_EQ(1., valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 0., 0., 0. }));
    EXPECT_EQ(1., valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 0.5, 0.3, -0.2 }));
    EXPECT_EQ(0., valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 1.2, 0., 0. }));
    EXPECT_EQ(0., valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 0., -3., 0. }));
}

TEST(GeoMaskByGeometry, OutsideFallsOffOverTheRadius)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(shape(eGeoShapeSphere), &warnings);
    EXPECT_NEAR(0.5, valueAt(target, eGeoMaskGeometryOutside, 1., Vec3 { 1.5, 0., 0. }), 1e-2);
    EXPECT_NEAR(0.5, valueAt(target, eGeoMaskGeometryOutside, 1., Vec3 { 0., 1.5, 0. }), 1e-2);
    EXPECT_EQ(0., valueAt(target, eGeoMaskGeometryOutside, 1., Vec3 { 2.5, 0., 0. }));
    EXPECT_EQ(1., valueAt(target, eGeoMaskGeometryOutside, 1., Vec3 { 0.2, 0., 0. }));
}

TEST(GeoMaskByGeometry, InsideIsZeroAtTheCentreAndOneOutside)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(shape(eGeoShapeSphere), &warnings);
    EXPECT_NEAR(0., valueAt(target, eGeoMaskGeometryInside, 1., Vec3 { 0., 0., 0. }), 1e-2);
    EXPECT_NEAR(0.5, valueAt(target, eGeoMaskGeometryInside, 1., Vec3 { 0.5, 0., 0. }), 1e-2);
    EXPECT_EQ(1., valueAt(target, eGeoMaskGeometryInside, 1., Vec3 { 2., 0., 0. }));
    EXPECT_EQ(0., valueAt(target, eGeoMaskGeometryInside, 0., Vec3 { 0.5, 0., 0. }));
}

TEST(GeoMaskByGeometry, FromSurfaceIgnoresTheSide)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(shape(eGeoShapeSphere), &warnings);
    EXPECT_NEAR(0.5, valueAt(target, eGeoMaskGeometryFromSurface, 1., Vec3 { 1.5, 0., 0. }), 1e-2);
    EXPECT_NEAR(0.5, valueAt(target, eGeoMaskGeometryFromSurface, 1., Vec3 { 0.5, 0., 0. }), 1e-2);
    EXPECT_EQ(0., valueAt(target, eGeoMaskGeometryFromSurface, 0.2, Vec3 { 0., 0., 0. }));
}

TEST(GeoMaskByGeometry, PackedInputMatchesExpanded)
{
    const Vec3 shift = { 3., -1., 0.5 };
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget expanded(shape(eGeoShapeSphere, shift), &warnings);

    GeoDetailBuilder packedBuilder;
    const GeoOffset pivot = packedBuilder.appendPoints(1);
    GeoMatrix4 transform = geoMatrixIdentity();
    transform[3] = shift[0];
    transform[7] = shift[1];
    transform[11] = shift[2];
    geoAppendPackedGeometry(packedBuilder, pivot, std::make_shared<const GeoDetail>(shape(eGeoShapeSphere)), transform);
    const GeoMaskGeometryTarget packed(packedBuilder.finish(), &warnings);
    ASSERT_FALSE(packed.empty());
    EXPECT_TRUE(warnings.empty());

    for (int i = -4; i <= 4; ++i) {
        for (int j = -4; j <= 4; ++j) {
            const Vec3 p = { shift[0] + 0.4 * i, shift[1] + 0.4 * j, shift[2] + 0.1 * (i - j) };
            for (int m = 0; m < 3; ++m) {
                EXPECT_NEAR(valueAt(expanded, (GeoMaskGeometryMethodEnum)m, 0.7, p), valueAt(packed, (GeoMaskGeometryMethodEnum)m, 0.7, p), 1e-9)
                    << i << " " << j << " " << m;
            }
        }
    }
}

TEST(GeoMaskByGeometry, SurfaceGridSeparatesAboveFromBelow)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(shape(eGeoShapeGrid), &warnings);
    ASSERT_FALSE(target.empty());
    const double above = valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 0.3, 0.5, -0.2 }, eGeoMaskGeometrySurface);
    const double below = valueAt(target, eGeoMaskGeometryOutside, 0., Vec3 { 0.3, -0.5, -0.2 }, eGeoMaskGeometrySurface);
    EXPECT_NE(above, below);
    for (int i = -3; i <= 3; ++i) {
        const Vec3 up = { 0.5 * i, 0.25 + 0.1 * std::abs(i), -0.4 * i };
        const Vec3 down = { 0.5 * i, -0.25 - 0.1 * std::abs(i), -0.4 * i };
        EXPECT_EQ(above, valueAt(target, eGeoMaskGeometryOutside, 0., up, eGeoMaskGeometrySurface)) << i;
        EXPECT_EQ(below, valueAt(target, eGeoMaskGeometryOutside, 0., down, eGeoMaskGeometrySurface)) << i;
    }
}

TEST(GeoMaskByGeometry, NoPolygonsIsEmpty)
{
    std::vector<std::string> warnings;
    const GeoMaskGeometryTarget target(GeoDetail(), &warnings);
    EXPECT_TRUE(target.empty());
}

class GeoMaskByGeometryTest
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

    NodePtr grid()
    {
        NodePtr node = make(PLUGINID_NATRON_GEOPRIMITIVE);
        if (node) {
            KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPrimitiveParamType));
            KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kGeoPrimitiveParamGridSize));
            if (type && size) {
                type->setValue((int)eGeoShapeGrid);
                size->setValue(4., ViewSpec::all(), 0);
                size->setValue(4., ViewSpec::all(), 1);
            }
        }

        return node;
    }

    // The mask on each point of the node's output, by position.
    std::vector<std::pair<Vec3, double>> masked(const NodePtr& node)
    {
        std::vector<std::pair<Vec3, double>> out;
        GeoDetailConstPtr detail;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), false), &detail, &error);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << error;
        if (!detail) {
            return out;
        }
        const GeoAttribute* attribute = detail->findAttribute(eGeoAttribClassPoint, kGeoMaskDefaultAttribute);
        EXPECT_TRUE(attribute != nullptr);
        if (!attribute) {
            return out;
        }
        detail->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            out.emplace_back(detail->pointPosition(offset), (double)attribute->get<float>(offset));
        });

        return out;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(GeoMaskByGeometryTest, MissingInputLeavesTheMaskAtZero)
{
    NodePtr points = grid();
    ASSERT_TRUE(bool(points));
    NodePtr mask = make(PLUGINID_NATRON_GEOMASKBYGEOMETRY);
    ASSERT_TRUE(bool(mask));
    connectNodes(points, mask, 0, true);
    const std::vector<std::pair<Vec3, double>> values = masked(mask);
    ASSERT_FALSE(values.empty());
    for (const std::pair<Vec3, double>& v : values) {
        EXPECT_EQ(0., v.second);
    }
}

TEST_F(GeoMaskByGeometryTest, SphereInputMasksTheGridInsideIt)
{
    NodePtr points = grid();
    ASSERT_TRUE(bool(points));
    NodePtr sphere = make(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(sphere));
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(sphere->getKnobByName(kGeoPrimitiveParamType));
    ASSERT_TRUE(bool(type));
    type->setValue((int)eGeoShapeSphere);
    NodePtr mask = make(PLUGINID_NATRON_GEOMASKBYGEOMETRY);
    ASSERT_TRUE(bool(mask));
    connectNodes(points, mask, 0, true);
    connectNodes(sphere, mask, 1, true);
    const std::vector<std::pair<Vec3, double>> values = masked(mask);
    ASSERT_FALSE(values.empty());
    std::size_t inside = 0;
    for (const std::pair<Vec3, double>& v : values) {
        const double r = std::sqrt(v.first[0] * v.first[0] + v.first[1] * v.first[1] + v.first[2] * v.first[2]);
        if (r < 0.95) {
            EXPECT_EQ(1., v.second);
            ++inside;
        } else if (r > 1.05) {
            EXPECT_EQ(0., v.second);
        }
    }
    EXPECT_GT(inside, 0u);
}

} // anonymous namespace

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
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMaskByFeature.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

GeoDetail
unitSphere()
{
    GeoShapeParams params;
    params.shape = eGeoShapeSphere;
    params.sphereRadius = 1.;
    params.sphereRows = 30;
    params.sphereColumns = 30;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

struct MaskedPoint {
    std::array<double, 3> position;
    double mask;
};

std::vector<MaskedPoint>
applied(const GeoDetail& input,
        const GeoMaskByFeatureParams& params,
        bool* hadNormals = nullptr,
        bool* hasNormals = nullptr)
{
    std::vector<MaskedPoint> out;
    GeoDetailBuilder builder(input);
    std::string error;
    const GeoElementMask everyPoint(builder.detail().elementOffsetSize(eGeoAttribClassPoint), 1);
    EXPECT_TRUE(geoMaskByFeatureApply(builder, everyPoint, params, &error)) << error;
    const GeoDetail result = builder.finish();
    if (hadNormals) {
        *hadNormals = input.findAttribute(eGeoAttribClassPoint, "N") != nullptr;
    }
    if (hasNormals) {
        *hasNormals = result.findAttribute(eGeoAttribClassPoint, "N") != nullptr;
    }
    const GeoAttribute* mask = result.findAttribute(eGeoAttribClassPoint, kGeoMaskDefaultAttribute);
    EXPECT_TRUE(mask != nullptr);
    if (!mask) {
        return out;
    }
    for (const std::size_t p : geoLiveOffsets(result.pointMap())) {
        out.push_back({ result.pointPosition((GeoOffset)p), (double)mask->get<float>(p) });
    }

    return out;
}

TEST(GeoMaskByFeatureCore, FitIsClampedAndEqualEndsStep)
{
    EXPECT_DOUBLE_EQ(0.25, geoMaskFeatureFit(0.5, 0., 2.));
    EXPECT_DOUBLE_EQ(0., geoMaskFeatureFit(-3., 0., 2.));
    EXPECT_DOUBLE_EQ(1., geoMaskFeatureFit(5., 0., 2.));
    EXPECT_DOUBLE_EQ(1., geoMaskFeatureFit(0.5, 0.5, 0.5));
    EXPECT_DOUBLE_EQ(0., geoMaskFeatureFit(0.49, 0.5, 0.5));
    EXPECT_DOUBLE_EQ(0.75, geoMaskFeatureFit(0.5, 2., 0.));
}

TEST(GeoMaskByFeatureCore, SlopeOnAUnitSphere)
{
    GeoMaskByFeatureParams params;
    params.slope.enable = true;
    bool hadNormals = false;
    bool hasNormals = false;
    const std::vector<MaskedPoint> points = applied(unitSphere(), params, &hadNormals, &hasNormals);
    ASSERT_FALSE(points.empty());
    EXPECT_EQ(hadNormals, hasNormals);
    int top = 0;
    int equator = 0;
    for (const MaskedPoint& p : points) {
        const double y = p.position[1];
        if (y > 0.9999) {
            EXPECT_NEAR(1., p.mask, 1e-3);
            ++top;
        } else if (std::abs(y) < 1e-5) {
            EXPECT_NEAR(0., p.mask, 1e-3);
            ++equator;
        } else if (y < 0.) {
            EXPECT_EQ(0., p.mask);
        }
    }
    EXPECT_GT(top, 0);
    EXPECT_GT(equator, 0);
}

TEST(GeoMaskByFeatureCore, AltitudeIsHalfAtTheEquator)
{
    GeoMaskByFeatureParams params;
    params.slope.enable = false;
    params.altitude.enable = true;
    params.altitude.inputMin = -1.;
    params.altitude.inputMax = 1.;
    int equator = 0;
    for (const MaskedPoint& p : applied(unitSphere(), params)) {
        EXPECT_NEAR((p.position[1] + 1.) / 2., p.mask, 1e-5);
        if (std::abs(p.position[1]) < 1e-5) {
            EXPECT_NEAR(0.5, p.mask, 1e-5);
            ++equator;
        }
    }
    EXPECT_GT(equator, 0);
}

TEST(GeoMaskByFeatureCore, MultiplyCombinesBoth)
{
    const GeoDetail sphere = unitSphere();
    GeoMaskByFeatureParams params;
    params.slope.enable = true;
    params.slope.inputMin = -1.;
    params.altitude.enable = true;
    params.altitude.operation = eGeoMaskOperationMultiply;
    params.altitude.inputMin = -1.;
    params.altitude.inputMax = 1.;
    std::vector<double> slope;
    std::string error;
    ASSERT_TRUE(geoMaskFeatureValues(sphere, eGeoMaskFeatureSlope, params, &slope, &error)) << error;
    const std::vector<std::size_t> offsets = geoLiveOffsets(sphere.pointMap());
    const std::vector<MaskedPoint> points = applied(sphere, params);
    ASSERT_EQ(offsets.size(), points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double s = geoMaskFeatureFit(slope[offsets[i]], -1., 1.);
        const double a = geoMaskFeatureFit(points[i].position[1], -1., 1.);
        EXPECT_NEAR(s * a, points[i].mask, 1e-5);
    }
}

TEST(GeoMaskByFeatureCore, MissingUpAttributeFails)
{
    GeoMaskByFeatureParams params;
    params.slope.enable = true;
    params.slope.useAttribute = true;
    params.slope.attribute = "up";
    GeoDetailBuilder builder(unitSphere());
    std::string error;
    EXPECT_FALSE(geoMaskByFeatureApply(builder, GeoElementMask(), params, &error));
    EXPECT_NE(std::string::npos, error.find("up"));
}

class GeoMaskByFeatureTest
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

TEST_F(GeoMaskByFeatureTest, ComputeRangeOnATiltedGrid)
{
    NodePtr grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(grid));
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(grid->getKnobByName(kGeoPrimitiveParamType));
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(grid->getKnobByName(kGeoPrimitiveParamGridSize));
    ASSERT_TRUE(type && size);
    type->setValue((int)eGeoShapeGrid);
    size->setValue(2., ViewSpec::all(), 0);
    size->setValue(2., ViewSpec::all(), 1);

    NodePtr tilt = make(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(tilt));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(tilt->getKnobByName(kGeoTransformParamRotate));
    ASSERT_TRUE(bool(rotate));
    rotate->setValue(30., ViewSpec::all(), 2);
    connectNodes(grid, tilt, 0, true);

    NodePtr mask = make(PLUGINID_NATRON_GEOMASKBYFEATURE);
    ASSERT_TRUE(bool(mask));
    connectNodes(tilt, mask, 0, true);
    GeoMaskByFeature* effect = dynamic_cast<GeoMaskByFeature*>(mask->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    std::array<double, 2> range = { 0., 0. };
    std::string error;
    ASSERT_TRUE(effect->computeRange(eGeoMaskFeatureAltitude, 1., &range, &error)) << error;
    EXPECT_NEAR(-0.5, range[0], 1e-5);
    EXPECT_NEAR(0.5, range[1], 1e-5);

    ASSERT_TRUE(effect->computeRange(eGeoMaskFeatureSlope, 1., &range, &error)) << error;
    EXPECT_NEAR(std::cos(M_PI / 6.), range[0], 1e-4);
    EXPECT_NEAR(std::cos(M_PI / 6.), range[1], 1e-4);
}

TEST_F(GeoMaskByFeatureTest, ComputeRangeWithoutAnInputFails)
{
    NodePtr mask = make(PLUGINID_NATRON_GEOMASKBYFEATURE);
    ASSERT_TRUE(bool(mask));
    GeoMaskByFeature* effect = dynamic_cast<GeoMaskByFeature*>(mask->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    std::array<double, 2> range = { 0., 0. };
    std::string error;
    EXPECT_FALSE(effect->computeRange(eGeoMaskFeatureAltitude, 1., &range, &error));
    EXPECT_FALSE(error.empty());
}

} // anonymous namespace

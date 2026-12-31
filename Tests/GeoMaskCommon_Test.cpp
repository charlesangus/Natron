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

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

namespace {
GeoDetail
gridDetail()
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { 1., 1. };
    params.gridRows = 4;
    params.gridColumns = 4;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

std::vector<double>
maskOf(const GeoDetail& detail,
       const std::string& name)
{
    std::vector<double> out;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        return out;
    }
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        out.push_back((double)attribute->get<float>(p));
    }

    return out;
}

GeoMaskOutputParams
rawParams(GeoMaskOperationEnum op)
{
    GeoMaskOutputParams p;
    p.operation = op;
    p.clamp = false;

    return p;
}
} // anonymous namespace

TEST(GeoMaskCommon, EachOperationOnKnownValues)
{
    EXPECT_DOUBLE_EQ(0.25, geoMaskCombine(eGeoMaskOperationSet, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(0.75, geoMaskCombine(eGeoMaskOperationAdd, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(0.25, geoMaskCombine(eGeoMaskOperationSubtract, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(0.125, geoMaskCombine(eGeoMaskOperationMultiply, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(2., geoMaskCombine(eGeoMaskOperationDivide, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(0.5, geoMaskCombine(eGeoMaskOperationMaximum, 0.5, 0.25));
    EXPECT_DOUBLE_EQ(0.25, geoMaskCombine(eGeoMaskOperationMinimum, 0.5, 0.25));
    EXPECT_EQ(7u, geoMaskOperationOptions().size());
    EXPECT_EQ(eGeoMaskOperationSet, geoMaskOperationFromIndex(42));
}

TEST(GeoMaskCommon, DividingByZeroLeavesTheValue)
{
    EXPECT_DOUBLE_EQ(0.5, geoMaskCombine(eGeoMaskOperationDivide, 0.5, 0.));
    EXPECT_DOUBLE_EQ(0.5, geoMaskOutputValue(rawParams(eGeoMaskOperationDivide), 0.5, 0.));
}

TEST(GeoMaskCommon, BlendHalfIsHalfway)
{
    GeoMaskOutputParams p = rawParams(eGeoMaskOperationSet);
    p.blend = 0.5;
    EXPECT_DOUBLE_EQ(0.6, geoMaskOutputValue(p, 0.2, 1.));
    p.blend = 0.;
    EXPECT_DOUBLE_EQ(0.2, geoMaskOutputValue(p, 0.2, 1.));
}

TEST(GeoMaskCommon, ClampHoldsZeroToOne)
{
    GeoMaskOutputParams p;
    p.operation = eGeoMaskOperationAdd;
    EXPECT_DOUBLE_EQ(1., geoMaskOutputValue(p, 0.8, 0.8));
    p.operation = eGeoMaskOperationSubtract;
    EXPECT_DOUBLE_EQ(0., geoMaskOutputValue(p, 0.2, 0.8));
    p.clamp = false;
    EXPECT_NEAR(-0.6, geoMaskOutputValue(p, 0.2, 0.8), 1e-12);
}

TEST(GeoMaskCommon, RemapRunsBeforeTheOperation)
{
    GeoMaskOutputParams p;
    p.enableRemap = true;
    p.remap = [](double x) { return 1. - x; };
    EXPECT_DOUBLE_EQ(0.75, geoMaskOutputValue(p, 0., 0.25));
    p.enableRemap = false;
    EXPECT_DOUBLE_EQ(0.25, geoMaskOutputValue(p, 0., 0.25));
}

TEST(GeoMaskCommon, MissingAttributeIsCreatedAtZeroAndOutsideTheGroupIsUntouched)
{
    const GeoDetail source = gridDetail();
    const std::size_t size = source.elementOffsetSize(eGeoAttribClassPoint);
    const std::vector<std::size_t> live = geoLiveOffsets(source.pointMap());
    ASSERT_GE(live.size(), 4u);
    GeoElementMask selected(size, 0);
    for (std::size_t i = 0; i < live.size(); i += 2) {
        selected[live[i]] = 1;
    }
    std::vector<double> values(size, 0.7);

    GeoDetailBuilder builder(source);
    std::string error;
    ASSERT_TRUE(geoMaskApply(builder, selected, values, GeoMaskOutputParams(), &error)) << error;
    const GeoDetail result = builder.finish();
    const GeoAttribute* mask = result.findAttribute(eGeoAttribClassPoint, kGeoMaskDefaultAttribute);
    ASSERT_TRUE(mask != nullptr);
    EXPECT_EQ(eGeoStorageFloat32, mask->storage());
    EXPECT_EQ(1, mask->tupleSize());
    const std::vector<double> got = maskOf(result, kGeoMaskDefaultAttribute);
    ASSERT_EQ(live.size(), got.size());
    for (std::size_t i = 0; i < live.size(); ++i) {
        EXPECT_NEAR((i % 2 == 0) ? 0.7 : 0., got[i], 1e-6) << "point " << i;
    }

    GeoDetailBuilder second(result);
    std::vector<double> half(size, 0.5);
    ASSERT_TRUE(geoMaskApply(second, selected, half, rawParams(eGeoMaskOperationMultiply), &error)) << error;
    const std::vector<double> product = maskOf(second.finish(), kGeoMaskDefaultAttribute);
    for (std::size_t i = 0; i < live.size(); ++i) {
        EXPECT_NEAR((i % 2 == 0) ? 0.35 : 0., product[i], 1e-6) << "point " << i;
    }
}

TEST(GeoMaskCommon, EmptyAttributeNameFails)
{
    const GeoDetail source = gridDetail();
    GeoDetailBuilder builder(source);
    GeoMaskOutputParams p;
    p.attribute.clear();
    std::string error;
    EXPECT_FALSE(geoMaskApply(builder, GeoElementMask(), {}, p, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoMaskCommon, FalseColourWritesPointCd)
{
    GeoDetailBuilder builder(gridDetail());
    const std::size_t size = builder.detail().elementOffsetSize(eGeoAttribClassPoint);
    std::string error;
    ASSERT_TRUE(geoMaskApply(builder, GeoElementMask(size, 1), std::vector<double>(size, 1.), GeoMaskOutputParams(), &error)) << error;
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(builder.finish());
    const GeoDetailConstPtr shown = geoMaskFalseColour(detail, kGeoMaskDefaultAttribute);
    ASSERT_TRUE(shown != detail);
    EXPECT_TRUE(shown->findAttribute(eGeoAttribClassPoint, "Cd") != nullptr);
    EXPECT_TRUE(geoMaskFalseColour(detail, "absent") == detail);

    GeoMaskDisplayState state;
    EXPECT_EQ(0u, state.revision());
    EXPECT_TRUE(state.displayDetail(detail, kGeoMaskDefaultAttribute) == detail);
    EXPECT_TRUE(state.setActive(true));
    EXPECT_FALSE(state.setActive(true));
    EXPECT_NE(0u, state.revision());
    EXPECT_TRUE(state.displayDetail(detail, kGeoMaskDefaultAttribute) != detail);
}

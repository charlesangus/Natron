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

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoAttribRamp.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {
GeoAttribute&
addAttr(GeoDetailBuilder& b,
        GeoAttribClassEnum cls,
        const char* name,
        GeoStorageEnum storage,
        int tupleSize)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;

    return b.addAttribute(cls, desc);
}

GeoDetail
floatPoints(const std::vector<float>& values)
{
    GeoDetailBuilder b;
    b.appendPoints(static_cast<GeoIndex>(values.size()));
    GeoAttribute& a = addAttr(b, eGeoAttribClassPoint, "v", eGeoStorageFloat32, 1);
    for (std::size_t i = 0; i < values.size(); ++i) {
        a.set<float>(i, values[i]);
    }

    return b.finish();
}

GeoVisualiser
rampVis(const char* attribute = "v")
{
    GeoVisualiser v;
    v.attribute = attribute;
    v.ramp = eGeoVisualiserRampGrey;

    return v;
}
} // namespace

TEST(GeoAttribRampTest, AutoRangeSpansMinToMax)
{
    const GeoDetail d = floatPoints({ 2.f, 4.f, 6.f });
    const GeoAttribRampResult r = geoAttribRamp(d, rampVis());
    ASSERT_TRUE(r.ok()) << r.error;
    ASSERT_EQ(3u, r.colours.size());
    EXPECT_EQ(eGeoAttribClassPoint, r.elementClass);
    EXPECT_TRUE(r.hasRange);
    EXPECT_DOUBLE_EQ(2., r.rangeMin);
    EXPECT_DOUBLE_EQ(6., r.rangeMax);
    EXPECT_FLOAT_EQ(0.f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.5f, r.colours[1][1]);
    EXPECT_FLOAT_EQ(1.f, r.colours[2][2]);
}

TEST(GeoAttribRampTest, ConstantAutoRangeGivesTheMiddleColour)
{
    const GeoDetail d = floatPoints({ 3.f, 3.f, 3.f });
    GeoVisualiser v = rampVis();
    v.ramp = eGeoVisualiserRampBlueWhiteRed;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    for (const auto& c : r.colours) {
        EXPECT_FLOAT_EQ(1.f, c[0]);
        EXPECT_FLOAT_EQ(1.f, c[1]);
        EXPECT_FLOAT_EQ(1.f, c[2]);
    }
}

TEST(GeoAttribRampTest, MinMaxRangeWithClamp)
{
    const GeoDetail d = floatPoints({ -1.f, 0.f, 5.f, 10.f, 20.f });
    GeoVisualiser v = rampVis();
    v.rangeMode = eGeoVisualiserRangeMinMax;
    v.rangeMin = 0.;
    v.rangeMax = 10.;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_DOUBLE_EQ(0., r.rangeMin);
    EXPECT_DOUBLE_EQ(10., r.rangeMax);
    EXPECT_FLOAT_EQ(0.f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.f, r.colours[1][0]);
    EXPECT_FLOAT_EQ(0.5f, r.colours[2][0]);
    EXPECT_FLOAT_EQ(1.f, r.colours[3][0]);
    EXPECT_FLOAT_EQ(1.f, r.colours[4][0]);
}

TEST(GeoAttribRampTest, CenterWidthRange)
{
    const GeoDetail d = floatPoints({ 4.f, 5.f, 6.f });
    GeoVisualiser v = rampVis();
    v.rangeMode = eGeoVisualiserRangeCenterWidth;
    v.rangeCentre = 5.;
    v.rangeWidth = 2.;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_DOUBLE_EQ(4., r.rangeMin);
    EXPECT_DOUBLE_EQ(6., r.rangeMax);
    EXPECT_FLOAT_EQ(0.f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.5f, r.colours[1][0]);
    EXPECT_FLOAT_EQ(1.f, r.colours[2][0]);
}

TEST(GeoAttribRampTest, RollCyclicallyWrapsOutsideValues)
{
    const GeoDetail d = floatPoints({ 12.5f, -2.5f });
    GeoVisualiser v = rampVis();
    v.rangeMode = eGeoVisualiserRangeMinMax;
    v.rangeMin = 0.;
    v.rangeMax = 10.;
    v.outside = eGeoVisualiserOutsideRollCyclically;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FLOAT_EQ(0.25f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.75f, r.colours[1][0]);
}

TEST(GeoAttribRampTest, BlackOutKeepsInsideValuesOnly)
{
    const GeoDetail d = floatPoints({ 5.f, 11.f, -1.f });
    GeoVisualiser v = rampVis();
    v.rangeMode = eGeoVisualiserRangeMinMax;
    v.rangeMin = 0.;
    v.rangeMax = 10.;
    v.outside = eGeoVisualiserOutsideBlackOut;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FLOAT_EQ(0.5f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.f, r.colours[1][0]);
    EXPECT_FLOAT_EQ(0.f, r.colours[2][0]);
}

TEST(GeoAttribRampTest, VectorReductions)
{
    GeoDetailBuilder b;
    b.appendPoints(2);
    GeoAttribute& a = addAttr(b, eGeoAttribClassPoint, "w", eGeoStorageFloat32, 3);
    const float p0[3] = { 3.f, 4.f, 0.f };
    const float p1[3] = { 0.f, 0.f, 0.f };
    a.setTuple<float>(0, std::span<const float>(p0, 3));
    a.setTuple<float>(1, std::span<const float>(p1, 3));
    const GeoDetail d = b.finish();

    GeoVisualiser v = rampVis("w");
    v.rangeMode = eGeoVisualiserRangeMinMax;
    v.rangeMin = 0.;
    v.rangeMax = 10.;

    v.reduction = eGeoVisualiserReductionLength;
    GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FLOAT_EQ(0.5f, r.colours[0][0]);

    v.reduction = eGeoVisualiserReductionComponentX;
    r = geoAttribRamp(d, v);
    EXPECT_FLOAT_EQ(0.3f, r.colours[0][0]);

    v.reduction = eGeoVisualiserReductionComponentY;
    r = geoAttribRamp(d, v);
    EXPECT_FLOAT_EQ(0.4f, r.colours[0][0]);

    v.reduction = eGeoVisualiserReductionComponentZ;
    r = geoAttribRamp(d, v);
    EXPECT_FLOAT_EQ(0.f, r.colours[0][0]);

    v.reduction = eGeoVisualiserReductionComponentSum;
    r = geoAttribRamp(d, v);
    EXPECT_FLOAT_EQ(0.7f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.f, r.colours[1][0]);
}

TEST(GeoAttribRampTest, IntegerAttributesRampAsFloats)
{
    GeoDetailBuilder b;
    b.appendPoints(3);
    GeoAttribute& a = addAttr(b, eGeoAttribClassPoint, "n", eGeoStorageInt32, 1);
    a.set<std::int32_t>(0, 0);
    a.set<std::int32_t>(1, 5);
    a.set<std::int32_t>(2, 10);
    const GeoDetail d = b.finish();
    const GeoAttribRampResult r = geoAttribRamp(d, rampVis("n"));
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FLOAT_EQ(0.f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.5f, r.colours[1][0]);
    EXPECT_FLOAT_EQ(1.f, r.colours[2][0]);
}

TEST(GeoAttribRampTest, AsIsCopiesColoursAndGreysScalars)
{
    GeoDetailBuilder b;
    b.appendPoints(1);
    GeoAttribute& c = addAttr(b, eGeoAttribClassPoint, "Cd", eGeoStorageFloat32, 3);
    const float rgb[3] = { 0.1f, 0.2f, 0.3f };
    c.setTuple<float>(0, std::span<const float>(rgb, 3));
    GeoAttribute& s = addAttr(b, eGeoAttribClassPoint, "s", eGeoStorageFloat32, 1);
    s.set<float>(0, 0.6f);
    const GeoDetail d = b.finish();

    GeoVisualiser v = rampVis("Cd");
    v.colourMode = eGeoVisualiserColourAsIs;
    GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FALSE(r.hasRange);
    EXPECT_FLOAT_EQ(0.1f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.2f, r.colours[0][1]);
    EXPECT_FLOAT_EQ(0.3f, r.colours[0][2]);

    v.attribute = "s";
    r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_FLOAT_EQ(0.6f, r.colours[0][0]);
    EXPECT_FLOAT_EQ(0.6f, r.colours[0][1]);
    EXPECT_FLOAT_EQ(0.6f, r.colours[0][2]);
}

TEST(GeoAttribRampTest, AutoClassFindsTheClassTheAttributeLivesOn)
{
    GeoDetailBuilder b;
    b.appendPoints(3);
    const GeoOffset pts[3] = { 0, 1, 2 };
    b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(pts, 3));
    GeoAttribute& a = addAttr(b, eGeoAttribClassPrimitive, "pv", eGeoStorageFloat32, 1);
    a.set<float>(0, 1.f);
    const GeoDetail d = b.finish();
    const GeoAttribRampResult r = geoAttribRamp(d, rampVis("pv"));
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(eGeoAttribClassPrimitive, r.elementClass);
    EXPECT_EQ(1u, r.colours.size());
}

TEST(GeoAttribRampTest, DetailAttributeGivesOneColour)
{
    GeoDetailBuilder b;
    GeoAttribute& a = addAttr(b, eGeoAttribClassDetail, "dv", eGeoStorageFloat32, 1);
    a.set<float>(0, 2.f);
    const GeoDetail d = b.finish();
    GeoVisualiser v = rampVis("dv");
    v.attributeClass = eGeoVisualiserClassDetail;
    const GeoAttribRampResult r = geoAttribRamp(d, v);
    ASSERT_TRUE(r.ok()) << r.error;
    EXPECT_EQ(1u, r.colours.size());
}

TEST(GeoAttribRampTest, MissingOrStringAttributeIsAnError)
{
    GeoDetailBuilder b;
    b.appendPoints(2);
    addAttr(b, eGeoAttribClassPoint, "name", eGeoStorageString, 1);
    const GeoDetail d = b.finish();

    GeoAttribRampResult r = geoAttribRamp(d, rampVis("nope"));
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(r.colours.empty());

    r = geoAttribRamp(d, rampVis("name"));
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(r.colours.empty());
}

TEST(GeoAttribRampTest, RampPresetsInterpolateBetweenKeys)
{
    EXPECT_FLOAT_EQ(0.f, geoVisualiserRampColour(eGeoVisualiserRampGrey, 0.)[0]);
    EXPECT_FLOAT_EQ(0.25f, geoVisualiserRampColour(eGeoVisualiserRampGrey, 0.25)[1]);
    EXPECT_FLOAT_EQ(1.f, geoVisualiserRampColour(eGeoVisualiserRampGrey, 2.)[2]);
    const PXR_NS::GfVec3f blue = geoVisualiserRampColour(eGeoVisualiserRampBlueWhiteRed, 0.);
    EXPECT_FLOAT_EQ(1.f, blue[2]);
    EXPECT_FLOAT_EQ(0.f, blue[0]);
    const PXR_NS::GfVec3f red = geoVisualiserRampColour(eGeoVisualiserRampBlueWhiteRed, 1.);
    EXPECT_FLOAT_EQ(1.f, red[0]);
    EXPECT_FLOAT_EQ(0.f, red[2]);
    EXPECT_FLOAT_EQ(0.f, geoVisualiserRampColour(eGeoVisualiserRampInfraRed, 0.)[0]);
    EXPECT_FLOAT_EQ(1.f, geoVisualiserRampColour(eGeoVisualiserRampInfraRed, 1.)[1]);
    EXPECT_FLOAT_EQ(0.993f, geoVisualiserRampColour(eGeoVisualiserRampViridis, 1.)[0]);
}

TEST(GeoAttribRampTest, OneMillionPointsGiveOneMillionColours)
{
    const GeoIndex n = 1000000;
    GeoDetailBuilder b;
    b.appendPoints(n);
    GeoAttribute& a = addAttr(b, eGeoAttribClassPoint, "v", eGeoStorageFloat32, 1);
    a.visitPagesForWriting<float>([](const GeoMutablePageView<float>& page) {
        for (std::size_t i = 0; i < page.count; ++i) {
            page.values[i] = static_cast<float>(page.firstOffset + i);
        }
    });
    const GeoDetail d = b.finish();
    const GeoAttribRampResult r = geoAttribRamp(d, rampVis());
    ASSERT_TRUE(r.ok()) << r.error;
    ASSERT_EQ(static_cast<std::size_t>(n), r.colours.size());
    EXPECT_DOUBLE_EQ(0., r.rangeMin);
    EXPECT_DOUBLE_EQ(static_cast<double>(n - 1), r.rangeMax);
    EXPECT_FLOAT_EQ(0.f, r.colours.front()[0]);
    EXPECT_FLOAT_EQ(1.f, r.colours.back()[0]);
}

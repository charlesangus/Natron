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
#include <cstdint>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoGroupSummary.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_USING

namespace {

// Six points, two triangles: point groups "corners" (0 1 2 3) and "apex" (4), primitive group
// "first" (0), an edge group "rim" of two edges and a primitive name attribute.
GeoDetail
labelledDetail()
{
    GeoDetailBuilder builder;
    const GeoOffset p0 = builder.appendPoints(6);
    const std::array<GeoOffset, 3> a = { p0, p0 + 1, p0 + 2 };
    const std::array<GeoOffset, 3> b = { p0 + 3, p0 + 4, p0 + 5 };
    const GeoOffset first = builder.appendPrimitive(eGeoPrimitivePolygon, a);
    const GeoOffset second = builder.appendPrimitive(eGeoPrimitivePolygon, b);

    GeoElementGroup& corners = builder.addGroup(eGeoAttribClassPoint, "corners");
    for (GeoOffset i = 0; i < 4; ++i) {
        corners.add(p0 + i);
    }
    builder.addGroup(eGeoAttribClassPoint, "apex").add(p0 + 4);
    builder.addGroup(eGeoAttribClassPrimitive, "first").add(first);
    GeoEdgeGroup& rim = builder.addEdgeGroup("rim");
    rim.add(p0, p0 + 1);
    rim.add(p0 + 1, p0 + 2);

    GeoAttributeDesc desc;
    desc.name = "name";
    desc.storage = eGeoStorageString;
    GeoAttribute& name = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    name.setString(std::size_t(first), "/geo/left side");
    name.setString(std::size_t(second), "/geo/right");

    return builder.finish();
}

} // namespace

TEST(GeoGroupSummaryTest, ListsGroupsPerClassWithCounts)
{
    const GeoGroupSummary summary = geoSummarizeGroups(labelledDetail(), true);

    ASSERT_EQ(std::size_t(2), summary.points.size());
    EXPECT_EQ("apex", summary.points[0].name);
    EXPECT_EQ(1, summary.points[0].count);
    EXPECT_EQ("corners", summary.points[1].name);
    EXPECT_EQ(4, summary.points[1].count);

    ASSERT_EQ(std::size_t(1), summary.primitives.size());
    EXPECT_EQ("first", summary.primitives[0].name);
    EXPECT_EQ(1, summary.primitives[0].count);

    ASSERT_EQ(std::size_t(1), summary.edges.size());
    EXPECT_EQ("rim", summary.edges[0].name);
    EXPECT_EQ(2, summary.edges[0].count);
}

TEST(GeoGroupSummaryTest, ListsNameValuesOfTheirClass)
{
    const GeoGroupSummary summary = geoSummarizeGroups(labelledDetail(), true);

    const GeoAttributeValueSummary* names = summary.findValues(eGeoAttribClassPrimitive, "name");
    ASSERT_TRUE(names != NULL);
    EXPECT_FALSE(names->truncated);
    ASSERT_EQ(std::size_t(2), names->values.size());
    EXPECT_EQ("/geo/left side", names->values[0].name);
    EXPECT_EQ(1, names->values[0].count);
    EXPECT_EQ("/geo/right", names->values[1].name);
    EXPECT_EQ(1, names->values[1].count);

    EXPECT_TRUE(summary.findValues(eGeoAttribClassPoint, "name") == NULL);
    EXPECT_TRUE(summary.findValues(eGeoAttribClassPrimitive, "path") == NULL);
}

TEST(GeoGroupSummaryTest, ValuesAreLeftOutOnRequestAndCapped)
{
    EXPECT_TRUE(geoSummarizeGroups(labelledDetail(), false).values.empty());

    const GeoGroupSummary capped = geoSummarizeGroups(labelledDetail(), true, 1);
    const GeoAttributeValueSummary* names = capped.findValues(eGeoAttribClassPrimitive, "name");
    ASSERT_TRUE(names != NULL);
    EXPECT_TRUE(names->truncated);
    ASSERT_EQ(std::size_t(1), names->values.size());
    EXPECT_EQ("/geo/left side", names->values[0].name);
}

TEST(GeoGroupSummaryTest, ValueTermsAreQuotedWhenTheParserNeedsIt)
{
    EXPECT_EQ("@name=/geo/right", geoAttributeValueTerm("name", "/geo/right"));
    EXPECT_EQ("@path=\"/a b\"", geoAttributeValueTerm("path", "/a b"));
    EXPECT_EQ("@name='say \"hi\"'", geoAttributeValueTerm("name", "say \"hi\""));
}

TEST(GeoGroupSummaryTest, ValuesNoTermSelectsAloneHaveNoTerm)
{
    EXPECT_EQ("", geoAttributeValueTerm("name", "it's \"x\""));
    EXPECT_EQ("", geoAttributeValueTerm("name", "/geo/*"));
    EXPECT_EQ("", geoAttributeValueTerm("path", "/a?b"));
    EXPECT_EQ("", geoAttributeValueTerm("path", "/a b*"));
}

class GeoGroupSummaryNodeTest
    : public BaseTest {
};

TEST_F(GeoGroupSummaryNodeTest, GeoTransformGroupCarriesTheHint)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRANSFORM));
    ASSERT_TRUE(transform != NULL);

    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(transform->getKnobByName(kGeoTransformParamGroup));
    ASSERT_TRUE(group != NULL);
    EXPECT_TRUE(group->hasGeoGroupHint());
    EXPECT_EQ(std::string(kGeoTransformParamGroupType), group->getGeoGroupTypeKnob());
    EXPECT_EQ(0, group->getGeoGroupInput());
    EXPECT_EQ(unsigned(eGeoGroupClassPoints | eGeoGroupClassPrimitives | eGeoGroupClassEdges), group->getGeoGroupClasses());

    transform->destroyNode(false, false);
}

TEST_F(GeoGroupSummaryNodeTest, TheNodeKeepsTheSummaryOfItsLastDetail)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRANSFORM));
    ASSERT_TRUE(transform != NULL);
    EXPECT_TRUE(transform->getLastGeometrySummary() == NULL);

    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(labelledDetail());
    transform->recordGeometryOutput(detail);
    const GeoGroupSummaryConstPtr summary = transform->getLastGeometrySummary();
    ASSERT_TRUE(summary != NULL);
    EXPECT_EQ(std::size_t(2), summary->points.size());

    transform->recordGeometryOutput(detail);
    EXPECT_EQ(summary.get(), transform->getLastGeometrySummary().get());

    transform->recordGeometryOutput(std::make_shared<const GeoDetail>(GeoDetail()));
    ASSERT_TRUE(transform->getLastGeometrySummary() != NULL);
    EXPECT_TRUE(transform->getLastGeometrySummary()->points.empty());

    transform->destroyNode(false, false);
}

TEST_F(GeoGroupSummaryNodeTest, LoopIterationsAndSolverStepsAreNotSummarised)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    ASSERT_TRUE(source != NULL);
    const EffectInstancePtr effect = source->getEffectInstance();

    const RenderContextPtr iteration = RenderContext::Builder().set(RenderContextName::loop("iteration"), RenderContextValue(std::int64_t(2))).build();
    const RenderContextPtr step = RenderContext::Builder().set(RenderContextName::oneUse("solver", "previous"), RenderContextValue(1.)).build();
    for (const RenderContextPtr& context : { iteration, step }) {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  effect->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), true, context), &detail, &error));
        EXPECT_TRUE(detail != NULL);
        EXPECT_TRUE(source->getLastGeometrySummary() == NULL);
    }

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              effect->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0), true), &detail, &error));
    EXPECT_TRUE(source->getLastGeometrySummary() != NULL);

    source->destroyNode(false, false);
}

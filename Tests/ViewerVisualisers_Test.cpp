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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerVisualisers.h"

NATRON_NAMESPACE_USING

namespace {

class ViewerVisualisersTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    NodePtr createViewer()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
    }
};

ViewerInstance*
viewerOf(const NodePtr& node)
{
    return node ? dynamic_cast<ViewerInstance*>(node->getEffectInstance().get()) : 0;
}

GeoVisualiser
colourVisualiser(const std::string& name,
                 bool active)
{
    GeoVisualiser v;
    v.name = name;
    v.active = active;
    v.type = eGeoVisualiserColour;
    v.attribute = "Cd";
    return v;
}

GeoVisualiser
customVisualiser()
{
    GeoVisualiser v;
    v.name = "speed";
    v.active = false;
    v.type = eGeoVisualiserMarker;
    v.attribute = "v";
    v.attributeClass = eGeoVisualiserClassVertex;
    v.colourMode = eGeoVisualiserColourAsIs;
    v.rangeMode = eGeoVisualiserRangeCenterWidth;
    v.rangeMin = -2.5;
    v.rangeMax = 7.25;
    v.rangeCentre = 1.5;
    v.rangeWidth = 4.;
    v.outside = eGeoVisualiserOutsideBlackOut;
    v.reduction = eGeoVisualiserReductionComponentSum;
    v.ramp = eGeoVisualiserRampBlueWhiteRed;
    v.markerStyle = eGeoVisualiserMarkerVector;
    v.vectorColour = eGeoVisualiserVectorColourRampedLength;
    v.fixedColour = { 0.25f, 0.5f, 0.75f };
    v.visibility = eViewerMarkerVisibilityNearPointer;
    return v;
}

} // namespace

TEST(ViewerVisualisersJson, EveryFieldRoundTrips)
{
    GeoVisualiser second = customVisualiser();
    second.name = "other";
    second.type = eGeoVisualiserColour;
    second.attributeClass = eGeoVisualiserClassPrimitive;
    second.rangeMode = eGeoVisualiserRangeMinMax;
    second.outside = eGeoVisualiserOutsideRollCyclically;
    second.reduction = eGeoVisualiserReductionComponentZ;
    second.ramp = eGeoVisualiserRampViridis;
    second.visibility = eViewerMarkerVisibilitySelectedOnly;
    const std::vector<GeoVisualiser> list = { customVisualiser(), second, GeoVisualiser() };

    const std::vector<GeoVisualiser> parsed = geoVisualisersFromJson(geoVisualisersToJson(list));
    EXPECT_TRUE(parsed == list);
}

TEST(ViewerVisualisersJson, UnknownFieldsAreIgnoredAndMissingOnesDefault)
{
    const std::vector<GeoVisualiser> parsed = geoVisualisersFromJson(
        R"([{"name":"a","attribute":"P","future":{"x":1},"ramp":"viridis","type":"nonsense"}, 3, {}])");
    ASSERT_EQ(parsed.size(), std::size_t(2));
    GeoVisualiser expected;
    expected.name = "a";
    expected.attribute = "P";
    expected.ramp = eGeoVisualiserRampViridis;
    EXPECT_TRUE(parsed[0] == expected);
    EXPECT_TRUE(parsed[1] == GeoVisualiser());

    EXPECT_TRUE(geoVisualisersFromJson("").empty());
    EXPECT_TRUE(geoVisualisersFromJson("{\"name\":\"a\"}").empty());
}

TEST(ViewerVisualisersJson, FirstActiveColourVisualiserSkipsInactiveAndMarkers)
{
    GeoVisualiser marker = colourVisualiser("marker", true);
    marker.type = eGeoVisualiserMarker;
    const std::vector<GeoVisualiser> list = {
        colourVisualiser("off", false),
        marker,
        colourVisualiser("first", true),
        colourVisualiser("second", true),
    };
    const std::optional<GeoVisualiser> picked = firstActiveColourVisualiser(list);
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(picked->name, std::string("first"));

    EXPECT_FALSE(firstActiveColourVisualiser({ colourVisualiser("off", false), marker }).has_value());
    EXPECT_FALSE(firstActiveColourVisualiser({}).has_value());
}

TEST_F(ViewerVisualisersTest, KnobsExistWithDefaults)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    KnobBoolPtr show = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kViewerParamShowVisualisers));
    ASSERT_TRUE(bool(show));
    EXPECT_TRUE(show->getValue());
    EXPECT_EQ(show->getLabel(), std::string("Show Visualisers"));
    EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kViewerParamVisualisers))));
    EXPECT_TRUE(viewer->getVisualisers().empty());
    EXPECT_TRUE(viewer->getShowVisualisers());
    EXPECT_FALSE(viewer->surfaceColourVisualiser().has_value());
}

TEST_F(ViewerVisualisersTest, SurfaceColourVisualiserFollowsTheKnob)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kViewerParamVisualisers));
    ASSERT_TRUE(bool(knob));

    const std::vector<GeoVisualiser> list = { colourVisualiser("off", false), colourVisualiser("first", true), colourVisualiser("second", true) };
    knob->setValue(geoVisualisersToJson(list));
    EXPECT_TRUE(viewer->getVisualisers() == list);
    const std::optional<GeoVisualiser> picked = viewer->surfaceColourVisualiser();
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(picked->name, std::string("first"));
}

TEST_F(ViewerVisualisersTest, KnobValuesSurviveProjectSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    const std::string nodeName = node->getScriptName_mt_safe();
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kViewerParamVisualisers));
    KnobBoolPtr show = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kViewerParamShowVisualisers));
    ASSERT_TRUE(bool(knob) && bool(show));

    const std::vector<GeoVisualiser> list = { customVisualiser(), colourVisualiser("c", true) };
    knob->setValue(geoVisualisersToJson(list));
    show->setValue(false);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-visualisers.ntp");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    node.reset();
    knob.reset();
    show.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(nodeName);
    ASSERT_TRUE(bool(loaded));
    ViewerInstance* viewer = viewerOf(loaded);
    ASSERT_TRUE(viewer != 0);
    EXPECT_TRUE(viewer->getVisualisers() == list);
    EXPECT_FALSE(viewer->getShowVisualisers());
}

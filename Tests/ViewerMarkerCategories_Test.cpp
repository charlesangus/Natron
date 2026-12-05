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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerMarkers.h"

NATRON_NAMESPACE_USING

namespace {

class ViewerMarkerCategoriesTest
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

template <class K>
std::shared_ptr<K>
knobOf(const NodePtr& node,
       const std::string& name)
{
    return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
}

} // namespace

TEST_F(ViewerMarkerCategoriesTest, EveryMarkerKnobExistsOncePerCategory)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));

    const std::vector<std::string> names = viewerMarkerKnobNames();
    const std::set<std::string> unique(names.begin(), names.end());
    EXPECT_EQ(names.size(), unique.size());
    for (const std::string& name : names) {
        EXPECT_TRUE(bool(node->getKnobByName(name))) << name;
    }
    EXPECT_TRUE(bool(knobOf<KnobBool>(node, "pointMarkers")));
    EXPECT_TRUE(bool(knobOf<KnobBool>(node, "hullsSelected")));
    EXPECT_TRUE(bool(knobOf<KnobChoice>(node, "vertexNumbersVisibilityTemplate")));
    EXPECT_TRUE(bool(knobOf<KnobDouble>(node, "pointSizeGhost")));
    EXPECT_TRUE(bool(knobOf<KnobInt>(node, "labelSize")));
    EXPECT_TRUE(bool(knobOf<KnobBool>(node, "useDisplayedSettingsSelected")));
    EXPECT_TRUE(bool(knobOf<KnobChoice>(node, kViewerParamMarkerCategory)));
}

TEST_F(ViewerMarkerCategoriesTest, SelectedPointSizeDoublesSelectedPointWidth)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    KnobDoublePtr pointSize = knobOf<KnobDouble>(node, "pointSize");
    KnobDoublePtr pointSizeSelected = knobOf<KnobDouble>(node, "pointSizeSelected");
    KnobBoolPtr useDisplayed = knobOf<KnobBool>(node, "useDisplayedSettingsSelected");
    ASSERT_TRUE(bool(pointSize) && bool(pointSizeSelected) && bool(useDisplayed));
    EXPECT_TRUE(useDisplayed->getValue());

    pointSize->setValue(1.);
    pointSizeSelected->setValue(2.);
    // Taking the Displayed settings, the selected points are drawn at the Displayed size.
    const float automatic = 0.004f;
    ViewerMarkerOptions options = viewer->getMarkerOptions();
    EXPECT_FLOAT_EQ(viewerMarkerPointWidth(options.resolved(eViewerMarkerCategorySelected), automatic, true),
                    viewerMarkerPointWidth(options.resolved(eViewerMarkerCategoryDisplayed), automatic, true));

    useDisplayed->setValue(false);
    options = viewer->getMarkerOptions();
    const float displayed = viewerMarkerPointWidth(options.resolved(eViewerMarkerCategoryDisplayed), automatic, true);
    const float selected = viewerMarkerPointWidth(options.resolved(eViewerMarkerCategorySelected), automatic, true);
    EXPECT_FLOAT_EQ(displayed, automatic * 2.f);
    EXPECT_FLOAT_EQ(selected, displayed * 2.f);
}

TEST_F(ViewerMarkerCategoriesTest, TemplateUsingDisplayedSettingsReturnsDisplayedValues)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    knobOf<KnobBool>(node, "pointNumbers")->setValue(true);
    knobOf<KnobChoice>(node, "pointNumbersVisibility")->setValue(int(eViewerMarkerVisibilityNearPointer));
    knobOf<KnobDouble>(node, "lineSize")->setValue(3.);
    knobOf<KnobInt>(node, "labelSize")->setValue(20);
    // The Template category's own settings, which Use Displayed Settings hides.
    knobOf<KnobBool>(node, "hullsTemplate")->setValue(true);
    knobOf<KnobDouble>(node, "lineSizeTemplate")->setValue(5.);
    ASSERT_TRUE(knobOf<KnobBool>(node, "useDisplayedSettingsTemplate")->getValue());

    ViewerMarkerOptions options = viewer->getMarkerOptions();
    const ViewerMarkerSettings& displayed = options.categories[eViewerMarkerCategoryDisplayed];
    EXPECT_TRUE(options.resolved(eViewerMarkerCategoryTemplate) == displayed);
    EXPECT_TRUE(displayed.shown[eViewerMarkerPointNumbers]);
    EXPECT_EQ(displayed.visibility[eViewerMarkerPointNumbers], eViewerMarkerVisibilityNearPointer);
    EXPECT_DOUBLE_EQ(displayed.lineSize, 3.);
    EXPECT_EQ(displayed.labelSize, 20);

    knobOf<KnobBool>(node, "useDisplayedSettingsTemplate")->setValue(false);
    options = viewer->getMarkerOptions();
    const ViewerMarkerSettings& own = options.resolved(eViewerMarkerCategoryTemplate);
    EXPECT_TRUE(own.shown[eViewerMarkerHulls]);
    EXPECT_FALSE(own.shown[eViewerMarkerPointNumbers]);
    EXPECT_DOUBLE_EQ(own.lineSize, 5.);
}

TEST_F(ViewerMarkerCategoriesTest, SetMarkerOptionsRoundTrips)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    ViewerMarkerOptions options;
    options.categories[eViewerMarkerCategoryGhost].shown[eViewerMarkerVertexMarkers] = true;
    options.categories[eViewerMarkerCategoryGhost].visibility[eViewerMarkerVertexMarkers] = eViewerMarkerVisibilitySelectedOnly;
    options.categories[eViewerMarkerCategoryGhost].vectorScale = 4.;
    options.useDisplayed[eViewerMarkerCategoryGhost] = false;
    options.categories[eViewerMarkerCategoryDisplayed].normalScale = 0.5;
    viewer->setMarkerOptions(options);

    EXPECT_TRUE(viewer->getMarkerOptions() == options);
    EXPECT_TRUE(knobOf<KnobBool>(node, "vertexMarkersGhost")->getValue());
    EXPECT_DOUBLE_EQ(knobOf<KnobDouble>(node, "normalScale")->getValue(), 0.5);
}

TEST_F(ViewerMarkerCategoriesTest, MarkerCategoryReadsTheChoice)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    EXPECT_EQ(viewer->getMarkerCategory(), eViewerMarkerCategoryDisplayed);
    knobOf<KnobChoice>(node, kViewerParamMarkerCategory)->setValue(int(eViewerMarkerCategoryTemplate));
    EXPECT_EQ(viewer->getMarkerCategory(), eViewerMarkerCategoryTemplate);
}

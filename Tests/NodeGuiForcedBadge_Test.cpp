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
#include <memory>
#include <string>

#include <QFontMetricsF>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QTextLayout>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"

#include "Gui/NodeGui.h"

NATRON_NAMESPACE_USING

namespace {

class NodeGuiForcedBadgeTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodeCollectionPtr root() const
    {
        return _app->getProject();
    }

    static NodeCollectionPtr interior(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    NodePtr create(const char* pluginID,
                   const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return _app->createNode(args);
    }

    static QString labelled(const NodePtr& node,
                            const std::string& text)
    {
        return QString::fromUtf8(node->getLabel().c_str()) + QString::fromUtf8(": ") + QString::fromUtf8(text.c_str());
    }

    AppInstancePtr _app;
};

TEST_F(NodeGuiForcedBadgeTest, PlainNodeShowsItsOwnText)
{
    NodePtr node = create(PLUGINID_NATRON_DOT, root());
    ASSERT_TRUE(bool(node));
    node->setForcedGpuPlacementFallback("no GPU device");

    const std::string text = node->getForcedGpuFallbackText();
    EXPECT_FALSE(text.empty());
    EXPECT_EQ(QString::fromUtf8(text.c_str()), NodeGui::forcedFallbackBadgeText(node));
    EXPECT_EQ(QString::fromUtf8(text.c_str()), NodeGui::forcedFallbackBadgeToolTip(node));
}

TEST_F(NodeGuiForcedBadgeTest, AutoNodeHasNoBadge)
{
    NodePtr node = create(PLUGINID_NATRON_DOT, root());
    ASSERT_TRUE(bool(node));

    EXPECT_TRUE(NodeGui::forcedFallbackBadgeText(node).isEmpty());
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeToolTip(node).isEmpty());
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeText(NodePtr()).isEmpty());
}

TEST_F(NodeGuiForcedBadgeTest, GroupShowsTheFirstFallingBackChildPrefixed)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr quiet = create(PLUGINID_NATRON_DOT, interior(group));
    NodePtr child = create(PLUGINID_NATRON_DOT, interior(group));
    ASSERT_TRUE(quiet && child);
    child->setForcedGpuPlacementFallback("no GPU device");

    const std::string text = child->getForcedGpuFallbackText();
    EXPECT_EQ(labelled(child, text), NodeGui::forcedFallbackBadgeText(group));
    EXPECT_EQ(labelled(child, text), NodeGui::forcedFallbackBadgeToolTip(group));
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeText(quiet).isEmpty());
}

TEST_F(NodeGuiForcedBadgeTest, GroupsOwnTextWinsOverItsChildren)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr child = create(PLUGINID_NATRON_DOT, interior(group));
    ASSERT_TRUE(bool(child));
    group->setForcedGpuPlacementFallback("group reason");
    child->setForcedGpuPlacementFallback("child reason");

    EXPECT_EQ(QString::fromUtf8(group->getForcedGpuFallbackText().c_str()), NodeGui::forcedFallbackBadgeText(group));
    const QStringList lines = NodeGui::forcedFallbackBadgeToolTip(group).split(QLatin1Char('\n'));
    EXPECT_EQ(2, lines.size());
}

TEST_F(NodeGuiForcedBadgeTest, NestedGroupReachesTheDeepestFallingBackNode)
{
    NodePtr outer = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(outer));
    NodePtr inner = create(PLUGINID_NATRON_GROUP, interior(outer));
    ASSERT_TRUE(bool(inner));
    NodePtr leaf = create(PLUGINID_NATRON_DOT, interior(inner));
    ASSERT_TRUE(bool(leaf));
    leaf->setForcedGpuPlacementFallback("no GPU device");

    const std::string text = leaf->getForcedGpuFallbackText();
    EXPECT_EQ(labelled(leaf, text), NodeGui::forcedFallbackBadgeText(outer));
    EXPECT_EQ(labelled(leaf, text), NodeGui::forcedFallbackBadgeText(inner));
}

TEST_F(NodeGuiForcedBadgeTest, DeviceBadgesSitBesideThePassThroughBadgeAndOffTheTemplateOne)
{
    const double diameter = NodeGui::placementBadgeDiameter();
    const double templateDisc = NodeGui::templateBadgeDiameter();
    const double templateDiameter = templateDisc + std::max(1., templateDisc / 16.);
    const QRectF narrowestNode(0., 0., 80., 30.);
    const QPointF passThrough = narrowestNode.bottomRight();
    const QPointF first = NodeGui::placementBadgeCenter(narrowestNode, diameter, 0);
    const QPointF second = NodeGui::placementBadgeCenter(narrowestNode, diameter, 1);

    EXPECT_DOUBLE_EQ(narrowestNode.bottom(), first.y());
    EXPECT_DOUBLE_EQ(narrowestNode.bottom(), second.y());
    EXPECT_DOUBLE_EQ(diameter, passThrough.x() - first.x());
    EXPECT_DOUBLE_EQ(diameter, first.x() - second.x());

    const double templateRight = narrowestNode.center().x() + templateDiameter / 2.;
    EXPECT_GT(second.x() - diameter / 2., templateRight);
}

TEST_F(NodeGuiForcedBadgeTest, DeviceBadgeIsAFlatRimmedDiscOfTheAskedDiameter)
{
    const PlacementBadgeEnum states[] = { ePlacementBadgeAuto, ePlacementBadgeForced, ePlacementBadgeFallback };
    QStringList fills;
    for (int i = 0; i < 3; ++i) {
        const NodeGuiDecorations::Badge badge = NodeGuiDecorations::makePlacementBadge(QString::fromUtf8("C"), states[i], QPointF(5., 7.), 10.);
        EXPECT_EQ((int)Qt::SolidPattern, (int)badge.ellipseBrush.style());
        EXPECT_NE((int)Qt::NoPen, (int)badge.ellipsePen.style());
        EXPECT_LT(badge.ellipsePen.color().lightness(), badge.ellipseBrush.color().lightness());
        EXPECT_DOUBLE_EQ(10., badge.ellipseRect.width() + badge.ellipsePen.widthF());
        EXPECT_DOUBLE_EQ(5., badge.ellipseRect.center().x());
        EXPECT_DOUBLE_EQ(7., badge.ellipseRect.center().y());
        EXPECT_TRUE(badge.hasText);
        fills << badge.ellipseBrush.color().name();
    }
    EXPECT_EQ(0, fills.removeDuplicates());
}

TEST_F(NodeGuiForcedBadgeTest, DeviceBadgeLetterSitsInsideTheDiscWithMargin)
{
    const double diameters[] = { 8., 10., 15., 24., 60. };
    const char* letters[] = { "C", "G" };
    for (int d = 0; d < 5; ++d) {
        for (int l = 0; l < 2; ++l) {
            const NodeGuiDecorations::Badge badge = NodeGuiDecorations::makePlacementBadge(QString::fromUtf8(letters[l]), ePlacementBadgeForced, QPointF(3., 4.), diameters[d]);
            ASSERT_TRUE(badge.hasTextFont);
            QTextLayout layout(badge.text, badge.textFont);
            layout.beginLayout();
            layout.createLine();
            layout.endLayout();
            QRectF ink = QFontMetricsF(badge.textFont).tightBoundingRect(badge.text);
            ink.translate(0., layout.lineAt(0).ascent());
            const QRectF drawn(badge.textPos + ink.topLeft() * badge.textScale, ink.size() * badge.textScale);
            const QRectF disc = badge.ellipseRect;
            EXPECT_TRUE(disc.contains(drawn));
            EXPECT_LE(drawn.height(), 0.6 * disc.height());
            EXPECT_NEAR(disc.center().x(), drawn.center().x(), 1e-6);
            EXPECT_NEAR(disc.center().y(), drawn.center().y(), 1e-6);
        }
    }
}

TEST_F(NodeGuiForcedBadgeTest, ClearedStateHasNoBadge)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr child = create(PLUGINID_NATRON_DOT, interior(group));
    ASSERT_TRUE(bool(child));
    child->setForcedGpuPlacementFallback("no GPU device");
    ASSERT_FALSE(NodeGui::forcedFallbackBadgeText(group).isEmpty());

    child->setForcedGpuPlacementFallback(std::string());
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeText(child).isEmpty());
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeText(group).isEmpty());
    EXPECT_TRUE(NodeGui::forcedFallbackBadgeToolTip(group).isEmpty());
}

} // namespace

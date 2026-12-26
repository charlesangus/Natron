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

#include "Global/Macros.h"

#include <cmath>

#include <QPainterPath>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>

#include <gtest/gtest.h>

#include "Gui/NodeShape.h"

NATRON_NAMESPACE_USING

namespace {

double
pathArea(const QPainterPath& path)
{
    const QPolygonF polygon = path.toFillPolygon();
    double twiceArea = 0.;

    for (int i = 0; i < polygon.size(); ++i) {
        const QPointF& p = polygon[i];
        const QPointF& q = polygon[(i + 1) % polygon.size()];
        twiceArea += p.x() * q.y() - q.x() * p.y();
    }

    return std::abs(twiceArea) / 2.;
}

double
distance(const QPointF& a,
         const QPointF& b)
{
    return std::sqrt(QPointF::dotProduct(a - b, a - b));
}

const QRectF kWide(10., 20., 100., 40.);
const QRectF kSquare(-30., -30., 60., 60.);

} // anon namespace

TEST(NodeShape, CornerRadiusClampsToTheRect)
{
    EXPECT_DOUBLE_EQ(0., NodeShape::Body(NodeShape::eBodyRect).cornerRadius(kWide));
    EXPECT_DOUBLE_EQ(6., NodeShape::Body(NodeShape::eBodyRounded, 6.).cornerRadius(kWide));
    EXPECT_DOUBLE_EQ(20., NodeShape::Body(NodeShape::eBodyRounded, 50.).cornerRadius(kWide));
    EXPECT_DOUBLE_EQ(20., NodeShape::Body(NodeShape::eBodyPill).cornerRadius(kWide));
    EXPECT_DOUBLE_EQ(30., NodeShape::Body(NodeShape::eBodyCircle).cornerRadius(kSquare));
    EXPECT_DOUBLE_EQ(6., NodeShape::Body(NodeShape::eBodyRounded, 3.).scaled(2.).cornerRadius(kWide));
}

TEST(NodeShape, PathAreaMatchesTheBody)
{
    // Filling flattens the curves into a polygon inside them, a little under the true area.
    const double pi = 3.14159265358979323846;
    const double rounded = 100. * 40. - (4. - pi) * 6. * 6.;
    const double pill = 60. * 40. + pi * 20. * 20.;
    const double circle = pi * 30. * 30.;

    EXPECT_NEAR(100. * 40., pathArea(NodeShape::Body(NodeShape::eBodyRect).path(kWide)), 1e-6);
    EXPECT_NEAR(rounded, pathArea(NodeShape::Body(NodeShape::eBodyRounded, 6.).path(kWide)), rounded * 0.01);
    EXPECT_NEAR(pill, pathArea(NodeShape::Body(NodeShape::eBodyPill).path(kWide)), pill * 0.01);
    EXPECT_NEAR(circle, pathArea(NodeShape::Body(NodeShape::eBodyCircle).path(kSquare)), circle * 0.01);

    const double insetPill = 60. * 38. + pi * 19. * 19.;
    EXPECT_NEAR(insetPill, pathArea(NodeShape::Body(NodeShape::eBodyPill).path(kWide, 1.)), insetPill * 0.01);
    EXPECT_TRUE(NodeShape::Body(NodeShape::eBodyPill).path(QRectF(0., 0., 2., 2.), 1.).isEmpty());
}

TEST(NodeShape, ContainsFollowsTheOutline)
{
    const NodeShape::Body rect(NodeShape::eBodyRect);
    const NodeShape::Body pill(NodeShape::eBodyPill);
    const NodeShape::Body circle(NodeShape::eBodyCircle);
    const QPointF wideCorner(kWide.left() + 1., kWide.top() + 1.);
    const QPointF squareCorner(kSquare.left() + 2., kSquare.top() + 2.);

    EXPECT_TRUE(rect.contains(kWide, wideCorner));
    EXPECT_FALSE(pill.contains(kWide, wideCorner));
    EXPECT_TRUE(pill.contains(kWide, kWide.center()));
    EXPECT_TRUE(pill.contains(kWide, QPointF(kWide.left() + 1., kWide.center().y())));
    EXPECT_FALSE(circle.contains(kSquare, squareCorner));
    EXPECT_TRUE(circle.contains(kSquare, QPointF(29., 0.)));
    EXPECT_FALSE(circle.contains(kSquare, QPointF(31., 0.)));
    EXPECT_TRUE(circle.contains(kSquare, QPointF(31., 0.), 2.));
    EXPECT_FALSE(rect.contains(kWide, QPointF(kWide.right() + 3., kWide.center().y())));
    EXPECT_TRUE(rect.contains(kWide, QPointF(kWide.right() + 3., kWide.top() - 3.), 5.));
    EXPECT_FALSE(pill.contains(kWide, QPointF(kWide.left() - 3., kWide.top() - 3.), 5.));
}

TEST(NodeShape, ExitLiesOnTheOutline)
{
    const QPointF centre = kWide.center();

    // Straight through a flat side every body leaves where the rect does.
    const QPointF top(centre.x(), kWide.top());
    EXPECT_NEAR(0., distance(top, NodeShape::Body(NodeShape::eBodyRect).exit(kWide, centre, top)), 1e-9);
    EXPECT_NEAR(0., distance(top, NodeShape::Body(NodeShape::eBodyPill).exit(kWide, centre, top)), 1e-9);

    // Towards the rect's corner, a pill leaves through its end cap.
    const QPointF corner = kWide.topLeft();
    const QPointF pillExit = NodeShape::Body(NodeShape::eBodyPill).exit(kWide, centre, corner);
    const QPointF capCentre(kWide.left() + 20., centre.y());
    EXPECT_NEAR(20., distance(pillExit, capCentre), 1e-6);
    EXPECT_GT(pillExit.x(), corner.x());
    EXPECT_GT(pillExit.y(), corner.y());

    const NodeShape::Body rounded(NodeShape::eBodyRounded, 6.);
    const QPointF roundedExit = rounded.exit(kWide, centre, corner);
    const QPointF arcCentre(kWide.left() + 6., kWide.top() + 6.);
    EXPECT_NEAR(6., distance(roundedExit, arcCentre), 1e-6);

    const NodeShape::Body rect(NodeShape::eBodyRect);
    EXPECT_NEAR(0., distance(corner, rect.exit(kWide, centre, corner)), 1e-9);

    // Along any direction a circle's exit is one radius from its centre.
    const NodeShape::Body circle(NodeShape::eBodyCircle);
    const QPointF squareCentre = kSquare.center();
    const QPointF directions[] = {
        QPointF(30., 0.),
        QPointF(30., 30.),
        QPointF(-30., 12.),
        QPointF(5., -30.),
    };
    for (const QPointF& towards : directions) {
        const QPointF exitPoint = circle.exit(kSquare, squareCentre, squareCentre + towards);
        EXPECT_NEAR(30., distance(exitPoint, squareCentre), 1e-6);
    }

    // From off-centre, the exit still lies on the circle and on the segment.
    const QPointF from(10., 5.);
    const QPointF to(-30., -30.);
    const QPointF offCentre = circle.exit(kSquare, from, to);
    EXPECT_NEAR(30., distance(offCentre, squareCentre), 1e-6);
    EXPECT_NEAR(distance(from, to), distance(from, offCentre) + distance(offCentre, to), 1e-6);
}

TEST(NodeShape, ExitReturnsOutsideWhenTheSegmentStaysIn)
{
    const NodeShape::Body circle(NodeShape::eBodyCircle);
    const QPointF near(1., 1.);

    EXPECT_NEAR(0., distance(near, circle.exit(kSquare, kSquare.center(), near)), 1e-9);
}

TEST(NodeShape, TileKindsDescribeTheirBodyAndIcon)
{
    const NodeShape classic = NodeShape::classic();
    EXPECT_EQ(NodeShape::eBodyRect, classic.body.kind());
    EXPECT_EQ(NodeShape::eIconAreaPluginColumn, classic.iconArea);
    EXPECT_TRUE(classic.hasPluginIcon());
    EXPECT_TRUE(classic.preview);

    const NodeShape anchor = NodeShape::anchor();
    EXPECT_EQ(NodeShape::eBodyPill, anchor.body.kind());
    EXPECT_FALSE(anchor.hasPluginIcon());
    EXPECT_TRUE(anchor.hasGlyph());
    EXPECT_EQ(NodeShape::eGlyphAnchor, anchor.glyph);

    const NodeShape link = NodeShape::link(false);
    const NodeShape localLink = NodeShape::link(true);
    EXPECT_EQ(NodeShape::eBodyPill, link.body.kind());
    EXPECT_FALSE(link.hasPluginIcon());
    EXPECT_FALSE(localLink.hasPluginIcon());
    EXPECT_EQ(NodeShape::eGlyphLink, link.glyph);
    EXPECT_EQ(NodeShape::eOutlineTint, link.outline);
    EXPECT_EQ(NodeShape::eOutlineTintDotted, localLink.outline);

    const NodeShape dot = NodeShape::dot();
    EXPECT_EQ(NodeShape::eBodyCircle, dot.body.kind());
    EXPECT_FALSE(dot.hasPluginIcon());
    EXPECT_FALSE(dot.selectionColorsEdges);

    const NodeShape backdrop = NodeShape::backdrop();
    EXPECT_FALSE(backdrop.hasPluginIcon());
    EXPECT_EQ(NodeShape::eLabelFramedHeader, backdrop.labelPlacement);
    EXPECT_TRUE(backdrop.resizeHandle);

    const NodeShape vertical = NodeShape::vertical(6.);
    EXPECT_EQ(NodeShape::eBodyRounded, vertical.body.kind());
    EXPECT_EQ(NodeShape::eIconAreaPluginCentred, vertical.iconArea);
    EXPECT_EQ(NodeShape::eLabelBeside, vertical.labelPlacement);
    EXPECT_EQ(NodeShape::eBadgesPackedLeft, vertical.badgeLayout);

    EXPECT_EQ(NodeShape::eIconAreaPluginColumn, NodeShape::ports().iconArea);
}

TEST(NodeShape, GlyphInsetsOnlyWithAGlyph)
{
    double lead = -1.;
    double trail = -1.;

    NodeShape::classic().labelInsets(40., &lead, &trail);
    EXPECT_DOUBLE_EQ(0., lead);
    EXPECT_DOUBLE_EQ(0., trail);

    NodeShape::anchor().labelInsets(40., &lead, &trail);
    EXPECT_GT(lead, 0.);
    EXPECT_GT(trail, 0.);

    QPointF centre;
    double radius = 0.;
    NodeShape::link(false).glyphDisc(kWide, &centre, &radius);
    EXPECT_NEAR(0., distance(centre, QPointF(kWide.left() + 20., kWide.center().y())), 1e-9);
    EXPECT_GT(radius, 0.);
    EXPECT_LT(radius, 20.);
}

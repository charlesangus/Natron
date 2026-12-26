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
#include <QSizeF>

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

double
segmentDistance(const QPointF& p,
                const QPointF& a,
                const QPointF& b)
{
    const QPointF ab = b - a;
    const double length2 = QPointF::dotProduct(ab, ab);
    const double t = (length2 > 0.) ? std::min(1., std::max(0., QPointF::dotProduct(p - a, ab) / length2)) : 0.;

    return distance(p, a + ab * t);
}

double
distanceToOutline(const QPainterPath& path,
                  const QPointF& p)
{
    double best = 1e30;
    const QList<QPolygonF> polygons = path.toSubpathPolygons();

    for (const QPolygonF& polygon : polygons) {
        for (int i = 0; i < polygon.size(); ++i) {
            best = std::min(best, segmentDistance(p, polygon[i], polygon[(i + 1) % polygon.size()]));
        }
    }

    return best;
}

QPainterPath
lOutline()
{
    QPainterPath outline;

    outline.moveTo(0., 0.);
    outline.lineTo(0.4, 0.);
    outline.lineTo(0.4, 0.6);
    outline.lineTo(1., 0.6);
    outline.lineTo(1., 1.);
    outline.lineTo(0., 1.);
    outline.closeSubpath();

    return outline;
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

TEST(NodeShape, DiamondContainsFollowsItsEdges)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const QPointF c = kWide.center();

    EXPECT_EQ(NodeShape::eBodyPath, diamond.kind());
    EXPECT_TRUE(diamond.contains(kWide, c));
    EXPECT_TRUE(diamond.contains(kWide, c + QPointF(45., 0.)));
    EXPECT_FALSE(diamond.contains(kWide, c + QPointF(55., 0.)));
    EXPECT_FALSE(diamond.contains(kWide, kWide.topLeft() + QPointF(1., 1.)));
    EXPECT_FALSE(diamond.contains(kWide, kWide.bottomRight() - QPointF(1., 1.)));
    // A point just off the left tip is in only once the margin reaches it.
    EXPECT_FALSE(diamond.contains(kWide, QPointF(kWide.left() - 3., c.y())));
    EXPECT_TRUE(diamond.contains(kWide, QPointF(kWide.left() - 3., c.y()), 4.));
    EXPECT_FALSE(diamond.contains(kWide, QPointF(kWide.left() - 6., c.y()), 4.));
}

TEST(NodeShape, DiamondPathInsetIsATrueOffset)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const QPainterPath full = diamond.path(kWide);
    const QPainterPath inner = diamond.path(kWide, 5.);
    // The centre's distance from each edge of a rhombus with half diagonals 50 and 20.
    const double apothem = 50. * 20. / std::sqrt(50. * 50. + 20. * 20.);
    const double shrink = 1. - 5. / apothem;

    EXPECT_NEAR(kWide.width() * kWide.height() / 2., pathArea(full), 1e-6);
    EXPECT_NEAR(pathArea(full) * shrink * shrink, pathArea(inner), 1e-6);
    const QPolygonF innerPolygon = inner.toFillPolygon();
    ASSERT_GE(innerPolygon.size(), 4);
    for (const QPointF& p : innerPolygon) {
        // Each corner is 5 from both edges that meet at the body's matching corner.
        EXPECT_NEAR(5., distanceToOutline(full, p), 1e-6);
        EXPECT_TRUE(diamond.contains(kWide, p));
    }
    // Even the sharp tips stay inside the rect, so a stroke on the inset line pokes past nothing.
    EXPECT_TRUE(kWide.adjusted(5., 5., -5., -5.).contains(inner.boundingRect()));
    EXPECT_TRUE(diamond.path(kWide, 25.).isEmpty());
    EXPECT_TRUE(diamond.path(kWide, 19.).isEmpty());
    EXPECT_EQ(diamond, diamond.scaled(2.));
}

TEST(NodeShape, DiamondPathOutsetGrowsConcentrically)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const QPainterPath full = diamond.path(kWide);
    const QPolygonF outer = diamond.path(kWide, -3.).toFillPolygon();

    ASSERT_GE(outer.size(), 4);
    for (int i = 0; i + 1 < outer.size(); ++i) {
        // Each edge runs parallel to the body's at 3 out; the corners are mitred.
        const QPointF middle = (outer[i] + outer[i + 1]) / 2.;
        EXPECT_NEAR(3., distanceToOutline(full, middle), 1e-6);
        EXPECT_FALSE(diamond.contains(kWide, outer[i], 2.9));
    }
    // A rounded body grows by its rect and radius, as before.
    const NodeShape::Body rounded(NodeShape::eBodyRounded, 6.);
    EXPECT_EQ(kWide.adjusted(-3., -3., 3., 3.), rounded.path(kWide, -3.).boundingRect());
}

TEST(NodeShape, DiamondExitLiesOnTheEdges)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const QPainterPath outline = diamond.path(kWide);
    const QPointF c = kWide.center();
    const QPointF targets[] = { QPointF(kWide.left(), c.y()), QPointF(c.x(), kWide.top()), kWide.topLeft(),
                                kWide.bottomRight(), QPointF(kWide.right(), kWide.top() + 5.) };

    for (const QPointF& target : targets) {
        const QPointF hit = diamond.exit(kWide, c, target);

        EXPECT_LT(distanceToOutline(outline, hit), 0.5);
        EXPECT_TRUE(diamond.contains(kWide, c + (hit - c) * 0.99));
    }
    // The corner of the rect is cut off, so the exit toward it is well short of it.
    EXPECT_NEAR(c.x() + 25., diamond.exit(kWide, c, kWide.bottomRight()).x(), 1e-6);
    EXPECT_NEAR(c.y() + 10., diamond.exit(kWide, c, kWide.bottomRight()).y(), 1e-6);
}

TEST(NodeShape, ConcaveOutlineContainsAndExits)
{
    const NodeShape::Body l = NodeShape::Body::fromOutline(lOutline());
    const QRectF rect(0., 0., 100., 100.);
    const QPainterPath outline = l.path(rect);

    EXPECT_TRUE(l.contains(rect, QPointF(20., 20.)));
    EXPECT_TRUE(l.contains(rect, QPointF(80., 80.)));
    EXPECT_FALSE(l.contains(rect, QPointF(80., 20.)));
    EXPECT_TRUE(l.contains(rect, QPointF(80., 20.), 45.));

    // From the foot of the L the segment leaves through the notch's floor; it would re-enter the
    // body past the notch's wall, which the first crossing ignores.
    const QPointF hit = l.exit(rect, QPointF(20., 80.), QPointF(90., 20.));
    EXPECT_LT(distanceToOutline(outline, hit), 0.5);
    EXPECT_NEAR(60., hit.y(), 1e-6);
    EXPECT_NEAR(20. + 70. / 3., hit.x(), 1e-6);

    const QPointF skip = l.exit(rect, QPointF(20., 20.), QPointF(90., 70.));
    EXPECT_LT(distanceToOutline(outline, skip), 0.5);
    EXPECT_NEAR(40., skip.x(), 1e-6);

    const QPointF down = l.exit(rect, QPointF(80., 80.), QPointF(80., 130.));
    EXPECT_NEAR(100., down.y(), 1e-6);

    // The rect's centre lies in the notch, outside the L: the exit starts from a point the L holds
    // and still lands on its outline, never on the notch's walls in empty space.
    ASSERT_FALSE(l.contains(rect, rect.center()));
    const QPointF targets[] = { QPointF(50., -40.), QPointF(140., 50.), QPointF(50., 140.), QPointF(-40., 50.) };
    for (const QPointF& target : targets) {
        const QPointF fromCentre = l.exit(rect, rect.center(), target);
        EXPECT_LT(distanceToOutline(outline, fromCentre), 0.5);
        EXPECT_FALSE(l.contains(rect, fromCentre + (target - fromCentre) * 0.01, 0.) && (target != fromCentre));
    }
}

TEST(NodeShape, PathExitsAreSharedBetweenCopies)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const NodeShape::Body copy = diamond;
    const NodeShape::Body scaled = diamond.scaled(3.);
    const QPointF c = kWide.center();

    for (int i = 0; i < 8; ++i) {
        const double angle = M_PI * i / 4. + 0.2;
        const QPointF target = c + QPointF(200. * std::cos(angle), 200. * std::sin(angle));
        const QPointF hit = diamond.exit(kWide, c, target);

        EXPECT_EQ(hit, copy.exit(kWide, c, target));
        EXPECT_EQ(hit, scaled.exit(kWide, c, target));
        EXPECT_EQ(hit, NodeShape::diamond().body.exit(kWide, c, target));
    }
    EXPECT_DOUBLE_EQ(diamond.holdScale(), copy.holdScale());
}

TEST(NodeShape, OutputExitIsTheBodysLowestMiddlePoint)
{
    const QPointF bottom(kWide.center().x(), kWide.bottom());
    const NodeShape::Body diamond = NodeShape::diamond().body;

    EXPECT_EQ(bottom, NodeShape::Body(NodeShape::eBodyRect).outputExit(kWide));
    EXPECT_EQ(bottom, NodeShape::Body(NodeShape::eBodyPill).outputExit(kWide));
    EXPECT_EQ(bottom, NodeShape::Body(NodeShape::eBodyCircle).outputExit(kWide));
    EXPECT_LT(distance(bottom, diamond.outputExit(kWide)), 1e-6);
    EXPECT_TRUE(NodeShape::Body(NodeShape::eBodyRect).isLevelAtOutput());
    EXPECT_TRUE(NodeShape::Body(NodeShape::eBodyPill).isLevelAtOutput());
    EXPECT_FALSE(NodeShape::Body(NodeShape::eBodyCircle).isLevelAtOutput());
    EXPECT_FALSE(diamond.isLevelAtOutput());

    // A dip in the middle of the bottom edge raises the exit to the dip's floor.
    QPainterPath notched;
    notched.moveTo(0., 0.);
    notched.lineTo(1., 0.);
    notched.lineTo(1., 1.);
    notched.lineTo(0.6, 1.);
    notched.lineTo(0.5, 0.8);
    notched.lineTo(0.4, 1.);
    notched.lineTo(0., 1.);
    notched.closeSubpath();
    const QRectF rect(0., 0., 100., 100.);
    const QPointF dip = NodeShape::Body::fromOutline(notched).outputExit(rect);
    EXPECT_NEAR(50., dip.x(), 1e-6);
    EXPECT_NEAR(80., dip.y(), 1e-6);
}

TEST(NodeShape, StarOutlineExitFindsTheFirstCrossing)
{
    QPainterPath star;
    for (int i = 0; i < 10; ++i) {
        const double angle = M_PI * i / 5. - M_PI / 2.;
        const double r = (i % 2) ? 0.2 : 0.5;
        const QPointF p(0.5 + r * std::cos(angle), 0.5 + r * std::sin(angle));
        if (i == 0) {
            star.moveTo(p);
        } else {
            star.lineTo(p);
        }
    }
    star.closeSubpath();
    const NodeShape::Body body = NodeShape::Body::fromOutline(star);
    const QRectF rect(0., 0., 200., 200.);
    const QPainterPath outline = body.path(rect);

    for (int i = 0; i < 12; ++i) {
        const double angle = 2. * M_PI * i / 12. + 0.1;
        const QPointF target = rect.center() + QPointF(180. * std::cos(angle), 180. * std::sin(angle));
        const QPointF hit = body.exit(rect, rect.center(), target);

        EXPECT_LT(distanceToOutline(outline, hit), 0.5);
        EXPECT_TRUE(body.contains(rect, rect.center() + (hit - rect.center()) * 0.98));
    }
}

TEST(NodeShape, PathExitReturnsOutsideWhenTheSegmentStaysIn)
{
    const NodeShape::Body diamond = NodeShape::diamond().body;
    const QPointF c = kWide.center();

    EXPECT_EQ(c + QPointF(10., 0.), diamond.exit(kWide, c, c + QPointF(10., 0.)));
    EXPECT_EQ(c + QPointF(-20., 5.), diamond.exit(kWide, c + QPointF(10., 0.), c + QPointF(-20., 5.)));
}

TEST(NodeShape, SwitchPresetIsADiamondWithTheLabelInside)
{
    const NodeShape shape = NodeShape::diamond();

    EXPECT_EQ(NodeShape::eLabelInside, shape.labelPlacement);
    EXPECT_FALSE(shape.hasPluginIcon());
    EXPECT_FALSE(shape.preview);
    EXPECT_TRUE(shape.selectionColorsEdges);
}

TEST(NodeShape, HoldScaleIsTheInscribedRectsInverse)
{
    EXPECT_NEAR(2., NodeShape::diamond().body.holdScale(), 1e-6);
    EXPECT_NEAR(std::sqrt(2.), NodeShape::Body(NodeShape::eBodyCircle).holdScale(), 1e-9);
    EXPECT_DOUBLE_EQ(1., NodeShape::Body(NodeShape::eBodyRect).holdScale());
    EXPECT_DOUBLE_EQ(1., NodeShape::Body(NodeShape::eBodyPill).holdScale());
}

TEST(NodeShape, IconPlacementAppliesOnlyToShapedBodies)
{
    const NodeShape centred = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementCentred);
    const NodeShape beside = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementBeside);
    const NodeShape none = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementNone);

    EXPECT_EQ(NodeShape::eIconAreaPluginCentred, centred.iconArea);
    EXPECT_EQ(NodeShape::eLabelBeside, centred.labelPlacement);
    EXPECT_EQ(NodeShape::eIconAreaPluginBeside, beside.iconArea);
    EXPECT_EQ(NodeShape::eLabelInside, beside.labelPlacement);
    EXPECT_EQ(NodeShape::eIconAreaNone, none.iconArea);
    EXPECT_EQ(NodeShape::eLabelInside, none.labelPlacement);
    EXPECT_TRUE(centred.hasPluginIcon());
    EXPECT_TRUE(beside.hasPluginIcon());

    const NodeShape classic = NodeShape::classic().withIconPlacement(NodeShape::eIconPlacementBeside);
    EXPECT_EQ(NodeShape::eIconAreaPluginColumn, classic.iconArea);
    EXPECT_FALSE(NodeShape::classic().isShaped());
    EXPECT_FALSE(NodeShape::anchor().isShaped());
    EXPECT_EQ(NodeShape::eIconAreaGlyph, NodeShape::link(false).withIconPlacement(NodeShape::eIconPlacementCentred).iconArea);
    EXPECT_EQ(NodeShape::eLabelBeside, NodeShape::dot().withIconPlacement(NodeShape::eIconPlacementBeside).labelPlacement);
    EXPECT_EQ(NodeShape::eIconAreaNone, NodeShape::dot().withIconPlacement(NodeShape::eIconPlacementBeside).iconArea);
    EXPECT_FALSE(NodeShape::dot().isShaped());
    EXPECT_TRUE(NodeShape::diamond().isShaped());
}

namespace {
const QSizeF kIcon(20., 20.);
const QSizeF kLabel(58., 22.);
const double kMargin = 4.;
const double kGap = 6.;

// Whether rect lies in body, the diamond filling bodyRect, with every corner inside.
bool
diamondHolds(const QRectF& bodyRect,
             const QRectF& rect)
{
    const NodeShape::Body body = NodeShape::diamond().body;
    const QPointF corners[] = { rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight() };

    for (const QPointF& corner : corners) {
        if (!body.contains(bodyRect, corner, 0.01)) {
            return false;
        }
    }

    return true;
}
} // namespace

TEST(NodeShape, CentredIconFillsTheDiamondWithTheLabelRight)
{
    const NodeShape shape = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementCentred);
    const QSizeF size = shape.shapedBodySize(kIcon, kLabel, kMargin);

    EXPECT_NEAR(2. * (kIcon.width() + 2. * kMargin), size.width(), 1e-4);
    EXPECT_NEAR(2. * (kIcon.height() + 2. * kMargin), size.height(), 1e-4);

    const QRectF body(QPointF(100., 50.), size);
    const NodeShape::ContentLayout layout = shape.layOutShapedContent(body, kIcon, kLabel, kGap);

    EXPECT_EQ(body.center(), layout.icon.center());
    EXPECT_EQ(kIcon, layout.icon.size());
    EXPECT_TRUE(diamondHolds(body, layout.icon.adjusted(-kMargin, -kMargin, kMargin, kMargin)));
    EXPECT_DOUBLE_EQ(body.right() + kGap, layout.label.left());
    EXPECT_DOUBLE_EQ(body.center().y(), layout.label.center().y());
    EXPECT_EQ(kLabel, layout.label.size());
    EXPECT_FALSE(layout.label.intersects(body));
}

TEST(NodeShape, BesideIconSitsLeftOfTheDiamondHoldingTheLabel)
{
    const NodeShape shape = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementBeside);
    const QSizeF size = shape.shapedBodySize(kIcon, kLabel, kMargin);

    EXPECT_NEAR(2. * kLabel.width(), size.width(), 1e-4);
    EXPECT_NEAR(2. * kLabel.height(), size.height(), 1e-4);

    const QRectF body(QPointF(-30., 10.), size);
    const NodeShape::ContentLayout layout = shape.layOutShapedContent(body, kIcon, kLabel, kGap);

    EXPECT_EQ(body.center(), layout.label.center());
    EXPECT_TRUE(diamondHolds(body, layout.label));
    EXPECT_EQ(kIcon, layout.icon.size());
    // Below the line left-side inputs run along, and clear of the diamond by the gap.
    EXPECT_DOUBLE_EQ(body.center().y() + kGap, layout.icon.top());
    EXPECT_LT(layout.icon.left(), body.left());
    const QPointF corners[] = { layout.icon.topLeft(), layout.icon.topRight(), layout.icon.bottomLeft(), layout.icon.bottomRight() };
    for (const QPointF& corner : corners) {
        EXPECT_FALSE(shape.body.contains(body, corner, kGap - 0.01));
    }
    EXPECT_TRUE(shape.body.contains(body, layout.icon.topRight() + QPointF(0.5, 0.), kGap));
}

TEST(NodeShape, PresetIconFollowsTheLabelOrTheIcon)
{
    const QSizeF preset(16., 16.);
    const NodeShape centred = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementCentred);
    const QRectF centredBody(QPointF(0., 0.), centred.shapedBodySize(kIcon, kLabel, kMargin));
    const NodeShape::ContentLayout right = centred.layOutShapedContent(centredBody, kIcon, kLabel, kGap, preset);

    EXPECT_DOUBLE_EQ(right.label.right() + kGap, right.preset.left());
    EXPECT_DOUBLE_EQ(centredBody.center().y(), right.preset.center().y());

    const NodeShape beside = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementBeside);
    const QRectF besideBody(QPointF(0., 0.), beside.shapedBodySize(kIcon, kLabel, kMargin));
    const NodeShape::ContentLayout left = beside.layOutShapedContent(besideBody, kIcon, kLabel, kGap, preset);

    EXPECT_DOUBLE_EQ(left.icon.left() - kGap, left.preset.right());
    EXPECT_FALSE(left.preset.intersects(besideBody));
    EXPECT_TRUE(beside.layOutShapedContent(besideBody, kIcon, kLabel, kGap).preset.isNull());
}

TEST(NodeShape, NoIconPlacementLeavesOnlyTheLabel)
{
    const NodeShape shape = NodeShape::diamond().withIconPlacement(NodeShape::eIconPlacementNone);
    const QSizeF size = shape.shapedBodySize(kIcon, kLabel, kMargin);
    const QRectF body(QPointF(0., 0.), size);
    const NodeShape::ContentLayout layout = shape.layOutShapedContent(body, kIcon, kLabel, kGap);

    EXPECT_TRUE(layout.icon.isNull());
    EXPECT_EQ(body.center(), layout.label.center());
    EXPECT_TRUE(diamondHolds(body, layout.label));
}

TEST(NodeShape, CircleBodyHoldsTheCentredIcon)
{
    NodeShape shape = NodeShape::classic();
    shape.body = NodeShape::Body(NodeShape::eBodyCircle);
    shape.sizedToContent = true;
    shape = shape.withIconPlacement(NodeShape::eIconPlacementCentred);
    const QSizeF size = shape.shapedBodySize(kIcon, kLabel, kMargin);
    const QRectF body(QPointF(0., 0.), size);
    const NodeShape::ContentLayout layout = shape.layOutShapedContent(body, kIcon, kLabel, kGap);
    const QRectF held = layout.icon.adjusted(-kMargin, -kMargin, kMargin, kMargin);

    EXPECT_NEAR(std::sqrt(2.) * (kIcon.width() + 2. * kMargin), size.width(), 1e-9);
    EXPECT_TRUE(shape.body.contains(body, held.topLeft(), 0.01));
    EXPECT_TRUE(shape.body.contains(body, held.bottomRight(), 0.01));
    EXPECT_FALSE(shape.body.contains(body, held.topLeft() - QPointF(1., 1.)));
}

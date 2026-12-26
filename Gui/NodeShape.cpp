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

#include "Gui/NodeShape.h"

#include <algorithm>
#include <cmath>

#include <QPainterPathStroker>
#include <QPolygonF>
#include <QTransform>

NATRON_NAMESPACE_ENTER

namespace {

// Glyph tiles, in fractions of the body's height: the glyph's disc, the width the glyph's end
// takes from the label, and the margin kept clear of the other rounded end.
const double kGlyphRadiusPerHeight = 0.32;
const double kGlyphLeadPerHeight = 0.92;
const double kTrailPerHeight = 0.3;

// The largest root in [0, 1] of a t^2 + b t + c, or -1 when there is none.
double
largestUnitRoot(double a,
                double b,
                double c)
{
    const double discriminant = b * b - 4. * a * c;
    if ((a <= 0.) || (discriminant < 0.)) {
        return -1.;
    }
    const double t = (-b + std::sqrt(discriminant)) / (2. * a);

    return ((t < 0.) || (t > 1.)) ? -1. : t;
}

// The parameter along a -> b at which it crosses the segment c -> d, or -1 when they do not.
double
segmentCrossing(const QPointF& a,
                const QPointF& b,
                const QPointF& c,
                const QPointF& d)
{
    const QPointF r = b - a;
    const QPointF s = d - c;
    const double denominator = r.x() * s.y() - r.y() * s.x();
    if (denominator == 0.) {
        return -1.;
    }
    const QPointF ca = c - a;
    const double t = (ca.x() * s.y() - ca.y() * s.x()) / denominator;
    const double u = (ca.x() * r.y() - ca.y() * r.x()) / denominator;

    return ((t < 0.) || (t > 1.) || (u < 0.) || (u > 1.)) ? -1. : t;
}

// outline, a path in the unit square, stretched over rect and shrunk towards its centre by inset.
QPainterPath
scaledOutline(const QPainterPath& outline,
              const QRectF& rect,
              double inset)
{
    const QRectF inner = rect.adjusted(inset, inset, -inset, -inset);
    if ((inner.width() <= 0.) || (inner.height() <= 0.)) {
        return QPainterPath();
    }
    QTransform transform;
    transform.translate(inner.left(), inner.top());
    transform.scale(inner.width(), inner.height());

    return transform.map(outline);
}

} // anon namespace

NodeShape::Body
NodeShape::Body::fromOutline(const QPainterPath& outline)
{
    Body result(eBodyPath);

    result._outline = outline;

    return result;
}

double
NodeShape::Body::cornerRadius(const QRectF& rect) const
{
    const double half = std::max(0., std::min(rect.width(), rect.height()) / 2.);

    switch (_kind) {
    case eBodyRounded:
        return std::max(0., std::min(_radius, half));
    case eBodyPill:
    case eBodyCircle:
        return half;
    case eBodyRect:
    default:
        return 0.;
    }
}

QPainterPath
NodeShape::Body::path(const QRectF& rect,
                      double inset) const
{
    if (_kind == eBodyPath) {
        return scaledOutline(_outline, rect, inset);
    }
    const QRectF inner = rect.adjusted(inset, inset, -inset, -inset);
    QPainterPath result;

    if ((inner.width() <= 0.) || (inner.height() <= 0.)) {
        return result;
    }
    if (_kind == eBodyCircle) {
        result.addEllipse(inner);

        return result;
    }
    const double radius = std::max(0., cornerRadius(rect) - inset);
    if (radius > 0.) {
        result.addRoundedRect(inner, radius, radius);
    } else {
        result.addRect(inner);
    }

    return result;
}

bool
NodeShape::Body::contains(const QRectF& rect,
                          const QPointF& point,
                          double margin) const
{
    if (_kind == eBodyPath) {
        const QPainterPath outline = scaledOutline(_outline, rect, 0.);
        if (outline.contains(point)) {
            return true;
        }
        if (margin <= 0.) {
            return false;
        }
        QPainterPathStroker stroker;
        stroker.setWidth(2. * margin);
        // The default join bevels a sharp tip, which would leave it short of the margin.
        stroker.setJoinStyle(Qt::RoundJoin);

        return stroker.createStroke(outline).contains(point);
    }
    const QRectF outer = rect.adjusted(-margin, -margin, margin, margin);
    if (!outer.contains(point)) {
        return false;
    }
    if (_kind == eBodyCircle) {
        const double a = outer.width() / 2.;
        const double b = outer.height() / 2.;
        if ((a <= 0.) || (b <= 0.)) {
            return false;
        }
        const double x = (point.x() - outer.center().x()) / a;
        const double y = (point.y() - outer.center().y()) / b;

        return (x * x + y * y) <= 1.;
    }
    // Growing a rounded rect by margin keeps its corner centres and adds margin to their radius;
    // square corners stay square, so a rect body's margin is the rect grown on every side.
    const double bodyRadius = cornerRadius(rect);
    if (bodyRadius <= 0.) {
        return true;
    }
    const double radius = bodyRadius + margin;
    const QRectF centres = outer.adjusted(radius, radius, -radius, -radius);
    const double dx = point.x() - std::min(std::max(point.x(), centres.left()), centres.right());
    const double dy = point.y() - std::min(std::max(point.y(), centres.top()), centres.bottom());

    return (dx * dx + dy * dy) <= radius * radius;
}

QPointF
NodeShape::Body::exit(const QRectF& rect,
                      const QPointF& inside,
                      const QPointF& outside) const
{
    const QPointF d = outside - inside;

    if (_kind == eBodyPath) {
        // Skipping t == 0 keeps a point that sits on the outline from leaving through its own spot.
        double first = 2.;
        const QList<QPolygonF> polygons = scaledOutline(_outline, rect, 0.).toSubpathPolygons();
        for (const QPolygonF& polygon : polygons) {
            for (int i = 0; i < polygon.size(); ++i) {
                const double t = segmentCrossing(inside, outside, polygon[i], polygon[(i + 1) % polygon.size()]);
                if ((t > 1e-9) && (t < first)) {
                    first = t;
                }
            }
        }

        return (first > 1.) ? outside : (inside + d * first);
    }

    if (_kind == eBodyCircle) {
        const double a = rect.width() / 2.;
        const double b = rect.height() / 2.;
        if ((a <= 0.) || (b <= 0.)) {
            return outside;
        }
        const QPointF f = inside - rect.center();
        const double dx = d.x() / a;
        const double dy = d.y() / b;
        const double fx = f.x() / a;
        const double fy = f.y() / b;
        const double t = largestUnitRoot(dx * dx + dy * dy, 2. * (fx * dx + fy * dy), fx * fx + fy * fy - 1.);

        return (t < 0.) ? outside : (inside + d * t);
    }

    // A rounded rect shares its bounding rect's border except in the rounded-off corners, so the
    // segment leaves it where it leaves the rect unless that point lies in a corner, in which case
    // it left earlier, through the corner's arc.
    double tRect = 1.;
    if (d.x() > 0.) {
        tRect = std::min(tRect, (rect.right() - inside.x()) / d.x());
    } else if (d.x() < 0.) {
        tRect = std::min(tRect, (rect.left() - inside.x()) / d.x());
    }
    if (d.y() > 0.) {
        tRect = std::min(tRect, (rect.bottom() - inside.y()) / d.y());
    } else if (d.y() < 0.) {
        tRect = std::min(tRect, (rect.top() - inside.y()) / d.y());
    }
    tRect = std::max(0., tRect);
    const QPointF onRect = inside + d * tRect;

    const double r = cornerRadius(rect);
    if (r <= 0.) {
        return onRect;
    }
    const bool left = onRect.x() < rect.left() + r;
    const bool right = onRect.x() > rect.right() - r;
    const bool top = onRect.y() < rect.top() + r;
    const bool bottom = onRect.y() > rect.bottom() - r;
    if (!(left || right) || !(top || bottom)) {
        return onRect;
    }
    const QPointF corner(left ? rect.left() + r : rect.right() - r, top ? rect.top() + r : rect.bottom() - r);
    const QPointF toRect = onRect - inside;
    const QPointF f = inside - corner;
    const double t = largestUnitRoot(QPointF::dotProduct(toRect, toRect), 2. * QPointF::dotProduct(f, toRect), QPointF::dotProduct(f, f) - r * r);

    return (t < 0.) ? onRect : (inside + toRect * t);
}

double
NodeShape::Body::holdScale() const
{
    switch (_kind) {
    case eBodyCircle:
        return std::sqrt(2.);
    case eBodyPath: {
        // A rect centred in the body, stretched with it to the unit square, is a centred square.
        double held = 0.;
        double spilled = 1.;
        for (int i = 0; i < 40; ++i) {
            const double side = (held + spilled) / 2.;
            if (_outline.contains(QRectF(0.5 - side / 2., 0.5 - side / 2., side, side))) {
                held = side;
            } else {
                spilled = side;
            }
        }

        return (held > 0.) ? (1. / held) : 1.;
    }
    case eBodyRect:
    case eBodyRounded:
    case eBodyPill:
    default:
        return 1.;
    }
}

NodeShape::NodeShape()
    : body()
    , iconArea(eIconAreaPluginColumn)
    , glyph(eGlyphNone)
    , labelPlacement(eLabelInside)
    , labelFit(eLabelFitWrap)
    , labelFontScale(1.)
    , showsScriptName(true)
    , outline(eOutlineDefault)
    , userColor(eUserColorBorder)
    , badgeLayout(eBadgesOnBodyEdges)
    , resizeHandle(false)
    , preview(true)
    , selectionColorsEdges(true)
{
}

void
NodeShape::labelInsets(double height,
                       double* lead,
                       double* trail) const
{
    if (!hasGlyph()) {
        *lead = 0.;
        *trail = 0.;

        return;
    }
    *lead = height * kGlyphLeadPerHeight;
    *trail = height * kTrailPerHeight;
}

void
NodeShape::glyphDisc(const QRectF& rect,
                     QPointF* center,
                     double* radius) const
{
    *center = QPointF(rect.left() + rect.height() / 2., rect.center().y());
    *radius = rect.height() * kGlyphRadiusPerHeight;
}

NodeShape
NodeShape::withIconPlacement(IconPlacementEnum placement) const
{
    if (!isShaped() || (labelPlacement != eLabelInside)) {
        return *this;
    }
    NodeShape shape = *this;

    // The body is sized to what it holds, so the label never wraps to fit it.
    shape.labelFit = eLabelFitNone;
    switch (placement) {
    case eIconPlacementCentred:
        shape.iconArea = eIconAreaPluginCentred;
        shape.labelPlacement = eLabelBeside;
        break;
    case eIconPlacementBeside:
        shape.iconArea = eIconAreaPluginBeside;
        break;
    case eIconPlacementNone:
    default:
        shape.iconArea = eIconAreaNone;
        break;
    }

    return shape;
}

QSizeF
NodeShape::shapedBodySize(const QSizeF& icon,
                          const QSizeF& label,
                          double margin) const
{
    const double scale = body.holdScale();

    if (iconArea == eIconAreaPluginCentred) {
        return QSizeF((icon.width() + 2. * margin) * scale, (icon.height() + 2. * margin) * scale);
    }

    return QSizeF(label.width() * scale, label.height() * scale);
}

NodeShape::ContentLayout
NodeShape::layOutShapedContent(const QRectF& bodyRect,
                               const QSizeF& icon,
                               const QSizeF& label,
                               double gap) const
{
    const QPointF centre = bodyRect.center();
    ContentLayout layout;

    switch (iconArea) {
    case eIconAreaPluginCentred:
        layout.icon = QRectF(centre.x() - icon.width() / 2., centre.y() - icon.height() / 2., icon.width(), icon.height());
        break;
    case eIconAreaPluginBeside:
        layout.icon = QRectF(bodyRect.left() - gap - icon.width(), centre.y() - icon.height() / 2., icon.width(), icon.height());
        break;
    default:
        break;
    }
    if (labelPlacement == eLabelBeside) {
        layout.label = QRectF(bodyRect.right() + gap, centre.y() - label.height() / 2., label.width(), label.height());
    } else {
        layout.label = QRectF(centre.x() - label.width() / 2., centre.y() - label.height() / 2., label.width(), label.height());
    }

    return layout;
}

NodeShape
NodeShape::classic()
{
    return NodeShape();
}

NodeShape
NodeShape::diamond()
{
    QPainterPath outline;

    outline.moveTo(0.5, 0.);
    outline.lineTo(1., 0.5);
    outline.lineTo(0.5, 1.);
    outline.lineTo(0., 0.5);
    outline.closeSubpath();

    NodeShape shape;

    shape.body = Body::fromOutline(outline);
    // The tips are too narrow for an icon column, and the label sits in the middle.
    shape.iconArea = eIconAreaNone;
    shape.preview = false;

    return shape;
}

NodeShape
NodeShape::dot()
{
    NodeShape shape;

    shape.body = Body(eBodyCircle);
    shape.iconArea = eIconAreaNone;
    shape.labelPlacement = eLabelBeside;
    shape.labelFit = eLabelFitNone;
    // The disk alone identifies a Dot, so it shows only a user label.
    shape.showsScriptName = false;
    // The disk is too small to carry a border.
    shape.userColor = eUserColorFillsBody;
    shape.preview = false;
    // A Dot only bends a pipe, so selecting it leaves the pipe's colour alone.
    shape.selectionColorsEdges = false;

    return shape;
}

NodeShape
NodeShape::backdrop()
{
    NodeShape shape;

    shape.iconArea = eIconAreaNone;
    shape.labelPlacement = eLabelFramedHeader;
    shape.labelFit = eLabelFitNone;
    shape.userColor = eUserColorIsBodyColor;
    shape.resizeHandle = true;
    shape.preview = false;

    return shape;
}

NodeShape
NodeShape::vertical(double cornerRadius)
{
    NodeShape shape;

    shape.body = Body(eBodyRounded, cornerRadius);
    shape.iconArea = eIconAreaPluginCentred;
    shape.labelPlacement = eLabelBeside;
    shape.labelFit = eLabelFitNone;
    shape.badgeLayout = eBadgesPackedLeft;
    shape.preview = false;

    return shape;
}

NodeShape
NodeShape::ports()
{
    NodeShape shape;

    shape.labelFit = eLabelFitNone;
    shape.preview = false;

    return shape;
}

NodeShape
NodeShape::anchor()
{
    NodeShape shape;

    shape.body = Body(eBodyPill);
    shape.iconArea = eIconAreaGlyph;
    shape.glyph = eGlyphAnchor;
    shape.labelFit = eLabelFitWiden;
    shape.labelFontScale = 2.;
    shape.outline = eOutlineTint;
    shape.userColor = eUserColorFillsBody;
    shape.preview = false;

    return shape;
}

NodeShape
NodeShape::link(bool local)
{
    NodeShape shape;

    shape.body = Body(eBodyPill);
    shape.iconArea = eIconAreaGlyph;
    shape.glyph = eGlyphLink;
    shape.labelFit = eLabelFitWiden;
    // The script name would only repeat the arrow and the source's name the label already shows.
    shape.showsScriptName = false;
    shape.outline = local ? eOutlineTintDotted : eOutlineTint;
    shape.userColor = eUserColorFillsBody;
    shape.preview = false;

    return shape;
}

NATRON_NAMESPACE_EXIT

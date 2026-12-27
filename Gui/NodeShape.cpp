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
#include <limits>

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

double
segmentDistance(const QPointF& p,
                const QPointF& a,
                const QPointF& b)
{
    const QPointF ab = b - a;
    const double length2 = QPointF::dotProduct(ab, ab);
    const double t = (length2 > 0.) ? std::min(1., std::max(0., QPointF::dotProduct(p - a, ab) / length2)) : 0.;
    const QPointF d = p - (a + ab * t);

    return std::sqrt(QPointF::dotProduct(d, d));
}

QPointF
toRect(const QRectF& rect,
       const QPointF& unit)
{
    return QPointF(rect.left() + unit.x() * rect.width(), rect.top() + unit.y() * rect.height());
}

double
twiceSignedArea(const QPolygonF& polygon)
{
    double area = 0.;

    for (int i = 0; i < polygon.size(); ++i) {
        const QPointF& p = polygon[i];
        const QPointF& q = polygon[(i + 1) % polygon.size()];
        area += p.x() * q.y() - q.x() * p.y();
    }

    return area;
}

QPointF
unitNormal(const QPointF& from,
           const QPointF& to)
{
    const QPointF d = to - from;
    const double length = std::sqrt(QPointF::dotProduct(d, d));

    return (length > 0.) ? QPointF(-d.y() / length, d.x() / length) : QPointF();
}

/**
 * @brief polygon, open and free of repeated points, with every edge moved inset along its normal
 * towards the inside and neighbouring edges met at their lines' crossing. Empty once an edge has
 * turned round, which is what an inset past the polygon's inradius does.
 **/
QPolygonF
offsetPolygon(const QPolygonF& polygon,
              double inset)
{
    const int n = polygon.size();
    const double area = twiceSignedArea(polygon);

    if ((n < 3) || (area == 0.)) {
        return QPolygonF();
    }
    // Rotating an edge's direction a quarter turn towards positive area points inside.
    const double inwards = (area > 0.) ? 1. : -1.;
    QPolygonF result;

    result.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QPointF& prev = polygon[(i + n - 1) % n];
        const QPointF& cur = polygon[i];
        const QPointF& next = polygon[(i + 1) % n];
        const QPointF n1 = unitNormal(prev, cur) * inwards;
        const QPointF n2 = unitNormal(cur, next) * inwards;
        const double cosine = QPointF::dotProduct(n1, n2);
        // Two edges folding back on each other have no crossing; the first one's offset stands in.
        result.push_back((1. + cosine > 1e-9) ? (cur + (n1 + n2) * (inset / (1. + cosine))) : (cur + n1 * inset));
    }
    for (int i = 0; i < n; ++i) {
        if (QPointF::dotProduct(result[(i + 1) % n] - result[i], polygon[(i + 1) % n] - polygon[i]) <= 0.) {
            return QPolygonF();
        }
    }

    return result;
}

} // anon namespace

struct NodeShape::Body::PathData {
    QPainterPath outline;
    // The outline flattened, each subpath open and free of repeated points.
    QList<QPolygonF> polygons;
    double holdScale;
    // Where a hit test or exit starts from when the point it is given lies outside the outline.
    QPointF interior;
};

namespace {

double
outlineHoldScale(const QPainterPath& outline)
{
    // A rect centred in the body, stretched with it to the unit square, is a centred square.
    double held = 0.;
    double spilled = 1.;

    for (int i = 0; i < 40; ++i) {
        const double side = (held + spilled) / 2.;
        if (outline.contains(QRectF(0.5 - side / 2., 0.5 - side / 2., side, side))) {
            held = side;
        } else {
            spilled = side;
        }
    }

    return (held > 0.) ? (1. / held) : 1.;
}

double
distanceToPolygons(const QList<QPolygonF>& polygons,
                   const QPointF& p)
{
    double best = std::numeric_limits<double>::max();

    for (const QPolygonF& polygon : polygons) {
        for (int i = 0; i < polygon.size(); ++i) {
            best = std::min(best, segmentDistance(p, polygon[i], polygon[(i + 1) % polygon.size()]));
        }
    }

    return best;
}

QPointF
outlineInterior(const QPainterPath& outline,
                const QList<QPolygonF>& polygons)
{
    const QPointF centre(0.5, 0.5);

    if (outline.contains(centre)) {
        return centre;
    }
    const int steps = 32;
    QPointF best = centre;
    double bestDistance = -1.;
    for (int y = 0; y < steps; ++y) {
        for (int x = 0; x < steps; ++x) {
            const QPointF p((x + 0.5) / steps, (y + 0.5) / steps);
            if (!outline.contains(p)) {
                continue;
            }
            const double d = distanceToPolygons(polygons, p);
            if (d > bestDistance) {
                bestDistance = d;
                best = p;
            }
        }
    }

    return best;
}

} // anon namespace

NodeShape::Body
NodeShape::Body::fromOutline(const QPainterPath& outline)
{
    Body result(eBodyPath);
    std::shared_ptr<PathData> data = std::make_shared<PathData>();

    data->outline = outline;
    const QList<QPolygonF> flattened = outline.toSubpathPolygons();
    for (const QPolygonF& subpath : flattened) {
        QPolygonF polygon;
        for (const QPointF& p : subpath) {
            if (polygon.isEmpty() || (polygon.back() != p)) {
                polygon.push_back(p);
            }
        }
        while ((polygon.size() > 1) && (polygon.front() == polygon.back())) {
            polygon.pop_back();
        }
        if (polygon.size() >= 3) {
            data->polygons.push_back(polygon);
        }
    }
    data->holdScale = outlineHoldScale(outline);
    data->interior = outlineInterior(outline, data->polygons);
    result._path = data;

    return result;
}

bool
NodeShape::Body::operator==(const Body& other) const
{
    if ((_kind != other._kind) || (_radius != other._radius)) {
        return false;
    }
    if (_path == other._path) {
        return true;
    }

    return _path && other._path && (_path->outline == other._path->outline);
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
        QPainterPath result;
        if (!_path || (rect.width() <= 2. * inset) || (rect.height() <= 2. * inset)) {
            return result;
        }
        if (inset == 0.) {
            QTransform transform;
            transform.translate(rect.left(), rect.top());
            transform.scale(rect.width(), rect.height());

            return transform.map(_path->outline);
        }
        result.setFillRule(_path->outline.fillRule());
        for (const QPolygonF& unit : _path->polygons) {
            QPolygonF polygon;
            polygon.reserve(unit.size());
            for (const QPointF& p : unit) {
                polygon.push_back(toRect(rect, p));
            }
            const QPolygonF offset = offsetPolygon(polygon, inset);
            if (!offset.isEmpty()) {
                result.addPolygon(offset);
                result.closeSubpath();
            }
        }

        return result;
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
        if (!_path || (rect.width() <= 0.) || (rect.height() <= 0.)) {
            return false;
        }
        const QPointF unit((point.x() - rect.left()) / rect.width(), (point.y() - rect.top()) / rect.height());
        if (_path->outline.contains(unit)) {
            return true;
        }
        if ((margin <= 0.) || !rect.adjusted(-margin, -margin, margin, margin).contains(point)) {
            return false;
        }
        // Within margin of an edge is within a round stroke of width 2 * margin along it.
        for (const QPolygonF& polygon : _path->polygons) {
            for (int i = 0; i < polygon.size(); ++i) {
                if (segmentDistance(point, toRect(rect, polygon[i]), toRect(rect, polygon[(i + 1) % polygon.size()])) <= margin) {
                    return true;
                }
            }
        }

        return false;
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
        if (!_path) {
            return outside;
        }
        // From a point outside a concave outline the first crossing would be where the segment
        // enters the body, not where it leaves.
        const QPointF from = contains(rect, inside) ? inside : toRect(rect, _path->interior);
        const QPointF dFrom = outside - from;
        // Skipping t == 0 keeps a point that sits on the outline from leaving through its own spot.
        double first = 2.;
        for (const QPolygonF& polygon : _path->polygons) {
            for (int i = 0; i < polygon.size(); ++i) {
                const double t = segmentCrossing(from, outside, toRect(rect, polygon[i]), toRect(rect, polygon[(i + 1) % polygon.size()]));
                if ((t > 1e-9) && (t < first)) {
                    first = t;
                }
            }
        }

        return (first > 1.) ? outside : (from + dFrom * first);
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

QPointF
NodeShape::Body::outputExit(const QRectF& rect) const
{
    const QPointF bottom(rect.center().x(), rect.bottom());

    if (_kind != eBodyPath) {
        return bottom;
    }

    return exit(rect, rect.center(), bottom);
}

bool
NodeShape::Body::isLevelAtOutput() const
{
    return (_kind == eBodyRect) || (_kind == eBodyRounded) || (_kind == eBodyPill);
}

double
NodeShape::Body::holdScale() const
{
    switch (_kind) {
    case eBodyCircle:
        return std::sqrt(2.);
    case eBodyPath:
        return _path ? _path->holdScale : 1.;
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
    , sizedToContent(false)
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
                               double gap,
                               const QSizeF& preset) const
{
    const QPointF centre = bodyRect.center();
    ContentLayout layout;

    switch (iconArea) {
    case eIconAreaPluginCentred:
        layout.icon = QRectF(centre.x() - icon.width() / 2., centre.y() - icon.height() / 2., icon.width(), icon.height());
        break;
    case eIconAreaPluginBeside: {
        // Unconnected inputs on the left side point straight left from the body's middle, so the
        // icon keeps below that line and hugs the body's outline there instead.
        const double top = centre.y() + gap;
        const QPointF from(centre.x(), top);
        const double outlineX = body.contains(bodyRect, from) ? body.exit(bodyRect, from, QPointF(bodyRect.left(), top)).x() : bodyRect.left();
        // A slanted outline comes nearer than its horizontal distance, so the corner nearest
        // it is moved out until it is gap from the body along any direction.
        double clear = outlineX - gap - bodyRect.width();
        double touching = outlineX;
        for (int i = 0; i < 30; ++i) {
            const double x = (clear + touching) / 2.;
            if (body.contains(bodyRect, QPointF(x, top), gap)) {
                touching = x;
            } else {
                clear = x;
            }
        }
        layout.icon = QRectF(clear - icon.width(), top, icon.width(), icon.height());
        break;
    }
    default:
        break;
    }
    if (icon.isEmpty()) {
        layout.icon = QRectF();
    }
    if (labelPlacement == eLabelBeside) {
        layout.label = QRectF(bodyRect.right() + gap, centre.y() - label.height() / 2., label.width(), label.height());
    } else {
        layout.label = QRectF(centre.x() - label.width() / 2., centre.y() - label.height() / 2., label.width(), label.height());
    }
    if (!preset.isEmpty()) {
        if (labelPlacement == eLabelBeside) {
            const double left = label.isEmpty() ? (bodyRect.right() + gap) : (layout.label.right() + gap);
            layout.preset = QRectF(left, centre.y() - preset.height() / 2., preset.width(), preset.height());
        } else if (!layout.icon.isNull()) {
            layout.preset = QRectF(layout.icon.left() - gap - preset.width(), layout.icon.center().y() - preset.height() / 2., preset.width(), preset.height());
        } else {
            layout.preset = QRectF(bodyRect.left() - gap - preset.width(), centre.y() + gap, preset.width(), preset.height());
        }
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
    shape.sizedToContent = true;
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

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

#include "NodeGraphRectItem.h"

#include <algorithm>

#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>

NATRON_NAMESPACE_ENTER

namespace {

// The body as a QPainter primitive, so that a plain rect is drawn exactly as QGraphicsRectItem
// draws one.
void
drawBody(QPainter* painter,
         const NodeGraphRectItem& item,
         const QRectF& rect,
         double radius,
         double inset = 0.)
{
    const NodeShape::Body& body = item.getBody();

    if (body.kind() == NodeShape::eBodyPath) {
        painter->drawPath(item.bodyPath(inset));
    } else if (body.kind() == NodeShape::eBodyCircle) {
        painter->drawEllipse(rect);
    } else {
        painter->drawRoundedRect(rect, radius, radius);
    }
}

} // anon namespace

NodeGraphRectItem::NodeGraphRectItem(QGraphicsItem* parent,
                                     const NodeShape::Body& body)
    : QGraphicsRectItem(parent)
    , _body(body)
    , _grow(0.)
    , _hasInsetBorder(false)
    , _insetBorderColor()
    , _insetBorderWidth(0.)
    , _plainFill(false)
    , _shapeCache()
    , _shapeCacheRect()
    , _shapeCachePenWidth(0.)
    , _shapeCacheGrow(0.)
    , _shapeCacheValid(false)
{
}

void
NodeGraphRectItem::setGrownRect(const QRectF& bodyRect,
                                double grow)
{
    const QRectF grown = bodyRect.adjusted(-grow, -grow, grow, grow);

    if ((grow != _grow) && (grown == rect())) {
        // setRect() would see nothing to announce, yet a path body's outline moves.
        prepareGeometryChange();
        update();
    }
    _grow = grow;
    setRect(grown);
}

QPainterPath
NodeGraphRectItem::bodyPath(double inset) const
{
    const QRectF r = rect();

    if (_body.kind() != NodeShape::eBodyPath) {
        return _body.path(r, inset);
    }

    return _body.path(r.adjusted(_grow, _grow, -_grow, -_grow), inset - _grow);
}

QPainterPath
NodeGraphRectItem::shape() const
{
    if (_body.kind() == NodeShape::eBodyRect) {
        return QGraphicsRectItem::shape();
    }
    const QPen p = pen();
    const double penWidth = ((p.style() == Qt::NoPen) || (p.widthF() <= 0.)) ? 0. : p.widthF();
    if (!_shapeCacheValid || (_shapeCacheRect != rect()) || (_shapeCachePenWidth != penWidth) || (_shapeCacheGrow != _grow)) {
        // The outline moved out by half the pen holds the stroke, without a boolean union of the two.
        _shapeCache = bodyPath(-penWidth / 2.);
        _shapeCacheRect = rect();
        _shapeCachePenWidth = penWidth;
        _shapeCacheGrow = _grow;
        _shapeCacheValid = true;
    }

    return _shapeCache;
}

QRectF
NodeGraphRectItem::boundingRect() const
{
    const QRectF bounds = QGraphicsRectItem::boundingRect();

    if ((_body.kind() != NodeShape::eBodyPath) || (_grow <= 0.)) {
        return bounds;
    }

    // Grown along their normals, a path body's sharp corners reach past the grown rect.
    return bounds.united(shape().boundingRect().adjusted(-1., -1., 1., 1.));
}

void
NodeGraphRectItem::setPlainFill(bool plainFill)
{
    if (_plainFill == plainFill) {
        return;
    }
    _plainFill = plainFill;
    update();
}

void
NodeGraphRectItem::setInsetBorder(const QColor& color,
                                  double width)
{
    if (_hasInsetBorder && (_insetBorderColor == color) && (_insetBorderWidth == width)) {
        return;
    }
    _hasInsetBorder = true;
    _insetBorderColor = color;
    _insetBorderWidth = width;
    update();
}

void
NodeGraphRectItem::clearInsetBorder()
{
    if (!_hasInsetBorder) {
        return;
    }
    _hasInsetBorder = false;
    update();
}

void
NodeGraphRectItem::paint(QPainter *painter, const QStyleOptionGraphicsItem* /*option*/, QWidget* /*widget*/)
{
    const double radius = getCornerRadius();

    if (_plainFill) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, false);
        painter->setPen(Qt::NoPen);
        painter->setBrush(brush());
        drawBody(painter, *this, rect(), radius);
        painter->restore();
    } else {
        painter->setPen(pen());
        painter->setBrush(brush());
        drawBody(painter, *this, rect(), radius);
    }

    if (!_hasInsetBorder || _insetBorderWidth <= 0.) {
        return;
    }
    const double halfWidth = _insetBorderWidth / 2.;
    const QRectF strokeRect = rect().adjusted(halfWidth, halfWidth, -halfWidth, -halfWidth);
    if ((strokeRect.width() <= 0.) || (strokeRect.height() <= 0.)) {
        return;
    }
    // A QPen stroke is centred on its path: inset the path by half the width so the outer edge
    // meets rect(), and shrink the radius by the same amount so the outer corner keeps its curve.
    // A path body's inset is a true offset, so a mitred corner reaches the body's corner and no
    // further, or is bevelled short of it past the miter limit.
    const double strokeRadius = std::max(0., radius - halfWidth);
    QPen borderPen(_insetBorderColor, _insetBorderWidth);
    borderPen.setJoinStyle(Qt::MiterJoin);
    painter->setPen(borderPen);
    painter->setBrush(Qt::NoBrush);
    drawBody(painter, *this, strokeRect, strokeRadius, halfWidth);
}

NATRON_NAMESPACE_EXIT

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
         const NodeShape::Body& body,
         const QRectF& rect,
         double radius,
         double inset = 0.)
{
    if (body.kind() == NodeShape::eBodyPath) {
        painter->drawPath(body.path(rect, inset));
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
    , _hasInsetBorder(false)
    , _insetBorderColor()
    , _insetBorderWidth(0.)
    , _plainFill(false)
{
}

void
NodeGraphRectItem::setBody(const NodeShape::Body& body)
{
    if (_body == body) {
        return;
    }
    prepareGeometryChange();
    _body = body;
    update();
}

QPainterPath
NodeGraphRectItem::shape() const
{
    if (_body.kind() == NodeShape::eBodyRect) {
        return QGraphicsRectItem::shape();
    }
    QPainterPath path = _body.path(rect());
    const QPen p = pen();
    if ((p.style() == Qt::NoPen) || (p.widthF() <= 0.)) {
        return path;
    }
    QPainterPathStroker stroker;
    stroker.setWidth(p.widthF());
    stroker.setCapStyle(p.capStyle());
    stroker.setJoinStyle(p.joinStyle());
    stroker.setMiterLimit(p.miterLimit());
    QPainterPath stroked = stroker.createStroke(path);
    stroked.addPath(path);

    return stroked.simplified();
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
        drawBody(painter, _body, rect(), radius);
        painter->restore();
    } else {
        painter->setPen(pen());
        painter->setBrush(brush());
        drawBody(painter, _body, rect(), radius);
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
    const double strokeRadius = std::max(0., radius - halfWidth);
    QPen borderPen(_insetBorderColor, _insetBorderWidth);
    borderPen.setJoinStyle(Qt::MiterJoin);
    painter->setPen(borderPen);
    painter->setBrush(Qt::NoBrush);
    drawBody(painter, _body, (_body.kind() == NodeShape::eBodyPath) ? rect() : strokeRect, strokeRadius, halfWidth);
}

NATRON_NAMESPACE_EXIT

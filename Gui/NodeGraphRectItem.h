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


#ifndef NODEGRAPHRECTITEM_H
#define NODEGRAPHRECTITEM_H


// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QGraphicsItem>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"
#include "Gui/NodeShape.h"

NATRON_NAMESPACE_ENTER

class NodeGraphRectItem
: public QGraphicsRectItem
{
    NodeShape::Body _body;
    double _grow;
    bool _hasInsetBorder;
    QColor _insetBorderColor;
    double _insetBorderWidth;
    bool _plainFill;
    // Hit tests and lookups ask for the shape far more often than the geometry changes.
    mutable QPainterPath _shapeCache;
    mutable QRectF _shapeCacheRect;
    mutable double _shapeCachePenWidth;
    mutable double _shapeCacheGrow;
    mutable bool _shapeCacheValid;

public:
    explicit NodeGraphRectItem(QGraphicsItem* parent,
                               const NodeShape::Body& body = NodeShape::Body());

    virtual ~NodeGraphRectItem()
    {

    }

    const NodeShape::Body& getBody() const
    {
        return _body;
    }

    // The rounding of the body's corners at the current rect(), 0 for a plain rect.
    double getCornerRadius() const
    {
        return _body.cornerRadius(rect());
    }

    /**
     * @brief Lays the item out around a body filling bodyRect, grown outwards by grow, or
     * shrunk when grow is negative: rect() becomes bodyRect grown by grow. A path body is offset
     * along its edges' normals, so the ring keeps an even distance from the body; the other
     * bodies are their rect() grown, as setRect() lays them out.
     **/
    void setGrownRect(const QRectF& bodyRect, double grow);

    // The outline the item fills, moved inwards by inset as NodeShape::Body::path() moves it.
    QPainterPath bodyPath(double inset = 0.) const;

    // A stroke whose outer edge lies on the body's outline, so none of it falls outside the item's footprint.
    void setInsetBorder(const QColor& color, double width);

    void clearInsetBorder();

    bool getInsetBorder(QColor* color,
                        double* width) const
    {
        *color = _insetBorderColor;
        *width = _insetBorderWidth;

        return _hasInsetBorder && (_insetBorderWidth > 0.);
    }

    // Fills rect() aliased, without the outline, as the low level of detail draws a node's halo.
    void setPlainFill(bool plainFill);

    virtual QPainterPath shape() const OVERRIDE FINAL;

    virtual QRectF boundingRect() const OVERRIDE FINAL;

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // NODEGRAPHRECTITEM_H

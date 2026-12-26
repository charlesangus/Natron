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

#ifndef NODEGRAPHTEXTITEM_H
#define NODEGRAPHTEXTITEM_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QFont>
#include <QGraphicsItem>
#include <QPainterPath>
#include <QRectF>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

struct NodeGraphFontHeightCache {
    QFont font;
    int height = 0;
    bool valid = false;
};

class NodeGraphTextItem
    : public QGraphicsTextItem
{
    NodeGraph* _graph;
    bool _alwaysDrawText;
    NodeGraphFontHeightCache _fontHeightCache;

public:

    NodeGraphTextItem(NodeGraph* graph,
                      QGraphicsItem *parent,
                      bool alwaysDrawText);

    virtual ~NodeGraphTextItem();

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) OVERRIDE FINAL;
};

class NodeGraphSimpleTextItem
    : public QGraphicsSimpleTextItem
{
    NodeGraph* _graph;
    bool _alwaysDrawText;
    bool _hiddenAtLowDetail;
    NodeGraphFontHeightCache _fontHeightCache;
    QRectF _plate;
    QColor _plateColor;
    QColor _haloColor;
    mutable QPainterPath _haloPath;
    mutable QString _haloPathText;
    mutable QFont _haloPathFont;

public:

    NodeGraphSimpleTextItem(NodeGraph* graph,
                            QGraphicsItem *parent,
                            bool alwaysDrawText);

    virtual ~NodeGraphSimpleTextItem();

    // Not drawn while the graph is zoomed out to its low level of detail.
    void setHiddenAtLowDetail(bool hidden)
    {
        _hiddenAtLowDetail = hidden;
    }

    // A rounded plate drawn behind the text, in the item's coordinates; a null rect draws none.
    void setPlate(const QRectF& rect, const QColor& color);

    QRectF plateRect() const
    {
        return _plate;
    }

    QColor plateColor() const
    {
        return _plateColor;
    }

    // An outline stroked around the letters under the text; an invalid colour draws none.
    void setHalo(const QColor& color);

    QColor haloColor() const
    {
        return _haloColor;
    }

    // The text alone, without the plate or the halo.
    QRectF textRect() const
    {
        return QGraphicsSimpleTextItem::boundingRect();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) OVERRIDE FINAL;
};

class NodeGraphPixmapItem
    : public QGraphicsPixmapItem
{
    NodeGraph* _graph;
    bool _hiddenAtLowDetail;

public:
    NodeGraphPixmapItem(NodeGraph* graph,
                        QGraphicsItem *parent);

    virtual ~NodeGraphPixmapItem();

    // Not drawn while the graph is zoomed out to its low level of detail.
    void setHiddenAtLowDetail(bool hidden)
    {
        _hiddenAtLowDetail = hidden;
    }

    bool isHiddenAtLowDetail() const
    {
        return _hiddenAtLowDetail;
    }

    // Below this height in device pixels the pixmap is not drawn at all.
    static int minimumPaintedHeightPx();

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT


#endif // NODEGRAPHTEXTITEM_H

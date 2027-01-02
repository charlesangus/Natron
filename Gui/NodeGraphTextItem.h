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

    // Draws the text on a plate in the graph's background colour, in a colour that stands out from
    // it, as the names of a node's inputs are drawn; a null plate draws none.
    void styleAsInputName(const QRectF& plate);

    QRectF plateRect() const
    {
        return _plate;
    }

    QColor plateColor() const
    {
        return _plateColor;
    }

    // The text alone, without the plate.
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
    QString _svgPath;
    int _svgLogicalSize;
    QColor _svgBackground;
    bool _svgDisabled;

    // The pixmap last drawn for the SVG, kept to stand in while the zoom is still changing.
    mutable QPixmap _drawnSvg;
    mutable QColor _drawnSvgColor;
    mutable QColor _drawnSvgAccentDim;
    mutable int _requestedDeviceSize;
    mutable bool _settling;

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

    // The largest SVG render, in device pixels; past it the largest render is magnified.
    static int maximumSvgRenderPx();

    /**
     * @brief Draws the SVG at path, in svgLineColor(), rasterized at the size it has on
     * screen instead of a pixmap. The item lays out logicalSize x logicalSize. Returns false, and
     * draws nothing, when the file cannot be read or is not a valid SVG.
     **/
    bool setSvgIcon(const QString& path, int logicalSize);

    // Goes back to drawing the item's pixmap.
    void clearSvgIcon();

    bool hasSvgIcon() const
    {
        return !_svgPath.isEmpty();
    }

    /**
     * @brief The colour the SVG is drawn over, which picks its line colour as a node label's
     * text colour is picked. An invalid colour, the default, draws the lines in the theme's
     * text colour, for an icon over the graph's own background.
     **/
    void setSvgBackground(const QColor& background);

    const QColor& svgBackground() const
    {
        return _svgBackground;
    }

    /**
     * @brief A disabled SVG dims its lines and accents 40% towards svgBackground(), or
     * towards the theme base colour when no background is set.
     **/
    void setSvgDisabled(bool disabled);

    bool isSvgDisabled() const
    {
        return _svgDisabled;
    }

    QColor svgLineColor() const;

    // Invalid while enabled, which leaves the accents as drawn.
    QColor svgAccentDimColor() const;

    /**
     * @brief Draws the item's content with the painter's current world transform, exactly as
     * paint() does, without paint()'s visibility checks.
     **/
    void paintIcon(QPainter* painter) const;

    // The device size of the SVG pixmap last drawn, 0 before any.
    int lastDrawnSvgDeviceSize() const
    {
        return _drawnSvg.isNull() ? 0 : _drawnSvg.width();
    }

    // Redraws every SVG icon that stood in with another size during a zoom at its own size.
    static void settlePendingIcons();

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual QPainterPath shape() const OVERRIDE FINAL;
    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) OVERRIDE FINAL;

private:
    int unzoomedDeviceSize() const;
    QPixmap svgPixmapFor(int deviceSize, const QColor& color, const QColor& accentDim) const;
};

NATRON_NAMESPACE_EXIT


#endif // NODEGRAPHTEXTITEM_H

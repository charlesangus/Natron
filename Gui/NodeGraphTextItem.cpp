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

#include "NodeGraphTextItem.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

#include <QCoreApplication>
#include <QDebug>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmapCache>
#include <QPolygonF>
#include <QStyleOption>
#include <QTimer>

#include "Engine/Settings.h"

#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/ThemedIcon.h"

#define NODEGRAPH_TEXT_ITEM_MIN_HEIGHT_PX 4
#define NODEGRAPH_SIMPLE_TEXT_ITEM_MIN_HEIGHT_PX 6
#define NODEGRAPH_PIXMAP_ITEM_MIN_HEIGHT_PX 10
#define NODEGRAPH_PIXMAP_ITEM_MAX_SVG_RENDER_PX 512

NATRON_NAMESPACE_ENTER

// The height in device pixels of a line of text, measured with the painter's transform, which is
// the item-to-viewport transform when the view paints. Measuring the font is cached because the
// font rarely changes and QFontMetrics is costly to build on every paint of every item.
static int
paintedTextHeight(const QPainter* painter,
                  const QFont& font,
                  NodeGraphFontHeightCache* cache)
{
    if (!cache->valid || (cache->font != font)) {
        cache->font = font;
        cache->height = QFontMetrics(font).height();
        cache->valid = true;
    }
    const QTransform& t = painter->worldTransform();
    QPoint topLeft = t.map(QPointF(0, 0)).toPoint();
    QPoint btmLeft = t.map(QPointF(0, cache->height)).toPoint();

    return std::abs(btmLeft.y() - topLeft.y());
}

NodeGraphTextItem::NodeGraphTextItem(NodeGraph* graph,
                                     QGraphicsItem* parent,
                                     bool alwaysDrawText)
    : QGraphicsTextItem(parent)
    , _graph(graph)
    , _alwaysDrawText(alwaysDrawText)
{
    QFont f = font();
    bool antialias = appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();

    if (!antialias) {
        f.setStyleStrategy(QFont::NoAntialias);
    }
    setFont(f);
}

NodeGraphTextItem::~NodeGraphTextItem()
{
}

void
NodeGraphTextItem::paint(QPainter *painter,
                         const QStyleOptionGraphicsItem *option,
                         QWidget *widget)
{
    bool isTooSmall = false;

    if (_graph->isDoingNavigatorRender()) {
        // The navigator thumbnail is too small for any text to be legible.
        isTooSmall = true;
    } else if (!_alwaysDrawText) {
        isTooSmall = paintedTextHeight(painter, font(), &_fontHeightCache) < NODEGRAPH_TEXT_ITEM_MIN_HEIGHT_PX;
    }
    if (isTooSmall) {
        return;
    }
    QGraphicsTextItem::paint(painter, option, widget);
}

static const qreal kPlateCornerRadius = 3.;

NodeGraphSimpleTextItem::NodeGraphSimpleTextItem(NodeGraph* graph,
                                                 QGraphicsItem* parent,
                                                 bool alwaysDrawText)
    : QGraphicsSimpleTextItem(parent)
    , _graph(graph)
    , _alwaysDrawText(alwaysDrawText)
    , _hiddenAtLowDetail(false)
{
    QFont f = font();
    bool antialias = appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();

    if (!antialias) {
        f.setStyleStrategy(QFont::NoAntialias);
    }
    setFont(f);
}

NodeGraphSimpleTextItem::~NodeGraphSimpleTextItem()
{
}

void
NodeGraphSimpleTextItem::setPlate(const QRectF& rect,
                                  const QColor& color)
{
    if ((rect == _plate) && (color == _plateColor)) {
        return;
    }
    if (rect != _plate) {
        prepareGeometryChange();
    }
    _plate = rect;
    _plateColor = color;
    update();
}

// The node graph's background, which the graph's stylesheet draws in the Base colour.
static QColor
graphBackgroundColor()
{
    double r, g, b;
    appPTR->getCurrentSettings()->getBaseColor(&r, &g, &b);
    QColor color;
    color.setRgbF(std::clamp(r, 0., 1.), std::clamp(g, 0., 1.), std::clamp(b, 0., 1.));

    return color;
}

static QColor
preferredLabelTextColor()
{
    double r, g, b;
    appPTR->getCurrentSettings()->getTextColor(&r, &g, &b);
    QColor color;
    color.setRgbF(std::clamp(r, 0., 1.), std::clamp(g, 0., 1.), std::clamp(b, 0., 1.));

    return color;
}

// The WCAG ratio below which large text stops being easy to read.
static const double kInputNameMinContrast = 3.;

// The preferred text colour, unless it reads poorly against what is drawn behind it.
static QColor
inputNameTextColor(const QColor& behind)
{
    const QColor preferred = preferredLabelTextColor();
    const double a = ThemedIcon::relativeLuminance(preferred);
    const double b = ThemedIcon::relativeLuminance(behind);
    const double contrast = (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);

    return (contrast >= kInputNameMinContrast) ? preferred : ThemedIcon::contrastingLineColor(behind);
}

static const double kInputNamePlateOpacity = 0.75;

void
NodeGraphSimpleTextItem::styleAsInputName(const QRectF& plate)
{
    // The plate is drawn by the item itself, so the text is read against it whatever the
    // selection, pipes or nodes behind it look like.
    const QColor background = graphBackgroundColor();
    const QColor text = inputNameTextColor(background);
    QColor plateColor = background;
    plateColor.setAlphaF(kInputNamePlateOpacity);
    setPlate(plate, plateColor);
    if (brush().color() != text) {
        setBrush(text);
    }
}

QRectF
NodeGraphSimpleTextItem::boundingRect() const
{
    const QRectF rect = QGraphicsSimpleTextItem::boundingRect();

    return _plate.isNull() ? rect : rect.united(_plate);
}

void
NodeGraphSimpleTextItem::paint(QPainter *painter,
                               const QStyleOptionGraphicsItem *option,
                               QWidget *widget)
{
    bool isTooSmall = false;

    if (_graph->isDoingNavigatorRender()) {
        // The navigator thumbnail is too small for any text to be legible.
        isTooSmall = true;
    } else if (_hiddenAtLowDetail && _graph->isLowDetail()) {
        isTooSmall = true;
    } else if (!_alwaysDrawText) {
        isTooSmall = paintedTextHeight(painter, font(), &_fontHeightCache) < NODEGRAPH_SIMPLE_TEXT_ITEM_MIN_HEIGHT_PX;
    }
    if (isTooSmall) {
        return;
    }
    if (!_plate.isNull()) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(Qt::NoPen);
        painter->setBrush(_plateColor);
        painter->drawRoundedRect(_plate, kPlateCornerRadius, kPlateCornerRadius);
        painter->restore();
    }
    QGraphicsSimpleTextItem::paint(painter, option, widget);
}

namespace {
// Long enough to span the gap between wheel steps, short enough that the sharp redraw follows
// the end of the zoom without a visible lag.
const int kSvgSettleMs = 150;

// Room for a 4K view covered in icon pixels, more than a full graph's icons can cover at one
// zoom, so drawing one node's icon never evicts another's.
const int kMinPixmapCacheKb = 64 * 1024;

std::set<NodeGraphPixmapItem*>&
pendingSvgIcons()
{
    static std::set<NodeGraphPixmapItem*> pending;

    return pending;
}

QTimer*
svgSettleTimer()
{
    static QTimer* timer = 0;

    if (!timer && QCoreApplication::instance()) {
        timer = new QTimer(QCoreApplication::instance());
        timer->setSingleShot(true);
        timer->setInterval(kSvgSettleMs);
        QObject::connect(timer, &QTimer::timeout, []() {
            NodeGraphPixmapItem::settlePendingIcons();
        });
    }

    return timer;
}

void
ensurePixmapCacheHoldsIcons()
{
    if (QPixmapCache::cacheLimit() < kMinPixmapCacheKb) {
        QPixmapCache::setCacheLimit(kMinPixmapCacheKb);
    }
}
} // anon namespace

NodeGraphPixmapItem::NodeGraphPixmapItem(NodeGraph* graph,
                                         QGraphicsItem* parent)
    : QGraphicsPixmapItem(parent)
    , _graph(graph)
    , _hiddenAtLowDetail(false)
    , _svgLogicalSize(0)
    , _svgDisabled(false)
    , _requestedDeviceSize(0)
    , _settling(false)
{
}

NodeGraphPixmapItem::~NodeGraphPixmapItem()
{
    pendingSvgIcons().erase(this);
}

int
NodeGraphPixmapItem::minimumPaintedHeightPx()
{
    return NODEGRAPH_PIXMAP_ITEM_MIN_HEIGHT_PX;
}

int
NodeGraphPixmapItem::maximumSvgRenderPx()
{
    return NODEGRAPH_PIXMAP_ITEM_MAX_SVG_RENDER_PX;
}

bool
NodeGraphPixmapItem::setSvgIcon(const QString& path,
                                int logicalSize)
{
    ensurePixmapCacheHoldsIcons();
    setPixmap(QPixmap());
    prepareGeometryChange();
    _svgPath = path;
    _svgLogicalSize = std::max(1, logicalSize);
    _drawnSvg = QPixmap();
    _requestedDeviceSize = 0;
    _settling = false;
    update();

    // The size it is drawn at with the graph unzoomed, which the first paint needs anyway.
    if (ThemedIcon::cachedDevicePixmap(path, _svgLogicalSize, unzoomedDeviceSize(), svgLineColor(), svgAccentDimColor()).isNull()) {
        clearSvgIcon();

        return false;
    }

    return true;
}

void
NodeGraphPixmapItem::setSvgBackground(const QColor& background)
{
    if (background == _svgBackground) {
        return;
    }
    _svgBackground = background;
    if (!_svgPath.isEmpty()) {
        update();
    }
}

void
NodeGraphPixmapItem::setSvgDisabled(bool disabled)
{
    if (disabled == _svgDisabled) {
        return;
    }
    _svgDisabled = disabled;
    if (!_svgPath.isEmpty()) {
        update();
    }
}

QColor
NodeGraphPixmapItem::svgLineColor() const
{
    if (_svgDisabled) {
        return _svgBackground.isValid() ? ThemedIcon::disabledLineColor(_svgBackground) : ThemedIcon::themeDisabledColor();
    }

    return _svgBackground.isValid() ? ThemedIcon::contrastingLineColor(_svgBackground) : ThemedIcon::themeTextColor();
}

QColor
NodeGraphPixmapItem::svgAccentDimColor() const
{
    if (!_svgDisabled) {
        return QColor();
    }

    return _svgBackground.isValid() ? _svgBackground : ThemedIcon::themeBaseColor();
}

void
NodeGraphPixmapItem::clearSvgIcon()
{
    if (_svgPath.isEmpty()) {
        return;
    }
    prepareGeometryChange();
    _svgPath.clear();
    _svgLogicalSize = 0;
    _drawnSvg = QPixmap();
    _requestedDeviceSize = 0;
    _settling = false;
    pendingSvgIcons().erase(this);
    update();
}

void
NodeGraphPixmapItem::settlePendingIcons()
{
    std::set<NodeGraphPixmapItem*> pending;

    // Stopped so an icon first painted after an explicit settle is not taken to be mid-zoom.
    if (QTimer* timer = svgSettleTimer()) {
        timer->stop();
    }
    pending.swap(pendingSvgIcons());
    for (std::set<NodeGraphPixmapItem*>::const_iterator it = pending.begin(); it != pending.end(); ++it) {
        (*it)->_settling = false;
        (*it)->update();
    }
}

QRectF
NodeGraphPixmapItem::boundingRect() const
{
    if (_svgPath.isEmpty()) {
        return QGraphicsPixmapItem::boundingRect();
    }

    return QRectF(offset(), QSizeF(_svgLogicalSize, _svgLogicalSize));
}

QPainterPath
NodeGraphPixmapItem::shape() const
{
    if (_svgPath.isEmpty()) {
        return QGraphicsPixmapItem::shape();
    }
    QPainterPath path;
    path.addRect(boundingRect());

    return path;
}

int
NodeGraphPixmapItem::unzoomedDeviceSize() const
{
    const double dpr = qGuiApp ? qGuiApp->devicePixelRatio() : 1.;

    return std::clamp((int)std::lround(_svgLogicalSize * dpr), 1, maximumSvgRenderPx());
}

QPixmap
NodeGraphPixmapItem::svgPixmapFor(int deviceSize,
                                  const QColor& color,
                                  const QColor& accentDim) const
{
    QPixmap pix;
    const bool firstPaint = (_requestedDeviceSize == 0);
    bool defer = !firstPaint && (deviceSize != _requestedDeviceSize);

    // Recorded on a cache hit too, so the first zoom away from a cached size is seen as a change.
    _requestedDeviceSize = deviceSize;
    if (ThemedIcon::findCachedDevicePixmap(_svgPath, _svgLogicalSize, deviceSize, color, accentDim, &pix)) {
        _drawnSvg = pix;
        _drawnSvgColor = color;
        _drawnSvgAccentDim = accentDim;

        return pix;
    }
    QTimer* timer = svgSettleTimer();
    // A running settle timer means a zoom is under way. An icon first painted then, such as one
    // scrolling into view, stands in with its unzoomed render, which setSvgIcon() cached.
    if (firstPaint && timer && timer->isActive() && ThemedIcon::findCachedDevicePixmap(_svgPath, _svgLogicalSize, unzoomedDeviceSize(), color, accentDim, &pix)) {
        _drawnSvg = pix;
        _drawnSvgColor = color;
        _drawnSvgAccentDim = accentDim;
        defer = true;
    }
    // Rasterizing at every wheel step would stall the zoom, so the last render is magnified
    // until the size stops changing.
    if (defer) {
        _settling = true;
        NodeGraphPixmapItem* self = const_cast<NodeGraphPixmapItem*>(this);
        pendingSvgIcons().insert(self);
        if (timer) {
            timer->start();
        }
    }
    if (_settling && !_drawnSvg.isNull() && (_drawnSvgColor == color) && (_drawnSvgAccentDim == accentDim)) {
        return _drawnSvg;
    }
    pix = ThemedIcon::cachedDevicePixmap(_svgPath, _svgLogicalSize, deviceSize, color, accentDim);
    _drawnSvg = pix;
    _drawnSvgColor = color;
    _drawnSvgAccentDim = accentDim;

    return pix;
}

void
NodeGraphPixmapItem::paintIcon(QPainter* painter) const
{
    if (_svgPath.isEmpty()) {
        painter->setRenderHint(QPainter::SmoothPixmapTransform, transformationMode() == Qt::SmoothTransformation);
        painter->drawPixmap(offset(), pixmap());

        return;
    }
    const QTransform world = painter->worldTransform();
    const qreal dpr = painter->device() ? painter->device()->devicePixelRatio() : 1.;
    const QRectF logical = boundingRect();
    const QRectF mapped = world.mapRect(logical);
    const int targetSize = std::max(1, (int)std::lround(mapped.height() * dpr));
    const int renderSize = std::min(targetSize, maximumSvgRenderPx());
    const QPixmap pix = svgPixmapFor(renderSize, svgLineColor(), svgAccentDimColor());

    if (pix.isNull()) {
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform, pix.width() != targetSize);
    if (world.type() <= QTransform::TxScale) {
        // Placed on whole device pixels so a render of exactly the on-screen size maps 1:1.
        const QPointF deviceTopLeft(std::round(mapped.left() * dpr), std::round(mapped.top() * dpr));
        painter->setWorldTransform(QTransform());
        painter->drawPixmap(QRectF(deviceTopLeft / dpr, QSizeF(targetSize / dpr, targetSize / dpr)), pix, QRectF(pix.rect()));
    } else {
        painter->drawPixmap(logical, pix, QRectF(pix.rect()));
    }
    painter->restore();
} // NodeGraphPixmapItem::paintIcon

void
NodeGraphPixmapItem::paint(QPainter *painter,
                           const QStyleOptionGraphicsItem *option,
                           QWidget *widget)
{
    if (_graph && (_graph->isDoingNavigatorRender() || (_hiddenAtLowDetail && _graph->isLowDetail()))) {
        return;
    }
    int height = painter->worldTransform().map(QPolygonF(boundingRect())).toPolygon().boundingRect().height();
    if (height < NODEGRAPH_PIXMAP_ITEM_MIN_HEIGHT_PX) {
        return;
    }
    if (_svgPath.isEmpty()) {
        QGraphicsPixmapItem::paint(painter, option, widget);

        return;
    }
    paintIcon(painter);
}

NATRON_NAMESPACE_EXIT

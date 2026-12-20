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

#include "PortNodeGui.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QFontMetricsF>
#include <QGraphicsItem>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QStringList>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Settings.h"

#include "Gui/Edge.h"
#include "Gui/GuiDefines.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/PortListLayout.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kTextMinPixelHeight = 4;
const double kPipeStubWidth = 2.;
const double kHeaderIconMargin = 2.;
const double kBadgeGap = 2.;

double
clamp01(double value)
{
    return std::min(1., std::max(0., value));
}

QColor
toQColor(const PortColor& color)
{
    return QColor(color.r, color.g, color.b);
}

double
stripeHeight()
{
    return TO_DPIY(3);
}

double
textPadding()
{
    return TO_DPIX(6);
}

double
columnGap()
{
    return TO_DPIX(16);
}

double
summaryColumnWidth()
{
    return TO_DPIX(52);
}

double
selectionPenWidth()
{
    return TO_DPIX(2);
}

// The outline keeps at least this many device pixels when zoomed out, so a selected node still
// reads as selected from afar.
const double kSelectionMinDevicePixels = 1.5;
// The zoom down to which the widened outline stays inside the item's bounds.
const double kSelectionMinBoundedZoom = 0.1;

double
portInsetWidth()
{
    return TO_DPIX(8);
}

// The main graph's selection colour, the state indicator's selected fill.
QColor
selectionColor()
{
    return QColor(Qt::white);
}

QColor
portTextColor()
{
    double r, g, b;

    appPTR->getCurrentSettings()->getTextColor(&r, &g, &b);

    return QColor::fromRgbF(clamp01(r), clamp01(g), clamp01(b));
}

double
linearToDisplay(double value)
{
    const double c = clamp01(value);

    return (c <= 0.0031308) ? (12.92 * c) : (1.055 * std::pow(c, 1. / 2.4) - 0.055);
}

// The height in device pixels of a line of text in font, under the painter's transform.
double
paintedTextHeight(const QPainter* painter,
                  const QFont& font)
{
    const double height = QFontMetricsF(font).height();
    const QTransform& t = painter->worldTransform();

    return std::abs(t.map(QPointF(0., height)).y() - t.map(QPointF(0., 0.)).y());
}

// Draws the inputs in the order of the node's attributes, whatever order they were shown in.
void
assignInputRows(const NetworkNode& network,
                std::vector<PortNodeRow>* inputs)
{
    std::map<std::string, std::size_t> rank;
    const std::vector<NetworkAttribute>& attributes = network.layout().attributes;
    for (std::size_t i = 0; i < attributes.size(); ++i) {
        rank.insert(std::make_pair(attributes[i].name, i));
    }
    std::vector<std::size_t> order(inputs->size());
    std::iota(order.begin(), order.end(), (std::size_t)0);
    const auto rankOf = [&rank](const std::string& name) {
        const std::map<std::string, std::size_t>::const_iterator it = rank.find(name);

        return (it == rank.end()) ? std::numeric_limits<std::size_t>::max() : it->second;
    };
    std::stable_sort(order.begin(), order.end(), [inputs, &rankOf](std::size_t a, std::size_t b) {
        return rankOf((*inputs)[a].name) < rankOf((*inputs)[b].name);
    });
    for (std::size_t r = 0; r < order.size(); ++r) {
        (*inputs)[order[r]].row = (int)r;
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

/**
 * @brief The node's name in the header, elided to the header's width and clipped to it, with the
 * full name in the tool tip. A missing plug-in's caption takes the header's second line.
 **/
class PortNodeTitle
    : public QGraphicsItem {
public:
    explicit PortNodeTitle(PortNodeGui* node)
        : QGraphicsItem(node)
        , _node(node)
        , _rect()
        , _text()
        , _caption()
    {
        setData(kPortItemDataSide, QString::fromUtf8(kPortNodeTitleSide));
    }

    void setContent(const QRectF& rect,
                    const QString& title,
                    const QString& caption)
    {
        prepareGeometryChange();
        _rect = rect;
        _font = PortNodeGui::textFont();
        const QFontMetricsF metrics(_font);
        _text = metrics.elidedText(title, Qt::ElideRight, std::max(0., rect.width()));
        _caption = caption.isEmpty() ? QString() : metrics.elidedText(caption, Qt::ElideRight, std::max(0., rect.width()));
        setData(kPortItemDataName, _text);
        setData(kPortItemDataFont, _font.toString());
        setData(kPortItemDataTitleColor, _node->getTitleTextColor().name());
        setToolTip(caption.isEmpty() ? title : (title + QLatin1Char('\n') + caption));
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        return _rect;
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    PortNodeGui* _node;
    QRectF _rect;
    QFont _font;
    QString _text;
    QString _caption;
};

void
PortNodeTitle::paint(QPainter* painter,
                     const QStyleOptionGraphicsItem* /*option*/,
                     QWidget* /*widget*/)
{
    NodeGraph* graph = _node->getDagGui();
    if ((graph && (graph->isDoingNavigatorRender() || graph->isLowDetail())) || (paintedTextHeight(painter, _font) < kTextMinPixelHeight)) {
        return;
    }
    painter->save();
    painter->setClipRect(_rect, Qt::IntersectClip);
    const double rowHeight = PortListLayout::rowHeight();
    const QRectF nameRect(_rect.left(), _rect.top(), _rect.width(), _caption.isEmpty() ? _rect.height() : (_rect.height() - rowHeight));
    painter->setFont(_font);
    painter->setPen(_node->getTitleTextColor());
    painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, _text);
    if (!_caption.isEmpty()) {
        painter->setPen(NodeGui::missingPluginOutline().color());
        painter->drawText(QRectF(_rect.left(), nameRect.bottom(), _rect.width(), rowHeight), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, _caption);
    }
    painter->restore();
}

/**
 * @brief The selection look of a port node: an outline hugging the body's edge, over the body
 * and under the ports.
 **/
class PortNodeSelection
    : public QGraphicsItem {
public:
    explicit PortNodeSelection(PortNodeGui* node)
        : QGraphicsItem(node)
        , _body()
    {
        setData(kPortItemDataSide, QString::fromUtf8(kPortNodeSelectionSide));
    }

    void setGeometry(const QRectF& body)
    {
        prepareGeometryChange();
        _body = body;
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        const double pen = std::max(selectionPenWidth(), kSelectionMinDevicePixels / kSelectionMinBoundedZoom);
        const double reach = pen + 1.;

        return _body.adjusted(-reach, -reach, reach, reach);
    }

    // Decoration only: a click on the outline is not a click on the node.
    virtual QPainterPath shape() const OVERRIDE FINAL
    {
        return QPainterPath();
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    QRectF _body;
};

void
PortNodeSelection::paint(QPainter* painter,
                         const QStyleOptionGraphicsItem* /*option*/,
                         QWidget* /*widget*/)
{
    const QTransform& t = painter->worldTransform();
    const double scale = std::max(1e-6, std::sqrt(std::abs(t.determinant())));
    const double width = std::max(selectionPenWidth(), kSelectionMinDevicePixels / scale);
    QPen pen(selectionColor());
    pen.setWidthF(width);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    // On the edge, outside the body so that none of its content is covered.
    painter->drawRect(_body.adjusted(-width / 2., -width / 2., width / 2., width / 2.));
    painter->restore();
} // PortNodeSelection::paint

// How far a port diamond reaches from its centre, in port radii.
static const double kPortReachFactor = 1.3;

/**
 * @brief Draws a port node's body: the header, the target stripes, the label section's fill, the
 * port labels and the value summaries. The title is a PortNodeTitle over the header.
 **/
class PortNodeBody
    : public QGraphicsItem {
public:
    explicit PortNodeBody(PortNodeGui* node)
        : QGraphicsItem(node)
        , _node(node)
    {
        setData(kPortItemDataSide, QString::fromUtf8(kPortNodeBodySide));
        setData(kPortItemDataBodyFill, PortNodeGui::bodyColor().name());
        setData(kPortItemDataLabelFill, PortNodeGui::labelSectionColor().name());
    }

    void geometryChanged()
    {
        prepareGeometryChange();
        NodePtr node = _node->getNode();
        setData(kPortItemDataNode, node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString());
        setData(kPortItemDataFont, PortNodeGui::textFont().toString());
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        return _node->bodyRect();
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    void paintSummary(QPainter* painter,
                      const PortNodeRow& row,
                      const QRectF& slot) const;

    // The raised bands the group rows sit on, drawn under the rows' text.
    void paintGroupBackgrounds(QPainter* painter) const;

    PortNodeGui* _node;
};

void
PortNodeBody::paint(QPainter* painter,
                    const QStyleOptionGraphicsItem* /*option*/,
                    QWidget* /*widget*/)
{
    const QRectF body = _node->bodyRect();
    const double headerHeight = _node->getHeaderHeight();
    const double rowsTop = _node->getRowsTop();
    const double rowHeight = PortListLayout::rowHeight();

    painter->fillRect(body, PortNodeGui::bodyColor());
    painter->fillRect(QRectF(body.left(), body.top(), body.width(), std::min(headerHeight, body.height())),
                      _node->getHeaderColor());
    const double labelHeight = std::min(_node->getLabelHeight(), body.height() - headerHeight);
    if (labelHeight > 0.) {
        painter->fillRect(QRectF(body.left(), body.top() + headerHeight, body.width(), labelHeight), PortNodeGui::labelSectionColor());
    }
    paintGroupBackgrounds(painter);
    if (_node->isMissingPlugin()) {
        const QPen outline = NodeGui::missingPluginOutline();
        const double inset = outline.widthF() / 2.;
        painter->save();
        painter->setPen(outline);
        painter->setBrush(Qt::NoBrush);
        painter->drawRect(body.adjusted(inset, inset, -inset, -inset));
        painter->restore();
    }

    const std::vector<QColor>& stripes = _node->getTargetColors();
    if (!stripes.empty()) {
        const double stripeWidth = body.width() / stripes.size();
        for (std::size_t i = 0; i < stripes.size(); ++i) {
            painter->fillRect(QRectF(body.left() + stripeWidth * i, body.top(), stripeWidth, stripeHeight()), stripes[i]);
        }
    }

    NodePtr node = _node->getNode();
    const double inset = PortNodeGui::portInset();
    if (inset > 0.) {
        // Pipes end at the port centres, under the body: these carry them in from the body's
        // sides. A pipe landing on the header's side needs none.
        const double r = PortListLayout::portRadius();
        const std::vector<PortNodeRow>& inputs = _node->getInputRows();
        painter->save();
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (node && node->getRealInput((int)i) && !inputs[i].onHeader) {
                const double y = body.top() + rowsTop + rowHeight * (inputs[i].row + 0.5);
                painter->setPen(QPen(toQColor(inputs[i].look.fill), kPipeStubWidth));
                painter->drawLine(QPointF(body.left(), y), QPointF(body.left() + inset - r, y));
            }
        }
        const std::vector<PortNodeRow>& outputs = _node->getOutputRows();
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (!outputs[i].onHeader && _node->isOutputConnected((int)i)) {
                const double y = body.top() + rowsTop + rowHeight * (outputs[i].row + 0.5);
                painter->setPen(QPen(toQColor(outputs[i].look.fill), kPipeStubWidth));
                painter->drawLine(QPointF(body.right() - inset + r, y), QPointF(body.right(), y));
            }
        }
        painter->restore();
    }

    NodeGraph* graph = _node->getDagGui();
    const QFont font = PortNodeGui::textFont();
    if ((graph && (graph->isDoingNavigatorRender() || graph->isLowDetail())) || (paintedTextHeight(painter, font) < kTextMinPixelHeight)) {
        return;
    }

    painter->setFont(font);
    painter->setPen(portTextColor());
    const double labelLeft = body.left() + inset + PortListLayout::portRadius() + textPadding();
    const double summaryLeft = labelLeft + _node->getInputLabelWidth() + textPadding();
    const double summaryWidth = _node->getSummaryWidth();
    const std::vector<PortNodeRow>& inputs = _node->getInputRows();
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (!inputs[i].drawn) {
            continue;
        }
        const double top = body.top() + rowsTop + rowHeight * inputs[i].row;
        const bool indented = _node->expandedGroupHolding(inputs[i].row);
        const double left = labelLeft + (indented ? PortNodeGui::groupIndent() : 0.);
        const QRectF labelRect(left, top, summaryLeft - left, rowHeight);
        painter->drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter, inputs[i].label);
        if (inputs[i].knob && (summaryWidth > 0.) && node && !node->getRealInput((int)i)) {
            paintSummary(painter, inputs[i], QRectF(summaryLeft, top, summaryWidth, rowHeight));
            painter->setPen(portTextColor());
        }
    }
    painter->setFont(PortNodeGui::groupFont());
    for (const PortGroupRow& group : _node->getGroupRows()) {
        const double top = body.top() + rowsTop + rowHeight * group.row;
        painter->drawText(QRectF(labelLeft, top, body.right() - labelLeft, rowHeight), Qt::AlignLeft | Qt::AlignVCenter, PortNodeGui::groupRowText(group));
    }
    painter->setFont(font);

    const double labelRight = body.right() - inset - PortListLayout::portRadius() - textPadding();
    const std::vector<PortNodeRow>& outputs = _node->getOutputRows();
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (!outputs[i].drawn) {
            continue;
        }
        const double top = body.top() + rowsTop + rowHeight * outputs[i].row;
        painter->drawText(QRectF(body.left(), top, labelRight - body.left(), rowHeight), Qt::AlignRight | Qt::AlignVCenter, outputs[i].label);
    }
} // PortNodeBody::paint

void
PortNodeBody::paintGroupBackgrounds(QPainter* painter) const
{
    const std::vector<PortGroupRow>& groups = _node->getGroupRows();
    if (groups.empty()) {
        return;
    }
    const QRectF body = _node->bodyRect();
    const double rowsTop = body.top() + _node->getRowsTop();
    const double rowHeight = PortListLayout::rowHeight();
    // Shades of the body's own fill, so the band holds its contrast whatever the body is.
    const QColor base = PortNodeGui::bodyColor();
    const double line = TO_DPIY(1);

    painter->save();
    for (const PortGroupRow& group : groups) {
        const double top = rowsTop + rowHeight * group.row;
        painter->fillRect(QRectF(body.left(), top, body.width(), rowHeight), base.lighter(150));
        painter->fillRect(QRectF(body.left(), top, body.width(), line), base.lighter(240));
        painter->fillRect(QRectF(body.left(), top + rowHeight - line, body.width(), line), base.darker(260));
    }
    painter->restore();
} // PortNodeBody::paintGroupBackgrounds

void
PortNodeBody::paintSummary(QPainter* painter,
                           const PortNodeRow& row,
                           const QRectF& slot) const
{
    QColor swatch;
    if (PortNodeGui::valueSummaryColor(row.knob, &swatch)) {
        const double side = slot.height() * 0.6;
        const QRectF rect(slot.left(), slot.center().y() - side / 2., side * 1.6, side);
        painter->fillRect(rect, swatch);
        painter->setPen(QColor(20, 20, 20));
        painter->drawRect(rect);

        return;
    }
    const QString text = PortNodeGui::valueSummaryText(row.knob);
    if (text.isEmpty()) {
        return;
    }
    QColor dim = portTextColor();
    dim.setAlphaF(0.6);
    painter->setPen(dim);
    const QString elided = QFontMetricsF(painter->font()).elidedText(text, Qt::ElideRight, slot.width());
    painter->drawText(slot, Qt::AlignLeft | Qt::AlignVCenter, elided);
}

/**
 * @brief One port: its shape filled with the colour of its type, ringed for a custom type.
 **/
class PortItem
    : public QGraphicsItem {
public:
    PortItem(QGraphicsItem* parent,
             const PortLook& look)
        : QGraphicsItem(parent)
        , _look(look)
        , _highlight(ePortHighlightNone)
    {
    }

    void setHighlight(PortHighlightEnum highlight)
    {
        if (highlight == _highlight) {
            return;
        }
        _highlight = highlight;
        setOpacity((highlight == ePortHighlightDimmed) ? 0.3 : 1.);
        const char* name = (highlight == ePortHighlightDimmed) ? "dimmed" : (highlight == ePortHighlightHalo) ? "halo"
                                                                                                              : "";
        setData(kPortItemDataHighlight, QString::fromUtf8(name));
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        const double r = PortListLayout::portRadius() * 1.6 + 6.;

        return QRectF(-r, -r, 2 * r, 2 * r);
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    PortLook _look;
    PortHighlightEnum _highlight;
};

void
PortItem::paint(QPainter* painter,
                const QStyleOptionGraphicsItem* /*option*/,
                QWidget* /*widget*/)
{
    const double r = PortListLayout::portRadius();
    QPainterPath path;

    switch (_look.shape) {
    case PortShape::Circle:
        path.addEllipse(QPointF(0., 0.), r, r);
        break;
    case PortShape::Pill:
        path.addRoundedRect(QRectF(-r * 1.6, -r * 0.8, r * 3.2, r * 1.6), r * 0.8, r * 0.8);
        break;
    case PortShape::Diamond: {
        QPolygonF diamond;
        diamond << QPointF(0., -r * kPortReachFactor) << QPointF(r * kPortReachFactor, 0.) << QPointF(0., r * kPortReachFactor) << QPointF(-r * kPortReachFactor, 0.);
        path.addPolygon(diamond);
        path.closeSubpath();
        break;
    }
    }
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (_highlight == ePortHighlightHalo) {
        const double haloRadius = ((_look.shape == PortShape::Circle) ? r : r * 1.6) + 3.;
        QPen halo(QColor(255, 230, 140, 200));
        halo.setWidthF(2.5);
        painter->setPen(halo);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPointF(0., 0.), haloRadius, haloRadius);
    }
    painter->fillPath(path, toQColor(_look.fill));
    QPen pen(_look.hasRing ? toQColor(_look.ring) : QColor(20, 20, 20));
    pen.setWidthF(_look.hasRing ? 2. : 1.);
    painter->strokePath(path, pen);
}

/**
 * @brief The marker of a port group's row: a triangle pointing down when the group is expanded
 * and right when it is collapsed, ringed when pipes land on the collapsed row.
 **/
class PortGroupItem
    : public QGraphicsItem {
public:
    PortGroupItem(QGraphicsItem* parent,
                  const PortGroupRow& group)
        : QGraphicsItem(parent)
        , _collapsed(group.collapsed)
        , _holdsConnection(group.holdsConnection)
    {
        setData(kPortItemDataSide, QString::fromUtf8(kPortNodeGroupSide));
        setData(kPortItemDataName, QString::fromUtf8(group.page.c_str()));
        setData(kPortItemDataGroupState, QString::fromUtf8(group.collapsed ? "collapsed" : "expanded"));
        setToolTip(group.label);
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        const double r = PortListLayout::portRadius() * 1.6 + 6.;

        return QRectF(-r, -r, 2 * r, 2 * r);
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    bool _collapsed;
    bool _holdsConnection;
};

void
PortGroupItem::paint(QPainter* painter,
                     const QStyleOptionGraphicsItem* /*option*/,
                     QWidget* /*widget*/)
{
    const double r = PortListLayout::portRadius();
    QPolygonF triangle;

    if (_collapsed) {
        triangle << QPointF(-r * 0.6, -r) << QPointF(r, 0.) << QPointF(-r * 0.6, r);
    } else {
        triangle << QPointF(-r, -r * 0.6) << QPointF(r, -r * 0.6) << QPointF(0., r);
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);
    painter->setBrush(portTextColor());
    painter->drawPolygon(triangle);
    if (_collapsed && _holdsConnection) {
        QPen ring(portTextColor());
        ring.setWidthF(1.5);
        painter->setPen(ring);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPointF(0., 0.), r * 1.6, r * 1.6);
    }
    painter->restore();
}

/**
 * @brief The header's fold button: one bar per fold level left open, three for every port, two
 * for the connected ones and one for the header only. A click moves the node to the next fold.
 **/
class PortFoldButton
    : public QGraphicsItem {
public:
    explicit PortFoldButton(PortNodeGui* node)
        : QGraphicsItem(node)
        , _node(node)
        , _rect()
        , _bars(3)
    {
        setData(kPortItemDataSide, QString::fromUtf8(kPortNodeFoldSide));
    }

    void setState(const QRectF& rect,
                  NetworkPortFold fold)
    {
        prepareGeometryChange();
        _rect = rect;
        _bars = (fold == NetworkPortFold::All) ? 3 : (fold == NetworkPortFold::Connected) ? 2
                                                                                          : 1;
        NodePtr node = _node->getNode();
        setData(kPortItemDataName, PortNodeGui::portFoldName(fold));
        setData(kPortItemDataNode, node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString());
        setToolTip(QString::fromUtf8("%1 (click: %2)").arg(PortNodeGui::portFoldLabel(fold), PortNodeGui::portFoldLabel(PortNodeGui::nextPortFold(fold))));
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        return _rect;
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    PortNodeGui* _node;
    QRectF _rect;
    int _bars;
};

void
PortFoldButton::paint(QPainter* painter,
                      const QStyleOptionGraphicsItem* /*option*/,
                      QWidget* /*widget*/)
{
    NodeGraph* graph = _node->getDagGui();
    if ((graph && (graph->isDoingNavigatorRender() || graph->isLowDetail())) || _rect.isEmpty()) {
        return;
    }
    const double width = _rect.width() * 0.6;
    const double gap = _rect.height() / 5.;
    const double left = _rect.center().x() - width / 2.;
    const double top = _rect.top() + gap * 1.5;
    QPen pen(_node->getTitleTextColor());
    pen.setWidthF(TO_DPIY(2));
    pen.setCapStyle(Qt::RoundCap);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(pen);
    for (int i = 0; i < _bars; ++i) {
        const double y = top + gap * i;
        painter->drawLine(QPointF(left, y), QPointF(left + width, y));
    }
    painter->restore();
}

PortNodeGui::PortNodeGui(QGraphicsItem* parent)
    : NodeGui(parent)
    , _body(0)
    , _title(0)
    , _label(0)
    , _selection(0)
    , _foldButton(0)
    , _portItems()
    , _groupItems()
    , _inputs()
    , _outputs()
    , _groups()
    , _targetColors()
    , _knobConnections()
    , _headerColor(Qt::gray)
    , _inputLabelWidth(0.)
    , _outputLabelWidth(0.)
    , _hasSummaries(false)
    , _hasLabel(false)
    , _hidesPorts(false)
    , _listFollowsConnections(false)
    , _revealing(false)
    , _revealedInputs()
    , _revealedOutputs(false)
    , _refreshQueued(false)
{
    setConnectorLayout(std::unique_ptr<ConnectorLayout>(new PortListLayout(this)));
}

PortNodeGui::~PortNodeGui()
{
    for (const QMetaObject::Connection& connection : _knobConnections) {
        QObject::disconnect(connection);
    }
}

QFont
PortNodeGui::textFont()
{
    QFont f = QApplication::font();

    if (!appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled()) {
        f.setStyleStrategy(QFont::NoAntialias);
    }

    return f;
}

QColor
PortNodeGui::bodyColor()
{
    return QColor(42, 42, 42);
}

QColor
PortNodeGui::labelSectionColor()
{
    // A fixed share darker rather than a fixed colour, so the step stays subtle whatever the body.
    return bodyColor().darker(125);
}

double
PortNodeGui::rowPadding()
{
    return textPadding();
}

PortListLayout*
PortNodeGui::portLayout() const
{
    return static_cast<PortListLayout*>(getConnectorLayout());
}

void
PortNodeGui::createGui()
{
    NodeGui::createGui();

    _body = new PortNodeBody(this);
    _body->setZValue(getBaseDepth() + 0.5);
    _title = new PortNodeTitle(this);
    _title->setZValue(getBaseDepth() + 1);
    _selection = new PortNodeSelection(this);
    _selection->setZValue(getBaseDepth() - 1);
    _selection->setVisible(getIsSelected());
    _foldButton = new PortFoldButton(this);
    _foldButton->setZValue(getBaseDepth() + 1);
    _foldButton->setVisible(false);
    // The header draws the name itself, elided to fit; the label item's multi-line HTML would
    // spill out of the header.
    if (NodeGraphTextItem* label = getNameItem()) {
        label->hide();
    }
    _label = new NodeGraphTextItem(getDagGui(), this, false);
    _label->setZValue(getBaseDepth() + 1);
    _label->setData(kPortItemDataSide, QString::fromUtf8(kPortNodeLabelSide));
    // Clicks and hovers on the label belong to the node underneath, as on the body.
    _label->setAcceptedMouseButtons(Qt::NoButton);
    _label->setAcceptHoverEvents(false);
    QTextOption wrap = _label->document()->defaultTextOption();
    // A word longer than the node is broken rather than let out past the body's side.
    wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    _label->document()->setDefaultTextOption(wrap);
    _label->hide();
    refreshLabel();

    NodePtr node = getNode();
    if (node) {
        QObject::connect(node.get(), &Node::inputChanged, this, [this](int inputNb) {
            updateBody();
            if (rowsFollowConnections()) {
                queueRefresh();
            }
            if (inputNb < 0) {
                return;
            }
            if ((std::size_t)inputNb >= _drawnUpstreams.size()) {
                _drawnUpstreams.resize(inputNb + 1);
            }
            NodePtr self = getNode();
            NodePtr upstream = self ? self->getRealInput(inputNb) : NodePtr();
            for (const NodePtr& changed : { _drawnUpstreams[inputNb].lock(), upstream }) {
                PortNodeGui* gui = changed ? dynamic_cast<PortNodeGui*>(changed->getNodeGui().get()) : nullptr;
                if (gui) {
                    gui->updateBody();
                }
            }
            _drawnUpstreams[inputNb] = upstream;
        });
        const NetworkPorts* ports = portLayout()->getNetworkPorts();
        const NetworkNode* network = portLayout()->getNetworkNode();
        // A missing plug-in's outputs are only known from the nodes reading them; varying outputs
        // follow the node's knobs, and so can its inputs' types.
        if (isMissingPlugin() || (ports && ports->hasVaryingOutputs()) || (network && network->hasVaryingInputs())) {
            QObject::connect(node.get(), &Node::outputsChanged, this, [this]() {
                refreshPorts();
                refreshDownstreamPipes();
            });
        }
    }
    refreshPorts();
}

double
PortNodeGui::getHeaderHeight() const
{
    return portLayout()->nodeHeaderHeight();
}

double
PortNodeGui::getLabelHeight() const
{
    return (_label && _hasLabel) ? _label->boundingRect().height() : 0.;
}

double
PortNodeGui::getLabelGap() const
{
    if (!_label || !_hasLabel) {
        return 0.;
    }
    // A port row has empty space above its port; the band only adds what the visible gap lacks.
    const double rowPadding = PortListLayout::rowHeight() / 2. - PortListLayout::portRadius() * kPortReachFactor;

    return std::max(0., _label->document()->documentMargin() - rowPadding);
}

double
PortNodeGui::getRowsTop() const
{
    return getHeaderHeight() + getLabelHeight() + getLabelGap();
}

void
PortNodeGui::nameItemTextChanged()
{
    refreshLabel();
}

void
PortNodeGui::refreshLabel()
{
    if (!_label) {
        return;
    }
    const NodeLabelText text = getUserLabelText();
    const QFont font = textFont();
    _label->setFont(font);
    _label->setDefaultTextColor(text.hasUserFontColor ? text.userFontColor : contrastingLabelTextColor(labelSectionColor()));
    _label->setHtml(text.html);
    indentWrappedLabelLines(_label);
    // The label's font tag, bold and italic would set it apart from the rest of the node's text;
    // its colour is already in text.userFontColor.
    QTextCursor all(_label->document());
    all.select(QTextCursor::Document);
    all.setCharFormat(QTextCharFormat());
    all.setBlockCharFormat(QTextCharFormat());
    _label->setData(kPortItemDataFont, font.toString());
    // The label editor wraps even an empty label in a font tag, so only visible text counts.
    const QString plain = _label->document()->toPlainText().trimmed();
    _hasLabel = !plain.isEmpty();
    _label->setVisible(_hasLabel);
    _label->setData(kPortItemDataName, plain);
    _label->setData(kPortItemDataLabelGap, _label->document()->documentMargin());
    NodePtr node = getNode();
    _label->setData(kPortItemDataNode, node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString());
}

double
PortNodeGui::layoutLabel(double width) const
{
    if (!_label || !_hasLabel) {
        return 0.;
    }
    _label->setTextWidth(std::max(0., width - 2 * textPadding()));

    return _label->boundingRect().height() + getLabelGap();
}

bool
PortNodeGui::isMissingPlugin() const
{
    return portLayout()->isMissingPlugin();
}

void
PortNodeGui::refreshMissingPluginRows()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    for (int i = 0; i < node->getNInputs(); ++i) {
        PortNodeRow row;
        row.name = node->getInputLabel(i);
        row.label = QString::fromUtf8(row.name.c_str());
        row.row = i;
        _inputs.push_back(row);
    }
    std::set<std::string> names;
    for (const NodeWPtr& weakOutput : node->getOutputs()) {
        NodePtr output = weakOutput.lock();
        for (int i = 0; output && (i < output->getNInputs()); ++i) {
            if (output->getRealInput(i) == node) {
                names.insert(PortListLayout::outputReadBy(output, i));
            }
        }
    }
    // With no reader, one unnamed port still shows where the node's output was.
    if (names.empty()) {
        names.insert(std::string());
    }
    for (const std::string& name : names) {
        PortNodeRow row;
        row.name = name;
        row.label = QString::fromUtf8(name.c_str());
        _outputs.push_back(row);
    }
}

void
PortNodeGui::refreshClassicRows()
{
    _listFollowsConnections = false;
    NodePtr node = getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        return;
    }
    NativeEffectBase* native = dynamic_cast<NativeEffectBase*>(effect.get());
    const NodeSpec* spec = native ? native->nodeSpec() : 0;
    const int inputCount = node->getNInputs();

    // A variadic run lists the inputs up to its last connected one, then one spare to connect next.
    int runFirst = -1;
    int runLast = -1;
    int lastConnected = -1;
    for (int i = 0; i < inputCount; ++i) {
        const NodeSpec::ResolvedInput resolved = spec ? spec->resolveInput(i) : NodeSpec::ResolvedInput { nullptr, 0 };
        if (!resolved.spec || (resolved.spec->role != InputRole::Variadic)) {
            continue;
        }
        if (runFirst < 0) {
            runFirst = i;
        }
        runLast = i;
        if (node->getRealInput(i)) {
            lastConnected = i;
        }
    }
    const int lastListed = (runFirst < 0) ? -1 : ((lastConnected < 0) ? runFirst : std::min(runLast, lastConnected + 1));
    _listFollowsConnections = runFirst >= 0;

    for (int i = 0; i < inputCount; ++i) {
        PortNodeRow row;
        row.name = node->getInputLabel(i);
        row.label = QString::fromUtf8(row.name.c_str());
        row.mask = effect->isInputMask(i);
        row.listed = node->isInputVisible(i) && !effect->isInputRotoBrush(i) && ((runFirst < 0) || (i < runFirst) || (i > runLast) || (i <= lastListed));
        row.row = i;
        _inputs.push_back(row);
    }
    if (!node->isOutputNode()) {
        _outputs.push_back(PortNodeRow());
    }
}

void
PortNodeGui::refreshDownstreamPipes()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    for (const NodeWPtr& weakOutput : node->getOutputs()) {
        NodePtr output = weakOutput.lock();
        NodeGuiPtr gui = output ? std::dynamic_pointer_cast<NodeGui>(output->getNodeGui()) : NodeGuiPtr();
        if (!gui) {
            continue;
        }
        for (Edge* edge : gui->getInputsArrows()) {
            if (edge && (edge->getSource().get() == this)) {
                edge->initLine();
            }
        }
    }
}

void
PortNodeGui::refreshPorts()
{
    if (!_body) {
        return;
    }
    _inputs.clear();
    _outputs.clear();
    _targetColors.clear();

    NetworkPorts* ports = portLayout()->getNetworkPorts();
    // Null for a Group, whose ports have no attribute, knob or page and are drawn in input order.
    NetworkNode* network = portLayout()->getNetworkNode();
    if (ports) {
        const std::vector<std::string> names = ports->getPorts();
        for (std::size_t i = 0; i < names.size(); ++i) {
            PortNodeRow row;
            row.name = names[i];
            const NetworkAttribute* attribute = network ? network->findAttribute(names[i]) : nullptr;
            row.label = QString::fromUtf8((attribute && !attribute->label.empty()) ? attribute->label.c_str() : names[i].c_str());
            const std::optional<PortDescriptor> descriptor = ports->getInputPortDescriptor((int)i);
            if (descriptor) {
                row.look = portLookFor(*descriptor);
            }
            row.knob = network ? network->getAttributeKnob(names[i]) : KnobIPtr();
            row.page = attribute ? attribute->page : std::string();
            row.row = (int)i;
            _inputs.push_back(row);
        }
        if (network) {
            assignInputRows(*network, &_inputs);
        }
        for (const OutputPortDescriptor& output : ports->getOutputPorts()) {
            PortNodeRow row;
            row.name = output.name;
            row.label = QString::fromUtf8(output.name.c_str());
            row.look = portLookFor(output.typeClass, output.type, output.array, false);
            _outputs.push_back(row);
        }
        for (const std::string& target : ports->getPortTargets()) {
            PortColor color;
            if (networkTargetColor(target, &color)) {
                _targetColors.push_back(toQColor(color));
            }
        }
    } else if (isMissingPlugin()) {
        refreshMissingPluginRows();
    } else {
        refreshClassicRows();
    }

    for (std::size_t i = 0; i < _outputs.size(); ++i) {
        _outputs[i].row = (int)i;
    }
    assignRows(network);

    // The width follows every shown port, folded or not, so folding keeps the node's sides.
    const QFontMetricsF metrics(PortNodeGui::textFont());
    _inputLabelWidth = 0.;
    _outputLabelWidth = 0.;
    _hasSummaries = false;
    // Groups exist once the inputs span two pages; every input is then measured as a group member
    // and every group as collapsed, whatever the fold and collapse state.
    std::map<std::string, int> pageCounts;
    for (const PortNodeRow& row : _inputs) {
        ++pageCounts[row.page];
    }
    const bool grouped = pageCounts.size() >= 2;
    for (const PortNodeRow& row : _inputs) {
        const double indent = grouped ? groupIndent() : 0.;
        _inputLabelWidth = std::max(_inputLabelWidth, indent + metrics.horizontalAdvance(row.label));
        if (row.knob && (valueSummaryColor(row.knob, 0) || !valueSummaryText(row.knob).isEmpty())) {
            _hasSummaries = true;
        }
    }
    if (grouped) {
        const QFontMetricsF groupMetrics(groupFont());
        for (const std::pair<const std::string, int>& page : pageCounts) {
            PortGroupRow group;
            group.label = QString::fromUtf8(page.first.c_str());
            group.collapsed = true;
            group.portCount = page.second;
            _inputLabelWidth = std::max(_inputLabelWidth, groupMetrics.horizontalAdvance(groupRowText(group)));
        }
    }
    for (const PortNodeRow& row : _outputs) {
        _outputLabelWidth = std::max(_outputLabelWidth, metrics.horizontalAdvance(row.label));
    }

    rebuildPortItems();
    connectPortKnobs();

    int w, h;
    computeSize(&w, &h);
    resize(w, h);
    refreshFoldButton();
    refreshTitle();
    _body->geometryChanged();
} // PortNodeGui::refreshPorts

void
PortNodeGui::assignRows(NetworkNode* network)
{
    _groups.clear();
    NodePtr node = getNode();
    const NetworkPortFold fold = network ? network->getPortFold() : NetworkPortFold::All;
    const auto connected = [&node](std::size_t inputNb) {
        return node && node->getRealInput((int)inputNb);
    };
    // The inputs in the order they are drawn in, which assignInputRows() left in their rows.
    std::vector<std::size_t> order(_inputs.size());
    std::iota(order.begin(), order.end(), (std::size_t)0);
    std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
        return _inputs[a].row < _inputs[b].row;
    });
    for (PortNodeRow& row : _inputs) {
        row.drawn = true;
        row.onHeader = false;
    }
    for (PortNodeRow& row : _outputs) {
        row.drawn = true;
        row.onHeader = false;
    }
    const auto hideOnHeader = [](PortNodeRow* row) {
        row->drawn = false;
        row->onHeader = true;
    };

    if (_revealing) {
        int next = 0;
        for (std::size_t i : order) {
            if (_revealedInputs.count((int)i)) {
                _inputs[i].row = next++;
            } else {
                hideOnHeader(&_inputs[i]);
            }
        }
        if (!_revealedOutputs && (fold == NetworkPortFold::Header)) {
            for (PortNodeRow& row : _outputs) {
                hideOnHeader(&row);
            }
        }

        return;
    }

    if (fold == NetworkPortFold::Header) {
        for (PortNodeRow& row : _inputs) {
            hideOnHeader(&row);
        }
        for (PortNodeRow& row : _outputs) {
            hideOnHeader(&row);
        }
    } else {
        const auto shown = [this, fold, &connected](std::size_t inputNb) {
            return _inputs[inputNb].listed && ((fold == NetworkPortFold::All) || connected(inputNb));
        };
        // Groups mirror the pages of the node's knobs, in their order; a node whose ports all
        // sit on one page has none.
        std::vector<std::string> pages;
        std::set<std::string> portPages;
        if (network) {
            pages = network->layout().pages;
            for (const NetworkAttribute& attribute : network->layout().attributes) {
                if (!attribute.linkable) {
                    continue;
                }
                portPages.insert(attribute.page);
                if (std::find(pages.begin(), pages.end(), attribute.page) == pages.end()) {
                    pages.push_back(attribute.page);
                }
            }
        }
        if (portPages.size() < 2) {
            int next = 0;
            for (std::size_t i : order) {
                if (shown(i)) {
                    _inputs[i].row = next++;
                } else {
                    hideOnHeader(&_inputs[i]);
                }
            }
        } else {
            std::set<std::size_t> placed;
            int next = 0;
            for (const std::string& page : pages) {
                std::vector<std::size_t> members;
                for (std::size_t i : order) {
                    if ((_inputs[i].page == page) && shown(i)) {
                        members.push_back(i);
                    }
                }
                if (members.empty()) {
                    continue;
                }
                PortGroupRow group;
                group.page = page;
                group.label = QString::fromUtf8(page.c_str());
                group.row = next++;
                group.collapsed = network->isGroupCollapsed(page);
                group.portCount = (int)members.size();
                for (std::size_t i : members) {
                    placed.insert(i);
                    if (group.collapsed) {
                        _inputs[i].drawn = false;
                        _inputs[i].row = group.row;
                        group.holdsConnection = group.holdsConnection || connected(i);
                    } else {
                        _inputs[i].row = next++;
                    }
                }
                _groups.push_back(group);
            }
            for (std::size_t i = 0; i < _inputs.size(); ++i) {
                if (!placed.count(i)) {
                    hideOnHeader(&_inputs[i]);
                }
            }
        }
    }

    _hidesPorts = std::any_of(_inputs.begin(), _inputs.end(), [](const PortNodeRow& row) {
                      return !row.drawn;
                  })
        || std::any_of(_outputs.begin(), _outputs.end(), [](const PortNodeRow& row) {
                      return !row.drawn;
                  });
} // PortNodeGui::assignRows

int
PortNodeGui::rowCount() const
{
    int rows = 0;

    for (const PortNodeRow& row : _inputs) {
        if (row.drawn) {
            rows = std::max(rows, row.row + 1);
        }
    }
    for (const PortNodeRow& row : _outputs) {
        if (row.drawn) {
            rows = std::max(rows, row.row + 1);
        }
    }
    for (const PortGroupRow& group : _groups) {
        rows = std::max(rows, group.row + 1);
    }

    return rows;
}

bool
PortNodeGui::rowsFollowConnections() const
{
    if (_listFollowsConnections || (getPortFold() == NetworkPortFold::Connected)) {
        return true;
    }

    return std::any_of(_groups.begin(), _groups.end(), [](const PortGroupRow& group) {
        return group.collapsed;
    });
}

void
PortNodeGui::queueRefresh()
{
    if (_refreshQueued) {
        return;
    }
    _refreshQueued = true;
    QMetaObject::invokeMethod(this, [this]() {
        _refreshQueued = false;
        refreshPresentation(); }, Qt::QueuedConnection);
}

void
PortNodeGui::refreshPresentation()
{
    portLayout()->layoutInputs();
    refreshDownstreamPipes();
    updateBody();
}

NetworkPortFold
PortNodeGui::getPortFold() const
{
    NetworkNode* network = portLayout()->getNetworkNode();

    return network ? network->getPortFold() : NetworkPortFold::All;
}

NetworkPortFold
PortNodeGui::nextPortFold(NetworkPortFold fold)
{
    switch (fold) {
    case NetworkPortFold::All:
        return NetworkPortFold::Connected;
    case NetworkPortFold::Connected:
        return NetworkPortFold::Header;
    case NetworkPortFold::Header:
        break;
    }

    return NetworkPortFold::All;
}

QString
PortNodeGui::portFoldName(NetworkPortFold fold)
{
    switch (fold) {
    case NetworkPortFold::All:
        break;
    case NetworkPortFold::Connected:
        return QString::fromUtf8("connected");
    case NetworkPortFold::Header:
        return QString::fromUtf8("header");
    }

    return QString::fromUtf8("all");
}

QString
PortNodeGui::portFoldLabel(NetworkPortFold fold)
{
    switch (fold) {
    case NetworkPortFold::All:
        break;
    case NetworkPortFold::Connected:
        return tr("Show Connected Ports");
    case NetworkPortFold::Header:
        return tr("Show Header Only");
    }

    return tr("Show All Ports");
}

QString
PortNodeGui::groupRowText(const PortGroupRow& group)
{
    return group.collapsed ? QString::fromUtf8("%1 (%2)").arg(group.label).arg(group.portCount) : group.label;
}

QFont
PortNodeGui::groupFont()
{
    QFont f = textFont();

    f.setBold(true);

    return f;
}

double
PortNodeGui::groupIndent()
{
    return TO_DPIX(12);
}

const PortGroupRow*
PortNodeGui::expandedGroupHolding(int row) const
{
    for (const PortGroupRow& group : _groups) {
        if (!group.collapsed && (row > group.row) && (row <= group.row + group.portCount)) {
            return &group;
        }
    }

    return nullptr;
}

QRectF
PortNodeGui::groupRowClickRect(const PortGroupRow& group) const
{
    const QRectF body = bodyRect();
    const double labelLeft = body.left() + portInset() + PortListLayout::portRadius() + textPadding();
    const double textWidth = QFontMetricsF(groupFont()).horizontalAdvance(groupRowText(group));
    const double rowHeight = PortListLayout::rowHeight();

    return QRectF(body.left(), body.top() + getRowsTop() + rowHeight * group.row, labelLeft + textWidth + textPadding() - body.left(), rowHeight);
}

bool
PortNodeGui::handleClick(const QPointF& scenePos)
{
    NodePtr node = getNode();
    if (!node || !portLayout()->getNetworkNode() || _revealing) {
        return false;
    }
    const QPointF point = mapFromScene(scenePos);
    if (_foldButton && _foldButton->isVisible() && _foldButton->boundingRect().contains(point)) {
        setNetworkPortFold(node, nextPortFold(getPortFold()));

        return true;
    }
    for (const PortGroupRow& group : _groups) {
        if (groupRowClickRect(group).contains(point)) {
            const std::string page = group.page;
            const bool collapse = !group.collapsed;
            setNetworkGroupCollapsed(node, page, collapse);

            return true;
        }
    }

    return false;
}

int
PortNodeGui::inputAt(const QPointF& scenePos) const
{
    if (_revealing) {
        return -1;
    }
    const QRectF body = bodyRect();
    const QPointF point = mapFromScene(scenePos);
    const double rowHeight = PortListLayout::rowHeight();
    const double y = point.y() - body.top() - getRowsTop();

    if ((point.x() > body.center().x()) || (y < 0.)) {
        return -1;
    }
    const int row = (int)(y / rowHeight);
    for (std::size_t i = 0; i < _inputs.size(); ++i) {
        if (_inputs[i].drawn && (_inputs[i].row == row)) {
            return (int)i;
        }
    }

    return -1;
}

int
PortNodeGui::revealedInputAt(const QPointF& scenePos) const
{
    if (!_revealing) {
        return -1;
    }
    const QRectF body = bodyRect();
    const QPointF point = mapFromScene(scenePos);
    const double y = point.y() - body.top() - getRowsTop();

    if (!body.contains(point) || (y < 0.)) {
        return -1;
    }
    const int row = (int)(y / PortListLayout::rowHeight());
    for (std::size_t i = 0; i < _inputs.size(); ++i) {
        if (_inputs[i].drawn && (_inputs[i].row == row)) {
            return (int)i;
        }
    }

    return -1;
}

bool
PortNodeGui::hidesPorts() const
{
    return _hidesPorts;
}

void
PortNodeGui::revealPorts(const std::set<int>& inputs,
                         bool outputs)
{
    if (_revealing && (inputs == _revealedInputs) && (outputs == _revealedOutputs)) {
        return;
    }
    _revealing = true;
    _revealedInputs = inputs;
    _revealedOutputs = outputs;
    refreshPresentation();
}

void
PortNodeGui::endReveal()
{
    if (!_revealing) {
        return;
    }
    _revealing = false;
    _revealedInputs.clear();
    _revealedOutputs = false;
    refreshPresentation();
}

bool
PortNodeGui::isInputDrawn(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < (int)_inputs.size()) && _inputs[inputNb].drawn;
}

bool
PortNodeGui::isOutputDrawn(int outputIndex) const
{
    return (outputIndex >= 0) && (outputIndex < (int)_outputs.size()) && _outputs[outputIndex].drawn;
}

bool
PortNodeGui::isInputOnHeader(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < (int)_inputs.size()) && _inputs[inputNb].onHeader;
}

bool
PortNodeGui::isOutputOnHeader(int outputIndex) const
{
    return (outputIndex >= 0) && (outputIndex < (int)_outputs.size()) && _outputs[outputIndex].onHeader;
}

void
PortNodeGui::refreshFoldButton()
{
    if (!_foldButton) {
        return;
    }
    NetworkNode* network = portLayout()->getNetworkNode();
    _foldButton->setVisible(network != 0);
    if (!network) {
        return;
    }
    const QRectF body = bodyRect();
    const double side = PortListLayout::headerHeight() - stripeHeight();
    _foldButton->setZValue(getBaseDepth() + 1);
    _foldButton->setState(QRectF(body.right() - textPadding() / 2. - side, body.top() + stripeHeight(), side, side), network->getPortFold());
}

void
PortNodeGui::rebuildGroupItems()
{
    for (PortGroupItem* item : _groupItems) {
        delete item;
    }
    _groupItems.clear();

    NodePtr node = getNode();
    const QString nodeName = node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString();
    for (const PortGroupRow& group : _groups) {
        PortGroupItem* item = new PortGroupItem(this, group);
        item->setZValue(getBaseDepth() + 0.8);
        item->setData(kPortItemDataNode, nodeName);
        _groupItems.push_back(item);
    }
}

void
PortNodeGui::rebuildPortItems()
{
    for (PortItem* item : _portItems) {
        delete item;
    }
    _portItems.clear();

    NodePtr node = getNode();
    const QString nodeName = node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString();
    const QString inputSide = QString::fromUtf8("input");
    const QString outputSide = QString::fromUtf8("output");
    for (int side = 0; side < 2; ++side) {
        const std::vector<PortNodeRow>& rows = side ? _outputs : _inputs;
        for (const PortNodeRow& row : rows) {
            PortItem* item = new PortItem(this, row.look);
            item->setZValue(getBaseDepth() + 0.8);
            item->setData(kPortItemDataSide, side ? outputSide : inputSide);
            item->setData(kPortItemDataName, QString::fromUtf8(row.name.c_str()));
            item->setData(kPortItemDataNode, nodeName);
            item->setToolTip(row.label);
            item->setVisible(row.drawn);
            _portItems.push_back(item);
        }
    }
    rebuildGroupItems();
    placePortItems();
}

void
PortNodeGui::setInputPortHighlight(int inputNb,
                                   PortHighlightEnum highlight)
{
    if ((inputNb >= 0) && (inputNb < (int)_inputs.size()) && (inputNb < (int)_portItems.size())) {
        _portItems[inputNb]->setHighlight(highlight);
    }
}

void
PortNodeGui::setOutputPortHighlight(int outputIndex,
                                    PortHighlightEnum highlight)
{
    const std::size_t index = _inputs.size() + (std::size_t)outputIndex;

    if ((outputIndex >= 0) && (outputIndex < (int)_outputs.size()) && (index < _portItems.size())) {
        _portItems[index]->setHighlight(highlight);
    }
}

void
PortNodeGui::clearPortHighlights()
{
    for (PortItem* item : _portItems) {
        item->setHighlight(ePortHighlightNone);
    }
}

void
PortNodeGui::placePortItems()
{
    PortListLayout* layout = portLayout();
    std::size_t index = 0;

    for (std::size_t i = 0; (i < _inputs.size()) && (index < _portItems.size()); ++i, ++index) {
        _portItems[index]->setPos(layout->inputPortPosition((int)i));
    }
    for (std::size_t i = 0; (i < _outputs.size()) && (index < _portItems.size()); ++i, ++index) {
        _portItems[index]->setPos(layout->outputPortPosition((int)i));
    }
    const QRectF body = bodyRect();
    for (std::size_t i = 0; (i < _groups.size()) && (i < _groupItems.size()); ++i) {
        _groupItems[i]->setPos(body.left() + portInset(), body.top() + getRowsTop() + PortListLayout::rowHeight() * (_groups[i].row + 0.5));
    }
    if (_foldButton && _foldButton->isVisible()) {
        refreshFoldButton();
    }
}

void
PortNodeGui::connectPortKnobs()
{
    for (const QMetaObject::Connection& connection : _knobConnections) {
        QObject::disconnect(connection);
    }
    _knobConnections.clear();

    for (const PortNodeRow& row : _inputs) {
        KnobSignalSlotHandlerPtr handler = row.knob ? row.knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (!handler) {
            continue;
        }
        _knobConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
            if (_body) {
                _body->update();
            }
        }));
    }

    NodePtr node = getNode();
    KnobIPtr inputOutputs = node ? node->getKnobByName(kNetworkNodeParamInputOutputs) : KnobIPtr();
    KnobSignalSlotHandlerPtr handler = inputOutputs ? inputOutputs->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
    if (handler) {
        _knobConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
            refreshEdges();
        }));
    }
    for (const char* name : { kNetworkNodeParamPortFold, kNetworkNodeParamCollapsedGroups }) {
        KnobIPtr knob = node ? node->getKnobByName(name) : KnobIPtr();
        KnobSignalSlotHandlerPtr presentation = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
        if (presentation) {
            _knobConnections.push_back(QObject::connect(presentation.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
                queueRefresh();
            }));
        }
    }
}

double
PortNodeGui::getSummaryWidth() const
{
    return _hasSummaries ? summaryColumnWidth() : 0.;
}

double
PortNodeGui::getInputLabelWidth() const
{
    return _inputLabelWidth;
}

QString
PortNodeGui::valueSummaryText(const KnobIPtr& knob)
{
    if (!knob || std::dynamic_pointer_cast<KnobColor>(knob)) {
        return QString();
    }
    const int dimensions = knob->getDimension();
    if (dimensions > 4) {
        return QString();
    }
    QStringList values;
    if (Knob<double>* doubleKnob = dynamic_cast<Knob<double>*>(knob.get())) {
        for (int i = 0; i < dimensions; ++i) {
            values.push_back(QString::number(doubleKnob->getValue(i), 'g', 3));
        }
    } else if (std::dynamic_pointer_cast<KnobInt>(knob)) {
        Knob<int>* intKnob = dynamic_cast<Knob<int>*>(knob.get());
        for (int i = 0; intKnob && (i < dimensions); ++i) {
            values.push_back(QString::number(intKnob->getValue(i)));
        }
    }

    return values.join(QString::fromUtf8(" "));
}

bool
PortNodeGui::valueSummaryColor(const KnobIPtr& knob,
                               QColor* color)
{
    KnobColorPtr colorKnob = std::dynamic_pointer_cast<KnobColor>(knob);
    if (!colorKnob) {
        return false;
    }
    if (color) {
        const int dimensions = colorKnob->getDimension();
        const double r = colorKnob->getValue(0);
        const double g = (dimensions > 1) ? colorKnob->getValue(1) : r;
        const double b = (dimensions > 2) ? colorKnob->getValue(2) : r;
        *color = QColor::fromRgbF(linearToDisplay(r), linearToDisplay(g), linearToDisplay(b));
    }

    return true;
}

void
PortNodeGui::computeSize(int* w,
                         int* h) const
{
    const double portSpace = portInset() + PortListLayout::portRadius() + textPadding();
    double left = portSpace + _inputLabelWidth;
    if (_hasSummaries) {
        left += textPadding() + summaryColumnWidth();
    }
    const double right = _outputLabelWidth + portSpace;
    double width = left + right + columnGap();

    // A long name widens the node up to the widest a node gets, then is elided.
    const double button = portLayout()->getNetworkNode() ? (PortListLayout::headerHeight() - stripeHeight()) : 0.;
    const double titleWidth = QFontMetricsF(textFont()).horizontalAdvance(getTitleText()) + 2 * textPadding() + button + headerIconsWidth();
    width = std::max(width, std::min(titleWidth, (double)TO_DPIX(NODE_MAX_WIDTH)));
    width = std::max(width, (double)TO_DPIX(NODE_WIDTH) * 1.5);

    // The label wraps to the width the ports and title give the node, and only makes it taller.
    const double labelHeight = layoutLabel(width);

    const std::size_t rows = (std::size_t)rowCount();
    const double height = getHeaderHeight() + labelHeight + PortListLayout::rowHeight() * rows + (rows ? TO_DPIY(4) : 0);

    *w = (int)std::ceil(width);
    *h = (int)std::ceil(height);
}

void
PortNodeGui::getInitialSize(int* w,
                            int* h) const
{
    computeSize(w, h);
}

void
PortNodeGui::adjustSizeToContent(int* w,
                                 int* h,
                                 bool /*adjustToTextSize*/)
{
    computeSize(w, h);
}

void
PortNodeGui::resizeExtraContent(int /*w*/,
                                int /*h*/,
                                bool /*forceResize*/)
{
    refreshTitle();
    placeHeaderIcons();
    if (_label) {
        const QRectF body = bodyRect();
        _label->setPos(body.left() + textPadding(), body.top() + getHeaderHeight());
    }
    refreshSelectionGeometry();
    if (_body) {
        placePortItems();
        _body->geometryChanged();
    }
}

void
PortNodeGui::applyBrush(const QBrush& brush)
{
    NodeGui::applyBrush(brush);
    _headerColor = brush.color();
    if (_body) {
        _body->update();
    }
    if (_title) {
        _title->update();
    }
}

QString
PortNodeGui::getTitleText() const
{
    NodePtr node = getNode();

    return node ? QString::fromUtf8(node->getLabel().c_str()) : QString();
}

QRectF
PortNodeGui::titleRect() const
{
    const QRectF body = bodyRect();
    // The fold button, or a classic node's icons, take the header's right end.
    const double button = (_foldButton && _foldButton->isVisible()) ? (PortListLayout::headerHeight() - stripeHeight()) : 0.;
    const double reserved = button + headerIconsWidth();

    return QRectF(body.left() + textPadding(), body.top() + stripeHeight(), std::max(0., body.width() - 2 * textPadding() - reserved), getHeaderHeight() - stripeHeight());
}

void
PortNodeGui::refreshTitle()
{
    if (!_title) {
        return;
    }
    NodePtr node = getNode();
    const MissingPluginNode* placeholder = node ? dynamic_cast<const MissingPluginNode*>(node->getEffectInstance().get()) : 0;
    _title->setData(kPortItemDataNode, node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString());
    _title->setContent(titleRect(), getTitleText(), placeholder ? placeholder->getMissingSummary() : QString());
}

bool
PortNodeGui::isClassicNode() const
{
    return !portLayout()->getNetworkPorts() && !isMissingPlugin();
}

std::vector<QGraphicsPixmapItem*>
PortNodeGui::headerIcons() const
{
    std::vector<QGraphicsPixmapItem*> icons;
    if (!isClassicNode()) {
        return icons;
    }
    for (QGraphicsPixmapItem* icon : { static_cast<QGraphicsPixmapItem*>(getPluginIconItem()), getPresetIconItem() }) {
        if (icon && icon->isVisible() && !icon->boundingRect().isEmpty()) {
            icons.push_back(icon);
        }
    }

    return icons;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The scale that fits icon in the header under its stripe, never enlarging it.
double
headerIconScale(const QGraphicsPixmapItem* icon)
{
    const double space = PortListLayout::headerHeight() - stripeHeight() - 2 * TO_DPIY(kHeaderIconMargin);
    const double height = icon->boundingRect().height();

    return (height > space) ? (space / height) : 1.;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

double
PortNodeGui::headerIconsWidth() const
{
    double width = 0.;
    for (const QGraphicsPixmapItem* icon : headerIcons()) {
        width += icon->boundingRect().width() * headerIconScale(icon) + TO_DPIX(kHeaderIconMargin);
    }

    return width;
}

void
PortNodeGui::placeHeaderIcons()
{
    const QRectF body = bodyRect();
    const double top = body.top() + stripeHeight();
    const double height = PortListLayout::headerHeight() - stripeHeight();
    double right = body.right() - textPadding();
    for (QGraphicsPixmapItem* icon : headerIcons()) {
        const double scale = headerIconScale(icon);
        const QRectF rect = icon->boundingRect();
        icon->setScale(scale);
        right -= rect.width() * scale;
        icon->setPos(right - rect.left() * scale, top + (height - rect.height() * scale) / 2. - rect.top() * scale);
        right -= TO_DPIX(kHeaderIconMargin);
    }
}

QPointF
PortNodeGui::badgeCenter(NodeBadgeEnum badge,
                         const QRectF& bbox) const
{
    if (!isClassicNode()) {
        return NodeGui::badgeCenter(badge, bbox);
    }
    // In a row resting on the header's top edge, right-aligned: on a classic node's corners and
    // edges they would cover port rows and the title. Fixed slots: a badge turning on or off does
    // not move the others.
    static const NodeBadgeEnum order[] = {
        eNodeBadgeMessage,
        eNodeBadgeExpression,
        eNodeBadgePassThrough,
        eNodeBadgeAvailableViews,
        eNodeBadgeStreamIssues,
        eNodeBadgeLinkedNode,
        eNodeBadgeTemplate,
    };
    const double gap = TO_DPIX(kBadgeGap);
    double right = bbox.right();
    for (NodeBadgeEnum candidate : order) {
        const double diameter = badgeDiameter(candidate);
        if (candidate == badge) {
            // Whole pixels, as letter badges are laid out on them.
            return QPointF(std::floor(right - diameter / 2.), std::floor(bbox.top() + stripeHeight() - gap - diameter / 2.));
        }
        right -= diameter + gap;
    }

    return NodeGui::badgeCenter(badge, bbox);
}

std::vector<NodeGui::DecorationRect>
PortNodeGui::getContentSceneRects() const
{
    std::vector<DecorationRect> rects;
    rects.push_back(DecorationRect { QString::fromUtf8("title"), true, mapRectToScene(titleRect()) });
    if (_label && _hasLabel) {
        rects.push_back(DecorationRect { QString::fromUtf8("label"), _label->isVisible(), _label->mapRectToScene(_label->boundingRect()) });
    }
    const QRectF body = bodyRect();
    const double rowHeight = PortListLayout::rowHeight();
    const int rows = rowCount();
    for (int i = 0; i < rows; ++i) {
        const QRectF row(body.left(), body.top() + getRowsTop() + rowHeight * i, body.width(), rowHeight);
        rects.push_back(DecorationRect { QString::fromUtf8("row:%1").arg(i), true, mapRectToScene(row) });
    }

    return rects;
}

void
PortNodeGui::refreshSelectionGeometry()
{
    if (_selection) {
        NodePtr node = getNode();
        _selection->setData(kPortItemDataNode, node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString());
        _selection->setZValue(getBaseDepth() + 0.6);
        _selection->setGeometry(bodyRect());
    }
}

void
PortNodeGui::selectionLookChanged(bool selected)
{
    if (_selection) {
        _selection->setVisible(selected);
    }
    updateBody();
    if (_title) {
        _title->update();
    }
}

double
PortNodeGui::portInset()
{
    return portInsetWidth();
}

bool
PortNodeGui::isOutputConnected(int outputIndex) const
{
    NodePtr node = getNode();
    if (!node) {
        return false;
    }
    for (const NodeWPtr& weakOutput : node->getOutputs()) {
        NodePtr output = weakOutput.lock();
        const int inputCount = output ? output->getNInputs() : 0;
        for (int i = 0; i < inputCount; ++i) {
            if ((output->getRealInput(i) == node) && (portLayout()->outputIndexOf(PortListLayout::outputReadBy(output, i)) == outputIndex)) {
                return true;
            }
        }
    }

    return false;
}

void
PortNodeGui::updateBody()
{
    if (_body) {
        _body->update();
    }
}

int
PortNodeGui::getInputRow(int inputNb) const
{
    if ((inputNb >= 0) && (inputNb < (int)_inputs.size())) {
        return _inputs[inputNb].row;
    }

    return std::max(0, inputNb);
}

NATRON_NAMESPACE_EXIT

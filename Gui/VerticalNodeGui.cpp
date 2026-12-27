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

#include "VerticalNodeGui.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QColor>
#include <QFont>
#include <QGraphicsItem>
#include <QGraphicsPixmapItem>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Settings.h"

#include "Gui/Edge.h"
#include "Gui/EdgeLabelMetrics.h"
#include "Gui/EdgeLabelPlacement.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/VerticalLayout.h"

NATRON_NAMESPACE_ENTER

namespace {
const double kConnectorNameGap = 3.;
const double kSideDecorationGap = 2.;

// A thin edge that keeps a port apart from a body or background of its own colour: darker than the
// fill, or a grey just above it when the fill is too dark for that to show.
QColor
portOutlineColor(const QColor& fill)
{
    return (fill.lightnessF() < 0.25) ? QColor(110, 110, 110) : fill.darker(260);
}

QColor
hoveredPortColor(const QColor& fill)
{
    const double lift = 0.35;

    return QColor::fromRgbF(fill.redF() + (1. - fill.redF()) * lift, fill.greenF() + (1. - fill.greenF()) * lift, fill.blueF() + (1. - fill.blueF()) * lift);
}
} // namespace

/**
 * @brief The dots marking a vertical node's connectors on the edges of its body.
 **/
class VerticalConnectorDots
    : public QGraphicsItem {
public:
    VerticalConnectorDots(VerticalNodeGui* node)
        : QGraphicsItem(node)
        , _node(node)
        , _hovered()
    {
        setAcceptedMouseButtons(Qt::NoButton);
    }

    void setHovered(const ConnectorHit& hit)
    {
        _hovered = hit;
        update();
    }

    void refreshGeometry()
    {
        prepareGeometryChange();
        update();
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        const double margin = VerticalLayout::hoveredConnectorRadius() + 1.;

        return _node->bodyRect().adjusted(-margin, -margin, margin, margin);
    }

    // The dots alone, so that a press just outside one reaches the pipe leaving it.
    virtual QPainterPath shape() const OVERRIDE FINAL
    {
        QPainterPath path;
        const VerticalLayout* layout = _node->getVerticalLayout();
        if (!layout) {
            return path;
        }
        const double radius = VerticalLayout::hoveredConnectorRadius();
        const std::vector<Edge*>& inputs = _node->getInputsArrows();
        for (int i = 0; i < (int)inputs.size(); ++i) {
            QPointF point;
            QPointF tangent;
            if (layout->inputConnectorPosition(i, &point, &tangent)) {
                path.addEllipse(point, radius, radius);
            }
        }
        path.addEllipse(layout->outputConnectorPosition(), radius, radius);

        return path;
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* /*option*/,
                       QWidget* /*widget*/) OVERRIDE FINAL
    {
        const VerticalLayout* layout = _node->getVerticalLayout();
        if (!layout) {
            return;
        }
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        const std::vector<Edge*>& inputs = _node->getInputsArrows();
        for (int i = 0; i < (int)inputs.size(); ++i) {
            QPointF point;
            QPointF tangent;
            if (!layout->inputConnectorPosition(i, &point, &tangent)) {
                continue;
            }
            const bool hovered = (_hovered.kind == eConnectorKindInput) && (_hovered.inputNb == i);
            drawDot(painter, point, _node->connectorColor(i), hovered);
        }
        const bool outputHovered = (_hovered.kind == eConnectorKindOutput);
        drawDot(painter, layout->outputConnectorPosition(), _node->connectorColor(-1), outputHovered);
        painter->restore();
    }

private:
    static void drawDot(QPainter* painter,
                        const QPointF& centre,
                        const QColor& fill,
                        bool hovered)
    {
        // The outline is stroked inside the radius, so that it takes nothing from the icon's room.
        const double radius = (hovered ? VerticalLayout::hoveredConnectorRadius() : VerticalLayout::connectorRadius()) - 0.5;
        painter->setPen(QPen(portOutlineColor(fill), 1.));
        painter->setBrush(hovered ? hoveredPortColor(fill) : fill);
        painter->drawEllipse(centre, radius, radius);
    }

    VerticalNodeGui* _node;
    ConnectorHit _hovered;
};

VerticalNodeGui::VerticalNodeGui(QGraphicsItem* parent)
    : NodeGui(parent)
    , _dots(0)
    , _connectorName(0)
    , _shownConnector()
{
    setConnectorLayout(std::unique_ptr<ConnectorLayout>(new VerticalLayout(this)));
}

VerticalNodeGui::~VerticalNodeGui()
{
}

VerticalLayout*
VerticalNodeGui::getVerticalLayout() const
{
    return dynamic_cast<VerticalLayout*>(getConnectorLayout());
}

int
VerticalNodeGui::bodyCornerRadius() const
{
    return (int)VerticalLayout::cornerRadius();
}

void
VerticalNodeGui::createGui()
{
    NodeGui::createGui();

    const NodePtr node = getNode();
    const QString fullName = node ? QString::fromUtf8(node->getFullyQualifiedName().c_str()) : QString();
    // Lets scripts find the node's vertical items among the graph's.
    setData(0, QString::fromUtf8("verticalNode"));
    setData(1, fullName);

    _dots = new VerticalConnectorDots(this);
    _dots->setZValue(getBaseDepth() + 2);

    _connectorName = new NodeGraphSimpleTextItem(getDagGui(), this, true);
    _connectorName->setZValue(getBaseDepth() + 4);
    _connectorName->setAcceptedMouseButtons(Qt::NoButton);
    QFont f = _connectorName->font();
    f.setFamily(appFont);
    f.setPointSizeF(std::max(6., appFontSize * 0.85));
    _connectorName->setFont(f);
    _connectorName->setData(0, QString::fromUtf8("verticalConnectorName"));
    _connectorName->setData(1, fullName);
    _connectorName->hide();
}

void
VerticalNodeGui::getInitialSize(int* w,
                                int* h) const
{
    const VerticalLayout* layout = getVerticalLayout();
    *w = (int)std::ceil(layout ? layout->bodyWidth() : VerticalLayout::defaultBodyWidth());
    *h = (int)std::ceil(layout ? layout->bodyHeight() : VerticalLayout::defaultBodyHeight());
}

void
VerticalNodeGui::adjustSizeToContent(int* w,
                                     int* h,
                                     bool /*adjustToTextSize*/)
{
    // The body's size comes from its connectors alone: the name and label sit beside it.
    if (NodeGraphTextItem* name = getNameItem()) {
        name->setTextWidth(-1);
    }
    getInitialSize(w, h);
}

void
VerticalNodeGui::resizeExtraContent(int /*w*/,
                                    int /*h*/,
                                    bool /*forceResize*/)
{
    placeIcons();
    if (_dots) {
        _dots->refreshGeometry();
    }
    placeConnectorName();
    refreshInputNames();
}

void
VerticalNodeGui::placeIcons()
{
    const QRectF body = bodyRect();
    NodeGraphPixmapItem* icon = getPluginIconItem();
    const bool hasIcon = icon && icon->isVisibleTo(this);
    if (hasIcon) {
        icon->setPos(body.center() - icon->boundingRect().center());
    }
    QGraphicsPixmapItem* preset = getPresetIconItem();
    if (!preset || !preset->isVisibleTo(this)) {
        return;
    }
    const QRectF rect = preset->boundingRect();
    if (rect.isEmpty()) {
        return;
    }
    // Clear of the largest badge that can straddle the left edge, shown or not: the icon would
    // otherwise change size as badges come and go.
    double badgeReach = 0.;
    for (NodeBadgeEnum badge : kBadgeOrder) {
        badgeReach = std::max(badgeReach, badgeDiameter(badge) / 2.);
    }
    const double gap = TO_DPIX(kSideDecorationGap);
    const double left = body.left() + badgeReach + gap;
    const double right = hasIcon ? (icon->mapRectToParent(icon->boundingRect()).left() - gap) : (body.right() - badgeReach - gap);
    const double height = body.height() - 2. * (VerticalLayout::hoveredConnectorRadius() + gap);
    const double scale = std::min(1., std::min((right - left) / rect.width(), height / rect.height()));
    if (scale <= 0.) {
        return;
    }
    const double centreX = hasIcon ? (right - rect.width() * scale / 2.) : body.center().x();
    preset->setTransformationMode(Qt::SmoothTransformation);
    preset->setScale(scale);
    preset->setPos(QPointF(centreX, body.center().y()) - rect.center() * scale);
}

QPointF
VerticalNodeGui::badgeCenter(NodeBadgeEnum badge,
                             const QRectF& bbox) const
{
    // On the left edge, the one side without connectors or text, then outwards from it. A hidden
    // badge takes no room.
    const double centreY = std::floor(bbox.center().y());
    const double gap = TO_DPIX(kSideDecorationGap);
    double centreX = std::floor(bbox.left());
    bool nearest = true;

    for (NodeBadgeEnum candidate : kBadgeOrder) {
        if ((candidate != badge) && !isBadgeShown(candidate)) {
            continue;
        }
        const double radius = badgeDiameter(candidate) / 2.;
        if (!nearest) {
            // Whole pixels, as letter badges are laid out on them.
            centreX = std::floor(centreX - gap - radius);
        }
        if (candidate == badge) {
            return QPointF(centreX, centreY);
        }
        nearest = false;
        // From here on the outer edge of the badges placed so far.
        centreX -= radius;
    }

    return NodeGui::badgeCenter(badge, bbox);
}

QColor
VerticalNodeGui::connectorColor(int inputNb) const
{
    const Edge* edge = getInputArrow(inputNb);

    return edge ? edge->getKindColor() : QColor(Qt::black);
}

void
VerticalNodeGui::onEdgeKindColorChanged()
{
    if (_dots) {
        _dots->update();
    }
}

std::vector<NodeGui::DecorationRect>
VerticalNodeGui::getConnectorSceneRects() const
{
    std::vector<DecorationRect> rects;
    const VerticalLayout* layout = getVerticalLayout();
    if (!layout) {
        return rects;
    }
    const double radius = VerticalLayout::hoveredConnectorRadius();
    const QSizeF size(2. * radius, 2. * radius);
    const std::vector<Edge*>& inputs = getInputsArrows();
    for (int i = 0; i < (int)inputs.size(); ++i) {
        QPointF point;
        QPointF tangent;
        if (layout->inputConnectorPosition(i, &point, &tangent)) {
            rects.push_back(DecorationRect { QString::fromUtf8("input:%1").arg(i), true, mapRectToScene(QRectF(point - QPointF(radius, radius), size)) });
        }
    }
    const QPointF output = layout->outputConnectorPosition();
    rects.push_back(DecorationRect { QString::fromUtf8("output"), true, mapRectToScene(QRectF(output - QPointF(radius, radius), size)) });
    NodeGraphTextItem* name = getNameItem();
    if (name) {
        rects.push_back(DecorationRect { QString::fromUtf8("name"), name->isVisible(), name->mapRectToScene(name->boundingRect()) });
    }
    for (int i = 0; i < (int)_inputNames.size(); ++i) {
        if (_inputNames[i]) {
            rects.push_back(DecorationRect { QString::fromUtf8("label:%1").arg(i), _inputNames[i]->isVisible(), _inputNames[i]->mapRectToScene(_inputNames[i]->boundingRect()) });
        }
    }
    if (_connectorName) {
        rects.push_back(DecorationRect { QString::fromUtf8("hover:name"), _connectorName->isVisible(), _connectorName->mapRectToScene(_connectorName->boundingRect()) });
    }

    return rects;
}

void
VerticalNodeGui::showConnectorName(const ConnectorHit& hit)
{
    const VerticalLayout* layout = getVerticalLayout();
    if (!layout || !_connectorName || !_dots) {
        return;
    }
    if ((hit.kind == _shownConnector.kind) && (hit.inputNb == _shownConnector.inputNb) && (hit.outputName == _shownConnector.outputName) && _connectorName->isVisible()) {
        return;
    }
    _shownConnector = hit;
    const std::string name = layout->connectorName(hit);
    _connectorName->setText(QString::fromUtf8(name.c_str()));
    _connectorName->setBrush(contrastingLabelTextColor(getNameBackgroundColor()));
    const bool namedAlready = (hit.kind == eConnectorKindInput) && (hit.inputNb >= 0) && (hit.inputNb < (int)_inputNames.size()) && _inputNames[hit.inputNb] && _inputNames[hit.inputNb]->isVisible();
    _connectorName->setVisible(!name.empty() && !namedAlready);
    _dots->setHovered(hit);
    placeConnectorName();
}

NodeGraphSimpleTextItem*
VerticalNodeGui::inputNameItem(int inputNb)
{
    if (inputNb >= (int)_inputNames.size()) {
        _inputNames.resize(inputNb + 1, 0);
    }
    if (!_inputNames[inputNb]) {
        NodeGraphSimpleTextItem* item = new NodeGraphSimpleTextItem(getDagGui(), this, false);
        item->setHiddenAtLowDetail(true);
        item->setZValue(getBaseDepth() + 4);
        item->setAcceptedMouseButtons(Qt::NoButton);
        QFont f = qApp->font();
        if (!appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled()) {
            f.setStyleStrategy(QFont::NoAntialias);
        }
        item->setFont(f);
        item->setData(0, QString::fromUtf8("verticalInputName"));
        item->setData(1, QString::fromUtf8(getNode()->getFullyQualifiedName().c_str()));
        item->hide();
        _inputNames[inputNb] = item;
    }

    return _inputNames[inputNb];
}

void
VerticalNodeGui::refreshInputNames()
{
    for (NodeGraphSimpleTextItem* item : _inputNames) {
        if (item) {
            item->hide();
        }
    }
    const VerticalLayout* layout = getVerticalLayout();
    const NodePtr node = getNode();
    if (!_dots || !layout || !node || (appPTR->getCurrentSettings()->getVerticalInputNames() != Settings::eVerticalInputNamesAlways)) {
        return;
    }
    const std::vector<NodeWPtr>& connections = node->getGuiInputs();
    // A connector has no arrow, so its dot's reach stands in for the arrow the names keep clear of.
    const double reach = VerticalLayout::hoveredConnectorRadius();
    std::vector<int> inputNbs;
    std::vector<DanglingInputArrow> arrows;
    for (int i = 0; i < (int)connections.size(); ++i) {
        QPointF point;
        QPointF tangent;
        if (connections[i].lock() || !layout->inputConnectorPosition(i, &point, &tangent)) {
            continue;
        }
        NodeGraphSimpleTextItem* item = inputNameItem(i);
        item->setText(QString::fromUtf8(node->getInputLabel(i).c_str()));
        EdgeLabelMetrics metrics;
        metrics.update(item->text(), item->font());
        DanglingInputArrow arrow;
        arrow.nodeToFreeEnd = QLineF(point, point + tangent * reach);
        arrow.textSize = QSizeF(metrics.width(), metrics.height());
        inputNbs.push_back(i);
        arrows.push_back(arrow);
    }
    std::vector<QRectF> obstacles;
    NodeGraphTextItem* name = getNameItem();
    if (name && name->isVisible()) {
        obstacles.push_back(mapRectFromScene(name->mapRectToScene(name->boundingRect())));
    }
    const std::vector<PipeLabelLayout> layouts = placeDanglingInputLabels(arrows, bodyRect(), 0., obstacles);
    for (std::size_t i = 0; i < inputNbs.size(); ++i) {
        NodeGraphSimpleTextItem* item = _inputNames[inputNbs[i]];
        item->setPos(layouts[i].topLeft);
        item->styleAsInputName(layouts[i].plate);
        item->setVisible(layouts[i].visible);
    }
}

void
VerticalNodeGui::hideConnectorName()
{
    _shownConnector = ConnectorHit();
    if (_connectorName) {
        _connectorName->hide();
    }
    if (_dots) {
        _dots->setHovered(ConnectorHit());
    }
}

void
VerticalNodeGui::placeConnectorName()
{
    const VerticalLayout* layout = getVerticalLayout();
    if (!layout || !_connectorName || !_connectorName->isVisible()) {
        return;
    }
    const QRectF text = _connectorName->boundingRect();
    const double reach = VerticalLayout::hoveredConnectorRadius() + kConnectorNameGap;
    QPointF point;
    QPointF tangent;
    if (_shownConnector.kind == eConnectorKindOutput) {
        point = layout->outputConnectorPosition();
        tangent = QPointF(0., 1.);
    } else if (!layout->inputConnectorPosition(_shownConnector.inputNb, &point, &tangent)) {
        _connectorName->hide();

        return;
    }
    // Off the body, to the right of the pipe, so neither the pipe nor the body covers it.
    bool below = tangent.y() > 0.5;
    double y = below ? point.y() + reach : point.y() - text.height() - reach;
    NodeGraphTextItem* name = getNameItem();
    if ((tangent.x() > 0.5) && name && name->isVisible()) {
        // The node's name sits right of the masks, so a mask's goes over or under it, whichever is
        // nearer.
        const QRectF nameRect = name->mapRectToParent(name->boundingRect());
        below = (point.y() - nameRect.top()) > (nameRect.bottom() - point.y());
        y = below ? std::max(point.y() + reach, nameRect.bottom()) : std::min(y, nameRect.top() - text.height());
    }
    _connectorName->setPos(point.x() + reach, y);
}

NATRON_NAMESPACE_EXIT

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
#include <QBrush>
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

#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/VerticalLayout.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kCornerRadius = 6;
const double kConnectorNameGap = 3.;
const double kSideDecorationGap = 3.;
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
        const double margin = 2. * VerticalLayout::connectorRadius() + 1.;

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
        const double radius = 1.5 * VerticalLayout::connectorRadius();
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
        const double radius = VerticalLayout::connectorRadius();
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
            drawDot(painter, point, hovered ? radius * 1.5 : radius, hovered, layout->isMaskInput(i));
        }
        const bool outputHovered = (_hovered.kind == eConnectorKindOutput);
        drawDot(painter, layout->outputConnectorPosition(), outputHovered ? radius * 1.5 : radius, outputHovered, false);
        painter->restore();
    }

private:
    static void drawDot(QPainter* painter,
                        const QPointF& centre,
                        double radius,
                        bool hovered,
                        bool mask)
    {
        const QColor outline = mask ? QColor(150, 190, 230) : QColor(210, 210, 210);
        painter->setPen(QPen(outline, 1.5));
        painter->setBrush(hovered ? QBrush(outline) : QBrush(QColor(40, 40, 40)));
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
    return TO_DPIX(kCornerRadius);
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
    const QRectF body = bodyRect();
    NodeGraphPixmapItem* icon = getPluginIconItem();
    if (icon && icon->isVisible()) {
        const QRectF iconRect = icon->boundingRect();
        icon->setPos(body.center() - iconRect.center());
    }
    QGraphicsPixmapItem* preset = getPresetIconItem();
    if (preset && preset->isVisible()) {
        const QRectF presetRect = preset->boundingRect();
        preset->setPos(body.left() - TO_DPIX(kSideDecorationGap) - presetRect.right(), body.center().y() - presetRect.center().y());
    }
    if (_dots) {
        _dots->refreshGeometry();
    }
    placeConnectorName();
}

double
VerticalNodeGui::presetIconReach() const
{
    QGraphicsPixmapItem* preset = getPresetIconItem();

    return (preset && preset->isVisible()) ? (preset->boundingRect().width() + TO_DPIX(kSideDecorationGap)) : 0.;
}

QPointF
VerticalNodeGui::badgeCenter(NodeBadgeEnum badge,
                             const QRectF& bbox) const
{
    // Left of the body, the one side no connector or text uses, nearest first, so that none
    // covers a dot. Fixed slots: a badge turning on or off does not move the others.
    static const NodeBadgeEnum columns[][2] = {
        { eNodeBadgeMessage, eNodeBadgeMessage },
        { eNodeBadgeTemplate, eNodeBadgeTemplate },
        { eNodeBadgeLinkedNode, eNodeBadgeLinkedNode },
        { eNodeBadgeExpression, eNodeBadgePassThrough },
        { eNodeBadgeAvailableViews, eNodeBadgeStreamIssues },
    };
    const double gap = TO_DPIX(kSideDecorationGap);
    const double centreY = bbox.center().y();
    double right = bbox.left() - gap - presetIconReach();

    for (const auto& column : columns) {
        const bool stacked = column[0] != column[1];
        const double width = std::max(badgeDiameter(column[0]), badgeDiameter(column[1]));
        for (int i = 0; i < (stacked ? 2 : 1); ++i) {
            if (column[i] != badge) {
                continue;
            }
            const double radius = badgeDiameter(badge) / 2.;
            const double offset = stacked ? ((i == 0) ? -1. : 1.) * (radius + gap / 2.) : 0.;

            // Whole pixels, as letter badges are laid out on them.
            return QPointF(std::floor(right - width / 2.), std::floor(centreY + offset));
        }
        right -= width + gap;
    }

    return NodeGui::badgeCenter(badge, bbox);
}

std::vector<NodeGui::DecorationRect>
VerticalNodeGui::getConnectorSceneRects() const
{
    std::vector<DecorationRect> rects;
    const VerticalLayout* layout = getVerticalLayout();
    if (!layout) {
        return rects;
    }
    const double radius = 1.5 * VerticalLayout::connectorRadius();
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
    _connectorName->setVisible(!name.empty());
    _dots->setHovered(hit);
    placeConnectorName();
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
    const double reach = 1.5 * VerticalLayout::connectorRadius() + kConnectorNameGap;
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
    const bool below = tangent.y() > 0.5;
    _connectorName->setPos(point.x() + reach, below ? point.y() + reach : point.y() - text.height() - reach);
}

NATRON_NAMESPACE_EXIT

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

#include "NodeGraphDiffOverlay.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QBrush>
#include <QFont>
#include <QGraphicsRectItem>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QTransform>
#include <QtCore/QMetaObject>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/ProjectMerge.h"

#include "Gui/Gui.h"
#include "Gui/GuiDefines.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {

// GpuRegionOverlay tags its scrims under key 0 too, by another name.
const int kTintKey = 0;
const char* const kTintName = "NodeDiffTint";
// Above the edges and below the GPU region outlines.
const double kGhostDepth = 13.;
// NodeGui's change badge and the expression badge right of it, at 1x.
const double kBadgeDiameter = 18.;
const double kWarnDiameter = 10.;

QGraphicsRectItem*
tintItemOf(NodeGui* gui)
{
    for (QGraphicsItem* child : gui->childItems()) {
        if (child->data(kTintKey).toString() == QString::fromUtf8(kTintName)) {
            return static_cast<QGraphicsRectItem*>(child);
        }
    }

    return 0;
}

} // namespace

NodeDiffGhostItem::NodeDiffGhostItem(QGraphicsItem* parent,
                                     const std::string& nodeId,
                                     const QRectF& rect,
                                     const QString& label,
                                     const QColor& color)
    : QGraphicsObject(parent)
    , _nodeId(nodeId)
    , _rect(rect)
    , _label(label)
    , _color(color)
    , _selected(false)
    , _dimmed(false)
{
    setZValue(kGhostDepth);
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
}

void
NodeDiffGhostItem::setGhostSelected(bool selected)
{
    if (_selected != selected) {
        _selected = selected;
        update();
    }
}

void
NodeDiffGhostItem::setDimmed(bool dimmed)
{
    if (_dimmed != dimmed) {
        _dimmed = dimmed;
        update();
    }
}

QRectF
NodeDiffGhostItem::badgeRect() const
{
    // As NodeGui places its change badge: left of the expression badge at the top-right corner.
    const double diameter = TO_DPIX(kBadgeDiameter);
    const double offset = TO_DPIX(kWarnDiameter) / 2. + diameter / 2. + TO_DPIX(2);
    const QPointF center(_rect.right() - offset, _rect.top());

    return QRectF(center.x() - diameter / 2., center.y() - diameter / 2., diameter, diameter);
}

bool
NodeDiffGhostItem::hits(const QPointF& local) const
{
    if (_rect.contains(local)) {
        return true;
    }
    const QRectF badge = badgeRect();
    const QPointF delta = local - badge.center();

    return (delta.x() * delta.x() + delta.y() * delta.y()) <= (badge.width() * badge.width() / 4.);
}

QRectF
NodeDiffGhostItem::boundingRect() const
{
    return _rect.adjusted(-4., -4., 4., 4.).united(badgeRect().adjusted(-1., -1., 1., 1.));
}

void
NodeDiffGhostItem::paint(QPainter* painter,
                         const QStyleOptionGraphicsItem* /*option*/,
                         QWidget* /*widget*/)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const qreal opacity = painter->opacity();
    if (_dimmed) {
        painter->setOpacity(opacity * 0.35);
    }
    QColor fill = _color;
    fill.setAlphaF(0.25);
    QPen outline(_color);
    outline.setWidthF(1.5);
    outline.setStyle(Qt::DashLine);
    outline.setCosmetic(true);
    painter->setPen(outline);
    painter->setBrush(fill);
    painter->drawRect(_rect);
    if (_selected) {
        // White, as a selected node's outline.
        QPen selection(Qt::white);
        selection.setWidthF(2.);
        selection.setCosmetic(true);
        painter->setPen(selection);
        painter->setBrush(Qt::NoBrush);
        painter->drawRect(_rect.adjusted(-2., -2., 2., 2.));
    }
    QFont font;
    font.setPixelSize(11);
    painter->setFont(font);
    painter->setPen(_color.lighter(140));
    painter->drawText(_rect, Qt::AlignCenter, _label);
    painter->setOpacity(opacity);

    // The change badge a live node shows, in its colours, so a ghost opens its changes the same way.
    const QRectF badge = badgeRect();
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(255, 176, 30));
    painter->drawEllipse(badge);
    const double rad = badge.width() / 2.;
    QPainterPath delta;
    delta.moveTo(0., -0.42 * rad);
    delta.lineTo(0.42 * rad, 0.32 * rad);
    delta.lineTo(-0.42 * rad, 0.32 * rad);
    delta.closeSubpath();
    painter->setBrush(QColor(30, 30, 30));
    painter->drawPath(delta.translated(badge.center()));
    painter->restore();
}

NodeDiffWireItem::NodeDiffWireItem(QGraphicsItem* parent)
    : QGraphicsObject(parent)
    , _wires()
    , _bounds()
{
    setZValue(kGhostDepth);
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
}

void
NodeDiffWireItem::setWires(std::vector<Wire> wires)
{
    QRectF bounds;
    for (const Wire& wire : wires) {
        bounds = bounds.united(QRectF(wire.line.p1(), wire.line.p2()).normalized().adjusted(-2., -2., 2., 2.));
    }
    update(_bounds);
    if (bounds != _bounds) {
        prepareGeometryChange();
        _bounds = bounds;
    }
    _wires = std::move(wires);
    update(_bounds);
}

QRectF
NodeDiffWireItem::boundingRect() const
{
    return _bounds;
}

void
NodeDiffWireItem::paint(QPainter* painter,
                        const QStyleOptionGraphicsItem* /*option*/,
                        QWidget* /*widget*/)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    for (const Wire& wire : _wires) {
        QPen pen(wire.color);
        pen.setWidthF(1.5);
        pen.setStyle(Qt::DashLine);
        pen.setCosmetic(true);
        painter->setPen(pen);
        painter->drawLine(wire.line);
    }
    painter->restore();
}

NodeGraphDiffOverlay::NodeGraphDiffOverlay(NodeGraph* graph,
                                           QGraphicsItem* nodeRoot)
    : QObject(graph)
    , _graph(graph)
    , _nodeRoot(nodeRoot)
    , _ghosts()
    , _wires(new NodeDiffWireItem(nodeRoot))
    , _selectedGhosts()
    , _tints()
    , _neighbours()
    , _displayMoved()
    , _pending(false)
{
    _wires->setObjectName(QString::fromUtf8("NodeDiffWireItem"));
    _wires->hide();
    Gui* gui = graph->getGui();
    if (gui) {
        QObject::connect(gui, SIGNAL(graphComparisonChanged()), this, SLOT(refresh()));
    }
    schedule();
}

NodeGraphDiffOverlay::~NodeGraphDiffOverlay()
{
    // The scene owns the items.
}

QColor
NodeGraphDiffOverlay::tintColor(TintEnum tint)
{
    switch (tint) {
    case eTintAdded:
    case eTintLocal:
        return QColor(70, 200, 90);
    case eTintRemoved:
        return removedColor();
    case eTintNone:
    case eTintChanged:
        break;
    }

    return QColor(255, 176, 30);
}

QColor
NodeGraphDiffOverlay::removedColor()
{
    return QColor(230, 70, 60);
}

QColor
NodeGraphDiffOverlay::incomingColor()
{
    return QColor(70, 150, 255);
}

// Where the segment from inside rect towards outside leaves rect.
static QPointF
edgePoint(const QRectF& rect,
          const QPointF& outside)
{
    const QPointF center = rect.center();
    const double dx = outside.x() - center.x();
    const double dy = outside.y() - center.y();
    if ((dx == 0.) && (dy == 0.)) {
        return center;
    }
    const double sx = (dx != 0.) ? (rect.width() / 2.) / std::abs(dx) : 1e300;
    const double sy = (dy != 0.) ? (rect.height() / 2.) / std::abs(dy) : 1e300;
    const double s = std::min(1., std::min(sx, sy));

    return QPointF(center.x() + dx * s, center.y() + dy * s);
}

QLineF
NodeGraphDiffOverlay::wireBetween(const QRectF& source,
                                  const QRectF& reader)
{
    return QLineF(edgePoint(source, reader.center()), edgePoint(reader, source.center()));
}

std::string
NodeGraphDiffOverlay::groupIdOf(const NodeGraph* graph)
{
    const std::shared_ptr<NodeGroup> group = std::dynamic_pointer_cast<NodeGroup>(graph->getGroup());
    const NodePtr node = group ? group->getNode() : NodePtr();

    return node ? node->getNodeId() : std::string();
}

void
NodeGraphDiffOverlay::schedule()
{
    if (_pending) {
        return;
    }
    _pending = true;
    QMetaObject::invokeMethod(this, "refresh", Qt::QueuedConnection);
}

void
NodeGraphDiffOverlay::noteNodeChanged(NodeGui* node)
{
    if (!node) {
        return;
    }
    if (_tints.count(node)) {
        fitTint(node);
    }
    if (_neighbours.count(node)) {
        schedule();
    }
}

NodeGraphDiffOverlay::TintEnum
NodeGraphDiffOverlay::tintOf(const NodeGui* node) const
{
    std::unordered_map<const NodeGui*, TintEnum>::const_iterator found = _tints.find(node);

    return (found == _tints.end()) ? eTintNone : found->second;
}

int
NodeGraphDiffOverlay::ghostCount() const
{
    return (int)_ghosts.size();
}

QRectF
NodeGraphDiffOverlay::ghostRect(int index) const
{
    if ((index < 0) || (index >= ghostCount())) {
        return QRectF();
    }

    return _ghosts[index]->rect();
}

QRectF
NodeGraphDiffOverlay::ghostBadgeRect(int index) const
{
    if ((index < 0) || (index >= ghostCount())) {
        return QRectF();
    }

    return _ghosts[index]->badgeRect();
}

std::vector<std::string>
NodeGraphDiffOverlay::ghostIds() const
{
    std::vector<std::string> ids;
    for (const NodeDiffGhostItem* ghost : _ghosts) {
        ids.push_back(ghost->nodeId());
    }

    return ids;
}

QRectF
NodeGraphDiffOverlay::ghostRectOf(const std::string& nodeId) const
{
    for (const NodeDiffGhostItem* ghost : _ghosts) {
        if (ghost->nodeId() == nodeId) {
            return ghost->rect();
        }
    }

    return QRectF();
}

std::string
NodeGraphDiffOverlay::ghostIdAt(const QPointF& scenePos) const
{
    const QPointF local = _nodeRoot->mapFromScene(scenePos);
    for (std::vector<NodeDiffGhostItem*>::const_reverse_iterator it = _ghosts.rbegin(); it != _ghosts.rend(); ++it) {
        if ((*it)->hits(local)) {
            return (*it)->nodeId();
        }
    }

    return std::string();
}

std::vector<std::string>
NodeGraphDiffOverlay::ghostIdsWithin(const QRectF& sceneRect) const
{
    const QRectF local = _nodeRoot->mapFromScene(sceneRect).boundingRect();
    std::vector<std::string> ids;
    for (const NodeDiffGhostItem* ghost : _ghosts) {
        if (local.contains(ghost->rect())) {
            ids.push_back(ghost->nodeId());
        }
    }

    return ids;
}

void
NodeGraphDiffOverlay::setGhostSelection(const std::set<std::string>& nodeIds)
{
    std::set<std::string> kept;
    for (const NodeDiffGhostItem* ghost : _ghosts) {
        if (nodeIds.count(ghost->nodeId())) {
            kept.insert(ghost->nodeId());
        }
    }
    if (kept == _selectedGhosts) {
        return;
    }
    _selectedGhosts = std::move(kept);
    applyGhostSelection();
    Q_EMIT ghostSelectionChanged();
}

void
NodeGraphDiffOverlay::toggleGhostSelected(const std::string& nodeId)
{
    std::set<std::string> ids = _selectedGhosts;
    if (!ids.erase(nodeId)) {
        ids.insert(nodeId);
    }
    setGhostSelection(ids);
}

void
NodeGraphDiffOverlay::clearGhostSelection()
{
    setGhostSelection(std::set<std::string>());
}

void
NodeGraphDiffOverlay::applyGhostSelection()
{
    for (NodeDiffGhostItem* ghost : _ghosts) {
        ghost->setGhostSelected(_selectedGhosts.count(ghost->nodeId()) != 0);
    }
}

void
NodeGraphDiffOverlay::fitTint(NodeGui* gui)
{
    QGraphicsRectItem* tint = tintItemOf(gui);
    if (!tint) {
        return;
    }
    qreal top = 0.;
    for (QGraphicsItem* child : gui->childItems()) {
        if (child != tint) {
            top = std::max(top, child->zValue());
        }
    }
    const QRectF rect = gui->boundingRect();
    if ((tint->zValue() != top + 1.) || (tint->rect() != rect)) {
        tint->setZValue(top + 1.);
        tint->setRect(rect);
        _graph->repaintLowDetailItem(gui);
    }
}

bool
NodeGraphDiffOverlay::isGhostDimmed(const std::string& nodeId) const
{
    for (const NodeDiffGhostItem* ghost : _ghosts) {
        if (ghost->nodeId() == nodeId) {
            return ghost->isDimmed();
        }
    }

    return false;
}

void
NodeGraphDiffOverlay::refresh()
{
    _pending = false;
    Gui* gui = _graph->getGui();
    const ProjectMerge::ChangeSummary* summary = gui ? gui->getGraphComparison() : 0;

    std::map<std::string, const ProjectMerge::NodeChange*> changes;
    if (summary) {
        for (const ProjectMerge::NodeChange& change : summary->nodes) {
            changes[change.nodeId] = &change;
        }
    }

    // An update preview compares the graph with what the update would make of it, so its added
    // nodes are the ones the update removes and its ghosts the ones it adds.
    const bool update = gui && gui->hasPendingTemplateUpdate();
    const QColor ghostColor = update ? incomingColor() : removedColor();

    std::map<std::string, NodeGuiPtr> live;
    std::unordered_map<const NodeGui*, TintEnum> tints;
    bool repainted = false;
    for (const NodeGuiPtr& node : _graph->getAllActiveNodes()) {
        const NodePtr internal = node ? node->getNode() : NodePtr();
        if (!internal) {
            continue;
        }
        const std::string id = internal->getNodeId();
        live[id] = node;
        TintEnum tint = eTintNone;
        std::map<std::string, const ProjectMerge::NodeChange*>::const_iterator found = changes.find(id);
        if (found != changes.end()) {
            if (found->second->kind == ProjectMerge::NodeChange::eAdded) {
                // A node the update removes that the user keeps reads as a local edit it keeps.
                if (!update) {
                    tint = eTintAdded;
                } else {
                    tint = gui->isNodeKeptInUpdate(id) ? eTintLocal : eTintRemoved;
                }
            } else if (found->second->kind == ProjectMerge::NodeChange::eChanged) {
                tint = eTintChanged;
            }
        }
        if (update && summary && (tint == eTintNone) && summary->findKept(id)) {
            tint = eTintLocal;
        }
        node->setChangeMarkerShown(tint != eTintNone);
        node->refreshMergeConflictBadge();
        QGraphicsRectItem* item = tintItemOf(node.get());
        if (tint == eTintNone) {
            if (item) {
                delete item;
                _graph->repaintLowDetailItem(node.get());
                repainted = true;
            }
            continue;
        }
        tints[node.get()] = tint;
        const QColor color = tintColor(tint);
        QColor fill = color;
        fill.setAlphaF(0.35);
        QPen pen(color);
        pen.setWidthF(2.);
        pen.setCosmetic(true);
        if (!item) {
            item = new QGraphicsRectItem(node.get());
            item->setData(kTintKey, QString::fromUtf8(kTintName));
            item->setAcceptedMouseButtons(Qt::NoButton);
            item->setAcceptHoverEvents(false);
        }
        if ((item->brush().color() != fill) || (item->pen().color() != color)) {
            item->setBrush(fill);
            item->setPen(pen);
            _graph->repaintLowDetailItem(node.get());
            repainted = true;
        }
    }
    _tints = std::move(tints);
    // Placed before the wires are measured, which follow the items' transforms.
    applyDisplayMoves(update ? summary : 0, live);
    for (const std::pair<const NodeGui* const, TintEnum>& entry : _tints) {
        fitTint(const_cast<NodeGui*>(entry.first));
    }

    const std::string groupId = groupIdOf(this->_graph);
    const QSizeF size(TO_DPIX(NODE_WIDTH), TO_DPIY(NODE_HEIGHT));
    std::map<std::string, QRectF> ghostRects;
    for (NodeDiffGhostItem* ghost : _ghosts) {
        delete ghost;
    }
    const bool hadGhosts = !_ghosts.empty() || _wires->isVisible();
    _ghosts.clear();
    const QColor keptColor = tintColor(eTintLocal);
    // Ghosts in the order of the wires drawn from them, with their colours.
    std::vector<std::pair<const ProjectMerge::NodeChange*, QColor>> ghostChanges;
    const auto addGhost = [&](const ProjectMerge::NodeChange& change, const QColor& color) {
        if ((change.kind != ProjectMerge::NodeChange::eRemoved) || (change.parentId != groupId) || !change.hasPosition || ghostRects.count(change.nodeId)) {
            return;
        }
        const QRectF rect(QPointF(change.placedX, change.placedY), size);
        ghostRects[change.nodeId] = rect;
        NodeDiffGhostItem* ghost = new NodeDiffGhostItem(_nodeRoot, change.nodeId, rect, QString::fromStdString(change.scriptName), color);
        ghost->setObjectName(QString::fromUtf8("NodeDiffGhostItem"));
        const bool dimmed = update && gui->isNodeKeptInUpdate(change.nodeId);
        ghost->setDimmed(dimmed);
        _ghosts.push_back(ghost);
        QColor wire = color;
        if (dimmed) {
            wire.setAlphaF(0.35);
        }
        ghostChanges.push_back(std::make_pair(&change, wire));
    };
    if (summary) {
        for (const ProjectMerge::NodeChange& change : summary->nodes) {
            addGhost(change, ghostColor);
        }
        if (update) {
            for (const ProjectMerge::NodeChange& change : summary->kept) {
                addGhost(change, keptColor);
            }
        }
    }
    std::vector<NodeDiffWireItem::Wire> wires;
    std::unordered_set<const NodeGui*> neighbours;
    const auto rectOf = [&](const std::string& id, QRectF* rect) {
        std::map<std::string, QRectF>::const_iterator ghost = ghostRects.find(id);
        if (ghost != ghostRects.end()) {
            *rect = ghost->second;

            return true;
        }
        std::map<std::string, NodeGuiPtr>::const_iterator node = live.find(id);
        if ((node == live.end()) || !node->second->isVisible()) {
            return false;
        }
        neighbours.insert(node->second.get());
        *rect = node->second->mapToItem(_nodeRoot, node->second->boundingRect()).boundingRect();

        return true;
    };
    for (const std::pair<const ProjectMerge::NodeChange*, QColor>& entry : ghostChanges) {
        const ProjectMerge::NodeChange& change = *entry.first;
        const QRectF& self = ghostRects[change.nodeId];
        QRectF other;
        for (const ProjectMerge::NodeChange::Link& source : change.sources) {
            if (rectOf(source.nodeId, &other)) {
                wires.push_back(NodeDiffWireItem::Wire { wireBetween(other, self), entry.second });
            }
        }
        // A wire between two ghosts is drawn once, from the reader's sources.
        for (const ProjectMerge::NodeChange::Link& reader : change.readers) {
            if (!ghostRects.count(reader.nodeId) && rectOf(reader.nodeId, &other)) {
                wires.push_back(NodeDiffWireItem::Wire { wireBetween(self, other), entry.second });
            }
        }
    }
    _neighbours = std::move(neighbours);
    _wires->setVisible(!wires.empty());
    _wires->setWires(std::move(wires));
    std::set<std::string> selected;
    for (const std::string& id : _selectedGhosts) {
        if (ghostRects.count(id)) {
            selected.insert(id);
        }
    }
    const bool selectionChanged = (selected != _selectedGhosts);
    _selectedGhosts = std::move(selected);
    applyGhostSelection();
    if (repainted || hadGhosts || !_ghosts.empty()) {
        _graph->invalidateNavigatorImage();
    }
    if (selectionChanged) {
        Q_EMIT ghostSelectionChanged();
    }
} // NodeGraphDiffOverlay::refresh

void
NodeGraphDiffOverlay::applyDisplayMoves(const ProjectMerge::ChangeSummary* summary,
                                        const std::map<std::string, NodeGuiPtr>& live)
{
    std::map<std::string, NodeGuiWPtr> moved;
    std::vector<NodeGuiPtr> touched;
    if (summary) {
        for (const std::pair<const std::string, NodeGuiPtr>& entry : live) {
            const Serialization::NodeSerialization* target = summary->otherNode(entry.first);
            if (!target || !target->layout.hasPosition) {
                continue;
            }
            double x = 0.;
            double y = 0.;
            entry.second->getNode()->getPosition(&x, &y);
            const QTransform shift = QTransform::fromTranslate(target->layout.x - x, target->layout.y - y);
            if (shift.isIdentity()) {
                continue;
            }
            moved[entry.first] = entry.second;
            if (entry.second->transform() != shift) {
                entry.second->setTransform(shift);
                touched.push_back(entry.second);
            }
        }
    }
    for (const std::pair<const std::string, NodeGuiWPtr>& entry : _displayMoved) {
        const NodeGuiPtr node = entry.second.lock();
        if (node && !moved.count(entry.first) && !node->transform().isIdentity()) {
            node->setTransform(QTransform());
            touched.push_back(node);
        }
    }
    _displayMoved = std::move(moved);
    for (const NodeGuiPtr& node : touched) {
        node->refreshEdges();
        const NodePtr internal = node->getNode();
        if (internal) {
            for (const NodeWPtr& output : internal->getGuiOutputs()) {
                const NodePtr reader = output.lock();
                if (reader) {
                    reader->doRefreshEdgesGUI();
                }
            }
        }
        _graph->noteNodeGeometryChanged(node.get());
    }
    if (!touched.empty()) {
        _graph->scheduleLoopBlockRefresh(false);
        _graph->invalidateNavigatorImage();
    }
} // NodeGraphDiffOverlay::applyDisplayMoves

NATRON_NAMESPACE_EXIT
NATRON_NAMESPACE_USING
#include "moc_NodeGraphDiffOverlay.cpp"

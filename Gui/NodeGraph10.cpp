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

#include "NodeGraph.h"
#include "NodeGraphClickSelect.h"
#include "NodeGraphPrivate.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPolygonF>
#include <QRegion>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON

#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/CreateNodeArgs.h"

#include "Gui/BackdropGui.h"
#include "Gui/ConnectorLayout.h"
#include "Gui/DotGui.h"
#include "Gui/Edge.h"
#include "Gui/GpuOverlay.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiMacros.h"
#include "Gui/LoopBlockOverlay.h"
#include "Gui/NodeGraphDiffOverlay.h"
#include "Gui/NodeGraphLowDetailLayer.h"
#include "Gui/NodeGraphRectItem.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PortListLayout.h"
#include "Gui/PortNodeGui.h"
#include "Gui/VerticalLayout.h"
#include "Gui/VerticalNodeGui.h"

#include "Global/QtCompat.h"

NATRON_NAMESPACE_ENTER
static NodeGui*
isNodeGuiChild(QGraphicsItem* item)
{
    NodeGui* n = dynamic_cast<NodeGui*>(item);

    if (n) {
        return n;
    }
    if (!item) {
        return 0;
    }
    QGraphicsItem* parent = item->parentItem();
    if (parent) {
        return isNodeGuiChild(parent);
    } else {
        return 0;
    }
}

static Edge*
isEdgeChild(QGraphicsItem* item)
{
    Edge* n = dynamic_cast<Edge*>(item);

    if (n) {
        return n;
    }
    if (!item) {
        return 0;
    }
    QGraphicsItem* parent = item->parentItem();
    if (parent) {
        return isEdgeChild(parent);
    } else {
        return 0;
    }
}

// The squared scene distance from scenePos to edge as drawn. An edge is reached through the layout
// of the node it is a connector of: its destination for an input, its source for an output. The
// graph's own preview edges may have neither.
static double
edgeConnectorDist2(const Edge* edge,
                   const QPointF& scenePos,
                   double grabRadius,
                   double danglingGrabRadius)
{
    NodeGuiPtr owner = edge->isOutputEdge() ? edge->getSource() : edge->getDest();
    const ConnectorLayout* layout = owner ? owner->getConnectorLayout() : NULL;
    double dist2 = 0.;

    if (layout) {
        (void)layout->hitEdge(edge, scenePos, grabRadius, danglingGrabRadius, &dist2);
    } else {
        (void)ConnectorLayout::hitEdgeLine(edge, scenePos, grabRadius, danglingGrabRadius, &dist2);
    }

    return dist2;
}

static void
adjustDegenerateRect(QRectF* rect)
{
    // As QGraphicsScene does, so that a horizontal or vertical line still has an area to meet.
    if (!rect->width()) {
        rect->adjust(qreal(-0.00001), 0, qreal(0.00001), 0);
    }
    if (!rect->height()) {
        rect->adjust(0, qreal(-0.00001), 0, qreal(0.00001));
    }
}

// Appends the items of the subtree rooted at item whose shape meets the query, which is what
// QGraphicsScene::items() with Qt::IntersectsItemShape returns for that subtree.
// queryParent bounds the query in item's parent's coordinates; pathScene is the query itself.
// parentOpacity is the opacity item's parent passes on. A candidate, a node or an edge, that the
// low level of detail fades out counts as opaque, since a layer draws it in its place.
static void
collectItemsMeetingQuery(QGraphicsItem* item,
                         const QRectF& queryParent,
                         const QPainterPath& pathScene,
                         bool skipText,
                         bool isCandidate,
                         qreal parentOpacity,
                         std::vector<QGraphicsItem*>* hits)
{
    if (!item->isVisible()) {
        return;
    }
    const qreal opacity = parentOpacity * ((isCandidate && NodeGraphLowDetailLayer::isFaded(item)) ? 1. : item->opacity());
    QRectF itemRect = item->boundingRect();
    adjustDegenerateRect(&itemRect);
    QRectF subtreeRect = item->mapRectToParent(itemRect.united(item->childrenBoundingRect()));
    // The halo of a node above the pipes is its sibling, and reaches past the margin.
    const NodeGui* node = dynamic_cast<const NodeGui*>(item);
    if (node && node->isStateIndicatorSibling()) {
        const NodeGraphRectItem* halo = node->getStateIndicator();
        subtreeRect = subtreeRect.united(halo->mapRectToParent(halo->boundingRect()));
    }
    adjustDegenerateRect(&subtreeRect);
    if (!subtreeRect.intersects(queryParent)) {
        return;
    }
    QRectF queryLocal = item->mapRectFromParent(queryParent);
    bool isText = (item->type() == QGraphicsTextItem::Type) || (item->type() == QGraphicsSimpleTextItem::Type);
    if ((!skipText || !isText) && itemRect.intersects(queryLocal) && (opacity >= 0.001)) {
        QPainterPath pathLocal = item->mapFromScene(pathScene);
        // A node's badge letters are text like any other.
        bool meets = (skipText && item->type() == NodeGuiDecorations::Type) ? static_cast<NodeGuiDecorations*>(item)->collidesWithPathIgnoringText(pathLocal) : item->collidesWithPath(pathLocal, Qt::IntersectsItemShape);
        if (meets) {
            hits->push_back(item);
        }
    }
    const QList<QGraphicsItem*> children = item->childItems();
    for (QList<QGraphicsItem*>::const_iterator it = children.begin(); it != children.end(); ++it) {
        collectItemsMeetingQuery(*it, queryLocal, pathScene, skipText, false, opacity, hits);
    }
}

// The rectangle the grid files an item under, in its parent's coordinates. The margin absorbs
// small changes to a node's children, a label growing for instance, that nothing reports.
static QRectF
gridRectOf(QGraphicsItem* item)
{
    const qreal margin = 8.;
    QRectF itemRect = item->boundingRect();
    adjustDegenerateRect(&itemRect);
    QRectF subtreeRect = item->mapRectToParent(itemRect.united(item->childrenBoundingRect()));
    // The halo of a node above the pipes is its sibling, and reaches past the margin.
    const NodeGui* node = dynamic_cast<const NodeGui*>(item);
    if (node && node->isStateIndicatorSibling()) {
        const NodeGraphRectItem* halo = node->getStateIndicator();
        subtreeRect = subtreeRect.united(halo->mapRectToParent(halo->boundingRect()));
    }
    adjustDegenerateRect(&subtreeRect);

    return subtreeRect.adjusted(-margin, -margin, margin, margin);
}

bool
NodeGraphPrivate::isGridItemValid(const GridItem& gridItem) const
{
    if (!gridItem.owner || !gridItem.item || !_nodes.contains(gridItem.owner)) {
        return false;
    }
    QGraphicsItem* expected = (gridItem.slot == kGridNodeSlot) ? static_cast<QGraphicsItem*>(gridItem.owner) : static_cast<QGraphicsItem*>(gridItem.owner->getInputArrow(gridItem.slot));

    return expected && (expected == gridItem.item) && isInGraph(expected);
}

void
NodeGraphPrivate::refreshItemGrid()
{
    if (navigatorDeferredByDrag && (_evtState != eEventStateDraggingNode)) {
        endNavigatorDragDeferral();
    }
    if (itemGridDirty) {
        itemGrid.clear();
        itemGridStale.clear();
        QMutexLocker l(&_nodesMutex);
        for (NodesGuiList::const_iterator it = _nodes.begin(); it != _nodes.end(); ++it) {
            NodeGui* node = it->get();
            GridItem gridItem;
            gridItem.owner = node;
            gridItem.slot = kGridNodeSlot;
            gridItem.item = node;
            if (isInGraph(node)) {
                itemGrid.insertOrUpdate(gridItem.item, gridItem, gridRectOf(gridItem.item));
            }
            const std::vector<Edge*>& inputs = node->getInputsArrows();
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                gridItem.slot = (int)i;
                gridItem.item = inputs[i];
                if (gridItem.item && isInGraph(gridItem.item)) {
                    itemGrid.insertOrUpdate(gridItem.item, gridItem, gridRectOf(gridItem.item));
                }
            }
            gridItem.slot = -1;
            gridItem.item = node->getOutputArrow();
            if (gridItem.item && isInGraph(gridItem.item)) {
                itemGrid.insertOrUpdate(gridItem.item, gridItem, gridRectOf(gridItem.item));
            }
        }
        itemGridDirty = false;

        return;
    }
    for (std::unordered_map<const QGraphicsItem*, GridItem>::const_iterator it = itemGridStale.begin(); it != itemGridStale.end(); ++it) {
        if (isGridItemValid(it->second)) {
            itemGrid.insertOrUpdate(it->first, it->second, gridRectOf(it->second.item));
        } else {
            itemGrid.remove(it->first);
        }
    }
    itemGridStale.clear();
}

void
NodeGraphPrivate::getGridItems(const QRectF& queryRoot,
                               std::vector<GridItem>* items,
                               bool refresh,
                               GridKindEnum kind)
{
    if (refresh) {
        refreshItemGrid();
    }
    std::vector<GridItem> found;
    itemGrid.query(queryRoot, &found);
    items->reserve(items->size() + found.size());
    for (std::vector<GridItem>::const_iterator it = found.begin(); it != found.end(); ++it) {
        const bool isNode = (it->slot == kGridNodeSlot);
        if (((kind == eGridKindNodes) && !isNode) || ((kind == eGridKindEdges) && isNode)) {
            continue;
        }
        if (isGridItemValid(*it)) {
            items->push_back(*it);
        } else {
            itemGrid.remove(it->item);
        }
    }
}

void
NodeGraphPrivate::getGridCandidates(const QRectF& queryRoot,
                                    std::vector<QGraphicsItem*>* candidates)
{
    std::vector<GridItem> found;
    getGridItems(queryRoot, &found);
    for (std::vector<GridItem>::const_iterator it = found.begin(); it != found.end(); ++it) {
        candidates->push_back(it->item);
    }
    // The graph's own preview pipes belong to no node; there are only ever these three.
    Edge* const graphEdges[] = { _hintInputEdge, _hintOutputEdge, _kissPreviewEdge };
    for (std::size_t i = 0; i < sizeof(graphEdges) / sizeof(graphEdges[0]); ++i) {
        if (graphEdges[i] && (graphEdges[i]->parentItem() == _nodeRoot)) {
            candidates->push_back(graphEdges[i]);
        }
    }
}

void
NodeGraphPrivate::getGridCandidatesForViewportRect(const QRect& rect,
                                                   std::vector<QGraphicsItem*>* candidates)
{
    if (!_nodeRoot->isVisible()) {
        return;
    }
    getGridCandidates(_nodeRoot->mapRectFromScene(_publicInterface->mapToScene(rect).boundingRect()), candidates);
}

void
NodeGraphPrivate::collectGraphItemsMeetingViewportRect(const QRect& rect,
                                                       bool skipText,
                                                       const std::vector<QGraphicsItem*>& candidates,
                                                       std::vector<QGraphicsItem*>* hits) const
{
    if (!_nodeRoot->isVisible()) {
        return;
    }
    QPolygonF polygonScene = _publicInterface->mapToScene(rect);
    QPainterPath pathScene;
    pathScene.addPolygon(polygonScene);
    pathScene.closeSubpath();
    QRectF queryRoot = _nodeRoot->mapRectFromScene(polygonScene.boundingRect());
    const qreal rootOpacity = _nodeRoot->effectiveOpacity();
    for (std::vector<QGraphicsItem*>::const_iterator it = candidates.begin(); it != candidates.end(); ++it) {
        collectItemsMeetingQuery(*it, queryRoot, pathScene, skipText, true, rootOpacity, hits);
    }
}

// Only nodes and edges, all children of _nodeRoot, are looked for. The grid narrows them down to
// those near the rectangle, whose subtrees are then tested item by item.
void
NodeGraph::getGraphItemsMeetingViewportRect(const QRect& rect,
                                            bool skipText,
                                            std::vector<QGraphicsItem*>* hits) const
{
    std::vector<QGraphicsItem*> candidates;
    _imp->getGridCandidatesForViewportRect(rect, &candidates);
    _imp->collectGraphItemsMeetingViewportRect(rect, skipText, candidates, hits);
}

void
NodeGraphPrivate::applyDetailLevel()
{
    lowDetailEdgeLayer->setVisible(lowDetail);
    lowDetailNodeLayer->setVisible(lowDetail);
    // Showing or hiding the layers already repaints them.
    invalidateLowDetailLayers(false);
    // The trash too: a node restored from it must not come back faded at the full level.
    const IndexedNodeGuiList* lists[] = { &_nodes, &_nodesTrash };
    QMutexLocker l(&_nodesMutex);
    for (std::size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); ++i) {
        for (NodesGuiList::const_iterator it = lists[i]->begin(); it != lists[i]->end(); ++it) {
            NodeGui* node = it->get();
            NodeGraphLowDetailLayer::applyDetailLevel(node, true, lowDetail);
            const std::vector<Edge*>& inputs = node->getInputsArrows();
            for (std::size_t j = 0; j < inputs.size(); ++j) {
                NodeGraphLowDetailLayer::applyDetailLevel(inputs[j], false, lowDetail);
            }
            NodeGraphLowDetailLayer::applyDetailLevel(node->getOutputArrow(), false, lowDetail);
        }
    }
}

void
NodeGraph::refreshDotRingZoom()
{
    const double zoom = std::abs(transform().m11());
    if (zoom == _imp->dotRingZoom) {
        return;
    }
    _imp->dotRingZoom = zoom;
    std::vector<Edge*> rings;
    {
        QMutexLocker l(&_imp->_nodesMutex);
        for (NodesGuiList::const_iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
            Edge* output = dynamic_cast<DotGui*>(it->get()) ? (*it)->getOutputArrow() : 0;
            if (output && output->isDotRing()) {
                rings.push_back(output);
            }
        }
    }
    for (std::vector<Edge*>::const_iterator it = rings.begin(); it != rings.end(); ++it) {
        (*it)->initLine();
    }
}

void
NodeGraph::refreshDetailLevel()
{
    const bool lowDetail = std::abs(transform().m22()) * _imp->lowDetailFontHeight < NATRON_NODEGRAPH_LOW_DETAIL_TEXT_HEIGHT_PX;
    if (lowDetail == _imp->lowDetail) {
        return;
    }
    _imp->lowDetail = lowDetail;
    _imp->applyDetailLevel();
}

void
NodeGraph::repaintLowDetailItem(QGraphicsItem* item)
{
    if (!_imp->lowDetail || !NodeGraphLowDetailLayer::isFaded(item) || !_imp->isInGraph(item)) {
        return;
    }
    _imp->addLowDetailDirty(gridRectOf(item));
    // Where it was filed, a separate rect: a node created at one place and placed at another, far
    // away, would otherwise repaint everything between the two.
    QRectF filed;
    if (_imp->itemGrid.rectOf(item, &filed)) {
        _imp->addLowDetailDirty(filed);
    }
}

void
NodeGraphPrivate::addLowDetailDirty(const QRectF& rect)
{
    if (!lowDetail || rect.isEmpty()) {
        return;
    }
    NodeGraphLowDetailLayer::addDirtyRect(&lowDetailDirty, rect);
    if (!lowDetailFlushPosted) {
        lowDetailFlushPosted = true;
        // A posted call rather than a zero timer: it runs before a repaint the change itself
        // queues, so that repaint already includes the layers.
        QMetaObject::invokeMethod(_publicInterface, [this]() {
            lowDetailFlushPosted = false;
            flushLowDetailUpdates(); }, Qt::QueuedConnection);
    }
}

void
NodeGraphPrivate::invalidateLowDetailLayers(bool repaint)
{
    lowDetailDirty.clear();
    lowDetailEdgeLayer->invalidateCache();
    lowDetailNodeLayer->invalidateCache();
    if (repaint && lowDetail) {
        lowDetailEdgeLayer->update();
        lowDetailNodeLayer->update();
    }
}

void
NodeGraphPrivate::flushLowDetailUpdates(const QRegion* painting)
{
    if (!lowDetail) {
        lowDetailDirty.clear();

        return;
    }
    refreshItemGrid();
    if (lowDetailDirty.empty()) {
        return;
    }
    std::vector<QRectF> dirtyRects;
    dirtyRects.swap(lowDetailDirty);
    const QRect viewportRect = _publicInterface->viewport()->rect();
    for (std::vector<QRectF>::const_iterator it = dirtyRects.begin(); it != dirtyRects.end(); ++it) {
        const QRectF& dirty = *it;
        lowDetailEdgeLayer->invalidateCache(dirty);
        lowDetailNodeLayer->invalidateCache(dirty);
        if (painting) {
            const QRect dirtyViewport = _publicInterface->mapFromScene(_nodeRoot->mapRectToScene(dirty)).boundingRect().adjusted(-1, -1, 1, 1);
            if (QRegion(dirtyViewport & viewportRect).subtracted(*painting).isEmpty()) {
                continue;
            }
        }
        lowDetailEdgeLayer->update(dirty);
        lowDetailNodeLayer->update(dirty);
    }
}

void
NodeGraph::noteNodeGeometryChanged(NodeGui* node)
{
    if (!node) {
        return;
    }
    NodeGraphLowDetailLayer::applyDetailLevel(node, true, _imp->lowDetail);
    if (_imp->_gpuRegions) {
        _imp->_gpuRegions->noteNodeChanged(node);
    }
    if (_imp->_diffOverlay) {
        _imp->_diffOverlay->noteNodeChanged(node);
    }
    repaintLowDetailItem(node);
    _imp->nodesBoundsPending.insert(node);
    if (_imp->itemGridDirty) {
        return;
    }
    NodeGraphPrivate::GridItem gridItem;
    gridItem.item = node;
    gridItem.owner = node;
    gridItem.slot = NodeGraphPrivate::kGridNodeSlot;
    _imp->itemGridStale[gridItem.item] = gridItem;
}

void
NodeGraph::noteEdgeGeometryChanged(NodeGui* owner,
                                   int slot,
                                   Edge* edge)
{
    if (!owner || !edge) {
        return;
    }
    NodeGraphLowDetailLayer::applyDetailLevel(edge, false, _imp->lowDetail);
    if (_imp->_gpuRegions) {
        _imp->_gpuRegions->noteNodeChanged(owner);
        if (edge->hasSource()) {
            _imp->_gpuRegions->noteNodeChanged(edge->getSource().get());
        }
    }
    repaintLowDetailItem(edge);
    // An input without a source counts in its owner's bounds.
    _imp->nodesBoundsPending.insert(owner);
    if (_imp->itemGridDirty) {
        return;
    }
    NodeGraphPrivate::GridItem gridItem;
    gridItem.item = edge;
    gridItem.owner = owner;
    gridItem.slot = slot;
    _imp->itemGridStale[gridItem.item] = gridItem;
}

void
NodeGraph::noteNodeAdded(NodeGui* node)
{
    if (!node) {
        return;
    }
    noteNodeGeometryChanged(node);
    const std::vector<Edge*>& inputs = node->getInputsArrows();
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        noteEdgeGeometryChanged(node, (int)i, inputs[i]);
    }
    noteEdgeGeometryChanged(node, -1, node->getOutputArrow());
    invalidateNavigatorImage();
}

void
NodeGraph::noteNodeRemoved(NodeGui* node)
{
    if (!node) {
        return;
    }
    std::vector<QGraphicsItem*> items;
    items.push_back(node);
    const std::vector<Edge*>& inputs = node->getInputsArrows();
    items.insert(items.end(), inputs.begin(), inputs.end());
    items.push_back(node->getOutputArrow());
    for (std::vector<QGraphicsItem*>::const_iterator it = items.begin(); it != items.end(); ++it) {
        if (!*it) {
            continue;
        }
        QRectF filed;
        if (_imp->itemGrid.rectOf(*it, &filed)) {
            _imp->addLowDetailDirty(filed);
        }
        // Dropped now rather than left to the next refresh: a node being destroyed takes its
        // edges with it, and the grid would then hold their addresses.
        _imp->itemGrid.remove(*it);
        _imp->itemGridStale.erase(*it);
    }
    _imp->nodesBoundsPending.insert(node);
    invalidateNavigatorImage();
}

void
NodeGraph::getNodesWithinViewportRect(const QRect& rect,
                                      std::set<NodeGui*>* nodes) const
{
    std::vector<QGraphicsItem*> hits;
    getGraphItemsMeetingViewportRect(rect, false, &hits);
    for (std::vector<QGraphicsItem*>::iterator it = hits.begin(); it != hits.end(); ++it) {
        NodeGui* n = isNodeGuiChild(*it);
        if (n) {
            nodes->insert(n);
        }
    }
}

NodeGraph::NearbyItemEnum
NodeGraph::hasItemNearbyMouse(const QPoint& mousePosViewport,
                              NodeGui** node,
                              Edge** edge)
{
    assert(node && edge);
    *node = 0;
    *edge = 0;
    // if mouse is exactly on node, select it
    // do not select text that may go beyond the Node box
    // see https://github.com/MrKepzie/Natron/issues/1604
    // The broad-phase square reaches as far as the largest grab radius below (a dangling edge's)
    // on every side of the cursor; a Dot ring's shape is its whole hit area, so it needs no more. It still runs against each edge's drawn
    // shape; the radii that decide which one actually wins are applied afterwards, against the
    // nearest point on its line.
    // Grab radii are kept in viewport pixels (not scene units) so they don't shrink when the
    // graph is zoomed out. An arrowhead grows with the zoom, so the radius never falls short of
    // half its width in scene units.
    refreshDotRingZoom();
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    const double headReach = Edge::arrowheadWidthPixels() / 2.;
    double tolerance = std::max(Edge::grabRadiusPixels(true), headReach * zoomFactor);
    QRect toleranceRect(mousePosViewport.x() - tolerance,
                        mousePosViewport.y() - tolerance,
                        2. * tolerance,
                        2. * tolerance);
    // One grid query serves both the point and the square around it.
    std::vector<QGraphicsItem*> candidates;
    _imp->getGridCandidatesForViewportRect(toleranceRect.united(QRect(mousePosViewport, QSize(1, 1))), &candidates);

    std::vector<QGraphicsItem*> hits;
    _imp->collectGraphItemsMeetingViewportRect(QRect(mousePosViewport, QSize(1, 1)), true, candidates, &hits);
    std::set<NodeGui*> nodes;
    for (std::vector<QGraphicsItem*>::iterator it = hits.begin(); it != hits.end(); ++it) {
        NodeGui* n = isNodeGuiChild(*it);
        if (n) {
            nodes.insert(n);
        }
    }
    hits.clear();
    // text is decorative only, see https://github.com/MrKepzie/Natron/issues/1604
    _imp->collectGraphItemsMeetingViewportRect(toleranceRect, true, candidates, &hits);
    std::set<Edge*> edges;
    for (std::vector<QGraphicsItem*>::iterator it = hits.begin(); it != hits.end(); ++it) {
        Edge* isEdge = isEdgeChild(*it);
        if (isEdge) {
            edges.insert(isEdge);
        }
    }

    // first test normal nodes, then backdrops.
    // reason is https://github.com/MrKepzie/Natron/issues/1689
    // isActive() would be the scene's activation, which resetting a project leaves off for good.
    for (std::set<NodeGui*>::iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it)->isVisible()) {
            BackdropGui* isBd = dynamic_cast<BackdropGui*>(*it);
            if (!isBd) {
                // A selected Dot's indicator reaches past its disk over the arrowheads of its
                // inputs, which must stay grabbable: only the disk picks a Dot. contains() would
                // accept a padded square around the disk, which covers the arrowheads' tips.
                if (dynamic_cast<DotGui*>(*it) && !(*it)->shape().contains((*it)->mapFromScene(mapToScene(mousePosViewport)))) {
                    continue;
                }
                *node = *it;

                return eNearbyItemNode;
            }
        }
    }
   for (std::set<NodeGui*>::iterator it = nodes.begin(); it != nodes.end(); ++it) {
       if ((*it)->isVisible()) {
           QPointF localPoint = (*it)->mapFromScene(mapToScene(mousePosViewport));
           BackdropGui* isBd = dynamic_cast<BackdropGui*>(*it);
           if (isBd) {
               if (isBd->isNearbyNameFrame(localPoint)) {
                   *node = *it;

                   return eNearbyItemBackdropFrame;
               } else if (isBd->isNearbyResizeHandle(localPoint)) {
                   *node = *it;

                   return eNearbyItemBackdropResizeHandle;
               }
           }
       }
    }
    if (!edges.empty()) {
        QPointF scenePos = mapToScene(mousePosViewport);

        double grabRadius = std::max(Edge::grabRadiusPixels(false) / zoomFactor, headReach);
        double danglingGrabRadius = std::max(Edge::grabRadiusPixels(true) / zoomFactor, headReach);

        std::vector<Edge*> edgeList(edges.begin(), edges.end());
        std::vector<EdgeNearbyCandidate> candidates;
        candidates.reserve(edgeList.size());
        for (std::vector<Edge*>::const_iterator it = edgeList.begin(); it != edgeList.end(); ++it) {
            EdgeNearbyCandidate candidate;
            candidate.line = QLineF((*it)->mapToScene((*it)->line().p1()), (*it)->mapToScene((*it)->line().p2()));
            candidate.isDangling = (*it)->isDangling();
            candidate.onNub = (*it)->isScenePointOnNub(scenePos);
            candidate.onArrowhead = (*it)->isScenePointOnArrowhead(scenePos);
            candidate.isDotRing = (*it)->isDotRing();
            candidate.drawnDist2 = edgeConnectorDist2(*it, scenePos, grabRadius, danglingGrabRadius);
            candidates.push_back(candidate);
        }

        int nearestIndex = pickNearestEdgeCandidate(scenePos, candidates, grabRadius, danglingGrabRadius);
        if (nearestIndex == -1) {
            return eNearbyItemNone;
        }
        *edge = edgeList[nearestIndex];

        if ( (*edge)->hasSource() && (*edge)->isBendPointVisible() && (*edge)->isNearbyBendPoint(scenePos) ) {
            return eNearbyItemEdgeBendPoint;
        }
        return eNearbyItemNodeEdge;
    }

    return eNearbyItemNone;
} // NodeGraph::hasItemNearbyMouse

bool
NodeGraph::portNearbyMouse(const QPoint& viewportPos,
                           NodeGuiPtr* node,
                           int* inputNb,
                           std::string* outputName,
                           double* dist2)
{
    // The same reach hasItemNearbyMouse() gives connectors.
    const double tolerance = Edge::grabRadiusPixels(true);
    const QRect toleranceRect(viewportPos.x() - tolerance, viewportPos.y() - tolerance, 2. * tolerance, 2. * tolerance);
    std::vector<QGraphicsItem*> candidates;
    _imp->getGridCandidatesForViewportRect(toleranceRect, &candidates);
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    const double grabRadius = Edge::grabRadiusPixels(false) / zoomFactor;
    const double danglingGrabRadius = Edge::grabRadiusPixels(true) / zoomFactor;
    const QPointF scenePos = mapToScene(viewportPos);

    std::set<NodeGui*> seen;
    NodeGui* nearest = NULL;
    ConnectorHit best;
    for (QGraphicsItem* item : candidates) {
        NodeGui* gui = isNodeGuiChild(item);
        if (!gui || !gui->isVisible() || !seen.insert(gui).second) {
            continue;
        }
        const PortListLayout* layout = dynamic_cast<const PortListLayout*>(gui->getConnectorLayout());
        if (!layout) {
            continue;
        }
        const ConnectorHit hit = layout->hitTest(scenePos, grabRadius, danglingGrabRadius);
        if ((hit.kind == eConnectorKindNone) || (nearest && (hit.dist2 >= best.dist2))) {
            continue;
        }
        nearest = gui;
        best = hit;
    }
    if (!nearest) {
        return false;
    }
    *node = nearest->shared_from_this();
    *inputNb = (best.kind == eConnectorKindInput) ? best.inputNb : -1;
    *outputName = (best.kind == eConnectorKindOutput) ? best.outputName : std::string();
    if (dist2) {
        *dist2 = best.dist2;
    }

    return true;
}

double
NodeGraph::connectorPressReach() const
{
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);

    // Past the drawn port, so that a press need not land on it exactly.
    return std::max(VerticalLayout::connectorHitRadius(), TO_DPIX(3) / zoomFactor);
}

void
NodeGraph::refreshConnectorNameHover(const QPoint& viewportPos)
{
    // A node drag, pan or selection drag never lands on a connector, so it names none.
    if ((_imp->_evtState != eEventStateNone) && (_imp->_evtState != eEventStateDraggingArrow)) {
        if (const NodeGuiPtr previous = _imp->_connectorNameNode.lock()) {
            if (VerticalNodeGui* shown = dynamic_cast<VerticalNodeGui*>(previous.get())) {
                shown->hideConnectorName();
            }
        }
        _imp->_connectorNameNode.reset();

        return;
    }
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    // A carried pipe is dropped from farther than a press on the port itself reaches, so its port is
    // named from as far.
    const bool carrying = (_imp->_evtState == eEventStateDraggingArrow) || getPickedUpArrow();
    const double pressReach = connectorPressReach();
    const double grabRadius = carrying ? std::max(Edge::grabRadiusPixels(false) / zoomFactor, pressReach) : pressReach;
    const double danglingGrabRadius = carrying ? std::max(Edge::grabRadiusPixels(true) / zoomFactor, pressReach) : pressReach;
    const double tolerance = std::max(Edge::grabRadiusPixels(true), std::ceil(std::max(grabRadius, danglingGrabRadius) * zoomFactor) + 1.);
    const QRect toleranceRect(viewportPos.x() - tolerance, viewportPos.y() - tolerance, 2. * tolerance, 2. * tolerance);
    std::vector<QGraphicsItem*> candidates;
    _imp->getGridCandidatesForViewportRect(toleranceRect, &candidates);
    const QPointF scenePos = mapToScene(viewportPos);

    std::set<NodeGui*> seen;
    VerticalNodeGui* nearest = NULL;
    ConnectorHit best;
    for (QGraphicsItem* item : candidates) {
        NodeGui* gui = isNodeGuiChild(item);
        if (!gui || !gui->isVisible() || !seen.insert(gui).second) {
            continue;
        }
        VerticalNodeGui* vertical = dynamic_cast<VerticalNodeGui*>(gui);
        if (!vertical) {
            continue;
        }
        const ConnectorHit hit = vertical->getConnectorLayout()->hitTest(scenePos, grabRadius, danglingGrabRadius);
        if ((hit.kind == eConnectorKindNone) || (nearest && (hit.dist2 >= best.dist2))) {
            continue;
        }
        nearest = vertical;
        best = hit;
    }

    const NodeGuiPtr previous = _imp->_connectorNameNode.lock();
    if (previous && (previous.get() != nearest)) {
        if (VerticalNodeGui* shown = dynamic_cast<VerticalNodeGui*>(previous.get())) {
            shown->hideConnectorName();
        }
    }
    if (!nearest) {
        _imp->_connectorNameNode.reset();

        return;
    }
    nearest->showConnectorName(best);
    _imp->_connectorNameNode = nearest->shared_from_this();
}

bool
NodeGraph::bodyConnectorAt(const QPoint& viewportPos,
                           double reach,
                           NodeGuiPtr* node,
                           ConnectorHit* hit)
{
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    const int tolerance = (int)std::ceil(reach * zoomFactor) + 1;
    const QRect toleranceRect(viewportPos.x() - tolerance, viewportPos.y() - tolerance, 2 * tolerance, 2 * tolerance);
    std::vector<QGraphicsItem*> candidates;
    _imp->getGridCandidatesForViewportRect(toleranceRect, &candidates);
    const QPointF scenePos = mapToScene(viewportPos);

    std::set<NodeGui*> seen;
    NodeGui* nearest = NULL;
    ConnectorHit best;
    for (QGraphicsItem* item : candidates) {
        NodeGui* gui = isNodeGuiChild(item);
        if (!gui || !gui->isVisible() || !seen.insert(gui).second) {
            continue;
        }
        const ConnectorLayout* layout = gui->getConnectorLayout();
        if (!dynamic_cast<const VerticalLayout*>(layout)) {
            continue;
        }
        const ConnectorHit candidate = layout->hitTest(scenePos, reach, reach);
        if ((candidate.kind == eConnectorKindNone) || (nearest && (candidate.dist2 >= best.dist2))) {
            continue;
        }
        nearest = gui;
        best = candidate;
    }
    if (!nearest) {
        return false;
    }
    *node = nearest->shared_from_this();
    *hit = best;

    return true;
}

bool
NodeGraph::beginConnectorDrag(const QPoint& viewportPos)
{
    NodeGuiPtr node;
    ConnectorHit hit;
    if (!bodyConnectorAt(viewportPos, connectorPressReach(), &node, &hit)) {
        return false;
    }
    Edge* arrow = (hit.kind == eConnectorKindInput) ? node->getInputArrow(hit.inputNb) : node->getOutputArrow();
    if (!arrow) {
        return false;
    }
    // The press is still taken, so it neither selects nor rubber-bands.
    if ((hit.kind == eConnectorKindInput) && refuseLockedInput(node, hit.inputNb)) {
        _imp->_arrowSelected = NULL;

        return true;
    }
    hideCarriedEdge();
    if (!arrow->isVisible()) {
        // An unconnected input's edge is hidden because its port stands for it; a connected one's
        // only when the node hides its inputs, which leaves nothing to drag.
        if (!arrow->isOutputEdge() && arrow->hasSource()) {
            return false;
        }
        showCarriedEdge(arrow);
        if (!arrow->isOutputEdge()) {
            dragArrowEnd(arrow, false, viewportPos);
        }
    }
    _imp->_arrowSelected = arrow;

    return true;
}

bool
NodeGraph::portPressedAt(const QPoint& viewportPos,
                         NodeGuiPtr* node,
                         int* inputNb,
                         std::string* outputName)
{
    double portDist2 = 0.;
    if (!portNearbyMouse(viewportPos, node, inputNb, outputName, &portDist2)) {
        return false;
    }
    Edge* ownEdge = (*inputNb >= 0) ? (*node)->getInputArrow(*inputNb) : NULL;
    if ((*inputNb < 0) || (ownEdge && ownEdge->hasSource())) {
        return true;
    }
    // An unconnected input reaches as far as a dangling pipe, past its neighbours' rows, so a
    // press on the pipe of the port beside it would otherwise start a pipe from it.
    NodeGui* nearbyNode = NULL;
    Edge* nearbyEdge = NULL;
    if ((hasItemNearbyMouse(viewportPos, &nearbyNode, &nearbyEdge) != eNearbyItemNodeEdge) || !nearbyEdge || nearbyEdge->isOutputEdge() || !nearbyEdge->hasSource()) {
        return true;
    }
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    const double pipeDist2 = edgeConnectorDist2(nearbyEdge, mapToScene(viewportPos), Edge::grabRadiusPixels(false) / zoomFactor,
                                                Edge::grabRadiusPixels(true) / zoomFactor);

    return !(pipeDist2 < portDist2);
}

void
NodeGraph::mousePressEvent(QMouseEvent* e)
{
    assert(e);

    takeClickFocus();

    _imp->_dragGesture.begin();
    _imp->_hasMovedOnce = false;
    _imp->_clickCollapseItem.reset();
    _imp->_pressPos = e->pos();
    _imp->_spliceCancelled = false;
    _imp->_kissCancelled = false;
    _imp->_kissAiming = false;
    _imp->_shakeDetector.reset();
    _imp->_dragClock.start();
    _imp->_deltaSinceMousePress = QPointF(0, 0);
    _imp->_dragPickupPositions.clear();
    // A click confirms the connector the created node is wired by and still does its own work, so a
    // press on a port right after picking from the Shift-drop menu picks up that pipe.
    _imp->_connectorCycle.end(true);
    setHoverEdge(0);
    if ( buttonDownIsMiddle(e) ) {
        _imp->_evtState = eEventStateMovingArea;

        return;
    }

    bool didSomething = false;

    _imp->_lastMousePos = e->pos();
    const QPointF lastMousePosScene = mapToScene( _imp->_lastMousePos.x(), _imp->_lastMousePos.y() );

    if ( ( (e->buttons() & Qt::MiddleButton) &&
           ( ( buttonMetaAlt(e) == Qt::AltModifier) || (e->buttons() & Qt::LeftButton) ) ) ||
         ( (e->buttons() & Qt::LeftButton) &&
           ( buttonMetaAlt(e) == (Qt::AltModifier | Qt::MetaModifier) ) ) ) {
        // Alt + middle or Left + middle or Crtl + Alt + Left = zoom
        _imp->_evtState = eEventStateZoomingArea;

        return;
    }

    if (hasPickedUpArrow() && handlePickUpPress(e)) {
        _imp->_evtState = eEventStateNone;

        return;
    }

    NodeCollectionPtr collection = getGroup();
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( collection.get() );
    bool isGroupEditable = true;
    const bool groupEdited = isGroupEdited();
    if (isGroup) {
        isGroupEditable = isGroup->isSubGraphEditable();
    }


    if (!groupEdited) {
        if (isGroupEditable) {
            ///check if user clicked unlock
            int iw = qRound(_imp->unlockIcon.deviceIndependentSize().width());
            int ih = qRound(_imp->unlockIcon.deviceIndependentSize().height());
            int w = width();
            int offset = 20;
            if ( ( e->position().x() >= (w - iw - 10 - offset) ) && ( e->position().x() <= (w - 10 + offset) ) &&
                 ( e->position().y() >= (10 - offset) ) && ( e->position().y() <= (10 + ih + offset) ) ) {
                assert(isGroup);
                isGroup->getNode()->setPyPlugEdited(true);
                NodesList nodes = isGroup->getNodes();
                for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
                    NodeGuiPtr nodeUi = std::dynamic_pointer_cast<NodeGui>( (*it)->getNodeGui() );
                    if (nodeUi) {
                        NodeSettingsPanel* panel = nodeUi->getSettingPanel();
                        if (panel) {
                            panel->setEnabled(true);
                        }
                    }
                }
            }
            getGui()->getApp()->triggerAutoSave();
            update();
        }
    }

    if (groupEdited && handleMergePress(e, lastMousePosScene)) {
        return;
    }

    if (groupEdited && handlePortNodeClick(e)) {
        _imp->_evtState = eEventStateNone;
        e->accept();

        return;
    }

    if (groupEdited && buttonDownIsLeft(e) && !modCASIsControl(e) && isPortGraph() && beginPortPipe(e)) {
        _imp->_evtState = eEventStateDraggingPortPipe;

        return;
    }

    // A modified press on a connector over the body keeps its selection meaning.
    if (groupEdited && buttonDownIsLeft(e) && modCASIsNone(e) && !isPortGraph()) {
        QPointF navigatorPos;
        if (!isNearbyNavigator(e->pos(), navigatorPos) && beginConnectorDrag(e->pos())) {
            _imp->_evtState = _imp->_arrowSelected ? eEventStateDraggingArrow : eEventStateNone;

            return;
        }
    }

    NodeGui* nearbyNode = NULL;
    Edge* nearbyEdge = NULL;
    NearbyItemEnum nearbyItemCode = hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge);
    if (nearbyItemCode == eNearbyItemBackdropResizeHandle) {
        assert(nearbyNode);
        didSomething = true;
        _imp->_backdropResized = nearbyNode->shared_from_this();
        _imp->_evtState = eEventStateResizingBackdrop;
    }


    if ( ( (nearbyItemCode == eNearbyItemNode) || (nearbyItemCode == eNearbyItemBackdropFrame) ) && groupEdited ) {
        assert(nearbyNode);
//#pragma message WARN("TODO: if control is held, select all the nodes above, see https://github.com/NatronGitHub/Natron/issues/97")
        NodeGuiPtr selectedNode = nearbyNode->shared_from_this();

        didSomething = true;
        if (buttonDownIsLeft(e)) {
            switch (pressOnItemSelection(selectedNode->getIsSelected(), modCASIsShift(e), modCASIsNone(e), _imp->_selection.size())) {
            case ePressOnItemSelectAlone:
                selectNode(selectedNode, false);
                break;
            case ePressOnItemAddToSelection:
                selectNode(selectedNode, true);
                break;
            case ePressOnItemRememberForCollapse:
                _imp->_clickCollapseItem = selectedNode;
                break;
            case ePressOnItemRemoveFromSelection:
                if (_imp->_selection.remove(selectedNode.get())) {
                    selectedNode->setUserSelected(false);
                }
                break;
            case ePressOnItemKeepSelection:
                break;
            }
            if ( groupEdited && (_imp->_evtState != eEventStateResizingBackdrop) ) {
                _imp->_evtState = eEventStateDraggingNode;
            }
            ///build the _nodesWithinBDAtPenDown map
            _imp->_nodesWithinBDAtPenDown.clear();
            for (NodesGuiList::iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
                BackdropGui* isBd = dynamic_cast<BackdropGui*>( it->get() );
                if (isBd) {
                    NodesGuiList nodesWithin = getNodesWithinBackdrop(*it);
                    _imp->_nodesWithinBDAtPenDown.insert( std::make_pair(*it, nodesWithin) );
                }
            }
        } else if (buttonDownIsRight(e)) {
            if ( !selectedNode->getIsSelected() ) {
                selectNode(selectedNode, true); //< don't wipe the selection
            }
        }
    }

    if ((nearbyItemCode == eNearbyItemEdgeBendPoint) && groupEdited && refuseLockedInput(nearbyEdge->getDest(), nearbyEdge->getInputNumber())) {
        didSomething = true;
    } else if ((nearbyItemCode == eNearbyItemEdgeBendPoint) && groupEdited) {
        _imp->setNodesBendPointsVisible(false);
        assert(nearbyEdge);
        ///Now connect the node to the edge input
        NodePtr inputNode = nearbyEdge->getSource()->getNode();
        assert(inputNode);
        ///disconnect previous connection
        NodePtr outputNode = nearbyEdge->getDest()->getNode();
        assert(outputNode);
        const int inputNb = nearbyEdge->getInputNumber();

        CreateNodeArgs args( PLUGINID_NATRON_DOT, _imp->group.lock() );
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

        NodePtr dotNode = getGui()->getApp()->createNode(args);
        assert(dotNode);
        NodeGuiIPtr dotNodeGui_i = dotNode->getNodeGui();
        NodeGuiPtr dotNodeGui = std::dynamic_pointer_cast<NodeGui>(dotNodeGui_i);
        assert(dotNodeGui);

        NodesGuiList nodesList;
        nodesList.push_back(dotNodeGui);


        assert( getGui() );
        GuiAppInstancePtr guiApp = getGui()->getApp();
        assert(guiApp);
        ProjectPtr project = guiApp->getProject();
        assert(project);
        if (outputNode->disconnectInput(inputNb) < 0) {
            return;
        }

        bool ok = project->connectNodes(0, inputNode, dotNode);
        if (!ok) {
            return;
        }

        ok = project->connectNodes(inputNb, dotNode, outputNode);
        if (!ok) {
            return;
        }

        QPointF pos = dotNodeGui->mapToParent( dotNodeGui->mapFromScene(lastMousePosScene) );

        dotNodeGui->refreshPosition( pos.x(), pos.y() );
        if ( !dotNodeGui->getIsSelected() ) {
            selectNode( dotNodeGui, modCASIsShift(e) );
        }
        pushUndoCommand(new AddMultipleNodesCommand(this, nodesList), nodesList);

        _imp->_evtState = eEventStateDraggingNode;
        didSomething = true;
    } else if ((nearbyItemCode == eNearbyItemNodeEdge) && groupEdited && !nearbyEdge->isOutputEdge() && refuseLockedInput(nearbyEdge->getDest(), nearbyEdge->getInputNumber())) {
        didSomething = true;
    } else if ((nearbyItemCode == eNearbyItemNodeEdge) && groupEdited) {
        assert(nearbyEdge);
        _imp->_arrowSelected = nearbyEdge;
        didSomething = true;
        _imp->_evtState = eEventStateDraggingArrow;
    }

    ///Test if mouse is inside the navigator
    {
        QPointF mousePosSceneCoordinates;
        bool insideNavigator = isNearbyNavigator(e->pos(), mousePosSceneCoordinates);
        if (insideNavigator) {
            pushViewHistory();
            centerOn(mousePosSceneCoordinates);
            _imp->_evtState = eEventStateDraggingNavigator;
            didSomething = true;
        }
    }

    ///Don't forget to reset back to null the _backdropResized pointer
    if (_imp->_evtState != eEventStateResizingBackdrop) {
        _imp->_backdropResized.reset();
    }

    if (buttonDownIsRight(e) && groupEdited) {
        showMenu( mapToGlobal( e->pos() ) );
        didSomething = true;
    }
    if (!didSomething) {
        if (buttonDownIsLeft(e) && modCASIsControl(e) && groupEdited) {
            clearCutLine();
            _imp->_evtState = eEventStateCutting;
            extendCutLine(lastMousePosScene);
        } else if (buttonDownIsLeft(e) && selectTemplateAt(lastMousePosScene, modCASIsShift(e))) {
            _imp->_nodesWithinBDAtPenDown.clear();
            if (groupEdited) {
                _imp->_evtState = eEventStateDraggingNode;
            }
        } else if (buttonDownIsLeft(e)) {
            if ( !modCASIsShift(e) ) {
                deselect();
            }
            _imp->_evtState = eEventStateSelectionRect;
            _imp->_lastSelectionStartPointScene = lastMousePosScene;
            _imp->_selectionRect = QRectF(lastMousePosScene.x(), lastMousePosScene.y(), 0, 0);
        } else if (buttonDownIsMiddle(e)) {
            _imp->_evtState = eEventStateMovingArea;
            QGraphicsView::mousePressEvent(e);
        }
    }
} // mousePressEvent

bool
NodeGraph::selectTemplateAt(const QPointF& scenePos,
                            bool addToSelection)
{
    const std::vector<NodePtr> nodes = _imp->_loopBlocks ? _imp->_loopBlocks->templateNodesAt(scenePos) : std::vector<NodePtr>();
    NodesGuiList guis;
    for (const NodePtr& node : nodes) {
        NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
        if (gui) {
            guis.push_back(gui);
        }
    }
    if (guis.empty()) {
        return false;
    }
    if (addToSelection) {
        for (NodesGuiList::const_iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
            if (std::find(guis.begin(), guis.end(), *it) == guis.end()) {
                guis.push_back(*it);
            }
        }
    }
    setSelection(guis);

    return true;
}

NATRON_NAMESPACE_EXIT

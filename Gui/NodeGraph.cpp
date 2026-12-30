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
#include "NodeGraphPrivate.h"

#include <algorithm> // min, max
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <locale>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QEvent>
#include <QPaintEvent>
#include <QPointer>
#include <QPolygonF>
#include <QScrollBar>
#include <QTimer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Backdrop.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Dot.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"

#include "Gui/AnchorGui.h"
#include "Gui/BackdropGui.h"
#include "Gui/DotGui.h"
#include "Gui/Edge.h"
#include "Gui/GpuOverlay.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/LinkGui.h"
#include "Gui/LoopBlockOverlay.h"
#include "Gui/Menu.h"
#include "Gui/MergeConflictPreview.h"
#include "Gui/MergePopover.h"
#include "Gui/NodeGraphDiffOverlay.h"
#include "Gui/NodeGraphLowDetailLayer.h"
#include "Gui/NodeGraphMergeBar.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PortNodeGui.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/UndoHistory.h"
#include "Gui/VerticalNodeGui.h"

#include "Global/QtCompat.h"

#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER
//using std::cout; using std::endl;


void
NodeGraph::makeFullyQualifiedLabel(Node* node,
                                   std::string* ret)
{
    NodeCollectionPtr parent = node->getGroup();
    NodeGroup* isParentGrp = dynamic_cast<NodeGroup*>( parent.get() );
    std::string toPreprend = node->getLabel();

    if (isParentGrp) {
        toPreprend.insert(0, "/");
    }
    ret->insert(0, toPreprend);
    if (isParentGrp) {
        makeFullyQualifiedLabel(isParentGrp->getNode().get(), ret);
    }
}

NodeGraph::NodeGraph(Gui* gui,
                     const NodeCollectionPtr& group,
                     QGraphicsScene* scene,
                     QWidget *parent)
    : QGraphicsView(scene, parent)
    , NodeGraphI()
    , PanelWidget(this, gui)
    , _imp( new NodeGraphPrivate(this, group) )
{
    group->setNodeGraphPointer(this);

    setAttribute(Qt::WA_MacShowFocusRect, 0);

    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( group.get() );
    if (isGrp) {
        std::string newName = isGrp->getNode()->getFullyQualifiedName();
        for (std::size_t i = 0; i < newName.size(); ++i) {
            if (newName[i] == '.') {
                newName[i] = '_';
            }
        }
        setScriptName(newName);
        std::string label;
        makeFullyQualifiedLabel(isGrp->getNode().get(), &label);
        setLabel(label);
        QObject::connect(isGrp->getNode().get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onGroupNameChanged(QString)));
        QObject::connect( isGrp->getNode().get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onGroupScriptNameChanged(QString)) );
    } else {
        setScriptName(kNodeGraphObjectName);
        setLabel( tr("Node Graph").toStdString() );
    }

    QObject::connect( &_imp->autoScrollTimer, SIGNAL(timeout()), this, SLOT(onAutoScrollTimerTriggered()) );
    if (gui) {
        QObject::connect(this, &NodeGraph::selectionChanged, gui, &Gui::nodeSelectionChanged);
        QObject::connect(this, &NodeGraph::selectionChanged, this, [this]() {
            _imp->_connectorCycle.onSelectionChanged();
        });
        QObject::connect(this, &NodeGraph::topologyChanged, gui, &Gui::nodeGraphTopologyChanged);
        if (UndoHistory* history = gui->getUndoHistory()) {
            _imp->_connectorCycleHistoryConnection = QObject::connect(history, &UndoHistory::changed, this, [this]() {
                _imp->_connectorCycle.refresh();
            });
        }
    }

    _imp->overlayRefreshTimer.setSingleShot(true);
    QObject::connect(&_imp->overlayRefreshTimer, &QTimer::timeout, this, [this]() {
        refreshOverlays();
    });

    setMouseTracking(true);
    setCacheMode(CacheBackground);
    // Any mode but FullViewportUpdate lets a scroll blit the viewport and paint only the exposed
    // strip; the pan relies on that.
    setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
    setRenderHint(QPainter::Antialiasing);
    // Not AnchorUnderMouse: hover moves skip QGraphicsView::mouseMoveEvent, so Qt's last mouse
    // scene point goes stale; the wheel zoom pivots on the cursor by hand instead.
    setTransformationAnchor(QGraphicsView::AnchorViewCenter);
    // Fixed, so that items never grow or shrink the scrollable area and panning is a scroll.
    setSceneRect(QRectF(NATRON_SCENE_MIN, NATRON_SCENE_MIN, NATRON_SCENE_MAX - NATRON_SCENE_MIN, NATRON_SCENE_MAX - NATRON_SCENE_MIN));
    // The same rect on the scene: without one, every added or moved item makes it rescan all
    // items for their bounding rect.
    if (scene) {
        scene->setSceneRect(sceneRect());
    }
    scale(0.8, 0.8);

    _imp->_root = new NodeGraphTextItem(this, 0, false);
    _imp->_nodeRoot = new NodeGraphTextItem(this, _imp->_root, false);
    scene->addItem(_imp->_root);
    _imp->_loopBlocks = new LoopBlockOverlay(this, _imp->_nodeRoot);
    _imp->_gpuRegions = new GpuRegionOverlay(this, _imp->_nodeRoot);
    _imp->_diffOverlay = new NodeGraphDiffOverlay(this, _imp->_nodeRoot);
    _imp->mergePreview = new MergeConflictPreview(this, _imp->_nodeRoot);
    _imp->mergePopover = new MergePopover(this);
    _imp->mergeBar = new NodeGraphMergeBar(this);
    _imp->mergeBar->refresh();
    if (gui && gui->getApp() && gui->getApp()->getProject()) {
        MergeConflictPreview* preview = _imp->mergePreview;
        // A hovered index from before the change may name another conflict now.
        QObject::connect(gui->getApp()->getProject().get(), &Project::mergeConflictsChanged, preview, [preview]() {
            preview->clearHover();
            preview->redraw(); }, Qt::QueuedConnection);
    }

    _imp->_navigator = new Navigator(&_imp->isDoingPreviewRender);
    scene->addItem(_imp->_navigator);
    _imp->_navigator->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    _imp->_navigator->hide();


    _imp->_cacheSizeText = new NodeGraphSimpleTextItem(this, 0, true);
    scene->addItem(_imp->_cacheSizeText);
    _imp->_cacheSizeText->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    _imp->_cacheSizeText->setBrush( QColor(200, 200, 200) );
    _imp->_cacheSizeText->setVisible(false);

    _imp->navigatorRenderTimer.setSingleShot(true);
    QObject::connect(&_imp->navigatorRenderTimer, &QTimer::timeout, this, [this]() {
        onNavigatorRenderTimerTimeout();
    });

    _imp->refreshRenderStateTimer.setSingleShot(true);
    QObject::connect(&_imp->refreshRenderStateTimer, SIGNAL(timeout()), this, SLOT(onRefreshNodesRenderStateTimerTimeout()));

    QObject::connect( &_imp->_refreshCacheTextTimer, SIGNAL(timeout()), this, SLOT(updateCacheSizeText()) );
    _imp->_refreshCacheTextTimer.start(NATRON_CACHE_SIZE_TEXT_REFRESH_INTERVAL_MS);

    QObject::connect(appPTR->getCurrentSettings().get(), SIGNAL(settingsSaved()), this, SLOT(onSettingsSaved()));

    // The splice and kiss previews draw the pipes the drop would leave, in the Selection colour,
    // in place of the edges those pipes replace.
    _imp->_hintInputEdge = new Edge(0, NodeGuiPtr(), _imp->_nodeRoot);
    _imp->_hintInputEdge->setUseHighlight(true);
    _imp->_hintInputEdge->hide();

    _imp->_hintOutputEdge = new Edge(0, NodeGuiPtr(), _imp->_nodeRoot);
    _imp->_hintOutputEdge->setUseHighlight(true);
    _imp->_hintOutputEdge->hide();

    _imp->_kissPreviewEdge = new Edge(0, NodeGuiPtr(), _imp->_nodeRoot);
    _imp->_kissPreviewEdge->setUseHighlight(true);
    // Above the other pipes, which share z 15 and would otherwise paint over it in creation order
    // (the dragged node's own free input arrow lies along the preview), but still under the nodes.
    _imp->_kissPreviewEdge->setZValue(16);
    _imp->_kissPreviewEdge->hide();

    // Created after the graph's own pipes, so that at equal z the nodes' pipes still draw above
    // them, as they do when they draw themselves.
    _imp->lowDetailEdgeLayer = new NodeGraphLowDetailLayer(_imp.get(), NodeGraphLowDetailLayer::ePassEdges, _imp->_nodeRoot);
    _imp->lowDetailNodeLayer = new NodeGraphLowDetailLayer(_imp.get(), NodeGraphLowDetailLayer::ePassNodes, _imp->_nodeRoot);
    // After the edge layer, so that at equal z the nodes' edges draw above the graph's own pipes
    // and the layer, and the link arrows above the edges.
    _imp->backdropLinkArrowLayer = new NodeGraphItemLayer(_imp->_nodeRoot, 5);
    _imp->edgeLayer = new NodeGraphItemLayer(_imp->_nodeRoot, 15);
    _imp->linkArrowLayer = new NodeGraphItemLayer(_imp->_nodeRoot, 15);
    refreshDetailLevel();

    centerOn(0, 0);

    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    setAcceptDrops(false);

    _imp->_menu = new Menu(this);
}

NodeGraph::~NodeGraph()
{
    // QObject drops the connection only after _imp, which the history's handler uses, is gone.
    QObject::disconnect(_imp->_connectorCycleHistoryConnection);
    for (NodesGuiList::iterator it = _imp->_nodes.begin();
         it != _imp->_nodes.end();
         ++it) {
        (*it)->discardGraphPointer();
    }
    for (NodesGuiList::iterator it = _imp->_nodesTrash.begin();
         it != _imp->_nodesTrash.end();
         ++it) {
        (*it)->discardGraphPointer();
    }

    if ( getGui() ) {
        QGraphicsScene* scene = _imp->_hintInputEdge->scene();
        if (scene) {
            scene->removeItem(_imp->_hintInputEdge);
        }
        _imp->_hintInputEdge->setParentItem(NULL);
        delete _imp->_hintInputEdge;

        scene = _imp->_hintOutputEdge->scene();
        if (scene) {
            scene->removeItem(_imp->_hintOutputEdge);
        }
        _imp->_hintOutputEdge->setParentItem(NULL);
        delete _imp->_hintOutputEdge;

        scene = _imp->_kissPreviewEdge->scene();
        if (scene) {
            scene->removeItem(_imp->_kissPreviewEdge);
        }
        _imp->_kissPreviewEdge->setParentItem(NULL);
        delete _imp->_kissPreviewEdge;
    }

    delete _imp->_kissCommand;
    _imp->_kissCommand = nullptr;

    QObject::disconnect(&_imp->_refreshCacheTextTimer, SIGNAL(timeout()), this, SLOT(updateCacheSizeText()));
}

namespace {
// Whether gui no longer has the style its node's preference asks for.
bool needsRestyle(const NodeGuiPtr& gui);

const char*
bodyName(NodeShape::BodyEnum kind)
{
    switch (kind) {
    case NodeShape::eBodyRounded:
        return "rounded";
    case NodeShape::eBodyPill:
        return "pill";
    case NodeShape::eBodyCircle:
        return "circle";
    case NodeShape::eBodyPath:
        return "path";
    case NodeShape::eBodyRect:
    default:
        return "rect";
    }
}
} // anonymous namespace

void
NodeGraph::onSettingsSaved()
{
    // Recolouring on save rather than on settingChanged() keeps a discarded Preferences edit off the graph.
    _imp->antiAliasing = appPTR->getCurrentSettings()->isNodeGraphAntiAliasingEnabled();
    for (NodesGuiList::const_iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
        (*it)->refreshCategoryColor();
        (*it)->refreshEdgesDataKindPen(true);
        (*it)->refreshEdgesPipeStyle();
        (*it)->refreshLinkLinesAppearance();
        if (VerticalNodeGui* vertical = dynamic_cast<VerticalNodeGui*>(it->get())) {
            vertical->refreshInputNames();
        }
    }
    for (NodesGuiList::const_iterator it = _imp->_nodesTrash.begin(); it != _imp->_nodesTrash.end(); ++it) {
        (*it)->refreshCategoryColor();
        (*it)->refreshEdgesDataKindPen(true);
        (*it)->refreshEdgesPipeStyle();
        (*it)->refreshLinkLinesAppearance();
        if (VerticalNodeGui* vertical = dynamic_cast<VerticalNodeGui*>(it->get())) {
            vertical->refreshInputNames();
        }
    }
    Edge* const graphEdges[] = { _imp->_hintInputEdge, _imp->_hintOutputEdge, _imp->_kissPreviewEdge };
    for (std::size_t i = 0; i < sizeof(graphEdges) / sizeof(graphEdges[0]); ++i) {
        if (graphEdges[i]) {
            graphEdges[i]->refreshPipeWidth();
            graphEdges[i]->initLine();
        }
    }
    // scene()->update() below repaints everything.
    _imp->invalidateLowDetailLayers(false);
    if (scene()) {
        scene()->update();
    }

    // Deferred: a save can come from code running in one of the items a restyle replaces.
    const auto stale = [](const IndexedNodeGuiList& nodes) {
        return std::any_of(nodes.begin(), nodes.end(), needsRestyle);
    };
    if (stale(_imp->_nodes) || stale(_imp->_nodesTrash)) {
        QTimer::singleShot(0, this, [this]() {
            restyleNodes();
        });
    }
}

bool
NodeGraph::isDoingNavigatorRender() const
{
    return _imp->isDoingPreviewRender;
}

bool
NodeGraph::isAntiAliasingEnabled() const
{
    return _imp->antiAliasing;
}

bool
NodeGraph::isLowDetail() const
{
    return _imp->lowDetail;
}

const std::list<NodeGuiPtr> &
NodeGraph::getSelectedNodes() const
{
    return _imp->_selection;
}

NodeCollectionPtr
NodeGraph::getGroup() const
{
    return _imp->group.lock();
}

QGraphicsItem*
NodeGraph::getRootItem() const
{
    return _imp->_root;
}

QGraphicsItem*
NodeGraph::getEdgeLayer() const
{
    return _imp->edgeLayer;
}

QGraphicsItem*
NodeGraph::getLinkArrowLayer(bool fromBackdrop) const
{
    return fromBackdrop ? _imp->backdropLinkArrowLayer : _imp->linkArrowLayer;
}

void
NodeGraph::scheduleLoopBlockRefresh(bool topology)
{
    if (_imp->_loopBlocks) {
        _imp->_loopBlocks->schedule(topology);
    }
    if (topology) {
        // Moves and resizes reach the GPU overlay through the geometry notes, region by region.
        if (_imp->_gpuRegions) {
            _imp->_gpuRegions->schedule(true);
        }
        if (_imp->_diffOverlay) {
            _imp->_diffOverlay->schedule();
        }
        Q_EMIT topologyChanged();
    }
}

NodeGraphDiffOverlay*
NodeGraph::getDiffOverlay() const
{
    return _imp->_diffOverlay;
}

void
NodeGraph::scheduleSelectionChanged()
{
    if (_imp->_selectionChangeScheduled) {
        return;
    }
    _imp->_selectionChangeScheduled = true;
    QMetaObject::invokeMethod(this, [this]() {
        _imp->_selectionChangeScheduled = false;
        Q_EMIT selectionChanged(); }, Qt::QueuedConnection);
}

void
NodeGraph::notifyGuiClosing()
{
    NodeCollectionPtr group = getGroup();

    if (group) {
        group->discardNodeGraphPointer();
    }
}

void
NodeGraph::onNodesCleared()
{
    {
        QMutexLocker l(&_imp->_nodesMutex);
        _imp->_nodes.clear();
        _imp->_nodesTrash.clear();
    }
    invalidateNavigatorContent();

    _imp->_selection.clear();
}

void
NodeGraph::addNodesToCreationOf(const NodePtr& created,
                                const NodesList& added)
{
    const NodeGuiPtr owner = created ? std::dynamic_pointer_cast<NodeGui>(created->getNodeGui()) : NodeGuiPtr();
    NodesGuiList guis;

    for (NodesList::const_iterator it = added.begin(); it != added.end(); ++it) {
        if (const NodeGuiPtr gui = *it ? std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui()) : NodeGuiPtr()) {
            guis.push_back(gui);
        }
    }
    if (!owner || guis.empty()) {
        return;
    }
    AddMultipleNodesCommand* command = new AddMultipleNodesCommand(this, guis);
    command->setCreatedFor(owner);
    pushUndoCommand(command, guis);
}

void
NodeGraph::resizeEvent(QResizeEvent* e)
{
    // The thumbnail is rendered at the navigator's size, which follows the view's. The grid is in
    // scene coordinates and the low-detail caches drop themselves on a size change.
    invalidateNavigatorImage();
    QGraphicsView::resizeEvent(e);
    layoutMergeBar();
    refreshOverlays();
}

void
NodeGraph::scrollContentsBy(int dx,
                            int dy)
{
    QGraphicsView::scrollContentsBy(dx, dy);
    if (isDrawingLockedVeil()) {
        // The unlock button is painted at a fixed place in the viewport, so a blit would move it.
        viewport()->update();
    }
    if (!_imp->overlayRefreshSuspended) {
        refreshOverlays();
    }
}

void
NodeGraph::panContentBy(const QPoint& delta)
{
    if (delta.isNull()) {
        return;
    }
    _imp->overlayRefreshSuspended = true;
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
    _imp->overlayRefreshSuspended = false;
    refreshOverlays();
}

void
NodeGraph::scheduleOverlayRefresh()
{
    if (!_imp->overlayRefreshTimer.isActive()) {
        _imp->overlayRefreshTimer.start(0);
    }
}

void
NodeGraph::refreshOverlays()
{
    // QGraphicsView scrolls while the constructor sets the view up, before the overlays exist.
    if (!_imp->_navigator || !_imp->_cacheSizeText) {
        return;
    }
    _imp->overlayRefreshTimer.stop();

    QRectF visibleScene = visibleSceneRect();
    QRect visibleWidget = visibleWidgetRect();

    _imp->_cacheSizeText->setPos(visibleScene.topLeft());

    double navWidth = NATRON_NAVIGATOR_BASE_WIDTH * width();
    double navHeight = NATRON_NAVIGATOR_BASE_HEIGHT * height();
    QPoint btmRightWidget = visibleWidget.bottomRight();
    QPoint navTopLeftWidget = btmRightWidget - QPoint(navWidth, navHeight);
    QPointF navTopLeftScene = mapToScene(navTopLeftWidget);

    _imp->_navigator->refreshPosition(navTopLeftScene, navWidth, navHeight);
    updateNavigator();
    if (_imp->mergePopover) {
        _imp->mergePopover->reposition();
    }
}

bool
NodeGraph::isDrawingLockedVeil() const
{
    NodeCollectionPtr collection = getGroup();
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>( collection.get() );
    if (!isGroup || !isGroup->getNode()->isPyPlug()) {
        return false;
    }

    return !isGroup->isSubGraphEditable() || !isGroup->getNode()->hasPyPlugBeenEdited();
}

bool
NodeGraph::isGroupEdited() const
{
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>(getGroup().get());

    return !isGroup || isGroup->getNode()->hasPyPlugBeenEdited();
}

void
NodeGraph::paintEvent(QPaintEvent* e)
{
    NodeCreationStageLog::Scope creationStage("nodeGraphPaint");
    AppInstancePtr app;

    if (getGui()) {
        app = getGui()->getApp();
    }
    if (app && app->getProject()->isLoadingProjectInternal()) {
        return;
    }

    NodeCollectionPtr collection = getGroup();
    NodeGroup* isGroup = dynamic_cast<NodeGroup*>(collection.get());
    const bool drawLockedMode = isDrawingLockedVeil();
    const bool isGroupEditable = !isGroup || !isGroup->getNode()->isPyPlug() || isGroup->isSubGraphEditable();

    // The zooms refresh it as they happen; this catches any other change to the transform.
    refreshDetailLevel();
    refreshDotRingZoom();
    _imp->flushLowDetailUpdates(&e->region());

    QGraphicsView::paintEvent(e);

    if (drawLockedMode) {
        /// Show a semi-transparent foreground indicating the PyPlug has not been edited
        QPainter p( viewport() );
        p.setBrush( QColor(120, 120, 120) );
        p.setOpacity(0.7);
        p.drawRect( rect() );

        if (isGroupEditable) {
            ///Draw the unlock icon
            QPoint pixPos = _imp->getPyPlugUnlockPos();
            int pixW = qRound(_imp->unlockIcon.deviceIndependentSize().width());
            int pixH = qRound(_imp->unlockIcon.deviceIndependentSize().height());
            QRect pixRect(pixPos.x(), pixPos.y(), pixW, pixH);
            pixRect.adjust(-2, -2, 2, 2);
            QRect selRect = pixRect;
            selRect.adjust(-3, -3, 3, 3);
            p.setBrush( QColor(243, 137, 0) );
            p.setOpacity(1.);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(selRect, 5, 5);
            p.setBrush( QColor(100, 100, 100) );
            p.drawRoundedRect(pixRect, 5, 5);
            p.drawPixmap(pixPos.x(), pixPos.y(), pixW, pixH, _imp->unlockIcon, 0, 0, _imp->unlockIcon.width(), _imp->unlockIcon.height());
        }
    }

    if ( (_imp->_evtState == eEventStateSelectionRect) && !isDoingNavigatorRender() ) {
        QPainter p( viewport() );
        const QRect r = mapFromScene(_imp->_selectionRect).boundingRect();
        QColor color(16, 84, 200, 20);
        p.setBrush(color);
        p.drawRect(r);
        double w = p.pen().widthF();
        p.fillRect(QRect(r.x() + w, r.y() + w, r.width() - w, r.height() - w), color);
    }

    if ((_imp->_evtState == eEventStateCutting) && (_imp->_cutLine.size() > 1) && !isDoingNavigatorRender()) {
        QPainter p(viewport());
        p.setRenderHint(QPainter::Antialiasing);
        QPen pen(Edge::selectionColorWithAlpha());
        pen.setWidthF(TO_DPIX(2.));
        pen.setStyle(Qt::DashLine);
        p.setPen(pen);
        QPolygonF line;
        for (std::size_t i = 0; i < _imp->_cutLine.size(); ++i) {
            line << mapFromScene(_imp->_cutLine[i]);
        }
        p.drawPolyline(line);
    }
} // NodeGraph::paintEvent

void
NodeGraph::schedulePanelBuild(const NodeGuiPtr& node)
{
    if (!node) {
        return;
    }
    for (const NodeGuiWPtr& queued : _imp->panelBuildsPending) {
        if (queued.lock() == node) {
            return;
        }
    }
    _imp->panelBuildsPending.push_back(node);
    NodeCreationStageLog::mark("panelScheduled");
    postPanelBuildFlush();
}

bool
NodeGraph::cancelPanelBuild(const NodeGuiPtr& node)
{
    if (!node) {
        return false;
    }
    bool found = false;
    for (std::vector<NodeGuiWPtr>::iterator it = _imp->panelBuildsPending.begin(); it != _imp->panelBuildsPending.end();) {
        if (it->lock() == node) {
            it = _imp->panelBuildsPending.erase(it);
            found = true;
        } else {
            ++it;
        }
    }

    return found;
}

void
NodeGraph::postPanelBuildFlush()
{
    if (_imp->panelBuildFlushPosted) {
        return;
    }
    _imp->panelBuildFlushPosted = true;
    // For a queue no creation flushes itself, such as a redone creation. Qt posts a widget's
    // UpdateRequest at Qt::LowEventPriority, so this normal-priority call still runs before the
    // frame that shows the node, and a graph that never paints (hidden, or the node off-screen)
    // needs no fallback wait.
    QMetaObject::invokeMethod(this, [this]() {
        _imp->panelBuildFlushPosted = false;
        buildScheduledPanels(); }, Qt::QueuedConnection);
}

void
NodeGraph::buildScheduledPanels()
{
    if (_imp->panelBuildsPending.empty()) {
        return;
    }
    NodeCreationStageLog::Scope creationStage("panelFlush");
    std::vector<NodeGuiWPtr> pending;
    pending.swap(_imp->panelBuildsPending);
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    if (!app || app->isClosing()) {
        return;
    }
    for (const NodeGuiWPtr& weak : pending) {
        NodeGuiPtr node = weak.lock();
        if (node) {
            node->buildDeferredPanel();
        }
    }
}

QRectF
NodeGraph::visibleSceneRect() const
{
    return mapToScene( visibleWidgetRect() ).boundingRect();
}

QRect
NodeGraph::visibleWidgetRect() const
{
    return viewport()->rect();
}

namespace {
// Watches input between a creation and its deferred focus restore. A press anywhere outside the graph
// and the Tab menu is the user choosing where focus goes, which the restore must then leave alone. The
// graph's ancestors are ignored too: a key the graph does not take, such as the one whose shortcut
// made the node, is passed up to them.
class CreationFocusGuard
    : public QObject {
public:
    explicit CreationFocusGuard(NodeGraph* graph)
        : QObject(graph)
        , _graph(graph)
    {
        qApp->installEventFilter(this);
    }

    bool userMovedFocus() const
    {
        return _userMovedFocus;
    }

protected:
    bool eventFilter(QObject* watched,
                     QEvent* event) override
    {
        const QEvent::Type type = event->type();
        if (!_userMovedFocus && ((type == QEvent::MouseButtonPress) || (type == QEvent::KeyPress))) {
            QWidget* widget = qobject_cast<QWidget*>(watched);
            if (widget && (widget != _graph) && !_graph->isAncestorOf(widget) && !widget->isAncestorOf(_graph) && !isInTabMenu(widget)) {
                _userMovedFocus = true;
            }
        }

        return false;
    }

private:
    static bool isInTabMenu(QWidget* widget)
    {
        QWidget* window = widget->window();

        return window && (QLatin1String(window->metaObject()->className()) == QLatin1String("TabTabTabWidget"));
    }

    NodeGraph* _graph;
    bool _userMovedFocus = false;
};

NodeGuiPtr
makeNodeItem(NodeGui::StyleEnum style,
             QGraphicsItem* root)
{
    switch (style) {
    case NodeGui::eStyleDot:
        return NodeGuiPtr(new DotGui(root));
    case NodeGui::eStyleBackdrop:
        return NodeGuiPtr(new BackdropGui(root));
    case NodeGui::eStyleAnchor:
        return NodeGuiPtr(new AnchorGui(root));
    case NodeGui::eStyleLink:
        return NodeGuiPtr(new LinkGui(root));
    case NodeGui::eStylePorts:
        return NodeGuiPtr(new PortNodeGui(root));
    case NodeGui::eStyleVertical:
        return NodeGuiPtr(new VerticalNodeGui(root));
    case NodeGui::eStyleClassic:
    default:
        return NodeGuiPtr(new NodeGui(root));
    }
}

// Multi-instance nodes keep their item: their children follow the parent's.
bool
needsRestyle(const NodeGuiPtr& gui)
{
    NodePtr node = gui ? gui->getNode() : NodePtr();
    if (!node || node->isMultiInstance() || !node->getParentMultiInstanceName().empty()) {
        return false;
    }

    return (NodeGui::styleFor(node) != gui->getStyle()) || gui->isIconPlacementStale();
}

const char*
iconAreaName(NodeShape::IconAreaEnum area)
{
    switch (area) {
    case NodeShape::eIconAreaPluginColumn:
        return "column";
    case NodeShape::eIconAreaPluginCentred:
        return "centred";
    case NodeShape::eIconAreaPluginBeside:
        return "beside";
    case NodeShape::eIconAreaGlyph:
        return "glyph";
    case NodeShape::eIconAreaNone:
    default:
        return "none";
    }
}

void
appendRect(QVariantList* list,
           const QRectF& rect)
{
    *list << rect.x() << rect.y() << rect.width() << rect.height();
}

const char*
styleName(NodeGui::StyleEnum style)
{
    switch (style) {
    case NodeGui::eStylePorts:
        return "ports";
    case NodeGui::eStyleVertical:
        return "vertical";
    case NodeGui::eStyleDot:
        return "dot";
    case NodeGui::eStyleBackdrop:
        return "backdrop";
    case NodeGui::eStyleAnchor:
        return "anchor";
    case NodeGui::eStyleLink:
        return "link";
    case NodeGui::eStyleClassic:
    default:
        return "classic";
    }
}
} // anonymous namespace

void
NodeGraph::restyleNodes()
{
    std::vector<NodeGuiPtr> stale;
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        if (needsRestyle(gui)) {
            stale.push_back(gui);
        }
    }
    QStringList dropped;
    for (const NodeGuiPtr& gui : _imp->_nodesTrash) {
        if (needsRestyle(gui)) {
            dropped.push_back(QString::fromUtf8(gui->getNode()->getNodeId().c_str()));
        }
    }
    if (stale.empty() && dropped.empty()) {
        return;
    }

    for (const NodeGuiPtr& old : stale) {
        NodePtr node = old->getNode();
        const QPointF position = old->pos();
        const bool selected = _imp->_selection.contains(old);
        NodeSettingsPanel* panel = old->getSettingPanel();
        const bool hadPanel = panel != 0;
        const bool panelClosed = panel && panel->isClosed();
        const bool panelFloating = panel && panel->isFloating();
        const bool panelMinimized = old->isSettingsPanelMinimized();
        const bool holdsPickedUpArrow = hasPickedUpArrow() && (_imp->_pickedUpArrowNode.lock() == old);
        const int pickedUpInput = _imp->_pickedUpArrowInput;
        const PickUpEndEnum pickedUpArrowEnd = _imp->_pickedUpArrowEnd;
        if (holdsPickedUpArrow) {
            forgetPickedUpArrow();
        }

        old->destroyGuiForRestyle();

        NodeGuiPtr fresh = makeNodeItem(NodeGui::styleFor(node), _imp->_nodeRoot);
        fresh->initialize(this, node);
        {
            QMutexLocker l(&_imp->_nodesMutex);
            _imp->_nodes.push_back(fresh);
        }
        noteNodeAdded(fresh.get());
        fresh->adoptHostOverlay(old.get());
        fresh->refreshPosition(position.x(), position.y(), true);
        fresh->initializeInputs();
        const NodesWList& outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            NodePtr output = it->lock();
            if (output) {
                output->doRefreshEdgesGUI();
            }
        }
        Edge* pickedUp = holdsPickedUpArrow ? fresh->getInputArrow(pickedUpInput) : 0;
        if (pickedUp) {
            pickUpArrow(pickedUp, pickedUpArrowEnd);
        }
        if (selected && _imp->_selection.push_back(fresh)) {
            fresh->setUserSelected(true);
        }
        if (hadPanel) {
            if (panelFloating) {
                fresh->ensurePanelCreatedFloating();
            } else {
                fresh->ensurePanelCreated(panelMinimized);
            }
            NodeSettingsPanel* freshPanel = fresh->getSettingPanel();
            if (panelClosed && freshPanel && !freshPanel->isClosed()) {
                freshPanel->setClosed(true);
            }
        }
        dropped.push_back(QString::fromUtf8(node->getNodeId().c_str()));
    }

    for (const NodeGuiPtr& gui : _imp->_nodes) {
        gui->rebuildLinkLines();
    }
    scheduleLoopBlockRefresh(true);
    UndoHistory* history = getGui() ? getGui()->getUndoHistory() : 0;
    if (history) {
        history->dropEntriesTouchingNodes(dropped);
    }
    _imp->invalidateLowDetailLayers(false);
    if (scene()) {
        scene()->update();
    }
} // NodeGraph::restyleNodes

QVariantList
NodeGraph::nodeItemState(const QString& scriptName) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        const QPointF position = gui->pos();

        return QVariantList() << QString::fromUtf8(styleName(gui->getStyle())) << position.x() << position.y() << gui->getIsSelected()
                              << QString::fromUtf8(bodyName(gui->outlineBody().kind()));
    }

    return QVariantList();
}

QVariantList
NodeGraph::nodeShapeLayout(const QString& scriptName) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        QVariantList result;
        result << QString::fromUtf8(iconAreaName(gui->nodeShape().iconArea));
        appendRect(&result, gui->mapRectToScene(gui->bodyRect()));
        QRectF icon;
        result << gui->pluginIconSceneRect(&icon);
        appendRect(&result, icon);
        appendRect(&result, gui->nameSceneRect());

        return result;
    }

    return QVariantList();
}

QVariantList
NodeGraph::inputEdgeState(const QString& scriptName,
                          int inputNb) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        Edge* edge = gui->getInputArrow(inputNb);
        if (!edge) {
            return QVariantList();
        }
        const NodeGuiPtr source = edge->getSource();
        const NodePtr sourceNode = source ? source->getNode() : NodePtr();
        const QString sourceName = sourceNode ? QString::fromStdString(sourceNode->getScriptName()) : QString();

        return QVariantList() << sourceName << (source && _imp->_nodes.contains(source)) << edge->isVisible();
    }

    return QVariantList();
}

QVariantList
NodeGraph::nodeDecorationRects(const QString& scriptName) const
{
    QVariantList rects;
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        std::vector<NodeGui::DecorationRect> all = gui->getDecorationSceneRects();
        std::vector<NodeGui::DecorationRect> covered;
        if (const VerticalNodeGui* vertical = dynamic_cast<const VerticalNodeGui*>(gui.get())) {
            covered = vertical->getConnectorSceneRects();
        }
        all.insert(all.end(), covered.begin(), covered.end());
        for (const NodeGui::DecorationRect& rect : all) {
            rects.push_back(QVariant(QVariantList() << rect.name << rect.shown << rect.sceneRect.x() << rect.sceneRect.y() << rect.sceneRect.width() << rect.sceneRect.height()));
        }

        return rects;
    }

    return rects;
}

double
NodeGraph::nodeLabelPointSize(const QString& scriptName) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (node && (QString::fromStdString(node->getScriptName()) == scriptName)) {
            return gui->getNameFontPointSize();
        }
    }

    return -1.;
}

NodeGuiPtr
NodeGraph::createNodeGUI(const NodePtr & node,
                         const CreateNodeArgs& args)
{
    Dot* isDot = dynamic_cast<Dot*>( node->getEffectInstance().get() );
    Backdrop* isBd = dynamic_cast<Backdrop*>( node->getEffectInstance().get() );
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( node->getEffectInstance().get() );
    NodeGuiPtr node_ui = makeNodeItem(NodeGui::styleFor(node), _imp->_nodeRoot);
    node_ui->initialize(this, node);

    // A backdrop from a serialization already has the layout it was saved with.
    if (isBd && !args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        BackdropGui* bd = dynamic_cast<BackdropGui*>( node_ui.get() );
        assert(bd);
        NodesGuiList selectedNodes = _imp->_selection;
        if ( bd && !selectedNodes.empty() ) {
            ///make the backdrop large enough to contain the selected nodes and position it correctly
            QRectF bbox;
            for (NodesGuiList::iterator it = selectedNodes.begin(); it != selectedNodes.end(); ++it) {
                QRectF nodeBbox = (*it)->mapToScene((*it)->bodyRect()).boundingRect();
                bbox = bbox.united(nodeBbox);
            }

            double border50 = mapToScene( QPoint(50, 0) ).x();
            double border0 = mapToScene( QPoint(0, 0) ).x();
            double border = border50 - border0;
            double headerHeight = bd->getFrameNameHeight();
            QPointF scenePos(bbox.x() - border, bbox.y() - border);

            bd->setPos( bd->mapToParent( bd->mapFromScene(scenePos) ) );
            bd->resizeByUser(bbox.width() + 2 * border, bbox.height() + 2 * border - headerHeight);
        }
    }

    {
        QMutexLocker l(&_imp->_nodesMutex);
        _imp->_nodes.push_back(node_ui);
    }
    noteNodeAdded(node_ui.get());
    scheduleLoopBlockRefresh(true);

    //NodeGroup* parentIsGroup = dynamic_cast<NodeGroup*>(node->getGroup().get());;
    const std::list<NodePtr>& nodesBeingCreated = getGui()->getApp()->getNodesBeingCreated();
    bool isTopLevelNodeBeingCreated = false;
    if ( !nodesBeingCreated.empty() && (nodesBeingCreated.front() == node) ) {
        isTopLevelNodeBeingCreated = true;
    }

    Serialization::NodeSerializationPtr serialization = args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization);

    // A Dot is a routing aid created in passing, and every project starts with a Viewer, so their
    // panels only open when asked for.
    bool isViewer = node->isEffectViewer() != 0;
    bool panelOpened = args.getProperty<bool>(kCreateNodeArgsPropSettingsOpened) && !isDot && !isViewer;
    if ( !serialization && panelOpened && isTopLevelNodeBeingCreated ) {
        if (args.getProperty<bool>(kCreateNodeArgsPropDeferSettingsPanel)) {
            schedulePanelBuild(node_ui);
        } else {
            node_ui->ensurePanelCreated();
        }
    }

    // Creations made by code turn the panel off, so asking for it marks a creation made by the user,
    // even for the nodes whose panel stays shut.
    const bool userCreation = args.getProperty<bool>(kCreateNodeArgsPropSettingsOpened) && !serialization;
    if (userCreation) {
        // Opening the panel or closing the Tab menu can leave keyboard focus outside the graph, and the
        // next Tab would then miss it. Qt finishes its own focus handling after this call returns, hence
        // the deferral. The guard is the timer's context and a child of the graph, so the call is dropped
        // if the graph is destroyed first.
        CreationFocusGuard* guard = new CreationFocusGuard(this);
        const NodeGuiWPtr createdWeak = node_ui;
        const QPointer<QWidget> origin = TabMenuBridge::creationFocusOrigin();
        QTimer::singleShot(0, guard, [this, guard, createdWeak, origin]() {
            const bool userMovedFocus = guard->userMovedFocus();
            guard->deleteLater();
            if (!userMovedFocus) {
                restoreFocusAfterCreation(createdWeak.lock(), origin.data());
            }
        });
    }

    bool addUndoRedo = args.getProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand);
    if (addUndoRedo) {
        NodeCreationStageLog::Scope stage("undoPush");
        AddMultipleNodesCommand* command = new AddMultipleNodesCommand(this, node_ui);
        // GuiAppInstance::createNode() triggers the autosave for such a node once it is set up.
        if (!serialization && !isViewer) {
            command->setCreationAutoSaves();
        }
        pushUndoCommand(command, NodesGuiList(1, node_ui));
    } else if ( !serialization && !isGrp ) {
        selectNode(node_ui, false);
    }

    _imp->_evtState = eEventStateNone;

    return node_ui;
} // NodeGraph::createNodeGUI

void
NodeGraph::restoreFocusAfterCreation(const NodeGuiPtr& created,
                                     QWidget* origin)
{
    // A Tab menu opened from another panel, such as a viewer, gives focus back there, so creating a
    // node never moves the user to the graph or raises the graph's window.
    const bool originOutsideGraph = origin && (origin != this) && !isAncestorOf(origin) && origin->isVisible();
    if (!originOutsideGraph && !isVisible()) {
        return;
    }
    QWidget* focused = QApplication::focusWidget();
    if (focused && ((focused == this) || isAncestorOf(focused) || (originOutsideGraph && ((focused == origin) || origin->isAncestorOf(focused))))) {
        return;
    }
    if (focused) {
        // Only focus the creation itself moved is taken back: the Tab menu's window, or the new panel.
        // A widget the user has clicked into since is left alone.
        const bool inTabMenu = QLatin1String(focused->window()->metaObject()->className()) == QLatin1String("TabTabTabWidget");
        NodeSettingsPanel* panel = created ? created->getSettingPanel() : nullptr;
        const bool inPanel = panel && ((focused == panel) || panel->isAncestorOf(focused));
        if (!inTabMenu && !inPanel) {
            return;
        }
    }
    QWidget* target = originOutsideGraph ? origin : this;
    target->setFocus(Qt::OtherFocusReason);
    QWidget* targetWindow = target->window();
    if (targetWindow && !targetWindow->isActiveWindow()) {
        targetWindow->activateWindow();
    }
}

void
NodeGraph::pushUndoCommand(QUndoCommand* command,
                           const NodesGuiList& touchedNodes)
{
    UndoScope scope;

    for (NodesGuiList::const_iterator it = touchedNodes.begin(); it != touchedNodes.end(); ++it) {
        if (*it) {
            scope.touchNode((*it)->getNode());
        }
    }
    pushUndoCommand(command, scope);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NodeGraph.cpp"

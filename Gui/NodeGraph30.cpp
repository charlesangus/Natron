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

#include <algorithm>
#include <cmath> // abs, ceil, floor
#include <iterator>
#include <stdexcept>
#include <unordered_set>
#include <vector>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QScrollBar>
#include <QTabBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/CreateNodeArgs.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderView.h"
#include "Engine/ViewerInstance.h"

#include "Gui/CurveWidget.h"
#include "Gui/Edge.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/Histogram.h"
#include "Gui/NodeGraphConnect.h"
#include "Gui/NodeGraphDeleteLinks.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/TabWidget.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

#include "Global/QtCompat.h"

NATRON_NAMESPACE_ENTER
namespace {
bool
paneHoldsTab(TabWidget* pane,
             PanelWidget* tab)
{
    if (!pane) {
        return false;
    }
    for (int i = 0; i < pane->count(); ++i) {
        if (pane->tabAt(i) == tab) {
            return true;
        }
    }

    return false;
}
} // anon namespace

bool
NodeGraph::isUsableViewerTab(ViewerTab* tab) const
{
    if (!tab) {
        return false;
    }
    ViewerInstance* viewer = tab->getInternalNode();
    NodePtr node = viewer ? viewer->getNode() : NodePtr();
    if (!node || !node->isActivated()) {
        return false;
    }
    NodeCollectionPtr collection = node->getGroup();

    return collection && collection->getNodeGraph() == this;
}

ViewerTab*
NodeGraph::mostRecentlyFocusedViewer(const ViewerTab* excluded) const
{
    Gui* gui = getGui();
    if (!gui) {
        return 0;
    }
    const std::list<ViewerTab*> viewers = gui->getViewersByRecentFocus();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if ((*it != excluded) && isUsableViewerTab(*it)) {
            return *it;
        }
    }

    return 0;
}

InspectorNodePtr
NodeGraph::findViewerInGroup()
{
    Gui* gui = getGui();
    ViewerTab* found = 0;
    if (isUsableViewerTab(getLastSelectedViewer())) {
        found = getLastSelectedViewer();
    } else if (isUsableViewerTab(gui->getActiveViewer())) {
        found = gui->getActiveViewer();
    } else {
        found = mostRecentlyFocusedViewer(0);
    }

    InspectorNodePtr viewerNode;
    if (found) {
        viewerNode = std::dynamic_pointer_cast<InspectorNode>(found->getInternalNode()->getNode());
    } else {
        NodeCollectionPtr group = getGroup();
        const NodesList nodes = group ? group->getNodes() : NodesList();
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            ViewerInstance* isViewer = (*it)->isEffectViewer();
            if (!isViewer || !(*it)->isActivated()) {
                continue;
            }
            viewerNode = std::dynamic_pointer_cast<InspectorNode>(*it);
            if (viewerNode) {
                found = gui->getViewerTabForInstance(isViewer);
                break;
            }
        }
    }
    if (!viewerNode) {
        return viewerNode;
    }

    if (found) {
        // A tab taken out of its pane keeps that pane as its Qt parent, so the parent alone
        // does not say whether the tab is still shown there.
        TabWidget* pane = found->getParentPane();
        if (paneHoldsTab(pane, found)) {
            pane->setCurrentWidget(found);
        } else {
            gui->activateViewerTab(found->getInternalNode());
        }
        setLastSelectedViewer(found);
    }

    return viewerNode;
} // findViewerInGroup

ViewerTab*
NodeGraph::getViewerForInputKeys()
{
    InspectorNodePtr viewerNode = findViewerInGroup();
    ViewerInstance* viewer = viewerNode ? viewerNode->isEffectViewer() : 0;

    return viewer ? getGui()->getViewerTabForInstance(viewer) : 0;
}

NodeGuiPtr
NodeGraph::getOrCreateViewerForInputKeys()
{
    NodePtr viewerNode = findViewerInGroup();

    if (!viewerNode) {
        CreateNodeArgs args( PLUGINID_NATRON_VIEWER,
                             getGroup() );
        // The key decides which input the selection goes to, not the preferred input.
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        viewerNode = getGui()->getApp()->createNode(args);
    }

    /// if the node is no longer active (i.e: it was deleted by the user), don't do anything.
    if (!viewerNode || !viewerNode->isActivated()) {
        return NodeGuiPtr();
    }

    return std::dynamic_pointer_cast<NodeGui>(viewerNode->getNodeGui());
}

NodeGuiPtr
NodeGraph::getSelectionForViewerInput() const
{
    std::vector<ViewerKeyCandidate> candidates;
    NodesGuiList candidateGuis;
    for (const NodeGuiPtr& gui : _imp->_selection) {
        const NodePtr node = gui->getNode();
        if (node->isEffectViewer() || !node->canOthersConnectToThisNode()) {
            continue;
        }
        const QPointF pos = gui->getPos_mt_safe();
        candidates.push_back(ViewerKeyCandidate(reinterpret_cast<ConnectNodeId>(node.get()), pos.x(), pos.y()));
        candidateGuis.push_back(gui);
    }
    // The ids are raw Node pointers: the walk runs synchronously on the main thread, nothing is
    // deleted during it, and the owning node collections keep every node it reaches alive.
    const int index = pickViewerKeyNode(candidates, [](ConnectNodeId id, std::vector<ConnectNodeId>* out) {
        std::vector<NodePtr> outputs;
        reinterpret_cast<const Node*>(id)->appendOutputsWithGroupRedirection(&outputs);
        for (const NodePtr& output : outputs) {
            out->push_back(reinterpret_cast<ConnectNodeId>(output.get()));
        }
    });
    if (index < 0) {
        return NodeGuiPtr();
    }
    NodesGuiList::const_iterator it = candidateGuis.begin();
    std::advance(it, index);

    return *it;
}

void
NodeGraph::pipeViewerInput(const NodeGuiPtr& viewerGui,
                           int inputNB,
                           const NodeGuiPtr& source,
                           bool isASide)
{
    InspectorNodePtr inspector = std::dynamic_pointer_cast<InspectorNode>(viewerGui->getNode());
    Edge* input = viewerGui->getInputArrow(inputNB);

    if (!inspector || !input) {
        return;
    }
    int activeA, activeB;
    inspector->getActiveInputs(activeA, activeB);
    UndoHistory* history = getGui() ? getGui()->getUndoHistory() : 0;
    if (history) {
        history->openStep(tr("Connect Viewer Input %1").arg(inputNB + 1));
    }
    if (input->getSource() != source) {
        ConnectCommand* connect = new ConnectCommand(this, input, input->getSource(), source);
        // The pick below clears the snapshot of the side it lands on, which may be B.
        connect->setViewerSide(-1);
        pushUndoCommand(connect, NodesGuiList { input->getDest(), input->getSource(), source });
    }
    // A connection always makes the new pipe input A, which the B side must not change.
    if (!isASide && (activeA != -1)) {
        inspector->setInputA(activeA);
    }
    showViewerInput(inspector.get(), inputNB, isASide);
    syncViewedShaderLayer(viewerGui, inputNB);
    if (history) {
        history->closeStep();
    }
    viewerGui->refreshEdges();
}

void
NodeGraph::showViewerInput(InspectorNode* inspector,
                           int inputNB,
                           bool isASide)
{
    ViewerInstance* viewer = inspector ? inspector->isEffectViewer() : 0;
    ViewerTab* tab = (viewer && getGui()) ? getGui()->getViewerTabForInstance(viewer) : 0;
    if (tab) {
        tab->showActiveInput(inputNB, isASide);
    } else if (inspector) {
        inspector->setActiveInputAndRefresh(inputNB, isASide);
    }
}

void
NodeGraph::syncViewedShaderLayer(const NodeGuiPtr& viewerGui,
                                 int inputNB,
                                 const std::string& output)
{
    const NodePtr viewer = viewerGui ? viewerGui->getNode() : NodePtr();
    if (!viewer || (inputNB < 0)) {
        return;
    }
    // While the Viewer renders, a new connection reaches only the GUI inputs until the render ends.
    std::string layer;
    if (!viewedShaderLayerFor(viewer, viewer->getRealGuiInput(inputNB), output, &layer)) {
        return;
    }
    KnobLayerSelectPtr layerKnob = std::dynamic_pointer_cast<KnobLayerSelect>(viewer->getKnobByName(kViewerParamLayer));
    if (layerKnob) {
        layerKnob->setLayer(layer);
    }
}

bool
NodeGraph::viewedShaderLayerFor(const NodePtr& viewer,
                                const NodePtr& source,
                                const std::string& output,
                                std::string* layer)
{
    const NodePtr viewed = ViewerInstance::getViewedShaderNode(source);
    KnobLayerSelectPtr layerKnob = viewer ? std::dynamic_pointer_cast<KnobLayerSelect>(viewer->getKnobByName(kViewerParamLayer)) : KnobLayerSelectPtr();
    if (!viewed || !layerKnob) {
        return false;
    }
    const std::string shown = layerKnob->getLayer();
    const std::vector<std::string> outputs = ShaderViewRender::outputsOf(viewed);
    if (!output.empty() && (std::find(outputs.begin(), outputs.end(), output) != outputs.end())) {
        *layer = ShaderViewRender::outputLayer(output).getLayerID();

        return shown != *layer;
    }
    if (shown.empty() || ImageLayerDesc::isColorViewID(shown)) {
        return false;
    }
    for (const std::string& published : outputs) {
        if (ShaderViewRender::outputLayer(published).getLayerID() == shown) {
            return false;
        }
    }
    layer->clear();

    return true;
}

bool
NodeGraph::recallLockedViewerInput(const NodeGuiPtr& viewerGui,
                                   int inputNB,
                                   bool isASide)
{
    const NodePtr viewerNode = viewerGui->getNode();
    ViewerInstance* viewer = viewerNode->isEffectViewer();

    if (!viewer) {
        return false;
    }
    const NodePtr locked = resolveLockedInput(*viewer, *viewerNode, inputNB);
    const NodeGuiPtr lockedGui = locked ? std::dynamic_pointer_cast<NodeGui>(locked->getNodeGui()) : NodeGuiPtr();
    if (!lockedGui) {
        return false;
    }
    pipeViewerInput(viewerGui, inputNB, lockedGui, isASide);

    return true;
}

void
NodeGraph::connectCurrentViewerToSelection(int inputNB,
                                           bool isASide)
{
    // Creating a viewer selects it, so the selection has to be read first.
    const NodeGuiPtr selected = getSelectionForViewerInput();
    const NodeGuiPtr viewerGui = getOrCreateViewerForInputKeys();

    if (!viewerGui) {
        return;
    }
    if (recallLockedViewerInput(viewerGui, inputNB, isASide)) {
        return;
    }
    if (selected) {
        pipeViewerInput(viewerGui, inputNB, selected, isASide);

        return;
    }
    InspectorNodePtr inspector = std::dynamic_pointer_cast<InspectorNode>(viewerGui->getNode());
    showViewerInput(inspector.get(), inputNB, isASide);
    viewerGui->refreshEdges();
} // connectCurrentViewerToSelection

void
NodeGraph::lockViewerInputToSelection(int inputNB)
{
    const NodeGuiPtr selected = getSelectionForViewerInput();
    if (!selected) {
        return;
    }
    CurveNetwork* const network = dynamic_cast<CurveNetwork*>(getGroup().get());
    NodeGuiPtr viewerGui;
    if (network) {
        const NodePtr viewerNode = network->getCurveViewerNode();
        if (!viewerNode || !network->canView(selected->getNode())) {
            return;
        }
        viewerGui = std::dynamic_pointer_cast<NodeGui>(viewerNode->getNodeGui());
    } else {
        viewerGui = getOrCreateViewerForInputKeys();
    }
    ViewerInputLocksI* const locks = viewerGui ? viewerInputLocksOf(viewerGui->getNode()) : 0;
    if (!locks || (inputNB < 0) || (inputNB >= locks->getLockableInputCount())) {
        return;
    }
    ViewerInputLockCommand* const command = new ViewerInputLockCommand(this, viewerGui, inputNB, selected);
    NodesGuiList touched { viewerGui, selected };
    if (const NodeGuiPtr replaced = command->replacedSource()) {
        touched.push_back(replaced);
    }
    pushUndoCommand(command, touched);
}

void
NodeGraph::unlockViewerInput(int inputNB)
{
    NodePtr viewerNode;
    if (CurveNetwork* const network = dynamic_cast<CurveNetwork*>(getGroup().get())) {
        viewerNode = network->getCurveViewerNode();
    } else if (ViewerTab* viewerTab = getViewerForInputKeys()) {
        viewerNode = viewerTab->getInternalNode()->getNode();
    }
    ViewerInputLocksI* const locks = viewerInputLocksOf(viewerNode);
    if (!locks || locks->getLockedInput(inputNB).empty()) {
        return;
    }
    const NodeGuiPtr viewerGui = std::dynamic_pointer_cast<NodeGui>(viewerNode->getNodeGui());
    if (!viewerGui) {
        return;
    }
    pushUndoCommand(new ViewerInputLockCommand(this, viewerGui, inputNB, NodeGuiPtr()),
                    NodesGuiList(1, viewerGui));
}

void
NodeGraph::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QGraphicsView::enterEvent(e);
}

void
NodeGraph::leaveEvent(QEvent* e)
{
    leaveEventBase();
    setHoverEdge(0);
    QGraphicsView::leaveEvent(e);
    // setFocus();
}

void
NodeGraph::wheelEventInternal(double delta,
                              const QPointF* viewPivot)
{
    double scaleFactor = pow( NATRON_WHEEL_ZOOM_PER_DELTA, delta);
    QTransform transfo = transform();
    double currentZoomFactor = transfo.mapRect( QRectF(0, 0, 1, 1) ).width();
    double newZoomfactor = currentZoomFactor * scaleFactor;

    if ( ( (newZoomfactor < 0.01) && (scaleFactor < 1.) ) || ( (newZoomfactor > 50) && (scaleFactor > 1.) ) ) {
        return;
    }

    _imp->_accumDelta += delta;
    if (std::abs(_imp->_accumDelta) > 60) {
        scaleFactor = pow(NATRON_WHEEL_ZOOM_PER_DELTA, _imp->_accumDelta);
        if (viewPivot) {
            const QPointF scenePivot = viewportTransform().inverted().map(*viewPivot);
            setTransformationAnchor(QGraphicsView::NoAnchor);
            scale(scaleFactor, scaleFactor);
            setTransformationAnchor(QGraphicsView::AnchorViewCenter);
            // The scene rect is fixed and huge, so this shift never runs into the scroll range.
            const QPointF drift = viewportTransform().map(scenePivot) - *viewPivot;
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + qRound(drift.x()));
            verticalScrollBar()->setValue(verticalScrollBar()->value() + qRound(drift.y()));
        } else {
            scale(scaleFactor, scaleFactor);
        }
        _imp->_accumDelta = 0;
        refreshDetailLevel();
        refreshOverlays();
    }
}

void
NodeGraph::wheelEvent(QWheelEvent* e)
{
    if (_imp->_connectorCycle.handleWheel(e)) {
        return;
    }
    if (e->angleDelta().x() != 0) {
        return;
    }
    const QPointF pivot = e->position();
    wheelEventInternal(e->angleDelta().y(), &pivot);
    _imp->_lastMousePos = QPoint(e->position().x(), e->position().y());
    dragPickedUpArrowToCursor();
    update();
}

void
NodeGraph::keyReleaseEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Control) {
        if (_imp->_bendPointsVisible) {
            _imp->setNodesBendPointsVisible(false);
        }
        if (!e->isAutoRepeat()) {
            setKissAiming(false);
            update();
        }
    }

    handleUnCaughtKeyUpEvent(e);
    QGraphicsView::keyReleaseEvent(e);
}

namespace {
// Links from nodes that stay to knobs of the nodes in the list; a node reading a node that goes
// away with it, or living inside a group that goes away, breaks nothing.
std::vector<BrokenLink>
collectBrokenLinks(const NodesGuiList& nodesToRemove)
{
    std::unordered_set<const EffectInstance*> effectsToRemove;
    std::unordered_set<const NodeGroup*> groupsToRemove;
    for (NodesGuiList::const_iterator it = nodesToRemove.begin(); it != nodesToRemove.end(); ++it) {
        EffectInstance* effect = (*it)->getNode()->getEffectInstance().get();
        effectsToRemove.insert(effect);
        if (const NodeGroup* grp = (*it)->getNode()->isEffectGroup()) {
            groupsToRemove.insert(grp);
        }
    }

    std::vector<BrokenLink> links;
    for (NodesGuiList::const_iterator it = nodesToRemove.begin(); it != nodesToRemove.end(); ++it) {
        const NodePtr master = (*it)->getNode();
        const KnobsVec& knobs = master->getKnobs();
        const std::string masterName = master->getFullyQualifiedName();
        for (U32 i = 0; i < knobs.size(); ++i) {
            KnobI::ListenerDimsMap listeners;
            knobs[i]->getListeners(listeners);
            for (KnobI::ListenerDimsMap::iterator it2 = listeners.begin(); it2 != listeners.end(); ++it2) {
                KnobIPtr listener = it2->first.lock();
                if (!listener) {
                    continue;
                }
                EffectInstance* isEffect = dynamic_cast<EffectInstance*>(listener->getHolder());
                if (!isEffect || effectsToRemove.count(isEffect)) {
                    continue;
                }
                const NodeCollectionPtr slaveGroup = isEffect->getNode()->getGroup();
                if (!slaveGroup || groupsToRemove.count(dynamic_cast<NodeGroup*>(slaveGroup.get()))) {
                    continue;
                }
                BrokenLink link;
                link.masterNode = masterName;
                link.masterKnob = knobs[i]->getName();
                link.slaveNode = isEffect->getNode()->getFullyQualifiedName();
                link.slaveKnob = listener->getName();
                links.push_back(link);
            }
        }
    }

    return links;
}

bool
confirmBrokenLinks(const NodesGuiList& nodesToRemove)
{
    const QString text = brokenLinksPrompt(collectBrokenLinks(nodesToRemove));
    if (text.isEmpty()) {
        return true;
    }

    return Dialogs::questionDialog(QCoreApplication::translate("NodeGraph", "Delete").toStdString(),
                                   text.toStdString(), false)
        != eStandardButtonNo;
}

bool
isUserDeletable(const NodeGuiPtr& node)
{
    return NetworkBuilder::isUserDeletable(node->getNode());
}
} // anonymous namespace

void
NodeGraph::removeNode(const NodeGuiPtr& node)
{
    if (!isUserDeletable(node)) {
        return;
    }
    NodesGuiList nodesToRemove;
    nodesToRemove.push_back(node);
    if (!confirmBrokenLinks(nodesToRemove)) {
        return;
    }

    node->setUserSelected(false);
    pushUndoCommand(new RemoveMultipleNodesCommand(this, nodesToRemove), nodesToRemove);
}

void
NodeGraph::deleteSelection()
{
    if ( !_imp->_selection.empty() ) {
        NodesGuiList nodesToRemove = _imp->_selection;
        std::unordered_set<NodeGui*> nodesToRemoveSet;
        for (NodesGuiList::const_iterator it = nodesToRemove.begin(); it != nodesToRemove.end(); ++it) {
            nodesToRemoveSet.insert(it->get());
        }

        ///For all backdrops also move all the nodes contained within it
        for (NodesGuiList::iterator it = nodesToRemove.begin(); it != nodesToRemove.end(); ++it) {
            NodesGuiList nodesWithinBD = getNodesWithinBackdrop(*it);
            for (NodesGuiList::iterator it2 = nodesWithinBD.begin(); it2 != nodesWithinBD.end(); ++it2) {
                if (nodesToRemoveSet.insert(it2->get()).second) {
                    nodesToRemove.push_back(*it2);
                }
            }
        }

        nodesToRemove.remove_if([](const NodeGuiPtr& node) {
            return !isUserDeletable(node);
        });
        if (nodesToRemove.empty() || !confirmBrokenLinks(nodesToRemove)) {
            return;
        }

        for (NodesGuiList::iterator it = nodesToRemove.begin(); it != nodesToRemove.end(); ++it) {
            (*it)->setUserSelected(false);
        }

        pushUndoCommand(new RemoveMultipleNodesCommand(this, nodesToRemove), nodesToRemove);
        for (IndexedNodeGuiList::iterator it = _imp->_selection.begin(); it != _imp->_selection.end();) {
            it = isUserDeletable(*it) ? _imp->_selection.erase(it) : std::next(it);
        }
    }
} // deleteSelection

void
NodeGraph::deselectNode(const NodeGuiPtr& n)
{
    {
        QMutexLocker k(&_imp->_nodesMutex);
        _imp->_selection.remove(n.get());
    }
    n->setUserSelected(false);
}

void
NodeGraph::selectNode(const NodeGuiPtr & n,
                      bool addToSelection)
{
    if ( !n->isVisible() ) {
        return;
    }
    bool alreadyInSelection = _imp->_selection.contains(n);

    assert(n);
    if (addToSelection && !alreadyInSelection) {
        _imp->_selection.push_back(n);
    } else if (!addToSelection) {
        clearSelection();
        _imp->_selection.push_back(n);
    }

    n->setUserSelected(true);

    NodePtr node = n->getNode();
    ViewerInstance* isViewer =  node ? node->isEffectViewer() : NULL;
    if (isViewer) {
        OpenGLViewerI* viewer = isViewer->getUiContext();
        const std::list<ViewerTab*> & viewerTabs = getGui()->getViewersList();
        for (std::list<ViewerTab*>::const_iterator it = viewerTabs.begin(); it != viewerTabs.end(); ++it) {
            if ( (*it)->getViewer() == viewer ) {
                setLastSelectedViewer( (*it) );
            }
        }
    }
}

void
NodeGraph::setLastSelectedViewer(ViewerTab* tab)
{
    _imp->lastSelectedViewer = tab;
}

ViewerTab*
NodeGraph::getLastSelectedViewer() const
{
    return _imp->lastSelectedViewer;
}

void
NodeGraph::setSelection(const NodesGuiList& nodes)
{
    clearSelection();
    for (NodesGuiList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        selectNode(*it, true);
    }
}

void
NodeGraph::clearSelection()
{
    _imp->beginNavigatorBatch();
    {
        QMutexLocker l(&_imp->_nodesMutex);
        for (NodesGuiList::iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
            (*it)->setUserSelected(false);
        }
    }

    _imp->_selection.clear();
    _imp->endNavigatorBatch();
}

void
NodeGraph::updateNavigator()
{
    if (areAllNodesVisible()) {
        _imp->_navigator->hide();

        return;
    }

    if (_imp->navigatorDeferredByDrag && (_imp->_evtState != eEventStateDraggingNode)) {
        _imp->endNavigatorDragDeferral();
    }
    if (_imp->navigatorContentDirty && !_imp->navigatorDeferredByDrag && !_imp->navigatorRenderTimer.isActive()) {
        // Render at once the first time so the navigator never appears empty; later changes are
        // coalesced so that a drag or a batch edit renders the scene once, not once per event.
        _imp->navigatorRenderTimer.start(_imp->navigatorContent.isNull() ? 0 : NATRON_NAVIGATOR_RENDER_DELAY_MS);
    }

    QRectF sceneR;
    double scaleFactor;
    QPointF offset;
    _imp->getNavigatorMapping(&sceneR, &scaleFactor, &offset);

    int navWidth = std::ceil(width() * NATRON_NAVIGATOR_BASE_WIDTH);
    int navHeight = std::ceil(height() * NATRON_NAVIGATOR_BASE_HEIGHT);
    QImage img(navWidth, navHeight, QImage::Format_ARGB32_Premultiplied);
    img.fill(QColor(71, 71, 71, 255));

    {
        QPainter painter(&img);
        QRectF renderArea(offset, QSizeF(std::floor(sceneR.width() * scaleFactor), std::floor(sceneR.height() * scaleFactor)));
        painter.setClipRect(renderArea);
        painter.translate(offset);
        painter.scale(scaleFactor, scaleFactor);
        painter.translate(-sceneR.topLeft());

        if (!_imp->navigatorContent.isNull()) {
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(_imp->navigatorContentRect, _imp->navigatorContent);
        }

        QRectF viewRect = visibleSceneRect();
        painter.resetTransform();
        QRectF viewRectNav(offset.x() + (viewRect.x() - sceneR.x()) * scaleFactor,
                           offset.y() + (viewRect.y() - sceneR.y()) * scaleFactor,
                           viewRect.width() * scaleFactor,
                           viewRect.height() * scaleFactor);
        painter.fillRect(viewRectNav, QColor(200, 200, 200, 100));

        QPen p;
        p.setWidth(2);
        p.setBrush(Qt::yellow);
        painter.setPen(p);
        viewRectNav.adjust(2, 2, -2, -2);
        painter.drawRect(viewRectNav);
    }

    _imp->_navigator->setPixmap(QPixmap::fromImage(img));
    _imp->_navigator->show();
} // updateNavigator

void
NodeGraph::invalidateNavigatorContent()
{
    _imp->invalidateNavigator(true);
}

void
NodeGraph::invalidateNavigatorImage()
{
    _imp->invalidateNavigator(false);
}

void
NodeGraphPrivate::invalidateNavigator(bool rebuildGrid)
{
    navigatorContentDirty = true;
    if (_evtState == eEventStateDraggingNode) {
        // Positions change on every move of the drag; growNodesBoundsForDrag() and the grid's
        // stale items keep up with them until the release ends the deferral. Only the thumbnail
        // waits: the splice, cut-line and hit tests query the grid during the drag.
        navigatorDeferredByDrag = true;
        if (rebuildGrid) {
            itemGridDirty = true;
            invalidateLowDetailLayers();
        }

        return;
    }
    if (rebuildGrid) {
        nodesBoundsDirty = true;
    }
    if (navigatorBatchDepth > 0) {
        navigatorBatchPending = true;
        navigatorDeferredRebuildsGrid = navigatorDeferredRebuildsGrid || rebuildGrid;

        return;
    }
    rebuildGrid = rebuildGrid || navigatorDeferredRebuildsGrid;
    navigatorDeferredRebuildsGrid = false;
    if (navigatorDeferredByDrag) {
        // The drag only grew the bounds, as endNavigatorDragDeferral() knows.
        navigatorDeferredByDrag = false;
        nodesBoundsDirty = true;
    }
    if (rebuildGrid) {
        itemGridDirty = true;
    }
    if (_publicInterface->isLoadingProjectNodes()) {
        // onProjectNodesRestored() invalidates once more.
        return;
    }
    _publicInterface->scheduleOverlayRefresh();
    if (!navigatorRenderTimer.isActive()) {
        navigatorRenderTimer.start(NATRON_NAVIGATOR_RENDER_DELAY_MS);
    }
    // The low-detail layers draw from the grid, so a rebuild can change what they show anywhere;
    // an item-by-item change repaints just the items it touches.
    if (rebuildGrid) {
        invalidateLowDetailLayers();
    }
}

void
NodeGraph::onNavigatorRenderTimerTimeout()
{
    if (_imp->navigatorDeferredByDrag && (_imp->_evtState != eEventStateDraggingNode)) {
        _imp->endNavigatorDragDeferral();
    }
    if (!_imp->navigatorContentDirty || _imp->navigatorDeferredByDrag || areAllNodesVisible()) {
        return;
    }
    _imp->renderNavigatorContent();
    refreshOverlays();
}

bool
NodeGraph::areAllNodesVisible()
{
    QRectF nodes = _imp->calcNodesBoundingRect();

    return nodes.isNull() || visibleSceneRect().contains(nodes);
}

NATRON_NAMESPACE_EXIT

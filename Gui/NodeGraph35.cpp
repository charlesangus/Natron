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
#include <cassert>
#include <cmath>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QFileSystemModel>
#include <QMenu>
#include <QStatusBar>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/FileSystemModel.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TemplateNode.h"
#include "Engine/TimeLine.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/BackdropGui.h"
#include "Gui/ConnectorLayout.h"
#include "Gui/Edge.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/LoopBlockOverlay.h"
#include "Gui/Menu.h"
#include "Gui/MergePicks.h"
#include "Gui/NodeGraphStacking.h"
#include "Gui/NodeGraphTextItem.h"
#include "Gui/NodeGui.h"
#include "Gui/PortNodeGui.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/VerticalNodeGui.h"

#include "Global/QtCompat.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_ENTER

// How long the status bar keeps the message of a refused hide.
static const int kHidePortRefusedTimeoutMs = 5000;

const NodesGuiList &
NodeGraph::getAllActiveNodes() const
{
    return _imp->_nodes;
}

bool
NodeGraph::setNodeRenderingIndicatorForced(const QString& scriptName,
                                           bool forced)
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        if (gui->getNode() && (QString::fromStdString(gui->getNode()->getScriptName()) == scriptName)) {
            gui->setRenderingIndicatorForced(forced);

            return true;
        }
    }

    return false;
}

QVariantList
NodeGraph::portPipeEnd(const QString& scriptName,
                       const QString& attribute) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        const NetworkPorts* network = networkPortsOf(node);
        if (!network) {
            return QVariantList();
        }
        const std::vector<std::string> ports = network->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), attribute.toStdString());
        Edge* edge = (it == ports.end()) ? NULL : gui->getInputArrow((int)(it - ports.begin()));
        if (!edge || !edge->isVisible() || edge->getPipePath().isEmpty()) {
            return QVariantList();
        }
        const QPointF end = edge->mapToScene(edge->getPipePath().currentPosition());

        return QVariantList() << end.x() << end.y();
    }

    return QVariantList();
}

QVariantList
NodeGraph::edgeGeometry(const QString& scriptName,
                        int inputNb) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        Edge* edge = (inputNb < 0) ? gui->getOutputArrow() : gui->getInputArrow(inputNb);
        if (!edge) {
            return QVariantList();
        }
        const QPointF bend = edge->mapToScene(edge->getBendPoint());
        QVariantList out;
        out << (edge->isPipe() ? 1 : 0) << (edge->isVisible() ? 1 : 0) << bend.x() << bend.y();
        QPainterPath path = edge->getPipePath();
        if (!edge->isPipe()) {
            path = QPainterPath(edge->line().p2());
            path.lineTo(edge->line().p1());
        }
        path = edge->mapToScene(path);
        for (int i = 0; i < path.elementCount(); ++i) {
            const QPainterPath::Element element = path.elementAt(i);
            out << (int)element.type << element.x << element.y;
        }

        return out;
    }

    return QVariantList();
}

QVariantList
NodeGraph::edgeLabelGeometry(const QString& scriptName,
                             int inputNb) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        Edge* edge = (inputNb < 0) ? NULL : gui->getInputArrow(inputNb);
        const NodeGraphSimpleTextItem* label = edge ? edge->getLabelItem() : NULL;
        if (!label) {
            return QVariantList();
        }
        const QLineF segment(edge->mapToScene(edge->getLabelSegment().p1()), edge->mapToScene(edge->getLabelSegment().p2()));
        const QRectF plate = label->plateRect();
        const QColor backdropColor = plate.isNull() ? QColor() : label->plateColor();
        QVariantList out;
        out << (label->isVisible() ? 1 : 0) << label->text()
            << (backdropColor.isValid() ? backdropColor.name() : QString()) << label->brush().color().name()
            << segment.x1() << segment.y1() << segment.x2() << segment.y2() << edge->pen().widthF() << (edge->hasSource() ? 0 : 1);
        const QPolygonF text = label->mapToScene(label->textRect());
        for (int i = 0; i < 4; ++i) {
            out << text[i].x() << text[i].y();
        }
        if (!plate.isNull()) {
            const QPolygonF platePolygon = label->mapToScene(plate);
            for (int i = 0; i < 4; ++i) {
                out << platePolygon[i].x() << platePolygon[i].y();
            }
        }

        return out;
    }

    return QVariantList();
}

QVariantList
NodeGraph::connectorAnchor(const QString& scriptName,
                           int inputNb) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        const ConnectorLayout* layout = gui->getConnectorLayout();
        if (!layout) {
            return QVariantList();
        }
        const ConnectorAnchor anchor = (inputNb < 0) ? layout->outputAnchor(std::string(), gui.get()) : layout->inputAnchor(inputNb, gui.get());
        const QPointF point = gui->mapToScene(anchor.point);

        return QVariantList() << point.x() << point.y() << anchor.tangent.x() << anchor.tangent.y();
    }

    return QVariantList();
}

QVariantList
NodeGraph::connectorColors(const QString& scriptName,
                           int inputNb) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        NodePtr node = gui->getNode();
        if (!node || (QString::fromStdString(node->getScriptName()) != scriptName)) {
            continue;
        }
        const VerticalNodeGui* vertical = dynamic_cast<const VerticalNodeGui*>(gui.get());
        const Edge* edge = gui->getInputArrow(inputNb);
        if (!vertical || !edge) {
            return QVariantList();
        }

        return QVariantList() << vertical->connectorColor(inputNb).name() << edge->getDrawnPen().color().name();
    }

    return QVariantList();
}

bool
NodeGraph::isNodeTemplateRingShown(const QString& scriptName) const
{
    for (const NodeGuiPtr& gui : _imp->_nodes) {
        if (gui->getNode() && (QString::fromStdString(gui->getNode()->getScriptName()) == scriptName)) {
            return gui->isTemplateRingShown();
        }
    }

    return false;
}

NodesGuiList
NodeGraph::getAllActiveNodes_mt_safe() const
{
    QMutexLocker l(&_imp->_nodesMutex);

    return _imp->_nodes;
}

void
NodeGraph::moveToTrash(NodeGui* node)
{
    assert(node);
    NodeGuiPtr deselected = _imp->_selection.remove(node);
    if (deselected) {
        deselected->setUserSelected(false);
    }

    {
        QMutexLocker l(&_imp->_nodesMutex);
        NodeGuiPtr removed = _imp->_nodes.remove(node);
        if (removed) {
            _imp->_nodesTrash.push_back(removed);
        }
    }
    noteNodeRemoved(node);
    scheduleLoopBlockRefresh(true);
}

void
NodeGraph::restoreFromTrash(NodeGui* node)
{
    assert(node);
    {
        QMutexLocker l(&_imp->_nodesMutex);
        NodeGuiPtr restored = _imp->_nodesTrash.remove(node);
        if (restored) {
            _imp->_nodes.push_back(restored);
        }
    }
    noteNodeAdded(node);
    scheduleLoopBlockRefresh(true);
}

// grabbed from QDirModelPrivate::size() in qtbase/src/widgets/itemviews/qdirmodel.cpp
static
QString
QDirModelPrivate_size(quint64 bytes)
{
    // According to the Si standard KB is 1000 bytes, KiB is 1024
    // but on windows sizes are calculated by dividing by 1024 so we do what they do.
    const quint64 kb = 1024;
    const quint64 mb = 1024 * kb;
    const quint64 gb = 1024 * mb;
    const quint64 tb = 1024 * gb;

    if (bytes >= tb) {
        return QFileSystemModel::tr("%1 TB").arg( QLocale().toString(qreal(bytes) / tb, 'f', 3) );
    }
    if (bytes >= gb) {
        return QFileSystemModel::tr("%1 GB").arg( QLocale().toString(qreal(bytes) / gb, 'f', 2) );
    }
    if (bytes >= mb) {
        return QFileSystemModel::tr("%1 MB").arg( QLocale().toString(qreal(bytes) / mb, 'f', 1) );
    }
    if (bytes >= kb) {
        return QFileSystemModel::tr("%1 KB").arg( QLocale().toString(bytes / kb) );
    }

    return QFileSystemModel::tr("%1 byte(s)").arg( QLocale().toString(bytes) );
}

void
NodeGraph::updateCacheSizeText()
{
    if ( !getGui() ) {
        return;
    }
    if ( getGui()->isGUIFrozen() ) {
        if ( _imp->_cacheSizeText->isVisible() ) {
            _imp->_cacheSizeText->hide();
        }

        return;
    } else {
        if ( !_imp->cacheSizeHidden && !_imp->_cacheSizeText->isVisible() ) {
            _imp->_cacheSizeText->show();
        } else if ( _imp->cacheSizeHidden && _imp->_cacheSizeText->isVisible() ) {
            _imp->_cacheSizeText->hide();

            return;
        }
    }

    QString oldText = _imp->_cacheSizeText->text();
    quint64 cacheSize = appPTR->getCachesTotalMemorySize();
    QString cacheSizeStr = QDirModelPrivate_size(cacheSize);
    quint64 diskSize = appPTR->getCachesTotalDiskSize();
    QString diskCacheSizeStr = QDirModelPrivate_size(diskSize);
    QString newText = tr("Memory cache: %1 / Disk cache: %2").arg(cacheSizeStr).arg(diskCacheSizeStr);
    if (newText != oldText) {
        _imp->_cacheSizeText->setText(newText);
    }
}

void
NodeGraph::scheduleNodeRenderStateRefresh(NodeGui* node)
{
    if (!node) {
        return;
    }
    _imp->renderStateDirty[node] = node->weak_from_this();
    if (!_imp->refreshRenderStateTimer.isActive()) {
        _imp->refreshRenderStateTimer.start(NATRON_NODES_RENDER_STATE_REFRESH_INTERVAL_MS);
    }
}

void
NodeGraph::onRefreshNodesRenderStateTimerTimeout()
{
    std::map<NodeGui*, NodeGuiWPtr> dirty;
    dirty.swap(_imp->renderStateDirty);
    for (std::map<NodeGui*, NodeGuiWPtr>::const_iterator it = dirty.begin(); it != dirty.end(); ++it) {
        NodeGuiPtr node = it->second.lock();
        if (node) {
            node->refreshRenderingIndicator();
        }
    }
}

void
NodeGraph::beginNodeStackingBatch()
{
    ++_imp->stackingBatchDepth;
}

void
NodeGraph::endNodeStackingBatch()
{
    assert(_imp->stackingBatchDepth > 0);
    if (--_imp->stackingBatchDepth > 0) {
        return;
    }
    std::vector<NodeGuiWPtr> pending;
    pending.swap(_imp->stackingPending);
    _imp->stackingPendingSet.clear();

    std::vector<NodeGuiPtr> alive;
    std::vector<NodeGui*> nodes;
    alive.reserve(pending.size());
    nodes.reserve(pending.size());
    for (std::vector<NodeGuiWPtr>::const_iterator it = pending.begin(); it != pending.end(); ++it) {
        NodeGuiPtr node = it->lock();
        if (node) {
            alive.push_back(node);
            nodes.push_back(node.get());
        }
    }
    raiseNodes(nodes);
}

void
NodeGraph::beginNodeRefreshBatch()
{
    ++_imp->refreshBatchDepth;
}

void
NodeGraph::endNodeRefreshBatch()
{
    assert(_imp->refreshBatchDepth > 0);
    if (--_imp->refreshBatchDepth > 0) {
        return;
    }
    std::vector<std::pair<NodeGuiWPtr, int>> pending;
    pending.swap(_imp->refreshPending);
    _imp->refreshPendingIndex.clear();
    // Names first: laying one out resizes its node, which moves the edges.
    const int passes[] = {
        eDeferredRefreshName,
        eDeferredRefreshEdgeLines | eDeferredRefreshDataKindPen | eDeferredRefreshDataKindPenForced
    };
    for (std::size_t p = 0; p < sizeof(passes) / sizeof(passes[0]); ++p) {
        for (std::vector<std::pair<NodeGuiWPtr, int>>::const_iterator it = pending.begin(); it != pending.end(); ++it) {
            const int refreshes = it->second & passes[p];
            if (!refreshes) {
                continue;
            }
            NodeGuiPtr node = it->first.lock();
            if (node) {
                node->runDeferredRefreshes(refreshes);
            }
        }
    }
}

bool
NodeGraph::deferNodeRefresh(NodeGui* node,
                            int refreshes)
{
    if ((_imp->refreshBatchDepth == 0) || !node) {
        return false;
    }
    std::unordered_map<NodeGui*, std::size_t>::iterator found = _imp->refreshPendingIndex.find(node);
    if (found != _imp->refreshPendingIndex.end()) {
        std::pair<NodeGuiWPtr, int>& entry = _imp->refreshPending[found->second];
        // A node created at the address of one deleted during the batch starts over.
        if (entry.first.lock().get() == node) {
            entry.second |= refreshes;
        } else {
            entry = std::make_pair(node->weak_from_this(), refreshes);
        }

        return true;
    }
    _imp->refreshPendingIndex.emplace(node, _imp->refreshPending.size());
    _imp->refreshPending.push_back(std::make_pair(node->weak_from_this(), refreshes));

    return true;
}

bool
NodeGraph::isLoadingProjectNodes() const
{
    Gui* gui = getGui();
    GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && project->isLoadingProjectInternal();
}

void
NodeGraph::onProjectNodesRestored()
{
    if (_imp->loadStackingBatchOpen) {
        _imp->loadStackingBatchOpen = false;
        endNodeStackingBatch();
    }
    // Expressions and links are restored after the node GUIs are created.
    for (NodesGuiList::const_iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
        (*it)->refreshFrameDependency();
    }
    invalidateNavigatorContent();
}

void
NodeGraph::registerFrameDependentNode(NodeGui* node)
{
    NodeGuiWPtr weak = node->weak_from_this();
    if (weak.expired()) {
        return;
    }
    NodeGuiWPtr& entry = _imp->frameDependentNodes[node];
    // A destroyed node's address can be reused by a new one.
    if (entry.lock().get() != node) {
        entry = weak;
    }
    if (!_imp->timelineConnected) {
        NodePtr internalNode = node->getNode();
        if (internalNode && internalNode->getApp()) {
            _imp->timelineConnected = true;
            QObject::connect(internalNode->getApp()->getTimeLine().get(), SIGNAL(frameChanged(SequenceTime, int)),
                             this, SLOT(onTimelineFrameChanged(SequenceTime, int)));
        }
    }
}

void
NodeGraph::onTimelineFrameChanged(SequenceTime time,
                                  int reason)
{
    std::vector<NodeGuiPtr> nodes;
    nodes.reserve(_imp->frameDependentNodes.size());
    for (std::unordered_map<NodeGui*, NodeGuiWPtr>::iterator it = _imp->frameDependentNodes.begin(); it != _imp->frameDependentNodes.end();) {
        NodeGuiPtr node = it->second.lock();
        if (node) {
            nodes.push_back(node);
            ++it;
        } else {
            it = _imp->frameDependentNodes.erase(it);
        }
    }
    for (std::vector<NodeGuiPtr>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->onTimelineTimeChanged(time, reason);
    }
}

bool
NodeGraph::deferNodeStacking(NodeGui* node)
{
    // Nodes restored by a project load are stacked once, when the load ends.
    if (!_imp->loadStackingBatchOpen && isLoadingProjectNodes()) {
        _imp->loadStackingBatchOpen = true;
        beginNodeStackingBatch();
    }
    if (_imp->stackingBatchDepth <= 0) {
        return false;
    }
    NodeGuiWPtr weak = node->weak_from_this();
    if (weak.expired()) {
        return false;
    }
    if (_imp->stackingPendingSet.insert(node).second) {
        _imp->stackingPending.push_back(weak);
    }

    return true;
}

void
NodeGraph::raiseNodes(const std::vector<NodeGui*>& nodes)
{
    // A node is drawn above another only where the two overlap, so raising a node above all the
    // others looks the same as raising it above just the ones it overlaps, and needs no search.
    std::vector<NodeGui*> raised;
    std::vector<std::uint64_t> serials;
    raised.reserve(nodes.size());
    serials.reserve(nodes.size());
    for (std::vector<NodeGui*>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it)->isVisible() && !dynamic_cast<BackdropGui*>(*it)) {
            raised.push_back(*it);
            serials.push_back((*it)->getStackingSerial());
        }
    }
    // Every move of a drag raises the dragged nodes again.
    if (NodeGraphStacking::areTopmost(serials, _imp->lastNodeStackSerial)) {
        return;
    }
    if (_imp->lastNodeStackSerial + raised.size() > NodeGraphStacking::kSerialLimit) {
        std::vector<NodeGui*> all;
        std::vector<std::uint64_t> allSerials;
        // Without _nodesMutex: some callers that move nodes already hold it, and the lists only
        // change on this thread.
        const IndexedNodeGuiList* lists[] = { &_imp->_nodes, &_imp->_nodesTrash };
        for (std::size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); ++i) {
            for (NodesGuiList::const_iterator it = lists[i]->begin(); it != lists[i]->end(); ++it) {
                all.push_back(it->get());
                allSerials.push_back((*it)->getStackingSerial());
            }
        }
        const std::vector<std::uint64_t> compacted = NodeGraphStacking::compacted(allSerials);
        _imp->lastNodeStackSerial = 0;
        for (std::size_t i = 0; i < all.size(); ++i) {
            all[i]->setStackingSerial(compacted[i]);
            _imp->lastNodeStackSerial = std::max(_imp->lastNodeStackSerial, compacted[i]);
        }
        if (_imp->lastNodeStackSerial + raised.size() > NodeGraphStacking::kSerialLimit) {
            // More raised nodes than the band can tell apart: start the order over.
            for (std::size_t i = 0; i < all.size(); ++i) {
                all[i]->setStackingSerial(0);
            }
            _imp->lastNodeStackSerial = 0;
        }
    }
    for (std::vector<NodeGui*>::const_iterator it = raised.begin(); it != raised.end(); ++it) {
        (*it)->setStackingSerial(++_imp->lastNodeStackSerial);
    }
} // raiseNodes

void
NodeGraph::toggleCacheInfo()
{
    _imp->cacheSizeHidden = !_imp->cacheSizeHidden;
    if (_imp->cacheSizeHidden) {
        _imp->_cacheSizeText->hide();
    } else {
        _imp->_cacheSizeText->show();
    }
}

void
NodeGraph::toggleKnobLinksVisible()
{
    _imp->_knobLinksVisible = !_imp->_knobLinksVisible;
    {
        QMutexLocker l(&_imp->_nodesMutex);
        // Each kind of line still follows its own preference while the switch is on.
        for (NodesGuiList::iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
            (*it)->refreshLinkLinesAppearance();
        }
        for (NodesGuiList::iterator it = _imp->_nodesTrash.begin(); it != _imp->_nodesTrash.end(); ++it) {
            (*it)->refreshLinkLinesAppearance();
        }
    }
}

void
NodeGraph::toggleAutoPreview()
{
    getGui()->getApp()->getProject()->toggleAutoPreview();
}

void
NodeGraph::forceRefreshAllPreviews()
{
    getGui()->forceRefreshAllPreviews();
}

void
NodeGraph::showMenu(const QPoint & pos)
{
    _imp->_menu->clear();

    QAction* createNode = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateNode,
                                                  kShortcutDescActionGraphCreateNode, _imp->_menu);
    _imp->_menu->addAction(createNode);

    PortNodeGui* portNode = isPortGraph() ? portNodeAt(mapToScene(mapFromGlobal(pos))) : NULL;
    NodeGuiPtr portNodePtr = portNode ? portNode->shared_from_this() : NodeGuiPtr();
    if (portNodePtr && portNodePtr->getNode() && dynamic_cast<NetworkNode*>(portNodePtr->getNode()->getEffectInstance().get())) {
        Menu* foldMenu = new Menu(tr("Port Fold"), _imp->_menu);
        foldMenu->menuAction()->setObjectName(QString::fromUtf8("portFold"));
        _imp->_menu->addAction(foldMenu->menuAction());
        const NetworkPortFold current = portNode->getPortFold();
        for (NetworkPortFold fold : { NetworkPortFold::All, NetworkPortFold::Connected, NetworkPortFold::Header }) {
            QAction* action = new QAction(PortNodeGui::portFoldLabel(fold), foldMenu);
            const QString name = PortNodeGui::portFoldName(fold);
            action->setObjectName(QString::fromUtf8("portFold") + name.left(1).toUpper() + name.mid(1));
            action->setCheckable(true);
            action->setChecked(fold == current);
            const NodeGuiWPtr target = portNodePtr;
            QObject::connect(action, &QAction::triggered, this, [target, fold]() {
                NodeGuiPtr gui = target.lock();
                if (gui && gui->getNode()) {
                    setNetworkPortFold(gui->getNode(), fold);
                }
            });
            foldMenu->addAction(action);
        }

        NetworkNode* network = dynamic_cast<NetworkNode*>(portNodePtr->getNode()->getEffectInstance().get());
        const NodeGuiWPtr target = portNodePtr;
        const int inputNb = portNode->inputAt(mapToScene(mapFromGlobal(pos)));
        const std::vector<std::string> shownPorts = network->getPorts();
        if ((inputNb >= 0) && (inputNb < (int)shownPorts.size()) && !shownPorts[inputNb].empty()) {
            const std::string attribute = shownPorts[inputNb];
            const NetworkAttribute* found = network->findAttribute(attribute);
            if (found && NetworkNode::canHidePort(*found)) {
                QAction* hide = new QAction(tr("Hide Port %1").arg(QString::fromUtf8(found->label.c_str())), _imp->_menu);
                hide->setObjectName(QString::fromUtf8("hidePort"));
                _imp->_menu->addAction(hide);
                QObject::connect(hide, &QAction::triggered, this, [this, target, attribute, inputNb]() {
                    NodeGuiPtr gui = target.lock();
                    NodePtr node = gui ? gui->getNode() : NodePtr();
                    if (!node) {
                        return;
                    }
                    if (node->getRealInput(inputNb)) {
                        getGui()->statusBar()->showMessage(tr("Cannot hide %1: it is connected. Disconnect it first.").arg(QString::fromUtf8(attribute.c_str())),
                                                           kHidePortRefusedTimeoutMs);

                        return;
                    }
                    hideNetworkPort(node, attribute);
                });
            }
        }
        const NetworkNodeLayout& layout = network->layout();
        std::vector<std::string> pages = layout.pages;
        for (const NetworkAttribute& attribute : layout.attributes) {
            if (std::find(pages.begin(), pages.end(), attribute.page) == pages.end()) {
                pages.push_back(attribute.page);
            }
        }
        std::vector<std::pair<std::string, std::vector<const NetworkAttribute*>>> hiddenByPage;
        for (const std::string& page : pages) {
            std::vector<const NetworkAttribute*> hidden;
            for (const NetworkAttribute& attribute : layout.attributes) {
                if ((attribute.page == page) && NetworkNode::canShowPort(attribute) && (std::find(shownPorts.begin(), shownPorts.end(), attribute.name) == shownPorts.end())) {
                    hidden.push_back(&attribute);
                }
            }
            if (!hidden.empty()) {
                hiddenByPage.push_back(std::make_pair(page, hidden));
            }
        }
        if (!hiddenByPage.empty()) {
            Menu* revealMenu = new Menu(tr("Show Port"), _imp->_menu);
            revealMenu->menuAction()->setObjectName(QString::fromUtf8("showPort"));
            _imp->_menu->addAction(revealMenu->menuAction());
            for (const auto& pageAttributes : hiddenByPage) {
                if (hiddenByPage.size() > 1) {
                    QAction* section = revealMenu->addSection(pageAttributes.first.empty() ? tr("Other") : QString::fromUtf8(pageAttributes.first.c_str()));
                    section->setObjectName(QString::fromUtf8("showPortPage_") + QString::fromUtf8(pageAttributes.first.c_str()));
                }
                for (const NetworkAttribute* attribute : pageAttributes.second) {
                    QAction* action = new QAction(QString::fromUtf8(attribute->label.c_str()), revealMenu);
                    action->setObjectName(QString::fromUtf8("showPort_") + QString::fromUtf8(attribute->name.c_str()));
                    const std::string name = attribute->name;
                    QObject::connect(action, &QAction::triggered, this, [target, name]() {
                        NodeGuiPtr gui = target.lock();
                        if (gui && gui->getNode()) {
                            showNetworkPort(gui->getNode(), name);
                        }
                    });
                    revealMenu->addAction(action);
                }
            }
        }
    }

    //QFont font(appFont,appFontSize);
    Menu* editMenu = new Menu(tr("Edit"), _imp->_menu);
    //editMenu->setFont(font);
    _imp->_menu->addAction( editMenu->menuAction() );

    QAction* copyAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCopy,
                                                 kShortcutDescActionGraphCopy, editMenu);
    QObject::connect( copyAction, SIGNAL(triggered()), this, SLOT(copySelectedNodes()) );
    editMenu->addAction(copyAction);

    QAction* cutAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCut,
                                                kShortcutDescActionGraphCut, editMenu);
    QObject::connect( cutAction, SIGNAL(triggered()), this, SLOT(cutSelectedNodes()) );
    editMenu->addAction(cutAction);


    QAction* pasteAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphPaste,
                                                  kShortcutDescActionGraphPaste, editMenu);
    pasteAction->setEnabled( !appPTR->isNodeClipBoardEmpty() );
    editMenu->addAction(pasteAction);

    QAction* deleteAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphRemoveNodes,
                                                   kShortcutDescActionGraphRemoveNodes, editMenu);
    QObject::connect( deleteAction, SIGNAL(triggered()), this, SLOT(deleteSelection()) );
    editMenu->addAction(deleteAction);

    QAction* renameAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphRenameNode,
                                                   kShortcutDescActionGraphRenameNode, editMenu);
    QObject::connect( renameAction, SIGNAL(triggered()), this, SLOT(renameNode()) );
    editMenu->addAction(renameAction);

    QAction* anchorAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphAnchor,
                                                   kShortcutDescActionGraphAnchor, editMenu);
    QObject::connect(anchorAction, SIGNAL(triggered()), this, SLOT(anchorShortcut()));
    editMenu->addAction(anchorAction);

    QAction* createAnchorAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchor,
                                                         kShortcutDescActionGraphCreateAnchor, editMenu);
    QObject::connect(createAnchorAction, SIGNAL(triggered()), this, SLOT(createAnchor()));
    editMenu->addAction(createAnchorAction);

    QAction* createAnchorLinkAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchorLink,
                                                             kShortcutDescActionGraphCreateAnchorLink, editMenu);
    QObject::connect(createAnchorLinkAction, SIGNAL(triggered()), this, SLOT(createAnchorLink()));
    editMenu->addAction(createAnchorLinkAction);

    QAction* createLocalLinkAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLocalLink,
                                                            kShortcutDescActionGraphCreateLocalLink, editMenu);
    QObject::connect(createLocalLinkAction, SIGNAL(triggered()), this, SLOT(createLocalLink()));
    editMenu->addAction(createLocalLinkAction);

    QAction* jumpToAnchorAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphJumpToAnchor,
                                                         kShortcutDescActionGraphJumpToAnchor, editMenu);
    QObject::connect(jumpToAnchorAction, SIGNAL(triggered()), this, SLOT(jumpToAnchor()));
    editMenu->addAction(jumpToAnchorAction);

    QAction* cycleAnchorLinksAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCycleAnchorLinks,
                                                             kShortcutDescActionGraphCycleAnchorLinks, editMenu);
    QObject::connect(cycleAnchorLinksAction, SIGNAL(triggered()), this, SLOT(cycleAnchorLinks()));
    editMenu->addAction(cycleAnchorLinksAction);

    QAction* findAnchorAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphFindAnchor,
                                                       kShortcutDescActionGraphFindAnchor, editMenu);
    editMenu->addAction(findAnchorAction);

    QAction* linkToAnchorAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphLinkToAnchor,
                                                         kShortcutDescActionGraphLinkToAnchor, editMenu);
    editMenu->addAction(linkToAnchorAction);

    const struct {
        const char* id;
        const char* description;
        const char* slot;
    } labelActions[] = {
        { kShortcutIDActionGraphLabelLarge, kShortcutDescActionGraphLabelLarge, SLOT(labelLarge()) },
        { kShortcutIDActionGraphLabelMedium, kShortcutDescActionGraphLabelMedium, SLOT(labelMedium()) },
        { kShortcutIDActionGraphLabelSmall, kShortcutDescActionGraphLabelSmall, SLOT(labelSmall()) },
        { kShortcutIDActionGraphAppendToLabel, kShortcutDescActionGraphAppendToLabel, SLOT(appendToLabel()) },
    };
    for (const auto& labelAction : labelActions) {
        QAction* action = new ActionWithShortcut(kShortcutGroupNodegraph, labelAction.id, labelAction.description, editMenu);
        QObject::connect(action, SIGNAL(triggered()), this, labelAction.slot);
        editMenu->addAction(action);
    }

    QAction* duplicateAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphDuplicate,
                                                      kShortcutDescActionGraphDuplicate, editMenu);
    editMenu->addAction(duplicateAction);

    QAction* createLinkedAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLinkedNode,
                                                         kShortcutDescActionGraphCreateLinkedNode, editMenu);
    editMenu->addAction(createLinkedAction);

    QAction* unlinkAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlinkNode,
                                                   kShortcutDescActionGraphUnlinkNode, editMenu);
    QObject::connect(unlinkAction, SIGNAL(triggered()), this, SLOT(unlinkSelectedNodes()));
    editMenu->addAction(unlinkAction);

    QAction* switchInputs = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphExtractNode,
                                                   kShortcutDescActionGraphExtractNode, editMenu);
    QObject::connect( switchInputs, SIGNAL(triggered()), this, SLOT(extractSelectedNode()) );
    editMenu->addAction(switchInputs);

    QAction* extractNode = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphSwitchInputs,
                                                  kShortcutDescActionGraphSwitchInputs, editMenu);
    QObject::connect( extractNode, SIGNAL(triggered()), this, SLOT(switchInputs1and2ForSelectedNodes()) );
    editMenu->addAction(extractNode);

    QAction* disableNodes = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphDisableNodes,
                                                   kShortcutDescActionGraphDisableNodes, editMenu);
    QObject::connect( disableNodes, SIGNAL(triggered()), this, SLOT(toggleSelectedNodesEnabled()) );
    editMenu->addAction(disableNodes);

    QAction* groupFromSel = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphMakeGroup,
                                                   kShortcutDescActionGraphMakeGroup, editMenu);
    QObject::connect( groupFromSel, SIGNAL(triggered()), this, SLOT(createGroupFromSelection()) );
    editMenu->addAction(groupFromSel);

    QAction* viewerProcessFromSel = new QAction(tr("Wrap Selection as Viewer Process"), editMenu);
    viewerProcessFromSel->setToolTip(tr("Groups the selected nodes and replaces the group's inputs with a ViewerProcessInput, so that "
                                        "the group can be picked as a viewer's Viewer Process."));
    QObject::connect(viewerProcessFromSel, SIGNAL(triggered()), this, SLOT(wrapSelectionAsViewerProcess()));
    editMenu->addAction(viewerProcessFromSel);

    QAction* expandGroup = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphExpandGroup,
                                                  kShortcutDescActionGraphExpandGroup, editMenu);
    QObject::connect( expandGroup, SIGNAL(triggered()), this, SLOT(expandSelectedGroups()) );
    editMenu->addAction(expandGroup);

    editMenu->setToolTipsVisible(true);
    QString makeINodeReason;
    QAction* makeINode = new QAction(tr("Make I-Node"), editMenu);
    makeINode->setEnabled(canMakeINodeFromSelection(&makeINodeReason));
    makeINode->setToolTip(makeINode->isEnabled()
                              ? tr("Replace the node by its I-variant, or wrap the selection in a Map Blend loop.")
                              : makeINodeReason);
    QObject::connect(makeINode, SIGNAL(triggered()), this, SLOT(makeINodeFromSelection()));
    editMenu->addAction(makeINode);

    QString makeBaseNodeReason;
    QAction* makeBaseNode = new QAction(tr("Make Base Node"), editMenu);
    makeBaseNode->setEnabled(canMakeBaseNodeFromSelection(&makeBaseNodeReason));
    makeBaseNode->setToolTip(makeBaseNode->isEnabled() ? tr("Replace the I-node by its base node.") : makeBaseNodeReason);
    QObject::connect(makeBaseNode, SIGNAL(triggered()), this, SLOT(makeBaseNodeFromSelection()));
    editMenu->addAction(makeBaseNode);

    QAction* findAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphFindNode,
                                                 kShortcutDescActionGraphFindNode, editMenu);
    editMenu->addAction(findAction);


    //QFont font(appFont,appFontSize);
    Menu* viewMenu = new Menu(tr("View"), _imp->_menu);
    //editMenu->setFont(font);
    _imp->_menu->addAction( viewMenu->menuAction() );

    QAction* displayCacheInfoAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphShowCacheSize,
                                                             kShortcutDescActionGraphShowCacheSize, viewMenu);
    displayCacheInfoAction->setCheckable(true);
    displayCacheInfoAction->setChecked( _imp->_cacheSizeText->isVisible() );
    QObject::connect( displayCacheInfoAction, SIGNAL(triggered()), this, SLOT(toggleCacheInfo()) );
    viewMenu->addAction(displayCacheInfoAction);

    const NodesGuiList& selectedNodes = getSelectedNodes();
    if ( !selectedNodes.empty() ) {
        QAction* turnOffPreviewAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphTogglePreview,
                                                               kShortcutDescActionGraphTogglePreview, viewMenu);
        turnOffPreviewAction->setCheckable(true);
        turnOffPreviewAction->setChecked(false);
        QObject::connect( turnOffPreviewAction, SIGNAL(triggered()), this, SLOT(togglePreviewsForSelectedNodes()) );
        viewMenu->addAction(turnOffPreviewAction);

        if (selectedNodes.size() == 1) {
            QAction* openNodePanelAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphOpenNodePanel,
                                                                  kShortcutDescActionGraphOpenNodePanel, viewMenu);
            openNodePanelAction->setCheckable(true);
            openNodePanelAction->setChecked(false);
            QObject::connect( openNodePanelAction, SIGNAL(triggered()), this, SLOT(showSelectedNodeSettingsPanel()) );
            viewMenu->addAction(openNodePanelAction);
        }
    }

    QAction* templateDisplay = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphTemplateDisplay,
                                                      kShortcutDescActionGraphTemplateDisplay, viewMenu);
    templateDisplay->setObjectName(QString::fromUtf8("templateDisplay"));
    templateDisplay->setCheckable(true);
    const bool templateEligible = (selectedNodes.size() == 1) && selectedNodes.front()->getNode()
        && selectedNodes.front()->getNode()->hasTemplateDisplayKnob();
    templateDisplay->setEnabled(templateEligible);
    templateDisplay->setChecked(templateEligible && selectedNodes.front()->getNode()->isTemplateDisplayEnabled());
    QObject::connect(templateDisplay, SIGNAL(triggered()), this, SLOT(toggleTemplateDisplayForSelection()));
    viewMenu->addAction(templateDisplay);

    QAction* hideInputs = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphHideInputs,
                                                 kShortcutDescActionGraphHideInputs, viewMenu);
    hideInputs->setCheckable(true);
    bool hideInputsVal = false;
    if ( !selectedNodes.empty() ) {
        hideInputsVal = selectedNodes.front()->getNode()->getHideInputsKnobValue();
    }
    hideInputs->setChecked(hideInputsVal);
    QObject::connect( hideInputs, SIGNAL(triggered()), this, SLOT(toggleHideInputs()) );
    viewMenu->addAction(hideInputs);

    QAction* knobLinks = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphShowLinkLines,
                                                kShortcutDescActionGraphShowLinkLines, viewMenu);
    knobLinks->setCheckable(true);
    knobLinks->setChecked( areKnobLinksVisible() );
    QObject::connect( knobLinks, SIGNAL(triggered()), this, SLOT(toggleKnobLinksVisible()) );
    viewMenu->addAction(knobLinks);

    QAction* gpuRegions = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphShowGpuRegions,
                                                 kShortcutDescActionGraphShowGpuRegions, viewMenu);
    gpuRegions->setCheckable(true);
    gpuRegions->setChecked(appPTR->getCurrentSettings()->isGpuRegionOverlayEnabled());
    QObject::connect(gpuRegions, SIGNAL(triggered()), this, SLOT(toggleGpuRegionOverlay()));
    viewMenu->addAction(gpuRegions);

    QAction* autoPreview = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoPreview,
                                                  kShortcutDescActionGraphToggleAutoPreview, viewMenu);
    autoPreview->setCheckable(true);
    autoPreview->setChecked( getGui()->getApp()->getProject()->isAutoPreviewEnabled() );
    QObject::connect( autoPreview, SIGNAL(triggered()), this, SLOT(toggleAutoPreview()) );
    QObject::connect( getGui()->getApp()->getProject().get(), SIGNAL(autoPreviewChanged(bool)), autoPreview, SLOT(setChecked(bool)) );
    viewMenu->addAction(autoPreview);

    QAction* autoTurbo = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoTurbo,
                                                kShortcutDescActionGraphToggleAutoTurbo, viewMenu);
    autoTurbo->setCheckable(true);
    autoTurbo->setChecked( appPTR->getCurrentSettings()->isAutoTurboEnabled() );
    QObject::connect( autoTurbo, SIGNAL(triggered()), this, SLOT(toggleAutoTurbo()) );
    viewMenu->addAction(autoTurbo);


    QAction* forceRefreshPreviews = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphForcePreview,
                                                           kShortcutDescActionGraphForcePreview, viewMenu);
    QObject::connect( forceRefreshPreviews, SIGNAL(triggered()), this, SLOT(forceRefreshAllPreviews()) );
    viewMenu->addAction(forceRefreshPreviews);

    QAction* frameAllNodes = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphFrameNodes,
                                                    kShortcutDescActionGraphFrameNodes, viewMenu);
    QObject::connect( frameAllNodes, SIGNAL(triggered()), this, SLOT(centerOnAllNodes()) );
    viewMenu->addAction(frameAllNodes);

    QAction* navigateBackAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateBack,
                                                         kShortcutDescActionGraphNavigateBack, viewMenu);
    QObject::connect(navigateBackAction, SIGNAL(triggered()), this, SLOT(navigateBack()));
    viewMenu->addAction(navigateBackAction);

    QAction* navigateForwardAction = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateForward,
                                                            kShortcutDescActionGraphNavigateForward, viewMenu);
    QObject::connect(navigateForwardAction, SIGNAL(triggered()), this, SLOT(navigateForward()));
    viewMenu->addAction(navigateForwardAction);

    viewMenu->addSeparator();
    QAction* nextConflict = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphNextMergeConflict,
                                                   kShortcutDescActionGraphNextMergeConflict, viewMenu);
    nextConflict->setObjectName(QString::fromUtf8("actionGraphNextMergeConflict"));
    QObject::connect(nextConflict, SIGNAL(triggered()), this, SLOT(goToNextMergeConflict()));
    viewMenu->addAction(nextConflict);
    QAction* previousConflict = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousMergeConflict,
                                                       kShortcutDescActionGraphPreviousMergeConflict, viewMenu);
    previousConflict->setObjectName(QString::fromUtf8("actionGraphPreviousMergeConflict"));
    QObject::connect(previousConflict, SIGNAL(triggered()), this, SLOT(goToPreviousMergeConflict()));
    viewMenu->addAction(previousConflict);
    // A comparison hides the conflicts until it is cleared.
    nextConflict->setEnabled(!getGui()->getGraphComparison());
    previousConflict->setEnabled(!getGui()->getGraphComparison());
    QAction* nextChange = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphNextComparisonChange,
                                                 kShortcutDescActionGraphNextComparisonChange, viewMenu);
    nextChange->setObjectName(QString::fromUtf8("actionGraphNextComparisonChange"));
    QObject::connect(nextChange, SIGNAL(triggered()), this, SLOT(goToNextComparisonChange()));
    viewMenu->addAction(nextChange);
    QAction* previousChange = new ActionWithShortcut(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousComparisonChange,
                                                     kShortcutDescActionGraphPreviousComparisonChange, viewMenu);
    previousChange->setObjectName(QString::fromUtf8("actionGraphPreviousComparisonChange"));
    QObject::connect(previousChange, SIGNAL(triggered()), this, SLOT(goToPreviousComparisonChange()));
    viewMenu->addAction(previousChange);

    // The actions on one template apply when the selected nodes that belong to a template, as its
    // hull counts them, all belong to the same one. Add to Template takes the selected nodes that
    // belong to no template, Remove from Template the selected members, each out of its own.
    const ProjectPtr project = getGui()->getApp()->getProject();
    NodesList graphNodes;
    {
        const NodesGuiList& all = getAllActiveNodes();
        for (NodesGuiList::const_iterator it = all.begin(); it != all.end(); ++it) {
            if (NodePtr node = (*it)->getNode()) {
                graphNodes.push_back(node);
            }
        }
    }
    const LoopBlockOverlay::TemplateHulls hulls = LoopBlockOverlay::templateHulls(graphNodes, project);
    std::string templateKey;
    std::set<std::string> candidates;
    bool anyMember = false;
    NodesList toAdd;
    std::map<std::string, NodesList> toRemove;
    for (const NodeGuiPtr& gui : selectedNodes) {
        const NodePtr node = gui->getNode();
        if (!node) {
            continue;
        }
        const bool isTemplate = dynamic_cast<TemplateNode*>(node->getEffectInstance().get()) != 0;
        const std::set<std::string> keys = LoopBlockOverlay::templatesOf(node, hulls);
        if (keys.empty()) {
            if (!isTemplate) {
                toAdd.push_back(node);
            }
            continue;
        }
        if (!anyMember) {
            candidates = keys;
            anyMember = true;
        } else {
            std::set<std::string> common;
            std::set_intersection(candidates.begin(), candidates.end(), keys.begin(), keys.end(), std::inserter(common, common.end()));
            candidates.swap(common);
        }
        if (!isTemplate) {
            for (const std::string& key : keys) {
                if (project->hasTemplateImport(key)) {
                    toRemove[key].push_back(node);
                }
            }
        }
    }
    if ((candidates.size() == 1) && project->hasTemplateImport(*candidates.begin())) {
        templateKey = *candidates.begin();
    }
    const std::list<Serialization::TemplateImportSerialization> imports = project->getTemplateImports();
    // With one template in view there is no doubt which one to add to.
    std::string addKey = templateKey;
    if (addKey.empty() && (imports.size() == 1)) {
        addKey = imports.front().key;
    }

    QAction* updateToLatestAction = 0;
    QAction* updateFromFileAction = 0;
    QAction* compareWithTemplateBaseAction = 0;
    QAction* addToTemplateAction = 0;
    QAction* removeFromTemplateAction = 0;
    QMenu* updateToVersionMenu = 0;
    QMenu* addToTemplateMenu = 0;
    if (!templateKey.empty()) {
        _imp->_menu->addSeparator();
        updateToLatestAction = _imp->_menu->addAction(tr("Update to Latest"));
        updateToLatestAction->setObjectName(QString::fromUtf8("actionGraphUpdateToLatest"));
        updateToVersionMenu = _imp->_menu->addMenu(tr("Update to Version"));
        updateToVersionMenu->setObjectName(QString::fromUtf8("menuGraphUpdateToVersion"));
        updateFromFileAction = _imp->_menu->addAction(tr("Update from File..."));
        updateFromFileAction->setObjectName(QString::fromUtf8("actionGraphUpdateFromFile"));
        compareWithTemplateBaseAction = _imp->_menu->addAction(tr("Compare with Base"));
        compareWithTemplateBaseAction->setObjectName(QString::fromUtf8("actionGraphCompareWithTemplateBase"));

        TemplateNode* templateEffect = 0;
        if (NodePtr templateNode = project->findTemplateNode(templateKey)) {
            templateEffect = dynamic_cast<TemplateNode*>(templateNode->getEffectInstance().get());
        }
        const bool scanned = templateEffect && templateEffect->hasScannedVersions();
        const std::vector<ProjectMerge::TemplateVersion> versions = scanned ? templateEffect->getPublishedVersions() : std::vector<ProjectMerge::TemplateVersion>();
        for (const ProjectMerge::TemplateVersion& version : versions) {
            QAction* action = updateToVersionMenu->addAction(TemplateNode::versionLabel(version));
            action->setObjectName(QString::fromUtf8("actionGraphUpdateToVersion%1").arg(version.version));
            action->setData(version.path);
            action->setToolTip(version.path);
        }
        if (versions.empty()) {
            QAction* none = updateToVersionMenu->addAction(scanned ? tr("No published version") : tr("Versions not listed yet: press Refresh on the Template node"));
            none->setEnabled(false);
        }
    }
    if (!imports.empty() && !toAdd.empty()) {
        if (templateKey.empty()) {
            _imp->_menu->addSeparator();
        }
        if (!addKey.empty()) {
            addToTemplateAction = _imp->_menu->addAction(tr("Add to Template"));
            addToTemplateAction->setObjectName(QString::fromUtf8("actionGraphAddToTemplate"));
        } else {
            addToTemplateMenu = _imp->_menu->addMenu(tr("Add to Template"));
            addToTemplateMenu->setObjectName(QString::fromUtf8("menuGraphAddToTemplate"));
            for (const Serialization::TemplateImportSerialization& entry : imports) {
                const QString name = entry.name.empty() ? QString::fromStdString(entry.key) : QString::fromStdString(entry.name);
                QAction* action = addToTemplateMenu->addAction(tr("%1 (%2)").arg(name).arg(QString::fromStdString(entry.key)));
                action->setObjectName(QString::fromUtf8("actionGraphAddToTemplate:") + QString::fromStdString(entry.key));
                action->setData(QString::fromStdString(entry.key));
            }
        }
    }
    if (!toRemove.empty()) {
        if (templateKey.empty() && !addToTemplateAction && !addToTemplateMenu) {
            _imp->_menu->addSeparator();
        }
        removeFromTemplateAction = _imp->_menu->addAction(tr("Remove from Template"));
        removeFromTemplateAction->setObjectName(QString::fromUtf8("actionGraphRemoveFromTemplate"));
    }

    MergePicks::addMenuActions(_imp->_menu, this);

    QAction* clearComparisonAction = 0;
    if (getGui()->getGraphComparison()) {
        _imp->_menu->addSeparator();
        clearComparisonAction = _imp->_menu->addAction(tr("Clear Comparison"));
        clearComparisonAction->setObjectName(QString::fromUtf8("actionGraphClearComparison"));
    }

    _imp->_menu->addSeparator();

    QMenu* nodesMenu = appPTR->getNodesMenu();
    if (nodesMenu) {
        _imp->_menu->addActions(nodesMenu->actions());
    }
    appPTR->setNodesMenuTarget(getGui(), _imp->_menu);

    QAction* ret = _imp->_menu->exec(pos);
    if (!ret) {
        return;
    }
    if (ret == updateToLatestAction) {
        getGui()->updateTemplateToLatest(templateKey);
    } else if (ret == updateFromFileAction) {
        getGui()->updateTemplateFromFile(templateKey);
    } else if (ret == compareWithTemplateBaseAction) {
        getGui()->compareWithTemplateBase(templateKey);
    } else if (updateToVersionMenu && (ret->parent() == updateToVersionMenu)) {
        getGui()->updateTemplateFromPath(templateKey, ret->data().toString());
    } else if (ret == addToTemplateAction) {
        getGui()->addToTemplate(addKey, toAdd);
    } else if (addToTemplateMenu && (ret->parent() == addToTemplateMenu)) {
        getGui()->addToTemplate(ret->data().toString().toStdString(), toAdd);
    } else if (ret == removeFromTemplateAction) {
        getGui()->removeFromTemplates(toRemove);
    } else if (ret == clearComparisonAction) {
        getGui()->clearGraphComparison();
    } else if (ret == findAction) {
        popFindDialog();
    } else if (ret == createNode) {
        popCreateNodeDialog();
    } else if (ret == findAnchorAction) {
        popAnchorMenu(true, pos);
    } else if (ret == linkToAnchorAction) {
        popAnchorMenu(false, pos);
    } else if (ret == duplicateAction) {
        // Duplicate at mouse click position:
        QPointF scenePos = mapToScene( mapFromGlobal(pos) );
        duplicateSelectedNodes(scenePos);
    } else if (ret == createLinkedAction) {
        // Create the Linked Nodes at mouse click position:
        QPointF scenePos = mapToScene( mapFromGlobal(pos) );
        createLinkedNodes(scenePos);
    } else if (ret == pasteAction) {
        // Paste at mouse click position:
        QPointF scenePos = mapToScene( mapFromGlobal(pos) );
        pasteNodeClipBoards(scenePos);
    }
} // NodeGraph::showMenu

NATRON_NAMESPACE_EXIT

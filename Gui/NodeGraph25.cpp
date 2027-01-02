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

#include <deque>
#include <set>
#include <stdexcept>
#include <vector>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPolygonF>
#include <QToolTip>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/CreateNodeArgs.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Edge.h"
#include "Gui/FloatingWidget.h"
#include <algorithm>

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // isKeyBind
#include "Gui/GuiMacros.h"
#include "Gui/NodeCreationTrace.h"
#include "Gui/NodeGraphLowDetailLayer.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/TabWidget.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

#include "Global/QtCompat.h"

NATRON_NAMESPACE_ENTER

static bool
ensureSettingsPanel(NodeGui* node)
{
    node->ensurePanelCreatedFloating();

    return node->getSettingPanel() != nullptr;
}

// Horizontal extent the node would have at its default width, centred on the node and scaled by the zoom.
QRect
NodeGraph::globalDefaultWidthRect(const NodeGui* node, const QPoint& globalPos) const
{
    if (!node || globalPos.isNull()) {
        return QRect();
    }
    double x, y;
    node->getPosition(&x, &y);
    const QSize size = node->getSize();
    const double centerX = x + size.width() / 2.;
    const double halfWidth = node->getDefaultWidth() / 2.;
    const int left = mapFromScene(QPointF(centerX - halfWidth, y)).x();
    const int right = mapFromScene(QPointF(centerX + halfWidth, y)).x();
    const int top = mapFromScene(QPointF(centerX, y)).y();
    const QPoint globalLeft = viewport()->mapToGlobal(QPoint(left, top));
    const QPoint globalRight = viewport()->mapToGlobal(QPoint(right, top));

    return QRect(globalLeft, QSize(std::max(1, globalRight.x() - globalLeft.x()), 1));
}

void
NodeGraph::showNodePanel(bool casIsCtrl, bool casIsShift, NodeGui* nearbyNode, const QPoint& globalPos)
{
    if (!nearbyNode) {
        return;
    }
    bool wasShowing = false;
    if (DockablePanel* prior = nearbyNode->getSettingPanel()) {
        FloatingWidget* w = prior->getFloatingWindow();
        wasShowing = w && w->isVisible() && !w->isMinimized();
    }
    if ( casIsCtrl ) {
        nearbyNode->ensurePanelCreated();
        if ( nearbyNode->getSettingPanel() ) {
            nearbyNode->getSettingPanel()->floatPanel();
        }
    } else if (getGui()->getPropertiesPaneState() == Gui::eNotInLayout && ensureSettingsPanel(nearbyNode)) {
        getGui()->showPanelFloating(nearbyNode->getSettingPanel(), globalPos, !wasShowing,
                                    globalDefaultWidthRect(nearbyNode, globalPos));
    } else {
        nearbyNode->setVisibleSettingsPanel(true);
        if ( nearbyNode->getSettingPanel() ) {
            getGui()->putSettingsPanelFirst( nearbyNode->getSettingPanel() );
            if (getGui()->getPropertiesPaneState() == Gui::eHiddenTab) {
                getGui()->revealPropertiesPane();
            }
        } else {
            ViewerInstance* isViewer = nearbyNode->getNode()->isEffectViewer();
            if (isViewer) {
                ViewerGL* viewer = dynamic_cast<ViewerGL*>( isViewer->getUiContext() );
                assert(viewer);
                if (viewer) {
                    ViewerTab* tab = viewer->getViewerTab();
                    assert(tab);

                    TabWidget* foundTab = 0;
                    QWidget* parent = 0;
                    if (tab) {
                        parent = tab->parentWidget();
                    }
                    while (parent) {
                        foundTab = dynamic_cast<TabWidget*>(parent);
                        if (foundTab) {
                            break;
                        }
                        parent = parent->parentWidget();
                    }
                    if (foundTab) {
                        foundTab->setCurrentWidget(tab);
                    } else {
                        //try to find a floating window
                        FloatingWidget* floating = 0;
                        if (tab) {
                            parent = tab->parentWidget();
                        }
                        while (parent) {
                            floating = dynamic_cast<FloatingWidget*>(parent);
                            if (floating) {
                                break;
                            }
                            parent = parent->parentWidget();
                        }
                        if (floating) {
                            floating->activateWindow();
                        }
                    }
                } // if (viewer)
            }
        }
    }
    if ( !nearbyNode->wasBeginEditCalled() ) {
        nearbyNode->beginEditKnobs();
    }

    if ( casIsShift ) {
        NodeGroup* isGrp = nearbyNode->getNode()->isEffectGroup();
        if ( isGrp && isGrp->isSubGraphUserVisible() ) {
            NodeGraphI* graph_i = isGrp->getNodeGraph();
            assert(graph_i);
            NodeGraph* graph = dynamic_cast<NodeGraph*>(graph_i);
            if (graph) {
                TabWidget* isParentTab = dynamic_cast<TabWidget*>( graph->parentWidget() );
                if (isParentTab) {
                    isParentTab->setCurrentWidget(graph);
                } else {
                    NodeGraph* lastSelectedGraph = getGui()->getLastSelectedGraph();
                    ///We're in the double click event, it should've entered the focus in event beforehand!
                    assert(lastSelectedGraph == this);

                    isParentTab = dynamic_cast<TabWidget*>( lastSelectedGraph->parentWidget() );
                    assert(isParentTab);
                    if (isParentTab) {
                        isParentTab->appendTab(graph, graph);
                    }
                }
                QTimer::singleShot( 25, graph, SLOT(centerOnAllNodes()) );
            }
        }
    }

    getGui()->getApp()->redrawAllViewers();
}

void
NodeGraph::mouseDoubleClickEvent(QMouseEvent* e)
{
    // The second press of a double click arrives here instead of in mousePressEvent, so a held
    // arrow must get it too.
    if (hasPickedUpArrow() && handlePickUpPress(e)) {
        _imp->_evtState = eEventStateNone;

        return;
    }

    // Two quick clicks on a fold button or group row are two steps, not a request for the panel.
    if (handlePortNodeClick(e)) {
        _imp->_evtState = eEventStateNone;
        e->accept();

        return;
    }

    NodeGui* nearbyNode;
    Edge* nearbyEdge;
    NearbyItemEnum nearbyItemCode = hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge);

    if (nearbyItemCode == eNearbyItemNode || nearbyItemCode == eNearbyItemBackdropFrame) {
        showNodePanel(modCASIsControl(e), modCASIsShift(e), nearbyNode, e->globalPos());
    }
} // NodeGraph::mouseDoubleClickEvent

// Asked at key time rather than tracked through enter and leave events: a pointer grab, a popup
// or another top-level window under the pointer can swallow the enter that a flag would wait for.
bool
NodeGraph::isNodeCreationShortcutTarget() const
{
    if (hasFocus()) {
        return true;
    }

    const QWidget* vp = viewport();

    return vp && vp->isVisible() && vp->rect().contains(vp->mapFromGlobal(QCursor::pos()));
}

bool
NodeGraph::event(QEvent* e)
{
    if ( !getGui() ) {
        return false;
    }
    if (e->type() == QEvent::ShortcutOverride) {
        QKeyEvent* cycleKey = static_cast<QKeyEvent*>(e);
        if (_imp->_connectorCycle.takesShortcut(cycleKey)) {
            cycleKey->accept();

            return true;
        }
        // A create-node key rebound to one a global action also uses (F2 opens render
        // statistics) must reach the KeyPress below instead of triggering that action.
        QKeyEvent* ke = static_cast<QKeyEvent*>(e);
        if (isNodeCreationShortcutTarget() && isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateNode, ke->modifiers(), (Qt::Key)ke->key())) {
            ke->accept();

            return true;
        }
    } else if (e->type() == QEvent::KeyPress) {
        QKeyEvent* ke = dynamic_cast<QKeyEvent*>(e);
        assert(ke);
        if (ke && isNodeCreationShortcutTarget() && isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateNode, ke->modifiers(), (Qt::Key)ke->key())) {
            popCreateNodeDialog();
            takeClickFocus();
            ke->accept();

            return true;
        }
    }

    return QGraphicsView::event(e);
}

bool
NodeGraph::viewportEvent(QEvent* e)
{
    if (e->type() == QEvent::ToolTip) {
        // A node's badges share one item: give it the tooltip of the badge under the cursor
        // before the scene looks for the topmost item with a tooltip there.
        QHelpEvent* he = static_cast<QHelpEvent*>(e);
        QRect pointRect(he->pos(), QSize(1, 1));
        std::vector<QGraphicsItem*> hits;
        getGraphItemsMeetingViewportRect(pointRect, false, &hits);
        if (!hits.empty()) {
            QPolygonF polygonScene = mapToScene(pointRect);
            QPainterPath pathScene;
            pathScene.addPolygon(polygonScene);
            pathScene.closeSubpath();
            for (std::vector<QGraphicsItem*>::iterator it = hits.begin(); it != hits.end(); ++it) {
                if ((*it)->type() == NodeGuiDecorations::Type) {
                    static_cast<NodeGuiDecorations*>(*it)->refreshToolTipAt((*it)->mapFromScene(pathScene));
                }
            }
        }
        if (isLowDetail()) {
            // The scene looks only at items it can see, and the nodes are faded out at this level,
            // so the topmost item with a tooltip in a faded subtree is found here. A node's children
            // all stack above it.
            QGraphicsItem* best = NULL;
            qreal bestTopZ = 0.;
            bool bestIsChild = false;
            qreal bestZ = 0.;
            for (std::vector<QGraphicsItem*>::iterator it = hits.begin(); it != hits.end(); ++it) {
                QGraphicsItem* item = *it;
                if (item->toolTip().isEmpty()) {
                    continue;
                }
                QGraphicsItem* top = item;
                while (top->parentItem() && !_imp->isInGraph(top)) {
                    top = top->parentItem();
                }
                if (!NodeGraphLowDetailLayer::isFaded(top)) {
                    continue;
                }
                const bool isChild = (item != top);
                const qreal topZ = top->zValue();
                const qreal z = item->zValue();
                if (!best || (topZ > bestTopZ) || ((topZ == bestTopZ) && ((isChild && !bestIsChild) || ((isChild == bestIsChild) && (z > bestZ))))) {
                    best = item;
                    bestTopZ = topZ;
                    bestIsChild = isChild;
                    bestZ = z;
                }
            }
            if (best) {
                QToolTip::showText(he->globalPos(), best->toolTip(), viewport());

                return true;
            }
        }
    }

    return QGraphicsView::viewportEvent(e);
}

void
NodeGraph::popCreateNodeDialog()
{
    // The create-node key never reaches keyPressEvent, where any other key ends the cycle.
    _imp->_connectorCycle.end(true);
    TabMenuBridge::launch(this);
}

namespace {
// The nodes menu action with the given object name, searched through the submenus.
QAction*
findNodesMenuAction(QMenu* menu,
                    const QString& objectName)
{
    const QList<QAction*> actions = menu->actions();

    for (int i = 0; i < actions.size(); ++i) {
        if (actions[i]->objectName() == objectName) {
            return actions[i];
        }
        if (actions[i]->menu()) {
            QAction* found = findNodesMenuAction(actions[i]->menu(), objectName);
            if (found) {
                return found;
            }
        }
    }

    return 0;
}

// Triggers the Merge menu action bound to the key event, if any. The key is matched as the
// physical key, as the viewer's number keys are, because Shift turns Qt's ';' and '\'' into
// Key_Colon and Key_QuoteDbl. The Qt key is matched too, so a key a user rebinds to still works.
// The action runs with a creation context on graph at the cursor, as the tab menu runs it.
bool
triggerMergeShortcut(NodeGraph* graph,
                     const QKeyEvent* e)
{
    static const struct {
        const char* shortcutID;
    } ids[] = {
        { kShortcutIDActionMergeMask },
        { kShortcutIDActionMergeStencil },
        { kShortcutIDActionMergeMaskAllLayers },
        { kShortcutIDActionMergeStencilAllLayers }
    };
    // X11 and evdev scan codes of the ';' and '\'' keys, as used by Gui::handleNativeKeys().
    Qt::Key physicalKey = (Qt::Key)e->key();
    if (e->nativeScanCode() == 47) {
        physicalKey = Qt::Key_Semicolon;
    } else if (e->nativeScanCode() == 48) {
        physicalKey = Qt::Key_Apostrophe;
    }
    for (std::size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        if (!isKeybind(kShortcutGroupNodes, ids[i].shortcutID, e->modifiers(), physicalKey) && !isKeybind(kShortcutGroupNodes, ids[i].shortcutID, e->modifiers(), e->key())) {
            continue;
        }
        QMenu* menu = appPTR->getNodesMenu();
        QAction* action = menu ? findNodesMenuAction(menu, QString::fromUtf8(ids[i].shortcutID)) : 0;
        if (action) {
            TabMenuBridge::triggerActionInGraph(action, graph, graph->mapToScene(graph->mapFromGlobal(QCursor::pos())));
            return true;
        }
    }

    return false;
}
} // anonymous namespace

namespace {

const char* const kViewerInputAKeys[] = {
    kShortcutIDActionConnectViewerToInput1,
    kShortcutIDActionConnectViewerToInput2,
    kShortcutIDActionConnectViewerToInput3,
    kShortcutIDActionConnectViewerToInput4,
    kShortcutIDActionConnectViewerToInput5,
    kShortcutIDActionConnectViewerToInput6,
    kShortcutIDActionConnectViewerToInput7,
    kShortcutIDActionConnectViewerToInput8,
    kShortcutIDActionConnectViewerToInput9,
    kShortcutIDActionConnectViewerToInput10
};

const char* const kViewerInputBKeys[] = {
    kShortcutIDActionConnectViewerBToInput1,
    kShortcutIDActionConnectViewerBToInput2,
    kShortcutIDActionConnectViewerBToInput3,
    kShortcutIDActionConnectViewerBToInput4,
    kShortcutIDActionConnectViewerBToInput5,
    kShortcutIDActionConnectViewerBToInput6,
    kShortcutIDActionConnectViewerBToInput7,
    kShortcutIDActionConnectViewerBToInput8,
    kShortcutIDActionConnectViewerBToInput9,
    kShortcutIDActionConnectViewerBToInput10
};

const char* const kViewerInputLockKeys[] = {
    kShortcutIDActionGraphLockViewerInput1,
    kShortcutIDActionGraphLockViewerInput2,
    kShortcutIDActionGraphLockViewerInput3,
    kShortcutIDActionGraphLockViewerInput4,
    kShortcutIDActionGraphLockViewerInput5,
    kShortcutIDActionGraphLockViewerInput6,
    kShortcutIDActionGraphLockViewerInput7,
    kShortcutIDActionGraphLockViewerInput8,
    kShortcutIDActionGraphLockViewerInput9,
    kShortcutIDActionGraphLockViewerInput10
};

const char* const kViewerInputUnlockKeys[] = {
    kShortcutIDActionGraphUnlockViewerInput1,
    kShortcutIDActionGraphUnlockViewerInput2,
    kShortcutIDActionGraphUnlockViewerInput3,
    kShortcutIDActionGraphUnlockViewerInput4,
    kShortcutIDActionGraphUnlockViewerInput5,
    kShortcutIDActionGraphUnlockViewerInput6,
    kShortcutIDActionGraphUnlockViewerInput7,
    kShortcutIDActionGraphUnlockViewerInput8,
    kShortcutIDActionGraphUnlockViewerInput9,
    kShortcutIDActionGraphUnlockViewerInput10
};

int
viewerInputForKey(const char* group,
                  const char* const (&ids)[10],
                  Qt::KeyboardModifiers modifiers,
                  Qt::Key key)
{
    for (int i = 0; i < 10; ++i) {
        if (isKeybind(group, ids[i], modifiers, key)) {
            return i;
        }
    }

    return -1;
}
} // anonymous namespace

void
NodeGraph::keyPressEvent(QKeyEvent* e)
{
    const bool groupEdited = isGroupEdited();

    Qt::KeyboardModifiers modifiers = e->modifiers();
    Qt::Key key = (Qt::Key)e->key();

    // Escape first cancels a gesture; only an idle one clears the comparison, which a locked
    // group's graph shows too.
    if ((key == Qt::Key_Escape) && (_imp->_evtState == eEventStateNone) && getGui() && getGui()->getGraphComparison()) {
        getGui()->clearGraphComparison();
    }

    if (!groupEdited) {
        return;
    }

    if (_imp->_connectorCycle.handleKey(e)) {
        e->accept();

        return;
    }

    // Shift or Alt can turn a digit into another symbol, depending on the keyboard layout.
    const Qt::Key digitKey = (Qt::Key)Gui::handleNativeKeys(e->key(), e->nativeScanCode(), e->nativeVirtualKey());
    int viewerInput = -1;
    bool accept = true;

    if (key == Qt::Key_Escape) {
        if (_imp->_evtState == eEventStateCutting) {
            clearCutLine();
            _imp->_evtState = eEventStateNone;
            update();
        }
        cancelSplice();
        rollBackKisses();
        _imp->_kissCancelled = true;
        cancelNodeDrag();
        dropPickedUpArrow();
    }

    if ((key == Qt::Key_Control) && !e->isAutoRepeat() && (_imp->_evtState == eEventStateDraggingNode)) {
        setKissAiming(true);
        update();
    }

    if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRemoveNodes, modifiers, key) ) {
        deleteSelection();
    } else if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphForcePreview, modifiers, key) ) {
        forceRefreshAllPreviews();
    } else if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCopy, modifiers, key) ) {
        copySelectedNodes();
    } else if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPaste, modifiers, key) ) {
        if ( !pasteNodeClipBoards() ) {
            accept = false;
        }
    } else if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCut, modifiers, key) ) {
        cutSelectedNodes();
    } else if ( isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphDuplicate, modifiers, key) ) {
        duplicateSelectedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLinkedNode, modifiers, key)) {
        createLinkedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlinkNode, modifiers, key)) {
        unlinkSelectedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNextMergeConflict, modifiers, key)) {
        goToNextMergeConflict();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousMergeConflict, modifiers, key)) {
        goToPreviousMergeConflict();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNextComparisonChange, modifiers, key)) {
        goToNextComparisonChange();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousComparisonChange, modifiers, key)) {
        goToPreviousComparisonChange();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFrameNodes, modifiers, key)) {
        centerOnAllNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSwitchInputs, modifiers, key)) {
        ///No need to make an undo command for this, the user just have to do it a second time to reverse the effect
        switchInputs1and2ForSelectedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphConnectSelectedToLast, modifiers, key)) {
        connectLaterSelectedNodesIntoFirstSelected();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphConnectLastToSelected, modifiers, key)) {
        connectEarlierSelectedNodesIntoLastSelected();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedFirstIntoLater, modifiers, key)) {
        connectFirstSelectedIntoLaterSelectedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedLastIntoOthers, modifiers, key)) {
        connectLastSelectedIntoOtherSelectedNodes();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAll, modifiers, key)) {
        selectAllNodes(false);
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAllVisible, modifiers, key)) {
        selectAllNodes(true);
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAllUpstream, modifiers, key)) {
        selectAllUpstreamOfSelection();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphMakeGroup, modifiers, key)) {
        createGroupFromSelection();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphExpandGroup, modifiers, key)) {
        expandSelectedGroups();
    } else if ((key == Qt::Key_Control) && (e->modifiers() == Qt::ControlModifier)) {
        _imp->setNodesBendPointsVisible(true);
        accept = false;
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectUp, modifiers, key) || isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateUpstream, modifiers, key)) {
        ///We try to find if the last selected node has an input, if so move selection (or add to selection)
        ///the first valid input node
        if ( !_imp->_selection.empty() ) {
            NodeGuiPtr lastSelected = ( *_imp->_selection.rbegin() );
            const std::vector<Edge*> & inputs = lastSelected->getInputsArrows();
            for (U32 i = 0; i < inputs.size(); ++i) {
                if ( inputs[i]->hasSource() ) {
                    NodeGuiPtr input = inputs[i]->getSource();
                    if ( input->getIsSelected() && modCASIsShift(e) ) {
                        if (_imp->_selection.remove(lastSelected.get())) {
                            lastSelected->setUserSelected(false);
                        }
                    } else {
                        selectNode( inputs[i]->getSource(), modCASIsShift(e) );
                    }
                    break;
                }
            }
        }
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectDown, modifiers, key) || isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateDownstream, modifiers, key)) {
        ///We try to find if the last selected node has an output, if so move selection (or add to selection)
        ///the first valid output node
        if ( !_imp->_selection.empty() ) {
            NodeGuiPtr lastSelected = ( *_imp->_selection.rbegin() );
            const NodesWList & outputs = lastSelected->getNode()->getGuiOutputs();
            if ( !outputs.empty() ) {
                NodePtr firstOutput = outputs.front().lock();
                if (firstOutput) {
                    NodeGuiIPtr output_i = firstOutput->getNodeGui();
                    NodeGuiPtr output = std::dynamic_pointer_cast<NodeGui>(output_i);
                    if (output) {
                        if ( output->getIsSelected() && modCASIsShift(e) ) {
                            if (_imp->_selection.remove(lastSelected.get())) {
                                lastSelected->setUserSelected(false);
                            }
                        } else {
                            selectNode( output, modCASIsShift(e) );
                        }
                    }
                } // firstOutput
            }
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerFirst, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->firstFrame();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerLast, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->lastFrame();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevIncr, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->previousIncrement();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextIncr, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->nextIncrement();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNext, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->nextFrame();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevious, modifiers, key)) {
        if ( getLastSelectedViewer() ) {
            getLastSelectedViewer()->previousFrame();
        }
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevKF, modifiers, key)) {
        getGui()->getApp()->goToPreviousKeyframe();
    } else if (isKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextKF, modifiers, key)) {
        getGui()->getApp()->goToNextKeyframe();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRearrangeNodes, modifiers, key)) {
        if ( !_imp->rearrangeSelectedNodes() ) {
            accept = false;
        }
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphDisableNodes, modifiers, key)) {
        toggleSelectedNodesEnabled();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphShowLinkLines, modifiers, key)) {
        toggleKnobLinksVisible();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphShowGpuRegions, modifiers, key)) {
        toggleGpuRegionOverlay();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphTemplateDisplay, modifiers, key)) {
        toggleTemplateDisplayForSelection();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoPreview, modifiers, key)) {
        toggleAutoPreview();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoTurbo, modifiers, key)) {
        toggleAutoTurbo();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFindNode, modifiers, key)) {
        popFindDialog(QCursor::pos());
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRenameNode, modifiers, key)) {
        renameNode();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateBack, modifiers, key)) {
        navigateBack();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateForward, modifiers, key)) {
        navigateForward();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphAnchor, modifiers, key)) {
        anchorShortcut();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphHideInputs, modifiers, key)) {
        toggleHideInputs();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelLarge, modifiers, key)) {
        labelLarge();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelMedium, modifiers, key)) {
        labelMedium();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelSmall, modifiers, key)) {
        labelSmall();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphAppendToLabel, modifiers, key)) {
        appendToLabel();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchor, modifiers, key)) {
        createAnchor();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchorLink, modifiers, key)) {
        createAnchorLink();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLocalLink, modifiers, key)) {
        createLocalLink();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphJumpToAnchor, modifiers, key)) {
        jumpToAnchor();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCycleAnchorLinks, modifiers, key)) {
        cycleAnchorLinks();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFindAnchor, modifiers, key)) {
        findAnchor();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLinkToAnchor, modifiers, key)) {
        linkToAnchor();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphExtractNode, modifiers, key)) {
        extractSelectedNode();
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphTogglePreview, modifiers, key)) {
        togglePreviewsForSelectedNodes();
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionZoomIn, Qt::NoModifier, key)) { // zoom in/out doesn't care about modifiers
        QWheelEvent e(mapFromGlobal( QCursor::pos() ), QCursor::pos(), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        wheelEvent(&e);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionZoomOut, Qt::NoModifier, key)) { // zoom in/out doesn't care about modifiers
        QWheelEvent e(mapFromGlobal( QCursor::pos() ), QCursor::pos(), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        wheelEvent(&e);
    } else if (isKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphOpenNodePanel, modifiers, key)) {
        if (_imp->_selection.size() == 1) {
            showNodePanel(modCASIsControl(e), modCASIsControl(e), _imp->_selection.front().get());
        } else {
            accept = false;
        }
    } else if (((viewerInput = viewerInputForKey(kShortcutGroupGlobal, kViewerInputAKeys, modifiers, digitKey)) != -1)
               && showCurveViewerInput(viewerInput)) {
        // A curve network's Curve Viewer took the key.
    } else if ((viewerInput = viewerInputForKey(kShortcutGroupGlobal, kViewerInputAKeys, modifiers, digitKey)) != -1) {
        connectCurrentViewerToSelection(viewerInput, true);
    } else if (isKeybind(kShortcutGroupGlobal, kShortcutIDActionRenderCatalogueToggle, modifiers, digitKey)) {
        if (getGui()) {
            getGui()->toggleRenderCatalogueView(getLastSelectedViewer());
        }
    } else if ((viewerInput = viewerInputForKey(kShortcutGroupGlobal, kViewerInputBKeys, modifiers, digitKey)) != -1) {
        connectCurrentViewerToSelection(viewerInput, false);
    } else if ((viewerInput = viewerInputForKey(kShortcutGroupNodegraph, kViewerInputLockKeys, modifiers, digitKey)) != -1) {
        lockViewerInputToSelection(viewerInput);
    } else if ((viewerInput = viewerInputForKey(kShortcutGroupNodegraph, kViewerInputUnlockKeys, modifiers, digitKey)) != -1) {
        unlockViewerInput(viewerInput);
    } else if (triggerMergeShortcut(this, e)) {
        // The Merge menu's Mask, Stencil or All Layers action was triggered.
    } else {
        bool intercepted = false;

        if ( modifiers.testFlag(Qt::ControlModifier) && ( (key == Qt::Key_Up) || (key == Qt::Key_Down) ) ) {
            ///These shortcuts pans the graphics view but we don't want it
            intercepted = true;
        }

        if (!intercepted) {
            /// Search for a node which has a shortcut bound
            const PluginsMap & allPlugins = appPTR->getPluginsList();
            for (PluginsMap::const_iterator it = allPlugins.begin(); it != allPlugins.end(); ++it) {
                assert( !it->second.empty() );
                Plugin* plugin = *it->second.rbegin();

                if ( plugin->getHasShortcut() ) {
                    QString group = QString::fromUtf8(kShortcutGroupNodes);
                    QStringList groupingSplit = plugin->getGrouping();
                    for (int j = 0; j < groupingSplit.size(); ++j) {
                        group.push_back( QLatin1Char('/') );
                        group.push_back(groupingSplit[j]);
                    }
                    if ( isKeybind(group.toStdString(), plugin->getPluginID().toStdString(), modifiers, key) ) {
                        NodeCreationTrace::begin("its shortcut", plugin->getPluginID());
                        QPointF hint = mapToScene( mapFromGlobal( QCursor::pos() ) );
                        CreateNodeArgs args( plugin->getPluginID().toStdString(), getGroup() );
                        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, hint.x(), 0);
                        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, hint.y(), 1);
                        args.setProperty<bool>(kCreateNodeArgsPropDeferSettingsPanel, true);
                        args.setProperty<bool>(kCreateNodeArgsPropNewFileReader, true);
                        getGui()->getApp()->createNode(args);
                        buildScheduledPanels();

                        intercepted = true;
                        break;
                    }
                }
            }
        }


        if (!intercepted) {
            accept = false;
        }
    }
    if (accept) {
        takeClickFocus();
        e->accept();
    } else {
        handleUnCaughtKeyPressEvent(e);
        QGraphicsView::keyPressEvent(e);
    }
} // keyPressEvent

void
NodeGraph::toggleAutoTurbo()
{
    appPTR->getCurrentSettings()->setAutoTurboModeEnabled( !appPTR->getCurrentSettings()->isAutoTurboEnabled() );
}

void
NodeGraph::toggleGpuRegionOverlay()
{
    const SettingsPtr settings = appPTR->getCurrentSettings();
    settings->setGpuRegionOverlayEnabled(!settings->isGpuRegionOverlayEnabled());
}

void
NodeGraph::selectAllNodes(bool onlyInVisiblePortion)
{
    NodesGuiList nodes;
    if (onlyInVisiblePortion) {
        QRectF r = visibleSceneRect();
        for (NodesGuiList::iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
            QRectF bbox = (*it)->sceneFootprint();
            if (r.intersects(bbox) && (*it)->isVisible()) {
                nodes.push_back(*it);
            }
        }
    } else {
        for (NodesGuiList::iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
            if ((*it)->isVisible()) {
                nodes.push_back(*it);
            }
        }
    }
    _imp->replaceSelection(nodes);
}

void
NodeGraph::selectAllUpstreamOfSelection()
{
    NodesGuiList result(_imp->_selection.begin(), _imp->_selection.end());
    std::set<Node*> visited;
    std::deque<NodePtr> queue;
    for (NodesGuiList::const_iterator it = result.begin(); it != result.end(); ++it) {
        NodePtr node = (*it)->getNode();
        if (node && visited.insert(node.get()).second) {
            queue.push_back(node);
        }
    }

    const NodeCollectionPtr graphGroup = getGroup();
    while (!queue.empty()) {
        NodePtr node = queue.front();
        queue.pop_front();
        if (node->getHideInputsKnobValue()) {
            continue;
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            if (!node->isInputVisible(i)) {
                continue;
            }
            // The real input, not the group-redirected one, so the walk neither enters a Group nor crosses a Group Input.
            NodePtr input = node->getRealInput(i);
            if (!input || !visited.insert(input.get()).second) {
                continue;
            }
            if (input->getGroup() != graphGroup) {
                continue;
            }
            NodeGuiPtr inputGui = std::dynamic_pointer_cast<NodeGui>(input->getNodeGui());
            if (!inputGui || !inputGui->isVisible()) {
                continue;
            }
            if (!inputGui->getIsSelected()) {
                result.push_back(inputGui);
            }
            queue.push_back(input);
        }
    }
    _imp->replaceSelection(result);
}

NATRON_NAMESPACE_EXIT

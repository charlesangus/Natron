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

#ifndef Gui_NodeGraph_h
#define Gui_NodeGraph_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <set>
#include <string>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QGraphicsView>
#include <QDialog>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"
#include "Global/QtCompat.h"

#include "Engine/NodeGraphI.h"
#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"
#include "Gui/NodeGraphConnect.h"
#include "Gui/NodeGraphPickUp.h"
#include "Gui/PanelWidget.h"

NATRON_NAMESPACE_ENTER

class NodeGraphPrivate;
struct ConnectorHit;

class NodeGraph
    : public QGraphicsView, public NodeGraphI, public PanelWidget
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    explicit NodeGraph(Gui* gui,
                       const NodeCollectionPtr& group,
                       QGraphicsScene* scene = 0,
                       QWidget *parent = 0);

    virtual ~NodeGraph();

    static void makeFullyQualifiedLabel(Node* node, std::string* ret);
    NodeCollectionPtr getGroup() const;
    const std::list<NodeGuiPtr> & getSelectedNodes() const;
    NodeGuiPtr createNodeGUI(const NodePtr & node,
                             const CreateNodeArgs& args);

    void selectNode(const NodeGuiPtr & n, bool addToSelection);

    void deselectNode(const NodeGuiPtr& n);

    void setSelection(const NodesGuiList& nodes);

    /**
     * @brief Selects the members and template node of the template hull under scenePos, if any.
     **/
    bool selectTemplateAt(const QPointF& scenePos, bool addToSelection);

    void clearSelection();

    ///The visible portion of the graph, in scene coordinates.
    QRectF visibleSceneRect() const;
    QRect visibleWidgetRect() const;

    void deselect();

    bool areAllNodesVisible();

    /**
     * @brief Recompose the navigator from its cached thumbnail and the visible rectangle
     **/
    void updateNavigator();

    /**
     * @brief Refreshes the overlays (navigator, cache size text) once control returns to the
     * event loop, however many times it is called before then.
     **/
    void scheduleOverlayRefresh();

    /**
     * @brief Call when nodes or edges come, go or change in ways not reported to
     * noteNodeGeometryChanged() or noteEdgeGeometryChanged(): the navigator thumbnail is rendered
     * again shortly after, once for any number of calls in between, and the next hit test or
     * low-detail paint refiles every item.
     **/
    void invalidateNavigatorContent();

    /**
     * @brief Like invalidateNavigatorContent(), for a change to items that are, or are about to
     * be, reported one by one: only the thumbnail and the nodes' bounds are refreshed.
     **/
    void invalidateNavigatorImage();

    /**
     * @brief Call when a node of this graph, or one of its edges, may have moved or changed shape,
     * so that hit tests find it where it now is. owner is the destination of an input edge (slot
     * is its input number) or the source of an output edge (slot is -1).
     **/
    void noteNodeGeometryChanged(NodeGui* node);
    void noteEdgeGeometryChanged(NodeGui* owner, int slot, Edge* edge);

    /**
     * @brief Call once node, newly in this graph's node list, has its edges: files just it and
     * its edges in the hit-test grid, the nodes' bounds and the low-detail layers, where
     * invalidateNavigatorContent() would refile every item.
     **/
    void noteNodeAdded(NodeGui* node);

    /**
     * @brief Call once node has left this graph's node list, to the trash or for good: drops it
     * and its edges from the hit-test grid and repaints just where the low-detail layers drew them.
     **/
    void noteNodeRemoved(NodeGui* node);

    // Repaints what the low-detail layers draw of item, a node or an edge, both where its grid
    // entry still has it and where it is now: a faded item ignores its own update().
    void repaintLowDetailItem(QGraphicsItem* item);

    const NodesGuiList & getAllActiveNodes() const;

    // Test hook for GUI scripts: pins the named node's input edges in the rendering colour, or releases them.
    // Returns false when no active node has that script name.
    Q_INVOKABLE bool setNodeRenderingIndicatorForced(const QString& scriptName, bool forced);

    // Test hook for GUI scripts: whether the named node currently shows the template display ring.
    // False when no active node has that script name.
    Q_INVOKABLE bool isNodeTemplateRingShown(const QString& scriptName) const;

    // Test hook for GUI scripts: [x, y], in scene coordinates, of where the visible pipe into the named
    // node's port attribute ends; empty when no such pipe is drawn.
    Q_INVOKABLE QVariantList portPipeEnd(const QString& scriptName, const QString& attribute) const;

    // Test hook for GUI scripts: the named node's input edge inputNb (-1 for its output edge) as laid
    // out, in scene coordinates: [isPipe, visible, bendX, bendY], then type, x and y for each element
    // of its path from the source end (QPainterPath::ElementType values). An edge that is not a pipe
    // is a move to its source end and a line to its node end. Empty when there is no such edge.
    Q_INVOKABLE QVariantList edgeGeometry(const QString& scriptName, int inputNb) const;

    // Test hook for GUI scripts: the named node's input label for input inputNb as laid out, in scene
    // coordinates: [visible, text, the plate's colour (empty without one) and the text's as #rrggbb, the segment it was laid out against as x1, y1, x2, y2 from the input end, the
    // edge's pen width, unconnected (1 or 0)], then the x and y of the text's four corners, then those
    // of the plate's when there is one. Empty when there is no such label.
    Q_INVOKABLE QVariantList edgeLabelGeometry(const QString& scriptName, int inputNb) const;

    // Test hook for GUI scripts: [x, y, tx, ty], the scene anchor and unit direction of the named
    // node's input inputNb (-1 for its main output) from its connector layout. Empty when there is no
    // such node.
    Q_INVOKABLE QVariantList connectorAnchor(const QString& scriptName, int inputNb) const;

    // Test hook for GUI scripts: ["#rrggbb", "#rrggbb"], the colour a Vertical node's port for
    // input inputNb (-1 for its output) is filled with at rest and the colour its edge is drawn
    // in. Empty for another style or a missing edge.
    Q_INVOKABLE QVariantList connectorColors(const QString& scriptName, int inputNb) const;

    // Test hook for GUI scripts: [style, x, y, selected, body] of the named node's item, style
    // being "classic", "ports", "vertical", "dot" or "backdrop", x, y its position and body the
    // kind of its body's outline. Empty when no active node has that script name.
    Q_INVOKABLE QVariantList nodeItemState(const QString& scriptName) const;

    // Test hook for GUI scripts: [icon area, body x, y, width, height, icon shown, icon x, y,
    // width, height, label x, y, width, height] of the named node in scene coordinates, the icon
    // area being "none", "column", "centred", "beside" or "glyph" and the label the name item's
    // rect. Empty when no active node has that script name.
    Q_INVOKABLE QVariantList nodeShapeLayout(const QString& scriptName) const;

    // Test hook for GUI scripts: one [name, shown, x, y, width, height] scene rect per decoration
    // of the named node, its badges as "badge:<kind>" and icons as "icon:<kind>", shown or not,
    // then per item it must not cover: a Vertical item's connector dots, at their hovered size, as
    // "input:<n>" and "output", its name as "name" and the name shown for a hovered connector as
    // "hover:name". Empty when no active node has that script name.
    Q_INVOKABLE QVariantList nodeDecorationRects(const QString& scriptName) const;

    // Test hook for GUI scripts: the point size of the font the named node's title is drawn in;
    // -1 when no active node has that script name.
    Q_INVOKABLE double nodeLabelPointSize(const QString& scriptName) const;

    // Test hook for GUI scripts: [source, current, visible] of the named node's input edge
    // inputNb: the script name of the node it is drawn from, empty when none, whether it is drawn
    // from that node's item in this graph rather than from an item since replaced, and whether
    // the edge is visible. Empty when the node or the edge is missing.
    Q_INVOKABLE QVariantList inputEdgeState(const QString& scriptName, int inputNb) const;
    NodesGuiList getAllActiveNodes_mt_safe() const;

    void moveToTrash(NodeGui* node);

    void restoreFromTrash(NodeGui* node);

    QGraphicsItem* getRootItem() const;

    // The parents of the nodes' edges and of the link arrows, in the nodes' coordinates. An arrow
    // from a backdrop goes under the backdrops, every other one above the edges.
    QGraphicsItem* getEdgeLayer() const;
    QGraphicsItem* getLinkArrowLayer(bool fromBackdrop) const;
    virtual void notifyGuiClosing() OVERRIDE FINAL;
    void discardScenePointer();


    /**
     * @brief Removes the given node from the nodegraph, using the undo/redo stack.
     **/
    void removeNode(const NodeGuiPtr & node);

    void centerOnItem(QGraphicsItem* item);

    /**
     * @brief Redraws the loop blocks once control returns to the event loop; topology also recomputes
     * which nodes form each block, maps the GPU regions onto the nodes again and redraws them, after a
     * connection or a node came or went, and emits topologyChanged.
     **/
    void scheduleLoopBlockRefresh(bool topology);

    NodeGraphDiffOverlay* getDiffOverlay() const;

    MergeConflictPreview* getMergePreview() const;

    MergePopover* getMergePopover() const;

    NodeGraphMergeBar* getMergeBar() const;

    /**
     * @brief Opens the popover listing the node's merge conflicts and, while a comparison shows it
     * as changed, its changed knobs. Returns false when it has neither.
     **/
    bool openMergePopover(const NodeGuiPtr& node);
    bool openGhostMergePopover(const std::string& nodeId);
    QRectF getGhostRect(const std::string& nodeId) const;

    void closeMergePopover();

    bool isMergePopoverOpen() const;

    // The ids of the comparison's ghosts that are selected, apart from the node selection.
    std::set<std::string> getSelectedGhostIds() const;

    void setSelectedGhostIds(const std::set<std::string>& ids);

    // Gives the merge bar its room below the view, or none while it is hidden.
    void layoutMergeBar();

    // Shows the first node with a merge conflict in its graph and opens its popover.
    static bool frameFirstMergeConflict(Gui* gui);

    // Emits selectionChanged once control returns to the event loop.
    void scheduleSelectionChanged();

    using PanelWidget::pushUndoCommand;

    /**
     * @brief Records the command as changing the state of the given nodes, so that their
     * panels' undo waits for it to be undone first.
     **/
    void pushUndoCommand(QUndoCommand* command, const NodesGuiList& touchedNodes);

    /**
     * @brief Whether Make I-Node applies to the selection: one node with an exact I-variant, or a
     * selection a loop can wrap. reason, when given, receives why not.
     **/
    bool canMakeINodeFromSelection(QString* reason) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether Make Base Node applies to the selection: one I-variant whose base node is
     * installed. reason, when given, receives why not.
     **/
    bool canMakeBaseNodeFromSelection(QString* reason) const WARN_UNUSED_RETURN;

    void deleteNodePermanantly(const NodeGuiPtr& n);

    NodesGuiList getNodesWithinBackdrop(const NodeGuiPtr& node) const;

    void selectAllNodes(bool onlyInVisiblePortion);

    void selectAllUpstreamOfSelection();

    /**
     * @brief Calls setParentItem(NULL) on all items of the scene to avoid Qt to double delete the nodes.
     **/
    void invalidateAllNodesParenting();

    bool areKnobLinksVisible() const;

    void refreshNodesKnobsAtTime(bool onlyTimeEvaluationKnobs, SequenceTime time);

    void copyNodesAndCreateInGroup(const NodesGuiList& nodes,
                                   const NodeCollectionPtr& group,
                                   std::list<std::pair<std::string, NodeGuiPtr> >& createdNodes);

    virtual void onNodesCleared() OVERRIDE FINAL;

    virtual void addNodesToCreationOf(const NodePtr& created,
                                      const NodesList& added) OVERRIDE FINAL;

    void setLastSelectedViewer(ViewerTab* tab);

    ViewerTab* getLastSelectedViewer() const;

    /**
     * @brief The viewer the input keys act on, or NULL if this graph holds none.
     **/
    ViewerTab* getViewerForInputKeys();

    /**
     * @brief The graph node of that viewer, creating a viewer if there is none.
     **/
    NodeGuiPtr getOrCreateViewerForInputKeys();

    /**
     * @brief The selected node a viewer input can pipe from with no other such selected node downstream of it
     * (through outputs, across groups); ties go to the lowest on the graph, then the leftmost. NULL when no
     * selected node can be piped from.
     **/
    NodeGuiPtr getSelectionForViewerInput() const;

    /**
     * @brief Pipes the input from source unless it already does, then shows it on the given side.
     **/
    void pipeViewerInput(const NodeGuiPtr& viewerGui, int inputNB, const NodeGuiPtr& source, bool isASide);

    // Shows a viewer input as a number key does, clearing the side's snapshot as an undoable edit.
    void showViewerInput(InspectorNode* inspector, int inputNB, bool isASide);

    /**
     * @brief In a curve network holding a Curve Viewer node, shows input inputNB of it, connecting
     * the node the input is locked to, or else the single selected curve node, to that input
     * first. False, doing nothing, anywhere else.
     **/
    bool showCurveViewerInput(int inputNB);

    /**
     * @brief Pipes the input from the node it is locked to and shows it on the given side. A lock
     * whose node can no longer be found is cleared.
     * @returns True if the input was recalled, false if the input is not locked.
     **/
    bool recallLockedViewerInput(const NodeGuiPtr& viewerGui, int inputNB, bool isASide);

    /**
     * @brief Keeps the viewer's layer choice meaningful after input inputNB came to show a shader
     * node: output, when non-empty and one of the node's outputs, is picked as the layer. Otherwise
     * a layer the node does not publish falls back to Color.
     **/
    void syncViewedShaderLayer(const NodeGuiPtr& viewerGui, int inputNB, const std::string& output = std::string());

    /**
     * @brief The layer syncViewedShaderLayer() would pick if viewer's input came to read source
     * through output. Returns false when the shown layer should stay as it is.
     **/
    static bool viewedShaderLayerFor(const NodePtr& viewer, const NodePtr& source, const std::string& output, std::string* layer);

    void lockViewerInputToSelection(int inputNB);

    void unlockViewerInput(int inputNB);

    // Whether the graph shows the inside of a network builder, whose nodes connect port to port.
    bool isPortGraph() const;

    /**
     * @brief Given the node, it tries to move it to the ideal position
     * according to the position of the selected node and its inputs/outputs.
     * This is used when creating a node to position it correctly.
     * It will move the inputs / outputs slightly to fit this node into the nodegraph
     * so they do not overlap. With connectToSelected false it is placed by the selected node but not
     * connected to it, nor are the selected node's outputs moved onto it.
     **/
    void moveNodesForIdealPosition(const NodeGuiPtr& n,
                                   const NodeGuiPtr& selected,
                                   bool autoConnect,
                                   bool connectToSelected = true);

    /**
     * @brief For a node that moveNodesForIdealPosition() placed below selected while it had no
     * inputs yet, connects selected to the input it gained since, as auto-connect would have.
     * Neither node moves.
     **/
    void connectLateInputsToSelection(const NodeGuiPtr& node,
                                      const NodeGuiPtr& selected);

    /**
     * @brief Called before the plain Tab menu's choice runs. With exactly one node selected, a node
     * the choice creates below that node, fed by it through moveNodesForIdealPosition(), records a
     * cycle of its inputs the selected node can feed, starting on the one auto-connect chose. With
     * any other selection nothing is recorded.
     **/
    void armTabCreationCycle();

    /**
     * @brief Called once the plain Tab menu's choice has run and its undo entry is closed: starts
     * the cycle armTabCreationCycle() let the creation record, if any. Escape in it undoes and
     * discards the whole creation, the reconnection of the selected node's former outputs included.
     **/
    void beginTabCreationCycle();

    void copyNodes(const NodesGuiList& nodes, NodeClipBoard& clipboard);

    void pasteCliboard(const NodeClipBoard& clipboard, std::list<std::pair<std::string, NodeGuiPtr> >* newNodes);

    void duplicateSelectedNodes(const QPointF& pos);
    bool pasteNodeClipBoards(const QPointF& pos);

    /**
     * @brief Pastes a copy of each selected node, centred on pos, and makes it a Linked Node of the node
     * it was copied from: each of its knobs is linked two-way to the original's.
     **/
    void createLinkedNodes(const QPointF& pos);

    bool isDoingNavigatorRender() const;

    // The saved anti-aliasing preference, cached because the graph's items read it on every paint.
    bool isAntiAliasingEnabled() const;

    // True when the view is zoomed out past the point where node names become too small to read:
    // nodes then draw their body only, and edges their line only.
    bool isLowDetail() const;

    // Re-derives the level of detail from the zoom and, when it flips, swaps the nodes and edges
    // between drawing themselves and being drawn by the low-detail layers.
    void refreshDetailLevel();

    // Re-lays every Dot's ring once the zoom has changed since they were laid out, since a ring
    // keeps a minimum size in viewport pixels.
    void refreshDotRingZoom();

    /**
     * @brief While a batch is open, a node that moves or resizes is not raised above the other
     * nodes at once: the outermost endNodeStackingBatch() raises every node that moved meanwhile,
     * in the order they moved.
     **/
    void beginNodeStackingBatch();
    void endNodeStackingBatch();

    // Returns false when no batch is open, in which case the caller restacks the node itself.
    bool deferNodeStacking(NodeGui* node);

    // Stacks the visible nodes above every other node, each above the ones before it. Nodes that
    // already are the topmost ones, in that order, are left alone.
    void raiseNodes(const std::vector<NodeGui*>& nodes);

    enum DeferredRefreshEnum {
        eDeferredRefreshName = 1,
        eDeferredRefreshEdgeLines = 2,
        eDeferredRefreshDataKindPen = 4,
        eDeferredRefreshDataKindPenForced = 8
    };

    /**
     * @brief While a batch is open, nodes leave the refreshes above to the outermost
     * endNodeRefreshBatch(), which runs each one once per node: a paste would otherwise lay out
     * names and edges again as each node, input and data kind arrives.
     **/
    void beginNodeRefreshBatch();
    void endNodeRefreshBatch();

    // Returns false when no batch is open, in which case the caller refreshes at once.
    bool deferNodeRefresh(NodeGui* node, int refreshes);

    // Lays the free end of a pipe picked up by a click at the cursor; without one, does nothing.
    void dragPickedUpArrowToCursor();

    // True while a project load restores nodes: stacking, edges and the navigator wait for
    // onProjectNodesRestored().
    bool isLoadingProjectNodes() const;

    // Called once the project's nodes are restored, including after a failed load.
    void onProjectNodesRestored();

    /**
     * @brief Queues a refresh of the node's state indicator and rendering edges. The refresh
     * timer only runs while nodes are queued.
     **/
    void scheduleNodeRenderStateRefresh(NodeGui* node);

    /**
     * @brief Frame changes reach only the nodes registered here, through one timeline
     * connection per graph. A node stays registered until it is destroyed.
     **/
    void registerFrameDependentNode(NodeGui* node);

    /**
     * @brief Builds the node's properties panel once the creation that queued it has finished, so
     * that the panel reads the node as its creation callbacks and connections left it. The build
     * runs before the next paint, so the node and its panel are shown in the same frame. A node
     * queued twice is built once, and a panel created in the meantime by any other caller is left
     * as it is.
     **/
    void schedulePanelBuild(const NodeGuiPtr& node);

    // Builds every queued panel now. Interactive creation calls it once the node is created, so
    // that no event, paint included, runs between the creation and its panel.
    void buildScheduledPanels();

    // Takes the node out of the schedulePanelBuild() queue; returns whether it was queued.
    bool cancelPanelBuild(const NodeGuiPtr& node);

    // Returns keyboard focus after a node was created from this graph: to origin, the widget focused
    // when the Tab menu opened, when it lies outside the graph, else to the graph. Does nothing if the
    // user has moved focus somewhere else since.
    void restoreFocusAfterCreation(const NodeGuiPtr& created, QWidget* origin);

    // The activated Viewer of this graph's group whose tab was focused last, other than excluded.
    ViewerTab* mostRecentlyFocusedViewer(const ViewerTab* excluded) const;

    static QRectF nodeSceneRect(const NodeGui& node);

Q_SIGNALS:

    /**
     * @brief Emitted when a connection or a node of the graph came or went, which can change the
     * nodes a loop's body holds.
     **/
    void topologyChanged();

    // Emitted once for any number of nodes selected or deselected since the last return to the
    // event loop.
    void selectionChanged();

public Q_SLOTS:

    void deleteSelection();

    // Each frames the node in its graph and opens its popover.
    void goToNextMergeConflict();
    void goToPreviousMergeConflict();
    void goToNextComparisonChange();
    void goToPreviousComparisonChange();

    void onTimelineFrameChanged(SequenceTime time, int reason);

    void connectCurrentViewerToSelection(int inputNB, bool isASide);

    void updateCacheSizeText();

    void onRefreshNodesRenderStateTimerTimeout();

    void showMenu(const QPoint & pos);

    void toggleCacheInfo();

    void togglePreviewsForSelectedNodes();

    // Flags the single selected geometry node as the template display node, or clears it when it already is,
    // as one undo step. Does nothing with no or several nodes selected.
    void toggleTemplateDisplayForSelection();

    void showSelectedNodeSettingsPanel();

    void toggleAutoPreview();

    void toggleSelectedNodesEnabled();

    void forceRefreshAllPreviews();

    void toggleKnobLinksVisible();

    void switchInputs1and2ForSelectedNodes();

    void connectLaterSelectedNodesIntoFirstSelected();

    void connectEarlierSelectedNodesIntoLastSelected();

    void connectFirstSelectedIntoLaterSelectedNodes();

    void connectLastSelectedIntoOtherSelectedNodes();

    void extractSelectedNode();

    void createGroupFromSelection();

    // Groups the selection, then turns the group into a Viewer Process (see ViewerProcess::convertGroup()).
    void wrapSelectionAsViewerProcess();

    void expandSelectedGroups();

    /**
     * @brief Replaces the single selected node by its exact I-variant, or else wraps the selection
     * in a Map Blend loop and opens the LoopEnd's panel. Undoable.
     **/
    void makeINodeFromSelection();

    /**
     * @brief Replaces the single selected I-variant by its base node, after a confirmation when
     * that drops a Map connection. Undoable.
     **/
    void makeBaseNodeFromSelection();

    ///All these actions also work for backdrops
    /////////////////////////////////////////////
    ///Copy selected nodes to the clipboard, wiping previous clipboard
    void copySelectedNodes();

    void cutSelectedNodes();
    bool pasteNodeClipBoards();
    void duplicateSelectedNodes();
    void createLinkedNodes();

    /**
     * @brief Unlinks every knob of the selected nodes, and of the nodes in selected backdrops, from its
     * link groups that are not permanent.
     **/
    void unlinkSelectedNodes();
    /////////////////////////////////////////////

    void centerOnAllNodes();

    // Records the current view so navigateBack() can return to it. Called before a programmatic
    // move of the view, never for manual panning or zooming.
    void pushViewHistory();

    void navigateBack();

    void navigateForward();

    void toggleHideInputs();

    void popCreateNodeDialog();

    void popFindDialog( const QPoint& pos = QPoint(0, 0) );

    void renameNode();

    // With one anchor selected, edits it; with another node selected, creates an anchor on it;
    // with nothing selected, picks an anchor to link to.
    void anchorShortcut();

    void createAnchor();

    // Opens the dialog that renames and recolours the anchor, as one undo step.
    void editAnchor(const NodeGuiPtr& anchor);

    void createAnchorLink();

    void createLocalLink();

    // Centres, or frames with its upstream tree, the node, selecting it and recording the view
    // being left.
    void jumpToNode(const NodeGuiPtr& node);

    void jumpToAnchor();

    // With an anchor or one of its links selected, jumps to the next of the anchor's links, in
    // graph order, then back to the anchor.
    void cycleAnchorLinks();

    void findAnchor();

    void linkToAnchor();

    // Creates a Link to the anchor centred on scenePos, as one undo step, and selects it.
    void createLinkToAnchor(const NodeGuiPtr& anchor, const QPointF& scenePos);

    // Prompt for the label of the first selected node and set it, as one undo step. A Dot gets
    // the size each names and becomes a dot anchor; other nodes only take the large size.
    void labelLarge();

    void labelMedium();

    void labelSmall();

    // Prompts for text to add to the end of the first selected node's label.
    void appendToLabel();

    void onFindNodeDialogFinished();

    void refreshAllKnobsGui();

    void onNodeNameEditDialogFinished();

    void toggleAutoTurbo();

    void toggleGpuRegionOverlay();

    void onGroupNameChanged(const QString& name);
    void onGroupScriptNameChanged(const QString& name);


    void onAutoScrollTimerTriggered();

    void onSettingsSaved();

public:
    // The font size a label tool gives: the label tools' three sizes, the current size kept, or
    // text appended in the current size.
    enum LabelSizeEnum {
        eLabelSizeLarge,
        eLabelSizeMedium,
        eLabelSizeSmall,
        eLabelSizeKeep,
        eLabelSizeAppend
    };

    // True, after telling the user why, when input inputNb of node is locked (see
    // Node::isInputLocked()), so the gesture that would rewire it must stop.
    static bool refuseLockedInput(const NodeGuiPtr& node, int inputNb);

    // The same test without the message, for previews and candidate lists.
    static bool isLockedInput(const NodeGuiPtr& node, int inputNb);

private:
    // Opens the anchor menu: in find mode it jumps to the anchor or Backdrop chosen, otherwise it
    // links to the anchor chosen, at globalPos.
    void popAnchorMenu(bool findMode, const QPoint& globalPos);

    // Adds to parent the commands that replace dot, in place and keeping its outputs, by a Link
    // when it is fed by an anchor, else by a Local Link to its source, and lists in touched the
    // nodes they change; false when dot has no input.
    bool replaceDotByLink(const NodeGuiPtr& dot, QUndoCommand* parent, NodesGuiList* touched);

    // Adds to parent the commands that replace link, in place and keeping its outputs, by a Dot
    // fed by the link's source, or by an unconnected Dot when it has none, and lists in touched
    // the nodes they change.
    bool replaceLinkByDot(const NodeGuiPtr& link, QUndoCommand* parent, NodesGuiList* touched);

    // Opens the label prompt for node and applies what is accepted with size. With newDot, node
    // is ignored and accepting creates a labelled Dot centred on scenePos instead.
    void promptLabel(const NodeGuiPtr& node, LabelSizeEnum size, bool newDot = false, const QPointF& scenePos = QPointF());

    void labelSelected(LabelSizeEnum size);

    // Fits the view to the scene rectangle, never zooming in past 1.
    void fitSceneRect(const QRectF& rect);

    void goToMergeConflict(int step);
    void goToComparisonChange(int step);

    // Handles a press on a merge conflict pick, badge, change marker or comparison ghost; returns
    // whether it did.
    bool handleMergePress(QMouseEvent* e, const QPointF& scenePos);

    void postPanelBuildFlush();

    /**
     * @brief Replaces the item of every node of the graph whose style preference changed with one
     * in the new style, keeping its position, selection, connections and panel. Undo entries
     * touching a replaced node, or a node in the undo history whose style changed, are dropped:
     * they would act on the items they were recorded with.
     **/
    void restyleNodes();

    NodeGraph(const NodeGraph&) = delete;

    NodeGraph& operator=(const NodeGraph&) = delete;

    bool isUsableViewerTab(ViewerTab* tab) const;

    // An activated Viewer of this graph's group, its tab shown and recorded as the last selected
    // viewer; null when the group has none.
    InspectorNodePtr findViewerInGroup();

    // Whether the create-node key opens the tab menu here: the pointer is over the viewport or
    // the graph has keyboard focus.
    bool isNodeCreationShortcutTarget() const;

    QRect globalDefaultWidthRect(const NodeGui* node, const QPoint& globalPos) const;
    void showNodePanel(bool casIsCtrl, bool casIsShift, NodeGui* nearbyNode, const QPoint& globalPos = QPoint());

    void checkForSpliceHint();

    void onNavigatorRenderTimerTimeout();

    void buildSplicePlan();

    void clearSpliceHint();

    void resetSplicePlan();

    void cancelSplice();

    void setKissAiming(bool aiming);

    void updateKissPreview();

    void clearKissPreview();

    void commitKiss();

    void rollBackKisses();

    QUndoCommand* takeKissCommand(NodesGuiList* touched);

    void disconnectShakenNodes(const std::set<NodeGuiPtr>& shaken, const std::set<NodeGuiPtr>& moving);

    void extendCutLine(const QPointF& scenePos);

    void clearCutLine();

    void commitCut();

    void cancelNodeDrag();

    QUndoCommand* takeDragMoveCommand(QUndoCommand* parent, NodesGuiList* moved);

    // output, when non-empty, is the target's output port the pipe was dropped on.
    bool connectInputArrowToNode(Edge* arrow, const NodeGuiPtr& target, const std::string& output = std::string());

    bool moveInputArrowDestinationToNode(Edge* arrow, const NodeGuiPtr& target);

    bool connectOutputArrowToNode(Edge* arrow, const NodeGuiPtr& target);

    bool connectSourceToPreferredInput(const NodeGuiPtr& source, const NodeGuiPtr& target);

    /**
     * @brief Opens the Tab menu for arrow, released or clicked with Shift on empty space at
     * dropScenePos, and wires the node chosen there, which lands at dropScenePos, in one undo step.
     * Where the arrow has a source, that source feeds the node's preferred input and the inputs it
     * can feed cycle; a connected input arrow is fed by the node instead. An input arrow with no
     * source is fed by the node's output. Returns false when the menu could not open.
     **/
    bool launchClassicShiftDropMenu(Edge* arrow, const QPointF& dropScenePos);

    /**
     * @brief Whether input inputNb of dst takes source, as canConnectInput() judges it, counting an
     * input that is already connected and warnings as taking it; *reason receives why not.
     **/
    static bool canConnectClassic(const NodeGuiPtr& dst, int inputNb, const NodeGuiPtr& source, QString* reason);

    /**
     * @brief Connects selected to input inputNb of created, as auto-connect does below a selected
     * node, and records the cycle armTabCreationCycle() allows when created has at least two inputs
     * selected can feed. Returns whether the connection was made.
     **/
    bool connectCreatedToSelection(const NodeGuiPtr& created, const NodeGuiPtr& selected, int inputNb);

    void applyConnectPlan(const std::vector<ConnectPlanConnection>& plan, const QString& undoText);

    bool hasPickedUpArrow() const;

    Edge* getPickedUpArrow() const;

    void pickUpArrow(Edge* arrow, PickUpEndEnum end);

    void forgetPickedUpArrow();

    /**
     * @brief Keeps arrow drawn while a gesture carries it, when its node draws no dangling edges,
     * until hideCarriedEdge() or the next call. Any other node's edges are left alone.
     **/
    void showCarriedEdge(Edge* arrow);

    void hideCarriedEdge();

    void setHoverEdge(Edge* edge);

    // Names the vertical-node connector under viewportPos, and clears the name shown before.
    void refreshConnectorNameHover(const QPoint& viewportPos);

    void dropPickedUpArrow();

    bool handlePickUpPress(QMouseEvent* e);

    /**
     * @brief The port of a port node nearest viewportPos, within the reach a connector has. For an
     * output, *outputName receives its name and *inputNb -1; for an input, *inputNb its number.
     * dist2, if given, receives the squared scene distance to the port.
     **/
    bool portNearbyMouse(const QPoint& viewportPos, NodeGuiPtr* node, int* inputNb, std::string* outputName, double* dist2 = NULL);

    /**
     * @brief The connector nearest viewportPos, within reach scene units, of a vertical node, which
     * draws its connectors on its body.
     **/
    bool bodyConnectorAt(const QPoint& viewportPos, double reach, NodeGuiPtr* node, ConnectorHit* hit);

    /**
     * @brief Makes the pipe held by the connector under viewportPos of a vertical node the dragged
     * arrow: an input's pipe, or the output's stub, shown for the gesture when it is hidden.
     **/
    bool beginConnectorDrag(const QPoint& viewportPos);

    /**
     * @brief Moves arrow's destination end, or else its source end, to viewportPos while a gesture
     * carries it, shaped towards the connector a drop there would connect it to.
     **/
    void dragArrowEnd(Edge* arrow, bool movesDest, const QPoint& viewportPos);

    // The scene distance from which a press takes hold of a port, which hovering names.
    double connectorPressReach() const;

    /**
     * @brief Connects arrow through the connector it is dropped on at viewportPos. Returns false
     * when no connector takes the drop; *connected then tells whether a connection was made.
     **/
    bool dropArrowOnConnector(Edge* arrow, const QPoint& viewportPos, bool* connected);

    // The two steps of dropArrowOnConnector(): the connector that takes the drop, if any, and the
    // connection to it, which returns whether it was made.
    bool connectorTakingDrop(Edge* arrow, const QPoint& viewportPos, NodeGuiPtr* target, ConnectorHit* hit);
    bool connectArrowToConnector(Edge* arrow, const NodeGuiPtr& target, const ConnectorHit& hit);

    /**
     * @brief The port a press at viewportPos picks a pipe up from, as portNearbyMouse() finds it,
     * unless it is an unconnected input and a connected pipe passes nearer the press: that pipe is
     * picked up instead.
     **/
    bool portPressedAt(const QPoint& viewportPos, NodeGuiPtr* node, int* inputNb, std::string* outputName);

    // The topmost port node whose body holds scenePos, grown by margin on every side; null for none.
    PortNodeGui* portNodeAt(const QPointF& scenePos, double margin = 0.) const;

    // A plain left click on a port node's fold button or group row; true when it handled it.
    bool handlePortNodeClick(QMouseEvent* e);

    /**
     * @brief While a pipe is dragged, has the folded port node under the cursor list the ports
     * that can take the pipe, and the node it last revealed, if another, restore its look.
     **/
    void updatePortReveal();

    void endPortReveal();

    bool beginPortPipe(QMouseEvent* e);

    void releasePortPipe(QMouseEvent* e, bool dragged);

    bool handlePortPipePress(QMouseEvent* e);

    /**
     * @brief A shift-drop away from any port or node opens the tab menu instead; see
     * launchShiftDropMenu(). A pipe held by its output end and dropped on another port node's body,
     * not on a port, opens that node's attribute list; see openPortAttributeList(). A drop on a
     * port starts a ConnectorCycle over the far node's inputs, or its outputs when the pipe was
     * held by its input end.
     **/
    void dropPortPipe(const QPoint& viewportPos, bool shiftDrop);

    /**
     * @brief Opens the list of target's hidden attributes that output of source can feed; shown
     * ones are reached by dropping on their port. With none, no list opens. The one picked is
     * shown as a port and connected, in one undo step that also disconnects liftedInput of lifted,
     * the input the pipe was picked up from, if any, and a ConnectorCycle over target's inputs
     * starts. Closing the list without a pick changes nothing.
     **/
    void openPortAttributeList(const NodeGuiPtr& target,
                               const NodeGuiPtr& source,
                               const std::string& output,
                               const NodeGuiPtr& lifted,
                               int liftedInput,
                               const QPoint& viewportPos);

    /**
     * @brief Ends the pipe and opens the tab menu listing the node types with a target in common
     * with the pipe's fixed end and a port that can take it. The node chosen lands at the cursor,
     * connected by its first such port, and starts a connector cycle. False, leaving the pipe as is,
     * when no node type qualifies.
     **/
    bool launchShiftDropMenu();

    void cancelPortPipe();

    void updatePortPipePreview();

    void setPortPipeHighlights(bool highlighted);

    void moveSelectedNodesBy(bool shiftdown, bool controlDown, const QPointF& lastMousePosScene, const QPointF& newPos, const QRectF& visibleSceneR, bool userEdit);

    void scrollViewIfNeeded(const QPointF& scenePos);

    void checkAndStartAutoScrollTimer(const QPointF& scenePos);

    bool isNearbyNavigator(const QPoint& widgetPos, QPointF& scenePos) const;

    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual bool event(QEvent* e) OVERRIDE FINAL;
    virtual bool viewportEvent(QEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseDoubleClickEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;
    virtual void scrollContentsBy(int dx, int dy) OVERRIDE FINAL;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE FINAL;
    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;

private:

    enum NearbyItemEnum
    {
        eNearbyItemNone = 0,
        eNearbyItemNode,
        eNearbyItemBackdropResizeHandle,
        eNearbyItemBackdropFrame,
        eNearbyItemNodeEdge,
        eNearbyItemEdgeBendPoint,
    };

    void getNodesWithinViewportRect(const QRect& rect, std::set<NodeGui*>* nodes) const;

    // The graph items, text included unless skipText, whose shape meets a viewport rectangle.
    void getGraphItemsMeetingViewportRect(const QRect& rect, bool skipText, std::vector<QGraphicsItem*>* hits) const;

    NearbyItemEnum hasItemNearbyMouse(const QPoint& mousePosViewport,
                                      NodeGui** node,
                                      Edge** edge);

    // Scrolls the view so that the content moves by delta view pixels.
    void panContentBy(const QPoint& delta);

    // Places the overlays at the view's corners and recomposes the navigator.
    void refreshOverlays();

    // An uneditable or unedited PyPlug's graph is painted under a veil with the unlock button.
    bool isDrawingLockedVeil() const;

    // False inside a PyPlug that has not been unlocked, where presses and keys may not edit the graph.
    bool isGroupEdited() const;

    // A null viewPivot zooms about the view centre.
    void wheelEventInternal(double delta, const QPointF* viewPivot);

    std::unique_ptr<NodeGraphPrivate> _imp;
};


struct FindNodeDialogPrivate;
class FindNodeDialog
    : public QDialog
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    FindNodeDialog(NodeGraph* graph,
                   QWidget* parent);

    virtual ~FindNodeDialog();

public Q_SLOTS:

    void onButtonClicked(QAbstractButton* button);

    void updateFindResults(const QString& filter);

    void updateFindResultsWithCurrentFilter();
    void forceUpdateFindResults();

private:


    void selectNextResult();

    virtual void changeEvent(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    std::unique_ptr<FindNodeDialogPrivate> _imp;
};

struct EditNodeNameDialogPrivate;
class EditNodeNameDialog
    : public QDialog
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    EditNodeNameDialog(const NodeGuiPtr& node,
                       QWidget* parent);

    virtual ~EditNodeNameDialog();

    QString getTypedName() const;

    NodeGuiPtr getNode() const;

private:

    virtual void changeEvent(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    std::unique_ptr<EditNodeNameDialogPrivate> _imp;
};

// Opens a node stacking batch on graph, if any, for the scope.
class NodeStackingBatch {
public:
    explicit NodeStackingBatch(NodeGraph* graph)
        : _graph(graph)
    {
        if (_graph) {
            _graph->beginNodeStackingBatch();
        }
    }

    ~NodeStackingBatch()
    {
        if (_graph) {
            _graph->endNodeStackingBatch();
        }
    }

    NodeStackingBatch(const NodeStackingBatch&) = delete;
    NodeStackingBatch& operator=(const NodeStackingBatch&) = delete;

private:
    NodeGraph* _graph;
};

// Opens a node refresh batch on graph, if any, for the scope.
class NodeRefreshBatch {
public:
    explicit NodeRefreshBatch(NodeGraph* graph)
        : _graph(graph)
    {
        if (_graph) {
            _graph->beginNodeRefreshBatch();
        }
    }

    ~NodeRefreshBatch()
    {
        if (_graph) {
            _graph->endNodeRefreshBatch();
        }
    }

    NodeRefreshBatch(const NodeRefreshBatch&) = delete;
    NodeRefreshBatch& operator=(const NodeRefreshBatch&) = delete;

private:
    NodeGraph* _graph;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraph_h

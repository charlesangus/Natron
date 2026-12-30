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

#ifndef Gui_NodeGraphPrivate_h
#define Gui_NodeGraphPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QElapsedTimer>
#include <QGraphicsItem>
#include <QGraphicsLineItem>
#include <QGraphicsPathItem>
#include <QGraphicsPixmapItem>
#include <QImage>
#include <QMutex>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPointer>
#include <QRegion>
#include <QStyleOptionGraphicsItem>
#include <QTimer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/ConnectorCycle.h"
#include "Gui/GuiFwd.h"
#include "Gui/NodeGraphItemGrid.h"
#include "Gui/NodeGraphPickUp.h"
#include "Gui/NodeGraphShake.h"
#include "Gui/NodeGraphUndoRedo.h" // NodeGuiPtr
#include "Gui/NodeGraphViewHistory.h"

#include "Serialization/SerializationFwd.h"

#define NATRON_CACHE_SIZE_TEXT_REFRESH_INTERVAL_MS 1000
#define NATRON_NODES_RENDER_STATE_REFRESH_INTERVAL_MS 300

///These are percentages of the size of the NodeGraph in widget coordinates.
#define NATRON_NAVIGATOR_BASE_HEIGHT 0.2
#define NATRON_NAVIGATOR_BASE_WIDTH 0.2
#define NATRON_NAVIGATOR_RENDER_DELAY_MS 250
// Matches the height below which a node's name text stops being drawn.
#define NATRON_NODEGRAPH_LOW_DETAIL_TEXT_HEIGHT_PX 4

// Bounds of the fixed scene rectangle the view scrolls over. At the largest zoom (50) its width
// in view pixels stays below INT_MAX, which the scroll bar values are limited to.
#define NATRON_SCENE_MAX 1e7
#define NATRON_SCENE_MIN -1e7

NATRON_NAMESPACE_ENTER

enum EventStateEnum {
    eEventStateNone,
    eEventStateMovingArea,
    eEventStateZoomingArea,
    eEventStateDraggingArrow,
    eEventStateDraggingNavigator,
    eEventStateDraggingNode,
    eEventStateResizingBackdrop,
    eEventStateSelectionRect,
    eEventStateCutting,
    eEventStateDraggingPortPipe,
};

// A list of nodes in insertion order that finds and removes a node in constant time. A node is
// in it at most once.
class IndexedNodeGuiList {
public:
    typedef NodesGuiList::iterator iterator;
    typedef NodesGuiList::const_iterator const_iterator;
    typedef NodesGuiList::const_reverse_iterator const_reverse_iterator;

    operator const NodesGuiList&() const { return _list; }
    const NodesGuiList& list() const { return _list; }

    iterator begin() { return _list.begin(); }
    iterator end() { return _list.end(); }
    const_iterator begin() const { return _list.begin(); }
    const_iterator end() const { return _list.end(); }
    const_reverse_iterator rbegin() const { return _list.rbegin(); }
    const_reverse_iterator rend() const { return _list.rend(); }

    bool empty() const { return _list.empty(); }
    std::size_t size() const { return _list.size(); }
    const NodeGuiPtr& front() const { return _list.front(); }
    const NodeGuiPtr& back() const { return _list.back(); }

    bool contains(const NodeGui* node) const
    {
        return _index.find(const_cast<NodeGui*>(node)) != _index.end();
    }

    bool contains(const NodeGuiPtr& node) const { return contains(node.get()); }

    // A key that sorts the nodes in list order, so that a few nodes found some other way can be
    // put in that order without walking the list. Only valid while the node is in the list.
    std::uint64_t orderOf(const NodeGui* node) const
    {
        std::unordered_map<NodeGui*, Entry>::const_iterator found = _index.find(const_cast<NodeGui*>(node));

        return (found == _index.end()) ? 0 : found->second.order;
    }

    // Returns false, leaving the order alone, if the node is already in the list.
    bool push_back(const NodeGuiPtr& node)
    {
        if (!node || contains(node)) {
            return false;
        }
        _list.push_back(node);
        Entry& entry = _index[node.get()];
        entry.it = --_list.end();
        entry.order = ++_lastOrder;

        return true;
    }

    iterator erase(iterator it)
    {
        _index.erase(it->get());

        return _list.erase(it);
    }

    // Returns the removed node, or a null pointer if the node was not in the list.
    NodeGuiPtr remove(const NodeGui* node)
    {
        std::unordered_map<NodeGui*, Entry>::iterator found = _index.find(const_cast<NodeGui*>(node));
        if (found == _index.end()) {
            return NodeGuiPtr();
        }
        NodeGuiPtr ret = *found->second.it;
        _list.erase(found->second.it);
        _index.erase(found);

        return ret;
    }

    void clear()
    {
        _list.clear();
        _index.clear();
    }

private:
    struct Entry {
        iterator it;
        std::uint64_t order = 0;
    };

    NodesGuiList _list;
    std::unordered_map<NodeGui*, Entry> _index;
    // Only ever grows, so a node pushed later always sorts after every node already in the list.
    std::uint64_t _lastOrder = 0;
};

// The navigator overlay. It paints its own border and nothing at all while the graph renders its
// thumbnail, so the scene can be rendered without taking the overlay out of it.
class Navigator
    : public QGraphicsPixmapItem {
    const bool* _hiddenDuringRender;
    QPen _borderPen;
    double _width;
    double _height;

public:
    explicit Navigator(const bool* hiddenDuringRender)
        : QGraphicsPixmapItem(0)
        , _hiddenDuringRender(hiddenDuringRender)
        , _borderPen()
        , _width(0.)
        , _height(0.)
    {
        _borderPen.setBrush(QColor(200, 200, 200));
        _borderPen.setWidth(2);
    }

    virtual ~Navigator()
    {
    }

    void refreshPosition(const QPointF & navTopLeftScene,
                         double width,
                         double height)
    {
        if ((width != _width) || (height != _height)) {
            prepareGeometryChange();
            _width = width;
            _height = height;
        }
        setPos(navTopLeftScene);
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        const double m = _borderPen.widthF() / 2.;

        return QGraphicsPixmapItem::boundingRect().united(QRectF(0, 0, _width, _height)).adjusted(-m, -m, m, m);
    }

    virtual QPainterPath shape() const OVERRIDE FINAL
    {
        QPainterPath path;
        path.addRect(boundingRect());

        return path;
    }

    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL
    {
        if (*_hiddenDuringRender) {
            return;
        }
        QGraphicsPixmapItem::paint(painter, option, widget);
        painter->setPen(_borderPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawLine(QPointF(0, _height), QPointF(0, 0));
        painter->drawLine(QPointF(0, 0), QPointF(_width, 0));
        painter->drawLine(QPointF(_width, 0), QPointF(_width, _height));
        painter->drawLine(QPointF(_width, _height), QPointF(0, _height));
    }
};

class GpuRegionOverlay;
class NodeGraphDiffOverlay;
// An empty item that only parents a kind of item apart from the nodes, at the nodes' origin.
// Qt keeps an item's children in one list that it renumbers or re-sorts as children come, go or
// change z, so the edges and arrows of a large graph would make every such change to the nodes
// cost a walk over all of them.
class NodeGraphItemLayer
    : public QGraphicsItem {
public:
    NodeGraphItemLayer(QGraphicsItem* parent,
                       qreal z)
        : QGraphicsItem(parent)
    {
        setFlag(QGraphicsItem::ItemHasNoContents);
        setAcceptedMouseButtons(Qt::NoButton);
        setZValue(z);
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL
    {
        return QRectF();
    }

    virtual void paint(QPainter* /*painter*/,
                       const QStyleOptionGraphicsItem* /*option*/,
                       QWidget* /*widget*/) OVERRIDE FINAL
    {
    }
};

class LoopBlockOverlay;
class NodeGraphLowDetailLayer;

class NodeGraphPrivate
{
public:
    NodeGraph* _publicInterface;
    NodeCollectionWPtr group;
    QPoint _lastMousePos;
    // Where the last press landed, in view pixels, so that a release can tell a click with a
    // little jitter from a drag.
    QPoint _pressPos;
    QPointF _lastSelectionStartPointScene;
    EventStateEnum _evtState;
    Edge* _arrowSelected;
    // The node showCarriedEdge() keeps an edge drawn for, null when there is none.
    NodeGuiWPtr _carriedEdgeNode;
    mutable QMutex _nodesMutex;
    IndexedNodeGuiList _nodes;
    IndexedNodeGuiList _nodesTrash;

    // The parent of all items in the graph. It stays at the scene origin: the view pans by
    // scrolling, so root, node-root and scene coordinates are all the same.
    QGraphicsItem* _root;
    QGraphicsItem* _nodeRoot; ///< this is the parent of all nodes
    LoopBlockOverlay* _loopBlocks;
    bool _selectionChangeScheduled = false;
    GpuRegionOverlay* _gpuRegions;
    NodeGraphDiffOverlay* _diffOverlay;
    MergeConflictPreview* mergePreview = nullptr;
    MergePopover* mergePopover = nullptr;
    NodeGraphMergeBar* mergeBar = nullptr;
    // The node Next and Previous step from: the last one they went to.
    std::string mergeCursorId;
    NodeGraphLowDetailLayer* lowDetailEdgeLayer;
    NodeGraphLowDetailLayer* lowDetailNodeLayer;
    QGraphicsItem* edgeLayer = nullptr;
    QGraphicsItem* linkArrowLayer = nullptr;
    QGraphicsItem* backdropLinkArrowLayer = nullptr;
    // The highest stacking serial handed out to a node so far.
    std::uint64_t lastNodeStackSerial = 0;
    // What the low-detail layers have to draw again, in _nodeRoot coordinates. Changes add to it
    // and the layers are updated once, when control returns to the event loop or just before the
    // view paints, so a change to many items is one update rather than one per item. Changes far
    // apart stay separate rects.
    std::vector<QRectF> lowDetailDirty;
    bool lowDetailFlushPosted = false;
    QGraphicsSimpleTextItem* _cacheSizeText;
    bool cacheSizeHidden;
    QTimer _refreshCacheTextTimer;
    Navigator* _navigator;
    QMenu* _menu;
    // Coalesces overlay refreshes asked for by content changes; view changes refresh at once so
    // the overlays move in the same frame as the scrolled content.
    QTimer overlayRefreshTimer;
    // Set while a pan sets both scroll bars, so that the overlays are refreshed once, not per bar.
    bool overlayRefreshSuspended;

    Edge* _hintInputEdge;
    Edge* _hintOutputEdge;

    // A selection's connections cannot change mid-drag, so its splice plan is built on the first
    // move of a press and reused until release; _splicePlanSelection detects a selection change.
    bool _splicePlanBuilt = false;
    NodesGuiList _splicePlanSelection;
    NodeGuiPtr _spliceEntry;
    // The entry's inputs the plan allows, best first, and the one the hinted pipe goes into.
    std::vector<int> _spliceEntryInputs;
    int _spliceEntryInput = -1;
    // Which entry input, or -1 for none, each pipe met so far allows, keyed by the pipe's
    // destination, input and source. Validating a pipe walks the graph upstream, and the same
    // pipe is met on every move while the selection lies over it.
    std::map<std::pair<std::pair<const Node*, int>, const Node*>, int> _spliceEntryInputForPipe;
    NodeGuiPtr _spliceExit;
    Edge* _splicePipe = nullptr;
    // The edges, by owner and input (-1 for the output), that the splice and kiss previews leave
    // undrawn because the previewed connections replace them.
    std::vector<std::pair<NodeGuiWPtr, int>> _spliceSuperseded;
    std::vector<std::pair<NodeGuiWPtr, int>> _kissSuperseded;
    // Set by Escape or focus loss, and cleared by the next press, so that the rest of the drag
    // does not rebuild the plan that was just dismissed.
    bool _spliceCancelled = false;

    // While Ctrl is held during a node drag the nearest kiss is previewed, and releasing Ctrl makes
    // it. Each kiss, like each pipe a shake cuts, is made at once, as a child of _kissCommand, which
    // is pushed with the move on release so that the drag stays one undo step. Escape undoes the
    // drag's kisses and shakes and, like _spliceCancelled, keeps the rest of the drag from making
    // more.
    bool _kissAiming = false;
    bool _kissCancelled = false;
    NodeGuiPtr _kissDragged;
    NodeGuiPtr _kissTarget;
    int _kissInput = -1;
    bool _kissFromOutput = false;
    Edge* _kissPreviewEdge = nullptr;
    QUndoCommand* _kissCommand = nullptr;
    NodesGuiList _kissTouched;

    // Fed the cursor's scene position on every move of a node drag, timed from the press.
    NodeGraphShakeDetector _shakeDetector;
    QElapsedTimer _dragClock;

    // An arrow picked up by a click and following the cursor: an input arrow, or a node's output
    // stub. It is kept apart from _evtState so that panning and zooming still run while it is
    // held, and it is held by node and input number, or by node alone for an output stub, rather
    // than as an Edge*, so deleting the node meanwhile leaves nothing dangling.
    NodeGuiWPtr _pickedUpArrowNode;
    int _pickedUpArrowInput = -1;
    bool _pickedUpArrowIsOutput = false;
    PickUpEndEnum _pickedUpArrowEnd = ePickUpEndSource;

    // A pipe dragged, or held after a click, from a port of a port graph. It hangs from its
    // anchor, an output or an input, and its other end follows the cursor. The lifted input is the
    // one whose connection was picked up; it stays connected, its own pipe hidden, until the drop.
    struct PortPipe {
        NodeGuiWPtr anchorNode;
        bool anchorIsOutput = false;
        std::string anchorOutput;
        int anchorInput = -1;
        NodeGuiWPtr liftedNode;
        int liftedInput = -1;
        bool held = false;
    };
    std::optional<PortPipe> _portPipe;
    QGraphicsPathItem* _portPipePreview = nullptr;
    // The folded port node listing the ports the dragged pipe can reach.
    NodeGuiWPtr _revealedPortNode;

    // After a gesture created a node, the connection moves among that node's connectors that can
    // take it until the user confirms or cancels.
    ConnectorCycle _connectorCycle { _publicInterface };
    // Ends the cycle as soon as the undo history changes under it.
    QMetaObject::Connection _connectorCycleHistoryConnection;
    // While the plain Tab menu's choice runs with one node selected; and the node it created that
    // recorded a cycle, which starts once the choice's undo entry is closed.
    bool _tabCreationCycleArmed = false;
    NodeGuiWPtr _tabCreationCycleNode;
    // The edge a click at the cursor would pick up, highlighted while no button is down. Held by
    // node and input number (-1 for the output stub), like the picked-up arrow.
    NodeGuiWPtr _hoverEdgeNode;
    int _hoverEdgeInput = -1;
    // The vertical node whose connector name is shown under the cursor.
    NodeGuiWPtr _connectorNameNode;

    NodeGuiPtr _backdropResized; //< the backdrop being resized
    UndoGesture _dragGesture; //< from a press to its release, so one resize drag is one undo step
    IndexedNodeGuiList _selection; //< in the order the nodes were selected

    //To avoid calling unsetCursor too much
    bool cursorSet;
    std::map<NodeGuiPtr, NodesGuiList> _nodesWithinBDAtPenDown;
    QRectF _selectionRect;

    // eEventStateCutting: the cut line drawn so far, in scene coordinates, and the pipes it
    // crosses by destination and input, highlighted until the cut ends.
    std::vector<QPointF> _cutLine;
    std::map<NodeGuiWPtr, std::set<int>, std::owner_less<NodeGuiWPtr>> _cutPipes;
    bool _bendPointsVisible;
    bool _knobLinksVisible;
    double _accumDelta;
    NodeGraphViewHistory _viewHistory;
    bool _detailsVisible;
    QPointF _deltaSinceMousePress; //< mouse delta since last press
    // Where each node a drag has moved stood when the drag first moved it. Backdrop contents move
    // only while Ctrl is up, so nodes in one drag can end up with different displacements, and
    // the undo, Alt's snap-back and Escape all work from these rather than from one delta.
    std::map<NodeGuiPtr, QPointF> _dragPickupPositions;
    bool _hasMovedOnce;
    // Set by a plain press on an already-selected item of a multi-selection; a release without a drag
    // collapses the selection to it.
    NodeGuiWPtr _clickCollapseItem;
    // Weak because a Viewer destroyed outright has already dropped its node when its tab goes,
    // so neither the tab removal nor the tab's destructor can tell which group's graph to clear.
    QPointer<ViewerTab> lastSelectedViewer;
    QPixmap unlockIcon;

    /// True while the scene is rendered into the navigator thumbnail
    bool isDoingPreviewRender;
    QTimer autoScrollTimer;
    QTimer refreshRenderStateTimer;

    // The navigator shows a thumbnail of the nodes rendered once per graph change, at the latest
    // after navigatorRenderTimer fires; panning and zooming only recompose it with the view
    // rectangle. Both rectangles are in scene coordinates.
    QImage navigatorContent;
    QRectF navigatorContentRect;
    bool navigatorContentDirty;
    QTimer navigatorRenderTimer;
    // nodesBounds is the union of nodesBoundsParts, each node's boundingRectWithEdges() when it
    // was last read. A node reporting a geometry change is queued in nodesBoundsPending and its
    // part re-read on the next query: the union only grows, unless the part it replaces reached
    // an edge of the union, which then takes the walk over every node nodesBoundsDirty asks for.
    // Pointers in both are compared, never followed, until found in _nodes.
    QRectF nodesBounds;
    bool nodesBoundsDirty;
    std::unordered_map<const NodeGui*, QRectF> nodesBoundsParts;
    std::unordered_set<NodeGui*> nodesBoundsPending;
    // While a node drag is under way the navigator keeps the thumbnail it had, and the bounds
    // only grow, so that no move pays for walking every node; the drag's end renders it once.
    bool navigatorDeferredByDrag;
    int navigatorBatchDepth;
    bool navigatorBatchPending;
    // Whether what the batch put off includes a change that can leave the hit-test
    // grid wrong everywhere, rather than only the image and the bounds.
    bool navigatorDeferredRebuildsGrid;

    // A node, or an edge held by the node owner, as the hit-test grid stores it. slot is
    // kGridNodeSlot for the node itself, -1 for its output edge and the input number otherwise.
    // Neither pointer is followed before owner is found in _nodes, so entries for deleted items
    // are harmless until they are dropped.
    struct GridItem {
        QGraphicsItem* item = nullptr;
        NodeGui* owner = nullptr;
        int slot = 0;
    };
    static constexpr int kGridNodeSlot = -2;

    // The subtree bounds of every node and edge in _nodeRoot coordinates. invalidateNavigatorContent()
    // rebuilds it on the next query, for nodes or edges coming or going; a node or edge reporting
    // a change to its own look or geometry updates just the items in itemGridStale.
    NodeGraphItemGrid<const QGraphicsItem*, GridItem> itemGrid;
    bool itemGridDirty;
    std::unordered_map<const QGraphicsItem*, GridItem> itemGridStale;
    bool antiAliasing;
    bool lowDetail;
    // The zoom the Dots' rings were last laid out for; see NodeGraph::refreshDotRingZoom().
    double dotRingZoom;
    int lowDetailFontHeight;

    int stackingBatchDepth;
    bool loadStackingBatchOpen;
    std::unordered_map<NodeGui*, NodeGuiWPtr> frameDependentNodes;
    bool timelineConnected;
    std::vector<NodeGuiWPtr> stackingPending;
    std::unordered_set<NodeGui*> stackingPendingSet;
    int refreshBatchDepth = 0;
    std::vector<std::pair<NodeGuiWPtr, int>> refreshPending;
    std::unordered_map<NodeGui*, std::size_t> refreshPendingIndex;

    // Panels waiting for the end of the creation that queued them.
    std::vector<NodeGuiWPtr> panelBuildsPending;
    bool panelBuildFlushPosted = false;

    // Nodes whose rendering counters or persistent message changed since refreshRenderStateTimer
    // last fired, keyed by address so that a node queued twice is refreshed once.
    std::map<NodeGui*, NodeGuiWPtr> renderStateDirty;

    NodeGraphPrivate(NodeGraph* p,
                     const NodeCollectionPtr& group);

    QPoint getPyPlugUnlockPos() const;

    void resetAllClipboards();

    // In scene coordinates. Kept up to date per node reported to noteNodeGeometryChanged() or
    // noteEdgeGeometryChanged(), or moved to or from the trash, and recomputed from every node
    // after other changes to which nodes there are.
    QRectF calcNodesBoundingRect();
    void applyPendingNodesBounds();

    // The scene rectangle the navigator maps onto its widget-sized image, and the scale it uses.
    void getNavigatorMapping(QRectF* sceneRect, double* scale, QPointF* offset) const;
    void renderNavigatorContent();

    // Unites the moved nodes into the cached bounds the navigator frames while it is deferred.
    void growNodesBoundsForDrag(const std::set<NodeGuiPtr>& moved);
    void endNavigatorDragDeferral();

    // rebuildGrid is for changes the hit-test grid is not told about item by item; it makes the
    // next query refile every item and the nodes' bounds be recomputed from every node.
    void invalidateNavigator(bool rebuildGrid);

    // Whether item, a node or one of its edges, is where the graph keeps items of its kind.
    bool isInGraph(const QGraphicsItem* item) const
    {
        const QGraphicsItem* parent = item->parentItem();

        return parent && ((parent == _nodeRoot) || (parent == edgeLayer));
    }

    bool isGridItemValid(const GridItem& gridItem) const;
    void refreshItemGrid();

    // The grid entries of the nodes and edges whose subtree bounds may meet queryRoot, given in
    // _nodeRoot coordinates. Paint code passes refresh false: refiling can take _nodesMutex and
    // walk every node, and flushLowDetailUpdates() already refiled before the view paints.
    // Entries of the other kind are skipped before they are checked, which touches the item.
    enum GridKindEnum {
        eGridKindAll,
        eGridKindNodes,
        eGridKindEdges
    };
    void getGridItems(const QRectF& queryRoot, std::vector<GridItem>* items, bool refresh = true, GridKindEnum kind = eGridKindAll);

    // Adds rect, in _nodeRoot coordinates, to what the low-detail layers draw again.
    void addLowDetailDirty(const QRectF& rect);

    // Makes everything the low-detail layers draw be drawn again, now when repaint is set and
    // otherwise at their next paint.
    void invalidateLowDetailLayers(bool repaint = true);

    // Refiles the items that changed and updates the low-detail layers where they did. painting,
    // when the view is about to paint it, is the region of the viewport that paint covers: the
    // layers draw the changes in it then, and an update there would only paint it twice.
    void flushLowDetailUpdates(const QRegion* painting = nullptr);

    // Fades the nodes and their edges in or out for the level of detail lowDetail says.
    void applyDetailLevel();

    // The nodes and edges whose subtree bounds may meet queryRoot, given in _nodeRoot coordinates.
    void getGridCandidates(const QRectF& queryRoot, std::vector<QGraphicsItem*>* candidates);
    void getGridCandidatesForViewportRect(const QRect& rect, std::vector<QGraphicsItem*>* candidates);

    // What NodeGraph::getGraphItemsMeetingViewportRect() returns, searching only the subtrees of
    // candidates.
    void collectGraphItemsMeetingViewportRect(const QRect& rect,
                                              bool skipText,
                                              const std::vector<QGraphicsItem*>& candidates,
                                              std::vector<QGraphicsItem*>* hits) const;

    void copyNodesInternal(const NodesGuiList& selection, NodeClipBoard & clipboard);
    void pasteNodesInternal(const NodeClipBoard & clipboard, const QPointF& scenPos,
                            bool useUndoCommand,
                            std::list<std::pair<std::string, NodeGuiPtr> > *newNodes);

    /**
     * @brief The fully qualified name of the graph's group, empty for the project's top level.
     **/
    std::string groupPath() const;

    /**
     * @brief Creates one Link per Anchor of clipboard, side by side around scenePos, each connected to
     * the anchor it names at this graph's level as Link::reconnectToAnchor finds it, else left an
     * orphan that warns. Pushes no undo command.
     **/
    void pasteAnchorsAsLinks(const NodeClipBoard& clipboard, const QPointF& scenePos, NodesGuiList* links);

    /**
     * @brief Create a new node given the serialization of another one
     * @param sourceNode[in] The node internalSerialization was made from, if known.
     * @param offset[in] The offset applied to the new node position relative to the serialized node's position.
     * A serialization without a position is placed automatically and not offset.
     * @param linkedNodes[out] If not null, each new node that is to become a Linked Node of its source node,
     * children of a group included, is appended to it with that source node, for the caller to link once
     * every node is created. Dots are copied but not linked.
     * @param anchorIds[in] How the new Anchors, children of a group included, take their anchor IDs.
     **/
    enum PasteAnchorIdsEnum {
        // Every new Anchor takes a new ID.
        ePasteAnchorIdsFresh,
        // A new Anchor keeps its saved ID unless a live anchor holds it.
        ePasteAnchorIdsKeep,
        // As ePasteAnchorIdsKeep, except that the source node, which the new node replaces, does not count.
        ePasteAnchorIdsReplace
    };
    NodeGuiPtr pasteNode(const Serialization::NodeSerializationPtr& internalSerialization,
                         const NodePtr& sourceNode,
                         const QPointF& offset,
                         const NodeCollectionPtr& group,
                         const std::string& parentName,
                         std::list<std::pair<NodePtr, NodePtr>>* linkedNodes,
                         std::map<std::string, std::string>* oldNewScriptNamesMapping,
                         PasteAnchorIdsEnum anchorIds);

    /**
     * @brief This is called once all nodes of a clipboard have been pasted to try to restore connections between them
     * WARNING: The 2 lists must be ordered the same: each item in serializations corresponds to the same item in the newNodes
     * list. We're not using 2 lists to avoid a copy from the paste function.
     **/
    void restoreConnections(const std::list<Serialization::NodeSerializationPtr>& serializations,
                            const std::list<std::pair<std::string, NodeGuiPtr>>& newNodes,
                            const std::map<std::string, std::string>& oldNewScriptNamesMap);

    void editSelectionFromSelectionRectangle(bool addToSelection);

    void resetSelection();

    // Makes nodes, in their order, the selection.
    void replaceSelection(const NodesGuiList& nodes);

    // Between begin and end, navigator invalidations are coalesced into one at the end.
    void beginNavigatorBatch();
    void endNavigatorBatch();

    void setNodesBendPointsVisible(bool visible);

    bool rearrangeSelectedNodes();

    void toggleSelectedNodesEnabled();

    void getNodeSet(const NodesGuiList& nodeList, std::set<NodeGuiPtr>& nodeSet);
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphPrivate_h

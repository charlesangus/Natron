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

#include "DopeSheet.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Qt includes
#include <QDebug>
#include <QItemSelectionModel>
#include <QSignalBlocker>
#include <QSize>
#include <QTreeWidget>
#include <QtEvents>

// Natron includes
#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Time/AppendClip.h"
#include "Engine/Nodes/Time/FrameRange.h"
#include "Engine/Nodes/Time/Retime.h"
#include "Engine/Nodes/Time/TimeOffset.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/CurveEditorUndoRedo.h"
#include "Gui/CurveGui.h"
#include "Gui/DockablePanel.h"
#include "Gui/DopeSheetEditor.h"
#include "Gui/DopeSheetEditorUndoRedo.h"
#include "Gui/DopeSheetHierarchyView.h"
#include "Gui/DopeSheetView.h"
#include "Gui/Gui.h"
#include "Gui/KnobGui.h"
#include "Gui/Menu.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/UndoGesture.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

typedef std::map<KnobIWPtr, KnobGui *> KnobsAndGuis;
typedef std::pair<QTreeWidgetItem*, DSNodePtr> TreeItemAndDSNode;

////////////////////////// Helpers //////////////////////////

bool
nodeHasAnimation(const NodeGuiPtr &nodeGui)
{
    const KnobsVec &knobs = nodeGui->getNode()->getKnobs();

    for (KnobsVec::const_iterator it = knobs.begin();
         it != knobs.end();
         ++it) {
        KnobIPtr knob = *it;

        if ( knob->hasAnimation() ) {
            return true;
        }
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (helper && helper->hasAnimatedDriver()) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
itemKnobHasKeys(const KnobIPtr& knob)
{
    for (int d = 0; d < knob->getDimension(); ++d) {
        CurvePtr curve = knob->getCurve(ViewIdx(0), d, true);
        if (curve && (curve->getKeyFramesCount() > 0)) {
            return true;
        }
    }

    return false;
}

bool
nodeCanAnimate(const NodePtr &node)
{
    const KnobsVec &knobs = node->getKnobs();

    for (KnobsVec::const_iterator it = knobs.begin();
         it != knobs.end();
         ++it) {
        KnobIPtr knob = *it;

        if ( knob->isAnimationEnabled() ) {
            return true;
        }
    }

    return false;
}

QTreeWidgetItem *
createKnobNameItem(const QString &text,
                   DopeSheetItemType itemType,
                   int dimension,
                   QTreeWidgetItem *parent)
{
    QTreeWidgetItem *ret = new QTreeWidgetItem;

    if (parent) {
        parent->addChild(ret);
    }

    ret->setData(0, QT_ROLE_CONTEXT_TYPE, itemType);

    ret->setData(0, QT_ROLE_CONTEXT_DIM, dimension);


    ret->setText(0, text);

    if (itemType >= eDopeSheetItemTypeKnobRoot) {
        ret->setFlags(ret->flags() & ~Qt::ItemIsDragEnabled & ~Qt::ItemIsDropEnabled);
    }

    return ret;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT


////////////////////////// DopeSheet //////////////////////////

class DopeSheetPrivate
{
public:
    DopeSheetPrivate(DopeSheetEditor* editor,
                     DopeSheet *qq);
    ~DopeSheetPrivate();

    /* functions */
    Node* getNearestTimeFromOutputs(Node* node) const;
    Node* getNearestReaderFromInputs(Node* node) const;
    void getInputsConnected_recursive(Node* node, std::unordered_set<Node*>* visited, std::vector<DSNodePtr>* result) const;

    void pushUndoCommand(QUndoCommand* cmd, const UndoScope& scope);

    DSNodePtr findItemKnobOwner(const KnobI* knob) const;
    DSKnobPtr findRegisteredItemRow(const KnobIPtr& knob, int dimension);
    DSKnobPtr findNodeKnobRow(const KnobI* knob);
    void markKeyTimesStale(QTreeWidgetItem* row) const;
    void syncItemRows(const DSNodePtr& dsNode);
    void queueUnkeyedRowRemoval(const KnobIPtr& knob);
    void removeUnkeyedItemKnobRows();

    /* attributes */
    DopeSheet *q_ptr;
    DSTreeItemNodeMap treeItemNodeMap;
    // The keys of treeItemNodeMap whose row is each node's, in that map's order.
    std::unordered_map<const NodeGui*, std::set<QTreeWidgetItem*>> treeItemsByNodeGui;
    DopeSheetSelectionModel* selectionModel;
    std::vector<DopeSheetKey> keyframesClipboard;
    TimeLinePtr timeline;
    DopeSheetEditor* editor;
    UndoGesture editGesture;
    // Keyed by each stroke's Lifetime frame knob, so a frame change finds its row directly.
    std::unordered_map<const KnobI*, DSKnobWPtr> paintedFrameRows;
    // Roto item rows by shape and by (knob, dimension), so a key change finds its row without
    // walking every node's rows.
    std::unordered_map<const Bezier*, DSKnobWPtr> shapeRows;
    std::map<std::pair<const KnobI*, int>, DSKnobWPtr> itemKnobRows;
    // The top row of each node's own knob
    std::unordered_map<const KnobI*, DSKnobWPtr> nodeKnobRows;
    // Item knobs that lost their last key. Their rows go on a later turn of the event loop:
    // whoever removed the key may still hold their row, and a key put back before then keeps it.
    std::vector<KnobIWPtr> unkeyedItemKnobs;
    bool unkeyedRemovalQueued;
};

DopeSheetPrivate::DopeSheetPrivate(DopeSheetEditor* editor,
                                   DopeSheet* qq)
    : q_ptr(qq)
    , treeItemNodeMap()
    , treeItemsByNodeGui()
    , selectionModel(new DopeSheetSelectionModel(qq))
    , keyframesClipboard()
    , timeline()
    , editor(editor)
    , editGesture()
    , paintedFrameRows()
    , shapeRows()
    , itemKnobRows()
    , nodeKnobRows()
    , unkeyedItemKnobs()
    , unkeyedRemovalQueued(false)
{
}

DopeSheetPrivate::~DopeSheetPrivate()
{
    delete selectionModel;
}

DSKnobPtr
DopeSheetPrivate::findRegisteredItemRow(const KnobIPtr& knob,
                                        int dimension)
{
    std::map<std::pair<const KnobI*, int>, DSKnobWPtr>::iterator found = itemKnobRows.find(std::make_pair(knob.get(), dimension));
    if (found == itemKnobRows.end()) {
        return DSKnobPtr();
    }
    DSKnobPtr row = found->second.lock();
    // A knob freed and another allocated at its address must not reach the old row.
    if (row && (row->getInternalKnob() == knob) && (row->getDimension() == dimension)) {
        return row;
    }
    itemKnobRows.erase(found);

    return DSKnobPtr();
}

DSKnobPtr
DopeSheetPrivate::findNodeKnobRow(const KnobI* knob)
{
    std::unordered_map<const KnobI*, DSKnobWPtr>::iterator found = nodeKnobRows.find(knob);
    if (found == nodeKnobRows.end()) {
        return DSKnobPtr();
    }
    DSKnobPtr row = found->second.lock();
    // A knob freed and another allocated at its address must not reach the old row.
    if (row && (row->getInternalKnob().get() == knob)) {
        return row;
    }
    nodeKnobRows.erase(found);

    return DSKnobPtr();
}

void
DopeSheetPrivate::markKeyTimesStale(QTreeWidgetItem* row) const
{
    DSNodePtr dsNode = row ? q_ptr->findParentDSNode(row) : DSNodePtr();
    if (dsNode) {
        dsNode->markKeyTimesStale(row);
    }
}

DSNodePtr
DopeSheetPrivate::findItemKnobOwner(const KnobI* knob) const
{
    for (DSTreeItemNodeMap::const_iterator it = treeItemNodeMap.begin(); it != treeItemNodeMap.end(); ++it) {
        if (it->second->ownsItemKnob(knob)) {
            return it->second;
        }
    }

    return DSNodePtr();
}

void
DopeSheetPrivate::syncItemRows(const DSNodePtr& dsNode)
{
    std::vector<QTreeWidgetItem*> addedOrMoved;
    if (dsNode->syncItemRows(&addedOrMoved)) {
        selectionModel->pruneExpiredKeys();
    }
    Q_EMIT q_ptr->itemRowsRebuilt(dsNode.get(), addedOrMoved);
    Q_EMIT q_ptr->modelChanged();
}

void
DopeSheetPrivate::queueUnkeyedRowRemoval(const KnobIPtr& knob)
{
    unkeyedItemKnobs.push_back(knob);
    if (unkeyedRemovalQueued) {
        return;
    }
    unkeyedRemovalQueued = true;
    QMetaObject::invokeMethod(q_ptr, [this]() { removeUnkeyedItemKnobRows(); }, Qt::QueuedConnection);
}

void
DopeSheetPrivate::removeUnkeyedItemKnobRows()
{
    unkeyedRemovalQueued = false;
    std::vector<KnobIWPtr> knobs;
    knobs.swap(unkeyedItemKnobs);

    std::vector<std::pair<DSNodePtr, std::vector<QTreeWidgetItem*>>> removed;
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobIPtr knob = knobs[i].lock();
        DSNodePtr owner = knob ? findItemKnobOwner(knob.get()) : DSNodePtr();
        QTreeWidgetItem* itemRow = owner ? owner->removeUnkeyedItemKnobRows(knob) : nullptr;
        if (!itemRow) {
            continue;
        }
        std::size_t n = 0;
        while ((n < removed.size()) && (removed[n].first != owner)) {
            ++n;
        }
        if (n == removed.size()) {
            removed.push_back(std::make_pair(owner, std::vector<QTreeWidgetItem*>()));
        }
        std::vector<QTreeWidgetItem*>& rows = removed[n].second;
        if (std::find(rows.begin(), rows.end(), itemRow) == rows.end()) {
            rows.push_back(itemRow);
        }
    }
    if (removed.empty()) {
        return;
    }
    selectionModel->pruneExpiredKeys();
    for (std::size_t n = 0; n < removed.size(); ++n) {
        Q_EMIT q_ptr->itemRowsRebuilt(removed[n].first.get(), removed[n].second);
    }
    Q_EMIT q_ptr->modelChanged();
}

void
DopeSheetPrivate::pushUndoCommand(QUndoCommand* cmd,
                                  const UndoScope& scope)
{
    if (editor) {
        editor->pushUndoCommand(cmd, scope);
    } else {
        delete cmd;
    }
}

namespace {
void
touchKey(UndoScope* scope,
         const DopeSheetKey& key)
{
    DSKnobPtr knob = key.getContext();

    if (!knob) {
        return;
    }
    // An item's knobs and shape have no holder; the host node owns their edits.
    RotoItemPtr item = knob->getRotoItem();
    RotoCurveContextPtr context = item ? item->getContext() : RotoCurveContextPtr();
    if (context) {
        scope->touchNode(context->getNode());
    } else {
        scope->touchKnob(knob->getInternalKnob());
    }
}

void
addDriverKnob(std::list<KnobIPtr>* knobs,
              const DopeSheetKey& key)
{
    DSKnobPtr context = key.getContext();
    KnobIPtr knob = context && context->getDriverCurve() ? context->getInternalKnob() : KnobIPtr();

    if (knob && (std::find(knobs->begin(), knobs->end(), knob) == knobs->end())) {
        knobs->push_back(knob);
    }
}

// Edits of driver keys swap in new drivers; the wrapper restores them on undo.
QUndoCommand*
wrapDriverEdits(QUndoCommand* cmd,
                const DopeSheetKeyPtrList& keys)
{
    std::list<KnobIPtr> knobs;

    for (DopeSheetKeyPtrList::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        addDriverKnob(&knobs, **it);
    }

    return knobs.empty() ? cmd : new DriverCurveEditCommand(cmd, knobs);
}

QUndoCommand*
wrapDriverEdits(QUndoCommand* cmd,
                const std::vector<DopeSheetKey>& keys)
{
    std::list<KnobIPtr> knobs;

    for (std::vector<DopeSheetKey>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        addDriverKnob(&knobs, *it);
    }

    return knobs.empty() ? cmd : new DriverCurveEditCommand(cmd, knobs);
}

// Keys are pasted into knob curves only.
void
removeDriverRows(std::list<DSKnobPtr>* knobs)
{
    for (std::list<DSKnobPtr>::iterator it = knobs->begin(); it != knobs->end();) {
        if ((*it)->getDriverCurve()) {
            it = knobs->erase(it);
        } else {
            ++it;
        }
    }
}

UndoScope
scopeForKeys(const DopeSheetKeyPtrList& keys)
{
    UndoScope scope;

    for (DopeSheetKeyPtrList::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        touchKey(&scope, **it);
    }
    scope.ownByOnlyTouched();

    return scope;
}

UndoScope
scopeForKeys(const std::vector<DopeSheetKey>& keys)
{
    UndoScope scope;

    for (std::vector<DopeSheetKey>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        touchKey(&scope, *it);
    }
    scope.ownByOnlyTouched();

    return scope;
}

UndoScope
scopeForNode(const NodePtr& node)
{
    UndoScope scope;

    scope.touchNode(node);
    scope.ownByOnlyTouched();

    return scope;
}
} // anon namespace

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
isTimeNodePluginID(const std::string& pluginID)
{
    return (pluginID == PLUGINID_NATRON_RETIME)
        || (pluginID == PLUGINID_NATRON_TIMEOFFSET)
        || (pluginID == PLUGINID_NATRON_FRAMERANGE)
        || (pluginID == PLUGINID_NATRON_APPENDCLIP);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

// Iterative, so that a long chain cannot overflow the stack; the visit order is the depth-first
// order of the outputs, and the first time node reached wins.
Node*
DopeSheetPrivate::getNearestTimeFromOutputs(Node* start) const
{
    struct Frame {
        NodesWList::const_iterator it, end;
    };

    std::unordered_set<Node*> visited;
    std::vector<Frame> stack;
    visited.insert(start);
    const NodesWList& startOutputs = start->getGuiOutputs();
    stack.push_back(Frame { startOutputs.begin(), startOutputs.end() });
    while (!stack.empty()) {
        Frame& frame = stack.back();
        if (frame.it == frame.end) {
            stack.pop_back();
            continue;
        }
        NodePtr output = (frame.it++)->lock();
        if (!output) {
            continue;
        }
        if (isTimeNodePluginID(output->getPluginID())) {
            return output.get();
        }
        if (visited.insert(output.get()).second) {
            const NodesWList& outputs = output->getGuiOutputs();
            stack.push_back(Frame { outputs.begin(), outputs.end() });
        }
    }

    return 0;
}

Node*
DopeSheetPrivate::getNearestReaderFromInputs(Node* start) const
{
    struct Frame {
        Node* node;
        std::size_t next;
    };

    std::unordered_set<Node*> visited;
    std::vector<Frame> stack;
    visited.insert(start);
    stack.push_back(Frame { start, 0 });
    while (!stack.empty()) {
        Frame& frame = stack.back();
        const std::vector<NodeWPtr>& inputs = frame.node->getGuiInputs();
        if (frame.next >= inputs.size()) {
            stack.pop_back();
            continue;
        }
        NodePtr input = inputs[frame.next++].lock();
        if (!input) {
            continue;
        }
        if (input->getPluginID() == PLUGINID_NATRON_READ) {
            return input.get();
        }
        if (visited.insert(input.get()).second) {
            stack.push_back(Frame { input.get(), 0 });
        }
    }

    return NULL;
}

void
DopeSheetPrivate::getInputsConnected_recursive(Node* node,
                                               std::unordered_set<Node*>* visited,
                                               std::vector<DSNodePtr>* result) const
{
    const std::vector<NodeWPtr> &inputs = node->getGuiInputs();

    for (std::vector<NodeWPtr>::const_iterator it = inputs.begin(); it != inputs.end(); ++it) {
        NodePtr input = it->lock();

        if (!input || !visited->insert(input.get()).second) {
            continue;
        }

        DSNodePtr dsNode = q_ptr->findDSNode( input.get() );

        if (dsNode) {
            result->push_back(dsNode);
        }

        getInputsConnected_recursive(input.get(), visited, result);
    }
}

DopeSheet::DopeSheet(Gui *gui,
                     DopeSheetEditor* editor,
                     const TimeLinePtr &timeline)
    : _imp( new DopeSheetPrivate(editor, this) )
{
    Q_UNUSED(gui);
    _imp->timeline = timeline;

    // Every change to the keys or rows of a curve-context item is announced by one of these
    // before the next paint, which is when the stale key times are recounted.
    QObject::connect(this, &DopeSheet::keyframeSetOrRemoved, this, [this](DSKnob* dsKnob) {
        _imp->markKeyTimesStale(dsKnob ? dsKnob->getTreeItem() : nullptr);
    });
    QObject::connect(this, &DopeSheet::itemRowsRebuilt, this, [](DSNode* dsNode, const std::vector<QTreeWidgetItem*>& addedOrMoved) {
        for (std::size_t i = 0; i < addedOrMoved.size(); ++i) {
            dsNode->markKeyTimesStale(addedOrMoved[i]);
        }
    });
}

DopeSheet::~DopeSheet()
{
    _imp->treeItemNodeMap.clear();
    _imp->treeItemsByNodeGui.clear();
}

DSTreeItemNodeMap
DopeSheet::getItemNodeMap() const
{
    return _imp->treeItemNodeMap;
}

void
DopeSheet::addNode(NodeGuiPtr nodeGui)
{
    // Determinate the node type
    // It will be useful to identify and sort tree items
    DopeSheetItemType nodeType = eDopeSheetItemTypeCommon;
    NodePtr node = nodeGui->getNode();

    //Don't add to the dopesheet nodes that are used by Natron internally (such as rotopaint nodes or file dialog preview nodes)
    if ( !node || !node->getGroup() ) {
        return;
    }

    EffectInstancePtr effectInstance = node->getEffectInstance();
    std::string pluginID = node->getPluginID();

    if (pluginID == PLUGINID_NATRON_READ) {
        nodeType = eDopeSheetItemTypeReader;
    } else if (effectInstance->getPluginID() == PLUGINID_NATRON_GROUP) {
        nodeType = eDopeSheetItemTypeGroup;
    } else if (pluginID == PLUGINID_NATRON_RETIME) {
        nodeType = eDopeSheetItemTypeRetime;
    } else if (pluginID == PLUGINID_NATRON_TIMEOFFSET) {
        nodeType = eDopeSheetItemTypeTimeOffset;
    } else if (pluginID == PLUGINID_NATRON_FRAMERANGE) {
        nodeType = eDopeSheetItemTypeFrameRange;
    } else if (pluginID == PLUGINID_NATRON_APPENDCLIP) {
        nodeType = eDopeSheetItemTypeAppendClip;
    }

    // Discard specific nodes
    if (nodeType == eDopeSheetItemTypeCommon) {
        if (actsAsGroupInput(effectInstance.get()) || dynamic_cast<GroupOutput*>(effectInstance.get())) {
            return;
        }

        if ( node->getKnobs().empty() ) {
            return;
        }

        if ( !nodeCanAnimate(node) ) {
            return;
        }
    }

    nodeGui->ensurePanelCreated();

    DSNodePtr dsNode = createDSNode(nodeGui, nodeType);

    if (_imp->treeItemNodeMap.insert(TreeItemAndDSNode(dsNode->getTreeItem(), dsNode)).second) {
        _imp->treeItemsByNodeGui[dsNode->getNodeGui().get()].insert(dsNode->getTreeItem());
    }

    Q_EMIT nodeAdded( dsNode.get() );
} // DopeSheet::addNode

void
DopeSheet::removeNode(NodeGui *node)
{
    std::unordered_map<const NodeGui*, std::set<QTreeWidgetItem*>>::iterator rows = _imp->treeItemsByNodeGui.find(node);
    if (rows == _imp->treeItemsByNodeGui.end()) {
        return;
    }
    // A row only holds its node weakly, so one indexed under this address may be another node's
    // that was destroyed there before.
    DSTreeItemNodeMap::iterator toRemove = _imp->treeItemNodeMap.end();
    while (!rows->second.empty() && (toRemove == _imp->treeItemNodeMap.end())) {
        DSTreeItemNodeMap::iterator row = _imp->treeItemNodeMap.find(*rows->second.begin());
        rows->second.erase(rows->second.begin());
        if ((row != _imp->treeItemNodeMap.end()) && (row->second->getNodeGui().get() == node)) {
            toRemove = row;
        }
    }
    if (rows->second.empty()) {
        _imp->treeItemsByNodeGui.erase(rows);
    }
    if ( toRemove == _imp->treeItemNodeMap.end() ) {
        return;
    }

    DSNodePtr dsNode = (*toRemove).second;

    std::unordered_set<const DSKnob*> paintedRows;
    const DSTreeItemKnobMap& knobRows = dsNode->getItemKnobMap();
    for (DSTreeItemKnobMap::const_iterator it = knobRows.begin(); it != knobRows.end(); ++it) {
        if (it->second->isPaintedFrame()) {
            paintedRows.insert(it->second.get());
        }
    }
    unregisterPaintedFrameRows(paintedRows);
    for (DSTreeItemKnobMap::const_iterator it = knobRows.begin(); it != knobRows.end(); ++it) {
        unregisterItemRow(it->second);
    }
    const std::vector<DSKnobPtr>& nodeKnobRows = dsNode->getNodeKnobRows();
    for (std::size_t i = 0; i < nodeKnobRows.size(); ++i) {
        KnobIPtr knob = nodeKnobRows[i]->getInternalKnob();
        std::unordered_map<const KnobI*, DSKnobWPtr>::iterator it = knob ? _imp->nodeKnobRows.find(knob.get()) : _imp->nodeKnobRows.end();
        if ((it != _imp->nodeKnobRows.end()) && (it->second.lock() == nodeKnobRows[i])) {
            _imp->nodeKnobRows.erase(it);
        }
    }

    _imp->selectionModel->onNodeAboutToBeRemoved(dsNode);

    Q_EMIT nodeAboutToBeRemoved( dsNode.get() );

    _imp->treeItemNodeMap.erase(toRemove);
}

DSNodePtr DopeSheet::mapNameItemToDSNode(QTreeWidgetItem *nodeTreeItem) const
{
    DSTreeItemNodeMap::const_iterator dsNodeIt = _imp->treeItemNodeMap.find(nodeTreeItem);

    if ( dsNodeIt != _imp->treeItemNodeMap.end() ) {
        return (*dsNodeIt).second;
    }

    return DSNodePtr();
}

DSKnobPtr DopeSheet::mapNameItemToDSKnob(QTreeWidgetItem *knobTreeItem) const
{
    DSKnobPtr ret;
    DSNodePtr dsNode = findParentDSNode(knobTreeItem);

    if (!dsNode) {
        return ret;
    }
    const DSTreeItemKnobMap& knobRows = dsNode->getItemKnobMap();
    DSTreeItemKnobMap::const_iterator clickedDSKnob = knobRows.find(knobTreeItem);

    if ( clickedDSKnob == knobRows.end() ) {
        ret.reset();
    } else {
        ret = clickedDSKnob->second;
    }

    return ret;
}

DSNodePtr DopeSheet::findParentDSNode(QTreeWidgetItem *treeItem) const
{
    QTreeWidgetItem *itemIt = treeItem;
    DSTreeItemNodeMap::const_iterator clickedDSNode = _imp->treeItemNodeMap.find(itemIt);

    while ( clickedDSNode == _imp->treeItemNodeMap.end() ) {
        if (!itemIt) {
            return DSNodePtr();
        }

        itemIt = itemIt->parent();
        clickedDSNode = _imp->treeItemNodeMap.find(itemIt);
    }

    return (*clickedDSNode).second;
}

DSNodePtr DopeSheet::findDSNode(Node *node) const
{
    for (DSTreeItemNodeMap::const_iterator it = _imp->treeItemNodeMap.begin();
         it != _imp->treeItemNodeMap.end();
         ++it) {
        DSNodePtr dsNode = (*it).second;

        if (dsNode->getInternalNode().get() == node) {
            return dsNode;
        }
    }

    return DSNodePtr();
}

DSNodePtr DopeSheet::findDSNode(const KnobIPtr &knob) const
{
    if (!knob) {
        return DSNodePtr();
    }
    DSKnobPtr row = _imp->findNodeKnobRow(knob.get());
    if (!row) {
        row = _imp->findRegisteredItemRow(knob, (knob->getDimension() > 1) ? -1 : 0);
    }

    return row ? findParentDSNode(row->getTreeItem()) : DSNodePtr();
}

DSKnobPtr DopeSheet::findDSKnob(const KnobGui* knobGui) const
{
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
    DSKnobPtr row = knob ? _imp->findNodeKnobRow(knob.get()) : DSKnobPtr();

    return (row && (row->getKnobGui().get() == knobGui)) ? row : DSKnobPtr();
}

DSKnobPtr
DopeSheet::findShapeDSKnob(const Bezier* bezier) const
{
    if (!bezier) {
        return DSKnobPtr();
    }
    std::unordered_map<const Bezier*, DSKnobWPtr>::iterator found = _imp->shapeRows.find(bezier);
    if (found != _imp->shapeRows.end()) {
        DSKnobPtr row = found->second.lock();
        // A shape freed and another allocated at its address must not reach the old row.
        if (row && (row->getBezier().get() == bezier)) {
            return row;
        }
        _imp->shapeRows.erase(found);
    }

    return DSKnobPtr();
}

bool
DopeSheet::isPartOfGroup(DSNode *dsNode) const
{
    NodeGroupPtr parentGroup = std::dynamic_pointer_cast<NodeGroup>( dsNode->getInternalNode()->getGroup() );

    return bool(parentGroup);
}

DSNodePtr DopeSheet::getGroupDSNode(DSNode *dsNode) const
{
    NodeGroupPtr parentGroup = std::dynamic_pointer_cast<NodeGroup>( dsNode->getInternalNode()->getGroup() );
    DSNodePtr parentGroupDSNode;

    if (parentGroup) {
        parentGroupDSNode = findDSNode( parentGroup->getNode().get() );
    }

    return parentGroupDSNode;
}

std::vector<DSNodePtr> DopeSheet::getImportantNodes(DSNode *dsNode) const
{
    std::vector<DSNodePtr> ret;
    DopeSheetItemType nodeType = dsNode->getItemType();

    if (nodeType == eDopeSheetItemTypeGroup) {
        NodeGroup *nodeGroup = dsNode->getInternalNode()->isEffectGroup();
        assert(nodeGroup);

        NodesList nodes = nodeGroup->getNodes();
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            NodePtr childNode = (*it);
            DSNodePtr isInDopeSheet = findDSNode( childNode.get() );
            if (isInDopeSheet) {
                ret.push_back(isInDopeSheet);
            }
        }
    } else if ( dsNode->isTimeNode() ) {
        std::unordered_set<Node*> visited;
        visited.insert(dsNode->getInternalNode().get());
        _imp->getInputsConnected_recursive(dsNode->getInternalNode().get(), &visited, &ret);
    }


    return ret;
}

/**
 * @brief DopeSheet::getNearestRetimeFromOutputs
 *
 * Returns the first Retime node connected in output with 'dsNode' in the node graph.
 */
DSNodePtr DopeSheet::getNearestTimeNodeFromOutputs(DSNode *dsNode) const
{
    Node* timeNode = _imp->getNearestTimeFromOutputs(dsNode->getInternalNode().get());

    return findDSNode(timeNode);
}

Node *
DopeSheet::getNearestReader(DSNode *timeNode) const
{
    assert( timeNode->isTimeNode() );
    Node* nearestReader = _imp->getNearestReaderFromInputs(timeNode->getInternalNode().get());

    return nearestReader;
}

DopeSheetSelectionModel *
DopeSheet::getSelectionModel() const
{
    return _imp->selectionModel;
}

DopeSheetEditor*
DopeSheet::getEditor() const
{
    return _imp->editor;
}

void
DopeSheet::deleteSelectedKeyframes()
{
    if ( _imp->selectionModel->isEmpty() ) {
        return;
    }

    std::vector<DopeSheetKey> toRemove;
    std::vector<DopeSheetKey> kept;
    {
        std::vector<DopeSheetKey> selected = _imp->selectionModel->getKeyframesSelectionCopy();
        for (std::vector<DopeSheetKey>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
            if (it->isDisplayOnly()) {
                kept.push_back(*it);
            } else {
                toRemove.push_back(*it);
            }
        }
    }
    if (toRemove.empty()) {
        return;
    }

    _imp->selectionModel->makeSelection(kept, std::vector<DSNodePtr>(), DopeSheetSelectionModel::SelectionTypeClear);

    _imp->pushUndoCommand(wrapDriverEdits(new DSRemoveKeysCommand(toRemove, _imp->editor), toRemove), scopeForKeys(toRemove));
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct SortIncreasingFunctor
{
    bool operator() (const DopeSheetKeyPtr& lhs,
                     const DopeSheetKeyPtr& rhs)
    {
        DSKnobPtr leftKnobDs = lhs->getContext();
        DSKnobPtr rightKnobDs = rhs->getContext();

        if ( leftKnobDs.get() < rightKnobDs.get() ) {
            return true;
        } else if ( leftKnobDs.get() > rightKnobDs.get() ) {
            return false;
        } else {
            return lhs->key.getTime() < rhs->key.getTime();
        }
    }
};

struct SortDecreasingFunctor
{
    bool operator() (const DopeSheetKeyPtr& lhs,
                     const DopeSheetKeyPtr& rhs)
    {
        DSKnobPtr leftKnobDs = lhs->getContext();
        DSKnobPtr rightKnobDs = rhs->getContext();

        assert(leftKnobDs && rightKnobDs);
        if ( leftKnobDs.get() < rightKnobDs.get() ) {
            return true;
        } else if ( leftKnobDs.get() > rightKnobDs.get() ) {
            return false;
        } else {
            return lhs->key.getTime() > rhs->key.getTime();
        }
    }
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
DopeSheet::beginEditGesture()
{
    _imp->editGesture.begin();
}

void
DopeSheet::endEditGesture()
{
    _imp->editGesture.end();
}

void
DopeSheet::moveSelectedKeysAndNodes(double dt)
{
    DopeSheetKeyPtrList selectedKeyframes;
    std::vector<DSNodePtr> selectedNodes;

    _imp->selectionModel->getCurrentSelection(&selectedKeyframes, &selectedNodes);

    ///Constraint dt according to keyframe positions
    double maxLeft = std::numeric_limits<int>::min();
    double maxRight = std::numeric_limits<int>::max();
    std::vector<DopeSheetKeyPtr> vect;
    for (DopeSheetKeyPtrList::iterator it = selectedKeyframes.begin(); it != selectedKeyframes.end(); ++it) {
        DSKnobPtr knobDs = (*it)->getContext();
        if (!knobDs || (*it)->isDisplayOnly()) {
            continue;
        }
        // Read through the row so shape keys clamp the same way as knob keys.
        const KeyFrameSet keys = knobDs->getKeyFrames(knobDs->getDimension());
        const KeyFrame thisKey((*it)->key.getTime(), 0.);
        KeyFrameSet::const_iterator next = keys.upper_bound(thisKey);
        if (next != keys.end()) {
            if (!_imp->selectionModel->keyframeIsSelected(knobDs, *next)) {
                double diff = next->getTime() - (*it)->key.getTime() - 1;
                maxRight = std::max( 0., std::min(diff, maxRight) );
            }
        }
        KeyFrameSet::const_iterator prev = keys.lower_bound(thisKey);
        if (prev != keys.begin()) {
            --prev;
            if (!_imp->selectionModel->keyframeIsSelected(knobDs, *prev)) {
                double diff = prev->getTime() - (*it)->key.getTime() + 1;
                maxLeft = std::min( 0., std::max(diff, maxLeft) );
            }
        }
        vect.push_back(*it);
    }
    dt = std::min(dt, maxRight);
    dt = std::max(dt, maxLeft);
    if (dt == 0) {
        return;
    }
    if (vect.empty() && selectedNodes.empty()) {
        return;
    }

    //Keyframes must be sorted in order according to the user movement otherwise if keyframes are next to each other we might override
    //another keyframe.
    //Can only call sort on random iterators
    if (dt < 0) {
        std::sort( vect.begin(), vect.end(), SortIncreasingFunctor() );
    } else {
        std::sort( vect.begin(), vect.end(), SortDecreasingFunctor() );
    }
    selectedKeyframes.clear();
    for (std::vector<DopeSheetKeyPtr>::iterator it = vect.begin(); it != vect.end(); ++it) {
        selectedKeyframes.push_back(*it);
    }

    UndoScope scope;
    for (DopeSheetKeyPtrList::const_iterator it = selectedKeyframes.begin(); it != selectedKeyframes.end(); ++it) {
        touchKey(&scope, **it);
    }
    for (std::vector<DSNodePtr>::const_iterator it = selectedNodes.begin(); it != selectedNodes.end(); ++it) {
        scope.touchNode((*it)->getInternalNode());
    }
    scope.ownByOnlyTouched();
    DSMoveKeysAndNodesCommand* cmd = new DSMoveKeysAndNodesCommand(selectedKeyframes, selectedNodes, dt, _imp->editor);
    cmd->setGestureKey(_imp->editGesture.key());
    _imp->pushUndoCommand(wrapDriverEdits(cmd, selectedKeyframes), scope);
} // DopeSheet::moveSelectedKeysAndNodes

void
DopeSheet::trimReaderLeft(const DSNodePtr &reader,
                          double newFirstFrame)
{
    NodePtr node = reader->getInternalNode();

    KnobIntBase *firstFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameFirstFrame).get() );
    assert(firstFrameKnob);
    KnobIntBase *lastFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameLastFrame).get() );
    assert(lastFrameKnob);
    KnobIntBase *originalFrameRangeKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameOriginalFrameRange).get() );
    assert(originalFrameRangeKnob);


    int firstFrame = firstFrameKnob->getValue();
    int lastFrame = lastFrameKnob->getValue();
    int originalFirstFrame = originalFrameRangeKnob->getValue();

    newFirstFrame = std::max( (double)newFirstFrame, (double)originalFirstFrame );
    newFirstFrame = std::min( (double)lastFrame, newFirstFrame );
    if (newFirstFrame == firstFrame) {
        return;
    }

    DSLeftTrimReaderCommand* cmd = new DSLeftTrimReaderCommand(reader, firstFrame, newFirstFrame);
    cmd->setGestureKey(_imp->editGesture.key());
    _imp->pushUndoCommand(cmd, scopeForNode(reader->getInternalNode()));
}

void
DopeSheet::trimReaderRight(const DSNodePtr &reader,
                           double newLastFrame)
{
    NodePtr node = reader->getInternalNode();

    KnobIntBase *firstFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameFirstFrame).get() );
    assert(firstFrameKnob);
    KnobIntBase *lastFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameLastFrame).get() );
    assert(lastFrameKnob);
    KnobIntBase *originalFrameRangeKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameOriginalFrameRange).get() );
    assert(originalFrameRangeKnob);

    int firstFrame = firstFrameKnob->getValue();
    int lastFrame = lastFrameKnob->getValue();
    int originalLastFrame = originalFrameRangeKnob->getValue(1);

    newLastFrame = std::min( (double)newLastFrame, (double)originalLastFrame );
    newLastFrame = std::max( (double)firstFrame, newLastFrame );
    if (newLastFrame == lastFrame) {
        return;
    }

    DSRightTrimReaderCommand* cmd = new DSRightTrimReaderCommand(reader, lastFrame, newLastFrame, _imp->editor);
    cmd->setGestureKey(_imp->editGesture.key());
    _imp->pushUndoCommand(cmd, scopeForNode(node));
}

void
DopeSheet::trimFrameRange(const DSNodePtr& frameRange,
                          bool lastEnd,
                          double newFrame)
{
    NodePtr node = frameRange->getInternalNode();
    KnobIntPtr firstFrameKnob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kFrameRangeParamFirstFrame));
    KnobIntPtr lastFrameKnob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kFrameRangeParamLastFrame));
    if (!firstFrameKnob || !lastFrameKnob) {
        return;
    }
    const int first = firstFrameKnob->getValue();
    const int last = lastFrameKnob->getValue();
    const int oldFrame = lastEnd ? last : first;
    int frame = (int)std::floor(newFrame + 0.5);
    frame = lastEnd ? std::max(frame, first) : std::min(frame, last);
    if (frame == oldFrame) {
        return;
    }

    DSTrimFrameRangeCommand* cmd = new DSTrimFrameRangeCommand(frameRange, lastEnd, oldFrame, frame);
    cmd->setGestureKey(_imp->editGesture.key());
    _imp->pushUndoCommand(cmd, scopeForNode(node));
}

bool
DopeSheet::canSlipReader(const DSNodePtr &reader) const
{
    NodePtr node = reader->getInternalNode();

    KnobIntBase *firstFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameFirstFrame).get() );
    assert(firstFrameKnob);
    KnobIntBase *lastFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameLastFrame).get() );
    assert(lastFrameKnob);
    KnobIntBase *originalFrameRangeKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameOriginalFrameRange).get() );
    assert(originalFrameRangeKnob);

    ///Slipping means moving the timeOffset parameter by dt and moving firstFrame and lastFrame by -dt
    ///dt is clamped (firstFrame-originalFirstFrame) and (originalLastFrame-lastFrame)

    int currentFirstFrame = firstFrameKnob->getValue();
    int currentLastFrame = lastFrameKnob->getValue();
    int originalFirstFrame = originalFrameRangeKnob->getValue(0);
    int originalLastFrame = originalFrameRangeKnob->getValue(1);

    if ( ( (currentFirstFrame - originalFirstFrame) == 0 ) && ( (currentLastFrame - originalLastFrame) == 0 ) ) {
        return false;
    }

    return true;
}

void
DopeSheet::slipReader(const DSNodePtr &reader,
                      double dt)
{
    NodePtr node = reader->getInternalNode();

    KnobIntBase *firstFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameFirstFrame).get() );
    assert(firstFrameKnob);
    KnobIntBase *lastFrameKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameLastFrame).get() );
    assert(lastFrameKnob);
    KnobIntBase *originalFrameRangeKnob = dynamic_cast<KnobIntBase *>( node->getKnobByName(kReaderParamNameOriginalFrameRange).get() );
    assert(originalFrameRangeKnob);

    ///Slipping means moving the timeOffset parameter by dt and moving firstFrame and lastFrame by -dt
    ///dt is clamped (firstFrame-originalFirstFrame) and (originalLastFrame-lastFrame)

    int currentFirstFrame = firstFrameKnob->getValue();
    int currentLastFrame = lastFrameKnob->getValue();
    int originalFirstFrame = originalFrameRangeKnob->getValue(0);
    int originalLastFrame = originalFrameRangeKnob->getValue(1);

    dt = std::min( dt, (double)(currentFirstFrame - originalFirstFrame) );
    dt = std::max( dt, (double)(currentLastFrame - originalLastFrame) );

    if (dt != 0) {
        DSSlipReaderCommand* cmd = new DSSlipReaderCommand(reader, dt, _imp->editor);
        cmd->setGestureKey(_imp->editGesture.key());
        _imp->pushUndoCommand(cmd, scopeForNode(reader->getInternalNode()));
    }
}

void
DopeSheet::copySelectedKeys()
{
    if ( _imp->selectionModel->isEmpty() ) {
        return;
    }

    _imp->keyframesClipboard.clear();

    DopeSheetKeyPtrList selectedKeyframes;
    std::vector<DSNodePtr> selectedNodes;
    _imp->selectionModel->getCurrentSelection(&selectedKeyframes, &selectedNodes);

    for (DopeSheetKeyPtrList::const_iterator it = selectedKeyframes.begin();
         it != selectedKeyframes.end();
         ++it) {
        DopeSheetKeyPtr selectedKey = (*it);

        _imp->keyframesClipboard.push_back(*selectedKey);
    }
}

void
DopeSheet::renameSelectedNode()
{
    DopeSheetKeyPtrList keys;
    std::vector<DSNodePtr> selectedNodes;

    _imp->selectionModel->getCurrentSelection(&keys, &selectedNodes);
    if ( selectedNodes.empty() || (selectedNodes.size() > 1) ) {
        Notifications::error(tr("Rename node").toStdString(), tr("You must select exactly 1 node to rename.").toStdString());

        return;
    }

    EditNodeNameDialog* dialog = new EditNodeNameDialog(selectedNodes.front()->getNodeGui(), _imp->editor);
    QPoint global = QCursor::pos();
    QSize sizeH = dialog->sizeHint();
    global.rx() -= sizeH.width() / 2;
    global.ry() -= sizeH.height() / 2;
    QPoint realPos = global;
    QObject::connect( dialog, SIGNAL(rejected()), this, SLOT(onNodeNameEditDialogFinished()) );
    QObject::connect( dialog, SIGNAL(accepted()), this, SLOT(onNodeNameEditDialogFinished()) );
    dialog->move( realPos.x(), realPos.y() );
    dialog->raise();
    dialog->show();
}

void
DopeSheet::onNodeNameEditDialogFinished()
{
    EditNodeNameDialog* dialog = qobject_cast<EditNodeNameDialog*>( sender() );

    if (dialog) {
        QDialog::DialogCode code =  (QDialog::DialogCode)dialog->result();
        if (code == QDialog::Accepted) {
            QString newName = dialog->getTypedName();
            if ( NATRON_PYTHON_NAMESPACE::isKeyword(newName.toStdString()) ) {
                Notifications::error(dialog->getNode()->getNode()->getLabel(), newName.toStdString() + " is a Python keyword");
            } else {
                QString oldName = QString::fromUtf8( dialog->getNode()->getNode()->getLabel().c_str() );
                _imp->pushUndoCommand(new RenameNodeUndoRedoCommand(dialog->getNode(), oldName, newName), scopeForNode(dialog->getNode()->getNode()));
            }
        }
        dialog->deleteLater();
    }
}

void
DopeSheet::pasteKeys(bool relative)
{
    pasteKeys(_imp->keyframesClipboard, relative);
}

void
DopeSheet::pasteKeys(const std::vector<DopeSheetKey>& keys, bool relative)
{
    // Shape keys hold a whole shape, not a value, so they don't paste.
    std::vector<DopeSheetKey> toPaste;
    for (std::vector<DopeSheetKey>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        if (it->bezier.expired() && !it->isDisplayOnly()) {
            toPaste.push_back(*it);
        }
    }
    if (toPaste.empty()) {
        return;
    }

    std::list<DSKnobPtr> selectedKnobs;
    _imp->editor->getHierarchyView()->getSelectedDSKnobs(&selectedKnobs);
    std::list<DSKnobPtr> dstKnobs;
    for (std::list<DSKnobPtr>::const_iterator it = selectedKnobs.begin(); it != selectedKnobs.end(); ++it) {
        if (!(*it)->isShape() && !(*it)->isPaintedFrame()) {
            dstKnobs.push_back(*it);
        }
    }
    removeDriverRows(&dstKnobs);
    if (dstKnobs.empty()) {
        Notifications::warning(tr("Paste").toStdString(), tr("You must select at least one parameter dimension on the left to perform this action").toStdString());
        return;
    }
    UndoScope scope;
    for (std::list<DSKnobPtr>::const_iterator it = dstKnobs.begin(); it != dstKnobs.end(); ++it) {
        RotoItemPtr item = (*it)->getRotoItem();
        RotoCurveContextPtr context = item ? item->getContext() : RotoCurveContextPtr();
        if (context) {
            scope.touchNode(context->getNode());
        } else {
            scope.touchKnob((*it)->getInternalKnob());
        }
    }
    scope.ownByOnlyTouched();
    _imp->pushUndoCommand(new DSPasteKeysCommand(toPaste, dstKnobs, relative, _imp->editor), scope);
}

void
DopeSheet::setSelectedKeysInterpolation(KeyframeTypeEnum keyType)
{
    if ( _imp->selectionModel->isEmpty() ) {
        return;
    }

    DopeSheetKeyPtrList selectedKeyframes;
    std::vector<DSNodePtr> selectedNodes;
    _imp->selectionModel->getCurrentSelection(&selectedKeyframes, &selectedNodes);
    for (DopeSheetKeyPtrList::iterator it = selectedKeyframes.begin(); it != selectedKeyframes.end();) {
        if ((*it)->isDisplayOnly()) {
            it = selectedKeyframes.erase(it);
        } else {
            ++it;
        }
    }
    std::list<DSKeyInterpolationChange> changes;

    for (DopeSheetKeyPtrList::iterator it = selectedKeyframes.begin();
         it != selectedKeyframes.end();
         ++it) {
        DopeSheetKeyPtr keyPtr = (*it);
        const KeyTangents oldTangents = { keyPtr->key.getLeftDerivative(), keyPtr->key.getRightDerivative(),
                                          keyPtr->key.getLeftWeight(), keyPtr->key.getRightWeight() };
        DSKeyInterpolationChange change(keyPtr->key.getInterpolation(), keyType, keyPtr, oldTangents);

        changes.push_back(change);
    }

    if (changes.empty()) {
        return;
    }

    _imp->pushUndoCommand(wrapDriverEdits(new DSSetSelectedKeysInterpolationCommand(changes, _imp->editor), selectedKeyframes), scopeForKeys(selectedKeyframes));
}

void
DopeSheet::transformSelectedKeys(const Transform::Matrix3x3& transform)
{
    if ( _imp->selectionModel->isEmpty() ) {
        return;
    }
    DopeSheetKeyPtrList selectedKeyframes;
    std::vector<DSNodePtr> selectedNodes;
    _imp->selectionModel->getCurrentSelection(&selectedKeyframes, &selectedNodes);
    for (DopeSheetKeyPtrList::iterator it = selectedKeyframes.begin(); it != selectedKeyframes.end();) {
        if ((*it)->isDisplayOnly()) {
            it = selectedKeyframes.erase(it);
        } else {
            ++it;
        }
    }
    if (selectedKeyframes.empty()) {
        return;
    }

    DSTransformKeysCommand* cmd = new DSTransformKeysCommand(selectedKeyframes, transform, _imp->editor);
    cmd->setGestureKey(_imp->editGesture.key());
    _imp->pushUndoCommand(cmd, scopeForKeys(selectedKeyframes));
}

void
DopeSheet::emit_modelChanged()
{
    Q_EMIT modelChanged();
}

SequenceTime
DopeSheet::getCurrentFrame() const
{
    return _imp->timeline->currentFrame();
}

DSNodePtr DopeSheet::createDSNode(const NodeGuiPtr &nodeGui,
                                                  DopeSheetItemType itemType)
{
    // Determinate the node type
    // It will be useful to identify and sort tree items
    NodePtr node = nodeGui->getNode();
    QTreeWidgetItem *nameItem = new QTreeWidgetItem;

    nameItem->setText( 0, QString::fromUtf8( node->getLabel().c_str() ) );
    nameItem->setData(0, QT_ROLE_CONTEXT_TYPE, itemType);
    nameItem->setData(0, QT_ROLE_CONTEXT_IS_ANIMATED, true);

    DSNodePtr dsNode( new DSNode(this, itemType, nodeGui, nameItem) );

    connect(node.get(), SIGNAL(scriptNameChanged(QString)),
            this, SLOT(onNodeNameChanged(QString)));

    RotoCurveContextPtr curveContext = node->getCurveContext();
    if (curveContext) {
        connect(curveContext.get(), SIGNAL(itemInserted(int, int)),
                this, SLOT(onCurveContextItemInserted(int, int)), Qt::UniqueConnection);
        connect(curveContext.get(), SIGNAL(itemRemoved(RotoItemPtr, int)),
                this, SLOT(onCurveContextItemsChanged()), Qt::UniqueConnection);
        connect(curveContext.get(), SIGNAL(itemLabelChanged(RotoItemPtr)),
                this, SLOT(onCurveContextItemLabelChanged(RotoItemPtr)), Qt::UniqueConnection);
    }

    return dsNode;
}

void
DopeSheet::onNodeNameChanged(const QString &name)
{
    Node *node = qobject_cast<Node *>( sender() );
    DSNodePtr dsNode = findDSNode(node);

    if (dsNode) {
        dsNode->getTreeItem()->setText(0, name);
    }
}

void
DopeSheet::onKeyframeSetOrRemoved()
{
    KnobGui* k = qobject_cast<KnobGui *>( sender() );

    if (!k) {
        return;
    }
    DSKnobPtr dsKnob = findDSKnob(k);
    if (dsKnob) {
        Q_EMIT keyframeSetOrRemoved( dsKnob.get() );
    }

    Q_EMIT modelChanged();
}

void
DopeSheet::onDriverChanged()
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>(sender());
    KnobIPtr knob = handler ? handler->getKnob() : KnobIPtr();

    if (!knob) {
        return;
    }
    DSNodePtr dsNode = findDSNode(knob);
    if (dsNode) {
        const DSTreeItemKnobMap& knobRows = dsNode->getItemKnobMap();
        for (DSTreeItemKnobMap::const_iterator it = knobRows.begin(); it != knobRows.end(); ++it) {
            const DSKnobPtr& dsKnob = it->second;
            if ((dsKnob->getInternalKnob() == knob) && !dsKnob->getDriverRows().empty()) {
                Q_EMIT keyframeSetOrRemoved(dsKnob.get());
                break;
            }
        }
    }

    Q_EMIT modelChanged();
}

namespace {
DSNodePtr
findCurveContextNode(const DSTreeItemNodeMap& nodes,
                     const RotoCurveContext* context)
{
    if (!context) {
        return DSNodePtr();
    }
    for (DSTreeItemNodeMap::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        NodePtr node = it->second->getInternalNode();
        if (node && (node->getCurveContext().get() == context)) {
            return it->second;
        }
    }

    return DSNodePtr();
}
} // anon namespace

void
DopeSheet::onCurveContextItemsChanged()
{
    DSNodePtr dsNode = findCurveContextNode(_imp->treeItemNodeMap, qobject_cast<RotoCurveContext*>(sender()));

    if (dsNode) {
        _imp->syncItemRows(dsNode);
    }
}

void
DopeSheet::onCurveContextItemInserted(int indexInLayer,
                                      int /*reason*/)
{
    DSNodePtr dsNode = findCurveContextNode(_imp->treeItemNodeMap, qobject_cast<RotoCurveContext*>(sender()));

    if (!dsNode) {
        return;
    }
    std::vector<QTreeWidgetItem*> added;
    if (!dsNode->insertItemRow(indexInLayer, &added)) {
        _imp->syncItemRows(dsNode);

        return;
    }
    Q_EMIT itemRowsRebuilt(dsNode.get(), added);
    Q_EMIT modelChanged();
}

void
DopeSheet::onCurveContextItemLabelChanged(const RotoItemPtr& item)
{
    DSNodePtr dsNode = findCurveContextNode(_imp->treeItemNodeMap, qobject_cast<RotoCurveContext*>(sender()));

    if (dsNode && item) {
        dsNode->setItemRowLabel(item);
    }
}

void
DopeSheet::onShapeKeyframesChanged()
{
    Bezier* bezier = qobject_cast<Bezier*>(sender());
    DSKnobPtr dsKnob = findShapeDSKnob(bezier);

    if (dsKnob) {
        Q_EMIT keyframeSetOrRemoved(dsKnob.get());
    }
    Q_EMIT modelChanged();
}

void
DopeSheet::onPaintedFrameChanged()
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>(sender());
    KnobIPtr knob = handler ? handler->getKnob() : KnobIPtr();

    if (!knob) {
        return;
    }
    std::unordered_map<const KnobI*, DSKnobWPtr>::iterator found = _imp->paintedFrameRows.find(knob.get());
    if (found == _imp->paintedFrameRows.end()) {
        return;
    }
    DSKnobPtr row = found->second.lock();
    RotoDrawableItemPtr item = row ? std::dynamic_pointer_cast<RotoDrawableItem>(row->getRotoItem()) : RotoDrawableItemPtr();
    // A knob freed and another allocated at its address must not reach the old row.
    if (!item || (item->getLifeTimeFrameKnob() != knob)) {
        _imp->paintedFrameRows.erase(found);

        return;
    }
    Q_EMIT keyframeSetOrRemoved(row.get());
    Q_EMIT modelChanged();
}

void
DopeSheet::registerPaintedFrameRow(const KnobIPtr& frameKnob,
                                   const DSKnobPtr& row)
{
    _imp->paintedFrameRows[frameKnob.get()] = row;
}

void
DopeSheet::unregisterPaintedFrameRows(const std::unordered_set<const DSKnob*>& rows)
{
    if (rows.empty()) {
        return;
    }
    for (std::unordered_map<const KnobI*, DSKnobWPtr>::iterator it = _imp->paintedFrameRows.begin(); it != _imp->paintedFrameRows.end();) {
        DSKnobPtr row = it->second.lock();
        if (!row || rows.count(row.get())) {
            it = _imp->paintedFrameRows.erase(it);
        } else {
            ++it;
        }
    }
}

void
DopeSheet::registerItemRow(const DSKnobPtr& row)
{
    if (const Bezier* bezier = row->getBezier().get()) {
        _imp->shapeRows[bezier] = row;
    } else if (KnobIPtr knob = row->getInternalKnob()) {
        _imp->itemKnobRows[std::make_pair(knob.get(), row->getDimension())] = row;
    }
}

void
DopeSheet::unregisterItemRow(const DSKnobPtr& row)
{
    if (const Bezier* bezier = row->getBezier().get()) {
        std::unordered_map<const Bezier*, DSKnobWPtr>::iterator it = _imp->shapeRows.find(bezier);
        if ((it != _imp->shapeRows.end()) && (it->second.lock() == row)) {
            _imp->shapeRows.erase(it);
        }
    } else if (KnobIPtr knob = row->getInternalKnob()) {
        std::map<std::pair<const KnobI*, int>, DSKnobWPtr>::iterator it = _imp->itemKnobRows.find(std::make_pair(knob.get(), row->getDimension()));
        if ((it != _imp->itemKnobRows.end()) && (it->second.lock() == row)) {
            _imp->itemKnobRows.erase(it);
        }
    }
}

void
DopeSheet::registerNodeKnobRow(const DSKnobPtr& row)
{
    if (KnobIPtr knob = row->getInternalKnob()) {
        _imp->nodeKnobRows[knob.get()] = row;
    }
}

void
DopeSheet::onItemKnobKeyframesChanged()
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>(sender());
    KnobIPtr knob = handler ? handler->getKnob() : KnobIPtr();

    if (!knob) {
        return;
    }
    DSNodePtr owner = _imp->findItemKnobOwner(knob.get());
    if (owner) {
        if (QTreeWidgetItem* itemRow = owner->addItemKnobRows(knob)) {
            Q_EMIT itemRowsRebuilt(owner.get(), std::vector<QTreeWidgetItem*>(1, itemRow));
            Q_EMIT modelChanged();

            return;
        }
    }
    // The tree reacts per row; a multi-dimension knob's root row stands for all of them.
    DSKnobPtr dsKnob = _imp->findRegisteredItemRow(knob, (knob->getDimension() > 1) ? -1 : 0);
    if (!dsKnob) {
        return;
    }
    Q_EMIT keyframeSetOrRemoved(dsKnob.get());
    if (owner && !itemKnobHasKeys(knob)) {
        _imp->queueUnkeyedRowRemoval(knob);
    }
    Q_EMIT modelChanged();
}

////////////////////////// DSKnob //////////////////////////

class DSKnobPrivate
{
public:
    DSKnobPrivate();
    ~DSKnobPrivate();

    /* attributes */
    int dimension;
    QTreeWidgetItem *nameItem;
    KnobGuiWPtr knobGui;
    KnobIWPtr knob;
    DriverCurveGuiPtr driverCurve;
    std::list<DSKnob*> driverRows;
    std::weak_ptr<RotoItem> item;
    BezierWPtr bezier;
    bool paintedFrame;
};

DSKnobPrivate::DSKnobPrivate()
    : dimension(-2)
    , nameItem(0)
    , knobGui()
    , knob()
    , driverCurve()
    , driverRows()
    , item()
    , bezier()
    , paintedFrame(false)
{}

DSKnobPrivate::~DSKnobPrivate()
{}


/**
 * @class DSKnob
 *
 * The DSKnob class describes a knob' set of keyframes in the
 * DopeSheet.
 */

/**
 * @brief DSKnob::DSKnob
 *
 * Constructs a DSKnob.
 * Adds an item in the hierarchy view with 'parentItem' as parent item.
 *
 * 'knob', 'dimension' and 'isMultiDim' areused to name this item.
 *
 *' knobGui' is used to ensure that the DopeSheet graphical elements will
 * properly react to any keyframe modification.
 *
 * /!\ We should improve the classes design.
 */
DSKnob::DSKnob(int dimension,
               QTreeWidgetItem *nameItem,
               const KnobGuiPtr& knobGui)
    : _imp(new DSKnobPrivate)
{
    assert(knobGui);

    _imp->dimension = dimension;
    _imp->nameItem = nameItem;
    _imp->knobGui = knobGui;
    _imp->knob = knobGui->getKnob();
}

DSKnob::DSKnob(QTreeWidgetItem* nameItem,
               const KnobGuiPtr& knobGui,
               const DriverCurveGuiPtr& driverCurve)
    : _imp(new DSKnobPrivate)
{
    assert(knobGui && driverCurve);

    _imp->dimension = 0;
    _imp->nameItem = nameItem;
    _imp->knobGui = knobGui;
    _imp->knob = knobGui->getKnob();
    _imp->driverCurve = driverCurve;
}

DSKnob::DSKnob(int dimension,
               QTreeWidgetItem* nameItem,
               const KnobIPtr& knob,
               const RotoItemPtr& item)
    : _imp(new DSKnobPrivate)
{
    assert(knob && item);

    _imp->dimension = dimension;
    _imp->nameItem = nameItem;
    _imp->knob = knob;
    _imp->item = item;
}

DSKnob::DSKnob(QTreeWidgetItem* nameItem,
               const BezierPtr& bezier)
    : _imp(new DSKnobPrivate)
{
    assert(bezier);

    _imp->dimension = 0;
    _imp->nameItem = nameItem;
    _imp->item = bezier;
    _imp->bezier = bezier;
}

DSKnob::DSKnob(QTreeWidgetItem* nameItem,
               const RotoStrokeItemPtr& stroke)
    : _imp(new DSKnobPrivate)
{
    assert(stroke);

    _imp->dimension = 0;
    _imp->nameItem = nameItem;
    _imp->item = stroke;
    _imp->paintedFrame = true;
}

DSKnob::~DSKnob()
{}

DriverCurveGuiPtr
DSKnob::getDriverCurve() const
{
    return _imp->driverCurve;
}

bool
DSKnob::isHiddenDriverRow() const
{
    return _imp->driverCurve && !_imp->driverCurve->isShown();
}

void
DSKnob::addDriverRow(DSKnob* row)
{
    _imp->driverRows.push_back(row);
}

const std::list<DSKnob*>&
DSKnob::getDriverRows() const
{
    return _imp->driverRows;
}

QTreeWidgetItem *
DSKnob::getTreeItem() const
{
    return _imp->nameItem;
}

QTreeWidgetItem *
DSKnob::findDimTreeItem(int dimension) const
{
    if ( ( isMultiDimRoot() && (dimension == -1) )  || (!isMultiDimRoot() && !dimension) ) {
        return _imp->nameItem;
    }

    QTreeWidgetItem *ret = 0;

    for (int i = 0; i < _imp->nameItem->childCount(); ++i) {
        QTreeWidgetItem *child = _imp->nameItem->child(i);

        if ( dimension == child->data(0, QT_ROLE_CONTEXT_DIM).toInt() ) {
            ret = child;

            break;
        }
    }

    return ret;
}

/**
 * @brief DSKnob::getKnobGui
 *
 *
 */
KnobGuiPtr
DSKnob::getKnobGui() const
{
    return _imp->knobGui.lock();
}

KnobIPtr
DSKnob::getInternalKnob() const
{
    return _imp->knob.lock();
}

/**
 * @brief DSKnob::isMultiDimRoot
 *
 *
 */
RotoItemPtr
DSKnob::getRotoItem() const
{
    return _imp->item.lock();
}

BezierPtr
DSKnob::getBezier() const
{
    return _imp->bezier.lock();
}

bool
DSKnob::isShape() const
{
    return !_imp->bezier.expired();
}

bool
DSKnob::isPaintedFrame() const
{
    return _imp->paintedFrame;
}

bool
DSKnob::isDriven() const
{
    if (_imp->driverCurve || isShape() || isPaintedFrame()) {
        return false;
    }
    const KnobIPtr knob = getInternalKnob();
    if (!knob) {
        return false;
    }
    const int dimension = getDimension();
    if (dimension >= 0) {
        return KnobGui::isDimensionDriven(knob, dimension);
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (KnobGui::isDimensionDriven(knob, i)) {
            return true;
        }
    }

    return false;
}

bool
DSKnob::isLockedByDriver() const
{
    if (_imp->driverCurve || isShape() || isPaintedFrame()) {
        return false;
    }
    const KnobIPtr knob = getInternalKnob();
    if (!knob) {
        return false;
    }
    const int dimension = getDimension();
    if (dimension >= 0) {
        return KnobGui::isDimensionLockedByDriver(knob, dimension);
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (KnobGui::isDimensionLockedByDriver(knob, i)) {
            return true;
        }
    }

    return false;
}

bool
DopeSheetKey::isLockedByDriver() const
{
    const DSKnobPtr knobContext = context.lock();
    if (!knobContext || knobContext->getDriverCurve() || !bezier.expired()) {
        return false;
    }

    return KnobGui::isDimensionLockedByDriver(knob.lock(), dimension);
}

CurvePtr
DSKnob::getCurve(int dimension) const
{
    if (_imp->driverCurve) {
        return _imp->driverCurve->getInternalCurve();
    }
    if (dimension < 0) {
        return CurvePtr();
    }
    KnobGuiPtr knobGui = getKnobGui();
    if (knobGui) {
        return knobGui->getCurve(ViewIdx(0), dimension);
    }
    KnobIPtr knob = getInternalKnob();
    if (!knob || (dimension >= knob->getDimension())) {
        return CurvePtr();
    }

    return knob->getCurve(ViewIdx(0), dimension, true);
}

KeyFrameSet
DSKnob::getKeyFrames(int dimension) const
{
    KeyFrameSet ret;
    BezierPtr bezier = getBezier();

    if (_imp->paintedFrame) {
        RotoDrawableItemPtr item = std::dynamic_pointer_cast<RotoDrawableItem>(getRotoItem());
        KnobIntPtr frameKnob = item ? item->getLifeTimeFrameKnob() : KnobIntPtr();
        if (frameKnob) {
            const int frame = frameKnob->getValueAtTime(frameKnob->getCurrentTime(), 0, ViewIdx(0), false, true);
            ret.insert(KeyFrame(frame, 0., 0., 0., eKeyframeTypeConstant));
        }

        return ret;
    }
    if (bezier) {
        std::list<std::pair<double, KeyframeTypeEnum>> keys;
        bezier->getKeyframeTimesAndInterpolation(&keys);
        for (std::list<std::pair<double, KeyframeTypeEnum>>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
            ret.insert(KeyFrame(it->first, 0., 0., 0., it->second));
        }

        return ret;
    }
    CurvePtr curve = getCurve(dimension);
    if (curve) {
        ret = curve->getKeyFrames_mt_safe();
    }

    return ret;
}

int
DSKnob::getDimensionCount() const
{
    KnobIPtr knob = getInternalKnob();

    return knob ? knob->getDimension() : 1;
}

bool
DSKnob::isMultiDimRoot() const
{
    return (_imp->dimension == -1);
}

int
DSKnob::getDimension() const
{
    return _imp->dimension;
}

////////////////////////// DopeSheetSelectionModel //////////////////////////

class DopeSheetSelectionModelPrivate
{
public:
    DopeSheetSelectionModelPrivate()
        : dopeSheet(0)
        , selectedKeyframes()
        , selectedRangeNodes()
    {
    }

    /* attributes */
    DopeSheet *dopeSheet;
    DopeSheetKeyPtrList selectedKeyframes;
    std::list<DSNodeWPtr> selectedRangeNodes;
};

DopeSheetSelectionModel::DopeSheetSelectionModel(DopeSheet *dopeSheet)
    : _imp(new DopeSheetSelectionModelPrivate)
{
    _imp->dopeSheet = dopeSheet;
}

DopeSheetSelectionModel::~DopeSheetSelectionModel()
{
}

void
DopeSheetSelectionModel::selectAll()
{
    std::vector<DopeSheetKey> result;
    DSTreeItemNodeMap nodeRows = _imp->dopeSheet->getItemNodeMap();
    std::vector<DSNodePtr> selectedNodes;

    for (DSTreeItemNodeMap::const_iterator it = nodeRows.begin(); it != nodeRows.end(); ++it) {
        const DSNodePtr& dsNode = (*it).second;
        const DSTreeItemKnobMap& dsKnobItems = dsNode->getItemKnobMap();

        for (DSTreeItemKnobMap::const_iterator itKnob = dsKnobItems.begin();
             itKnob != dsKnobItems.end();
             ++itKnob) {
            makeDopeSheetKeyframesForKnob( (*itKnob).second, &result );
        }

        if ( dsNode->isRangeDrawingEnabled() ) {
            selectedNodes.push_back(dsNode);
        }
    }

    makeSelection( result, selectedNodes, (DopeSheetSelectionModel::SelectionTypeAdd |
                                           DopeSheetSelectionModel::SelectionTypeClear |
                                           DopeSheetSelectionModel::SelectionTypeRecurse) );
}

void
DopeSheetSelectionModel::makeDopeSheetKeyframesForKnob(const DSKnobPtr &dsKnob,
                                                       std::vector<DopeSheetKey> *result)
{
    assert(dsKnob);
    if (dsKnob->isHiddenDriverRow()) {
        return;
    }

    int dim = dsKnob->getDimension();
    int startDim = 0;
    KnobIPtr knob = dsKnob->getInternalKnob();
    int endDim = knob ? knob->getDimension() : 1;

    if (dim > -1) {
        startDim = dim;
        endDim = dim + 1;
    }

    for (int i = startDim; i < endDim; ++i) {
        KeyFrameSet keyframes = dsKnob->getKeyFrames(i);
        DSKnobPtr context;
        if (dim == -1) {
            QTreeWidgetItem *childItem = dsKnob->findDimTreeItem(i);
            context = _imp->dopeSheet->mapNameItemToDSKnob(childItem);
        } else {
            context = dsKnob;
        }

        for (KeyFrameSet::const_iterator kIt = keyframes.begin();
             kIt != keyframes.end();
             ++kIt) {
            const KeyFrame& kf = (*kIt);
            result->push_back( DopeSheetKey(context, kf) );
        }
    }
}

void
DopeSheetSelectionModel::clearKeyframeSelection()
{
    if ( _imp->selectedKeyframes.empty() && _imp->selectedRangeNodes.empty() ) {
        return;
    }

    makeSelection(std::vector<DopeSheetKey>(), std::vector<DSNodePtr>(), DopeSheetSelectionModel::SelectionTypeClear);
}

void
DopeSheetSelectionModel::makeSelection(const std::vector<DopeSheetKey> &keys,
                                       const std::vector<DSNodePtr>& rangeNodes,
                                       SelectionTypeFlags selectionFlags)
{
    // Don't allow unsupported combinations
    assert( !(selectionFlags & DopeSheetSelectionModel::SelectionTypeAdd
              &&
              selectionFlags & DopeSheetSelectionModel::SelectionTypeToggle) );

    bool hasChanged = false;
    if (selectionFlags & DopeSheetSelectionModel::SelectionTypeClear) {
        hasChanged = true;
        _imp->selectedKeyframes.clear();
        _imp->selectedRangeNodes.clear();
    }

    for (std::vector<DopeSheetKey>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        const DopeSheetKey& key = (*it);
        if (key.isLockedByDriver()) {
            continue;
        }
        DopeSheetKeyPtrList::iterator isAlreadySelected = keyframeIsSelected(key);

        if ( isAlreadySelected == _imp->selectedKeyframes.end() ) {
            DopeSheetKeyPtr dsKey( new DopeSheetKey(key) );
            hasChanged = true;
            _imp->selectedKeyframes.push_back(dsKey);
        } else if (selectionFlags & DopeSheetSelectionModel::SelectionTypeToggle) {
            _imp->selectedKeyframes.erase(isAlreadySelected);
            hasChanged = true;
        }
    }

    for (std::vector<DSNodePtr>::const_iterator it = rangeNodes.begin(); it != rangeNodes.end(); ++it) {
        std::list<DSNodeWPtr>::iterator found = isRangeNodeSelected(*it);
        if ( found == _imp->selectedRangeNodes.end() ) {
            _imp->selectedRangeNodes.push_back(*it);
            hasChanged = true;
        } else if (selectionFlags & DopeSheetSelectionModel::SelectionTypeToggle) {
            _imp->selectedRangeNodes.erase(found);
            hasChanged = true;
        }
    }

    if (hasChanged) {
        emit_keyframeSelectionChanged(selectionFlags & DopeSheetSelectionModel::SelectionTypeRecurse);
    }
}

bool
DopeSheetSelectionModel::isEmpty() const
{
    return _imp->selectedKeyframes.empty() && _imp->selectedRangeNodes.empty();
}

void
DopeSheetSelectionModel::getCurrentSelection(DopeSheetKeyPtrList* keys,
                                             std::vector<DSNodePtr>* nodes) const
{
    *keys =  _imp->selectedKeyframes;
    for (std::list<DSNodeWPtr>::const_iterator it = _imp->selectedRangeNodes.begin(); it != _imp->selectedRangeNodes.end(); ++it) {
        DSNodePtr n = it->lock();
        if (n) {
            nodes->push_back(n);
        }
    }
}

std::vector<DopeSheetKey> DopeSheetSelectionModel::getKeyframesSelectionCopy() const
{
    std::vector<DopeSheetKey> ret;

    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin();
         it != _imp->selectedKeyframes.end();
         ++it) {
        ret.push_back( DopeSheetKey(**it) );
    }

    return ret;
}

bool
DopeSheetSelectionModel::hasSingleKeyFrameTimeSelected(double* time) const
{
    bool timeSet = false;
    KnobIPtr knob;
    BezierPtr bezier;

    if ( _imp->selectedKeyframes.empty() ) {
        return false;
    }
    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin(); it != _imp->selectedKeyframes.end(); ++it) {
        DSKnobPtr knobContext = (*it)->context.lock();
        assert(knobContext);
        if (!timeSet) {
            *time = (*it)->key.getTime();
            knob = knobContext->getInternalKnob();
            bezier = knobContext->getBezier();
            timeSet = true;
        } else {
            if (((*it)->key.getTime() != *time) || (knobContext->getInternalKnob() != knob) || (knobContext->getBezier() != bezier)) {
                return false;
            }
        }
    }

    return true;
}

int
DopeSheetSelectionModel::getSelectedKeyframesCount() const
{
    return (int)_imp->selectedKeyframes.size();
}

bool
DopeSheetSelectionModel::keyframeIsSelected(const DSKnobPtr &dsKnob,
                                            const KeyFrame &keyframe) const
{
    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin(); it != _imp->selectedKeyframes.end(); ++it) {
        DSKnobPtr knobContext = (*it)->context.lock();
        assert(knobContext);
        if ( (knobContext == dsKnob) && ( (*it)->key.getTime() == keyframe.getTime() ) ) {
            return true;
        }
    }

    return false;
}

std::list<DSNodeWPtr>::iterator
DopeSheetSelectionModel::isRangeNodeSelected(const DSNodePtr& node)
{
    for (std::list<DSNodeWPtr>::iterator it = _imp->selectedRangeNodes.begin(); it != _imp->selectedRangeNodes.end(); ++it) {
        DSNodePtr n = it->lock();
        if ( n && (n == node) ) {
            return it;
        }
    }

    return _imp->selectedRangeNodes.end();
}

DopeSheetKeyPtrList::iterator
DopeSheetSelectionModel::keyframeIsSelected(const DopeSheetKey &key) const
{
    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin(); it != _imp->selectedKeyframes.end(); ++it) {
        if (**it == key) {
            return it;
        }
    }

    return _imp->selectedKeyframes.end();
}

bool
DopeSheetSelectionModel::rangeIsSelected(const DSNodePtr& node) const
{
    for (std::list<DSNodeWPtr>::iterator it = _imp->selectedRangeNodes.begin(); it != _imp->selectedRangeNodes.end(); ++it) {
        DSNodePtr n = it->lock();
        if ( n && (n == node) ) {
            return true;
        }
    }

    return false;
}

void
DopeSheetSelectionModel::emit_keyframeSelectionChanged(bool recurse)
{
    Q_EMIT keyframeSelectionChangedFromModel(recurse);
}

void
DopeSheetSelectionModel::onNodeAboutToBeRemoved(const DSNodePtr &removed)
{
    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin();
         it != _imp->selectedKeyframes.end(); ) {
        DopeSheetKeyPtr key = (*it);
        DSKnobPtr knobContext = key->context.lock();
        assert(knobContext);

        const DSTreeItemKnobMap& removedRows = removed->getItemKnobMap();
        if (!knobContext || (removedRows.find(knobContext->getTreeItem()) != removedRows.end())) {
            it = _imp->selectedKeyframes.erase(it);
        } else {
            ++it;
        }
    }
}

void
DopeSheetSelectionModel::pruneExpiredKeys()
{
    bool changed = false;

    for (DopeSheetKeyPtrList::iterator it = _imp->selectedKeyframes.begin(); it != _imp->selectedKeyframes.end();) {
        if ((*it)->context.expired()) {
            it = _imp->selectedKeyframes.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        emit_keyframeSelectionChanged(false);
    }
}

////////////////////////// DSNode //////////////////////////

class DSNodePrivate
{
public:
    DSNodePrivate();
    ~DSNodePrivate();

    struct ItemRow {
        std::weak_ptr<RotoItem> item;
        QTreeWidgetItem* row;
        std::vector<const KnobI*> knobs;
    };

    // An animatable knob of a curve-context item, which has rows only while it has keys
    struct ItemKnob {
        KnobIWPtr knob;
        std::weak_ptr<RotoItem> item;
        QTreeWidgetItem* itemRow;
        QTreeWidgetItem* topRow;
        // Position among the item's animatable knobs, which orders the item's knob rows
        int order;
    };

    /* functions */
    void initGroupNode();
    QTreeWidgetItem* createItemRows(const RotoItemPtr& item, ItemRow* entry);
    void forgetRows(QTreeWidgetItem* row, std::unordered_set<const DSKnob*>* paintedRows);
    void addItemKnobTopRow(ItemKnob* itemKnob, const KnobIPtr& knob);
    void forgetItemRow(const ItemRow& entry, std::unordered_set<const DSKnob*>* paintedRows);
    ItemKnob* findItemKnob(const KnobI* knob);
    void countKeyTimes(const QTreeWidgetItem* row, std::map<double, int>* times) const;
    void subtractKeyTimes(const std::map<double, int>& times);
    void refreshItemKeyTimes();

    /* attributes */
    DopeSheet *dopeSheetModel;
    DopeSheetItemType nodeType;
    NodeGuiWPtr nodeGui;
    QTreeWidgetItem *nameItem;
    DSTreeItemKnobMap itemKnobMap;
    // The curve-context item header rows. The weak pointer tells the item a row was made for
    // from a new item allocated at that item's freed address.
    std::unordered_map<const RotoItem*, ItemRow> itemRows;
    std::unordered_map<const KnobI*, ItemKnob> itemKnobs;
    std::vector<DSKnobPtr> nodeKnobRows;
    // The key times under each item row and their sum, so painting the node and item rows
    // reads only the times shown rather than every row.
    std::unordered_map<const QTreeWidgetItem*, std::map<double, int>> itemRowKeyTimes;
    std::unordered_set<const QTreeWidgetItem*> staleItemRows;
    std::map<double, int> itemKeyTimes;
    // How many item rows are marked animated, so the node row's state needs no walk of them
    int shownItemRowCount;
    bool isSelected;
};

DSNodePrivate::DSNodePrivate()
    : dopeSheetModel(0)
    , nodeType()
    , nodeGui()
    , nameItem(0)
    , itemKnobMap()
    , itemRows()
    , itemKnobs()
    , nodeKnobRows()
    , itemRowKeyTimes()
    , staleItemRows()
    , itemKeyTimes()
    , shownItemRowCount(0)
    , isSelected(false)
{}

namespace {
// One row for a single-dimension knob, else a root row with one row per dimension.
// A KnobGui-backed row when knobGui is set, else an item knob row. Returns the knob's top row,
// appended to parent's children or inserted at insertAt.
DSKnob*
addKnobRows(DSTreeItemKnobMap* map,
            QTreeWidgetItem* parent,
            const KnobIPtr& knob,
            const KnobGuiPtr& knobGui,
            const RotoItemPtr& item,
            std::vector<DSKnobPtr>* created = nullptr,
            int insertAt = -1)
{
    QString label = QString::fromUtf8(knob->getLabel().c_str());
    // An inserted subtree is built before it enters the tree, so the view lays it out once.
    QTreeWidgetItem* const topParent = (insertAt < 0) ? parent : nullptr;

    if (knob->getDimension() <= 1) {
        QTreeWidgetItem* nameItem = createKnobNameItem(label, eDopeSheetItemTypeKnobDim, 0, topParent);
        DSKnobPtr dsKnob = knobGui ? std::make_shared<DSKnob>(0, nameItem, knobGui) : std::make_shared<DSKnob>(0, nameItem, knob, item);
        map->insert(std::make_pair(nameItem, dsKnob));
        if (created) {
            created->push_back(dsKnob);
        }
        if (!topParent) {
            parent->insertChild(insertAt, nameItem);
        }

        return dsKnob.get();
    }
    QTreeWidgetItem* multiDimRootItem = createKnobNameItem(label, eDopeSheetItemTypeKnobRoot, -1, topParent);
    DSKnobPtr rootDSKnob = knobGui ? std::make_shared<DSKnob>(-1, multiDimRootItem, knobGui) : std::make_shared<DSKnob>(-1, multiDimRootItem, knob, item);
    map->insert(std::make_pair(multiDimRootItem, rootDSKnob));
    if (created) {
        created->push_back(rootDSKnob);
    }

    for (int i = 0; i < knob->getDimension(); ++i) {
        QTreeWidgetItem* dimItem = createKnobNameItem(QString::fromUtf8(knob->getDimensionName(i).c_str()),
                                                      eDopeSheetItemTypeKnobDim,
                                                      i,
                                                      multiDimRootItem);
        DSKnobPtr dimDSKnob = knobGui ? std::make_shared<DSKnob>(i, dimItem, knobGui) : std::make_shared<DSKnob>(i, dimItem, knob, item);
        map->insert(std::make_pair(dimItem, dimDSKnob));
        if (created) {
            created->push_back(dimDSKnob);
        }
    }
    if (!topParent) {
        parent->insertChild(insertAt, multiDimRootItem);
    }

    return rootDSKnob.get();
}

// What the tree view keeps per row and drops when the row is taken out of the tree
struct RowViewState {
    QTreeWidgetItem* row;
    bool expanded;
    bool hidden;
    bool selected;
};

void
saveRowViewState(QTreeWidgetItem* row,
                 std::vector<RowViewState>* states)
{
    RowViewState state = { row, row->isExpanded(), row->isHidden(), row->isSelected() };
    states->push_back(state);
    for (int i = 0; i < row->childCount(); ++i) {
        saveRowViewState(row->child(i), states);
    }
}

void
restoreRowViewState(const std::vector<RowViewState>& states)
{
    for (std::size_t i = 0; i < states.size(); ++i) {
        const RowViewState& state = states[i];
        state.row->setHidden(state.hidden);
        state.row->setExpanded(state.expanded);
        if (state.selected) {
            state.row->setSelected(true);
        }
    }
}
} // anon namespace

DSNodePrivate::~DSNodePrivate()
{}

void
DSNodePrivate::initGroupNode()
{
    /* NodeGuiPtr node = nodeGui.lock();
       if (!node) {
         return;
       }
       NodePtr natronnode = node->getNode();
       assert(natronnode);
       NodeGroup* nodegroup = dynamic_cast<NodeGroup *>(natronnode->getEffectInstance());
       assert(nodegroup);
       if (!nodegroup) {
         return;
       }
       NodesList subNodes = nodegroup->getNodes();

       for (NodesList::const_iterator it = subNodes.begin(); it != subNodes.end(); ++it) {
         NodePtr subNode = (*it);
         NodeGuiPtr subNodeGui = std::dynamic_pointer_cast<NodeGui>(subNode->getNodeGui());

         if (!subNodeGui || !subNodeGui->getSettingPanel() || !subNodeGui->isSettingsPanelVisible()) {
             continue;
         }
       }*/
}

DSNode::DSNode(DopeSheet *model,
               DopeSheetItemType itemType,
               const NodeGuiPtr &nodeGui,
               QTreeWidgetItem *nameItem)
    : _imp(new DSNodePrivate)
{
    _imp->dopeSheetModel = model;
    _imp->nodeType = itemType;
    _imp->nameItem = nameItem;
    _imp->nodeGui = nodeGui;

    // Create dope sheet knobs
    const std::list<std::pair<KnobIWPtr, KnobGuiPtr> > &knobs = nodeGui->getKnobs();
    NodePtr node = nodeGui->getNode();
    RotoCurveContextPtr curveContext = node ? node->getCurveContext() : RotoCurveContextPtr();

    for (std::list<std::pair<KnobIWPtr, KnobGuiPtr> >::const_iterator it = knobs.begin();
         it != knobs.end(); ++it) {
        KnobIPtr knob = it->first.lock();
        if (!knob) {
            continue;
        }
        const KnobGuiPtr &knobGui = it->second;

        if ( !knob->canAnimate() || !knob->isAnimationEnabled() ) {
            continue;
        }
        if (curveContext && curveContext->isItemProxyKnob(knob)) {
            continue;
        }

        std::vector<DSKnobPtr> created;
        DSKnob* knobRow = addKnobRows(&_imp->itemKnobMap, _imp->nameItem, knob, knobGui, RotoItemPtr(), &created);
        _imp->dopeSheetModel->registerNodeKnobRow(created.front());
        _imp->nodeKnobRows.insert(_imp->nodeKnobRows.end(), created.begin(), created.end());

        // The start and end of the knob's loop drivers, laid out as in the curve editor.
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        if (helper && helper->canHaveDriver()) {
            const QString knobLabel = QString::fromUtf8(knob->getLabel().c_str());
            const int nDims = knob->getDimension();
            for (int end = 0; end < 2; ++end) {
                const QString rowLabel = end ? DopeSheet::tr("Driver End") : DopeSheet::tr("Driver Start");
                for (int d = -1; d < ((nDims > 1) ? nDims : 0); ++d) {
                    const QString label = (d < 0) ? rowLabel : rowLabel + QLatin1Char('.') + QString::fromUtf8(knob->getDimensionName(d).c_str());
                    // Not a dimension row: findDimTreeItem() must never return it.
                    QTreeWidgetItem* driverItem = createKnobNameItem(label, eDopeSheetItemTypeKnobDim, -2, knobRow->getTreeItem());
                    DriverCurveGuiPtr driverCurve = std::make_shared<DriverCurveGui>((CurveWidget*)0, knob, d, (bool)end,
                                                                                     knobLabel + QLatin1Char(' ') + label, QColor(255, 255, 255), 1);
                    DSKnobPtr driverRow = std::make_shared<DSKnob>(driverItem, knobGui, driverCurve);
                    _imp->itemKnobMap.insert(std::make_pair(driverItem, driverRow));
                    _imp->nodeKnobRows.push_back(driverRow);
                    knobRow->addDriverRow(driverRow.get());
                }
            }
            KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
            if (handler) {
                QObject::connect(handler.get(), SIGNAL(driverChanged(int)),
                                 _imp->dopeSheetModel, SLOT(onDriverChanged()), Qt::QueuedConnection);
            }
        }

        QObject::connect( knobGui.get(), SIGNAL(keyFrameSet()),
                          _imp->dopeSheetModel, SLOT(onKeyframeSetOrRemoved()) );
        QObject::connect( knobGui.get(), SIGNAL(keyFrameRemoved()),
                          _imp->dopeSheetModel, SLOT(onKeyframeSetOrRemoved()) );
        QObject::connect( knobGui.get(), SIGNAL(refreshDopeSheet()),
                          _imp->dopeSheetModel, SLOT(onKeyframeSetOrRemoved()) );
    }

    syncItemRows();

    // If some subnodes are already in the dope sheet, the connections must be set to update
    // the group's clip rect
    if (_imp->nodeType == eDopeSheetItemTypeGroup) {
        _imp->initGroupNode();
    }
}

/**
 * @brief DSNode::~DSNode
 *
 * Deletes all this node's params.
 */
DSNode::~DSNode()
{
    delete _imp->nameItem;

    _imp->itemKnobMap.clear();
}

/**
 * @brief DSNode::getNameItem
 *
 * Returns the hierarchy view item associated with this node.
 */
QTreeWidgetItem *
DSNode::getTreeItem() const
{
    return _imp->nameItem;
}

/**
 * @brief DSNode::getNode
 *
 * Returns the associated node.
 */
NodeGuiPtr
DSNode::getNodeGui() const
{
    return _imp->nodeGui.lock();
}

NodePtr
DSNode::getInternalNode() const
{
    NodeGuiPtr node = getNodeGui();

    return node ? node->getNode() : NodePtr();
}

/**
 * @brief DSNode::getTreeItemsAndDSKnobs
 *
 *
 */
const DSTreeItemKnobMap&
DSNode::getItemKnobMap() const
{
    return _imp->itemKnobMap;
}

DopeSheetItemType
DSNode::getItemType() const
{
    return _imp->nodeType;
}

bool
DSNode::isTimeNode() const
{
    return (_imp->nodeType >= eDopeSheetItemTypeRetime)
           && (_imp->nodeType < eDopeSheetItemTypeGroup);
}

bool
DSNode::isRangeDrawingEnabled() const
{
    return (_imp->nodeType >= eDopeSheetItemTypeReader &&
            _imp->nodeType <= eDopeSheetItemTypeGroup);
}

bool
DSNode::canContainOtherNodeContexts() const
{
    return (_imp->nodeType >= eDopeSheetItemTypeReader + 1
            && _imp->nodeType <= eDopeSheetItemTypeGroup);
}

QTreeWidgetItem*
DSNodePrivate::createItemRows(const RotoItemPtr& item,
                              ItemRow* entry)
{
    QTreeWidgetItem* itemRow = createKnobNameItem(QString::fromUtf8(item->getLabel().c_str()),
                                                  eDopeSheetItemTypeRotoItem,
                                                  -1,
                                                  nullptr);

    BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(item);
    if (bezier) {
        QTreeWidgetItem* shapeRow = createKnobNameItem(QObject::tr("Shape"), eDopeSheetItemTypeShape, 0, itemRow);
        DSKnobPtr shapeKnob = std::make_shared<DSKnob>(shapeRow, bezier);
        itemKnobMap.insert(std::make_pair(shapeRow, shapeKnob));
        dopeSheetModel->registerItemRow(shapeKnob);

        const char* shapeSignals[] = { SIGNAL(keyframeSet(double)), SIGNAL(keyframeRemoved(double)),
                                       SIGNAL(cloned()), SIGNAL(animationRemoved()) };
        for (std::size_t i = 0; i < sizeof(shapeSignals) / sizeof(shapeSignals[0]); ++i) {
            QObject::connect(bezier.get(), shapeSignals[i], dopeSheetModel, SLOT(onShapeKeyframesChanged()), Qt::UniqueConnection);
        }
    }

    RotoStrokeItemPtr stroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
    KnobIntPtr frameKnob = stroke ? stroke->getLifeTimeFrameKnob() : KnobIntPtr();
    if (frameKnob) {
        QTreeWidgetItem* paintedRow = createKnobNameItem(QObject::tr("Painted Frame"), eDopeSheetItemTypePaintedFrame, 0, itemRow);
        DSKnobPtr paintedKnob = std::make_shared<DSKnob>(paintedRow, stroke);
        itemKnobMap.insert(std::make_pair(paintedRow, paintedKnob));
        dopeSheetModel->registerPaintedFrameRow(frameKnob, paintedKnob);
        KnobSignalSlotHandlerPtr frameHandler = frameKnob->getSignalSlotHandler();
        if (frameHandler) {
            QObject::connect(frameHandler.get(), SIGNAL(valueChanged(ViewSpec, int, int)), dopeSheetModel, SLOT(onPaintedFrameChanged()), Qt::UniqueConnection);
        }
    }

    // Rows only for the knobs that have keys: the others would be hidden, and building them
    // for every item makes each new item cost as much as all its knobs.
    const std::list<KnobIPtr>& itemKnobList = item->getKnobs();
    int order = 0;
    for (std::list<KnobIPtr>::const_iterator itK = itemKnobList.begin(); itK != itemKnobList.end(); ++itK) {
        const KnobIPtr& knob = *itK;
        if (!knob->canAnimate() || !knob->isAnimationEnabled()) {
            continue;
        }
        ItemKnob& itemKnob = itemKnobs[knob.get()];
        itemKnob.knob = knob;
        itemKnob.item = item;
        itemKnob.itemRow = itemRow;
        itemKnob.topRow = nullptr;
        itemKnob.order = order++;
        entry->knobs.push_back(knob.get());
        if (itemKnobHasKeys(knob)) {
            addItemKnobTopRow(&itemKnob, knob);
        }

        KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
        if (!handler) {
            continue;
        }
        const char* knobSignals[] = { SIGNAL(keyFrameSet(double, ViewSpec, int, int, bool)),
                                      SIGNAL(keyFrameRemoved(double, ViewSpec, int, int)),
                                      SIGNAL(keyFrameMoved(ViewSpec, int, double, double)),
                                      SIGNAL(keyFrameInterpolationChanged(double, ViewSpec, int)),
                                      SIGNAL(animationRemoved(ViewSpec, int)) };
        for (std::size_t i = 0; i < sizeof(knobSignals) / sizeof(knobSignals[0]); ++i) {
            QObject::connect(handler.get(), knobSignals[i], dopeSheetModel, SLOT(onItemKnobKeyframesChanged()), Qt::UniqueConnection);
        }
        // Setting or deleting whole keys, as undo does, changes the curve without the signals
        // above.
        const char* curveSignals[] = { SIGNAL(valueChanged(ViewSpec, int, int)),
                                       SIGNAL(multipleKeyFramesSet(std::list<double>, ViewSpec, int, int)),
                                       SIGNAL(multipleKeyFramesRemoved(std::list<double>, ViewSpec, int, int)) };
        for (std::size_t i = 0; i < sizeof(curveSignals) / sizeof(curveSignals[0]); ++i) {
            QObject::connect(handler.get(), curveSignals[i], dopeSheetModel, SLOT(onItemKnobKeyframesChanged()), Qt::UniqueConnection);
        }
    }
    entry->item = item;
    entry->row = itemRow;
    itemRowKeyTimes[itemRow];
    staleItemRows.insert(itemRow);

    return itemRow;
} // DSNodePrivate::createItemRows

void
DSNodePrivate::addItemKnobTopRow(ItemKnob* itemKnob,
                                 const KnobIPtr& knob)
{
    QTreeWidgetItem* itemRow = itemKnob->itemRow;
    int insertAt = 0;
    for (; insertAt < itemRow->childCount(); ++insertAt) {
        DSTreeItemKnobMap::const_iterator found = itemKnobMap.find(itemRow->child(insertAt));
        if ((found == itemKnobMap.end()) || found->second->isPaintedFrame() || found->second->getBezier()) {
            continue;
        }
        KnobIPtr rowKnob = found->second->getInternalKnob();
        if (!rowKnob) {
            continue;
        }
        std::unordered_map<const KnobI*, ItemKnob>::const_iterator other = itemKnobs.find(rowKnob.get());
        if ((other != itemKnobs.end()) && (other->second.order > itemKnob->order)) {
            break;
        }
    }

    std::vector<DSKnobPtr> created;
    DSKnob* top = addKnobRows(&itemKnobMap, itemRow, knob, KnobGuiPtr(), itemKnob->item.lock(), &created, insertAt);
    for (std::size_t i = 0; i < created.size(); ++i) {
        dopeSheetModel->registerItemRow(created[i]);
    }
    itemKnob->topRow = top->getTreeItem();
    staleItemRows.insert(itemRow);
}

DSNodePrivate::ItemKnob*
DSNodePrivate::findItemKnob(const KnobI* knob)
{
    std::unordered_map<const KnobI*, ItemKnob>::iterator found = itemKnobs.find(knob);
    if ((found == itemKnobs.end()) || (found->second.knob.lock().get() != knob)) {
        return nullptr;
    }

    return &found->second;
}

void
DSNodePrivate::countKeyTimes(const QTreeWidgetItem* row,
                             std::map<double, int>* times) const
{
    for (int i = 0; i < row->childCount(); ++i) {
        QTreeWidgetItem* child = row->child(i);
        DSTreeItemKnobMap::const_iterator found = itemKnobMap.find(child);
        if (found != itemKnobMap.end()) {
            const DSKnobPtr& dsKnob = found->second;
            const int dim = dsKnob->getDimension();
            if (!child->isHidden() && !dsKnob->isHiddenDriverRow() && (dim != -1)) {
                KeyFrameSet keyframes = dsKnob->getKeyFrames(dim);
                for (KeyFrameSet::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
                    ++(*times)[it->getTime()];
                }
            }
        }
        countKeyTimes(child, times);
    }
}

void
DSNodePrivate::subtractKeyTimes(const std::map<double, int>& times)
{
    for (std::map<double, int>::const_iterator t = times.begin(); t != times.end(); ++t) {
        std::map<double, int>::iterator sum = itemKeyTimes.find(t->first);
        if (sum == itemKeyTimes.end()) {
            continue;
        }
        sum->second -= t->second;
        if (sum->second <= 0) {
            itemKeyTimes.erase(sum);
        }
    }
}

void
DSNodePrivate::refreshItemKeyTimes()
{
    for (std::unordered_set<const QTreeWidgetItem*>::const_iterator it = staleItemRows.begin(); it != staleItemRows.end(); ++it) {
        std::unordered_map<const QTreeWidgetItem*, std::map<double, int>>::iterator entry = itemRowKeyTimes.find(*it);
        if (entry == itemRowKeyTimes.end()) {
            continue;
        }
        std::map<double, int>& times = entry->second;
        subtractKeyTimes(times);
        times.clear();
        countKeyTimes(*it, &times);
        for (std::map<double, int>::const_iterator t = times.begin(); t != times.end(); ++t) {
            itemKeyTimes[t->first] += t->second;
        }
    }
    staleItemRows.clear();
}

void
DSNodePrivate::forgetItemRow(const ItemRow& entry,
                             std::unordered_set<const DSKnob*>* paintedRows)
{
    std::unordered_map<const QTreeWidgetItem*, std::map<double, int>>::iterator keyTimes = itemRowKeyTimes.find(entry.row);
    if (keyTimes != itemRowKeyTimes.end()) {
        subtractKeyTimes(keyTimes->second);
        itemRowKeyTimes.erase(keyTimes);
    }
    staleItemRows.erase(entry.row);
    forgetRows(entry.row, paintedRows);
    for (std::size_t i = 0; i < entry.knobs.size(); ++i) {
        std::unordered_map<const KnobI*, ItemKnob>::iterator found = itemKnobs.find(entry.knobs[i]);
        if ((found != itemKnobs.end()) && (found->second.itemRow == entry.row)) {
            itemKnobs.erase(found);
        }
    }
    if (entry.row->data(0, QT_ROLE_CONTEXT_IS_ANIMATED).toBool()) {
        --shownItemRowCount;
    }
}

void
DSNodePrivate::forgetRows(QTreeWidgetItem* row,
                          std::unordered_set<const DSKnob*>* paintedRows)
{
    DSTreeItemKnobMap::iterator found = itemKnobMap.find(row);
    if (found != itemKnobMap.end()) {
        dopeSheetModel->unregisterItemRow(found->second);
        if (found->second->isPaintedFrame()) {
            paintedRows->insert(found->second.get());
        }
        itemKnobMap.erase(found);
    }
    for (int i = 0; i < row->childCount(); ++i) {
        forgetRows(row->child(i), paintedRows);
    }
}

namespace {
void
expandBranches(QTreeWidgetItem* item)
{
    if (item->childCount() == 0) {
        return;
    }
    item->setExpanded(true);
    for (int i = 0; i < item->childCount(); ++i) {
        expandBranches(item->child(i));
    }
}
} // anon namespace

namespace {
QTreeWidgetItem*
rowOfItem(const std::unordered_map<const RotoItem*, DSNodePrivate::ItemRow>& itemRows,
          const RotoItemPtr& item)
{
    std::unordered_map<const RotoItem*, DSNodePrivate::ItemRow>::const_iterator found = itemRows.find(item.get());

    return ((found != itemRows.end()) && (found->second.item.lock() == item)) ? found->second.row : nullptr;
}
} // anon namespace

bool
DSNode::syncItemRows(std::vector<QTreeWidgetItem*>* addedOrMoved)
{
    NodePtr node = getInternalNode();
    RotoCurveContextPtr context = node ? node->getCurveContext() : RotoCurveContextPtr();

    if (!context) {
        return false;
    }

    std::vector<RotoItemPtr> wanted;
    {
        std::list<RotoDrawableItemPtr> drawables = context->getCurvesByRenderOrder(false);
        wanted.assign(drawables.begin(), drawables.end());
    }
    if (context->layersOwnTransforms()) {
        const std::list<RotoLayerPtr>& layers = context->getLayers();
        wanted.insert(wanted.end(), layers.begin(), layers.end());
    }

    std::unordered_set<const RotoItem*> kept;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        std::unordered_map<const RotoItem*, DSNodePrivate::ItemRow>::const_iterator found = _imp->itemRows.find(wanted[i].get());
        if ((found != _imp->itemRows.end()) && (found->second.item.lock() == wanted[i])) {
            kept.insert(wanted[i].get());
        }
    }

    bool removed = false;
    std::unordered_set<const DSKnob*> oldPaintedRows;
    for (std::unordered_map<const RotoItem*, DSNodePrivate::ItemRow>::iterator it = _imp->itemRows.begin(); it != _imp->itemRows.end();) {
        if (kept.count(it->first)) {
            ++it;
            continue;
        }
        _imp->forgetItemRow(it->second, &oldPaintedRows);
        delete it->second.row;
        it = _imp->itemRows.erase(it);
        removed = true;
    }
    if (!oldPaintedRows.empty()) {
        _imp->dopeSheetModel->unregisterPaintedFrameRows(oldPaintedRows);
    }

    std::unordered_map<QTreeWidgetItem*, int> currentIndex;
    for (int i = 0; i < _imp->nameItem->childCount(); ++i) {
        currentIndex[_imp->nameItem->child(i)] = i;
    }

    // The rows in the order wanted, and the positions in it of rows already in the tree
    std::vector<QTreeWidgetItem*> rows;
    std::vector<std::size_t> survivors;
    std::unordered_set<const RotoItem*> placed;
    rows.reserve(wanted.size());
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const RotoItemPtr& item = wanted[i];
        if (!placed.insert(item.get()).second) {
            continue;
        }
        if (kept.count(item.get())) {
            survivors.push_back(rows.size());
            rows.push_back(_imp->itemRows[item.get()].row);
        } else {
            DSNodePrivate::ItemRow& entry = _imp->itemRows[item.get()];
            rows.push_back(_imp->createItemRows(item, &entry));
        }
    }

    // The longest run of surviving rows already in the wanted order stays; only the others move,
    // so a raise or lower moves one row.
    const std::size_t nSurvivors = survivors.size();
    std::vector<int> survivorIndex(nSurvivors);
    for (std::size_t k = 0; k < nSurvivors; ++k) {
        survivorIndex[k] = currentIndex[rows[survivors[k]]];
    }
    std::vector<std::size_t> tails;
    std::vector<long> previous(nSurvivors, -1);
    for (std::size_t k = 0; k < nSurvivors; ++k) {
        std::vector<std::size_t>::iterator pos = std::lower_bound(tails.begin(), tails.end(), k,
                                                                  [&survivorIndex](std::size_t a, std::size_t b) {
                                                                      return survivorIndex[a] < survivorIndex[b];
                                                                  });
        if (pos != tails.begin()) {
            previous[k] = (long)*(pos - 1);
        }
        if (pos == tails.end()) {
            tails.push_back(k);
        } else {
            *pos = k;
        }
    }
    std::vector<bool> stays(nSurvivors, false);
    for (long k = tails.empty() ? -1 : (long)tails.back(); k >= 0; k = previous[k]) {
        stays[k] = true;
    }

    QTreeWidget* tree = _imp->nameItem->treeWidget();
    // Taking a selected row out would clear the keyframe selection the hierarchy view derives
    // from the row selection; the row's selection is put back once it is reinserted.
    QSignalBlocker blockSelection((tree && (nSurvivors > tails.size())) ? tree->selectionModel() : nullptr);
    // Each expansion would otherwise make the dope sheet view lay out and redraw; the hierarchy
    // view announces the rows once it has checked their visibility.
    QSignalBlocker blockExpansion(tree);
    std::unordered_map<QTreeWidgetItem*, std::vector<RowViewState>> movedStates;
    std::unordered_set<QTreeWidgetItem*> survivorRows;
    for (std::size_t k = 0; k < nSurvivors; ++k) {
        survivorRows.insert(rows[survivors[k]]);
    }
    for (std::size_t k = 0; k < nSurvivors; ++k) {
        if (stays[k]) {
            continue;
        }
        QTreeWidgetItem* row = rows[survivors[k]];
        saveRowViewState(row, &movedStates[row]);
        _imp->nameItem->takeChild(_imp->nameItem->indexOfChild(row));
    }

    int base = _imp->nameItem->childCount();
    for (std::size_t k = 0; k < nSurvivors; ++k) {
        if (stays[k]) {
            base = _imp->nameItem->indexOfChild(rows[survivors[k]]);
            break;
        }
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int at = base + (int)i;
        if (_imp->nameItem->child(at) == rows[i]) {
            continue;
        }
        _imp->nameItem->insertChild(at, rows[i]);
        std::unordered_map<QTreeWidgetItem*, std::vector<RowViewState>>::const_iterator moved = movedStates.find(rows[i]);
        if (moved != movedStates.end()) {
            restoreRowViewState(moved->second);
        } else if (!survivorRows.count(rows[i])) {
            expandBranches(rows[i]);
        }
        if (addedOrMoved) {
            addedOrMoved->push_back(rows[i]);
        }
    }
    if (tree && !movedStates.empty()) {
        tree->viewport()->update();
    }

    return removed;
} // DSNode::syncItemRows

bool
DSNode::insertItemRow(int indexInLayer,
                      std::vector<QTreeWidgetItem*>* added)
{
    NodePtr node = getInternalNode();
    RotoCurveContextPtr context = node ? node->getCurveContext() : RotoCurveContextPtr();

    if (!context || context->layersOwnTransforms()) {
        return false;
    }
    const std::list<RotoLayerPtr>& layers = context->getLayers();
    if ((layers.size() != 1) || !layers.front()) {
        return false;
    }
    const RotoLayerPtr& base = layers.front();
    const std::list<RotoItemPtr>& items = base->getItems();
    if ((indexInLayer < 0) || (indexInLayer >= (int)items.size()) || (_imp->itemRows.size() + 1 != items.size())) {
        return false;
    }
    std::list<RotoItemPtr>::const_iterator at = items.begin();
    std::advance(at, indexInLayer);
    const RotoItemPtr item = *at;
    if (!item || (item != context->getLastInsertedItem()) || (item->getParentLayer() != base) || !std::dynamic_pointer_cast<RotoDrawableItem>(item) || _imp->itemRows.count(item.get())) {
        return false;
    }

    // Render order is the layer's order reversed, so the item's row goes after the row of the
    // next item in the layer, or else before the row of the previous one.
    QTreeWidgetItem* neighbour = nullptr;
    bool after = true;
    std::list<RotoItemPtr>::const_iterator below = at;
    ++below;
    if (below != items.end()) {
        neighbour = rowOfItem(_imp->itemRows, *below);
    } else if (at != items.begin()) {
        std::list<RotoItemPtr>::const_iterator above = at;
        --above;
        neighbour = rowOfItem(_imp->itemRows, *above);
        after = false;
    }
    int insertAt = 0;
    if (neighbour) {
        // The newest item's row, beside which new items usually go, is at an end of the rows.
        const int lastIndex = _imp->nameItem->childCount() - 1;
        const int neighbourIndex = (_imp->nameItem->child(lastIndex) == neighbour) ? lastIndex
            : (_imp->nameItem->child(0) == neighbour)                              ? 0
                                                                                   : _imp->nameItem->indexOfChild(neighbour);
        if (neighbourIndex < 0) {
            return false;
        }
        insertAt = neighbourIndex + (after ? 1 : 0);
    } else if (!_imp->itemRows.empty()) {
        return false;
    } else {
        insertAt = _imp->nameItem->childCount();
    }

    DSNodePrivate::ItemRow& entry = _imp->itemRows[item.get()];
    QTreeWidgetItem* row = _imp->createItemRows(item, &entry);
    {
        QSignalBlocker blockExpansion(_imp->nameItem->treeWidget());
        _imp->nameItem->insertChild(insertAt, row);
        expandBranches(row);
    }
    if (added) {
        added->push_back(row);
    }

    return true;
} // DSNode::insertItemRow

void
DSNode::setItemRowLabel(const RotoItemPtr& item)
{
    std::unordered_map<const RotoItem*, DSNodePrivate::ItemRow>::const_iterator found = _imp->itemRows.find(item.get());

    if ((found != _imp->itemRows.end()) && (found->second.item.lock() == item)) {
        found->second.row->setText(0, QString::fromUtf8(item->getLabel().c_str()));
    }
}

bool
DSNode::ownsItemKnob(const KnobI* knob) const
{
    return _imp->findItemKnob(knob) != nullptr;
}

QTreeWidgetItem*
DSNode::addItemKnobRows(const KnobIPtr& knob)
{
    DSNodePrivate::ItemKnob* itemKnob = _imp->findItemKnob(knob.get());

    if (!itemKnob || itemKnob->topRow || !itemKnobHasKeys(knob)) {
        return nullptr;
    }
    QTreeWidgetItem* itemRow = itemKnob->itemRow;
    const bool hadRows = itemRow->childCount() > 0;
    QTreeWidget* tree = _imp->nameItem->treeWidget();
    {
        QSignalBlocker blockExpansion(tree);
        _imp->addItemKnobTopRow(itemKnob, knob);
        expandBranches(itemKnob->topRow);
        // A row without children cannot have been collapsed by the user; new item rows open.
        if (!hadRows) {
            itemRow->setExpanded(true);
        }
    }

    return itemRow;
}

QTreeWidgetItem*
DSNode::removeUnkeyedItemKnobRows(const KnobIPtr& knob)
{
    DSNodePrivate::ItemKnob* itemKnob = _imp->findItemKnob(knob.get());

    if (!itemKnob || !itemKnob->topRow || itemKnobHasKeys(knob)) {
        return nullptr;
    }
    std::unordered_set<const DSKnob*> paintedRows;
    _imp->forgetRows(itemKnob->topRow, &paintedRows);
    delete itemKnob->topRow;
    itemKnob->topRow = nullptr;
    _imp->staleItemRows.insert(itemKnob->itemRow);

    return itemKnob->itemRow;
}

void
DSNode::setItemRowShown(QTreeWidgetItem* itemRow,
                        bool shown)
{
    if (itemRow->data(0, QT_ROLE_CONTEXT_IS_ANIMATED).toBool() == shown) {
        return;
    }
    itemRow->setData(0, QT_ROLE_CONTEXT_IS_ANIMATED, shown);
    _imp->shownItemRowCount += shown ? 1 : -1;
}

bool
DSNode::hasShownItemRows() const
{
    return _imp->shownItemRowCount > 0;
}

const std::vector<DSKnobPtr>&
DSNode::getNodeKnobRows() const
{
    return _imp->nodeKnobRows;
}

const std::map<double, int>&
DSNode::getItemRowKeyTimes(QTreeWidgetItem* itemRow)
{
    static const std::map<double, int> none;

    _imp->refreshItemKeyTimes();
    std::unordered_map<const QTreeWidgetItem*, std::map<double, int>>::const_iterator found = _imp->itemRowKeyTimes.find(itemRow);

    return (found != _imp->itemRowKeyTimes.end()) ? found->second : none;
}

const std::map<double, int>&
DSNode::getItemKeyTimes()
{
    _imp->refreshItemKeyTimes();

    return _imp->itemKeyTimes;
}

void
DSNode::markKeyTimesStale(QTreeWidgetItem* row)
{
    while (row && (row->parent() != _imp->nameItem)) {
        row = row->parent();
    }
    if (row && _imp->itemRowKeyTimes.count(row)) {
        _imp->staleItemRows.insert(row);
    }
}

void
DSNode::markAllKeyTimesStale()
{
    for (std::unordered_map<const QTreeWidgetItem*, std::map<double, int>>::const_iterator it = _imp->itemRowKeyTimes.begin(); it != _imp->itemRowKeyTimes.end(); ++it) {
        _imp->staleItemRows.insert(it->first);
    }
}

bool
DSNode::containsNodeContext() const
{
    for (int i = 0; i < _imp->nameItem->childCount(); ++i) {
        int childType = _imp->nameItem->child(i)->data(0, QT_ROLE_CONTEXT_TYPE).toInt();

        if (childType < eDopeSheetItemTypeKnobRoot) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_DopeSheet.cpp"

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

#ifndef DOPESHEET_H
#define DOPESHEET_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QTreeWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"

#include "Engine/Curve.h"
#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"


#define kReaderParamNameFirstFrame "firstFrame"
#define kReaderParamNameLastFrame "lastFrame"
#define kReaderParamNameStartAt "startAt"
#define kReaderParamNameFrameOffset "frameOffset"

NATRON_NAMESPACE_ENTER

class DopeSheetPrivate;
class DopeSheetSelectionModel;
class DopeSheetSelectionModelPrivate;
class DSKnobPrivate;
class DSNodePrivate;

class DSNode;
class DopeSheet;

typedef std::map<QTreeWidgetItem *, DSNodePtr> DSTreeItemNodeMap;
typedef std::map<QTreeWidgetItem *, DSKnobPtr> DSTreeItemKnobMap;
// typedefs

const int QT_ROLE_CONTEXT_TYPE = Qt::UserRole + 1;
const int QT_ROLE_CONTEXT_DIM = Qt::UserRole + 2;
const int QT_ROLE_CONTEXT_IS_ANIMATED = Qt::UserRole + 3;


bool nodeHasAnimation(const NodeGuiPtr &nodeGui);


/**
 * @brief The DSNode class describes a node context in the dope sheet.
 *
 * A node context is basically composed of a QTreeWidgetItem and a
 * NodeGui object.
 *
 * Use getTreeItem() to retrieve the tree widget item.
 *
 *
 * --- Retrieve node data ---
 *
 * A node context store a NodeGui object, which can be retrieved by using
 * getNodeGui().
 *
 * Use getInternalNode() to access to the Node object itself.
 *
 *
 * --- Child contexts ---
 *
 * According to the structure of a node, a DSNode stores a map composed of :
 * - a tree widget item named with a knob context text (knob name, dimension name).
 * - a DSKnob object (see below).
 *
 * Use getItemKnobMap() to get this map.
 *
 * The DSNode/DSKnob API is the dopesheet version of the Node/Knob organization.
 *
 *
 * -- Item types --
 *
 * Remember, the DopeSheetItemType enum describes each possible type for a
 * context.
 *
 * A DSNode stores this type because the dope sheet editor treats some types
 * of node differently. A DSNode can be a node exclusively composed of the
 * keyframes of its knobs. Another can be a reader node, which must be
 * drawn in a different way in the editor.
 *
 * Use getItemType() to retrieve this context type. Use isTimeNode() and
 * isRangeDrawingEnabled() to have more detailed infos about it.
 *
 * If you created a new node context type, please modify
 * isRangeDrawingEnabled() and canContainOtherNodeContexts() to handle it.
 *
 *
 * /!\ A better conception should remove the QTreeWidgetItem attribute
 * from this class.
 */
class DSNode
{
public:
    DSNode(DopeSheet *model,
           DopeSheetItemType itemType,
           const NodeGuiPtr &nodeGui,
           QTreeWidgetItem *nameItem);
    ~DSNode();

    QTreeWidgetItem * getTreeItem() const;

    NodeGuiPtr getNodeGui() const;
    NodePtr getInternalNode() const;

    const DSTreeItemKnobMap& getItemKnobMap() const;

    DopeSheetItemType getItemType() const;

    bool isTimeNode() const;

    bool isRangeDrawingEnabled() const;

    bool canContainOtherNodeContexts() const;
    bool containsNodeContext() const;

    /**
     * @brief Brings the rows of the node's curve-context items (one per drawable, each with a
     * Shape row for a Bezier and rows for the item's animatable knobs that have keys) in line with the context:
     * rows of gone items are deleted, new items get rows and surviving rows are moved into
     * render order, keeping their expansion, visibility and selection. Appends the item rows it
     * created or moved to addedOrMoved when given. Returns whether any rows were deleted.
     * No-op without a context.
     **/
    bool syncItemRows(std::vector<QTreeWidgetItem*>* addedOrMoved = nullptr);

    /**
     * @brief Gives the row of the item inserted at indexInLayer of its layer its place, when the
     * context has only its base layer and that item is the only one without a row. Returns
     * whether it did; when it did not, syncItemRows() must bring the rows in line instead.
     **/
    bool insertItemRow(int indexInLayer, std::vector<QTreeWidgetItem*>* added);

    void setItemRowLabel(const RotoItemPtr& item);

    // An item knob has rows only while it has keys, placed in the item's knob order.
    bool ownsItemKnob(const KnobI* knob) const;
    // Creates the knob's rows if it has keys and none yet. Returns its item's row when it did.
    QTreeWidgetItem* addItemKnobRows(const KnobIPtr& knob);
    // Deletes the knob's rows if it has no keys. Returns its item's row when it did.
    QTreeWidgetItem* removeUnkeyedItemKnobRows(const KnobIPtr& knob);

    void setItemRowShown(QTreeWidgetItem* itemRow, bool shown);
    bool hasShownItemRows() const;

    // The rows of the node's own knobs and their drivers, without the curve-context item rows
    const std::vector<DSKnobPtr>& getNodeKnobRows() const;

    /**
     * @brief Key times, with how many shown rows have a key there, of the rows under one item
     * row, and of the rows under all of them. Recounted on read for the item rows marked stale.
     **/
    const std::map<double, int>& getItemRowKeyTimes(QTreeWidgetItem* itemRow);
    const std::map<double, int>& getItemKeyTimes();

    // Marks stale the key times of the item row holding row, if any
    void markKeyTimesStale(QTreeWidgetItem* row);
    void markAllKeyTimesStale();

private:
    std::unique_ptr<DSNodePrivate> _imp;
};


/**
 * @brief The DSKnob class describes a knob context in the dope sheet.
 *
 * A knob context is basically composed of a QTreeWidgetItem and a
 * KnobGui object.
 *
 *
 * --- Simple and multidimensional knobs ---
 *
 * How the dope sheet treats the knobs of a node ?
 *
 * The main rule is : one knob context per dimension.
 *
 * According to Natron, a knob can have more than one dimension. In this case,
 * a DSKnob is created for each dimension and for the knob name.
 *
 * Example :
 * A knob named "Color" has three dimensions : r, g, b. The dope sheet will
 * treat it as :
 *
 * Color
 * - r
 * - g
 * - b
 *
 * So four contexts.
 *
 *
 * --- Dealing with dimensions ---
 *
 * A knob context also stores the dimension of the associated knob :
 * - 0 if the knob has one dimension.
 * - (N - X) if the knob has N dimensions. X refers to the current dimension.
 * - (-1) if the knob context is the root context of a multidim knob.
 *
 * getDimension() returns the dimension of the context.
 * isMuldiDimRoot() is a convenience function to check if the context is the
 * root of a multidim knob.
 *
 *
 * --- The QTreeWidgetItem-related API  ---
 *
 * Use getTreeItem() to retrieve the tree widget item.
 *
 * If 'this' is a knob root context and you want to obtain a pointer on the
 * tree widget item associated with a X dimension, use findDimTreeItem().
 *
 *
 * --- Retrieve knob data ---
 *
 * A knob context store a Knob object and the associated KnobGui object.
 *
 * Use getKnobGui() and getInternalKnob() to access to them.
 *
 *
 * /!\ A better conception should remove the QTreeWidgetItem attribute
 * from this class.
 */
class DSKnob
{
public:
    DSKnob(int dimension,
           QTreeWidgetItem *nameItem,
           const KnobGuiPtr& knobGui);

    // A row for a driver's start or end curve, under its knob's row.
    DSKnob(QTreeWidgetItem* nameItem,
           const KnobGuiPtr& knobGui,
           const DriverCurveGuiPtr& driverCurve);

    // A curve-context item's knob, which no panel shows
    DSKnob(int dimension,
           QTreeWidgetItem* nameItem,
           const KnobIPtr& knob,
           const RotoItemPtr& item);

    // A Bezier's shape keys
    DSKnob(QTreeWidgetItem* nameItem,
           const BezierPtr& bezier);

    // A stroke's painted frame
    DSKnob(QTreeWidgetItem* nameItem,
           const RotoStrokeItemPtr& stroke);
    ~DSKnob();

    QTreeWidgetItem * getTreeItem() const;
    QTreeWidgetItem * findDimTreeItem(int dimension) const;

    // Null for rows that have no KnobGui (item knobs and shape rows)
    KnobGuiPtr getKnobGui() const;
    KnobIPtr getInternalKnob() const;

    // The curve-context item the row belongs to, null for a node's own knob
    RotoItemPtr getRotoItem() const;

    // Set only for a shape row
    BezierPtr getBezier() const;
    bool isShape() const;

    // Set only for a painted frame row, whose single key shows the stroke's Lifetime frame and edits nothing
    bool isPaintedFrame() const;

    // The curve the row's keys live on: the driver curve on a driver row; null for a shape row
    CurvePtr getCurve(int dimension) const;

    // The row's keys; a shape row's keys carry the shape key's time and interpolation only
    KeyFrameSet getKeyFrames(int dimension) const;

    // The knob's dimension count, 1 for a shape row
    int getDimensionCount() const;

    bool isMultiDimRoot() const;
    int getDimension() const;

    DriverCurveGuiPtr getDriverCurve() const;

    // A driver row standing in for curves another driver row shows: its keys are not selectable.
    bool isHiddenDriverRow() const;

    // The row's dimension, or for a multi-dimension root any of them, is given by a value override.
    bool isDriven() const;

    // As isDriven(), for a replacing override only: an additive one leaves the keys editable.
    bool isLockedByDriver() const;

    void addDriverRow(DSKnob* row);
    const std::list<DSKnob*>& getDriverRows() const;

private:
    std::unique_ptr<DSKnobPrivate> _imp;
};

/**
 * @brief The DopeSheetKey struct describes a keyframe in a knob context.
 *
 * It is and should be used only to handle keyframe selections.
 */
class DopeSheetKey
{
public:
    DopeSheetKey(const DSKnobPtr& knob,
                 const KeyFrame& kf)
        : context(knob)
        , key(kf)
        , knob(knob ? knob->getInternalKnob() : KnobIPtr())
        , dimension(knob ? knob->getDimension() : 0)
        , bezier(knob ? knob->getBezier() : BezierPtr())
    {
        DSKnobPtr knobContext = context.lock();

        assert(knobContext);
    }

    DopeSheetKey(const DopeSheetKey& other)
        : context(other.context)
        , key(other.key)
        , knob(other.knob)
        , dimension(other.dimension)
        , bezier(other.bezier)
    {}

    friend bool operator==(const DopeSheetKey &key,
                           const DopeSheetKey &other)
    {
        DSKnobPtr knobContext = key.context.lock();
        DSKnobPtr otherKnobContext = other.context.lock();

        if (!knobContext || !otherKnobContext) {
            return false;
        }

        if (knobContext != otherKnobContext) {
            return false;
        }

        if ( key.key.getTime() != other.key.getTime() ) {
            return false;
        }

        if ( knobContext->getTreeItem() != otherKnobContext->getTreeItem() ) {
            return false;
        }

        if ( knobContext->getDimension() != otherKnobContext->getDimension() ) {
            return false;
        }

        if (key.bezier.lock() != other.bezier.lock()) {
            return false;
        }

        return true;
    }

    DSKnobPtr getContext() const
    {
        DSKnobPtr ret = context.lock();

        assert(ret);

        return ret;
    }

    DSKnobWPtr context;
    KeyFrame key;

    // The dope sheet recreates its knob contexts whenever a panel is rebuilt, so undo commands
    // address the key through the knob and dimension instead.
    KnobIWPtr knob;
    int dimension;

    // Set for a shape key, addressed by the Bezier and the key's time for the same reason
    BezierWPtr bezier;

    // A key of a dimension a replacing override gives: it has no effect, and is never selected or
    // edited. Under an additive override the key still counts and stays editable.
    bool isLockedByDriver() const;

    // Painted frame keys can be selected but never move, paste, delete or change interpolation
    bool isDisplayOnly() const
    {
        DSKnobPtr knobContext = context.lock();

        return knobContext && (knobContext->isPaintedFrame() || isLockedByDriver());
    }
};

typedef DopeSheetKeyPtr DopeSheetKeyPtr;
typedef std::list<DopeSheetKeyPtr> DopeSheetKeyPtrList;

/**
 * @brief The DopeSheet class is the model part of the dope sheet editor.
 *
 * A DopeSheet is basically a bundle of "contexts". A context is a instance
 * of a class composed with a QTreeWidgetItem and a Natron data. Currently,
 * the class handles two types of contexts :
 *
 * - Node context : described by the DSNode class.
 * - Knob context : described by the DSKnob class.
 *
 * It provides several functions to find contexts and some of their datas.
 *
 *
 * --- User interactions ---
 *
 * The model handles each type of user interaction (that modify the model,
 * of course). For example, a specific function move the selected keyframes,
 * another move a reader...
 *
 * If you want to create a custom undoable modification, you must add a public
 * function that push a QUndoCommand-derived instance on the model's undo stack.
 */
class DopeSheet
    : public QObject
{
    Q_OBJECT

public:


    DopeSheet(Gui *gui,
              DopeSheetEditor* editor,
              const TimeLinePtr &timeline);
    ~DopeSheet();

    // Model specific
    DSTreeItemNodeMap getItemNodeMap() const;

    void addNode(NodeGuiPtr nodeGui);
    void removeNode(NodeGui *node);

    DSNodePtr mapNameItemToDSNode(QTreeWidgetItem *nodeTreeItem) const;
    DSKnobPtr mapNameItemToDSKnob(QTreeWidgetItem *knobTreeItem) const;
    DSNodePtr findParentDSNode(QTreeWidgetItem *treeItem) const;
    DSNodePtr findDSNode(Node *node) const;
    DSNodePtr findDSNode(const KnobIPtr &knob) const;
    DSKnobPtr findDSKnob(const KnobGui* knobGui) const;
    DSKnobPtr findShapeDSKnob(const Bezier* bezier) const;

    bool isPartOfGroup(DSNode *dsNode) const;
    DSNodePtr getGroupDSNode(DSNode *dsNode) const;
    std::vector<DSNodePtr> getImportantNodes(DSNode *dsNode) const;
    DSNodePtr getNearestTimeNodeFromOutputs(DSNode *dsNode) const;
    Node * getNearestReader(DSNode *timeNode) const;
    DopeSheetSelectionModel * getSelectionModel() const;
    DopeSheetEditor* getEditor() const;

    // User interaction
    void deleteSelectedKeyframes();

    /**
     * @brief Delimits one drag in the view, from the press to the release: the moves, trims,
     * slips and transforms it pushes fold into one undo step, and the next drag makes another.
     **/
    void beginEditGesture();
    void endEditGesture();

    void moveSelectedKeysAndNodes(double dt);
    void trimReaderLeft(const DSNodePtr &reader, double newFirstFrame);
    void trimReaderRight(const DSNodePtr &reader, double newLastFrame);

    /**
     * @brief Moves the first (or with lastEnd the last) frame of a FrameRange to newFrame, kept on
     * its side of the other end.
     */
    void trimFrameRange(const DSNodePtr& frameRange, bool lastEnd, double newFrame);

    bool canSlipReader(const DSNodePtr &reader) const;

    void slipReader(const DSNodePtr &reader, double dt);
    void copySelectedKeys();
    void pasteKeys(bool relative);

    void pasteKeys(const std::vector<DopeSheetKey>& keys, bool relative);

    void setSelectedKeysInterpolation(KeyframeTypeEnum keyType);

    void transformSelectedKeys(const Transform::Matrix3x3& transform);

    void emit_modelChanged();

    // Lets a frame change on @p frameKnob refresh @p row without searching the rows
    void registerPaintedFrameRow(const KnobIPtr& frameKnob, const DSKnobPtr& row);
    void unregisterPaintedFrameRows(const std::unordered_set<const DSKnob*>& rows);

    // Index a Roto item's shape or knob row for findShapeDSKnob and findDSNode
    void registerItemRow(const DSKnobPtr& row);
    void unregisterItemRow(const DSKnobPtr& row);

    // Index the top row of a node's own knob for findDSKnob and findDSNode
    void registerNodeKnobRow(const DSKnobPtr& row);

    // Other
    SequenceTime getCurrentFrame() const;

    void renameSelectedNode();

Q_SIGNALS:
    void modelChanged();
    void nodeAdded(DSNode *dsNode);
    void nodeAboutToBeRemoved(DSNode *dsNode);
    void nodeRemoved(DSNode *dsNode);
    void keyframeSetOrRemoved(DSKnob *dsKnob);

    // The node's curve-context item rows were synced; the DSKnobs of removed items are gone
    void itemRowsRebuilt(DSNode* dsNode, const std::vector<QTreeWidgetItem*>& addedOrMoved);

private: /* functions */
    DSNodePtr createDSNode(const NodeGuiPtr &nodeGui, DopeSheetItemType itemType);

private Q_SLOTS:
    void onNodeNameChanged(const QString &name);
    void onKeyframeSetOrRemoved();
    void onDriverChanged();
    void onNodeNameEditDialogFinished();
    void onCurveContextItemsChanged();
    void onCurveContextItemInserted(int indexInLayer, int reason);
    void onCurveContextItemLabelChanged(const RotoItemPtr& item);
    void onShapeKeyframesChanged();
    void onPaintedFrameChanged();
    void onItemKnobKeyframesChanged();

private:
    std::unique_ptr<DopeSheetPrivate> _imp;
};


/**
 * @brief The DopeSheetSelectionModel class
 *
 *
 */
class DopeSheetSelectionModel
    : public QObject
{
    Q_OBJECT

public:
    enum SelectionType
    {
        SelectionTypeNoSelection = 0x0,
        SelectionTypeClear = 0x1,
        SelectionTypeAdd = 0x2,
        SelectionTypeToggle = 0x4,
        SelectionTypeRecurse = 0x8
    };

    Q_DECLARE_FLAGS(SelectionTypeFlags, SelectionType) DopeSheetSelectionModel(DopeSheet *dopeSheet);
    ~DopeSheetSelectionModel();

    void selectAll();
    void makeDopeSheetKeyframesForKnob(const DSKnobPtr &dsKnob, std::vector<DopeSheetKey> *result);

    void clearKeyframeSelection();
    void makeSelection(const std::vector<DopeSheetKey> &keys,
                       const std::vector<DSNodePtr>& rangeNodes,
                       DopeSheetSelectionModel::SelectionTypeFlags selectionFlags);

    bool isEmpty() const;

    void getCurrentSelection(DopeSheetKeyPtrList* keys, std::vector<DSNodePtr>* nodes) const;

    std::vector<DopeSheetKey> getKeyframesSelectionCopy() const;

    bool hasSingleKeyFrameTimeSelected(double* time) const;

    int getSelectedKeyframesCount() const;

    bool keyframeIsSelected(const DSKnobPtr &dsKnob, const KeyFrame &keyframe) const;

    DopeSheetKeyPtrList::iterator keyframeIsSelected(const DopeSheetKey &key) const;

    bool rangeIsSelected(const DSNodePtr& node) const;

    void emit_keyframeSelectionChanged(bool recurse);

    void onNodeAboutToBeRemoved(const DSNodePtr &removed);

    // Drops the selected keys whose row no longer exists
    void pruneExpiredKeys();

Q_SIGNALS:
    void keyframeSelectionChangedFromModel(bool recurse);

private:

    std::list<DSNodeWPtr>::iterator isRangeNodeSelected(const DSNodePtr& node);
    std::unique_ptr<DopeSheetSelectionModelPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

Q_DECLARE_OPERATORS_FOR_FLAGS(NATRON_NAMESPACE::DopeSheetSelectionModel::SelectionTypeFlags)

#endif // DOPESHEET_H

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

#ifndef Gui_NodeGraphDiffOverlay_h
#define Gui_NodeGraphDiffOverlay_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QGraphicsObject>
#include <QLineF>
#include <QRectF>
#include <QString>
#include <QtCore/QObject>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/ProjectMerge.h"

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A node that is not in the live graph, drawn where it was: a removed node of a graph
 * comparison, or a node one side of a merge conflict has. The graph selects it apart from the
 * nodes, so it takes no mouse button itself.
 **/
class NodeDiffGhostItem
    : public QGraphicsObject {
public:
    NodeDiffGhostItem(QGraphicsItem* parent,
                      const std::string& nodeId,
                      const QRectF& rect,
                      const QString& label,
                      const QColor& color);

    const std::string& nodeId() const
    {
        return _nodeId;
    }

    const QRectF& rect() const
    {
        return _rect;
    }

    void setGhostSelected(bool selected);

    // Draws the ghost faded, its badge excepted: a node an update adds that the user left out.
    void setDimmed(bool dimmed);

    bool isDimmed() const
    {
        return _dimmed;
    }

    bool isGhostSelected() const
    {
        return _selected;
    }

    // The change badge on the top edge, where a live node's sits, in the parent's coordinates.
    QRectF badgeRect() const;

    // Whether local, in the parent's coordinates, is on the ghost or its badge.
    bool hits(const QPointF& local) const;

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    std::string _nodeId;
    QRectF _rect;
    QString _label;
    QColor _color;
    bool _selected;
    bool _dimmed;
};

/**
 * @brief Dashed wires between ghosts and the nodes they were connected to, each in its own colour.
 **/
class NodeDiffWireItem
    : public QGraphicsObject {
public:
    struct Wire {
        QLineF line;
        QColor color;
    };

    explicit NodeDiffWireItem(QGraphicsItem* parent);

    void setWires(std::vector<Wire> wires);

    const std::vector<Wire>& wires() const
    {
        return _wires;
    }

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    std::vector<Wire> _wires;
    QRectF _bounds;
};

/**
 * @brief Shows the Gui's graph comparison over one node graph: added nodes tinted green, changed
 * ones amber with a change marker, and nodes only the compared version has drawn as red ghosts the
 * user can select. An update preview reads the other way round: the nodes the update adds are blue
 * ghosts, the live nodes it removes are tinted red, the local edits it keeps green, and the local
 * deletions it keeps are green ghosts. It also shows the live nodes where the update places them,
 * by a transform of their items that leaves the nodes' positions alone, so the preview is neither
 * saved nor undoable. None of it is saved with the project.
 **/
class NodeGraphDiffOverlay
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum TintEnum {
        eTintNone,
        eTintAdded,
        eTintChanged,
        // A live node an update preview would remove.
        eTintRemoved,
        // A live node whose own edits an update preview shows the update keeping.
        eTintLocal
    };

    NodeGraphDiffOverlay(NodeGraph* graph,
                         QGraphicsItem* nodeRoot);

    virtual ~NodeGraphDiffOverlay() OVERRIDE;

    // Draws the comparison again once control returns to the event loop.
    void schedule();

    // Call when node may have moved or changed shape.
    void noteNodeChanged(NodeGui* node);

    TintEnum tintOf(const NodeGui* node) const;

    int ghostCount() const;

    // The rectangle of the ghost at index, in the coordinates of node positions, or an empty one
    // past the last.
    QRectF ghostRect(int index) const;

    // The node IDs of the ghosts, in the order of ghostRect().
    std::vector<std::string> ghostIds() const;

    // The rectangle of the ghost of nodeId, empty when it has none.
    QRectF ghostRectOf(const std::string& nodeId) const;

    // The change badge of the ghost at index, in the coordinates of node positions, or an empty
    // rectangle past the last.
    QRectF ghostBadgeRect(int index) const;

    // The ghost under scenePos, topmost first; empty when there is none.
    std::string ghostIdAt(const QPointF& scenePos) const;

    std::vector<std::string> ghostIdsWithin(const QRectF& sceneRect) const;

    const std::set<std::string>& selectedGhostIds() const
    {
        return _selectedGhosts;
    }

    bool isGhostSelected(const std::string& nodeId) const
    {
        return _selectedGhosts.count(nodeId) != 0;
    }

    // Whether the ghost of nodeId is drawn faded; false when it has none.
    bool isGhostDimmed(const std::string& nodeId) const;

    // Ignores IDs without a ghost.
    void setGhostSelection(const std::set<std::string>& nodeIds);

    void toggleGhostSelected(const std::string& nodeId);

    void clearGhostSelection();

    // The ID of the group whose nodes the graph shows, empty for the top level.
    static std::string groupIdOf(const NodeGraph* graph);

    static QColor tintColor(TintEnum tint);

    static QColor removedColor();

    // The ghosts of the nodes an update preview would add.
    static QColor incomingColor();

    // Where the segment between the centres of source and reader leaves each of them.
    static QLineF wireBetween(const QRectF& source, const QRectF& reader);

Q_SIGNALS:
    void ghostSelectionChanged();

public Q_SLOTS:
    void refresh();

private:
    void fitTint(NodeGui* gui);
    void applyGhostSelection();
    void applyDisplayMoves(const ProjectMerge::ChangeSummary* summary,
                           const std::map<std::string, NodeGuiPtr>& live);

    NodeGraph* _graph;
    QGraphicsItem* _nodeRoot;
    std::vector<NodeDiffGhostItem*> _ghosts;
    NodeDiffWireItem* _wires;
    std::set<std::string> _selectedGhosts;
    std::unordered_map<const NodeGui*, TintEnum> _tints;
    // The live nodes a ghost has a wire to.
    std::unordered_set<const NodeGui*> _neighbours;
    // The live nodes an update preview shows where the update places them.
    std::map<std::string, NodeGuiWPtr> _displayMoved;
    bool _pending;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphDiffOverlay_h

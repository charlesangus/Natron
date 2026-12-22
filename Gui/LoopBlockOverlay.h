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

#ifndef Gui_LoopBlockOverlay_h
#define Gui_LoopBlockOverlay_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <set>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QGraphicsObject>
#include <QPainterPath>
#include <QPolygonF>
#include <QtCore/QObject>
#include <QtCore/QPointer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Paints the loop blocks of a node graph under its nodes, image loops, geometry for-each
 * loops, solvers and kernel loops alike: a hull around each block's nodes in the colour the block's nodes
 * share, a downward wedge under each begin and an upward one over the end (in a network, which
 * flows left to right, a wedge right of each begin and one left of the end), and, while any of
 * them is selected, the hull's outline and a ring round each. A template's block is the hull
 * alone, around its template node and members.
 **/
class LoopBlockItem
    : public QGraphicsObject {
public:
    struct Block {
        QColor color;
        QPainterPath hull;
        std::vector<QPolygonF> beginWedges;
        QPolygonF endWedge;
        std::vector<QRectF> beginRects;
        QRectF endRect;
        bool highlighted = false;
        bool hullOnly = false;
    };

    explicit LoopBlockItem(QGraphicsItem* parent);

    /**
     * @brief Takes the shapes in scene coordinates.
     **/
    void setBlocks(const std::vector<Block>& sceneBlocks);

    virtual QRectF boundingRect() const OVERRIDE FINAL;
    virtual void paint(QPainter* painter,
                       const QStyleOptionGraphicsItem* option,
                       QWidget* widget) OVERRIDE FINAL;

private:
    std::vector<Block> _blocks;
    QRectF _bounds;
};

/**
 * @brief Keeps a graph's LoopBlockItem up to date: which nodes form each block when the graph's
 * connections change, their shapes when nodes move or the selection changes. Both are coalesced
 * into one refresh per event loop pass.
 **/
class LoopBlockOverlay
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    LoopBlockOverlay(NodeGraph* graph,
                     QGraphicsItem* nodeRoot);

    virtual ~LoopBlockOverlay() OVERRIDE;

    /**
     * @brief Schedules a refresh; topology also recomputes which nodes form each block.
     **/
    void schedule(bool topology);

    /**
     * @brief The colour of a loop block, the same for the same loop name.
     **/
    static QColor pairColor(const std::string& loopName);

    /**
     * @brief The nodes of end's block: those on the paths from its begins to its body inputs
     * and the side branches feeding them, nested blocks included, in one walk up from end.
     **/
    static std::vector<NodePtr> bodyNodes(const NodePtr& end);

    /**
     * @brief The members of the template hull whose padding band, along its outline, is under
     * scenePos, followed by its template node, or nothing when no hull's band is there. The
     * innermost hull wins where bands overlap.
     **/
    std::vector<NodePtr> templateNodesAt(const QPointF& scenePos) const;

    /**
     * @brief The nodes of a graph a template's hull goes round, its template node left out: the
     * nodes whose origin names the template and the nodes on a path from one of them to another,
     * less the excluded IDs and template nodes.
     **/
    static std::vector<NodePtr> templateMembers(const NodesList& graphNodes,
                                                const std::string& key,
                                                const std::set<std::string>& excluded);

    /**
     * @brief The members of the hull of every template whose template node is among graphNodes,
     * by template key, as templateMembers() finds them with the import's exclusions.
     **/
    typedef std::map<std::string, std::set<Node*>> TemplateHulls;
    static TemplateHulls templateHulls(const NodesList& graphNodes,
                                       const ProjectPtr& project);

    /**
     * @brief The templates node belongs to: a template node's own, otherwise the one its origin
     * names and the ones whose hull holds it.
     **/
    static std::set<std::string> templatesOf(const NodePtr& node,
                                             const TemplateHulls& hulls);

    /**
     * @brief The key of the innermost template whose hull, drawn round its visible template
     * node and members, holds scenePos, or an empty string when none does.
     **/
    static std::string templateHullAt(const NodesList& graphNodes,
                                      const ProjectPtr& project,
                                      const QPointF& scenePos);

public Q_SLOTS:

    void refresh();

private Q_SLOTS:

    void onLoopNameChanged();

    void onTemplateMembershipChanged();

private:
    struct Membership {
        std::vector<NodeWPtr> begins;
        NodeWPtr end;
        std::vector<NodeWPtr> nodes;
        std::string name;
    };

    struct TemplateMembership {
        NodeWPtr templateNode;
        std::vector<NodeWPtr> nodes;
    };

    struct TemplateHit {
        QPainterPath hull;
        QPolygonF outline;
        std::vector<NodeWPtr> nodes;
    };

    void recomputeMembership();

    void disconnectNames();

    NodeGraph* _graph;
    QPointer<LoopBlockItem> _item;
    std::vector<Membership> _blocks;
    std::vector<TemplateMembership> _templates;
    // Smallest hull first, in scene coordinates, for clicks.
    std::vector<TemplateHit> _templateHits;
    // The block ends' name knobs, which colour the blocks.
    std::vector<KnobIWPtr> _watchedNames;
    bool _pending;
    bool _topologyDirty;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_LoopBlockOverlay_h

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

#ifndef NATRON_GUI_EDGE_H
#define NATRON_GUI_EDGE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QGraphicsLineItem>
#include <QLineF>
#include <QList>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

enum EdgeConnectorHighlightEnum {
    eEdgeConnectorHighlightNone,
    eEdgeConnectorHighlightHalo,
    eEdgeConnectorHighlightDimmed
};

struct ConnectorAnchor;
struct EdgePrivate;
class Edge
    : public QGraphicsLineItem
{
public:

    ///Used to make an input edge
    Edge(int inputNb,
         const NodeGuiPtr& dest,
         QGraphicsItem* parent = 0);

    ///Used to make an output edge
    Edge(const NodeGuiPtr & src,
         QGraphicsItem *parent = 0);

    virtual ~Edge() OVERRIDE;

    QRectF boundingRect() const OVERRIDE WARN_UNUSED_RETURN;

    QPainterPath shape() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Squared distance from point to the closest point on the segment (clamped to its
     * endpoints, not the infinite line through it). Both must be in the same coordinate space.
     **/
    static double dist2ToSegment(const QLineF& line, const QPointF& point);

    /**
     * @brief Squared distance from point to the closest point on path, flattened to segments.
     * Both must be in the same coordinate space.
     **/
    static double dist2ToPath(const QPainterPath& path, const QPointF& point);

    /**
     * @brief Whether the edge is drawn as a path between the connectors of its two nodes, which
     * happens when either of them is not a classic node. The Pipe Shape preference makes the path a
     * curve or a straight line.
     **/
    bool isPipe() const;

    // The path of a pipe in item coordinates, from the source to the destination; empty when the
    // edge is not one.
    QPainterPath getPipePath() const;

    // getPipePath() flattened into polylines, in item coordinates, kept until the path changes:
    // the gesture hit tests read it on every mouse move.
    const QList<QPolygonF>& getPipePolygons() const;

    // The bend point in item coordinates, where a Ctrl+click inserts a Dot; meaningful only while
    // the edge is connected at both ends.
    QPointF getBendPoint() const;

    /**
     * @brief The distance in viewport pixels from which an edge can be grabbed, grown with the
     * Pipe Width preference. A dangling edge (an unconnected input or an output stub) has no pipe
     * to click along, only its short stub, so it gets the larger radius.
     **/
    static double grabRadiusPixels(bool dangling);

    // The width across the base of a pipe's arrowhead in pixels, at node scale 1, from the Pipe
    // Width and Arrowhead Width preferences.
    static double arrowheadWidthPixels();

    // An input with no source, or an output stub.
    bool isDangling() const;

    // Whether scenePoint is on the drawn output nub; false for every edge not drawn as one. For a
    // Dot's ring (isDotRing()) it is whether scenePoint is in the ring's hit area, which is also its
    // shape(): see isPointInDotRingHitArea(), at the zoom and input direction the ring was last laid
    // out for.
    bool isScenePointOnNub(const QPointF& scenePoint) const;

    // Whether scenePoint is inside the arrowhead as laid out, drawn or not.
    bool isScenePointOnArrowhead(const QPointF& scenePoint) const;

    // The output of a Dot in the Nub style with the Ring handle: a ring around the disk, drawn only
    // while hovered.
    bool isDotRing() const;

    // The line a Dot's ring stroke follows, a circle or, with the gap facing its input, an arc, and
    // the stroke's width, in item coordinates; false when this is not a Dot's ring.
    bool getDotRingStroke(QPainterPath* centreLine, double* strokeWidth) const;

    // Re-reads the Pipe Width preference into the pen. The caller re-lays the line, whose arrow
    // head scales with the width.
    void refreshPipeWidth();

    void setSource(const NodeGuiPtr & src);

    void setSourceAndDestination(const NodeGuiPtr & src, const NodeGuiPtr & dst);

    int getInputNumber() const;

    void setInputNumber(int i);

    NodeGuiPtr getDest() const;
    NodeGuiPtr getSource() const;

    bool hasSource() const;

    /**
     * @brief Moves the source end of the drawn edge to src while a gesture carries it. target, in
     * item coordinates, is the connector the end would connect to if dropped there, if any.
     **/
    void dragSource(const QPointF& src, const ConnectorAnchor* target = NULL);

    // As dragSource(), for the destination end.
    void dragDest(const QPointF& dst, const ConnectorAnchor* target = NULL);

    // Left to the end of an open node refresh batch on the graph of the node owning the edge.
    void initLine();

    void initLineNow();

    void turnOnRenderingColor();

    void turnOffRenderingColor();

    void setUseHighlight(bool highlight);

    void setUseSelected(bool val);

    // Drawn in the highlight colour while a click at the cursor would pick this edge up. Scripts
    // read the state back through QGraphicsItem::data(kHoverHighlightDataKey).
    void setHoverHighlight(bool hover);

    bool isHoverHighlighted() const;

    static const int kHoverHighlightDataKey = 0;

    // Left undrawn while a node drag previews connections that would replace this edge: the pipe a
    // drop would splice into, or a free input or output stub the drop would connect. Scripts read
    // the state back through QGraphicsItem::data(kHiddenByPreviewDataKey).
    void setHiddenByPreview(bool hidden);

    bool isHiddenByPreview() const;

    static const int kHiddenByPreviewDataKey = 1;

    // Marks an input or output stub a gesture offers (halo) or passes over (dimmed), drawn until set
    // back to none. Scripts find the edge by data(kConnectorDataKindKey) == "classicEdge", its
    // owner's fully qualified name and its input number (-1 for an output stub), and read the state
    // as "halo", "dimmed" or "".
    void setConnectorHighlight(EdgeConnectorHighlightEnum highlight);

    static const int kConnectorDataKindKey = 2;
    static const int kConnectorHighlightDataKey = 3;
    static const int kConnectorInputDataKey = 4;
    static const int kConnectorNodeDataKey = 5;

    // Writes the kind, input number and owner name that scripts find the edge by; the owner calls
    // it again after a rename.
    void refreshScriptData();

    // Scripts read the pen a Link's or Local Link's revealed input edge is drawn with as
    // "dashed #rrggbb", and "" while it is not revealed. The owner calls it whenever the edge's
    // visibility is recomputed.
    void refreshLinkPenData();

    static const int kLinkPenDataKey = 6;

    bool isOutputEdge() const;

    static QColor selectionColorWithAlpha(int alpha = 255);

    bool isBendPointVisible() const;

    void setOptional(bool optional);

    void setDashed(bool dashed);

    void setBendPointVisible(bool visible);

    bool isRotoEdge() const;

    bool isMask() const;

    bool isNearbyBendPoint(const QPointF & scenePoint);

    void setLabel(const QString &label);

    // The input label item, or null for an output edge. Only test hooks read it.
    const NodeGraphSimpleTextItem* getLabelItem() const;

    // The segment the label was last laid out against, in item coordinates: input end to output
    // end, or node to free end for an unconnected input.
    QLineF getLabelSegment() const;

    /**
     * @brief Refresh the Edge properties such as dashed state, optional state, visibility etc...
     **/
    void refreshState();

    // @p asIfSelected ignores the Hide Inputs knob, which only hides inputs while unselected.
    bool computeVisibility(bool asIfSelected = false) const;

    /**
     * @brief Re-reads the source node's resolved data kind and caches the colour that kind is drawn
     * in; @p force recomputes the colour even when the kind is unchanged.
     * Public because a kind resolves from the whole connected component: an edit anywhere in it can
     * retype nodes whose own edges were not otherwise touched, and NodeGui refreshes those from
     * Node::dataKindChanged().
     * Like initLine(), left to the end of an open node refresh batch.
     **/
    void refreshDataKindPen(bool force = false);

    void refreshDataKindPenNow(bool force = false);

    // The cached colour of the data kind the edge carries or, for an unconnected input, accepts;
    // black for a kind without a colour of its own.
    QColor getKindColor() const;

    // The pen the line is stroked with in the current state, dashes included.
    QPen getDrawnPen() const;

private:
    // Lays the edge out as a pipe when either of its nodes is not a classic node; false otherwise.
    bool buildPipe(const NodeGuiPtr& source, const NodeGuiPtr& dest);

    // Lays out again the curves on the far side of a Dot this edge ends at, whose direction through
    // the Dot depends on this edge.
    void relayDotNeighbourPipes();

    void dropPipe();

    /**
     * @brief Draws the carried edge as the curve it becomes once connected, when the Pipe Shape is
     * Bezier and its fixed end or target is not a classic node; false, leaving the edge alone,
     * otherwise. freeEnd is where the moved end is, in item coordinates.
     **/
    bool layDraggedPipe(bool movesDest, const QPointF& freeEnd, const ConnectorAnchor* target);

    /**
     * @brief Places the labels of every unconnected input of this edge's node together, so that
     * none overlaps another; nodeBody is the node's outline in item coordinates. Each sibling's
     * arrow is read as last laid out, so the last of them laid out leaves them all right.
     **/
    void layDanglingInputLabels(const QRectF& nodeBody);

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *options, QWidget *parent = 0) OVERRIDE FINAL;

    virtual QVariant itemChange(GraphicsItemChange change, const QVariant& value) OVERRIDE;

    void invalidateGraphNavigator();

    void appearanceChanged();

    std::unique_ptr<EdgePrivate> _imp;
};

// One edge under consideration by pickNearestEdgeCandidate(), with its line already mapped to
// the coordinate space scenePos is in (scene space, for NodeGraph::hasItemNearbyMouse).
struct EdgeNearbyCandidate {
    QLineF line;
    bool isDangling; // grabbed with danglingGrabRadius, not grabRadius
    // scenePos is on the candidate's drawn output nub. The pipes a connected output feeds leave from
    // under its nub, so a press there must pull a new pipe rather than pick one of them up.
    bool onNub = false;
    // scenePos is on the candidate's arrowhead, which picks it over pipes that pass nearer, whatever
    // its grab radius; a Dot's input arrowhead sits among the pipes leaving the Dot's centre.
    bool onArrowhead = false;
    // The candidate is a Dot's ring: it is picked only when scenePos is in its hit area (onNub),
    // and then over every candidate that is neither on its nub nor on its arrowhead.
    bool isDotRing = false;
    // When not negative, the squared distance from scenePos to the edge as drawn, used in place of
    // the distance to line: a pipe between two port lists is a curve.
    double drawnDist2 = -1.;
};

/**
 * @brief Whether candidate is within its own grab radius of scenePos (danglingGrabRadius for an
 * unconnected input or output stub, grabRadius for everything else) or has onArrowhead set;
 * *dist2 receives the squared distance from scenePos to it (drawnDist2, or to its line) either way.
 **/
bool isEdgeCandidateWithinReach(const QPointF& scenePos,
                                const EdgeNearbyCandidate& candidate,
                                double grabRadius,
                                double danglingGrabRadius,
                                double* dist2);

/**
 * @brief Returns the index into candidates of the one closest to scenePos (see drawnDist2), among
 * those within their own grab radius (danglingGrabRadius for an unconnected input or output stub,
 * grabRadius for everything else) or with onArrowhead set, or -1 if none qualify. A candidate with
 * onNub set wins over every one without it, then one with onArrowhead set over the rest, except
 * that a Dot's ring ranks between the two: under any onNub or onArrowhead candidate, over the rest.
 **/
int pickNearestEdgeCandidate(const QPointF& scenePos,
                             const std::vector<EdgeNearbyCandidate>& candidates,
                             double grabRadius,
                             double danglingGrabRadius);

// The fraction of a Dot's ring left open around the direction its input pipe arrives from, so
// that a press beside the Dot on that side picks the input pipe up instead of pulling a new one.
constexpr double kDotRingGapFraction = 0.3;

// Where a Dot's ring can be grabbed, in the coordinates of its edge: from the disk's edge
// (innerRadius, exclusive) out to outerRadius about centre, less the gap when hasGap is set.
// gapAngle is the gap's middle, in radians from the +x axis towards +y (the graph's y points down).
struct DotRingGeometry {
    QPointF centre;
    double innerRadius = 0.;
    double outerRadius = 0.;
    bool hasGap = false;
    double gapAngle = 0.;
};

/**
 * @brief The middle of a Dot ring's gap, facing inputSource (the far end of the Dot's input pipe)
 * from the Dot's centre; false when the two points coincide and there is no direction to face.
 **/
bool dotRingGapAngle(const QPointF& centre, const QPointF& inputSource, double* gapAngle);

bool isPointInDotRingHitArea(const DotRingGeometry& ring, const QPointF& point);

// The hit area of isPointInDotRingHitArea() as a path, up to the curves' flattening.
QPainterPath dotRingHitPath(const DotRingGeometry& ring);

// The circle of the given radius about the ring's centre, less the ring's gap.
QPainterPath dotRingArcPath(const DotRingGeometry& ring, double radius);

/**
 * @brief An arrow in the graph representing an expression between 2 nodes or that one node is a clone of another.
 **/
class LinkArrow
    : public QObject, public QGraphicsLineItem
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    LinkArrow(const NodeGuiPtr& master,
              const NodeGuiPtr& slave,
              QGraphicsItem* parent);

    virtual ~LinkArrow();

    void setColor(const QColor & color);

    void setArrowHeadColor(const QColor & headColor);

    void setWidth(int lineWidth);

    /**
     * @brief An undirected link is drawn without an arrow head.
     **/
    void setUndirected(bool undirected);

    void setDashed(bool dashed);

    /**
     * @brief Moves the line sideways, keeping it parallel to the run between the two nodes'
     * centres, by @p slot line spacings along that run's normal. 0 draws it on the run.
     **/
    void setParallelOffset(double slot);

    QRectF boundingRect() const OVERRIDE WARN_UNUSED_RETURN;

public Q_SLOTS:

    /**
     * @brief Called when one of the 2 nodes is moved
     **/
    void refreshPosition();

private:

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *options, QWidget *parent = 0) OVERRIDE FINAL;
    NodeGuiWPtr _master, _slave;
    QPolygonF _arrowHead;
    QColor _renderColor;
    QColor _headColor;
    int _lineWidth;
    bool _undirected;
    bool _dashed;
    double _parallelSlot;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_EDGE_H

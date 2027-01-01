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

#ifndef NATRON_GUI_CONNECTORLAYOUT_H
#define NATRON_GUI_CONNECTORLAYOUT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPointF>
#include <QRectF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

class QGraphicsItem;

NATRON_NAMESPACE_ENTER

/**
 * @brief Where an edge meets one connector of a node, in the coordinates of the item that asked
 * (the edge itself, so that both ends of a line are in the same space).
 **/
struct ConnectorAnchor {
    QPointF point;
    // Unit direction from point towards the far end of a connection, y pointing down.
    QPointF tangent;
    // The node outline a straight edge is clipped against. Null when the edge ends at point.
    QRectF outline;
};

enum ConnectorKindEnum {
    eConnectorKindNone,
    eConnectorKindInput,
    eConnectorKindOutput
};

struct ConnectorHit {
    ConnectorKindEnum kind = eConnectorKindNone;
    int inputNb = -1;
    std::string outputName;
    // Squared scene distance from the tested point to the connector.
    double dist2 = 0.;
};

/**
 * @brief A node's run of variadic inputs, which shows the inputs up to its last connected one,
 * then one spare to connect next. Every field is -1 when the node has no variadic input.
 **/
struct VariadicRun {
    int first = -1;
    int last = -1;
    int lastConnected = -1;
    // -1 when every input of the run is connected.
    int spare = -1;

    bool hides(int inputNb) const
    {
        return (first >= 0) && (inputNb >= first) && (inputNb <= last) && (inputNb > lastConnected) && (inputNb != spare);
    }
};

// Reads the connections the graph draws, so that every node style agrees on the spare.
VariadicRun variadicRun(const NodePtr& node);

/**
 * @brief How one node places its connectors: the anchor and direction of each input and named
 * output, and which of them lies under a point. Each NodeGui owns one; Edge takes both of its ends
 * from the layouts of the nodes it joins.
 **/
class ConnectorLayout {
public:
    explicit ConnectorLayout(NodeGui* node);

    virtual ~ConnectorLayout();

    NodeGui* getNodeGui() const;

    /**
     * @brief Forgets the placement of the inputs, before the node replaces its input edges with
     * inputCount new ones. A new edge draws itself as soon as it is made, so an input it asks for
     * must already have its unplaced default.
     **/
    virtual void resetInputs(std::size_t inputCount) = 0;

    /**
     * @brief Places the node's inputs after they, or their connections, changed, and redraws the
     * unconnected ones.
     **/
    virtual void layoutInputs() = 0;

    virtual ConnectorAnchor inputAnchor(int inputNb, const QGraphicsItem* space) const = 0;

    /**
     * @brief An empty outputName is the node's main output, the only one a classic node has.
     **/
    virtual ConnectorAnchor outputAnchor(const std::string& outputName, const QGraphicsItem* space) const = 0;

    /**
     * @brief Where a connection that reads the node as a whole leaves it, as a Viewer's does: the
     * Viewer picks which output it shows by layer, so its pipe must not seem to leave one output.
     **/
    virtual ConnectorAnchor nodeAnchor(const QGraphicsItem* space) const
    {
        return outputAnchor(std::string(), space);
    }

    /**
     * @brief Whether the node has an output edge: the stub drawn below an unconnected output, which
     * is picked up to connect it.
     **/
    virtual bool hasOutputEdge() const
    {
        return true;
    }

    /**
     * @brief Whether an unconnected input or output is drawn as a dangling edge. When not, its
     * connector stands for it, and its edge is only drawn while a gesture carries it.
     **/
    virtual bool drawsDanglingEdges() const
    {
        return true;
    }

    /**
     * @brief Whether the layout draws input inputNb at all; the edge of one it does not draw is
     * hidden.
     **/
    virtual bool showsInput(int /*inputNb*/) const
    {
        return true;
    }

    /**
     * @brief Whether connecting or disconnecting an input can move the node's connectors, so that
     * the node lays its inputs out again after every connection change.
     **/
    virtual bool layoutFollowsConnections() const
    {
        return false;
    }

    /**
     * @brief The node's connector nearest scenePos among those within reach of it, or a hit of
     * kind eConnectorKindNone. An unconnected input is reached from danglingGrabRadius, anything
     * else from grabRadius.
     **/
    virtual ConnectorHit hitTest(const QPointF& scenePos,
                                 double grabRadius,
                                 double danglingGrabRadius) const
        = 0;

    /**
     * @brief Whether edge, drawn for one of this node's connectors, is within reach of scenePos;
     * *dist2 receives the squared scene distance to it either way. Radii as for hitTest().
     **/
    virtual bool hitEdge(const Edge* edge,
                         const QPointF& scenePos,
                         double grabRadius,
                         double danglingGrabRadius,
                         double* dist2) const;

    /**
     * @brief hitEdge() for an edge drawn as its straight line, which is how an edge that belongs to
     * no layout is reached too.
     **/
    static bool hitEdgeLine(const Edge* edge,
                            const QPointF& scenePos,
                            double grabRadius,
                            double danglingGrabRadius,
                            double* dist2);

    /**
     * @brief Marks connectors as those a gesture offers, until clearConnectorHighlights(). A
     * layout that draws no such marks ignores it.
     **/
    virtual void highlightConnectors(const std::vector<ConnectorHit>& connectors);

    virtual void clearConnectorHighlights();

protected:
    NodeGui* const _node;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_CONNECTORLAYOUT_H

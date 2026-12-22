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

#ifndef NATRON_GUI_VERTICALLAYOUT_H
#define NATRON_GUI_VERTICALLAYOUT_H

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
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/ConnectorLayout.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The vertical node's sizes in scene units at zoom 1, before scaling for the screen's DPI.
 **/
struct VerticalMetrics {
    static constexpr double bodyWidth = 80.;
    static constexpr double bodyHeight = 38.;
    static constexpr double connectorRadius = 7.;
    // How far from its centre a press, hover or drop takes a connector: well past the drawn dot,
    // so that it is easy to hit, and no more than half the spacing, so that neighbours' areas
    // never overlap.
    static constexpr double connectorHitRadius = 12.;
    static constexpr double connectorSpacing = 24.;
    static constexpr double cornerRadius = 6.;
    // From this many inputs on, not counting masks, a node shows only what is connected and one
    // spare, so that it stays as narrow as its connections allow.
    static constexpr int foldInputCount = 5;
};

/**
 * @brief What the vertical node body is laid out from. Sizes are in scene units at zoom 1.
 **/
struct VerticalGeometryParams {
    // The body's size before it widens or grows to fit its connectors.
    double bodyWidth = 0.;
    double bodyHeight = 0.;
    // The least distance between the centres of two connectors on the same side.
    double spacing = 0.;
    // The least distance from a connector's centre to either end of its side, which keeps it off
    // the body's rounded corners.
    double inset = 0.;
    // One entry per drawn input, in input order: true for a mask, which enters from the right.
    std::vector<bool> masks;
    // Whether a spare connector, the next input of a variadic run, follows the inputs on top.
    bool variadic = false;
    // The outputs across the bottom; none stands for the single unnamed output.
    std::vector<std::string> outputNames;
};

/**
 * @brief Connector centres and their outward unit directions (y down), relative to the body's
 * top left corner.
 **/
struct VerticalGeometry {
    double bodyWidth = 0.;
    double bodyHeight = 0.;
    // One per entry of VerticalGeometryParams::masks.
    std::vector<QPointF> inputPoints;
    std::vector<QPointF> inputTangents;
    bool hasSpare = false;
    QPointF sparePoint;
    QPointF spareTangent;
    // One per output, never empty.
    std::vector<QPointF> outputPoints;
    std::vector<QPointF> outputTangents;
};

enum VerticalInputShownEnum {
    eVerticalInputHidden = 0,
    eVerticalInputShown,
    eVerticalInputSpare
};

struct VerticalInputState {
    // Whether the node lists the input at all, which hidden and roto brush inputs are not.
    bool listed = true;
    bool mask = false;
    bool connected = false;
};

/**
 * @brief Whether a node with listedInputs inputs, masks not counted, shows only its connected
 * inputs and a spare. Inspector nodes, whose inputs are a numbered list, always do.
 **/
bool verticalInputsFold(int listedInputs, bool inspector);

/**
 * @brief How each input is drawn. A variadic run shows its inputs up to the last connected one
 * and a spare after it. Without one, a folding node does the same over all its inputs bar the
 * masks, which are always shown; any other node shows every listed input.
 **/
std::vector<VerticalInputShownEnum> verticalShownInputs(const std::vector<VerticalInputState>& inputs,
                                                        const VariadicRun& run,
                                                        bool folds);

/**
 * @brief Inputs spread evenly across the top, masks down the right side, outputs across the
 * bottom. The body widens, or for masks grows taller, so that no two connectors on a side are
 * closer than params.spacing and none is closer than params.inset to a corner.
 **/
VerticalGeometry computeVerticalGeometry(const VerticalGeometryParams& params);

/**
 * @brief The index of the point nearest pos among those no farther from it than their own radius
 * (radii[i] for points[i]), or -1; *dist2 receives the squared distance to the one found.
 **/
int nearestConnectorPoint(const std::vector<QPointF>& points,
                          const std::vector<double>& radii,
                          const QPointF& pos,
                          double* dist2 = 0);

/**
 * @brief Lays a node out as a compact body with its inputs entering from above, its masks from
 * the right and its outputs leaving below. A variadic run, or a node with many inputs, shows its
 * connected inputs and one spare after them.
 **/
class VerticalLayout
    : public ConnectorLayout {
public:
    explicit VerticalLayout(NodeGui* node);

    virtual ~VerticalLayout() OVERRIDE;

    static double defaultBodyWidth();
    static double defaultBodyHeight();
    static double connectorSpacing();
    static double connectorRadius();
    // The radius a connector is drawn with while hovered.
    static double hoveredConnectorRadius();
    // How far from its centre a press, hover or drop takes a connector.
    static double connectorHitRadius();
    static double cornerRadius();

    // The body's size for the inputs as last laid out.
    double bodyWidth() const;
    double bodyHeight() const;

    // Where a drawn connector sits in the node's own coordinates.
    bool inputConnectorPosition(int inputNb, QPointF* nodePoint, QPointF* tangent) const;
    QPointF outputConnectorPosition() const;

    // Whether input inputNb is drawn: hidden inputs and the inputs of a variadic run past its
    // spare are not.
    bool isInputDrawn(int inputNb) const;

    // Whether input inputNb is the spare that follows a variadic run's connected inputs.
    bool isSpareInput(int inputNb) const;

    // The name shown for a connector on hover.
    std::string connectorName(const ConnectorHit& hit) const;

    virtual void resetInputs(std::size_t inputCount) OVERRIDE FINAL;
    virtual void layoutInputs() OVERRIDE FINAL;
    virtual ConnectorAnchor inputAnchor(int inputNb, const QGraphicsItem* space) const OVERRIDE FINAL;
    virtual ConnectorAnchor outputAnchor(const std::string& outputName, const QGraphicsItem* space) const OVERRIDE FINAL;
    virtual ConnectorHit hitTest(const QPointF& scenePos,
                                 double grabRadius,
                                 double danglingGrabRadius) const OVERRIDE FINAL;
    virtual bool showsInput(int inputNb) const OVERRIDE FINAL;
    virtual bool layoutFollowsConnections() const OVERRIDE FINAL
    {
        return true;
    }
    virtual bool drawsDanglingEdges() const OVERRIDE FINAL
    {
        return false;
    }

    // Recomputes which inputs are drawn and where, from the node's current inputs.
    void computeGeometry();

private:
    ConnectorAnchor anchorAt(const QPointF& nodePoint, const QPointF& tangent, const QGraphicsItem* space) const;

    QPointF bodyOrigin() const;

    std::size_t _inputCount;
    // Per input: its index into _geometry.inputPoints, kSpareSlot for the spare, or -1 when the
    // input is not drawn.
    std::vector<int> _slots;
    VerticalGeometry _geometry;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VERTICALLAYOUT_H

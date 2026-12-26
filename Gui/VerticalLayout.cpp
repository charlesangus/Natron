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

#include "VerticalLayout.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QGraphicsItem>
#include <QPolygonF>
#include <QRectF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"

#include "Gui/Edge.h"
#include "Gui/NodeGui.h"
#include "Gui/VerticalNodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kSpareSlot = -2;

// The length a side needs for count connectors.
double
sideLength(int count,
           const VerticalGeometryParams& params)
{
    return (count > 0) ? (2. * params.inset + (count - 1) * params.spacing) : 0.;
}

// Where connector index of count sits along a side: in the middle of its even share of the side,
// or, when that puts the outer ones too near the corners, spread between the two insets.
double
evenlySpaced(int index,
             int count,
             double length,
             double inset)
{
    if (count < 2) {
        return length / 2.;
    }
    const double first = std::max(inset, length / (2. * count));

    return first + index * (length - 2. * first) / (count - 1);
}

VerticalGeometryParams
defaultGeometryParams()
{
    VerticalGeometryParams params;

    params.bodyWidth = VerticalLayout::defaultBodyWidth();
    params.bodyHeight = VerticalLayout::defaultBodyHeight();
    params.spacing = VerticalLayout::connectorSpacing();
    params.inset = VerticalLayout::cornerRadius() + VerticalLayout::connectorRadius();

    return params;
}
} // namespace

VerticalGeometry
computeVerticalGeometry(const VerticalGeometryParams& params)
{
    VerticalGeometry g;
    int topCount = 0;
    int maskCount = 0;

    for (bool mask : params.masks) {
        if (mask) {
            ++maskCount;
        } else {
            ++topCount;
        }
    }
    const int topSlots = topCount + (params.variadic ? 1 : 0);
    const int outputCount = std::max<int>(1, (int)params.outputNames.size());
    const int widestSide = std::max(topSlots, outputCount);

    g.bodyWidth = std::max(params.bodyWidth, sideLength(widestSide, params));
    g.bodyHeight = std::max(params.bodyHeight, sideLength(maskCount, params));

    int top = 0;
    int side = 0;
    g.inputPoints.reserve(params.masks.size());
    g.inputTangents.reserve(params.masks.size());
    for (bool mask : params.masks) {
        if (mask) {
            g.inputPoints.push_back(QPointF(g.bodyWidth, evenlySpaced(side++, maskCount, g.bodyHeight, params.inset)));
            g.inputTangents.push_back(QPointF(1., 0.));
        } else {
            g.inputPoints.push_back(QPointF(evenlySpaced(top++, topSlots, g.bodyWidth, params.inset), 0.));
            g.inputTangents.push_back(QPointF(0., -1.));
        }
    }
    if (params.variadic) {
        g.hasSpare = true;
        g.sparePoint = QPointF(evenlySpaced(top, topSlots, g.bodyWidth, params.inset), 0.);
        g.spareTangent = QPointF(0., -1.);
    }
    for (int i = 0; i < outputCount; ++i) {
        g.outputPoints.push_back(QPointF(evenlySpaced(i, outputCount, g.bodyWidth, params.inset), g.bodyHeight));
        g.outputTangents.push_back(QPointF(0., 1.));
    }

    return g;
} // computeVerticalGeometry

bool
verticalInputsFold(int listedInputs,
                   bool inspector)
{
    return inspector || (listedInputs >= VerticalMetrics::foldInputCount);
}

std::vector<VerticalInputShownEnum>
verticalShownInputs(const std::vector<VerticalInputState>& inputs,
                    const VariadicRun& run,
                    bool folds)
{
    const int count = (int)inputs.size();
    std::vector<VerticalInputShownEnum> shown(count, eVerticalInputHidden);
    if (run.first >= 0) {
        for (int i = 0; i < count; ++i) {
            if (!inputs[i].listed) {
                continue;
            }
            if (i == run.spare) {
                shown[i] = eVerticalInputSpare;
            } else if (!run.hides(i)) {
                shown[i] = eVerticalInputShown;
            }
        }

        return shown;
    }
    int lastConnected = -1;
    for (int i = 0; i < count; ++i) {
        if (inputs[i].listed && !inputs[i].mask && inputs[i].connected) {
            lastConnected = i;
        }
    }
    bool spareTaken = false;
    for (int i = 0; i < count; ++i) {
        if (!inputs[i].listed) {
            continue;
        }
        if (!folds || inputs[i].mask || (i <= lastConnected)) {
            shown[i] = eVerticalInputShown;
        } else if (!spareTaken) {
            shown[i] = eVerticalInputSpare;
            spareTaken = true;
        }
    }

    return shown;
}

int
nearestConnectorPoint(const std::vector<QPointF>& points,
                      const std::vector<double>& radii,
                      const QPointF& pos,
                      double* dist2)
{
    int nearest = -1;
    double best = 0.;

    for (std::size_t i = 0; (i < points.size()) && (i < radii.size()); ++i) {
        const QPointF d = points[i] - pos;
        const double d2 = d.x() * d.x() + d.y() * d.y();
        if ((d2 > radii[i] * radii[i]) || ((nearest >= 0) && (d2 >= best))) {
            continue;
        }
        nearest = (int)i;
        best = d2;
    }
    if ((nearest >= 0) && dist2) {
        *dist2 = best;
    }

    return nearest;
}

VerticalLayout::VerticalLayout(NodeGui* node)
    : ConnectorLayout(node)
    , _inputCount(0)
{
    _geometry = computeVerticalGeometry(defaultGeometryParams());
}

VerticalLayout::~VerticalLayout()
{
}

double
VerticalLayout::defaultBodyWidth()
{
    return TO_DPIX(VerticalMetrics::bodyWidth);
}

double
VerticalLayout::defaultBodyHeight()
{
    return TO_DPIY(VerticalMetrics::bodyHeight);
}

double
VerticalLayout::connectorSpacing()
{
    return TO_DPIX(VerticalMetrics::connectorSpacing);
}

double
VerticalLayout::connectorRadius()
{
    return TO_DPIX(VerticalMetrics::connectorRadius);
}

double
VerticalLayout::hoveredConnectorRadius()
{
    return 1.2 * connectorRadius();
}

double
VerticalLayout::connectorHitRadius()
{
    return TO_DPIX(VerticalMetrics::connectorHitRadius);
}

double
VerticalLayout::cornerRadius()
{
    return TO_DPIX(VerticalMetrics::cornerRadius);
}

double
VerticalLayout::bodyWidth() const
{
    return _geometry.bodyWidth;
}

double
VerticalLayout::bodyHeight() const
{
    return _geometry.bodyHeight;
}

QPointF
VerticalLayout::bodyOrigin() const
{
    return _node->bodyRect().topLeft();
}

bool
VerticalLayout::isInputDrawn(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < (int)_slots.size()) && (_slots[inputNb] != -1);
}

bool
VerticalLayout::isSpareInput(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < (int)_slots.size()) && (_slots[inputNb] == kSpareSlot);
}

bool
VerticalLayout::showsInput(int inputNb) const
{
    return isInputDrawn(inputNb);
}

bool
VerticalLayout::inputConnectorPosition(int inputNb,
                                       QPointF* nodePoint,
                                       QPointF* tangent) const
{
    if (!isInputDrawn(inputNb)) {
        return false;
    }
    const int slot = _slots[inputNb];
    if (slot == kSpareSlot) {
        *nodePoint = bodyOrigin() + _geometry.sparePoint;
        *tangent = _geometry.spareTangent;
    } else {
        *nodePoint = bodyOrigin() + _geometry.inputPoints[slot];
        *tangent = _geometry.inputTangents[slot];
    }

    return true;
}

QPointF
VerticalLayout::outputConnectorPosition() const
{
    return bodyOrigin() + _geometry.outputPoints.front();
}

void
VerticalLayout::computeGeometry()
{
    _slots.assign(_inputCount, -1);

    NodePtr node = _node->getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        _geometry = computeVerticalGeometry(defaultGeometryParams());

        return;
    }
    const VariadicRun run = variadicRun(node);
    const std::vector<NodeWPtr>& connections = node->getGuiInputs();
    std::vector<VerticalInputState> inputs(_inputCount);
    int listedInputs = 0;
    for (int i = 0; i < (int)_inputCount; ++i) {
        inputs[i].listed = node->isInputVisible(i) && !effect->isInputRotoBrush(i);
        inputs[i].mask = effect->isInputMask(i);
        inputs[i].connected = (i < (int)connections.size()) && connections[i].lock();
        if (inputs[i].listed && !inputs[i].mask) {
            ++listedInputs;
        }
    }
    const bool folds = verticalInputsFold(listedInputs, dynamic_cast<InspectorNode*>(node.get()) != 0);
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(inputs, run, folds);

    VerticalGeometryParams params = defaultGeometryParams();
    for (int i = 0; i < (int)_inputCount; ++i) {
        if (shown[i] == eVerticalInputSpare) {
            _slots[i] = kSpareSlot;
            params.variadic = true;
        } else if (shown[i] == eVerticalInputShown) {
            _slots[i] = (int)params.masks.size();
            params.masks.push_back(inputs[i].mask);
        }
    }
    _geometry = computeVerticalGeometry(params);
} // VerticalLayout::computeGeometry

void
VerticalLayout::resetInputs(std::size_t inputCount)
{
    _inputCount = inputCount;
    _slots.assign(_inputCount, -1);
}

void
VerticalLayout::layoutInputs()
{
    const double oldWidth = _geometry.bodyWidth;
    const double oldHeight = _geometry.bodyHeight;

    computeGeometry();
    if ((_geometry.bodyWidth != oldWidth) || (_geometry.bodyHeight != oldHeight)) {
        _node->refreshSize();
    }
    const std::vector<Edge*>& inputEdges = _node->getInputsArrows();
    for (std::size_t i = 0; i < inputEdges.size(); ++i) {
        inputEdges[i]->initLine();
    }
    _node->refreshEdgesVisility();
    if (VerticalNodeGui* vertical = dynamic_cast<VerticalNodeGui*>(_node)) {
        vertical->refreshInputNames();
    }
    _node->update();
}

ConnectorAnchor
VerticalLayout::anchorAt(const QPointF& nodePoint,
                         const QPointF& tangent,
                         const QGraphicsItem* space) const
{
    ConnectorAnchor anchor;
    const double r = connectorRadius();

    anchor.point = space->mapFromItem(_node, nodePoint);
    anchor.tangent = tangent;
    // Edges are clipped against this, so a pipe stops at the connector's dot.
    anchor.outline = space->mapFromItem(_node, QRectF(nodePoint.x() - r, nodePoint.y() - r, 2 * r, 2 * r)).boundingRect();

    return anchor;
}

ConnectorAnchor
VerticalLayout::inputAnchor(int inputNb,
                            const QGraphicsItem* space) const
{
    QPointF point;
    QPointF tangent;
    if (!inputConnectorPosition(inputNb, &point, &tangent)) {
        // An input that is not drawn still needs an outline its hidden edge can be clipped against.
        point = bodyOrigin() + QPointF(_geometry.bodyWidth / 2., 0.);
        tangent = QPointF(0., -1.);
    }

    return anchorAt(point, tangent, space);
}

ConnectorAnchor
VerticalLayout::outputAnchor(const std::string& /*outputName*/,
                             const QGraphicsItem* space) const
{
    return anchorAt(outputConnectorPosition(), _geometry.outputTangents.front(), space);
}

ConnectorHit
VerticalLayout::hitTest(const QPointF& scenePos,
                        double grabRadius,
                        double danglingGrabRadius) const
{
    ConnectorHit hit;
    const std::vector<Edge*>& inputEdges = _node->getInputsArrows();
    std::vector<QPointF> points;
    std::vector<double> radii;
    std::vector<int> inputs;

    for (int i = 0; i < (int)_slots.size(); ++i) {
        QPointF point;
        QPointF tangent;
        if (!inputConnectorPosition(i, &point, &tangent)) {
            continue;
        }
        const bool connected = (i < (int)inputEdges.size()) && inputEdges[i] && inputEdges[i]->hasSource();
        points.push_back(_node->mapToScene(point));
        radii.push_back(std::max(connected ? grabRadius : danglingGrabRadius, connectorHitRadius()));
        inputs.push_back(i);
    }
    points.push_back(_node->mapToScene(outputConnectorPosition()));
    radii.push_back(std::max(grabRadius, connectorHitRadius()));
    inputs.push_back(-1);

    double d2 = 0.;
    const int nearest = nearestConnectorPoint(points, radii, scenePos, &d2);
    if (nearest < 0) {
        return hit;
    }
    hit.kind = (inputs[nearest] >= 0) ? eConnectorKindInput : eConnectorKindOutput;
    hit.inputNb = inputs[nearest];
    hit.dist2 = d2;

    return hit;
} // VerticalLayout::hitTest

std::string
VerticalLayout::connectorName(const ConnectorHit& hit) const
{
    NodePtr node = _node->getNode();
    if (!node) {
        return std::string();
    }
    if (hit.kind == eConnectorKindOutput) {
        return hit.outputName.empty() ? std::string("Output") : hit.outputName;
    }
    if (hit.kind != eConnectorKindInput) {
        return std::string();
    }

    return node->getInputLabel(hit.inputNb);
}

NATRON_NAMESPACE_EXIT

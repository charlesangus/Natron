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

NATRON_NAMESPACE_ENTER

namespace {
const int kSpareSlot = -2;

// Centres of count connectors spread evenly along a side of length length.
double
evenlySpaced(int index,
             int count,
             double length)
{
    return length * (index + 0.5) / count;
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

    g.bodyWidth = std::max(params.bodyWidth, widestSide * params.spacing);
    g.bodyHeight = std::max(params.bodyHeight, maskCount * params.spacing);

    int top = 0;
    int side = 0;
    g.inputPoints.reserve(params.masks.size());
    g.inputTangents.reserve(params.masks.size());
    for (bool mask : params.masks) {
        if (mask) {
            g.inputPoints.push_back(QPointF(g.bodyWidth, evenlySpaced(side++, maskCount, g.bodyHeight)));
            g.inputTangents.push_back(QPointF(1., 0.));
        } else {
            g.inputPoints.push_back(QPointF(evenlySpaced(top++, topSlots, g.bodyWidth), 0.));
            g.inputTangents.push_back(QPointF(0., -1.));
        }
    }
    if (params.variadic) {
        g.hasSpare = true;
        g.sparePoint = QPointF(evenlySpaced(top, topSlots, g.bodyWidth), 0.);
        g.spareTangent = QPointF(0., -1.);
    }
    for (int i = 0; i < outputCount; ++i) {
        g.outputPoints.push_back(QPointF(evenlySpaced(i, outputCount, g.bodyWidth), g.bodyHeight));
        g.outputTangents.push_back(QPointF(0., 1.));
    }

    return g;
} // computeVerticalGeometry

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
    _geometry = computeVerticalGeometry(VerticalGeometryParams { defaultBodyWidth(), defaultBodyHeight(), connectorSpacing(), {}, false, {} });
}

VerticalLayout::~VerticalLayout()
{
}

double
VerticalLayout::defaultBodyWidth()
{
    return TO_DPIX(80);
}

double
VerticalLayout::defaultBodyHeight()
{
    return TO_DPIY(24);
}

double
VerticalLayout::connectorSpacing()
{
    return TO_DPIX(16);
}

double
VerticalLayout::connectorRadius()
{
    return TO_DPIX(4);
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
VerticalLayout::isMaskInput(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < (int)_masks.size()) && _masks[inputNb];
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
    _masks.assign(_inputCount, false);

    NodePtr node = _node->getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        _geometry = computeVerticalGeometry(VerticalGeometryParams { defaultBodyWidth(), defaultBodyHeight(), connectorSpacing(), {}, false, {} });

        return;
    }
    NativeEffectBase* native = dynamic_cast<NativeEffectBase*>(effect.get());
    const NodeSpec* spec = native ? native->nodeSpec() : 0;

    // A variadic run shows the inputs up to its last connected one, then one spare to connect next.
    int runFirst = -1;
    int runLast = -1;
    int lastConnected = -1;
    const std::vector<NodeWPtr>& connections = node->getGuiInputs();
    for (int i = 0; i < (int)_inputCount; ++i) {
        const NodeSpec::ResolvedInput resolved = spec ? spec->resolveInput(i) : NodeSpec::ResolvedInput { 0, 0 };
        if (!resolved.spec || (resolved.spec->role != InputRole::Variadic)) {
            continue;
        }
        if (runFirst < 0) {
            runFirst = i;
        }
        runLast = i;
        if ((i < (int)connections.size()) && connections[i].lock()) {
            lastConnected = i;
        }
    }
    const int spare = (runFirst < 0) ? -1 : ((lastConnected < 0) ? runFirst : ((lastConnected < runLast) ? lastConnected + 1 : -1));

    VerticalGeometryParams params;
    params.bodyWidth = defaultBodyWidth();
    params.bodyHeight = defaultBodyHeight();
    params.spacing = connectorSpacing();
    for (int i = 0; i < (int)_inputCount; ++i) {
        if (!node->isInputVisible(i) || effect->isInputRotoBrush(i)) {
            continue;
        }
        if ((runFirst >= 0) && (i >= runFirst) && (i <= runLast)) {
            if (i == spare) {
                _slots[i] = kSpareSlot;
                params.variadic = true;
                continue;
            }
            if (i > lastConnected) {
                continue;
            }
        }
        _masks[i] = effect->isInputMask(i);
        _slots[i] = (int)params.masks.size();
        params.masks.push_back(_masks[i]);
    }
    _geometry = computeVerticalGeometry(params);
} // VerticalLayout::computeGeometry

void
VerticalLayout::resetInputs(std::size_t inputCount)
{
    _inputCount = inputCount;
    _slots.assign(_inputCount, -1);
    _masks.assign(_inputCount, false);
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
        radii.push_back(std::max(connected ? grabRadius : danglingGrabRadius, connectorRadius()));
        inputs.push_back(i);
    }
    points.push_back(_node->mapToScene(outputConnectorPosition()));
    radii.push_back(std::max(grabRadius, connectorRadius()));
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

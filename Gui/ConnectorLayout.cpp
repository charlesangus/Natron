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

#include "ConnectorLayout.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QLineF>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"

#include "Gui/Edge.h"

NATRON_NAMESPACE_ENTER

ConnectorLayout::ConnectorLayout(NodeGui* node)
    : _node(node)
{
}

ConnectorLayout::~ConnectorLayout()
{
}

NodeGui*
ConnectorLayout::getNodeGui() const
{
    return _node;
}

bool
ConnectorLayout::hitEdge(const Edge* edge,
                         const QPointF& scenePos,
                         double grabRadius,
                         double danglingGrabRadius,
                         double* dist2) const
{
    if (!edge->isPipe()) {
        return hitEdgeLine(edge, scenePos, grabRadius, danglingGrabRadius, dist2);
    }
    // A pipe is reached along the path it is drawn as, which joins two connected nodes.
    *dist2 = Edge::dist2ToPath(edge->mapToScene(edge->getPipePath()), scenePos);

    return edge->isScenePointOnArrowhead(scenePos) || !(*dist2 > grabRadius * grabRadius);
}

bool
ConnectorLayout::hitEdgeLine(const Edge* edge,
                             const QPointF& scenePos,
                             double grabRadius,
                             double danglingGrabRadius,
                             double* dist2)
{
    EdgeNearbyCandidate candidate;

    candidate.line = QLineF(edge->mapToScene(edge->line().p1()), edge->mapToScene(edge->line().p2()));
    candidate.isDangling = edge->isDangling();
    candidate.onArrowhead = edge->isScenePointOnArrowhead(scenePos);

    return isEdgeCandidateWithinReach(scenePos, candidate, grabRadius, danglingGrabRadius, dist2);
}

void
ConnectorLayout::highlightConnectors(const std::vector<ConnectorHit>& /*connectors*/)
{
}

void
ConnectorLayout::clearConnectorHighlights()
{
}

VariadicRun
variadicRun(const NodePtr& node)
{
    VariadicRun run;
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get());
    const NodeSpec* spec = native ? native->nodeSpec() : nullptr;
    if (!spec) {
        return run;
    }
    const std::vector<NodeWPtr>& connections = node->getGuiInputs();
    const int inputCount = node->getNInputs();
    for (int i = 0; i < inputCount; ++i) {
        const NodeSpec::ResolvedInput resolved = spec->resolveInput(i);
        if (!resolved.spec || (resolved.spec->role != InputRole::Variadic)) {
            continue;
        }
        if (run.first < 0) {
            run.first = i;
        }
        run.last = i;
        if ((i < (int)connections.size()) && connections[i].lock()) {
            run.lastConnected = i;
        }
    }
    if (run.first >= 0) {
        run.spare = (run.lastConnected < 0) ? run.first : ((run.lastConnected < run.last) ? run.lastConnected + 1 : -1);
    }

    return run;
}

NATRON_NAMESPACE_EXIT

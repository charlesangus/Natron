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

#include "CurveNetDependencySearch.h"

#include <list>

#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"

NATRON_NAMESPACE_ENTER

CurveNetDependencySearch::CurveNetDependencySearch(const NodePtr& self,
                                                   const KnobIPtr& selfKnob,
                                                   const CurveNetKnobDrivers* drivers)
    : _self(self)
    , _selfNetwork(CurveNetKnobPaths::enclosingNetwork(self))
    , _selfKnob(selfKnob)
    , _drivers(drivers)
{
}

CurveNetDependencySearch::Cycle
CurveNetDependencySearch::search(const KnobIPtr& target,
                                 int dimension)
{
    reach(target, dimension);

    return run();
}

CurveNetDependencySearch::Cycle
CurveNetDependencySearch::searchNode(const NodePtr& target)
{
    reach(target, false, Lead());

    return run();
}

CurveNetDependencySearch::Cycle
CurveNetDependencySearch::run()
{
    while (!_isFound && (!_dimensionsLeft.empty() || !_nodesLeft.empty())) {
        if (!_dimensionsLeft.empty()) {
            const std::pair<KnobIPtr, int> next = _dimensionsLeft.back();
            _dimensionsLeft.pop_back();
            expandDimension(next.first, next.second);
        } else {
            const NodeToExpand next = _nodesLeft.back();
            _nodesLeft.pop_back();
            expandNode(next);
        }
    }
    if (!_isFound) {
        return Cycle();
    }

    Cycle cycle;
    cycle.closure = (_found.closure != Closure::None) ? _found.closure : Closure::Self;
    cycle.knob = _found.knob;
    cycle.dimension = _found.dimension;
    cycle.path = _found.path;

    // What was left unexpanded must not count as free of cycles for the next target.
    _reached.insert(_dimensions.begin(), _dimensions.end());
    _dimensions.clear();
    _nodes.clear();
    _dimensionsLeft.clear();
    _nodesLeft.clear();
    _found = Lead();
    _isFound = false;

    return cycle;
}

std::set<CurveNetKnobDrivers::Dimension>
CurveNetDependencySearch::takeReached()
{
    _reached.insert(_dimensions.begin(), _dimensions.end());
    _dimensions.clear();

    return std::move(_reached);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

U64 toldReads = 1;

NATRON_NAMESPACE_ANONYMOUS_EXIT

U64
CurveNetDependencySearch::toldReadsGeneration()
{
    return toldReads;
}

void
CurveNetDependencySearch::noteToldReadsChanged()
{
    ++toldReads;
}

std::vector<NodePtr>
CurveNetDependencySearch::takeForeignDrivers()
{
    _driversMet.clear();

    return std::move(_foreignDrivers);
}

void
CurveNetDependencySearch::reach(const KnobIPtr& knob,
                                int dimension)
{
    if (!knob) {
        return;
    }
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (((dimension == -1) || (dimension == i)) && _dimensions.insert(CurveNetKnobDrivers::Dimension(knob.get(), i)).second) {
            _dimensionsLeft.push_back(std::make_pair(knob, i));
        }
    }
}

void
CurveNetDependencySearch::reach(const NodePtr& node,
                                bool isWholeNetwork,
                                const Lead& lead)
{
    if (!node) {
        return;
    }
    if ((node == _self) || (isWholeNetwork && (node == _selfNetwork))) {
        _isFound = true;
        _found = lead;

        return;
    }
    // A network reached for its result alone may be reached again as a whole.
    if (_nodes.insert(std::make_pair(static_cast<const Node*>(node.get()), isWholeNetwork)).second) {
        _nodesLeft.push_back(NodeToExpand { node, isWholeNetwork, lead });
    }
}

void
CurveNetDependencySearch::meetDriver(const NodePtr& driver)
{
    const NodePtr network = CurveNetKnobPaths::enclosingNetwork(driver);
    if ((driver == _self) || (_selfNetwork && (network == _selfNetwork))) {
        return;
    }
    if (_driversMet.insert(driver.get()).second) {
        _foreignDrivers.push_back(driver);
    }
}

void
CurveNetDependencySearch::expandDimension(const KnobIPtr& knob,
                                          int dimension)
{
    if (knob == _selfKnob) {
        _isFound = true;

        return;
    }
    const std::pair<int, KnobIPtr> master = knob->getMaster(dimension);
    reach(master.second, master.first);

    // A driver, a link and an expression are all followed whichever gives the value: one not in
    // use still passes on refreshes, and can come into use.
    std::list<std::pair<KnobIWPtr, int>> read;
    if (knob->getExpressionDependencies(dimension, read)) {
        for (const std::pair<KnobIWPtr, int>& dependency : read) {
            reach(dependency.first.lock(), dependency.second);
        }
    }
    if (KnobHelper::anyExpressionReadsMetadata()) {
        std::list<NodePtr> sources;
        knob->getMetadataDependencies(dimension, &sources);
        for (const NodePtr& source : sources) {
            reach(source, false, Lead());
        }
    }
    if (const NodePtr driver = _drivers ? _drivers->getDriver(*knob, dimension) : NodePtr()) {
        meetDriver(driver);
        const NodePtr network = CurveNetKnobPaths::enclosingNetwork(driver);
        reach(network ? network : driver, bool(network), Lead { knob, dimension, Closure::Driven, CurveNetKnobPaths::dimensionPath(*knob, dimension) });
    }
    if (const KnobHelper* const helper = dynamic_cast<const KnobHelper*>(knob.get())) {
        std::list<NodePtr> sources;
        helper->getCurveNetReads(dimension, &sources);
        for (const NodePtr& source : sources) {
            meetDriver(source);
            const NodePtr network = CurveNetKnobPaths::enclosingNetwork(source);
            reach(network ? network : source, bool(network), Lead { knob, dimension, Closure::CurveNetRead, CurveNetKnobPaths::dimensionPath(*knob, dimension) });
        }
    }

    // What a curve node is told to read, not what it depends on: it may have refused to.
    if (const CurveNetCookable* const cookable = dynamic_cast<const CurveNetCookable*>(knob->getHolder())) {
        std::vector<std::pair<KnobIPtr, int>> dimensions;
        std::vector<NodePtr> nodes;
        cookable->appendToldReads(*knob, &dimensions, &nodes);
        for (const std::pair<KnobIPtr, int>& told : dimensions) {
            reach(told.first, told.second);
        }
        for (const NodePtr& told : nodes) {
            reach(told, false, Lead());
        }
    }
}

void
CurveNetDependencySearch::expandNode(const NodeToExpand& next)
{
    const EffectInstancePtr effect = next.node->getEffectInstance();
    if (!effect) {
        return;
    }
    for (const KnobIPtr& knob : next.node->getKnobs()) {
        if (next.node->knobMetadataReadsFoldIntoHash(*knob)) {
            reach(knob, -1);
        }
    }
    // A shape's own parameters drive what the node renders and what Shape reads from it.
    if (const RotoCurveContextPtr context = next.node->getCurveContext()) {
        for (const RotoDrawableItemPtr& item : context->getCurvesByRenderOrder(false)) {
            for (const KnobIPtr& knob : item->getKnobs()) {
                if (knob && knob->isRenderHashed()) {
                    reach(knob, -1);
                }
            }
            // Watched so that a point of the shape coming to be driven searches again.
            if (dynamic_cast<const Bezier*>(item.get())) {
                _dimensions.insert(CurveNetShapeTarget::groupIdentity(dynamic_cast<const Bezier*>(item.get())));
            }
        }
        // A driven point folds its override into the node's hash.
        if (_drivers) {
            for (const CurveNetExportTargetPtr& part : _drivers->getDrivenParts(*next.node)) {
                const NodePtr driver = _drivers->getDriver(part->getIdentity());
                if (!driver) {
                    continue;
                }
                meetDriver(driver);
                const NodePtr network = CurveNetKnobPaths::enclosingNetwork(driver);
                reach(network ? network : driver, bool(network), Lead { KnobIPtr(), -1, Closure::Driven, part->getPath() });
            }
        }
    }
    for (const NodeWPtr& input : next.node->getInputs_copy()) {
        reach(input.lock(), false, next.lead);
    }
    std::vector<NodePtr> sources;
    effect->appendExtraHashSources(&sources);
    for (const NodePtr& source : sources) {
        reach(source, false, next.lead);
    }
    if (next.isWholeNetwork) {
        if (const NodeGroup* const group = dynamic_cast<const NodeGroup*>(effect.get())) {
            NodesList inside;
            group->getNodes_recursive(inside, true);
            for (const NodePtr& node : inside) {
                reach(node, false, next.lead);
            }
        }
    }
    // A curve node passes its input through while a group around it is disabled.
    if (next.isWholeNetwork || dynamic_cast<const CurveNetCookable*>(effect.get())) {
        for (NodePtr group = CurveNetKnobPaths::enclosingGroup(*next.node); group; group = CurveNetKnobPaths::enclosingGroup(*group)) {
            reach(group->getDisabledKnob(), -1);
        }
    }
}

NATRON_NAMESPACE_EXIT

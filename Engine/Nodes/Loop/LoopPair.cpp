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

#include "LoopPair.h"

#include <algorithm>
#include <limits>
#include <set>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Loop/GeoForEachBegin.h"
#include "Engine/Nodes/Loop/GeoForEachEnd.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleEmitImage.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {

void buildParticleSolver(const AppInstancePtr& app,
                         LoopPairNodes& nodes,
                         const NodePtr& source,
                         const std::function<void(CreateNodeArgs& args)>& makeArgs);

constexpr LoopPairKind kLoopPairKinds[] = {
    LoopPairKind { "GeoForEach", PLUGINID_NATRON_GEOFOREACHBEGIN, PLUGINID_NATRON_GEOFOREACHEND },
    LoopPairKind { "GeoSolver", PLUGINID_NATRON_GEOSOLVERBEGIN, PLUGINID_NATRON_GEOSOLVEREND },
    LoopPairKind { "Loop", PLUGINID_NATRON_LOOPBEGIN, PLUGINID_NATRON_LOOPEND },
    LoopPairKind { "ParticleSolver", PLUGINID_NATRON_PARTICLESOLVERBEGIN, PLUGINID_NATRON_PARTICLESOLVEREND, PLUGIN_GROUP_PARTICLES, "ParticleSolver", &buildParticleSolver },
    LoopPairKind { "ForLoop", PLUGINID_KERNEL_FORLOOPBEGIN, PLUGINID_KERNEL_FORLOOPEND, nullptr, "ForLoop", nullptr, kKernelBlockBeginPort, true },
    LoopPairKind { "WhileLoop", PLUGINID_KERNEL_WHILELOOPBEGIN, PLUGINID_KERNEL_WHILELOOPEND, nullptr, "WhileLoop", nullptr, kKernelBlockBeginPort, true },
};

// The node graph's gap between a node and the one stacked under it.
constexpr double kStackedNodesGap = 30.;
// How many begin widths lie between a begin and the end placed to its right, room for a body.
constexpr double kBodyWidths = 3.;
// Without a GUI the nodes have no size, so a typical one keeps them apart.
constexpr double kFallbackNodeWidth = 120.;

// A placed node is positioned after its creation, so makeArgs' position and name are dropped and
// name, possibly empty, replaces the latter. Only a connected node may auto-connect to the selection.
NodePtr
createLoopNode(const AppInstancePtr& app,
               const char* pluginID,
               bool placed,
               bool connected,
               const std::string& name,
               const std::function<void(CreateNodeArgs& args)>& makeArgs)
{
    CreateNodeArgs args;

    makeArgs(args);
    args.setProperty<std::string>(kCreateNodeArgsPropPluginID, pluginID);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, -1, 0);
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, -1, 1);
    if (placed) {
        const double unset = std::numeric_limits<int>::min();
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, unset, 0);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, unset, 1);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    } else if (!name.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    }
    if (!connected) {
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    }
    NodePtr node = app->createNode(args);
    // A creation without the node graph's own undo command is recorded in the open step instead.
    if (node && !args.getProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand)) {
        recordPythonNodeCreated(node);
    }

    return node;
}

NodeCollectionPtr
targetCollection(const AppInstancePtr& app,
                 const std::function<void(CreateNodeArgs& args)>& makeArgs)
{
    CreateNodeArgs args;

    makeArgs(args);
    NodeCollectionPtr collection = args.getProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer);

    return collection ? collection : NodeCollectionPtr(app->getProject());
}

void
placeBelow(const NodePtr& node,
           const NodePtr& above)
{
    double x, y, aboveWidth, aboveHeight, width, height;

    above->getPosition(&x, &y);
    above->getSize(&aboveWidth, &aboveHeight);
    node->getSize(&width, &height);
    PythonNodeLayoutUndoGuard undo(node);
    node->setPosition(x + (aboveWidth - width) / 2., y + aboveHeight + kStackedNodesGap);
}

void
placeRightOf(const NodePtr& node,
             const NodePtr& left)
{
    double x, y, leftWidth, leftHeight;

    left->getPosition(&x, &y);
    left->getSize(&leftWidth, &leftHeight);
    if (leftWidth <= 0.) {
        leftWidth = kFallbackNodeWidth;
    }
    PythonNodeLayoutUndoGuard undo(node);
    node->setPosition(x + leftWidth * (1. + kBodyWidths), y);
}

void
wireInput(const NodePtr& input,
          const NodePtr& node,
          int inputNb)
{
    PythonInputUndoGuard undo(node, inputNb);

    node->replaceInput(input, inputNb);
}

// The input of end that kind's begin feeds: the port kind names, else the first input; -1 when
// end has no such port.
int
beginInputOf(const LoopPairKind& kind,
             const NodePtr& end)
{
    if (!kind.endPort) {
        return 0;
    }
    const NetworkPorts* ports = networkPortsOf(end);
    const std::vector<std::string> names = ports ? ports->getPorts() : std::vector<std::string>();
    const std::vector<std::string>::const_iterator port = std::find(names.begin(), names.end(), std::string(kind.endPort));

    return (port == names.end()) ? -1 : (int)(port - names.begin());
}

bool
outputsImages(const NodePtr& node)
{
    bool ambiguous = false;
    const DataKindEnum kind = node->getEffectiveOutputDataKind(&ambiguous);

    return !ambiguous && (kind == eDataKindImage);
}

void
buildParticleSolver(const AppInstancePtr& app,
                    LoopPairNodes& nodes,
                    const NodePtr& source,
                    const std::function<void(CreateNodeArgs& args)>& makeArgs)
{
    const bool image = source && outputsImages(source);
    NodePtr emit = createLoopNode(app, image ? PLUGINID_NATRON_PARTICLEEMITIMAGE : PLUGINID_NATRON_PARTICLEEMIT, true, false, std::string(), makeArgs);
    if (!emit) {
        return;
    }
    nodes.built.push_back(emit);

    wireInput(nodes.begin, emit, 0);
    wireInput(emit, nodes.end, 0);
    if (source) {
        wireInput(source, emit, 1);
    }
    if (image) {
        if (KnobChoicePtr space = std::dynamic_pointer_cast<KnobChoice>(nodes.end->getKnobByName(kParticleSolverEndParamSpace))) {
            recordKnobEdit(space);
            space->setValue((int)eGeoParticleSpace2D);
        }
    }

    if (source) {
        placeBelow(nodes.begin, source);
    }
    placeBelow(emit, nodes.begin);
    placeBelow(nodes.end, emit);
}

std::string
loopBlockName(const std::string& base,
              int number)
{
    return base + std::to_string(number);
}

} // namespace

std::span<const LoopPairKind>
loopPairKinds()
{
    return std::span<const LoopPairKind>(kLoopPairKinds);
}

const LoopPairKind*
findLoopPairKind(const std::string& name)
{
    for (const LoopPairKind& kind : kLoopPairKinds) {
        if (name == kind.name) {
            return &kind;
        }
    }

    return nullptr;
}

int
firstFreeLoopBlockNumber(const NodeCollectionPtr& collection,
                         const std::string& base)
{
    std::set<std::string> taken;

    if (collection) {
        for (const NodePtr& node : collection->getNodes()) {
            // A deleted node stays deactivated in the collection for undo; like node naming, its name is free.
            if (!node->isActivated()) {
                continue;
            }
            taken.insert(node->getScriptName_mt_safe());
            // An empty Loop Name stands for the node's script name, already taken above.
            KnobStringPtr loopName = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoSolverEndParamLoopName));
            if (loopName && !loopName->getValue().empty()) {
                taken.insert(loopName->getValue());
            }
        }
    }
    int number = 1;
    for (;; ++number) {
        const std::string block = loopBlockName(base, number);
        if (!taken.count(block) && !taken.count(block + "Begin") && !taken.count(block + "End")) {
            break;
        }
    }

    return number;
}

LoopPairNodes
createLoopPair(const AppInstancePtr& app,
               const LoopPairKind& kind,
               const std::function<void(CreateNodeArgs& args)>& makeArgs,
               const NodePtr& source)
{
    if (!app) {
        return LoopPairNodes();
    }
    UndoStepGuard step(app, std::string("Create ") + kind.name, true);

    const NodeCollectionPtr collection = targetCollection(app, makeArgs);
    std::string block;
    if (kind.blockBase) {
        block = loopBlockName(kind.blockBase, firstFreeLoopBlockNumber(collection, kind.blockBase));
    }
    // A source from another group cannot be connected to.
    const NodePtr buildSource = (source && (source->getGroup() == collection)) ? source : NodePtr();
    const bool connected = !kind.build && !kind.endPort;

    NodePtr begin = createLoopNode(app, kind.beginPluginID, false, connected, block.empty() ? std::string() : block + "Begin", makeArgs);
    if (!begin) {
        return LoopPairNodes();
    }
    NodePtr end = createLoopNode(app, kind.endPluginID, true, connected, block.empty() ? std::string() : block + "End", makeArgs);
    if (!end) {
        destroyNodeFromPython(begin, false);

        return LoopPairNodes();
    }

    const int beginInput = beginInputOf(kind, end);
    if ((beginInput < 0) || (end->getInput(beginInput) != begin)) {
        if (beginInput >= 0) {
            wireInput(begin, end, beginInput);
        }
        if (kind.flowsRight) {
            placeRightOf(end, begin);
        } else {
            placeBelow(end, begin);
        }
    }
    if (!block.empty()) {
        if (KnobStringPtr loopName = std::dynamic_pointer_cast<KnobString>(end->getKnobByName(kGeoSolverEndParamLoopName))) {
            recordKnobEdit(loopName);
            loopName->setValue(block);
        }
    }

    LoopPairNodes nodes { begin, end, std::vector<NodePtr>() };
    if (kind.build) {
        kind.build(app, nodes, buildSource, makeArgs);
    }

    NodesList all;
    all.push_back(begin);
    all.push_back(end);
    all.insert(all.end(), nodes.built.begin(), nodes.built.end());
    app->setNodeGraphSelection(all);

    return nodes;
}

NATRON_NAMESPACE_EXIT

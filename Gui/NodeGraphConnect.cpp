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

#include "NodeGraphConnect.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"

#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

std::vector<ConnectPlanEntry>
planFeedAnchorBySource(ConnectNodeId anchorId,
                       const std::vector<int>& anchorFreeInputs,
                       const std::vector<int>& anchorFreeMaskInputs,
                       int anchorNonMaskInputCount,
                       const std::function<int(ConnectNodeId, const std::vector<int>&)>& preferredInputFor,
                       const std::vector<ConnectNodeId>& sourcesInOrder)
{
    std::vector<ConnectPlanEntry> plan;

    std::vector<int> usable(anchorFreeInputs);
    if (anchorNonMaskInputCount <= 1) {
        usable.insert(usable.end(), anchorFreeMaskInputs.begin(), anchorFreeMaskInputs.end());
    }

    std::vector<int> taken;
    for (std::size_t i = 0; (i < sourcesInOrder.size()) && (taken.size() < usable.size()); ++i) {
        const auto isFree = [&taken](int input) {
            return std::find(taken.begin(), taken.end(), input) == taken.end();
        };
        int input = preferredInputFor(sourcesInOrder[i], taken);
        if (!isFree(input) || (std::find(anchorFreeInputs.begin(), anchorFreeInputs.end(), input) == anchorFreeInputs.end())) {
            input = *std::find_if(usable.begin(), usable.end(), isFree);
        }
        taken.push_back(input);
        plan.push_back(ConnectPlanEntry(sourcesInOrder[i], anchorId, input));
    }

    return plan;
} // planFeedAnchorBySource

std::vector<ConnectPlanEntry>
planFeedAnchor(ConnectNodeId anchorId,
               const std::vector<int>& anchorFreeInputs,
               const std::vector<int>& anchorFreeMaskInputs,
               int anchorNonMaskInputCount,
               int anchorPreferredInput,
               const std::vector<ConnectNodeId>& sourcesInOrder)
{
    const auto preferred = [anchorPreferredInput](ConnectNodeId, const std::vector<int>&) {
        return anchorPreferredInput;
    };

    return planFeedAnchorBySource(anchorId, anchorFreeInputs, anchorFreeMaskInputs, anchorNonMaskInputCount, preferred, sourcesInOrder);
} // planFeedAnchor

std::vector<ConnectPlanEntry>
planFeedSourceIntoTargets(ConnectNodeId sourceId,
                          const std::vector<ConnectTargetNode>& targets)
{
    std::vector<ConnectPlanEntry> plan;

    plan.reserve(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].preferredInput >= 0) {
            plan.push_back(ConnectPlanEntry(sourceId, targets[i].id, targets[i].preferredInput));
        }
    }

    return plan;
} // planFeedSourceIntoTargets

std::vector<ConnectPlanEntry>
planFeedSourceIntoFirstFreeInputs(ConnectNodeId sourceId,
                                  const std::vector<ConnectFreeInputsNode>& targets)
{
    std::vector<ConnectPlanEntry> plan;

    plan.reserve(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].id == sourceId) {
            continue;
        }
        const std::vector<int>* candidates = &targets[i].freeInputs;
        if (candidates->empty() && targets[i].nonMaskInputCount <= 1) {
            candidates = &targets[i].freeMaskInputs;
        }
        if (candidates->empty()) {
            continue;
        }
        const int lowest = *std::min_element(candidates->begin(), candidates->end());
        plan.push_back(ConnectPlanEntry(sourceId, targets[i].id, lowest));
    }

    return plan;
} // planFeedSourceIntoFirstFreeInputs

namespace {
// The anchor is the node whose inputs change; every other selected node is a source, kept in
// selection order.
std::vector<ConnectPlanConnection>
planFeedAnchorForSelection(const NodesGuiList& selection,
                           bool anchorIsFirst)
{
    std::vector<ConnectPlanConnection> result;

    if (selection.size() < 2) {
        return result;
    }

    std::map<ConnectNodeId, NodeGuiPtr> byId;
    std::vector<ConnectNodeId> sourcesInOrder;
    NodeGuiPtr anchorGui = anchorIsFirst ? selection.front() : selection.back();
    NodePtr anchorNode = anchorGui->getNode();
    if (!anchorNode) {
        return result;
    }
    const ConnectNodeId anchorId = reinterpret_cast<ConnectNodeId>(anchorNode.get());

    for (NodesGuiList::const_iterator it = selection.begin(); it != selection.end(); ++it) {
        if (*it == anchorGui) {
            continue;
        }
        NodePtr node = (*it)->getNode();
        if (!node) {
            continue;
        }
        ConnectNodeId id = reinterpret_cast<ConnectNodeId>(node.get());
        byId[id] = *it;
        sourcesInOrder.push_back(id);
    }

    std::vector<int> anchorFreeInputs;
    std::vector<int> anchorFreeMaskInputs;
    int anchorNonMaskInputCount = 0;
    const std::vector<NodeWPtr>& anchorInputs = anchorNode->getGuiInputs();
    for (std::size_t i = 0; i < anchorInputs.size(); ++i) {
        const bool isMask = anchorNode->getEffectInstance()->isInputMask((int)i);
        if (!isMask) {
            ++anchorNonMaskInputCount;
        }
        if (!anchorInputs[i].lock()) {
            (isMask ? anchorFreeMaskInputs : anchorFreeInputs).push_back((int)i);
        }
    }

    const auto preferredInputFor = [&byId, &anchorNode](ConnectNodeId source, const std::vector<int>& taken) {
        const NodePtr sourceNode = byId.at(source)->getNode();

        return anchorNode->getPreferredInputForConnection(sourceNode ? sourceNode->getOutputDataKindIfKnown() : std::optional<DataKindEnum>(), taken);
    };
    std::vector<ConnectPlanEntry> plan = planFeedAnchorBySource(anchorId, anchorFreeInputs, anchorFreeMaskInputs, anchorNonMaskInputCount, preferredInputFor, sourcesInOrder);

    result.reserve(plan.size());
    for (std::size_t i = 0; i < plan.size(); ++i) {
        std::map<ConnectNodeId, NodeGuiPtr>::const_iterator foundSrc = byId.find(plan[i].sourceId);
        if (foundSrc == byId.end()) {
            continue;
        }
        result.push_back(ConnectPlanConnection(foundSrc->second, anchorGui, plan[i].destInput));
    }

    return result;
}

// Every selected node other than the source is a target. A target upstream of the source is not
// filtered here: Node::canConnectInput rejects it when the plan is applied.
std::vector<ConnectPlanConnection>
planFeedSourceForSelection(const NodesGuiList& selection,
                           bool sourceIsFirst)
{
    std::vector<ConnectPlanConnection> result;

    if (selection.size() < 2) {
        return result;
    }

    NodeGuiPtr sourceGui = sourceIsFirst ? selection.front() : selection.back();
    NodePtr sourceNode = sourceGui->getNode();
    if (!sourceNode) {
        return result;
    }
    const ConnectNodeId sourceId = reinterpret_cast<ConnectNodeId>(sourceNode.get());

    std::map<ConnectNodeId, NodeGuiPtr> byId;
    std::vector<ConnectFreeInputsNode> targets;
    for (NodesGuiList::const_iterator it = selection.begin(); it != selection.end(); ++it) {
        if (*it == sourceGui) {
            continue;
        }
        NodePtr node = (*it)->getNode();
        if (!node) {
            continue;
        }
        std::vector<int> freeInputs;
        std::vector<int> freeMaskInputs;
        int nonMaskInputCount = 0;
        const std::vector<NodeWPtr>& inputs = node->getGuiInputs();
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const bool isMask = node->getEffectInstance()->isInputMask((int)i);
            if (!isMask) {
                ++nonMaskInputCount;
            }
            if (!inputs[i].lock()) {
                (isMask ? freeMaskInputs : freeInputs).push_back((int)i);
            }
        }
        const ConnectNodeId id = reinterpret_cast<ConnectNodeId>(node.get());
        byId[id] = *it;
        targets.push_back(ConnectFreeInputsNode(id, freeInputs, freeMaskInputs, nonMaskInputCount));
    }

    std::vector<ConnectPlanEntry> plan = planFeedSourceIntoFirstFreeInputs(sourceId, targets);

    result.reserve(plan.size());
    for (std::size_t i = 0; i < plan.size(); ++i) {
        std::map<ConnectNodeId, NodeGuiPtr>::const_iterator foundDest = byId.find(plan[i].destId);
        if (foundDest == byId.end()) {
            continue;
        }
        result.push_back(ConnectPlanConnection(sourceGui, foundDest->second, plan[i].destInput));
    }

    return result;
}
} // anonymous namespace

std::vector<ConnectPlanConnection>
planFeedFirstSelectedForSelection(const NodesGuiList& selection)
{
    return planFeedAnchorForSelection(selection, true);
}

std::vector<ConnectPlanConnection>
planFeedLastSelectedForSelection(const NodesGuiList& selection)
{
    return planFeedAnchorForSelection(selection, false);
}

std::vector<ConnectPlanConnection>
planFeedFirstSelectedIntoLaterForSelection(const NodesGuiList& selection)
{
    return planFeedSourceForSelection(selection, true);
}

std::vector<ConnectPlanConnection>
planFeedLastSelectedIntoOthersForSelection(const NodesGuiList& selection)
{
    return planFeedSourceForSelection(selection, false);
}

int
pickViewerKeyNode(const std::vector<ViewerKeyCandidate>& candidates,
                  const std::function<void(ConnectNodeId, std::vector<ConnectNodeId>*)>& outputsOf)
{
    std::set<ConnectNodeId> candidateIds;
    for (const ViewerKeyCandidate& c : candidates) {
        candidateIds.insert(c.id);
    }
    int best = -1;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        std::set<ConnectNodeId> visited;
        std::vector<ConnectNodeId> stack;
        bool hasCandidateBelow = false;
        visited.insert(candidates[i].id);
        outputsOf(candidates[i].id, &stack);
        while (!stack.empty() && !hasCandidateBelow) {
            const ConnectNodeId node = stack.back();
            stack.pop_back();
            if (!visited.insert(node).second) {
                continue;
            }
            if (candidateIds.count(node)) {
                hasCandidateBelow = true;
                break;
            }
            outputsOf(node, &stack);
        }
        if (hasCandidateBelow) {
            continue;
        }
        if ((best < 0) || (candidates[i].y > candidates[best].y) || ((candidates[i].y == candidates[best].y) && (candidates[i].x < candidates[best].x))) {
            best = (int)i;
        }
    }

    return best;
}

NATRON_NAMESPACE_EXIT

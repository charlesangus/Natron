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

#include "ProjectMerge.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cmath>
#include <deque>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <variant>

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QStringList>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>

#include "Engine/EffectInstance.h"
#include "Engine/GraphOpApply.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ProjectTemplate.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/TemplateNode.h"

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Merge/ConflictResolution.h"
#include "Serialization/Merge/MergeHandler.h"
#include "Serialization/Merge/NodeMatcher.h"
#include "Serialization/Merge/NodeReferences.h"
#include "Serialization/Merge/ThreeWayMerge.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/Sha256.h"
#include "Serialization/TemplateNodeSerialization.h"
#include "Serialization/Yaml/BlobSink.h"
#include "Serialization/Yaml/KnobYaml.h"
#include "Serialization/Yaml/RotoYaml.h"
#include "Serialization/Yaml/TrackerYaml.h"

NATRON_NAMESPACE_ENTER

namespace ProjectMerge {
namespace {

    struct FlatNode {
        const Serialization::NodeSerialization* node = nullptr;
        std::string parentId;
    };

    typedef std::map<std::string, FlatNode> FlatNodes;

    void
    flatten(const std::list<Serialization::NodeSerializationPtr>& nodes,
            const std::string& parentId,
            FlatNodes* out,
            std::vector<std::string>* order)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            if (!node->id.empty()) {
                FlatNode flat;
                flat.node = node.get();
                flat.parentId = parentId;
                if (out->emplace(node->id, flat).second) {
                    order->push_back(node->id);
                }
            }
            flatten(node->children, node->id, out, order);
        }
    }

    NodeChange
    describe(const FlatNode& flat,
             NodeChange::Kind kind)
    {
        NodeChange change;
        change.kind = kind;
        change.nodeId = flat.node->id;
        change.parentId = flat.parentId;
        change.scriptName = flat.node->scriptName;
        change.pluginID = flat.node->pluginID;
        change.hasPosition = flat.node->layout.hasPosition;
        change.x = flat.node->layout.x;
        change.y = flat.node->layout.y;
        change.placedX = change.x;
        change.placedY = change.y;

        return change;
    }

    std::optional<Serialization::KnobSerialization>
    knobNamed(const Serialization::NodeSerialization& node,
              const std::string& name)
    {
        for (const Serialization::KnobSerialization& knob : node.knobs) {
            if (knob.name == name) {
                return knob;
            }
        }

        return std::nullopt;
    }

    std::string
    inputNamed(const Serialization::NodeSerialization& node,
               const std::string& label)
    {
        std::map<std::string, std::string>::const_iterator input = node.inputs.find(label);

        return (input == node.inputs.end()) ? std::string() : input->second;
    }

    // The node of nodes in group parentId with that script name, by ID, or empty.
    std::string
    idOfScriptName(const FlatNodes& nodes,
                   const std::string& parentId,
                   const std::string& scriptName)
    {
        for (const std::pair<const std::string, FlatNode>& entry : nodes) {
            if ((entry.second.parentId == parentId) && (entry.second.node->scriptName == scriptName)) {
                return entry.first;
            }
        }

        return std::string();
    }

    void
    describeChange(const FlatNode& before,
                   const FlatNode& after,
                   NodeChange* change)
    {
        for (const std::string& name : change->knobs) {
            change->knobChanges.push_back(NodeChange::KnobChange { name, name, knobNamed(*before.node, name), knobNamed(*after.node, name) });
        }
        for (const std::string& label : change->inputs) {
            change->inputChanges.push_back(NodeChange::InputChange { label, inputNamed(*before.node, label), inputNamed(*after.node, label) });
        }
        if (change->renamed) {
            change->previousScriptName = before.node->scriptName;
        }
    }

    void
    describeLinks(const FlatNodes& nodes,
                  const FlatNode& removed,
                  NodeChange* change)
    {
        for (const std::pair<const std::string, std::string>& input : removed.node->inputs) {
            const std::string source = idOfScriptName(nodes, removed.parentId, input.second);
            if (!source.empty()) {
                change->sources.push_back(NodeChange::Link { input.first, source });
            }
        }
        for (const std::pair<const std::string, FlatNode>& entry : nodes) {
            if (entry.second.parentId != removed.parentId) {
                continue;
            }
            for (const std::pair<const std::string, std::string>& input : entry.second.node->inputs) {
                if (input.second == removed.node->scriptName) {
                    change->readers.push_back(NodeChange::Link { input.first, entry.first });
                }
            }
        }
    }

    // The merge leaves out a knob at its defaults, but some knobs are saved even then (a channel
    // set always is). Without mine's copy back, the diff resets every such knob on every update.
    void
    keepMineDefaultKnobs(const std::list<Serialization::KnobSerialization>& mine,
                         std::list<Serialization::KnobSerialization>* merged)
    {
        for (const Serialization::KnobSerialization& knob : mine) {
            if (!Serialization::isDefaultKnob(knob)) {
                continue;
            }
            const bool kept = std::any_of(merged->begin(), merged->end(), [&knob](const Serialization::KnobSerialization& other) {
                return other.name == knob.name;
            });
            if (!kept) {
                merged->push_back(knob);
            }
        }
    }

    void
    keepMineDefaultKnobs(const FlatNodes& mine,
                         const std::list<Serialization::NodeSerializationPtr>& merged)
    {
        for (const Serialization::NodeSerializationPtr& node : merged) {
            if (!node) {
                continue;
            }
            FlatNodes::const_iterator found = mine.find(node->id);
            if (!node->id.empty() && (found != mine.end())) {
                keepMineDefaultKnobs(found->second.node->knobs, &node->knobs);
            }
            keepMineDefaultKnobs(mine, node->children);
        }
    }

    void
    keepPinnedKnobs(const FlatNodes& mine,
                    const KnobPins& pins,
                    const std::list<Serialization::NodeSerializationPtr>& merged)
    {
        for (const Serialization::NodeSerializationPtr& node : merged) {
            if (!node) {
                continue;
            }
            FlatNodes::const_iterator found = mine.find(node->id);
            if (!node->id.empty() && (found != mine.end())) {
                for (const KnobPins::value_type& pin : pins) {
                    if (pin.first != node->id) {
                        continue;
                    }
                    node->knobs.remove_if([&pin](const Serialization::KnobSerialization& knob) {
                        return knob.name == pin.second;
                    });
                    if (const std::optional<Serialization::KnobSerialization> kept = knobNamed(*found->second.node, pin.second)) {
                        node->knobs.push_back(*kept);
                    }
                }
            }
            keepPinnedKnobs(mine, pins, node->children);
        }
    }

    // A project read from a file carries only what the file saves of a plug-in knob (no type,
    // default, label or menu, a choice by its option ID), a live one everything; both are put in
    // the saved form so a knob compares by what it holds.
    void
    toSavedKnobs(std::list<Serialization::KnobSerialization>* knobs)
    {
        try {
            *knobs = Serialization::decodeKnobsYaml(Serialization::encodeKnobsYaml(*knobs));
        } catch (const std::exception&) {
        }
    }

    void
    toSavedKnobs(const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (node) {
                toSavedKnobs(&node->knobs);
                toSavedKnobs(node->children);
            }
        }
    }

    void
    toSavedKnobs(Serialization::ProjectSerialization* project)
    {
        toSavedKnobs(&project->projectKnobs);
        toSavedKnobs(project->nodes.nodes);
    }

    // A file does not record a plug-in knob's dimension count, but the merge takes it from any
    // side that does to tell a folded knob from a one-dimension one, so the live side keeps it.
    void
    toMergeKnobs(std::list<Serialization::KnobSerialization>* knobs)
    {
        std::map<std::string, int> counts;
        for (const Serialization::KnobSerialization& knob : *knobs) {
            counts[knob.name] = knob.dimension;
        }
        toSavedKnobs(knobs);
        for (Serialization::KnobSerialization& knob : *knobs) {
            const std::map<std::string, int>::const_iterator count = counts.find(knob.name);
            if (count != counts.end()) {
                knob.dimension = count->second;
            }
        }
    }

    void
    toMergeKnobs(const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (node) {
                toMergeKnobs(&node->knobs);
                toMergeKnobs(node->children);
            }
        }
    }

    void
    toMergeKnobs(Serialization::ProjectSerialization* project)
    {
        toMergeKnobs(&project->projectKnobs);
        toMergeKnobs(project->nodes.nodes);
    }

    // A live roto or tracker context holds every item knob and the slopes of every key, which a
    // file leaves out when they are defaults or computed from the keys, so the merge would see
    // an untouched shape or track as edited. Read through the file form, it holds what a file does.
    void
    toSavedContexts(const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            try {
                if (node->hasRotoContext) {
                    Serialization::MemoryBlobStore blobs;
                    node->rotoContext = Serialization::decodeRotoYaml(Serialization::encodeRotoYaml(node->rotoContext, node->id, blobs), blobs);
                }
                if (node->hasTrackerContext) {
                    Serialization::MemoryBlobStore blobs;
                    node->trackerContext = Serialization::decodeTrackerYaml(Serialization::encodeTrackerYaml(node->trackerContext, node->id, blobs), blobs);
                }
            } catch (const std::exception&) {
            }
            toSavedContexts(node->children);
        }
    }

    // Selecting a shape makes a Roto node's item knobs show that shape's knobs and enables them,
    // records the selection in its roto context, and picking a viewer tool shows or hides its
    // tool knobs. The viewer's tool toggles (auto-key, feather link, ripple edit and the like) are
    // kept both as knobs of the viewer's toolbar and in the roto context. None of it changes what
    // the node renders, so a comparison leaves it out.
    void
    dropSelectionState(const ProjectPtr& project,
                       const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        const Serialization::RotoContextSerialization toolDefaults;
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            Serialization::RotoContextSerialization& roto = node->rotoContext;
            roto.selectedItems.clear();
            roto.autoKeying = toolDefaults.autoKeying;
            roto.rippleEdit = toolDefaults.rippleEdit;
            roto.rippleEditMode = toolDefaults.rippleEditMode;
            roto.rippleEditRangeFirst = toolDefaults.rippleEditRangeFirst;
            roto.rippleEditRangeLast = toolDefaults.rippleEditRangeLast;
            roto.featherLink = toolDefaults.featherLink;
            const NodePtr live = node->id.empty() ? NodePtr() : project->findNodeById(node->id);
            const RotoCurveContextPtr curves = live ? live->getCurveContext() : RotoCurveContextPtr();
            const EffectInstancePtr effect = curves ? live->getEffectInstance() : EffectInstancePtr();
            if (curves) {
                node->knobs.remove_if([&live, &curves, &effect](const Serialization::KnobSerialization& knob) {
                    const KnobIPtr liveKnob = live->getKnobByName(knob.name);

                    return liveKnob && (curves->isItemProxyKnob(liveKnob) || (effect && effect->isInViewerUIKnob(liveKnob)));
                });
            }
            for (Serialization::KnobSerialization& knob : node->knobs) {
                if (!knob.isUserKnob) {
                    knob.secret = false;
                }
            }
            dropSelectionState(project, node->children);
        }
    }

    // Unlike isDefaultKnob(), a choice counts by its index alone: a live choice always names its
    // option, so the option ID tells nothing about the default.
    bool
    holdsDefault(const Serialization::KnobSerialization& knob)
    {
        if (knob.isUserKnob || knob.parametricCurves || knob.stringAnimation || knob.dimensionsInRows) {
            return false;
        }

        return std::all_of(knob.dimensions.begin(), knob.dimensions.end(), [](const Serialization::KnobDimensionSerialization& dimension) {
            return Serialization::isDefaultDimension(dimension);
        });
    }

    bool
    hasKnobNamed(const std::list<Serialization::KnobSerialization>& knobs,
                 const std::string& name)
    {
        return std::any_of(knobs.begin(), knobs.end(), [&name](const Serialization::KnobSerialization& knob) {
            return knob.name == name;
        });
    }

    // Only live knobs carry their defaults, so only a live knob the other side leaves out can be
    // known to hold its default.
    void
    dropLiveDefaultKnobs(const std::list<Serialization::KnobSerialization>& other,
                         std::list<Serialization::KnobSerialization>* live)
    {
        live->remove_if([&other](const Serialization::KnobSerialization& knob) {
            return !hasKnobNamed(other, knob.name) && holdsDefault(knob);
        });
    }

    typedef std::map<std::string, std::list<Serialization::KnobSerialization>*> ItemKnobs;

    void
    collectItemKnobs(Serialization::RotoLayerSerialization* layer,
                     ItemKnobs* out)
    {
        (*out)[layer->name] = &layer->knobs;
        for (Serialization::RotoLayerChildSerialization& child : layer->children) {
            switch (child.type) {
            case Serialization::eRotoLayerChildTypeBezier:
                (*out)[child.bezier.name] = &child.bezier.knobs;
                break;
            case Serialization::eRotoLayerChildTypeStroke:
                (*out)[child.stroke.name] = &child.stroke.knobs;
                break;
            case Serialization::eRotoLayerChildTypeLayer:
                collectItemKnobs(&child.layer, out);
                break;
            }
        }
    }

    void
    collectItemKnobs(Serialization::NodeSerialization* node,
                     ItemKnobs* out)
    {
        if (node->hasRotoContext) {
            collectItemKnobs(&node->rotoContext.baseLayer, out);
        }
        if (node->hasTrackerContext) {
            for (Serialization::TrackSerialization& track : node->trackerContext.tracks) {
                (*out)["track:" + track.scriptName] = &track.knobs;
            }
        }
        for (ItemKnobs::value_type& entry : *out) {
            for (Serialization::KnobSerialization& knob : *entry.second) {
                knob.secret = false;
            }
        }
    }

    // Roto items and tracks carry knobs of their own, read from a file in the same partial form
    // as a node's.
    void
    toSavedItemKnobs(const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            ItemKnobs items;
            collectItemKnobs(node.get(), &items);
            for (ItemKnobs::value_type& item : items) {
                toSavedKnobs(item.second);
            }
            toSavedItemKnobs(node->children);
        }
    }

    typedef std::map<std::string, Serialization::NodeSerialization*> EditableNodes;

    void
    collectNodes(const std::list<Serialization::NodeSerializationPtr>& nodes,
                 EditableNodes* out)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (node) {
                if (!node->id.empty()) {
                    (*out)[node->id] = node.get();
                }
                collectNodes(node->children, out);
            }
        }
    }

    // A file holds a knob only when it differs from its default, a live roto item or track every
    // knob, and the selection state left out above can be what made a knob differ when saved.
    // A knob at its default that one side holds and the other leaves out is the same on both.
    void
    dropDefaultOnlyKnobs(const ProjectPtr& project,
                         Serialization::ProjectSerialization* other,
                         Serialization::ProjectSerialization* live)
    {
        EditableNodes otherNodes;
        EditableNodes liveNodes;
        collectNodes(other->nodes.nodes, &otherNodes);
        collectNodes(live->nodes.nodes, &liveNodes);
        for (const EditableNodes::value_type& entry : liveNodes) {
            EditableNodes::const_iterator found = otherNodes.find(entry.first);
            if (found == otherNodes.end()) {
                continue;
            }
            Serialization::NodeSerialization* was = found->second;
            Serialization::NodeSerialization* is = entry.second;
            dropLiveDefaultKnobs(was->knobs, &is->knobs);

            const NodePtr liveNode = project->findNodeById(entry.first);
            was->knobs.remove_if([&liveNode, is](const Serialization::KnobSerialization& knob) {
                if (hasKnobNamed(is->knobs, knob.name) || !liveNode) {
                    return false;
                }
                const KnobIPtr liveKnob = liveNode->getKnobByName(knob.name);
                Serialization::KnobSerialization current;
                if (!liveKnob || liveKnob->isUserKnob()) {
                    return false;
                }
                // With its UI flags cleared above, a saved knob holding no value at all (a button
                // saved for being hidden) is the knob left out.
                if (Serialization::isDefaultKnob(knob)) {
                    return true;
                }
                if (!liveKnob->getIsPersistent()) {
                    return false;
                }
                liveKnob->toSerialization(&current);
                if (!holdsDefault(current)) {
                    return false;
                }
                current.secret = false;
                std::list<Serialization::KnobSerialization> a(1, current);
                std::list<Serialization::KnobSerialization> b(1, knob);
                toSavedKnobs(&a);
                toSavedKnobs(&b);

                return a == b;
            });

            ItemKnobs otherItems;
            ItemKnobs liveItems;
            collectItemKnobs(was, &otherItems);
            collectItemKnobs(is, &liveItems);
            for (ItemKnobs::value_type& item : liveItems) {
                ItemKnobs::const_iterator same = otherItems.find(item.first);
                if (same != otherItems.end()) {
                    dropLiveDefaultKnobs(*same->second, item.second);
                    std::list<Serialization::KnobSerialization>* saved = same->second;
                    saved->remove_if([&item](const Serialization::KnobSerialization& knob) {
                        return !hasKnobNamed(*item.second, knob.name) && Serialization::isDefaultKnob(knob);
                    });
                }
            }
        }
    }

    // The ID of the node an input of node names, or the name itself when it names none.
    std::string
    inputSourceOf(const FlatNodes& nodes,
                  const FlatNode& node,
                  const std::string& label)
    {
        const std::string name = inputNamed(*node.node, label);
        if (name.empty()) {
            return name;
        }
        const std::string id = idOfScriptName(nodes, node.parentId, name);

        return id.empty() ? name : id;
    }

    typedef std::map<std::pair<std::string, std::string>, std::string> NodeIdsByName;

    NodeIdsByName
    nodeIdsByName(const FlatNodes& nodes)
    {
        NodeIdsByName ids;
        for (const std::pair<const std::string, FlatNode>& entry : nodes) {
            ids.emplace(std::make_pair(entry.second.parentId, entry.second.node->scriptName), entry.first);
        }

        return ids;
    }

    // Whether wanted is source itself or feeds it through a chain of inputs of any length; with
    // absentFrom, a chain only through nodes absent from it.
    bool
    reachesUpstream(const FlatNodes& nodes,
                    const NodeIdsByName& ids,
                    const std::string& source,
                    const std::string& wanted,
                    const FlatNodes* absentFrom = nullptr)
    {
        std::set<std::string> seen;
        std::vector<std::string> pending(1, source);
        while (!pending.empty()) {
            const std::string id = pending.back();
            pending.pop_back();
            if (id == wanted) {
                return true;
            }
            FlatNodes::const_iterator node = nodes.find(id);
            if ((node == nodes.end()) || !seen.insert(id).second) {
                continue;
            }
            if (absentFrom && (absentFrom->find(id) != absentFrom->end())) {
                continue;
            }
            for (const std::pair<const std::string, std::string>& input : node->second.node->inputs) {
                NodeIdsByName::const_iterator upstream = ids.find(std::make_pair(node->second.parentId, input.second));
                if (upstream != ids.end()) {
                    pending.push_back(upstream->second);
                }
            }
        }

        return false;
    }

    void
    addUnique(std::vector<std::string>* list,
              const std::string& name)
    {
        if (std::find(list->begin(), list->end(), name) == list->end()) {
            list->push_back(name);
        }
    }

    bool
    readSnapshot(const QString& path,
                 Serialization::ProjectSerialization* snapshot,
                 QString* error)
    {
        try {
            Serialization::ProjectBundleReader bundle(path.toStdString());
            Serialization::YamlWarnings warnings;
            *snapshot = bundle.readProject(&warnings);
        } catch (const std::exception& e) {
            if (error) {
                *error = QCoreApplication::translate("ProjectMerge", "%1 cannot be read: %2").arg(path).arg(QString::fromUtf8(e.what()));
            }

            return false;
        }

        return true;
    }

    void
    remapNodeIds(const std::list<Serialization::NodeSerializationPtr>& nodes,
                 const Serialization::NodeCorrespondence& correspondence)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            const std::string mapped = correspondence.otherFor(node->id);
            if (!mapped.empty()) {
                node->id = mapped;
            }
            remapNodeIds(node->children, correspondence);
        }
    }

    const Serialization::MergeConflictValue&
    valueOf(const Serialization::MergeConflict& conflict,
            ConflictSide side)
    {
        switch (side) {
        case ConflictSide::eMine:
            return conflict.mine;
        case ConflictSide::eTheirs:
            return conflict.theirs;
        case ConflictSide::eBase:
            break;
        }

        return conflict.base;
    }

    KnobIPtr
    conflictKnob(const ProjectPtr& project,
                 const Serialization::MergeConflict& conflict)
    {
        if (conflict.knob.empty() || !conflict.item.empty()) {
            return KnobIPtr();
        }
        if (!conflict.nodeId.empty()) {
            NodePtr node = project->findNodeById(conflict.nodeId);

            return node ? node->getKnobByName(conflict.knob) : KnobIPtr();
        }
        if (!conflict.baseNodeId.empty()) {
            return KnobIPtr();
        }

        return project->getKnobByName(conflict.knob);
    }

    bool
    failWith(QString* error,
             const QString& message)
    {
        if (error) {
            *error = message;
        }

        return false;
    }

    bool
    failWith(QString* error,
             const std::string& message)
    {
        return failWith(error, QString::fromStdString(message));
    }

    Serialization::ResolutionSide
    resolutionSide(ConflictSide side)
    {
        switch (side) {
        case ConflictSide::eMine:
            return Serialization::ResolutionSide::eMine;
        case ConflictSide::eTheirs:
            return Serialization::ResolutionSide::eTheirs;
        case ConflictSide::eBase:
            break;
        }

        return Serialization::ResolutionSide::eBase;
    }

    // A user knob of the project that one side deleted and the other changed.
    bool
    projectKnobDeleted(const Serialization::MergeConflict& conflict)
    {
        return (conflict.kind == Serialization::MergeConflictKind::eDeleteModify) && conflict.nodeId.empty() && conflict.baseNodeId.empty() && !conflict.knob.empty();
    }

    // The side, or with no side the handler option, applied to snapshot.
    typedef std::function<bool(Serialization::ProjectSerialization* snapshot, std::string* error)> SnapshotEdit;

    // The operations giving the project value's state for conflict: one knob set for a knob of a
    // node or of the project, an edit of a snapshot of the project for the rest.
    bool
    stateOperations(const ProjectPtr& project,
                    const Serialization::MergeConflict& conflict,
                    const Serialization::MergeConflictValue& value,
                    const SnapshotEdit& edit,
                    std::vector<Serialization::GraphOp>* ops,
                    QString* error)
    {
        const bool knobValue = (conflict.kind == Serialization::MergeConflictKind::eValue) && conflict.item.empty();
        if (knobValue) {
            KnobIPtr knob = conflictKnob(project, conflict);
            if (!knob) {
                return failWith(error, QCoreApplication::translate("ProjectMerge", "The knob of this conflict is no longer in the project"));
            }
            Serialization::KnobSerialization state;
            knob->toSerialization(&state);
            // A side read from a project file holds values typed only by their YAML form (4 is an
            // int), which the typed live state cannot take until the live knob types them.
            Serialization::MergeConflictValue typed = value;
            if (typed.knob) {
                typed.knob = completeKnobSerializationForKnob(*knob, *typed.knob);
            }
            std::string message;
            if (!Serialization::applyConflictKnobValue(conflict, typed, &state, &message)) {
                return failWith(error, message);
            }
            Serialization::SetKnobOp set;
            if (!conflict.nodeId.empty()) {
                set.nodeId = conflict.nodeId;
            }
            set.knobName = conflict.knob;
            if (!Serialization::isDefaultKnob(state)) {
                set.value = std::move(state);
            }
            ops->assign(1, Serialization::GraphOp(std::move(set)));

            return true;
        }
        if (conflict.nodeId.empty() && !projectKnobDeleted(conflict)) {
            return failWith(error, QCoreApplication::translate("ProjectMerge", "This conflict has no side to choose: the merge's choice can only be accepted"));
        }

        Serialization::ProjectSerialization live;
        project->toSerialization(&live);
        const Serialization::ProjectSerialization before = Serialization::editableState(live);
        Serialization::ProjectSerialization after = Serialization::editableState(live);
        std::string message;
        if (!edit(&after, &message)) {
            return failWith(error, message);
        }
        *ops = Serialization::diffSnapshots(before, after);

        return true;
    }

    // What a side's state needs to be put back, without building it.
    bool
    sideAvailable(const ProjectPtr& project,
                  const Serialization::MergeConflict& conflict,
                  const Serialization::MergeConflictValue& value,
                  bool baseSide)
    {
        using Serialization::MergeConflictKind;
        if ((conflict.kind == MergeConflictKind::eValue) && conflict.item.empty()) {
            return bool(conflictKnob(project, conflict));
        }
        if (projectKnobDeleted(conflict)) {
            return true;
        }
        if (conflict.nodeId.empty()) {
            return false;
        }
        const NodePtr node = project->findNodeById(conflict.nodeId);
        if (!node) {
            return false;
        }
        switch (conflict.kind) {
        case MergeConflictKind::eInput:
        case MergeConflictKind::eStructuralInsert:
        case MergeConflictKind::eSpliceChoice:
            for (const Serialization::MergeConflictConnection& connection : value.connections) {
                if (!project->findNodeById(connection.nodeId) || (!connection.sourceId.empty() && !project->findNodeById(connection.sourceId))) {
                    return false;
                }
            }

            return !value.connections.empty();
        case MergeConflictKind::eReparent:
            return value.parent && (value.parent->empty() || project->findNodeById(*value.parent));
        case MergeConflictKind::eAdopted:
            return value.knobs.has_value();
        case MergeConflictKind::eDeleteModify:
            if (conflict.item.empty() && conflict.knob.empty() && baseSide) {
                return value.knobs.has_value();
            }

            return true;
        case MergeConflictKind::eRotoShape:
        case MergeConflictKind::eValue:
            break;
        }

        return true;
    }

    bool
    allApplied(const std::vector<Serialization::GraphOp>& ops,
               const std::vector<Serialization::OpResult>& results)
    {
        if (results.size() != ops.size()) {
            return false;
        }

        return std::all_of(results.begin(), results.end(), [](const Serialization::OpResult& result) {
            return result.applied();
        });
    }

    // Puts the project back to state, an editable state taken earlier. False when an operation
    // doing so fails.
    bool
    restoreState(const ProjectPtr& project,
                 const Serialization::ProjectSerialization& state)
    {
        Serialization::ProjectSerialization live;
        project->toSerialization(&live);
        const std::vector<Serialization::GraphOp> back = Serialization::diffSnapshots(Serialization::editableState(live), state);
        if (back.empty()) {
            return true;
        }

        return allApplied(back, applyGraphOps(project, back));
    }

    ConflictSide
    conflictSide(Serialization::ResolutionSide side)
    {
        switch (side) {
        case Serialization::ResolutionSide::eMine:
            return ConflictSide::eMine;
        case Serialization::ResolutionSide::eTheirs:
            return ConflictSide::eTheirs;
        case Serialization::ResolutionSide::eBase:
            break;
        }

        return ConflictSide::eBase;
    }

    bool
    keepsWiring(const Serialization::MergeConflict& conflict,
                const Serialization::MergeConflictChoice& choice)
    {
        return (conflict.kind == Serialization::MergeConflictKind::eSpliceChoice) && choice.option.empty() && (choice.side == Serialization::ResolutionSide::eMine);
    }

    // A node's base state, put back on a node another side kept, may be what the node already
    // holds; only the live graph tells.
    bool
    baseChangesNothing(const ProjectPtr& project,
                       const Serialization::MergeConflict& conflict)
    {
        if ((conflict.kind != Serialization::MergeConflictKind::eDeleteModify) || !conflict.item.empty() || !conflict.knob.empty()) {
            return false;
        }
        const SnapshotEdit edit = [&conflict](Serialization::ProjectSerialization* snapshot, std::string* message) {
            return Serialization::applyConflictSide(conflict, Serialization::ResolutionSide::eBase, snapshot, message);
        };
        std::vector<Serialization::GraphOp> ops;

        return stateOperations(project, conflict, conflict.base, edit, &ops, nullptr) && ops.empty();
    }

    std::vector<Serialization::MergeConflictChoice>
    offeredChoices(const ProjectPtr& project,
                   const Serialization::MergeConflict& conflict)
    {
        const Serialization::ChoiceFilter applicable = [&project, &conflict](const Serialization::MergeConflictChoice& choice) {
            if (keepsWiring(conflict, choice)) {
                return true;
            }
            const bool base = choice.option.empty() && (choice.side == Serialization::ResolutionSide::eBase);

            return sideAvailable(project, conflict, Serialization::choiceState(conflict, choice), base) && !(base && baseChangesNothing(project, conflict));
        };

        return Serialization::availableChoices(conflict, applicable);
    }

} // namespace

std::vector<Serialization::OpResult>
applyAllOrNothing(const ProjectPtr& project,
                  const std::vector<Serialization::GraphOp>& ops,
                  bool* restored)
{
    assert(QThread::currentThread() == qApp->thread());
    if (restored) {
        *restored = true;
    }
    Serialization::ProjectSerialization live;
    project->toSerialization(&live);
    const Serialization::ProjectSerialization before = Serialization::editableState(live);
    std::vector<Serialization::OpResult> results = applyGraphOps(project, ops);
    if (!allApplied(ops, results)) {
        const bool back = restoreState(project, before);
        if (restored) {
            *restored = back;
        }
    }

    return results;
}

namespace {
    const Serialization::NodeSerialization*
    nodeWithId(const std::shared_ptr<const Serialization::ProjectSerialization>& snapshot,
               const std::string& nodeId)
    {
        if (!snapshot || nodeId.empty()) {
            return nullptr;
        }
        std::vector<const std::list<Serialization::NodeSerializationPtr>*> pending(1, &snapshot->nodes.nodes);
        while (!pending.empty()) {
            const std::list<Serialization::NodeSerializationPtr>* nodes = pending.back();
            pending.pop_back();
            for (const Serialization::NodeSerializationPtr& node : *nodes) {
                if (!node) {
                    continue;
                }
                if (node->id == nodeId) {
                    return node.get();
                }
                pending.push_back(&node->children);
            }
        }

        return nullptr;
    }
} // anon namespace

const Serialization::NodeSerialization*
ChangeSummary::otherNode(const std::string& nodeId) const
{
    return nodeWithId(other, nodeId);
}

const Serialization::NodeSerialization*
ChangeSummary::keptNode(const std::string& nodeId) const
{
    return nodeWithId(keptOther, nodeId);
}

const NodeChange*
ChangeSummary::find(const std::string& nodeId) const
{
    for (const NodeChange& change : nodes) {
        if (change.nodeId == nodeId) {
            return &change;
        }
    }

    return nullptr;
}

const NodeChange*
ChangeSummary::findKept(const std::string& nodeId) const
{
    for (const NodeChange& change : kept) {
        if (change.nodeId == nodeId) {
            return &change;
        }
    }

    return nullptr;
}

namespace {
    typedef std::pair<double, double> Offset;

    // How far the nodes of one snapshot moved in another, by node ID and by group ID. A node
    // counts when it has the same ID and group on both sides and a position on both.
    struct LayoutShift {
        std::map<std::string, Offset> nodes;
        std::map<std::string, Offset> groups;

        Offset groupOffset(const std::string& groupId) const
        {
            std::map<std::string, Offset>::const_iterator found = groups.find(groupId);

            return (found == groups.end()) ? Offset(0., 0.) : found->second;
        }
    };

    double
    median(std::vector<double> values)
    {
        std::sort(values.begin(), values.end());
        const std::size_t middle = values.size() / 2;

        return (values.size() % 2) ? values[middle] : 0.5 * (values[middle - 1] + values[middle]);
    }

    // The median keeps a few nodes the artist moved within the template from dragging the offset
    // of the whole template.
    LayoutShift
    layoutShift(const FlatNodes& from,
                const FlatNodes& to)
    {
        LayoutShift shift;
        std::map<std::string, std::pair<std::vector<double>, std::vector<double>>> byGroup;
        for (const std::pair<const std::string, FlatNode>& entry : from) {
            FlatNodes::const_iterator other = to.find(entry.first);
            if ((other == to.end()) || (other->second.parentId != entry.second.parentId)) {
                continue;
            }
            const Serialization::NodeLayoutSerialization& before = entry.second.node->layout;
            const Serialization::NodeLayoutSerialization& after = other->second.node->layout;
            if (!before.hasPosition || !after.hasPosition) {
                continue;
            }
            const Offset offset(after.x - before.x, after.y - before.y);
            shift.nodes[entry.first] = offset;
            std::pair<std::vector<double>, std::vector<double>>& values = byGroup[entry.second.parentId];
            values.first.push_back(offset.first);
            values.second.push_back(offset.second);
        }
        for (const std::pair<const std::string, std::pair<std::vector<double>, std::vector<double>>>& group : byGroup) {
            shift.groups[group.first] = Offset(median(group.second.first), median(group.second.second));
        }

        return shift;
    }

    // Each node's neighbours by wiring, sources and readers alike, within its own group.
    typedef std::map<std::string, std::vector<std::string>> Wiring;

    Wiring
    wiringOf(const FlatNodes& nodes)
    {
        std::map<std::pair<std::string, std::string>, std::string> byName;
        for (const std::pair<const std::string, FlatNode>& entry : nodes) {
            byName.emplace(std::make_pair(entry.second.parentId, entry.second.node->scriptName), entry.first);
        }
        Wiring wiring;
        for (const std::pair<const std::string, FlatNode>& entry : nodes) {
            for (const std::pair<const std::string, std::string>& input : entry.second.node->inputs) {
                std::map<std::pair<std::string, std::string>, std::string>::const_iterator source = byName.find(std::make_pair(entry.second.parentId, input.second));
                if ((source != byName.end()) && (source->second != entry.first)) {
                    wiring[entry.first].push_back(source->second);
                    wiring[source->second].push_back(entry.first);
                }
            }
        }

        return wiring;
    }

    // The offset of the shifted node nearest to id by wiring, looking through unshifted ones, or
    // the offset of id's group when none is reachable.
    Offset
    placementOffset(const FlatNodes& nodes,
                    const Wiring& wiring,
                    const LayoutShift& shift,
                    const std::string& id)
    {
        std::set<std::string> visited;
        std::deque<std::string> pending;
        visited.insert(id);
        pending.push_back(id);
        while (!pending.empty()) {
            const std::string current = pending.front();
            pending.pop_front();
            std::map<std::string, Offset>::const_iterator shifted = shift.nodes.find(current);
            if (shifted != shift.nodes.end()) {
                return shifted->second;
            }
            Wiring::const_iterator next = wiring.find(current);
            if (next == wiring.end()) {
                continue;
            }
            for (const std::string& neighbour : next->second) {
                if (visited.insert(neighbour).second) {
                    pending.push_back(neighbour);
                }
            }
        }
        FlatNodes::const_iterator found = nodes.find(id);

        return shift.groupOffset((found == nodes.end()) ? std::string() : found->second.parentId);
    }

    void
    placeNodesIn(const std::list<Serialization::NodeSerializationPtr>& nodes,
                 const std::function<void(Serialization::NodeSerialization*)>& place)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (node) {
                place(node.get());
                placeNodesIn(node->children, place);
            }
        }
    }

    // theirs under the IDs of the mine nodes the plan matches its nodes with.
    Serialization::ProjectSerialization
    theirsAsMine(const Serialization::ProjectSerialization& theirs,
                 const Serialization::MergePlan& plan)
    {
        Serialization::NodeCorrespondence theirsToMine;
        for (const std::pair<const std::string, std::string>& entry : plan.baseToTheirs.baseToOther) {
            const std::string mineId = plan.baseToMine.otherFor(entry.first);
            if (!mineId.empty()) {
                theirsToMine.baseToOther[entry.second] = mineId;
            }
        }
        Serialization::ProjectSerialization mapped = Serialization::editableState(theirs);
        remapNodeIds(mapped.nodes.nodes, theirsToMine);

        return mapped;
    }

    // The merge gives a node theirs adds theirs' position, which is left behind wherever the
    // artist moved the template; it follows its nearest matched neighbour from theirs to where the
    // merge puts that neighbour instead.
    void
    placeAddedNodes(const Serialization::ProjectSerialization& mapped,
                    const Serialization::MergePlan& plan,
                    const FlatNodes& mineNodes,
                    Serialization::ProjectSerialization* merged)
    {
        FlatNodes theirsNodes;
        std::vector<std::string> theirsOrder;
        flatten(mapped.nodes.nodes, std::string(), &theirsNodes, &theirsOrder);
        FlatNodes mergedNodes;
        std::vector<std::string> mergedOrder;
        flatten(merged->nodes.nodes, std::string(), &mergedNodes, &mergedOrder);
        const LayoutShift shift = layoutShift(theirsNodes, mergedNodes);
        const Wiring wiring = wiringOf(theirsNodes);

        placeNodesIn(merged->nodes.nodes, [&](Serialization::NodeSerialization* node) {
            if (node->id.empty() || (mineNodes.find(node->id) != mineNodes.end()) || !node->layout.hasPosition) {
                return;
            }
            if (!node->origin.isSet() || (node->origin.templateKey != plan.templateKey)) {
                return;
            }
            const std::string& theirsId = node->origin.nodeId;
            FlatNodes::const_iterator source = theirsNodes.find(theirsId);
            if ((source == theirsNodes.end()) || !source->second.node->layout.hasPosition) {
                return;
            }
            const Offset offset = placementOffset(theirsNodes, wiring, shift, theirsId);
            node->layout.x = source->second.node->layout.x + offset.first;
            node->layout.y = source->second.node->layout.y + offset.second;
        });
    }

    // Nodes nearer than kRoomClearance on both axes are on top of each other; the node pushed off
    // another ends kRoomMargin past it.
    const double kRoomClearance = 10.;
    const double kRoomMargin = 30.;
    const double kDefaultNodeWidth = 80.;
    const double kDefaultNodeHeight = 30.;

    struct RoomRect {
        double x = 0.;
        double y = 0.;
        double w = 0.;
        double h = 0.;
    };

    bool
    tooClose(const RoomRect& a,
             const RoomRect& b)
    {
        return (a.x < b.x + b.w + kRoomClearance) && (b.x < a.x + a.w + kRoomClearance) && (a.y < b.y + b.h + kRoomClearance) && (b.y < a.y + a.h + kRoomClearance);
    }

    bool
    contains(const RoomRect& outer,
             const RoomRect& inner)
    {
        return (inner.x >= outer.x) && (inner.y >= outer.y) && (inner.x + inner.w <= outer.x + outer.w) && (inner.y + inner.h <= outer.y + outer.h);
    }

    // A snapshot's size when it has one, else the live node's, else that of a live node of the same
    // plug-in: a headless project has no sizes, and a node the update adds no live node.
    class NodeSizes {
    public:
        NodeSizes(const ProjectPtr& project,
                  const FlatNodes& mineNodes)
            : _project(project)
            , _mineNodes(mineNodes)
        {
        }

        Offset of(const Serialization::NodeSerialization& node)
        {
            if (node.layout.hasSize && (node.layout.width > 0.) && (node.layout.height > 0.)) {
                return Offset(node.layout.width, node.layout.height);
            }
            Offset size;
            if (liveSize(node.id, &size)) {
                return size;
            }
            std::map<std::string, Offset>::const_iterator known = _byPlugin.find(node.pluginID);
            if (known != _byPlugin.end()) {
                return known->second;
            }
            size = Offset(kDefaultNodeWidth, kDefaultNodeHeight);
            for (const std::pair<const std::string, FlatNode>& mine : _mineNodes) {
                Offset found;
                if ((mine.second.node->pluginID == node.pluginID) && liveSize(mine.first, &found)) {
                    size = found;
                    break;
                }
            }
            _byPlugin[node.pluginID] = size;

            return size;
        }

    private:
        bool liveSize(const std::string& id,
                      Offset* size) const
        {
            const NodePtr live = (_project && !id.empty()) ? _project->findNodeById(id) : NodePtr();
            if (!live) {
                return false;
            }
            live->getSize(&size->first, &size->second);

            return (size->first > 0.) && (size->second > 0.);
        }

        ProjectPtr _project;
        const FlatNodes& _mineNodes;
        std::map<std::string, Offset> _byPlugin;
    };

    // Where a group's wires run on the whole: along y or x, towards larger or smaller values.
    struct Flow {
        bool alongY = true;
        double sign = 1.;

        double start(const RoomRect& rect) const
        {
            if (alongY) {
                return (sign > 0.) ? rect.y : -(rect.y + rect.h);
            }

            return (sign > 0.) ? rect.x : -(rect.x + rect.w);
        }

        double end(const RoomRect& rect) const
        {
            return start(rect) + (alongY ? rect.h : rect.w);
        }

        Offset along(double distance) const
        {
            return alongY ? Offset(0., sign * distance) : Offset(sign * distance, 0.);
        }
    };

    // The node graph pads each node of a template by this much when it draws the template's hull.
    const double kHullPadding = 18.;

    RoomRect
    unite(const RoomRect& a,
          const RoomRect& b)
    {
        RoomRect box;
        box.x = std::min(a.x, b.x);
        box.y = std::min(a.y, b.y);
        box.w = std::max(a.x + a.w, b.x + b.w) - box.x;
        box.h = std::max(a.y + a.h, b.y + b.h) - box.y;

        return box;
    }

    bool
    sameRect(const RoomRect& a,
             const RoomRect& b)
    {
        return (std::abs(a.x - b.x) < 1e-6) && (std::abs(a.y - b.y) < 1e-6) && (std::abs(a.w - b.w) < 1e-6) && (std::abs(a.h - b.h) < 1e-6);
    }

    typedef std::vector<Offset> Outline;

    // The convex hull of the rects, each padded by kHullPadding: the template hull the graph draws.
    Outline
    paddedHull(const std::vector<RoomRect>& rects)
    {
        std::vector<Offset> points;
        for (const RoomRect& rect : rects) {
            const double left = rect.x - kHullPadding;
            const double top = rect.y - kHullPadding;
            const double right = rect.x + rect.w + kHullPadding;
            const double bottom = rect.y + rect.h + kHullPadding;
            points.emplace_back(left, top);
            points.emplace_back(right, top);
            points.emplace_back(left, bottom);
            points.emplace_back(right, bottom);
        }
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
        if (points.size() < 3) {
            return points;
        }
        const auto cross = [](const Offset& o, const Offset& a, const Offset& b) {
            return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
        };
        Outline hull(2 * points.size());
        std::size_t count = 0;
        for (const Offset& point : points) {
            while ((count >= 2) && (cross(hull[count - 2], hull[count - 1], point) <= 0.)) {
                --count;
            }
            hull[count++] = point;
        }
        const std::size_t lower = count + 1;
        for (std::size_t i = points.size() - 1; i > 0; --i) {
            while ((count >= lower) && (cross(hull[count - 2], hull[count - 1], points[i - 1]) <= 0.)) {
                --count;
            }
            hull[count++] = points[i - 1];
        }
        hull.resize(count - 1);

        return hull;
    }

    RoomRect
    boundsOf(const Outline& outline)
    {
        RoomRect box;
        if (outline.empty()) {
            return box;
        }
        double right = outline.front().first;
        double bottom = outline.front().second;
        box.x = right;
        box.y = bottom;
        for (const Offset& point : outline) {
            box.x = std::min(box.x, point.first);
            box.y = std::min(box.y, point.second);
            right = std::max(right, point.first);
            bottom = std::max(bottom, point.second);
        }
        box.w = right - box.x;
        box.h = bottom - box.y;

        return box;
    }

    // Whether rect and the convex outline share any area: touching is not overlapping.
    bool
    overlaps(const Outline& outline,
             const RoomRect& rect)
    {
        if (outline.size() < 3) {
            return false;
        }
        const Offset corners[4] = { Offset(rect.x, rect.y), Offset(rect.x + rect.w, rect.y), Offset(rect.x, rect.y + rect.h), Offset(rect.x + rect.w, rect.y + rect.h) };
        const auto separated = [&](double ax, double ay) {
            double outlineMin = std::numeric_limits<double>::max();
            double outlineMax = std::numeric_limits<double>::lowest();
            for (const Offset& point : outline) {
                const double d = point.first * ax + point.second * ay;
                outlineMin = std::min(outlineMin, d);
                outlineMax = std::max(outlineMax, d);
            }
            double rectMin = std::numeric_limits<double>::max();
            double rectMax = std::numeric_limits<double>::lowest();
            for (const Offset& point : corners) {
                const double d = point.first * ax + point.second * ay;
                rectMin = std::min(rectMin, d);
                rectMax = std::max(rectMax, d);
            }
            const double slack = 1e-9 * (std::abs(ax) + std::abs(ay));

            return (outlineMax <= rectMin + slack) || (rectMax <= outlineMin + slack);
        };
        if (separated(1., 0.) || separated(0., 1.)) {
            return false;
        }
        for (std::size_t i = 0; i < outline.size(); ++i) {
            const Offset& from = outline[i];
            const Offset& to = outline[(i + 1) % outline.size()];
            if (separated(from.second - to.second, to.first - from.first)) {
                return false;
            }
        }

        return true;
    }

    struct RoomMade {
        // How far each node moved, by ID.
        std::map<std::string, Offset> pushes;
        // How much each backdrop grew, width then height, by ID.
        std::map<std::string, Offset> grown;
    };

    // Pushes nodes along the flow of their group until no two are on top of each other that neither
    // mine nor theirs had on top of each other: the update makes room for what it adds without
    // tidying the artist's layout. The pushed node takes the nodes after it by wiring along, so the
    // layout downstream keeps its shape, and a backdrop grows to keep holding what it held, or moves
    // with its members when they all moved together. A template's hull and a backdrop are obstacles
    // to the nodes they do not hold: such a node that ends up in one is pushed out past it, before
    // it when it feeds the obstacle or lies before its middle and has not moved yet, else after it.
    RoomMade
    makeRoom(const ProjectPtr& project,
             const Serialization::ProjectSerialization& mapped,
             const Serialization::MergePlan& plan,
             const FlatNodes& mineNodes,
             Serialization::ProjectSerialization* merged)
    {
        FlatNodes mergedNodes;
        std::vector<std::string> mergedOrder;
        flatten(merged->nodes.nodes, std::string(), &mergedNodes, &mergedOrder);
        FlatNodes theirsNodes;
        std::vector<std::string> theirsOrder;
        flatten(mapped.nodes.nodes, std::string(), &theirsNodes, &theirsOrder);
        std::map<std::string, Serialization::NodeSerialization*> editable;
        placeNodesIn(merged->nodes.nodes, [&](Serialization::NodeSerialization* node) {
            if (!node->id.empty()) {
                editable.emplace(node->id, node);
            }
        });
        std::map<std::string, std::set<std::string>> excludedByKey;
        for (const Serialization::TemplateImportSerialization& entry : merged->templates) {
            excludedByKey[entry.key] = entry.excluded;
        }
        NodeSizes sizes(project, mineNodes);

        struct Item {
            Serialization::NodeSerialization* node = nullptr;
            RoomRect rect;
            bool added = false;
            std::optional<RoomRect> mine;
            std::optional<RoomRect> theirs;
        };
        struct Backdrop {
            Serialization::NodeSerialization* node = nullptr;
            RoomRect area;
            std::optional<RoomRect> mine;
            std::optional<RoomRect> theirs;
            std::vector<std::string> held;
        };
        // The template hulls of a group: what each covers, the template node included, and the nodes
        // between its members, which it never pushes out.
        struct Hull {
            std::set<std::string> members;
            std::set<std::string> enclosed;
            Outline mine;
        };
        const auto at = [](const Serialization::NodeSerialization& node, const Offset& size) {
            RoomRect rect;
            rect.x = node.layout.x;
            rect.y = node.layout.y;
            rect.w = size.first;
            rect.h = size.second;

            return rect;
        };
        const auto sidesOf = [&](const std::string& id, const Serialization::NodeSerialization& node, const Offset& size, std::optional<RoomRect>* mineRect, std::optional<RoomRect>* theirsRect) {
            FlatNodes::const_iterator mine = mineNodes.find(id);
            if ((mine != mineNodes.end()) && mine->second.node->layout.hasPosition) {
                *mineRect = at(*mine->second.node, size);
            }
            FlatNodes::const_iterator theirs = theirsNodes.find(id);
            if ((theirs == theirsNodes.end()) && node.origin.isSet() && (node.origin.templateKey == plan.templateKey)) {
                theirs = theirsNodes.find(node.origin.nodeId);
            }
            if ((theirs != theirsNodes.end()) && theirs->second.node->layout.hasPosition) {
                *theirsRect = at(*theirs->second.node, size);
            }

            return mine == mineNodes.end();
        };

        std::map<std::string, std::vector<std::string>> groups;
        for (const std::string& id : mergedOrder) {
            groups[mergedNodes.at(id).parentId].push_back(id);
        }

        RoomMade made;
        for (const std::pair<const std::string, std::vector<std::string>>& group : groups) {
            std::map<std::string, Item> items;
            std::vector<std::string> order;
            std::map<std::string, Backdrop> backdrops;
            std::map<std::string, std::string> byName;
            for (const std::string& id : group.second) {
                Serialization::NodeSerialization* node = editable.at(id);
                byName.emplace(node->scriptName, id);
                if (!node->layout.hasPosition) {
                    continue;
                }
                const Offset size = sizes.of(*node);
                if (node->pluginID == PLUGINID_NATRON_BACKDROP) {
                    Backdrop backdrop;
                    backdrop.node = node;
                    backdrop.area = at(*node, size);
                    sidesOf(id, *node, size, &backdrop.mine, &backdrop.theirs);
                    backdrops.emplace(id, backdrop);
                    continue;
                }
                Item item;
                item.node = node;
                item.rect = at(*node, size);
                item.added = sidesOf(id, *node, size, &item.mine, &item.theirs);
                items.emplace(id, item);
                order.push_back(id);
            }
            if (items.empty()) {
                continue;
            }

            std::map<std::string, std::vector<std::string>> readers;
            std::map<std::string, std::vector<std::string>> sources;
            Flow flow;
            Offset drift(0., 0.);
            for (const std::string& id : group.second) {
                for (const std::pair<const std::string, std::string>& input : editable.at(id)->inputs) {
                    std::map<std::string, std::string>::const_iterator source = byName.find(input.second);
                    if ((source == byName.end()) || (source->second == id)) {
                        continue;
                    }
                    readers[source->second].push_back(id);
                    sources[id].push_back(source->second);
                    std::map<std::string, Item>::const_iterator from = items.find(source->second);
                    std::map<std::string, Item>::const_iterator to = items.find(id);
                    if ((from != items.end()) && (to != items.end())) {
                        drift.first += (to->second.rect.x + 0.5 * to->second.rect.w) - (from->second.rect.x + 0.5 * from->second.rect.w);
                        drift.second += (to->second.rect.y + 0.5 * to->second.rect.h) - (from->second.rect.y + 0.5 * from->second.rect.h);
                    }
                }
            }
            if (std::abs(drift.first) > std::abs(drift.second)) {
                flow.alongY = false;
                flow.sign = (drift.first < 0.) ? -1. : 1.;
            } else {
                flow.sign = (drift.second < 0.) ? -1. : 1.;
            }

            const auto reach = [](const std::map<std::string, std::vector<std::string>>& links, const std::set<std::string>& from) {
                std::set<std::string> reached;
                std::vector<std::string> pending(from.begin(), from.end());
                while (!pending.empty()) {
                    const std::string current = pending.back();
                    pending.pop_back();
                    std::map<std::string, std::vector<std::string>>::const_iterator next = links.find(current);
                    if (next == links.end()) {
                        continue;
                    }
                    for (const std::string& linked : next->second) {
                        if (!from.count(linked) && reached.insert(linked).second) {
                            pending.push_back(linked);
                        }
                    }
                }

                return reached;
            };
            std::map<std::string, std::set<std::string>> downstream;
            std::map<std::string, std::set<std::string>> upstream;
            const auto after = [&](const std::string& id) -> const std::set<std::string>& {
                std::map<std::string, std::set<std::string>>::iterator known = downstream.find(id);
                if (known == downstream.end()) {
                    known = downstream.emplace(id, reach(readers, std::set<std::string> { id })).first;
                }

                return known->second;
            };
            const auto before = [&](const std::string& id) -> const std::set<std::string>& {
                std::map<std::string, std::set<std::string>>::iterator known = upstream.find(id);
                if (known == upstream.end()) {
                    known = upstream.emplace(id, reach(sources, std::set<std::string> { id })).first;
                }

                return known->second;
            };

            for (std::pair<const std::string, Backdrop>& backdrop : backdrops) {
                for (const std::string& member : order) {
                    if (contains(backdrop.second.area, items.at(member).rect)) {
                        backdrop.second.held.push_back(member);
                    }
                }
            }
            std::map<std::string, RoomRect> was;
            for (const std::pair<const std::string, Item>& item : items) {
                was[item.first] = item.second.rect;
            }
            // Where a backdrop is for where its members are now: moved with them when they all moved
            // together, else grown to keep the margins it left around them.
            const auto areaOf = [&](const Backdrop& backdrop) {
                const RoomRect& area = backdrop.area;
                if (backdrop.held.empty()) {
                    return area;
                }
                std::optional<Offset> common;
                bool together = true;
                bool moved = false;
                RoomRect from = was.at(backdrop.held.front());
                RoomRect to = items.at(backdrop.held.front()).rect;
                for (const std::string& member : backdrop.held) {
                    const RoomRect& start = was.at(member);
                    const RoomRect& now = items.at(member).rect;
                    const Offset delta(now.x - start.x, now.y - start.y);
                    moved = moved || (delta.first != 0.) || (delta.second != 0.);
                    if (!common) {
                        common = delta;
                    } else if ((std::abs(common->first - delta.first) > 1e-6) || (std::abs(common->second - delta.second) > 1e-6)) {
                        together = false;
                    }
                    from = unite(from, start);
                    to = unite(to, now);
                }
                if (!moved) {
                    return area;
                }
                RoomRect result = area;
                if (together) {
                    result.x += common->first;
                    result.y += common->second;

                    return result;
                }
                const double left = std::min(area.x, to.x - (from.x - area.x));
                const double top = std::min(area.y, to.y - (from.y - area.y));
                const double right = std::max(area.x + area.w, to.x + to.w + ((area.x + area.w) - (from.x + from.w)));
                const double bottom = std::max(area.y + area.h, to.y + to.h + ((area.y + area.h) - (from.y + from.h)));
                result.x = left;
                result.y = top;
                result.w = right - left;
                result.h = bottom - top;

                return result;
            };

            std::map<std::string, Hull> hulls;
            for (const std::string& id : group.second) {
                const Serialization::NodeSerialization* node = editable.at(id);
                if (Serialization::isTemplateNode(*node)) {
                    const std::string key = Serialization::readTemplateNode(*node).key;
                    if (!key.empty()) {
                        hulls[key].members.insert(id);
                    }
                }
            }
            for (std::pair<const std::string, Hull>& hull : hulls) {
                std::set<std::string> seeds;
                for (const std::string& id : group.second) {
                    const Serialization::NodeSerialization* node = editable.at(id);
                    if (!Serialization::isTemplateNode(*node) && (node->origin.templateKey == hull.first)) {
                        seeds.insert(id);
                    }
                }
                const std::set<std::string> below = reach(readers, seeds);
                const std::set<std::string> above = reach(sources, seeds);
                const std::set<std::string>& excluded = excludedByKey[hull.first];
                hull.second.members.insert(seeds.begin(), seeds.end());
                hull.second.enclosed = hull.second.members;
                for (const std::string& id : below) {
                    if (!above.count(id)) {
                        continue;
                    }
                    hull.second.enclosed.insert(id);
                    const Serialization::NodeSerialization* node = editable.at(id);
                    if (!Serialization::isTemplateNode(*node) && !excluded.count(id) && !node->origin.isSet()) {
                        hull.second.members.insert(id);
                    }
                }
                std::vector<RoomRect> rects;
                for (const std::string& id : hull.second.members) {
                    std::map<std::string, Item>::const_iterator item = items.find(id);
                    std::map<std::string, Backdrop>::const_iterator backdrop = backdrops.find(id);
                    if ((item != items.end()) && item->second.mine) {
                        rects.push_back(*item->second.mine);
                    } else if ((backdrop != backdrops.end()) && backdrop->second.mine) {
                        rects.push_back(*backdrop->second.mine);
                    }
                }
                hull.second.mine = paddedHull(rects);
            }
            const auto outlineOf = [&](const Hull& hull) {
                std::vector<RoomRect> rects;
                for (const std::string& id : hull.members) {
                    std::map<std::string, Item>::const_iterator item = items.find(id);
                    std::map<std::string, Backdrop>::const_iterator backdrop = backdrops.find(id);
                    if (item != items.end()) {
                        rects.push_back(item->second.rect);
                    } else if (backdrop != backdrops.end()) {
                        rects.push_back(areaOf(backdrop->second));
                    }
                }

                return paddedHull(rects);
            };

            std::set<std::string> active;
            for (const std::pair<const std::string, Item>& item : items) {
                const Item& value = item.second;
                if (value.added || !value.mine || (value.mine->x != value.rect.x) || (value.mine->y != value.rect.y)) {
                    active.insert(item.first);
                }
            }
            std::set<std::string> travelled;
            const auto exempt = [](const Item& a, const Item& b) {
                return (a.mine && b.mine && tooClose(*a.mine, *b.mine)) || (a.theirs && b.theirs && tooClose(*a.theirs, *b.theirs));
            };
            const auto move = [&](const std::set<std::string>& moving, const Offset& delta) {
                for (const std::string& id : moving) {
                    std::map<std::string, Item>::iterator item = items.find(id);
                    if (item == items.end()) {
                        continue;
                    }
                    item->second.rect.x += delta.first;
                    item->second.rect.y += delta.second;
                    item->second.node->layout.x = item->second.rect.x;
                    item->second.node->layout.y = item->second.rect.y;
                    Offset& total = made.pushes[id];
                    total.first += delta.first;
                    total.second += delta.second;
                    active.insert(id);
                    travelled.insert(id);
                }
            };
            // Each push moves nodes at least kRoomMargin - kRoomClearance along the flow, and a node
            // goes back at most once, before it first moves, so the loop ends; the cap only bounds a
            // pathological layout.
            const std::size_t limit = 8 * items.size() + 32;
            for (std::size_t pass = 0; pass < limit; ++pass) {
                bool found = false;
                std::tuple<double, double, std::string, std::string> best;
                for (const std::string& a : active) {
                    const Item& first = items.at(a);
                    for (const std::string& b : order) {
                        if (a == b) {
                            continue;
                        }
                        const Item& second = items.at(b);
                        if (!tooClose(first.rect, second.rect) || exempt(first, second)) {
                            continue;
                        }
                        const double startA = flow.start(first.rect);
                        const double startB = flow.start(second.rect);
                        bool aFirst;
                        if (after(a).count(b)) {
                            aFirst = true;
                        } else if (after(b).count(a)) {
                            aFirst = false;
                        } else if (std::abs(startA - startB) > 1e-6) {
                            aFirst = (startA < startB);
                        } else if (first.added != second.added) {
                            aFirst = first.added;
                        } else {
                            aFirst = (a < b);
                        }
                        const std::string& up = aFirst ? a : b;
                        const std::string& down = aFirst ? b : a;
                        std::tuple<double, double, std::string, std::string> key(flow.start(items.at(up).rect), flow.start(items.at(down).rect), up, down);
                        if (!found || (key < best)) {
                            best = key;
                            found = true;
                        }
                    }
                }
                if (found) {
                    const std::string up = std::get<2>(best);
                    const std::string down = std::get<3>(best);
                    std::set<std::string> moving = after(down);
                    moving.insert(down);
                    move(moving, flow.along(flow.end(items.at(up).rect) + kRoomMargin - flow.start(items.at(down).rect)));
                    continue;
                }

                // The obstacle the node earliest along the flow is in: its bounds and what it holds.
                std::optional<std::tuple<double, std::string, RoomRect, std::set<std::string>>> blocked;
                const auto consider = [&](const std::string& id, const RoomRect& bounds, const std::set<std::string>& holds) {
                    std::tuple<double, std::string, RoomRect, std::set<std::string>> candidate(flow.start(items.at(id).rect), id, bounds, holds);
                    if (!blocked || (std::make_pair(std::get<0>(candidate), std::get<1>(candidate)) < std::make_pair(std::get<0>(*blocked), std::get<1>(*blocked)))) {
                        blocked = std::move(candidate);
                    }
                };
                for (const std::pair<const std::string, Hull>& hull : hulls) {
                    const Outline outline = outlineOf(hull.second);
                    if (outline.size() < 3) {
                        continue;
                    }
                    const RoomRect bounds = boundsOf(outline);
                    for (const std::string& id : order) {
                        const Item& item = items.at(id);
                        if (hull.second.enclosed.count(id) || !overlaps(outline, item.rect) || (item.mine && overlaps(hull.second.mine, *item.mine))) {
                            continue;
                        }
                        consider(id, bounds, hull.second.members);
                    }
                }
                for (const std::pair<const std::string, Backdrop>& backdrop : backdrops) {
                    const RoomRect area = areaOf(backdrop.second);
                    const std::set<std::string> held(backdrop.second.held.begin(), backdrop.second.held.end());
                    for (const std::string& id : order) {
                        const Item& item = items.at(id);
                        if (held.count(id) || !tooClose(area, item.rect)) {
                            continue;
                        }
                        if ((item.mine && backdrop.second.mine && tooClose(*item.mine, *backdrop.second.mine)) || (item.theirs && backdrop.second.theirs && tooClose(*item.theirs, *backdrop.second.theirs))) {
                            continue;
                        }
                        consider(id, area, held);
                    }
                }
                if (!blocked) {
                    break;
                }
                const std::string id = std::get<1>(*blocked);
                const RoomRect bounds = std::get<2>(*blocked);
                const std::set<std::string>& holds = std::get<3>(*blocked);
                const RoomRect& rect = items.at(id).rect;
                const std::set<std::string>& downFrom = after(id);
                const std::set<std::string>& upFrom = before(id);
                const bool feeds = std::any_of(holds.begin(), holds.end(), [&downFrom](const std::string& member) { return downFrom.count(member) > 0; });
                const bool fed = std::any_of(holds.begin(), holds.end(), [&upFrom](const std::string& member) { return upFrom.count(member) > 0; });
                const double middle = 0.5 * (flow.start(rect) + flow.end(rect));
                const double obstacleMiddle = 0.5 * (flow.start(bounds) + flow.end(bounds));
                const bool back = !travelled.count(id) && (feeds || (!fed && (middle < obstacleMiddle)));
                std::set<std::string> moving;
                for (const std::string& other : back ? upFrom : downFrom) {
                    if (!holds.count(other)) {
                        moving.insert(other);
                    }
                }
                moving.insert(id);
                move(moving, flow.along(back ? (flow.start(bounds) - kRoomMargin - flow.end(rect)) : (flow.end(bounds) + kRoomMargin - flow.start(rect))));
                // A node pushed back has had its one chance to go back.
                if (back) {
                    travelled.insert(moving.begin(), moving.end());
                }
            }

            for (const std::pair<const std::string, Backdrop>& backdrop : backdrops) {
                const RoomRect& area = backdrop.second.area;
                const RoomRect now = areaOf(backdrop.second);
                if (sameRect(area, now)) {
                    continue;
                }
                Serialization::NodeSerialization* node = backdrop.second.node;
                if ((now.x != area.x) || (now.y != area.y)) {
                    Offset& total = made.pushes[backdrop.first];
                    total.first += now.x - area.x;
                    total.second += now.y - area.y;
                }
                node->layout.x = now.x;
                node->layout.y = now.y;
                if ((now.w != area.w) || (now.h != area.h)) {
                    node->layout.hasSize = true;
                    node->layout.width = now.w;
                    node->layout.height = now.h;
                    Offset& total = made.grown[backdrop.first];
                    total.first += now.w - area.w;
                    total.second += now.h - area.h;
                }
            }
        }

        return made;
    }

    // What the import records of the room updates made, positions or sizes, after an update: the
    // entries of members theirs left as base had them, as the merge keeps those members as the
    // artist's project has them, plus what this update made.
    std::map<std::string, Offset>
    roomAfterUpdate(const Serialization::TemplateImportSerialization& entry,
                    const std::map<std::string, Offset>& recorded,
                    bool sizes,
                    const Serialization::ProjectSerialization& theirs,
                    const std::map<std::string, Offset>& made,
                    const Serialization::ProjectSerialization& merged)
    {
        FlatNodes baseNodes;
        FlatNodes theirsNodes;
        FlatNodes mergedNodes;
        std::vector<std::string> order;
        if (entry.base) {
            flatten(entry.base->nodes.nodes, std::string(), &baseNodes, &order);
        }
        flatten(theirs.nodes.nodes, std::string(), &theirsNodes, &order);
        flatten(merged.nodes.nodes, std::string(), &mergedNodes, &order);
        std::map<std::string, Offset> result;
        for (const std::pair<const std::string, Offset>& kept : recorded) {
            FlatNodes::const_iterator was = baseNodes.find(kept.first);
            FlatNodes::const_iterator now = theirsNodes.find(kept.first);
            if ((was == baseNodes.end()) || (now == theirsNodes.end())) {
                continue;
            }
            const Serialization::NodeLayoutSerialization& before = was->second.node->layout;
            const Serialization::NodeLayoutSerialization& after = now->second.node->layout;
            const bool same = sizes
                ? ((before.hasSize == after.hasSize) && (before.width == after.width) && (before.height == after.height))
                : ((before.hasPosition == after.hasPosition) && (before.x == after.x) && (before.y == after.y));
            if (same) {
                result.insert(kept);
            }
        }
        for (const std::pair<const std::string, Offset>& change : made) {
            FlatNodes::const_iterator node = mergedNodes.find(change.first);
            if ((node == mergedNodes.end()) || !node->second.node->origin.isSet() || (node->second.node->origin.templateKey != entry.key)) {
                continue;
            }
            const std::string& baseId = node->second.node->origin.nodeId;
            if (theirsNodes.find(baseId) == theirsNodes.end()) {
                continue;
            }
            Offset& total = result[baseId];
            total.first += change.second.first;
            total.second += change.second.second;
        }
        for (std::map<std::string, Offset>::iterator it = result.begin(); it != result.end();) {
            if ((it->second.first == 0.) && (it->second.second == 0.)) {
                it = result.erase(it);
            } else {
                ++it;
            }
        }

        return result;
    }

    // Gives the version nodes the template still calls by the name the import replaced the local
    // names the import gave them, so those renames are not listed as changes. Returns the renames
    // it made, by node ID.
    std::map<std::string, std::pair<std::string, std::string>>
    applyImportRenames(const Serialization::TemplateImportSerialization& entry,
                       std::list<Serialization::NodeSerializationPtr>* nodes)
    {
        std::map<std::string, std::pair<std::string, std::string>> applied;
        Serialization::ScopedNodeRenames scoped;
        Serialization::NodeRenames& renames = scoped[std::string()];
        for (const Serialization::NodeSerializationPtr& node : *nodes) {
            std::map<std::string, std::pair<std::string, std::string>>::const_iterator found = entry.renamed.find(node->id);
            if ((found != entry.renamed.end()) && (node->scriptName == found->second.first)) {
                renames[node->scriptName] = found->second.second;
                applied.insert(*found);
            }
        }
        if (renames.empty()) {
            return applied;
        }
        for (const Serialization::NodeSerializationPtr& node : *nodes) {
            Serialization::renameNodeReferencesRecursive(node.get(), scoped, std::string());
            for (std::pair<const std::string, std::string>& input : node->inputs) {
                Serialization::NodeRenames::const_iterator found = renames.find(input.second);
                if (found != renames.end()) {
                    input.second = found->second;
                }
            }
            Serialization::NodeRenames::const_iterator own = renames.find(node->scriptName);
            if (own != renames.end()) {
                node->scriptName = own->second;
            }
        }

        return applied;
    }

    // Moves and resizes the nodes of a template version as updates pushed and grew them, so the
    // room an update made is not listed as a change.
    void
    applyRoomMade(const std::map<std::string, Offset>& pushed,
                  const std::map<std::string, Offset>& grown,
                  std::list<Serialization::NodeSerializationPtr>* nodes)
    {
        placeNodesIn(*nodes, [&](Serialization::NodeSerialization* node) {
            std::map<std::string, Offset>::const_iterator push = pushed.find(node->id);
            if ((push != pushed.end()) && node->layout.hasPosition) {
                node->layout.x += push->second.first;
                node->layout.y += push->second.second;
            }
            std::map<std::string, Offset>::const_iterator growth = grown.find(node->id);
            if ((growth != grown.end()) && node->layout.hasSize) {
                node->layout.width += growth->second.first;
                node->layout.height += growth->second.second;
            }
        });
    }

    struct MergedNode {
        Serialization::NodeSerialization* node = nullptr;
        std::string parentId;
    };

    void
    collectMerged(const std::list<Serialization::NodeSerializationPtr>& nodes,
                  const std::string& parentId,
                  std::map<std::string, MergedNode>* out)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            if (!node->id.empty()) {
                out->emplace(node->id, MergedNode { node.get(), parentId });
            }
            collectMerged(node->children, node->id, out);
        }
    }

    Serialization::NodeSerializationPtr
    copyNodeTree(const Serialization::NodeSerialization& node)
    {
        Serialization::NodeSerializationPtr copy = std::make_shared<Serialization::NodeSerialization>(node);
        for (Serialization::NodeSerializationPtr& child : copy->children) {
            if (child) {
                child = copyNodeTree(*child);
            }
        }

        return copy;
    }

    void
    eraseNodes(std::list<Serialization::NodeSerializationPtr>* nodes,
               const std::set<std::string>& ids)
    {
        nodes->remove_if([&ids](const Serialization::NodeSerializationPtr& node) {
            return node && ids.count(node->id);
        });
        for (const Serialization::NodeSerializationPtr& node : *nodes) {
            if (node) {
                eraseNodes(&node->children, ids);
            }
        }
    }

    // The source of a node's only connected input, empty when it has none or more than one.
    std::string
    onlySource(const Serialization::NodeSerialization& node)
    {
        std::string source;
        int connected = 0;
        for (const std::pair<const std::string, std::string>& input : node.inputs) {
            if (!input.second.empty()) {
                ++connected;
                source = input.second;
            }
        }

        return (connected == 1) ? source : std::string();
    }

    std::string
    nextFreeName(const std::set<std::string>& taken,
                 const std::string& wanted)
    {
        std::string prefix = wanted;
        while (!prefix.empty() && std::isdigit((unsigned char)prefix.back())) {
            prefix.pop_back();
        }
        for (int n = 1;; ++n) {
            const std::string name = prefix + std::to_string(n);
            if (!taken.count(name)) {
                return name;
            }
        }
    }

    // Turns down the node changes of merged that pins names, as NodePins describes.
    void
    applyNodePins(const FlatNodes& mineNodes,
                  const std::string& templateKey,
                  const NodePins& pins,
                  Serialization::ProjectSerialization* merged)
    {
        if (pins.empty()) {
            return;
        }
        typedef std::pair<std::string, std::string> GroupName;
        std::map<std::string, MergedNode> nodes;
        collectMerged(merged->nodes.nodes, std::string(), &nodes);

        std::set<std::string> out;
        std::map<GroupName, std::string> outByName;
        for (const std::pair<const std::string, MergedNode>& entry : nodes) {
            const Serialization::NodeSerialization& node = *entry.second.node;
            if (!mineNodes.count(entry.first) && node.origin.isSet() && (node.origin.templateKey == templateKey) && pins.leaveOut.count(node.origin.nodeId)) {
                out.insert(entry.first);
                outByName[GroupName(entry.second.parentId, node.scriptName)] = entry.first;
            }
        }
        if (!out.empty()) {
            std::function<std::string(const std::string&, std::set<std::string>*)> bypass;
            bypass = [&](const std::string& id, std::set<std::string>* seen) -> std::string {
                if (!seen->insert(id).second) {
                    return std::string();
                }
                const MergedNode& skipped = nodes[id];
                const std::string source = onlySource(*skipped.node);
                std::map<GroupName, std::string>::const_iterator further = outByName.find(GroupName(skipped.parentId, source));

                return (source.empty() || (further == outByName.end())) ? source : bypass(further->second, seen);
            };
            for (const std::pair<const std::string, MergedNode>& entry : nodes) {
                if (out.count(entry.first)) {
                    continue;
                }
                std::map<std::string, std::string>& inputs = entry.second.node->inputs;
                for (std::map<std::string, std::string>::iterator input = inputs.begin(); input != inputs.end();) {
                    std::map<GroupName, std::string>::const_iterator found = outByName.find(GroupName(entry.second.parentId, input->second));
                    if (found == outByName.end()) {
                        ++input;
                        continue;
                    }
                    std::set<std::string> seen;
                    const std::string source = bypass(found->second, &seen);
                    if (source.empty()) {
                        input = inputs.erase(input);
                    } else {
                        input->second = source;
                        ++input;
                    }
                }
            }
            eraseNodes(&merged->nodes.nodes, out);
            for (const std::string& id : out) {
                nodes.erase(id);
            }
        }

        std::map<GroupName, std::string> mineByName;
        for (const std::pair<const std::string, FlatNode>& entry : mineNodes) {
            mineByName[GroupName(entry.second.parentId, entry.second.node->scriptName)] = entry.first;
        }
        struct Kept {
            std::string id;
            std::string parentId;
            std::string liveName;
            Serialization::NodeSerialization* node;
        };
        std::vector<Kept> kept;
        // Every kept node goes in before any input is mapped, so kept nodes that read from each
        // other find each other.
        for (const std::string& id : pins.keep) {
            FlatNodes::const_iterator mine = mineNodes.find(id);
            if ((mine == mineNodes.end()) || nodes.count(id)) {
                continue;
            }
            const std::string& parentId = mine->second.parentId;
            std::list<Serialization::NodeSerializationPtr>* siblings = &merged->nodes.nodes;
            if (!parentId.empty()) {
                std::map<std::string, MergedNode>::const_iterator parent = nodes.find(parentId);
                if (parent == nodes.end()) {
                    continue;
                }
                siblings = &parent->second.node->children;
            }
            std::set<std::string> taken;
            for (const std::pair<const std::string, MergedNode>& entry : nodes) {
                if (entry.second.parentId == parentId) {
                    taken.insert(entry.second.node->scriptName);
                }
            }
            const Serialization::NodeSerializationPtr copy = copyNodeTree(*mine->second.node);
            if (taken.count(copy->scriptName)) {
                copy->scriptName = nextFreeName(taken, copy->scriptName);
            }
            siblings->push_back(copy);
            nodes[id] = MergedNode { copy.get(), parentId };
            kept.push_back(Kept { id, parentId, mine->second.node->scriptName, copy.get() });
        }
        std::set<std::string> keptIds;
        for (const Kept& node : kept) {
            keptIds.insert(node.id);
            std::map<std::string, std::string>& inputs = node.node->inputs;
            for (std::map<std::string, std::string>::iterator input = inputs.begin(); input != inputs.end();) {
                std::map<GroupName, std::string>::const_iterator sourceId = mineByName.find(GroupName(node.parentId, input->second));
                std::map<std::string, MergedNode>::const_iterator source = (sourceId == mineByName.end()) ? nodes.end() : nodes.find(sourceId->second);
                if ((source == nodes.end()) || (source->second.parentId != node.parentId)) {
                    input = inputs.erase(input);
                } else {
                    input->second = source->second.node->scriptName;
                    ++input;
                }
            }
        }
        for (const Kept& node : kept) {
            const std::string source = onlySource(*node.node);
            for (const std::pair<const std::string, MergedNode>& entry : nodes) {
                FlatNodes::const_iterator reader = mineNodes.find(entry.first);
                if ((entry.second.parentId != node.parentId) || keptIds.count(entry.first) || (reader == mineNodes.end())) {
                    continue;
                }
                std::map<std::string, std::string>& inputs = entry.second.node->inputs;
                for (const std::pair<const std::string, std::string>& input : reader->second.node->inputs) {
                    if (input.second != node.liveName) {
                        continue;
                    }
                    std::map<std::string, std::string>::const_iterator now = inputs.find(input.first);
                    const std::string current = (now == inputs.end()) ? std::string() : now->second;
                    if (current.empty() || (!source.empty() && (current == source))) {
                        inputs[input.first] = node.node->scriptName;
                    }
                }
            }
        }
    } // applyNodePins

    // The merge of a template version with the live project, worked out but not applied.
    struct PreparedUpdate {
        UpdateStatus status = UpdateStatus::eError;
        QString error;
        Serialization::TemplateImportSerialization entry;
        std::optional<Serialization::TemplateNodeState> theirsState;
        bool sameTemplate = false;
        std::optional<Serialization::TemplateImportSerialization> updated;
        std::vector<Serialization::MergeConflict> conflicts;
        std::vector<Serialization::NameClash> nameClashes;
        std::vector<Serialization::MergeConflict> toSave;
        // The live project and the merged one, in their editable state.
        Serialization::ProjectSerialization before;
        Serialization::ProjectSerialization after;
        std::vector<Serialization::GraphOp> ops;
        // The version updated to, as the live project would hold it: under the live IDs, moved and
        // grown as the updates made room. How after differs from it is what the update keeps.
        Serialization::ProjectSerialization version;
        std::set<std::string> scope;
        // The nodes of version, by ID, that stand for a base node the artist deleted.
        std::set<std::string> deletedLocally;
    };

    // status stays eError, with error set, unless the merge was worked out; then it is eUpdated.
    PreparedUpdate
    prepareUpdate(const ProjectPtr& project,
                  const std::string& templateKey,
                  const QString& newPath,
                  bool allowMismatch,
                  const KnobPins& keepMine = KnobPins(),
                  const NodePins& nodePins = NodePins())
    {
        PreparedUpdate prepared;
        const std::list<Serialization::TemplateImportSerialization> imports = project->getTemplateImports();
        const Serialization::TemplateImportSerialization* found = nullptr;
        for (const Serialization::TemplateImportSerialization& entry : imports) {
            if (entry.key == templateKey) {
                found = &entry;
                break;
            }
        }
        if (!found) {
            prepared.error = QCoreApplication::translate("ProjectMerge", "The project has no template import named %1").arg(QString::fromStdString(templateKey));

            return prepared;
        }
        if (!found->base) {
            prepared.error = QCoreApplication::translate("ProjectMerge", "The template import %1 has no stored base to merge from").arg(QString::fromStdString(templateKey));

            return prepared;
        }
        prepared.entry = *found;
        const Serialization::TemplateImportSerialization& entry = prepared.entry;
        const std::string path = newPath.toStdString();
        if (path.empty()) {
            prepared.error = QCoreApplication::translate("ProjectMerge", "No file was given to update the template import %1 from").arg(QString::fromStdString(templateKey));

            return prepared;
        }

        Serialization::ProjectSerialization theirs;
        Serialization::MergeOptions options;
        try {
            Serialization::ProjectBundleReader bundle(path);
            Serialization::YamlWarnings warnings;
            theirs = bundle.readProject(&warnings);
            options.templateContentHash = Serialization::sha256Hex(bundle.projectYaml());
        } catch (const std::exception& e) {
            prepared.error = QCoreApplication::translate("ProjectMerge", "%1 cannot be read as a template: %2").arg(QString::fromStdString(path)).arg(QString::fromUtf8(e.what()));

            return prepared;
        }
        theirs.templates.clear();
        theirs.mergeConflicts.clear();
        // The file is a version of the template when any of its template nodes stands for it; the
        // first one names the file's template otherwise.
        for (const Serialization::NodeSerialization* templateNode : Serialization::findTemplateNodes(theirs.nodes.nodes)) {
            const Serialization::TemplateNodeState state = Serialization::readTemplateNode(*templateNode);
            if (!entry.templateId.empty() && (state.templateId == entry.templateId)) {
                prepared.theirsState = state;
                prepared.sameTemplate = true;
                break;
            }
            if (!prepared.theirsState) {
                prepared.theirsState = state;
            }
        }
        if (!prepared.sameTemplate) {
            if (!allowMismatch) {
                prepared.status = UpdateStatus::eTemplateMismatch;
                prepared.error = prepared.theirsState
                    ? QCoreApplication::translate("ProjectMerge", "%1 is a version of the template %2, not of %3").arg(QString::fromStdString(path)).arg(QString::fromStdString(prepared.theirsState->name)).arg(QString::fromStdString(entry.name))
                    : QCoreApplication::translate("ProjectMerge", "%1 is not a published template").arg(QString::fromStdString(path));

                return prepared;
            }
        }
        Serialization::eraseTemplateNodes(&theirs.nodes.nodes);
        const std::map<std::string, std::pair<std::string, std::string>> renamed = applyImportRenames(entry, &theirs.nodes.nodes);
        options.templatePath = QFileInfo(QString::fromStdString(path)).absoluteFilePath().toStdString();
        options.templateImportedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();

        Serialization::ProjectSerialization mine;
        project->toSerialization(&mine);
        // Base and theirs are read from files, so mine is put in the saved form too: a knob saved
        // even at its default (a channel set) compares equal to the file's copy instead of reading
        // as an edit, which would keep a node the version removes.
        toMergeKnobs(&mine);
        toSavedContexts(mine.nodes.nodes);
        const Serialization::ProjectSerialization& base = *entry.base;
        const Serialization::MergePlan plan = Serialization::planMerge(base, mine, theirs, templateKey);
        Serialization::MergeResult merged = Serialization::threeWayMerge(base, mine, theirs, plan, options);
        if (!merged.error.empty()) {
            prepared.status = UpdateStatus::eLowMatch;
            prepared.error = QString::fromStdString(merged.error);

            return prepared;
        }
        prepared.toSave = Serialization::conflictsToSave(base, mine, theirs, plan, merged);

        for (const Serialization::TemplateImportSerialization& candidate : merged.merged.templates) {
            if (candidate.key == templateKey) {
                prepared.updated = candidate;
                break;
            }
        }
        if (!prepared.updated) {
            prepared.error = QCoreApplication::translate("ProjectMerge", "The merge dropped the template import %1").arg(QString::fromStdString(templateKey));

            return prepared;
        }
        prepared.updated->renamed = renamed;

        prepared.before = Serialization::editableState(mine);
        prepared.after = Serialization::editableState(merged.merged);
        FlatNodes mineNodes;
        std::vector<std::string> mineOrder;
        flatten(prepared.before.nodes.nodes, std::string(), &mineNodes, &mineOrder);
        keepMineDefaultKnobs(mineNodes, prepared.after.nodes.nodes);
        keepMineDefaultKnobs(prepared.before.projectKnobs, &prepared.after.projectKnobs);
        keepPinnedKnobs(mineNodes, keepMine, prepared.after.nodes.nodes);
        // Before any placing, so no room is made for a node left out.
        applyNodePins(mineNodes, templateKey, nodePins, &prepared.after);
        const Serialization::ProjectSerialization mapped = theirsAsMine(theirs, plan);
        placeAddedNodes(mapped, plan, mineNodes, &prepared.after);
        const RoomMade room = makeRoom(project, mapped, plan, mineNodes, &prepared.after);
        prepared.updated->pushed = roomAfterUpdate(entry, entry.pushed, false, theirs, room.pushes, prepared.after);
        prepared.updated->grown = roomAfterUpdate(entry, entry.grown, true, theirs, room.grown, prepared.after);
        Serialization::ProjectSerialization placed = Serialization::editableState(theirs);
        applyRoomMade(prepared.updated->pushed, prepared.updated->grown, &placed.nodes.nodes);
        prepared.version = theirsAsMine(placed, plan);
        // The merge gives each node the version adds an ID of its own, which the version takes too,
        // or every input fed by such a node would compare as rewired.
        FlatNodes afterNodes;
        std::vector<std::string> afterOrder;
        flatten(prepared.after.nodes.nodes, std::string(), &afterNodes, &afterOrder);
        Serialization::NodeCorrespondence addedIds;
        for (const std::pair<const std::string, FlatNode>& entry : afterNodes) {
            const Serialization::NodeOriginSerialization& origin = entry.second.node->origin;
            if (!mineNodes.count(entry.first) && origin.isSet() && (origin.templateKey == templateKey) && !origin.nodeId.empty()) {
                addedIds.baseToOther[origin.nodeId] = entry.first;
            }
        }
        remapNodeIds(prepared.version.nodes.nodes, addedIds);
        prepared.scope = plan.scope;
        for (const std::pair<const std::string, std::string>& entry : plan.baseToTheirs.baseToOther) {
            if (plan.baseToMine.otherFor(entry.first).empty()) {
                prepared.deletedLocally.insert(entry.second);
            }
        }
        prepared.ops = Serialization::diffSnapshots(prepared.before, prepared.after);
        prepared.conflicts = std::move(merged.conflicts);
        prepared.nameClashes = std::move(merged.nameClashes);
        prepared.status = UpdateStatus::eUpdated;

        return prepared;
    }

    ChangeSummary compareSnapshots(const ProjectPtr& project, const Serialization::ProjectSerialization& other, bool exactPlacement);
    ChangeSummary compareStates(const ProjectPtr& project, const Serialization::ProjectSerialization& live, const Serialization::ProjectSerialization& other, bool exactPlacement);

    // The live nodes the template covers that the update leaves with edits of their own, and the
    // nodes of the version the artist deleted that the update leaves deleted.
    std::vector<NodeChange>
    keptEdits(const ProjectPtr& project,
              const PreparedUpdate& prepared)
    {
        FlatNodes liveNodes;
        std::vector<std::string> order;
        flatten(prepared.before.nodes.nodes, std::string(), &liveNodes, &order);
        ChangeSummary all = compareStates(project, prepared.after, prepared.version, false);
        std::vector<NodeChange> kept;
        for (NodeChange& change : all.nodes) {
            const bool edited = (change.kind != NodeChange::eRemoved) && prepared.scope.count(change.nodeId) && liveNodes.count(change.nodeId);
            const bool deleted = (change.kind == NodeChange::eRemoved) && prepared.deletedLocally.count(change.nodeId) && !liveNodes.count(change.nodeId);
            if (edited || deleted) {
                kept.push_back(std::move(change));
            }
        }

        return kept;
    }
} // anon namespace

UpdateResult
updateFromTemplate(const ProjectPtr& project,
                   const std::string& templateKey,
                   const QString& newPath,
                   const OpApplier& applier,
                   bool allowMismatch,
                   const KnobPins& keepMine,
                   const NodePins& nodePins)
{
    assert(QThread::currentThread() == qApp->thread());
    UpdateResult result;
    PreparedUpdate prepared = prepareUpdate(project, templateKey, newPath, allowMismatch, keepMine, nodePins);
    if (prepared.status != UpdateStatus::eUpdated) {
        result.status = prepared.status;
        result.error = prepared.error;

        return result;
    }
    result.ops = std::move(prepared.ops);
    if (!result.ops.empty()) {
        result.results = applier ? applier(result.ops) : applyAllOrNothing(project, result.ops);
    }
    QStringList problems;
    for (const Serialization::OpResult& op : result.results) {
        if (!op.applied()) {
            problems.push_back(QString::fromStdString(op.message));
        }
    }
    if (result.results.size() != result.ops.size()) {
        problems.push_back(QCoreApplication::translate("ProjectMerge", "the operations were not all applied"));
    }
    if (!problems.isEmpty()) {
        // An applier may stop partway; the update is all or nothing.
        if (!restoreState(project, prepared.before)) {
            problems.push_back(QCoreApplication::translate("ProjectMerge", "the operations that did apply could not all be undone"));
        }
        result.error = QCoreApplication::translate("ProjectMerge", "The update could not be applied: %1").arg(problems.join(QString::fromUtf8("; ")));

        return result;
    }

    const bool upToDate = result.ops.empty() && prepared.conflicts.empty();
    Serialization::TemplateImportSerialization& updated = *prepared.updated;
    if (prepared.sameTemplate) {
        updated.name = prepared.theirsState->name;
        updated.version = prepared.theirsState->version;
    }
    const Serialization::TemplateImportSerialization& entry = prepared.entry;
    if (!upToDate || (updated.contentHash != entry.contentHash) || (updated.path != entry.path)) {
        project->setTemplateImport(updated);
    }
    project->setMergeConflicts(prepared.toSave);
    result.conflicts = std::move(prepared.conflicts);
    result.nameClashes = std::move(prepared.nameClashes);
    result.ok = true;
    result.status = upToDate ? UpdateStatus::eUpToDate : UpdateStatus::eUpdated;
    const NodePtr templateNode = project->findTemplateNode(templateKey);
    if (TemplateNode* templateEffect = templateNode ? dynamic_cast<TemplateNode*>(templateNode->getEffectInstance().get()) : 0) {
        templateEffect->checkForNewerVersion();
    }

    return result;
}

UpdatePreview
previewUpdate(const ProjectPtr& project,
              const std::string& templateKey,
              const QString& newPath,
              bool allowMismatch)
{
    assert(QThread::currentThread() == qApp->thread());
    UpdatePreview preview;
    PreparedUpdate prepared = prepareUpdate(project, templateKey, newPath, allowMismatch);
    preview.status = prepared.status;
    preview.error = prepared.error;
    if (prepared.sameTemplate) {
        preview.version = prepared.theirsState->version;
    }
    if (prepared.status != UpdateStatus::eUpdated) {
        return preview;
    }
    if (prepared.ops.empty() && prepared.conflicts.empty()) {
        preview.status = UpdateStatus::eUpToDate;

        return preview;
    }
    preview.summary = compareSnapshots(project, prepared.after, true);
    preview.summary.kept = keptEdits(project, prepared);
    preview.summary.keptFound = std::make_shared<const std::vector<NodeChange>>(preview.summary.kept);
    preview.summary.keptOther = std::make_shared<const Serialization::ProjectSerialization>(std::move(prepared.version));
    preview.summary.keptTemplateKey = templateKey;
    preview.conflicts = std::move(prepared.conflicts);

    return preview;
}

std::string
leaveOutId(const ChangeSummary& summary,
           const std::string& nodeId)
{
    const NodeChange* change = summary.find(nodeId);
    if (!change || (change->kind != NodeChange::eRemoved) || summary.keptTemplateKey.empty()) {
        return std::string();
    }
    const Serialization::NodeSerialization* node = summary.otherNode(nodeId);
    if (!node || !node->origin.isSet() || (node->origin.templateKey != summary.keptTemplateKey)) {
        return std::string();
    }

    return node->origin.nodeId;
}

bool
isTurnedDown(const ChangeSummary& summary,
             const NodePins& pins,
             const std::string& nodeId)
{
    const NodeChange* change = summary.find(nodeId);
    if (!change) {
        return false;
    }
    if (change->kind == NodeChange::eAdded) {
        return pins.keep.count(nodeId) > 0;
    }
    const std::string id = leaveOutId(summary, nodeId);

    return !id.empty() && (pins.leaveOut.count(id) > 0);
}

std::vector<PublishedFile>
listPublishedFiles(const QString& dir)
{
    std::vector<PublishedFile> files;
    const QDir folder(dir);
    const QStringList names = folder.entryList(QStringList() << QString::fromUtf8("*.ntpz"), QDir::Files, QDir::Name);
    for (const QString& name : names) {
        const QString path = folder.absoluteFilePath(name);
        try {
            Serialization::ProjectBundleReader bundle(path.toStdString());
            Serialization::YamlWarnings warnings;
            const Serialization::ProjectSerialization project = bundle.readProject(&warnings);
            const Serialization::NodeSerialization* templateNode = Serialization::findTemplateNode(project.nodes.nodes);
            if (!templateNode) {
                continue;
            }
            const Serialization::TemplateNodeState state = Serialization::readTemplateNode(*templateNode);
            const Serialization::BundleManifest& manifest = bundle.manifest();
            files.push_back(PublishedFile { path, state.templateId, state.version, manifest.saveDate, manifest.author });
        } catch (const std::exception&) {
            continue;
        }
    }

    return files;
}

std::vector<TemplateVersion>
listTemplateVersions(const QString& dir,
                     const std::string& templateId)
{
    std::vector<TemplateVersion> versions;
    if (templateId.empty()) {
        return versions;
    }
    std::set<int> seen;
    for (const PublishedFile& file : listPublishedFiles(dir)) {
        if ((file.templateId == templateId) && seen.insert(file.version).second) {
            versions.push_back(TemplateVersion { file.path, file.version, file.date, file.author });
        }
    }
    std::stable_sort(versions.begin(), versions.end(), [](const TemplateVersion& a, const TemplateVersion& b) {
        return a.version > b.version;
    });

    return versions;
}

std::optional<TemplateVersion>
findLatestVersion(const QString& dir,
                  const std::string& templateId)
{
    const std::vector<TemplateVersion> versions = listTemplateVersions(dir, templateId);
    if (versions.empty()) {
        return std::nullopt;
    }

    return versions.front();
}

QThreadPool*
folderScanPool()
{
    assert(QThread::currentThread() == qApp->thread());
    static QThreadPool* pool = nullptr;
    if (!pool) {
        pool = new QThreadPool(qApp);
        pool->setMaxThreadCount(1);
        pool->setThreadPriority(QThread::LowPriority);
    }

    return pool;
}

namespace {
    // How live differs from other, as compare() lists it; live need not be the project's state, but
    // its nodes stand for the project's nodes with the same IDs.
    ChangeSummary
    compareStates(const ProjectPtr& project,
                  const Serialization::ProjectSerialization& live,
                  const Serialization::ProjectSerialization& other,
                  bool exactPlacement)
    {
        Serialization::ProjectSerialization before = Serialization::editableState(other);
        Serialization::ProjectSerialization after = Serialization::editableState(live);
        dropSelectionState(project, before.nodes.nodes);
        dropSelectionState(project, after.nodes.nodes);
        dropDefaultOnlyKnobs(project, &before, &after);
        toSavedKnobs(&before);
        toSavedKnobs(&after);
        toSavedItemKnobs(before.nodes.nodes);
        toSavedItemKnobs(after.nodes.nodes);

        FlatNodes beforeNodes;
        FlatNodes afterNodes;
        std::vector<std::string> beforeOrder;
        std::vector<std::string> afterOrder;
        flatten(before.nodes.nodes, std::string(), &beforeNodes, &beforeOrder);
        flatten(after.nodes.nodes, std::string(), &afterNodes, &afterOrder);
        const LayoutShift shift = layoutShift(beforeNodes, afterNodes);

        std::map<std::string, NodeChange> changed;
        ChangeSummary summary;
        auto changeFor = [&](const std::string& id) -> NodeChange* {
            if ((beforeNodes.find(id) == beforeNodes.end()) || (afterNodes.find(id) == afterNodes.end())) {
                return nullptr;
            }
            auto it = changed.find(id);
            if (it == changed.end()) {
                it = changed.emplace(id, describe(afterNodes.at(id), NodeChange::eChanged)).first;
            }

            return &it->second;
        };
        // Nodes inserted between an input and its source leave the input fed by the same source, so
        // an input changed only when its old source no longer feeds it at all. Likewise nodes removed
        // from between them, as when an update preview's incoming nodes sit above a live node.
        const NodeIdsByName afterIds = nodeIdsByName(afterNodes);
        const NodeIdsByName beforeIds = nodeIdsByName(beforeNodes);
        auto inputChanged = [&](const std::string& id, const std::string& label) {
            FlatNodes::const_iterator was = beforeNodes.find(id);
            FlatNodes::const_iterator is = afterNodes.find(id);
            if ((was == beforeNodes.end()) || (is == afterNodes.end())) {
                return true;
            }
            const std::string oldSource = inputSourceOf(beforeNodes, was->second, label);
            const std::string newSource = inputSourceOf(afterNodes, is->second, label);
            if (oldSource == newSource) {
                return false;
            }
            if (oldSource.empty() || newSource.empty()) {
                return true;
            }
            if (afterNodes.find(oldSource) == afterNodes.end()) {
                return !reachesUpstream(beforeNodes, beforeIds, oldSource, newSource, &afterNodes);
            }

            return !reachesUpstream(afterNodes, afterIds, newSource, oldSource);
        };

        for (const Serialization::GraphOp& op : Serialization::diffSnapshots(before, after)) {
            if (const Serialization::SetKnobOp* knob = std::get_if<Serialization::SetKnobOp>(&op)) {
                if (!knob->nodeId) {
                    addUnique(&summary.projectKnobs, knob->knobName);
                } else if (NodeChange* change = changeFor(*knob->nodeId)) {
                    addUnique(&change->knobs, knob->knobName);
                }
            } else if (const Serialization::SetInputOp* input = std::get_if<Serialization::SetInputOp>(&op)) {
                if (inputChanged(input->nodeId, input->inputLabel)) {
                    if (NodeChange* change = changeFor(input->nodeId)) {
                        addUnique(&change->inputs, input->inputLabel);
                    }
                }
            } else if (const Serialization::RenameOp* rename = std::get_if<Serialization::RenameOp>(&op)) {
                if (NodeChange* change = changeFor(rename->nodeId)) {
                    change->renamed = true;
                }
            } else if (const Serialization::SetNodeUiOp* ui = std::get_if<Serialization::SetNodeUiOp>(&op)) {
                if (ui->size || ui->color || ui->overlayColor) {
                    if (NodeChange* change = changeFor(ui->nodeId)) {
                        change->appearance = true;
                    }
                }
            } else if (const Serialization::SetUserKnobsOp* userKnobs = std::get_if<Serialization::SetUserKnobsOp>(&op)) {
                if (!userKnobs->nodeId) {
                    summary.projectData = true;
                } else if (NodeChange* change = changeFor(*userKnobs->nodeId)) {
                    change->userKnobs = true;
                }
            } else if (const Serialization::SetRotoDataOp* roto = std::get_if<Serialization::SetRotoDataOp>(&op)) {
                if (NodeChange* change = changeFor(roto->nodeId)) {
                    change->roto = true;
                }
            } else if (const Serialization::SetTrackerDataOp* tracker = std::get_if<Serialization::SetTrackerDataOp>(&op)) {
                if (NodeChange* change = changeFor(tracker->nodeId)) {
                    change->tracker = true;
                }
            } else if (const Serialization::DeleteNodeOp* deleted = std::get_if<Serialization::DeleteNodeOp>(&op)) {
                if (NodeChange* change = changeFor(deleted->nodeId)) {
                    change->recreated = true;
                }
            } else if (const Serialization::CreateNodeOp* created = std::get_if<Serialization::CreateNodeOp>(&op)) {
                std::vector<const Serialization::NodeSerialization*> pending(1, created->node.get());
                while (!pending.empty()) {
                    const Serialization::NodeSerialization* node = pending.back();
                    pending.pop_back();
                    if (!node) {
                        continue;
                    }
                    if (NodeChange* change = changeFor(node->id)) {
                        change->recreated = true;
                    }
                    for (const Serialization::NodeSerializationPtr& child : node->children) {
                        pending.push_back(child.get());
                    }
                }
            } else if (std::holds_alternative<Serialization::SetProjectDataOp>(op)) {
                summary.projectData = true;
            }
        }

        // The diff leaves out an input whose source is deleted, since deleting the source
        // disconnects it; the node still lost that input.
        for (const std::pair<const std::string, FlatNode>& entry : afterNodes) {
            FlatNodes::const_iterator old = beforeNodes.find(entry.first);
            if (old == beforeNodes.end()) {
                continue;
            }
            std::set<std::string> labels;
            for (const FlatNode* flat : { &old->second, &entry.second }) {
                for (const std::pair<const std::string, std::string>& input : flat->node->inputs) {
                    labels.insert(input.first);
                }
            }
            for (const std::string& label : labels) {
                if (inputChanged(entry.first, label)) {
                    if (NodeChange* change = changeFor(entry.first)) {
                        addUnique(&change->inputs, label);
                    }
                }
            }
        }

        for (const std::string& id : afterOrder) {
            if (beforeNodes.find(id) == beforeNodes.end()) {
                summary.nodes.push_back(describe(afterNodes.at(id), NodeChange::eAdded));
            } else if (auto it = changed.find(id); it != changed.end()) {
                describeChange(beforeNodes.at(id), afterNodes.at(id), &it->second);
                summary.nodes.push_back(it->second);
            }
        }
        const Wiring beforeWiring = wiringOf(beforeNodes);
        for (const std::string& id : beforeOrder) {
            if (afterNodes.find(id) == afterNodes.end()) {
                NodeChange removed = describe(beforeNodes.at(id), NodeChange::eRemoved);
                describeLinks(beforeNodes, beforeNodes.at(id), &removed);
                if (!exactPlacement) {
                    const Offset offset = placementOffset(beforeNodes, beforeWiring, shift, id);
                    removed.placedX = removed.x + offset.first;
                    removed.placedY = removed.y + offset.second;
                }
                summary.nodes.push_back(std::move(removed));
            }
        }
        for (NodeChange& change : summary.nodes) {
            const NodePtr node = change.knobChanges.empty() ? NodePtr() : project->findNodeById(change.nodeId);
            for (NodeChange::KnobChange& knob : change.knobChanges) {
                const KnobIPtr live = node ? node->getKnobByName(knob.name) : KnobIPtr();
                const std::string label = live ? live->getLabel() : std::string();
                if (!label.empty()) {
                    knob.label = label;
                }
            }
        }
        summary.other = std::make_shared<const Serialization::ProjectSerialization>(std::move(before));
        summary.source = summary.other;
        summary.live = std::make_shared<const Serialization::ProjectSerialization>(std::move(after));
        summary.exactPlacement = exactPlacement;

        return summary;
    }

    ChangeSummary
    compareSnapshots(const ProjectPtr& project,
                     const Serialization::ProjectSerialization& other,
                     bool exactPlacement)
    {
        Serialization::ProjectSerialization live;
        project->toSerialization(&live);

        return compareStates(project, live, other, exactPlacement);
    }
} // anon namespace

ChangeSummary
compare(const ProjectPtr& project,
        const Serialization::ProjectSerialization& other)
{
    assert(QThread::currentThread() == qApp->thread());

    return compareSnapshots(project, other, false);
}

namespace {
    void
    collectNodeIds(const std::list<Serialization::NodeSerializationPtr>& nodes,
                   std::set<std::string>* ids)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (node) {
                ids->insert(node->id);
                collectNodeIds(node->children, ids);
            }
        }
    }

    void
    countMatches(const std::list<Serialization::NodeSerializationPtr>& nodes,
                 const std::set<std::string>& otherIds,
                 int* byId,
                 std::map<std::string, int>* byOrigin)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            if (!node) {
                continue;
            }
            if (otherIds.count(node->id)) {
                ++*byId;
            }
            if (node->origin.isSet() && otherIds.count(node->origin.nodeId)) {
                ++(*byOrigin)[node->origin.templateKey];
            }
            countMatches(node->children, otherIds, byId, byOrigin);
        }
    }

    // An import's nodes get fresh IDs, so a version of the template file shares none with them;
    // they name the file's nodes through their origins instead.
    std::string
    templateVersionKey(const Serialization::ProjectSerialization& mine,
                       const Serialization::ProjectSerialization& other,
                       const std::list<Serialization::TemplateImportSerialization>& imports)
    {
        std::set<std::string> otherIds;
        collectNodeIds(other.nodes.nodes, &otherIds);
        int byId = 0;
        std::map<std::string, int> byOrigin;
        countMatches(mine.nodes.nodes, otherIds, &byId, &byOrigin);
        std::string best;
        int bestCount = byId;
        for (const Serialization::TemplateImportSerialization& entry : imports) {
            std::map<std::string, int>::const_iterator found = byOrigin.find(entry.key);
            if ((found != byOrigin.end()) && (found->second > bestCount)) {
                best = entry.key;
                bestCount = found->second;
            }
        }

        return best;
    }

    // The nodes of version the plan matches with live nodes take those nodes' IDs; the rest are
    // listed as removed. Only removed nodes and the live nodes in the plan's scope are listed.
    ChangeSummary
    compareWithTemplateVersion(const ProjectPtr& project,
                               const Serialization::ProjectSerialization& mine,
                               const std::shared_ptr<const Serialization::ProjectSerialization>& source,
                               const std::string& templateKey)
    {
        const Serialization::ProjectSerialization& version = *source;
        const Serialization::MergePlan plan = Serialization::planMerge(version, mine, version, templateKey);
        Serialization::ProjectSerialization other = Serialization::editableState(version);
        // A published file's template node never matches the live one, which has an ID of its
        // own, so it would be listed and drawn as a ghost of a node the artist deleted.
        Serialization::eraseTemplateNodes(&other.nodes.nodes);

        // Members the version lacks, such as nodes a later version added, are in scope through the import's own base.
        std::set<std::string> scope = plan.scope;
        for (const Serialization::TemplateImportSerialization& entry : project->getTemplateImports()) {
            if (entry.key != templateKey) {
                continue;
            }
            if (entry.base) {
                const Serialization::MergePlan own = Serialization::planMerge(*entry.base, mine, *entry.base, templateKey);
                scope.insert(own.scope.begin(), own.scope.end());
            }
            applyImportRenames(entry, &other.nodes.nodes);
            applyRoomMade(entry.pushed, entry.grown, &other.nodes.nodes);
            break;
        }
        remapNodeIds(other.nodes.nodes, plan.baseToMine);

        ChangeSummary all = compare(project, other);
        ChangeSummary summary;
        summary.other = all.other;
        summary.live = all.live;
        summary.source = source;
        summary.scope = std::make_shared<const std::set<std::string>>(scope);
        summary.templateKey = templateKey;
        for (NodeChange& change : all.nodes) {
            if ((change.kind == NodeChange::eRemoved) || (scope.find(change.nodeId) != scope.end())) {
                summary.nodes.push_back(std::move(change));
            }
        }

        return summary;
    }
} // anon namespace

namespace {
    // Whether the artist restored the node of keptOther with that ID, which a kept deletion names:
    // restoreOperations() gives it a fresh ID with that ID as its origin, as it does its children.
    // The live IDs of the node and its children are added to restored. The update merges such a
    // node as the import's own again, so it is neither kept deleted nor removed by the update.
    bool
    restoredFromKept(const ProjectPtr& project,
                     const ChangeSummary& summary,
                     const std::string& nodeId,
                     std::set<std::string>* restored)
    {
        const Serialization::NodeSerialization* node = summary.keptNode(nodeId);
        if (!node || !project->findActiveNodeWithOrigin(summary.keptTemplateKey, nodeId)) {
            return false;
        }
        std::vector<const Serialization::NodeSerialization*> below(1, node);
        while (!below.empty()) {
            const Serialization::NodeSerialization* next = below.back();
            below.pop_back();
            if (!next->id.empty()) {
                if (const NodePtr live = project->findActiveNodeWithOrigin(summary.keptTemplateKey, next->id)) {
                    restored->insert(live->getNodeId());
                }
            }
            for (const Serialization::NodeSerializationPtr& child : next->children) {
                if (child) {
                    below.push_back(child.get());
                }
            }
        }

        return true;
    }
} // anon namespace

ChangeSummary
recompare(const ProjectPtr& project,
          const ChangeSummary& previous)
{
    if (!previous.source) {
        return ChangeSummary();
    }
    if (!previous.templateKey.empty()) {
        Serialization::ProjectSerialization mine;
        project->toSerialization(&mine);

        return compareWithTemplateVersion(project, mine, previous.source, previous.templateKey);
    }
    ChangeSummary summary = compareSnapshots(project, *previous.source, previous.exactPlacement);
    summary.other = previous.other;
    summary.source = previous.source;
    summary.keptOther = previous.keptOther;
    summary.keptTemplateKey = previous.keptTemplateKey;
    summary.keptFound = previous.keptFound;
    std::set<std::string> restored;
    for (const NodeChange& change : previous.keptFound ? *previous.keptFound : previous.kept) {
        const bool live = static_cast<bool>(project->findNodeById(change.nodeId));
        if ((change.kind == NodeChange::eRemoved) && !live && restoredFromKept(project, previous, change.nodeId, &restored)) {
            continue;
        }
        if (live == (change.kind != NodeChange::eRemoved)) {
            summary.kept.push_back(change);
        }
    }
    if (!restored.empty()) {
        summary.nodes.erase(std::remove_if(summary.nodes.begin(), summary.nodes.end(), [&](const NodeChange& change) {
                                return (change.kind == NodeChange::eAdded) && restored.count(change.nodeId);
                            }),
                            summary.nodes.end());
    }
    if (previous.viewersLeftOut) {
        leaveViewersOut(&summary);
    }

    return summary;
}

void
leaveViewersOut(ChangeSummary* summary)
{
    summary->viewersLeftOut = true;
    summary->nodes.erase(std::remove_if(summary->nodes.begin(), summary->nodes.end(), [](const NodeChange& change) {
                             return change.pluginID == PLUGINID_NATRON_VIEWER;
                         }),
                         summary->nodes.end());
}

bool
compareWithFile(const ProjectPtr& project,
                const QString& path,
                ChangeSummary* summary,
                QString* error)
{
    assert(QThread::currentThread() == qApp->thread());
    Serialization::ProjectSerialization other;
    if (!readSnapshot(path, &other, error)) {
        return false;
    }
    Serialization::ProjectSerialization mine;
    project->toSerialization(&mine);
    const std::string templateKey = templateVersionKey(mine, other, project->getTemplateImports());
    if (templateKey.empty()) {
        *summary = compare(project, other);
    } else {
        other.templates.clear();
        *summary = compareWithTemplateVersion(project, mine, std::make_shared<const Serialization::ProjectSerialization>(std::move(other)), templateKey);
    }

    return true;
}

bool
compareWithTemplateBase(const ProjectPtr& project,
                        const std::string& templateKey,
                        ChangeSummary* summary,
                        QString* error)
{
    assert(QThread::currentThread() == qApp->thread());
    const std::list<Serialization::TemplateImportSerialization> imports = project->getTemplateImports();
    const Serialization::TemplateImportSerialization* found = nullptr;
    for (const Serialization::TemplateImportSerialization& entry : imports) {
        if (entry.key == templateKey) {
            found = &entry;
            break;
        }
    }
    if (!found || !found->base) {
        if (error) {
            *error = QCoreApplication::translate("ProjectMerge", "The project has no stored base for the template import %1").arg(QString::fromStdString(templateKey));
        }

        return false;
    }

    Serialization::ProjectSerialization mine;
    project->toSerialization(&mine);
    *summary = compareWithTemplateVersion(project, mine, std::make_shared<const Serialization::ProjectSerialization>(*found->base), templateKey);

    return true;
}

QString
conflictLabel(const Serialization::MergeConflict& conflict)
{
    const QString knob = QString::fromStdString(conflict.knob);
    const QString item = QString::fromStdString(conflict.item);
    switch (conflict.kind) {
    case Serialization::MergeConflictKind::eValue:
        if (conflict.dimension == Serialization::kMergeConflictAllDimensions) {
            return QCoreApplication::translate("ProjectMerge", "%1, all dimensions").arg(knob);
        }
        if (conflict.dimension < 0) {
            return knob;
        }

        return QCoreApplication::translate("ProjectMerge", "%1, dimension %2").arg(knob).arg(conflict.dimension);
    case Serialization::MergeConflictKind::eInput:
        return QCoreApplication::translate("ProjectMerge", "Input %1 connected differently").arg(QString::fromStdString(conflict.input));
    case Serialization::MergeConflictKind::eSpliceChoice:
        return QCoreApplication::translate("ProjectMerge", "Input %1 rewired since the restored node was removed").arg(QString::fromStdString(conflict.input));
    case Serialization::MergeConflictKind::eStructuralInsert:
        return QCoreApplication::translate("ProjectMerge", "Nodes inserted on the same link on both sides");
    case Serialization::MergeConflictKind::eDeleteModify: {
        const QString who = (conflict.side == Serialization::MergeSide::eMine) ? QCoreApplication::translate("ProjectMerge", "this project") : QCoreApplication::translate("ProjectMerge", "the template");
        if (!knob.isEmpty()) {
            return QCoreApplication::translate("ProjectMerge", "%1 deleted in %2 and changed in the other").arg(knob, who);
        }
        if (!item.isEmpty()) {
            return QCoreApplication::translate("ProjectMerge", "%1 deleted in %2 and changed in the other").arg(item, who);
        }

        return QCoreApplication::translate("ProjectMerge", "Node deleted in %1 and changed in the other").arg(who);
    }
    case Serialization::MergeConflictKind::eReparent:
        return QCoreApplication::translate("ProjectMerge", "Moved into different groups on both sides");
    case Serialization::MergeConflictKind::eAdopted:
        return QCoreApplication::translate("ProjectMerge", "Matched to the template node by structure");
    case Serialization::MergeConflictKind::eRotoShape:
        return item.isEmpty() ? QCoreApplication::translate("ProjectMerge", "Spline warp changed on both sides")
                              : QCoreApplication::translate("ProjectMerge", "Shape %1 changed on both sides").arg(item);
    }

    return QString();
}

std::vector<ConflictChoice>
availableChoices(const ProjectPtr& project,
                 const Serialization::MergeConflict& conflict)
{
    std::vector<ConflictChoice> choices;
    for (const Serialization::MergeConflictChoice& offered : offeredChoices(project, conflict)) {
        ConflictChoice choice;
        choice.side = conflictSide(offered.side);
        choice.option = offered.option;
        if (!offered.option.empty()) {
            choice.label = QString::fromStdString(offered.label);
        } else if (conflict.kind == Serialization::MergeConflictKind::eSpliceChoice) {
            choice.label = (choice.side == ConflictSide::eMine) ? QCoreApplication::translate("ProjectMerge", "Keep My Wiring") : QCoreApplication::translate("ProjectMerge", "Splice In");
        } else if (choice.side == ConflictSide::eMine) {
            choice.label = QCoreApplication::translate("ProjectMerge", "Mine");
        } else if (choice.side == ConflictSide::eTheirs) {
            choice.label = QCoreApplication::translate("ProjectMerge", "Theirs");
        } else {
            choice.label = QCoreApplication::translate("ProjectMerge", "Base");
        }
        choices.push_back(std::move(choice));
    }

    return choices;
}

std::string
choiceName(const ConflictChoice& choice)
{
    if (!choice.option.empty()) {
        return choice.option;
    }
    switch (choice.side) {
    case ConflictSide::eMine:
        return "mine";
    case ConflictSide::eTheirs:
        return "theirs";
    case ConflictSide::eBase:
        break;
    }

    return "base";
}

bool
findChoice(const ProjectPtr& project,
           const Serialization::MergeConflict& conflict,
           const std::string& name,
           ConflictChoice* choice)
{
    for (const ConflictChoice& offered : availableChoices(project, conflict)) {
        if (choiceName(offered) == name) {
            *choice = offered;

            return true;
        }
    }

    return false;
}

bool
canChooseSide(const ProjectPtr& project,
              const Serialization::MergeConflict& conflict,
              ConflictSide side)
{
    const std::vector<Serialization::MergeConflictChoice> offered = offeredChoices(project, conflict);

    return std::any_of(offered.begin(), offered.end(), [side](const Serialization::MergeConflictChoice& choice) {
        return choice.option.empty() && (conflictSide(choice.side) == side);
    });
}

bool
sideOperations(const ProjectPtr& project,
               const Serialization::MergeConflict& conflict,
               ConflictSide side,
               std::vector<Serialization::GraphOp>* ops,
               QString* error)
{
    assert(QThread::currentThread() == qApp->thread());
    ops->clear();
    if (!canChooseSide(project, conflict, side)) {
        return failWith(error, QCoreApplication::translate("ProjectMerge", "This side of the conflict cannot be put back: the merge's choice can only be accepted"));
    }

    const SnapshotEdit edit = [&conflict, side](Serialization::ProjectSerialization* snapshot, std::string* message) {
        return Serialization::applyConflictSide(conflict, resolutionSide(side), snapshot, message);
    };

    return stateOperations(project, conflict, valueOf(conflict, side), edit, ops, error);
}

bool
canChooseOption(const ProjectPtr& project,
                const Serialization::MergeConflict& conflict,
                const std::string& option)
{
    const std::vector<Serialization::MergeConflictChoice> offered = offeredChoices(project, conflict);

    return !option.empty() && std::any_of(offered.begin(), offered.end(), [&option](const Serialization::MergeConflictChoice& choice) {
        return choice.option == option;
    });
}

bool
optionOperations(const ProjectPtr& project,
                 const Serialization::MergeConflict& conflict,
                 const std::string& option,
                 std::vector<Serialization::GraphOp>* ops,
                 QString* error)
{
    assert(QThread::currentThread() == qApp->thread());
    ops->clear();
    if (!canChooseOption(project, conflict, option)) {
        return failWith(error, QCoreApplication::translate("ProjectMerge", "This conflict has no choice %1 that can be applied").arg(QString::fromStdString(option)));
    }

    const SnapshotEdit edit = [&conflict, &option](Serialization::ProjectSerialization* snapshot, std::string* message) {
        return Serialization::applyConflictOption(conflict, option, snapshot, message);
    };

    return stateOperations(project, conflict, Serialization::conflictOption(conflict, option)->state, edit, ops, error);
}

namespace {
    typedef std::list<Serialization::NodeSerializationPtr> NodeList;

    struct EditableNode {
        Serialization::NodeSerializationPtr node;
        NodeList* siblings = nullptr;
    };

    bool
    findEditable(NodeList* nodes,
                 const std::string& id,
                 EditableNode* found)
    {
        for (const Serialization::NodeSerializationPtr& node : *nodes) {
            if (!node) {
                continue;
            }
            if (node->id == id) {
                found->node = node;
                found->siblings = nodes;

                return true;
            }
            if (findEditable(&node->children, id, found)) {
                return true;
            }
        }

        return false;
    }

    // The list holding the nodes of group parentId: the top level, or the group's children.
    NodeList*
    nodesOfGroup(Serialization::ProjectSerialization* snapshot,
                 const std::string& parentId)
    {
        if (parentId.empty()) {
            return &snapshot->nodes.nodes;
        }
        EditableNode group;

        return findEditable(&snapshot->nodes.nodes, parentId, &group) ? &group.node->children : nullptr;
    }

    Serialization::NodeSerializationPtr
    copyNode(const Serialization::NodeSerialization& node)
    {
        Serialization::NodeSerializationPtr copy = std::make_shared<Serialization::NodeSerialization>(node);
        for (Serialization::NodeSerializationPtr& child : copy->children) {
            if (child) {
                child = copyNode(*child);
            }
        }

        return copy;
    }

    // A node restored from a template version belongs to the import again, as an imported node
    // does: its ID in the version becomes its origin and it takes a fresh ID, so the same version
    // node can be restored into every import of the template. Returns the fresh ID.
    std::string
    giveTemplateOrigin(Serialization::NodeSerialization* node,
                       const std::string& templateKey)
    {
        node->origin = Serialization::NodeOriginSerialization();
        if (!node->id.empty()) {
            node->origin.templateKey = templateKey;
            node->origin.nodeId = node->id;
        }
        node->id = ProjectTemplateDetail::newId();
        node->cacheID.clear();
        for (const Serialization::NodeSerializationPtr& child : node->children) {
            if (child) {
                giveTemplateOrigin(child.get(), templateKey);
            }
        }

        return node->id;
    }

    // The group's script names from the top level down, joined by '.', as node references name it.
    std::string
    qualifiedGroupName(const FlatNodes& nodes,
                       const std::string& groupId)
    {
        std::string name;
        for (std::string id = groupId; !id.empty();) {
            FlatNodes::const_iterator found = nodes.find(id);
            if (found == nodes.end()) {
                break;
            }
            name = name.empty() ? found->second.node->scriptName : (found->second.node->scriptName + "." + name);
            id = found->second.parentId;
        }

        return name;
    }

    std::string
    freshScriptName(const std::string& name,
                    const std::set<std::string>& taken)
    {
        if (!taken.count(name)) {
            return name;
        }
        std::string stem = name;
        while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back()))) {
            stem.pop_back();
        }
        if (stem.empty()) {
            stem = name + "_";
        }
        for (int index = 1;; ++index) {
            const std::string candidate = stem + std::to_string(index);
            if (!taken.count(candidate)) {
                return candidate;
            }
        }
    }

    // The live nodes that id read from in the other snapshot, looking through the sources that are
    // not live: where deleting id and the nodes between left its readers connected.
    std::set<std::string>
    liveUpstream(const FlatNodes& other,
                 const FlatNodes& live,
                 const std::string& id)
    {
        std::set<std::string> found;
        std::set<std::string> visited;
        std::deque<std::string> pending(1, id);
        visited.insert(id);
        while (!pending.empty()) {
            const FlatNode& node = other.at(pending.front());
            pending.pop_front();
            for (const std::pair<const std::string, std::string>& input : node.node->inputs) {
                const std::string source = idOfScriptName(other, node.parentId, input.second);
                if (source.empty() || !visited.insert(source).second) {
                    continue;
                }
                if (live.count(source)) {
                    found.insert(source);
                } else {
                    pending.push_back(source);
                }
            }
        }

        return found;
    }

    // The live node of group parentId with that ID, or null.
    const Serialization::NodeSerialization*
    liveSibling(const FlatNodes& live,
                const std::string& parentId,
                const std::string& id)
    {
        FlatNodes::const_iterator found = id.empty() ? live.end() : live.find(id);

        return ((found != live.end()) && (found->second.parentId == parentId)) ? found->second.node : nullptr;
    }

    Serialization::ProjectSerialization
    liveEditableState(const ProjectPtr& project)
    {
        Serialization::ProjectSerialization live;
        project->toSerialization(&live);

        return Serialization::editableState(live);
    }

    bool
    isKind(const ChangeSummary& summary,
           const std::string& nodeId,
           NodeChange::Kind kind)
    {
        const NodeChange* change = summary.find(nodeId);

        return change && (change->kind == kind);
    }

    Serialization::SetKnobOp
    knobOperation(const ProjectPtr& project,
                  const std::string& nodeId,
                  const NodeChange::KnobChange& change)
    {
        Serialization::SetKnobOp set;
        set.nodeId = nodeId;
        set.knobName = change.name;
        if (change.before) {
            // A knob saved in a file holds values typed only by their YAML form until the live
            // knob types them.
            const NodePtr node = project->findNodeById(nodeId);
            const KnobIPtr knob = node ? node->getKnobByName(change.name) : KnobIPtr();
            set.value = knob ? completeKnobSerializationForKnob(*knob, *change.before) : *change.before;
        }

        return set;
    }
} // anon namespace

bool
restoreOperations(const ProjectPtr& project,
                  const ChangeSummary& summary,
                  const std::vector<std::string>& nodeIds,
                  SpliceMode mode,
                  std::vector<Serialization::GraphOp>* ops,
                  std::vector<PendingSplice>* pending,
                  QString* error)
{
    assert(QThread::currentThread() == qApp->thread());
    ops->clear();
    pending->clear();
    bool fromKept = static_cast<bool>(summary.keptOther) && !nodeIds.empty();
    for (const std::string& id : nodeIds) {
        const NodeChange* kept = summary.findKept(id);
        if (summary.find(id) || !kept || (kept->kind != NodeChange::eRemoved)) {
            fromKept = false;
        }
    }
    const std::shared_ptr<const Serialization::ProjectSerialization> source = fromKept ? summary.keptOther : summary.other;
    const std::string& templateKey = fromKept ? summary.keptTemplateKey : summary.templateKey;
    const auto changeFor = [&](const std::string& id) {
        return fromKept ? summary.findKept(id) : summary.find(id);
    };
    if (!source) {
        return failWith(error, QCoreApplication::translate("ProjectMerge", "The comparison holds no other version to restore from"));
    }
    const Serialization::ProjectSerialization before = liveEditableState(project);
    Serialization::ProjectSerialization after = Serialization::editableState(before);
    FlatNodes other;
    FlatNodes live;
    std::vector<std::string> otherOrder;
    std::vector<std::string> liveOrder;
    flatten(source->nodes.nodes, std::string(), &other, &otherOrder);
    flatten(after.nodes.nodes, std::string(), &live, &liveOrder);

    const std::set<std::string> wanted(nodeIds.begin(), nodeIds.end());
    const auto inWanted = [&](const std::string& id) {
        return wanted.count(id) && other.count(id) && !live.count(id);
    };
    std::vector<std::string> roots;
    std::set<std::string> restored;
    for (const std::string& id : otherOrder) {
        if (!inWanted(id)) {
            continue;
        }
        bool insideRestored = false;
        for (std::string parent = other.at(id).parentId; !parent.empty(); parent = other.count(parent) ? other.at(parent).parentId : std::string()) {
            if (inWanted(parent)) {
                insideRestored = true;
                break;
            }
        }
        if (insideRestored) {
            continue;
        }
        const std::string& parentId = other.at(id).parentId;
        if (!parentId.empty() && !live.count(parentId)) {
            return failWith(error, QCoreApplication::translate("ProjectMerge", "%1 cannot be restored without the group it is in").arg(QString::fromStdString(other.at(id).node->scriptName)));
        }
        std::vector<const Serialization::NodeSerialization*> below(1, other.at(id).node);
        while (!below.empty()) {
            const Serialization::NodeSerialization* node = below.back();
            below.pop_back();
            if (templateKey.empty() && !node->id.empty() && live.count(node->id)) {
                return failWith(error, QCoreApplication::translate("ProjectMerge", "%1 cannot be restored: %2 is already in the project").arg(QString::fromStdString(other.at(id).node->scriptName)).arg(QString::fromStdString(node->scriptName)));
            }
            if (!node->id.empty()) {
                restored.insert(node->id);
            }
            for (const Serialization::NodeSerializationPtr& child : node->children) {
                if (child) {
                    below.push_back(child.get());
                }
            }
        }
        roots.push_back(id);
    }

    // Names are given in two passes so a fresh name never takes the name another restored node
    // keeps.
    std::map<std::string, std::set<std::string>> taken;
    for (const std::pair<const std::string, FlatNode>& entry : live) {
        taken[entry.second.parentId].insert(entry.second.node->scriptName);
    }
    std::map<std::string, std::string> names;
    for (const std::string& id : roots) {
        const FlatNode& node = other.at(id);
        if (taken[node.parentId].insert(node.node->scriptName).second) {
            names[id] = node.node->scriptName;
        }
    }
    Serialization::ScopedNodeRenames renames;
    for (const std::string& id : roots) {
        const FlatNode& node = other.at(id);
        if (names.count(id)) {
            continue;
        }
        const std::string fresh = freshScriptName(node.node->scriptName, taken[node.parentId]);
        taken[node.parentId].insert(fresh);
        names[id] = fresh;
        renames[qualifiedGroupName(other, node.parentId)][node.node->scriptName] = fresh;
    }

    const auto nameOfSource = [&](const std::string& parentId, const std::string& sourceName) -> std::string {
        const std::string sourceId = idOfScriptName(other, parentId, sourceName);
        if (sourceId.empty()) {
            return std::string();
        }
        std::map<std::string, std::string>::const_iterator restoredName = names.find(sourceId);
        if (restoredName != names.end()) {
            return restoredName->second;
        }
        const Serialization::NodeSerialization* source = liveSibling(live, parentId, sourceId);

        return source ? source->scriptName : std::string();
    };

    // The live ID each restored node takes, by its ID in other, where it differs.
    std::map<std::string, std::string> liveIds;
    for (const std::string& id : roots) {
        const FlatNode& node = other.at(id);
        Serialization::NodeSerializationPtr copy = copyNode(*node.node);
        if (!renames.empty()) {
            Serialization::renameNodeReferencesRecursive(copy.get(), renames, qualifiedGroupName(other, node.parentId));
        }
        copy->scriptName = names.at(id);
        if (!templateKey.empty()) {
            liveIds[id] = giveTemplateOrigin(copy.get(), templateKey);
        }
        copy->inputs.clear();
        for (const std::pair<const std::string, std::string>& input : node.node->inputs) {
            const std::string source = nameOfSource(node.parentId, input.second);
            if (!source.empty()) {
                copy->inputs[input.first] = source;
            }
        }
        if (const NodeChange* change = changeFor(id)) {
            copy->layout.hasPosition = true;
            copy->layout.x = change->placedX;
            copy->layout.y = change->placedY;
        }
        NodeList* siblings = nodesOfGroup(&after, node.parentId);
        if (!siblings) {
            return failWith(error, QCoreApplication::translate("ProjectMerge", "%1 cannot be restored without the group it is in").arg(QString::fromStdString(node.node->scriptName)));
        }
        siblings->push_back(copy);
    }

    for (const std::string& id : roots) {
        const FlatNode& node = other.at(id);
        const std::set<std::string> upstream = liveUpstream(other, live, id);
        for (const std::pair<const std::string, FlatNode>& entry : other) {
            if ((entry.second.parentId != node.parentId) || restored.count(entry.first)) {
                continue;
            }
            for (const std::pair<const std::string, std::string>& input : entry.second.node->inputs) {
                if (input.second != node.node->scriptName) {
                    continue;
                }
                EditableNode reader;
                if (!liveSibling(live, node.parentId, entry.first) || !findEditable(&after.nodes.nodes, entry.first, &reader)) {
                    continue;
                }
                std::map<std::string, std::string>::const_iterator current = reader.node->inputs.find(input.first);
                const std::string sourceName = (current == reader.node->inputs.end()) ? std::string() : current->second;
                const std::string sourceId = sourceName.empty() ? std::string() : idOfScriptName(live, node.parentId, sourceName);
                const bool rewired = !sourceName.empty() && !upstream.count(sourceId);
                if (!rewired || (mode == SpliceMode::eEverywhere)) {
                    reader.node->inputs[input.first] = names.at(id);
                } else if (mode == SpliceMode::eAsk) {
                    const std::map<std::string, std::string>::const_iterator liveId = liveIds.find(id);
                    pending->push_back(PendingSplice { entry.first, input.first, (liveId == liveIds.end()) ? id : liveId->second, sourceId });
                }
            }
        }
    }

    *ops = Serialization::diffSnapshots(before, after);

    return true;
}

std::vector<Serialization::GraphOp>
revertOperations(const ProjectPtr& project,
                 const ChangeSummary& summary,
                 const std::vector<std::string>& nodeIds)
{
    assert(QThread::currentThread() == qApp->thread());
    std::vector<Serialization::GraphOp> ops;
    if (!summary.other && !summary.keptOther) {
        return ops;
    }
    const Serialization::ProjectSerialization before = liveEditableState(project);
    Serialization::ProjectSerialization after = Serialization::editableState(before);
    FlatNodes other;
    FlatNodes kept;
    FlatNodes live;
    std::vector<std::string> order;
    if (summary.other) {
        flatten(summary.other->nodes.nodes, std::string(), &other, &order);
    }
    if (summary.keptOther) {
        flatten(summary.keptOther->nodes.nodes, std::string(), &kept, &order);
    }
    flatten(after.nodes.nodes, std::string(), &live, &order);
    for (const std::string& id : nodeIds) {
        const NodeChange* change = summary.find(id);
        const FlatNodes* versions = &other;
        if (!change || (change->kind != NodeChange::eChanged)) {
            change = summary.findKept(id);
            versions = &kept;
        }
        EditableNode node;
        if (!change || (change->kind != NodeChange::eChanged) || !versions->count(id) || !live.count(id) || !findEditable(&after.nodes.nodes, id, &node)) {
            continue;
        }
        for (const NodeChange::KnobChange& knob : change->knobChanges) {
            ops.push_back(knobOperation(project, id, knob));
        }
        const FlatNode& was = versions->at(id);
        const std::string& parentId = live.at(id).parentId;
        for (const std::string& label : change->inputs) {
            const Serialization::NodeSerialization* source = liveSibling(live, parentId, idOfScriptName(*versions, was.parentId, inputNamed(*was.node, label)));
            if (source) {
                node.node->inputs[label] = source->scriptName;
            } else {
                node.node->inputs.erase(label);
            }
        }
        if (change->renamed && node.siblings && (node.node->scriptName != was.node->scriptName)) {
            bool taken = false;
            for (const Serialization::NodeSerializationPtr& sibling : *node.siblings) {
                taken = taken || (sibling && (sibling != node.node) && (sibling->scriptName == was.node->scriptName));
            }
            if (!taken) {
                // Inputs name their source by script name, so readers would lose the renamed node.
                for (const Serialization::NodeSerializationPtr& sibling : *node.siblings) {
                    if (!sibling) {
                        continue;
                    }
                    for (std::pair<const std::string, std::string>& input : sibling->inputs) {
                        if (input.second == node.node->scriptName) {
                            input.second = was.node->scriptName;
                        }
                    }
                }
                node.node->scriptName = was.node->scriptName;
            }
        }
        if (change->appearance) {
            const Serialization::NodeLayoutSerialization& layout = was.node->layout;
            node.node->layout.hasSize = layout.hasSize;
            node.node->layout.width = layout.width;
            node.node->layout.height = layout.height;
            node.node->layout.hasColor = layout.hasColor;
            node.node->layout.colorR = layout.colorR;
            node.node->layout.colorG = layout.colorG;
            node.node->layout.colorB = layout.colorB;
            node.node->layout.hasOverlayColor = layout.hasOverlayColor;
            node.node->layout.overlayR = layout.overlayR;
            node.node->layout.overlayG = layout.overlayG;
            node.node->layout.overlayB = layout.overlayB;
            node.node->layout.knobHeights = layout.knobHeights;
        }
        if (change->userKnobs) {
            node.node->userPages = was.node->userPages;
            node.node->pagesOrder = was.node->pagesOrder;
        }
        if (change->roto) {
            node.node->hasRotoContext = was.node->hasRotoContext;
            node.node->rotoContext = was.node->rotoContext;
        }
        if (change->tracker) {
            node.node->hasTrackerContext = was.node->hasTrackerContext;
            node.node->trackerContext = was.node->trackerContext;
        }
    }
    for (Serialization::GraphOp& op : Serialization::diffSnapshots(before, after)) {
        ops.push_back(std::move(op));
    }

    return ops;
}

bool
takeKnobOperations(const ProjectPtr& project,
                   const ChangeSummary& summary,
                   const std::string& nodeId,
                   const std::string& knobName,
                   std::vector<Serialization::GraphOp>* ops)
{
    ops->clear();
    const NodeChange* change = summary.find(nodeId);
    if (!change || (change->kind != NodeChange::eChanged)) {
        return false;
    }
    for (const NodeChange::KnobChange& knob : change->knobChanges) {
        if (knob.name == knobName) {
            ops->push_back(knobOperation(project, nodeId, knob));

            return true;
        }
    }

    return false;
}

std::vector<Serialization::GraphOp>
removeAddedOperations(const ProjectPtr& project,
                      const ChangeSummary& summary,
                      const std::vector<std::string>& nodeIds)
{
    assert(QThread::currentThread() == qApp->thread());
    const Serialization::ProjectSerialization before = liveEditableState(project);
    Serialization::ProjectSerialization after = Serialization::editableState(before);
    for (const std::string& id : nodeIds) {
        EditableNode node;
        if (!isKind(summary, id, NodeChange::eAdded) || !findEditable(&after.nodes.nodes, id, &node)) {
            continue;
        }
        // The readers are bridged as deleting the node in the graph bridges them.
        std::string bridge;
        const NodePtr liveNode = project->findNodeById(id);
        const int bridged = liveNode ? liveNode->getInputReconnectedOnDelete() : -1;
        if (bridged != -1) {
            const std::map<std::string, std::string>::const_iterator source = node.node->inputs.find(liveNode->getInputLabel(bridged));
            if (source != node.node->inputs.end()) {
                bridge = source->second;
            }
        }
        node.siblings->remove(node.node);
        for (const Serialization::NodeSerializationPtr& reader : *node.siblings) {
            if (!reader) {
                continue;
            }
            for (std::map<std::string, std::string>::iterator input = reader->inputs.begin(); input != reader->inputs.end();) {
                if (input->second != node.node->scriptName) {
                    ++input;
                } else if (bridge.empty() || (reader->pluginID == PLUGINID_NATRON_LINK) || (reader->pluginID == PLUGINID_NATRON_LOCALLINK)) {
                    input = reader->inputs.erase(input);
                } else {
                    input->second = bridge;
                    ++input;
                }
            }
        }
    }

    return Serialization::diffSnapshots(before, after);
}

Serialization::MergeConflict
spliceChoice(const PendingSplice& splice)
{
    Serialization::MergeConflict conflict;
    conflict.kind = Serialization::MergeConflictKind::eSpliceChoice;
    conflict.nodeId = splice.readerId;
    conflict.input = splice.input;
    conflict.mine.connections.push_back(Serialization::MergeConflictConnection { splice.readerId, splice.input, splice.sourceId });
    conflict.theirs.connections.push_back(Serialization::MergeConflictConnection { splice.readerId, splice.input, splice.restoredId });

    return conflict;
}

void
addSpliceChoices(const ProjectPtr& project,
                 const std::vector<PendingSplice>& pending)
{
    if (pending.empty()) {
        return;
    }
    std::vector<Serialization::MergeConflict> conflicts = project->getMergeConflicts();
    for (const PendingSplice& splice : pending) {
        conflicts.erase(std::remove_if(conflicts.begin(), conflicts.end(), [&splice](const Serialization::MergeConflict& conflict) {
                            return (conflict.kind == Serialization::MergeConflictKind::eSpliceChoice) && (conflict.nodeId == splice.readerId) && (conflict.input == splice.input);
                        }),
                        conflicts.end());
        conflicts.push_back(spliceChoice(splice));
    }
    project->setMergeConflicts(conflicts);
}

} // namespace ProjectMerge

NATRON_NAMESPACE_EXIT

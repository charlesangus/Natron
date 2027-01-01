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

#include "CurveNetKnobPaths.h"

#include <algorithm>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoItem.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kProjectPrefix = "app";
const char* const kWildcards = "*?";
const char* const kWhitespace = " \t\r\n";

std::vector<std::string>
splitPath(const std::string& path)
{
    std::vector<std::string> parts;
    std::size_t begin = 0;
    for (;;) {
        const std::size_t dot = path.find('.', begin);
        parts.push_back(path.substr(begin, (dot == std::string::npos) ? dot : dot - begin));
        if (dot == std::string::npos) {
            return parts;
        }
        begin = dot + 1;
    }
}

std::string
joinPath(const std::vector<std::string>& parts,
         std::size_t begin,
         std::size_t end)
{
    std::string path;
    for (std::size_t i = begin; i < end; ++i) {
        path += ((i == begin) ? "" : ".") + parts[i];
    }

    return path;
}

// The item of node that names reaches: a shape or layer of its curve context whose fully
// qualified name ends with names, or a track named by the single name.
std::shared_ptr<KnobItemOwner>
findItem(const Node& node,
         const std::vector<std::string>& names)
{
    if (names.empty()) {
        return std::shared_ptr<KnobItemOwner>();
    }
    if (const RotoCurveContextPtr context = node.getCurveContext()) {
        const RotoItemPtr item = context->getItemByName(names.back());
        if (item && item->isItemInNode()) {
            const std::vector<std::string> qualified = splitPath(item->getFullyQualifiedName());
            if ((qualified.size() >= names.size()) && std::equal(names.rbegin(), names.rend(), qualified.rbegin())) {
                // A base layer is never given a parent, so its knobs are bound only here.
                item->bindKnobsToItem();

                return item;
            }
        }
    }
    if (names.size() == 1) {
        if (const TrackerContextPtr context = node.getTrackerContext()) {
            if (const TrackMarkerPtr track = context->getMarkerByName(names.front())) {
                return track;
            }
        }
    }

    return std::shared_ptr<KnobItemOwner>();
}

KnobIPtr
itemKnobByName(const KnobItemOwner& item,
               const std::string& name)
{
    for (const KnobIPtr& knob : item.getItemKnobs()) {
        if (knob->getName() == name) {
            return knob;
        }
    }

    return KnobIPtr();
}

// The parameter name names: of node itself if item is null, else of item.
KnobIPtr
knobByName(const Node& node,
           const std::shared_ptr<KnobItemOwner>& item,
           const std::string& name)
{
    return item ? itemKnobByName(*item, name) : node.getKnobByName(name);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace CurveNetKnobPaths {
bool
hasWildcard(const std::string& text)
{
    return text.find_first_of(kWildcards) != std::string::npos;
}

bool
isNumber(KnobI* knob)
{
    if (dynamic_cast<KnobButton*>(knob) || dynamic_cast<KnobSeparator*>(knob) || dynamic_cast<KnobGroup*>(knob) || dynamic_cast<KnobPage*>(knob) || dynamic_cast<KnobParametric*>(knob)) {
        return false;
    }

    return dynamic_cast<KnobDoubleBase*>(knob) || dynamic_cast<KnobIntBase*>(knob) || dynamic_cast<KnobBoolBase*>(knob);
}

int
findDimension(const KnobI& knob,
              const std::string& name)
{
    for (int i = 0; i < knob.getDimension(); ++i) {
        if (knob.getDimensionName(i) == name) {
            return i;
        }
    }

    return -1;
}

bool
hasExpressionInChain(KnobIPtr knob)
{
    int dimension = 0;
    while (knob) {
        if (!knob->getExpression(dimension).empty()) {
            return true;
        }
        const std::pair<int, KnobIPtr> master = knob->getMaster(dimension);
        knob = master.second;
        dimension = master.first;
    }

    return false;
}

NodePtr
enclosingGroup(const Node& node)
{
    const NodeCollectionPtr collection = node.getGroup();
    const NodeGroup* const group = dynamic_cast<const NodeGroup*>(collection.get());

    return group ? group->getNode() : NodePtr();
}

NodePtr
enclosingNetwork(NodePtr node)
{
    NodePtr network;
    while (node) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (dynamic_cast<CurveNetwork*>(effect.get())) {
            network = node;
        }
        node = enclosingGroup(*node);
    }

    return network;
}

std::string
dimensionPath(const KnobI& knob,
              int dimension)
{
    std::string path;
    if (const std::shared_ptr<KnobItemOwner> item = KnobHelper::getItemOwner(&knob)) {
        if (const NodePtr node = item->getItemNode()) {
            path = node->getFullyQualifiedName() + "." + item->getItemPath() + ".";
        }
    } else if (EffectInstance* const effect = dynamic_cast<EffectInstance*>(knob.getHolder())) {
        if (const NodePtr node = effect->getNode()) {
            path = node->getFullyQualifiedName() + ".";
        }
    }
    path += knob.getName();
    if ((dimension >= 0) && (knob.getDimension() > 1)) {
        path += "." + knob.getDimensionName(dimension);
    }

    return path;
}

std::string
curveName(const KnobI& knob,
          int dimension)
{
    std::string name = knob.getName();
    if ((dimension >= 0) && (knob.getDimension() > 1)) {
        name += "_" + knob.getDimensionName(dimension);
    }

    return name;
}

std::vector<NodeCollectionPtr>
scopes(const NodePtr& reader,
       bool projectOnly)
{
    std::vector<NodeCollectionPtr> ret;
    if (!reader) {
        return ret;
    }
    if (projectOnly) {
        if (const AppInstancePtr app = reader->getApp()) {
            ret.push_back(app->getProject());
        }

        return ret;
    }
    NodeCollectionPtr collection = reader->getGroup();
    while (collection) {
        ret.push_back(collection);
        const NodeGroup* const group = dynamic_cast<const NodeGroup*>(collection.get());
        const NodePtr groupNode = group ? group->getNode() : NodePtr();
        collection = groupNode ? groupNode->getGroup() : NodeCollectionPtr();
    }

    return ret;
}

NodePtr
findNode(const NodePtr& reader,
         const std::string& nodePath,
         bool projectOnly)
{
    for (const NodeCollectionPtr& scope : scopes(reader, projectOnly)) {
        if (const NodePtr node = scope->getNodeByFullySpecifiedName(nodePath)) {
            return node;
        }
    }

    return NodePtr();
}

NodePtr
findNodeByPath(const NodePtr& reader,
               const std::string& text)
{
    std::vector<std::string> parts = splitPath(text);
    const bool projectOnly = (parts.size() > 1) && (parts.front() == kProjectPrefix);
    if (projectOnly) {
        parts.erase(parts.begin());
    }
    if (parts.empty() || (std::find(parts.begin(), parts.end(), std::string()) != parts.end())) {
        return NodePtr();
    }

    return findNode(reader, joinPath(parts, 0, parts.size()), projectOnly);
}

bool
reachNode(const NodePtr& reader,
          const NodePtr& node,
          std::string* nodePath,
          bool* projectOnly)
{
    if (findNode(reader, *nodePath, *projectOnly) == node) {
        return true;
    }

    // After a rename the same number of names still reaches the node, unless a nearer node has
    // them now. A node that stands in for another may be deeper in groups and need more.
    const std::vector<std::string> names = splitPath(node->getFullyQualifiedName());
    for (std::size_t depth = std::min(splitPath(*nodePath).size(), names.size()); depth <= names.size(); ++depth) {
        const std::string candidate = joinPath(names, names.size() - depth, names.size());
        if (findNode(reader, candidate, *projectOnly) == node) {
            *nodePath = candidate;

            return true;
        }
    }
    *nodePath = joinPath(names, 0, names.size());
    *projectOnly = true;

    return findNode(reader, *nodePath, *projectOnly) == node;
}

bool
isDeleted(NodePtr node)
{
    for (; node; node = enclosingGroup(*node)) {
        if (!node->isActivated() || node->isBeingDestroyed()) {
            return true;
        }
    }

    return false;
}

std::string
followNodeRename(const NodePtr& reader,
                 const std::string& text,
                 const NodePtr& node)
{
    if (!node || !node->isActivated()) {
        return text;
    }
    std::vector<std::string> parts = splitPath(text);
    bool projectOnly = (parts.size() > 1) && (parts.front() == kProjectPrefix);
    if (projectOnly) {
        parts.erase(parts.begin());
    }
    std::string nodePath = joinPath(parts, 0, parts.size());
    if (!reachNode(reader, node, &nodePath, &projectOnly)) {
        return text;
    }

    return (projectOnly ? std::string(kProjectPrefix) + "." : std::string()) + nodePath;
}

namespace {
    NodePtr
    findParameterNode(const NodePtr& reader,
                      const std::string& text)
    {
        std::vector<std::string> parts = splitPath(text);
        const bool projectOnly = (parts.size() > 1) && (parts.front() == kProjectPrefix);
        if (projectOnly) {
            parts.erase(parts.begin());
        }
        if ((parts.size() < 2) || (std::find(parts.begin(), parts.end(), std::string()) != parts.end())) {
            return NodePtr();
        }
        for (const NodeCollectionPtr& scope : scopes(reader, projectOnly)) {
            for (std::size_t knobAt = parts.size() - 1; (knobAt > 0) && (knobAt + 2 >= parts.size()); --knobAt) {
                // The parts between the node and the parameter name an item, as locate() reads them.
                for (std::size_t itemAt = knobAt; itemAt > 0; --itemAt) {
                    const std::string nodePath = joinPath(parts, 0, itemAt);
                    if (hasWildcard(nodePath)) {
                        continue;
                    }
                    if (const NodePtr node = scope->getNodeByFullySpecifiedName(nodePath)) {
                        return node;
                    }
                }
            }
        }

        return NodePtr();
    }

    std::string
    retargetPasted(const NodePtr& reader,
                   const std::string& text,
                   bool parameterPath,
                   const std::map<std::string, std::string>& oldNewScriptNames,
                   const NodesList& pasted)
    {
        std::vector<std::string> parts = splitPath(text);
        const std::size_t first = ((parts.size() > 1) && (parts.front() == kProjectPrefix)) ? 1 : 0;
        const std::map<std::string, std::string>::const_iterator renamed = oldNewScriptNames.find(parts[first]);
        if ((renamed == oldNewScriptNames.end()) || (renamed->second == parts[first])) {
            return text;
        }
        const auto isPasted = [&](const std::string& path) {
            const NodePtr found = parameterPath ? findParameterNode(reader, path) : findNodeByPath(reader, path);

            return found && (std::find(pasted.begin(), pasted.end(), found) != pasted.end());
        };
        // A path through a pasted group, or to a node beside the reader inside it, kept its names.
        if (isPasted(text)) {
            return text;
        }
        parts[first] = renamed->second;
        const std::string retargeted = joinPath(parts, 0, parts.size());

        // Only a name of a node pasted alongside is rewritten: another node of that name is not the copy.
        return isPasted(retargeted) ? retargeted : text;
    }
} // namespace

std::string
retargetPastedNode(const NodePtr& reader,
                   const std::string& text,
                   const std::map<std::string, std::string>& oldNewScriptNames,
                   const NodesList& pasted)
{
    return retargetPasted(reader, text, false, oldNewScriptNames, pasted);
}

std::string
retargetPastedPaths(const NodePtr& reader,
                    const std::string& text,
                    const std::map<std::string, std::string>& oldNewScriptNames,
                    const NodesList& pasted)
{
    std::string ret;
    std::size_t copied = 0;
    std::size_t begin = text.find_first_not_of(kWhitespace);
    while (begin != std::string::npos) {
        const std::size_t end = std::min(text.find_first_of(kWhitespace, begin), text.size());
        ret += text.substr(copied, begin - copied);
        ret += retargetPasted(reader, text.substr(begin, end - begin), true, oldNewScriptNames, pasted);
        copied = end;
        begin = text.find_first_not_of(kWhitespace, end);
    }

    return ret + text.substr(copied);
}

void
locate(const NodePtr& reader,
       const std::set<const KnobI*>& ignored,
       CurveNetKnobPath* path,
       bool allowShapeParts)
{
    std::vector<std::string> parts = splitPath(path->text);
    path->projectOnly = (parts.size() > 1) && (parts.front() == kProjectPrefix);
    if (path->projectOnly) {
        parts.erase(parts.begin());
    }
    if ((parts.size() < 2) || (std::find(parts.begin(), parts.end(), std::string()) != parts.end())) {
        path->error = "\"" + path->text + "\" is not the path of a parameter, such as Node.parameter or Node.parameter.x";

        return;
    }

    // "A.b.c" is parameter c of node A.b, or else dimension c of parameter b of node A.
    bool canSplit = false;
    for (std::size_t knobAt = parts.size() - 1; (knobAt > 0) && (knobAt + 2 >= parts.size()); --knobAt) {
        canSplit |= !hasWildcard(joinPath(parts, 0, knobAt)) && ((knobAt + 1 == parts.size()) || !hasWildcard(parts.back()));
    }
    if (!canSplit) {
        path->error = "Only the parameter in \"" + path->text + "\" may hold * or ?";

        return;
    }

    path->error = "There is no parameter \"" + path->text + "\"";
    const std::size_t lastKnobAt = parts.size() - 1;
    for (const NodeCollectionPtr& scope : scopes(reader, path->projectOnly)) {
        bool foundNode = false;

        // A parameter of the node itself wins over one of an item the same text could name.
        for (int pass = 0; pass < 2; ++pass) {
            const bool ofItem = (pass == 1);
            for (std::size_t knobAt = lastKnobAt; (knobAt > 0) && (knobAt + 2 >= parts.size()); --knobAt) {
                const std::string dimension = (knobAt < lastKnobAt) ? parts.back() : std::string();
                if (hasWildcard(dimension)) {
                    continue;
                }
                for (std::size_t itemAt = ofItem ? 1 : knobAt; itemAt <= knobAt; ++itemAt) {
                    if (ofItem && (itemAt == knobAt)) {
                        break;
                    }
                    const std::string nodePath = joinPath(parts, 0, itemAt);
                    const std::string itemPath = joinPath(parts, itemAt, knobAt);
                    if (hasWildcard(nodePath) || hasWildcard(itemPath)) {
                        continue;
                    }
                    const NodePtr node = scope->getNodeByFullySpecifiedName(nodePath);
                    if (!node) {
                        continue;
                    }
                    foundNode = true;
                    std::shared_ptr<KnobItemOwner> item;
                    if (ofItem) {
                        item = findItem(*node, std::vector<std::string>(parts.begin() + itemAt, parts.begin() + knobAt));
                        if (!item) {
                            continue;
                        }
                    }

                    const std::string& knobName = parts[knobAt];
                    // A parameter of the same name wins over the parts.
                    if (allowShapeParts && item && CurveNetShapeTarget::isPartName(knobName) && !knobByName(*node, item, knobName)) {
                        const Bezier* const shape = dynamic_cast<const Bezier*>(item.get());
                        if (shape && CurveNetShapeTarget::hasParts(*shape, knobName) && CurveNetShapeTarget::hasPart(*shape, dimension)) {
                            path->node = nodePath;
                            path->item = itemPath;
                            path->knob = knobName;
                            path->dimension = dimension;
                            path->foundNode = node;
                            path->foundItem = item;
                            path->found.clear();
                            path->error.clear();

                            return;
                        }
                    }
                    KnobsVec knobs;
                    if (hasWildcard(knobName)) {
                        for (const KnobIPtr& knob : item ? item->getItemKnobs() : node->getKnobs()) {
                            if (isNumber(knob.get()) && knob->isAnimationEnabled() && !matchCurveNames(knobName, { knob->getName() }).empty()) {
                                knobs.push_back(knob);
                            }
                        }
                    } else if (const KnobIPtr knob = knobByName(*node, item, knobName)) {
                        knobs.push_back(knob);
                    }

                    std::vector<std::pair<KnobIWPtr, int>> found;
                    std::string notNumeric;
                    for (const KnobIPtr& knob : knobs) {
                        if (ignored.count(knob.get()) != 0) {
                            continue;
                        }
                        const int only = dimension.empty() ? -1 : findDimension(*knob, dimension);
                        if (!dimension.empty() && (only < 0)) {
                            continue;
                        }
                        if (!isNumber(knob.get())) {
                            notNumeric = "\"" + path->text + "\" is not a number";
                            found.push_back(std::make_pair(KnobIWPtr(knob), only));
                            continue;
                        }
                        for (int i = 0; i < knob->getDimension(); ++i) {
                            if ((only < 0) || (only == i)) {
                                found.push_back(std::make_pair(KnobIWPtr(knob), i));
                            }
                        }
                    }
                    if (!found.empty()) {
                        path->node = nodePath;
                        path->item = itemPath;
                        path->knob = knobName;
                        path->dimension = dimension;
                        path->foundNode = node;
                        path->foundItem = item;
                        path->found.swap(found);
                        path->error = notNumeric;

                        return;
                    }
                }
            }
        }
        if (foundNode) {
            return;
        }
    }
}

bool
isShapeParts(const CurveNetKnobPath& path)
{
    return path.error.empty() && path.found.empty() && !path.item.empty() && CurveNetShapeTarget::isPartName(path.knob) && !path.foundItem.expired();
}

std::vector<CurveNetKnobPath>
resolve(const NodePtr& reader,
        const std::string& text,
        const std::set<const KnobI*>& ignored,
        const std::vector<CurveNetKnobPath>& previous,
        bool allowShapeParts)
{
    std::vector<CurveNetKnobPath> paths;
    std::size_t begin = text.find_first_not_of(kWhitespace);
    while (begin != std::string::npos) {
        const std::size_t end = std::min(text.find_first_of(kWhitespace, begin), text.size());
        CurveNetKnobPath path;
        path.begin = begin;
        path.text = text.substr(begin, end - begin);
        locate(reader, ignored, &path, allowShapeParts);
        if (path.found.empty() && !isShapeParts(path)) {
            const std::vector<CurveNetKnobPath>::const_iterator old = std::find_if(previous.begin(), previous.end(), [&](const CurveNetKnobPath& other) {
                return other.text == path.text;
            });
            if (old != previous.end()) {
                const std::string error = path.error;
                path = *old;
                path.begin = begin;
                path.error = error;
                path.found.erase(std::remove_if(path.found.begin(), path.found.end(), [&](const std::pair<KnobIWPtr, int>& target) {
                                     const KnobIPtr knob = target.first.lock();

                                     return !knob || (ignored.count(knob.get()) != 0);
                                 }),
                                 path.found.end());
            }
        }
        paths.push_back(path);
        begin = text.find_first_not_of(kWhitespace, end);
    }

    return paths;
}

bool
sameReads(const std::vector<CurveNetKnobPath>& a,
          const std::vector<CurveNetKnobPath>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const CurveNetKnobPath& x, const CurveNetKnobPath& y) {
        return std::equal(x.found.begin(), x.found.end(), y.found.begin(), y.found.end(), [](const std::pair<KnobIWPtr, int>& c, const std::pair<KnobIWPtr, int>& d) {
            return (c.second == d.second) && (c.first.lock() == d.first.lock());
        });
    });
}

bool
isStale(const std::vector<CurveNetKnobPath>& paths)
{
    return std::any_of(paths.begin(), paths.end(), [](const CurveNetKnobPath& path) {
        const NodePtr node = path.foundNode.lock();
        const std::shared_ptr<KnobItemOwner> item = path.foundItem.lock();
        if (!path.item.empty() && (!item || !item->isItemInNode())) {
            return true;
        }
        if (isShapeParts(path)) {
            // A parameter of the same name now wins over the parts.
            return !node || !node->isActivated() || bool(knobByName(*node, item, path.knob));
        }

        // What an unresolved path or a wildcard names can appear without notice, and so can a new
        // name of the parameter.
        return !path.error.empty() || hasWildcard(path.knob) || !node || !node->isActivated() || path.found.empty() || (knobByName(*node, item, path.knob) != path.found.front().first.lock());
    });
}

std::string
followRenames(const NodePtr& reader,
              const std::string& text,
              const std::vector<CurveNetKnobPath>& paths)
{
    std::string ret = text;

    // From the end, so that a replacement leaves the positions before it alone.
    for (std::vector<CurveNetKnobPath>::const_reverse_iterator it = paths.rbegin(); it != paths.rend(); ++it) {
        const CurveNetKnobPath& path = *it;
        const NodePtr node = path.foundNode.lock();
        const KnobIPtr target = path.found.empty() ? KnobIPtr() : path.found.front().first.lock();
        if (!node || (!target && !isShapeParts(path)) || !node->isActivated()) {
            continue;
        }
        const std::shared_ptr<KnobItemOwner> item = path.foundItem.lock();
        std::string itemPath;
        if (!path.item.empty()) {
            if (!item || !item->isItemInNode()) {
                continue;
            }

            // As many names as were written, unless fewer no longer reach the item.
            const std::vector<std::string> names = splitPath(item->getItemPath());
            const std::size_t depth = std::min(splitPath(path.item).size(), names.size());
            itemPath = joinPath(names, names.size() - depth, names.size());
            if (findItem(*node, splitPath(itemPath)) != item) {
                itemPath = joinPath(names, 0, names.size());
            }
        }

        std::string knobName = path.knob;
        if (target && !hasWildcard(knobName) && !knobByName(*node, item, knobName) && (knobByName(*node, item, target->getName()) == target)) {
            knobName = target->getName();
        }

        std::string nodePath = path.node;
        bool projectOnly = path.projectOnly;
        if (!reachNode(reader, node, &nodePath, &projectOnly)) {
            continue;
        }

        const std::string renamed = (projectOnly ? std::string(kProjectPrefix) + "." : std::string()) + nodePath + (itemPath.empty() ? std::string() : "." + itemPath) + "." + knobName + (path.dimension.empty() ? std::string() : "." + path.dimension);
        ret.replace(path.begin, path.text.size(), renamed);
    }

    return ret;
}

std::string
followStandIns(const NodePtr& reader,
               const std::string& text,
               const std::vector<CurveNetKnobPath>& paths,
               const std::vector<std::pair<NodePtr, NodePtr>>& standIns)
{
    // Each path found on a deleted node is taken as found on its stand-in, by the same names.
    std::vector<CurveNetKnobPath> moved = paths;
    bool any = false;
    for (CurveNetKnobPath& path : moved) {
        const NodePtr node = path.foundNode.lock();
        NodePtr standIn;
        if (node && isDeleted(node)) {
            for (const std::pair<NodePtr, NodePtr>& pair : standIns) {
                if ((pair.first == node) && pair.second && !isDeleted(pair.second)) {
                    standIn = pair.second;
                    break;
                }
            }
        }
        std::shared_ptr<KnobItemOwner> item;
        if (standIn && !path.item.empty()) {
            item = findItem(*standIn, splitPath(path.item));
        }
        const KnobIPtr knob = path.found.empty() ? KnobIPtr() : path.found.front().first.lock();
        const KnobIPtr standInKnob = (standIn && knob) ? knobByName(*standIn, item, knob->getName()) : KnobIPtr();
        if (!standIn || (!path.item.empty() && !item) || (knob && !standInKnob)) {
            path.foundNode.reset();
            continue;
        }
        path.foundNode = standIn;
        path.foundItem = item;
        path.found.clear();
        if (standInKnob) {
            path.found.push_back(std::make_pair(KnobIWPtr(standInKnob), 0));
        }
        path.error.clear();
        any = true;
    }

    return any ? followRenames(reader, text, moved) : text;
}
} // namespace CurveNetKnobPaths

NATRON_NAMESPACE_EXIT

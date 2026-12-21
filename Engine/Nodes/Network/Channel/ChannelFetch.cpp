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

#include "ChannelFetch.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Channel/ChannelGenerator.h"
#include "Engine/Nodes/Network/Channel/ChannelNamePattern.h"
#include "Engine/Nodes/Network/Channel/ChannelPortTypes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kFetchPage = "Controls";
const char* const kProjectPrefix = "app";
const char* const kWildcards = "*?";
const char* const kWhitespace = " \t\r\n";

NetworkNodeLayout
fetchLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CHANNEL_FETCH;
    layout.label = "Fetch Knob";
    layout.description = "Makes channels of the values and animation of other nodes' parameters, expressions and links included.";
    layout.grouping = "Channels";
    layout.category = "Generators";
    layout.targets = { kChannelTarget };
    layout.pages = { kFetchPage };
    layout.searchAliases = { "fetch curve", "parameter", "animation", "import" };
    layout.buildEffect = &ChannelFetch::BuildEffect;

    const std::string page = kFetchPage;
    layout.attributes = {
        ChannelGenerator::channelNameAttribute(kChannelFetchParamKnobs, page, "",
                                               "The parameters to fetch, separated by spaces: Transform1.translate for all its "
                                               "dimensions, Transform1.translate.x for one, Group1.Blur1.size for a node in a group. The "
                                               "parameter may hold * (any characters) and ? (one character), as in Transform1.s*. A node "
                                               "is looked for beside this one first, then in each group around it, up to the project; app. "
                                               "in front looks in the project only. Renaming what is fetched updates this text. It cannot "
                                               "have an expression."),
        ChannelGenerator::choiceAttribute(kChannelFetchParamChannelNames, page, { "knobName", "nodeAndKnob", "custom" },
                                          (int)ChannelFetchNaming::KnobName,
                                          "How the channels are named. Knob Name gives translate_x, Node And Knob gives "
                                          "Transform1_translate_x, and Custom takes the names from Custom Names."),
        ChannelGenerator::channelNameAttribute(kChannelFetchParamCustomNames, page, "",
                                               "The channel names when Channel Names is Custom, one per fetched dimension, in order: a list "
                                               "separated by spaces, where [1-3] counts and [xyz] lists letters, so t[xy] makes tx ty."),
    };
    layout.outputs = { ChannelGenerator::outputPort("out") };
    ChannelNode::addChannelPage(&layout);

    return layout;
}

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

bool
hasWildcard(const std::string& text)
{
    return text.find_first_of(kWildcards) != std::string::npos;
}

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

// Buttons, pages and the like are numeric knobs too, but hold no value over time.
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
isListening(const KnobIPtr& reader,
            const KnobI& target)
{
    KnobI::ListenerDimsMap listeners;
    target.getListeners(listeners);
    const KnobI::ListenerDimsMap::const_iterator found = listeners.find(reader);

    return (found != listeners.end()) && !found->second.empty() && found->second[0].isListening;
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

NATRON_NAMESPACE_ANONYMOUS_EXIT

// One path of the knobs text and what it was resolved to.
struct ChannelFetch::Path {
    // Where it stands in the text.
    std::size_t begin = 0;
    std::string text;
    bool projectOnly = false;

    // How the text was split when it was resolved. dimension is empty when none was given.
    std::string node;
    std::string knob;
    std::string dimension;

    // Kept while the path resolves to nothing, so that undoing a deletion is still announced.
    NodeWPtr foundNode;
    std::vector<std::pair<KnobIWPtr, int>> found;

    // Empty when it is resolved to numeric knobs.
    std::string error;
};

struct ChannelFetch::Resolved {
    struct Target {
        std::string path;
        std::string nodeName;
        std::string knobName;

        // Empty for a knob of one dimension.
        std::string dimensionName;
        NodeWPtr node;
        KnobIWPtr knob;
        int dimension = 0;

        bool operator==(const Target& other) const
        {
            return (path == other.path) && (nodeName == other.nodeName) && (knobName == other.knobName) && (dimensionName == other.dimensionName) && (node.lock() == other.node.lock()) && (knob.lock() == other.knob.lock()) && (dimension == other.dimension);
        }
    };

    std::vector<Target> targets;
    std::string error;
};

// What a cook keeps alive. A node must not be destroyed on a worker, so only the main thread
// clears it: who drops the object itself last does not matter then.
struct ChannelFetch::Pins {
    std::vector<NodePtr> nodes;
    std::vector<EffectInstancePtr> effects;
    std::vector<KnobIPtr> knobs;

    void clear()
    {
        knobs.clear();
        effects.clear();
        nodes.clear();
    }
};

EffectInstance*
ChannelFetch::BuildEffect(NodePtr node)
{
    return new ChannelFetch(node);
}

ChannelFetch::ChannelFetch(NodePtr node)
    : ChannelNode(node)
    , _hasExpression(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

ChannelFetch::~ChannelFetch()
{
    if (_observer && qApp && !isMainThread()) {
        Node::HashMarkObserver* const observer = _observer.release();
        QMetaObject::invokeMethod(qApp, [observer]() { delete observer; }, Qt::QueuedConnection);
    }
}

void
ChannelFetch::initializeKnobs()
{
    ChannelNode::initializeKnobs();
    disableAnimation(kChannelFetchParamKnobs);
    disableAnimation(kChannelFetchParamChannelNames);
    disableAnimation(kChannelFetchParamCustomNames);
    refreshCustomNamesEnabled();

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const knobs = dynamic_cast<KnobHelper*>(getAttributeKnob(kChannelFetchParamKnobs).get())) {
        knobs->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodeWPtr weak = getNode();
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr node = weak.lock();
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        if (ChannelFetch* const fetch = dynamic_cast<ChannelFetch*>(effect.get())) {
            fetch->refresh();
        }
    });
}

void
ChannelFetch::onKnobsLoaded()
{
    // The base enables every attribute knob.
    ChannelNode::onKnobsLoaded();
    refreshCustomNamesEnabled();
}

bool
ChannelFetch::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec view,
                          double time,
                          bool originatedFromMainThread)
{
    const bool handled = ChannelNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    // refresh() picks up an edit made on another thread.
    if (!isMainThread()) {
        return handled;
    }
    if (k == getAttributeKnob(kChannelFetchParamKnobs).get()) {
        // An edit of a fetched parameter comes here too.
        refresh();

        return true;
    }
    if (k == getAttributeKnob(kChannelFetchParamChannelNames).get()) {
        refreshCustomNamesEnabled();

        return true;
    }

    return handled;
}

void
ChannelFetch::refreshCustomNamesEnabled()
{
    KnobChoice* const naming = dynamic_cast<KnobChoice*>(getAttributeKnob(kChannelFetchParamChannelNames).get());
    const KnobIPtr names = getAttributeKnob(kChannelFetchParamCustomNames);
    if (naming && names) {
        names->setAllDimensionsEnabled(naming->getValue() == (int)ChannelFetchNaming::Custom);
    }
}

void
ChannelFetch::onReadDependenciesChanged(const KnobIPtr& reader,
                                        int /*dimension*/,
                                        KnobReadDependencyChangeEnum change,
                                        const std::string& /*oldName*/,
                                        const std::string& /*newName*/)
{
    if (reader != getAttributeKnob(kChannelFetchParamKnobs)) {
        return;
    }
    switch (change) {
    case eKnobReadDependencyRenamed:
    case eKnobReadDependencyRestored:
        followRenames();
        resolve();
        break;
    case eKnobReadDependencyDeleted: {
        // A parameter being deleted is still found by name, and must not be depended on again.
        // Unlike one whose node is deleted, its node is still there.
        std::set<const KnobI*> deleted;
        for (const Path& path : _paths) {
            const NodePtr node = path.foundNode.lock();
            if (!node || (findNode(node->getFullyQualifiedName(), true) != node)) {
                continue;
            }
            for (const std::pair<KnobIWPtr, int>& target : path.found) {
                const KnobIPtr knob = target.first.lock();
                if (knob && !isListening(reader, *knob)) {
                    deleted.insert(knob.get());
                }
            }
        }
        resolve(deleted);
        break;
    }
    case eKnobReadDependencyRefreshed:
        resolve();
        break;
    }
}

std::vector<NodeCollectionPtr>
ChannelFetch::scopes(bool projectOnly) const
{
    std::vector<NodeCollectionPtr> ret;
    const NodePtr self = getNode();
    if (!self) {
        return ret;
    }
    if (projectOnly) {
        if (const AppInstancePtr app = getApp()) {
            ret.push_back(app->getProject());
        }

        return ret;
    }
    NodeCollectionPtr collection = self->getGroup();
    while (collection) {
        ret.push_back(collection);
        const NodeGroup* const group = dynamic_cast<const NodeGroup*>(collection.get());
        const NodePtr groupNode = group ? group->getNode() : NodePtr();
        collection = groupNode ? groupNode->getGroup() : NodeCollectionPtr();
    }

    return ret;
}

NodePtr
ChannelFetch::findNode(const std::string& nodePath,
                       bool projectOnly) const
{
    for (const NodeCollectionPtr& scope : scopes(projectOnly)) {
        if (const NodePtr node = scope->getNodeByFullySpecifiedName(nodePath)) {
            return node;
        }
    }

    return NodePtr();
}

void
ChannelFetch::locate(const std::set<const KnobI*>& ignored,
                     Path* path) const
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
    for (const NodeCollectionPtr& scope : scopes(path->projectOnly)) {
        bool foundNode = false;
        for (std::size_t knobAt = parts.size() - 1; (knobAt > 0) && (knobAt + 2 >= parts.size()); --knobAt) {
            const std::string nodePath = joinPath(parts, 0, knobAt);
            const std::string dimension = (knobAt + 1 < parts.size()) ? parts.back() : std::string();
            const NodePtr node = (hasWildcard(nodePath) || hasWildcard(dimension)) ? NodePtr() : scope->getNodeByFullySpecifiedName(nodePath);
            if (!node) {
                continue;
            }
            foundNode = true;

            const std::string& knobName = parts[knobAt];
            KnobsVec knobs;
            if (hasWildcard(knobName)) {
                for (const KnobIPtr& knob : node->getKnobs()) {
                    if (isNumber(knob.get()) && knob->isAnimationEnabled() && !matchChannelNames(knobName, { knob->getName() }).empty()) {
                        knobs.push_back(knob);
                    }
                }
            } else if (const KnobIPtr knob = node->getKnobByName(knobName)) {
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
                path->knob = knobName;
                path->dimension = dimension;
                path->foundNode = node;
                path->found.swap(found);
                path->error = notNumeric;

                return;
            }
        }
        if (foundNode) {
            return;
        }
    }
}

void
ChannelFetch::resolve(const std::set<const KnobI*>& ignored)
{
    const KnobIPtr knobs = getAttributeKnob(kChannelFetchParamKnobs);
    KnobHelper* const reader = dynamic_cast<KnobHelper*>(knobs.get());
    if (!reader) {
        return;
    }
    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    std::vector<Path> paths;
    std::string text;
    _hasExpression = hasExpressionInChain(knobs);
    if (_hasExpression) {
        resolved->error = "The parameter " + knobs->getLabel() + " (" + knobs->getName() + ") cannot have an expression";
    } else if (!readText(kChannelFetchParamKnobs, &text, &resolved->error)) {
        text.clear();
    }

    std::size_t begin = text.find_first_not_of(kWhitespace);
    while (begin != std::string::npos) {
        const std::size_t end = std::min(text.find_first_of(kWhitespace, begin), text.size());
        Path path;
        path.begin = begin;
        path.text = text.substr(begin, end - begin);
        locate(ignored, &path);
        if (path.found.empty()) {
            const std::vector<Path>::const_iterator old = std::find_if(_paths.begin(), _paths.end(), [&](const Path& other) {
                return other.text == path.text;
            });
            if (old != _paths.end()) {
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

    std::vector<std::pair<KnobIPtr, int>> dependencies;
    for (const Path& path : paths) {
        if (resolved->error.empty()) {
            resolved->error = path.error;
        }
        const NodePtr node = path.foundNode.lock();
        for (const std::pair<KnobIWPtr, int>& found : path.found) {
            const KnobIPtr knob = found.first.lock();
            if (!knob) {
                continue;
            }
            dependencies.push_back(std::make_pair(knob, found.second));
            if (!node || !path.error.empty()) {
                continue;
            }
            Resolved::Target target;
            target.path = path.text;
            target.nodeName = node->getScriptName_mt_safe();
            target.knobName = knob->getName();
            if (knob->getDimension() > 1) {
                target.dimensionName = knob->getDimensionName(found.second);
            }
            target.node = node;
            target.knob = knob;
            target.dimension = found.second;
            resolved->targets.push_back(target);
        }
    }
    _text.swap(text);
    _paths.swap(paths);

    const std::shared_ptr<const Resolved> previous = getResolved();
    const bool changed = (previous->error != resolved->error) || (previous->targets != resolved->targets);
    if (changed) {
        std::lock_guard<std::mutex> k(_mutex);
        _resolved = resolved;
    }
    reader->setReadDependencies(0, dependencies);
    if (changed) {
        // After publishing: a cook that took the old object is dropped for this mark.
        if (const NodePtr node = getNode()) {
            node->markHashDirty();
        }
    }
}

void
ChannelFetch::refresh()
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const KnobIPtr knobs = getAttributeKnob(kChannelFetchParamKnobs);
    if (!knobs || !project || project->isProjectClosing()) {
        return;
    }
    const bool hasExpression = hasExpressionInChain(knobs);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kChannelFetchParamKnobs, &text, &error)) {
        text.clear();
    }
    if ((hasExpression != _hasExpression) || (text != _text)) {
        resolve();

        return;
    }

    bool isStale = false;
    for (const Path& path : _paths) {
        const NodePtr node = path.foundNode.lock();
        // What an unresolved path or a wildcard names can appear without notice, and so can a new
        // name of the parameter.
        if (!path.error.empty() || hasWildcard(path.knob) || !node || path.found.empty() || (node->getKnobByName(path.knob) != path.found.front().first.lock())) {
            isStale = true;
            break;
        }
    }
    if (isStale) {
        followRenames();
        resolve();
    }
}

void
ChannelFetch::followRenames()
{
    const KnobIPtr knob = getAttributeKnob(kChannelFetchParamKnobs);
    KnobStringBase* const knobs = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!knobs || knob->getMaster(0).second || hasExpressionInChain(knob) || !readText(kChannelFetchParamKnobs, &text, &error) || (text != _text)) {
        return;
    }

    // From the end, so that a replacement leaves the positions before it alone.
    for (std::vector<Path>::const_reverse_iterator it = _paths.rbegin(); it != _paths.rend(); ++it) {
        const Path& path = *it;
        const NodePtr node = path.foundNode.lock();
        const KnobIPtr target = path.found.empty() ? KnobIPtr() : path.found.front().first.lock();
        if (!node || !target || !node->isActivated()) {
            continue;
        }

        std::string knobName = path.knob;
        if (!hasWildcard(knobName) && !node->getKnobByName(knobName) && (node->getKnobByName(target->getName()) == target)) {
            knobName = target->getName();
        }

        std::string nodePath = path.node;
        bool projectOnly = path.projectOnly;
        if (findNode(nodePath, projectOnly) != node) {
            // A node does not move between groups, so the same number of names still reaches it,
            // unless a nearer node has them now.
            const std::vector<std::string> names = splitPath(node->getFullyQualifiedName());
            const std::size_t depth = std::min(splitPath(nodePath).size(), names.size());
            nodePath = joinPath(names, names.size() - depth, names.size());
            if (findNode(nodePath, projectOnly) != node) {
                nodePath = joinPath(names, 0, names.size());
                projectOnly = true;
            }
            if (findNode(nodePath, projectOnly) != node) {
                continue;
            }
        }

        const std::string renamed = (projectOnly ? std::string(kProjectPrefix) + "." : std::string()) + nodePath + "." + knobName + (path.dimension.empty() ? std::string() : "." + path.dimension);
        text.replace(path.begin, path.text.size(), renamed);
    }
    if (text != _text) {
        knobs->setValue(text);
    }
}

std::shared_ptr<const ChannelFetch::Resolved>
ChannelFetch::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
ChannelFetch::appendNodeContentHash(ContentHasher& h) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();

    h.appendString(resolved->error);
    h.appendU64(resolved->targets.size());
    for (const Resolved::Target& target : resolved->targets) {
        h.appendString(target.nodeName);
        h.appendString(target.knobName);
        h.appendString(target.dimensionName);
    }
}

void
ChannelFetch::quitBackgroundWork(bool blocking)
{
    ChannelNode::quitBackgroundWork(blocking);
    if (!blocking || !isMainThread()) {
        return;
    }

    // The cooks are over, but their request to release what they held may still be queued.
    std::vector<std::weak_ptr<Pins>> pins;
    {
        std::lock_guard<std::mutex> k(_mutex);
        pins.swap(_pins);
    }
    for (const std::weak_ptr<Pins>& weak : pins) {
        if (const std::shared_ptr<Pins> held = weak.lock()) {
            held->clear();
        }
    }
}

bool
ChannelFetch::cook(const ChannelCookContext& context,
                   ChannelSampleSet* out,
                   std::string* error)
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (!resolved->error.empty()) {
        *error = resolved->error;

        return false;
    }
    if (resolved->targets.empty()) {
        return true;
    }

    double naming = 0.;
    if (!readValue(kChannelFetchParamChannelNames, &naming, error)) {
        return false;
    }
    std::vector<std::string> names;
    if ((int)naming == (int)ChannelFetchNaming::Custom) {
        std::string pattern;
        if (!readText(kChannelFetchParamCustomNames, &pattern, error) || !ChannelGenerator::expandNames(pattern, &names, error)) {
            return false;
        }
        if (names.size() != resolved->targets.size()) {
            *error = "Custom Names has " + std::to_string(names.size()) + " names for " + std::to_string(resolved->targets.size()) + " fetched values";

            return false;
        }
    } else {
        for (const Resolved::Target& target : resolved->targets) {
            std::string name = ((int)naming == (int)ChannelFetchNaming::NodeAndKnob) ? target.nodeName + "_" + target.knobName : target.knobName;
            if (!target.dimensionName.empty()) {
                name += "_" + target.dimensionName;
            }
            names.push_back(name);
        }
    }

    const std::shared_ptr<Pins> pins = std::make_shared<Pins>();
    {
        std::lock_guard<std::mutex> k(_mutex);
        _pins.erase(std::remove_if(_pins.begin(), _pins.end(), [](const std::weak_ptr<Pins>& weak) { return weak.expired(); }), _pins.end());
        _pins.push_back(pins);
    }
    struct ReleasePins {
        std::shared_ptr<Pins> pins;

        ~ReleasePins()
        {
            if (isMainThread()) {
                pins->clear();
            } else {
                const std::shared_ptr<Pins> held = pins;
                QMetaObject::invokeMethod(qApp, [held]() { held->clear(); }, Qt::QueuedConnection);
            }
        }
    } release { pins };

    const std::size_t count = resolved->targets.size();
    pins->nodes.reserve(count);
    pins->effects.reserve(count);
    pins->knobs.reserve(count);
    for (const Resolved::Target& target : resolved->targets) {
        // Each goes straight into pins: a local reference could be the last one here.
        pins->nodes.push_back(target.node.lock());
        pins->effects.push_back(pins->nodes.back() ? pins->nodes.back()->getEffectInstance() : EffectInstancePtr());
        pins->knobs.push_back(target.knob.lock());
        if (!pins->effects.back() || !pins->knobs.back()) {
            *error = "There is no parameter \"" + target.path + "\"";

            return false;
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        const Resolved::Target& target = resolved->targets[i];
        ChannelKnobValues values;
        std::string problem;
        if (!sampleKnob(context, pins->knobs[i], target.dimension, &values, &problem)) {
            if (!problem.empty()) {
                *error = "\"" + target.path + "\": " + problem;
            }

            return false;
        }
        ChannelDescription channel = context.describeChannel(names[i]);
        if (values.values.size() == 1) {
            channel.samples.assign(context.sampleCount(), values.values[0]);
        } else {
            channel.samples = std::move(values.values);
        }
        if (!out->addChannel(std::move(channel), error)) {
            return false;
        }
    }

    return true;
}

void
registerChannelFetchPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(fetchLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

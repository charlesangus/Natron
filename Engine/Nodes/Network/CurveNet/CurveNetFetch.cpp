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

#include "CurveNetFetch.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kFetchPage = "Controls";

NetworkNodeLayout
fetchLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_FETCH;
    layout.label = "Fetch Knob";
    layout.description = "Makes curves of the values and animation of other nodes' parameters, expressions and links included.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetFetch.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kFetchPage };
    layout.searchAliases = { "fetch curve", "parameter", "animation", "import" };
    layout.buildEffect = &CurveNetFetch::BuildEffect;

    const std::string page = kFetchPage;
    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetFetchParamKnobs, page, "",
                                              "The parameters to fetch, separated by spaces: Transform1.translate for all its "
                                              "dimensions, Transform1.translate.x for one, Group1.Blur1.size for a node in a group. The "
                                              "parameter may hold * (any characters) and ? (one character), as in Transform1.s*. A node "
                                              "is looked for beside this one first, then in each group around it, up to the project; app. "
                                              "in front looks in the project only. Renaming what is fetched updates this text, and "
                                              "pasting or duplicating this node together with a node it names makes the copy name the "
                                              "pasted node. It cannot have an expression."),
        CurveNetGenerator::choiceAttribute(kCurveNetFetchParamCurveNames, page, { "knobName", "nodeAndKnob", "custom" },
                                           (int)CurveNetFetchNaming::KnobName,
                                           "How the curves are named. Knob Name gives translate_x, Node And Knob gives "
                                           "Transform1_translate_x, and Custom takes the names from Custom Names."),
        CurveNetGenerator::curveNameAttribute(kCurveNetFetchParamCustomNames, page, "",
                                              "The curve names when Curve Names is Custom, one per fetched dimension, in order: a list "
                                              "separated by spaces, where [1-3] counts and [xyz] lists letters, so t[xy] makes tx ty."),
    };
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout);

    return layout;
}

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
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

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct CurveNetFetch::Resolved {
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
struct CurveNetFetch::Pins {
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

// Why fetching dimension of target closes cycle.
static std::string
cycleMessage(const CurveNetDependencySearch& search,
             const CurveNetDependencySearch::Cycle& cycle,
             const KnobIPtr& target,
             int dimension)
{
    const std::string fetched = CurveNetKnobPaths::dimensionPath(*target, dimension);
    const std::string driver = search.isInNetwork() ? "this network" : "this node";
    std::string why = "Fetching " + fetched + " forms a cycle: ";
    const bool isTarget = (cycle.knob == target) && ((dimension == -1) || (cycle.dimension == dimension));
    switch (cycle.closure) {
    case CurveNetDependencySearch::Closure::Driven:
        if (isTarget) {
            why += driver + " drives it";
        } else {
            why += "it depends on " + cycle.path + ", which " + driver + " drives";
        }
        break;
    case CurveNetDependencySearch::Closure::CurveNetRead:
        if (isTarget) {
            why += "it reads " + driver + " through curveNet()";
        } else {
            why += "it depends on " + cycle.path + ", which reads " + driver + " through curveNet()";
        }
        break;
    case CurveNetDependencySearch::Closure::Self:
    case CurveNetDependencySearch::Closure::None:
        why += "it depends on this node";
        break;
    }

    return why;
}

EffectInstance*
CurveNetFetch::BuildEffect(NodePtr node)
{
    return new CurveNetFetch(node);
}

CurveNetFetch::CurveNetFetch(NodePtr node)
    : CurveNetNode(node)
    , _hasExpression(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

CurveNetFetch::~CurveNetFetch()
{
    if (_observer && qApp && !isMainThread()) {
        Node::HashMarkObserver* const observer = _observer.release();
        QMetaObject::invokeMethod(qApp, [observer]() { delete observer; }, Qt::QueuedConnection);
    }
}

void
CurveNetFetch::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetFetchParamKnobs);
    disableAnimation(kCurveNetFetchParamCurveNames);
    disableAnimation(kCurveNetFetchParamCustomNames);
    refreshCustomNamesEnabled();

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const knobs = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetFetchParamKnobs).get())) {
        knobs->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodeWPtr weak = getNode();
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr node = weak.lock();
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        if (CurveNetFetch* const fetch = dynamic_cast<CurveNetFetch*>(effect.get())) {
            fetch->refresh();
        }
    });
    const AppInstancePtr app = getApp();
    if (CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr) {
        _drivers = drivers->subscribe([weak](const std::vector<CurveNetKnobDrivers::Dimension>& changed) {
            const NodePtr node = weak.lock();
            const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
            CurveNetFetch* const fetch = dynamic_cast<CurveNetFetch*>(effect.get());
            if (!fetch || !fetch->isProjectOpen()) {
                return;
            }
            for (const CurveNetKnobDrivers::Dimension& dimension : changed) {
                if (fetch->_searched.count(dimension) != 0) {
                    fetch->onDriversChanged();
                    break;
                }
            }
        });
    }
}

void
CurveNetFetch::onKnobsLoaded()
{
    // The base enables every attribute knob.
    CurveNetNode::onKnobsLoaded();
    refreshCustomNamesEnabled();
}

bool
CurveNetFetch::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    // refresh() picks up an edit made on another thread.
    if (!isMainThread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetFetchParamKnobs).get()) {
        // An edit of a fetched parameter comes here too.
        refresh();

        return true;
    }
    if (k == getAttributeKnob(kCurveNetFetchParamCurveNames).get()) {
        refreshCustomNamesEnabled();

        return true;
    }

    return handled;
}

void
CurveNetFetch::refreshCustomNamesEnabled()
{
    KnobChoice* const naming = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetFetchParamCurveNames).get());
    const KnobIPtr names = getAttributeKnob(kCurveNetFetchParamCustomNames);
    if (naming && names) {
        names->setAllDimensionsEnabled(naming->getValue() == (int)CurveNetFetchNaming::Custom);
    }
}

void
CurveNetFetch::onReadDependenciesChanged(const KnobIPtr& reader,
                                         int dimension,
                                         KnobReadDependencyChangeEnum change,
                                         const std::string& oldName,
                                         const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetFetchParamKnobs)) {
        CurveNetNode::onReadDependenciesChanged(reader, dimension, change, oldName, newName);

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
        // Unlike one whose node or item is deleted, its node and item are still there.
        std::set<const KnobI*> deleted;
        for (const Path& path : _paths) {
            const NodePtr node = path.foundNode.lock();
            if (!node || (CurveNetKnobPaths::findNode(getNode(), node->getFullyQualifiedName(), true) != node)) {
                continue;
            }
            const std::shared_ptr<KnobItemOwner> item = path.foundItem.lock();
            if (!path.item.empty() && (!item || !item->isItemInNode())) {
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

void
CurveNetFetch::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                             const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetFetchParamKnobs, true, oldNewScriptNames, pasted);
}

void
CurveNetFetch::resolve(const std::set<const KnobI*>& ignored)
{
    const KnobIPtr knobs = getAttributeKnob(kCurveNetFetchParamKnobs);
    if (!knobs) {
        return;
    }
    std::string text;
    _textError.clear();
    _hasExpression = CurveNetKnobPaths::hasExpressionInChain(knobs);
    if (_hasExpression) {
        _textError = "The parameter " + knobs->getLabel() + " (" + knobs->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetFetchParamKnobs, &text, &_textError)) {
        text.clear();
    }

    std::vector<Path> paths = CurveNetKnobPaths::resolve(getNode(), text, ignored, _paths);

    const bool sameReads = CurveNetKnobPaths::sameReads(paths, _paths);
    if (!sameReads) {
        CurveNetDependencySearch::noteToldReadsChanged();
    }
    _text.swap(text);
    _paths.swap(paths);
    publish();
}

CurveNetFetch::GraphStamp
CurveNetFetch::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

void
CurveNetFetch::publish()
{
    const KnobIPtr knobs = getAttributeKnob(kCurveNetFetchParamKnobs);
    KnobHelper* const reader = dynamic_cast<KnobHelper*>(knobs.get());
    if (!reader) {
        return;
    }
    _searchedAt = currentGraphStamp();
    {
        const AppInstancePtr app = getApp();
        CurveNetDependencySearch cycles(getNode(), knobs, app ? app->getCurveNetKnobDrivers() : nullptr);
        for (Path& path : _paths) {
            path.refusal.clear();
            for (const std::pair<KnobIWPtr, int>& found : path.found) {
                const KnobIPtr knob = found.first.lock();
                if (knob && path.refusal.empty()) {
                    const CurveNetDependencySearch::Cycle cycle = cycles.search(knob, found.second);
                    if (cycle.isFound()) {
                        path.refusal = cycleMessage(cycles, cycle, knob, found.second);
                    }
                }
            }
        }
        _searched = cycles.takeReached();
    }

    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    resolved->error = _textError;
    std::vector<std::pair<KnobIPtr, int>> dependencies;
    for (const Path& path : _paths) {
        if (resolved->error.empty()) {
            resolved->error = path.error.empty() ? path.refusal : path.error;
        }
        if (!path.refusal.empty()) {
            continue;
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
    followRefusedPaths();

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

bool
CurveNetFetch::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

void
CurveNetFetch::followRefusedPaths()
{
    for (const QMetaObject::Connection& connection : _refusedConnections) {
        QObject::disconnect(connection);
    }
    _refusedConnections.clear();

    std::set<const Node*> followed;
    for (const Path& path : _paths) {
        const NodePtr target = path.refusal.empty() ? NodePtr() : path.foundNode.lock();
        if (!target) {
            continue;
        }
        for (NodePtr node = target; node && followed.insert(node.get()).second; node = CurveNetKnobPaths::enclosingGroup(*node)) {
            _refusedConnections.push_back(QObject::connect(node.get(), &Node::scriptNameChanged, this, [this]() { onRefusedNodeRenamed(); }));
            _refusedConnections.push_back(QObject::connect(node.get(), &Node::linksChanged, this, [this]() { onRefusedNodeLinksChanged(); }));
        }
    }
}

void
CurveNetFetch::onDriversChanged()
{
    // The signal that deletes or restores a node reaches its drivers and its parameters in either
    // order.
    if (isStale()) {
        followRenames();
        resolve();
    } else {
        publish();
    }
}

void
CurveNetFetch::onRefusedNodeRenamed()
{
    if (isProjectOpen()) {
        followRenames();
        resolve();
    }
}

void
CurveNetFetch::onRefusedNodeLinksChanged()
{
    if (!isProjectOpen()) {
        return;
    }
    if (isStale()) {
        followRenames();
        resolve();
    }
}

bool
CurveNetFetch::isStale() const
{
    return CurveNetKnobPaths::isStale(_paths);
}

void
CurveNetFetch::refresh()
{
    const KnobIPtr knobs = getAttributeKnob(kCurveNetFetchParamKnobs);
    if (!knobs || !isProjectOpen()) {
        return;
    }
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(knobs);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kCurveNetFetchParamKnobs, &text, &error)) {
        text.clear();
    }
    if ((hasExpression != _hasExpression) || (text != _text)) {
        resolve();

        return;
    }

    if (isStale()) {
        followRenames();
        resolve();
    } else if (!(currentGraphStamp() == _searchedAt)) {
        publish();
    }
}

void
CurveNetFetch::followRenames()
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetFetchParamKnobs);
    KnobStringBase* const knobs = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!knobs || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetFetchParamKnobs, &text, &error) || (text != _text)) {
        return;
    }

    text = CurveNetKnobPaths::followRenames(getNode(), text, _paths);
    if (text != _text) {
        knobs->setValue(text);
    }
}

std::shared_ptr<const CurveNetFetch::Resolved>
CurveNetFetch::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
CurveNetFetch::appendToldReads(const KnobI& knob,
                               std::vector<std::pair<KnobIPtr, int>>* dimensions,
                               std::vector<NodePtr>* /*nodes*/) const
{
    if (&knob != getAttributeKnob(kCurveNetFetchParamKnobs).get()) {
        return;
    }
    for (const Path& path : _paths) {
        for (const std::pair<KnobIWPtr, int>& found : path.found) {
            if (const KnobIPtr target = found.first.lock()) {
                dimensions->push_back(std::make_pair(target, found.second));
            }
        }
    }
}

void
CurveNetFetch::appendNodeContentHash(ContentHasher& h) const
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
CurveNetFetch::quitBackgroundWork(bool blocking)
{
    CurveNetNode::quitBackgroundWork(blocking);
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
CurveNetFetch::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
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
    if (!readValue(kCurveNetFetchParamCurveNames, &naming, error)) {
        return false;
    }
    std::vector<std::string> names;
    if ((int)naming == (int)CurveNetFetchNaming::Custom) {
        std::string pattern;
        if (!readText(kCurveNetFetchParamCustomNames, &pattern, error) || !CurveNetGenerator::expandNames(pattern, &names, error)) {
            return false;
        }
        if (names.size() != resolved->targets.size()) {
            *error = "Custom Names has " + std::to_string(names.size()) + " names for " + std::to_string(resolved->targets.size()) + " fetched values";

            return false;
        }
    } else {
        for (const Resolved::Target& target : resolved->targets) {
            std::string name = ((int)naming == (int)CurveNetFetchNaming::NodeAndKnob) ? target.nodeName + "_" + target.knobName : target.knobName;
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
        CurveNetKnobValues values;
        std::string problem;
        if (!sampleKnob(context, pins->knobs[i], target.dimension, &values, &problem)) {
            if (!problem.empty()) {
                *error = "\"" + target.path + "\": " + problem;
            }

            return false;
        }
        CurveNetDescription curve = context.describeCurve(names[i]);
        if (values.values.size() == 1) {
            curve.samples.assign(context.sampleCount(), values.values[0]);
        } else {
            curve.samples = std::move(values.values);
        }
        if (!out->addCurve(std::move(curve), error)) {
            return false;
        }
    }

    return true;
}

void
registerCurveNetFetchPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(fetchLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

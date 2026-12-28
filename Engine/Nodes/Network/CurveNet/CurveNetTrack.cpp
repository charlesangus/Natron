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

#include "CurveNetTrack.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kSourcePage = "Source";

NetworkAttribute
toggleAttribute(const std::string& name,
                bool defaultValue,
                const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = kSourcePage;
    attribute.knob = NetworkKnobKind::Bool;
    attribute.dimensions = 1;
    attribute.defaults.assign(1, defaultValue ? 1. : 0.);
    attribute.port.attribute = name;
    attribute.port.page = kSourcePage;

    return attribute;
}

NetworkNodeLayout
trackLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_TRACK;
    layout.label = "Track";
    layout.description = "Makes curves of the tracks of a Tracker node over time: their positions, their errors and the "
                         "corners of their patterns.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetTrack.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSourcePage };
    layout.searchAliases = { "track", "tracker", "marker", "points" };
    layout.buildEffect = &CurveNetTrack::BuildEffect;

    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetTrackParamSource, kSourcePage, "",
                                              "The Tracker node whose tracks to read: Tracker1, or Group1.Tracker1 for a node "
                                              "in a group. A node is looked for beside this one first, then in each group "
                                              "around it, up to the project; app. in front looks in the project only. Renaming "
                                              "the node updates this text, and pasting or duplicating this node together with that "
                                              "node makes the copy name the pasted node. It cannot have an expression."),
        CurveNetGenerator::curveNameAttribute(kCurveNetTrackParamTracks, kSourcePage, "*",
                                              "The script names of the tracks to read, separated by spaces; * matches any run "
                                              "of characters and ? any one. track* reads every track whose name starts with "
                                              "track. A track disabled over the whole range makes no curves."),
        toggleAttribute(kCurveNetTrackParamPosition, true,
                        "Makes <track>_x and <track>_y, the position of each track: its center plus its offset."),
        toggleAttribute(kCurveNetTrackParamError, false,
                        "Makes <track>_error, the error of each track at each tracked frame."),
        toggleAttribute(kCurveNetTrackParamPattern, false,
                        "Makes <track>_patternTopLeft_x and _y, then patternTopRight, patternBtmRight and "
                        "patternBtmLeft, the corners of each track's pattern where the viewer draws them."),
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

// The parameters of a track a cook reads, the ones its curves depend on.
std::vector<KnobIPtr>
readKnobsOf(const TrackMarker& track)
{
    return {
        track.getCenterKnob(),
        track.getOffsetKnob(),
        track.getErrorKnob(),
        track.getEnabledKnob(),
        track.getPatternTopLeftKnob(),
        track.getPatternTopRightKnob(),
        track.getPatternBtmRightKnob(),
        track.getPatternBtmLeftKnob(),
    };
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct CurveNetTrack::Resolved {
    NodeWPtr source;
    std::string sourceName;

    // The tracks matched, in track table order, with their script names when matched.
    std::vector<std::pair<TrackMarkerWPtr, std::string>> tracks;
    std::string error;

    // Curve nodes of other networks driving what the tracks depend on.
    std::vector<NodeWPtr> cookDependencies;

    bool operator==(const Resolved& other) const
    {
        if ((source.lock() != other.source.lock()) || (sourceName != other.sourceName) || (error != other.error) || (tracks.size() != other.tracks.size()) || (cookDependencies.size() != other.cookDependencies.size())) {
            return false;
        }
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            if ((tracks[i].first.lock() != other.tracks[i].first.lock()) || (tracks[i].second != other.tracks[i].second)) {
                return false;
            }
        }
        for (std::size_t i = 0; i < cookDependencies.size(); ++i) {
            if (cookDependencies[i].lock() != other.cookDependencies[i].lock()) {
                return false;
            }
        }

        return true;
    }
};

// What a cook keeps alive. Nodes and tracks must not be destroyed on a worker, so only the main
// thread clears it: who drops the object itself last does not matter then.
struct CurveNetTrack::Pins {
    NodePtr node;
    std::vector<TrackMarkerPtr> tracks;

    void clear()
    {
        tracks.clear();
        node.reset();
    }
};

EffectInstance*
CurveNetTrack::BuildEffect(NodePtr node)
{
    return new CurveNetTrack(node);
}

CurveNetTrack::CurveNetTrack(NodePtr node)
    : CurveNetNode(node)
    , _hasExpression(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

CurveNetTrack::~CurveNetTrack()
{
    for (const QMetaObject::Connection& connection : _sourceConnections) {
        QObject::disconnect(connection);
    }
    if (_observer && qApp && !isMainThread()) {
        Node::HashMarkObserver* const observer = _observer.release();
        QMetaObject::invokeMethod(qApp, [observer]() { delete observer; }, Qt::QueuedConnection);
    }
}

void
CurveNetTrack::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetTrackParamSource);
    disableAnimation(kCurveNetTrackParamTracks);
    disableAnimation(kCurveNetTrackParamPosition);
    disableAnimation(kCurveNetTrackParamError);
    disableAnimation(kCurveNetTrackParamPattern);

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const source = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetTrackParamSource).get())) {
        source->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodePtr node = getNode();
    const NodeWPtr weak = node;
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr locked = weak.lock();
        const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
        if (CurveNetTrack* const track = dynamic_cast<CurveNetTrack*>(effect.get())) {
            track->refresh();
        }
    });
    const AppInstancePtr app = getApp();
    if (CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr) {
        _drivers = drivers->subscribe([weak](const std::vector<CurveNetKnobDrivers::Dimension>& changed) {
            const NodePtr locked = weak.lock();
            const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
            CurveNetTrack* const track = dynamic_cast<CurveNetTrack*>(effect.get());
            if (!track || !track->isProjectOpen()) {
                return;
            }
            for (const CurveNetKnobDrivers::Dimension& dimension : changed) {
                if (track->_searched.count(dimension) != 0) {
                    track->onDriversChanged();
                    break;
                }
            }
        });
    }
}

bool
CurveNetTrack::knobChanged(KnobI* k,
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
    if (k == getAttributeKnob(kCurveNetTrackParamSource).get()) {
        // Listeners of the tracks' parameters are told of every edit of them this way.
        if (reason != eValueChangedReasonSlaveRefresh) {
            resolve();
        }

        return true;
    }
    if (k == getAttributeKnob(kCurveNetTrackParamTracks).get()) {
        publish();

        return true;
    }

    return handled;
}

void
CurveNetTrack::onReadDependenciesChanged(const KnobIPtr& reader,
                                         int dimension,
                                         KnobReadDependencyChangeEnum change,
                                         const std::string& oldName,
                                         const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetTrackParamSource)) {
        CurveNetNode::onReadDependenciesChanged(reader, dimension, change, oldName, newName);

        return;
    }
    switch (change) {
    case eKnobReadDependencyRenamed:
    case eKnobReadDependencyRestored:
        followRename();
        resolve();
        break;
    case eKnobReadDependencyDeleted:
    case eKnobReadDependencyRefreshed:
        resolve();
        break;
    }
}

void
CurveNetTrack::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                             const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetTrackParamSource, false, oldNewScriptNames, pasted);
}

void
CurveNetTrack::resolve()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetTrackParamSource);
    if (!sourceKnob) {
        return;
    }
    std::string text;
    _resolveError.clear();
    _hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    if (_hasExpression) {
        _resolveError = "The parameter " + sourceKnob->getLabel() + " (" + sourceKnob->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetTrackParamSource, &text, &_resolveError)) {
        text.clear();
    }

    NodePtr found;
    if (_resolveError.empty() && !text.empty()) {
        found = CurveNetKnobPaths::findNodeByPath(getNode(), text);
        if (found && !found->isActivated()) {
            found.reset();
        }
        if (!found) {
            _resolveError = "There is no node named " + text;
        } else if (!found->getTrackerContext()) {
            _resolveError = found->getFullyQualifiedName() + " has no tracks";
        }
    }

    const NodePtr previous = _found.lock();
    _text.swap(text);
    _found = found;
    if (found != previous) {
        followSource();
    }
    publish();
}

CurveNetTrack::GraphStamp
CurveNetTrack::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

void
CurveNetTrack::publish()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetTrackParamSource);
    KnobHelper* const sourceHelper = dynamic_cast<KnobHelper*>(sourceKnob.get());
    if (!sourceHelper) {
        return;
    }
    const NodePtr found = _found.lock();
    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    resolved->error = _resolveError;
    if (found && resolved->error.empty()) {
        resolved->source = found;
        resolved->sourceName = found->getFullyQualifiedName();
        std::string pattern;
        if (!readText(kCurveNetTrackParamTracks, &pattern, &resolved->error)) {
            resolved->source.reset();
        } else if (const TrackerContextPtr context = found->getTrackerContext()) {
            std::vector<TrackMarkerPtr> markers;
            context->getAllMarkers(&markers);
            std::vector<std::string> names;
            for (const TrackMarkerPtr& marker : markers) {
                names.push_back(marker->getScriptName_mt_safe());
            }
            const std::vector<std::string> matched = matchCurveNames(pattern, names);
            const std::set<std::string> selected(matched.begin(), matched.end());
            for (std::size_t i = 0; i < markers.size(); ++i) {
                if (selected.count(names[i]) != 0) {
                    resolved->tracks.push_back(std::make_pair(TrackMarkerWPtr(markers[i]), names[i]));
                }
            }
        }
    }

    std::vector<std::pair<KnobIPtr, int>> told;
    for (const std::pair<TrackMarkerWPtr, std::string>& track : resolved->tracks) {
        if (const TrackMarkerPtr marker = track.first.lock()) {
            for (const KnobIPtr& knob : readKnobsOf(*marker)) {
                if (knob) {
                    told.push_back(std::make_pair(knob, -1));
                }
            }
        }
    }
    std::vector<std::pair<KnobIWPtr, int>> toldWeak(told.begin(), told.end());
    bool toldChanged = toldWeak.size() != _told.size();
    for (std::size_t i = 0; !toldChanged && (i < toldWeak.size()); ++i) {
        toldChanged = (toldWeak[i].first.lock() != _told[i].first.lock());
    }
    if (toldChanged) {
        _told.swap(toldWeak);
        CurveNetDependencySearch::noteToldReadsChanged();
    }

    // Only the matched tracks are searched: the Tracker's other tracks may be driven by this network.
    _searchedAt = currentGraphStamp();
    _searched.clear();
    if (!told.empty()) {
        const AppInstancePtr app = getApp();
        CurveNetDependencySearch cycles(getNode(), sourceKnob, app ? app->getCurveNetKnobDrivers() : nullptr);
        CurveNetDependencySearch::Cycle cycle;
        for (const std::pair<KnobIPtr, int>& dimension : told) {
            cycle = cycles.search(dimension.first, dimension.second);
            if (cycle.closure != CurveNetDependencySearch::Closure::None) {
                break;
            }
        }
        const std::string driver = cycles.isInNetwork() ? "this network" : "this node";
        switch (cycle.closure) {
        case CurveNetDependencySearch::Closure::Driven:
            resolved->error = cycle.path + " is driven by " + driver + ", which reads the tracks of " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::CurveNetRead:
            resolved->error = cycle.path + " reads " + driver + " through curveNet(), and " + driver + " reads the tracks of " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::Self:
            resolved->error = "Reading the tracks of " + resolved->sourceName + " forms a cycle: they depend on this node";
            break;
        case CurveNetDependencySearch::Closure::None:
            break;
        }
        _searched = cycles.takeReached();
        if (resolved->error.empty()) {
            for (const NodePtr& dependency : cycles.takeForeignDrivers()) {
                resolved->cookDependencies.push_back(dependency);
            }
        } else {
            resolved->source.reset();
            resolved->tracks.clear();
            told.clear();
        }
    }

    // A refused read must not fold into the hash it would close a cycle through.
    sourceHelper->setReadDependencies(0, told);

    const std::shared_ptr<const Resolved> previous = getResolved();
    if (!(*previous == *resolved)) {
        {
            std::lock_guard<std::mutex> k(_mutex);
            _resolved = resolved;
        }
        // After publishing: a cook that took the old object is dropped for this mark.
        if (const NodePtr node = getNode()) {
            node->markHashDirty();
        }
    }
}

void
CurveNetTrack::followSource()
{
    for (const QMetaObject::Connection& connection : _sourceConnections) {
        QObject::disconnect(connection);
    }
    _sourceConnections.clear();

    const NodePtr found = _found.lock();
    std::set<const Node*> followed;
    for (NodePtr node = found; node && followed.insert(node.get()).second; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        _sourceConnections.push_back(QObject::connect(node.get(), &Node::scriptNameChanged, this, [this]() {
            if (isProjectOpen()) {
                followRename();
                resolve();
            }
        }));
        if (node == found) {
            _sourceConnections.push_back(QObject::connect(node.get(), &Node::deactivated, this, [this]() {
                if (isProjectOpen()) {
                    resolve();
                }
            }));
            // A track added, removed or renamed changes what tracks matches.
            _sourceConnections.push_back(QObject::connect(node.get(), &Node::itemsChanged, this, [this]() {
                if (isProjectOpen()) {
                    publish();
                }
            }));
        }
    }
}

void
CurveNetTrack::onDriversChanged()
{
    // The signal that deletes or restores a node reaches its drivers and its parameters in either
    // order.
    if (isStale()) {
        followRename();
        resolve();
    } else {
        publish();
    }
}

bool
CurveNetTrack::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

bool
CurveNetTrack::isStale() const
{
    if (_text.empty() || _hasExpression) {
        return false;
    }
    NodePtr named = CurveNetKnobPaths::findNodeByPath(getNode(), _text);
    if (named && !named->isActivated()) {
        named.reset();
    }
    const NodePtr found = _found.lock();

    return (named != found) || (found && !found->isActivated());
}

void
CurveNetTrack::refresh()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetTrackParamSource);
    if (!sourceKnob || !isProjectOpen()) {
        return;
    }
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kCurveNetTrackParamSource, &text, &error)) {
        text.clear();
    }
    if ((hasExpression != _hasExpression) || (text != _text)) {
        resolve();

        return;
    }
    if (isStale()) {
        followRename();
        resolve();

        return;
    }
    if (!(currentGraphStamp() == _searchedAt)) {
        publish();
    }
}

void
CurveNetTrack::followRename()
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetTrackParamSource);
    KnobStringBase* const source = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!source || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetTrackParamSource, &text, &error) || (text != _text)) {
        return;
    }
    const std::string renamed = CurveNetKnobPaths::followNodeRename(getNode(), text, _found.lock());
    if (renamed != text) {
        source->setValue(renamed);
    }
}

std::shared_ptr<const CurveNetTrack::Resolved>
CurveNetTrack::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
CurveNetTrack::appendToldReads(const KnobI& knob,
                               std::vector<std::pair<KnobIPtr, int>>* dimensions,
                               std::vector<NodePtr>* /*nodes*/) const
{
    if (&knob != getAttributeKnob(kCurveNetTrackParamSource).get()) {
        return;
    }
    for (const std::pair<KnobIWPtr, int>& told : _told) {
        if (const KnobIPtr locked = told.first.lock()) {
            dimensions->push_back(std::make_pair(locked, told.second));
        }
    }
}

void
CurveNetTrack::appendNodeContentHash(ContentHasher& h) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();

    h.appendString(resolved->error);
    h.appendString(resolved->sourceName);
    h.appendU64(resolved->tracks.size());
    for (const std::pair<TrackMarkerWPtr, std::string>& track : resolved->tracks) {
        h.appendString(track.second);
    }
}

void
CurveNetTrack::appendCookDependencies(std::vector<NodePtr>* nodes) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    for (const NodeWPtr& weak : resolved->cookDependencies) {
        if (const NodePtr dependency = weak.lock()) {
            nodes->push_back(dependency);
        }
    }
}

void
CurveNetTrack::quitBackgroundWork(bool blocking)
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
CurveNetTrack::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (!resolved->error.empty()) {
        *error = resolved->error;

        return false;
    }
    if (resolved->sourceName.empty()) {
        return true;
    }

    double position = 0.;
    double errorCurve = 0.;
    double pattern = 0.;
    if (!readValue(kCurveNetTrackParamPosition, &position, error) || !readValue(kCurveNetTrackParamError, &errorCurve, error) || !readValue(kCurveNetTrackParamPattern, &pattern, error)) {
        return false;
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

    // Each goes straight into pins: a local reference could be the last one here.
    pins->node = resolved->source.lock();
    if (!pins->node) {
        *error = "There is no node named " + resolved->sourceName;

        return false;
    }
    for (const std::pair<TrackMarkerWPtr, std::string>& track : resolved->tracks) {
        pins->tracks.push_back(track.first.lock());
    }

    static const char* const cornerNames[4] = { "_patternTopLeft_", "_patternTopRight_", "_patternBtmRight_", "_patternBtmLeft_" };
    const std::size_t count = context.sampleCount();
    for (std::size_t t = 0; t < pins->tracks.size(); ++t) {
        const TrackMarkerPtr& track = pins->tracks[t];
        const std::string& name = resolved->tracks[t].second;
        if (!track) {
            *error = "There is no track named " + name + " in " + resolved->sourceName;

            return false;
        }
        const auto sample = [&](const KnobIPtr& knob, int dimension, CurveNetKnobValues* values) {
            return sampleKnob(context, knob, dimension, values, error);
        };

        CurveNetKnobValues enabled;
        if (!sample(track->getEnabledKnob(), 0, &enabled)) {
            return false;
        }
        bool everEnabled = false;
        for (std::size_t i = 0; (i < count) && !everEnabled; ++i) {
            everEnabled = enabled[i] != 0.;
        }
        if (!everEnabled) {
            continue;
        }

        CurveNetKnobValues centerX, centerY, offsetX, offsetY;
        if (!sample(track->getCenterKnob(), 0, &centerX) || !sample(track->getCenterKnob(), 1, &centerY) || !sample(track->getOffsetKnob(), 0, &offsetX) || !sample(track->getOffsetKnob(), 1, &offsetY)) {
            return false;
        }
        const auto add = [&](const std::string& curveName, std::vector<double>&& samples) -> bool {
            CurveNetDescription curve = context.describeCurve(curveName);
            curve.samples = std::move(samples);

            return out->addCurve(std::move(curve), error);
        };
        const auto addPoint = [&](const std::string& prefix, const CurveNetKnobValues* cornerX, const CurveNetKnobValues* cornerY) -> bool {
            std::vector<double> xs(count);
            std::vector<double> ys(count);
            for (std::size_t i = 0; i < count; ++i) {
                xs[i] = centerX[i] + offsetX[i] + (cornerX ? (*cornerX)[i] : 0.);
                ys[i] = centerY[i] + offsetY[i] + (cornerY ? (*cornerY)[i] : 0.);
            }

            return add(prefix + "x", std::move(xs)) && add(prefix + "y", std::move(ys));
        };

        if ((position != 0.) && !addPoint(name + "_", nullptr, nullptr)) {
            return false;
        }
        if (errorCurve != 0.) {
            CurveNetKnobValues values;
            if (!sample(track->getErrorKnob(), 0, &values)) {
                return false;
            }
            std::vector<double> samples(count);
            for (std::size_t i = 0; i < count; ++i) {
                samples[i] = values[i];
            }
            if (!add(name + "_error", std::move(samples))) {
                return false;
            }
        }
        if (pattern != 0.) {
            const KnobIPtr corners[4] = { track->getPatternTopLeftKnob(), track->getPatternTopRightKnob(), track->getPatternBtmRightKnob(), track->getPatternBtmLeftKnob() };
            for (int c = 0; c < 4; ++c) {
                CurveNetKnobValues cornerX, cornerY;
                if (!sample(corners[c], 0, &cornerX) || !sample(corners[c], 1, &cornerY) || !addPoint(name + cornerNames[c], &cornerX, &cornerY)) {
                    return false;
                }
            }
        }
        context.setProgress((double)(t + 1) / (double)pins->tracks.size());
    }

    return true;
}

void
registerCurveNetTrackPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(trackLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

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

#include "CurveNetCamera.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <list>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSceneRead.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kCameraPage = "Camera";

const char* const kRotateOrders[] = { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" };

NetworkAttribute
plainAttribute(const std::string& name,
               const std::string& page,
               NetworkKnobKind kind,
               const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = page;
    attribute.knob = kind;
    attribute.dimensions = 1;
    attribute.defaults.assign(1, 0.);
    attribute.port.attribute = name;
    attribute.port.page = page;

    return attribute;
}

NetworkNodeLayout
cameraLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_CAMERA;
    layout.label = "Camera";
    layout.description = "Makes curves of a scene camera over time, in world space: its translation, rotation and "
                         "scale, its lens in millimetres and its clipping range. Parent transforms and cameras read "
                         "from files are included.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetCamera.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kCameraPage };
    layout.searchAliases = { "camera", "lens", "focal length", "camera transform" };
    layout.buildEffect = &CurveNetCamera::BuildEffect;

    NetworkAttribute rotateOrder = plainAttribute(kCurveNetCameraParamRotateOrder, kCameraPage, NetworkKnobKind::Choice,
                                                  "The order the rotate curves are applied in. They are unwrapped from frame "
                                                  "to frame, so that they never jump by a full turn.");
    for (const char* order : kRotateOrders) {
        NetworkChoice choice;
        choice.id = order;
        choice.label = order;
        choice.value = order;
        rotateOrder.choices.push_back(choice);
    }
    rotateOrder.defaultChoice = 0;

    layout.attributes = {
        CurveNetSourceReader::sourceAttribute(kCameraPage),
        CurveNetSourceReader::cameraAttribute(kCameraPage),
        rotateOrder,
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

// A node or effect must not be destroyed on a worker.
void
releaseOnMainThread(NodePtr* node,
                    EffectInstancePtr* effect)
{
    if (!qApp || isMainThread()) {
        effect->reset();
        node->reset();

        return;
    }
    NodePtr heldNode;
    EffectInstancePtr heldEffect;
    heldNode.swap(*node);
    heldEffect.swap(*effect);
    QMetaObject::invokeMethod(qApp, [heldNode, heldEffect]() mutable {
        heldEffect.reset();
        heldNode.reset(); }, Qt::QueuedConnection);
}

std::array<double, 3>
rowOf(const std::array<double, 16>& m,
      int row)
{
    return { m[row * 4], m[row * 4 + 1], m[row * 4 + 2] };
}

double
lengthOf(const std::array<double, 3>& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

NetworkAttribute
CurveNetSourceReader::sourceAttribute(const std::string& page)
{
    return CurveNetGenerator::curveNameAttribute(kCurveNetCameraParamSource, page, "",
                                                 "The scene node whose camera is read: Camera1, or Group1.Camera1 for a node "
                                                 "in a group. A node is looked for beside this one first, then in each group "
                                                 "around it, up to the project; app. in front looks in the project only. "
                                                 "Renaming the node updates this text, and pasting or duplicating this node "
                                                 "together with that node makes the copy name the pasted node. It cannot have an "
                                                 "expression.");
}

NetworkAttribute
CurveNetSourceReader::cameraAttribute(const std::string& page)
{
    return plainAttribute(kCurveNetCameraParamCamera, page, NetworkKnobKind::Choice,
                          "The camera of the source's scene to read, by prim path. Until one is picked, the first "
                          "camera of the scene is read.");
}

struct CurveNetSourceReader::Resolved {
    NodeWPtr source;
    std::string sourceName;
    std::string cameraPath;
    std::string error;

    // Curve nodes of other networks driving what the source's scene depends on.
    std::vector<NodeWPtr> cookDependencies;

    bool operator==(const Resolved& other) const
    {
        if ((source.lock() != other.source.lock()) || (sourceName != other.sourceName) || (cameraPath != other.cameraPath) || (error != other.error) || (cookDependencies.size() != other.cookDependencies.size())) {
            return false;
        }
        for (std::size_t i = 0; i < cookDependencies.size(); ++i) {
            if (cookDependencies[i].lock() != other.cookDependencies[i].lock()) {
                return false;
            }
        }

        return true;
    }
};

// What a cook keeps alive. A node must not be destroyed on a worker, so only the main thread
// clears it: who drops the object itself last does not matter then.
struct CurveNetSourceReader::Pins {
    NodePtr node;
    EffectInstancePtr effect;

    void clear()
    {
        effect.reset();
        node.reset();
    }
};

CurveNetSourceReader::CurveNetSourceReader(NodePtr node,
                                           SourceKind kind)
    : CurveNetNode(node)
    , _kind(kind)
    , _hasExpression(false)
    , _populating(false)
    , _menuHash(0)
    , _menuRefreshPending(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

CurveNetSourceReader::~CurveNetSourceReader()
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
CurveNetSourceReader::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetCameraParamSource);
    disableAnimation(kCurveNetCameraParamCamera);

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const source = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetCameraParamSource).get())) {
        source->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodePtr node = getNode();
    const NodeWPtr weak = node;
    _cameraMenu.setRerun([weak]() {
        const NodePtr locked = weak.lock();
        const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
        CurveNetSourceReader* const reader = dynamic_cast<CurveNetSourceReader*>(effect.get());

        return reader ? reader->refreshCameraMenu() : std::shared_ptr<SceneMenuJob>();
    });
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr locked = weak.lock();
        const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
        if (CurveNetSourceReader* const reader = dynamic_cast<CurveNetSourceReader*>(effect.get())) {
            reader->refresh();
        }
    });
    const AppInstancePtr app = getApp();
    if (CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr) {
        _drivers = drivers->subscribe([weak](const std::vector<CurveNetKnobDrivers::Dimension>& changed) {
            const NodePtr locked = weak.lock();
            const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
            CurveNetSourceReader* const reader = dynamic_cast<CurveNetSourceReader*>(effect.get());
            if (!reader || !reader->isProjectOpen()) {
                return;
            }
            for (const CurveNetKnobDrivers::Dimension& dimension : changed) {
                if (reader->_searched.count(dimension) != 0) {
                    reader->onDriversChanged();
                    break;
                }
            }
        });
    }
}

bool
CurveNetSourceReader::knobChanged(KnobI* k,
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
    if (k == getAttributeKnob(kCurveNetCameraParamSource).get()) {
        // The source's metadata readers are told of every edit upstream of it this way.
        if (reason != eValueChangedReasonSlaveRefresh) {
            resolve();
        }

        return true;
    }
    if (k == getAttributeKnob(kCurveNetCameraParamCamera).get()) {
        if (!_populating) {
            publish();
        }

        return true;
    }

    return handled;
}

void
CurveNetSourceReader::onReadDependenciesChanged(const KnobIPtr& reader,
                                                int dimension,
                                                KnobReadDependencyChangeEnum change,
                                                const std::string& oldName,
                                                const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetCameraParamSource)) {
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
CurveNetSourceReader::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                                    const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetCameraParamSource, false, oldNewScriptNames, pasted);
}

void
CurveNetSourceReader::resolve()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetCameraParamSource);
    if (!sourceKnob) {
        return;
    }
    std::string text;
    _resolveError.clear();
    _hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    if (_hasExpression) {
        _resolveError = "The parameter " + sourceKnob->getLabel() + " (" + sourceKnob->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetCameraParamSource, &text, &_resolveError)) {
        text.clear();
    }

    NodePtr found;
    if (_resolveError.empty() && !text.empty()) {
        found = CurveNetKnobPaths::findNodeByPath(getNode(), text);
        if (found && !found->isActivated()) {
            found.reset();
        }
        const EffectInstancePtr effect = found ? found->getEffectInstance() : EffectInstancePtr();
        if (!found) {
            _resolveError = "There is no node named " + text;
        } else if ((found == getNode()) || !effect || dynamic_cast<CurveNetCookable*>(effect.get())) {
            _resolveError = found->getFullyQualifiedName() + ((_kind == SourceKind::Scene) ? " has no scene" : " has no geometry");
        } else if ((_kind == SourceKind::Scene) && !effect->producesSceneData()) {
            _resolveError = found->getFullyQualifiedName() + " has no scene";
        } else if ((_kind == SourceKind::Geometry) && !effect->producesGeometryData()) {
            _resolveError = found->getFullyQualifiedName() + " has no geometry";
        }
    }

    const NodePtr previous = _found.lock();
    _text.swap(text);
    _found = found;
    if (found != previous) {
        CurveNetDependencySearch::noteToldReadsChanged();
        followSource();
    }
    publish();
    scheduleCameraMenuRefresh(found != previous);
}

CurveNetSourceReader::GraphStamp
CurveNetSourceReader::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

std::string
CurveNetSourceReader::chosenCamera() const
{
    KnobChoice* const camera = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetCameraParamCamera).get());

    return camera ? camera->getActiveEntry().id : std::string();
}

void
CurveNetSourceReader::publish()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetCameraParamSource);
    if (!sourceKnob) {
        return;
    }
    const NodePtr found = _found.lock();
    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    resolved->error = _resolveError;
    resolved->cameraPath = chosenCamera();
    _searchedAt = currentGraphStamp();
    _searched.clear();
    if (found && resolved->error.empty()) {
        resolved->source = found;
        resolved->sourceName = found->getFullyQualifiedName();

        const AppInstancePtr app = getApp();
        CurveNetDependencySearch cycles(getNode(), sourceKnob, app ? app->getCurveNetKnobDrivers() : nullptr);
        const CurveNetDependencySearch::Cycle cycle = cycles.searchNode(found);
        const std::string driver = cycles.isInNetwork() ? "this network" : "this node";
        switch (cycle.closure) {
        case CurveNetDependencySearch::Closure::Driven:
            resolved->error = cycle.path + " is driven by " + driver + ", which reads " + readWhat() + " " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::CurveNetRead:
            resolved->error = cycle.path + " reads " + driver + " through curveNet(), and " + driver + " reads " + readWhat() + " " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::Self:
            resolved->error = std::string("Reading ") + readWhat() + " " + resolved->sourceName + " forms a cycle: it depends on this node";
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
        }
    }

    readFrom(resolved->error.empty() ? resolved->source.lock() : NodePtr());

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
CurveNetSourceReader::readFrom(const NodePtr& source)
{
    const NodePtr previous = _readSource.lock();
    if (previous == source) {
        return;
    }
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetCameraParamSource);
    if (previous) {
        previous->removeMetadataReader(sourceKnob.get(), 0);
    }
    if (source) {
        source->addMetadataReader(sourceKnob, 0);
    }
    _readSource = source;
}

void
CurveNetSourceReader::followSource()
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
        }
    }
}

void
CurveNetSourceReader::onDriversChanged()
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
CurveNetSourceReader::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

bool
CurveNetSourceReader::isStale() const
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
CurveNetSourceReader::refresh()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetCameraParamSource);
    if (!sourceKnob || !isProjectOpen()) {
        return;
    }
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kCurveNetCameraParamSource, &text, &error)) {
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
    // The cameras an edit upstream gave or took away.
    scheduleCameraMenuRefresh(false);
}

void
CurveNetSourceReader::followRename()
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetCameraParamSource);
    KnobStringBase* const source = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!source || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetCameraParamSource, &text, &error) || (text != _text)) {
        return;
    }
    const std::string renamed = CurveNetKnobPaths::followNodeRename(getNode(), text, _found.lock());
    if (renamed != text) {
        source->setValue(renamed);
    }
}

bool
CurveNetSourceReader::hasCameraMenu() const
{
    return bool(getAttributeKnob(kCurveNetCameraParamCamera));
}

const char*
CurveNetSourceReader::readWhat() const
{
    return (_kind == SourceKind::Scene) ? "the camera of" : "the geometry of";
}

void
CurveNetSourceReader::scheduleCameraMenuRefresh(bool force)
{
    if (!hasCameraMenu()) {
        return;
    }
    const NodePtr found = _resolveError.empty() ? _found.lock() : NodePtr();
    const U64 hash = found ? found->getStoredContentHash() : 0;
    if (!force && (found == _menuSource.lock()) && (hash == _menuHash)) {
        return;
    }
    _menuSource = found;
    _menuHash = hash;
    if (_menuRefreshPending.exchange(true)) {
        return;
    }
    // Hash marks fire mid-recompute of a hash, before the upstream scene settled.
    const NodeWPtr weak = getNode();
    QMetaObject::invokeMethod(this, [this, weak]() {
        _menuRefreshPending = false;
        if (weak.lock() && isProjectOpen()) {
            (void)refreshCameraMenu();
        } }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
CurveNetSourceReader::refreshCameraMenu()
{
    if (!hasCameraMenu()) {
        return std::shared_ptr<SceneMenuJob>();
    }
    const NodePtr found = _resolveError.empty() ? _found.lock() : NodePtr();
    const EffectInstancePtr source = found ? found->getEffectInstance() : EffectInstancePtr();
    bool noViewer = false;
    const SceneEvaluationContext context = _cameraMenu.getContext(source ? source.get() : this, &noViewer);
    const double time = getCurrentTime();
    SceneMenuRefresh::WorkFunc work = [weakSource = EffectInstanceWPtr(source), time](const SceneMenuJob& job,
                                                                                      SceneMenuJob::Result* result) {
        result->lists.resize(1);
        EffectInstancePtr effect = weakSource.lock();
        NodePtr node = effect ? effect->getNode() : NodePtr();
        ScenePayload scene;
        std::string error;
        // The cook looks for its camera among every payload, so the menu lists what it can read.
        if (node && evaluateCurveNetScene(node, time, job.getAbortInfo(), &scene, &error) && !job.isCancelled()) {
            result->lists[0] = GeoCameraProjection::cameraPaths(scene, SceneLoadSet::everything());
        }
        releaseOnMainThread(&node, &effect);
    };

    return _cameraMenu.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { (void)applyCameraMenu(job); });
}

bool
CurveNetSourceReader::applyCameraMenu(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_cameraMenu.take(job)) {
        return false;
    }
    KnobChoice* const camera = dynamic_cast<KnobChoice*>(getAttributeKnob(kCurveNetCameraParamCamera).get());
    if (!camera) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    std::vector<ChoiceOption> options;
    if (!result.lists.empty()) {
        for (const std::string& path : result.lists[0]) {
            options.push_back(ChoiceOption(path, path, std::string()));
        }
    }
    // A camera the scene no longer has stays chosen, and the cook names it.
    const std::string active = camera->getActiveEntry().id;
    if (!active.empty() && (std::find_if(options.begin(), options.end(), [&active](const ChoiceOption& other) { return other.id == active; }) == options.end())) {
        options.push_back(ChoiceOption(active, active, std::string()));
    }
    // Repopulating an unchanged menu would move the hash and come back here.
    const std::vector<ChoiceOption> current = camera->getEntries_mt_safe();
    bool same = current.size() == options.size();
    for (std::size_t i = 0; same && (i < options.size()); ++i) {
        same = current[i].id == options[i].id;
    }
    if (!same) {
        _populating = true;
        (void)camera->populateChoices(options);
        _populating = false;
        publish();
    }

    return true;
}

std::shared_ptr<const CurveNetSourceReader::Resolved>
CurveNetSourceReader::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
CurveNetSourceReader::appendToldReads(const KnobI& knob,
                                      std::vector<std::pair<KnobIPtr, int>>* /*dimensions*/,
                                      std::vector<NodePtr>* nodes) const
{
    if (&knob != getAttributeKnob(kCurveNetCameraParamSource).get()) {
        return;
    }
    if (const NodePtr found = _found.lock()) {
        nodes->push_back(found);
    }
}

void
CurveNetSourceReader::appendNodeContentHash(ContentHasher& h) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();

    h.appendString(resolved->error);
    h.appendString(resolved->sourceName);
    h.appendString(resolved->cameraPath);

    // Being the source's metadata reader only marks this node when the source moves; the hash
    // itself must move too, or the scheduler keeps the set cooked from the old scene.
    const NodePtr source = resolved->source.lock();
    h.appendBool(bool(source));
    if (source) {
        h.appendU64(source->getStoredContentHash());
    }
}

void
CurveNetSourceReader::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    CurveNetNode::appendExtraHashSources(sources);
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (const NodePtr source = resolved->source.lock()) {
        sources->push_back(source);
    }
}

void
CurveNetSourceReader::appendCookDependencies(std::vector<NodePtr>* nodes) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    for (const NodeWPtr& weak : resolved->cookDependencies) {
        if (const NodePtr dependency = weak.lock()) {
            nodes->push_back(dependency);
        }
    }
}

void
CurveNetSourceReader::quitBackgroundWork(bool blocking)
{
    CurveNetNode::quitBackgroundWork(blocking);
    _cameraMenu.quit(blocking);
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
CurveNetSourceReader::checkSource(bool* named,
                                  std::string* error) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (!resolved->error.empty()) {
        *error = resolved->error;

        return false;
    }
    *named = !resolved->sourceName.empty();

    return true;
}

bool
CurveNetSourceReader::runOnSource(const CurveNetCookContext& context,
                                  const SourceWork& work,
                                  std::string* error)
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (!resolved->error.empty()) {
        *error = resolved->error;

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
    pins->effect = pins->node ? pins->node->getEffectInstance() : EffectInstancePtr();
    if (!pins->effect) {
        *error = "There is no node named " + resolved->sourceName;

        return false;
    }

    const NodePtr& source = pins->node;
    const std::string& cameraPath = resolved->cameraPath;

    return runCurveNetCookWork(context, [&](const AbortableRenderInfoPtr& abortInfo, std::string* workError) { return work(source, cameraPath, abortInfo, workError); }, error);
}

bool
CurveNetSourceReader::readCameraFrames(const CurveNetCookContext& context,
                                       const std::vector<double>& frames,
                                       const FrameRead& read,
                                       std::string* error)
{
    const std::size_t count = frames.size();

    return runOnSource(context, [&](const NodePtr& source, const std::string& cameraPath, const AbortableRenderInfoPtr& abortInfo, std::string* workError) {
        for (std::size_t i = 0; i < count; ++i) {
            if (abortInfo->isAborted()) {
                return false;
            }
            ScenePayload scene;
            if (!evaluateCurveNetScene(source, frames[i], abortInfo, &scene, workError) || !read(i, frames[i], scene, cameraPath, workError)) {
                return false;
            }
            context.setProgress((double)(i + 1) / (double)count);
        }

        return true; }, error);
}

bool
CurveNetSourceReader::readGeometryFrames(const CurveNetCookContext& context,
                                         const std::vector<double>& frames,
                                         const GeometryRead& read,
                                         std::string* error)
{
    const std::size_t count = frames.size();

    return runOnSource(context, [&](const NodePtr& source, const std::string& /*cameraPath*/, const AbortableRenderInfoPtr& abortInfo, std::string* workError) {
        for (std::size_t i = 0; i < count; ++i) {
            if (abortInfo->isAborted()) {
                return false;
            }
            GeoDetailConstPtr detail;
            if (!evaluateCurveNetGeometry(source, frames[i], abortInfo, &detail, workError) || !read(i, frames[i], *detail, abortInfo, workError)) {
                return false;
            }
            context.setProgress((double)(i + 1) / (double)count);
        }

        return true; }, error);
}

EffectInstance*
CurveNetCamera::BuildEffect(NodePtr node)
{
    return new CurveNetCamera(node);
}

CurveNetCamera::CurveNetCamera(NodePtr node)
    : CurveNetSourceReader(node, SourceKind::Scene)
{
}

CurveNetCamera::~CurveNetCamera()
{
}

void
CurveNetCamera::initializeKnobs()
{
    CurveNetSourceReader::initializeKnobs();
    disableAnimation(kCurveNetCameraParamRotateOrder);
}

std::array<double, 3>
CurveNetCamera::decomposeRotation(const std::array<double, 9>& rotation,
                                  int rotateOrder,
                                  const std::array<double, 3>& hint)
{
    const char* const order = kRotateOrders[((rotateOrder >= 0) && (rotateOrder < 6)) ? rotateOrder : 0];
    const int i = order[0] - 'X';
    const int j = order[1] - 'X';
    const int k = order[2] - 'X';
    // In column-vector terms the rotation is Rk Rj Ri, and r(a, b) is its element at row a,
    // column b: the transpose of the row-vector matrix.
    const auto r = [&rotation](int a, int b) {
        return rotation[b * 3 + a];
    };
    // +1 when the order is a cyclic permutation of XYZ.
    const double s = ((j - i + 3) % 3 == 1) ? 1. : -1.;
    const double sinB = std::min(1., std::max(-1., -s * r(k, i)));
    double a, b, c;
    b = std::asin(sinB);
    if (std::abs(r(k, i)) < 1. - 1e-10) {
        a = std::atan2(s * r(k, j), r(k, k));
        c = std::atan2(s * r(j, i), r(i, i));
    } else {
        // Gimbal lock: only the sum or difference of the outer angles is defined.
        c = 0.;
        a = std::atan2(-s * r(j, k), r(j, j));
    }
    const double toDegrees = 180. / M_PI;
    // Two sets of angles give each rotation: (a, b, c) and (a + 180, 180 - b, c + 180).
    std::array<double, 3> candidates[2];
    candidates[0][i] = a * toDegrees;
    candidates[0][j] = b * toDegrees;
    candidates[0][k] = c * toDegrees;
    candidates[1][i] = a * toDegrees + 180.;
    candidates[1][j] = 180. - b * toDegrees;
    candidates[1][k] = c * toDegrees + 180.;
    std::array<double, 3> best = candidates[0];
    double bestDistance = -1.;
    for (std::array<double, 3>& candidate : candidates) {
        double distance = 0.;
        for (int axis = 0; axis < 3; ++axis) {
            candidate[axis] += 360. * std::round((hint[axis] - candidate[axis]) / 360.);
            distance += std::abs(candidate[axis] - hint[axis]);
        }
        if ((bestDistance < 0.) || (distance < bestDistance)) {
            best = candidate;
            bestDistance = distance;
        }
    }

    return best;
}

bool
CurveNetCamera::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    bool named = false;
    if (!checkSource(&named, error)) {
        return false;
    }
    if (!named) {
        return true;
    }
    double rotateOrder = 0.;
    if (!readValue(kCurveNetCameraParamRotateOrder, &rotateOrder, error)) {
        return false;
    }
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    // The lens is held in tenths of a scene unit, which is 100 x metersPerUnit millimetres.
    const double millimetres = 100. * (project ? project->getProjectMetersPerUnit() : 0.01);

    static const char* const kNames[] = {
        "translate_x",
        "translate_y",
        "translate_z",
        "rotate_x",
        "rotate_y",
        "rotate_z",
        "scale_x",
        "scale_y",
        "scale_z",
        "focalLength",
        "horizontalAperture",
        "verticalAperture",
        "horizontalApertureOffset",
        "verticalApertureOffset",
        "near",
        "far",
    };
    const std::size_t curveCount = sizeof(kNames) / sizeof(kNames[0]);
    const std::size_t count = context.sampleCount();
    std::vector<std::vector<double>> values(curveCount, std::vector<double>(count, 0.));
    std::vector<double> frames(count);
    for (std::size_t i = 0; i < count; ++i) {
        frames[i] = context.sampleFrame(i);
    }

    const double fps = context.fps();
    std::array<double, 3> previous { 0., 0., 0. };
    const FrameRead read = [&](std::size_t i, double frame, const ScenePayload& scene, const std::string& cameraPath, std::string* readError) {
        const SceneLoadSetPtr everything = SceneLoadSet::everything();
        std::string usedPath;
        GeoPinCamera lens;
        std::array<double, 2> clipping { 0., 0. };
        if (!GeoCameraProjection::pinholeCamera(scene, cameraPath, frame, fps, &lens, &usedPath, readError, everything, &clipping)) {
            *readError = "The camera does not read at frame " + std::to_string(frame) + ": " + *readError;

            return false;
        }
        // cameraMatrices() goes through a GfFrustum, which keeps only position and rotation, so
        // the scale of the camera and its parents comes from the full world-to-camera matrix.
        const std::optional<GeoMatrix4> columnCameraToWorld = geoMatrixInverse(lens.worldToCamera);
        if (!columnCameraToWorld) {
            *readError = "The transform of " + usedPath + " is singular at frame " + std::to_string(frame) + ".";

            return false;
        }
        std::array<double, 16> cameraToWorld;
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                cameraToWorld[(std::size_t)(r * 4 + c)] = (*columnCameraToWorld)[(std::size_t)(c * 4 + r)];
            }
        }

        std::array<std::array<double, 3>, 3> rows;
        std::array<double, 3> scale;
        for (int r = 0; r < 3; ++r) {
            rows[r] = rowOf(cameraToWorld, r);
            scale[r] = lengthOf(rows[r]);
        }
        const double determinant = rows[0][0] * (rows[1][1] * rows[2][2] - rows[1][2] * rows[2][1]) - rows[0][1] * (rows[1][0] * rows[2][2] - rows[1][2] * rows[2][0]) + rows[0][2] * (rows[1][0] * rows[2][1] - rows[1][1] * rows[2][0]);
        // A mirrored camera is read as a negative X scale.
        if (determinant < 0.) {
            scale[0] = -scale[0];
        }
        std::array<double, 9> rotation;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                rotation[r * 3 + c] = (scale[r] != 0.) ? rows[r][c] / scale[r] : ((r == c) ? 1. : 0.);
            }
        }
        const std::array<double, 3> rotate = decomposeRotation(rotation, (int)rotateOrder, previous);
        previous = rotate;

        const double row[] = {
            cameraToWorld[12],
            cameraToWorld[13],
            cameraToWorld[14],
            rotate[0],
            rotate[1],
            rotate[2],
            scale[0],
            scale[1],
            scale[2],
            lens.focalLength * millimetres,
            lens.horizontalAperture * millimetres,
            lens.verticalAperture * millimetres,
            lens.horizontalApertureOffset * millimetres,
            lens.verticalApertureOffset * millimetres,
            clipping[0],
            clipping[1],
        };
        for (std::size_t c = 0; c < curveCount; ++c) {
            values[c][i] = row[c];
        }

        return true;
    };
    if (!readCameraFrames(context, frames, read, error)) {
        return false;
    }

    for (std::size_t c = 0; c < curveCount; ++c) {
        CurveNetDescription curve = context.describeCurve(kNames[c]);
        curve.samples = std::move(values[c]);
        if (!out->addCurve(std::move(curve), error)) {
            return false;
        }
    }

    return !context.isCancelled();
}

void
registerCurveNetCameraPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(cameraLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

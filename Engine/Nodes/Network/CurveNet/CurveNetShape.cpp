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

#include "CurveNetShape.h"

#include <algorithm>
#include <cstddef>
#include <list>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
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
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"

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
shapeLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_SHAPE;
    layout.label = "Shape";
    layout.description = "Makes curves of the shapes of a Roto, RotoPaint or SplineWarp node over time: the positions of "
                         "their control points, tangent handles and feather points, and their centres.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetShape.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSourcePage };
    layout.searchAliases = { "shape", "roto", "bezier", "spline", "points" };
    layout.buildEffect = &CurveNetShape::BuildEffect;

    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetShapeParamSource, kSourcePage, "",
                                              "The Roto, RotoPaint or SplineWarp node whose shapes to read: Roto1, or "
                                              "Group1.Roto1 for a node in a group. A node is looked for beside this one first, "
                                              "then in each group around it, up to the project; app. in front looks in the "
                                              "project only. Renaming the node updates this text, and pasting or duplicating this "
                                              "node together with that node makes the copy name the pasted node. It cannot have an "
                                              "expression."),
        CurveNetGenerator::curveNameAttribute(kCurveNetShapeParamShapes, kSourcePage, "*",
                                              "The script names of the shapes to read, separated by spaces; * matches any run "
                                              "of characters and ? any one. Bezier* reads every shape whose name starts with "
                                              "Bezier."),
        toggleAttribute(kCurveNetShapeParamPoints, true,
                        "Makes <shape>_p<i>_x and <shape>_p<i>_y, the position of each control point i, counted from 0."),
        toggleAttribute(kCurveNetShapeParamTangents, false,
                        "Makes <shape>_lt<i>_x, _y and <shape>_rt<i>_x, _y, the positions of the left and right "
                        "tangent handles of each control point."),
        toggleAttribute(kCurveNetShapeParamFeather, false,
                        "Makes <shape>_f<i>_x and <shape>_f<i>_y, the position of each feather point. SplineWarp "
                        "shapes have no feather, so make none."),
        toggleAttribute(kCurveNetShapeParamCenter, false,
                        "Makes <shape>_center_x and <shape>_center_y, the mean of the shape's control points."),
        CurveNetGenerator::choiceAttribute(kCurveNetShapeParamSpace, kSourcePage, { "local", "transformed" },
                                           (int)CurveNetShapeSpace::Local,
                                           "Local reads the points as they are keyed; Transformed applies the shape's "
                                           "transform, its layers' and its node's, as the viewer draws the shape."),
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

// The curves of one point: x then y, for each sample.
struct PointCurves {
    std::string name;
    std::vector<double> x;
    std::vector<double> y;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct CurveNetShape::Resolved {
    NodeWPtr source;
    std::string sourceName;

    // The shapes matched, in render order, with their script names when matched.
    std::vector<std::pair<BezierWPtr, std::string>> shapes;
    std::string error;

    // A SplineWarp keeps feather points it never uses.
    bool hasFeather = true;

    // Curve nodes of other networks driving what the shapes depend on.
    std::vector<NodeWPtr> cookDependencies;

    bool operator==(const Resolved& other) const
    {
        if ((source.lock() != other.source.lock()) || (sourceName != other.sourceName) || (error != other.error) || (hasFeather != other.hasFeather) || (shapes.size() != other.shapes.size()) || (cookDependencies.size() != other.cookDependencies.size())) {
            return false;
        }
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            if ((shapes[i].first.lock() != other.shapes[i].first.lock()) || (shapes[i].second != other.shapes[i].second)) {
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

// What a cook keeps alive. Nodes and shapes must not be destroyed on a worker, so only the main
// thread clears it: who drops the object itself last does not matter then.
struct CurveNetShape::Pins {
    NodePtr node;
    std::vector<BezierPtr> shapes;

    void clear()
    {
        shapes.clear();
        node.reset();
    }
};

EffectInstance*
CurveNetShape::BuildEffect(NodePtr node)
{
    return new CurveNetShape(node);
}

CurveNetShape::CurveNetShape(NodePtr node)
    : CurveNetNode(node)
    , _hasExpression(false)
    , _resolved(std::make_shared<const Resolved>())
{
}

CurveNetShape::~CurveNetShape()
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
CurveNetShape::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetShapeParamSource);
    disableAnimation(kCurveNetShapeParamShapes);
    disableAnimation(kCurveNetShapeParamPoints);
    disableAnimation(kCurveNetShapeParamTangents);
    disableAnimation(kCurveNetShapeParamFeather);
    disableAnimation(kCurveNetShapeParamCenter);
    disableAnimation(kCurveNetShapeParamSpace);

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const source = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetShapeParamSource).get())) {
        source->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const NodePtr node = getNode();
    const NodeWPtr weak = node;
    _observer = Node::observeHashMarks([weak]() {
        const NodePtr locked = weak.lock();
        const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
        if (CurveNetShape* const shape = dynamic_cast<CurveNetShape*>(effect.get())) {
            shape->refresh();
        }
    });
    const AppInstancePtr app = getApp();
    if (CurveNetKnobDrivers* const drivers = app ? app->getCurveNetKnobDrivers() : nullptr) {
        _drivers = drivers->subscribe([weak](const std::vector<CurveNetKnobDrivers::Dimension>& changed) {
            const NodePtr locked = weak.lock();
            const EffectInstancePtr effect = locked ? locked->getEffectInstance() : EffectInstancePtr();
            CurveNetShape* const shape = dynamic_cast<CurveNetShape*>(effect.get());
            if (!shape || !shape->isProjectOpen()) {
                return;
            }
            for (const CurveNetKnobDrivers::Dimension& dimension : changed) {
                if (shape->_searched.count(dimension) != 0) {
                    shape->onDriversChanged();
                    break;
                }
            }
        });
    }
}

bool
CurveNetShape::knobChanged(KnobI* k,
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
    if (k == getAttributeKnob(kCurveNetShapeParamSource).get()) {
        // The source's metadata readers are told of every edit upstream of it this way.
        if (reason != eValueChangedReasonSlaveRefresh) {
            resolve();
        }

        return true;
    }
    if (k == getAttributeKnob(kCurveNetShapeParamShapes).get()) {
        publish();

        return true;
    }

    return handled;
}

void
CurveNetShape::onReadDependenciesChanged(const KnobIPtr& reader,
                                         int dimension,
                                         KnobReadDependencyChangeEnum change,
                                         const std::string& oldName,
                                         const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetShapeParamSource)) {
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
CurveNetShape::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                             const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetShapeParamSource, false, oldNewScriptNames, pasted);
}

void
CurveNetShape::resolve()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetShapeParamSource);
    if (!sourceKnob) {
        return;
    }
    std::string text;
    _resolveError.clear();
    _hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    if (_hasExpression) {
        _resolveError = "The parameter " + sourceKnob->getLabel() + " (" + sourceKnob->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetShapeParamSource, &text, &_resolveError)) {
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
        } else if (!found->getCurveContext()) {
            _resolveError = found->getFullyQualifiedName() + " has no shapes";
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
}

CurveNetShape::GraphStamp
CurveNetShape::currentGraphStamp()
{
    GraphStamp stamp;
    stamp.knobs = KnobHelper::getHashedMetadataSourcesGeneration();
    stamp.nodes = LoopEnd::getGraphGeneration();
    stamp.toldReads = CurveNetDependencySearch::toldReadsGeneration();

    return stamp;
}

void
CurveNetShape::publish()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetShapeParamSource);
    if (!sourceKnob) {
        return;
    }
    const NodePtr found = _found.lock();
    const std::shared_ptr<Resolved> resolved = std::make_shared<Resolved>();
    resolved->error = _resolveError;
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
            resolved->error = cycle.path + " is driven by " + driver + ", which reads the shapes of " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::CurveNetRead:
            resolved->error = cycle.path + " reads " + driver + " through curveNet(), and " + driver + " reads the shapes of " + resolved->sourceName;
            break;
        case CurveNetDependencySearch::Closure::Self:
            resolved->error = "Reading the shapes of " + resolved->sourceName + " forms a cycle: they depend on this node";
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

    if (resolved->error.empty() && found) {
        std::string pattern;
        if (!readText(kCurveNetShapeParamShapes, &pattern, &resolved->error)) {
            resolved->source.reset();
            resolved->cookDependencies.clear();
        } else if (const RotoCurveContextPtr context = found->getCurveContext()) {
            resolved->hasFeather = !std::dynamic_pointer_cast<SplineWarpContext>(context);
            std::vector<BezierPtr> beziers;
            std::vector<std::string> names;
            for (const RotoDrawableItemPtr& item : context->getCurvesByRenderOrder(false)) {
                if (const BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(item)) {
                    beziers.push_back(bezier);
                    names.push_back(bezier->getScriptName());
                }
            }
            const std::vector<std::string> matched = matchCurveNames(pattern, names);
            const std::set<std::string> selected(matched.begin(), matched.end());
            for (std::size_t i = 0; i < beziers.size(); ++i) {
                if (selected.count(names[i]) != 0) {
                    resolved->shapes.push_back(std::make_pair(BezierWPtr(beziers[i]), names[i]));
                }
            }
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
CurveNetShape::readFrom(const NodePtr& source)
{
    const NodePtr previous = _readSource.lock();
    if (previous == source) {
        return;
    }
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetShapeParamSource);
    if (previous) {
        previous->removeMetadataReader(sourceKnob.get(), 0);
    }
    if (source) {
        source->addMetadataReader(sourceKnob, 0);
    }
    _readSource = source;
}

void
CurveNetShape::followSource()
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
            // A shape added, removed or renamed changes what shapes matches.
            _sourceConnections.push_back(QObject::connect(node.get(), &Node::itemsChanged, this, [this]() {
                if (isProjectOpen()) {
                    publish();
                }
            }));
        }
    }
}

void
CurveNetShape::onDriversChanged()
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
CurveNetShape::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

bool
CurveNetShape::isStale() const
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
CurveNetShape::refresh()
{
    const KnobIPtr sourceKnob = getAttributeKnob(kCurveNetShapeParamSource);
    if (!sourceKnob || !isProjectOpen()) {
        return;
    }
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(sourceKnob);
    std::string text;
    std::string error;
    if (!hasExpression && !readText(kCurveNetShapeParamSource, &text, &error)) {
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
CurveNetShape::followRename()
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetShapeParamSource);
    KnobStringBase* const source = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!source || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetShapeParamSource, &text, &error) || (text != _text)) {
        return;
    }
    const std::string renamed = CurveNetKnobPaths::followNodeRename(getNode(), text, _found.lock());
    if (renamed != text) {
        source->setValue(renamed);
    }
}

std::shared_ptr<const CurveNetShape::Resolved>
CurveNetShape::getResolved() const
{
    std::lock_guard<std::mutex> k(_mutex);

    return _resolved;
}

void
CurveNetShape::appendToldReads(const KnobI& knob,
                               std::vector<std::pair<KnobIPtr, int>>* /*dimensions*/,
                               std::vector<NodePtr>* nodes) const
{
    if (&knob != getAttributeKnob(kCurveNetShapeParamSource).get()) {
        return;
    }
    if (const NodePtr found = _found.lock()) {
        nodes->push_back(found);
    }
}

void
CurveNetShape::appendNodeContentHash(ContentHasher& h) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();

    h.appendString(resolved->error);
    h.appendString(resolved->sourceName);
    h.appendU64(resolved->shapes.size());
    for (const std::pair<BezierWPtr, std::string>& shape : resolved->shapes) {
        h.appendString(shape.second);
    }

    // Being the source's metadata reader only marks this node when the source moves; the hash
    // itself must move too, or the scheduler keeps the set cooked from the old shapes.
    const NodePtr source = resolved->source.lock();
    h.appendBool(bool(source));
    if (source) {
        h.appendU64(source->getStoredContentHash());
    }
}

void
CurveNetShape::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    CurveNetNode::appendExtraHashSources(sources);
    const std::shared_ptr<const Resolved> resolved = getResolved();
    if (const NodePtr source = resolved->source.lock()) {
        sources->push_back(source);
    }
}

void
CurveNetShape::appendCookDependencies(std::vector<NodePtr>* nodes) const
{
    const std::shared_ptr<const Resolved> resolved = getResolved();
    for (const NodeWPtr& weak : resolved->cookDependencies) {
        if (const NodePtr dependency = weak.lock()) {
            nodes->push_back(dependency);
        }
    }
}

void
CurveNetShape::quitBackgroundWork(bool blocking)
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
CurveNetShape::cook(const CurveNetCookContext& context,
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

    double points = 0.;
    double tangents = 0.;
    double feather = 0.;
    double center = 0.;
    double space = 0.;
    if (!readValue(kCurveNetShapeParamPoints, &points, error) || !readValue(kCurveNetShapeParamTangents, &tangents, error) || !readValue(kCurveNetShapeParamFeather, &feather, error) || !readValue(kCurveNetShapeParamCenter, &center, error) || !readValue(kCurveNetShapeParamSpace, &space, error)) {
        return false;
    }
    const bool transformed = (int)space == (int)CurveNetShapeSpace::Transformed;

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
    for (const std::pair<BezierWPtr, std::string>& shape : resolved->shapes) {
        pins->shapes.push_back(shape.first.lock());
    }

    const std::size_t count = context.sampleCount();
    for (std::size_t s = 0; s < pins->shapes.size(); ++s) {
        const BezierPtr& shape = pins->shapes[s];
        const std::string& name = resolved->shapes[s].second;
        if (!shape) {
            *error = "There is no shape named " + name + " in " + resolved->sourceName;

            return false;
        }

        // The render's side, as the source renders it.
        const std::list<BezierCPPtr> controlList = shape->getControlPoints_mt_safe(false);
        const std::vector<BezierCPPtr> controls(controlList.begin(), controlList.end());
        std::vector<BezierCPPtr> feathers;
        if ((feather != 0.) && resolved->hasFeather && shape->useFeatherPoints()) {
            const std::list<BezierCPPtr> featherList = shape->getFeatherPoints_mt_safe(false);
            feathers.assign(featherList.begin(), featherList.end());
        }
        const std::size_t n = controls.size();
        const bool hasFeather = feathers.size() == n;

        std::vector<PointCurves> positions(points != 0. ? n : 0);
        std::vector<PointCurves> lefts(tangents != 0. ? n : 0);
        std::vector<PointCurves> rights(tangents != 0. ? n : 0);
        std::vector<PointCurves> featherCurves(hasFeather ? feathers.size() : 0);
        PointCurves centre;
        for (std::size_t i = 0; i < n; ++i) {
            const std::string index = std::to_string(i);
            if (!positions.empty()) {
                positions[i].name = name + "_p" + index + "_";
            }
            if (!lefts.empty()) {
                lefts[i].name = name + "_lt" + index + "_";
                rights[i].name = name + "_rt" + index + "_";
            }
            if (!featherCurves.empty()) {
                featherCurves[i].name = name + "_f" + index + "_";
            }
        }
        centre.name = name + "_center_";

        const auto record = [&](PointCurves* curves, double x, double y, const Transform::Matrix3x3& matrix) {
            if (transformed) {
                Transform::Point3D p(x, y, 1.);
                p = Transform::matApplyProjected(matrix, p);
                x = p.x;
                y = p.y;
            }
            curves->x.push_back(x);
            curves->y.push_back(y);
        };

        for (std::size_t i = 0; i < count; ++i) {
            if (context.isCancelled()) {
                return false;
            }
            const double frame = context.sampleFrame(i);
            Transform::Matrix3x3 matrix;
            if (transformed) {
                shape->getTransformAtTime(frame, &matrix);
            }
            double sumX = 0.;
            double sumY = 0.;
            for (std::size_t p = 0; p < n; ++p) {
                double x = 0.;
                double y = 0.;
                controls[p]->getPositionAtTime(false, frame, ViewIdx(0), &x, &y);
                if (!positions.empty()) {
                    record(&positions[p], x, y, matrix);
                }
                if (center != 0.) {
                    sumX += x;
                    sumY += y;
                }
                if (!lefts.empty()) {
                    double lx = 0.;
                    double ly = 0.;
                    double rx = 0.;
                    double ry = 0.;
                    controls[p]->getLeftBezierPointAtTime(false, frame, ViewIdx(0), &lx, &ly);
                    controls[p]->getRightBezierPointAtTime(false, frame, ViewIdx(0), &rx, &ry);
                    record(&lefts[p], lx, ly, matrix);
                    record(&rights[p], rx, ry, matrix);
                }
                if (!featherCurves.empty()) {
                    double fx = 0.;
                    double fy = 0.;
                    feathers[p]->getPositionAtTime(false, frame, ViewIdx(0), &fx, &fy);
                    record(&featherCurves[p], fx, fy, matrix);
                }
            }
            if ((center != 0.) && (n > 0)) {
                // The mean of the points before the transform: a projective transform does not
                // keep means, and the transformed mean is the one the viewer shows.
                record(&centre, sumX / n, sumY / n, matrix);
            }
            context.setProgress(((double)s + (double)(i + 1) / (double)count) / (double)pins->shapes.size());
        }

        const auto add = [&](PointCurves& curves) -> bool {
            CurveNetDescription x = context.describeCurve(curves.name + "x");
            x.samples = std::move(curves.x);
            if (!out->addCurve(std::move(x), error)) {
                return false;
            }
            CurveNetDescription y = context.describeCurve(curves.name + "y");
            y.samples = std::move(curves.y);

            return out->addCurve(std::move(y), error);
        };
        for (PointCurves& curves : positions) {
            if (!add(curves)) {
                return false;
            }
        }
        for (std::size_t p = 0; p < lefts.size(); ++p) {
            if (!add(lefts[p]) || !add(rights[p])) {
                return false;
            }
        }
        for (PointCurves& curves : featherCurves) {
            if (!add(curves)) {
                return false;
            }
        }
        if ((center != 0.) && (n > 0) && !add(centre)) {
            return false;
        }
    }

    return true;
}

void
registerCurveNetShapePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(shapeLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

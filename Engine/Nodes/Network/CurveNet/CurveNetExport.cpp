/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "CurveNetExport.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/KnobItemOwner.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kExportPage = "Controls";

const char* const kExportKnobs[] = {
    kCurveNetExportParamActive,
    kCurveNetExportParamMode,
    kCurveNetExportParamTargets,
    kCurveNetExportParamCurves,
    kCurveNetExportParamMatch,
};

NetworkNodeLayout
exportLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_EXPORT;
    layout.label = "Export";
    layout.description = "Gives other nodes' parameters the values of the curves connected to it, at every frame, "
                         "in place of their own animation and expressions, which they keep.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetExport.png";
    layout.category = "Export";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kExportPage };
    layout.searchAliases = { "export curve", "drive", "parameter", "animate" };
    layout.buildEffect = &CurveNetExport::BuildEffect;

    const std::string page = kExportPage;

    NetworkAttribute in;
    in.name = kCurveNetExportParamIn;
    in.label = "In";
    in.hint = "The curves to export.";
    in.page = page;
    in.linkable = true;
    in.portOnly = true;
    in.port.attribute = in.name;
    in.port.type = kCurveNetPortType;
    in.port.typeClass = PortTypeClass::Curve;
    in.port.page = page;

    NetworkAttribute active;
    active.name = kCurveNetExportParamActive;
    active.label = "Active";
    active.hint = "Drive the targets. Off, they take their own values again.";
    active.page = page;
    active.knob = NetworkKnobKind::Bool;
    active.defaults = { 1. };

    layout.attributes = {
        in,
        active,
        CurveNetGenerator::choiceAttribute(kCurveNetExportParamMode, page, { "replace", "add" }, (int)CurveNetExportMode::Replace,
                                           "How the curves drive the targets: Replace gives them the curves' values in place "
                                           "of their own, which stop having any effect, and Add adds the curves to their own "
                                           "values, keyframes and expressions, which can still be edited."),
        CurveNetGenerator::curveNameAttribute(kCurveNetExportParamTargets, page, "",
                                              "The parameters to drive, separated by spaces, written as for Fetch Knob: "
                                              "Transform1.translate for all its dimensions, Transform1.translate.x for one, "
                                              "Group1.Blur1.size for a node in a group, app. in front for the project only. The "
                                              "parameter may hold * and ?. Renaming what is driven updates this text, and pasting or "
                                              "duplicating this node together with a node it names makes the copy name the pasted "
                                              "node. It cannot have an expression. Roto1.Bezier1.points drives the points of a shape, "
                                              "as p0_x, p0_y and so on, Roto1.Bezier1.featherPoints its feather points, and "
                                              "Roto1.Bezier1.points.p2_y one of them."),
        CurveNetGenerator::curveNameAttribute(kCurveNetExportParamCurves, page, "*",
                                              "The curves of the input to export, by name pattern."),
        CurveNetGenerator::choiceAttribute(kCurveNetExportParamMatch, page, { "byName", "inOrder" }, (int)CurveNetExportMatch::ByName,
                                           "How curves are paired with target dimensions. By Name gives each dimension the "
                                           "curve Fetch Knob would name after it, such as translate_x or size, and each point "
                                           "the curve Shape would, such as Bezier1_p0_x. In Order gives "
                                           "the first dimension the first curve, and so on; the counts must match."),
    };
    layout.defaultPorts = { in.name };
    layout.outputs = { CurveNetGenerator::outputPort("out") };

    return layout;
}

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

void
appendLine(std::string* text,
           const std::string& line)
{
    if (line.empty()) {
        return;
    }
    if (!text->empty()) {
        *text += "\n";
    }
    *text += line;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetExport::BuildEffect(NodePtr node)
{
    return new CurveNetExport(node);
}

CurveNetExport::CurveNetExport(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetExport::~CurveNetExport()
{
}

bool
CurveNetExport::passesFirstInputThrough() const
{
    return true;
}

bool
CurveNetExport::cook(const CurveNetCookContext& /*context*/,
                     CurveNetSampleSet* /*out*/,
                     std::string* /*error*/)
{
    return true;
}

void
CurveNetExport::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    for (const char* const name : kExportKnobs) {
        disableAnimation(name);
        if (const KnobIPtr knob = getAttributeKnob(name)) {
            knob->setHashExempt(true);
        }
    }

    // Only a knob that was given dependencies is told of a refresh after a load.
    if (KnobHelper* const targets = dynamic_cast<KnobHelper*>(getAttributeKnob(kCurveNetExportParamTargets).get())) {
        targets->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const AppInstancePtr app = getApp();
    if (CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr) {
        _nodesSubscription = exports->subscribeNodes([this](const CurveNetExports::StandIns& standIns) {
            onNodesChanged(standIns);
        });
    }
}

void
CurveNetExport::onNodesChanged(const CurveNetExports::StandIns& standIns)
{
    if (!isMainThread() || !isProjectOpen() || CurveNetKnobPaths::isDeleted(getNode())) {
        return;
    }
    if (!standIns.empty()) {
        followRenames(standIns);
    }
    // A path naming a deleted node, or nothing yet, finds a node made or put back under its name.
    refresh();
}

bool
CurveNetExport::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (!isMainThread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetExportParamTargets).get()) {
        // The targets' read dependencies also bring their edits here; refresh() resolves again only
        // when the text or a path changed, so those cost nothing.
        refresh();

        return true;
    }
    if ((k == getAttributeKnob(kCurveNetExportParamActive).get()) || (k == getAttributeKnob(kCurveNetExportParamMode).get()) || (k == getAttributeKnob(kCurveNetExportParamCurves).get()) || (k == getAttributeKnob(kCurveNetExportParamMatch).get())) {
        registerBinding();

        return true;
    }

    return handled;
}

void
CurveNetExport::onReadDependenciesChanged(const KnobIPtr& reader,
                                          int dimension,
                                          KnobReadDependencyChangeEnum change,
                                          const std::string& oldName,
                                          const std::string& newName)
{
    if (reader != getAttributeKnob(kCurveNetExportParamTargets)) {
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
        // A parameter being deleted is still found by name, and must not be driven again.
        std::set<const KnobI*> deleted;
        for (const CurveNetKnobPath& path : _paths) {
            for (const std::pair<KnobIWPtr, int>& target : path.found) {
                const KnobIPtr knob = target.first.lock();
                if (knob && !knob->getSignalSlotHandler()) {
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

bool
CurveNetExport::isProjectOpen() const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

void
CurveNetExport::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                              const NodesList& pasted)
{
    CurveNetNode::onNodesPasted(oldNewScriptNames, pasted);
    retargetPastedAttribute(kCurveNetExportParamTargets, true, oldNewScriptNames, pasted);
}

void
CurveNetExport::resolve(const std::set<const KnobI*>& ignored)
{
    const KnobIPtr targets = getAttributeKnob(kCurveNetExportParamTargets);
    KnobHelper* const helper = dynamic_cast<KnobHelper*>(targets.get());
    if (!helper) {
        return;
    }
    std::string text;
    _textError.clear();
    if (CurveNetKnobPaths::hasExpressionInChain(targets)) {
        _textError = "The parameter " + targets->getLabel() + " (" + targets->getName() + ") cannot have an expression";
    } else if (!readText(kCurveNetExportParamTargets, &text, &_textError)) {
        text.clear();
    }

    std::vector<CurveNetKnobPath> paths = CurveNetKnobPaths::resolve(getNode(), text, ignored, _paths, true);
    _text.swap(text);
    _paths.swap(paths);

    std::vector<std::pair<KnobIPtr, int>> dependencies;
    for (const CurveNetKnobPath& path : _paths) {
        for (const std::pair<KnobIWPtr, int>& found : path.found) {
            if (const KnobIPtr knob = found.first.lock()) {
                dependencies.push_back(std::make_pair(knob, found.second));
            }
        }
        // Any knob of the shape tells of the shape being renamed, deleted or put back. A deleted
        // shape no longer resolves, and keeps its earlier path only with an error: it must stay a
        // dependency, or nothing would tell of it being put back.
        const bool namesShape = path.found.empty() && !path.item.empty() && CurveNetShapeTarget::isPartName(path.knob);
        const std::shared_ptr<KnobItemOwner> shape = namesShape ? path.foundItem.lock() : std::shared_ptr<KnobItemOwner>();
        if (shape) {
            const std::vector<KnobIPtr> knobs = shape->getItemKnobs();
            if (!knobs.empty()) {
                dependencies.push_back(std::make_pair(knobs.front(), 0));
            }
        }
    }
    helper->setReadDependencies(0, dependencies);
    watchShapes();
    registerBinding();
}

void
CurveNetExport::watchShapes()
{
    for (const QMetaObject::Connection& connection : _shapeConnections) {
        QObject::disconnect(connection);
    }
    _shapeConnections.clear();
    std::set<const Bezier*> watched;
    for (const CurveNetKnobPath& path : _paths) {
        const BezierPtr shape = CurveNetKnobPaths::isShapeParts(path) ? std::dynamic_pointer_cast<Bezier>(path.foundItem.lock()) : BezierPtr();
        if (!shape || !watched.insert(shape.get()).second) {
            continue;
        }
        const BezierWPtr weak = shape;
        _shapeConnections.push_back(QObject::connect(shape.get(), &Bezier::controlPointsChanged, this, [this, weak]() {
            const BezierPtr changed = weak.lock();
            const AppInstancePtr app = getApp();
            CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr;
            if (!changed || !exports || !isProjectOpen()) {
                return;
            }
            CurveNetShapeTarget::reinstall(*exports, changed);
            // A single point named by index may be gone or back.
            resolve();
        }));
    }

    // An item named by a path may be deleted and another made under its name: nothing the path
    // reads tells of the new one.
    std::set<const RotoCurveContext*> contexts;
    for (const CurveNetKnobPath& path : _paths) {
        const std::shared_ptr<KnobItemOwner> item = path.foundItem.lock();
        if (path.item.empty() || (item && item->isItemInNode())) {
            continue;
        }
        const NodePtr node = path.foundNode.lock();
        const RotoCurveContextPtr context = node ? node->getCurveContext() : RotoCurveContextPtr();
        if (!context || !contexts.insert(context.get()).second) {
            continue;
        }
        _shapeConnections.push_back(QObject::connect(context.get(), &RotoCurveContext::itemInserted, this, [this]() {
            refresh();
        }));
        _shapeConnections.push_back(QObject::connect(context.get(), &RotoCurveContext::itemScriptNameChanged, this, [this]() {
            refresh();
        }));
    }
}

void
CurveNetExport::refresh()
{
    const KnobIPtr targets = getAttributeKnob(kCurveNetExportParamTargets);
    if (!targets || !isProjectOpen()) {
        return;
    }
    std::string text;
    std::string error;
    const bool hasExpression = CurveNetKnobPaths::hasExpressionInChain(targets);
    if (!hasExpression && !readText(kCurveNetExportParamTargets, &text, &error)) {
        text.clear();
    }
    if ((hasExpression != !_textError.empty()) || (text != _text)) {
        resolve();
    } else if (CurveNetKnobPaths::isStale(_paths)) {
        followRenames();
        resolve();
    }
}

void
CurveNetExport::followRenames(const CurveNetExports::StandIns& standIns)
{
    const KnobIPtr knob = getAttributeKnob(kCurveNetExportParamTargets);
    KnobStringBase* const targets = dynamic_cast<KnobStringBase*>(knob.get());
    std::string text;
    std::string error;
    if (!targets || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob) || !readText(kCurveNetExportParamTargets, &text, &error) || (text != _text)) {
        return;
    }
    text = standIns.empty() ? CurveNetKnobPaths::followRenames(getNode(), text, _paths) : CurveNetKnobPaths::followStandIns(getNode(), text, _paths, standIns);
    if (text != _text) {
        targets->setValue(text);
    }
}

void
CurveNetExport::registerBinding()
{
    const AppInstancePtr app = getApp();
    CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr;
    const NodePtr node = getNode();
    if (!exports || !node || !isProjectOpen()) {
        return;
    }
    double active = 1.;
    std::string error;
    if (!readValue(kCurveNetExportParamActive, &active, &error)) {
        active = 1.;
    }
    if (active == 0.) {
        exports->removeExporter(node);

        return;
    }
    const NodeWPtr weak = node;
    exports->setExporter(node, [weak](const CurveNetSampleSet* published) {
        const NodePtr locked = weak.lock();
        const CurveNetExport* const self = locked ? dynamic_cast<const CurveNetExport*>(locked->getEffectInstance().get()) : nullptr;

        return self ? self->bind(published) : CurveNetExports::Binding();
    });
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

void
setTarget(const CurveNetExportTargetPtr& from,
          bool additive,
          CurveNetExports::Target* target)
{
    target->additive = additive;
    int dimension = -1;
    if (const KnobIPtr knob = from->getKnob(&dimension)) {
        target->knob = knob;
        target->dimension = dimension;
    } else {
        target->target = from;
    }
}

// Whether name is one a Shape node gives a point of a shape, prefix "Blob_p" then "3_x".
bool
isPointCurveOf(const std::string& name,
               const std::string& prefix)
{
    if ((name.size() < prefix.size() + 3) || (name.compare(0, prefix.size(), prefix) != 0)) {
        return false;
    }
    const std::string rest = name.substr(prefix.size());
    const std::size_t underscore = rest.size() - 2;
    if ((rest[underscore] != '_') || ((rest[underscore + 1] != 'x') && (rest[underscore + 1] != 'y'))) {
        return false;
    }
    const std::string number = rest.substr(0, underscore);

    return !number.empty() && (number.find_first_not_of("0123456789") == std::string::npos);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveNetExports::Binding
CurveNetExport::bind(const CurveNetSampleSet* published) const
{
    CurveNetExports::Binding binding;
    appendLine(&binding.error, _textError);

    // The parts of a shape are listed when bound, so that points added since are driven too.
    std::vector<CurveNetExportTargetPtr> dimensions;
    std::vector<std::string> wholeShapePrefixes;
    for (const CurveNetKnobPath& path : _paths) {
        if (!path.error.empty()) {
            appendLine(&binding.error, path.error);
            continue;
        }
        if (CurveNetKnobPaths::isShapeParts(path)) {
            const BezierPtr shape = std::dynamic_pointer_cast<Bezier>(path.foundItem.lock());
            const std::vector<CurveNetExportTargetPtr> parts = CurveNetShapeTarget::targetsOf(shape, path.knob, path.dimension);
            dimensions.insert(dimensions.end(), parts.begin(), parts.end());
            if (shape && path.dimension.empty() && CurveNetShapeTarget::hasParts(*shape, path.knob)) {
                wholeShapePrefixes.push_back(shape->getScriptName() + ((path.knob == kCurveNetShapeTargetFeather) ? "_f" : "_p"));
            }
            continue;
        }
        for (const std::pair<KnobIWPtr, int>& found : path.found) {
            if (const KnobIPtr knob = found.first.lock()) {
                dimensions.push_back(CurveNetExportTarget::ofKnob(knob, found.second));
            }
        }
    }

    std::string pattern;
    double match = 0.;
    double mode = 0.;
    if (!readText(kCurveNetExportParamCurves, &pattern, &binding.error) || !readValue(kCurveNetExportParamMatch, &match, &binding.error)
        || !readValue(kCurveNetExportParamMode, &mode, &binding.error)) {
        return binding;
    }
    const bool additive = ((int)mode == (int)CurveNetExportMode::Add);

    std::vector<std::string> names;
    if (published) {
        for (std::size_t i = 0; i < published->curveCount(); ++i) {
            names.push_back(published->curve(i).name());
        }
    }
    const std::vector<std::string> selected = matchCurveNames(pattern, names);

    if ((int)match == (int)CurveNetExportMatch::InOrder) {
        if (published && (selected.size() != dimensions.size())) {
            appendLine(&binding.error, "Match is In Order, but Curves selects " + std::to_string(selected.size()) + " curves for " + std::to_string(dimensions.size()) + " target dimensions");

            return binding;
        }
        for (std::size_t i = 0; i < dimensions.size(); ++i) {
            CurveNetExports::Target target;
            target.order = (int)i;
            target.pattern = pattern;
            setTarget(dimensions[i], additive, &target);
            binding.targets.push_back(target);
        }

        return binding;
    }

    std::string unmatched;
    std::set<std::string> paired;
    for (const CurveNetExportTargetPtr& dimension : dimensions) {
        const std::string name = dimension->getCurveName();
        // Before the first publish every name is taken to match, so that a render waits for it.
        if (published && (std::find(selected.begin(), selected.end(), name) == selected.end())) {
            unmatched += (unmatched.empty() ? "" : ", ") + dimension->getPath() + " (" + name + ")";
            continue;
        }
        CurveNetExports::Target target;
        target.curve = name;
        setTarget(dimension, additive, &target);
        binding.targets.push_back(target);
        paired.insert(name);
    }
    if (!unmatched.empty()) {
        binding.warning = "No curve selected by Curves is named for " + unmatched;
    }
    std::string unpaired;
    if (published) {
        for (const std::string& name : selected) {
            if (paired.count(name) != 0) {
                continue;
            }
            for (const std::string& prefix : wholeShapePrefixes) {
                if (isPointCurveOf(name, prefix)) {
                    unpaired += (unpaired.empty() ? "" : ", ") + name;
                    break;
                }
            }
        }
    }
    if (!unpaired.empty()) {
        appendLine(&binding.warning, "No point of the target shapes is named for " + unpaired);
    }

    return binding;
}

void
registerCurveNetExportPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(exportLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT

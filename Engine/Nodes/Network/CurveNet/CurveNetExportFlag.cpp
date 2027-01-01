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

#include "CurveNetExportFlag.h"

#include <set>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kExportHint = "Drive parameters of the node Export Prefix names with the curves of this node: each curve "
                                "drives the dimension named as Fetch Knob names it, so translate_x drives translate.x.";
const char* const kExportPrefixHint = "The node whose parameters Export drives, found as the node of a Fetch Knob path: beside "
                                      "this node first, then in each group around it; app. in front looks in the project only. "
                                      "Renaming that node or a group around it updates this text, unless it is linked or has "
                                      "an expression. Pasting or duplicating this node together with that node makes the copy "
                                      "name the pasted node.";
const char* const kExportModeHint = "How the curves drive the parameters: Replace gives them the curves' values in place of "
                                    "their own, which stop having any effect, and Add adds the curves to their own values, "
                                    "keyframes and expressions, which can still be edited.";
const char* const kExportModeChoices[] = { "replace", "add" };
const char* const kProjectPrefix = "app.";

bool
onMainThread()
{
    const QCoreApplication* const app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

std::string
trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");

    return text.substr(first, last - first + 1);
}

bool
isProjectOpen(const NodePtr& node)
{
    const AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    return project && !project->isProjectClosing();
}

// Through the effect, not Node::getKnobByName(): watch() runs from initializeKnobs(), before the
// node marks its knobs initialized.
KnobIPtr
knobOf(const NodePtr& node,
       const char* name)
{
    const EffectInstancePtr effect = node->getEffectInstance();

    return effect ? effect->getKnobByName(name) : KnobIPtr();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace CurveNetExportFlag {
std::vector<NetworkAttribute>
attributes(const std::string& page)
{
    NetworkAttribute flag;
    flag.name = kCurveNetNodeParamExport;
    flag.label = "Export";
    flag.hint = kExportHint;
    flag.page = page;
    flag.knob = NetworkKnobKind::Bool;
    flag.defaults = { 0. };

    const NetworkAttribute mode = CurveNetGenerator::choiceAttribute(kCurveNetNodeParamExportMode, page,
                                                                     { kExportModeChoices[0], kExportModeChoices[1] },
                                                                     (int)CurveNetExportMode::Replace, kExportModeHint);

    NetworkAttribute prefix;
    prefix.name = kCurveNetNodeParamExportPrefix;
    prefix.label = "Export Prefix";
    prefix.hint = kExportPrefixHint;
    prefix.page = page;
    prefix.knob = NetworkKnobKind::String;

    return { flag, mode, prefix };
}

void
createKnobs(KnobHolder* holder,
            const KnobPagePtr& page)
{
    KnobBoolPtr flag = AppManager::createKnob<KnobBool>(holder, std::string("Export"));
    flag->setName(kCurveNetNodeParamExport);
    flag->setHintToolTip(std::string(kExportHint));
    flag->setDefaultValue(false);
    page->addKnob(flag);

    KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(holder, std::string("Export Mode"));
    mode->setName(kCurveNetNodeParamExportMode);
    mode->setHintToolTip(std::string(kExportModeHint));
    std::vector<ChoiceOption> choices;
    choices.push_back(ChoiceOption(kExportModeChoices[0], "Replace", std::string()));
    choices.push_back(ChoiceOption(kExportModeChoices[1], "Add", std::string()));
    mode->populateChoices(choices);
    mode->setDefaultValue((int)CurveNetExportMode::Replace);
    page->addKnob(mode);

    KnobStringPtr prefix = AppManager::createKnob<KnobString>(holder, std::string("Export Prefix"));
    prefix->setName(kCurveNetNodeParamExportPrefix);
    prefix->setHintToolTip(std::string(kExportPrefixHint));
    page->addKnob(prefix);
}

Follower::Follower(const NodePtr& node)
    : _node(node)
    , _context(new QObject())
{
    if (!node) {
        return;
    }
    QObject* const context = _context.get();
    for (const char* const name : { kCurveNetNodeParamExport, kCurveNetNodeParamExportMode, kCurveNetNodeParamExportPrefix }) {
        const KnobIPtr knob = knobOf(node, name);
        if (!knob) {
            continue;
        }
        knob->setAnimationEnabled(false);
        knob->setHashExempt(true);
        if (KnobSignalSlotHandler* const handler = knob->getSignalSlotHandler().get()) {
            _knobConnections.push_back(QObject::connect(handler, &KnobSignalSlotHandler::valueChanged, context, [this](ViewSpec, int, int) {
                refresh();
            }));
        }
    }

    // Only a knob that was given dependencies is told of a refresh after a load, when every node
    // the text may name exists.
    const KnobIPtr prefix = knobOf(node, kCurveNetNodeParamExportPrefix);
    _prefix = prefix;
    if (KnobHelper* const helper = dynamic_cast<KnobHelper*>(prefix.get())) {
        helper->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    }
    const AppInstancePtr app = prefix ? node->getApp() : AppInstancePtr();
    if (CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr) {
        _nodesSubscription = exports->subscribeNodes([this](const CurveNetExports::StandIns& standIns) {
            onNodesChanged(standIns);
        });
    }
}

Follower::~Follower()
{
    for (const QMetaObject::Connection& connection : _knobConnections) {
        QObject::disconnect(connection);
    }
    for (const QMetaObject::Connection& connection : _targetConnections) {
        QObject::disconnect(connection);
    }
    // A node may be destroyed off the main thread, which the context lives in.
    if (!onMainThread()) {
        _context.release()->deleteLater();
    }
}

void
Follower::refresh()
{
    const NodePtr node = _node.lock();
    if (!node || !onMainThread()) {
        return;
    }
    resolve();

    const AppInstancePtr app = node->getApp();
    CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr;
    KnobBool* const flag = dynamic_cast<KnobBool*>(knobOf(node, kCurveNetNodeParamExport).get());
    if (!exports || !flag) {
        return;
    }
    if (!flag->getValue()) {
        exports->removeExporter(node);

        return;
    }
    const NodeWPtr weak = node;
    exports->setExporter(node, [weak](const CurveNetSampleSet* published) {
        const NodePtr locked = weak.lock();

        return locked ? bind(locked, published) : CurveNetExports::Binding();
    });
}

void
Follower::onReadDependenciesChanged(const KnobIPtr& reader,
                                    KnobReadDependencyChangeEnum change)
{
    if (!reader || (reader != _prefix.lock())) {
        return;
    }
    onTargetChanged((change == eKnobReadDependencyRenamed) || (change == eKnobReadDependencyRestored));
}

void
Follower::retargetPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                         const NodesList& pasted)
{
    const KnobIPtr knob = _prefix.lock();
    KnobString* const prefix = dynamic_cast<KnobString*>(knob.get());
    const NodePtr node = _node.lock();
    if (!prefix || !node || !onMainThread() || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob)) {
        return;
    }
    const std::string text = trimmed(prefix->getValue());
    const std::string retargeted = CurveNetKnobPaths::retargetPastedNode(node, text, oldNewScriptNames, pasted);
    if (retargeted != text) {
        prefix->setValue(retargeted);
    }
}

void
Follower::resolve()
{
    const NodePtr node = _node.lock();
    KnobString* const prefix = dynamic_cast<KnobString*>(_prefix.lock().get());
    if (!node || !prefix) {
        return;
    }
    const std::string text = trimmed(prefix->getValue());
    const NodePtr target = text.empty() ? NodePtr() : CurveNetKnobPaths::findNodeByPath(node, text);
    if (target || (text != _text)) {
        _text = text;
        follow(target);
    }
}

void
Follower::follow(const NodePtr& target)
{
    if ((target == _found.lock()) && (bool(target) == !_targetConnections.empty())) {
        return;
    }
    for (const QMetaObject::Connection& connection : _targetConnections) {
        QObject::disconnect(connection);
    }
    _targetConnections.clear();
    _found = target;

    // The group a node is in is fixed for its life: a node moved to another group is a copy.
    QObject* const context = _context.get();
    std::set<const Node*> followed;
    for (NodePtr node = target; node && followed.insert(node.get()).second; node = CurveNetKnobPaths::enclosingGroup(*node)) {
        _targetConnections.push_back(QObject::connect(node.get(), &Node::scriptNameChanged, context, [this](QString) {
            onTargetChanged(true);
        }));
        _targetConnections.push_back(QObject::connect(node.get(), &Node::deactivated, context, [this](bool) {
            onTargetChanged(false);
        }));
        _targetConnections.push_back(QObject::connect(node.get(), &Node::activated, context, [this](bool) {
            onTargetChanged(true);
        }));
    }
}

void
Follower::onNodesChanged(const CurveNetExports::StandIns& standIns)
{
    const NodePtr node = _node.lock();
    if (!node || !onMainThread() || !isProjectOpen(node) || CurveNetKnobPaths::isDeleted(node)) {
        return;
    }
    const NodePtr found = _found.lock();
    if (found && CurveNetKnobPaths::isDeleted(found)) {
        for (const std::pair<NodePtr, NodePtr>& standIn : standIns) {
            if ((standIn.first == found) && !CurveNetKnobPaths::isDeleted(standIn.second)) {
                followRename(standIn.second);
                break;
            }
        }
    }
    // A node given the name the text holds, made or put back, is what the text names now.
    resolve();
    if (_found.lock() != found) {
        refresh();
    }
}

void
Follower::followRename(const NodePtr& found)
{
    const KnobIPtr knob = _prefix.lock();
    KnobString* const prefix = dynamic_cast<KnobString*>(knob.get());
    const NodePtr node = _node.lock();
    if (!prefix || !node || !found || knob->getMaster(0).second || CurveNetKnobPaths::hasExpressionInChain(knob)) {
        return;
    }
    // Text edited since it was resolved names what the user wrote, not the node found.
    if (trimmed(prefix->getValue()) != _text) {
        return;
    }
    const std::string renamed = CurveNetKnobPaths::followNodeRename(node, _text, found);
    if (renamed != _text) {
        prefix->setValue(renamed);
    }
}

void
Follower::onTargetChanged(bool renamed)
{
    if (!onMainThread() || !isProjectOpen(_node.lock())) {
        return;
    }
    if (renamed) {
        followRename(_found.lock());
    }
    refresh();
}

std::unique_ptr<Follower>
watch(const NodePtr& node)
{
    return std::unique_ptr<Follower>(new Follower(node));
}

CurveNetExports::Binding
bind(const NodePtr& node,
     const CurveNetSampleSet* published)
{
    CurveNetExports::Binding binding;
    KnobString* const prefixKnob = dynamic_cast<KnobString*>(knobOf(node, kCurveNetNodeParamExportPrefix).get());
    std::string prefix = prefixKnob ? trimmed(prefixKnob->getValue()) : std::string();
    const std::string written = prefix;
    const bool projectOnly = (prefix.compare(0, std::char_traits<char>::length(kProjectPrefix), kProjectPrefix) == 0);
    if (projectOnly) {
        prefix.erase(0, std::char_traits<char>::length(kProjectPrefix));
    }
    if (prefix.empty()) {
        binding.error = "Export is on, but Export Prefix names no node";

        return binding;
    }
    const NodePtr target = CurveNetKnobPaths::findNode(node, prefix, projectOnly);
    if (!target) {
        binding.error = "There is no node \"" + written + "\" to export to";

        return binding;
    }
    if (!published) {
        return binding;
    }

    KnobChoice* const modeKnob = dynamic_cast<KnobChoice*>(knobOf(node, kCurveNetNodeParamExportMode).get());
    const bool additive = modeKnob && (modeKnob->getValue() == (int)CurveNetExportMode::Add);

    const KnobsVec knobs = target->getEffectInstance()->getKnobs_mt_safe();
    std::string unmatched;
    for (std::size_t i = 0; i < published->curveCount(); ++i) {
        const std::string& name = published->curve(i).name();
        bool found = false;
        for (const KnobIPtr& knob : knobs) {
            if (!CurveNetKnobPaths::isNumber(knob.get())) {
                continue;
            }
            for (int dimension = 0; dimension < knob->getDimension(); ++dimension) {
                if (CurveNetKnobPaths::curveName(*knob, dimension) != name) {
                    continue;
                }
                CurveNetExports::Target exported;
                exported.curve = name;
                exported.knob = knob;
                exported.dimension = dimension;
                exported.additive = additive;
                binding.targets.push_back(exported);
                found = true;
            }
        }
        if (!found) {
            unmatched += (unmatched.empty() ? "" : ", ") + name;
        }
    }
    if (!unmatched.empty()) {
        binding.warning = "No parameter of " + written + " is named for the curves " + unmatched;
    }

    return binding;
}
} // namespace CurveNetExportFlag

NATRON_NAMESPACE_EXIT

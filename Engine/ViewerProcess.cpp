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

#include "ViewerProcess.h"

#include <algorithm>
#include <cstdint>
#include <list>
#include <mutex>
#include <unordered_set>
#include <variant>

#include <QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GroupInput.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/ViewerProcessInput.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kInputEntry = "input";
const char* const kInputHashEntry = "inputHash";
const char* const kGainEntry = "gain";

NodeGroupPtr
groupOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance()) : NodeGroupPtr();
}

} // namespace

ViewerProcess::Resolved
ViewerProcess::resolve(const ViewerInstance* viewer)
{
    Resolved resolved;

    if (!viewer || !viewer->isViewerProcessEnabled()) {
        return resolved;
    }
    const AppInstancePtr app = viewer->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    resolved = resolveChoice(app, viewer->getViewerProcessChoice(), project ? project->getViewerProcessChoice() : std::string());
    resolved.displayEncoded = viewer->isViewerProcessDisplayEncoded();
    resolved.gainOrder = viewer->getViewerProcessGainOrder();

    return resolved;
}

ViewerProcess::Resolved
ViewerProcess::resolveChoice(const AppInstancePtr& app,
                             const std::string& choice,
                             const std::string& projectChoice)
{
    Resolved resolved;
    const std::string name = (choice == kViewerProcessChoiceProjectDefault) ? projectChoice : choice;

    if (!app || name.empty() || (name == kViewerProcessChoiceNone) || (name == kViewerProcessChoiceProjectDefault)) {
        return resolved;
    }
    resolved.name = name;
    const NodePtr group = app->getNodeByFullySpecifiedName(name);
    const NodeGroupPtr collection = groupOf(group);
    if (!collection || !group->isActivated() || !isViewerProcessGroup(group)) {
        resolved.missing = true;

        return resolved;
    }
    const NodePtr root = collection->getOutputNodeInput(false);
    if (!root || !root->getEffectInstance()) {
        resolved.missing = true;

        return resolved;
    }
    resolved.group = group;
    resolved.root = root;

    return resolved;
}

bool
ViewerProcess::canProcess(const Resolved& resolved,
                          const NodePtr& input)
{
    if (!resolved.active() || !input) {
        return false;
    }
    std::unordered_set<const Node*> visited;
    std::vector<NodePtr> stack(1, input);
    while (!stack.empty()) {
        const NodePtr node = stack.back();
        stack.pop_back();
        if (!node || !visited.insert(node.get()).second) {
            continue;
        }
        if (isInsideGroupOf(resolved.group, node)) {
            return false;
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            stack.push_back(node->getInput(i));
        }
        const EffectInstancePtr effect = node->getEffectInstance();
        const EffectInstancePtr internalSource = effect ? effect->getInternalIdentitySource() : EffectInstancePtr();
        if (internalSource) {
            stack.push_back(internalSource->getNode());
        }
    }

    return true;
}

bool
ViewerProcess::isViewerProcessGroup(const NodePtr& node)
{
    const NodeGroupPtr collection = groupOf(node);

    if (!collection) {
        return false;
    }
    NodesList nodes;
    collection->getNodes_recursive(nodes, true);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (ViewerProcessInput::isViewerProcessInput(*it)) {
            return true;
        }
    }

    return false;
}

std::vector<NodePtr>
ViewerProcess::listGroups(const AppInstancePtr& app)
{
    std::vector<NodePtr> groups;
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    if (!project) {
        return groups;
    }
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (isViewerProcessGroup(*it)) {
            groups.push_back(*it);
        }
    }
    std::sort(groups.begin(), groups.end(), [](const NodePtr& a, const NodePtr& b) {
        return a->getFullyQualifiedName() < b->getFullyQualifiedName();
    });

    return groups;
}

std::vector<ChoiceOption>
ViewerProcess::choiceOptions(const AppInstancePtr& app,
                             bool withProjectDefault)
{
    std::vector<ChoiceOption> options;

    if (withProjectDefault) {
        options.push_back(ChoiceOption(kViewerProcessChoiceProjectDefault, "Project Default", "The project's Viewer Process."));
    }
    options.push_back(ChoiceOption(kViewerProcessChoiceNone, "None", "The input as it is."));
    const std::vector<NodePtr> groups = listGroups(app);
    for (std::vector<NodePtr>::const_iterator it = groups.begin(); it != groups.end(); ++it) {
        options.push_back(ChoiceOption((*it)->getFullyQualifiedName(), "", ""));
    }

    return options;
}

RenderContextPtr
ViewerProcess::buildRenderContext(const RenderContextPtr& base,
                                  const NodePtr& input,
                                  U64 inputHash,
                                  bool applyGain,
                                  double gain)
{
    RenderContext::Builder builder(base);

    builder.set(RenderContextName::viewerProcess(kInputEntry), input ? input->getFullyQualifiedName() : std::string());
    builder.set(RenderContextName::viewerProcess(kInputHashEntry), (std::int64_t)inputHash);
    if (applyGain) {
        builder.set(RenderContextName::viewerProcess(kGainEntry), gain);
    } else {
        builder.erase(RenderContextName::viewerProcess(kGainEntry));
    }

    return builder.build();
}

NodePtr
ViewerProcess::inputOf(const AppInstancePtr& app,
                       const RenderContextPtr& context,
                       double* gain)
{
    if (gain) {
        *gain = 1.;
    }
    if (!context) {
        return NodePtr();
    }
    if (gain) {
        const RenderContextValue* value = context->find(RenderContextName::viewerProcess(kGainEntry));
        const double* asDouble = value ? std::get_if<double>(value) : nullptr;
        if (asDouble) {
            *gain = *asDouble;
        }
    }
    const RenderContextValue* value = context->find(RenderContextName::viewerProcess(kInputEntry));
    const std::string* name = value ? std::get_if<std::string>(value) : nullptr;
    if (!name || name->empty()) {
        return NodePtr();
    }
    const NodePtr node = app ? app->getNodeByFullySpecifiedName(*name) : NodePtr();

    return (node && node->isActivated()) ? node : NodePtr();
}

bool
ViewerProcess::isInsideGroupOf(const NodePtr& node,
                               const NodePtr& member)
{
    if (!node || !member) {
        return false;
    }
    NodePtr at = member;
    while (at) {
        if (at == node) {
            return true;
        }
        const NodeGroupPtr parent = std::dynamic_pointer_cast<NodeGroup>(at->getGroup());
        at = parent ? parent->getNode() : NodePtr();
    }

    return false;
}

namespace {

std::mutex gRefreshMutex;
std::unordered_set<const AppInstance*> gRefreshPending;

void
viewersOf(const AppInstancePtr& app,
          std::list<ViewerInstance*>* viewers)
{
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        project->getViewers(viewers);
    }
}

} // namespace

void
ViewerProcess::refreshAll(const AppInstancePtr& app)
{
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return;
    }
    project->refreshViewerProcessChoices();
    std::list<ViewerInstance*> viewers;
    viewersOf(app, &viewers);
    for (ViewerInstance* viewer : viewers) {
        viewer->refreshViewerProcessChoices();
    }
}

void
ViewerProcess::onGraphChanged(const AppInstancePtr& app)
{
    if (!app) {
        return;
    }
    {
        std::lock_guard<std::mutex> k(gRefreshMutex);
        if (!gRefreshPending.insert(app.get()).second) {
            return;
        }
    }
    const std::weak_ptr<AppInstance> weak = app;
    const AppInstance* key = app.get();
    QMetaObject::invokeMethod(app.get(), [weak, key]() {
        {
            std::lock_guard<std::mutex> k(gRefreshMutex);
            gRefreshPending.erase(key);
        }
        const AppInstancePtr alive = weak.lock();
        const ProjectPtr project = alive ? alive->getProject() : ProjectPtr();
        if (!project || project->isProjectClosing()) {
            return;
        }
        if (project->isLoadingProject()) {
            // The load refreshes the menus once its nodes are restored.
            return;
        }
        refreshAll(alive); }, Qt::QueuedConnection);
}

std::string
ViewerProcess::renamedChoice(const std::string& choice,
                             const std::string& oldFullName,
                             const std::string& newFullName)
{
    if (oldFullName.empty() || (choice.compare(0, oldFullName.size(), oldFullName) != 0)) {
        return choice;
    }
    if ((choice.size() != oldFullName.size()) && (choice[oldFullName.size()] != '.')) {
        return choice;
    }

    return newFullName + choice.substr(oldFullName.size());
}

void
ViewerProcess::onNodeRenamed(const AppInstancePtr& app,
                             const std::string& oldFullName,
                             const std::string& newFullName)
{
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || (oldFullName == newFullName)) {
        return;
    }
    const std::string projectChoice = project->getViewerProcessChoice();
    const std::string projectRenamed = renamedChoice(projectChoice, oldFullName, newFullName);
    std::list<ViewerInstance*> viewers;
    viewersOf(app, &viewers);
    std::vector<std::pair<ViewerInstance*, std::string>> renamedViewers;
    for (ViewerInstance* viewer : viewers) {
        const std::string choice = viewer->getViewerProcessChoice();
        const std::string renamed = renamedChoice(choice, oldFullName, newFullName);
        if (renamed != choice) {
            renamedViewers.push_back(std::make_pair(viewer, renamed));
        }
    }
    if ((projectRenamed == projectChoice) && renamedViewers.empty()) {
        bool listed = false;
        for (const NodePtr& group : listGroups(app)) {
            const std::string name = group->getFullyQualifiedName();
            if (renamedChoice(name, newFullName, std::string()) != name) {
                listed = true;
                break;
            }
        }
        // A rename that leaves every listed name as it was would only re-key the viewers for nothing.
        if (!listed) {
            return;
        }
    }
    // The menus list the new name before a choice selects it, so it selects a listed entry.
    refreshAll(app);
    if (projectRenamed != projectChoice) {
        project->setViewerProcessChoice(projectRenamed);
    }
    for (const std::pair<ViewerInstance*, std::string>& renamed : renamedViewers) {
        renamed.first->setViewerProcessChoice(renamed.second);
    }
}

namespace {

NodePtr
createNodeIn(const AppInstancePtr& app,
             const NodeCollectionPtr& collection,
             const char* pluginID,
             const std::string& name,
             bool withInitialNodes)
{
    CreateNodeArgs args(pluginID, collection);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    if (!name.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    }
    if (!withInitialNodes) {
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    }
    const NodePtr node = app->createNode(args);
    // A creation without the node graph's own undo command is recorded in the open step instead.
    if (node && !args.getProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand)) {
        recordPythonNodeCreated(node);
    }

    return node;
}

void
wire(const NodePtr& input,
     const NodePtr& node,
     int inputNb)
{
    PythonInputUndoGuard undo(node, inputNb);

    node->replaceInput(input, inputNb);
}

} // namespace

NodePtr
ViewerProcess::createGroup(const AppInstancePtr& app,
                           const NodeCollectionPtr& collection)
{
    if (!app) {
        return NodePtr();
    }
    UndoStepGuard step(app, "New Viewer Process", true);
    const NodeCollectionPtr target = collection ? collection : NodeCollectionPtr(app->getProject());
    const NodePtr group = createNodeIn(app, target, PLUGINID_NATRON_GROUP, "ViewerProcess1", false);
    const NodeGroupPtr inside = groupOf(group);
    if (!inside) {
        return NodePtr();
    }
    const NodePtr input = createNodeIn(app, inside, PLUGINID_NATRON_VIEWERPROCESSINPUT, std::string(), true);
    const NodePtr output = createNodeIn(app, inside, PLUGINID_NATRON_OUTPUT, std::string(), true);
    if (input && output) {
        double x, y, w, h;
        input->getPosition(&x, &y);
        input->getSize(&w, &h);
        {
            PythonNodeLayoutUndoGuard layout(output);
            output->setPosition(x, y + 2. * h);
        }
        wire(input, output, 0);
    }

    return group;
}

bool
ViewerProcess::convertGroup(const NodePtr& group)
{
    const NodeGroupPtr inside = groupOf(group);
    const AppInstancePtr app = group ? group->getApp() : AppInstancePtr();
    if (!inside || !app) {
        return false;
    }
    UndoStepGuard step(app, "Wrap Selection as Viewer Process", true);
    NodesList nodes = inside->getNodes();
    std::vector<NodePtr> inputs;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (dynamic_cast<GroupInput*>((*it)->getEffectInstance().get())) {
            inputs.push_back(*it);
        }
    }
    for (const NodePtr& groupInput : inputs) {
        const NodePtr replacement = createNodeIn(app, inside, PLUGINID_NATRON_VIEWERPROCESSINPUT, std::string(), true);
        if (!replacement) {
            continue;
        }
        double x, y;
        groupInput->getPosition(&x, &y);
        {
            PythonNodeLayoutUndoGuard layout(replacement);
            replacement->setPosition(x, y);
        }
        std::map<NodePtr, int> outputs;
        groupInput->getOutputsConnectedToThisNode(&outputs);
        for (std::map<NodePtr, int>::const_iterator out = outputs.begin(); out != outputs.end(); ++out) {
            wire(replacement, out->first, out->second);
        }
        destroyNodeFromPython(groupInput, false);
    }
    if (inputs.empty() && !isViewerProcessGroup(group)) {
        const NodePtr output = inside->getOutputNode(false);
        const NodePtr replacement = createNodeIn(app, inside, PLUGINID_NATRON_VIEWERPROCESSINPUT, std::string(), true);
        if (output && replacement && !output->getInput(0)) {
            wire(replacement, output, 0);
        }
    }

    return true;
}

RenderContextReadSet
ViewerProcess::contextNames()
{
    RenderContextReadSet names;

    names.add(RenderContextName::viewerProcess(kInputEntry));
    names.add(RenderContextName::viewerProcess(kInputHashEntry));
    names.add(RenderContextName::viewerProcess(kGainEntry));

    return names;
}

NATRON_NAMESPACE_EXIT

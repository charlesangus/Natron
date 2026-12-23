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

#include "CurveNetwork.h"

#include <utility>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"

NATRON_NAMESPACE_ENTER

CurveNetwork::CurveNetwork(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
    , _followed()
    , _subscription()
    , _shownError()
    , _followRequested(false)
    , _viewedNodeKnob()
    , _viewed()
    , _viewedRenamed()
    , _shownViewed()
    , _shownEditor()
    , _editorWatchers()
    , _nextEditorWatcher(0)
    , _editorRefreshRequested(false)
{
}

CurveNetwork::~CurveNetwork()
{
    QObject::disconnect(_viewedRenamed);
    if (!_subscription || !qApp || (QThread::currentThread() == qApp->thread())) {
        return;
    }
    // A subscription ends on the main thread only, while a render may hold the last reference here.
    std::shared_ptr<CurveNetCookScheduler::Subscription> last(std::move(_subscription));
    QMetaObject::invokeMethod(qApp, [last]() mutable { last.reset(); }, Qt::QueuedConnection);
}

std::vector<std::string>
CurveNetwork::builderTargets()
{
    return { kCurveNetTarget };
}

std::string
CurveNetwork::getPluginDescription() const
{
    return "Computes curves, named and sampled over a range of frames, from a network of curve "
           "nodes. Dive into the node to add curve nodes and connect their ports; the curves "
           "connected to the Output node are the result. The network is computed in the background "
           "after every change. An error in a node the Output reads from is also shown on this node.";
}

void
CurveNetwork::getPluginGrouping(std::list<std::string>* grouping) const
{
    grouping->push_back(PLUGIN_GROUP_OTHER);
}

void
CurveNetwork::initializeKnobs()
{
    NetworkBuilder::initializeKnobs();

    KnobStringPtr viewed = AppManager::createKnob<KnobString>(this, tr("Viewed Node"));
    viewed->setName(kCurveNetworkParamViewedNode);
    viewed->setHintToolTip(tr("The script name of the curve node whose curves the Curve Editor shows for this network "
                              "when it holds no Curve Viewer node. Empty shows the Output node.")
                               .toStdString());
    viewed->setAnimationEnabled(false);
    viewed->setEvaluateOnChange(false);
    viewed->setHashExempt(true);
    viewed->setSecret(true);
    if (KnobPage* page = dynamic_cast<KnobPage*>(getKnobByName(NATRON_PARAMETER_PAGE_NAME_EXTRA).get())) {
        page->addKnob(viewed);
    }
    _viewedNodeKnob = viewed;
    if (const KnobSignalSlotHandlerPtr handler = viewed->getSignalSlotHandler()) {
        // Scripts, undo and project loads write the name directly; the bound node has to follow it.
        QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
            const KnobStringPtr knob = _viewedNodeKnob.lock();
            const NodePtr bound = _viewed.lock();
            const std::string name = knob ? knob->getValue() : std::string();
            if (bound && (bound->getScriptName() == name)) {
                return;
            }
            const NodePtr named = name.empty() ? NodePtr() : getNodeByName(name);
            bindViewedNode(canView(named) ? named : NodePtr());
            requestEditorNodeRefresh();
        });
    }
}

void
CurveNetwork::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getResultNode()) {
        return;
    }
    CreateNodeArgs args(PLUGINID_CURVE_OUTPUT, graph);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    ignore_result(getApp()->createNode(args));
}

void
CurveNetwork::notifyNodeActivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeActivated(node);
    requestFollowOutput();
}

void
CurveNetwork::notifyNodeDeactivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeDeactivated(node);
    requestFollowOutput();
}

void
CurveNetwork::notifyNodeDestroying(const NodePtr& node)
{
    NetworkBuilder::notifyNodeDestroying(node);
    requestFollowOutput();
}

void
CurveNetwork::requestFollowOutput()
{
    if (_followRequested) {
        return;
    }
    _followRequested = true;
    // A node being created is announced before its knobs are there, and one being removed while it
    // still counts as active.
    QMetaObject::invokeMethod(this, [this]() {
        _followRequested = false;
        followOutput();
        refreshEditorNode(); }, Qt::QueuedConnection);
}

void
CurveNetwork::followOutput()
{
    const NodePtr container = getNode();
    const AppInstancePtr app = getApp();
    CurveNetCookScheduler* const scheduler = app ? app->getCurveNetCookScheduler() : nullptr;
    if (!container || !scheduler) {
        return;
    }
    const bool inProject = container->isActivated() && !container->isBeingDestroyed();
    const NodePtr output = inProject ? getResultNode() : NodePtr();
    if (output != _followed.lock() || (bool(output) != bool(_subscription))) {
        _subscription.reset();
        _followed = output;
        if (output) {
            const NodeWPtr weakContainer = container;
            _subscription = scheduler->subscribe(output, [weakContainer]() {
                const NodePtr node = weakContainer.lock();
                if (CurveNetwork* network = node ? dynamic_cast<CurveNetwork*>(node->getEffectInstance().get()) : nullptr) {
                    network->showInnerError();
                }
            });
        }
    }
    showInnerError();
}

void
CurveNetwork::showInnerError()
{
    const NodePtr container = getNode();
    const AppInstancePtr app = getApp();
    CurveNetCookScheduler* const scheduler = app ? app->getCurveNetCookScheduler() : nullptr;
    if (!container || !scheduler) {
        return;
    }
    const NodePtr output = _followed.lock();
    const std::string error = output ? scheduler->published(output).error : std::string();
    if (error == _shownError) {
        return;
    }
    if (!error.empty()) {
        container->setPersistentMessage(eMessageTypeError, error);
    } else {
        QString current;
        int type = 0;
        container->getPersistentMessage(&current, &type, false);
        if (current == QString::fromStdString(_shownError)) {
            container->clearPersistentMessage(false);
        }
    }
    _shownError = error;
}

bool
CurveNetwork::canView(const NodePtr& node) const
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    return effect && dynamic_cast<CurveNetCookable*>(effect.get()) && node->isActivated() && !node->isBeingDestroyed()
        && (node->getGroup().get() == static_cast<const NodeCollection*>(this));
}

NodePtr
CurveNetwork::getViewedNode() const
{
    NodePtr viewed = _viewed.lock();
    if (!viewed) {
        const KnobStringPtr knob = _viewedNodeKnob.lock();
        const std::string name = knob ? knob->getValue() : std::string();
        viewed = name.empty() ? NodePtr() : getNodeByName(name);
        if (canView(viewed)) {
            // A name read from a project has to follow renames from then on too.
            const_cast<CurveNetwork*>(this)->bindViewedNode(viewed);
        }
    }

    return canView(viewed) ? viewed : getResultNode();
}

void
CurveNetwork::setViewedNode(const NodePtr& node)
{
    if (node && !canView(node)) {
        return;
    }
    const NodePtr viewed = (node == getResultNode()) ? NodePtr() : node;
    bindViewedNode(viewed);
    if (const KnobStringPtr knob = _viewedNodeKnob.lock()) {
        const std::string name = viewed ? viewed->getScriptName() : std::string();
        if (knob->getValue() != name) {
            ignore_result(knob->setValue(name));
        }
    }
    requestEditorNodeRefresh();
}

void
CurveNetwork::bindViewedNode(const NodePtr& node)
{
    if (node == _viewed.lock()) {
        return;
    }
    QObject::disconnect(_viewedRenamed);
    _viewedRenamed = QMetaObject::Connection();
    _viewed = node;
    if (!node) {
        return;
    }
    const NodeWPtr weakNode = node;
    // The saved name has to follow the node's.
    _viewedRenamed = QObject::connect(node.get(), &Node::scriptNameChanged, this, [this, weakNode](const QString& name) {
        const KnobStringPtr knob = _viewedNodeKnob.lock();
        if (knob && (weakNode.lock() == _viewed.lock())) {
            ignore_result(knob->setValue(name.toStdString()));
        }
    });
}

NodePtr
CurveNetwork::getCurveViewerNode() const
{
    for (const NodePtr& node : getNodes()) {
        if (node && node->isActivated() && !node->isBeingDestroyed() && (node->getPluginID() == PLUGINID_CURVE_VIEWER)) {
            return node;
        }
    }

    return NodePtr();
}

NodePtr
CurveNetwork::getEditorNode() const
{
    const NodePtr viewer = getCurveViewerNode();
    if (!viewer) {
        return getViewedNode();
    }
    const CurveNetViewer* effect = dynamic_cast<const CurveNetViewer*>(viewer->getEffectInstance().get());
    const NodePtr shown = effect ? effect->getShownInputNode() : NodePtr();

    return (shown && shown->getGroup().get() == static_cast<const NodeCollection*>(this)) ? shown : NodePtr();
}

int
CurveNetwork::watchEditorNode(std::function<void()> callback)
{
    const int id = _nextEditorWatcher++;
    _editorWatchers[id] = std::move(callback);

    return id;
}

void
CurveNetwork::unwatchEditorNode(int id)
{
    _editorWatchers.erase(id);
}

void
CurveNetwork::requestEditorNodeRefresh()
{
    if (_editorRefreshRequested) {
        return;
    }
    _editorRefreshRequested = true;
    // An edit of the ports disconnects and reconnects inputs one at a time; only where it ends counts.
    QMetaObject::invokeMethod(this, [this]() {
        _editorRefreshRequested = false;
        refreshEditorNode(); }, Qt::QueuedConnection);
}

void
CurveNetwork::refreshEditorNode()
{
    const NodePtr viewed = getViewedNode();
    const NodePtr editor = getEditorNode();
    if ((viewed == _shownViewed.lock()) && (editor == _shownEditor.lock())) {
        return;
    }
    _shownViewed = viewed;
    _shownEditor = editor;
    // A watcher may stop watching from its callback.
    const std::map<int, std::function<void()>> watchers = _editorWatchers;
    for (const std::pair<const int, std::function<void()>>& watcher : watchers) {
        if (_editorWatchers.count(watcher.first)) {
            watcher.second();
        }
    }
}

NATRON_NAMESPACE_EXIT

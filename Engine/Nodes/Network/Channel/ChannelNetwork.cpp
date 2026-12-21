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

#include "ChannelNetwork.h"

#include <utility>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Channel/ChannelOutput.h"
#include "Engine/Nodes/Network/Channel/ChannelPortTypes.h"

NATRON_NAMESPACE_ENTER

ChannelNetwork::ChannelNetwork(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
    , _followed()
    , _subscription()
    , _shownError()
    , _followRequested(false)
{
}

ChannelNetwork::~ChannelNetwork()
{
    if (!_subscription || !qApp || (QThread::currentThread() == qApp->thread())) {
        return;
    }
    // A subscription ends on the main thread only, while a render may hold the last reference here.
    std::shared_ptr<ChannelCookScheduler::Subscription> last(std::move(_subscription));
    QMetaObject::invokeMethod(qApp, [last]() mutable { last.reset(); }, Qt::QueuedConnection);
}

std::vector<std::string>
ChannelNetwork::builderTargets()
{
    return { kChannelTarget };
}

std::string
ChannelNetwork::getPluginDescription() const
{
    return "Computes channels, named curves sampled over a range of frames, from a network of channel "
           "nodes. Dive into the node to add channel nodes and connect their ports; the channels "
           "connected to the Output node are the result. The network is computed in the background "
           "after every change. An error in a node the Output reads from is also shown on this node.";
}

void
ChannelNetwork::getPluginGrouping(std::list<std::string>* grouping) const
{
    grouping->push_back(PLUGIN_GROUP_TIME);
}

void
ChannelNetwork::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getResultNode()) {
        return;
    }
    CreateNodeArgs args(PLUGINID_CHANNEL_OUTPUT, graph);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    ignore_result(getApp()->createNode(args));
}

void
ChannelNetwork::notifyNodeActivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeActivated(node);
    requestFollowOutput();
}

void
ChannelNetwork::notifyNodeDeactivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeDeactivated(node);
    requestFollowOutput();
}

void
ChannelNetwork::requestFollowOutput()
{
    if (_followRequested) {
        return;
    }
    _followRequested = true;
    // A node being created is announced before its knobs are there, and one being removed while it
    // still counts as active.
    QMetaObject::invokeMethod(this, [this]() {
        _followRequested = false;
        followOutput(); }, Qt::QueuedConnection);
}

void
ChannelNetwork::followOutput()
{
    const NodePtr container = getNode();
    const AppInstancePtr app = getApp();
    ChannelCookScheduler* const scheduler = app ? app->getChannelCookScheduler() : nullptr;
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
                if (ChannelNetwork* network = node ? dynamic_cast<ChannelNetwork*>(node->getEffectInstance().get()) : nullptr) {
                    network->showInnerError();
                }
            });
        }
    }
    showInnerError();
}

void
ChannelNetwork::showInnerError()
{
    const NodePtr container = getNode();
    const AppInstancePtr app = getApp();
    ChannelCookScheduler* const scheduler = app ? app->getChannelCookScheduler() : nullptr;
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

NATRON_NAMESPACE_EXIT

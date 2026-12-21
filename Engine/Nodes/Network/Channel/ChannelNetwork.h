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

#ifndef Engine_Nodes_Network_Channel_ChannelNetwork_h
#define Engine_Nodes_Network_Channel_ChannelNetwork_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/Channel/ChannelCookScheduler.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"

#define PLUGINID_NATRON_CHANNELNETWORK "ChannelNetwork"

NATRON_NAMESPACE_ENTER

/**
 * @brief A network builder for channels: the channel nodes inside it compute sets of sampled
 * curves, and its result is the set of its Output node. It takes no image input and renders
 * nothing.
 *
 * What cooks it: the container subscribes to its Output for as long as it is in the project, so the
 * nodes Output reads from cook in the background once the network is created or loaded, and again
 * after every edit, whether or not anything shows or reads the result. A render thread may then rely
 * on finding the last cooked set, and errors show without a viewer. A node Output does not read
 * from cooks only while something else subscribes to it. Cooks start from the event loop, so a
 * caller that runs none has to subscribe to the Output and wait itself.
 *
 * Errors: a failed cook posts its error on the inner node. The container shows, as
 * "<inner node>: <error>", the one that keeps Output from being cooked; once it is fixed the next
 * one shows, if any. The container's message is posted from the main thread, follows the inner one
 * as it changes and is cleared with it, unless another message has replaced it since.
 *
 * Disabled nodes: see ChannelNode::passesFirstInputThrough(). Disabling the container, or a group
 * around it, disables every node inside, so its result is an empty set.
 **/
class ChannelNetwork
    : public NetworkBuilder {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new ChannelNetwork(n);
    }

    ChannelNetwork(const NodePtr& node);

    virtual ~ChannelNetwork();

    static std::vector<std::string> builderTargets();

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_CHANNELNETWORK;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "ChannelNetwork";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    // A new network holds its Output node, with nothing connected.
    virtual void populateNewGraph() OVERRIDE FINAL;

    virtual void notifyNodeActivated(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeDeactivated(const NodePtr& node) OVERRIDE FINAL;

private:
    void requestFollowOutput();
    void followOutput();
    void showInnerError();

    // All of it belongs to the main thread.
    NodeWPtr _followed;
    std::unique_ptr<ChannelCookScheduler::Subscription> _subscription;
    std::string _shownError; //< the message this posted on the container
    bool _followRequested;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Channel_ChannelNetwork_h

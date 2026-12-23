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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetwork_h
#define Engine_Nodes_Network_CurveNet_CurveNetwork_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QMetaObject>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"

#define PLUGINID_NATRON_CURVENETWORK "CurveNetwork"
#define kCurveNetworkParamViewedNode "viewedNode"

NATRON_NAMESPACE_ENTER

/**
 * @brief A network builder for curves: the curve nodes inside it compute sets of sampled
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
 * Disabled nodes: see CurveNetNode::passesFirstInputThrough(). Disabling the container, or a group
 * around it, disables every node inside, so its result is an empty set.
 *
 * What the Curve Editor shows of it: the curves of its editor node (getEditorNode()). That is the
 * shown input of its Curve Viewer node when it holds one, and otherwise its viewed node, which the
 * user picks among its curve nodes and which is the Output node until then.
 **/
class CurveNetwork
    : public NetworkBuilder {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new CurveNetwork(n);
    }

    CurveNetwork(const NodePtr& node);

    virtual ~CurveNetwork();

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
        return PLUGINID_NATRON_CURVENETWORK;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "CurveNetwork";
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
    virtual void notifyNodeDestroying(const NodePtr& node) OVERRIDE FINAL;

    /**
     * @brief Whether node can be the viewed node: an active curve node of this network.
     **/
    bool canView(const NodePtr& node) const WARN_UNUSED_RETURN;

    /**
     * @brief The node picked with setViewedNode() while it can be viewed, and otherwise the
     * Output node; null when there is neither. Main thread.
     **/
    NodePtr getViewedNode() const WARN_UNUSED_RETURN;

    /**
     * @brief Makes node the viewed node, saved with the project; null or the Output node goes
     * back to the Output node. A node that cannot be viewed changes nothing. Main thread.
     **/
    void setViewedNode(const NodePtr& node);

    /**
     * @brief The first active Curve Viewer node inside, null when there is none. Main thread.
     **/
    NodePtr getCurveViewerNode() const WARN_UNUSED_RETURN;

    /**
     * @brief The node whose curves the Curve Editor shows for the network: the shown input of
     * the Curve Viewer node when there is one, null while that input is not connected, and
     * otherwise getViewedNode(). Main thread.
     **/
    NodePtr getEditorNode() const WARN_UNUSED_RETURN;

    /**
     * @brief Calls callback, from the event loop, after getEditorNode() or getViewedNode() may
     * have changed. Returns the id unwatchEditorNode() takes. Main thread.
     **/
    int watchEditorNode(std::function<void()> callback);

    void unwatchEditorNode(int id);

    /**
     * @brief For what changes the editor node without the network seeing it, such as a change
     * of a Curve Viewer's inputs. Main thread.
     **/
    void requestEditorNodeRefresh();

protected:
    virtual void initializeKnobs() OVERRIDE;

private:
    void requestFollowOutput();
    void followOutput();
    void showInnerError();
    void refreshEditorNode();
    void bindViewedNode(const NodePtr& node);

    // All of it belongs to the main thread.
    NodeWPtr _followed;
    std::unique_ptr<CurveNetCookScheduler::Subscription> _subscription;
    std::string _shownError; //< the message this posted on the container
    bool _followRequested;

    KnobStringWPtr _viewedNodeKnob; //< the script name of the viewed node, empty for Output
    NodeWPtr _viewed;
    QMetaObject::Connection _viewedRenamed;
    NodeWPtr _shownViewed; //< what the watchers were last told of
    NodeWPtr _shownEditor;
    std::map<int, std::function<void()>> _editorWatchers;
    int _nextEditorWatcher;
    bool _editorRefreshRequested;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetwork_h

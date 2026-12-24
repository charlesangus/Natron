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

#ifndef Engine_Nodes_Network_NetworkBuilder_h
#define Engine_Nodes_Network_NetworkBuilder_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/NodeGroup.h"

NATRON_NAMESPACE_ENTER

class NetworkNode;

/**
 * @brief A group whose sub-graph is a network: the nodes inside are network nodes wired by their
 * ports, and the builder turns them into one result for its targets. Users dive into it like any
 * group. One a user creates starts with populateNewGraph(); one loaded from a project holds what was saved.
 **/
class NetworkBuilder
    : public NodeGroup {
public:
    NetworkBuilder(const NodePtr& node,
                   const std::vector<std::string>& targets);

    virtual ~NetworkBuilder();

    // The targets the network is built for, in the order their stripes are drawn.
    const std::vector<std::string>& getTargets() const
    {
        return _targets;
    }

    bool supportsTarget(const std::string& target) const;

    /**
     * @brief Whether pluginId is a network node type (see NetworkNode::registerPlugin()) or a
     * builder (see registerBuilderPlugin()) with one of this builder's targets or hosted by one of
     * them: the types a user creates inside its graph, though they may be for internal use only. A
     * builder registered with hostTargets is hosted only by builders of those targets. A network
     * node type another kernel context owns (see kernelContextHostsPlugin()) is not, judged by the
     * context of the innermost kernel graph holding this builder or being it.
     **/
    bool hostsPlugin(const std::string& pluginId) const;

    /**
     * @brief Whether a node of pluginId may live in this builder's graph: any network node type
     * (see NetworkNode::registerPlugin()), a builder (see registerBuilderPlugin()) sharing one of
     * this builder's targets or hosted by one of them, plus Dots, Backdrops, the placeholder of a missing plug-in and
     * Inputs, which bring images in for image file ports. Compositing nodes do not. A builder registered
     * with hostTargets is accepted only by builders of those targets.
     **/
    bool acceptsPlugin(const std::string& pluginId) const;

    /**
     * @brief Whether this builder's graph holds the typed connectors of a Group (a
     * NetworkNodeLayout::groupConnector type) in place of Inputs. False by default.
     **/
    virtual bool acceptsGroupConnectors() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief How many NetworkNodeLayout::graphInput nodes the graph holds, standing for the
     * builder's inputs in place of Inputs; 0, the default, refuses them and takes Inputs.
     **/
    virtual int getGraphInputCount() const WARN_UNUSED_RETURN
    {
        return 0;
    }

    /**
     * @brief Whether node, a node of this builder's graph, is one the result is read from: by
     * default one of a NetworkNodeLayout::builderResult type. Any thread.
     **/
    virtual bool isResultNode(const NetworkNode& node) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether a result node of pluginId, a NetworkNodeLayout::builderResult type this
     * builder hosts, may be its result: builders of one target whose results differ each take
     * their own only. True by default.
     **/
    virtual bool acceptsResultPlugin(const std::string& /*pluginId*/) const WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief The active nodes of the graph the result is read from (see isResultNode()), in graph
     * order. Any thread.
     **/
    std::vector<NodePtr> getResultNodes() const WARN_UNUSED_RETURN;

    /**
     * @brief The first of getResultNodes(); null when there is none. Any thread.
     **/
    NodePtr getResultNode() const;

    /**
     * @brief Whether the graph holds an active node of pluginId that is not being destroyed. Any thread.
     **/
    bool holdsActiveNodeOf(const std::string& pluginId) const WARN_UNUSED_RETURN;

    /**
     * @brief The result nodes and every node of this builder's graph they read from through
     * their inputs, each once, the results first and every node ahead of the nodes it reads.
     * Empty with no result node. Any thread.
     **/
    std::vector<NodePtr> getResultUpstreamNodes() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether a node of pluginId, which acceptsPlugin() accepts, is refused here now: a
     * result node acceptsResultPlugin() refuses, or when the graph holds one already; in a Group (see acceptsGroupConnectors()) an
     * Input or a result node, elsewhere a Group connector; a graph input beyond
     * getGraphInputCount(), and an Input where there are graph inputs; a network node type another
     * kernel context owns, as hostsPlugin() judges; and, in a kernel-target builder, a
     * builder not registered with inNetworkMenu (see registerBuilderPlugin()). Builders of other
     * targets, such as material builders, nest freely. A curve-target builder refuses Inputs, such
     * nested builders except those it hosts, and every network node of other targets only. A
     * builder registered with hostTargets is refused outside its hosts. *reason, if given,
     * receives why.
     **/
    bool refusesNewNode(const std::string& pluginId,
                        std::string* reason) const;

    /**
     * @brief The parameters of this builder a knob of a node inside may be connected to as their
     * alias: user knobs of its type and dimension; for a choice, only those with the same entries,
     * since connecting gives the parameter the knob's menu. Main thread.
     **/
    std::vector<KnobIPtr> getConnectableParameters(const KnobIPtr& knob) const WARN_UNUSED_RETURN;

    /**
     * @brief Records pluginId as a NetworkBuilder subclass building for targets, so that it can
     * be nested inside builders sharing one of them. Called once per builder type at startup.
     * inNetworkMenu lists it with the network node types (see networkMenuPlugins()), for a builder
     * made to be created inside other builders, such as a Group. hostTargets are the targets of
     * the builders it sits in when they are not the ones it builds for, such as a kernel graph
     * that runs inside a curve network: it is accepted in those builders, refused in every other
     * builder that would not take it anyway, and listed in the menus of the hosts.
     **/
    static void registerBuilderPlugin(const std::string& pluginId,
                                      const std::vector<std::string>& targets,
                                      bool inNetworkMenu = false,
                                      const std::vector<std::string>& hostTargets = std::vector<std::string>());

    /**
     * @brief The plug-in ID and targets of every type a builder's node menu lists: the network
     * node types (see NetworkNode::registerPlugin()), in their order, then the builders registered
     * with inNetworkMenu, then those registered with hostTargets, listed with their host targets.
     **/
    static std::vector<std::pair<std::string, std::vector<std::string>>> networkMenuPlugins();

    /**
     * @brief Creates the nodes a builder the user creates starts with; never called for one loaded
     * from a project. Nothing by default.
     **/
    virtual void populateNewGraph() { }

    virtual bool isSubGraphUserVisible() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isPassThrough() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE;
    virtual void appendHashLeafDependents(std::vector<NodePtr>* leaves) const OVERRIDE;

protected:
    virtual bool isIdentity(double time,
                            const RenderScale& scale,
                            const RectI& roi,
                            ViewIdx view,
                            double* inputTime,
                            ViewIdx* inputView,
                            int* inputNb) OVERRIDE WARN_UNUSED_RETURN;

private:
    // The active NetworkNodeLayout::graphInput nodes of the graph.
    int countGraphInputs() const;

    // Whether pluginId is a builder registered with a host target this builder supports.
    bool isHostedHere(const std::string& pluginId) const;

    // False for a network node type another kernel context than this builder's owns.
    bool hostsKernelContextOf(const std::string& pluginId) const;

    const std::vector<std::string> _targets;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_NetworkBuilder_h

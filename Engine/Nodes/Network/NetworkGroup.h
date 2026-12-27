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

#ifndef Engine_Nodes_Network_NetworkGroup_h
#define Engine_Nodes_Network_NetworkGroup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a NetworkGroup reads from the Group Input and Group Output nodes inside it. A
 * connector node implements it next to its effect class, so the Group finds it by casting the
 * node's effect.
 **/
class NetworkGroupConnector {
public:
    virtual ~NetworkGroupConnector();

    // True for a Group Output, false for a Group Input.
    virtual bool isGroupOutputPort() const = 0;

    // The Port Name as the Group uses it; empty when it is not set.
    virtual std::string getPortName() const = 0;

    // getPortName(), else the node's label.
    virtual std::string getEffectivePortName() const = 0;

    // The type of the Group's port the connector is, in the target's own type names.
    virtual std::string getPortType() const = 0;

    // Group Output: the key the Group orders its outputs by; -1 before the Group gives it one.
    virtual int getOutputOrder() const
    {
        return -1;
    }

    virtual void setOutputOrder(int /*order*/)
    {
    }
};

/**
 * @brief A Group nested in a network: a builder that shows its connectors as ports. Its inputs
 * are its Group Input nodes, in their order keys' order, each named by its Port Name and typed by
 * its connector; its outputs are its Group Output nodes, likewise. A subclass supplies its
 * targets, its connectors and how its type names map onto port type classes.
 **/
class NetworkGroup
    : public NetworkBuilder,
      public NetworkPorts {
public:
    virtual ~NetworkGroup();

    // The Group the node is in; null when it is in none.
    static NetworkGroup* enclosingGroupOf(const NodePtr& node);

    // The node's Group Input or Group Output interface; null when it is neither.
    static NetworkGroupConnector* connectorOf(const NodePtr& node);

    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual bool acceptsGroupConnectors() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The Group Output nodes.
    virtual bool isResultNode(const NetworkNode& node) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The active Group Output nodes, in output order.
    std::vector<NodePtr> getGroupOutputNodes() const WARN_UNUSED_RETURN;

    // The connector of input inputNb's Group Input; null when there is none.
    NetworkGroupConnector* getGroupInputPortConnector(int inputNb) const;

    // The input whose Group Input node is connector; -1 when there is none.
    int getGroupInputIndex(const NodePtr& connector) const WARN_UNUSED_RETURN;

    // The Port Name of the input's Group Input, else its label.
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Rebuilds the outputs from the Group Output nodes, refreshes the inputs and emits
     * Node::outputsChanged(). Main thread. portsEdited is for a Port Name or a connector's
     * removal edited by the user: a port renamed keeps the connections it had, downstream and
     * upstream, and downstream inputs reading an output that is gone lose their choice. Inside a
     * PortBatch it runs when the batch ends.
     **/
    void refreshGroupPorts(bool portsEdited = false);

    /**
     * @brief What a connector inside calls when its Port Name or its type changed. Main thread.
     * A Group Input's renamed port also renames the Group's input label.
     **/
    void onConnectorEdited(const NodePtr& connector,
                           bool portNameEdited);

    /**
     * @brief Holds back, while it lives, the work the Group does for each node added to it and
     * each connector edited: rebuilding the ports, giving Group Outputs their order keys and the
     * subclass's own notifications. The outermost batch to end runs that work once. Main thread.
     * A node that is not a NetworkGroup, or one deleted meanwhile, is left alone.
     **/
    class PortBatch {
    public:
        explicit PortBatch(const NodePtr& groupNode);
        ~PortBatch();

        PortBatch(const PortBatch&) = delete;
        PortBatch& operator=(const PortBatch&) = delete;

    private:
        NodeWPtr _node;
        bool _begun;
    };

    void beginPortBatch();
    void endPortBatch();

    bool isBatchingPorts() const
    {
        return _portBatchDepth > 0;
    }

    // Runs what the batch held back so far and leaves it open, for a reader of the ports.
    void flushPortBatch();

    // For tests: how many nodes the Group's scans for its Group Outputs visited, in every Group.
    static U64 getConnectorScanVisitCount();

    // Why the Port Names cannot be used as they are, empty when they can: two Group Inputs, or two
    // Group Outputs, with one name.
    std::string getProblem() const;

    virtual NodePtr getPortsNode() const OVERRIDE FINAL;
    virtual const std::vector<std::string>& getPortTargets() const OVERRIDE FINAL;
    virtual std::vector<std::string> getPorts() const OVERRIDE FINAL;
    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const OVERRIDE;
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE FINAL;

    virtual bool hasVaryingOutputs() const OVERRIDE
    {
        return true;
    }

    virtual ConnectionCheckEnum checkPortInput(const std::string& inputLabel,
                                               const std::vector<std::string>& outputTargets,
                                               const OutputPortDescriptor& output,
                                               std::string* reason) const OVERRIDE FINAL;
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const OVERRIDE;

    virtual void notifyNodeActivated(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeDeactivated(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeNameChanged(const NodePtr& node) OVERRIDE FINAL;

protected:
    NetworkGroup(const NodePtr& node,
                 const std::vector<std::string>& targets);

    // The class of the target's type named type.
    virtual PortTypeClass getPortTypeClass(const std::string& type) const = 0;

    // An output port named name of the target's type type.
    OutputPortDescriptor describeOutputPort(const std::string& name,
                                            const std::string& type) const;

    // The Group's output for the Group Output connector: describeOutputPort() of its port.
    virtual OutputPortDescriptor describeGroupOutput(const NetworkGroupConnector& connector) const;

    // The targets input inputNb takes nodes of: the Group's.
    virtual std::vector<std::string> getInputPortTargets(int inputNb) const;

    virtual KnobStringPtr getInputOutputsKnob() const OVERRIDE FINAL;

    virtual void initializeKnobs() OVERRIDE;
    virtual void onKnobsLoaded() OVERRIDE;

    // Called once the outermost batch has ended and its held-back work has run. Main thread.
    virtual void onPortBatchEnded()
    {
    }

private:
    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;
    virtual void onInputConnectionChanged(int inputNb) OVERRIDE FINAL;

    // Gives node an output order key past the other Group Outputs' when it has none or another
    // Group Output holds its key.
    void assignOutputOrder(const NodePtr& node);

    // assignOutputOrder() for the Group Outputs a batch held back, in one scan.
    void assignPendingOutputOrders();

    void rebuildGroupPorts(bool portsEdited);

    // Runs the work a batch held back. Main thread.
    void runPendingPortWork();

    void setOutputPorts(std::vector<OutputPortDescriptor> outputs);

    KnobStringWPtr _inputOutputs;
    NetworkOutputList _outputs;
    // The input labels and output names as of the last refreshGroupPorts(); main thread.
    std::vector<std::string> _inputLabels;
    std::vector<std::string> _outputNames;

    // What open batches held back; main thread.
    int _portBatchDepth = 0;
    bool _portsPending = false;
    bool _portsEditedPending = false;
    std::vector<NodeWPtr> _pendingOrders;
    // A renamed node the base has not heard of yet, a Group Input over any other.
    NodeWPtr _pendingNameChange;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_NetworkGroup_h

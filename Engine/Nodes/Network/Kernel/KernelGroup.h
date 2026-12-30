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

#ifndef Engine_Nodes_Network_Kernel_KernelGroup_h
#define Engine_Nodes_Network_Kernel_KernelGroup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <optional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"

#define PLUGINID_KERNEL_GROUP "kernel_Group"
#define PLUGINID_KERNEL_GROUPINPUT "kernel_GroupInput"
#define PLUGINID_KERNEL_GROUPOUTPUT "kernel_GroupOutput"

// Group Input and Group Output: the name of the Group's port the connector is; empty names it
// after the node's label.
#define kKernelGroupParamPortName "portName"
// Group Input and Group Output: the type of the connector's value port, a choice of
// kernelAttributeTypes(). The connector's inner port is named kKernelValueOutput.
#define kKernelGroupParamType kKernelContextNodeParamType
// Group Output: the secret, saved key the Group orders its outputs by.
#define kKernelGroupOutputParamOrder "outputOrder"

NATRON_NAMESPACE_ENTER

/**
 * @brief Registers the Group Input and Group Output plug-ins for the kernel target. Main thread,
 * after registerKernelPortTypes(); once, later calls do nothing.
 **/
void registerKernelGroupPlugins();

/**
 * @brief What Group Input and Group Output share: a Port Name naming the Group's port, and a
 * Type typing it and the connector's inner value port.
 **/
class KernelGroupConnectorNode
    : public KernelTypedAttributeNode {
public:
    // The Port Name, trimmed; empty when it is not set.
    std::string getPortName() const;

    // getPortName(), else the node's label.
    std::string getEffectivePortName() const;

protected:
    KernelGroupConnectorNode(NodePtr node,
                             bool groupInput);

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    // Tells the enclosing Group its ports changed.
    void notifyGroup() const;
};

/**
 * @brief Group Input: one input of the enclosing Group. Inside, its value output carries what
 * the Group's input of the same name reads.
 **/
class KernelGroupInputNode
    : public KernelGroupConnectorNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelGroupInputNode(node);
    }

    explicit KernelGroupInputNode(NodePtr node);

    virtual bool isGroupInputConnector() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual int getGroupInputOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setGroupInputOrder(int order) OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    KnobIntWPtr _order;
};

/**
 * @brief Group Output: one output of the enclosing Group, named by its Port Name, carrying what
 * its value input reads.
 **/
class KernelGroupOutputNode
    : public KernelGroupConnectorNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelGroupOutputNode(node);
    }

    explicit KernelGroupOutputNode(NodePtr node);

    // The key the Group orders its outputs by; -1 before the Group gives it one.
    int getOutputOrder() const;
    void setOutputOrder(int order);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

private:
    KnobIntWPtr _order;
};

/**
 * @brief A Group of kernel nodes: a builder nested in a kernel network that shows its connectors
 * as ports. Its inputs are its Group Input nodes, in their order keys' order, each named by its
 * Port Name and typed by its Type; its outputs are its Group Output nodes, likewise. A Group
 * holds no stock Input nor result node of the builder around it, and connectors live in Groups
 * only.
 **/
class KernelGroup
    : public NetworkBuilder,
      public NetworkPorts {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new KernelGroup(n);
    }

    explicit KernelGroup(const NodePtr& node);

    virtual ~KernelGroup();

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
        return PLUGINID_KERNEL_GROUP;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Group";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual bool acceptsGroupConnectors() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The Group Output nodes.
    virtual bool isResultNode(const NetworkNode& node) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The active Group Output nodes, in output order: the roots the Group's code is made from.
    std::vector<NodePtr> getGroupOutputNodes() const WARN_UNUSED_RETURN;

    // The Group Input node of input inputNb; null when there is none.
    KernelGroupInputNode* getGroupInputConnector(int inputNb) const;

    // A new Group holds a float Group Input wired to a float Group Output.
    virtual void populateNewGraph() OVERRIDE FINAL;

    // The Port Name of the input's Group Input, else its label.
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Rebuilds the outputs from the Group Output nodes, refreshes the inputs and emits
     * Node::outputsChanged(). Main thread. portsEdited is for a Port Name or a connector's
     * removal edited by the user: a port renamed keeps the connections it had, downstream and
     * upstream, and downstream inputs reading an output that is gone lose their choice.
     **/
    void refreshGroupPorts(bool portsEdited = false);

    // Why the Port Names cannot be used as they are, empty when they can: two Group Inputs, or two
    // Group Outputs, with one name.
    std::string getProblem() const;

    virtual NodePtr getPortsNode() const OVERRIDE FINAL;
    virtual const std::vector<std::string>& getPortTargets() const OVERRIDE FINAL;
    virtual std::vector<std::string> getPorts() const OVERRIDE FINAL;
    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const OVERRIDE FINAL;
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE FINAL;

    virtual bool hasVaryingOutputs() const OVERRIDE FINAL
    {
        return true;
    }

    virtual ConnectionCheckEnum checkPortInput(const std::string& inputLabel,
                                               const std::vector<std::string>& outputTargets,
                                               const OutputPortDescriptor& output,
                                               std::string* reason) const OVERRIDE FINAL;
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const OVERRIDE FINAL;

    virtual void notifyNodeActivated(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeDeactivated(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeNameChanged(const NodePtr& node) OVERRIDE FINAL;

protected:
    virtual KnobStringPtr getInputOutputsKnob() const OVERRIDE FINAL;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;
    virtual void onInputConnectionChanged(int inputNb) OVERRIDE FINAL;

    // Gives node an output order key past the other Group Outputs' when it has none or another
    // Group Output holds its key.
    void assignOutputOrder(const NodePtr& node);

    KnobStringWPtr _inputOutputs;
    KernelOutputList _outputs;
    // The input labels and output names as of the last refreshGroupPorts(); main thread.
    std::vector<std::string> _inputLabels;
    std::vector<std::string> _outputNames;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelGroup_h

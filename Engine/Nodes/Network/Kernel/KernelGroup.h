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
#include "Engine/Nodes/Network/NetworkGroup.h"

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
    : public KernelTypedAttributeNode,
      public NetworkGroupConnector {
public:
    // The Port Name, trimmed; empty when it is not set.
    virtual std::string getPortName() const OVERRIDE FINAL;

    // getPortName(), else the node's label.
    virtual std::string getEffectivePortName() const OVERRIDE FINAL;

    // The Type knob's type.
    virtual std::string getPortType() const OVERRIDE FINAL;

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

    virtual bool isGroupOutputPort() const OVERRIDE FINAL
    {
        return false;
    }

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

    virtual bool isGroupOutputPort() const OVERRIDE FINAL
    {
        return true;
    }

    // The key the Group orders its outputs by; -1 before the Group gives it one.
    virtual int getOutputOrder() const OVERRIDE FINAL;
    virtual void setOutputOrder(int order) OVERRIDE FINAL;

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
    : public NetworkGroup {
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

    // The Group Input node of input inputNb; null when there is none.
    KernelGroupInputNode* getGroupInputConnector(int inputNb) const;

    // A new Group holds a float Group Input wired to a float Group Output.
    virtual void populateNewGraph() OVERRIDE FINAL;

protected:
    virtual PortTypeClass getPortTypeClass(const std::string& type) const OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelGroup_h

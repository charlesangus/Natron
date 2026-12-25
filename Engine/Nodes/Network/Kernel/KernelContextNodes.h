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

#ifndef Engine_Nodes_Network_Kernel_KernelContextNodes_h
#define Engine_Nodes_Network_Kernel_KernelContextNodes_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"

#define PLUGINID_KERNEL_CONTEXT "kernel_Context"
#define PLUGINID_KERNEL_OUTPUT "kernel_Output"
#define PLUGINID_KERNEL_READATTRIBUTE "kernel_ReadAttribute"
#define PLUGINID_KERNEL_WRITEATTRIBUTE "kernel_WriteAttribute"
#define PLUGINID_KERNEL_READFROMINPUT "kernel_ReadFromInput"
#define PLUGINID_KERNEL_GRAPHINPUT "kernel_GraphInput"

// The attribute name, on Read Attribute, Write Attribute and Read From Input.
#define kKernelContextNodeParamName "name"
// The kernel type of the value, on the same three nodes. Its choices are kernelAttributeTypes(), in order.
#define kKernelContextNodeParamType "type"
// Read Attribute: the components of the value used when the attribute is missing.
#define kKernelReadAttributeParamDefaultValue "defaultValue"
// Read Attribute: the string used when a string attribute is missing.
#define kKernelReadAttributeParamDefaultString "defaultString"
// Write Attribute: a choice of KernelExportMode.
#define kKernelWriteAttributeParamExport "export"
// Write Attribute: the port holding the value.
#define kKernelWriteAttributeValuePort "value"
// Write Attribute: an int; the node writes only where it is not zero.
#define kKernelWriteAttributeParamCondition "condition"
// Read From Input: which input to read, an index of the context's inputs.
#define kKernelReadFromInputParamInput "input"
// Read From Input: the element class, a choice of point, primitive, vertex and detail.
#define kKernelReadFromInputParamClass "elementClass"
// Read From Input: the element to read; below zero reads the element the kernel is on.
#define kKernelReadFromInputParamElement "element"
// The output of Read Attribute and Read From Input.
#define kKernelValueOutput "value"

NATRON_NAMESPACE_ENTER

enum class KernelExportMode {
    Never = 0,
    Always = 1,
    WhenInputConnected = 2,
};

/**
 * @brief The value types an attribute node offers, in the order of its Type choice: float, int,
 * vector2, vector, vector4, matrix3, matrix and string.
 **/
const std::vector<std::string>& kernelAttributeTypes();

// The labels of kernelAttributeTypes(), in the same order.
const std::vector<std::string>& kernelAttributeTypeLabels();

/** @brief The type prefix the kernel language writes before '@' for a value of type; empty for an unknown type. */
std::string kernelAttributePrefix(const std::string& type);

/** @brief Whether name can be written after '@': a letter or '_' followed by letters, digits and '_'. */
bool isKernelAttributeName(const std::string& name);

// The plug-ins whose ports or choices a kernel context shapes, registered once per context.
enum class KernelContextPlugin {
    Context,
    GraphInput,
    Output,
    ReadFromInput,
};

/**
 * @brief The plug-in ID of kind for context: PLUGINID_KERNEL_CONTEXT and its siblings for the
 * geometry context, "kernel_<id>_Context", "kernel_<id>_GraphInput", "kernel_<id>_Output" and
 * "kernel_<id>_ReadFromInput" for any other.
 **/
std::string kernelContextPluginId(const KernelContext& context,
                                  KernelContextPlugin kind);

/**
 * @brief The id of the context registerKernelContextPlugins() registered pluginId for; empty for
 * a plug-in no context owns, such as Read Attribute and Write Attribute. Any thread.
 **/
std::string kernelContextIdOfPlugin(const std::string& pluginId);

/**
 * @brief Whether a graph of context may hold a node of pluginId: false only for a plug-in another
 * context owns. A null context, outside any kernel graph, holds any. Any thread.
 **/
bool kernelContextHostsPlugin(const KernelContext* context,
                              const std::string& pluginId);

/**
 * @brief Registers the Context, Input, Output and Read From Input plug-ins of context (see
 * kernelContextPluginId()), and Read Attribute and Write Attribute, which every context shares,
 * for the kernel target. Context and Input output the context's builtins and standard attributes,
 * Output has an input for each standard attribute, and Read From Input offers the context's
 * inputs. Main thread, after registerKernelPortTypes(); once per context id, later calls with the
 * same id do nothing. A Context or Input node outputs the builtins its read input offers (see
 * KernelContext::hasInputBuiltin()).
 **/
void registerKernelContextPlugins(const KernelContext& context);

/**
 * @brief The Context node: an output for every builtin and every standard attribute of the
 * kernel context it sits in.
 **/
class KernelContextNode
    : public KernelNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelContextNode(node);
    }

    explicit KernelContextNode(NodePtr node);

    /**
     * @brief "$out.<name> = @ptnum;" for a builtin, "$out.<name> = v@P;" for an attribute, one line
     * per output; an output output() names as empty is left out, since reading an attribute the
     * geometry holds with another type fails the run. An input other than 0 reads its attributes
     * as v@opinputN_P and its counts through KernelContext::readInputBuiltin().
     **/
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;

    // The builtins its read input offers and the standard attributes of the context it sits in; its layout's outside a kernel builder.
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

protected:
    // The input of the kernel the outputs read: the one the kernel runs over for a Context.
    virtual int getReadInput() const
    {
        return 0;
    }
};

/**
 * @brief An input of a kernel graph (see NetworkBuilder::getGraphInputCount()): it stands for one
 * of the graph's inputs, and its outputs are the Context's, read from the element of that input
 * whose number is the number of the element the kernel runs on.
 **/
class KernelGraphInputNode
    : public KernelContextNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelGraphInputNode(node);
    }

    explicit KernelGraphInputNode(NodePtr node);

    virtual bool isGroupInputConnector() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // A required input left unconnected would stop the viewer rerendering after an edit.
    virtual bool isGroupInputOptional() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual int getGroupInputOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setGroupInputOrder(int order) OVERRIDE FINAL;

    // The input of the enclosing graph the node stands for; 0 outside one.
    int getInputIndex() const;

protected:
    virtual int getReadInput() const OVERRIDE FINAL
    {
        return getInputIndex();
    }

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
 * @brief The Output node, the builder's result: an input for every standard attribute of the
 * kernel context, written back only when connected. A builder holds one and it cannot be deleted.
 * It is emitted after every Write Attribute, so it wins an attribute one of them also writes.
 **/
class KernelOutputNode
    : public KernelNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelOutputNode(node);
    }

    explicit KernelOutputNode(NodePtr node);

    // "v@P = <input>;" for each connected input.
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;
};

/**
 * @brief What Read Attribute, Write Attribute and Read From Input share: an attribute name and a
 * Type knob that sets the type of the node's value port.
 **/
class KernelTypedAttributeNode
    : public KernelNode {
public:
    // The kernel type the Type knob picks.
    std::string getValueType() const;

    // The attribute name, empty when it is not set.
    std::string getAttributeName() const;

    // Why the node cannot be emitted, empty when it can.
    std::string getProblem() const;

    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

    virtual bool hasVaryingOutputs() const OVERRIDE;

    virtual PortDescriptor describeInputPort(const NetworkAttribute& attribute) const OVERRIDE;

    virtual bool hasVaryingInputs() const OVERRIDE;

    virtual void followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets) OVERRIDE;

protected:
    // typedOutput: the Type knob types the output named "value"; otherwise the input of that name.
    KernelTypedAttributeNode(NodePtr node,
                             bool typedOutput);

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    // Whether the input named port has an upstream node.
    bool isPortConnected(const std::string& port) const;

private:
    const bool _typedOutput;
};

/**
 * @brief Reads the attribute Name, as the type Type, of the element the kernel is on.
 **/
class KernelReadAttributeNode
    : public KernelTypedAttributeNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelReadAttributeNode(node);
    }

    explicit KernelReadAttributeNode(NodePtr node);

    // The literal of the Default Value knobs for the node's type, which a missing attribute should read.
    std::string getDefaultLiteral() const;

    // "$out.value = f@name;"
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;
};

/**
 * @brief Writes its value input to the attribute Name, according to Export: never, always, or
 * only when the input is connected; and then only on the elements where its Condition is not zero.
 **/
class KernelWriteAttributeNode
    : public KernelTypedAttributeNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelWriteAttributeNode(node);
    }

    explicit KernelWriteAttributeNode(NodePtr node);

    KernelExportMode getExportMode() const;

    // Whether the node writes under its Export choice and its connections: a root the code generator always emits.
    bool isExported() const;

    /**
     * @brief "f@name = <value>;" when exported, inside "if (<condition>) { }" unless the condition
     * is an unconnected, unanimated knob that is on; an unconnected value input under Always
     * writes the type's zero.
     **/
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;
};

/**
 * @brief Reads the attribute Name of one of the context's inputs, of the Class elements, at the
 * element index.
 **/
class KernelReadFromInputNode
    : public KernelTypedAttributeNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelReadFromInputNode(node);
    }

    explicit KernelReadFromInputNode(NodePtr node);

    // The context input the Input choice picks.
    int getInputIndex() const;

    // "$out.value = point(1, "name", <element>);", prim, vertex, or detail(1, "name") for the detail class.
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelContextNodes_h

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

#ifndef Engine_Nodes_Network_Kernel_KernelStructureNodes_h
#define Engine_Nodes_Network_Kernel_KernelStructureNodes_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/Kernel/KernelNode.h"

#define PLUGINID_KERNEL_CODE "kernel_Code"

// The kernel source the Code node runs.
#define kKernelCodeParamCode "code"
// The Code node's inputs, one "<type> <name>" per line.
#define kKernelCodeParamInputs "inputs"
// The Code node's outputs, one "<type> <name>" per line.
#define kKernelCodeParamOutputs "outputs"

NATRON_NAMESPACE_ENTER

// One typed, named port of a Code node.
struct KernelCodePort {
    std::string type;
    std::string name;
};

/**
 * @brief The ports text lists, a "<type> <name>" per line, blank lines left out. A line that is not
 * a type and a name, names a type the kernel lacks, or a name that cannot be a local (not an
 * identifier, a reserved word, a repeat of an earlier line's, or one of reserved) is left out and
 * explained in *problems, if given.
 **/
std::vector<KernelCodePort> parseKernelCodePorts(const std::string& text,
                                                 const std::vector<std::string>& reserved,
                                                 std::vector<std::string>* problems);

/**
 * @brief Registers the structure plug-ins for the kernel target: Code. Main thread, after
 * registerKernelPortTypes(); once, later calls do nothing.
 **/
void registerKernelStructurePlugins();

/**
 * @brief The Code node: kernel source of the user's own, with the typed inputs and outputs the
 * user lists. The generated source runs it in a scope of its own, where each input is a local
 * of its name holding what the input reads and each output a local of its name, zero until the
 * code sets it; the outputs leave the scope when the code is done. An error in the code is
 * reported on this node with a line number counted from the code's first line.
 **/
class KernelCodeNode
    : public KernelNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelCodeNode(node);
    }

    explicit KernelCodeNode(NodePtr node);

    std::string getCode() const;

    // The inputs and outputs the lists make, those with a problem left out. Any thread.
    std::vector<KernelCodePort> getInputs() const;

    std::vector<KernelCodePort> getOutputs() const;

    // Why the lists cannot be used as they are, empty when they can.
    std::string getProblem() const;

    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;

    virtual UserLines userLines() const OVERRIDE;

    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

    virtual bool hasVaryingOutputs() const OVERRIDE;

protected:
    virtual void restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization) OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

private:
    // The names the lists may not use: the code's own knobs and the context's builtins.
    std::vector<std::string> reservedNames() const;

    std::string textOf(const char* knob) const;

    // Makes the lists' ports the node's attributes and outputs, leaving the inputs as they are.
    void setPortLists(const std::string& inputs,
                      const std::string& outputs);

    // The inputs and outputs the knobs' lists make, and what is wrong with them.
    void readLists(std::vector<KernelCodePort>* inputs,
                   std::vector<KernelCodePort>* outputs,
                   std::vector<std::string>* problems) const;

    std::string bodyOf() const;

    std::atomic<const std::vector<OutputPortDescriptor>*> _outputs;
    // Every list of outputs ever set, so that a reference getOutputPorts() gave stays valid.
    std::vector<std::unique_ptr<const std::vector<OutputPortDescriptor>>> _outputHistory;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelStructureNodes_h

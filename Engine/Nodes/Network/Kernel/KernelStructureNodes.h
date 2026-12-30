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

#include "Engine/Kernel/KernelDiagnostics.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"

#define PLUGINID_KERNEL_CODE "kernel_Code"

// The kernel source the Code node runs.
#define kKernelCodeParamCode "code"
// The Code node's inputs, one "<type> <name>" per line.
#define kKernelCodeParamInputs "inputs"
// The Code node's outputs, one "<type> <name>" per line.
#define kKernelCodeParamOutputs "outputs"

#define PLUGINID_KERNEL_FORLOOPBEGIN "kernel_ForLoopBegin"
#define PLUGINID_KERNEL_FORLOOPEND "kernel_ForLoopEnd"
#define PLUGINID_KERNEL_WHILELOOPBEGIN "kernel_WhileLoopBegin"
#define PLUGINID_KERNEL_WHILELOOPEND "kernel_WhileLoopEnd"

// The values a block's Begin or End carries, one "<type> <name>" per line.
#define kKernelBlockParamValues "values"
// While Loop Begin: whether the block runs. While Loop End: whether it runs again.
#define kKernelBlockParamCondition "condition"
// For Loop End: how many times the block runs, the Begin's iteration output on the first run and
// what it goes up by from one run to the next.
#define kKernelBlockParamIterations "iterations"
#define kKernelBlockParamStart "start"
#define kKernelBlockParamStep "step"
// For Loop End: whether to end the block after this run, from the values it leaves.
#define kKernelBlockParamStopCondition "stopCondition"
// The End's port that reads its Begin's kKernelBlockOutput, which pairs the two.
#define kKernelBlockBeginPort "begin"
#define kKernelBlockOutput "block"
// For Loop Begin: start plus step for each earlier run. While Loop Begin: the runs before this
// one.
#define kKernelBlockIterationOutput "iteration"
// For Loop End and While Loop End: the block's name, which colours its hull in the node graph.
// The other loop ends' name knobs share the script name, so a created pair names any of them.
#define kKernelBlockParamLoopName "loopName"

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
 * @brief Outputs that follow a node's knobs: set on the main thread, read on any. Every list ever
 * set stays alive until the node is deleted, so that a reference get() gave stays valid.
 **/
class KernelOutputList {
public:
    // Null before the first set().
    const std::vector<OutputPortDescriptor>* get() const
    {
        return _current.load(std::memory_order_acquire);
    }

    // Every list set stays in memory for the list's life, since get() hands out raw pointers;
    // setting the current list again keeps no copy.
    void set(std::vector<OutputPortDescriptor> outputs);

private:
    std::atomic<const std::vector<OutputPortDescriptor>*> _current { nullptr };
    std::vector<std::unique_ptr<const std::vector<OutputPortDescriptor>>> _history;
};

/**
 * @brief Registers the structure plug-ins for the kernel target: Code and the For Loop and While
 * Loop blocks. Main thread, after registerKernelPortTypes(); once, later calls do nothing.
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
    : public KernelNode,
      public KernelSourceDiagnoser {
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

    /**
     * @brief Compiles source as this node's code in a scope of its own, as the generated source
     * runs it, with the inputs and outputs the lists make, against the binding of the graph's
     * context and the graph's parameters; error lines count from the code's first line. The rest
     * of the graph is not compiled with it. True when the node is in no kernel graph.
     **/
    virtual bool diagnoseKernelSource(const std::string& source,
                                      KernelCompileError& error) const OVERRIDE WARN_UNUSED_RETURN;

    /** @brief Its declared inputs, then its outputs, as eVariable entries of input 0. */
    virtual std::vector<KernelInputAttribute> kernelInputAttributes(int input) const OVERRIDE WARN_UNUSED_RETURN;

    /** @brief The graph's parameters. */
    virtual std::vector<std::string> kernelParameterNames() const OVERRIDE WARN_UNUSED_RETURN;

protected:
    virtual void initializeKnobs() OVERRIDE;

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

    KernelOutputList _outputs;
    // The names setPortLists() last made ports of, in list order; main thread.
    std::vector<std::string> _inputNames;
    std::vector<std::string> _outputNames;
};

enum class KernelBlockKind {
    ForLoop,
    WhileLoop,
};

/**
 * @brief The Begin or the End of a For Loop or While Loop block. The End's begin input reads the
 * Begin's block output, which pairs them. The nodes downstream of the Begin and upstream of the
 * End run inside the block: the End's Iterations times for a For Loop, or until the End's stop condition
 * holds after a run, and, for a While Loop, while the Begin's condition holds at the start and the
 * End's condition after each run. The values the Begin carries are its inputs before the block and its outputs
 * inside it; the End's inputs give the values a run leaves (an unconnected one leaves the value as
 * it was), and its outputs are the values after the block. A Begin and an End that are not a pair
 * pass their inputs on unchanged, and the code generator reports them.
 **/
class KernelBlockNode
    : public KernelNode,
      public LoopBlockOutline {
public:
    template <KernelBlockKind kind, bool begin>
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelBlockNode(node, kind, begin);
    }

    KernelBlockNode(NodePtr node,
                    KernelBlockKind kind,
                    bool begin);

    KernelBlockKind getKind() const
    {
        return _kind;
    }

    bool isBegin() const
    {
        return _begin;
    }

    // "For Loop" or "While Loop".
    static std::string kindLabel(KernelBlockKind kind);

    // The type of the block output and begin input of kind's blocks, which joins nothing else.
    static std::string linkType(KernelBlockKind kind);

    static bool isLinkType(const std::string& type);

    // The values the list makes, those with a problem left out. Any thread.
    std::vector<KernelCodePort> getValues() const;

    // Why the list cannot be used as it is, empty when it can.
    std::string getProblem() const;

    // What the node gives when it is not one of a pair: its values as they come in.
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;

    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

    virtual bool hasVaryingOutputs() const OVERRIDE;

    // The loop block an End ends, for the node graph's hull.
    virtual std::string getBlockLoopName() const OVERRIDE;

    virtual std::vector<NodePtr> getBlockBegins() const OVERRIDE;

    virtual KnobStringPtr getBlockNameKnob() const OVERRIDE;

    // Every input: the values a run leaves, the condition and the Begin's block output.
    virtual std::vector<int> getBlockBodyInputs() const OVERRIDE;

protected:
    virtual void restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization) OVERRIDE;

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    virtual bool endsOutlinedBlock() const OVERRIDE;

    virtual bool beginsOutlinedBlock() const OVERRIDE;

private:
    std::vector<KernelCodePort> readValues(const std::string& text,
                                           std::vector<std::string>* problems) const;

    std::string valuesText() const;

    // Makes the list's values the node's attributes and outputs, leaving the inputs as they are.
    void setValueList(const std::string& text);

    const KernelBlockKind _kind;
    const bool _begin;
    KernelOutputList _outputs;
    // The names setValueList() last made ports of, in list order; main thread.
    std::vector<std::string> _valueNames;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelStructureNodes_h

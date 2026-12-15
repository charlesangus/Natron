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

#ifndef Engine_Nodes_Network_Kernel_KernelNode_h
#define Engine_Nodes_Network_Kernel_KernelNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QObject>

#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A node of a kernel network, built from the kernel manifest: its port types and its code
 * follow its signature, chosen on the Signature knob or, under Auto, taken from the types of what
 * its inputs read.
 **/
class KernelNode
    : public NetworkNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelNode(node);
    }

    explicit KernelNode(NodePtr node);

    virtual ~KernelNode();

    // Null when the node's plug-in has no kernel spec. Any thread.
    std::shared_ptr<const KernelNodeSpec> getSpec() const
    {
        return _spec;
    }

    /**
     * @brief The signature the node computes in; null when the node has no spec. Any thread: it is
     * the one refreshSignature() last chose.
     **/
    const KernelSignature* getActiveSignature() const;

    // Whether the Signature knob is on Auto. Main thread.
    bool isSignatureAuto() const;

    /**
     * @brief The knob holding attribute's value under the active signature: an input whose
     * signatures give it types of different knobs has a knob per type, named
     * "<attribute>_<type>" but for the attribute's own type, and only the active one is shown.
     * Null for an attribute without a knob. Any thread.
     **/
    KnobIPtr getInputKnob(const std::string& attribute) const;

    /**
     * @brief The active signature's code, every "$in.<name>" replaced by input(name) and every
     * "$out.<name>" by output(name); empty when the node has no spec. Any thread.
     **/
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const;

    // A run of lines of expandCode()'s result that the user wrote, from 1.
    struct UserLines {
        int first = 0;
        int count = 0;
    };

    /**
     * @brief Where in expandCode()'s result the lines the user wrote begin, so that an error in
     * them is reported against those lines alone; count zero for a node with none. Any thread.
     **/
    virtual UserLines userLines() const
    {
        return UserLines();
    }

    /**
     * @brief Chooses the active signature again from the Signature knob and, under Auto, the
     * connected inputs: the first signature that every connected input reads its own type in,
     * else the first that every connected input can convert to, else the first. Ports and
     * outputs are republished when it changes. Main thread.
     **/
    void refreshSignature();

    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

    virtual bool hasVaryingOutputs() const OVERRIDE;

    virtual PortDescriptor describeInputPort(const NetworkAttribute& attribute) const OVERRIDE;

    virtual bool hasVaryingInputs() const OVERRIDE;

    // Under Auto, whether a signature takes output on attribute's port and the other connected inputs as they are.
    virtual bool acceptsInput(const NetworkAttribute& attribute,
                              const std::vector<std::string>& outputTargets,
                              const OutputPortDescriptor& output,
                              const std::vector<std::string>& inputTargets,
                              std::string* reason) const OVERRIDE;

    // Chooses the first signature with an output input reads without converting, else the first with one that feeds it.
    virtual void followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets) OVERRIDE;

protected:
    virtual void initializeKnobs() OVERRIDE;

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

private:
    // The port attribute describes under signature.
    PortDescriptor portUnder(const KernelSignature& signature,
                             const NetworkAttribute& attribute) const;

    // The signature index the Signature knob picks; -1 for Auto.
    int chosenSignature() const;

    struct ConnectedInput {
        const NetworkAttribute* attribute;
        OutputPortDescriptor output;
        std::vector<std::string> targets;
    };

    // What each connected input but the one of excluded reads.
    std::vector<ConnectedInput> connectedInputs(const std::string& excluded) const;

    // The first signature every input reads its own type in when exact, else can convert to; -1 for none.
    int firstSignatureTaking(const std::vector<ConnectedInput>& inputs,
                             bool exact) const;

    int resolveSignature() const;

    void applySignature(int signature,
                        bool force);

    // Shows the knobs of attributes only the active signature's code reads, hides those only other
    // signatures' code reads.
    void refreshValueKnobs();

    // Gives each input a knob for every other type its signatures give it a value knob of.
    void createTypedKnobs();

    /**
     * @brief Moves the values of the inputs' knobs under signature from to their knobs under
     * signature to, where those hold no value of their own: a lone value fills every component,
     * a vector gives its first components.
     **/
    void carryInputValues(int from,
                          int to);

    // Refreshes the signature when a node an input reads changes its outputs.
    void watchUpstreams();

    std::shared_ptr<const KernelNodeSpec> _spec;
    std::atomic<int> _active;
    // For each input with knobs of several types, its knob of each type, its own included.
    std::map<std::string, std::map<std::string, KnobIWPtr>> _typedKnobs;
    std::vector<QMetaObject::Connection> _upstreamConnections;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelNode_h

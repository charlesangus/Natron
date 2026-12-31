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

#ifndef Engine_Nodes_Network_NetworkPorts_h
#define Engine_Nodes_Network_NetworkPorts_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/PortDescriptor.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The named, typed ports of a node of a port network: a network node, or a builder nested
 * in a network that shows its inner connectors as ports. Its inputs are its ports, in order, each
 * labelled by the port's name; the output each input reads is named on the downstream node, and
 * connection checks go through this interface whatever the two nodes are.
 **/
class NetworkPorts {
public:
    enum ConnectionCheckEnum {
        eConnectionOk = 0,
        eConnectionNoCommonTarget,
        eConnectionNoSuchOutput,
        eConnectionNoSuchInput,
        eConnectionTypeMismatch,
        // An image file port takes an image, not a network node's output.
        eConnectionImageOnly,
        // An Input of a builder carries an image, which only an image file port takes.
        eConnectionNotAnImage,
    };

    NetworkPorts() = default;

    NetworkPorts(const NetworkPorts&) = delete;
    NetworkPorts& operator=(const NetworkPorts&) = delete;

    virtual ~NetworkPorts();

    // The node whose inputs the ports are; null once it is gone.
    virtual NodePtr getPortsNode() const = 0;

    // The targets the node is built for.
    virtual const std::vector<std::string>& getPortTargets() const = 0;

    /**
     * @brief The shown ports, in input order: the inputs' labels. Any thread.
     **/
    virtual std::vector<std::string> getPorts() const = 0;

    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const = 0;

    /**
     * @brief The node's outputs. Any thread; the vector must outlive the node.
     **/
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const = 0;

    /**
     * @brief Whether getOutputPorts() changes with the node's state, emitting
     * Node::outputsChanged() when it does.
     **/
    virtual bool hasVaryingOutputs() const = 0;

    /**
     * @brief The default of the node's Hide Inputs knob.
     **/
    virtual bool hidesInputsByDefault() const
    {
        return false;
    }

    /**
     * @brief Whether the port inputLabel, one of getPorts(), may read output of a node built for
     * outputTargets, which shares a target with this node. *reason, if given, receives why not
     * for eConnectionTypeMismatch.
     **/
    virtual ConnectionCheckEnum checkPortInput(const std::string& inputLabel,
                                               const std::vector<std::string>& outputTargets,
                                               const OutputPortDescriptor& output,
                                               std::string* reason) const
        = 0;

    /**
     * @brief Whether this node's outputs are file paths an image file port reads: a Group Input
     * of a path type, which stands for an image the enclosing Group takes from an Input outside.
     **/
    virtual bool carriesImagePath() const
    {
        return false;
    }

    /**
     * @brief Whether output, one of getOutputPorts() or getRetypedOutputs(), is a file path an
     * image file port reads. carriesImagePath() by default.
     **/
    virtual bool outputCarriesImagePath(const OutputPortDescriptor& /*output*/) const
    {
        return carriesImagePath();
    }

    /**
     * @brief What output outputName may be instead when a connection judges it, for a node that
     * then takes the type its new reader reads: empty, the default, for a node that keeps its
     * type. checkConnection() accepts a connection one of them makes. Any thread; the vector
     * must outlive the node.
     **/
    virtual const std::vector<OutputPortDescriptor>& getRetypedOutputs(const std::string& outputName) const;

    /**
     * @brief Whether the image file port inputLabel, one of getPorts(), may read output, a file
     * path of a node with carriesImagePath() built for outputTargets: when output has the port's
     * own type, on a shared target. eConnectionImageOnly for a port that is not an image file
     * port, or of another type.
     **/
    virtual ConnectionCheckEnum checkImagePortInput(const std::string& /*inputLabel*/,
                                                    const std::vector<std::string>& /*outputTargets*/,
                                                    const OutputPortDescriptor& /*output*/,
                                                    std::string* /*reason*/) const
    {
        return eConnectionImageOnly;
    }

    /**
     * @brief Whether source, which has no ports, may feed input inputNb.
     **/
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const
        = 0;

    /**
     * @brief Whether the port inputLabel, one of getPorts(), reads a whole node
     * (PortDescriptor::wholeNode).
     **/
    bool isWholeNodeInput(const std::string& inputLabel) const WARN_UNUSED_RETURN;

    /**
     * @brief The output named name, the first output for an empty name; null when there is none.
     **/
    const OutputPortDescriptor* findOutput(const std::string& name) const;

    /**
     * @brief The output of input's upstream node the input reads, empty for that node's first.
     * Removing the port drops its entry, and so does connecting the input to a node other than
     * the one it was last connected to, or to one without that output. A disconnected input keeps
     * its entry until it is connected again.
     **/
    std::string getOutputForInput(const std::string& inputLabel) const;

    void setOutputForInput(const std::string& inputLabel,
                           const std::string& outputName);

    /**
     * @brief Whether input inputLabel, one of getPorts(), may be set to read outputName: an empty
     * name always, any name while the input is disconnected, else when checkConnection() accepts
     * it from the node the input reads. What a script's output choice goes through.
     **/
    bool acceptsOutputForInput(const std::string& inputLabel,
                               const std::string& outputName) const;

    /**
     * @brief Whether input inputLabel of downstream may read output outputName of upstream: the
     * nodes must share a target, the output must exist, the input must be a shown port and
     * downstream's checkPortInput() must accept the output, or one of upstream's retyped outputs
     * for it. A whole-node input takes any node of a shared target under the empty output name,
     * and no other name. *reason, if given, receives why a refused connection is refused.
     **/
    static ConnectionCheckEnum checkConnection(const NetworkPorts& upstream,
                                               const std::string& outputName,
                                               const NetworkPorts& downstream,
                                               const std::string& inputLabel,
                                               std::string* reason = nullptr);

    /**
     * @brief checkConnection() for output, one of upstream's outputs or retyped outputs, as it
     * is: none of upstream's retyped outputs stands in for it.
     **/
    static ConnectionCheckEnum checkOutputConnection(const NetworkPorts& upstream,
                                                     const OutputPortDescriptor& output,
                                                     const NetworkPorts& downstream,
                                                     const std::string& inputLabel,
                                                     std::string* reason = nullptr);

    /**
     * @brief The inputs of the network nodes reading this node, as (reader, input label), through
     * Dots. Main thread.
     **/
    std::vector<std::pair<NodePtr, std::string>> getReaders() const;

    /**
     * @brief checkConnection() for connecting upstream, or the node it passes on through Dots,
     * to input inputNb of downstream. It reads the output downstream names for that input when
     * upstream has it and is the node that input last had, if any; upstream's first otherwise.
     * Between a node with ports and any other node only checkGroupInputConnection() applies, and
     * a downstream node without ports takes anything.
     **/
    static ConnectionCheckEnum checkInputConnection(const NodePtr& upstream,
                                                    const Node& downstream,
                                                    int inputNb,
                                                    std::string* reason = nullptr);

    /**
     * @brief Whether connectPort(inputNb, upstream, outputName) would connect: checkConnection()
     * accepts it and it makes no cycle. *reason, if given, receives why not.
     **/
    bool canConnectPort(int inputNb,
                        const NodePtr& upstream,
                        const std::string& outputName,
                        std::string* reason = nullptr) const;

    /**
     * @brief Connects input inputNb to output outputName of upstream, replacing what the input
     * had, so that it reads that output from the start. A null upstream disconnects the input and
     * leaves it naming outputName. False, changing nothing, when canConnectPort() refuses it.
     * Main thread.
     **/
    bool connectPort(int inputNb,
                     const NodePtr& upstream,
                     const std::string& outputName,
                     std::string* reason = nullptr);

    /**
     * @brief Why a connection checkConnection() refused is refused, empty for eConnectionOk.
     **/
    static std::string connectionCheckReason(ConnectionCheckEnum check);

    /**
     * @brief Whether after is before with one port renamed: the same count, exactly one position
     * differing, the old name gone and the new one not already a port. *from and *to receive the
     * names. Anything else is ports added and removed.
     **/
    static bool detectPortRename(const std::vector<std::string>& before,
                                 const std::vector<std::string>& after,
                                 std::string* from,
                                 std::string* to);

protected:
    // The secret knob holding the inputs' output names, as label=output entries; null before
    // the node's knobs exist.
    virtual KnobStringPtr getInputOutputsKnob() const = 0;

    std::map<std::string, std::string> getInputOutputs() const;

    void setInputOutputs(const std::map<std::string, std::string>& outputs);

    // Drops the output names and recorded upstream nodes of inputs that are no longer ports.
    void pruneInputOutputs();

    /**
     * @brief Records what input inputNb is connected to, for a load or a paste, which connect
     * inputs without the change notification noteInputChanged() handles.
     **/
    void noteInputConnected(int inputNb);

    /**
     * @brief After input inputNb was connected or disconnected: drops its output name when it now
     * reads another node, or a node without that output.
     **/
    void noteInputChanged(int inputNb);

    /**
     * @brief Moves the output name and recorded upstream of input from to input to, so the
     * input under its new name keeps reading the same upstream output.
     **/
    void renamePortEntry(const std::string& from,
                         const std::string& to);

    /**
     * @brief Brings downstream output choices in line with the output names after: if exactly
     * one name differs between before and after, inputs that read it now name the new one;
     * otherwise inputs that read a name absent from after lose their choice. Downstream is every
     * network node reading this node, through Dots. Main thread.
     **/
    void noteOutputsChanged(const std::vector<std::string>& before,
                            const std::vector<std::string>& after);

private:
    // The node each port was last connected to, not saved.
    std::map<std::string, NodeWPtr> _portUpstreams;
};

/**
 * @brief Outputs that follow a node's knobs: set on the main thread, read on any. Every list ever
 * set stays alive until the node is deleted, so that a reference get() gave stays valid.
 **/
class NetworkOutputList {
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
 * @brief The node a network input reads: input inputNb of node as connected, through Dots, and
 * without stepping out of a group through its connectors, since inside a network a connector is
 * the node the input reads.
 **/
NodePtr networkInputOf(const Node& node,
                       int inputNb);

// node, or the node it passes on through Dots.
NodePtr networkThroughDots(NodePtr node);

// The ports of effect, null when it has none.
NetworkPorts* networkPortsOf(EffectInstance* effect);

const NetworkPorts* networkPortsOf(const EffectInstance* effect);

NetworkPorts* networkPortsOf(const NodePtr& node);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_NetworkPorts_h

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

#ifndef Engine_Nodes_Network_Kernel_KernelCodegen_h
#define Engine_Nodes_Network_Kernel_KernelCodegen_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

class KernelContext;
class NetworkBuilder;

// A message about one node of the network.
struct KernelGenMessage {
    NodePtr node;
    std::string message;
};

struct KernelGenOptions {
    // When unconnected inputs are read from their knobs.
    double time = 0.;
    ViewIdx view = ViewIdx(0);
    /**
     * @brief Whether the geometry the kernel runs on has the attribute a Read Attribute reads,
     * as geoKernelFindsAttribute() answers; unset when the geometry is unknown. A Read Attribute
     * whose attribute it says is missing gives its default value instead of reading.
     **/
    std::function<bool(const std::string&)> attributeExists;
};

/**
 * @brief The kernel source of a network and where each part of it comes from.
 **/
struct KernelGenResult {
    std::string source;
    // The node each line of source comes from, line 1 first; every line has one.
    std::vector<NodePtr> lineToNode;
    // The lines, from 1, of each emitted node, in increasing order.
    std::map<NodePtr, std::vector<int>> nodeLines;
    std::vector<KernelGenMessage> warnings;
    // A network with errors still gives source, without the parts the errors are about.
    std::vector<KernelGenMessage> errors;
    /**
     * @brief The parameters the source reads besides those of the builder's Parameter nodes:
     * a ramp for each emitted Parametric knob, and a number for each emitted float, int or
     * vector knob whose value changes with the frame, named "<node>.<attribute>", the node's name led
     * by those of the Groups it is in, each followed by a '.'; no Parameter name can be one. The cook merges them into the parameters it runs with.
     **/
    GeoKernelParameters nodeParameters;
    /**
     * @brief The knob each eNumber entry of nodeParameters was read from at options.time, by the
     * same name, so that a cook over many times can read it at each of them. Its dimension d
     * gives component d, or every component when the knob has one dimension.
     **/
    std::map<std::string, KnobIWPtr> parameterKnobs;
    // The lines of the source a node's user wrote (KernelNode::userLines()), as source lines from 1.
    std::map<NodePtr, KernelNode::UserLines> userLines;

    // The node line (from 1) comes from; null outside the source.
    NodePtr nodeAtLine(int line) const;

    /**
     * @brief Where line falls among the lines the user wrote in the node it comes from, from 1;
     * zero when it is outside the source, or the node's own code rather than the user's.
     **/
    int userLineAt(int line) const;

    bool hasErrors() const
    {
        return !errors.empty();
    }
};

/**
 * @brief Generates the kernel source of builder, whose nodes run in context. The roots are the
 * builder's result node and every exported Write Attribute; a root and the nodes it reads from,
 * upstream first, are emitted, and nothing else. Each output a node gives is a local named
 * "<node>_<output>", declared before the node's code; an input reads its upstream's local, or,
 * unconnected, the value at options.time of its knob under the node's signature
 * (KernelNode::getInputKnob()) as a literal of the input's type, so editing such a knob changes
 * the source; a float, int or vector knob whose value changes with the frame is read instead
 * through a ch function from a parameter in nodeParameters, so the source stays the same from
 * frame to frame. The nodes downstream of a block Begin and upstream of its End
 * are emitted inside the block's for or while, and the values the block carries are locals
 * declared before it. A Group is emitted in a scope of its own, where its Group Inputs take the
 * values its inputs read and its Group Outputs set its output locals, declared before the scope;
 * the nodes inside are emitted from the Group Outputs and the exported Write Attributes as roots,
 * so a Group holding such a write is emitted even when nothing reads it. The nodes whose outputs
 * only one side of a Select reads are emitted inside that side of an if/else that sets the
 * Select's local, so the side not selected is not computed; a node anything else reads, a Code
 * node or a Group holding one, a block's Begin or End, and a root stay before the if. Locals of
 * nodes inside a Group are named after the path of Groups down to them, and every line maps to
 * the innermost node it comes from. Of two roots writing one attribute the later wins, with a
 * warning on it. May run on any thread: the graph is read as it stands, and an edit during a
 * cook aborts it.
 **/
KernelGenResult generateKernelCode(const NetworkBuilder& builder,
                                   const KernelContext& context,
                                   const KernelGenOptions& options = KernelGenOptions());

/**
 * @brief Appends the nodes of group, and of the Groups nested in it, whose content the generated
 * kernel depends on though no result reads them: Write Attributes and Parameters, the Group
 * Inputs, whose type the code converts to, and the graph's Input nodes, whose input number the
 * code reads; the hashes of the nodes reading those inputs skip them for what feeds the group.
 **/
void appendKernelExtraHashNodes(const NodeGroup& group,
                                std::vector<NodePtr>* nodes);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelCodegen_h

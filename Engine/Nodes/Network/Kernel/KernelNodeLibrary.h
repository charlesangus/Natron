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

#ifndef Engine_Nodes_Network_Kernel_KernelNodeLibrary_h
#define Engine_Nodes_Network_Kernel_KernelNodeLibrary_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QByteArray>

#include "Engine/Nodes/Network/NetworkNode.h"

// The choice of a kernel node's signature, which every kernel node with signatures has.
#define kKernelNodeParamSignature "signature"
// The Signature entry that follows the types of the connected inputs.
#define kKernelSignatureAuto "auto"

#define PLUGINID_KERNEL_RAMP "kernel_Ramp"
// The Ramp node's curve, a Parametric knob.
#define kKernelRampParamRamp "ramp"
#define kKernelRampPositionPort "position"
#define kKernelRampValueOutput "value"

NATRON_NAMESPACE_ENTER

/**
 * @brief A run of a code template: text copied as it is, or a placeholder the code generator
 * replaces. "$in.<name>" is the value of the node's attribute <name> (what its port reads when
 * connected, its knob's value otherwise); "$out.<name>" is the variable of the node's output
 * <name>, which the template assigns.
 **/
struct KernelTemplatePiece {
    enum class Kind {
        Text,
        Input,
        Output,
    };

    Kind kind = Kind::Text;
    // The text, or the attribute or output a placeholder names.
    std::string text;
};

/**
 * @brief One typing of a kernel node: the type of each input it retypes and of every output,
 * and the code that computes the outputs from the inputs.
 **/
struct KernelSignature {
    std::string name;
    // Attribute name to kernel type. An input not listed keeps its layout type.
    std::map<std::string, std::string> inputs;
    // Every output of the node, in layout order, with this signature's types.
    std::vector<OutputPortDescriptor> outputs;
    std::string code;
    std::vector<KernelTemplatePiece> pieces;
    // The attributes the code reads.
    std::set<std::string> reads;
};

/**
 * @brief What a kernel node adds to its layout: its signatures and the Signature choice
 * between them.
 **/
struct KernelNodeSpec {
    std::string pluginId;
    std::vector<KernelSignature> signatures;
    // The Signature choice starts with Auto, before the signatures: the node has inputs that a
    // signature retypes, and more than one signature.
    bool hasAuto = false;
};

/**
 * @brief Splits code into text and placeholders. A '$' starts a placeholder, which must be
 * "$in." or "$out." followed by a name of letters, digits and '_' not starting with a digit.
 * False, with *error set, otherwise.
 **/
bool parseKernelTemplate(const std::string& code,
                         std::vector<KernelTemplatePiece>* pieces,
                         std::string* error);

/**
 * @brief The code of pieces with every "$in.<name>" replaced by input(name) and every
 * "$out.<name>" by output(name).
 **/
std::string expandKernelTemplate(const std::vector<KernelTemplatePiece>& pieces,
                                 const std::function<std::string(const std::string&)>& input,
                                 const std::function<std::string(const std::string&)>& output);

/**
 * @brief Builds the layout and the spec of every node of a kernel manifest and its layout file.
 * The layouts are parseShaderManifest()'s, with the Signature choice added first and the outputs
 * a node can have under any signature as its possible outputs; the spec reads each node's
 * "signatures" (name, inputs and outputs as name to type) and "code" (one template for every
 * signature, or an object holding one per signature name). False, with *error set naming the
 * node, when either document cannot be read, a signature names an attribute, output or type the
 * node does not have, or a template does not parse, reads an attribute the node does not have,
 * names an output of no signature or leaves an output unassigned.
 **/
bool parseKernelManifest(const QByteArray& manifest,
                         const QByteArray& layout,
                         std::vector<NetworkNodeLayout>* layouts,
                         std::vector<KernelNodeSpec>* specs,
                         std::string* error);

/**
 * @brief The spec of the kernel node pluginId, built with its layout (see NetworkNode::findLayout());
 * null before then or when there is none. Any thread.
 **/
std::shared_ptr<const KernelNodeSpec> findKernelNodeSpec(const std::string& pluginId);

/**
 * @brief Records spec as the one of its plug-in ID, replacing any; a replaced spec stays alive for
 * the nodes holding it. Any thread.
 **/
void addKernelNodeSpec(const KernelNodeSpec& spec);

/**
 * @brief Registers a plug-in for every node of the built-in kernel manifest and for the Ramp node,
 * once, and returns how many are registered. The Ramp's template reads its Parametric knob, which
 * the code generator gives as the name of a ramp parameter of the node. A node's layout and spec are built when the first node of it is: an error
 * in one node is reported then, and that node has no layout. Main thread, after
 * registerKernelPortTypes().
 **/
std::size_t registerBuiltinKernelPlugins();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelNodeLibrary_h

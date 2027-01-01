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

#ifndef Engine_Nodes_Network_Kernel_KernelContext_h
#define Engine_Nodes_Network_Kernel_KernelContext_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Kernel/KernelBinding.h"

// The id of the geometry context, whose Context, Input, Output and Read From Input keep the plain plug-in IDs.
#define kKernelContextIdGeometry "geo"

NATRON_NAMESPACE_ENTER

/** @brief A name a kernel reads without declaring it, with the kernel port type of its value. */
struct KernelContextBuiltin {
    std::string name;
    std::string type;
};

/** @brief An attribute the context's nodes offer by default, with the kernel port type of its value. */
struct KernelContextAttribute {
    std::string name;
    std::string type;
};

/**
 * @brief What a kind of kernel graph (geometry, particles, curves, and later images) tells
 * the nodes inside it: how a program compiles against the context, which names it reads for free
 * and which attributes the Context and Output nodes list. Immutable and thread-safe.
 **/
class KernelContext {
public:
    virtual ~KernelContext() = default;

    // A readable name of the kind of graph, for messages.
    virtual std::string getName() const = 0;

    /**
     * @brief A short identifier of the kind of graph, such as "geo" or "particle", unique among
     * contexts: it names the context's own Context, Input, Output and Read From Input plug-ins.
     **/
    virtual std::string getId() const = 0;

    /**
     * @brief The binding a program compiles against when it runs over the element class domain,
     * one of the context's own class ids (for geometry a GeoAttribClassEnum).
     **/
    virtual std::unique_ptr<KernelBinding> createBinding(int domain) const = 0;

    // The read-only names a kernel reads without declaring them.
    virtual const std::vector<KernelContextBuiltin>& getBuiltins() const = 0;

    // The attributes the Context node reads and the Output node writes, each when connected.
    virtual const std::vector<KernelContextAttribute>& getStandardAttributes() const = 0;

    // How many geometry-like inputs the graph holds, in the order of its graph Input nodes.
    virtual int getInputCount() const = 0;

    virtual std::string getInputLabel(int inputNb) const = 0;

    /**
     * @brief The expression reading the builtin name for input inputNb at the element the kernel
     * runs on: "@name" by default, which suits input 0 and the builtins every input shares.
     **/
    virtual std::string readInputBuiltin(int /*inputNb*/,
                                         const std::string& name) const
    {
        return "@" + name;
    }

    // Whether an Input node for input inputNb offers the builtin name; false where the language cannot read it for that input.
    virtual bool hasInputBuiltin(int /*inputNb*/,
                                 const std::string& /*name*/) const
    {
        return true;
    }

    // The description of the context's Output node.
    virtual std::string getOutputDescription() const
    {
        return "The result of the kernel: each standard attribute connected here is written back to the "
               "element the kernel runs on. An attribute with nothing connected is left as it is.";
    }

    // The hint of the Output node's input for attribute.
    virtual std::string getOutputPortHint(const KernelContextAttribute& attribute) const
    {
        return "Written to the " + attribute.name + " attribute when connected.";
    }
};

/**
 * @brief Implemented by a builder whose nodes live in a kernel context. A node inside finds it with
 * findKernelContext().
 **/
class KernelContextProvider {
public:
    virtual ~KernelContextProvider() = default;

    virtual const KernelContext& getKernelContext() const = 0;
};

/**
 * @brief Implemented by a kernel graph that shows the code its network generates, through its
 * View Code button.
 **/
class KernelCodeSource {
public:
    /** @brief The generated source and where it came from, for showing it. */
    struct CodeSnapshot {
        std::string source;
        // The lines, from 1, of each emitted node.
        std::map<NodePtr, std::vector<int>> nodeLines;
        // The line of source the last cook failed to compile, from 1; zero when it did not fail on this source.
        int errorLine = 0;
    };

    virtual ~KernelCodeSource() = default;

    /** @brief The source of the network as the graph would run it now. Main thread. */
    virtual CodeSnapshot getCodeSnapshot() const = 0;
};

/**
 * @brief The context of the innermost kernel builder holding a node of group, looking through
 * nested groups; null when no enclosing group is a KernelContextProvider. Any thread.
 **/
const KernelContext* findKernelContext(const NodeCollectionPtr& group);

/** @brief The context of the kernel builder holding node; null when it is in none. Any thread. */
const KernelContext* findKernelContext(const Node& node);

/**
 * @brief The id the kernel function catalogue knows context by, for KnobString::setAsKernelCode(): it
 * names the geometry context "geometry" and the particle context "particles", and every other
 * context by its own id. Any thread.
 **/
std::string kernelCatalogueContextId(const KernelContext& context);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelContext_h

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

#ifndef Engine_Nodes_Scene_Shaders_RendererSupport_h
#define Engine_Nodes_Scene_Shaders_RendererSupport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

#define kRendererSupportParamCheckRenderer "checkRenderer"
#define kRendererSupportParamCheckResult "checkRendererResult"
#define kRendererSupportNone "None"

NATRON_NAMESPACE_ENTER

class KnobHolder;
class MtlxBackend;
class NetworkBuilder;

namespace RendererSupport {
/**
 * @brief A MaterialX node, or a placeholder, of a builder's network that renderer cannot
 * translate, and why.
 **/
struct UnsupportedNode {
    NodePtr node;
    std::string reason;
};

/**
 * @brief None, then every MaterialX backend registered, by the name it is registered under.
 * Call after the backends are registered.
 **/
std::vector<std::string> checkRendererChoices();

/**
 * @brief The nodes a terminal of builder reaches, at any depth of Groups, that renderer cannot
 * translate: a MaterialX node whose nodedef the backend does not support, or a placeholder, which
 * has no node to ask. A node whose mapping names the only nodes that may read it (see
 * MtlxNodeMapping::readers) is also unsupported when another MaterialX node or the result reads
 * it; readers past a Group's boundary are not seen. Nodes are judged by type and connections,
 * not values, so what the translator decides from values is not followed: a closure behind a
 * constant weight or mix that switches it off is still judged, and MoonRay's heighttonormal is
 * not checked for a height that reads something other than its UVs. Empty for None or a
 * renderer that is not registered. Any thread.
 **/
std::vector<UnsupportedNode> findUnsupportedNodes(const NetworkBuilder& builder,
                                                  const std::string& renderer);

// The same for a backend at hand rather than a registered one.
std::vector<UnsupportedNode> findUnsupportedNodes(const NetworkBuilder& builder,
                                                  const MtlxBackend& backend);

// The same among nodes, which are not followed into Groups.
std::vector<UnsupportedNode> findUnsupportedNodes(const std::vector<NodePtr>& nodes,
                                                  const MtlxBackend& backend);

// "3 shaders cannot be rendered by Cycles", or an empty string when none or nothing is checked.
std::string describeUnsupported(const std::string& renderer,
                                std::size_t count);

/**
 * @brief The knobs a node that holds a shader network shows to check its shaders against a
 * renderer: the choice and a read-only line with how many shaders fail. Both are left out of the
 * node's content hash, since they never change what the node authors.
 **/
class RendererCheck {
public:
    // Adds the knobs to page. Main thread.
    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    // Whether k is the renderer choice, which the owner answers with refresh(). Main thread.
    bool isCheckKnob(const KnobI* k) const;

    // The renderer chosen, or None.
    std::string getRenderer() const;

    /**
     * @brief Finds the unsupported nodes of builder for the chosen renderer, shows their count and
     * marks them in the graph with a warning whose text is the reason: each node, and each Group
     * that holds one with a summary of them. Marks of nodes that no longer qualify, or all of them
     * for None, are cleared. A message a node holds that is not a mark is left as it is. Main thread.
     **/
    std::vector<UnsupportedNode> refresh(NetworkBuilder& builder);

    /**
     * @brief Calls refresh(owner) once on the main thread shortly after the last call, however
     * many came in between, so an edit of a large graph costs one pass. Any thread. Owner must
     * hold this object.
     **/
    void scheduleRefresh(NetworkBuilder& owner);

private:
    struct Mark {
        NodeWPtr node;
        std::string text;
    };

    void applyMarks(const std::map<const Node*, std::pair<NodePtr, std::string>>& wanted);

    KnobChoiceWPtr _renderer;
    KnobStringWPtr _result;
    // The messages this object put on nodes. Main thread only.
    std::map<const Node*, Mark> _marks;
    std::atomic<bool> _refreshPending { false };
};
} // namespace RendererSupport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_RendererSupport_h

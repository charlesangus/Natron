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
 * has no node to ask. Empty for None or a renderer that is not registered. Any thread.
 **/
std::vector<UnsupportedNode> findUnsupportedNodes(const NetworkBuilder& builder,
                                                  const std::string& renderer);

// The same for a backend at hand rather than a registered one.
std::vector<UnsupportedNode> findUnsupportedNodes(const NetworkBuilder& builder,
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
     * @brief Finds the unsupported nodes of builder for the chosen renderer and shows their count.
     * Main thread.
     **/
    std::vector<UnsupportedNode> refresh(const NetworkBuilder& builder);

private:
    KnobChoiceWPtr _renderer;
    KnobStringWPtr _result;
};
} // namespace RendererSupport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_RendererSupport_h

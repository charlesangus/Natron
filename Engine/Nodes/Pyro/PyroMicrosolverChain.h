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

#ifndef Engine_Nodes_Pyro_PyroMicrosolverChain_h
#define Engine_Nodes_Pyro_PyroMicrosolverChain_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

class PyroMicrosolverNode;

/** @brief A microsolver that outlives the deletion of its node, which a render can run across. */
struct PyroChainedMicrosolver {
    std::shared_ptr<const PyroMicrosolverNode> effect;
    // The node's script name, which the effect cannot give once the node is gone.
    std::string name;
};

/**
 * @brief The microsolvers upstream of head, running order first to last, as they stand at time:
 * Dots and disabled nodes are skipped, a disabled PyroMerge passes its Input 1 on, a PyroMerge
 * joins its inputs' chains in input order, and a Group is entered through its Output and left
 * through the matching GroupInput. False with the reason, naming the node, when a node is not a
 * microsolver, a Group has no Output, a node is reached twice, or two nodes export a guide field of
 * one name at time in some view.
 **/
bool pyroCollectMicrosolvers(const NodePtr& head,
                             double time,
                             std::vector<PyroChainedMicrosolver>* out,
                             std::string* reason) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroMicrosolverChain_h

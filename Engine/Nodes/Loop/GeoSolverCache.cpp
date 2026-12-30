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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoSolverCache.h"

#include <set>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

std::vector<std::shared_ptr<GeoSolverCache>>
GeoSolverCache::upstreamOf(const NodePtr& node)
{
    std::vector<std::shared_ptr<GeoSolverCache>> solvers;
    std::set<Node*> visited;
    std::vector<NodePtr> stack;

    if (node) {
        stack.push_back(node);
    }
    while (!stack.empty()) {
        const NodePtr current = stack.back();
        stack.pop_back();
        if (!current || !visited.insert(current.get()).second) {
            continue;
        }
        const std::shared_ptr<GeoSolverCache> solver = std::dynamic_pointer_cast<GeoSolverCache>(current->getEffectInstance());
        if (solver) {
            solvers.push_back(solver);
        }
        for (int i = 0; i < current->getNInputs(); ++i) {
            stack.push_back(current->getInput(i));
        }
    }

    return solvers;
}

NATRON_NAMESPACE_EXIT

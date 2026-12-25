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

#ifndef NATRON_ENGINE_PYCURVENET_H
#define NATRON_ENGINE_PYCURVENET_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The curveNet() function of Python expressions: curveNet("<network>/<node>/<curve>",
 * frame=None) is the value of a curve of a curve node, and curveNet("<network>/<curve>") that of a
 * curve of the network's Output node.
 *
 * <network> is a node path, "Group.net1" allowed, looked up from the group of the knob whose
 * expression calls it outwards, the nearest group holding one winning, or in the project only
 * after "app."; <node> is the name of a node inside the network. frame defaults to the time the
 * expression is evaluated at, sub-frames included.
 *
 * The value comes from the set pinned for the node (CurveNetReadPins): before the node's first
 * cook it is the node's Default Value, 0 for a node without one. A render reading a node whose set
 * is not yet cooked for its current hash waits for it, giving up when the render is aborted.
 * A network, node or curve that does not exist raises NameError naming it; a path of another form
 * raises ValueError.
 **/
namespace PyCurveNet {

/**
 * @brief The __main__ global holding the curveNet function; KnobHelper's expression scope binds
 * the name curveNet to it.
 **/
extern const char* const kMainGlobalName;

/**
 * @brief Puts the curveNet function in __main__ under its global name unless it is there. The GIL
 * must be held.
 **/
void ensureDeclared();

enum class ResolveResult {
    eResolved,
    eMalformed, //< the path is not of a form curveNet() takes
    eMissing, //< the network, the node or the Output it names does not exist
};

/**
 * @brief Where a curveNet() path points: the network, the curve node, and the curve's name.
 **/
struct Location {
    NodePtr network;
    NodePtr node;
    std::string curve;
};

/**
 * @brief Resolves path as curveNet() does for an expression of reader, which may be null for one
 * on no node. Whether the curve exists is not checked: only a cooked set knows. Anything else
 * than eResolved sets *error, naming the missing part.
 **/
ResolveResult resolve(const KnobI* reader,
                      const std::string& path,
                      Location* location,
                      std::string* error);

} // namespace PyCurveNet

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_PYCURVENET_H

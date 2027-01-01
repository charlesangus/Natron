/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Engine_KnobItemOwner_h
#define Engine_KnobItemOwner_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief An item of a node, such as a shape or a track, whose knobs a path of the form
 * Node.item.parameter names.
 **/
class KnobItemOwner {
public:
    virtual ~KnobItemOwner() { }

    /// The node the item belongs to, while its context exists.
    virtual NodePtr getItemNode() const = 0;

    /// Whether the item is part of its node, rather than removed from it.
    virtual bool isItemInNode() const = 0;

    /// The names that lead from the node to the item, outermost first, joined by dots.
    virtual std::string getItemPath() const = 0;

    virtual std::vector<KnobIPtr> getItemKnobs() const = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_KnobItemOwner_h

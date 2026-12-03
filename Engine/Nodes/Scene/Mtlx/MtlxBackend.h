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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxBackend_h
#define Engine_Nodes_Scene_Mtlx_MtlxBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

NATRON_NAMESPACE_ENTER

/**
 * @brief What a renderer can take from a MaterialX network, as MtlxTranslator asks it.
 *
 * Nodedef names are qualified (namespace:name) when the nodedef sits in a namespace. A node the
 * backend maps directly is kept whole even if MaterialX implements it as a nodegraph, so a renderer's
 * own surface shader can stand in for the graph. Every other node is inlined down to the atomic set.
 * A rejected category fails the material before inlining: some nodegraphs (blur's) reduce to a
 * pass-through, which would otherwise translate silently into the wrong look.
 **/
class MtlxBackend {
public:
    virtual ~MtlxBackend() = default;

    virtual bool isAtomic(const std::string& nodeDef) const = 0;

    virtual bool mapsDirectly(const std::string& nodeDef) const = 0;

    virtual bool rejectsCategory(const std::string& category) const = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxBackend_h

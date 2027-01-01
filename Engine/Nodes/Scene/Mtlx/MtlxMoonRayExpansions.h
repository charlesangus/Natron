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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxMoonRayExpansions_h
#define Engine_Nodes_Scene_Mtlx_MtlxMoonRayExpansions_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <set>
#include <string>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Maps the nodes MoonRay has no shader for onto the ones it has. A dot node is removed and
 * its link joined to what it read, or becomes an ND_constant node of its type when it holds a value
 * and shaderClasses has one. A node whose output is a string or a filename is unsupported, since
 * a MoonRay attribute of that type takes a value and no connection.
 *
 * separate2/3/4 need no entry: their nodegraphs inline to one ND_extract node per output that is
 * read. artistic_ior becomes one ND_artistic_ior map per output that is read, its output attribute
 * set to 0 for ior and 1 for extinction. normalmap becomes MoonRay's ND_normalmap_vector2 with the y of its scale negated, since that
 * shader's default bitangent is the mirror of MaterialX's; a connected scale goes through a multiply
 * by (1, -1). Its own scale is first folded into an encoded normalize it reads, as heighttonormal
 * gives, and left at 1. The surface mappings bind one feeding a surface's normal to the material's
 * normal map.
 *
 * heighttonormal copies the native nodes of its height that depend on UVs twice, with the UVs one
 * texel further along u and along v (1/2048 where no image size can be read), and builds MaterialX's
 * encoded normal from the forward differences. A height that varies with position or a primvar other
 * than UVs is unsupported with kMtlxMoonRayHeightFromUVs, and a constant one gives the flat normal.
 **/
void mapMtlxMoonRayExpansions(MtlxBackend& backend, const std::set<std::string>& shaderClasses);

/**
 * @brief The reason a node whose output is a string or a filename is unsupported.
 **/
extern const char kMtlxMoonRayNoStringBinding[];

/**
 * @brief The reason a heighttonormal whose height does not come from UVs alone is unsupported.
 **/
extern const char kMtlxMoonRayHeightFromUVs[];

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxMoonRayExpansions_h

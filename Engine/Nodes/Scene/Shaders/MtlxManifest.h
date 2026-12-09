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

#ifndef Engine_Nodes_Scene_Shaders_MtlxManifest_h
#define Engine_Nodes_Scene_Shaders_MtlxManifest_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

class MtlxLibrary;

/**
 * @brief One nodedef of a MaterialX node name: what the node's Type offers and the layout the node
 * has while it is that type.
 **/
struct MtlxNodeVariant {
    // The nodedef's name without its "ND_<node>_" prefix (float, color3FA), or its output types
    // when the name has no such prefix.
    std::string type;
    // Its shaderId is the nodedef's qualified name, the info:id the node authors.
    NetworkNodeLayout layout;
};

/**
 * @brief The type table of the mtlx target. Each core class other than custom and string holds at
 * most one MaterialX type, since ports of one class connect whatever their types and MaterialX
 * connects equal types only.
 **/
const std::map<std::string, PortTypeClass>& mtlxPortTypeTable();

/**
 * @brief The plug-in ID of a MaterialX node name, in nodeNamespace when it is not empty:
 * mtlx_<node>, or mtlx_<nodeNamespace>.<node>.
 **/
std::string mtlxPluginId(const std::string& nodeNamespace,
                         const std::string& node);

/**
 * @brief Whether the nodedefs of the library file at path become nodes. In the standard library
 * folders only stdlib, pbrlib and bxdf do; lights, targets, cmlib, nprlib and every code
 * generator's folder (genglsl, genmdl...) do not. A file in none of those folders is a custom
 * library and does.
 **/
bool mtlxLibraryFileKept(const std::string& path);

/**
 * @brief Registers one plug-in per node name of library's kept nodedefs, with target mtlx, and
 * returns how many are registered. A node name already registered is skipped. Of the versions of
 * one nodedef only the default version is kept. Layouts are built when first looked up: the
 * plug-in's layout is that of its first variant. Main thread.
 **/
std::size_t registerMtlxShaderPlugins(const MtlxLibrary& library);

/**
 * @brief Every variant of the MaterialX plug-in pluginId, in library order, built on the first
 * call. Null when pluginId is no MaterialX plug-in. The vector lives as long as the process.
 **/
const std::vector<MtlxNodeVariant>* findMtlxNodeVariants(const std::string& pluginId);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MtlxManifest_h

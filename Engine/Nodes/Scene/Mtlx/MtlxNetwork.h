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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxNetwork_h
#define Engine_Nodes_Scene_Mtlx_MtlxNetwork_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <set>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXNETWORK_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXNETWORK_RESTORE_EMIT
#undef NATRON_MTLXNETWORK_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

struct MtlxConnection {
    std::string node;
    std::string output;
};

/**
 * @brief An input's value. type is the MaterialX type name (float, color3, vector2, filename, ...).
 * value holds what Hydra holds for that type: float, int, bool, GfVec2f/3f/4f, GfMatrix3d/4d,
 * SdfAssetPath for a filename, std::string, or a VtArray for the array types. A value authored in
 * the scene keeps the exact VtValue Hydra handed over, so a file keeps its resolved path.
 * colorSpace is the input's own colour space, empty when none was authored.
 **/
struct MtlxParameter {
    PXR_NS::VtValue value;
    std::string type;
    std::string colorSpace;
};

/**
 * @brief One node of a translated network. Each nodedef input that is not connected carries its
 * value: the authored one, the one its nodegraph gave it, or the nodedef's default. An input left
 * to a default geometric property (texcoord's UV0, a normal in world space) is connected to the
 * node reading that property instead.
 *
 * trailing is only filled on the source node an expand hook reads. A value the backend carries as
 * several native connections (a 4-wide one) has its first in connections and the others, in order,
 * in trailing under the same input name; an input fed by one connection has no entry.
 **/
struct MtlxNode {
    std::string nodeDef;
    std::string category;
    std::string type;
    std::map<std::string, MtlxParameter> parameters;
    std::map<std::string, MtlxConnection> connections;
    std::map<std::string, std::vector<MtlxConnection>> trailing;
    // Inputs whose connection is the nodedef's default geometric property, not an authored wire.
    std::set<std::string> defaulted;
    // Carries a value only for the expansions that read it through MtlxExpansion::nativeNode (a
    // constant matrix, which has no native socket). The translator drops it from the result.
    bool foldedOnly = false;
};

/**
 * @brief A material network as plain data. Node names are single prim-name tokens, unique in the
 * network. terminals is keyed by the material's terminal names (surface, displacement, volume).
 **/
struct MtlxNetwork {
    std::map<std::string, MtlxNode> nodes;
    std::map<std::string, MtlxConnection> terminals;
    // Material config values written only where the target does not already set the key.
    std::map<std::string, PXR_NS::VtValue> defaultConfig;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxNetwork_h

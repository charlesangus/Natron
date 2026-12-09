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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesSurfaces_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesSurfaces_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief How a surface input reaches the principled_bsdf node.
 *
 * Direct: the value goes to socket as it is. Computed: socket is built from this input, often with
 * others, by the surface's expansion (a weight times a colour, a unit change, a closure choice);
 * the note says how. Dropped: Cycles' Principled BSDF has nothing to carry it.
 **/
enum class MtlxCyclesConversion {
    Direct,
    Computed,
    Dropped
};

struct MtlxCyclesSurfaceInput {
    const char* input;
    const char* socket;
    MtlxCyclesKind kind;
    MtlxCyclesConversion conversion;
    const char* note;
    bool approximate;
};

/**
 * @brief One surface's committed input table. Every input of the nodedef is in it, and an input
 * flagged approximate gives the material an approximation note when it is set away from its default.
 **/
struct MtlxCyclesSurfaceTable {
    const char* nodeDef;
    std::vector<MtlxCyclesSurfaceInput> inputs;
};

const std::vector<MtlxCyclesSurfaceTable>& mtlxCyclesSurfaceTables();

/**
 * @brief Maps open_pbr_surface, standard_surface, UsdPreviewSurface, gltf_pbr and disney_principled
 * onto principled_bsdf, each kept whole as a direct mapping with an expand hook.
 **/
void mapMtlxCyclesSurfaces(MtlxBackend& backend);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesSurfaces_h

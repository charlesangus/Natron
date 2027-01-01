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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxMoonRaySurfaces_h
#define Engine_Nodes_Scene_Mtlx_MtlxMoonRaySurfaces_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <set>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxNetwork.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief How a surface input reaches the DwaBaseMaterial.
 *
 * Direct: the value or connection goes to attribute as it is. Computed: attribute is built from
 * this input, often with others, by the surface's expansion (a weight times a colour, a reflectance
 * made an index, a radius split into a length and a colour); the note says how. Dropped:
 * DwaBaseMaterial has nothing to carry it.
 *
 * A connection only reaches a bindable attribute. One bound for an attribute MoonRay cannot bind
 * (refractive_index, thin_geometry, the lobe switches) keeps that attribute's value and gives the
 * material an approximation note.
 **/
enum class MtlxMoonRayConversion {
    Direct,
    Computed,
    Dropped
};

struct MtlxMoonRaySurfaceInput {
    const char* input;
    const char* attribute;
    MtlxMoonRayConversion conversion;
    const char* note;
    bool approximate;
};

/**
 * @brief One surface's committed input table. Every input of the nodedef is in it. An input flagged
 * approximate gives the material an approximation note when it is set away from its default or
 * connected. A dropped input that is not flagged is a geometric one (a normal, a tangent) and is
 * noted only when a connection is authored on it.
 **/
struct MtlxMoonRaySurfaceTable {
    const char* nodeDef;
    std::vector<MtlxMoonRaySurfaceInput> inputs;
};

/**
 * @brief The tables of every nodedef mapped onto DwaBaseMaterial: the bxdf library's surface shaders,
 * the lama lobes DwaBaseMaterial can stand for, and the surface constructor that takes them.
 **/
const std::vector<MtlxMoonRaySurfaceTable>& mtlxMoonRaySurfaceTables();

struct MtlxMoonRayUnsupportedSurface {
    const char* nodeDef;
    const char* reason;
};

/**
 * @brief The lama nodedefs MoonRay can neither express on a DwaBaseMaterial nor build from its
 * closure shaders, each mapped directly so that a material using one falls back with the reason in
 * its warning.
 **/
const std::vector<MtlxMoonRayUnsupportedSurface>& mtlxMoonRayUnsupportedSurfaces();

/**
 * @brief A DwaBaseMaterial node with no attribute set.
 **/
MtlxNode mtlxMoonRayMaterialNode();

/**
 * @brief Maps every table of mtlxMoonRaySurfaceTables() and every unsupported surface onto
 * kMtlxMoonRayMaterial, each kept whole as a direct mapping with an expand hook. A connected input
 * that needs arithmetic is built from the ND_* map shaders in shaderClasses; when the one it needs
 * is missing the material cannot be translated. When shaderClasses has MoonRay's closure shaders,
 * ND_surface over any closure network other than a lama lobe becomes MoonRay's ND_surface, and the
 * closure leaves and ND_layer_bsdf get expand hooks that bind their normal maps, note the inputs
 * MoonRay approximates, and make a transmitting dielectric over a connected base reflect only.
 **/
void mapMtlxMoonRaySurfaces(MtlxBackend& backend, const std::set<std::string>& shaderClasses);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxMoonRaySurfaces_h

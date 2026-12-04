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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesMath_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesMath_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Maps the math and conditional nodedefs onto Cycles math, vector math, clamp, mix and vector
 * rotate/transform nodes. The nodedefs come from the standard library by category and type, so no
 * variant is missed; one MaterialX implements as a nodegraph is left to inlining, except switch,
 * which maps directly to select a constant `which` without a chain.
 *
 * Integer and boolean values travel as floats. vector2 is a vector with z = 0. A matrix has no
 * Cycles socket, so only transformmatrix with a constant matrix is expanded, into vector math.
 * A vector4 or color4 runs as its first three components on the colour or vector nodes and the fourth
 * on a math node, and leaves the expansion as two native connections. Nodedefs already mapped on
 * backend are left alone.
 **/
void mapMtlxCyclesMath(MtlxBackend& backend);

/**
 * @brief A nodedef of the math and conditional families that mapMtlxCyclesMath() does not map.
 **/
struct MtlxCyclesMathUnsupported {
    std::string nodeDef;
    std::string reason;
};

std::vector<MtlxCyclesMathUnsupported> mtlxCyclesMathUnsupported();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesMath_h

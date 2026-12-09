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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesColour_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesColour_h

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
 * @brief Maps the channel, compositing and adjustment nodedefs that have no nodegraph implementation
 * (extract, combine, mix, remap, luminance, the hsv conversions, premult and the blend modes) onto
 * Cycles math, vector math, mix, separate and combine colour nodes. Nodedefs MaterialX defines as
 * nodegraphs, including the colour transforms, are inlined by the translator down to these.
 **/
void mapMtlxCyclesColour(MtlxBackend& backend);

/**
 * @brief A nodedef of the math and conditional families that mapMtlxCyclesColour() does not map.
 **/
struct MtlxCyclesColourUnsupported {
    std::string nodeDef;
    std::string reason;
};

std::vector<MtlxCyclesColourUnsupported> mtlxCyclesColourUnsupported();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesColour_h

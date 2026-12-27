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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesClosures_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesClosures_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Maps the pbrlib closures, their EDF and surface constructors and the helper nodes the
 * bxdf nodegraphs use onto native Cycles nodes, so a surface with no direct mapping inlines.
 *
 * A BSDF is a closure connection. An EDF is carried as the colour it emits, since Cycles has no
 * closure scale and a colour scales, adds and mixes exactly; ND_surface turns it into an emission
 * node. Scaling a BSDF (multiply) rewrites the colour of the nodes that make it where it can, and
 * otherwise weighs it by the weight's luminance through a mix with an empty closure.
 **/
void mapMtlxCyclesClosures(MtlxBackend& backend);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesClosures_h

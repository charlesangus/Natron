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

#ifndef Engine_Nodes_Scene_StormPtexBudget_h
#define Engine_Nodes_Scene_StormPtexBudget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

PXR_NAMESPACE_OPEN_SCOPE
class Hgi;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

// HdStPtexMipmapTextureLoader::generateBuffers (v26.08 hdSt/ptexMipmapTextureLoader.cpp) computes
// the size of its page buffer in an int, which overflows at 2 GiB. The limit counts the texels of
// the blocks, not of the pages they land on, and the packing can put a single block on a page of
// nearly four times its area: one face sets the page size and every other face is one level
// smaller. 512 MiB is the largest power of two whose worst case stays under the overflow; 1 GiB
// still overflows on a plain texture of 512 x 512 faces with one larger face.
const std::size_t kStormPtexMemoryRequest = 512 * 1024 * 1024;

/**
 * @brief Limits how much memory each Ptex texture may pack into in the Storm resource registry of
 * hgi, which is what keeps USD's 32-bit page buffer size from overflowing.
 *
 * Call it after constructing an engine that runs Storm on hgi, every time: the registry lives only
 * as long as the engines using it, and the limit goes with it. Only for an engine known to run
 * Storm, as otherwise there is no registry to reach. A null hgi does nothing.
 *
 * Storm's GL context must be current: the total texture budget is chosen from the memory of the
 * GPU behind it.
 *
 * A texture node with its own authored textureMemory input keeps that request instead: Storm only
 * applies this limit to textures no handle has an opinion on.
 **/
void applyStormPtexBudget(PXR_NS::Hgi* hgi);

struct LiveTexturePatch;

/**
 * @brief Writes the texels of patches into the textures the materials of renderInstanceId's Storm
 * engine hold for them, so a stroke shows before its texture is read again. A texture held by no
 * material yet, of other dimensions or of another format is left for that read. Needs the
 * engine's GL context current, between its renders.
 **/
void uploadLiveTexturePatches(PXR_NS::Hgi* hgi,
                              const std::string& renderInstanceId,
                              const std::vector<LiveTexturePatch>& patches);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormPtexBudget_h

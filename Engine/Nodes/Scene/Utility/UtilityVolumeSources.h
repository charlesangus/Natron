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

#ifndef Engine_Nodes_Scene_Utility_UtilityVolumeSources_h
#define Engine_Nodes_Scene_Utility_UtilityVolumeSources_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeGrid.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeMarch.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeShadow.h"

NATRON_NAMESPACE_ENTER

// A shadow grid a source needs toward a light of the table, left for the executor to build and hold.
struct UtilityVolumeShadowRequest {
    std::size_t source = 0;
    std::size_t light = 0;
    UtilityVolumeShadowCache::Key key;
};

/**
 * @brief What a wavefront executor keeps of a snapshot's volumes from pass to pass: the grids it read, and the
 * march's sources and lights for the current pass.
 **/
struct UtilityVolumeFrameSources {
    UtilityVolumeGridMap grids;
    std::uint64_t gridsVersion = 0;
    bool gridsRead = false;
    std::vector<UtilityVolumeSource> sources;
    // The shade tables' lights, those that move with the camera marked as casting no shadows.
    std::vector<KernelLightRecord> lights;
    // The shadow grids the sources need, where the caller builds them; the sources then hold none.
    std::vector<UtilityVolumeShadowRequest> shadowRequests;
};

/**
 * @brief Reads the grids of the snapshot's volumes into state, unless they were read for this snapshot, places them
 * as the march's sources over the lights of tables and gives them the shadow grids of the lights that reach them,
 * built on up to threads threads where the snapshot's cache holds none. With buildShadows false it builds none and
 * lists them in state->shadowRequests instead, leaving the snapshot's cache alone. Returns false when stop ended it.
 **/
bool utilityVolumeUpdateSources(const UtilityScene::Snapshot& snapshot,
                                const KernelShadeBuffers& tables,
                                const std::atomic<bool>& stop,
                                int threads,
                                UtilityVolumeFrameSources* state,
                                bool buildShadows = true);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolumeSources_h

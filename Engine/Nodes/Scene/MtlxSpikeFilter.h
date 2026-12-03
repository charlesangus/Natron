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

#ifndef Engine_Nodes_Scene_MtlxSpikeFilter_h
#define Engine_Nodes_Scene_MtlxSpikeFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <pxr/pxr.h>

PXR_NAMESPACE_OPEN_SCOPE
class UsdImagingGLEngine;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

/**
 * @brief A pass-through material filter that logs, as JSON lines, every material network Hydra
 * hands it, and optionally copies one render context's network into others.
 *
 * Inert unless NATRON_MTLX_SPIKE=1. The other variables:
 *   NATRON_MTLX_SPIKE_LOG         file the lines are appended to (default stderr)
 *   NATRON_MTLX_SPIKE_INSERT      registry | engine | both (default registry); engine has no
 *                                 insertion point in UsdImagingGLEngine, so it logs that and
 *                                 registers through the registry instead
 *   NATRON_MTLX_SPIKE_RENDERERS   comma-separated registry display names (default Cycles,Moonray,GL)
 *   NATRON_MTLX_SPIKE_PHASE       registry insertion phase (default 0)
 *   NATRON_MTLX_SPIKE_ORDER       start | end, registry insertion order within the phase (default start)
 *   NATRON_MTLX_SPIKE_REMAP       comma-separated render contexts that get a copy of the source network
 *   NATRON_MTLX_SPIKE_REMAP_FROM  the source render context (default mtlx)
 **/
namespace MtlxSpike {
bool isEnabled();

// Logs the MaterialX environment, then makes the registry registrations. Once per process.
void setUp();

// Logs the engine's renderer and the render contexts and shader source types it asks materials for.
void engineBuilt(PXR_NS::UsdImagingGLEngine* engine);
} // namespace MtlxSpike

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MtlxSpikeFilter_h

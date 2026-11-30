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

#ifndef Engine_Nodes_Scene_StormVolumeMaterialFilter_h
#define Engine_Nodes_Scene_StormVolumeMaterialFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/imaging/hd/sceneIndex.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Carries a material's edits to the Storm volumes bound to it.
 *
 * Storm builds a volume's shader, with a copy of its material's parameters, only when the
 * volume's material binding is dirtied; an edit to the material itself updates the material
 * but never reaches a volume already drawn with it. Nor would dirtying the binding be enough
 * for a parameter edit: HdStMaterial refreshes the parameters it hands to volumes only when
 * its volume source changes. Each volume's bound materials are noted as Storm reads the
 * volume. An edit of one of those materials, whether it arrives dirtied or added again (a USD
 * resync, as when a node's layer is swapped), removes and adds it again, below this filter, so
 * that Storm makes it anew from the edited network, then dirties the volume's binding; a
 * removal of one dirties the binding alone. Every other prim bound to such a material, curves,
 * points and geometry subsets among them, has its binding dirtied with the volumes', as it
 * would otherwise keep the shader of the material removed; meshes need not be, because
 * Storm's dependency forwarding rebinds them when their material is removed or added.
 **/
namespace StormVolumeMaterialFilter {
// Puts the filter on every Storm render index made from now on. Once per process; MT-safe.
void registerForStorm();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);
} // namespace StormVolumeMaterialFilter

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormVolumeMaterialFilter_h

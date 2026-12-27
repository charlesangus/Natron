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

#ifndef Engine_Nodes_Scene_StormPrimvarClassFilter_h
#define Engine_Nodes_Scene_StormPrimvarClassFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/sceneIndex.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Has Storm rebuild every primvar buffer of a prim whose normals or widths change
 * interpolation.
 *
 * A dirty of primvars/normals or primvars/widths alone sets only Storm's DirtyNormals or
 * DirtyWidths, and Storm skips the buffers of an interpolation left with no sources unless a
 * primvar dirty is set: the old normals stay bound at their old interpolation beside the new
 * ones. Each such dirty is compared with the interpolation, or absence, of that primvar last seen
 * for the prim; when it differs, or nothing was seen yet, every primvar is dirtied with it. Only
 * prims dirtied this way are noted, and they are forgotten on removal, on being added again and
 * on a dirty of every primvar.
 *
 * Storm also picks a mesh's or curves' geometric shader by where their normals and widths are,
 * and only picks it again on a dirty of the display style, topology, material and a few more:
 * a mesh whose normals go away keeps a shader that reads them and draws black. So a widened
 * dirty also carries the cheapest locator that rebuilds that shader, mesh/doubleSided for a
 * mesh and displayStyle/refineLevel for curves.
 **/
namespace StormPrimvarClassFilter {
// Puts the filter on every Storm render index made from now on. Once per process; MT-safe.
void registerForStorm();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);

// The locator a widened dirty of a prim of Hydra type @p primType carries for its geometric
// shader; empty for types whose shader depends on neither primvar.
PXR_NS::HdDataSourceLocator geometricShaderLocator(const PXR_NS::TfToken& primType);
} // namespace StormPrimvarClassFilter

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormPrimvarClassFilter_h

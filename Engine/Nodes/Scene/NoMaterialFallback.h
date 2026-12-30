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

#ifndef Engine_Nodes_Scene_NoMaterialFallback_h
#define Engine_Nodes_Scene_NoMaterialFallback_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Gives geometry that no material is bound to the same surface in every renderer.
 *
 * Each render delegate has its own look for unbound geometry, at levels far apart under the same
 * light. This filter binds gprims and implicit shapes with no non-empty binding for any purpose
 * to a UsdPreviewSurface with diffuseColor kDiffuseGrey, held by the filter itself. Only prims
 * with displayColor get a diffuseColor reader, as Cycles reads black from a reader whose primvar
 * is missing, and only prims with displayOpacity get an opacity reader, as a connected opacity
 * puts the prim in Storm's translucent pass. Natron Utility shades unbound geometry through the
 * same network itself.
 *
 * The materials and the bindings exist only in the render index: the stage, USDWrite and the
 * viewer's own bindings never see them. Volumes are left to StormVolumeDefaultMaterial.
 **/
namespace NoMaterialFallback {
// Storm's displayColor where a prim has none, which its fallback surface shades with.
const float kDiffuseGrey = 0.5f;

// The reader nodes' names in the fallback networks, which the default holdout material shares.
constexpr char kDisplayColorReader[] = "displayColorReader";
constexpr char kDisplayOpacityReader[] = "displayOpacityReader";

const PXR_NS::SdfPath& getMaterialPath();

const PXR_NS::SdfPath& getOpacityMaterialPath();

const PXR_NS::SdfPath& getColorMaterialPath();

const PXR_NS::SdfPath& getColorOpacityMaterialPath();

// Puts the filter on every Storm, Cycles and MoonRay render index made from now on. Once per
// process; MT-safe.
void registerForRenderers();

// With readsInstancerPrimvars, a prim whose instancers carry instance-rate displayColor or
// displayOpacity gets the readers too, for a delegate whose primvar readers see instance primvars.
PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                                   bool readsInstancerPrimvars = false);
} // namespace NoMaterialFallback

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_NoMaterialFallback_h

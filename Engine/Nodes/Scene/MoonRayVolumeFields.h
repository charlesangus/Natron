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

#ifndef Engine_Nodes_Scene_MoonRayVolumeFields_h
#define Engine_Nodes_Scene_MoonRayVolumeFields_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Gives hdMoonray each volume's fields as MoonRay can render them.
 *
 * hdMoonray reads only the fields bound as density, emission and velocity, and MoonRay's
 * VdbGeometry drops the whole volume when its density grid is not a float grid or its emission
 * grid not an RGB (vec3s) one. Per DelegateSupport::planFields() with
 * DelegateSupport::VolumeLimits::moonRay(), this filter takes out of each volume's field bindings
 * those whose grid is of the wrong type, so the volume renders without them, and binds the field
 * chooseField() picks as density when the volume has no usable density field. A volume that no
 * material is bound to and that keeps an emission field is bound to getEmissionMaterialPath(), a
 * BaseVolume whose emission colour is white: hdMoonray's own default has a black one, which
 * multiplies the emission grid away. The bindings and the material exist only in MoonRay's render
 * index. Fields whose files cannot be read are left as they are.
 *
 * An OpenVdbMap whose vdb_source is "from OpenVdbGeometry" (or its value, 1) and whose
 * openvdb_geometry is neither set nor connected samples the volume its material is bound to.
 * hdMoonray builds a material's shaders once, for the first geometry that asks, so each volume
 * bound to a material holding such a map is bound instead to its own copy, at
 * getBoundVolumeMaterialPath(), whose maps name the volume's prim path in openvdb_geometry;
 * hdMoonray resolves that path to the volume's VdbGeometry, and so to its file, grids and
 * transform. The copy's nodes are renamed under the copy, as hdMoonray names its shaders by node
 * path. MoonRay's OpenVdbMap reloads only when its openvdb_geometry changes, so a change of the
 * volume's grids or transform, or of the map's parameters, replaces the copy with one at a new
 * path rather than dirtying it.
 **/
namespace MoonRayVolumeFields {
const PXR_NS::SdfPath& getEmissionMaterialPath();

/**
 * @brief Where volume's copy of material lives in MoonRay's render index: a child of volume.
 * state hashes what the copy's maps read only when MoonRay loads them (the volume's field files
 * and grids, its transform, the maps' parameters), so that a change of it gives a new path.
 **/
PXR_NS::SdfPath getBoundVolumeMaterialPath(const PXR_NS::SdfPath& material,
                                           const PXR_NS::SdfPath& volume,
                                           size_t state);

// Whether path is where getBoundVolumeMaterialPath() puts a copy.
bool isBoundVolumeMaterialPath(const PXR_NS::SdfPath& path);

// Puts the filter on every MoonRay render index made from now on. Once per process; MT-safe.
void registerForMoonRay();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);
} // namespace MoonRayVolumeFields

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MoonRayVolumeFields_h

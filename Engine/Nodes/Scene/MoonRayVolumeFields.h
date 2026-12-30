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
#include <functional>
#include <string>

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
 * multiplies the emission grid away. A volume bound to a material without a volume terminal is
 * treated as bound to none: it renders with hdMoonray's default volume shader, or the emission
 * material when it keeps an emission field. The bindings and the material exist only in MoonRay's
 * render index. Fields whose files cannot be read are left as they are.
 *
 * An OpenVdbMap whose vdb_source is "from OpenVdbGeometry" (or its value, 1) and whose
 * openvdb_geometry is neither set nor connected samples the volume its material is bound to.
 * hdMoonray builds a material's shaders once, for the first geometry that asks, so each volume
 * bound to a material holding such a map is bound instead to its own copy, at
 * getBoundVolumeMaterialPath(), whose maps name the volume's prim path in openvdb_geometry;
 * hdMoonray resolves that path to the volume's VdbGeometry, and so to its file, grids and
 * transform. The copy's nodes are renamed under the copy, as hdMoonray names its shaders by node
 * path. MoonRay's OpenVdbMap reloads only when its vdb_source, texture or openvdb_geometry
 * changes, and never deletes a map, so the copy keeps its path and its maps' texture, which they
 * do not read from a geometry, is set to a key of the volume's grids and transform and of the
 * maps' parameters: a change of any of them dirties the copy and reloads its maps in place.
 *
 * MoonRay gives off its emission grid times emission_color, and a USDVolumeMaterial in the
 * Ramp or Blackbody mode or with a second or scatter emission colours the emission from the volume's
 * grids through maps, so its volumes need an emission grid of ones
 * (geoVDBOnesGrid()); hdMoonray reads every field of a volume from one file. A volume bound to
 * such a material has its emission bound to an openvdbAsset child named kGeoVDBOnesGridName.
 * When all its fields read one file holding that grid, as those of a volume served from
 * geometry do, the child reads it there. Otherwise each kept field but the emission is rebound
 * to a child, __natronMoonRayField_<binding>, reading its grid from a combined file of the
 * volume's grids, each under its binding name (the density picked once, under its own), the
 * emission and left out ones too since the material's maps read grids by binding name, followed
 * by their ones grid. That file is written to geoVDBCacheDirectory() when hdMoonray first syncs
 * one of the children, on the render thread, once per set of source files, grids and file
 * versions, so each frame of a volume gets one; a cancelled render leaves none. A volume whose
 * combined file cannot be made, or whose fields cannot be read, keeps its bindings, and the
 * file is not tried again until a source file changes; warningText() says why.
 **/
namespace MoonRayVolumeFields {
const PXR_NS::SdfPath& getEmissionMaterialPath();

// Where volume's copy of material lives in MoonRay's render index: a child of volume.
PXR_NS::SdfPath getBoundVolumeMaterialPath(const PXR_NS::SdfPath& material,
                                           const PXR_NS::SdfPath& volume);

// Whether path is where getBoundVolumeMaterialPath() puts a copy.
bool isBoundVolumeMaterialPath(const PXR_NS::SdfPath& path);

// Puts the filter on every MoonRay render index made from now on. Once per process; MT-safe.
void registerForMoonRay();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);

/**
 * @brief For a render's warning: one line per volume whose combined file could not be made, with
 * why, or empty. The failures are kept for every MoonRay render index of the process, as the
 * files are shared, so only the volumes @p shown accepts are told, all without it. MT-safe.
 **/
std::string warningText(const std::function<bool(const PXR_NS::SdfPath&)>& shown = std::function<bool(const PXR_NS::SdfPath&)>());
} // namespace MoonRayVolumeFields

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MoonRayVolumeFields_h

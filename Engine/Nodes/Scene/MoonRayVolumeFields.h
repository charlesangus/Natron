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
 * multiplies the emission grid away. A volume bound to a material without a volume terminal, which
 * hdMoonray would give no volume shader at all, is treated as bound to none: it renders with
 * hdMoonray's default volume shader, or the emission material when it keeps an emission field. The
 * bindings and the material exist only in MoonRay's render index. Fields whose files cannot be read
 * are left as they are.
 **/
namespace MoonRayVolumeFields {
const PXR_NS::SdfPath& getEmissionMaterialPath();

// Puts the filter on every MoonRay render index made from now on. Once per process; MT-safe.
void registerForMoonRay();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);
} // namespace MoonRayVolumeFields

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MoonRayVolumeFields_h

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

#ifndef Engine_Nodes_Scene_MoonRayMaterialSettings_h
#define Engine_Nodes_Scene_MoonRayMaterialSettings_h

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
 * @brief Turns a material's `moonray:<attr>` config into rdl2 attributes of its surface material.
 *
 * hdMoonray reads no material config: it sets each rdl2 attribute from the node parameter of the
 * same name. So every config key `moonray:<attr>` of a material network becomes parameter <attr> of
 * the node the surface terminal reads, replacing any value the node holds. Other keys are left as
 * they are. The parameters are derived from the input network on every read, so a network without
 * the key has no such parameter either.
 *
 * A material class that lacks <attr> but has inputs taking materials (a layer, mix or switch
 * material) passes it on through those inputs, recursively, to every material underneath that has
 * the attribute; the class's attributes and material inputs come from MoonRay's shader manifest. A
 * class with neither, or one the manifest does not list, gets the parameter anyway, so that
 * hdMoonray reports that it has no such attribute.
 **/
namespace MoonRayMaterialSettings {
// Puts the filter on every MoonRay render index made afterwards, in the insertion phase after the
// MaterialX translation and the live texture filter, so that it sees their networks. Once per
// process; MT-safe.
void registerForMoonRay();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);
} // namespace MoonRayMaterialSettings

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MoonRayMaterialSettings_h

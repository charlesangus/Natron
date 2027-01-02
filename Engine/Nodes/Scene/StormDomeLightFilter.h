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

#ifndef Engine_Nodes_Scene_StormDomeLightFilter_h
#define Engine_Nodes_Scene_StormDomeLightFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <string>

#include <pxr/imaging/hd/sceneIndex.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Lights Storm's untextured dome lights evenly, as UsdLux describes them.
 *
 * Storm lights nothing with a dome light whose texture file is empty or resolves to no file. The
 * filter serves such a dome's texture file as a constant white latlong, at every time sample, and
 * leaves its colour, intensity and exposure as they are, so they scale the white. A dome whose file
 * resolves passes through, so setting or clearing it on the stage switches between the two through
 * the texture file's own dirtying. Other prims pass through untouched.
 **/
namespace StormDomeLightFilter {
// Puts the filter on every Storm render index made from now on. Once per process; MT-safe.
void registerForStorm();

// The bundled white latlong, <bin>/../Resources/storm/whiteDome.hdr; empty when it is missing.
const std::string& whiteEnvironmentPath();

// Serves environment as the texture file of input's untextured domes; input itself when
// environment is empty.
PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                                   const std::string& environment);
} // namespace StormDomeLightFilter

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormDomeLightFilter_h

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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxMoonRayTerminals_h
#define Engine_Nodes_Scene_Mtlx_MtlxMoonRayTerminals_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Maps the MaterialX displacement and volume constructors onto MoonRay's displacement and
 * volume shaders and names the backend's displacement and volume terminals.
 *
 * displacement (float) becomes a NormalDisplacement, its displacement the height and its scale the
 * height multiplier. displacement (vector3) becomes a VectorDisplacement read in the tangent space
 * MaterialX defines; MoonRay's factor cannot be connected, so a connected scale is untranslatable.
 *
 * volume becomes a BaseVolume built from the VDF and EDF it joins. absorption_vdf gives the
 * attenuation colour; anisotropic_vdf adds the scattering albedo and anisotropy and needs constant
 * coefficients; uniform_edf gives the emission colour; multiply by a float weight scales the
 * attenuation or emission intensity. MoonRay reads a volume's density from its grid, so a connected
 * weight is passed over and the material notes the approximation.
 **/
void mapMtlxMoonRayTerminals(MtlxBackend& backend);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxMoonRayTerminals_h

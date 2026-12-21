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

#ifndef Engine_Nodes_Scene_USDLightMixerLights_h
#define Engine_Nodes_Scene_USDLightMixerLights_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/USDLightMixer.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace USDLightMixerLights {
// Whether prim is a light the mixer lists: it has UsdLuxLightAPI, which mesh lights take through MeshLightAPI.
bool isLight(const PXR_NS::UsdPrim& prim);

// The mixer's column values of the light prim at time, the schema's fallbacks where nothing is authored.
LightMixerValues readValues(const PXR_NS::UsdPrim& prim,
                            PXR_NS::UsdTimeCode time);

/**
 * @brief The lights of stage that pattern selects, inactive ones and those inside native
 * instances included, in traversal order, with their values at time. Returns false with
 * *errorMessage set when pattern does not parse.
 **/
bool collectLights(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& pattern,
                   PXR_NS::UsdTimeCode time,
                   std::vector<LightMixerRow>* rows,
                   std::string* errorMessage);

/**
 * @brief The paths of the lights of stage that pattern selects, inactive ones and those inside
 * native instances included. Returns false with *errorMessage set when pattern does not parse.
 * What resolving the pattern's collection references warned about goes to *warnings when set.
 **/
bool selectLights(const PXR_NS::UsdStageRefPtr& stage,
                  const std::string& pattern,
                  std::vector<PXR_NS::SdfPath>* paths,
                  std::string* errorMessage,
                  std::vector<std::string>* warnings = nullptr);

/**
 * @brief The members of a light group on stage: the lights includes selects that excludes does
 * not (selectLights()), in traversal order. Both the table and the authored layer use it, so a
 * light the table lists under a group is the light the group's masters reach. Returns false
 * with *errorMessage set when a pattern does not parse.
 **/
bool selectGroupMembers(const PXR_NS::UsdStageRefPtr& stage,
                        const std::string& includes,
                        const std::string& excludes,
                        std::vector<PXR_NS::SdfPath>* members,
                        std::string* errorMessage,
                        std::vector<std::string>* warnings = nullptr);

/**
 * @brief Whether an override on path has its light on stage, whatever Light Pattern selects: the
 * prim there is a light, or nothing is there and the nearest prim above is an unloaded payload,
 * which may hold the light once loaded. An override failing this is missing.
 **/
bool isOnStage(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& path);
} // namespace USDLightMixerLights

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLightMixerLights_h

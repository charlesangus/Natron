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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxMoonRayBackend_h
#define Engine_Nodes_Scene_Mtlx_MtlxMoonRayBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <set>
#include <string>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The name MoonRay's render delegate reports (its plug-in's displayName), which the backend
 * is registered under.
 **/
extern const char kMtlxMoonRayRenderer[];

/**
 * @brief The Hydra material render context hdMoonray reads.
 **/
extern const char kMtlxMoonRayContext[];

/**
 * @brief The rdl2 class the backend builds surfaces and the fallback on.
 **/
extern const char kMtlxMoonRayMaterial[];

/**
 * @brief The MaterialX shader classes (ND_*) whose DSOs (ND_<nodedef>.so) sit directly in the
 * directories of searchPath, a colon-separated list as RDL2_DSO_PATH holds. Classes of a category
 * the backend rejects, shipped classes that cannot run as their nodedef, and ND_artistic_ior,
 * which cannot pass through unchanged, are left out. Missing directories are skipped.
 **/
std::set<std::string> mtlxMoonRayShaderClasses(const std::string& searchPath);

/**
 * @brief The shipped classes mtlxMoonRayShaderClasses() leaves out because they cannot run as their
 * nodedef; one with a MaterialX nodegraph translates through that nodegraph instead.
 **/
std::set<std::string> mtlxMoonRayUnusableClasses();

/**
 * @brief mtlxMoonRayShaderClasses() of the process's RDL2_DSO_PATH, read on the first call, which
 * must come after MoonRayRuntime::setUp() has put the bundled install on it.
 **/
const std::set<std::string>& mtlxMoonRayInstalledShaderClasses();

/**
 * @brief A new backend that translates MaterialX into MoonRay scene objects. Every nodedef in
 * shaderClasses is atomic and passes through with its id and input names unchanged, since hdMoonray
 * creates each rdl2 object straight from the node id. A filename input authored as an asset path
 * reaches MoonRay as a string holding the resolved path (see MtlxInputMapping::assetAsString), since
 * hdMoonray sets a String attribute only from a string. Surface shaders and the lama lobes map
 * directly onto kMtlxMoonRayMaterial (see mapMtlxMoonRaySurfaces()); displacement and volume go to MoonRay's displacement and
 * volume shaders (see mapMtlxMoonRayTerminals()). A pbrlib closure network passes through onto
 * MoonRay's closure shaders when shaderClasses has them; without them it is untranslatable and the
 * warning names its first closure.
 **/
std::shared_ptr<const MtlxBackend> mtlxMoonRayBackend(const std::set<std::string>& shaderClasses);

/**
 * @brief Registers a backend over mtlxMoonRayInstalledShaderClasses() with MtlxSceneIndex under
 * kMtlxMoonRayRenderer. Call after MoonRayRuntime::setUp() and before
 * MtlxSceneIndex::registerForRenderers().
 **/
void registerMtlxMoonRayBackend();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxMoonRayBackend_h

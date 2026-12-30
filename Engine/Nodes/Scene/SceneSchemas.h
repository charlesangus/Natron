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

#ifndef Engine_Nodes_Scene_SceneSchemas_h
#define Engine_Nodes_Scene_SceneSchemas_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

NATRON_NAMESPACE_ENTER

namespace SceneSchemas {
/**
 * @brief Registers the codeless NatronLens schema with OpenUSD, from the plugInfo.json in
 * Resources/usd/natronLens beside the executable. OpenUSD reads the schema plug-ins once, so this
 * must run before any stage opens. Runs once; returns false, with errorMessage set if not null,
 * when the registration failed. MT-safe.
 **/
bool registerLensSchema(std::string* errorMessage);

/**
 * @brief Registers the plug-in named pluginName from the plugInfo.json in directory. Returns false,
 * with errorMessage set if not null, when the file is missing or OpenUSD did not register that
 * plug-in. registerLensSchema uses it; it exists so a test can point it elsewhere.
 **/
bool registerSchemaPlugin(const std::string& directory, const std::string& pluginName, std::string* errorMessage);
} // namespace SceneSchemas

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneSchemas_h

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

#ifndef Engine_Nodes_Scene_ScenePathMapping_h
#define Engine_Nodes_Scene_ScenePathMapping_h

#include <string>

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

NATRON_NAMESPACE_ENTER

/**
 * @brief Implemented by a scene node that moves prims, so a walk upstream from a prim in the node's
 * scene can find where in each input the prim came from.
 **/
class ScenePathMapping {
public:
    virtual ~ScenePathMapping() { }

    /**
     * @brief The path of the prim the node defines itself. Empty when the node defines none or its
     * knobs name no valid path.
     **/
    virtual std::string getDefinedPrimPath() const = 0;

    /**
     * @brief Where the prim at outputPath in the node's scene comes from in the scene of input
     * inputNb. Empty when that input does not contribute the path, which ends the walk through it.
     **/
    virtual std::string mapToInputPath(int inputNb, const std::string& outputPath) const = 0;

    /**
     * @brief Whether any prim of the node's scene comes from input inputNb. A walk that looks for
     * any prim of a kind, rather than one path, skips the inputs this is false for.
     **/
    virtual bool contributesFromInput(int inputNb) const
    {
        return inputNb >= 0;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_ScenePathMapping_h

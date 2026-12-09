/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Engine_Nodes_Scene_ComponentLayout_h
#define Engine_Nodes_Scene_ComponentLayout_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The names USDComponentOutput gives files in a component's folder that readers find by
 * name rather than through the top file. Free of USD so the Asset Gallery can share them.
 **/
namespace ComponentLayout {
// The thumbnail, beside the top file.
inline constexpr char kThumbnailFileName[] = "thumbnail.png";
// Variant Layers Directory's default, and the only directory the Asset Gallery lists variant
// layers from.
inline constexpr char kVariantLayersDirectory[] = "variants";
} // namespace ComponentLayout

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_ComponentLayout_h

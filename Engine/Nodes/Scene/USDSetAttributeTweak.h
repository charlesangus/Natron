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

#ifndef Engine_Nodes_Scene_USDSetAttributeTweak_h
#define Engine_Nodes_Scene_USDSetAttributeTweak_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace USDSetAttributeTweak {
enum class Op {
    Add,
    Multiply
};

/**
 * @brief Combines the attribute's existing value with value into *result. Both must hold the same
 * type, one of int, uint, half, float, double and the float and double vectors of 2 to 4
 * components (colours, points, normals and so on are those vectors). Vectors combine
 * component-wise, a multiply included. Half is computed in float and narrowed. Uint also takes an
 * int value, so a negative amount can be added; a result outside the uint range clamps to it and
 * sets *clamped (when given). Int saturates to its range. Anything else, or two different types,
 * returns false with *error set and *result untouched.
 **/
bool combine(Op op,
             const PXR_NS::VtValue& existing,
             const PXR_NS::VtValue& value,
             PXR_NS::VtValue* result,
             std::string* error,
             bool* clamped = nullptr);

/**
 * @brief combine() with value applied to every element of existing, a VtArray of the same element
 * type. *clamped is set when any element clamped.
 **/
bool combineArray(Op op,
                  const PXR_NS::VtValue& existingArray,
                  const PXR_NS::VtValue& value,
                  PXR_NS::VtValue* result,
                  std::string* error,
                  bool* clamped = nullptr);
} // namespace USDSetAttributeTweak

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDSetAttributeTweak_h

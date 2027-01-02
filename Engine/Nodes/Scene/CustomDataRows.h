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

#ifndef Engine_Nodes_Scene_CustomDataRows_h
#define Engine_Nodes_Scene_CustomDataRows_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace CustomDataRows {
/**
 * @brief Parses the rows of table, in order, with SceneOps::parseCustomDatum() into *data. False,
 * with *error naming the row as "<tableLabel> row <n>" and saying what is wrong, when a row does
 * not parse or repeats the name of a row before it.
 **/
bool parseRows(const KnobLayerCustomDataPtr& table,
               const std::string& tableLabel,
               std::vector<SceneLayerCustomDatum>* data,
               std::string* error);

/**
 * @brief data as a dictionary, a name holding colons nesting by USD's convention: a:b is the key b
 * of the dictionary under a. False, with *error naming the row as parseRows() does, when one row's
 * name is the dictionary another row nests under, as a and a:b are.
 **/
bool toDictionary(const std::vector<SceneLayerCustomDatum>& data,
                  const std::string& tableLabel,
                  PXR_NS::VtDictionary* dictionary,
                  std::string* error);

/**
 * @brief Converts the values of data, as parseRows() left them, to the types USD evaluates in an
 * expression: an integer to an int64, tokens to strings. False, with *error naming the row as
 * parseRows() does, when one has no such type, as a float has none, or a name an expression cannot
 * refer to, one not matching [A-Za-z_][A-Za-z0-9_]*.
 **/
bool toExpressionVariables(const std::string& tableLabel,
                           std::vector<SceneLayerCustomDatum>* data,
                           std::string* error);
} // namespace CustomDataRows

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_CustomDataRows_h

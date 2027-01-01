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

#ifndef Serialization_ProjectReservedNames_h
#define Serialization_ProjectReservedNames_h

#include "Global/Macros.h"

#include <set>
#include <string>

NATRON_NAMESPACE_ENTER
namespace Serialization {

/**
 * @brief The script names of every built-in project knob, page and group, whatever its value.
 * A saved project only holds the built-in knobs that differ from their defaults, so a snapshot
 * alone cannot tell which names a live project reserves. The Variables page and its group are
 * user knobs and are not listed.
 **/
const std::set<std::string>& projectReservedNames();

bool isProjectReservedName(const std::string& name);

} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_ProjectReservedNames_h

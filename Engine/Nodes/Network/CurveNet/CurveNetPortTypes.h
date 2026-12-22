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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetPortTypes_h
#define Engine_Nodes_Network_CurveNet_CurveNetPortTypes_h

#include "Global/Macros.h"

#include <map>
#include <string>

#include "Engine/Nodes/Network/PortDescriptor.h"

NATRON_NAMESPACE_ENTER

// The network target of curve nodes.
#define kCurveNetTarget "curve"
// The one port type of the curve target: a set of sampled curves.
#define kCurveNetPortType "curves"

/**
 * @brief The curve target's type names and the class of each: every type a curve port can
 * have.
 **/
const std::map<std::string, PortTypeClass>& curveNetPortTypeTable();

/**
 * @brief Registers the curve target's type table, stripe colour and label. Main thread;
 * calling it again replaces what it registered.
 *
 * It registers no conversions, and the target is shared with no shader or kernel node, so a
 * curve port connects to curve ports only.
 **/
void registerCurveNetPortTypes();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetPortTypes_h

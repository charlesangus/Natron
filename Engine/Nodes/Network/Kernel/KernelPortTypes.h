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

#ifndef Engine_Nodes_Network_Kernel_KernelPortTypes_h
#define Engine_Nodes_Network_Kernel_KernelPortTypes_h

#include "Global/Macros.h"

#include <map>
#include <string>

#include "Engine/Nodes/Network/PortDescriptor.h"

NATRON_NAMESPACE_ENTER

// The network target of kernel nodes.
#define kKernelTarget "kernel"
// The menu path kernel nodes are listed under, followed by their category.
#define kKernelNodeGroup "Kernel"

/**
 * @brief The kernel target's type names and the class of each: every type a kernel port can
 * have.
 **/
const std::map<std::string, PortTypeClass>& kernelPortTypeTable();

/**
 * @brief Registers the kernel target's type table, stripe colour, label and conversions. Main
 * thread; calling it again replaces what it registered.
 *
 * Whether a port is varying is the port's own flag, not the table's: a kernel's ports are
 * varying (diamond) except those of Parameter and Constant nodes.
 **/
void registerKernelPortTypes();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelPortTypes_h

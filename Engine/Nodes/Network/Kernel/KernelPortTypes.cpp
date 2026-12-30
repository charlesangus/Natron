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

#include "KernelPortTypes.h"

#include "Engine/Nodes/Network/PortTypes.h"

NATRON_NAMESPACE_ENTER

const std::map<std::string, PortTypeClass>&
kernelPortTypeTable()
{
    // The widths and matrices have no class of their own: they stay Custom and connect only to
    // their own type.
    static const std::map<std::string, PortTypeClass> table = {
        { "float", PortTypeClass::Float },
        { "int", PortTypeClass::Int },
        { "vector", PortTypeClass::Vector3 },
        { "string", PortTypeClass::String },
        { "vector2", PortTypeClass::Custom },
        { "vector4", PortTypeClass::Custom },
        { "matrix3", PortTypeClass::Custom },
        { "matrix", PortTypeClass::Custom },
    };

    return table;
}

void
registerKernelPortTypes()
{
    registerPortTypeTable(kKernelTarget, kernelPortTypeTable());

    PortColor color;
    color.r = 176;
    color.g = 96;
    color.b = 208;
    registerNetworkTargetColor(kKernelTarget, color);
    registerNetworkTargetLabel(kKernelTarget, "Kernel");

    PortConversions conversions;
    conversions.classes.emplace_back(PortTypeClass::Int, PortTypeClass::Float);
    conversions.classes.emplace_back(PortTypeClass::Float, PortTypeClass::Vector3);
    conversions.classes.emplace_back(PortTypeClass::Int, PortTypeClass::Vector3);
    conversions.types.emplace_back("vector", "vector4");
    conversions.types.emplace_back("vector4", "vector");
    registerPortConversions(kKernelTarget, conversions);
}

NATRON_NAMESPACE_EXIT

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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

namespace {

OutputPortDescriptor
outputOf(const std::string& target,
         const std::string& type)
{
    OutputPortDescriptor output;
    output.name = "out";
    output.type = type;
    output.typeClass = portTypeClassFor(target, type);

    return output;
}

PortDescriptor
portOf(const std::string& target,
       const std::string& type)
{
    PortDescriptor port;
    port.attribute = "in";
    port.type = type;
    port.typeClass = portTypeClassFor(target, type);

    return port;
}

const std::vector<std::string> kCurveNet = { kCurveNetTarget };
const std::vector<std::string> kKernel = { kKernelTarget };
const std::vector<std::string> kCycles = { kShaderTargetCycles };

} // namespace

TEST(CurveNetPortTypes, TableAndColourRegistered)
{
    registerCurveNetPortTypes();
    EXPECT_EQ(PortTypeClass::Curve, portTypeClassFor(kCurveNetTarget, kCurveNetPortType));
    EXPECT_EQ("Curve", networkTargetLabel(kCurveNetTarget));
    PortColor color;
    EXPECT_TRUE(networkTargetColor(kCurveNetTarget, &color));
}

TEST(CurveNetPortTypes, ConnectsToCurvesOnly)
{
    registerCurveNetPortTypes();
    registerKernelPortTypes();
    registerShaderPortTypeTables();
    std::string reason;
    EXPECT_TRUE(canConnectPorts(kCurveNet, outputOf(kCurveNetTarget, kCurveNetPortType), kCurveNet, portOf(kCurveNetTarget, kCurveNetPortType), nullptr));

    EXPECT_FALSE(canConnectPorts(kKernel, outputOf(kKernelTarget, "float"), kCurveNet, portOf(kCurveNetTarget, kCurveNetPortType), &reason));
    EXPECT_EQ(portNoSharedTargetReason(), reason);
    EXPECT_FALSE(canConnectPorts(kCurveNet, outputOf(kCurveNetTarget, kCurveNetPortType), kKernel, portOf(kKernelTarget, "float"), &reason));
    EXPECT_EQ(portNoSharedTargetReason(), reason);

    EXPECT_FALSE(canConnectPorts(kCycles, outputOf(kShaderTargetCycles, "color"), kCurveNet, portOf(kCurveNetTarget, kCurveNetPortType), &reason));
    EXPECT_EQ(portNoSharedTargetReason(), reason);
    EXPECT_FALSE(canConnectPorts(kCurveNet, outputOf(kCurveNetTarget, kCurveNetPortType), kCycles, portOf(kShaderTargetCycles, "color"), &reason));
    EXPECT_EQ(portNoSharedTargetReason(), reason);
}

TEST(CurveNetPortTypes, RegisteringLeavesOtherTablesAlone)
{
    registerKernelPortTypes();
    registerShaderPortTypeTables();
    registerCurveNetPortTypes();
    registerCurveNetPortTypes();
    EXPECT_EQ(PortTypeClass::Float, portTypeClassFor(kKernelTarget, "float"));
    EXPECT_EQ(PortTypeClass::Color, portTypeClassFor(kShaderTargetCycles, "color"));
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf(kKernelTarget, "int"), kKernel, portOf(kKernelTarget, "float"), nullptr));
}

NATRON_NAMESPACE_EXIT

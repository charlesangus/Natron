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

#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

namespace {

OutputPortDescriptor
outputOf(const std::string& type)
{
    OutputPortDescriptor output;
    output.name = "out";
    output.type = type;
    output.typeClass = portTypeClassFor(kKernelTarget, type);

    return output;
}

PortDescriptor
portOf(const std::string& type)
{
    PortDescriptor port;
    port.attribute = "in";
    port.type = type;
    port.typeClass = portTypeClassFor(kKernelTarget, type);

    return port;
}

const std::vector<std::string> kKernel = { kKernelTarget };

} // namespace

TEST(KernelPortTypes, typeTableMapsClasses)
{
    registerKernelPortTypes();
    EXPECT_EQ(PortTypeClass::Float, portTypeClassFor(kKernelTarget, "float"));
    EXPECT_EQ(PortTypeClass::Int, portTypeClassFor(kKernelTarget, "int"));
    EXPECT_EQ(PortTypeClass::Vector3, portTypeClassFor(kKernelTarget, "vector"));
    EXPECT_EQ(PortTypeClass::String, portTypeClassFor(kKernelTarget, "string"));
    EXPECT_EQ(PortTypeClass::Custom, portTypeClassFor(kKernelTarget, "vector4"));
    EXPECT_EQ(PortTypeClass::Custom, portTypeClassFor(kKernelTarget, "matrix"));
    EXPECT_EQ("Kernel", networkTargetLabel(kKernelTarget));
    PortColor color;
    EXPECT_TRUE(networkTargetColor(kKernelTarget, &color));
}

TEST(KernelPortTypes, registeringTwiceKeepsTheRules)
{
    registerKernelPortTypes();
    registerKernelPortTypes();
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("int"), kKernel, portOf("float"), nullptr));
}

TEST(KernelPortTypes, scalarsWidenToFloatAndVector)
{
    registerKernelPortTypes();
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("int"), kKernel, portOf("float"), nullptr));
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("float"), kKernel, portOf("vector"), nullptr));
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("int"), kKernel, portOf("vector"), nullptr));
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("matrix"), kKernel, portOf("matrix"), nullptr));
}

TEST(KernelPortTypes, refusesWhatDoesNotConvert)
{
    registerKernelPortTypes();
    std::string reason;
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("string"), kKernel, portOf("float"), &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("matrix"), kKernel, portOf("vector"), nullptr));
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("float"), kKernel, portOf("int"), nullptr));
}

TEST(KernelPortTypes, vectorAndVector4ConvertBothWays)
{
    registerKernelPortTypes();
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("vector"), kKernel, portOf("vector4"), nullptr));
    EXPECT_TRUE(canConnectPorts(kKernel, outputOf("vector4"), kKernel, portOf("vector"), nullptr));
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("vector"), kKernel, portOf("matrix"), nullptr));
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("matrix"), kKernel, portOf("vector"), nullptr));
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("vector2"), kKernel, portOf("vector4"), nullptr));
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("vector4"), kKernel, portOf("vector2"), nullptr));
}

TEST(KernelPortTypes, kernelPortDoesNotFeedACyclesPort)
{
    registerKernelPortTypes();
    registerShaderPortTypeTables();
    const std::vector<std::string> cycles = { kShaderTargetCycles };
    PortDescriptor input;
    input.attribute = "in";
    input.type = "float";
    input.typeClass = PortTypeClass::Float;
    std::string reason;
    EXPECT_FALSE(canConnectPorts(kKernel, outputOf("float"), cycles, input, &reason));
    EXPECT_EQ(portNoSharedTargetReason(), reason);
}

NATRON_NAMESPACE_EXIT

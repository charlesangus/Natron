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

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kProbeLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_natron_manifest_probe_float" node="natron_manifest_probe" nodegroup="procedural" doc="Splits a value in two.">
    <input name="amount" type="float" value="0.25" uifolder="Shape" doc="How far the probe reaches." />
    <input name="mode" type="string" value="far" enum="near,far" uniform="true" />
    <output name="low" type="float" />
    <output name="high" type="float" />
  </nodedef>
  <nodedef name="ND_natron_manifest_probe_color3" node="natron_manifest_probe" nodegroup="procedural">
    <input name="amount" type="color3" value="0.25, 0.5, 0.75" uifolder="Shape" />
    <input name="mode" type="string" value="far" enum="near,far" uniform="true" />
    <output name="low" type="color3" />
    <output name="high" type="color3" />
  </nodedef>
</materialx>
)";

// USD reads the search path variable once per process and the plug-ins are registered when the
// application loads, so the library is put on the path during static initialisation.
struct ProbeLibraryDir {
    std::filesystem::path path;

    ProbeLibraryDir()
        : path(std::filesystem::temp_directory_path() / ("natron_mtlx_manifest_" + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(path);
        std::ofstream(path / "natron_manifest_probe.mtlx") << kProbeLibrary;
        const char* const others = ::getenv("PXR_MTLX_PLUGIN_SEARCH_PATHS");
        const std::string value = (others && *others) ? (path.string() + ":" + others) : path.string();
        ::setenv("PXR_MTLX_PLUGIN_SEARCH_PATHS", value.c_str(), 1);
    }

    ~ProbeLibraryDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

const ProbeLibraryDir g_probeLibraryDir;

const NetworkAttribute*
attributeNamed(const NetworkNodeLayout& layout,
               const std::string& name)
{
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }

    return nullptr;
}

const MtlxNodeVariant*
variantNamed(const std::vector<MtlxNodeVariant>& variants,
             const std::string& nodeDef)
{
    for (const MtlxNodeVariant& variant : variants) {
        if (variant.layout.getShaderId() == nodeDef) {
            return &variant;
        }
    }

    return nullptr;
}

} // namespace

TEST(MtlxManifest, AddListsEveryTypeVariant)
{
    (void)registerBuiltinShaderPlugins();
    std::set<std::string> expected;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        if ((nodeDef->getNodeString() == "add") && nodeDef->getNamespace().empty()) {
            expected.insert(nodeDef->getQualifiedName(nodeDef->getName()));
        }
    }
    EXPECT_GE(expected.size(), 16u);

    const std::string pluginId = mtlxPluginId(std::string(), "add");
    const std::vector<MtlxNodeVariant>* variants = findMtlxNodeVariants(pluginId);
    ASSERT_TRUE(variants != nullptr);
    std::set<std::string> listed;
    for (const MtlxNodeVariant& variant : *variants) {
        listed.insert(variant.layout.getShaderId());
    }
    EXPECT_EQ(expected, listed);

    const MtlxNodeVariant* mixed = variantNamed(*variants, "ND_add_color3FA");
    ASSERT_TRUE(mixed != nullptr);
    EXPECT_EQ("color3FA", mixed->type);
    const NetworkAttribute* in1 = attributeNamed(mixed->layout, "in1");
    const NetworkAttribute* in2 = attributeNamed(mixed->layout, "in2");
    ASSERT_TRUE(in1 != nullptr);
    ASSERT_TRUE(in2 != nullptr);
    EXPECT_EQ("color3", in1->port.type);
    EXPECT_EQ(NetworkKnobKind::Color, in1->knob);
    EXPECT_EQ("float", in2->port.type);
    EXPECT_EQ(NetworkKnobKind::Double, in2->knob);
    ASSERT_EQ(1u, mixed->layout.outputs.size());
    EXPECT_EQ("color3", mixed->layout.outputs.front().type);

    const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId);
    ASSERT_TRUE(layout != nullptr);
    EXPECT_EQ(variants->front().layout.getShaderId(), layout->getShaderId());
    EXPECT_EQ(std::vector<std::string>(1, kShaderTargetMaterialX), layout->targets);
    EXPECT_EQ(std::string(kShaderGroupMaterialX), layout->grouping);
    EXPECT_EQ("Add", layout->label);
}

TEST(MtlxManifest, OpenPbrSurfaceHasEveryInputOfItsNodedef)
{
    (void)registerBuiltinShaderPlugins();
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef("ND_open_pbr_surface_surfaceshader");
    ASSERT_TRUE(nodeDef != nullptr);
    const NetworkNodeLayout* layout = NetworkNode::findLayout(mtlxPluginId(std::string(), "open_pbr_surface"));
    ASSERT_TRUE(layout != nullptr);
    EXPECT_EQ("ND_open_pbr_surface_surfaceshader", layout->getShaderId());

    const std::vector<MaterialX::InputPtr> inputs = nodeDef->getActiveInputs();
    ASSERT_EQ(inputs.size(), layout->attributes.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        EXPECT_EQ(inputs[i]->getName(), layout->attributes[i].name);
        EXPECT_EQ(inputs[i]->getType(), layout->attributes[i].port.type) << inputs[i]->getName();
        EXPECT_EQ(inputs[i]->getAttribute("uifolder"), layout->attributes[i].group) << inputs[i]->getName();
        EXPECT_EQ(inputs[i]->getAttribute("uniform") != "true", layout->attributes[i].linkable) << inputs[i]->getName();
    }

    const NetworkAttribute* baseWeight = attributeNamed(*layout, "base_weight");
    ASSERT_TRUE(baseWeight != nullptr);
    EXPECT_EQ(NetworkKnobKind::Double, baseWeight->knob);
    ASSERT_EQ(1u, baseWeight->defaults.size());
    EXPECT_DOUBLE_EQ(1., baseWeight->defaults.front());
    EXPECT_EQ("Base Weight", baseWeight->label);
    EXPECT_EQ(0u, baseWeight->hint.find(nodeDef->getActiveInput("base_weight")->getAttribute("doc")));

    const NetworkAttribute* thinWalled = attributeNamed(*layout, "geometry_thin_walled");
    ASSERT_TRUE(thinWalled != nullptr);
    EXPECT_EQ(NetworkKnobKind::Bool, thinWalled->knob);
    EXPECT_FALSE(thinWalled->linkable);

    const NetworkAttribute* normal = attributeNamed(*layout, "geometry_normal");
    ASSERT_TRUE(normal != nullptr);
    EXPECT_TRUE(normal->portOnly);
    EXPECT_EQ(NetworkKnobKind::None, normal->knob);

    ASSERT_EQ(1u, layout->outputs.size());
    EXPECT_EQ("out", layout->outputs.front().name);
    EXPECT_EQ("surfaceshader", layout->outputs.front().type);
    EXPECT_EQ(PortTypeClass::Closure, layout->outputs.front().typeClass);
}

TEST(MtlxManifest, AMultiOutputNodeHasEveryOutput)
{
    (void)registerBuiltinShaderPlugins();
    const std::vector<MtlxNodeVariant>* variants = findMtlxNodeVariants(mtlxPluginId(std::string(), "separate3"));
    ASSERT_TRUE(variants != nullptr);
    const MtlxNodeVariant* colour = variantNamed(*variants, "ND_separate3_color3");
    ASSERT_TRUE(colour != nullptr);
    ASSERT_EQ(3u, colour->layout.outputs.size());
    EXPECT_EQ("outr", colour->layout.outputs[0].name);
    EXPECT_EQ("outg", colour->layout.outputs[1].name);
    EXPECT_EQ("outb", colour->layout.outputs[2].name);
    EXPECT_EQ("float", colour->layout.outputs[0].type);
}

TEST(MtlxManifest, ACustomLibraryOnTheSearchPathRegistersItsNode)
{
    (void)registerBuiltinShaderPlugins();
    const std::string pluginId = mtlxPluginId(std::string(), "natron_manifest_probe");
    const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId);
    ASSERT_TRUE(layout != nullptr);
    EXPECT_EQ("ND_natron_manifest_probe_float", layout->getShaderId());
    EXPECT_EQ("Procedural", layout->category);
    EXPECT_EQ("Splits a value in two.", layout->description);

    const NetworkAttribute* amount = attributeNamed(*layout, "amount");
    ASSERT_TRUE(amount != nullptr);
    EXPECT_EQ("Shape", amount->group);
    EXPECT_EQ(0u, amount->hint.find("How far the probe reaches."));
    EXPECT_TRUE(amount->linkable);
    const NetworkAttribute* mode = attributeNamed(*layout, "mode");
    ASSERT_TRUE(mode != nullptr);
    EXPECT_FALSE(mode->linkable);
    EXPECT_EQ(NetworkKnobKind::Choice, mode->knob);
    ASSERT_EQ(2u, mode->choices.size());
    EXPECT_EQ(1, mode->defaultChoice);
    ASSERT_EQ(2u, layout->outputs.size());
    EXPECT_EQ("low", layout->outputs[0].name);
    EXPECT_EQ("high", layout->outputs[1].name);

    const std::vector<MtlxNodeVariant>* variants = findMtlxNodeVariants(pluginId);
    ASSERT_TRUE(variants != nullptr);
    ASSERT_EQ(2u, variants->size());
    EXPECT_EQ("float", (*variants)[0].type);
    EXPECT_EQ("color3", (*variants)[1].type);
    const NetworkAttribute* colourAmount = attributeNamed((*variants)[1].layout, "amount");
    ASSERT_TRUE(colourAmount != nullptr);
    EXPECT_EQ(NetworkKnobKind::Color, colourAmount->knob);
    ASSERT_EQ(3u, colourAmount->defaults.size());
    EXPECT_DOUBLE_EQ(0.75, colourAmount->defaults[2]);
}

TEST(MtlxManifest, KeepsTheStandardSurfaceLibrariesAndCustomOnes)
{
    EXPECT_TRUE(mtlxLibraryFileKept("/usd/libraries/stdlib/stdlib_defs.mtlx"));
    EXPECT_TRUE(mtlxLibraryFileKept("/usd/libraries/pbrlib/pbrlib_defs.mtlx"));
    EXPECT_TRUE(mtlxLibraryFileKept("/usd/libraries/bxdf/lama/lama_add.mtlx"));
    EXPECT_FALSE(mtlxLibraryFileKept("/usd/libraries/lights/lights_defs.mtlx"));
    EXPECT_FALSE(mtlxLibraryFileKept("/usd/libraries/targets/genglsl.mtlx"));
    EXPECT_FALSE(mtlxLibraryFileKept("/usd/libraries/stdlib/genmdl/stdlib_genmdl_impl.mtlx"));
    EXPECT_FALSE(mtlxLibraryFileKept("/usd/libraries/nprlib/nprlib_defs.mtlx"));
    EXPECT_TRUE(mtlxLibraryFileKept("/studio/materialx/studio_defs.mtlx"));
}

TEST(MtlxManifest, MaterialXPortsConnectEqualTypesOnly)
{
    (void)registerBuiltinShaderPlugins();
    const std::vector<std::string> mtlx(1, kShaderTargetMaterialX);
    const std::vector<std::string> cycles(1, kShaderTargetCycles);
    OutputPortDescriptor colour;
    colour.type = "color3";
    colour.typeClass = portTypeClassFor(kShaderTargetMaterialX, "color3");
    EXPECT_EQ(PortTypeClass::Color, colour.typeClass);
    PortDescriptor colourInput;
    colourInput.type = "color3";
    colourInput.typeClass = PortTypeClass::Color;
    PortDescriptor floatInput;
    floatInput.type = "float";
    floatInput.typeClass = portTypeClassFor(kShaderTargetMaterialX, "float");
    PortDescriptor colour4Input;
    colour4Input.type = "color4";
    colour4Input.typeClass = portTypeClassFor(kShaderTargetMaterialX, "color4");

    EXPECT_TRUE(canConnectPorts(mtlx, colour, mtlx, colourInput, nullptr));
    EXPECT_FALSE(canConnectPorts(mtlx, colour, mtlx, floatInput, nullptr));
    EXPECT_FALSE(canConnectPorts(mtlx, colour, mtlx, colour4Input, nullptr));
    EXPECT_FALSE(canConnectPorts(mtlx, colour, cycles, colourInput, nullptr));
}

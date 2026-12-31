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
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXTRANSLATOR_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#ifdef NATRON_MTLXTRANSLATOR_TEST_RESTORE_EMIT
#undef NATRON_MTLXTRANSLATOR_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kTestLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_natron_test_double_float" node="natron_test_double" nodegroup="math">
    <input name="in" type="float" value="0.0" />
    <output name="out" type="float" />
  </nodedef>
  <nodegraph name="NG_natron_test_double_float" nodedef="ND_natron_test_double_float">
    <multiply name="twice" type="float">
      <input name="in1" type="float" interfacename="in" />
      <input name="in2" type="float" value="2.0" />
    </multiply>
    <output name="out" type="float" nodename="twice" />
  </nodegraph>
  <nodedef name="ND_natron_test_opaque_float" node="natron_test_opaque" nodegroup="math">
    <input name="in" type="float" value="0.0" />
    <output name="out" type="float" />
  </nodedef>
  <nodedef name="ND_natron_test_unknown_mix_bsdf" node="natron_test_unknown_mix" nodegroup="pbr">
    <input name="in" type="BSDF" />
    <output name="out" type="BSDF" />
  </nodedef>
  <nodegraph name="NG_natron_test_unknown_mix_bsdf" nodedef="ND_natron_test_unknown_mix_bsdf">
    <mix name="blend" type="BSDF" nodedef="ND_natron_missing_mix_bsdf">
      <input name="fg" type="BSDF" interfacename="in" />
    </mix>
    <output name="out" type="BSDF" nodename="blend" />
  </nodegraph>
</materialx>
)";

// Removes the scratch search path once the process is done with it; the library has read the file
// into memory by then.
struct TestLibraryDir {
    std::filesystem::path path;

    TestLibraryDir()
        : path(std::filesystem::temp_directory_path() / ("natron_mtlx_test_" + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(path);
        std::ofstream(path / "natron_test_defs.mtlx") << kTestLibrary;
    }

    ~TestLibraryDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

const MtlxLibrary&
testLibrary()
{
    static const TestLibraryDir dir;
    static const MtlxLibrary library(std::vector<std::string> { dir.path.string() });
    return library;
}

const char* const kEnvLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_natron_env_triple_float" node="natron_env_triple" nodegroup="math">
    <input name="in" type="float" value="0.0" />
    <output name="out" type="float" />
  </nodedef>
  <nodegraph name="NG_natron_env_triple_float" nodedef="ND_natron_env_triple_float">
    <multiply name="thrice" type="float">
      <input name="in1" type="float" interfacename="in" />
      <input name="in2" type="float" value="3.0" />
    </multiply>
    <output name="out" type="float" nodename="thrice" />
  </nodegraph>
</materialx>
)";

// USD reads the search path variable once per process, so it is set during static initialisation,
// ahead of any test that builds a library.
struct EnvLibraryDir {
    std::filesystem::path path;

    EnvLibraryDir()
        : path(std::filesystem::temp_directory_path() / ("natron_mtlx_env_" + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(path);
        std::ofstream(path / "natron_env_defs.mtlx") << kEnvLibrary;
        // Other tests' static libraries share the variable, in an unspecified order.
        const char* const others = ::getenv("PXR_MTLX_PLUGIN_SEARCH_PATHS");
        const std::string value = (others && *others) ? (path.string() + ":" + others) : path.string();
        ::setenv("PXR_MTLX_PLUGIN_SEARCH_PATHS", value.c_str(), 1);
    }

    ~EnvLibraryDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

const EnvLibraryDir g_envLibraryDir;

const char* const kSurfaceTerminal = "test_surface_terminal";

MtlxNodeMapping
identity(const std::string& nodeDef, bool direct = false)
{
    MtlxNodeMapping mapping;
    mapping.target = nodeDef;
    mapping.direct = direct;
    return mapping;
}

MtlxNetwork
flatFallback()
{
    MtlxNetwork network;
    MtlxNode flat;
    flat.nodeDef = "test_flat";
    flat.parameters["colour"] = MtlxParameter { VtValue(MtlxBackend::fallbackColour()), "color3", std::string() };
    network.nodes["Fallback"] = flat;
    network.terminals[kSurfaceTerminal] = MtlxConnection { "Fallback", "out" };
    return network;
}

// Every nodedef MaterialX implements natively rather than with a nodegraph, mapped to itself, which
// is what a renderer with a full MaterialX code generator would take.
MtlxBackend
nativeBackend(const std::set<std::string>& unmapped = std::set<std::string>())
{
    MtlxBackend backend("natron_test");
    for (const MaterialX::NodeDefPtr& nodeDef : testLibrary().document()->getNodeDefs()) {
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        if (MtlxLibrary::hasImplementation(nodeDef) && !MtlxLibrary::graphImplementation(nodeDef) && unmapped.count(name) == 0) {
            backend.map(name, identity(name));
        }
    }
    backend.setTerminal(MtlxTerminal::Surface, "surface");
    backend.setFallback(flatFallback());
    return backend;
}

HdMaterialNetwork2
surfaceNetwork()
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken("ND_standard_surface_surfaceshader");
    surface.parameters[TfToken("base_color")] = VtValue(GfVec3f(0.8f, 0.2f, 0.1f));
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };
    return network;
}

void
addUpstream(HdMaterialNetwork2& network,
            const std::string& path,
            const std::string& nodeDef,
            const std::string& surfaceInput)
{
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(nodeDef);
    network.nodes[SdfPath(path)] = node;
    network.nodes[SdfPath("/Mat/Surface")].inputConnections[TfToken(surfaceInput)]
        = { HdMaterialConnection2 { SdfPath(path), TfToken("out") } };
}

MtlxTranslation
translate(HdMaterialNetwork2& network, const MtlxBackend& backend)
{
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(backend, testLibrary()).translate(&networkInterface);
}

std::string
describe(const MtlxTranslation& translation)
{
    std::ostringstream out;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        out << static_cast<int>(u.reason) << ' ' << u.node << ' ' << u.nodeDef << ' ' << u.detail << '\n';
    }
    return out.str();
}

bool
hasUntranslatable(const MtlxTranslation& translation,
                  MtlxUntranslatable::Reason reason,
                  const std::string& node,
                  const std::string& nodeDef)
{
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        if (u.reason == reason && u.node == node && u.nodeDef == nodeDef) {
            return true;
        }
    }
    return false;
}

void
expectWellFormed(const MtlxNetwork& network)
{
    const std::regex token("[A-Za-z_][A-Za-z0-9_]*");
    for (const auto& node : network.nodes) {
        EXPECT_TRUE(std::regex_match(node.first, token)) << node.first;
        for (const auto& connection : node.second.connections) {
            EXPECT_EQ(1u, network.nodes.count(connection.second.node))
                << node.first << '.' << connection.first << " -> " << connection.second.node;
        }
    }
    for (const auto& terminal : network.terminals) {
        EXPECT_EQ(1u, network.nodes.count(terminal.second.node)) << terminal.first;
    }
}

} // namespace

TEST(MtlxTranslator, StandardSurfaceInlinesToAtomicNodes)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Checker", "ND_checkerboard_color3", "coat_color");
    network.nodes[SdfPath("/Mat/Checker")].parameters[TfToken("uvtiling")] = VtValue(GfVec2f(8.0f, 8.0f));
    const MtlxBackend backend = nativeBackend();

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ(1u, translation.network.terminals.count("surface"));
    bool baseColour = false;
    bool texcoord = false;
    bool tiling = false;
    for (const auto& node : translation.network.nodes) {
        EXPECT_TRUE(backend.isAtomic(node.second.nodeDef)) << node.first << ' ' << node.second.nodeDef;
        EXPECT_NE("standard_surface", node.second.category) << node.first;
        EXPECT_NE("checkerboard", node.second.category) << node.first;
        texcoord = texcoord || node.second.category == "texcoord";
        for (const auto& parameter : node.second.parameters) {
            const VtValue& value = parameter.second.value;
            baseColour = baseColour || (value.IsHolding<GfVec3f>() && value.UncheckedGet<GfVec3f>() == GfVec3f(0.8f, 0.2f, 0.1f));
            tiling = tiling || (value.IsHolding<GfVec2f>() && value.UncheckedGet<GfVec2f>() == GfVec2f(8.0f, 8.0f));
        }
    }
    EXPECT_TRUE(baseColour);
    EXPECT_TRUE(texcoord);
    EXPECT_TRUE(tiling);
}

TEST(MtlxTranslator, DirectlyMappedSurfaceStaysWhole)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Checker", "ND_checkerboard_color3", "coat_color");
    MtlxBackend backend = nativeBackend();
    backend.map("ND_standard_surface_surfaceshader", identity("ND_standard_surface_surfaceshader", true));

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    ASSERT_EQ(1u, translation.network.nodes.count("Surface"));
    const MtlxNode& surface = translation.network.nodes.at("Surface");
    EXPECT_EQ("ND_standard_surface_surfaceshader", surface.nodeDef);
    EXPECT_EQ("standard_surface", surface.category);
    ASSERT_EQ(1u, surface.parameters.count("base_color"));
    const VtValue& baseColour = surface.parameters.at("base_color").value;
    ASSERT_TRUE(baseColour.IsHolding<GfVec3f>());
    EXPECT_EQ(GfVec3f(0.8f, 0.2f, 0.1f), baseColour.UncheckedGet<GfVec3f>());
    EXPECT_EQ("color3", surface.parameters.at("base_color").type);
    EXPECT_EQ(1u, surface.connections.count("coat_color"));
    ASSERT_EQ(1u, translation.network.terminals.count("surface"));
    EXPECT_EQ("Surface", translation.network.terminals.at("surface").node);
    EXPECT_EQ("out", translation.network.terminals.at("surface").output);
}

TEST(MtlxTranslator, CustomNodeGraphInlines)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Graph/Double", "ND_natron_test_double_float", "specular_roughness");
    network.nodes[SdfPath("/Mat/Graph/Double")].parameters[TfToken("in")] = VtValue(0.4f);
    MtlxBackend backend = nativeBackend();
    backend.map("ND_standard_surface_surfaceshader", identity("ND_standard_surface_surfaceshader", true));

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    ASSERT_EQ(1u, translation.network.nodes.count("Graph_Double_twice"));
    const MtlxNode& twice = translation.network.nodes.at("Graph_Double_twice");
    EXPECT_EQ("multiply", twice.category);
    EXPECT_EQ("ND_multiply_float", twice.nodeDef);
    ASSERT_EQ(1u, twice.parameters.count("in1"));
    ASSERT_TRUE(twice.parameters.at("in1").value.IsHolding<float>());
    EXPECT_EQ(0.4f, twice.parameters.at("in1").value.UncheckedGet<float>());
    ASSERT_EQ(1u, twice.parameters.count("in2"));
    ASSERT_TRUE(twice.parameters.at("in2").value.IsHolding<float>());
    EXPECT_EQ(2.0f, twice.parameters.at("in2").value.UncheckedGet<float>());
    const MtlxNode& surface = translation.network.nodes.at("Surface");
    ASSERT_EQ(1u, surface.connections.count("specular_roughness"));
    EXPECT_EQ("Graph_Double_twice", surface.connections.at("specular_roughness").node);
    EXPECT_EQ("out", surface.connections.at("specular_roughness").output);
    for (const auto& node : translation.network.nodes) {
        EXPECT_NE("natron_test_double", node.second.category) << node.first;
    }
}

TEST(MtlxTranslator, NodeWithoutImplementationIsUntranslatable)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Opaque", "ND_natron_test_opaque_float", "specular_roughness");

    const MtlxTranslation translation = translate(network, nativeBackend());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::NoImplementation, "/Mat/Opaque",
                                  "ND_natron_test_opaque_float"))
        << describe(translation);
}

TEST(MtlxTranslator, UnknownNodeDefIsUntranslatable)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Missing", "ND_natron_missing_float", "specular_roughness");

    const MtlxTranslation translation = translate(network, nativeBackend());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::UnknownNodeDef, "/Mat/Missing",
                                  "ND_natron_missing_float"))
        << describe(translation);
}

TEST(MtlxTranslator, RejectedCategoryIsNotInlined)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Blur", "ND_blur_float", "specular_roughness");
    MtlxBackend backend = nativeBackend();
    backend.map("ND_standard_surface_surfaceshader", identity("ND_standard_surface_surfaceshader", true));
    backend.reject("blur");

    const MtlxTranslation translation = translate(network, backend);

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::Rejected, "/Mat/Blur", "ND_blur_float"))
        << describe(translation);
}

namespace {

// The standard_surface as the test renderer's own shader, under native input names, with one input
// it only approximates.
MtlxBackend
surfaceBackend()
{
    MtlxBackend backend = nativeBackend();
    backend.setTerminal(MtlxTerminal::Surface, kSurfaceTerminal);

    MtlxNodeMapping surface;
    surface.target = "test_surface";
    surface.direct = true;
    surface.inputs["base_color"].name = "diffuse";
    surface.inputs["base"].name = "weight";
    surface.inputs["base"].scale = 0.5f;
    surface.inputs["specular_color"].name = "tint";
    surface.inputs["specular_color"].swizzle = "y1";
    surface.inputs["specular_roughness"].name = "roughness";
    surface.inputs["coat"].drop = true;
    surface.inputs["specular_anisotropy"].approximate = true;
    surface.outputs["out"] = "bsdf";
    surface.constants["model"] = MtlxParameter { VtValue(std::string("test")), "string", std::string() };
    backend.map("ND_standard_surface_surfaceshader", surface);

    MtlxNodeMapping multiply;
    multiply.expand = [](MtlxExpansion& e) {
        const auto in1 = e.source().parameters.find("in1");
        const auto in2 = e.source().parameters.find("in2");
        if (in1 == e.source().parameters.end() || in2 == e.source().parameters.end()) {
            return e.fail("needs constant inputs");
        }
        MtlxNode value;
        value.nodeDef = "test_value";
        value.parameters["value"] = in2->second;
        const std::string valueName = e.addNode("value", value);
        MtlxNode product;
        product.nodeDef = "test_math";
        product.parameters["operation"] = MtlxParameter { VtValue(std::string("multiply")), "string", std::string() };
        product.parameters["a"] = in1->second;
        product.connections["b"] = MtlxConnection { valueName, "out" };
        const std::string productName = e.addNode(std::string(), product);
        e.setOutput("out", MtlxConnection { productName, "result" });
        return true;
    };
    backend.map("ND_multiply_float", multiply);
    return backend;
}

HdMaterialNetwork2
twoNodeNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& surface = network.nodes[SdfPath("/Mat/Surface")];
    surface.parameters[TfToken("base")] = VtValue(1.0f);
    surface.parameters[TfToken("specular_color")] = VtValue(GfVec3f(0.25f, 0.5f, 0.75f));
    addUpstream(network, "/Mat/Mul", "ND_multiply_float", "specular_roughness");
    network.nodes[SdfPath("/Mat/Mul")].parameters[TfToken("in1")] = VtValue(0.5f);
    network.nodes[SdfPath("/Mat/Mul")].parameters[TfToken("in2")] = VtValue(3.0f);
    return network;
}

template <class T>
bool
parameterIs(const MtlxNode& node, const std::string& name, const T& expected)
{
    const auto it = node.parameters.find(name);
    return it != node.parameters.end() && it->second.value.IsHolding<T>() && it->second.value.UncheckedGet<T>() == expected;
}

template <class T>
bool
hydraParameterIs(const HdMaterialNode2& node, const std::string& name, const T& expected)
{
    const auto it = node.parameters.find(TfToken(name));
    return it != node.parameters.end() && it->second.IsHolding<T>() && it->second.UncheckedGet<T>() == expected;
}

} // namespace

TEST(MtlxTranslator, MapsRenamedInputsAndExpandsSubgraph)
{
    HdMaterialNetwork2 network = twoNodeNetwork();
    const MtlxBackend backend = surfaceBackend();

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_TRUE(translation.approximations.empty());

    ASSERT_EQ(1u, translation.network.nodes.count("Surface"));
    const MtlxNode& surface = translation.network.nodes.at("Surface");
    EXPECT_EQ("test_surface", surface.nodeDef);
    EXPECT_TRUE(parameterIs(surface, "diffuse", GfVec3f(0.8f, 0.2f, 0.1f)));
    EXPECT_EQ(0u, surface.parameters.count("base_color"));
    EXPECT_TRUE(parameterIs(surface, "weight", 0.5f));
    EXPECT_TRUE(parameterIs(surface, "tint", GfVec2f(0.5f, 1.0f)));
    EXPECT_EQ("vector2", surface.parameters.at("tint").type);
    EXPECT_EQ(0u, surface.parameters.count("coat"));
    EXPECT_TRUE(parameterIs(surface, "model", std::string("test")));
    EXPECT_EQ(0u, surface.connections.count("specular_roughness"));
    ASSERT_EQ(1u, surface.connections.count("roughness"));
    EXPECT_EQ("Mul", surface.connections.at("roughness").node);
    EXPECT_EQ("result", surface.connections.at("roughness").output);

    ASSERT_EQ(1u, translation.network.nodes.count("Mul"));
    const MtlxNode& product = translation.network.nodes.at("Mul");
    EXPECT_EQ("test_math", product.nodeDef);
    EXPECT_TRUE(parameterIs(product, "a", 0.5f));
    ASSERT_EQ(1u, product.connections.count("b"));
    const std::string valueName = product.connections.at("b").node;
    ASSERT_EQ(1u, translation.network.nodes.count(valueName));
    EXPECT_EQ("test_value", translation.network.nodes.at(valueName).nodeDef);
    EXPECT_TRUE(parameterIs(translation.network.nodes.at(valueName), "value", 3.0f));

    ASSERT_EQ(1u, translation.network.terminals.size());
    ASSERT_EQ(1u, translation.network.terminals.count(kSurfaceTerminal));
    EXPECT_EQ("Surface", translation.network.terminals.at(kSurfaceTerminal).node);
    EXPECT_EQ("bsdf", translation.network.terminals.at(kSurfaceTerminal).output);
}

TEST(MtlxTranslator, WritesMappedNetworkBack)
{
    HdMaterialNetwork2 network = twoNodeNetwork();
    const MtlxBackend backend = surfaceBackend();
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    const MtlxTranslation translation = MtlxTranslator(backend, testLibrary()).translateInPlace(&networkInterface);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(translation.network.nodes.size(), network.nodes.size());
    EXPECT_EQ(0u, network.nodes.count(SdfPath("/Mat/Surface")));
    EXPECT_EQ(0u, network.nodes.count(SdfPath("/Mat/Mul")));
    ASSERT_EQ(1u, network.nodes.count(SdfPath("Surface")));
    const HdMaterialNode2& surface = network.nodes.at(SdfPath("Surface"));
    EXPECT_EQ(TfToken("test_surface"), surface.nodeTypeId);
    EXPECT_TRUE(hydraParameterIs(surface, "diffuse", GfVec3f(0.8f, 0.2f, 0.1f)));
    EXPECT_TRUE(hydraParameterIs(surface, "weight", 0.5f));
    const auto roughness = surface.inputConnections.find(TfToken("roughness"));
    ASSERT_TRUE(roughness != surface.inputConnections.end());
    ASSERT_EQ(1u, roughness->second.size());
    EXPECT_EQ(SdfPath("Mul"), roughness->second.front().upstreamNode);
    EXPECT_EQ(TfToken("result"), roughness->second.front().upstreamOutputName);
    ASSERT_EQ(1u, network.nodes.count(SdfPath("Mul")));
    EXPECT_EQ(TfToken("test_math"), network.nodes.at(SdfPath("Mul")).nodeTypeId);

    ASSERT_EQ(1u, network.terminals.size());
    const auto terminal = network.terminals.find(TfToken(kSurfaceTerminal));
    ASSERT_TRUE(terminal != network.terminals.end());
    EXPECT_EQ(SdfPath("Surface"), terminal->second.upstreamNode);
    EXPECT_EQ(TfToken("bsdf"), terminal->second.upstreamOutputName);
}

TEST(MtlxTranslator, UnmappedNodeWritesFallback)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Mul", "ND_multiply_float", "specular_roughness");
    MtlxBackend backend = nativeBackend(std::set<std::string> { "ND_multiply_float" });
    backend.map("ND_standard_surface_surfaceshader", identity("ND_standard_surface_surfaceshader", true));
    backend.setTerminal(MtlxTerminal::Surface, kSurfaceTerminal);
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    const MtlxTranslation translation = MtlxTranslator(backend, testLibrary()).translateInPlace(&networkInterface);

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(translation.approximations.empty());
    bool named = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        named = named || (u.node == "/Mat/Mul" && u.nodeDef == "ND_multiply_float");
    }
    EXPECT_TRUE(named) << describe(translation);

    ASSERT_EQ(1u, network.nodes.size());
    ASSERT_EQ(1u, network.nodes.count(SdfPath("Fallback")));
    const HdMaterialNode2& flat = network.nodes.at(SdfPath("Fallback"));
    EXPECT_EQ(TfToken("test_flat"), flat.nodeTypeId);
    EXPECT_TRUE(hydraParameterIs(flat, "colour", GfVec3f(1.0f, 0.0f, 1.0f)));
    EXPECT_TRUE(flat.inputConnections.empty());
    ASSERT_EQ(1u, network.terminals.size());
    const auto terminal = network.terminals.find(TfToken(kSurfaceTerminal));
    ASSERT_TRUE(terminal != network.terminals.end());
    EXPECT_EQ(SdfPath("Fallback"), terminal->second.upstreamNode);
}

TEST(MtlxTranslator, ExpansionFailureIsUntranslatable)
{
    HdMaterialNetwork2 network = twoNodeNetwork();
    HdMaterialNode2 bias;
    bias.nodeTypeId = TfToken("ND_constant_float");
    bias.parameters[TfToken("value")] = VtValue(3.0f);
    network.nodes[SdfPath("/Mat/Bias")] = bias;
    HdMaterialNode2& multiply = network.nodes[SdfPath("/Mat/Mul")];
    multiply.parameters.erase(TfToken("in2"));
    multiply.inputConnections[TfToken("in2")] = { HdMaterialConnection2 { SdfPath("/Mat/Bias"), TfToken("out") } };

    const MtlxTranslation translation = translate(network, surfaceBackend());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::NotSupported, "/Mat/Mul", "ND_multiply_float"))
        << describe(translation);
}

TEST(MtlxTranslator, ApproximateParameterAtDefaultRecordsNothing)
{
    HdMaterialNetwork2 network = twoNodeNetwork();
    network.nodes[SdfPath("/Mat/Surface")].parameters[TfToken("specular_anisotropy")] = VtValue(0.0f);

    const MtlxTranslation translation = translate(network, surfaceBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_TRUE(translation.approximations.empty());
}

namespace {

// ND_add_color4 as a node of two native connections (the colour and the alpha) and ND_multiply_color4
// as a node that reads both and leaves as one connection.
MtlxBackend
splitBackend(size_t ports)
{
    MtlxBackend backend = surfaceBackend();

    MtlxNodeMapping add;
    add.expand = [ports](MtlxExpansion& e) {
        MtlxNode pair;
        pair.nodeDef = "test_pair";
        const std::string pairName = e.addNode("pair", pair);
        std::vector<MtlxConnection> outputs = { MtlxConnection { pairName, "colour" }, MtlxConnection { pairName, "alpha" } };
        outputs.resize(ports);
        e.setSplitOutput("out", outputs);
        return true;
    };
    backend.map("ND_add_color4", add);

    MtlxNodeMapping multiply;
    multiply.expand = [](MtlxExpansion& e) {
        const auto colour = e.source().connections.find("in1");
        const auto alpha = e.source().trailing.find("in1");
        if (colour == e.source().connections.end() || alpha == e.source().trailing.end() || alpha->second.size() != 1) {
            return e.fail("needs a colour and an alpha connection");
        }
        MtlxNode scale;
        scale.nodeDef = "test_scale";
        scale.connections["colour"] = colour->second;
        scale.connections["alpha"] = alpha->second.front();
        e.setOutput("out", MtlxConnection { e.addNode(std::string(), scale), "result" });
        return true;
    };
    backend.map("ND_multiply_color4", multiply);
    return backend;
}

HdMaterialNetwork2
splitNetwork(const std::string& reader)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2 add;
    add.nodeTypeId = TfToken("ND_add_color4");
    network.nodes[SdfPath("/Mat/Add")] = add;
    if (reader.empty()) {
        network.nodes[SdfPath("/Mat/Surface")].inputConnections[TfToken("base_color")] = { HdMaterialConnection2 { SdfPath("/Mat/Add"), TfToken("out") } };
        return network;
    }
    addUpstream(network, "/Mat/Reader", reader, "base_color");
    network.nodes[SdfPath("/Mat/Reader")].inputConnections[TfToken("in1")] = { HdMaterialConnection2 { SdfPath("/Mat/Add"), TfToken("out") } };
    return network;
}

} // namespace

TEST(MtlxTranslator, SplitOutputReachesAnExpansionAsTwoConnections)
{
    HdMaterialNetwork2 network = splitNetwork("ND_multiply_color4");
    const MtlxTranslation translation = translate(network, splitBackend(2));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    ASSERT_EQ(1u, translation.network.nodes.count("Reader"));
    const MtlxNode& scale = translation.network.nodes.at("Reader");
    EXPECT_EQ("test_scale", scale.nodeDef);
    ASSERT_EQ(1u, scale.connections.count("colour"));
    ASSERT_EQ(1u, scale.connections.count("alpha"));
    EXPECT_EQ("colour", scale.connections.at("colour").output);
    EXPECT_EQ("alpha", scale.connections.at("alpha").output);
    EXPECT_EQ(scale.connections.at("colour").node, scale.connections.at("alpha").node);
    EXPECT_EQ("test_pair", translation.network.nodes.at(scale.connections.at("colour").node).nodeDef);
    ASSERT_EQ(1u, translation.network.nodes.at("Surface").connections.count("diffuse"));
    EXPECT_EQ("result", translation.network.nodes.at("Surface").connections.at("diffuse").output);
}

TEST(MtlxTranslator, SplitOutputIsUntranslatableAtADirectMapping)
{
    HdMaterialNetwork2 network = splitNetwork(std::string());
    const MtlxTranslation translation = translate(network, splitBackend(2));

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::NotSupported, "/Mat/Surface", "ND_standard_surface_surfaceshader")) << describe(translation);
}

TEST(MtlxTranslator, SplitOutputOfOnePortBehavesAsASingleOutput)
{
    HdMaterialNetwork2 network = splitNetwork(std::string());
    const MtlxTranslation translation = translate(network, splitBackend(1));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    ASSERT_EQ(1u, translation.network.nodes.at("Surface").connections.count("diffuse"));
    EXPECT_EQ("colour", translation.network.nodes.at("Surface").connections.at("diffuse").output);
}

TEST(MtlxTranslator, ExpansionReadingASingleConnectionSeesNoTrailingOutputs)
{
    HdMaterialNetwork2 network = splitNetwork("ND_multiply_color4");
    const MtlxTranslation translation = translate(network, splitBackend(1));

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::NotSupported, "/Mat/Reader", "ND_multiply_color4")) << describe(translation);
}

TEST(MtlxTranslator, ApproximateParameterAwayFromDefaultRecordsOneNote)
{
    HdMaterialNetwork2 network = twoNodeNetwork();
    network.nodes[SdfPath("/Mat/Surface")].parameters[TfToken("specular_anisotropy")] = VtValue(0.6f);

    const MtlxTranslation translation = translate(network, surfaceBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    ASSERT_EQ(1u, translation.approximations.size());
    EXPECT_EQ("/Mat/Surface", translation.approximations.front().node);
    EXPECT_EQ("ND_standard_surface_surfaceshader", translation.approximations.front().nodeDef);
    EXPECT_EQ("specular_anisotropy", translation.approximations.front().input);
}

TEST(MtlxTranslator, DisplacementAndVolumeTerminalsUseTheBackendNames)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2 displacement;
    displacement.nodeTypeId = TfToken("ND_displacement_float");
    displacement.parameters[TfToken("displacement")] = VtValue(0.1f);
    network.nodes[SdfPath("/Mat/Disp")] = displacement;
    HdMaterialNode2 volume;
    volume.nodeTypeId = TfToken("ND_volume");
    network.nodes[SdfPath("/Mat/Vol")] = volume;
    network.terminals[TfToken("displacement")] = HdMaterialConnection2 { SdfPath("/Mat/Disp"), TfToken("out") };
    network.terminals[TfToken("volume")] = HdMaterialConnection2 { SdfPath("/Mat/Vol"), TfToken("out") };
    MtlxBackend backend = nativeBackend();
    backend.setTerminal(MtlxTerminal::Displacement, "test_displacement_terminal");
    backend.setTerminal(MtlxTerminal::Volume, "test_volume_terminal");

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ(3u, translation.network.terminals.size());
    ASSERT_EQ(1u, translation.network.terminals.count("test_displacement_terminal"));
    EXPECT_EQ("ND_displacement_float",
              translation.network.nodes.at(translation.network.terminals.at("test_displacement_terminal").node).nodeDef);
    ASSERT_EQ(1u, translation.network.terminals.count("test_volume_terminal"));
    EXPECT_EQ("ND_volume", translation.network.nodes.at(translation.network.terminals.at("test_volume_terminal").node).nodeDef);
    EXPECT_EQ(1u, translation.network.terminals.count("surface"));
}

TEST(MtlxTranslator, TerminalTheBackendLeavesUnnamedIsUntranslatable)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2 displacement;
    displacement.nodeTypeId = TfToken("ND_displacement_float");
    network.nodes[SdfPath("/Mat/Disp")] = displacement;
    network.terminals[TfToken("displacement")] = HdMaterialConnection2 { SdfPath("/Mat/Disp"), TfToken("out") };

    const MtlxTranslation translation = translate(network, nativeBackend());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::NotSupported, "/Mat/Disp", "ND_displacement_float"))
        << describe(translation);
}

TEST(MtlxTranslator, PrimvarNamesSurviveInlining)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addUpstream(network, "/Mat/Image", "ND_image_color3", "coat_color");
    HdMaterialNode2 texcoord;
    texcoord.nodeTypeId = TfToken("ND_texcoord_vector2");
    texcoord.parameters[TfToken("index")] = VtValue(1);
    network.nodes[SdfPath("/Mat/Uv")] = texcoord;
    network.nodes[SdfPath("/Mat/Image")].inputConnections[TfToken("texcoord")]
        = { HdMaterialConnection2 { SdfPath("/Mat/Uv"), TfToken("out") } };
    addUpstream(network, "/Mat/Prop", "ND_geompropvalue_float", "specular_roughness");
    network.nodes[SdfPath("/Mat/Prop")].parameters[TfToken("geomprop")] = VtValue(std::string("natron_test_set"));

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    bool index = false;
    bool primvar = false;
    for (const auto& node : translation.network.nodes) {
        const auto& parameters = node.second.parameters;
        if (node.second.category == "texcoord" && parameters.count("index") && parameters.at("index").value.IsHolding<int>()) {
            index = index || parameters.at("index").value.UncheckedGet<int>() == 1;
        }
        if (node.second.category == "geompropvalue" && parameters.count("geomprop") && parameters.at("geomprop").value.IsHolding<std::string>()) {
            primvar = primvar || parameters.at("geomprop").value.UncheckedGet<std::string>() == "natron_test_set";
        }
    }
    EXPECT_TRUE(index);
    EXPECT_TRUE(primvar);
}

namespace {

HdMaterialNode2&
closureNode(HdMaterialNetwork2& network,
            const std::string& name,
            const std::string& nodeDef,
            const std::map<std::string, VtValue>& values = std::map<std::string, VtValue>())
{
    HdMaterialNode2& node = network.nodes[SdfPath("/Mat/" + name)];
    node.nodeTypeId = TfToken(nodeDef);
    for (const auto& value : values) {
        node.parameters[TfToken(value.first)] = value.second;
    }
    return node;
}

void
connectInput(HdMaterialNetwork2& network, const std::string& reader, const std::string& input, const std::string& upstream)
{
    network.nodes[SdfPath("/Mat/" + reader)].inputConnections[TfToken(input)]
        = { HdMaterialConnection2 { SdfPath("/Mat/" + upstream), TfToken("out") } };
}

// An ND_surface named Surface on the surface terminal, its bsdf read from the node bsdf.
HdMaterialNetwork2
closureSurface(const std::string& bsdf)
{
    HdMaterialNetwork2 network;
    closureNode(network, "Surface", "ND_surface");
    connectInput(network, "Surface", "bsdf", bsdf);
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };
    return network;
}

std::set<std::string>
nodeNamesOf(const MtlxTranslation& translation)
{
    std::set<std::string> names;
    for (const auto& node : translation.network.nodes) {
        names.insert(node.first);
    }
    return names;
}

// The node a translated node's input reads, empty when the input is not connected.
std::string
upstreamOf(const MtlxTranslation& translation, const std::string& node, const std::string& input)
{
    const auto found = translation.network.nodes.find(node);
    if (found == translation.network.nodes.end()) {
        return std::string();
    }
    const auto connection = found->second.connections.find(input);
    return connection == found->second.connections.end() ? std::string() : connection->second.node;
}

const VtValue kOff = VtValue(0.f);

} // namespace

TEST(MtlxTranslatorDeadClosures, BlenderShapedStackReducesToOneDielectricOverOneDiffuse)
{
    HdMaterialNetwork2 network = closureSurface("CoatLayer");
    closureNode(network, "Emission", "ND_uniform_edf", { { "color", VtValue(GfVec3f(0.f, 0.f, 0.f)) } });
    connectInput(network, "Surface", "edf", "Emission");
    closureNode(network, "CoatLayer", "ND_layer_bsdf");
    closureNode(network, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
    connectInput(network, "CoatLayer", "top", "Coat");
    connectInput(network, "CoatLayer", "base", "SheenLayer");
    closureNode(network, "SheenLayer", "ND_layer_bsdf");
    closureNode(network, "Sheen", "ND_sheen_bsdf", { { "weight", kOff } });
    connectInput(network, "SheenLayer", "top", "Sheen");
    connectInput(network, "SheenLayer", "base", "SpecularLayer");
    closureNode(network, "SpecularLayer", "ND_layer_bsdf");
    closureNode(network, "Specular", "ND_dielectric_bsdf", { { "weight", VtValue(1.f) } });
    connectInput(network, "SpecularLayer", "top", "Specular");
    connectInput(network, "SpecularLayer", "base", "MetalMix");
    closureNode(network, "MetalMix", "ND_mix_bsdf");
    closureNode(network, "Metallic", "ND_constant_float", { { "value", kOff } });
    closureNode(network, "Metal", "ND_conductor_bsdf");
    connectInput(network, "MetalMix", "mix", "Metallic");
    connectInput(network, "MetalMix", "fg", "Metal");
    connectInput(network, "MetalMix", "bg", "TransmissionMix");
    closureNode(network, "TransmissionMix", "ND_mix_bsdf", { { "mix", kOff } });
    closureNode(network, "Transmission", "ND_dielectric_bsdf", { { "scatter_mode", VtValue(std::string("T")) } });
    connectInput(network, "TransmissionMix", "fg", "Transmission");
    connectInput(network, "TransmissionMix", "bg", "SubsurfaceMix");
    closureNode(network, "SubsurfaceMix", "ND_mix_bsdf", { { "mix", kOff } });
    closureNode(network, "Subsurface", "ND_subsurface_bsdf");
    connectInput(network, "SubsurfaceMix", "fg", "Subsurface");
    connectInput(network, "SubsurfaceMix", "bg", "DiffuseScale");
    closureNode(network, "DiffuseScale", "ND_multiply_bsdfF", { { "in2", VtValue(1.f) } });
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf", { { "color", VtValue(GfVec3f(0.8f, 0.8f, 0.8f)) } });
    connectInput(network, "DiffuseScale", "in1", "Diffuse");

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Diffuse", "Specular", "SpecularLayer", "Surface", "geomprop_Nworld", "geomprop_Tworld" }), nodeNamesOf(translation));
    EXPECT_EQ("SpecularLayer", upstreamOf(translation, "Surface", "bsdf"));
    EXPECT_EQ("", upstreamOf(translation, "Surface", "edf"));
    EXPECT_EQ("Specular", upstreamOf(translation, "SpecularLayer", "top"));
    EXPECT_EQ("Diffuse", upstreamOf(translation, "SpecularLayer", "base"));
}

TEST(MtlxTranslatorDeadClosures, TexturedMixAndWeightAreNeverFolded)
{
    HdMaterialNetwork2 network = closureSurface("Mix");
    closureNode(network, "Mask", "ND_geompropvalue_float", { { "geomprop", VtValue(std::string("mask")) } });
    closureNode(network, "Mix", "ND_mix_bsdf");
    connectInput(network, "Mix", "mix", "Mask");
    closureNode(network, "Specular", "ND_dielectric_bsdf");
    connectInput(network, "Specular", "weight", "Mask");
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    connectInput(network, "Mix", "fg", "Specular");
    connectInput(network, "Mix", "bg", "Diffuse");

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ("Mix", upstreamOf(translation, "Surface", "bsdf"));
    EXPECT_EQ("Specular", upstreamOf(translation, "Mix", "fg"));
    EXPECT_EQ("Diffuse", upstreamOf(translation, "Mix", "bg"));
    EXPECT_EQ("Mask", upstreamOf(translation, "Mix", "mix"));
    EXPECT_EQ("Mask", upstreamOf(translation, "Specular", "weight"));
}

TEST(MtlxTranslatorDeadClosures, DeadSideOfATexturedMixIsDisconnected)
{
    HdMaterialNetwork2 network = closureSurface("Mix");
    closureNode(network, "Mask", "ND_geompropvalue_float", { { "geomprop", VtValue(std::string("mask")) } });
    closureNode(network, "Mix", "ND_mix_bsdf");
    connectInput(network, "Mix", "mix", "Mask");
    closureNode(network, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    connectInput(network, "Mix", "fg", "Coat");
    connectInput(network, "Mix", "bg", "Diffuse");

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Diffuse", "Mask", "Mix", "Surface", "geomprop_Nworld" }), nodeNamesOf(translation));
    EXPECT_EQ("", upstreamOf(translation, "Mix", "fg"));
    EXPECT_EQ("Diffuse", upstreamOf(translation, "Mix", "bg"));
}

TEST(MtlxTranslatorDeadClosures, UnsupportedNodesBehindAZeroWeightNoLongerBlockTheMaterial)
{
    const MtlxBackend backend = nativeBackend(std::set<std::string> { "ND_sheen_bsdf", "ND_subsurface_bsdf" });
    const auto network = [](float sheen) {
        HdMaterialNetwork2 built = closureSurface("Layer");
        closureNode(built, "Layer", "ND_layer_bsdf");
        closureNode(built, "Sheen", "ND_sheen_bsdf", { { "weight", VtValue(sheen) } });
        connectInput(built, "Layer", "top", "Sheen");
        connectInput(built, "Layer", "base", "Mix");
        closureNode(built, "Mix", "ND_mix_bsdf", { { "mix", kOff } });
        closureNode(built, "Subsurface", "ND_subsurface_bsdf");
        connectInput(built, "Mix", "fg", "Subsurface");
        connectInput(built, "Mix", "bg", "CoatLayer");
        closureNode(built, "CoatLayer", "ND_layer_bsdf");
        closureNode(built, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
        closureNode(built, "Opaque", "ND_natron_test_opaque_float");
        connectInput(built, "Coat", "roughness", "Opaque");
        connectInput(built, "CoatLayer", "top", "Coat");
        connectInput(built, "CoatLayer", "base", "Diffuse");
        closureNode(built, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
        return built;
    };

    HdMaterialNetwork2 dead = network(0.f);
    const MtlxTranslation translation = translate(dead, backend);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Diffuse", "Surface", "geomprop_Nworld" }), nodeNamesOf(translation));
    EXPECT_EQ("Diffuse", upstreamOf(translation, "Surface", "bsdf"));

    HdMaterialNetwork2 live = network(0.5f);
    const MtlxTranslation blocked = translate(live, backend);
    EXPECT_FALSE(blocked.translated());
    EXPECT_TRUE(blocked.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(blocked, MtlxUntranslatable::Reason::NotSupported, "/Mat/Sheen", "ND_sheen_bsdf"))
        << describe(blocked);
    EXPECT_FALSE(hasUntranslatable(blocked, MtlxUntranslatable::Reason::NotSupported, "/Mat/Subsurface", "ND_subsurface_bsdf"))
        << describe(blocked);
    EXPECT_FALSE(hasUntranslatable(blocked, MtlxUntranslatable::Reason::NoImplementation, "/Mat/Opaque", "ND_natron_test_opaque_float"))
        << describe(blocked);
}

TEST(MtlxTranslatorDeadClosures, CombinerTheBackendLacksStillFolds)
{
    const MtlxBackend backend = nativeBackend(std::set<std::string> { "ND_mix_bsdf", "ND_add_bsdf" });
    HdMaterialNetwork2 network = closureSurface("Mix");
    closureNode(network, "Mix", "ND_mix_bsdf", { { "mix", VtValue(1.f) } });
    closureNode(network, "Specular", "ND_dielectric_bsdf");
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    connectInput(network, "Mix", "fg", "Add");
    connectInput(network, "Mix", "bg", "Diffuse");
    closureNode(network, "Add", "ND_add_bsdf");
    closureNode(network, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
    connectInput(network, "Add", "in1", "Coat");
    connectInput(network, "Add", "in2", "Specular");

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Specular", "Surface", "geomprop_Nworld", "geomprop_Tworld" }), nodeNamesOf(translation));
    EXPECT_EQ("Specular", upstreamOf(translation, "Surface", "bsdf"));
}

TEST(MtlxTranslatorDeadClosures, CombinerWithoutANodeDefIsReportedRatherThanFolded)
{
    HdMaterialNetwork2 network = closureSurface("Graph");
    closureNode(network, "Graph", "ND_natron_test_unknown_mix_bsdf");
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    connectInput(network, "Graph", "in", "Diffuse");

    const MtlxTranslation translation = translate(network, nativeBackend());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::UnknownNodeDef, "/Mat/Graph",
                                  "ND_natron_missing_mix_bsdf"))
        << describe(translation);
}

TEST(MtlxTranslatorDeadClosures, EverythingFoldedAwayLeavesASurfaceWithoutABsdf)
{
    HdMaterialNetwork2 network = closureSurface("Mix");
    closureNode(network, "Mix", "ND_mix_bsdf", { { "mix", VtValue(0.5f) } });
    closureNode(network, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
    closureNode(network, "Black", "ND_multiply_bsdfC", { { "in2", VtValue(GfVec3f(0.f, 0.f, 0.f)) } });
    closureNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    connectInput(network, "Black", "in1", "Diffuse");
    connectInput(network, "Mix", "fg", "Coat");
    connectInput(network, "Mix", "bg", "Black");

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Surface" }), nodeNamesOf(translation));
    EXPECT_EQ("", upstreamOf(translation, "Surface", "bsdf"));
}

TEST(MtlxTranslatorDeadClosures, ClosureOnATerminalStaysWhenItAddsNothing)
{
    HdMaterialNetwork2 network;
    closureNode(network, "Mix", "ND_mix_bsdf", { { "mix", VtValue(0.5f) } });
    closureNode(network, "Coat", "ND_dielectric_bsdf", { { "weight", kOff } });
    connectInput(network, "Mix", "fg", "Coat");
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Mix"), TfToken("out") };

    const MtlxTranslation translation = translate(network, nativeBackend());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ((std::set<std::string> { "Mix" }), nodeNamesOf(translation));
    ASSERT_EQ(1u, translation.network.terminals.count("surface"));
    EXPECT_EQ("Mix", translation.network.terminals.at("surface").node);
}

TEST(MtlxLibrary, LoadsLibrariesFromPluginSearchPathsEnvironment)
{
    const MtlxLibrary library(std::vector<std::string> {});

    const MaterialX::NodeDefPtr nodeDef = library.nodeDef("ND_natron_env_triple_float");
    ASSERT_TRUE(nodeDef != nullptr);
    EXPECT_TRUE(MtlxLibrary::graphImplementation(nodeDef) != nullptr);
}

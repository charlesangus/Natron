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

#include <filesystem>
#include <fstream>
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

class SetBackend : public MtlxBackend {
public:
    std::set<std::string> atomic;
    std::set<std::string> direct;
    std::set<std::string> rejected;

    bool isAtomic(const std::string& nodeDef) const override
    {
        return atomic.count(nodeDef) != 0;
    }

    bool mapsDirectly(const std::string& nodeDef) const override
    {
        return direct.count(nodeDef) != 0;
    }

    bool rejectsCategory(const std::string& category) const override
    {
        return rejected.count(category) != 0;
    }
};

// Every nodedef MaterialX implements natively rather than with a nodegraph, which is what a
// renderer with a full MaterialX code generator would take.
SetBackend
nativeBackend()
{
    SetBackend backend;
    for (const MaterialX::NodeDefPtr& nodeDef : testLibrary().document()->getNodeDefs()) {
        if (MtlxLibrary::hasImplementation(nodeDef) && !MtlxLibrary::graphImplementation(nodeDef)) {
            backend.atomic.insert(nodeDef->getQualifiedName(nodeDef->getName()));
        }
    }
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
    const SetBackend backend = nativeBackend();

    const MtlxTranslation translation = translate(network, backend);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    expectWellFormed(translation.network);
    EXPECT_EQ(1u, translation.network.terminals.count("surface"));
    bool baseColour = false;
    bool texcoord = false;
    bool tiling = false;
    for (const auto& node : translation.network.nodes) {
        EXPECT_EQ(1u, backend.atomic.count(node.second.nodeDef)) << node.first << ' ' << node.second.nodeDef;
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
    SetBackend backend = nativeBackend();
    backend.direct.insert("ND_standard_surface_surfaceshader");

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
    SetBackend backend = nativeBackend();
    backend.direct.insert("ND_standard_surface_surfaceshader");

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
    SetBackend backend = nativeBackend();
    backend.atomic.erase("ND_blur_float");
    backend.direct.insert("ND_standard_surface_surfaceshader");
    backend.rejected.insert("blur");

    const MtlxTranslation translation = translate(network, backend);

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(translation.network.nodes.empty());
    EXPECT_TRUE(hasUntranslatable(translation, MtlxUntranslatable::Reason::Rejected, "/Mat/Blur", "ND_blur_float"))
        << describe(translation);
}

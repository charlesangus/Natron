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
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/XmlIo.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxDocumentBuilder.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXDOCUMENTBUILDER_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <pxr/usd/sdf/assetPath.h>
#ifdef NATRON_MTLXDOCUMENTBUILDER_TEST_RESTORE_EMIT
#undef NATRON_MTLXDOCUMENTBUILDER_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace mx = MaterialX;

namespace {

const char* const kBuilderLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_natron_builder_double_float" node="natron_builder_double" nodegroup="math">
    <input name="in" type="float" value="0.0" />
    <output name="out" type="float" />
  </nodedef>
  <nodegraph name="NG_natron_builder_double_float" nodedef="ND_natron_builder_double_float">
    <multiply name="twice" type="float">
      <input name="in1" type="float" interfacename="in" />
      <input name="in2" type="float" value="2.0" />
    </multiply>
    <output name="out" type="float" nodename="twice" />
  </nodegraph>
</materialx>
)";

struct BuilderLibraryDir {
    std::filesystem::path path;

    BuilderLibraryDir()
        : path(std::filesystem::temp_directory_path() / ("natron_mtlx_builder_" + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(path);
        std::ofstream(path / "natron_builder_defs.mtlx") << kBuilderLibrary;
    }

    ~BuilderLibraryDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

const MtlxLibrary&
builderLibrary()
{
    static const BuilderLibraryDir dir;
    static const MtlxLibrary library(std::vector<std::string> { dir.path.string() });
    return library;
}

HdMaterialNetwork2
surfaceNetwork()
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken("ND_standard_surface_surfaceshader");
    surface.parameters[TfToken("base_color")] = VtValue(GfVec3f(0.8f, 0.2f, 0.1f));
    surface.parameters[TfToken("specular_roughness")] = VtValue(0.123456789f);
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };
    return network;
}

HdMaterialNode2&
addNode(HdMaterialNetwork2& network,
        const std::string& path,
        const std::string& nodeDef)
{
    HdMaterialNode2& node = network.nodes[SdfPath(path)];
    node.nodeTypeId = TfToken(nodeDef);
    return node;
}

void
connect(HdMaterialNetwork2& network,
        const std::string& from,
        const std::string& output,
        const std::string& to,
        const std::string& input)
{
    network.nodes[SdfPath(to)].inputConnections[TfToken(input)].push_back(HdMaterialConnection2 { SdfPath(from), TfToken(output) });
}

HdMaterialNetwork2
typedParametersNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& surface = network.nodes[SdfPath("/Mat/Surface")];
    surface.parameters[TfToken("base")] = VtValue(1.0f);
    surface.parameters[TfToken("typeName:base")] = VtValue(TfToken("float"));
    surface.parameters[TfToken("thin_walled")] = VtValue(true);
    surface.parameters[TfToken("specular_color")] = VtValue(GfVec3f(0.25f, 0.5f, 0.75f));
    surface.parameters[TfToken("colorSpace:specular_color")] = VtValue(TfToken("lin_rec709"));
    return network;
}

HdMaterialNetwork2
twoNodeNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Mul", "ND_multiply_float");
    network.nodes[SdfPath("/Mat/Mul")].parameters[TfToken("in1")] = VtValue(0.5f);
    network.nodes[SdfPath("/Mat/Mul")].parameters[TfToken("in2")] = VtValue(3.0f);
    connect(network, "/Mat/Mul", "out", "/Mat/Surface", "specular_roughness");
    return network;
}

HdMaterialNetwork2
texturedNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& image = addNode(network, "/Mat/Image", "ND_image_color3");
    image.parameters[TfToken("file")] = VtValue(SdfAssetPath("tex/grid.exr"));
    image.parameters[TfToken("colorSpace:file")] = VtValue(TfToken("srgb_texture"));
    image.parameters[TfToken("uaddressmode")] = VtValue(std::string("periodic"));
    HdMaterialNode2& multiply = addNode(network, "/Mat/Multiply", "ND_multiply_color3");
    multiply.parameters[TfToken("in2")] = VtValue(GfVec3f(0.5f, 0.25f, 0.75f));
    connect(network, "/Mat/Image", "out", "/Mat/Multiply", "in1");
    connect(network, "/Mat/Multiply", "out", "/Mat/Surface", "base_color");
    return network;
}

HdMaterialNetwork2
geomPropNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Image", "ND_image_color3");
    HdMaterialNode2& texcoord = addNode(network, "/Mat/Uv", "ND_texcoord_vector2");
    texcoord.parameters[TfToken("index")] = VtValue(1);
    connect(network, "/Mat/Uv", "out", "/Mat/Image", "texcoord");
    connect(network, "/Mat/Image", "out", "/Mat/Surface", "coat_color");
    HdMaterialNode2& prop = addNode(network, "/Mat/Prop", "ND_geompropvalue_float");
    prop.parameters[TfToken("geomprop")] = VtValue(std::string("natron_test_set"));
    connect(network, "/Mat/Prop", "out", "/Mat/Surface", "specular_roughness");
    HdMaterialNode2& normal = addNode(network, "/Mat/Normal", "ND_normal_vector3");
    normal.parameters[TfToken("space")] = VtValue(std::string("world"));
    connect(network, "/Mat/Normal", "out", "/Mat/Surface", "normal");
    addNode(network, "/Mat/Tangent", "ND_tangent_vector3");
    connect(network, "/Mat/Tangent", "out", "/Mat/Surface", "tangent");
    return network;
}

HdMaterialNetwork2
multiOutputNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Noise", "ND_noise3d_vector3");
    addNode(network, "/Mat/Split", "ND_separate3_vector3");
    connect(network, "/Mat/Noise", "out", "/Mat/Split", "in");
    connect(network, "/Mat/Split", "outx", "/Mat/Surface", "specular_roughness");
    connect(network, "/Mat/Split", "outz", "/Mat/Surface", "coat_roughness");
    return network;
}

HdMaterialNetwork2
terminalMultiOutputNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Split", "ND_separate3_color3");
    network.nodes[SdfPath("/Mat/Split")].parameters[TfToken("in")] = VtValue(GfVec3f(0.1f, 0.2f, 0.3f));
    connect(network, "/Mat/Split", "outr", "/Mat/Surface", "base");
    connect(network, "/Mat/Split", "outb", "/Mat/Surface", "metalness");
    return network;
}

HdMaterialNetwork2
customNodeGraphNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Graph/Double", "ND_natron_builder_double_float").parameters[TfToken("in")] = VtValue(0.4f);
    connect(network, "/Mat/Graph/Double", "out", "/Mat/Surface", "specular_roughness");
    return network;
}

HdMaterialNetwork2
unknownNodeDefNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Missing", "ND_natron_missing_float");
    connect(network, "/Mat/Missing", "out", "/Mat/Surface", "specular_roughness");
    return network;
}

HdMaterialNetwork2
displacementNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "/Mat/Disp", "ND_displacement_float").parameters[TfToken("scale")] = VtValue(0.5f);
    addNode(network, "/Mat/Height", "ND_constant_float").parameters[TfToken("value")] = VtValue(0.1f);
    connect(network, "/Mat/Height", "out", "/Mat/Disp", "displacement");
    network.terminals[TfToken("displacement")] = HdMaterialConnection2 { SdfPath("/Mat/Disp"), TfToken("out") };
    return network;
}

HdMaterialNetwork2
matrixAndVectorNetwork()
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& transform = addNode(network, "/Mat/Xform", "ND_transformmatrix_vector3M3");
    transform.parameters[TfToken("in")] = VtValue(GfVec3f(1.f, 2.f, 3.f));
    transform.parameters[TfToken("mat")] = VtValue(GfMatrix3d(1., 0.5, 0., 0., 1., 0.25, 0.125, 0., 1.));
    connect(network, "/Mat/Xform", "out", "/Mat/Surface", "normal");
    HdMaterialNode2& place = addNode(network, "/Mat/Place", "ND_place2d_vector2");
    place.parameters[TfToken("offset")] = VtValue(GfVec2f(0.1f, 0.2f));
    HdMaterialNode2& image = addNode(network, "/Mat/Image", "ND_image_color4");
    image.parameters[TfToken("default")] = VtValue(GfVec4f(0.f, 0.25f, 0.5f, 1.f));
    connect(network, "/Mat/Place", "out", "/Mat/Image", "texcoord");
    addNode(network, "/Mat/Rgb", "ND_convert_color4_color3");
    connect(network, "/Mat/Image", "out", "/Mat/Rgb", "in");
    connect(network, "/Mat/Rgb", "out", "/Mat/Surface", "subsurface_color");
    return network;
}

HdMaterialNetwork2
withVersion(HdMaterialNetwork2 network,
            const std::string& version)
{
    network.config["mtlx:version"] = VtValue(version);
    return network;
}

HdMaterialNetwork2
swizzleNetwork()
{
    HdMaterialNetwork2 network = withVersion(surfaceNetwork(), "1.38");
    HdMaterialNode2& swizzle = addNode(network, "/Mat/Swizzle", "ND_swizzle_color3_float");
    swizzle.parameters[TfToken("in")] = VtValue(GfVec3f(0.1f, 0.2f, 0.3f));
    swizzle.parameters[TfToken("channels")] = VtValue(std::string("g"));
    connect(network, "/Mat/Swizzle", "out", "/Mat/Surface", "specular_roughness");
    addNode(network, "/Mat/NormalMap", "ND_normalmap");
    connect(network, "/Mat/NormalMap", "out", "/Mat/Surface", "normal");
    return network;
}

struct NamedNetwork {
    const char* name;
    HdMaterialNetwork2 network;
};

// hdMtlx writes both the value and the connection of a connected input, which never validates, so
// the shapes that should validate drop the authored value of every connected input.
HdMaterialNetwork2
withoutValuesOnConnectedInputs(HdMaterialNetwork2 network)
{
    for (auto& node : network.nodes) {
        for (const auto& connection : node.second.inputConnections) {
            node.second.parameters.erase(connection.first);
        }
    }
    return network;
}

std::vector<NamedNetwork>
networks()
{
    std::vector<NamedNetwork> valid = {
        { "surface", surfaceNetwork() },
        { "typed_parameters", typedParametersNetwork() },
        { "two_node", twoNodeNetwork() },
        { "textured_nodegraph", texturedNetwork() },
        { "geomprop", geomPropNetwork() },
        { "multi_output", multiOutputNetwork() },
        { "multi_output_with_value", terminalMultiOutputNetwork() },
        { "custom_nodegraph", customNodeGraphNetwork() },
        { "unknown_nodedef", unknownNodeDefNetwork() },
        { "displacement", displacementNetwork() },
        { "matrix_and_vector", matrixAndVectorNetwork() },
        { "version_1_39", withVersion(texturedNetwork(), "1.39") },
        { "version_1_38_upgrades", swizzleNetwork() },
        { "version_1_37_imports", withVersion(geomPropNetwork(), "1.37") }
    };
    for (NamedNetwork& named : valid) {
        named.network = withoutValuesOnConnectedInputs(named.network);
    }
    valid.push_back({ "connected_input_with_value", texturedNetwork() });
    return valid;
}

// The library elements of hdMtlx's document are imported copies, each marked with the file it
// came from; the rest is what the network authored.
std::string
authoredXml(const mx::DocumentPtr& document)
{
    mx::XmlWriteOptions options;
    options.elementPredicate = [](mx::ConstElementPtr element) {
        return !element->hasSourceUri();
    };
    return mx::writeToXmlString(document, &options);
}

std::string
wholeXml(const mx::DocumentPtr& document)
{
    return mx::writeToXmlString(document);
}

TfToken
shaderOf(HdMaterialNetworkInterface& network,
         const TfToken& terminal)
{
    const HdMaterialNetworkInterface::InputConnectionResult connection = network.GetTerminalConnection(terminal);
    return connection.first ? connection.second.upstreamNodeName : TfToken();
}

} // anon namespace

TEST(MtlxDocumentBuilder, MatchesHdMtlxForEveryNetworkShape)
{
    const MtlxLibrary& library = builderLibrary();
    const std::size_t libraryChildren = library.document()->getChildren().size();
    const std::string libraryXml = wholeXml(library.document());
    for (NamedNetwork& named : networks()) {
        for (const auto& terminal : named.network.terminals) {
            SCOPED_TRACE(std::string(named.name) + " " + terminal.first.GetString());
            HdMaterialNetwork2 hdMtlxCopy = named.network;
            HdMaterialNetwork2Interface hdMtlxNetwork(SdfPath("/Mat"), &hdMtlxCopy);
            const TfToken hdMtlxShader = shaderOf(hdMtlxNetwork, terminal.first);
            ASSERT_FALSE(hdMtlxShader.IsEmpty());
            const mx::DocumentPtr expected = HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface(
                &hdMtlxNetwork, hdMtlxShader, hdMtlxNetwork.GetNodeInputConnectionNames(hdMtlxShader), library.document());
            ASSERT_TRUE(expected != nullptr);

            HdMaterialNetwork2 portCopy = named.network;
            HdMaterialNetwork2Interface portNetwork(SdfPath("/Mat"), &portCopy);
            const TfToken portShader = shaderOf(portNetwork, terminal.first);
            const mx::DocumentPtr built
                = mtlxBuildTerminalDocument(&portNetwork, portShader, portNetwork.GetNodeInputConnectionNames(portShader), library);
            ASSERT_TRUE(built != nullptr);

            const std::string expectedXml = authoredXml(expected);
            EXPECT_EQ(expectedXml, authoredXml(built));
            if (built->hasDataLibrary()) {
                EXPECT_TRUE(built->getDataLibrary() == library.document());
                EXPECT_EQ(expectedXml, wholeXml(built));
            }
            EXPECT_EQ(expected->getVersionString(), built->getVersionString());
            std::string expectedMessage;
            std::string builtMessage;
            EXPECT_EQ(expected->validate(&expectedMessage), built->validate(&builtMessage)) << builtMessage;
            EXPECT_EQ(expectedMessage, builtMessage);
        }
    }
    EXPECT_EQ(libraryChildren, library.document()->getChildren().size());
    EXPECT_EQ(libraryXml, wholeXml(library.document()));
}

TEST(MtlxDocumentBuilder, SharesTheLibraryFromVersion138)
{
    const MtlxLibrary& library = builderLibrary();
    for (const char* version : { "1.38", "1.39" }) {
        SCOPED_TRACE(version);
        HdMaterialNetwork2 network = withVersion(texturedNetwork(), version);
        // hdMtlx writes both the value and the connection of a connected input, which never validates.
        network.nodes[SdfPath("/Mat/Surface")].parameters.erase(TfToken("base_color"));

        HdMaterialNetwork2 hdMtlxCopy = network;
        HdMaterialNetwork2Interface hdMtlxNetwork(SdfPath("/Mat"), &hdMtlxCopy);
        const TfToken hdMtlxShader = shaderOf(hdMtlxNetwork, TfToken("surface"));
        const mx::DocumentPtr expected = HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface(
            &hdMtlxNetwork, hdMtlxShader, hdMtlxNetwork.GetNodeInputConnectionNames(hdMtlxShader), library.document());
        ASSERT_TRUE(expected != nullptr);
        EXPECT_TRUE(expected->validate());

        HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
        const TfToken shader = shaderOf(networkInterface, TfToken("surface"));
        const mx::DocumentPtr built
            = mtlxBuildTerminalDocument(&networkInterface, shader, networkInterface.GetNodeInputConnectionNames(shader), library);
        ASSERT_TRUE(built != nullptr);
        EXPECT_TRUE(built->getDataLibrary() == library.document());
        for (const mx::ElementPtr& child : built->getChildren()) {
            EXPECT_FALSE(child->hasSourceUri()) << child->getName();
        }
        EXPECT_TRUE(built->validate());
    }
}

TEST(MtlxDocumentBuilder, NullNetworkGivesNoDocument)
{
    EXPECT_TRUE(mtlxBuildTerminalDocument(nullptr, TfToken("/Mat/Surface"), TfTokenVector(), builderLibrary()) == nullptr);
}

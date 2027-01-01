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

#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXMOONRAYBACKEND_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix3f.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_MTLXMOONRAYBACKEND_TEST_RESTORE_EMIT
#undef NATRON_MTLXMOONRAYBACKEND_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {
// What the installed MoonRay shaders would contribute, without needing MoonRay: the nodes the
// networks below read, and the geometric nodes the surfaces' default inputs connect to.
const std::set<std::string>&
shaderClasses()
{
    static const std::set<std::string> classes = {
        "ND_extract_vector3", "ND_extract_vector2", "ND_extract_color3", "ND_constant_float", "ND_noise3d_float",
        "ND_noise3d_vector3", "ND_normalmap_float", "ND_normalmap_vector2", "ND_position_vector3", "ND_normal_vector3",
        "ND_tangent_vector3", "ND_bitangent_vector3", "ND_texcoord_vector2", "ND_geompropvalue_float",
        "ND_multiply_vector2", "ND_atan2_float", "ND_switch_float", "ND_inside_float", "ND_outside_float",
        "ND_worleynoise2d_float", "ND_rotate2d_vector2", "ND_multiply_float", "ND_ramptb_float", "ND_cloverleaf_float",
        "ND_place2d_vector2", "ND_divide_vector2", "ND_image_color3", "ND_tiledimage_color3"
    };
    return classes;
}

const char* const kSurface = "/Mat/Surface";

HdMaterialNetwork2
surfaceNetwork(const std::string& nodeDef = "ND_standard_surface_surfaceshader")
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken(nodeDef);
    network.nodes[SdfPath(kSurface)] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath(kSurface), TfToken("out") };
    return network;
}

HdMaterialNode2&
addNode(HdMaterialNetwork2& network,
        const std::string& name,
        const std::string& nodeDef)
{
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(nodeDef);
    return network.nodes[SdfPath("/Mat/" + name)] = node;
}

void
connect(HdMaterialNetwork2& network,
        const std::string& from,
        const std::string& output,
        const std::string& to,
        const std::string& input)
{
    const std::string target = to == "Surface" ? std::string(kSurface) : "/Mat/" + to;
    network.nodes[SdfPath(target)].inputConnections[TfToken(input)] = { HdMaterialConnection2 { SdfPath("/Mat/" + from), TfToken(output) } };
}

MtlxTranslation
translate(HdMaterialNetwork2& network)
{
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(*mtlxMoonRayBackend(shaderClasses()), MtlxLibrary::standard()).translate(&networkInterface);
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

int
countNodes(const MtlxTranslation& translation,
           const std::string& nodeDef)
{
    int count = 0;
    for (const auto& node : translation.network.nodes) {
        count += node.second.nodeDef == nodeDef ? 1 : 0;
    }
    return count;
}

const MtlxNode*
materialOf(const MtlxTranslation& translation)
{
    const auto terminal = translation.network.terminals.find("surface");
    if (terminal == translation.network.terminals.end()) {
        return nullptr;
    }
    const auto node = translation.network.nodes.find(terminal->second.node);
    return node == translation.network.nodes.end() ? nullptr : &node->second;
}

// The native node an attribute of the material is connected to, or null.
const MtlxNode*
upstreamOf(const MtlxTranslation& translation,
           const MtlxNode& node,
           const std::string& attribute)
{
    const auto connection = node.connections.find(attribute);
    if (connection == node.connections.end()) {
        return nullptr;
    }
    const auto upstream = translation.network.nodes.find(connection->second.node);
    return upstream == translation.network.nodes.end() ? nullptr : &upstream->second;
}

int
indexOf(const MtlxNode& extract)
{
    const auto index = extract.parameters.find("index");
    if (index == extract.parameters.end() || !index->second.value.IsHolding<int>()) {
        return -1;
    }
    return index->second.value.UncheckedGet<int>();
}

// The value the translated node of nodeDef holds on its file input, empty when there is no such node
// or input.
VtValue
fileOf(const MtlxTranslation& translation,
       const std::string& nodeDef)
{
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef != nodeDef) {
            continue;
        }
        const auto file = node.second.parameters.find("file");
        return file == node.second.parameters.end() ? VtValue() : file->second.value;
    }
    return VtValue();
}

VtValue
translatedFile(const std::string& nodeDef,
               const VtValue& authored)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Tex", nodeDef).parameters[TfToken("file")] = authored;
    connect(network, "Tex", "out", "Surface", "base_color");
    const MtlxTranslation translation = translate(network);
    EXPECT_TRUE(translation.translated()) << describe(translation);
    return fileOf(translation, nodeDef);
}

bool
hasDetail(const MtlxTranslation& translation,
          const std::string& detail)
{
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        if (u.detail == detail) {
            return true;
        }
    }
    return false;
}
} // anon namespace

TEST(MtlxMoonRayBackend, SeparateBecomesOneExtractPerUsedOutput)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Split", "ND_separate3_vector3");
    connect(network, "Noise", "out", "Split", "in");
    connect(network, "Split", "outx", "Surface", "specular_roughness");
    connect(network, "Split", "outz", "Surface", "coat_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(2, countNodes(translation, "ND_extract_vector3"));
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* roughness = upstreamOf(translation, *material, "roughness");
    const MtlxNode* coatRoughness = upstreamOf(translation, *material, "clearcoat_roughness");
    ASSERT_NE(nullptr, roughness);
    ASSERT_NE(nullptr, coatRoughness);
    EXPECT_EQ("ND_extract_vector3", roughness->nodeDef);
    EXPECT_EQ("ND_extract_vector3", coatRoughness->nodeDef);
    EXPECT_EQ(0, indexOf(*roughness));
    EXPECT_EQ(2, indexOf(*coatRoughness));
    for (const MtlxNode* extract : { roughness, coatRoughness }) {
        const MtlxNode* source = upstreamOf(translation, *extract, "in");
        ASSERT_NE(nullptr, source);
        EXPECT_EQ("ND_noise3d_vector3", source->nodeDef);
    }
    EXPECT_EQ(0, countNodes(translation, "ND_separate3_vector3"));
}

TEST(MtlxMoonRayBackend, DotChainDisappears)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Noise", "ND_noise3d_float");
    addNode(network, "DotA", "ND_dot_float");
    addNode(network, "DotB", "ND_dot_float");
    connect(network, "Noise", "out", "DotA", "in");
    connect(network, "DotA", "out", "DotB", "in");
    connect(network, "DotB", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    for (const auto& node : translation.network.nodes) {
        EXPECT_NE("dot", node.second.category) << node.first;
    }
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* roughness = upstreamOf(translation, *material, "roughness");
    ASSERT_NE(nullptr, roughness);
    EXPECT_EQ("ND_noise3d_float", roughness->nodeDef);
}

TEST(MtlxMoonRayBackend, DotHoldingAValueBecomesAConstant)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Held", "ND_dot_float").parameters[TfToken("in")] = VtValue(0.25f);
    connect(network, "Held", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* roughness = upstreamOf(translation, *material, "roughness");
    ASSERT_NE(nullptr, roughness);
    EXPECT_EQ("ND_constant_float", roughness->nodeDef);
    ASSERT_EQ(1u, roughness->parameters.count("value"));
    EXPECT_EQ(0.25f, roughness->parameters.at("value").value.Get<float>());
}

TEST(MtlxMoonRayBackend, BlurIsRejected)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Soften", "ND_blur_float");
    connect(network, "Soften", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    EXPECT_FALSE(translation.translated());
    bool rejected = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        rejected = rejected || (u.reason == MtlxUntranslatable::Reason::Rejected && u.nodeDef == "ND_blur_float");
    }
    EXPECT_TRUE(rejected) << describe(translation);
}

TEST(MtlxMoonRayBackend, UniformStringBindingIsUnsupported)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Prop", "ND_geompropvalue_float");
    addNode(network, "Name", "ND_constant_string").parameters[TfToken("value")] = VtValue(std::string("wear"));
    connect(network, "Name", "out", "Prop", "geomprop");
    connect(network, "Prop", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, kMtlxMoonRayNoStringBinding)) << describe(translation);
}

TEST(MtlxMoonRayBackend, AnImageFileAssetBecomesItsResolvedPath)
{
    for (const char* nodeDef : { "ND_image_color3", "ND_tiledimage_color3" }) {
        const VtValue file = translatedFile(nodeDef, VtValue(SdfAssetPath("tex/grid.exr", "/show/tex/grid.exr")));
        ASSERT_TRUE(file.IsHolding<std::string>()) << nodeDef << " holds " << file.GetTypeName();
        EXPECT_EQ(std::string("/show/tex/grid.exr"), file.UncheckedGet<std::string>()) << nodeDef;
    }
}

TEST(MtlxMoonRayBackend, AnUnresolvedImageFileAssetKeepsItsAuthoredPath)
{
    const std::string uri = "natron://Read1/rgba/0";
    const VtValue file = translatedFile("ND_image_color3", VtValue(SdfAssetPath(uri)));
    ASSERT_TRUE(file.IsHolding<std::string>()) << file.GetTypeName();
    EXPECT_EQ(uri, file.UncheckedGet<std::string>());
}

TEST(MtlxMoonRayBackend, AStringImageFileIsUnchanged)
{
    const VtValue file = translatedFile("ND_image_color3", VtValue(std::string("/show/tex/grid.exr")));
    ASSERT_TRUE(file.IsHolding<std::string>()) << file.GetTypeName();
    EXPECT_EQ(std::string("/show/tex/grid.exr"), file.UncheckedGet<std::string>());
}

TEST(MtlxMoonRayBackend, OnlyFilenameInputsAreMarked)
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(shaderClasses());
    const MtlxNodeMapping* image = backend->mapping("ND_image_color3");
    ASSERT_TRUE(image != nullptr);
    ASSERT_EQ(1u, image->inputs.size());
    EXPECT_EQ(std::string("file"), image->inputs.begin()->first);
    EXPECT_TRUE(image->inputs.begin()->second.assetAsString);
    const MtlxNodeMapping* multiply = backend->mapping("ND_multiply_float");
    ASSERT_TRUE(multiply != nullptr);
    EXPECT_TRUE(multiply->inputs.empty());
}

TEST(MtlxMoonRayBackend, NormalMapFeedsTheMaterialsNormalMap)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    EXPECT_EQ("RgbToNormalMap", converter->nodeDef);
    // MoonRay reads an RgbToNormalMap's colour as a render-space normal, so the tangent-space
    // colour reaches it decoded by MoonRay's normalmap, whose default bitangent is dPds x N: the
    // negative green scale turns it into MaterialX's N x dPds.
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), decoder->parameters.at("scale").value.Get<GfVec2f>());
    EXPECT_EQ(0u, decoder->connections.count("normal"));
    EXPECT_EQ(0u, decoder->connections.count("tangent"));
    EXPECT_EQ(0u, decoder->connections.count("bitangent"));
    const MtlxNode* colour = upstreamOf(translation, *decoder, "in");
    ASSERT_NE(nullptr, colour);
    EXPECT_EQ("ND_noise3d_vector3", colour->nodeDef);
    EXPECT_EQ(0, countNodes(translation, "ND_normalmap_float"));
    EXPECT_EQ(1, countNodes(translation, "ND_normalmap_vector2"));
    for (const MtlxApproximation& approximation : translation.approximations) {
        EXPECT_NE("normal", approximation.input);
    }
}

TEST(MtlxMoonRayBackend, OpenPbrGeometryNormalMapFeedsTheMaterialsNormalMap)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_open_pbr_surface_surfaceshader");
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "geometry_normal");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    EXPECT_EQ("RgbToNormalMap", converter->nodeDef);
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    const MtlxNode* colour = upstreamOf(translation, *decoder, "in");
    ASSERT_NE(nullptr, colour);
    EXPECT_EQ("ND_noise3d_vector3", colour->nodeDef);
    EXPECT_EQ(0, countNodes(translation, "ND_normalmap_float"));
    EXPECT_EQ(1, countNodes(translation, "ND_normalmap_vector2"));
    EXPECT_EQ(nullptr, upstreamOf(translation, *material, "independent_clearcoat_normal"));
    for (const MtlxApproximation& approximation : translation.approximations) {
        EXPECT_NE("geometry_normal", approximation.input);
    }
}

TEST(MtlxMoonRayBackend, OpenPbrCoatNormalMapFeedsTheIndependentClearcoatNormal)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_open_pbr_surface_surfaceshader");
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "geometry_coat_normal");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    EXPECT_EQ(nullptr, upstreamOf(translation, *material, "input_normal"));
    const MtlxNode* converter = upstreamOf(translation, *material, "independent_clearcoat_normal");
    ASSERT_NE(nullptr, converter);
    EXPECT_EQ("RgbToNormalMap", converter->nodeDef);
    ASSERT_EQ(1u, material->parameters.count("use_independent_clearcoat_normal"));
    EXPECT_TRUE(material->parameters.at("use_independent_clearcoat_normal").value.Get<bool>());
    for (const MtlxApproximation& approximation : translation.approximations) {
        EXPECT_NE("geometry_coat_normal", approximation.input);
    }
}

TEST(MtlxMoonRayBackend, ScaledNormalMapIsNotedAsApproximate)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Bumps", "ND_normalmap_float").parameters[TfToken("scale")] = VtValue(0.5f);
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || approximation.input == "normal";
    }
    EXPECT_TRUE(noted);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    ASSERT_EQ(1u, material->parameters.count("input_normal_dial"));
    EXPECT_EQ(0.5f, material->parameters.at("input_normal_dial").value.Get<float>());
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), decoder->parameters.at("scale").value.Get<GfVec2f>()) << "the scale is applied twice";
}

TEST(MtlxMoonRayBackend, UnevenVector2NormalMapScaleIsNotedAndAveraged)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Bumps", "ND_normalmap_vector2").parameters[TfToken("scale")] = VtValue(GfVec2f(1.f, 0.5f));
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || approximation.input == "normal";
    }
    EXPECT_TRUE(noted);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    ASSERT_EQ(1u, material->parameters.count("input_normal_dial"));
    EXPECT_EQ(0.75f, material->parameters.at("input_normal_dial").value.Get<float>());
}

TEST(MtlxMoonRayBackend, PrimvarNamesSurvive)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Prop", "ND_geompropvalue_float").parameters[TfToken("geomprop")] = VtValue(std::string("wear"));
    addNode(network, "UV", "ND_texcoord_vector2").parameters[TfToken("index")] = VtValue(1);
    addNode(network, "Pick", "ND_extract_vector2");
    connect(network, "UV", "out", "Pick", "in");
    connect(network, "Prop", "out", "Surface", "specular_roughness");
    connect(network, "Pick", "out", "Surface", "coat_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    bool primvar = false;
    bool uvSet = false;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == "ND_geompropvalue_float") {
            const auto name = node.second.parameters.find("geomprop");
            primvar = name != node.second.parameters.end() && name->second.value.IsHolding<std::string>() && name->second.value.UncheckedGet<std::string>() == "wear";
        }
        if (node.second.nodeDef == "ND_texcoord_vector2") {
            uvSet = indexOf(node.second) == 1;
        }
    }
    EXPECT_TRUE(primvar);
    EXPECT_TRUE(uvSet);
}

TEST(MtlxMoonRayBackend, TexcoordComesOutWithVUp)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "UV", "ND_texcoord_vector2");
    addNode(network, "Pick", "ND_extract_vector2").parameters[TfToken("index")] = VtValue(1);
    connect(network, "UV", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "coat_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    std::string texcoord;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == "ND_texcoord_vector2") {
            texcoord = node.first;
        }
    }
    ASSERT_FALSE(texcoord.empty());
    bool flipped = false;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef != "ND_multiply_vector2") {
            continue;
        }
        const auto in1 = node.second.connections.find("in1");
        const auto in2 = node.second.parameters.find("in2");
        flipped = in1 != node.second.connections.end() && in1->second.node == texcoord && in2 != node.second.parameters.end()
            && in2->second.value.IsHolding<GfVec2f>() && in2->second.value.UncheckedGet<GfVec2f>() == GfVec2f(1.f, -1.f);
    }
    EXPECT_TRUE(flipped) << "the texcoord shader's (u, -v) does not go through a multiply by (1, -1)";
}

TEST(MtlxMoonRayBackend, Atan2InputsTakeTheShaderNames)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& atan2 = addNode(network, "Angle", "ND_atan2_float");
    atan2.parameters[TfToken("iny")] = VtValue(0.25f);
    atan2.parameters[TfToken("inx")] = VtValue(0.75f);
    connect(network, "Angle", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nullptr;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == "ND_atan2_float") {
            found = &node.second;
        }
    }
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(0u, found->parameters.count("iny"));
    EXPECT_EQ(0u, found->parameters.count("inx"));
    ASSERT_EQ(1u, found->parameters.count("in1"));
    ASSERT_EQ(1u, found->parameters.count("in2"));
    EXPECT_EQ(0.25f, found->parameters.at("in1").value.Get<float>());
    EXPECT_EQ(0.75f, found->parameters.at("in2").value.Get<float>());
}

TEST(MtlxMoonRayBackend, Fractal2dWithoutAShaderIsUnsupported)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Fractal", "ND_fractal2d_float");
    connect(network, "Fractal", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    EXPECT_FALSE(translation.translated());
    bool listed = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        listed = listed || u.nodeDef.find("fractal2d") != std::string::npos;
    }
    EXPECT_TRUE(listed) << describe(translation);
}

namespace {
const MtlxNode*
nativeNodeOf(const MtlxTranslation& translation,
             const std::string& nodeDef)
{
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == nodeDef) {
            return &node.second;
        }
    }
    return nullptr;
}
} // anon namespace

TEST(MtlxMoonRayBackend, SwitchPastIn5MovesTheSelectedInputToIn1)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& choice = addNode(network, "Choice", "ND_switch_float");
    choice.parameters[TfToken("in1")] = VtValue(0.25f);
    choice.parameters[TfToken("in8")] = VtValue(0.75f);
    choice.parameters[TfToken("which")] = VtValue(7.f);
    connect(network, "Choice", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nativeNodeOf(translation, "ND_switch_float");
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(0.75f, found->parameters.at("in1").value.Get<float>());
    EXPECT_EQ(0.f, found->parameters.at("which").value.Get<float>());
    for (const char* input : { "in6", "in7", "in8", "in9", "in10" }) {
        EXPECT_EQ(0u, found->parameters.count(input)) << input;
    }
}

TEST(MtlxMoonRayBackend, SwitchWithAConnectedWhichAndValuesPastIn5IsUnsupported)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Choice", "ND_switch_float").parameters[TfToken("in6")] = VtValue(0.5f);
    addNode(network, "Selector", "ND_constant_float").parameters[TfToken("value")] = VtValue(2.f);
    connect(network, "Selector", "out", "Choice", "which");
    connect(network, "Choice", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    EXPECT_FALSE(translation.translated());
}

TEST(MtlxMoonRayBackend, SwitchWithAConnectedWhichIsNotedAsApproximate)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Choice", "ND_switch_float");
    addNode(network, "Selector", "ND_constant_float").parameters[TfToken("value")] = VtValue(2.f);
    connect(network, "Selector", "out", "Choice", "which");
    connect(network, "Choice", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || approximation.input == "which";
    }
    EXPECT_TRUE(noted);
}

TEST(MtlxMoonRayBackend, InsideRunsMoonRaysOutsideShader)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Masked", "ND_inside_float").parameters[TfToken("mask")] = VtValue(0.25f);
    connect(network, "Masked", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(nullptr, nativeNodeOf(translation, "ND_inside_float"));
    EXPECT_NE(nullptr, nativeNodeOf(translation, "ND_outside_float"));
}

TEST(MtlxMoonRayBackend, WorleyStyleIsDroppedOnlyAtDistance)
{
    for (const int style : { 0, 1 }) {
        HdMaterialNetwork2 network = surfaceNetwork();
        addNode(network, "Cells", "ND_worleynoise2d_float").parameters[TfToken("style")] = VtValue(style);
        connect(network, "Cells", "out", "Surface", "specular_roughness");

        const MtlxTranslation translation = translate(network);

        EXPECT_EQ(style == 0, translation.translated()) << style << ": " << describe(translation);
        const MtlxNode* found = nativeNodeOf(translation, "ND_worleynoise2d_float");
        if (found) {
            EXPECT_EQ(0u, found->parameters.count("style"));
        }
    }
}

TEST(MtlxMoonRayBackend, RotateTurnsByTheNegatedAmount)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Turn", "ND_rotate2d_vector2").parameters[TfToken("amount")] = VtValue(30.f);
    addNode(network, "Pick", "ND_extract_vector2");
    connect(network, "Turn", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nativeNodeOf(translation, "ND_rotate2d_vector2");
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(-30.f, found->parameters.at("amount").value.Get<float>());
}

TEST(MtlxMoonRayBackend, RotateByAConnectedAmountGoesThroughANegatingMultiply)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Turn", "ND_rotate2d_vector2");
    addNode(network, "Angle", "ND_constant_float").parameters[TfToken("value")] = VtValue(30.f);
    addNode(network, "Pick", "ND_extract_vector2");
    connect(network, "Angle", "out", "Turn", "amount");
    connect(network, "Turn", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* negate = nativeNodeOf(translation, "ND_multiply_float");
    ASSERT_NE(nullptr, negate);
    EXPECT_EQ(-1.f, negate->parameters.at("in2").value.Get<float>());
    const MtlxNode* found = nativeNodeOf(translation, "ND_rotate2d_vector2");
    ASSERT_NE(nullptr, found);
    ASSERT_EQ(1u, found->connections.count("amount"));
    EXPECT_EQ(negate, &translation.network.nodes.at(found->connections.at("amount").node));
}

TEST(MtlxMoonRayBackend, Place2dTakesMaterialXsScaleOffsetAndRotation)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& place = addNode(network, "Place", "ND_place2d_vector2");
    place.parameters[TfToken("scale")] = VtValue(GfVec2f(0.5f, 4.f));
    place.parameters[TfToken("offset")] = VtValue(GfVec2f(0.25f, -0.5f));
    place.parameters[TfToken("rotate")] = VtValue(30.f);
    addNode(network, "Pick", "ND_extract_vector2");
    connect(network, "Place", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nativeNodeOf(translation, "ND_place2d_vector2");
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(GfVec2f(2.f, 0.25f), found->parameters.at("scale").value.Get<GfVec2f>());
    EXPECT_EQ(GfVec2f(-0.25f, 0.5f), found->parameters.at("offset").value.Get<GfVec2f>());
    EXPECT_EQ(-30.f, found->parameters.at("rotate").value.Get<float>());
}

TEST(MtlxMoonRayBackend, Place2dScaleFromAConnectionGoesThroughAReciprocal)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Place", "ND_place2d_vector2");
    addNode(network, "Size", "ND_texcoord_vector2");
    addNode(network, "Pick", "ND_extract_vector2");
    connect(network, "Size", "out", "Place", "scale");
    connect(network, "Place", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* invert = nativeNodeOf(translation, "ND_divide_vector2");
    ASSERT_NE(nullptr, invert);
    EXPECT_EQ(GfVec2f(1.f), invert->parameters.at("in1").value.Get<GfVec2f>());
    const MtlxNode* found = nativeNodeOf(translation, "ND_place2d_vector2");
    ASSERT_NE(nullptr, found);
    ASSERT_EQ(1u, found->connections.count("scale"));
    EXPECT_EQ(invert, &translation.network.nodes.at(found->connections.at("scale").node));
}

TEST(MtlxMoonRayBackend, RampTopAndBottomValuesTradePlaces)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& ramp = addNode(network, "Ramp", "ND_ramptb_float");
    ramp.parameters[TfToken("valuet")] = VtValue(0.25f);
    ramp.parameters[TfToken("valueb")] = VtValue(0.75f);
    connect(network, "Ramp", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nativeNodeOf(translation, "ND_ramptb_float");
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(0.75f, found->parameters.at("valuet").value.Get<float>());
    EXPECT_EQ(0.25f, found->parameters.at("valueb").value.Get<float>());
}

TEST(MtlxMoonRayBackend, CloverleafCenterIsDoubled)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Leaves", "ND_cloverleaf_float").parameters[TfToken("center")] = VtValue(GfVec2f(0.5f, 0.25f));
    connect(network, "Leaves", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* found = nativeNodeOf(translation, "ND_cloverleaf_float");
    ASSERT_NE(nullptr, found);
    EXPECT_EQ(GfVec2f(1.f, 0.5f), found->parameters.at("center").value.Get<GfVec2f>());
}

// A volume prim needs its volume shader whether or not the material translated: hdMoonray hands
// mcrt the one the volume terminal gives.
TEST(MtlxMoonRayBackend, AnUntranslatableVolumeFallsBackToAVolumeShader)
{
    HdMaterialNetwork2 network;
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Scatter", "ND_anisotropic_vdf");
    addNode(network, "Volume", "ND_volume");
    connect(network, "Noise", "out", "Scatter", "absorption");
    connect(network, "Scatter", "out", "Volume", "vdf");
    network.terminals[TfToken("volume")] = HdMaterialConnection2 { SdfPath("/Mat/Volume"), TfToken("out") };

    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation translation = MtlxTranslator(*mtlxMoonRayBackend(shaderClasses()), MtlxLibrary::standard()).translateInPlace(&networkInterface);

    ASSERT_FALSE(translation.translated());
    const auto volume = network.terminals.find(TfToken("volume"));
    ASSERT_TRUE(volume != network.terminals.end());
    const auto shader = network.nodes.find(volume->second.upstreamNode);
    ASSERT_TRUE(shader != network.nodes.end());
    EXPECT_EQ(TfToken("BaseVolume"), shader->second.nodeTypeId);
    EXPECT_EQ(1u, network.terminals.count(TfToken("surface")));
}

TEST(MtlxMoonRayBackend, AnUntranslatableSurfaceFallsBackWithoutAVolumeShader)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Soften", "ND_blur_float");
    connect(network, "Soften", "out", "Surface", "specular_roughness");

    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation translation = MtlxTranslator(*mtlxMoonRayBackend(shaderClasses()), MtlxLibrary::standard()).translateInPlace(&networkInterface);

    ASSERT_FALSE(translation.translated());
    EXPECT_EQ(0u, network.terminals.count(TfToken("volume")));
    EXPECT_EQ(1u, network.terminals.count(TfToken("surface")));
    EXPECT_EQ(1u, network.nodes.size());
}

namespace {
MtlxTranslation
translateWith(HdMaterialNetwork2& network,
              const std::set<std::string>& classes)
{
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(*mtlxMoonRayBackend(classes), MtlxLibrary::standard()).translate(&networkInterface);
}

std::set<std::string>
withClasses(std::set<std::string> extra)
{
    extra.insert(shaderClasses().begin(), shaderClasses().end());
    return extra;
}
} // anon namespace

TEST(MtlxMoonRayBackend, TexcoordWithoutAMultiplyToFlipVIsUnsupported)
{
    std::set<std::string> classes = shaderClasses();
    classes.erase("ND_multiply_vector2");
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "UV", "ND_texcoord_vector2");
    addNode(network, "Pick", "ND_extract_vector2").parameters[TfToken("index")] = VtValue(1);
    connect(network, "UV", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "coat_roughness");

    const MtlxTranslation translation = translateWith(network, classes);

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, "MoonRay computes this node with ND_multiply_vector2, which is not installed")) << describe(translation);
}

TEST(MtlxMoonRayBackend, FractIsItsInputLessItsFloor)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Wrap", "ND_fract_float").parameters[TfToken("in")] = VtValue(1.75f);
    connect(network, "Wrap", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translateWith(network, withClasses({ "ND_floor_float", "ND_subtract_float" }));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* subtract = nativeNodeOf(translation, "ND_subtract_float");
    const MtlxNode* rounded = nativeNodeOf(translation, "ND_floor_float");
    ASSERT_NE(nullptr, subtract);
    ASSERT_NE(nullptr, rounded);
    ASSERT_EQ(1u, subtract->parameters.count("in1"));
    EXPECT_EQ(1.75f, subtract->parameters.at("in1").value.Get<float>());
    ASSERT_EQ(1u, rounded->parameters.count("in"));
    EXPECT_EQ(1.75f, rounded->parameters.at("in").value.Get<float>());
    EXPECT_EQ(rounded, upstreamOf(translation, *subtract, "in2"));

    HdMaterialNetwork2 without = surfaceNetwork();
    addNode(without, "Wrap", "ND_fract_float");
    connect(without, "Wrap", "out", "Surface", "specular_roughness");
    const MtlxTranslation missing = translateWith(without, withClasses({ "ND_subtract_float" }));
    EXPECT_FALSE(missing.translated());
    EXPECT_TRUE(hasDetail(missing, "MoonRay computes this node with ND_floor_float, which is not installed")) << describe(missing);
}

// MaterialX multiplies the colour as a row vector, so red comes from the matrix's first column.
TEST(MtlxMoonRayBackend, DisplayP3TakesMaterialXsMatrixOneChannelAtATime)
{
    const std::set<std::string> classes = withClasses({ "ND_convert_color3_vector3", "ND_dotproduct_vector3", "ND_combine3_color3", "ND_srgb_texture_to_lin_rec709_color3" });
    for (const char* nodeDef : { "ND_lin_displayp3_to_lin_rec709_color3", "ND_srgb_displayp3_to_lin_rec709_color3" }) {
        HdMaterialNetwork2 network = surfaceNetwork();
        network.nodes[SdfPath(kSurface)].parameters[TfToken("base")] = VtValue(1.f);
        addNode(network, "Space", nodeDef).parameters[TfToken("in")] = VtValue(GfVec3f(0.5f, 0.25f, 1.f));
        connect(network, "Space", "out", "Surface", "base_color");

        const MtlxTranslation translation = translateWith(network, classes);

        ASSERT_TRUE(translation.translated()) << nodeDef << ": " << describe(translation);
        const MtlxNode* material = materialOf(translation);
        ASSERT_NE(nullptr, material);
        // base_color times a base of 1 reaches the material's metallic_color unscaled.
        const MtlxNode* combine = upstreamOf(translation, *material, "metallic_color");
        ASSERT_NE(nullptr, combine);
        EXPECT_EQ("ND_combine3_color3", combine->nodeDef);
        const MtlxNode* red = upstreamOf(translation, *combine, "in1");
        ASSERT_NE(nullptr, red);
        EXPECT_EQ("ND_dotproduct_vector3", red->nodeDef);
        ASSERT_EQ(1u, red->parameters.count("in2"));
        const GfVec3f column = red->parameters.at("in2").value.Get<GfVec3f>();
        EXPECT_NEAR(1.22493029, column[0], 1e-6);
        EXPECT_NEAR(-0.22492968, column[1], 1e-6);
        EXPECT_NEAR(0., column[2], 1e-6);
        EXPECT_EQ(3, countNodes(translation, "ND_dotproduct_vector3"));
        const MtlxNode* vector = upstreamOf(translation, *red, "in1");
        ASSERT_NE(nullptr, vector);
        EXPECT_EQ("ND_convert_color3_vector3", vector->nodeDef);
        const bool decoded = std::string(nodeDef) == "ND_srgb_displayp3_to_lin_rec709_color3";
        const MtlxNode* decode = upstreamOf(translation, *vector, "in");
        EXPECT_EQ(decoded, decode != nullptr) << nodeDef;
        const MtlxNode* source = decoded && decode ? decode : vector;
        ASSERT_EQ(1u, source->parameters.count("in")) << nodeDef;
        EXPECT_EQ(GfVec3f(0.5f, 0.25f, 1.f), source->parameters.at("in").value.Get<GfVec3f>());
        if (decode) {
            EXPECT_EQ("ND_srgb_texture_to_lin_rec709_color3", decode->nodeDef);
        }
    }
}

// MaterialX moves a vector3 by a matrix44's translation row, as the point (x, y, z, 1).
TEST(MtlxMoonRayBackend, TransformMatrixVector3M4KeepsTheTranslationRow)
{
    const std::set<std::string> classes = withClasses({ "ND_combine2_vector4VF", "ND_transformmatrix_vector4", "ND_convert_vector4_vector3" });
    GfMatrix4d shift(1.);
    shift.SetRow(3, GfVec4d(0.25, 0.5, 0.75, 1.));
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& moved = addNode(network, "Moved", "ND_transformmatrix_vector3M4");
    moved.parameters[TfToken("in")] = VtValue(GfVec3f(0.5f, 0.25f, 1.f));
    moved.parameters[TfToken("mat")] = VtValue(shift);
    addNode(network, "Pick", "ND_extract_vector3").parameters[TfToken("index")] = VtValue(2);
    connect(network, "Moved", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translateWith(network, classes);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "ND_transformmatrix_vector3M4"));
    const MtlxNode* extract = nativeNodeOf(translation, "ND_extract_vector3");
    ASSERT_NE(nullptr, extract);
    const MtlxNode* drop = upstreamOf(translation, *extract, "in");
    ASSERT_NE(nullptr, drop);
    EXPECT_EQ("ND_convert_vector4_vector3", drop->nodeDef);
    const MtlxNode* transform = upstreamOf(translation, *drop, "in");
    ASSERT_NE(nullptr, transform);
    EXPECT_EQ("ND_transformmatrix_vector4", transform->nodeDef);
    ASSERT_EQ(1u, transform->parameters.count("mat"));
    ASSERT_TRUE(transform->parameters.at("mat").value.IsHolding<GfMatrix4f>());
    EXPECT_EQ(GfMatrix4f(shift), transform->parameters.at("mat").value.UncheckedGet<GfMatrix4f>());
    const MtlxNode* point = upstreamOf(translation, *transform, "in");
    ASSERT_NE(nullptr, point);
    EXPECT_EQ("ND_combine2_vector4VF", point->nodeDef);
    ASSERT_EQ(1u, point->parameters.count("in1"));
    EXPECT_EQ(GfVec3f(0.5f, 0.25f, 1.f), point->parameters.at("in1").value.Get<GfVec3f>());
    ASSERT_EQ(1u, point->parameters.count("in2"));
    EXPECT_EQ(1.f, point->parameters.at("in2").value.Get<float>());

    std::set<std::string> without = classes;
    without.erase("ND_transformmatrix_vector4");
    HdMaterialNetwork2 missingNetwork = surfaceNetwork();
    addNode(missingNetwork, "Moved", "ND_transformmatrix_vector3M4");
    addNode(missingNetwork, "Pick", "ND_extract_vector3");
    connect(missingNetwork, "Moved", "out", "Pick", "in");
    connect(missingNetwork, "Pick", "out", "Surface", "specular_roughness");
    const MtlxTranslation missing = translateWith(missingNetwork, without);
    EXPECT_FALSE(missing.translated());
    EXPECT_TRUE(hasDetail(missing, "MoonRay computes this node with ND_transformmatrix_vector4, which is not installed")) << describe(missing);
}

// MaterialX moves a vector2 by a matrix33's translation row, as the point (x, y, 1).
TEST(MtlxMoonRayBackend, TransformMatrixVector2M3KeepsTheTranslationRow)
{
    const std::set<std::string> classes = withClasses({ "ND_combine2_vector4VV", "ND_convert_vector4_vector3", "ND_transformmatrix_vector3", "ND_convert_vector3_vector2" });
    GfMatrix3d shift(1.);
    shift.SetRow(2, GfVec3d(0.25, 0.5, 1.));
    HdMaterialNetwork2 network = surfaceNetwork();
    HdMaterialNode2& moved = addNode(network, "Moved", "ND_transformmatrix_vector2M3");
    moved.parameters[TfToken("in")] = VtValue(GfVec2f(0.5f, 0.25f));
    moved.parameters[TfToken("mat")] = VtValue(shift);
    addNode(network, "Pick", "ND_extract_vector2").parameters[TfToken("index")] = VtValue(1);
    connect(network, "Moved", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");

    const MtlxTranslation translation = translateWith(network, classes);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "ND_transformmatrix_vector2M3"));
    const MtlxNode* extract = nativeNodeOf(translation, "ND_extract_vector2");
    ASSERT_NE(nullptr, extract);
    const MtlxNode* drop = upstreamOf(translation, *extract, "in");
    ASSERT_NE(nullptr, drop);
    EXPECT_EQ("ND_convert_vector3_vector2", drop->nodeDef);
    const MtlxNode* transform = upstreamOf(translation, *drop, "in");
    ASSERT_NE(nullptr, transform);
    EXPECT_EQ("ND_transformmatrix_vector3", transform->nodeDef);
    ASSERT_EQ(1u, transform->parameters.count("mat"));
    ASSERT_TRUE(transform->parameters.at("mat").value.IsHolding<GfMatrix3f>());
    EXPECT_EQ(GfMatrix3f(shift), transform->parameters.at("mat").value.UncheckedGet<GfMatrix3f>());
    const MtlxNode* point = upstreamOf(translation, *transform, "in");
    ASSERT_NE(nullptr, point);
    EXPECT_EQ("ND_convert_vector4_vector3", point->nodeDef);
    const MtlxNode* padded = upstreamOf(translation, *point, "in");
    ASSERT_NE(nullptr, padded);
    EXPECT_EQ("ND_combine2_vector4VV", padded->nodeDef);
    ASSERT_EQ(1u, padded->parameters.count("in1"));
    EXPECT_EQ(GfVec2f(0.5f, 0.25f), padded->parameters.at("in1").value.Get<GfVec2f>());
    ASSERT_EQ(1u, padded->parameters.count("in2"));
    EXPECT_EQ(GfVec2f(1.f, 0.f), padded->parameters.at("in2").value.Get<GfVec2f>());

    std::set<std::string> without = classes;
    without.erase("ND_transformmatrix_vector3");
    HdMaterialNetwork2 missingNetwork = surfaceNetwork();
    addNode(missingNetwork, "Moved", "ND_transformmatrix_vector2M3");
    addNode(missingNetwork, "Pick", "ND_extract_vector2");
    connect(missingNetwork, "Moved", "out", "Pick", "in");
    connect(missingNetwork, "Pick", "out", "Surface", "specular_roughness");
    const MtlxTranslation missing = translateWith(missingNetwork, without);
    EXPECT_FALSE(missing.translated());
    EXPECT_TRUE(hasDetail(missing, "MoonRay computes this node with ND_transformmatrix_vector3, which is not installed")) << describe(missing);
}

namespace {
std::set<std::string>
heightClasses()
{
    return withClasses({ "ND_add_vector2", "ND_subtract_float", "ND_combine3_vector3", "ND_multiply_vector3", "ND_normalize_vector3",
                         "ND_multiply_vector3FA", "ND_add_vector3FA", "ND_constant_vector3" });
}

const float kUnreadStep = 1.f / 2048.f;

// An image no file stands behind, so the step is the default one.
void
addHeightImage(HdMaterialNetwork2& network)
{
    addNode(network, "Tex", "ND_image_color3").parameters[TfToken("file")] = VtValue(SdfAssetPath("tex/height.exr", "/missing/tex/height.exr"));
    addNode(network, "Pick", "ND_extract_color3").parameters[TfToken("index")] = VtValue(0);
    connect(network, "Tex", "out", "Pick", "in");
}

std::vector<GfVec3f>
slopeFactors(const MtlxTranslation& translation)
{
    std::vector<GfVec3f> factors;
    for (const auto& node : translation.network.nodes) {
        const auto in2 = node.second.parameters.find("in2");
        if (node.second.nodeDef == "ND_multiply_vector3" && in2 != node.second.parameters.end() && in2->second.value.IsHolding<GfVec3f>()) {
            factors.push_back(in2->second.value.UncheckedGet<GfVec3f>());
        }
    }
    return factors;
}

bool
notedAsApproximate(const MtlxTranslation& translation,
                   const std::string& input)
{
    for (const MtlxApproximation& approximation : translation.approximations) {
        if (approximation.input == input) {
            return true;
        }
    }
    return false;
}
} // anon namespace

TEST(MtlxMoonRayBackend, HeightFromAnImageCopiesOnlyItsUvDrivenNodes)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addHeightImage(network);
    addNode(network, "Gain", "ND_constant_float").parameters[TfToken("value")] = VtValue(2.f);
    addNode(network, "Boost", "ND_multiply_float");
    addNode(network, "Height", "ND_heighttonormal_vector3").parameters[TfToken("scale")] = VtValue(0.5f);
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Pick", "out", "Boost", "in1");
    connect(network, "Gain", "out", "Boost", "in2");
    connect(network, "Boost", "out", "Height", "in");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, heightClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(3, countNodes(translation, "ND_image_color3"));
    EXPECT_EQ(3, countNodes(translation, "ND_extract_color3"));
    EXPECT_EQ(3, countNodes(translation, "ND_multiply_float"));
    EXPECT_EQ(1, countNodes(translation, "ND_constant_float"));
    EXPECT_EQ(1, countNodes(translation, "ND_texcoord_vector2"));
    EXPECT_EQ(2, countNodes(translation, "ND_add_vector2"));
    EXPECT_EQ(2, countNodes(translation, "ND_subtract_float"));

    std::string gain;
    std::set<std::string> steps;
    std::set<std::pair<float, float>> offsets;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == "ND_constant_float") {
            gain = node.first;
        }
        if (node.second.nodeDef != "ND_add_vector2") {
            continue;
        }
        steps.insert(node.first);
        const MtlxNode* flip = upstreamOf(translation, node.second, "in1");
        ASSERT_NE(nullptr, flip);
        EXPECT_EQ("ND_multiply_vector2", flip->nodeDef) << "the step is not added after the (1, -1) multiply";
        ASSERT_EQ(1u, node.second.parameters.count("in2"));
        const GfVec2f offset = node.second.parameters.at("in2").value.Get<GfVec2f>();
        offsets.insert(std::make_pair(offset[0], offset[1]));
    }
    EXPECT_EQ((std::set<std::pair<float, float>> { { kUnreadStep, 0.f }, { 0.f, kUnreadStep } }), offsets);

    int shiftedImages = 0;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == "ND_image_color3") {
            const auto texcoord = node.second.connections.find("texcoord");
            ASSERT_NE(node.second.connections.end(), texcoord) << node.first;
            shiftedImages += steps.count(texcoord->second.node) ? 1 : 0;
        }
        if (node.second.nodeDef == "ND_multiply_float") {
            const auto in2 = node.second.connections.find("in2");
            ASSERT_NE(node.second.connections.end(), in2) << node.first;
            EXPECT_EQ(gain, in2->second.node) << "the unshifted constant is not shared";
        }
    }
    EXPECT_EQ(2, shiftedImages);

    const float k = -0.5f / (16.f * kUnreadStep);
    EXPECT_EQ((std::vector<GfVec3f> { GfVec3f(k, k, 1.f) }), slopeFactors(translation));
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    EXPECT_EQ("RgbToNormalMap", converter->nodeDef);
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    const MtlxNode* encoded = upstreamOf(translation, *decoder, "in");
    ASSERT_NE(nullptr, encoded);
    EXPECT_EQ("ND_add_vector3FA", encoded->nodeDef);
    EXPECT_EQ(0u, material->parameters.count("input_normal_dial"));
    EXPECT_TRUE(notedAsApproximate(translation, "in"));
}

TEST(MtlxMoonRayBackend, ConstantHeightAddsNoNodes)
{
    HdMaterialNetwork2 flat = surfaceNetwork();
    addNode(flat, "Bumps", "ND_normalmap_float");
    connect(flat, "Bumps", "out", "Surface", "normal");
    const MtlxTranslation baseline = translateWith(flat, heightClasses());
    ASSERT_TRUE(baseline.translated()) << describe(baseline);

    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Level", "ND_constant_float").parameters[TfToken("value")] = VtValue(0.3f);
    addNode(network, "Height", "ND_heighttonormal_vector3");
    addNode(network, "Bumps", "ND_normalmap_float").parameters[TfToken("scale")] = VtValue(2.f);
    connect(network, "Level", "out", "Height", "in");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, heightClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(baseline.network.nodes.size(), translation.network.nodes.size());
    EXPECT_EQ(0, countNodes(translation, "ND_constant_vector3"));
    EXPECT_EQ(0, countNodes(translation, "ND_add_vector2"));
    EXPECT_FALSE(notedAsApproximate(translation, "normal"));
    EXPECT_FALSE(notedAsApproximate(translation, "in"));
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    EXPECT_EQ(0u, material->parameters.count("input_normal_dial"));
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    ASSERT_EQ(1u, decoder->parameters.count("in"));
    EXPECT_EQ(GfVec3f(0.5f, 0.5f, 1.f), decoder->parameters.at("in").value.Get<GfVec3f>());
}

TEST(MtlxMoonRayBackend, HeightFromNoiseOnPositionIsUnsupported)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Noise", "ND_noise3d_float");
    addNode(network, "Height", "ND_heighttonormal_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Noise", "out", "Height", "in");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, heightClasses());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, kMtlxMoonRayHeightFromUVs)) << describe(translation);
}

TEST(MtlxMoonRayBackend, HeightReadingOtherUvsThanItsTexcoordIsUnsupported)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addHeightImage(network);
    addNode(network, "Second", "ND_texcoord_vector2").parameters[TfToken("index")] = VtValue(1);
    addNode(network, "Height", "ND_heighttonormal_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Pick", "out", "Height", "in");
    connect(network, "Second", "out", "Height", "texcoord");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, heightClasses());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, "MoonRay computes heighttonormal only from a height that reads the UVs of its texcoord input"))
        << describe(translation);
}

std::set<std::string>
geompropHeightClasses()
{
    std::set<std::string> classes = heightClasses();
    classes.insert("ND_geompropvalue_vector2");
    return classes;
}

HdMaterialNetwork2
heightOverGeomprop(const std::string& primvar)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addHeightImage(network);
    addNode(network, "Uv", "ND_geompropvalue_vector2").parameters[TfToken("geomprop")] = VtValue(primvar);
    addNode(network, "Height", "ND_heighttonormal_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Uv", "out", "Tex", "texcoord");
    connect(network, "Uv", "out", "Height", "texcoord");
    connect(network, "Pick", "out", "Height", "in");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");
    return network;
}

TEST(MtlxMoonRayBackend, HeightOverTheStPrimvarIsTheTexcoordUvSet)
{
    HdMaterialNetwork2 network = heightOverGeomprop("st");
    const MtlxTranslation translation = translateWith(network, geompropHeightClasses());

    EXPECT_TRUE(translation.translated()) << describe(translation);
}

TEST(MtlxMoonRayBackend, HeightOverAnotherVector2PrimvarIsUnsupported)
{
    HdMaterialNetwork2 network = heightOverGeomprop("bumpiness");
    const MtlxTranslation translation = translateWith(network, geompropHeightClasses());

    EXPECT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, kMtlxMoonRayHeightFromUVs)) << describe(translation);
}

TEST(MtlxMoonRayBackend, NormalMapScaleFoldsIntoTheHeightSlope)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addHeightImage(network);
    addNode(network, "Height", "ND_heighttonormal_vector3").parameters[TfToken("scale")] = VtValue(0.5f);
    addNode(network, "Bumps", "ND_normalmap_float").parameters[TfToken("scale")] = VtValue(-3.f);
    connect(network, "Pick", "out", "Height", "in");
    connect(network, "Height", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, heightClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_FALSE(notedAsApproximate(translation, "normal"));
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    EXPECT_EQ(0u, material->parameters.count("input_normal_dial"));
    const float k = 3.f * 0.5f / (16.f * kUnreadStep);
    EXPECT_EQ((std::vector<GfVec3f> { GfVec3f(k, k, 1.f) }), slopeFactors(translation));
    EXPECT_EQ(1, countNodes(translation, "ND_normalize_vector3"));
}

TEST(MtlxMoonRayBackend, TwoHeightToNormalsKeepTheirOwnCopies)
{
    const auto build = []() {
        HdMaterialNetwork2 network = surfaceNetwork();
        addHeightImage(network);
        addNode(network, "Fine", "ND_heighttonormal_vector3");
        addNode(network, "Coarse", "ND_heighttonormal_vector3").parameters[TfToken("scale")] = VtValue(2.f);
        addNode(network, "Bumps", "ND_normalmap_float");
        addNode(network, "Lean", "ND_extract_vector3").parameters[TfToken("index")] = VtValue(0);
        connect(network, "Pick", "out", "Fine", "in");
        connect(network, "Pick", "out", "Coarse", "in");
        connect(network, "Fine", "out", "Bumps", "in");
        connect(network, "Bumps", "out", "Surface", "normal");
        connect(network, "Coarse", "out", "Lean", "in");
        connect(network, "Lean", "out", "Surface", "specular_roughness");
        return network;
    };
    HdMaterialNetwork2 network = build();

    const MtlxTranslation translation = translateWith(network, heightClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(5, countNodes(translation, "ND_image_color3"));
    EXPECT_EQ(4, countNodes(translation, "ND_add_vector2"));
    EXPECT_EQ(2, countNodes(translation, "ND_normalize_vector3"));
    const float k = -1.f / (16.f * kUnreadStep);
    std::vector<GfVec3f> factors = slopeFactors(translation);
    ASSERT_EQ(2u, factors.size());
    EXPECT_TRUE((factors[0] == GfVec3f(k, k, 1.f) && factors[1] == GfVec3f(2.f * k, 2.f * k, 1.f))
                || (factors[1] == GfVec3f(k, k, 1.f) && factors[0] == GfVec3f(2.f * k, 2.f * k, 1.f)));

    HdMaterialNetwork2 again = build();
    const MtlxTranslation repeated = translateWith(again, heightClasses());
    ASSERT_TRUE(repeated.translated()) << describe(repeated);
    std::vector<std::string> names;
    std::vector<std::string> repeatedNames;
    for (const auto& node : translation.network.nodes) {
        names.push_back(node.first);
    }
    for (const auto& node : repeated.network.nodes) {
        repeatedNames.push_back(node.first);
    }
    EXPECT_EQ(names, repeatedNames);
}

namespace {
// A normalmap read by an extract on specular_roughness, so no surface normal input takes it.
HdMaterialNode2&
addExtractedNormalMap(HdMaterialNetwork2& network,
                      const std::string& nodeDef)
{
    addNode(network, "Noise", "ND_noise3d_vector3");
    HdMaterialNode2& map = addNode(network, "Bumps", nodeDef);
    addNode(network, "Pick", "ND_extract_vector3");
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "Pick", "in");
    connect(network, "Pick", "out", "Surface", "specular_roughness");
    return map;
}

const MtlxNode*
extractedDecoder(const MtlxTranslation& translation)
{
    const MtlxNode* material = materialOf(translation);
    if (!material) {
        return nullptr;
    }
    const MtlxNode* pick = upstreamOf(translation, *material, "roughness");
    return pick ? upstreamOf(translation, *pick, "in") : nullptr;
}
} // anon namespace

TEST(MtlxMoonRayBackend, NormalMapReadByAnotherNodeNegatesItsGreenScale)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_float");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), decoder->parameters.at("scale").value.Get<GfVec2f>());
    EXPECT_EQ(0u, decoder->connections.count("bitangent"));
    const MtlxNode* colour = upstreamOf(translation, *decoder, "in");
    ASSERT_NE(nullptr, colour);
    EXPECT_EQ("ND_noise3d_vector3", colour->nodeDef);
    EXPECT_EQ(0, countNodes(translation, "ND_normalmap_float"));
    EXPECT_EQ(0, countNodes(translation, "RgbToNormalMap"));
}

TEST(MtlxMoonRayBackend, NormalMapFloatScaleBecomesAVector2WithYNegated)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_float").parameters[TfToken("scale")] = VtValue(0.5f);

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(0.5f, -0.5f), decoder->parameters.at("scale").value.Get<GfVec2f>());
}

TEST(MtlxMoonRayBackend, NormalMapVector2ScaleHasItsYNegated)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_vector2").parameters[TfToken("scale")] = VtValue(GfVec2f(2.f, 0.5f));

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(2.f, -0.5f), decoder->parameters.at("scale").value.Get<GfVec2f>());
}

TEST(MtlxMoonRayBackend, ConnectedNormalMapFloatScaleIsMultipliedByOneMinusOne)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_float");
    addNode(network, "Amount", "ND_geompropvalue_float").parameters[TfToken("geomprop")] = VtValue(std::string("bumpiness"));
    connect(network, "Amount", "out", "Bumps", "scale");

    const MtlxTranslation translation = translateWith(network, withClasses({ "ND_multiply_vector2FA" }));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    EXPECT_EQ(0u, decoder->parameters.count("scale"));
    const MtlxNode* flip = upstreamOf(translation, *decoder, "scale");
    ASSERT_NE(nullptr, flip);
    EXPECT_EQ("ND_multiply_vector2FA", flip->nodeDef);
    ASSERT_EQ(1u, flip->parameters.count("in1"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), flip->parameters.at("in1").value.Get<GfVec2f>());
    const MtlxNode* amount = upstreamOf(translation, *flip, "in2");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_geompropvalue_float", amount->nodeDef);
}

TEST(MtlxMoonRayBackend, ConnectedNormalMapVector2ScaleIsMultipliedByOneMinusOne)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_vector2");
    addNode(network, "Amount", "ND_geompropvalue_vector2").parameters[TfToken("geomprop")] = VtValue(std::string("bumpiness"));
    connect(network, "Amount", "out", "Bumps", "scale");

    const MtlxTranslation translation = translateWith(network, withClasses({ "ND_geompropvalue_vector2" }));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    const MtlxNode* flip = upstreamOf(translation, *decoder, "scale");
    ASSERT_NE(nullptr, flip);
    EXPECT_EQ("ND_multiply_vector2", flip->nodeDef);
    ASSERT_EQ(1u, flip->parameters.count("in2"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), flip->parameters.at("in2").value.Get<GfVec2f>());
    const MtlxNode* amount = upstreamOf(translation, *flip, "in1");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_geompropvalue_vector2", amount->nodeDef);
}

TEST(MtlxMoonRayBackend, ConnectedNormalMapScaleWithoutAVector2MultiplyIsLeftUnflippedAndApproximate)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addExtractedNormalMap(network, "ND_normalmap_float");
    addNode(network, "Amount", "ND_geompropvalue_float").parameters[TfToken("geomprop")] = VtValue(std::string("bumpiness"));
    connect(network, "Amount", "out", "Bumps", "scale");

    const MtlxTranslation translation = translate(network);

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "ND_multiply_vector2FA"));
    const MtlxNode* decoder = extractedDecoder(translation);
    ASSERT_NE(nullptr, decoder);
    const MtlxNode* amount = upstreamOf(translation, *decoder, "scale");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_geompropvalue_float", amount->nodeDef);
    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || (approximation.nodeDef == "ND_normalmap_float" && approximation.input == "scale");
    }
    EXPECT_TRUE(noted);
}

TEST(MtlxMoonRayBackend, ConnectedNormalMapScaleOnTheSurfaceNormalLeavesTheDecoderAtOneMinusOne)
{
    HdMaterialNetwork2 network = surfaceNetwork();
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    addNode(network, "Amount", "ND_geompropvalue_float").parameters[TfToken("geomprop")] = VtValue(std::string("bumpiness"));
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Amount", "out", "Bumps", "scale");
    connect(network, "Bumps", "out", "Surface", "normal");

    const MtlxTranslation translation = translateWith(network, withClasses({ "ND_multiply_vector2FA" }));

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_TRUE(notedAsApproximate(translation, "normal"));
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    EXPECT_EQ(0u, material->parameters.count("input_normal_dial"));
    const MtlxNode* converter = upstreamOf(translation, *material, "input_normal");
    ASSERT_NE(nullptr, converter);
    const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
    ASSERT_NE(nullptr, decoder);
    EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
    EXPECT_EQ(0u, decoder->connections.count("scale"));
    ASSERT_EQ(1u, decoder->parameters.count("scale"));
    EXPECT_EQ(GfVec2f(1.f, -1.f), decoder->parameters.at("scale").value.Get<GfVec2f>());
    EXPECT_EQ(1, countNodes(translation, "ND_normalmap_vector2"));
    EXPECT_EQ(0, countNodes(translation, "ND_multiply_vector2FA"));
}

namespace {
std::set<std::string>
closureClasses()
{
    return withClasses({ "ND_surface", "ND_mix_surfaceshader", "ND_layer_bsdf", "ND_mix_bsdf", "ND_add_bsdf", "ND_multiply_bsdfC",
                         "ND_multiply_bsdfF", "ND_oren_nayar_diffuse_bsdf", "ND_burley_diffuse_bsdf", "ND_translucent_bsdf",
                         "ND_dielectric_bsdf", "ND_conductor_bsdf", "ND_generalized_schlick_bsdf", "ND_sheen_bsdf",
                         "ND_subsurface_bsdf" });
}

// Two layered stacks mixed by a noise, so folding keeps both: a dielectric over a diffuse as fg and
// a dielectric over a conductor as bg.
HdMaterialNetwork2
mixedStacks()
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "DiffuseA", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "CoatA", "ND_dielectric_bsdf");
    addNode(network, "LayerA", "ND_layer_bsdf");
    addNode(network, "MetalB", "ND_conductor_bsdf");
    addNode(network, "CoatB", "ND_dielectric_bsdf");
    addNode(network, "LayerB", "ND_layer_bsdf");
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Mix", "ND_mix_bsdf");
    connect(network, "CoatA", "out", "LayerA", "top");
    connect(network, "DiffuseA", "out", "LayerA", "base");
    connect(network, "CoatB", "out", "LayerB", "top");
    connect(network, "MetalB", "out", "LayerB", "base");
    connect(network, "LayerA", "out", "Mix", "fg");
    connect(network, "LayerB", "out", "Mix", "bg");
    connect(network, "Amount", "out", "Mix", "mix");
    connect(network, "Mix", "out", "Surface", "bsdf");
    return network;
}

int
countApproximations(const MtlxTranslation& translation,
                    const std::string& nodeDef,
                    const std::string& input)
{
    int count = 0;
    for (const MtlxApproximation& approximation : translation.approximations) {
        count += (approximation.nodeDef == nodeDef && approximation.input == input) ? 1 : 0;
    }
    return count;
}
} // anon namespace

TEST(MtlxMoonRayBackend, MixOfTwoLayeredStacksKeepsItsShape)
{
    HdMaterialNetwork2 network = mixedStacks();

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, kMtlxMoonRayMaterial));
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ("ND_surface", root->nodeDef);
    const MtlxNode* mix = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, mix);
    EXPECT_EQ("ND_mix_bsdf", mix->nodeDef);
    const MtlxNode* amount = upstreamOf(translation, *mix, "mix");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_noise3d_float", amount->nodeDef);
    const struct {
        const char* side;
        const char* base;
    } sides[] = { { "fg", "ND_oren_nayar_diffuse_bsdf" }, { "bg", "ND_conductor_bsdf" } };
    for (const auto& side : sides) {
        SCOPED_TRACE(side.side);
        const MtlxNode* layer = upstreamOf(translation, *mix, side.side);
        ASSERT_NE(nullptr, layer);
        EXPECT_EQ("ND_layer_bsdf", layer->nodeDef);
        const MtlxNode* top = upstreamOf(translation, *layer, "top");
        const MtlxNode* base = upstreamOf(translation, *layer, "base");
        ASSERT_NE(nullptr, top);
        ASSERT_NE(nullptr, base);
        EXPECT_EQ("ND_dielectric_bsdf", top->nodeDef);
        EXPECT_EQ(side.base, base->nodeDef);
        // MaterialX's default normal is a geometric property, which a NormalMap attribute cannot take.
        EXPECT_EQ(0u, top->connections.count("normal"));
        EXPECT_EQ(0u, base->connections.count("normal"));
    }
    EXPECT_TRUE(translation.approximations.empty());
}

TEST(MtlxMoonRayBackend, BumpOnOneSideReachesOnlyThatSidesLeaves)
{
    HdMaterialNetwork2 network = mixedStacks();
    addNode(network, "Noise", "ND_noise3d_vector3");
    addNode(network, "Bumps", "ND_normalmap_float");
    connect(network, "Noise", "out", "Bumps", "in");
    connect(network, "Bumps", "out", "CoatA", "normal");
    connect(network, "Bumps", "out", "DiffuseA", "normal");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* mix = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, mix);
    for (const char* side : { "fg", "bg" }) {
        SCOPED_TRACE(side);
        const bool bumped = std::string(side) == "fg";
        const MtlxNode* layer = upstreamOf(translation, *mix, side);
        ASSERT_NE(nullptr, layer);
        for (const char* input : { "top", "base" }) {
            SCOPED_TRACE(input);
            const MtlxNode* leaf = upstreamOf(translation, *layer, input);
            ASSERT_NE(nullptr, leaf);
            const MtlxNode* converter = upstreamOf(translation, *leaf, "normal");
            if (!bumped) {
                EXPECT_EQ(nullptr, converter);
                continue;
            }
            ASSERT_NE(nullptr, converter);
            EXPECT_EQ("RgbToNormalMap", converter->nodeDef);
            const MtlxNode* decoder = upstreamOf(translation, *converter, "input");
            ASSERT_NE(nullptr, decoder);
            EXPECT_EQ("ND_normalmap_vector2", decoder->nodeDef);
            ASSERT_EQ(1u, decoder->parameters.count("scale"));
            EXPECT_EQ(GfVec2f(1.f, -1.f), decoder->parameters.at("scale").value.Get<GfVec2f>());
            const MtlxNode* colour = upstreamOf(translation, *decoder, "in");
            ASSERT_NE(nullptr, colour);
            EXPECT_EQ("ND_noise3d_vector3", colour->nodeDef);
        }
    }
    EXPECT_EQ(2, countNodes(translation, "RgbToNormalMap"));
    EXPECT_FALSE(notedAsApproximate(translation, "normal"));
}

TEST(MtlxMoonRayBackend, OpacityReachesTheClosureRoot)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Cutout", "ND_noise3d_float");
    connect(network, "Diffuse", "out", "Surface", "bsdf");
    connect(network, "Cutout", "out", "Surface", "opacity");
    network.nodes[SdfPath(kSurface)].parameters[TfToken("thin_walled")] = VtValue(true);

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ("ND_surface", root->nodeDef);
    const MtlxNode* opacity = upstreamOf(translation, *root, "opacity");
    ASSERT_NE(nullptr, opacity);
    EXPECT_EQ("ND_noise3d_float", opacity->nodeDef);
    EXPECT_EQ(0u, root->parameters.count("opacity"));
    ASSERT_EQ(1u, root->parameters.count("thin_walled"));
    EXPECT_EQ(VtValue(true), root->parameters.at("thin_walled").value);
    const MtlxNode* bsdf = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, bsdf);
    EXPECT_EQ("ND_oren_nayar_diffuse_bsdf", bsdf->nodeDef);
}

TEST(MtlxMoonRayBackend, SingleLamaLobeKeepsItsDwaBaseMaterialWithClosureShaders)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Lobe", "ND_lama_diffuse");
    connect(network, "Lobe", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = materialOf(translation);
    ASSERT_NE(nullptr, material);
    EXPECT_EQ(kMtlxMoonRayMaterial, material->nodeDef);
    EXPECT_EQ(0, countNodes(translation, "ND_surface"));
}

TEST(MtlxMoonRayBackend, ClosureNetworkWithoutTheClosureShadersFallsBackNamingTheClosure)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Glass", "ND_dielectric_bsdf").parameters[TfToken("tint")] = VtValue(GfVec3f(0.2f, 0.6f, 0.9f));
    connect(network, "Glass", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, shaderClasses());

    ASSERT_FALSE(translation.translated());
    bool namesTheClosure = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        namesTheClosure = namesTheClosure || u.nodeDef == "ND_dielectric_bsdf";
        EXPECT_NE("ND_surface", u.nodeDef) << describe(translation);
    }
    EXPECT_TRUE(namesTheClosure) << describe(translation);
    const MtlxNetwork rendered = MtlxTranslator(*mtlxMoonRayBackend(shaderClasses()), MtlxLibrary::standard()).renderedNetwork(translation);
    const auto surface = rendered.terminals.find("surface");
    ASSERT_TRUE(surface != rendered.terminals.end());
    ASSERT_EQ(1u, rendered.nodes.count(surface->second.node));
    const MtlxNode& fallback = rendered.nodes.at(surface->second.node);
    EXPECT_EQ(kMtlxMoonRayMaterial, fallback.nodeDef);
    ASSERT_EQ(1u, fallback.parameters.count("emission"));
    EXPECT_EQ(MtlxBackend::fallbackColour(), fallback.parameters.at("emission").value.Get<GfVec3f>());
}

TEST(MtlxMoonRayBackend, ClosureInputsMoonRayApproximatesAreNoted)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    HdMaterialNode2& glass = addNode(network, "Glass", "ND_dielectric_bsdf");
    glass.parameters[TfToken("tint")] = VtValue(GfVec3f(0.2f, 0.6f, 0.9f));
    glass.parameters[TfToken("scatter_mode")] = VtValue(std::string("RT"));
    addNode(network, "Clear", "ND_dielectric_bsdf").parameters[TfToken("tint")] = VtValue(GfVec3f(1.f));
    addNode(network, "Rough", "ND_burley_diffuse_bsdf").parameters[TfToken("roughness")] = VtValue(0.5f);
    addNode(network, "Smooth", "ND_burley_diffuse_bsdf");
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Glasses", "ND_add_bsdf");
    addNode(network, "Diffuses", "ND_add_bsdf");
    addNode(network, "Mix", "ND_mix_bsdf");
    connect(network, "Glass", "out", "Glasses", "in1");
    connect(network, "Clear", "out", "Glasses", "in2");
    connect(network, "Rough", "out", "Diffuses", "in1");
    connect(network, "Smooth", "out", "Diffuses", "in2");
    connect(network, "Glasses", "out", "Mix", "fg");
    connect(network, "Diffuses", "out", "Mix", "bg");
    connect(network, "Amount", "out", "Mix", "mix");
    connect(network, "Mix", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countApproximations(translation, "ND_dielectric_bsdf", "tint"));
    EXPECT_EQ(1, countApproximations(translation, "ND_burley_diffuse_bsdf", "roughness"));
    EXPECT_EQ(2u, translation.approximations.size());
}

TEST(MtlxMoonRayBackend, ClosureNetworkPastSixteenLobesIsNoted)
{
    // Each dielectric in RT mode adds a reflection and a transmission lobe.
    for (int leaves : { 8, 9 }) {
        SCOPED_TRACE(leaves);
        HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
        std::string sum = "Glass0";
        addNode(network, sum, "ND_dielectric_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("RT"));
        for (int i = 1; i < leaves; ++i) {
            const std::string leaf = "Glass" + std::to_string(i);
            const std::string add = "Add" + std::to_string(i);
            addNode(network, leaf, "ND_dielectric_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("RT"));
            addNode(network, add, "ND_add_bsdf");
            connect(network, sum, "out", add, "in1");
            connect(network, leaf, "out", add, "in2");
            sum = add;
        }
        connect(network, sum, "out", "Surface", "bsdf");

        const MtlxTranslation translation = translateWith(network, closureClasses());

        ASSERT_TRUE(translation.translated()) << describe(translation);
        EXPECT_EQ(leaves > 8 ? 1 : 0, countApproximations(translation, "ND_surface", "bsdf"));
    }
}

TEST(MtlxMoonRayBackend, TransmittingDielectricOverAConnectedBaseReflectsOnly)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Coat", "ND_dielectric_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("RT"));
    addNode(network, "Base", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Layer", "ND_layer_bsdf");
    connect(network, "Coat", "out", "Layer", "top");
    connect(network, "Base", "out", "Layer", "base");
    connect(network, "Layer", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* layer = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, layer);
    const MtlxNode* top = upstreamOf(translation, *layer, "top");
    ASSERT_NE(nullptr, top);
    EXPECT_EQ("ND_dielectric_bsdf", top->nodeDef);
    ASSERT_EQ(1u, top->parameters.count("scatter_mode"));
    EXPECT_EQ(VtValue(std::string("R")), top->parameters.at("scatter_mode").value);
    EXPECT_EQ(1, countNodes(translation, "ND_dielectric_bsdf"));
}

TEST(MtlxMoonRayBackend, TransmittingSchlickOverAConnectedBaseReflectsOnly)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Coat", "ND_generalized_schlick_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("RT"));
    addNode(network, "Base", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Layer", "ND_layer_bsdf");
    connect(network, "Coat", "out", "Layer", "top");
    connect(network, "Base", "out", "Layer", "base");
    connect(network, "Layer", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* layer = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, layer);
    const MtlxNode* top = upstreamOf(translation, *layer, "top");
    ASSERT_NE(nullptr, top);
    EXPECT_EQ("ND_generalized_schlick_bsdf", top->nodeDef);
    ASSERT_EQ(1u, top->parameters.count("scatter_mode"));
    EXPECT_EQ(VtValue(std::string("R")), top->parameters.at("scatter_mode").value);
    EXPECT_EQ(1, countNodes(translation, "ND_generalized_schlick_bsdf"));
}

TEST(MtlxMoonRayBackend, TransmissionOnlyDielectricOverAConnectedBaseStaysTransmittingWithANote)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Coat", "ND_dielectric_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("T"));
    addNode(network, "Base", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Layer", "ND_layer_bsdf");
    connect(network, "Coat", "out", "Layer", "top");
    connect(network, "Base", "out", "Layer", "base");
    connect(network, "Layer", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* layer = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, layer);
    const MtlxNode* top = upstreamOf(translation, *layer, "top");
    ASSERT_NE(nullptr, top);
    EXPECT_EQ("ND_dielectric_bsdf", top->nodeDef);
    ASSERT_EQ(1u, top->parameters.count("scatter_mode"));
    EXPECT_EQ(VtValue(std::string("T")), top->parameters.at("scatter_mode").value);
    EXPECT_EQ(1, countNodes(translation, "ND_dielectric_bsdf"));
    EXPECT_EQ(1, countApproximations(translation, "ND_dielectric_bsdf", "scatter_mode"));
}

namespace {
std::set<std::string>
emissionClasses()
{
    return withClasses({ "ND_surface", "ND_mix_color3", "ND_add_color3", "ND_multiply_color3FA", "ND_multiply_color3" });
}

HdMaterialNode2&
addUniformEdf(HdMaterialNetwork2& network,
              const std::string& name,
              const GfVec3f& colour)
{
    HdMaterialNode2& edf = addNode(network, name, "ND_uniform_edf");
    edf.parameters[TfToken("color")] = VtValue(colour);
    return edf;
}

bool
hasNoEmission(const MtlxNode& root)
{
    if (root.connections.count("edf")) {
        return false;
    }
    const auto edf = root.parameters.find("edf");
    return edf == root.parameters.end() || edf->second.value == VtValue(GfVec3f(0.f));
}
} // anon namespace

TEST(MtlxMoonRayBackend, SurfaceOverABareUniformEdfCarriesItsColourAsEmission)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Glow", GfVec3f(1.f, 0.5f, 0.25f));
    connect(network, "Glow", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ("ND_surface", root->nodeDef);
    EXPECT_EQ(0u, root->connections.count("edf"));
    ASSERT_EQ(1u, root->parameters.count("edf"));
    EXPECT_EQ(VtValue(GfVec3f(1.f, 0.5f, 0.25f)), root->parameters.at("edf").value);
}

TEST(MtlxMoonRayBackend, ConnectedUniformEdfColourReachesTheSurfaceEmission)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Tint", "ND_noise3d_vector3");
    addNode(network, "Glow", "ND_uniform_edf");
    connect(network, "Tint", "out", "Glow", "color");
    connect(network, "Glow", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* tint = upstreamOf(translation, *root, "edf");
    ASSERT_NE(nullptr, tint);
    EXPECT_EQ("ND_noise3d_vector3", tint->nodeDef);
}

TEST(MtlxMoonRayBackend, MixOfTwoEdfsDrivesTheSurfaceEmission)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Warm", GfVec3f(1.f, 0.5f, 0.f));
    addUniformEdf(network, "Cool", GfVec3f(0.f, 0.25f, 1.f));
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Mix", "ND_mix_edf");
    connect(network, "Cool", "out", "Mix", "bg");
    connect(network, "Warm", "out", "Mix", "fg");
    connect(network, "Amount", "out", "Mix", "mix");
    connect(network, "Mix", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* mix = upstreamOf(translation, *root, "edf");
    ASSERT_NE(nullptr, mix);
    EXPECT_EQ("ND_mix_color3", mix->nodeDef);
    ASSERT_EQ(1u, mix->parameters.count("fg"));
    ASSERT_EQ(1u, mix->parameters.count("bg"));
    EXPECT_EQ(VtValue(GfVec3f(1.f, 0.5f, 0.f)), mix->parameters.at("fg").value);
    EXPECT_EQ(VtValue(GfVec3f(0.f, 0.25f, 1.f)), mix->parameters.at("bg").value);
    const MtlxNode* amount = upstreamOf(translation, *mix, "mix");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_noise3d_float", amount->nodeDef);
    EXPECT_EQ(0, countNodes(translation, "EdfColour"));
}

TEST(MtlxMoonRayBackend, AddAndWeightOfEdfsAreColourNodes)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "A", GfVec3f(0.5f, 0.f, 0.f));
    addUniformEdf(network, "B", GfVec3f(0.f, 0.5f, 0.f));
    addNode(network, "Sum", "ND_add_edf");
    addNode(network, "Weight", "ND_noise3d_float");
    addNode(network, "Scaled", "ND_multiply_edfF");
    connect(network, "A", "out", "Sum", "in1");
    connect(network, "B", "out", "Sum", "in2");
    connect(network, "Sum", "out", "Scaled", "in1");
    connect(network, "Weight", "out", "Scaled", "in2");
    connect(network, "Scaled", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* scaled = upstreamOf(translation, *root, "edf");
    ASSERT_NE(nullptr, scaled);
    EXPECT_EQ("ND_multiply_color3FA", scaled->nodeDef);
    const MtlxNode* sum = upstreamOf(translation, *scaled, "in1");
    ASSERT_NE(nullptr, sum);
    EXPECT_EQ("ND_add_color3", sum->nodeDef);
    EXPECT_EQ(VtValue(GfVec3f(0.5f, 0.f, 0.f)), sum->parameters.at("in1").value);
    EXPECT_EQ(VtValue(GfVec3f(0.f, 0.5f, 0.f)), sum->parameters.at("in2").value);
}

TEST(MtlxMoonRayBackend, ConstantEdfWeightScalesTheSurfaceEmission)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Glow", GfVec3f(0.5f, 0.25f, 1.f));
    addNode(network, "Scaled", "ND_multiply_edfF").parameters[TfToken("in2")] = VtValue(2.f);
    connect(network, "Glow", "out", "Scaled", "in1");
    connect(network, "Scaled", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    ASSERT_EQ(1u, root->parameters.count("edf"));
    EXPECT_EQ(VtValue(GfVec3f(1.f, 0.5f, 2.f)), root->parameters.at("edf").value);
}

TEST(MtlxMoonRayBackend, BlackUniformEdfLeavesNoEmission)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Dark", GfVec3f(0.f));
    connect(network, "Dark", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_TRUE(hasNoEmission(*root));
    EXPECT_EQ(0, countNodes(translation, "EdfColour"));
}

TEST(MtlxMoonRayBackend, OneEdfFeedsASurfaceAndAVolume)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Glow", GfVec3f(0.25f, 0.5f, 0.75f));
    addNode(network, "Volume", "ND_volume");
    connect(network, "Glow", "out", "Surface", "edf");
    connect(network, "Glow", "out", "Volume", "edf");
    network.terminals[TfToken("volume")] = HdMaterialConnection2 { SdfPath("/Mat/Volume"), TfToken("out") };

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    ASSERT_EQ(1u, root->parameters.count("edf"));
    EXPECT_EQ(VtValue(GfVec3f(0.25f, 0.5f, 0.75f)), root->parameters.at("edf").value);
    const auto terminal = translation.network.terminals.find("volume");
    ASSERT_TRUE(terminal != translation.network.terminals.end());
    const MtlxNode& volume = translation.network.nodes.at(terminal->second.node);
    EXPECT_EQ("BaseVolume", volume.nodeDef);
    ASSERT_EQ(1u, volume.parameters.count("emission_color"));
    EXPECT_EQ(VtValue(GfVec3f(0.25f, 0.5f, 0.75f)), volume.parameters.at("emission_color").value);
}

TEST(MtlxMoonRayBackend, VolumeWeightedEmissionKeepsItsIntensityApart)
{
    HdMaterialNetwork2 network;
    addUniformEdf(network, "Glow", GfVec3f(0.5f, 0.25f, 1.f));
    addNode(network, "Scaled", "ND_multiply_edfF").parameters[TfToken("in2")] = VtValue(3.f);
    addNode(network, "Volume", "ND_volume");
    connect(network, "Glow", "out", "Scaled", "in1");
    connect(network, "Scaled", "out", "Volume", "edf");
    network.terminals[TfToken("volume")] = HdMaterialConnection2 { SdfPath("/Mat/Volume"), TfToken("out") };

    const MtlxTranslation translation = translateWith(network, emissionClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode& volume = translation.network.nodes.at(translation.network.terminals.at("volume").node);
    EXPECT_EQ(VtValue(GfVec3f(0.5f, 0.25f, 1.f)), volume.parameters.at("emission_color").value);
    EXPECT_EQ(VtValue(3.f), volume.parameters.at("emission_intensity").value);
}

TEST(MtlxMoonRayBackend, TintedDielectricUnderASurfaceTranslatesWithATintNote)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    HdMaterialNode2& glass = addNode(network, "Glass", "ND_dielectric_bsdf");
    glass.parameters[TfToken("tint")] = VtValue(GfVec3f(0.2f, 0.6f, 0.9f));
    connect(network, "Glass", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ("ND_surface", root->nodeDef);
    EXPECT_EQ(1, countApproximations(translation, "ND_dielectric_bsdf", "tint"));
}

namespace {
std::set<std::string>
artisticIorClasses()
{
    std::set<std::string> classes = closureClasses();
    classes.insert("ND_artistic_ior");
    return classes;
}

int
outputOf(const MtlxNode& map)
{
    const auto output = map.parameters.find("output");
    if (output == map.parameters.end() || !output->second.value.IsHolding<int>()) {
        return -1;
    }
    return output->second.value.UncheckedGet<int>();
}

HdMaterialNetwork2
conductorOfArtisticIor()
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    HdMaterialNode2& artistic = addNode(network, "Artistic", "ND_artistic_ior");
    artistic.parameters[TfToken("reflectivity")] = VtValue(GfVec3f(0.9f, 0.6f, 0.3f));
    artistic.parameters[TfToken("edge_color")] = VtValue(GfVec3f(1.f, 0.9f, 0.7f));
    addNode(network, "Metal", "ND_conductor_bsdf");
    connect(network, "Metal", "out", "Surface", "bsdf");
    return network;
}
} // anon namespace

TEST(MtlxMoonRayBackend, ArtisticIorFeedingBothConductorInputsBecomesTwoMapsBoundByName)
{
    HdMaterialNetwork2 network = conductorOfArtisticIor();
    connect(network, "Artistic", "ior", "Metal", "ior");
    connect(network, "Artistic", "extinction", "Metal", "extinction");

    const MtlxTranslation translation = translateWith(network, artisticIorClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(2, countNodes(translation, "ND_artistic_ior"));
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* metal = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, metal);
    EXPECT_EQ("ND_conductor_bsdf", metal->nodeDef);
    const struct {
        const char* input;
        int output;
    } bindings[] = { { "ior", 0 }, { "extinction", 1 } };
    for (const auto& binding : bindings) {
        SCOPED_TRACE(binding.input);
        const MtlxNode* map = upstreamOf(translation, *metal, binding.input);
        ASSERT_NE(nullptr, map);
        EXPECT_EQ("ND_artistic_ior", map->nodeDef);
        EXPECT_EQ(binding.output, outputOf(*map));
        ASSERT_EQ(1u, map->parameters.count("reflectivity"));
        ASSERT_EQ(1u, map->parameters.count("edge_color"));
        EXPECT_EQ(VtValue(GfVec3f(0.9f, 0.6f, 0.3f)), map->parameters.at("reflectivity").value);
        EXPECT_EQ(VtValue(GfVec3f(1.f, 0.9f, 0.7f)), map->parameters.at("edge_color").value);
    }
    EXPECT_NE(metal->connections.at("ior").node, metal->connections.at("extinction").node);
}

TEST(MtlxMoonRayBackend, ArtisticIorReadOnlyForItsExtinctionBecomesOneMap)
{
    HdMaterialNetwork2 network = conductorOfArtisticIor();
    addNode(network, "Tint", "ND_noise3d_vector3");
    connect(network, "Tint", "out", "Artistic", "reflectivity");
    connect(network, "Artistic", "extinction", "Metal", "extinction");

    const MtlxTranslation translation = translateWith(network, artisticIorClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countNodes(translation, "ND_artistic_ior"));
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* metal = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, metal);
    EXPECT_EQ(nullptr, upstreamOf(translation, *metal, "ior"));
    const MtlxNode* map = upstreamOf(translation, *metal, "extinction");
    ASSERT_NE(nullptr, map);
    EXPECT_EQ(1, outputOf(*map));
    const MtlxNode* tint = upstreamOf(translation, *map, "reflectivity");
    ASSERT_NE(nullptr, tint);
    EXPECT_EQ("ND_noise3d_vector3", tint->nodeDef);
}

TEST(MtlxMoonRayBackend, MixOfAnOpenPbrSurfaceAndAClosureSurfaceTranslates)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_mix_surfaceshader");
    addNode(network, "Pbr", "ND_open_pbr_surface_surfaceshader");
    addNode(network, "Closures", "ND_surface");
    addNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Amount", "ND_noise3d_float");
    connect(network, "Diffuse", "out", "Closures", "bsdf");
    connect(network, "Pbr", "out", "Surface", "fg");
    connect(network, "Closures", "out", "Surface", "bg");
    connect(network, "Amount", "out", "Surface", "mix");

    const MtlxTranslation translation = translateWith(network, closureClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* mix = materialOf(translation);
    ASSERT_NE(nullptr, mix);
    EXPECT_EQ("ND_mix_surfaceshader", mix->nodeDef);
    const MtlxNode* pbr = upstreamOf(translation, *mix, "fg");
    ASSERT_NE(nullptr, pbr);
    EXPECT_EQ(kMtlxMoonRayMaterial, pbr->nodeDef);
    const MtlxNode* closures = upstreamOf(translation, *mix, "bg");
    ASSERT_NE(nullptr, closures);
    EXPECT_EQ("ND_surface", closures->nodeDef);
    const MtlxNode* diffuse = upstreamOf(translation, *closures, "bsdf");
    ASSERT_NE(nullptr, diffuse);
    EXPECT_EQ("ND_oren_nayar_diffuse_bsdf", diffuse->nodeDef);
    const MtlxNode* amount = upstreamOf(translation, *mix, "mix");
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_noise3d_float", amount->nodeDef);
}

namespace {
bool
listedUnsupported(const std::string& nodeDef,
                  std::string* reason)
{
    for (const MtlxMoonRayUnsupportedSurface& surface : mtlxMoonRayUnsupportedSurfaces()) {
        if (nodeDef == surface.nodeDef) {
            *reason = surface.reason;
            return true;
        }
    }
    return false;
}

std::set<std::string>
combinerClasses()
{
    std::set<std::string> classes = closureClasses();
    const std::set<std::string> emission = emissionClasses();
    classes.insert(emission.begin(), emission.end());
    return classes;
}
} // anon namespace

TEST(MtlxMoonRayBackend, LamaMixBsdfInlinesToAMixOfItsMaterials)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Metal", "ND_conductor_bsdf");
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Combine", "ND_lama_mix_bsdf");
    connect(network, "Diffuse", "out", "Combine", "material1");
    connect(network, "Metal", "out", "Combine", "material2");
    connect(network, "Amount", "out", "Combine", "mix");
    connect(network, "Combine", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ("ND_surface", root->nodeDef);
    const MtlxNode* mix = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, mix);
    EXPECT_EQ("ND_mix_bsdf", mix->nodeDef);
    const MtlxNode* fg = upstreamOf(translation, *mix, "fg");
    const MtlxNode* bg = upstreamOf(translation, *mix, "bg");
    const MtlxNode* amount = upstreamOf(translation, *mix, "mix");
    ASSERT_NE(nullptr, fg);
    ASSERT_NE(nullptr, bg);
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_conductor_bsdf", fg->nodeDef);
    EXPECT_EQ("ND_oren_nayar_diffuse_bsdf", bg->nodeDef);
    EXPECT_EQ("ND_noise3d_float", amount->nodeDef);
}

TEST(MtlxMoonRayBackend, LamaAddBsdfInlinesToASumOfWeightedMaterials)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Metal", "ND_conductor_bsdf");
    addNode(network, "Weight", "ND_noise3d_float");
    addNode(network, "Combine", "ND_lama_add_bsdf");
    connect(network, "Diffuse", "out", "Combine", "material1");
    connect(network, "Metal", "out", "Combine", "material2");
    connect(network, "Weight", "out", "Combine", "weight1");
    connect(network, "Weight", "out", "Combine", "weight2");
    connect(network, "Combine", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* sum = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, sum);
    EXPECT_EQ("ND_add_bsdf", sum->nodeDef);
    const struct {
        const char* input;
        const char* material;
    } sides[] = { { "in1", "ND_oren_nayar_diffuse_bsdf" }, { "in2", "ND_conductor_bsdf" } };
    for (const auto& side : sides) {
        SCOPED_TRACE(side.input);
        const MtlxNode* weighted = upstreamOf(translation, *sum, side.input);
        ASSERT_NE(nullptr, weighted);
        EXPECT_EQ("ND_multiply_bsdfF", weighted->nodeDef);
        const MtlxNode* material = upstreamOf(translation, *weighted, "in1");
        const MtlxNode* weight = upstreamOf(translation, *weighted, "in2");
        ASSERT_NE(nullptr, material);
        ASSERT_NE(nullptr, weight);
        EXPECT_EQ(side.material, material->nodeDef);
        EXPECT_EQ("ND_noise3d_float", weight->nodeDef);
    }
}

TEST(MtlxMoonRayBackend, LamaLayerBsdfInlinesToALayerOverItsBase)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Coat", "ND_dielectric_bsdf").parameters[TfToken("scatter_mode")] = VtValue(std::string("R"));
    addNode(network, "Diffuse", "ND_oren_nayar_diffuse_bsdf");
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Combine", "ND_lama_layer_bsdf");
    connect(network, "Coat", "out", "Combine", "materialTop");
    connect(network, "Diffuse", "out", "Combine", "materialBase");
    connect(network, "Amount", "out", "Combine", "topMix");
    connect(network, "Combine", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* layer = upstreamOf(translation, *root, "bsdf");
    ASSERT_NE(nullptr, layer);
    EXPECT_EQ("ND_layer_bsdf", layer->nodeDef);
    const MtlxNode* top = upstreamOf(translation, *layer, "top");
    const MtlxNode* base = upstreamOf(translation, *layer, "base");
    ASSERT_NE(nullptr, top);
    ASSERT_NE(nullptr, base);
    EXPECT_EQ("ND_multiply_bsdfF", top->nodeDef);
    EXPECT_EQ("ND_oren_nayar_diffuse_bsdf", base->nodeDef);
    const MtlxNode* coat = upstreamOf(translation, *top, "in1");
    const MtlxNode* amount = upstreamOf(translation, *top, "in2");
    ASSERT_NE(nullptr, coat);
    ASSERT_NE(nullptr, amount);
    EXPECT_EQ("ND_dielectric_bsdf", coat->nodeDef);
    EXPECT_EQ("ND_noise3d_float", amount->nodeDef);
}

TEST(MtlxMoonRayBackend, LamaMixEdfInlinesToAColourMix)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "Warm", GfVec3f(1.f, 0.5f, 0.f));
    addUniformEdf(network, "Cool", GfVec3f(0.f, 0.25f, 1.f));
    addNode(network, "Amount", "ND_noise3d_float");
    addNode(network, "Combine", "ND_lama_mix_edf");
    connect(network, "Warm", "out", "Combine", "material1");
    connect(network, "Cool", "out", "Combine", "material2");
    connect(network, "Amount", "out", "Combine", "mix");
    connect(network, "Combine", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* mix = upstreamOf(translation, *root, "edf");
    ASSERT_NE(nullptr, mix);
    EXPECT_EQ("ND_mix_color3", mix->nodeDef);
    ASSERT_EQ(1u, mix->parameters.count("fg"));
    ASSERT_EQ(1u, mix->parameters.count("bg"));
    EXPECT_EQ(VtValue(GfVec3f(0.f, 0.25f, 1.f)), mix->parameters.at("fg").value);
    EXPECT_EQ(VtValue(GfVec3f(1.f, 0.5f, 0.f)), mix->parameters.at("bg").value);
}

TEST(MtlxMoonRayBackend, LamaAddEdfInlinesToASumOfWeightedColours)
{
    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addUniformEdf(network, "A", GfVec3f(0.5f, 0.f, 0.f));
    addUniformEdf(network, "B", GfVec3f(0.f, 0.5f, 0.f));
    addNode(network, "Weight", "ND_noise3d_float");
    addNode(network, "Combine", "ND_lama_add_edf");
    connect(network, "A", "out", "Combine", "material1");
    connect(network, "B", "out", "Combine", "material2");
    connect(network, "Weight", "out", "Combine", "weight1");
    connect(network, "Weight", "out", "Combine", "weight2");
    connect(network, "Combine", "out", "Surface", "edf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* root = materialOf(translation);
    ASSERT_NE(nullptr, root);
    const MtlxNode* sum = upstreamOf(translation, *root, "edf");
    ASSERT_NE(nullptr, sum);
    EXPECT_EQ("ND_add_color3", sum->nodeDef);
    for (const char* input : { "in1", "in2" }) {
        SCOPED_TRACE(input);
        const MtlxNode* weighted = upstreamOf(translation, *sum, input);
        ASSERT_NE(nullptr, weighted);
        EXPECT_EQ("ND_multiply_color3FA", weighted->nodeDef);
        const MtlxNode* weight = upstreamOf(translation, *weighted, "in2");
        ASSERT_NE(nullptr, weight);
        EXPECT_EQ("ND_noise3d_float", weight->nodeDef);
    }
}

TEST(MtlxMoonRayBackend, LamaCombinersAreNotListedUnsupported)
{
    for (const char* combiner : { "ND_lama_mix_bsdf", "ND_lama_mix_edf", "ND_lama_add_bsdf", "ND_lama_add_edf", "ND_lama_layer_bsdf" }) {
        SCOPED_TRACE(combiner);
        std::string reason;
        EXPECT_FALSE(listedUnsupported(combiner, &reason)) << reason;
        EXPECT_FALSE(mtlxMoonRayBackend(combinerClasses())->mapsDirectly(combiner));
    }
}

TEST(MtlxMoonRayBackend, LamaGeneralizedSchlickFailsNamingTheMissingLayerVdf)
{
    std::string reason;
    ASSERT_TRUE(listedUnsupported("ND_lama_generalized_schlick", &reason));
    EXPECT_NE(std::string::npos, reason.find("ND_layer_vdf")) << reason;

    HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    addNode(network, "Lobe", "ND_lama_generalized_schlick");
    connect(network, "Lobe", "out", "Surface", "bsdf");

    const MtlxTranslation translation = translateWith(network, combinerClasses());

    ASSERT_FALSE(translation.translated());
    EXPECT_TRUE(hasDetail(translation, reason)) << describe(translation);
}

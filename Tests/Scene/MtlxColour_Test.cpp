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

#include <cmath>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCOLOUR_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/usd/sdf/assetPath.h>
#ifdef NATRON_MTLXCOLOUR_TEST_RESTORE_EMIT
#undef NATRON_MTLXCOLOUR_TEST_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const float kTolerance = 1e-5f;
const char* const kSrgbName = "sRGB Encoded Rec.709 (sRGB)";
const char* const kRec709Name = "Linear Rec.709 (sRGB)";

OCIO_NAMESPACE::ConstConfigRcPtr
builtinConfig()
{
    return OCIO_NAMESPACE::Config::CreateFromFile("ocio://cg-config-latest");
}

std::shared_ptr<const MtlxColour>
colourFor(const std::string& workingSpace)
{
    return std::make_shared<const MtlxColour>(builtinConfig(), workingSpace);
}

void
ocioConvert(const std::string& from, const std::string& to, float* rgb)
{
    builtinConfig()->getProcessor(from.c_str(), to.c_str())->getDefaultCPUProcessor()->applyRGB(rgb);
}

MtlxBackend
surfaceBackend()
{
    MtlxBackend backend("natron_test");
    MtlxNodeMapping surface;
    surface.target = "ND_standard_surface_surfaceshader";
    surface.direct = true;
    backend.map("ND_standard_surface_surfaceshader", surface);
    MtlxNodeMapping image;
    image.target = "ND_image_color3";
    image.direct = true;
    backend.map("ND_image_color3", image);
    // The surface's default geometric properties are read through these nodes, which a backend must map.
    for (const char* geometry : { "ND_normal_vector3", "ND_tangent_vector3", "ND_texcoord_vector2" }) {
        MtlxNodeMapping node;
        node.target = geometry;
        backend.map(geometry, node);
    }
    backend.setTerminal(MtlxTerminal::Surface, "surface");
    return backend;
}

HdMaterialNetwork2
surfaceNetwork(const std::string& colourSpace)
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken("ND_standard_surface_surfaceshader");
    surface.parameters[TfToken("base_color")] = VtValue(GfVec3f(0.5f, 0.25f, 0.8f));
    if (!colourSpace.empty()) {
        surface.parameters[TfToken("colorSpace:base_color")] = VtValue(TfToken(colourSpace));
    }
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };
    return network;
}

MtlxTranslation
translateWith(HdMaterialNetwork2& network, const MtlxBackend& backend, const std::shared_ptr<const MtlxColour>& colour)
{
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(backend, MtlxLibrary::standard(), colour).translate(&networkInterface);
}

} // namespace

TEST(MtlxColour, SrgbTextureConstantConvertsLikeOcio)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("ACEScg");
    ASSERT_TRUE(colour->valid()) << colour->error();
    float rgb[3] = { 0.5f, 0.25f, 0.8f };
    float expected[3] = { 0.5f, 0.25f, 0.8f };
    ocioConvert(kSrgbName, "ACEScg", expected);
    std::string error;
    ASSERT_TRUE(colour->toWorking("srgb_texture", rgb, &error)) << error;
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], rgb[i], kTolerance);
    }
    EXPECT_GT(std::fabs(rgb[0] - 0.5f), 0.01f);
}

TEST(MtlxColour, LinRec709ConstantConvertsIntoAcesCg)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("ACEScg");
    float rgb[3] = { 0.5f, 0.25f, 0.8f };
    float expected[3] = { 0.5f, 0.25f, 0.8f };
    ocioConvert(kRec709Name, "ACEScg", expected);
    std::string error;
    ASSERT_TRUE(colour->toWorking("lin_rec709", rgb, &error)) << error;
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], rgb[i], kTolerance);
    }
    EXPECT_GT(std::fabs(rgb[1] - 0.25f), 1e-3f);
}

TEST(MtlxColour, WorkingSpaceAndEmptySpaceLeaveValueAlone)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("ACEScg");
    std::string error;
    float rgb[3] = { 0.5f, 0.25f, 0.8f };
    EXPECT_TRUE(colour->toWorking("acescg", rgb, &error)) << error;
    EXPECT_TRUE(colour->toWorking(std::string(), rgb, &error)) << error;
    EXPECT_EQ(0.5f, rgb[0]);
    EXPECT_EQ(0.25f, rgb[1]);
    EXPECT_EQ(0.8f, rgb[2]);
}

TEST(MtlxColour, MaterialXNamesResolveToConfigNames)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("ACEScg");
    EXPECT_EQ(std::string(kSrgbName), colour->resolve("srgb_texture"));
    EXPECT_EQ(std::string(kRec709Name), colour->resolve("lin_rec709"));
    EXPECT_EQ(std::string("ACEScg"), colour->resolve("acescg"));
    EXPECT_EQ(std::string("ACEScg"), colour->resolve("lin_ap1"));
    EXPECT_FALSE(colour->resolve("g22_rec709").empty());
    EXPECT_TRUE(colour->resolve("no_such_space").empty());
}

TEST(MtlxColour, UnknownSpaceFailsNamingItAndKeepsValue)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("ACEScg");
    float rgb[3] = { 0.5f, 0.25f, 0.8f };
    std::string error;
    EXPECT_FALSE(colour->toWorking("no_such_space", rgb, &error));
    EXPECT_NE(std::string::npos, error.find("no_such_space"));
    EXPECT_EQ(0.5f, rgb[0]);
    EXPECT_EQ(0.8f, rgb[2]);
}

TEST(MtlxColour, UnknownWorkingSpaceIsInvalid)
{
    const std::shared_ptr<const MtlxColour> colour = colourFor("no_such_working_space");
    EXPECT_FALSE(colour->valid());
    float rgb[3] = { 0.5f, 0.25f, 0.8f };
    std::string error;
    EXPECT_FALSE(colour->toWorking("srgb_texture", rgb, &error));
    EXPECT_NE(std::string::npos, error.find("no_such_working_space"));
}

TEST(MtlxColour, CacheKeyDependsOnWorkingSpace)
{
    EXPECT_NE(colourFor("ACEScg")->cacheKey(), colourFor(kRec709Name)->cacheKey());
    EXPECT_EQ(colourFor("ACEScg")->cacheKey(), colourFor("ACEScg")->cacheKey());
}

TEST(MtlxColourTranslator, ConstantWithColourSpaceIsConverted)
{
    HdMaterialNetwork2 network = surfaceNetwork("srgb_texture");
    const MtlxTranslation translation = translateWith(network, surfaceBackend(), colourFor("ACEScg"));
    ASSERT_TRUE(translation.translated());
    const MtlxParameter& baseColour = translation.network.nodes.at("Surface").parameters.at("base_color");
    ASSERT_TRUE(baseColour.value.IsHolding<GfVec3f>());
    const GfVec3f value = baseColour.value.UncheckedGet<GfVec3f>();
    float expected[3] = { 0.5f, 0.25f, 0.8f };
    ocioConvert(kSrgbName, "ACEScg", expected);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], value[i], kTolerance);
    }
}

TEST(MtlxColourTranslator, ConstantWithoutColourSpaceStaysInWorkingSpace)
{
    HdMaterialNetwork2 network = surfaceNetwork(std::string());
    const MtlxTranslation translation = translateWith(network, surfaceBackend(), colourFor("ACEScg"));
    ASSERT_TRUE(translation.translated());
    const VtValue& value = translation.network.nodes.at("Surface").parameters.at("base_color").value;
    ASSERT_TRUE(value.IsHolding<GfVec3f>());
    EXPECT_EQ(GfVec3f(0.5f, 0.25f, 0.8f), value.UncheckedGet<GfVec3f>());
}

TEST(MtlxColourTranslator, NoColourContextLeavesValuesAsAuthored)
{
    HdMaterialNetwork2 network = surfaceNetwork("srgb_texture");
    const MtlxTranslation translation = translateWith(network, surfaceBackend(), nullptr);
    ASSERT_TRUE(translation.translated());
    const VtValue& value = translation.network.nodes.at("Surface").parameters.at("base_color").value;
    ASSERT_TRUE(value.IsHolding<GfVec3f>());
    EXPECT_EQ(GfVec3f(0.5f, 0.25f, 0.8f), value.UncheckedGet<GfVec3f>());
}

TEST(MtlxColourTranslator, UnknownSpaceIsUntranslatableWithFallback)
{
    HdMaterialNetwork2 network = surfaceNetwork("no_such_space");
    MtlxBackend backend = surfaceBackend();
    MtlxNetwork fallback;
    MtlxNode flat;
    flat.nodeDef = "test_flat";
    fallback.nodes["Fallback"] = flat;
    fallback.terminals["surface"] = MtlxConnection { "Fallback", "out" };
    backend.setFallback(fallback);

    const MtlxTranslation translation = translateWith(network, backend, colourFor("ACEScg"));

    EXPECT_FALSE(translation.translated());
    ASSERT_EQ(1u, translation.untranslatable.size());
    EXPECT_EQ(MtlxUntranslatable::Reason::UnknownColourSpace, translation.untranslatable[0].reason);
    EXPECT_NE(std::string::npos, translation.untranslatable[0].node.find("Surface"));
    EXPECT_NE(std::string::npos, translation.untranslatable[0].detail.find("no_such_space"));
    const MtlxNetwork rendered = MtlxTranslator(backend, MtlxLibrary::standard(), colourFor("ACEScg")).renderedNetwork(translation);
    EXPECT_EQ(1u, rendered.nodes.count("Fallback"));
}

TEST(MtlxColour, NullConfigGivesAnInvalidSharedColour)
{
    const std::shared_ptr<const MtlxColour> none = MtlxColour::shared(OCIO_NAMESPACE::ConstConfigRcPtr(), "ACEScg");
    ASSERT_TRUE(none.get() != nullptr);
    EXPECT_FALSE(none->valid());
    EXPECT_EQ("no OCIO config", none->error());
    EXPECT_NE(std::string(), none->cacheKey());
    EXPECT_NE(MtlxColour(builtinConfig(), "ACEScg").cacheKey(), none->cacheKey());
    EXPECT_EQ(none, MtlxColour::shared(OCIO_NAMESPACE::ConstConfigRcPtr(), "ACEScg"));
}

TEST(MtlxColourTranslator, TaggedColourWithoutConfigIsAnErrorNamingIt)
{
    HdMaterialNetwork2 network = surfaceNetwork("srgb_texture");
    const MtlxBackend backend = surfaceBackend();

    const MtlxTranslation translation = translateWith(network, backend, MtlxColour::shared(OCIO_NAMESPACE::ConstConfigRcPtr(), "ACEScg"));

    EXPECT_FALSE(translation.translated());
    ASSERT_EQ(1u, translation.untranslatable.size());
    EXPECT_EQ(MtlxUntranslatable::Reason::UnknownColourSpace, translation.untranslatable[0].reason);
    EXPECT_NE(std::string::npos, translation.untranslatable[0].detail.find("no OCIO config"));
}

TEST(MtlxColourTranslator, UntaggedColourWithoutConfigNeedsNoConversion)
{
    HdMaterialNetwork2 network = surfaceNetwork(std::string());
    const MtlxBackend backend = surfaceBackend();

    const MtlxTranslation translation = translateWith(network, backend, MtlxColour::shared(OCIO_NAMESPACE::ConstConfigRcPtr(), "ACEScg"));

    EXPECT_TRUE(translation.untranslatable.empty());
}

TEST(MtlxColourTranslator, ImageKeepsItsSpaceAsAnOcioName)
{
    HdMaterialNetwork2 network = surfaceNetwork(std::string());
    HdMaterialNode2 image;
    image.nodeTypeId = TfToken("ND_image_color3");
    image.parameters[TfToken("file")] = VtValue(SdfAssetPath("tex.png"));
    image.parameters[TfToken("colorSpace:file")] = VtValue(TfToken("srgb_texture"));
    network.nodes[SdfPath("/Mat/Image")] = image;
    network.nodes[SdfPath("/Mat/Surface")].parameters.erase(TfToken("base_color"));
    network.nodes[SdfPath("/Mat/Surface")].inputConnections[TfToken("base_color")]
        = { HdMaterialConnection2 { SdfPath("/Mat/Image"), TfToken("out") } };

    const MtlxTranslation translation = translateWith(network, surfaceBackend(), colourFor("ACEScg"));

    ASSERT_TRUE(translation.translated());
    ASSERT_EQ(1u, translation.network.nodes.count("Image"));
    EXPECT_EQ(std::string(kSrgbName), translation.network.nodes.at("Image").parameters.at("file").colorSpace);
}

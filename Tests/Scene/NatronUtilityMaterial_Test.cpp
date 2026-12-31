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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/hio/types.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include "BaseTest.h"

#include "Engine/Nodes/Scene/LiveTextureImage.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const SdfPath kSurface("/Material/Surface");
const SdfPath kImage("/Material/Image");
const SdfPath kReader("/Material/Reader");

HdMaterialNetwork2
networkOf(const TfToken& surfaceId)
{
    HdMaterialNetwork2 network;

    network.nodes[kSurface].nodeTypeId = surfaceId;
    network.terminals[HdMaterialTerminalTokens->surface] = HdMaterialConnection2 { kSurface, TfToken("surface") };

    return network;
}

void
connect(HdMaterialNetwork2& network,
        const SdfPath& node,
        const char* input,
        const SdfPath& upstream,
        const char* output)
{
    network.nodes[node].inputConnections[TfToken(input)].push_back(HdMaterialConnection2 { upstream, TfToken(output) });
}

void
set(HdMaterialNetwork2& network,
    const SdfPath& node,
    const char* name,
    const VtValue& value)
{
    network.nodes[node].parameters[TfToken(name)] = value;
}

// A UsdUVTexture of file read through the uv primvar, driving the surface's diffuseColor.
HdMaterialNetwork2
texturedDiffuse(const std::string& file)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    network.nodes[kImage].nodeTypeId = TfToken("UsdUVTexture");
    network.nodes[kReader].nodeTypeId = TfToken("UsdPrimvarReader_float2");
    set(network, kImage, "file", VtValue(SdfAssetPath(file, file)));
    set(network, kImage, "wrapS", VtValue(TfToken("repeat")));
    set(network, kImage, "wrapT", VtValue(TfToken("mirror")));
    set(network, kImage, "scale", VtValue(GfVec4f(2.f, 2.f, 2.f, 1.f)));
    set(network, kImage, "bias", VtValue(GfVec4f(0.1f, 0.f, 0.f, 0.f)));
    set(network, kImage, "fallback", VtValue(GfVec4f(0.5f, 0.5f, 0.5f, 1.f)));
    set(network, kImage, "sourceColorSpace", VtValue(TfToken("raw")));
    set(network, kReader, "varname", VtValue(std::string("uv")));
    connect(network, kImage, "st", kReader, "result");
    connect(network, kSurface, "diffuseColor", kImage, "rgb");

    return network;
}

// A 4x4 texture whose texel in column x of row y, counted from the top of the file, is
// (80 x, 80 y, 20 (x + y) + 60, 255).
const int kTextureSize = 4;

GfVec4f
writtenTexel(int x,
             int rowFromTop)
{
    return GfVec4f(80.f * x / 255.f, 80.f * rowFromTop / 255.f, (20.f * (x + rowFromTop) + 60.f) / 255.f, 1.f);
}

bool
writeTexture(const std::string& path)
{
    std::vector<unsigned char> bytes;

    for (int y = 0; y < kTextureSize; ++y) {
        for (int x = 0; x < kTextureSize; ++x) {
            const GfVec4f texel = writtenTexel(x, y) * 255.f;

            for (int c = 0; c < 4; ++c) {
                bytes.push_back((unsigned char)std::lround(texel[c]));
            }
        }
    }

    HioImage::StorageSpec spec;

    spec.width = kTextureSize;
    spec.height = kTextureSize;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

void
expectNear(const GfVec4f& expected,
           const GfVec4f& actual,
           float tolerance,
           const std::string& where)
{
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(expected[c], actual[c], tolerance) << where << " channel " << c;
    }
}

GfVec4h
narrow(const GfVec4f& v)
{
    return GfVec4h(GfHalf(v[0]), GfHalf(v[1]), GfHalf(v[2]), GfHalf(v[3]));
}

GfVec4f
widen(const GfVec4h& v)
{
    return GfVec4f(float(v[0]), float(v[1]), float(v[2]), float(v[3]));
}

// v as a texture that stores half holds it.
GfVec4f
halfRounded(const GfVec4f& v)
{
    return widen(narrow(v));
}

// A triangle whose texture coordinates equal its barycentrics, emitting the texture bound to it.
struct EmittedTexture {
    explicit EmittedTexture(const std::string& asset,
                            const GfVec4f& fallback = GfVec4f(0.f, 0.f, 0.f, 1.f))
    {
        UtilityTextureRef texture;

        texture.asset = asset;
        texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;
        texture.wrapS = UtilityTextureRef::eWrapClamp;
        texture.wrapT = UtilityTextureRef::eWrapClamp;
        texture.fallback = fallback;

        UtilityMaterialDesc material;

        material.diffuseColor = GfVec3f(0.f);
        material.textureRefs.push_back(texture);
        material.textures[UtilityMaterialDesc::eSlotEmissiveColor] = 0;

        id = scene.addGeometry(SdfPath("/Triangle"), 3);
        scene.setTopology(id,
                          VtVec3fArray { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) },
                          VtVec3iArray { GfVec3i(0, 1, 2) });
        scene.setInstances(id, { GfMatrix4d(1.) });
        scene.setSt(id, true, UtilityScene::eColorBindingVertex, VtVec2fArray { GfVec2f(0.f, 0.f), GfVec2f(1.f, 0.f), GfVec2f(0.f, 1.f) });
        scene.setMaterial(SdfPath("/Material"), std::make_shared<const UtilityMaterialDesc>(material));
        scene.setMaterialId(id, SdfPath("/Material"));
    }

    // The colour the kernel shades at texture coordinates (s, t), seen through a window of the given
    // width and height.
    GfVec4f shade(float s,
                  float t,
                  int window = 1024)
    {
        tables.update(scene.snapshot());

        GfFrustum frustum;

        frustum.SetPerspective(45., 1., 1., 100.);

        const std::vector<float> rays = { 0.f, 0.f, 1.f, 0.f, 0.f, -1.f, 0.f, 10.f, 0.5f };
        const std::vector<float> hitSurface = { 1.f, s, t };
        const std::vector<std::uint32_t> hitIds = { 0u, 0u, 0u };
        float color[4] = { -1.f, -1.f, -1.f, -1.f };
        float depth = -1.f;
        std::int32_t primId = -1;
        std::int32_t instanceId = -1;
        KernelShadeBuffers buffers = tables.buffers();

        buffers.rays = rays.data();
        buffers.hitSurface = hitSurface.data();
        buffers.hitIds = hitIds.data();
        buffers.colorOut = color;
        buffers.depthOut = &depth;
        buffers.primIdOut = &primId;
        buffers.instanceIdOut = &instanceId;

        WavefrontFrame frame;

        frame.worldToView = frustum.ComputeViewMatrix();
        frame.projection = frustum.ComputeProjectionMatrix();
        // By default a pixel is far smaller than a texel, so the lookups read the full-size level.
        frame.window.width = window;
        frame.window.height = window;
        runShadeSurfaceKernel(makeShadeParams(frame, 1), buffers);

        return GfVec4f(color[0], color[1], color[2], color[3]);
    }

    UtilityScene scene;
    UtilityScene::GeometryId id = 0;
    WavefrontShadeTables tables;
};

// x / (width - 1) in red and y / (height - 1) in green, y counted from the bottom as Natron does.
LiveTextureBufferConstPtr
makeGradient(int width,
             int height)
{
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(width, height);

    if (!buffer) {
        return buffer;
    }
    for (int y = 0; y < height; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < width; ++x) {
            row[4 * x + 0] = (float)x / (float)(width - 1);
            row[4 * x + 1] = (float)y / (float)(height - 1);
            row[4 * x + 2] = 0.25f;
            row[4 * x + 3] = 1.f;
        }
    }

    return buffer;
}
} // anon namespace

TEST(NatronUtilityMaterial, PreviewSurfaceConstantsLandInTheRecord)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    set(network, kSurface, "diffuseColor", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)));
    set(network, kSurface, "emissiveColor", VtValue(GfVec3f(1.f, 0.5f, 0.25f)));
    set(network, kSurface, "specularColor", VtValue(GfVec3f(0.4f, 0.5f, 0.6f)));
    set(network, kSurface, "useSpecularWorkflow", VtValue(1));
    set(network, kSurface, "metallic", VtValue(0.7f));
    set(network, kSurface, "roughness", VtValue(0.3f));
    set(network, kSurface, "clearcoat", VtValue(0.2f));
    set(network, kSurface, "clearcoatRoughness", VtValue(0.05f));
    set(network, kSurface, "opacity", VtValue(0.4f));
    set(network, kSurface, "opacityThreshold", VtValue(0.25f));
    set(network, kSurface, "ior", VtValue(1.3f));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_EQ(GfVec3f(0.1f, 0.2f, 0.3f), desc.diffuseColor);
    EXPECT_FALSE(desc.diffuseFromDisplayColor);
    EXPECT_TRUE(desc.textureRefs.empty());

    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Mesh"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Material"), std::make_shared<const UtilityMaterialDesc>(desc));
    scene.setMaterialId(id, SdfPath("/Material"));

    WavefrontShadeTables tables;

    tables.update(scene.snapshot());

    const KernelShadeBuffers buffers = tables.buffers();

    // The first record is what geometry without a material shades with.
    ASSERT_EQ(2u, buffers.materialCount);
    EXPECT_EQ(1u, buffers.geometries[0].materialIndex);

    const KernelMaterialRecord& record = buffers.materials[1];

    EXPECT_FLOAT_EQ(0.1f, record.diffuseColor[0]);
    EXPECT_FLOAT_EQ(0.3f, record.diffuseColor[2]);
    EXPECT_FLOAT_EQ(1.f, record.emissiveColor[0]);
    EXPECT_FLOAT_EQ(0.25f, record.emissiveColor[2]);
    EXPECT_FLOAT_EQ(0.6f, record.specularColor[2]);
    EXPECT_FLOAT_EQ(1.f, record.specularColor[3]);
    EXPECT_FLOAT_EQ(0.7f, record.surface[0]);
    EXPECT_FLOAT_EQ(0.3f, record.surface[1]);
    EXPECT_FLOAT_EQ(0.2f, record.surface[2]);
    EXPECT_FLOAT_EQ(0.05f, record.surface[3]);
    EXPECT_FLOAT_EQ(0.4f, record.coverage[0]);
    EXPECT_FLOAT_EQ(0.25f, record.coverage[1]);
    EXPECT_FLOAT_EQ(1.3f, record.coverage[2]);
    EXPECT_EQ((std::uint32_t)UtilityMaterialDesc::eKindPreviewSurface, record.kind[0]);
    EXPECT_EQ(0u, record.kind[2]);
    for (int slot = 0; slot < UtilityMaterialDesc::eSlotCount; ++slot) {
        EXPECT_EQ(-1, record.textures[slot]) << slot;
    }
    EXPECT_EQ(kKernelMaterialDiffuseFromDisplayColor | kKernelMaterialOpacityFromDisplayOpacity, buffers.materials[0].kind[2]);
}

TEST(NatronUtilityMaterial, PresenceOpacityIsFlaggedAndTransparentIsNot)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    set(network, kSurface, "opacity", VtValue(0.5f));
    EXPECT_FALSE(utilityMaterialFromNetwork(network).opacityPresence) << "transparent is the default mode";
    set(network, kSurface, "opacityMode", VtValue(TfToken("transparent")));
    EXPECT_FALSE(utilityMaterialFromNetwork(network).opacityPresence);
    set(network, kSurface, "opacityMode", VtValue(TfToken("presence")));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_TRUE(desc.opacityPresence);

    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Mesh"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Material"), std::make_shared<const UtilityMaterialDesc>(desc));
    scene.setMaterialId(id, SdfPath("/Material"));

    WavefrontShadeTables tables;

    tables.update(scene.snapshot());

    const KernelShadeBuffers buffers = tables.buffers();

    ASSERT_EQ(2u, buffers.materialCount);
    EXPECT_EQ(kKernelMaterialOpacityPresence, buffers.materials[1].kind[2]);
    EXPECT_EQ(0u, buffers.materials[0].kind[2] & kKernelMaterialOpacityPresence);
}

TEST(NatronUtilityMaterial, ATextureDrivenDiffuseGetsASlot)
{
    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(texturedDiffuse("/textures/wood.png"));

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    ASSERT_EQ(1u, desc.textureRefs.size());
    EXPECT_EQ(0, desc.textures[UtilityMaterialDesc::eSlotDiffuseColor]);
    EXPECT_EQ(-1, desc.textures[UtilityMaterialDesc::eSlotEmissiveColor]);

    const UtilityTextureRef& texture = desc.textureRefs[0];

    EXPECT_EQ("/textures/wood.png", texture.asset);
    EXPECT_EQ(UtilityTextureRef::eWrapRepeat, texture.wrapS);
    EXPECT_EQ(UtilityTextureRef::eWrapMirror, texture.wrapT);
    EXPECT_EQ(GfVec4f(2.f, 2.f, 2.f, 1.f), texture.scale);
    EXPECT_EQ(GfVec4f(0.1f, 0.f, 0.f, 0.f), texture.bias);
    EXPECT_EQ(GfVec4f(0.5f, 0.5f, 0.5f, 1.f), texture.fallback);
    EXPECT_EQ(UtilityTextureRef::eColorSpaceRaw, texture.colorSpace);
    EXPECT_EQ(0, texture.firstChannel);
    EXPECT_EQ("uv", texture.primvar);
    EXPECT_EQ("uv", desc.stPrimvar());
    EXPECT_TRUE(desc.readsTextureCoordinates());
}

TEST(NatronUtilityMaterial, ATransform2dBeforeTheTextureIsFolded)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");
    const SdfPath transform("/Material/Transform");

    network.nodes[kImage].inputConnections.clear();
    network.nodes[transform].nodeTypeId = TfToken("UsdTransform2d");
    set(network, transform, "scale", VtValue(GfVec2f(2.f, 3.f)));
    set(network, transform, "translation", VtValue(GfVec2f(0.5f, 0.25f)));
    set(network, transform, "rotation", VtValue(90.f));
    connect(network, transform, "in", kReader, "result");
    connect(network, kImage, "st", transform, "result");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    ASSERT_EQ(1u, desc.textureRefs.size());
    EXPECT_EQ(GfVec2f(2.f, 3.f), desc.textureRefs[0].uvScale);
    EXPECT_EQ(GfVec2f(0.5f, 0.25f), desc.textureRefs[0].uvTranslation);
    EXPECT_FLOAT_EQ(90.f, desc.textureRefs[0].uvRotationDegrees);
    EXPECT_EQ("uv", desc.textureRefs[0].primvar);
}

TEST(NatronUtilityMaterial, AMaterialXNetworkIsUnsupported)
{
    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(networkOf(TfToken("ND_standard_surface_surfaceshader")));

    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, desc.kind);
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("ND_standard_surface_surfaceshader")) << desc.unsupportedReason;
}

TEST(NatronUtilityMaterial, AnUnknownNodeFeedingAPreviewSurfaceMakesItUnsupported)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));
    const SdfPath noise("/Material/Noise");

    network.nodes[noise].nodeTypeId = TfToken("ND_noise3d_color3");
    connect(network, kSurface, "diffuseColor", noise, "out");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, desc.kind);
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("ND_noise3d_color3")) << desc.unsupportedReason;
}

TEST(NatronUtilityMaterial, ANetworkWithoutASurfaceIsUnsupported)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    network.terminals.clear();
    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, utilityMaterialFromNetwork(network).kind);
}

TEST(NatronUtilityMaterial, DisplayColorReadersFlagTheirInputs)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));
    const SdfPath color("/Material/Color");
    const SdfPath opacity("/Material/Opacity");

    network.nodes[color].nodeTypeId = TfToken("UsdPrimvarReader_float3");
    network.nodes[opacity].nodeTypeId = TfToken("UsdPrimvarReader_float");
    set(network, color, "varname", VtValue(TfToken("displayColor")));
    set(network, opacity, "varname", VtValue(std::string("displayOpacity")));
    connect(network, kSurface, "emissiveColor", color, "result");
    connect(network, kSurface, "opacity", opacity, "result");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_TRUE(desc.emissiveFromDisplayColor);
    EXPECT_FALSE(desc.diffuseFromDisplayColor);
    EXPECT_TRUE(desc.opacityFromDisplayOpacity);
    EXPECT_EQ(GfVec3f(0.f), desc.emissiveColor);
    EXPECT_FLOAT_EQ(0.f, desc.opacity);
}

namespace {
// The colour shaded straight on to a triangle bound to desc, whose constant colours are colors.
GfVec4f
shadeTriangle(const UtilityMaterialDesc& desc,
              const GfVec4f& colors,
              bool hasDisplayColor,
              bool hasDisplayOpacity)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Mesh"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { colors }, hasDisplayColor, hasDisplayOpacity);
    scene.setMaterial(SdfPath("/Material"), std::make_shared<const UtilityMaterialDesc>(desc));
    scene.setMaterialId(id, SdfPath("/Material"));

    WavefrontShadeTables tables;

    tables.update(scene.snapshot());

    GfFrustum frustum;

    frustum.SetPerspective(45., 1., 1., 100.);

    const std::vector<float> rays = { 0.f, 0.f, 1.f, 0.f, 0.f, -1.f, 0.f, 10.f, 0.5f };
    const std::vector<float> hitSurface = { 1.f, 0.25f, 0.25f };
    const std::vector<std::uint32_t> hitIds = { 0u, 0u, 0u };
    float color[4] = { -1.f, -1.f, -1.f, -1.f };
    float depth = -1.f;
    std::int32_t primId = -1;
    std::int32_t instanceId = -1;
    KernelShadeBuffers buffers = tables.buffers();

    buffers.rays = rays.data();
    buffers.hitSurface = hitSurface.data();
    buffers.hitIds = hitIds.data();
    buffers.colorOut = color;
    buffers.depthOut = &depth;
    buffers.primIdOut = &primId;
    buffers.instanceIdOut = &instanceId;

    WavefrontFrame frame;

    frame.worldToView = frustum.ComputeViewMatrix();
    frame.projection = frustum.ComputeProjectionMatrix();
    frame.window.width = 64;
    frame.window.height = 64;
    runShadeSurfaceKernel(makeShadeParams(frame, 1), buffers);

    return GfVec4f(color[0], color[1], color[2], color[3]);
}
} // anon namespace

TEST(NatronUtilityMaterial, DisplayColorReadersShadeTheirFallbackWhereThePrimvarIsMissing)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));
    const SdfPath color("/Material/Color");
    const SdfPath opacity("/Material/Opacity");

    network.nodes[color].nodeTypeId = TfToken("UsdPrimvarReader_float3");
    network.nodes[opacity].nodeTypeId = TfToken("UsdPrimvarReader_float");
    set(network, color, "varname", VtValue(TfToken("displayColor")));
    set(network, color, "fallback", VtValue(GfVec3f(0.25f, 0.5f, 0.75f)));
    set(network, opacity, "varname", VtValue(TfToken("displayOpacity")));
    set(network, opacity, "fallback", VtValue(1.f));
    set(network, kSurface, "diffuseColor", VtValue(GfVec3f(0.f)));
    connect(network, kSurface, "emissiveColor", color, "result");
    connect(network, kSurface, "opacity", opacity, "result");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_TRUE(desc.emissiveFromDisplayColor);
    EXPECT_EQ(GfVec3f(0.25f, 0.5f, 0.75f), desc.emissiveColor);
    EXPECT_FLOAT_EQ(1.f, desc.opacity);

    const GfVec4f red(1.f, 0.f, 0.f, 0.f);
    const GfVec4f missing = shadeTriangle(desc, red, false, false);

    EXPECT_NEAR(0.25f, missing[0], 1e-6f);
    EXPECT_NEAR(0.5f, missing[1], 1e-6f);
    EXPECT_NEAR(0.75f, missing[2], 1e-6f);
    EXPECT_NEAR(1.f, missing[3], 1e-6f);

    const GfVec4f present = shadeTriangle(desc, red, true, false);

    EXPECT_NEAR(1.f, present[0], 1e-6f);
    EXPECT_NEAR(0.f, present[1], 1e-6f);
    EXPECT_NEAR(0.f, present[2], 1e-6f);
    EXPECT_NEAR(1.f, present[3], 1e-6f);
}

TEST(NatronUtilityMaterial, AReaderOfAnyOtherPrimvarMakesTheMaterialUnsupported)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));
    const SdfPath tint("/Material/Tint");

    network.nodes[tint].nodeTypeId = TfToken("UsdPrimvarReader_float3");
    set(network, tint, "varname", VtValue(std::string("tint")));
    connect(network, kSurface, "diffuseColor", tint, "result");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, desc.kind);
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("tint")) << desc.unsupportedReason;
}

TEST(NatronUtilityMaterial, TexturesReadingTwoTextureCoordinateSetsAreUnsupported)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");
    const SdfPath second("/Material/Second");
    const SdfPath secondReader("/Material/SecondReader");

    network.nodes[second].nodeTypeId = TfToken("UsdUVTexture");
    network.nodes[secondReader].nodeTypeId = TfToken("UsdPrimvarReader_float2");
    set(network, second, "file", VtValue(SdfAssetPath("/textures/glow.png", "/textures/glow.png")));
    set(network, secondReader, "varname", VtValue(std::string("st1")));
    connect(network, second, "st", secondReader, "result");
    connect(network, kSurface, "emissiveColor", second, "rgb");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, desc.kind);
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("st1")) << desc.unsupportedReason;
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("uv")) << desc.unsupportedReason;
}

TEST(NatronUtilityMaterial, TwoTexturesReadingOneTextureCoordinateSetAreSupported)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");
    const SdfPath second("/Material/Second");

    network.nodes[second].nodeTypeId = TfToken("UsdUVTexture");
    set(network, second, "file", VtValue(SdfAssetPath("/textures/glow.png", "/textures/glow.png")));
    connect(network, second, "st", kReader, "result");
    connect(network, kSurface, "emissiveColor", second, "rgb");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_EQ(2u, desc.textureRefs.size());
}

const SdfPath kDisplacementShader("/Material/Displacement");

// A UsdPreviewSurface at the displacement terminal.
void
addDisplacementTerminal(HdMaterialNetwork2& network)
{
    network.nodes[kDisplacementShader].nodeTypeId = TfToken("UsdPreviewSurface");
    network.terminals[HdMaterialTerminalTokens->displacement] = HdMaterialConnection2 { kDisplacementShader, TfToken("displacement") };
}

TEST(NatronUtilityMaterial, AConstantDisplacementComesFromTheDisplacementTerminal)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    addDisplacementTerminal(network);
    set(network, kDisplacementShader, "displacement", VtValue(0.25f));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_FLOAT_EQ(0.25f, desc.displacement);
    EXPECT_FALSE(desc.displacementTexture.has_value());
    EXPECT_TRUE(desc.textureRefs.empty());
}

TEST(NatronUtilityMaterial, ADisplacementTextureKeepsItsChannelScaleBiasWrapAndTransform)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));
    const SdfPath transform("/Material/Transform");

    addDisplacementTerminal(network);
    network.nodes[kImage].nodeTypeId = TfToken("UsdUVTexture");
    network.nodes[kReader].nodeTypeId = TfToken("UsdPrimvarReader_float2");
    network.nodes[transform].nodeTypeId = TfToken("UsdTransform2d");
    set(network, kImage, "file", VtValue(SdfAssetPath("/textures/height.<UDIM>.exr", "/textures/height.<UDIM>.exr")));
    set(network, kImage, "wrapS", VtValue(TfToken("clamp")));
    set(network, kImage, "wrapT", VtValue(TfToken("mirror")));
    set(network, kImage, "scale", VtValue(GfVec4f(0.5f)));
    set(network, kImage, "bias", VtValue(GfVec4f(-0.25f)));
    set(network, kImage, "fallback", VtValue(GfVec4f(0.75f)));
    set(network, kReader, "varname", VtValue(std::string("uv")));
    set(network, transform, "scale", VtValue(GfVec2f(2.f, 3.f)));
    connect(network, transform, "in", kReader, "result");
    connect(network, kImage, "st", transform, "result");
    connect(network, kDisplacementShader, "displacement", kImage, "g");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    ASSERT_TRUE(desc.displacementTexture.has_value());
    // Only the host reads it, so the device's bindings leave it out.
    EXPECT_TRUE(desc.textureRefs.empty());

    const UtilityTextureRef& texture = *desc.displacementTexture;

    EXPECT_EQ("/textures/height.<UDIM>.exr", texture.asset);
    EXPECT_EQ(1, texture.firstChannel);
    EXPECT_EQ(GfVec4f(0.5f), texture.scale);
    EXPECT_EQ(GfVec4f(-0.25f), texture.bias);
    EXPECT_EQ(GfVec4f(0.75f), texture.fallback);
    EXPECT_EQ(UtilityTextureRef::eWrapClamp, texture.wrapS);
    EXPECT_EQ(UtilityTextureRef::eWrapMirror, texture.wrapT);
    EXPECT_EQ(GfVec2f(2.f, 3.f), texture.uvScale);
    EXPECT_EQ("uv", texture.primvar);
    EXPECT_EQ("uv", desc.stPrimvar());
    EXPECT_TRUE(desc.readsTextureCoordinates());
    for (int slot = 0; slot < UtilityMaterialDesc::eSlotCount; ++slot) {
        EXPECT_EQ(-1, desc.textures[slot]);
    }
}

TEST(NatronUtilityMaterial, ASurfaceOnlyNetworkHasNoDisplacement)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");

    set(network, kSurface, "displacement", VtValue(0.5f));

    UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_FLOAT_EQ(0.f, desc.displacement);
    EXPECT_FALSE(desc.displacementTexture.has_value());

    connect(network, kSurface, "displacement", kImage, "r");
    desc = utilityMaterialFromNetwork(network);
    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_FLOAT_EQ(0.f, desc.displacement);
    EXPECT_FALSE(desc.displacementTexture.has_value());
}

TEST(NatronUtilityMaterial, ADisplacementTextureReadingASecondTextureCoordinateSetIsUnsupported)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");
    const SdfPath height("/Material/Height");
    const SdfPath heightReader("/Material/HeightReader");

    addDisplacementTerminal(network);
    network.nodes[height].nodeTypeId = TfToken("UsdUVTexture");
    network.nodes[heightReader].nodeTypeId = TfToken("UsdPrimvarReader_float2");
    set(network, height, "file", VtValue(SdfAssetPath("/textures/height.png", "/textures/height.png")));
    set(network, heightReader, "varname", VtValue(std::string("st1")));
    connect(network, height, "st", heightReader, "result");
    connect(network, kDisplacementShader, "displacement", height, "r");

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    EXPECT_EQ(UtilityMaterialDesc::eKindUnsupported, desc.kind);
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("st1")) << desc.unsupportedReason;
    EXPECT_NE(std::string::npos, desc.unsupportedReason.find("uv")) << desc.unsupportedReason;
}

TEST(NatronUtilityMaterial, AConstantNormalIsKeptAndPacked)
{
    HdMaterialNetwork2 network = networkOf(TfToken("UsdPreviewSurface"));

    set(network, kSurface, "normal", VtValue(GfVec3f(0.6f, 0.f, 0.8f)));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    EXPECT_EQ(GfVec3f(0.6f, 0.f, 0.8f), desc.normal);
    EXPECT_EQ(GfVec3f(0.f, 0.f, 1.f), utilityMaterialFromNetwork(networkOf(TfToken("UsdPreviewSurface"))).normal);

    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Mesh"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Material"), std::make_shared<const UtilityMaterialDesc>(desc));
    scene.setMaterialId(id, SdfPath("/Material"));

    WavefrontShadeTables tables;

    tables.update(scene.snapshot());

    const KernelShadeBuffers buffers = tables.buffers();

    ASSERT_EQ(2u, buffers.materialCount);

    const KernelMaterialRecord& record = buffers.materials[1];

    EXPECT_FLOAT_EQ(0.6f, record.diffuseColor[3]);
    EXPECT_FLOAT_EQ(0.f, record.emissiveColor[3]);
    EXPECT_FLOAT_EQ(0.8f, record.coverage[3]);
}

TEST(NatronUtilityMaterial, UnsetAndUseMetadataWrapsDeferToTheFile)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");

    network.nodes[kImage].parameters.erase(TfToken("wrapS"));
    set(network, kImage, "wrapT", VtValue(TfToken("useMetadata")));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, desc.kind) << desc.unsupportedReason;
    ASSERT_EQ(1u, desc.textureRefs.size());
    EXPECT_EQ(UtilityTextureRef::eWrapUseMetadata, desc.textureRefs[0].wrapS);
    EXPECT_EQ(UtilityTextureRef::eWrapUseMetadata, desc.textureRefs[0].wrapT);
}

TEST(NatronUtilityMaterial, ABlackWrapStaysBlack)
{
    HdMaterialNetwork2 network = texturedDiffuse("/textures/wood.png");

    set(network, kImage, "wrapS", VtValue(TfToken("black")));

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(1u, desc.textureRefs.size());
    EXPECT_EQ(UtilityTextureRef::eWrapBlack, desc.textureRefs[0].wrapS);
}

TEST(NatronUtilityMaterial, APngLoadsBottomRowFirstWithBoxMips)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("grid.png")).toStdString();
    ASSERT_TRUE(writeTexture(path));

    std::string error;
    const UtilityTextureImageConstPtr image = UtilityTexturePool::loadImage(path, UtilityTextureRef::eColorSpaceRaw, &error);

    ASSERT_TRUE(bool(image)) << error;
    EXPECT_EQ(kTextureSize, image->width);
    EXPECT_EQ(kTextureSize, image->height);
    EXPECT_EQ(3, image->levels);
    EXPECT_FALSE(image->storesFloat);
    ASSERT_EQ(16u, image->texelCount());
    for (int y = 0; y < kTextureSize; ++y) {
        for (int x = 0; x < kTextureSize; ++x) {
            expectNear(halfRounded(writtenTexel(x, kTextureSize - 1 - y)), image->texel(y * kTextureSize + x), 1e-6f, "texel " + std::to_string(x) + ", " + std::to_string(y));
        }
    }

    const unsigned char* mips = image->mips();

    ASSERT_TRUE(mips != nullptr);
    EXPECT_EQ(mips, image->mips());

    // Each 2x2 texel of the first mip is the half-rounded mean of the 2x2 block above it, and the 1x1 that of those.
    GfVec4f firstMip[4];

    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const int i = 2 * y * kTextureSize + 2 * x;

            firstMip[2 * y + x] = halfRounded((image->texel(i) + image->texel(i + 1) + image->texel(i + kTextureSize) + image->texel(i + kTextureSize + 1)) / 4.f);
            expectNear(firstMip[2 * y + x], utilityTexelAt(mips, false, 2 * y + x), 0.f, "first mip " + std::to_string(x) + ", " + std::to_string(y));
        }
    }
    expectNear(halfRounded((firstMip[0] + firstMip[1] + firstMip[2] + firstMip[3]) / 4.f), utilityTexelAt(mips, false, 4), 0.f, "last mip");
}

TEST(NatronUtilityMaterial, TheCpuKernelSamplesTexelCentresExactly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("grid.png")).toStdString();
    ASSERT_TRUE(writeTexture(path));

    EmittedTexture triangle(path);

    for (int y = 0; y < kTextureSize; ++y) {
        for (int x = 0; x < kTextureSize; ++x) {
            const GfVec4f color = triangle.shade((x + 0.5f) / kTextureSize, (y + 0.5f) / kTextureSize);

            expectNear(halfRounded(writtenTexel(x, kTextureSize - 1 - y)), color, 1e-5f, "texel " + std::to_string(x) + ", " + std::to_string(y));
        }
    }

    // Halfway between two texels of a row is their mean.
    const GfVec4f between = triangle.shade(0.5f, 0.125f);

    expectNear((halfRounded(writtenTexel(1, 3)) + halfRounded(writtenTexel(2, 3))) / 2.f, between, 1e-5f, "between texels");
    EXPECT_TRUE(triangle.scene.warnings().empty());
}

TEST(NatronUtilityMaterial, APixelWiderThanTheTextureReadsTheCoarsestMip)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("grid.png")).toStdString();
    ASSERT_TRUE(writeTexture(path));

    EmittedTexture triangle(path);
    std::string error;
    const UtilityTextureImageConstPtr image = UtilityTexturePool::loadImage(path, UtilityTextureRef::eColorSpaceRaw, &error);

    ASSERT_TRUE(bool(image)) << error;

    const unsigned char* mips = image->mips();

    ASSERT_TRUE(mips != nullptr);

    // The coarsest mip, the mean of every texel, as the chain of half-rounded means holds it.
    const GfVec4f coarsest = utilityTexelAt(mips, false, 4);
    GfVec4f mean(0.f);

    for (int y = 0; y < kTextureSize; ++y) {
        for (int x = 0; x < kTextureSize; ++x) {
            mean += writtenTexel(x, y) / float(kTextureSize * kTextureSize);
        }
    }
    expectNear(mean, coarsest, 1e-3f, "coarsest mip against the mean");
    expectNear(coarsest, triangle.shade(0.25f, 0.25f, 1), 1e-5f, "coarsest mip");
}

// The texel table holds every level of every image whatever its size, as the GPU reads it through its address
// rather than a binding the storage buffer range bounds.
TEST(NatronUtilityMaterial, TheTexelTableKeepsEveryLevelOfTheImage)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("grid.png")).toStdString();
    ASSERT_TRUE(writeTexture(path));

    EmittedTexture triangle(path);

    triangle.shade(0.5f, 0.5f);

    const KernelShadeBuffers buffers = triangle.tables.buffers();

    // The 4x4, 2x2 and 1x1 levels, half-float.
    ASSERT_EQ(1u, buffers.imageCount);
    EXPECT_EQ(4u, buffers.images[0]);
    EXPECT_EQ(4u, buffers.images[1]);
    EXPECT_EQ(3u, buffers.images[2]);
    EXPECT_EQ(0u, buffers.images[3]);
    EXPECT_EQ(21u * sizeof(GfVec4h), buffers.texelBytes);
}

TEST(NatronUtilityMaterial, AMissingFileReadsTheFallbackAndWarnsNamingIt)
{
    const std::string missing = "/nonexistent/m281/missing.png";
    EmittedTexture triangle(missing, GfVec4f(0.5f, 0.25f, 0.125f, 1.f));

    expectNear(GfVec4f(0.5f, 0.25f, 0.125f, 1.f), triangle.shade(0.25f, 0.25f), 0.f, "fallback");

    const std::vector<std::string> warnings = triangle.scene.warnings();

    ASSERT_EQ(1u, warnings.size());
    EXPECT_NE(std::string::npos, warnings[0].find(missing)) << warnings[0];
    EXPECT_EQ(1u, triangle.scene.textures()->failures().size());
}

namespace {
// The plain per-texel conversion, the reference the fast one must match bit for bit.
float
referenceSrgbToLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float
referenceComponentAt(const unsigned char* pixel,
                     HioType type,
                     int component)
{
    switch (type) {
    case HioTypeUnsignedByte:
    case HioTypeUnsignedByteSRGB:
        return pixel[component] / 255.f;
    case HioTypeUnsignedShort: {
        std::uint16_t v;

        std::memcpy(&v, pixel + 2 * component, sizeof(v));

        return v / 65535.f;
    }
    case HioTypeHalfFloat: {
        GfHalf v;

        std::memcpy(&v, pixel + 2 * component, sizeof(v));

        return static_cast<float>(v);
    }
    case HioTypeFloat: {
        float v;

        std::memcpy(&v, pixel + 4 * component, sizeof(v));

        return v;
    }
    default:
        return 0.f;
    }
}

int
referenceComponentSize(HioType type)
{
    if (type == HioTypeFloat) {
        return 4;
    }

    return type == HioTypeUnsignedShort || type == HioTypeHalfFloat ? 2 : 1;
}

GfVec4f
referenceExpand(const float* c,
                int components)
{
    switch (components) {
    case 1:
        return GfVec4f(c[0], c[0], c[0], 1.f);
    case 2:
        return GfVec4f(c[0], c[0], c[0], c[1]);
    case 3:
        return GfVec4f(c[0], c[1], c[2], 1.f);
    default:
        return GfVec4f(c[0], c[1], c[2], c[3]);
    }
}

std::vector<GfVec4f>
referenceConvert(const std::vector<unsigned char>& bytes,
                 std::size_t pixelCount,
                 HioType type,
                 int components,
                 bool decode,
                 bool* translucent)
{
    const std::size_t pixelBytes = static_cast<std::size_t>(referenceComponentSize(type)) * components;
    std::vector<GfVec4f> texels(pixelCount);

    *translucent = false;
    for (std::size_t p = 0; p < pixelCount; ++p) {
        float c[4] = { 0.f, 0.f, 0.f, 1.f };

        for (int k = 0; k < components; ++k) {
            c[k] = referenceComponentAt(bytes.data() + p * pixelBytes, type, k);
        }

        const int colorComponents = components == 2 ? 1 : std::min(components, 3);

        if (decode) {
            for (int k = 0; k < colorComponents; ++k) {
                c[k] = referenceSrgbToLinear(c[k]);
            }
        }
        texels[p] = referenceExpand(c, components);
        *translucent = *translucent || texels[p][3] < 1.f;
    }

    return texels;
}

// Random bytes, except that floats stay finite and mostly in [0, 1] with some outside it, as images hold.
std::vector<unsigned char>
randomPixels(std::size_t pixelCount,
             HioType type,
             int components,
             std::mt19937* random)
{
    const std::size_t values = pixelCount * components;
    std::vector<unsigned char> bytes(values * referenceComponentSize(type));
    std::uniform_real_distribution<float> unit(-0.25f, 1.25f);

    for (std::size_t i = 0; i < values; ++i) {
        if (type == HioTypeFloat) {
            const float v = unit(*random);

            std::memcpy(bytes.data() + 4 * i, &v, sizeof(v));
        } else if (type == HioTypeHalfFloat) {
            const GfHalf v(unit(*random));

            std::memcpy(bytes.data() + 2 * i, &v, sizeof(v));
        } else if (type == HioTypeUnsignedShort) {
            const std::uint16_t v = static_cast<std::uint16_t>((*random)() & 0xffffu);

            std::memcpy(bytes.data() + 2 * i, &v, sizeof(v));
        } else {
            bytes[i] = static_cast<unsigned char>((*random)() & 0xffu);
        }
    }

    return bytes;
}

// A size by size texture whose texels are a function of seed, for telling textures apart.
bool
writeSeededTexture(const std::string& path,
                   int size,
                   int seed)
{
    std::vector<unsigned char> bytes;

    for (int i = 0; i < size * size; ++i) {
        for (int c = 0; c < 4; ++c) {
            bytes.push_back(static_cast<unsigned char>((i * 37 + c * 61 + seed * 101) & 0xff));
        }
    }

    HioImage::StorageSpec spec;

    spec.width = size;
    spec.height = size;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

bool
sameTexels(const std::vector<GfVec4f>& a,
           const std::vector<GfVec4f>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(GfVec4f)) == 0;
}

bool
sameTexels(const std::vector<GfVec4h>& a,
           const std::vector<GfVec4h>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(GfVec4h)) == 0;
}

bool
sameTexels(const UtilityTextureImage& a,
           const UtilityTextureImage& b)
{
    return a.storesFloat == b.storesFloat && sameTexels(a.texels, b.texels) && sameTexels(a.halfTexels, b.halfTexels);
}
} // anon namespace

// More pixels than one thread's share, so that several threads each convert part.
TEST(NatronUtilityMaterial, FastConversionMatchesThePerTexelOneBitForBit)
{
    const std::size_t pixelCount = 700001;
    const HioType types[] = { HioTypeUnsignedByte, HioTypeUnsignedByteSRGB, HioTypeUnsignedShort, HioTypeHalfFloat, HioTypeFloat };
    std::mt19937 random(715);

    for (HioType type : types) {
        const bool integer = type != HioTypeHalfFloat && type != HioTypeFloat;

        for (int components = 1; components <= 4; ++components) {
            const std::vector<unsigned char> bytes = randomPixels(pixelCount, type, components, &random);

            for (int decode = 0; decode < (integer ? 2 : 1); ++decode) {
                const std::string where = "type " + std::to_string(static_cast<int>(type)) + ", " + std::to_string(components) + " components, decode " + std::to_string(decode);
                bool floatTranslucent = false;
                const std::vector<GfVec4f> reference = referenceConvert(bytes, pixelCount, type, components, decode != 0, &floatTranslucent);
                std::vector<GfVec4h> expected(pixelCount);
                bool expectedTranslucent = false;

                // Every value is in half's range, so the texels store half, rounded once from the float.
                for (std::size_t p = 0; p < pixelCount; ++p) {
                    expected[p] = narrow(reference[p]);
                    expectedTranslucent = expectedTranslucent || float(expected[p][3]) < 1.f;
                }

                UtilityTextureImage converted;

                converted.translucent = !expectedTranslucent;
                ASSERT_TRUE(utilityConvertTexels(bytes.data(), pixelCount, type, components, decode != 0, &converted, nullptr, 4)) << where;
                EXPECT_FALSE(converted.storesFloat) << where;
                EXPECT_TRUE(converted.texels.empty()) << where;
                EXPECT_TRUE(sameTexels(expected, converted.halfTexels)) << where;
                EXPECT_EQ(expectedTranslucent, converted.translucent) << where;
            }
        }
    }
}

// One value past half's range stores the whole image float, every texel as the float conversion gives it.
TEST(NatronUtilityMaterial, AFloatImagePastHalfRangeStoresFloat)
{
    const std::size_t pixelCount = 300001;
    std::mt19937 random(71510);

    for (int components = 1; components <= 4; ++components) {
        std::vector<unsigned char> bytes = randomPixels(pixelCount, HioTypeFloat, components, &random);
        const float past = components % 2 ? -70000.f : 70000.f;

        std::memcpy(bytes.data() + (pixelCount / 2 * components) * sizeof(float), &past, sizeof(past));

        const std::string where = std::to_string(components) + " components";
        bool expectedTranslucent = false;
        const std::vector<GfVec4f> expected = referenceConvert(bytes, pixelCount, HioTypeFloat, components, false, &expectedTranslucent);
        UtilityTextureImage converted;

        converted.translucent = !expectedTranslucent;
        ASSERT_TRUE(utilityConvertTexels(bytes.data(), pixelCount, HioTypeFloat, components, false, &converted, nullptr, 4)) << where;
        EXPECT_TRUE(converted.storesFloat) << where;
        EXPECT_TRUE(converted.halfTexels.empty()) << where;
        EXPECT_EQ(sizeof(GfVec4f), converted.texelBytes()) << where;
        EXPECT_TRUE(sameTexels(expected, converted.texels)) << where;
        EXPECT_EQ(past, converted.texel(pixelCount / 2)[0]) << where;
        EXPECT_EQ(expectedTranslucent, converted.translucent) << where;
    }
}

TEST(NatronUtilityMaterial, HalfHoldsItsRangeAndNaN)
{
    EXPECT_TRUE(utilityHalfHolds(65504.f));
    EXPECT_TRUE(utilityHalfHolds(-65504.f));
    EXPECT_TRUE(utilityHalfHolds(std::nanf("")));
    EXPECT_FALSE(utilityHalfHolds(65505.f));
    EXPECT_FALSE(utilityHalfHolds(-1e6f));
    EXPECT_FALSE(utilityHalfHolds(INFINITY));
}

TEST(NatronUtilityMaterial, OpaqueTexelsConvertAsOpaque)
{
    const std::size_t pixelCount = 300000;
    std::vector<unsigned char> bytes(pixelCount * 4, 0x80);

    for (std::size_t p = 0; p < pixelCount; ++p) {
        bytes[4 * p + 3] = 0xff;
    }

    UtilityTextureImage converted;

    converted.translucent = true;
    ASSERT_TRUE(utilityConvertTexels(bytes.data(), pixelCount, HioTypeUnsignedByte, 4, true, &converted, nullptr, 3));
    EXPECT_FALSE(converted.translucent);
    bytes[4 * (pixelCount - 1) + 3] = 0xfe;
    ASSERT_TRUE(utilityConvertTexels(bytes.data(), pixelCount, HioTypeUnsignedByte, 4, true, &converted, nullptr, 3));
    EXPECT_TRUE(converted.translucent);
}

TEST(NatronUtilityMaterial, AStoppedConversionSaysSo)
{
    const std::size_t pixelCount = 1000;
    const std::vector<unsigned char> bytes(pixelCount * 4, 0x40);
    UtilityTextureImage converted;
    const std::atomic<bool> stop { true };

    EXPECT_FALSE(utilityConvertTexels(bytes.data(), pixelCount, HioTypeUnsignedByte, 4, false, &converted, &stop, 2));
}

// Loading several at once holds the same entries, each with the same texels, as loading them one after another.
TEST(NatronUtilityMaterial, TexturesLoadedTogetherMatchTexturesLoadedOneByOne)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const int sizes[] = { 64, 8, 33, 1, 17 };
    std::set<UtilityTexturePool::Key> keys;
    std::vector<UtilityTexturePool::Key> order;

    for (int i = 0; i < 5; ++i) {
        const std::string path = dir.filePath(QString::fromUtf8("seeded%1.png").arg(i)).toStdString();

        ASSERT_TRUE(writeSeededTexture(path, sizes[i], i));
        for (UtilityTextureRef::ColorSpace colorSpace : { UtilityTextureRef::eColorSpaceRaw, UtilityTextureRef::eColorSpaceSRGB }) {
            const UtilityTexturePool::Key key(path, static_cast<int>(colorSpace));

            keys.insert(key);
            order.push_back(key);
        }
    }
    keys.insert(UtilityTexturePool::Key("/nonexistent/m715/missing.png", static_cast<int>(UtilityTextureRef::eColorSpaceRaw)));
    order.push_back(UtilityTexturePool::Key("/nonexistent/m715/missing.png", static_cast<int>(UtilityTextureRef::eColorSpaceRaw)));

    UtilityTexturePool serial;
    UtilityTexturePool together;

    ASSERT_TRUE(together.prefetch(keys, nullptr, 4));
    EXPECT_EQ(keys.size(), together.size());
    for (const UtilityTexturePool::Key& key : order) {
        const UtilityTextureRef::ColorSpace colorSpace = static_cast<UtilityTextureRef::ColorSpace>(key.second);
        const UtilityTextureAssetConstPtr one = serial.acquire(key.first, colorSpace, nullptr, 1);
        const UtilityTextureAssetConstPtr held = together.acquire(key.first, colorSpace);

        // The held entry is handed back, not loaded again.
        EXPECT_EQ(held.get(), together.acquire(key.first, colorSpace).get()) << key.first;
        ASSERT_EQ(bool(one), bool(held)) << key.first;
        if (!one) {
            continue;
        }
        ASSERT_EQ(1u, one->tiles.size());
        ASSERT_EQ(1u, held->tiles.size());

        const UtilityTextureImage& a = *one->tiles[0];
        const UtilityTextureImage& b = *held->tiles[0];

        EXPECT_EQ(a.width, b.width);
        EXPECT_EQ(a.height, b.height);
        EXPECT_EQ(a.levels, b.levels);
        EXPECT_EQ(a.translucent, b.translucent);
        EXPECT_TRUE(sameTexels(a, b)) << key.first;
        EXPECT_NE(a.serial, b.serial) << key.first;

        const std::size_t mipCount = utilityMipChainTexels(a.width, a.height) - a.texelCount();
        const unsigned char* aMips = a.mips(nullptr, 1);
        const unsigned char* bMips = b.mips(nullptr, 4);

        ASSERT_TRUE(aMips && bMips) << key.first;
        EXPECT_EQ(0, std::memcmp(aMips, bMips, mipCount * a.texelBytes())) << key.first;
    }
    EXPECT_EQ(serial.size(), together.size());
    EXPECT_EQ(serial.failures(), together.failures());
}

TEST(NatronUtilityMaterial, AStoppedPrefetchKeepsNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("seeded.png")).toStdString();
    ASSERT_TRUE(writeSeededTexture(path, 16, 3));

    UtilityTexturePool pool;
    const std::atomic<bool> stop { true };

    EXPECT_FALSE(pool.prefetch({ UtilityTexturePool::Key(path, static_cast<int>(UtilityTextureRef::eColorSpaceRaw)) }, &stop, 4));
    EXPECT_EQ(0u, pool.size());
}

// The images keep the order the materials bind them in, however the loads that fill them finish.
TEST(NatronUtilityMaterial, TheImageTableFollowsMaterialOrderWhenTexturesLoadTogether)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const char* const names[] = { "/A", "/B", "/C" };
    const int sizes[] = { 32, 2, 8 };
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Triangle"), 3);

    scene.setTopology(id,
                      VtVec3fArray { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f) },
                      VtVec3iArray { GfVec3i(0, 1, 2) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setSt(id, true, UtilityScene::eColorBindingVertex, VtVec2fArray { GfVec2f(0.f, 0.f), GfVec2f(1.f, 0.f), GfVec2f(0.f, 1.f) });
    for (int i = 0; i < 3; ++i) {
        const std::string path = dir.filePath(QString::fromUtf8("plate%1.png").arg(i)).toStdString();

        ASSERT_TRUE(writeSeededTexture(path, sizes[i], i));

        UtilityTextureRef texture;

        texture.asset = path;
        texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

        UtilityMaterialDesc material;

        material.textureRefs.push_back(texture);
        material.textures[UtilityMaterialDesc::eSlotDiffuseColor] = 0;
        scene.setMaterial(SdfPath(names[i]), std::make_shared<const UtilityMaterialDesc>(material));
    }
    scene.setMaterialId(id, SdfPath("/A"));

    WavefrontShadeTables tables;

    ASSERT_TRUE(tables.update(scene.snapshot()));

    const KernelShadeBuffers buffers = tables.buffers();

    ASSERT_EQ(3u, buffers.imageCount);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(static_cast<std::uint32_t>(sizes[i]), buffers.images[4 * i]) << names[i];
    }
    EXPECT_EQ(3u, scene.textures()->size());
}

class NatronUtilityLiveTextureTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }
};

TEST_F(NatronUtilityLiveTextureTest, ANatronTextureFromTheLiveStoreLoads)
{
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    const LiveTextureBufferConstPtr buffer = makeGradient(4, 3);
    ASSERT_TRUE(bool(buffer));
    const std::string uri = LiveTextureSource::makeUri("Gradient1", "rgba", 0x1234abcdULL);
    LiveTextureStore::instance().insert(uri, buffer);

    UtilityTexturePool pool;
    const UtilityTextureAssetConstPtr asset = pool.acquire(uri, UtilityTextureRef::eColorSpaceRaw);

    ASSERT_TRUE(bool(asset)) << (pool.failures().empty() ? std::string() : pool.failures().front());
    ASSERT_EQ(1u, asset->tiles.size());

    const UtilityTextureImageConstPtr& image = asset->tiles[0];

    ASSERT_TRUE(bool(image));
    EXPECT_EQ(4, image->width);
    EXPECT_EQ(3, image->height);
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 4; ++x) {
            expectNear(halfRounded(GfVec4f(x / 3.f, y / 2.f, 0.25f, 1.f)), image->texel(y * 4 + x), 1e-6f, "texel " + std::to_string(x) + ", " + std::to_string(y));
        }
    }
    EXPECT_TRUE(pool.failures().empty());
}

// A new version of a live texture is a new URI, so it loads afresh and the old one goes once unused.
TEST_F(NatronUtilityLiveTextureTest, ANewVersionLoadsAndTheOldOneIsDropped)
{
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    const std::string first = LiveTextureSource::makeUri("Gradient1", "rgba", 1ULL);
    const std::string second = LiveTextureSource::makeUri("Gradient1", "rgba", 2ULL);
    LiveTextureStore::instance().insert(first, makeGradient(4, 4));

    UtilityTexturePool pool;

    ASSERT_TRUE(bool(pool.acquire(first, UtilityTextureRef::eColorSpaceRaw)));
    LiveTextureStore::instance().insert(second, makeGradient(2, 2));

    const UtilityTextureAssetConstPtr reloaded = pool.acquire(second, UtilityTextureRef::eColorSpaceRaw);

    ASSERT_TRUE(bool(reloaded));
    EXPECT_EQ(2, reloaded->tiles[0]->width);
    EXPECT_EQ(2u, pool.size());
    pool.retainOnly({ UtilityTexturePool::Key(second, (int)UtilityTextureRef::eColorSpaceRaw) });
    EXPECT_EQ(1u, pool.size());
}

TEST_F(NatronUtilityLiveTextureTest, AnUnservedNatronTextureIsAFailure)
{
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    UtilityTexturePool pool;
    const std::string uri = LiveTextureSource::makeUri("Missing1", "rgba", 7ULL);

    EXPECT_FALSE(bool(pool.acquire(uri, UtilityTextureRef::eColorSpaceRaw)));
    ASSERT_EQ(1u, pool.failures().size());
    EXPECT_NE(std::string::npos, pool.failures()[0].find(uri)) << pool.failures()[0];
}

// A live texture is linear float RGBA, read straight in and stored half, each value rounded once, as every value is
// in half's range.
TEST_F(NatronUtilityLiveTextureTest, ALiveTextureIsTakenAsIsWithItsAlpha)
{
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    const int width = 700;
    const int height = 500;
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(width, height);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < height; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < width; ++x) {
            row[4 * x + 0] = x * 0.37f - 3.f;
            row[4 * x + 1] = y / 7.f;
            row[4 * x + 2] = 0.1f * (x ^ y);
            row[4 * x + 3] = (x == width - 1 && y == height - 1) ? 0.5f : 1.f;
        }
    }
    const std::string uri = LiveTextureSource::makeUri("Plate1", "rgba", 0x715ULL);
    LiveTextureStore::instance().insert(uri, buffer);

    const UtilityTextureImageConstPtr image = UtilityTexturePool::loadImage(uri, UtilityTextureRef::eColorSpaceRaw, &error, nullptr, 4);

    ASSERT_TRUE(bool(image)) << error;
    ASSERT_EQ(width, image->width);
    ASSERT_EQ(height, image->height);
    EXPECT_TRUE(image->translucent);
    EXPECT_FALSE(image->storesFloat);
    EXPECT_TRUE(image->texels.empty());
    ASSERT_EQ(static_cast<std::size_t>(width) * height, image->halfTexels.size());
    for (int y = 0; y < height; ++y) {
        const GfVec4f* row = reinterpret_cast<const GfVec4f*>(buffer->getRow(y));
        std::vector<GfVec4h> expected(width);

        for (int x = 0; x < width; ++x) {
            expected[x] = narrow(row[x]);
        }
        ASSERT_EQ(0, std::memcmp(expected.data(), image->halfTexels.data() + static_cast<std::size_t>(y) * width, width * sizeof(GfVec4h))) << "row " << y;
    }

    // The first mip is the mean of each two by two block, taken in float and stored half.
    const GfVec4h* level = reinterpret_cast<const GfVec4h*>(image->mips());
    const GfVec4h* full = image->halfTexels.data();

    ASSERT_TRUE(level != nullptr);

    for (int y = 0; y < height / 2; y += 37) {
        for (int x = 0; x < width / 2; x += 41) {
            const GfVec4f sum = widen(full[2 * y * width + 2 * x]) + widen(full[2 * y * width + 2 * x + 1]) + widen(full[(2 * y + 1) * width + 2 * x]) + widen(full[(2 * y + 1) * width + 2 * x + 1]);
            const GfVec4h expected = narrow(0.25f * sum);

            EXPECT_EQ(0, std::memcmp(&expected, &level[y * (width / 2) + x], sizeof(GfVec4h))) << x << ", " << y;
        }
    }
}

// A live plate with a value past half's range stores float, holding its values exactly, and so do its mips.
TEST_F(NatronUtilityLiveTextureTest, ALivePlatePastHalfRangeKeepsFloat)
{
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    const int width = 300;
    const int height = 200;
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(width, height);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < height; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < width; ++x) {
            row[4 * x + 0] = x * 0.37f - 3.f;
            row[4 * x + 1] = (x == 17 && y == 123) ? 1e5f : y / 7.f;
            row[4 * x + 2] = 0.1f * (x ^ y);
            row[4 * x + 3] = 1.f;
        }
    }
    const std::string uri = LiveTextureSource::makeUri("Sun1", "rgba", 0x71511ULL);
    LiveTextureStore::instance().insert(uri, buffer);

    const UtilityTextureImageConstPtr image = UtilityTexturePool::loadImage(uri, UtilityTextureRef::eColorSpaceRaw, &error, nullptr, 4);

    ASSERT_TRUE(bool(image)) << error;
    EXPECT_FALSE(image->translucent);
    EXPECT_TRUE(image->storesFloat);
    EXPECT_TRUE(image->halfTexels.empty());
    ASSERT_EQ(static_cast<std::size_t>(width) * height, image->texels.size());
    for (int y = 0; y < height; ++y) {
        ASSERT_EQ(0, std::memcmp(buffer->getRow(y), image->texels.data() + static_cast<std::size_t>(y) * width, width * sizeof(GfVec4f))) << "row " << y;
    }

    const GfVec4f* level = reinterpret_cast<const GfVec4f*>(image->mips());
    const GfVec4f* full = image->texels.data();

    ASSERT_TRUE(level != nullptr);

    const GfVec4f expected = 0.25f * (full[122 * width + 16] + full[122 * width + 17] + full[123 * width + 16] + full[123 * width + 17]);

    EXPECT_EQ(0, std::memcmp(&expected, &level[61 * (width / 2) + 8], sizeof(GfVec4f)));
    EXPECT_GT(expected[1], 65504.f / 4.f);
}

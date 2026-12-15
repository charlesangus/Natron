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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/ray.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdr/registry.h>
#include <pxr/usd/sdr/shaderNode.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"
#include "Engine/Nodes/Scene/Utility/WavefrontCpu.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#endif
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const int kPlateSize = 4;

// The plate's texel in column x of row y, counted from the top of the file.
GfVec4f
plateTexel(int x,
           int rowFromTop)
{
    return GfVec4f(60.f * x + 15.f, 60.f * rowFromTop + 15.f, 255.f - 30.f * (x + rowFromTop), 255.f) / 255.f;
}

// The plate's texel as the texel table holds it, which stores half-float.
GfVec4f
storedPlateTexel(int x,
                 int rowFromTop)
{
    const GfVec4f v = plateTexel(x, rowFromTop);

    return GfVec4f(float(GfHalf(v[0])), float(GfHalf(v[1])), float(GfHalf(v[2])), float(GfHalf(v[3])));
}

// The premultiplied colour the plate's lookup gives at (u, v), in texels from its bottom left. The lookup
// is bilinear over the straight colour; outside the plate the default wrap reads transparent black, so
// past the outer texels' centres it fades, and the premultiply after the blend scales the colour again.
GfVec3f
platePremultipliedAt(double u,
                     double v)
{
    const double x = u - 0.5;
    const double y = v - 0.5;
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const double ax = x - x0;
    const double ay = y - y0;
    GfVec4d sum(0.);

    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const int column = x0 + dx;
            const int row = y0 + dy;

            if (column >= 0 && row >= 0 && column < kPlateSize && row < kPlateSize) {
                sum += GfVec4d(storedPlateTexel(column, kPlateSize - 1 - row)) * ((dx ? ax : 1. - ax) * (dy ? ay : 1. - ay));
            }
        }
    }

    return GfVec3f(GfVec3d(sum[0], sum[1], sum[2]) * sum[3]);
}

bool
writePlate(const std::string& path)
{
    std::vector<unsigned char> bytes;

    for (int y = 0; y < kPlateSize; ++y) {
        for (int x = 0; x < kPlateSize; ++x) {
            const GfVec4f texel = plateTexel(x, y) * 255.f;

            for (int c = 0; c < 4; ++c) {
                bytes.push_back((unsigned char)std::lround(texel[c]));
            }
        }
    }

    HioImage::StorageSpec spec;

    spec.width = kPlateSize;
    spec.height = kPlateSize;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// The render camera, looking down -Z at a card on z = 0.
GfFrustum
renderCamera()
{
    GfFrustum camera;

    camera.SetPerspective(40., 1., 0.5, 100.);
    camera.SetPosition(GfVec3d(0.3, -0.2, 6.));

    return camera;
}

// The camera's frame as USDProject3D's worldToProjector puts it: (0, 0) at the bottom left, (1, 1) at
// the top right, through the camera's view and projection.
GfMatrix4d
worldToFrame(const GfFrustum& camera)
{
    GfMatrix4d toUnit(1.);

    toUnit.SetRow(0, GfVec4d(0.5, 0., 0., 0.));
    toUnit.SetRow(1, GfVec4d(0., 0.5, 0., 0.));
    toUnit.SetRow(3, GfVec4d(0.5, 0.5, 0., 1.));

    return camera.ComputeViewMatrix() * camera.ComputeProjectionMatrix() * toUnit;
}

// A card covering the camera's view at z = 0, with natronProject3D.glslfx's surface bound.
struct ProjectedCard {
    explicit ProjectedCard(const UtilityProjection& projection,
                           const std::string& plate)
    {
        UtilityTextureRef texture;

        texture.asset = plate;
        texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

        UtilityMaterialDesc material;

        material.kind = UtilityMaterialDesc::eKindProject3D;
        material.projection = projection;
        material.projection.plate = 0;
        material.textureRefs.push_back(texture);

        id = scene.addGeometry(SdfPath("/Card"), 7);
        scene.setTopology(id,
                          VtVec3fArray { GfVec3f(-20.f, -20.f, 0.f), GfVec3f(20.f, -20.f, 0.f), GfVec3f(20.f, 20.f, 0.f), GfVec3f(-20.f, 20.f, 0.f) },
                          VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
        scene.setInstances(id, { GfMatrix4d(1.) });
        scene.setMaterial(SdfPath("/Projection"), std::make_shared<const UtilityMaterialDesc>(material));
        scene.setMaterialId(id, SdfPath("/Projection"));
        tables.update(scene.snapshot());
    }

    struct Shaded {
        GfVec4f color;
        std::int32_t primId = 0;
    };

    // Shades where the ray through the camera's frame at (x, y), each 0 to 1, meets the card.
    Shaded shade(const GfFrustum& camera,
                 double x,
                 double y)
    {
        const GfRay ray = camera.ComputeRay(GfVec2d(2. * x - 1., 2. * y - 1.));
        const GfVec3d direction = ray.GetDirection().GetNormalized();
        const GfVec3d origin = ray.GetStartPoint();
        const double t = -origin[2] / direction[2];
        const std::vector<float> rays = { (float)origin[0], (float)origin[1], (float)origin[2],
                                          (float)direction[0], (float)direction[1], (float)direction[2],
                                          0.f, (float)(2. * t), 0.5f };
        const std::vector<float> hitSurface = { (float)t, 0.25f, 0.25f };
        const std::vector<std::uint32_t> hitIds = { 0u, 0u, 0u };
        float color[4] = { -1.f, -1.f, -1.f, -1.f };
        float depth = -1.f;
        Shaded shaded;
        std::int32_t instanceId = -1;
        KernelShadeBuffers buffers = tables.buffers();

        buffers.rays = rays.data();
        buffers.hitSurface = hitSurface.data();
        buffers.hitIds = hitIds.data();
        buffers.colorOut = color;
        buffers.depthOut = &depth;
        buffers.primIdOut = &shaded.primId;
        buffers.instanceIdOut = &instanceId;

        WavefrontFrame frame;

        frame.worldToView = camera.ComputeViewMatrix();
        frame.projection = camera.ComputeProjectionMatrix();
        // A pixel far smaller than a plate texel, so the lookups read the full-size level.
        frame.window.width = 1024;
        frame.window.height = 1024;
        runShadeSurfaceKernel(makeShadeParams(frame, 1), buffers);
        shaded.color = GfVec4f(color[0], color[1], color[2], color[3]);

        return shaded;
    }

    UtilityScene scene;
    UtilityScene::GeometryId id = 0;
    WavefrontShadeTables tables;
};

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

template <typename K>
K*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<K*>(node->getKnobByName(name).get());
}

SdfPath
getNodePath(const NodePtr& node)
{
    return SdfPath("/" + node->getScriptName_mt_safe());
}

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] NatronUtilityProject3D: " << error << std::endl;

    return true;
}
// Keeps each pixel's colour and primId, -1 where the ray met nothing.
class PixelFilm : public WavefrontFilm {
public:
    PixelFilm(int width,
              int height)
        : _width(width)
        , colors(width * height, GfVec4f(0.f))
        , primIds(width * height, -1)
    {
    }

    virtual void writeTile(const WavefrontTile& tile) OVERRIDE
    {
        std::size_t index = 0;

        for (int row = 0; row < tile.rect.height; ++row) {
            for (int column = 0; column < tile.rect.width; ++column, ++index) {
                const std::size_t pixel = (tile.rect.y + row) * _width + tile.rect.x + column;

                if (tile.hitGeometry[index] == Tracer::kNoHit) {
                    continue;
                }
                colors[pixel] = GfVec4f(tile.color() + 4 * index);
                primIds[pixel] = tile.primId()[index];
            }
        }
    }

private:
    int _width;

public:
    std::vector<GfVec4f> colors;
    std::vector<std::int32_t> primIds;
};
} // anon namespace

TEST(NatronUtilityProject3D, APlateProjectedFromTheRenderCameraReproducesThePlate)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const GfFrustum camera = renderCamera();
    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(camera);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);

    ProjectedCard card(projection, path);

    for (int y = 0; y < kPlateSize; ++y) {
        for (int x = 0; x < kPlateSize; ++x) {
            const ProjectedCard::Shaded shaded = card.shade(camera, (x + 0.5) / kPlateSize, (y + 0.5) / kPlateSize);

            expectNear(storedPlateTexel(x, kPlateSize - 1 - y), shaded.color, 1e-4f, "pixel " + std::to_string(x) + ", " + std::to_string(y));
            EXPECT_EQ(7, shaded.primId);
        }
    }
    EXPECT_TRUE(card.scene.warnings().empty());
}

TEST(NatronUtilityProject3D, CropShowsNothingOutsideTheFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const GfFrustum camera = renderCamera();
    GfFrustum wide = camera;

    wide.SetPerspective(80., 1., 0.5, 100.);

    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(camera);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);

    ProjectedCard card(projection, path);
    const ProjectedCard::Shaded outside = card.shade(wide, 0.02, 0.5);

    EXPECT_EQ(GfVec4f(0.f), outside.color);
    EXPECT_EQ(-1, outside.primId);
    EXPECT_EQ(7, card.shade(wide, 0.5, 0.5).primId);
}

// Rays leave the cropped projection outside its frame and go on to the card behind it.
TEST(NatronUtilityProject3D, WhereCropDiscardsTheSurfaceBehindShows)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const GfFrustum camera = renderCamera();
    GfFrustum wide = camera;

    wide.SetPerspective(80., 1., 0.5, 100.);

    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(camera);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);

    ProjectedCard card(projection, path);
    UtilityMaterialDesc green;

    green.diffuseColor = GfVec3f(0.f);
    green.emissiveColor = GfVec3f(0.f, 1.f, 0.f);

    const UtilityScene::GeometryId back = card.scene.addGeometry(SdfPath("/Back"), 9);

    card.scene.setTopology(back,
                           VtVec3fArray { GfVec3f(-20.f, -20.f, -1.f), GfVec3f(20.f, -20.f, -1.f), GfVec3f(20.f, 20.f, -1.f), GfVec3f(-20.f, 20.f, -1.f) },
                           VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    card.scene.setInstances(back, { GfMatrix4d(1.) });
    card.scene.setMaterial(SdfPath("/Green"), std::make_shared<const UtilityMaterialDesc>(green));
    card.scene.setMaterialId(back, SdfPath("/Green"));

    const int size = 8;
    WavefrontFrame frame;

    frame.worldToView = wide.ComputeViewMatrix();
    frame.projection = wide.ComputeProjectionMatrix();
    frame.window.width = size;
    frame.window.height = size;
    // The green card would otherwise reflect the projected one.
    frame.maxRayDepth = 0;

    WavefrontCpu executor;
    PixelFilm film(size, size);
    const std::atomic<bool> stop(false);

    ASSERT_TRUE(executor.render(card.scene.snapshot(), frame, film, stop, 2));

    const int row = size / 2;

    EXPECT_EQ(7, film.primIds[row * size + size / 2]);
    for (int x : { 0, size - 1 }) {
        const std::size_t pixel = row * size + x;

        EXPECT_EQ(9, film.primIds[pixel]) << "pixel " << x;
        expectNear(GfVec4f(0.f, 1.f, 0.f, 1.f), film.colors[pixel], 1e-4f, "pixel " + std::to_string(x));
    }
}

// The card faces the projector, so projecting on back faces only leaves it to the outside mode.
TEST(NatronUtilityProject3D, ProjectingOnBackFacesLeavesAFacingCardToTheOutsideMode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const GfFrustum camera = renderCamera();
    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(camera);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);
    projection.projectOn = 2;

    {
        ProjectedCard card(projection, path);
        const ProjectedCard::Shaded shaded = card.shade(camera, 0.5, 0.5);

        EXPECT_EQ(GfVec4f(0.f, 0.f, 0.f, 1.f), shaded.color);
        EXPECT_EQ(7, shaded.primId);
    }

    projection.outside = 1;

    ProjectedCard transparent(projection, path);

    EXPECT_EQ(-1, transparent.shade(camera, 0.5, 0.5).primId);

    projection.projectOn = 1;

    ProjectedCard front(projection, path);

    expectNear(storedPlateTexel(1, 2), front.shade(camera, 0.375, 0.375).color, 1e-4f, "front");
}

class NatronUtilityProject3DTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().clear();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // A camera on +Z whose frame is 2 units wide at the origin, projecting a Constant onto a card.
    void createRig()
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));
        plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(bool(plate));
        plate->setScriptName("Plate1");
        KnobColor* color = getKnob<KnobColor>(plate, kConstantParamColor);
        ASSERT_TRUE(color);
        color->setValue(0.2, ViewSpec::all(), 0);
        color->setValue(0.4, ViewSpec::all(), 1);
        color->setValue(0.6, ViewSpec::all(), 2);
        color->setValue(1., ViewSpec::all(), 3);
        camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        ASSERT_TRUE(bool(camera));
        getKnob<KnobDouble>(camera, kUSDCameraParamFocalLength)->setValue(50.);
        getKnob<KnobDouble>(camera, kUSDCameraParamHorizontalAperture)->setValue(36.);
        getKnob<KnobDouble>(camera, kUSDCameraParamVerticalAperture)->setValue(18.);
        getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(50. / 18., ViewSpec::all(), 2);
        projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
        ASSERT_TRUE(bool(projector));
        projector->setScriptName("Project1");
        ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
        ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
        card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        ASSERT_TRUE(bool(card));
        ASSERT_TRUE(card->connectInput(projector, 0));
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;

        EXPECT_TRUE(ok) << error;

        return ok;
    }

    NodePtr plate;
    NodePtr camera;
    NodePtr projector;
    NodePtr card;
};

TEST_F(NatronUtilityProject3DTest, TheProjectionShaderIsRecognisedAndItsInputsRead)
{
    const SdrShaderNodeConstPtr shader = SdrRegistry::GetInstance().GetShaderNodeFromAsset(SdfAssetPath(USDProject3D::getShaderPath()));
    ASSERT_TRUE(shader) << USDProject3D::getShaderPath();
    EXPECT_TRUE(utilityIsProject3DShader(shader->GetIdentifier()));
    EXPECT_FALSE(utilityIsProject3DShader(TfToken("UsdPreviewSurface")));

    GfMatrix4d worldToProjector(1.);
    worldToProjector.SetTranslate(GfVec3d(1., 2., 3.));

    HdMaterialNetwork2 network;
    const SdfPath surface("/Projection/Surface");
    const SdfPath image("/Projection/Plate");

    network.nodes[surface].nodeTypeId = shader->GetIdentifier();
    network.nodes[surface].parameters[TfToken(kUSDProject3DInputWorldToProjector)] = VtValue(worldToProjector);
    network.nodes[surface].parameters[TfToken(kUSDProject3DInputProjectionSpace)] = VtValue(1);
    network.nodes[surface].parameters[TfToken("projectOn")] = VtValue(2);
    network.nodes[surface].parameters[TfToken("crop")] = VtValue(0);
    network.nodes[surface].parameters[TfToken("clip")] = VtValue(1);
    network.nodes[surface].parameters[TfToken("outside")] = VtValue(1);
    network.nodes[surface].parameters[TfToken(kUSDProject3DInputPlateTransform)] = VtValue(GfVec4f(0.5f, 0.25f, 0.1f, 0.2f));
    network.nodes[surface].inputConnections[TfToken("plate")].push_back(HdMaterialConnection2 { image, TfToken("rgba") });
    network.nodes[image].nodeTypeId = TfToken("UsdUVTexture");
    network.nodes[image].parameters[TfToken("file")] = VtValue(SdfAssetPath("natron://Plate1/rgba?v=1", "natron://Plate1/rgba?v=1"));
    network.terminals[HdMaterialTerminalTokens->surface] = HdMaterialConnection2 { surface, TfToken("surface") };

    const UtilityMaterialDesc desc = utilityMaterialFromNetwork(network);

    ASSERT_EQ(UtilityMaterialDesc::eKindProject3D, desc.kind) << desc.unsupportedReason;
    EXPECT_EQ(worldToProjector, desc.projection.worldToProjector);
    EXPECT_EQ(1, desc.projection.projectionSpace);
    EXPECT_EQ(2, desc.projection.projectOn);
    EXPECT_EQ(0, desc.projection.crop);
    EXPECT_EQ(1, desc.projection.clip);
    EXPECT_EQ(1, desc.projection.outside);
    EXPECT_EQ(GfVec4f(0.5f, 0.25f, 0.1f, 0.2f), desc.projection.plateTransform);
    ASSERT_EQ(0, desc.projection.plate);
    ASSERT_EQ(1u, desc.textureRefs.size());
    EXPECT_EQ("natron://Plate1/rgba?v=1", desc.textureRefs[0].asset);
}

// Both renderers draw the card through the projection, the plate's constant colour within it.
TEST_F(NatronUtilityProject3DTest, NatronUtilityMatchesStormOnInteriorPixels)
{
    if (skipWithoutGL()) {
        return;
    }
    createRig();
    ASSERT_TRUE(bool(card));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(card, &payload));

    ScenePayload cameraPayload;
    ASSERT_TRUE(evaluate(camera, &cameraPayload));

    const int width = 64;
    const int height = 32;
    const int owner = 0;
    HydraRender::Request request;
    std::string error;

    request.owner = &owner;
    request.scene = payload;
    request.time = UsdTimeCode(1.);
    request.width = width;
    request.height = height;
    ASSERT_TRUE(HydraRender::cameraFrustum(SceneOps::compose(cameraPayload), getNodePath(camera), request.time, double(width) / height, HydraRender::eFitModeFill, &request.frustum, &error)) << error;

    int failed = -1;
    std::thread worker([&]() { failed = LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(payload), 1.); });
    worker.join();
    ASSERT_EQ(0, failed);

    HydraRender::Result storm;
    HydraRender::Result utility;

    ASSERT_TRUE(HydraRender::render(request, &storm, &error)) << error;
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingDevice] = VtValue(TfToken(kUtilityDeviceCpu));
    request.settings[kUtilitySettingRenderMode] = VtValue(TfToken(kUtilityRenderModeRay));
    ASSERT_TRUE(HydraRender::render(request, &utility, &error)) << error;
    EXPECT_EQ(std::string(), utility.warning);

    const std::size_t pixels = (std::size_t)width * height;
    ASSERT_EQ(pixels * 4, storm.rgba.size());
    ASSERT_EQ(pixels * 4, utility.rgba.size());
    ASSERT_EQ(pixels, storm.primId.size());
    ASSERT_EQ(pixels, utility.primId.size());

    std::size_t compared = 0;

    // The projection material is translucent, which Storm draws only in its order-independent
    // transparency passes, and those write colour alone: Storm's primId plane stays empty for the
    // card. Its coverage comes from its alpha, the card's from Natron Utility's primId.
    for (int y = 1; y < height - 1; ++y) {
        for (int x = 1; x < width - 1; ++x) {
            const std::size_t centre = (std::size_t)y * width + x;
            bool interior = utility.primId[centre] != 0.f;

            for (int dy = -1; dy <= 1 && interior; ++dy) {
                for (int dx = -1; dx <= 1 && interior; ++dx) {
                    const std::size_t at = (std::size_t)(y + dy) * width + x + dx;

                    interior = (utility.primId[at] == utility.primId[centre]) && (storm.rgba[at * 4 + 3] >= 1.f - 1e-3f) && (utility.rgba[at * 4 + 3] >= 1.f - 1e-3f);
                }
            }
            if (!interior) {
                continue;
            }
            ++compared;

            const std::size_t at = centre;

            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(storm.rgba[at * 4 + c], utility.rgba[at * 4 + c], 2e-3) << "pixel " << x << ", " << y << " channel " << c;
            }
            EXPECT_NEAR(0.4f, utility.rgba[at * 4 + 1], 1e-3) << "pixel " << x << ", " << y;
        }
    }
    std::size_t stormHits = 0;
    std::size_t utilityHits = 0;
    std::size_t stormCovered = 0;
    std::size_t utilityCovered = 0;

    for (std::size_t i = 0; i < pixels; ++i) {
        stormHits += storm.primId[i] != 0.f ? 1 : 0;
        utilityHits += utility.primId[i] != 0.f ? 1 : 0;
        stormCovered += storm.rgba[i * 4 + 3] > 0.f ? 1 : 0;
        utilityCovered += utility.rgba[i * 4 + 3] > 0.f ? 1 : 0;
    }
    EXPECT_GT(compared, 20u) << "of " << pixels << " pixels, Storm hits " << stormHits << " and covers " << stormCovered << ", Natron Utility hits " << utilityHits << " and covers " << utilityCovered;
    HydraRender::release(&owner);
}

namespace {
enum class Backend {
    Cpu,
    Gpu,
    // The GPU's executor in Raster mode, one pass through the pixel centres.
    GpuRaster,
};

void
PrintTo(Backend backend,
        std::ostream* os)
{
    *os << (backend == Backend::Cpu ? "Cpu" : backend == Backend::Gpu ? "Gpu"
                                                                      : "GpuRaster");
}

// The frame of a camera, one sample through each pixel's centre.
WavefrontFrame
cameraFrame(const GfFrustum& camera,
            int size)
{
    WavefrontFrame frame;

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();
    frame.window.width = size;
    frame.window.height = size;
    frame.reflectionDepth = 1;
    frame.refractionDepth = 2;

    return frame;
}

// The ray through the centre of pixel (x, y) of a size by size frame, y counted from the bottom.
GfRay
pixelRay(const GfFrustum& camera,
         int x,
         int y,
         int size)
{
    return camera.ComputeRay(GfVec2d(2. * (x + 0.5) / size - 1., 2. * (y + 0.5) / size - 1.));
}

// The whole frame drawn by the CPU's executor, or by the GPU's on a device of the test's.
class NatronUtilityProject3DBackend : public ::testing::TestWithParam<Backend> {
protected:
    void SetUp() OVERRIDE
    {
        if (GetParam() == Backend::Cpu) {
            _cpu.reset(new WavefrontCpu());
            _executor = _cpu.get();

            return;
        }
#ifdef NATRON_HAVE_GPU
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP(s.ok(), s.message);

        const std::string missing = GpuTracer::missingRayQuerySupport(*_device);

        if (!missing.empty()) {
            GPUTEST_SKIP() << missing;
        }
        if (GetParam() == Backend::GpuRaster && !_device->info().rasterVisibility) {
            GPUTEST_SKIP() << "the device cannot draw a visibility buffer";
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _pool.reset(new gpu::GpuBufferPool(*_device));
        _gpu.reset(new WavefrontGpu(*_registry, *_pool, std::make_shared<int>(0)));
        _executor = _gpu.get();
#else
        std::printf("[  SKIPPED ] Natron was built without the Vulkan backend, so there is no GPU executor\n");
#endif
    }

    void TearDown() OVERRIDE
    {
        _executor = nullptr;
#ifdef NATRON_HAVE_GPU
        _gpu.reset();
        if (_device) {
            EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));
            _device->waitIdle();
        }
        _pool.reset();
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
#endif
    }

    bool ready() const
    {
        return _executor != nullptr;
    }

    void draw(const UtilityScene& scene,
              const WavefrontFrame& frame,
              PixelFilm& film)
    {
        const std::atomic<bool> stop(false);
        WavefrontFrame drawn = frame;

        drawn.raster = GetParam() == Backend::GpuRaster;
        ASSERT_TRUE(_executor->render(scene.snapshot(), drawn, film, stop, 2));
    }

private:
    WavefrontExecutor* _executor = nullptr;
    std::unique_ptr<WavefrontCpu> _cpu;
#ifdef NATRON_HAVE_GPU
    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<gpu::GpuBufferPool> _pool;
    std::unique_ptr<WavefrontGpu> _gpu;
#endif
};
} // anon namespace

// Nine pixels a plate texel, so the middle pixel of each block looks up the texel's centre.
TEST_P(NatronUtilityProject3DBackend, APlateProjectedFromTheRenderCameraReproducesThePlate)
{
    if (!ready()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const GfFrustum camera = renderCamera();
    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(camera);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);

    ProjectedCard card(projection, path);
    const int perTexel = 9;
    const int size = kPlateSize * perTexel;
    WavefrontFrame frame = cameraFrame(camera, size);

    frame.maxRayDepth = 0;

    PixelFilm film(size, size);

    draw(card.scene, frame, film);
    for (int y = 0; y < kPlateSize; ++y) {
        for (int x = 0; x < kPlateSize; ++x) {
            const std::size_t pixel = (y * perTexel + perTexel / 2) * size + x * perTexel + perTexel / 2;

            expectNear(storedPlateTexel(x, kPlateSize - 1 - y), film.colors[pixel], 1e-3f, "texel " + std::to_string(x) + ", " + std::to_string(y));
            EXPECT_EQ(7, film.primIds[pixel]);
        }
    }
    EXPECT_TRUE(card.scene.warnings().empty());
}

// A mirror on z = 0 under the render camera reflects a card at z = 10 above it, the plate projected on
// that card by a projector between them looking up. Each mirror pixel shows the plate's lookup where its
// reflected ray meets the card, through the projector's frame, over the mirror's opaque alpha.
TEST_P(NatronUtilityProject3DBackend, AMirrorShowsTheProjectedCardItReflects)
{
    if (!ready()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("plate.png")).toStdString();
    ASSERT_TRUE(writePlate(path));

    const float cardZ = 10.f;
    GfFrustum projector;

    projector.SetPerspective(80., 1., 0.5, 100.);
    projector.SetPosition(GfVec3d(0.3, -0.2, 4.));
    projector.SetRotation(GfRotation(GfVec3d(0., 1., 0.), 180.));

    UtilityProjection projection;

    projection.worldToProjector = worldToFrame(projector);
    projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 4.f, 1.f);

    UtilityScene scene;
    UtilityTextureRef texture;

    texture.asset = path;
    texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    UtilityMaterialDesc projected;

    projected.kind = UtilityMaterialDesc::eKindProject3D;
    projected.projection = projection;
    projected.projection.plate = 0;
    projected.textureRefs.push_back(texture);

    // Wound to face down, towards the projector and the mirror.
    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/Card"), 7);

    scene.setTopology(card,
                      VtVec3fArray { GfVec3f(-20.f, -20.f, cardZ), GfVec3f(20.f, -20.f, cardZ), GfVec3f(20.f, 20.f, cardZ), GfVec3f(-20.f, 20.f, cardZ) },
                      VtVec3iArray { GfVec3i(0, 2, 1), GfVec3i(0, 3, 2) });
    scene.setInstances(card, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Projection"), std::make_shared<const UtilityMaterialDesc>(projected));
    scene.setMaterialId(card, SdfPath("/Projection"));

    UtilityMaterialDesc mirror;

    mirror.diffuseColor = GfVec3f(1.f);
    mirror.metallic = 1.f;
    mirror.roughness = 0.f;

    const UtilityScene::GeometryId floor = scene.addGeometry(SdfPath("/Mirror"), 3);

    scene.setTopology(floor,
                      VtVec3fArray { GfVec3f(-20.f, -20.f, 0.f), GfVec3f(20.f, -20.f, 0.f), GfVec3f(20.f, 20.f, 0.f), GfVec3f(-20.f, 20.f, 0.f) },
                      VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setInstances(floor, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Mirror"), std::make_shared<const UtilityMaterialDesc>(mirror));
    scene.setMaterialId(floor, SdfPath("/Mirror"));

    const GfFrustum camera = renderCamera();
    const int size = 64;
    PixelFilm film(size, size);

    draw(scene, cameraFrame(camera, size), film);

    const GfMatrix4d toFrame = worldToFrame(projector);
    int checked = 0;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const std::size_t pixel = y * size + x;

            ASSERT_EQ(3, film.primIds[pixel]) << "pixel " << x << ", " << y << " is not on the mirror";

            const GfRay ray = pixelRay(camera, x, y, size);
            const GfVec3d direction = ray.GetDirection().GetNormalized();
            const GfVec3d onMirror = ray.GetStartPoint() - direction * (ray.GetStartPoint()[2] / direction[2]);
            const GfVec3d reflected(direction[0], direction[1], -direction[2]);
            const GfVec3d onCard = onMirror + reflected * (cardZ / reflected[2]);
            const GfVec3d inFrame = toFrame.Transform(onCard);
            const double u = inFrame[0] * kPlateSize;
            const double v = inFrame[1] * kPlateSize;

            if (u <= 0. || v <= 0. || u >= kPlateSize || v >= kPlateSize) {
                continue;
            }
            const GfVec3f reflection = platePremultipliedAt(u, v);

            expectNear(GfVec4f(reflection[0], reflection[1], reflection[2], 1.f), film.colors[pixel], 1e-3f, "pixel " + std::to_string(x) + ", " + std::to_string(y));
            ++checked;
        }
    }
    EXPECT_GE(checked, 4 * kPlateSize * kPlateSize) << "too few mirror pixels see the plate";
    EXPECT_TRUE(scene.warnings().empty());
}

INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityProject3DBackend, ::testing::Values(Backend::Cpu, Backend::Gpu));

namespace {
const int kDiscSize = 16;
const GfVec3f kDiscColor(1.f, 0.6f, 0.2f);

// A disc of straight colour kDiscColor whose alpha falls off from 1 at two texels from the centre to 0 at
// seven, its colour kept where the alpha is 0 too, so that filtering leaves the straight colour alone.
bool
writeSoftDisc(const std::string& path)
{
    std::vector<unsigned char> bytes;

    for (int y = 0; y < kDiscSize; ++y) {
        for (int x = 0; x < kDiscSize; ++x) {
            const double r = std::hypot(x + 0.5 - 0.5 * kDiscSize, y + 0.5 - 0.5 * kDiscSize);
            const double alpha = std::min(1., std::max(0., (7. - r) / 5.));

            for (int c = 0; c < 3; ++c) {
                bytes.push_back((unsigned char)std::lround(255. * kDiscColor[c]));
            }
            bytes.push_back((unsigned char)std::lround(255. * alpha));
        }
    }

    HioImage::StorageSpec spec;

    spec.width = kDiscSize;
    spec.height = kDiscSize;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// The disc on a card filling the render camera's view at z = 0, projected from that camera, or for the
// reference read through the card's st as an emissive PreviewSurface with the disc's alpha as its presence
// opacity, which shows the same image where the camera's frame and st agree. With background, an opaque
// blue card at z = -1 that reflects nothing lies behind the left half of the view.
void
softDiscScene(UtilityScene& scene,
              const std::string& disc,
              bool projected,
              bool background)
{
    const GfFrustum camera = renderCamera();
    VtVec3fArray corners;

    for (const GfVec2d& ndc : { GfVec2d(-1., -1.), GfVec2d(1., -1.), GfVec2d(1., 1.), GfVec2d(-1., 1.) }) {
        const GfRay ray = camera.ComputeRay(ndc);
        const GfVec3d direction = ray.GetDirection();
        const GfVec3d onCard = ray.GetStartPoint() - direction * (ray.GetStartPoint()[2] / direction[2]);

        corners.push_back(GfVec3f(onCard));
    }

    UtilityTextureRef texture;

    texture.asset = disc;
    texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    UtilityMaterialDesc material;

    if (projected) {
        material.kind = UtilityMaterialDesc::eKindProject3D;
        material.projection.worldToProjector = worldToFrame(camera);
        material.projection.projectorOrigin = GfVec4f(0.3f, -0.2f, 6.f, 1.f);
        material.projection.plate = 0;
        material.textureRefs.push_back(texture);
    } else {
        UtilityTextureRef alpha = texture;

        alpha.firstChannel = 3;
        material.diffuseColor = GfVec3f(0.f);
        material.useSpecularWorkflow = true;
        material.opacityPresence = true;
        material.textureRefs = { texture, alpha };
        material.textures[UtilityMaterialDesc::eSlotEmissiveColor] = 0;
        material.textures[UtilityMaterialDesc::eSlotOpacity] = 1;
    }

    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/Card"), 7);

    scene.setTopology(card, corners, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setSt(card, true, UtilityScene::eColorBindingVertex, VtVec2fArray { GfVec2f(0.f, 0.f), GfVec2f(1.f, 0.f), GfVec2f(1.f, 1.f), GfVec2f(0.f, 1.f) });
    scene.setInstances(card, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Disc"), std::make_shared<const UtilityMaterialDesc>(material));
    scene.setMaterialId(card, SdfPath("/Disc"));
    if (!background) {
        return;
    }

    UtilityMaterialDesc blue;

    blue.diffuseColor = GfVec3f(0.f);
    blue.useSpecularWorkflow = true;
    blue.emissiveColor = GfVec3f(0.f, 0.f, 1.f);

    const UtilityScene::GeometryId back = scene.addGeometry(SdfPath("/Back"), 9);

    scene.setTopology(back,
                      VtVec3fArray { GfVec3f(-20.f, -20.f, -1.f), GfVec3f(0.3f, -20.f, -1.f), GfVec3f(0.3f, 20.f, -1.f), GfVec3f(-20.f, 20.f, -1.f) },
                      VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setInstances(back, { GfMatrix4d(1.) });
    scene.setMaterial(SdfPath("/Blue"), std::make_shared<const UtilityMaterialDesc>(blue));
    scene.setMaterialId(back, SdfPath("/Blue"));
}

class NatronUtilityProjectedAlpha : public NatronUtilityProject3DBackend {
};
} // anon namespace

// A soft-edged premultiplied image projected on a card is the image over what is behind the card: over
// nothing its colour divided by its alpha stays the image's straight colour all through the falloff, and
// over the blue card each pixel is that same pixel over blue, opaque, as the emissive card with the image's
// alpha as its opacity shows it.
TEST_P(NatronUtilityProjectedAlpha, ASoftEdgedProjectionIsTheImageOverWhatIsBehindIt)
{
    if (!ready()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("disc.png")).toStdString();
    ASSERT_TRUE(writeSoftDisc(path));

    // Four pixels a texel, so every lookup reads the full-size level.
    const int size = 4 * kDiscSize;
    WavefrontFrame frame = cameraFrame(renderCamera(), size);

    // Through the card and no further; nothing reflects.
    frame.maxRayDepth = 2;
    frame.reflectionDepth = 0;

    std::vector<std::vector<GfVec4f>> overNothing;
    std::vector<std::vector<GfVec4f>> overBlue;

    for (bool projected : { true, false }) {
        for (bool background : { false, true }) {
            UtilityScene scene;
            PixelFilm film(size, size);

            softDiscScene(scene, path, projected, background);
            draw(scene, frame, film);
            EXPECT_TRUE(scene.warnings().empty());
            (background ? overBlue : overNothing).push_back(film.colors);
        }
    }
    ASSERT_EQ(2u, overNothing.size());
    ASSERT_EQ(2u, overBlue.size());

    const std::vector<GfVec4f>& projectedOverNothing = overNothing[0];
    const std::vector<GfVec4f>& projectedOverBlue = overBlue[0];
    int soft = 0;
    int softOverBlue = 0;

    for (int y = 2; y < size - 2; ++y) {
        for (int x = 2; x < size - 2; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y) * size + x;
            const std::string where = "pixel " + std::to_string(x) + ", " + std::to_string(y);
            const GfVec4f over = projectedOverNothing[pixel];
            const float alpha = over[3];

            expectNear(overNothing[1][pixel], over, 2e-3f, where + " over nothing, against the emissive card");
            expectNear(overBlue[1][pixel], projectedOverBlue[pixel], 2e-3f, where + " over blue, against the emissive card");
            EXPECT_GE(alpha, 0.f) << where;
            EXPECT_LE(alpha, 1.f + 1e-5f) << where;
            if (alpha > 0.05f) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(kDiscColor[c], over[c] / alpha, 5e-3f) << where << " straight colour channel " << c;
                }
            }

            const bool soften = alpha > 0.05f && alpha < 0.95f;

            soft += soften ? 1 : 0;
            if (x < size / 2 - 1) {
                expectNear(GfVec4f(over[0], over[1], over[2] + (1.f - alpha), 1.f), projectedOverBlue[pixel], 2e-3f, where + " over blue");
                softOverBlue += soften ? 1 : 0;
            } else if (x > size / 2) {
                expectNear(over, projectedOverBlue[pixel], 2e-3f, where + " beside the blue card");
            }
        }
    }
    EXPECT_GE(soft, 100) << "too few pixels in the falloff";
    EXPECT_GE(softOverBlue, 40) << "too few pixels of the falloff over the blue card";
}

INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityProjectedAlpha, ::testing::Values(Backend::Cpu, Backend::Gpu, Backend::GpuRaster));

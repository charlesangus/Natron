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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QString>
#include <QTemporaryDir>

#include <pxr/base/plug/registry.h>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ViewIdx.h"
#include "ProjectionTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/TestWatchdog.h"
#include "ofxNatron.h"

NATRON_NAMESPACE_USING

/*
 * MoonRay networks built from the native MaterialX shaders (materialx_shaders' ND_* rdl2 DSOs), each
 * on a material's moonray render context and read through USDRead into a USDRender set to MoonRay.
 *
 * The camera at (6, 0, 0) looks down -X through a lens whose frame is 3.49 units either side of the
 * axis at the origin. The noise scene's sphere of radius 2 at the origin is a disc of about 19 pixels
 * radius at the centre of the 64 x 64 frame; it is lit by a white dome alone, so a Lambertian albedo
 * comes back unshaded and every change across the sphere is the network's. The texture scene's
 * quad spans z = 3 to -3 at x = 0, u running from the left of the frame to the right.
 */

namespace {
const int kSize = 64;
const int kCentre = kSize / 2;
const char* const kCamera = "/World/Cam";
const char* const kTexture = NATRON_TESTS_FIXTURES_DIR "/moonray-texture.tx";
const char* const kGoldenNoise = "MoonRayMtlxNoiseNetwork";
const char* const kGoldenImageFile = "MoonRayMtlxImageFile";

const char* const kSceneHeader = "#usda 1.0\n"
                                 "(\n"
                                 "    defaultPrim = \"World\"\n"
                                 "    metersPerUnit = 0.01\n"
                                 "    timeCodesPerSecond = 24\n"
                                 "    upAxis = \"Y\"\n"
                                 ")\n"
                                 "\n"
                                 "def Xform \"World\"\n"
                                 "{\n"
                                 "    def Camera \"Cam\"\n"
                                 "    {\n"
                                 "        float focalLength = 18\n"
                                 "        float horizontalAperture = 20.955\n"
                                 "        float verticalAperture = 20.955\n"
                                 "        float2 clippingRange = (0.1, 100)\n"
                                 "        double3 xformOp:translate = (6, 0, 0)\n"
                                 "        float xformOp:rotateY = 90\n"
                                 "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateY\"]\n"
                                 "    }\n";

// Object-space position into a 3D noise of 0.5 +/- 0.5, tinted by (1, 0.5, 0.25).
const char* const kNoiseScene = "    def DomeLight \"Dome\"\n"
                                "    {\n"
                                "        float inputs:intensity = 1\n"
                                "    }\n"
                                "\n"
                                "    def Sphere \"Ball\" (\n"
                                "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                "    )\n"
                                "    {\n"
                                "        double radius = 2\n"
                                "        rel material:binding = </World/Looks/Noise>\n"
                                "    }\n"
                                "\n"
                                "    def Scope \"Looks\"\n"
                                "    {\n"
                                "        def Material \"Noise\"\n"
                                "        {\n"
                                "            token outputs:moonray:surface.connect = </World/Looks/Noise/Surface.outputs:surface>\n"
                                "\n"
                                "            def Shader \"Surface\"\n"
                                "            {\n"
                                "                uniform token info:id = \"DwaBaseMaterial\"\n"
                                "                color3f inputs:albedo.connect = </World/Looks/Noise/Tint.outputs:out>\n"
                                "                float inputs:specular = 0\n"
                                "                float inputs:roughness = 1\n"
                                "                token outputs:surface\n"
                                "            }\n"
                                "\n"
                                "            def Shader \"Tint\"\n"
                                "            {\n"
                                "                uniform token info:id = \"ND_multiply_color3\"\n"
                                "                color3f inputs:in1.connect = </World/Looks/Noise/Noise.outputs:out>\n"
                                "                color3f inputs:in2 = (1, 0.5, 0.25)\n"
                                "                color3f outputs:out\n"
                                "            }\n"
                                "\n"
                                "            def Shader \"Noise\"\n"
                                "            {\n"
                                "                uniform token info:id = \"ND_noise3d_color3\"\n"
                                "                color3f inputs:amplitude = (0.5, 0.5, 0.5)\n"
                                "                float inputs:pivot = 0.5\n"
                                "                float3 inputs:position.connect = </World/Looks/Noise/Position.outputs:out>\n"
                                "                color3f outputs:out\n"
                                "            }\n"
                                "\n"
                                "            def Shader \"Position\"\n"
                                "            {\n"
                                "                uniform token info:id = \"ND_position_vector3\"\n"
                                "                float3 outputs:out\n"
                                "            }\n"
                                "        }\n"
                                "    }\n"
                                "}\n";

// The fixture texture through ND_image_color3 on the texture coordinates' default, primvars:st.
std::string
imageFileScene(const std::string& texture)
{
    return std::string(
               "    def DistantLight \"Key\"\n"
               "    {\n"
               "        float inputs:intensity = 3\n"
               "        float xformOp:rotateY = 90\n"
               "        uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n"
               "    }\n"
               "\n"
               "    def DomeLight \"Fill\"\n"
               "    {\n"
               "        float inputs:intensity = 0.3\n"
               "    }\n"
               "\n"
               "    def Mesh \"Quad\" (\n"
               "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
               "    )\n"
               "    {\n"
               "        uniform bool doubleSided = 0\n"
               "        int[] faceVertexCounts = [4]\n"
               "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
               "        point3f[] points = [(0, -3, 3), (0, -3, -3), (0, 3, -3), (0, 3, 3)]\n"
               "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
               "            interpolation = \"vertex\"\n"
               "        )\n"
               "        rel material:binding = </World/Looks/Image>\n"
               "    }\n"
               "\n"
               "    def Scope \"Looks\"\n"
               "    {\n"
               "        def Material \"Image\"\n"
               "        {\n"
               "            token outputs:moonray:surface.connect = </World/Looks/Image/Surface.outputs:surface>\n"
               "\n"
               "            def Shader \"Surface\"\n"
               "            {\n"
               "                uniform token info:id = \"DwaBaseMaterial\"\n"
               "                color3f inputs:albedo.connect = </World/Looks/Image/Texture.outputs:out>\n"
               "                float inputs:specular = 0\n"
               "                float inputs:roughness = 1\n"
               "                token outputs:surface\n"
               "            }\n"
               "\n"
               "            def Shader \"Texture\"\n"
               "            {\n"
               "                uniform token info:id = \"ND_image_color3\"\n"
               // A string, not an asset: hdMoonray does not convert an asset path into the shader's
               // String attribute, and an asset here renders the quad black.
               "                string inputs:file = \"")
        + texture + "\"\n"
                    "                color3f outputs:out\n"
                    "            }\n"
                    "        }\n"
                    "    }\n"
                    "}\n";
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
bool
moonRayOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
        return true;
    }
    const char* reason = "OpenUSD has no hd_moonray plug-in registered; this build image predates the "
                         "MoonRay render delegate (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

std::size_t
pixel(int row,
      int column)
{
    return (std::size_t)row * kSize + (std::size_t)column;
}

std::string
messageOf(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}
} // anon namespace

class USDRenderMoonRayMtlxShadersTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        BaseTest::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("teardown: renderer settings");
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        TestWatchdog::setPhase("teardown: release cpu engines");
        HydraRender::releaseAllCpuEngines();
        TestWatchdog::setPhase("teardown: release scene queries");
        SceneQueryPool::instance().releaseIdle();
        TestWatchdog::setPhase("teardown: base");
        BaseTest::TearDown();
        _watchdog.stop();
    }

    TestWatchdog _watchdog;
    QTemporaryDir _dir;

    template <typename KNOB>
    static KNOB* knob(const NodePtr& node,
                      const char* name)
    {
        KNOB* k = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_TRUE(k != nullptr) << node->getPluginID() << " has no knob " << name;

        return k;
    }

    static bool selectRenderer(KnobChoice* knob,
                               const std::string& id)
    {
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                knob->setValue((int)i);

                return true;
            }
        }

        return false;
    }

    // body after the shared header, written as name in the test's own directory. Empty after a
    // gtest failure.
    std::string writeScene(const char* name,
                           const std::string& body)
    {
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return std::string();
        }
        const std::string path = QDir(_dir.path()).filePath(QString::fromUtf8(name)).toStdString();
        std::ofstream out(path.c_str());
        out << kSceneHeader << "\n"
            << body;
        out.close();
        if (!out) {
            ADD_FAILURE() << "cannot write " << path;

            return std::string();
        }

        return path;
    }

    // scene read by a USDRead into a USDRenderSettings framing kCamera at kSize x kSize, into a
    // USDRender set to MoonRay. Null after a gtest failure.
    NodePtr createGraph(const std::string& scene)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(read, kUSDReadParamFile);
        KnobChoice* renderer = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!file || !renderer) {
            return NodePtr();
        }
        file->setValue(scene);
        if (!selectRenderer(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return NodePtr();
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return NodePtr();
        }

        return render;
    }

    static bool renderColour(const NodePtr& node,
                             RenderedPlane* rgba)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize),
                                               std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error);
        TestWatchdog::setPhase("test body");
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1u) || (planes[0].pixels.size() != (std::size_t)kSize * kSize * 4)) {
            ADD_FAILURE() << "no RGBA plane of the format's size";

            return false;
        }
        *rgba = planes[0];

        return true;
    }
};

// A noise is neither black, which an unbound multiply gives, nor flat, which a default albedo gives,
// and keeps the multiply's tint whatever its value.
TEST_F(USDRenderMoonRayMtlxShadersTest, GoldenNoiseIntoMultiplyIntoTheAlbedo)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string scene = writeScene("mtlx-noise.usda", kNoiseScene);
    ASSERT_FALSE(scene.empty());
    NodePtr render = createGraph(scene);
    ASSERT_TRUE(bool(render));
    RenderedPlane rgba;
    ASSERT_TRUE(renderColour(render, &rgba));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);

    const int inside = 14;
    float lowest = 1e30f;
    float highest = -1e30f;
    double red = 0.;
    double green = 0.;
    double blue = 0.;
    std::size_t count = 0;
    for (int y = kCentre - inside; y <= kCentre + inside; ++y) {
        for (int x = kCentre - inside; x <= kCentre + inside; ++x) {
            if ((x - kCentre) * (x - kCentre) + (y - kCentre) * (y - kCentre) > inside * inside) {
                continue;
            }
            const std::size_t i = pixel(y, x) * 4;
            lowest = std::min(lowest, rgba.pixels[i]);
            highest = std::max(highest, rgba.pixels[i]);
            red += rgba.pixels[i];
            green += rgba.pixels[i + 1];
            blue += rgba.pixels[i + 2];
            ++count;
        }
    }
    ASSERT_GT(count, 0u);
    red /= (double)count;
    green /= (double)count;
    blue /= (double)count;
    EXPECT_GT(red, 0.05) << "the sphere renders black";
    EXPECT_GT(highest - lowest, 0.05f) << "the sphere's red is flat at " << lowest;
    EXPECT_NEAR(0.5, green / red, 0.1) << "mean (" << red << ", " << green << ", " << blue << ")";
    EXPECT_NEAR(0.25, blue / red, 0.1) << "mean (" << red << ", " << green << ", " << blue << ")";

    ProjectionTestUtils::matchGoldenCrop(rgba, RectI(0, 0, kSize, kSize), kGoldenNoise);
}

// The left half of the fixture is a fine grey checker, the right a ramp whose red rises and blue
// falls with u, so the quad is neutral on the left of the frame and red on the right.
TEST_F(USDRenderMoonRayMtlxShadersTest, GoldenImageReadsATiledFile)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string scene = writeScene("mtlx-image-file.usda", imageFileScene(kTexture));
    ASSERT_FALSE(scene.empty());
    NodePtr render = createGraph(scene);
    ASSERT_TRUE(bool(render));
    RenderedPlane rgba;
    ASSERT_TRUE(renderColour(render, &rgba));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);

    const std::size_t left = pixel(kCentre, 12) * 4;
    const std::size_t right = pixel(kCentre, 56) * 4;
    const float leftR = rgba.pixels[left];
    const float leftB = rgba.pixels[left + 2];
    const float rightR = rgba.pixels[right];
    const float rightB = rgba.pixels[right + 2];
    EXPECT_GT(leftR, 0.05f) << "the quad renders black";
    EXPECT_NEAR(leftR, leftB, 0.25f * leftR) << "the checker half is not neutral";
    EXPECT_GT(rightR, 3.f * rightB) << "the ramp half renders (" << rightR << ", " << rgba.pixels[right + 1] << ", " << rightB << ")";

    ProjectionTestUtils::matchGoldenCrop(rgba, RectI(0, 0, kSize, kSize), kGoldenImageFile);
}

// A solid texture in the live texture store under a URI of its own, so that a scene naming it reads
// this texture and no other.
TEST_F(USDRenderMoonRayMtlxShadersTest, ALiveTextureOnAnImageFollowsItsSource)
{
    if (!moonRayOrSkip()) {
        return;
    }
    struct Solid {
        const char* name;
        float red;
        float blue;
    };
    const Solid solids[2] = { { "RedTex", 1.f, 0.f }, { "BlueTex", 0.f, 1.f } };
    float centre[2][3] = {};
    for (int n = 0; n < 2; ++n) {
        std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(4, 4);
        ASSERT_TRUE(bool(buffer));
        for (int y = 0; y < 4; ++y) {
            float* row = buffer->getRow(y);
            for (int x = 0; x < 4; ++x) {
                row[4 * x + 0] = solids[n].red;
                row[4 * x + 1] = 0.f;
                row[4 * x + 2] = solids[n].blue;
                row[4 * x + 3] = 1.f;
            }
        }
        const std::string uri = LiveTextureSource::makeUri(solids[n].name, "rgba", 0x5eedULL + (unsigned long long)n);
        LiveTextureStore::instance().insert(uri, buffer);
        const std::string scene = writeScene(n ? "mtlx-live-image-b.usda" : "mtlx-live-image-a.usda", imageFileScene(uri));
        ASSERT_FALSE(scene.empty());
        NodePtr render = createGraph(scene);
        ASSERT_TRUE(bool(render));
        std::vector<RenderedPlane> planes;
        std::string error;
        // Bypassing the caches would empty the store before the render reads it.
        const bool ok = renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize),
                                               std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, false);
        EXPECT_TRUE(ok) << error;
        ASSERT_TRUE(ok && (planes.size() == 1u) && (planes[0].pixels.size() == (std::size_t)kSize * kSize * 4));
        EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
        const std::size_t i = pixel(kCentre, kCentre) * 4;
        for (int c = 0; c < 3; ++c) {
            centre[n][c] = planes[0].pixels[i + c];
        }
        LiveTextureStore::instance().clear();
    }
    EXPECT_GT(centre[0][0], 0.05f);
    EXPECT_GT(centre[0][0], 5.f * centre[0][2]) << "the first texture renders (" << centre[0][0] << ", " << centre[0][1] << ", " << centre[0][2] << ")";
    EXPECT_GT(centre[1][2], 0.05f);
    EXPECT_GT(centre[1][2], 5.f * centre[1][0]) << "the second texture renders (" << centre[1][0] << ", " << centre[1][1] << ", " << centre[1][2] << ")";
}

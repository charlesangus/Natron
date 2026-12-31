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

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const int kRenderSize = 16;
const double kCameraZ = 30.;

// A quad facing +Z wider than the frame whose u runs along +X, or along -X when mirrored, under a pure diffuse
// UsdPreviewSurface whose constant tangent-space normal is (nx, ny, nz); without st the quad has no tangents.
std::string
stage(bool withSt,
      bool mirrored,
      const std::string& normal)
{
    std::string st;

    if (withSt) {
        st = mirrored ? "    texCoord2f[] primvars:st = [(1, 0), (0, 0), (0, 1), (1, 1)] (interpolation = \"vertex\")\n"
                      : "    texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = \"vertex\")\n";
    }

    return std::string("#usda 1.0\n"
                       "def Mesh \"Ground\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                       "    int[] faceVertexCounts = [4]\n"
                       "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                       "    point3f[] points = [(-20, -20, 0), (20, -20, 0), (20, 20, 0), (-20, 20, 0)]\n"
                       "    rel material:binding = </Surface>\n")
        + st + "}\n"
               "def Material \"Surface\" {\n"
               "    token outputs:surface.connect = </Surface/Shader.outputs:surface>\n"
               "    def Shader \"Shader\" {\n"
               "        uniform token info:id = \"UsdPreviewSurface\"\n"
               "        color3f inputs:diffuseColor = (1, 1, 1)\n"
               "        int inputs:useSpecularWorkflow = 1\n"
               "        color3f inputs:specularColor = (0, 0, 0)\n"
        + (normal.empty() ? std::string() : "        normal3f inputs:normal = " + normal + "\n")
        + "        token outputs:surface\n"
          "    }\n"
          "}\n"
          "def DistantLight \"Sun\" {\n"
          "    float inputs:angle = 0\n"
          "    float inputs:intensity = "
        + std::to_string(M_PI) + "\n"
        + "    float xformOp:rotateY = 45\n"
          "    uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n"
          "}\n";
}

// The red channel at the middle of the frame of the stage drawn on a device: the cosine of the shading normal to the
// light, which sits 45 degrees off the quad's normal towards +X.
float
shadedCosine(const std::string& usda,
             const char* device)
{
    RenderDelegates::list();

    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString(usda));

    const UsdStageRefPtr usdStage = UsdStage::Open(layer);
    UsdImagingGLEngine::Parameters parameters;

    parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
    parameters.gpuEnabled = false;

    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> engine;
    {
        const EngineLifecycle::Section section;

        engine.reset(new UsdImagingGLEngine(parameters));
    }
    engine->SetEnablePresentation(false);
    EXPECT_TRUE(engine->SetRendererAovs({ HdAovTokens->color }));
    engine->SetRendererSetting(TfToken(kUtilitySettingPixelSamples), VtValue(int(1)));
    engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(int(0)));
    engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(false));
    engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
    engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(device)));

    GfFrustum camera;

    camera.SetPerspective(45., 1., 0.1, 1000.);
    camera.SetPosition(GfVec3d(0., 0., kCameraZ));

    UsdImagingGLRenderParams params;

    params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
    params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
    params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
    params.highlight = false;

    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

    do {
        engine->SetRenderBufferSize(GfVec2i(kRenderSize, kRenderSize));
        engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kRenderSize, kRenderSize)));
        engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());
        engine->Render(usdStage->GetPseudoRoot(), params);
        if (!engine->IsConverged()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } while (!engine->IsConverged() && std::chrono::steady_clock::now() < end);
    EXPECT_TRUE(engine->IsConverged());
    EXPECT_EQ(std::string(), VtDictionaryGet<std::string>(engine->GetRenderStats(), kUtilityStatWarning, VtDefault = std::string()));

    HdRenderBuffer* buffer = engine->GetAovRenderBuffer(HdAovTokens->color);

    if (!buffer) {
        ADD_FAILURE() << "no colour buffer";

        return 0.f;
    }

    const GfVec4f* pixels = static_cast<const GfVec4f*>(buffer->Map());
    const float value = pixels[(kRenderSize / 2) * kRenderSize + kRenderSize / 2][0];

    buffer->Unmap();

    return value;
}

const float kTolerance = 3e-3f;

// n . L for a light 45 degrees off +Z towards +X.
float
cosineToLight(float nx,
              float nz)
{
    return static_cast<float>((nx + nz) * std::sqrt(0.5));
}

void
expectNormalMapShading(const char* device)
{
    const float flat = cosineToLight(0.f, 1.f);

    EXPECT_NEAR(flat, shadedCosine(stage(true, false, ""), device), kTolerance) << "no map";
    EXPECT_NEAR(flat, shadedCosine(stage(true, false, "(0, 0, 1)"), device), kTolerance) << "flat map";
    EXPECT_NEAR(flat, shadedCosine(stage(true, true, "(0, 0, 1)"), device), kTolerance) << "flat map, mirrored";

    // The tilt follows the tangent, which runs along the quad's u.
    EXPECT_NEAR(cosineToLight(0.6f, 0.8f), shadedCosine(stage(true, false, "(0.6, 0, 0.8)"), device), kTolerance) << "u along +X";
    EXPECT_NEAR(cosineToLight(-0.6f, 0.8f), shadedCosine(stage(true, true, "(0.6, 0, 0.8)"), device), kTolerance) << "u along -X";
    EXPECT_NEAR(cosineToLight(0.f, 0.8f), shadedCosine(stage(true, false, "(0, 0.6, 0.8)"), device), kTolerance) << "bitangent along +Y";

    // Without texture coordinates the frame falls back to the triangle's first edge.
    EXPECT_NEAR(cosineToLight(0.6f, 0.8f), shadedCosine(stage(false, false, "(0.6, 0, 0.8)"), device), kTolerance) << "no st";
}
} // anon namespace

TEST(NatronUtilityNormalMap, CpuDecodesThroughTheVertexTangent)
{
    expectNormalMapShading(kUtilityDeviceCpu);
}

#ifdef NATRON_HAVE_GPU
TEST(NatronUtilityNormalMap, GpuDecodesThroughTheVertexTangent)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }
    expectNormalMapShading(kUtilityDeviceGpu);
}
#endif

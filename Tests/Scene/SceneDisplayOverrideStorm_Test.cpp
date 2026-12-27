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

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Engine/Nodes/Scene/HeadlessGLContext.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneDisplayOverrides.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormGLSection.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const int kSize = 64;

void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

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
    std::cout << "[  SKIPPED ] SceneDisplayOverrideStorm: " << error << std::endl;

    return true;
}

// /Quad fills the view, bound to /Looks/Red, a rough red UsdPreviewSurface; it has no displayColor
// of its own.
UsdStageRefPtr
makeRedQuad()
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Quad"));
    mesh.CreatePointsAttr(VtValue(VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f), GfVec3f(-10.f, 10.f, 0.f) }));
    mesh.CreateFaceVertexCountsAttr(VtValue(VtIntArray { 4 }));
    mesh.CreateFaceVertexIndicesAttr(VtValue(VtIntArray { 0, 1, 2, 3 }));
    mesh.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->none));
    mesh.CreateDoubleSidedAttr(VtValue(true));
    mesh.CreateExtentAttr(VtValue(VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f) }));

    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, SdfPath("/Looks/Red"));
    UsdShadeShader surface = UsdShadeShader::Define(stage, SdfPath("/Looks/Red/Surface"));
    surface.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));
    surface.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f).Set(GfVec3f(1.f, 0.f, 0.f));
    surface.CreateInput(TfToken("roughness"), SdfValueTypeNames->Float).Set(1.f);
    material.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(), TfToken("surface"));
    UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

    return stage;
}

// A Storm engine over @p stage, built with a SceneDrawFilter, drawn offscreen into its colour AOV
// under the viewer's headlight.
class StormView {
public:
    explicit StormView(const UsdStageRefPtr& stage)
        : _stage(stage)
    {
        std::string error;
        _context = HeadlessGLContext::create(&error);
        if (!_context || !GarchGLApiLoad()) {
            _error = error.empty() ? std::string("GL entry points could not be loaded") : error;

            return;
        }
        SceneDrawFilter::registerForAllRenderers();
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken(kRenderDelegateStormId);
        StormGLSection section;
        {
            const SceneDrawFilter::EngineScope scope;
            _engine.reset(new UsdImagingGLEngine(parameters));
            _filterId = scope.getInstanceId();
        }
        section.collectWith(_engine->GetHgi());
        _engine->SetEnablePresentation(false);
        if (!_engine->SetRendererAovs({ HdAovTokens->color })) {
            _error = "Storm took no colour AOV";
        }
        if (!get_pointer(SceneDrawFilter::find(_filterId))) {
            _error = "the engine got no SceneDrawFilter";
        }
    }

    ~StormView()
    {
        if (_context && _context->makeCurrent()) {
            StormGLSection section;
            _engine.reset();
        } else {
            (void)_engine.release();
        }
        _context.reset();
    }

    StormView(const StormView&) = delete;
    StormView& operator=(const StormView&) = delete;

    const std::string& error() const { return _error; }

    SceneDrawFilter* filter() const { return get_pointer(SceneDrawFilter::find(_filterId)); }

    // The colour AOV of one frame, its bytes as the render buffer holds them; empty with error()
    // set when it cannot be read.
    std::vector<unsigned char> render()
    {
        std::vector<unsigned char> bytes;
        StormGLSection section;
        section.collectWith(_engine->GetHgi());
        const GfFrustum frustum = viewFrustum();
        _engine->SetRenderBufferSize(GfVec2i(kSize, kSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
        setHeadlight();
        const UsdImagingGLRenderParams params = renderParams();
        for (int pass = 0; pass < 8; ++pass) {
            _engine->Render(_stage->GetPseudoRoot(), params);
            if (_engine->IsConverged()) {
                break;
            }
        }
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);
        if (!buffer) {
            _error = "Storm rendered no colour AOV";

            return bytes;
        }
        buffer->Resolve();
        _width = buffer->GetWidth();
        _height = buffer->GetHeight();
        _format = buffer->GetFormat();
        const unsigned char* const data = static_cast<const unsigned char*>(buffer->Map());
        if (!data) {
            _error = "the colour AOV could not be read back";

            return bytes;
        }
        bytes.assign(data, data + _width * _height * HdDataSizeOfFormat(_format));
        buffer->Unmap();

        return bytes;
    }

    // The centre pixel of @p bytes, a frame render() returned.
    GfVec4f centreOf(const std::vector<unsigned char>& bytes)
    {
        GfVec4f colour(0.f);
        const std::size_t pixel = (_height / 2) * _width + (_width / 2);
        const std::size_t stride = HdDataSizeOfFormat(_format);
        if ((pixel + 1) * stride > bytes.size()) {
            _error = "the frame is smaller than the colour AOV";

            return colour;
        }
        const unsigned char* const at = bytes.data() + pixel * stride;
        for (int c = 0; c < 4; ++c) {
            if (_format == HdFormatFloat16Vec4) {
                GfHalf h;
                std::memcpy(&h, at + c * sizeof(GfHalf), sizeof(h));
                colour[c] = float(h);
            } else if (_format == HdFormatFloat32Vec4) {
                std::memcpy(&colour[c], at + c * sizeof(float), sizeof(float));
            } else if (_format == HdFormatUNorm8Vec4) {
                colour[c] = float(at[c]) / 255.f;
            } else {
                _error = "the colour AOV has an unexpected format";
            }
        }

        return colour;
    }

private:
    static GfFrustum viewFrustum()
    {
        GfFrustum frustum;
        frustum.SetPerspective(45., 1., 0.1, 100.);
        frustum.SetPosition(GfVec3d(0.3, 0.4, 6.));

        return frustum;
    }

    static UsdImagingGLRenderParams renderParams()
    {
        UsdImagingGLRenderParams params;
        params.frame = UsdTimeCode::Default();
        params.enableLighting = true;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;

        return params;
    }

    // As the viewer lights a stage with no lights of its own.
    void setHeadlight()
    {
        GlfSimpleLight light;
        light.SetIsCameraSpaceLight(true);
        light.SetPosition(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetAmbient(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetDiffuse(GfVec4f(1.f, 1.f, 1.f, 1.f));
        light.SetSpecular(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        GlfSimpleMaterial material;
        material.SetAmbient(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        material.SetSpecular(GfVec4f(0.1f, 0.1f, 0.1f, 1.f));
        material.SetShininess(32.);
        _engine->SetLightingState(GlfSimpleLightVector(1, light), material, GfVec4f(0.01f, 0.01f, 0.01f, 1.f));
    }

    UsdStageRefPtr _stage;
    std::unique_ptr<HeadlessGLContext> _context;
    std::unique_ptr<UsdImagingGLEngine> _engine;
    std::string _filterId;
    std::string _error;
    std::size_t _width = 0;
    std::size_t _height = 0;
    HdFormat _format = HdFormatInvalid;
};

// Green down the left edge, blue down the right.
SceneDisplayOverrides
greenBlueQuad()
{
    SceneDisplayOverrides overrides;
    overrides[SdfPath("/Quad")] = SceneDisplayOverride { VtVec3fArray { GfVec3f(0.f, 1.f, 0.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(0.f, 1.f, 0.f) },
                                                         HdPrimvarSchemaTokens->vertex };

    return overrides;
}

} // namespace

TEST(SceneDisplayOverrideStorm, AVertexColourOverrideReplacesTheBoundMaterial)
{
    if (skipWithoutGL()) {
        return;
    }
    StormView view(makeRedQuad());
    ASSERT_TRUE(view.error().empty()) << view.error();
    const GfVec4f red = view.centreOf(view.render());
    ASSERT_TRUE(view.error().empty()) << view.error();
    EXPECT_GT(red[0], 0.3f) << red;
    EXPECT_LT(red[1], 0.05f) << red;
    EXPECT_LT(red[2], 0.05f) << red;

    view.filter()->applyDisplayOverrides(greenBlueQuad());
    const GfVec4f overridden = view.centreOf(view.render());
    ASSERT_TRUE(view.error().empty()) << view.error();

    EXPECT_LT(overridden[0], 0.05f) << overridden;
    EXPECT_GT(overridden[1], 0.1f) << overridden;
    EXPECT_GT(overridden[2], 0.1f) << overridden;
}

TEST(SceneDisplayOverrideStorm, ClearingTheOverrideRestoresTheFrameExactly)
{
    if (skipWithoutGL()) {
        return;
    }
    StormView view(makeRedQuad());
    ASSERT_TRUE(view.error().empty()) << view.error();
    (void)view.render();
    const std::vector<unsigned char> before = view.render();
    ASSERT_TRUE(view.error().empty()) << view.error();
    ASSERT_FALSE(before.empty());

    view.filter()->applyDisplayOverrides(greenBlueQuad());
    const std::vector<unsigned char> overridden = view.render();
    ASSERT_TRUE(view.error().empty()) << view.error();
    EXPECT_TRUE(overridden != before) << "the override changed nothing drawn";

    view.filter()->clearDisplayOverrides();
    const std::vector<unsigned char> after = view.render();
    ASSERT_TRUE(view.error().empty()) << view.error();

    EXPECT_TRUE(after == before) << "clearing the override left a different frame";
}

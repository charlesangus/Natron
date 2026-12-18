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

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HeadlessGLContext.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/StormGLSection.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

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
    std::cout << "[  SKIPPED ] USDPreviewSurfaceStorm: " << error << std::endl;

    return true;
}

// A Storm engine over stage, drawn offscreen into its colour AOV under the viewer's headlight.
class StormView {
public:
    explicit StormView(const PXR_NS::UsdStageRefPtr& stage)
        : _stage(stage)
    {
        std::string error;
        _context = HeadlessGLContext::create(&error);
        if (!_context || !PXR_NS::internal::GLApi::GarchGLApiLoad()) {
            _error = error.empty() ? std::string("GL entry points could not be loaded") : error;

            return;
        }
        PXR_NS::UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = PXR_NS::TfToken(kRenderDelegateStormId);
        StormGLSection section;
        _engine.reset(new PXR_NS::UsdImagingGLEngine(parameters));
        section.collectWith(_engine->GetHgi());
        _engine->SetEnablePresentation(false);
        if (!_engine->SetRendererAovs({ PXR_NS::HdAovTokens->color })) {
            _error = "Storm took no colour AOV";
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

    // The centre pixel of one frame; zero with error() set when it cannot be read.
    PXR_NS::GfVec4f renderCentre()
    {
        PXR_NS::GfVec4f colour(0.f);
        StormGLSection section;
        section.collectWith(_engine->GetHgi());
        const PXR_NS::GfFrustum frustum = viewFrustum();
        _engine->SetRenderBufferSize(PXR_NS::GfVec2i(kSize, kSize));
        _engine->SetFraming(PXR_NS::CameraUtilFraming(PXR_NS::GfRect2i(PXR_NS::GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
        setHeadlight();
        const PXR_NS::UsdImagingGLRenderParams params = renderParams();
        for (int pass = 0; pass < 8; ++pass) {
            _engine->Render(_stage->GetPseudoRoot(), params);
            if (_engine->IsConverged()) {
                break;
            }
        }
        PXR_NS::HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(PXR_NS::HdAovTokens->color);
        if (!buffer) {
            _error = "Storm rendered no colour AOV";

            return colour;
        }
        buffer->Resolve();
        const std::size_t width = buffer->GetWidth();
        const std::size_t height = buffer->GetHeight();
        const PXR_NS::HdFormat format = buffer->GetFormat();
        const unsigned char* const data = static_cast<const unsigned char*>(buffer->Map());
        if (!data) {
            _error = "the colour AOV could not be read back";

            return colour;
        }
        const std::size_t stride = PXR_NS::HdDataSizeOfFormat(format);
        const unsigned char* const at = data + ((height / 2) * width + (width / 2)) * stride;
        for (int c = 0; c < 4; ++c) {
            if (format == PXR_NS::HdFormatFloat16Vec4) {
                PXR_NS::GfHalf h;
                std::memcpy(&h, at + c * sizeof(PXR_NS::GfHalf), sizeof(h));
                colour[c] = float(h);
            } else if (format == PXR_NS::HdFormatFloat32Vec4) {
                std::memcpy(&colour[c], at + c * sizeof(float), sizeof(float));
            } else if (format == PXR_NS::HdFormatUNorm8Vec4) {
                colour[c] = float(at[c]) / 255.f;
            } else {
                _error = "the colour AOV has an unexpected format";
            }
        }
        buffer->Unmap();

        return colour;
    }

private:
    static PXR_NS::GfFrustum viewFrustum()
    {
        PXR_NS::GfFrustum frustum;
        frustum.SetPerspective(45., 1., 0.1, 100.);
        frustum.SetPosition(PXR_NS::GfVec3d(0.3, 0.4, 6.));

        return frustum;
    }

    static PXR_NS::UsdImagingGLRenderParams renderParams()
    {
        PXR_NS::UsdImagingGLRenderParams params;
        params.frame = PXR_NS::UsdTimeCode::Default();
        params.enableLighting = true;
        params.clearColor = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = PXR_NS::HdxColorCorrectionTokens->disabled;
        params.highlight = false;

        return params;
    }

    // As the viewer lights a stage with no lights of its own.
    void setHeadlight()
    {
        PXR_NS::GlfSimpleLight light;
        light.SetIsCameraSpaceLight(true);
        light.SetPosition(PXR_NS::GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetAmbient(PXR_NS::GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetDiffuse(PXR_NS::GfVec4f(1.f, 1.f, 1.f, 1.f));
        light.SetSpecular(PXR_NS::GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        PXR_NS::GlfSimpleMaterial material;
        material.SetAmbient(PXR_NS::GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        material.SetSpecular(PXR_NS::GfVec4f(0.1f, 0.1f, 0.1f, 1.f));
        material.SetShininess(32.);
        _engine->SetLightingState(PXR_NS::GlfSimpleLightVector(1, light), material, PXR_NS::GfVec4f(0.01f, 0.01f, 0.01f, 1.f));
    }

    PXR_NS::UsdStageRefPtr _stage;
    std::unique_ptr<HeadlessGLContext> _context;
    std::unique_ptr<PXR_NS::UsdImagingGLEngine> _engine;
    std::string _error;
};

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobStringBase* knob = dynamic_cast<KnobStringBase*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

} // namespace

class USDPreviewSurfaceStormTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // The centre pixel of /Quad, which fills the view with red displayColor and st coordinates,
    // bound to the white, specular-free material the USDPreviewSurface node authors; texturePath,
    // when not empty, is the diffuse texture.
    PXR_NS::GfVec4f drawQuad(bool multiplyByPrimvar,
                             const std::string& texturePath)
    {
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
        EXPECT_TRUE(bool(material));
        if (!material) {
            return PXR_NS::GfVec4f(0.f);
        }
        material->setScriptName("Material1");
        KnobColor* diffuse = dynamic_cast<KnobColor*>(material->getKnobByName(kUSDPreviewSurfaceParamDiffuseColor).get());
        EXPECT_TRUE(diffuse != NULL);
        if (!diffuse) {
            return PXR_NS::GfVec4f(0.f);
        }
        for (int dimension = 0; dimension < 3; ++dimension) {
            diffuse->setValue(1., ViewSpec::all(), dimension);
        }
        if (!texturePath.empty()) {
            setString(material, kUSDPreviewSurfaceParamDiffuseTexture, texturePath);
        }
        // The MaterialX surface lights its specular lobe with the headlight's full colour, so the
        // default 0.04 reflectance puts a grey highlight on the centre pixel; the black specular
        // colour of the specular workflow leaves only the diffuse there.
        setBool(material, kUSDPreviewSurfaceParamUseSpecularWorkflow, true);
        setBool(material, kUSDPreviewSurfaceParamDiffuseMultiplyByPrimvar, multiplyByPrimvar);

        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  material->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return PXR_NS::GfVec4f(0.f);
        }
        const PXR_NS::UsdShadeMaterial shadeMaterial(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1")));
        EXPECT_TRUE(bool(shadeMaterial));
        if (!shadeMaterial) {
            return PXR_NS::GfVec4f(0.f);
        }

        PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/Quad"));
        mesh.CreatePointsAttr(PXR_NS::VtValue(PXR_NS::VtVec3fArray { PXR_NS::GfVec3f(-10.f, -10.f, 0.f), PXR_NS::GfVec3f(10.f, -10.f, 0.f), PXR_NS::GfVec3f(10.f, 10.f, 0.f), PXR_NS::GfVec3f(-10.f, 10.f, 0.f) }));
        mesh.CreateFaceVertexCountsAttr(PXR_NS::VtValue(PXR_NS::VtIntArray { 4 }));
        mesh.CreateFaceVertexIndicesAttr(PXR_NS::VtValue(PXR_NS::VtIntArray { 0, 1, 2, 3 }));
        mesh.CreateSubdivisionSchemeAttr(PXR_NS::VtValue(PXR_NS::UsdGeomTokens->none));
        mesh.CreateDoubleSidedAttr(PXR_NS::VtValue(true));
        mesh.CreateExtentAttr(PXR_NS::VtValue(PXR_NS::VtVec3fArray { PXR_NS::GfVec3f(-10.f, -10.f, 0.f), PXR_NS::GfVec3f(10.f, 10.f, 0.f) }));
        mesh.CreateDisplayColorPrimvar(PXR_NS::UsdGeomTokens->constant).Set(PXR_NS::VtVec3fArray { PXR_NS::GfVec3f(1.f, 0.f, 0.f) });
        PXR_NS::UsdGeomPrimvarsAPI(mesh).CreatePrimvar(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->vertex).Set(PXR_NS::VtVec2fArray { PXR_NS::GfVec2f(0.f, 0.f), PXR_NS::GfVec2f(1.f, 0.f), PXR_NS::GfVec2f(1.f, 1.f), PXR_NS::GfVec2f(0.f, 1.f) });
        PXR_NS::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(shadeMaterial);

        StormView view(stage);
        EXPECT_TRUE(view.error().empty()) << view.error();
        if (!view.error().empty()) {
            return PXR_NS::GfVec4f(0.f);
        }
        const PXR_NS::GfVec4f centre = view.renderCentre();
        EXPECT_TRUE(view.error().empty()) << view.error();

        return centre;
    }

    void expectRed(const PXR_NS::GfVec4f& colour)
    {
        EXPECT_GT(colour[0], 0.2f) << colour;
        EXPECT_LT(colour[1], 0.05f) << colour;
        EXPECT_LT(colour[2], 0.05f) << colour;
    }

    void expectWhite(const PXR_NS::GfVec4f& colour)
    {
        EXPECT_GT(colour[0], 0.2f) << colour;
        EXPECT_GT(colour[1], 0.2f) << colour;
        EXPECT_GT(colour[2], 0.2f) << colour;
    }

    // A small white image at dir/white.png, its path; empty when it cannot be written.
    static std::string writeWhiteTexture(const QTemporaryDir& dir)
    {
        static const char bytes[] = "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x04\x00\x00\x00\x04\x08\x02\x00\x00\x00\x26\x93\x09\x29\x00\x00\x00\x0f\x49\x44\x41\x54\x78\x9c\x63\xf8\x8f\x04\x18\x88\xe3\x00\x00\xdb\x90\x2f\xd1\x6e\x45\xb0\xb2\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82";
        const QString path = dir.filePath(QString::fromUtf8("white.png"));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return std::string();
        }
        const qint64 size = (qint64)(sizeof(bytes) - 1);

        return f.write(bytes, size) == size ? path.toStdString() : std::string();
    }
};

TEST_F(USDPreviewSurfaceStormTest, TheDiffuseColourTakesTheDisplayColourWhenMultiplyByPrimvarIsOn)
{
    if (skipWithoutGL()) {
        return;
    }
    expectRed(drawQuad(true, std::string()));
}

TEST_F(USDPreviewSurfaceStormTest, TheDiffuseColourIgnoresTheDisplayColourWhenMultiplyByPrimvarIsOff)
{
    if (skipWithoutGL()) {
        return;
    }
    expectWhite(drawQuad(false, std::string()));
}

TEST_F(USDPreviewSurfaceStormTest, TheDiffuseTextureTakesTheDisplayColourWhenMultiplyByPrimvarIsOn)
{
    if (skipWithoutGL()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string texture = writeWhiteTexture(dir);
    ASSERT_FALSE(texture.empty());
    expectRed(drawQuad(true, texture));
}

TEST_F(USDPreviewSurfaceStormTest, TheDiffuseTextureIgnoresTheDisplayColourWhenMultiplyByPrimvarIsOff)
{
    if (skipWithoutGL()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string texture = writeWhiteTexture(dir);
    ASSERT_FALSE(texture.empty());
    expectWhite(drawQuad(false, texture));
}

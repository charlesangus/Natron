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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

// Before Qt's OpenGL headers.
#include "Gui/SceneDrawStateQueue.h"
#include "Gui/SceneGizmo.h"
#include "Gui/SceneTransformTarget.h"
#include "Gui/SceneViewport.h"
#include "Gui/SelectionEngine.h"
#include "Tests/TestWatchdog.h"

#include <QColor>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QPoint>
#include <QSettings>
#include <QSurfaceFormat>

#include "Engine/AppManager.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/StormGLSection.h"
#include "Engine/Nodes/Scene/StormLiveTextures.h"
#include "Engine/Nodes/Scene/StormPtexBudget.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"
#include "Gui/GeoDisplay.h"
#include "Gui/GuiGLRequirements.h"
#include "Tests/Scene/CyclesTestUtils.h"
#include "Tests/Scene/GeoSceneIndexFixtures.h"

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hdSt/renderDelegate.h>
#include <pxr/imaging/hgi/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/references.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

NATRON_NAMESPACE_USING

// Draws Tests/fixtures/scene-reference.usda through SceneViewportRenderer, the code the viewer's
// scene view draws with, into a framebuffer from fixed cameras, and checks colours at pixels whose
// content the fixture fixes: /World/Box (red, a 2-unit cube at the origin), /World/Ball (blue,
// radius 0.5, at (3, 0, 0) at timecode 1 and (3, 2, 0) at 24) and /World/Cam (at (1, 1, 10),
// looking down -Z). Needs a 4.5 compatibility GLX context; run it strictly with
//   Tests/gui/run-gl-tests.sh "SceneViewportStorm.*" build/<preset>/Tests/GuiTests

namespace {

const int kSize = 256;

bool
skipWithoutGL(const std::string& reason)
{
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");

    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << reason << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] SceneViewportStorm: " << reason
              << "; run with DISPLAY set to an X server with GLX" << std::endl;

    return true;
}

// The fixture as a USDRead node would hand it on: a node layer sublayering the file and carrying
// its stage metadata.
ScenePayload
referenceScene()
{
    const std::string path = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
    PXR_NS::SdfLayerRefPtr file = PXR_NS::SdfLayer::FindOrOpen(path);

    if (!file) {
        ADD_FAILURE() << "cannot open " << path;

        return ScenePayload();
    }
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportTest");
    const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
    PXR_NS::TfToken upAxis;
    if (file->HasField(root, PXR_NS::UsdGeomTokens->upAxis, &upAxis)) {
        layer->SetField(root, PXR_NS::UsdGeomTokens->upAxis, upAxis);
    }
    double metersPerUnit = 0.;
    if (file->HasField(root, PXR_NS::UsdGeomTokens->metersPerUnit, &metersPerUnit)) {
        layer->SetField(root, PXR_NS::UsdGeomTokens->metersPerUnit, metersPerUnit);
    }
    layer->SetTimeCodesPerSecond(file->GetTimeCodesPerSecond());
    layer->InsertSubLayerPath(file->GetIdentifier());

    return SceneOps::appendLayer(ScenePayload(), layer, 0x5ce7e5ULL);
}

// base with a layer on top authoring /Render/rs, a RenderSettings prim the stage's
// renderSettingsPrimPath names: natron:renderer when renderer is not empty, and Cycles' and
// MoonRay's samples. hash tells the layers apart.
ScenePayload
withSettingsPrim(const ScenePayload& base,
                 const std::string& renderer,
                 int cyclesSamples,
                 int moonRaySamples,
                 U64 hash)
{
    std::string text = "#usda 1.0\n"
                       "(\n"
                       "    renderSettingsPrimPath = \"/Render/rs\"\n"
                       ")\n"
                       "def Scope \"Render\"\n"
                       "{\n"
                       "    def RenderSettings \"rs\"\n"
                       "    {\n";
    if (!renderer.empty()) {
        text += "        uniform token natron:renderer = \"" + renderer + "\"\n";
    }
    text += "        int cycles:samples = " + std::to_string(cyclesSamples) + "\n"
                                                                              "        bool cycles:integrator:use_adaptive_sampling = 0\n"
                                                                              "        int moonray:sceneVariable:pixel_samples = "
        + std::to_string(moonRaySamples) + "\n"
                                           "    }\n"
                                           "}\n";
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportSettings");
    if (!layer->ImportFromString(text)) {
        ADD_FAILURE() << "cannot read the render settings layer";

        return base;
    }

    return SceneOps::appendLayer(base, layer, hash);
}

PXR_NS::UsdGeomMesh
defineQuad(const PXR_NS::UsdStageRefPtr& stage,
           const char* path,
           float halfSize,
           float z)
{
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath(path));
    PXR_NS::VtVec3fArray points(4);

    points[0] = PXR_NS::GfVec3f(-halfSize, -halfSize, z);
    points[1] = PXR_NS::GfVec3f(halfSize, -halfSize, z);
    points[2] = PXR_NS::GfVec3f(halfSize, halfSize, z);
    points[3] = PXR_NS::GfVec3f(-halfSize, halfSize, z);
    mesh.CreatePointsAttr(PXR_NS::VtValue(points));
    mesh.CreateFaceVertexCountsAttr(PXR_NS::VtValue(PXR_NS::VtIntArray(1, 4)));
    PXR_NS::VtIntArray indices(4);
    for (int i = 0; i < 4; ++i) {
        indices[i] = i;
    }
    mesh.CreateFaceVertexIndicesAttr(PXR_NS::VtValue(indices));
    mesh.CreateSubdivisionSchemeAttr(PXR_NS::VtValue(PXR_NS::UsdGeomTokens->none));

    return mesh;
}

// Binds prim to a UsdPreviewSurface at materialPath that emits colour and reflects nothing, so it
// shows without lights.
void
bindEmissive(const PXR_NS::UsdStageRefPtr& stage,
             const PXR_NS::UsdPrim& prim,
             const char* materialPath,
             const PXR_NS::GfVec3f& colour)
{
    const PXR_NS::SdfPath path(materialPath);
    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, path);
    PXR_NS::UsdShadeShader surface = PXR_NS::UsdShadeShader::Define(stage, path.AppendChild(PXR_NS::TfToken("Surface")));

    surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")));
    surface.CreateInput(PXR_NS::TfToken("emissiveColor"), PXR_NS::SdfValueTypeNames->Color3f).Set(colour);
    surface.CreateInput(PXR_NS::TfToken("diffuseColor"), PXR_NS::SdfValueTypeNames->Color3f).Set(PXR_NS::GfVec3f(0.f, 0.f, 0.f));
    material.CreateSurfaceOutput().ConnectToSource(surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token));
    PXR_NS::UsdShadeMaterialBindingAPI::Apply(prim).Bind(material);
}

// /World/Card, a 4-unit square at z = 0, carries the projection material as USDProject3D authors
// it: the plate is a UsdUVTexture without a file, so it shows its fallback, half-transparent red
// in straight colour, as live textures hold it, which the shader premultiplies to (0.6, 0, 0, 0.5). The projector's frame covers the card's left half, x -2..0; Crop on and
// Outside transparent leave the right half undrawn. /World/Backdrop, an opaque 6-unit square at
// z = -1 with an emissive blue preview surface, so it shows without lights, lies behind the whole
// card. From the fixture's free camera the card spans pixels 66..190 and the backdrop 44..212 on
// both axes. Without the backdrop, the card's left half is all that is drawn, half-transparent.
// With the occluder, an opaque emissive green rectangle at z = 0.5 spanning x -3..-1 and y -1..1
// hides the card's left quarter, pixels 30..95 across and 95..161 down.
ScenePayload
projectedCardScene(std::string* error,
                   bool withBackdrop = true,
                   bool withOccluder = false)
{
    const std::string shaderPath = USDProject3D::getShaderPath();

    if (shaderPath.empty()) {
        *error = "the installation lacks " kUSDProject3DShaderFile;

        return ScenePayload();
    }
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportProjection");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        *error = "USD could not open a stage on the layer";

        return ScenePayload();
    }

    if (withBackdrop) {
        PXR_NS::UsdGeomMesh backdrop = defineQuad(stage, "/World/Backdrop", 3.f, -1.f);
        bindEmissive(stage, backdrop.GetPrim(), "/World/BackdropMaterial", PXR_NS::GfVec3f(0.f, 0.f, 1.f));
    }
    if (withOccluder) {
        PXR_NS::UsdGeomMesh occluder = defineQuad(stage, "/World/Occluder", 1.f, 0.5f);
        PXR_NS::VtVec3fArray points;
        occluder.GetPointsAttr().Get(&points);
        for (PXR_NS::GfVec3f& point : points) {
            point[0] = (point[0] < 0.f) ? -3.f : -1.f;
        }
        occluder.GetPointsAttr().Set(points);
        bindEmissive(stage, occluder.GetPrim(), "/World/OccluderMaterial", PXR_NS::GfVec3f(0.f, 1.f, 0.f));
    }
    PXR_NS::UsdGeomMesh card = defineQuad(stage, "/World/Card", 2.f, 0.f);

    const PXR_NS::SdfPath materialPath("/World/Projection");
    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, materialPath);
    PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken("Project")));
    shader.SetSourceAsset(PXR_NS::SdfAssetPath(shaderPath), PXR_NS::TfToken("glslfx"));
    // Row vectors: u = (x + 2) / 2 and v = (y + 2) / 4, w = 1.
    PXR_NS::GfMatrix4d worldToProjector(0.5, 0., 0., 0.,
                                        0., 0.25, 0., 0.,
                                        0., 0., 1., 0.,
                                        1., 0.5, 0., 1.);
    shader.CreateInput(PXR_NS::TfToken(kUSDProject3DInputWorldToProjector), PXR_NS::SdfValueTypeNames->Matrix4d).Set(worldToProjector);
    shader.CreateInput(PXR_NS::TfToken("projectorOrigin"), PXR_NS::SdfValueTypeNames->Float4).Set(PXR_NS::GfVec4f(-1.f, 0.f, 5.f, 1.f));
    shader.CreateInput(PXR_NS::TfToken(kUSDProject3DInputPlateTransform), PXR_NS::SdfValueTypeNames->Float4).Set(PXR_NS::GfVec4f(1.f, 1.f, 0.f, 0.f));
    const std::pair<const char*, int> ints[] = {
        { kUSDProject3DInputProjectionSpace, 0 },
        { "projectOn", 0 },
        { "crop", 1 },
        { "clip", 0 },
        { "outside", 1 },
    };
    for (const std::pair<const char*, int>& value : ints) {
        shader.CreateInput(PXR_NS::TfToken(value.first), PXR_NS::SdfValueTypeNames->Int).Set(value.second);
    }
    material.CreateSurfaceOutput().ConnectToSource(shader.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token));

    PXR_NS::UsdShadeShader reader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken("StReader")));
    reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2")));
    reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String).Set(std::string("st"));
    PXR_NS::UsdShadeShader texture = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken("Plate")));
    texture.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdUVTexture")));
    texture.CreateInput(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->Float2)
        .ConnectToSource(reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2));
    for (const char* name : { "wrapS", "wrapT" }) {
        texture.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Token).Set(PXR_NS::TfToken("clamp"));
    }
    texture.CreateInput(PXR_NS::TfToken("fallback"), PXR_NS::SdfValueTypeNames->Float4).Set(PXR_NS::GfVec4f(1.2f, 0.f, 0.f, 0.5f));
    shader.CreateInput(PXR_NS::TfToken("plate"), PXR_NS::SdfValueTypeNames->Float4)
        .ConnectToSource(texture.CreateOutput(PXR_NS::TfToken("rgba"), PXR_NS::SdfValueTypeNames->Float4));

    PXR_NS::UsdShadeMaterialBindingAPI::Apply(card.GetPrim()).Bind(material);

    return SceneOps::appendLayer(ScenePayload(), layer, 0x9c0ec7ULL);
}

/**
 * @brief /World/Plane, a 4-unit square through the origin turned 60 degrees about Y, its left edge
 * toward the camera, so its depth changes steeply across the frame. Opaque blue, without a
 * material. From the fixture's free camera it spans pixels 91..154 across, 53..203 down at its near
 * edge and 75..181 at its far one.
 **/
ScenePayload
tiltedPlaneScene()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportTiltedPlane");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    PXR_NS::UsdGeomMesh plane = defineQuad(stage, "/World/Plane", 2.f, 0.f);
    PXR_NS::VtVec3fArray points;

    plane.GetPointsAttr().Get(&points);
    for (PXR_NS::GfVec3f& point : points) {
        const float x = point[0];
        point[0] = x * 0.5f;
        point[2] = -x * std::sqrt(3.f) * 0.5f;
    }
    plane.GetPointsAttr().Set(points);
    plane.CreateDisplayColorAttr(PXR_NS::VtValue(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f(0.f, 0.f, 1.f))));

    return SceneOps::appendLayer(ScenePayload(), layer, 0x7117edULL);
}
struct Rgb {
    int r, g, b;
};

std::ostream&
operator<<(std::ostream& os,
           const Rgb& c)
{
    return os << "(" << c.r << ", " << c.g << ", " << c.b << ")";
}

bool
isReddish(const Rgb& c)
{
    return (c.r > 90) && (c.r > c.g + 40) && (c.r > c.b + 40);
}

bool
isGreenish(const Rgb& c)
{
    return (c.g > 90) && (c.g > c.r + 40) && (c.g > c.b + 40);
}

bool
isBluish(const Rgb& c)
{
    return (c.b > 90) && (c.b > c.r + 40) && (c.b > c.g + 20);
}

int
codeValue(float v)
{
    return int(std::lround(std::min(std::max(v, 0.f), 1.f) * 255.f));
}

float
srgbEncode(float linear)
{
    return (linear <= 0.0031308f) ? 12.92f * linear : 1.055f * std::pow(linear, 1.f / 2.4f) - 0.055f;
}

// The selection's tint as displayed, and how far after has moved from before toward it, as a
// fraction of the way: the tint is mixed in by the selection's coverage, so an opaque prim moves
// all the way and a half-transparent one half of it.
const Rgb kSelectionTint = { 255, 204, 26 };

int
distanceToTint(const Rgb& c)
{
    return std::abs(c.r - kSelectionTint.r) + std::abs(c.g - kSelectionTint.g) + std::abs(c.b - kSelectionTint.b);
}

double
towardTint(const Rgb& before,
           const Rgb& after)
{
    const int from = distanceToTint(before);

    return (from > 0) ? double(from - distanceToTint(after)) / double(from) : 0.;
}

int
difference(const Rgb& a,
           const Rgb& b)
{
    return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b);
}

const char* const kStudioURI = "ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5";
const char* const kWorkingSpace = "ACEScg";
const char* const kDisplay = "sRGB - Display";
const char* const kSDRView = "ACES 2.0 - SDR 100 nits (Rec.709)";

class SceneViewportStorm
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _watchdog.start();
        if (!appPTR->isOpenGLLoaded()) {
            _skip = skipWithoutGL("Natron did not load OpenGL");

            return;
        }
        std::string usdError;
        if (!SceneOps::checkUsdRuntime(&usdError)) {
            _skip = true;
            FAIL() << "OpenUSD is not usable: " << usdError;
        }
        const QSurfaceFormat format = GuiGLRequirements::requestedFormat(QSurfaceFormat::defaultFormat(), QByteArray(), QByteArray(), nullptr);
        _context.reset(new QOpenGLContext);
        _context->setFormat(format);
        if (!_context->create()) {
            _skip = skipWithoutGL("Qt could not create an OpenGL context");

            return;
        }
        _surface.reset(new QOffscreenSurface);
        _surface->setFormat(_context->format());
        _surface->create();
        if (!_surface->isValid() || !_context->makeCurrent(_surface.get())) {
            _skip = skipWithoutGL("Qt could not make its OpenGL context current");

            return;
        }
        const QSurfaceFormat got = _context->format();
        if ((got.version() < qMakePair(4, 5)) || (got.profile() == QSurfaceFormat::CoreProfile)) {
            _skip = skipWithoutGL("got OpenGL " + std::to_string(got.majorVersion()) + "." + std::to_string(got.minorVersion()) + ((got.profile() == QSurfaceFormat::CoreProfile) ? " core" : "") + ", Storm needs 4.5 compatibility");

            return;
        }
        _fbo.reset(new QOpenGLFramebufferObject(kSize, kSize, QOpenGLFramebufferObject::CombinedDepthStencil));
        ASSERT_TRUE(_fbo->isValid());

        std::string error;
        ASSERT_TRUE(_renderer.setScene(referenceScene(), 1., 24., &error)) << error;
        // Looks down -Z from 10 units out, the origin at the centre of the frame.
        SceneViewportRenderer::FreeCamera camera;
        camera.distance = 10.;
        camera.azimuth = 0.;
        camera.elevation = 0.;
        camera.fovY = 45.;
        _renderer.setFreeCamera(camera);
        _renderer.setDrawMode(SceneViewportRenderer::eDrawModeUnshaded);
        // Edge-on from this camera, the grid would be a line across the middle of the frame.
        _renderer.setShowGrid(false);
        // /World/Cam's guide would draw lines across the frame and win picks near them.
        _renderer.setShowGuides(false);
    }

    void TearDown() override
    {
        _watchdog.setPhase("teardown");
        if (_context && _surface && _context->makeCurrent(_surface.get())) {
            _renderer.releaseGL();
            _fbo.reset();
            _context->doneCurrent();
        }
        _fbo.reset();
        _surface.reset();
        _context.reset();
        _watchdog.stop();
    }

    template <typename Id>
    void setRenderer(const Id& id)
    {
        _watchdog.setPhase("setRenderer");
        _renderer.setRendererId(id);
    }

    bool renderFrame()
    {
        _watchdog.setPhase("render");

        return _renderer.render(_fbo->handle(), kSize, kSize);
    }

    template <typename... Args>
    bool syncScene(Args&&... args)
    {
        _watchdog.setPhase("syncScene");

        return _renderer.syncScene(std::forward<Args>(args)...);
    }

    QImage render()
    {
        bool converged = false;
        // A delegate's engine going on its worker, after a switch to Storm or a previous test's
        // refinement, defers the Storm engine's build: those tries drew nothing, so they don't count.
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(120);

        for (int i = 0; i < 4 && !converged;) {
            converged = renderFrame();
            if (!converged && _renderer.isEngineDeferred() && (std::chrono::steady_clock::now() < end)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            ++i;
        }
        EXPECT_FALSE(_renderer.isEngineDeferred()) << "the Storm engine was still deferred after 120 s";
        EXPECT_TRUE(converged) << "Storm did not converge";

        return _fbo->toImage();
    }

    static Rgb pixel(const QImage& image,
                     int x,
                     int y)
    {
        const QColor c = image.pixelColor(x, y);

        return Rgb { c.red(), c.green(), c.blue() };
    }

    bool isBackground(const Rgb& c) const
    {
        float rgb[3];

        _renderer.getBackgroundColor(rgb);
        const int grey = codeValue(rgb[0]);

        return (std::abs(c.r - grey) <= 20) && (std::abs(c.g - grey) <= 20) && (std::abs(c.b - grey) <= 20);
    }

    int countNonBackground(const QImage& image) const
    {
        int n = 0;

        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (!isBackground(pixel(image, x, y))) {
                    ++n;
                }
            }
        }

        return n;
    }

    // Renders until done says the refinement is where it should be and the render drew its
    // converged frame, the delegate fails, or the time is up. True if both held.
    bool refineUntil(const std::function<bool(const SceneViewportRenderer::RefineStatus&)>& done)
    {
        _watchdog.setPhase("refineTo");
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(120);

        while (std::chrono::steady_clock::now() < end) {
            const bool drawn = renderFrame();
            if (!_renderer.getRendererError().empty()) {
                ADD_FAILURE() << _renderer.getRendererError();

                return false;
            }
            if (drawn && done(_renderer.getRefineStatus())) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ADD_FAILURE() << "the refinement did not get there in 120 s";

        return false;
    }

    // The refinement is done at cap samples, and its last frame is the one drawn.
    bool refineTo(int cap)
    {
        return refineUntil([cap](const SceneViewportRenderer::RefineStatus& status) {
            return status.active && status.converged && (status.maxSamples == cap) && (status.samples == cap) && (status.drawnSamples == cap);
        });
    }

    TestWatchdog _watchdog;
    bool _skip = false;
    std::unique_ptr<QOpenGLContext> _context;
    std::unique_ptr<QOffscreenSurface> _surface;
    std::unique_ptr<QOpenGLFramebufferObject> _fbo;
    SceneViewportRenderer _renderer;
};

} // namespace

// Pixel (x, y) counts from the top left. From the free camera, with a 45 degree vertical field of
// view over 256 pixels, a point (X, Y, Z) lands at x = 128 + 128 X / ((10 - Z) tan 22.5),
// y = 128 - 128 Y / ((10 - Z) tan 22.5): the box covers about 94..162 on both axes, the ball at
// timecode 1 is centred on (221, 128) with a radius of 15 pixels, and at 24 on (221, 66).
TEST_F(SceneViewportStorm, DrawsTheReferenceSceneFromAFixedCamera)
{
    if (_skip) {
        return;
    }
    QImage frame1 = render();
    EXPECT_TRUE(isReddish(pixel(frame1, 128, 128))) << "box at the centre: " << pixel(frame1, 128, 128);
    EXPECT_TRUE(isReddish(pixel(frame1, 110, 145))) << "box off centre: " << pixel(frame1, 110, 145);
    EXPECT_TRUE(isBluish(pixel(frame1, 221, 128))) << "ball at timecode 1: " << pixel(frame1, 221, 128);
    EXPECT_TRUE(isBackground(pixel(frame1, 221, 66))) << "above the ball at timecode 1: " << pixel(frame1, 221, 66);
    EXPECT_TRUE(isBackground(pixel(frame1, 6, 6))) << "corner: " << pixel(frame1, 6, 6);
    EXPECT_TRUE(isBackground(pixel(frame1, 40, 200))) << "left of the box: " << pixel(frame1, 40, 200);

    // Frame 24 of a 24 fps project is timecode 24 of the 24 tcps file.
    _renderer.setFrame(24., 24.);
    EXPECT_DOUBLE_EQ(24., _renderer.getTimeCode());
    QImage frame24 = render();
    EXPECT_TRUE(isBluish(pixel(frame24, 221, 66))) << "ball at timecode 24: " << pixel(frame24, 221, 66);
    EXPECT_TRUE(isBackground(pixel(frame24, 221, 128))) << "where the ball was: " << pixel(frame24, 221, 128);
    EXPECT_TRUE(isReddish(pixel(frame24, 128, 128))) << "box at timecode 24: " << pixel(frame24, 128, 128);

    // A 48 fps project reaches timecode 24 at frame 48.
    _renderer.setFrame(48., 48.);
    EXPECT_DOUBLE_EQ(24., _renderer.getTimeCode());
}

TEST_F(SceneViewportStorm, PicksThePrimDrawnAtAPixel)
{
    if (_skip) {
        return;
    }
    const QImage unselected = render();
    EXPECT_EQ(std::string("/World/Box"), _renderer.pick(128, 128, kSize, kSize));
    EXPECT_EQ(std::string("/World/Ball"), _renderer.pick(221, 128, kSize, kSize));
    EXPECT_EQ(std::string(), _renderer.pick(6, 6, kSize, kSize));
    EXPECT_EQ(std::string(), _renderer.pick(221, 66, kSize, kSize));

    // The picked prim is highlighted.
    _renderer.setSelectedPrims({ "/World/Box" });
    const QImage selected = render();
    const Rgb before = pixel(unselected, 128, 128);
    const Rgb after = pixel(selected, 128, 128);
    EXPECT_GT(std::abs(after.r - before.r) + std::abs(after.g - before.g) + std::abs(after.b - before.b), 30)
        << "highlight left the box unchanged: " << before << " -> " << after;
    EXPECT_LE(std::abs(pixel(unselected, 221, 128).b - pixel(selected, 221, 128).b), 3) << "the ball is not selected";

    _renderer.setSelectedPrims({});
    const QImage cleared = render();
    const Rgb back = pixel(cleared, 128, 128);
    EXPECT_LE(std::abs(back.r - before.r) + std::abs(back.g - before.g) + std::abs(back.b - before.b), 6)
        << "clearing the selection left the highlight: " << before << " -> " << back;
}

// The projection's material is translucent, drawn in Storm's blended pass, which writes no prim
// ids; the pick runs its own id pass over every material tag, which applies no alpha threshold
// to translucent materials, and the projection discards the fragments where it is transparent,
// so the projected card picks wherever it shows and not where it is transparent.
TEST_F(SceneViewportStorm, PicksAndHighlightsAProjectedCard)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    // Unshaded draws display colours and leaves every surface shader out.
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    // Auto's headlight would add its diffuse and specular to the plate.
    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeScene);

    const QImage unselected = render();
    const Rgb projected = pixel(unselected, 97, 128);
    const Rgb beside = pixel(unselected, 159, 128);
    EXPECT_TRUE(isBluish(beside)) << "the backdrop where the card is transparent: " << beside;
    // (0.6, 0, 0, 0.5) premultiplied over linear blue is (0.6, 0, 0.5), (203, 0, 188) once in sRGB.
    EXPECT_NEAR(codeValue(srgbEncode(0.6f)), projected.r, 8) << "the projected plate: " << projected;
    EXPECT_NEAR(codeValue(srgbEncode(0.5f)), projected.b, 8) << "the backdrop through the plate: " << projected;
    EXPECT_LT(projected.g, 10) << projected;
    EXPECT_TRUE(isBackground(pixel(unselected, 20, 128))) << pixel(unselected, 20, 128);

    EXPECT_EQ(std::string("/World/Card"), _renderer.pick(97, 128, kSize, kSize));
    EXPECT_EQ(std::string("/World/Card"), _renderer.pick(76, 76, kSize, kSize));
    EXPECT_EQ(std::string("/World/Backdrop"), _renderer.pick(159, 128, kSize, kSize));
    EXPECT_EQ(std::string("/World/Backdrop"), _renderer.pick(97, 200, kSize, kSize));
    EXPECT_EQ(std::string(), _renderer.pick(20, 128, kSize, kSize));

    // The opaque backdrop selected outside the card sets how far an opaque prim tints.
    const Rgb backdrop = pixel(unselected, 97, 200);
    _renderer.setSelectedPrims({ "/World/Backdrop" });
    const double opaque = towardTint(backdrop, pixel(render(), 97, 200));
    EXPECT_GT(opaque, 0.9) << "the selected opaque backdrop";

    _renderer.setSelectedPrims({ "/World/Card" });
    const QImage selected = render();
    const Rgb projectedSelected = pixel(selected, 97, 128);
    const double card = towardTint(projected, projectedSelected);
    EXPECT_GE(card, 0.5 * opaque - 0.08) << "the half-transparent card tints by its alpha: " << projected << " -> " << projectedSelected;
    EXPECT_LE(card, 0.5 * opaque + 0.08) << "the half-transparent card tints by its alpha: " << projected << " -> " << projectedSelected;
    const Rgb besideSelected = pixel(selected, 159, 128);
    EXPECT_LE(difference(besideSelected, beside), 6)
        << "the card's transparent half highlighted the backdrop: " << beside << " -> " << besideSelected;
    EXPECT_LE(difference(pixel(selected, 97, 200), backdrop), 6) << "the backdrop is not selected";
    EXPECT_LE(difference(pixel(selected, 20, 128), pixel(unselected, 20, 128)), 6) << "nothing is drawn there";
}

// The occluder, opaque, unselected and in front of the card, hides the selected card's tint where
// it covers it, and the card's tint shows where it does not.
TEST_F(SceneViewportStorm, AnUnselectedOpaquePrimInFrontHidesTheSelectionsTint)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error, true, true);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    const QImage unselected = render();
    const Rgb covered = pixel(unselected, 80, 128);
    const Rgb uncovered = pixel(unselected, 112, 128);
    EXPECT_TRUE(isGreenish(covered)) << "the occluder over the card: " << covered;
    EXPECT_FALSE(isGreenish(uncovered)) << "the card beside the occluder: " << uncovered;

    _renderer.setSelectedPrims({ "/World/Card" });
    const QImage selected = render();
    EXPECT_LE(difference(pixel(selected, 80, 128), covered), 6) << "the occluder hid the card's tint: " << covered << " -> " << pixel(selected, 80, 128);
    EXPECT_GT(towardTint(uncovered, pixel(selected, 112, 128)), 0.35) << "the card beside the occluder: " << uncovered << " -> " << pixel(selected, 112, 128);
}

// A translucent surface writes no depth, so the selected opaque backdrop tints through the card,
// where the card shows and where it is transparent alike.
TEST_F(SceneViewportStorm, ASelectedPrimTintsThroughATranslucentOne)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    const QImage unselected = render();
    _renderer.setSelectedPrims({ "/World/Backdrop" });
    const QImage selected = render();
    for (const QPoint& p : { QPoint(159, 128), QPoint(97, 128), QPoint(97, 200) }) {
        const Rgb before = pixel(unselected, p.x(), p.y());
        const Rgb after = pixel(selected, p.x(), p.y());
        EXPECT_GT(towardTint(before, after), 0.35) << "the backdrop at (" << p.x() << ", " << p.y() << "): " << before << " -> " << after;
    }
    EXPECT_LE(difference(pixel(selected, 20, 128), pixel(unselected, 20, 128)), 6) << "nothing is drawn there";
}

// The tint covers a plane at 60 degrees as it covers one facing the camera: the selection's depth
// passes the test against the beauty's across the whole surface, not only where it slopes gently.
TEST_F(SceneViewportStorm, TheTintCoversASteeplyTiltedSelectedPrim)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(tiltedPlaneScene(), 1., 24., &error)) << error;

    const QImage unselected = render();
    _renderer.setSelectedPrims({ "/World/Plane" });
    const QImage selected = render();

    // Pixels two or more away from the plane's edges, where only the plane is drawn.
    int interior = 0;
    int tinted = 0;
    for (int y = 2; y < kSize - 2; ++y) {
        for (int x = 2; x < kSize - 2; ++x) {
            bool inside = true;
            for (int dy = -2; (dy <= 2) && inside; ++dy) {
                for (int dx = -2; (dx <= 2) && inside; ++dx) {
                    inside = !isBackground(pixel(unselected, x + dx, y + dy));
                }
            }
            if (!inside) {
                continue;
            }
            ++interior;
            if (towardTint(pixel(unselected, x, y), pixel(selected, x, y)) > 0.8) {
                ++tinted;
            }
        }
    }
    ASSERT_GT(interior, 4000) << "the plane covers about 8000 pixels";
    EXPECT_GE(tinted, interior * 95 / 100) << tinted << " of " << interior << " interior pixels tinted";
}

TEST_F(SceneViewportStorm, ClearingTheSelectionRestoresTheColours)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    const QImage unselected = render();
    _renderer.setSelectedPrims({ "/World/Card", "/World/Backdrop" });
    const QImage selected = render();
    _renderer.setSelectedPrims({});
    const QImage cleared = render();
    for (const QPoint& p : { QPoint(97, 128), QPoint(159, 128), QPoint(97, 200), QPoint(20, 128) }) {
        const Rgb before = pixel(unselected, p.x(), p.y());
        if (p.x() != 20) {
            EXPECT_GT(difference(pixel(selected, p.x(), p.y()), before), 30) << "(" << p.x() << ", " << p.y() << ") selected";
        }
        EXPECT_LE(difference(pixel(cleared, p.x(), p.y()), before), 6)
            << "clearing the selection left (" << p.x() << ", " << p.y() << ") tinted: " << before << " -> " << pixel(cleared, p.x(), p.y());
    }
}

// In wireframe the selection pass draws lines too: the selected box's edges tint, its faces and
// the unselected ball stay as they were.
TEST_F(SceneViewportStorm, WireframeTintsTheSelectedPrimsLines)
{
    if (_skip) {
        return;
    }
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeWireframe);
    const QImage unselected = render();
    _renderer.setSelectedPrims({ "/World/Box" });
    const QImage selected = render();

    int tinted = 0;
    int tintedBackground = 0;
    int changedOutsideTheBox = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const Rgb before = pixel(unselected, x, y);
            const Rgb after = pixel(selected, x, y);
            if (difference(before, after) <= 30) {
                continue;
            }
            const bool inBox = (x >= 90) && (x <= 166) && (y >= 90) && (y <= 166);
            if (!inBox) {
                ++changedOutsideTheBox;
            } else if (isBackground(before)) {
                ++tintedBackground;
            } else {
                ++tinted;
            }
        }
    }
    EXPECT_GT(tinted, 50) << "the selected box's lines";
    EXPECT_LE(tintedBackground, tinted / 4) << "the box's faces, which wireframe leaves undrawn";
    EXPECT_EQ(0, changedOutsideTheBox) << "the ball, not selected";
}

// Through the studio config, the card and the background show as the 2D viewer shows images: from
// the working space through the display and view, each pixel as OpenColorIO's CPU processor
// computes it, through a view whose GPU shader is analytic and one that needs LUT textures (the
// ACES 2.0 output transforms). Without a config the sRGB encoding comes back.
TEST_F(SceneViewportStorm, AppliesTheViewersOpenColorIODisplayTransform)
{
    if (_skip) {
        return;
    }
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    const Rgb srgb { codeValue(srgbEncode(0.6f)), 0, codeValue(srgbEncode(0.5f)) };

    for (const char* view : { "Un-tone-mapped", kSDRView }) {
        SceneViewportRenderer::DisplayTransform transform;
        transform.config = cm.getConfig();
        transform.colorSpace = kWorkingSpace;
        transform.display = kDisplay;
        transform.view = view;

        OCIO_NAMESPACE::DisplayViewTransformRcPtr displayView = OCIO_NAMESPACE::DisplayViewTransform::Create();
        displayView->setSrc(kWorkingSpace);
        displayView->setDisplay(kDisplay);
        displayView->setView(view);
        OCIO_NAMESPACE::ConstProcessorRcPtr processor = cm.getConfig()->getProcessor(displayView);
        OCIO_NAMESPACE::GpuShaderDescRcPtr shader = OCIO_NAMESPACE::GpuShaderDesc::CreateShaderDesc();
        shader->setLanguage(OCIO_NAMESPACE::GPU_LANGUAGE_GLSL_4_0);
        processor->getDefaultGPUProcessor()->extractGpuShaderInfo(shader);
        // The SDR view must exercise the LUT textures, the un-tone-mapped one the analytic shader.
        ASSERT_EQ(std::string(view) == kSDRView, shader->getNumTextures() > 0) << view;

        _renderer.setDisplayTransform(transform);
        ASSERT_TRUE(_renderer.isUsingOpenColorIO()) << view;

        const OCIO_NAMESPACE::ConstCPUProcessorRcPtr cpu = processor->getDefaultCPUProcessor();
        float plate[3] = { 0.6f, 0.f, 0.5f };
        cpu->applyRGB(plate);
        float background[3] = { 0.05f, 0.05f, 0.05f };
        cpu->applyRGB(background);
        const Rgb expected { codeValue(plate[0]), codeValue(plate[1]), codeValue(plate[2]) };
        // Otherwise the checks below could not tell the view from sRGB.
        ASSERT_GT(std::abs(expected.r - srgb.r) + std::abs(expected.b - srgb.b), 20) << view << ": " << expected;

        float reported[3];
        _renderer.getBackgroundColor(reported);
        EXPECT_NEAR(background[0], reported[0], 1e-4f) << view;

        const QImage image = render();
        const Rgb projected = pixel(image, 97, 128);
        EXPECT_NEAR(expected.r, projected.r, 8) << view << ": " << projected << " expected " << expected;
        EXPECT_NEAR(expected.g, projected.g, 8) << view << ": " << projected << " expected " << expected;
        EXPECT_NEAR(expected.b, projected.b, 8) << view << ": " << projected << " expected " << expected;
        const Rgb outside = pixel(image, 20, 128);
        EXPECT_NEAR(codeValue(background[0]), outside.r, 2) << view << ": " << outside;
        EXPECT_NEAR(codeValue(background[2]), outside.b, 2) << view << ": " << outside;
    }

    _renderer.setDisplayTransform(SceneViewportRenderer::DisplayTransform());
    EXPECT_FALSE(_renderer.isUsingOpenColorIO());
    const Rgb projected = pixel(render(), 97, 128);
    EXPECT_NEAR(srgb.r, projected.r, 8) << projected;
    EXPECT_NEAR(srgb.b, projected.b, 8) << projected;
}

// The viewer's gain and gamma reach the card as applyViewerDisplayTransform(), the 2D viewer's own
// maths, computes them: gain before the display transform, gamma after, a gamma of 0 a threshold
// at 1. The background keeps the plain transform. Through an analytic view, one with LUT textures,
// and, without a config, around the sRGB encoding. Back at 1 they leave the plain transform.
TEST_F(SceneViewportStorm, AppliesTheViewersGainAndGamma)
{
    if (_skip) {
        return;
    }
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    struct Case {
        const char* view;
        double gain;
        double gamma;
    };
    const Case cases[] = {
        { "Un-tone-mapped", 0.5, 1.8 },
        { "Un-tone-mapped", 4., 0. },
        { kSDRView, 0.25, 1.8 },
        { kSDRView, 2., 0.6 },
    };

    for (const Case& c : cases) {
        const std::string label = std::string(c.view) + " gain " + std::to_string(c.gain) + " gamma " + std::to_string(c.gamma);
        const ProjectColorManagement::DisplayProcessorPtr processor = cm.getDisplayProcessor(kWorkingSpace, kDisplay, c.view, std::string(), &error);
        ASSERT_TRUE(processor != nullptr) << error;
        float plain[8] = { 0.6f, 0.f, 0.5f, 1.f, 0.05f, 0.05f, 0.05f, 1.f };
        applyViewerDisplayTransform(*processor, plain, 2, 1., 0., 1.);
        float graded[8] = { 0.6f, 0.f, 0.5f, 1.f, 0.05f, 0.05f, 0.05f, 1.f };
        applyViewerDisplayTransform(*processor, graded, 2, c.gain, 0., c.gamma);
        const Rgb plainPlate { codeValue(plain[0]), codeValue(plain[1]), codeValue(plain[2]) };
        const Rgb expected { codeValue(graded[0]), codeValue(graded[1]), codeValue(graded[2]) };
        // Otherwise the checks below could not tell gain and gamma from their absence.
        ASSERT_GT(std::abs(expected.r - plainPlate.r) + std::abs(expected.b - plainPlate.b), 20) << label << ": " << expected;

        SceneViewportRenderer::DisplayTransform transform;
        transform.config = cm.getConfig();
        transform.colorSpace = kWorkingSpace;
        transform.display = kDisplay;
        transform.view = c.view;
        transform.gain = c.gain;
        transform.gamma = c.gamma;
        _renderer.setDisplayTransform(transform);
        ASSERT_TRUE(_renderer.isUsingOpenColorIO()) << label;

        float reported[3];
        _renderer.getBackgroundColor(reported);
        EXPECT_NEAR(std::min(std::max(plain[4], 0.f), 1.f), reported[0], 1e-4f) << label;

        const QImage image = render();
        const Rgb projected = pixel(image, 97, 128);
        EXPECT_NEAR(expected.r, projected.r, 8) << label << ": " << projected << " expected " << expected;
        EXPECT_NEAR(expected.g, projected.g, 8) << label << ": " << projected << " expected " << expected;
        EXPECT_NEAR(expected.b, projected.b, 8) << label << ": " << projected << " expected " << expected;
        const Rgb outside = pixel(image, 20, 128);
        EXPECT_NEAR(codeValue(plain[4]), outside.r, 2) << label << ": " << outside;
        EXPECT_NEAR(codeValue(plain[6]), outside.b, 2) << label << ": " << outside;

        transform.gain = 1.;
        transform.gamma = 1.;
        _renderer.setDisplayTransform(transform);
        ASSERT_TRUE(_renderer.isUsingOpenColorIO()) << label;
        const Rgb restored = pixel(render(), 97, 128);
        EXPECT_NEAR(plainPlate.r, restored.r, 8) << label << ": " << restored << " expected " << plainPlate;
        EXPECT_NEAR(plainPlate.b, restored.b, 8) << label << ": " << restored << " expected " << plainPlate;
    }

    SceneViewportRenderer::DisplayTransform srgbGraded;
    srgbGraded.gain = 0.5;
    srgbGraded.gamma = 1.8;
    _renderer.setDisplayTransform(srgbGraded);
    EXPECT_FALSE(_renderer.isUsingOpenColorIO());
    const QImage srgbImage = render();
    const Rgb graded = pixel(srgbImage, 97, 128);
    EXPECT_NEAR(codeValue(std::pow(srgbEncode(0.3f), 1.f / 1.8f)), graded.r, 8) << graded;
    EXPECT_NEAR(codeValue(std::pow(srgbEncode(0.25f), 1.f / 1.8f)), graded.b, 8) << graded;
    const Rgb srgbOutside = pixel(srgbImage, 20, 128);
    EXPECT_NEAR(codeValue(srgbEncode(0.05f)), srgbOutside.r, 2) << srgbOutside;

    _renderer.setDisplayTransform(SceneViewportRenderer::DisplayTransform());
    EXPECT_FALSE(_renderer.isUsingOpenColorIO());
    const Rgb plain = pixel(render(), 97, 128);
    EXPECT_NEAR(codeValue(srgbEncode(0.6f)), plain.r, 8) << plain;
    EXPECT_NEAR(codeValue(srgbEncode(0.5f)), plain.b, 8) << plain;
}

namespace {

// A config with a view that adds 0.25 to everything, and a look that halves, in a linear space
// that is the reference.
OCIO_NAMESPACE::ConstConfigRcPtr
offsetConfig()
{
    OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateRaw()->createEditableCopy();
    OCIO_NAMESPACE::ColorSpaceRcPtr linear = OCIO_NAMESPACE::ColorSpace::Create();
    linear->setName("linear");
    config->addColorSpace(linear);

    OCIO_NAMESPACE::ColorSpaceRcPtr offset = OCIO_NAMESPACE::ColorSpace::Create();
    offset->setName("offset");
    OCIO_NAMESPACE::MatrixTransformRcPtr add = OCIO_NAMESPACE::MatrixTransform::Create();
    const double offsets[4] = { 0.25, 0.25, 0.25, 0. };
    add->setOffset(offsets);
    offset->setTransform(add, OCIO_NAMESPACE::COLORSPACE_DIR_FROM_REFERENCE);
    config->addColorSpace(offset);
    config->addDisplayView("Test", "Offset", "offset", "");

    OCIO_NAMESPACE::LookRcPtr half = OCIO_NAMESPACE::Look::Create();
    half->setName("half");
    half->setProcessSpace("linear");
    OCIO_NAMESPACE::MatrixTransformRcPtr scale = OCIO_NAMESPACE::MatrixTransform::Create();
    const double matrix[16] = { 0.5, 0., 0., 0., 0., 0.5, 0., 0., 0., 0., 0.5, 0., 0., 0., 0., 1. };
    scale->setMatrix(matrix);
    half->setTransform(scale);
    config->addLook(half);
    config->validate();

    return config;
}

SceneViewportRenderer::DisplayTransform
offsetTransform(const OCIO_NAMESPACE::ConstConfigRcPtr& config)
{
    SceneViewportRenderer::DisplayTransform transform;
    transform.config = config;
    transform.colorSpace = "linear";
    transform.display = "Test";
    transform.view = "Offset";

    return transform;
}

} // namespace

// A view that lifts black, and the gamma after it, change what was rendered and leave the
// background where nothing was as the plain view shows it, with nothing taken off it. A look goes
// through to both.
TEST_F(SceneViewportStorm, KeepsTheBackgroundUngradedThroughAnOffsetViewAndALook)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    const OCIO_NAMESPACE::ConstConfigRcPtr config = offsetConfig();

    SceneViewportRenderer::DisplayTransform transform = offsetTransform(config);
    transform.gamma = 4.;
    _renderer.setDisplayTransform(transform);
    ASSERT_TRUE(_renderer.isUsingOpenColorIO());
    float reported[3];
    _renderer.getBackgroundColor(reported);
    EXPECT_NEAR(0.3f, reported[0], 1e-4f);
    QImage image = render();
    Rgb projected = pixel(image, 97, 128);
    EXPECT_NEAR(codeValue(std::pow(0.85f, 0.25f)), projected.r, 8) << projected;
    EXPECT_NEAR(codeValue(std::pow(0.25f, 0.25f)), projected.g, 8) << projected;
    EXPECT_NEAR(codeValue(std::pow(0.75f, 0.25f)), projected.b, 8) << projected;
    Rgb outside = pixel(image, 20, 128);
    EXPECT_NEAR(codeValue(0.3f), outside.r, 2) << outside;
    EXPECT_NEAR(codeValue(0.3f), outside.g, 2) << outside;

    transform.gamma = 1.;
    transform.look = "half";
    _renderer.setDisplayTransform(transform);
    ASSERT_TRUE(_renderer.isUsingOpenColorIO());
    _renderer.getBackgroundColor(reported);
    EXPECT_NEAR(0.275f, reported[0], 1e-4f);
    image = render();
    projected = pixel(image, 97, 128);
    EXPECT_NEAR(codeValue(0.55f), projected.r, 8) << projected;
    EXPECT_NEAR(codeValue(0.25f), projected.g, 8) << projected;
    EXPECT_NEAR(codeValue(0.5f), projected.b, 8) << projected;
    outside = pixel(image, 20, 128);
    EXPECT_NEAR(codeValue(0.275f), outside.r, 2) << outside;
}

// A half-transparent card over nothing but the background: its colour is graded unpremultiplied,
// as the 2D viewer grades an image, and lies over the ungraded background by its alpha, through
// the sRGB encoding and through a view that lifts black.
TEST_F(SceneViewportStorm, GradesHalfTransparentPixelsUnpremultipliedOverTheBackground)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error, false);
    ASSERT_TRUE(error.empty()) << error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    // The plate's straight colour and alpha.
    const float red = 1.2f;
    const float alpha = 0.5f;
    const double gain = 0.5;
    const double gamma = 1.8;
    // The plate's red is above 1, so its premultiplied red exceeds alpha: the excess is light spread
    // over the pixel, added to the covered part's colour and, over the rest, to the background.
    const float excess = std::max(red * alpha - alpha, 0.f);
    const float coveredRed = red - excess * (1.f - alpha) / alpha;
    const float backgroundLinear = 0.05f;
    const auto shown = [&](float display) {
        return std::pow(display, 1.f / (float)gamma);
    };

    SceneViewportRenderer::DisplayTransform srgb;
    srgb.gain = gain;
    srgb.gamma = gamma;
    _renderer.setDisplayTransform(srgb);
    float background[3];
    _renderer.getBackgroundColor(background);
    QImage image = render();
    Rgb projected = pixel(image, 97, 128);
    const float srgbRed = alpha * shown(srgbEncode(coveredRed * (float)gain))
        + (1.f - alpha) * (shown(srgbEncode(backgroundLinear + excess * (float)gain)) - shown(srgbEncode(backgroundLinear)));
    EXPECT_NEAR(codeValue(srgbRed + (1.f - alpha) * background[0]), projected.r, 6) << projected;
    EXPECT_NEAR(codeValue((1.f - alpha) * background[1]), projected.g, 6) << projected;
    EXPECT_NEAR(codeValue((1.f - alpha) * background[2]), projected.b, 6) << projected;

    SceneViewportRenderer::DisplayTransform offset = offsetTransform(offsetConfig());
    offset.gain = gain;
    offset.gamma = gamma;
    _renderer.setDisplayTransform(offset);
    ASSERT_TRUE(_renderer.isUsingOpenColorIO());
    _renderer.getBackgroundColor(background);
    image = render();
    projected = pixel(image, 97, 128);
    const float offsetRed = alpha * shown(coveredRed * (float)gain + 0.25f)
        + (1.f - alpha) * (shown(backgroundLinear + excess * (float)gain + 0.25f) - shown(backgroundLinear + 0.25f));
    const float offsetBlack = shown(0.25f);
    EXPECT_NEAR(codeValue(offsetRed + (1.f - alpha) * background[0]), projected.r, 6) << projected;
    EXPECT_NEAR(codeValue(alpha * offsetBlack + (1.f - alpha) * background[1]), projected.g, 6) << projected;
    const Rgb outside = pixel(image, 20, 128);
    EXPECT_NEAR(codeValue(background[0]), outside.r, 2) << outside;
}

TEST_F(SceneViewportStorm, PicksThePrimsInARectangleAndHighlightsThemAll)
{
    if (_skip) {
        return;
    }
    const QImage unselected = render();
    EXPECT_EQ(std::vector<std::string>({ "/World/Ball", "/World/Box" }), _renderer.pickRect(0, 0, kSize - 1, kSize - 1, kSize, kSize));
    // Corners in any order.
    EXPECT_EQ(std::vector<std::string>({ "/World/Box" }), _renderer.pickRect(150, 150, 100, 100, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/World/Ball" }), _renderer.pickRect(200, 110, 240, 140, kSize, kSize));
    EXPECT_TRUE(_renderer.pickRect(2, 2, 20, 20, kSize, kSize).empty());

    _renderer.setSelectedPrims({ "/World/Box", "/World/Ball" });
    const QImage selected = render();
    for (const QPoint& p : { QPoint(128, 128), QPoint(221, 128) }) {
        const Rgb before = pixel(unselected, p.x(), p.y());
        const Rgb after = pixel(selected, p.x(), p.y());
        EXPECT_GT(std::abs(after.r - before.r) + std::abs(after.g - before.g) + std::abs(after.b - before.b), 30)
            << "highlight left (" << p.x() << ", " << p.y() << ") unchanged: " << before << " -> " << after;
    }
}

namespace {
// The point instancer /inst of nine unit cubes 2.5 units apart in the z = 0 plane, instance
// row * 3 + column, row 0 at the top: from the free camera their centres land on pixels 51, 128
// and 205 of either axis. hidden lists the instances its invisibleIds hide, inactive those its
// inactiveIds deactivate.
ScenePayload
instanceGridScene(const std::vector<std::int64_t>& hidden,
                  const std::vector<std::int64_t>& inactive = {})
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportInstanceTest");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/inst"));
    PXR_NS::UsdGeomCube cube = PXR_NS::UsdGeomCube::Define(stage, PXR_NS::SdfPath("/inst/Protos/cube"));
    cube.CreateSizeAttr().Set(1.);
    instancer.CreatePrototypesRel().AddTarget(cube.GetPath());
    PXR_NS::VtVec3fArray positions;
    PXR_NS::VtIntArray protoIndices;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            positions.push_back(PXR_NS::GfVec3f(2.5f * float(column - 1), 2.5f * float(1 - row), 0.f));
            protoIndices.push_back(0);
        }
    }
    instancer.CreatePositionsAttr().Set(positions);
    instancer.CreateProtoIndicesAttr().Set(protoIndices);
    if (!hidden.empty()) {
        instancer.CreateInvisibleIdsAttr().Set(PXR_NS::VtInt64Array(hidden.begin(), hidden.end()));
    }
    if (!inactive.empty()) {
        instancer.DeactivateIds(PXR_NS::VtInt64Array(inactive.begin(), inactive.end()));
    }

    return SceneOps::appendLayer(ScenePayload(), layer, 0x1257a4ceULL + hidden.size() + 0x100 * inactive.size());
}

// The grid of instanceGridScene() at frame 1, which at frame 10 lists its instances the other way
// round: position i then holds the instance of id 8 - i, still in the place it had at frame 1.
ScenePayload
reorderedInstanceGridScene()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportInstanceTest");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/inst"));
    PXR_NS::UsdGeomCube cube = PXR_NS::UsdGeomCube::Define(stage, PXR_NS::SdfPath("/inst/Protos/cube"));
    cube.CreateSizeAttr().Set(1.);
    instancer.CreatePrototypesRel().AddTarget(cube.GetPath());
    PXR_NS::VtVec3fArray positions;
    PXR_NS::VtInt64Array ids;
    for (int slot = 0; slot < 9; ++slot) {
        positions.push_back(PXR_NS::GfVec3f(2.5f * float(slot % 3 - 1), 2.5f * float(1 - slot / 3), 0.f));
        ids.push_back(slot);
    }
    const PXR_NS::VtVec3fArray reversedPositions(positions.rbegin(), positions.rend());
    const PXR_NS::VtInt64Array reversedIds(ids.rbegin(), ids.rend());
    instancer.CreatePositionsAttr().Set(positions, PXR_NS::UsdTimeCode(1.));
    instancer.GetPositionsAttr().Set(reversedPositions, PXR_NS::UsdTimeCode(10.));
    instancer.CreateIdsAttr().Set(ids, PXR_NS::UsdTimeCode(1.));
    instancer.GetIdsAttr().Set(reversedIds, PXR_NS::UsdTimeCode(10.));
    instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(9, 0));

    return SceneOps::appendLayer(ScenePayload(), layer, 0x1257a4cfULL);
}

// The point instancer /outer of three rows, each a point instancer /outer/Protos/row/inner of
// three unit cubes: the grid of instanceGridScene(), outer instance row, inner instance column.
ScenePayload
nestedInstancerScene()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportInstanceTest");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    PXR_NS::UsdGeomPointInstancer outer = PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/outer"));
    const PXR_NS::UsdPrim row = stage->DefinePrim(PXR_NS::SdfPath("/outer/Protos/row"), PXR_NS::TfToken("Xform"));
    outer.CreatePrototypesRel().AddTarget(row.GetPath());
    PXR_NS::UsdGeomPointInstancer inner = PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/outer/Protos/row/inner"));
    PXR_NS::UsdGeomCube cube = PXR_NS::UsdGeomCube::Define(stage, PXR_NS::SdfPath("/outer/Protos/row/inner/Protos/cube"));
    cube.CreateSizeAttr().Set(1.);
    inner.CreatePrototypesRel().AddTarget(cube.GetPath());
    PXR_NS::VtVec3fArray rows;
    PXR_NS::VtVec3fArray columns;
    for (int i = 0; i < 3; ++i) {
        rows.push_back(PXR_NS::GfVec3f(0.f, 2.5f * float(1 - i), 0.f));
        columns.push_back(PXR_NS::GfVec3f(2.5f * float(i - 1), 0.f, 0.f));
    }
    outer.CreatePositionsAttr().Set(rows);
    outer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0));
    inner.CreatePositionsAttr().Set(columns);
    inner.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0));

    return SceneOps::appendLayer(ScenePayload(), layer, 0x1257a4d0ULL);
}

// Two instanceable prims /World/A and /World/B, left and right of the centre, each referencing the
// class /Proto that holds the unit cube /Proto/cube.
ScenePayload
nativeInstanceScene()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportInstanceTest");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    stage->CreateClassPrim(PXR_NS::SdfPath("/Proto"));
    PXR_NS::UsdGeomCube cube = PXR_NS::UsdGeomCube::Define(stage, PXR_NS::SdfPath("/Proto/cube"));
    cube.CreateSizeAttr().Set(1.);
    stage->DefinePrim(PXR_NS::SdfPath("/World"), PXR_NS::TfToken("Xform"));
    for (const std::pair<const char*, double>& copy : { std::make_pair("/World/A", -2.5), std::make_pair("/World/B", 2.5) }) {
        const PXR_NS::UsdPrim prim = stage->DefinePrim(PXR_NS::SdfPath(copy.first), PXR_NS::TfToken("Xform"));
        prim.GetReferences().AddInternalReference(PXR_NS::SdfPath("/Proto"));
        prim.SetInstanceable(true);
        PXR_NS::UsdGeomXformable(prim).AddTranslateOp().Set(PXR_NS::GfVec3d(copy.second, 0., 0.));
    }

    return SceneOps::appendLayer(ScenePayload(), layer, 0x1257a4d1ULL);
}
} // namespace

TEST_F(SceneViewportStorm, PicksAndHighlightsOneInstanceOfAPointInstancer)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(instanceGridScene({}), 1., 24., &error)) << error;
    const QImage unselected = render();
    EXPECT_FALSE(isBackground(pixel(unselected, 128, 128))) << "the centre instance is drawn";
    EXPECT_FALSE(isBackground(pixel(unselected, 51, 51))) << "the top left instance is drawn";

    // At the prim level a hit is the instancer.
    EXPECT_FALSE(_renderer.getInstancePicking());
    EXPECT_EQ(std::string("/inst"), _renderer.pick(128, 128, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/inst" }), _renderer.pickRect(0, 20, kSize - 1, 80, kSize, kSize));

    _renderer.setInstancePicking(true);
    EXPECT_EQ(std::string("/inst<4>"), _renderer.pick(128, 128, kSize, kSize));
    EXPECT_EQ(std::string("/inst<0>"), _renderer.pick(51, 51, kSize, kSize));
    EXPECT_EQ(std::string("/inst<8>"), _renderer.pick(205, 205, kSize, kSize));
    EXPECT_EQ(std::string(), _renderer.pick(90, 90, kSize, kSize)) << "between the instances";
    EXPECT_EQ(std::vector<std::string>({ "/inst<0>", "/inst<1>", "/inst<2>" }), _renderer.pickRect(0, 20, kSize - 1, 80, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/inst<1>", "/inst<4>", "/inst<7>" }), _renderer.pickRect(100, 0, 156, kSize - 1, kSize, kSize));
    EXPECT_TRUE(_renderer.pickRect(85, 85, 95, 95, kSize, kSize).empty());

    // Only the selected instance is highlighted.
    _renderer.setSelectedPrims({ "/inst<4>" });
    const QImage selected = render();
    EXPECT_GT(difference(pixel(selected, 128, 128), pixel(unselected, 128, 128)), 30)
        << "the selected instance: " << pixel(unselected, 128, 128) << " -> " << pixel(selected, 128, 128);
    for (const QPoint& p : { QPoint(51, 51), QPoint(128, 51), QPoint(205, 205) }) {
        EXPECT_LE(difference(pixel(selected, p.x(), p.y()), pixel(unselected, p.x(), p.y())), 6)
            << "an unselected instance at (" << p.x() << ", " << p.y() << "): " << pixel(unselected, p.x(), p.y()) << " -> " << pixel(selected, p.x(), p.y());
    }

    // The compact form highlights every instance it names.
    _renderer.setSelectedPrims({ "/inst<0-2>" });
    const QImage row = render();
    for (const QPoint& p : { QPoint(51, 51), QPoint(128, 51), QPoint(205, 51) }) {
        EXPECT_GT(difference(pixel(row, p.x(), p.y()), pixel(unselected, p.x(), p.y())), 30)
            << "a selected instance at (" << p.x() << ", " << p.y() << ")";
    }
    EXPECT_LE(difference(pixel(row, 128, 128), pixel(unselected, 128, 128)), 6) << "the centre instance is not selected";

    _renderer.setSelectedPrims({});
    const QImage cleared = render();
    EXPECT_LE(difference(pixel(cleared, 128, 128), pixel(unselected, 128, 128)), 6) << "clearing the selection left the highlight";
    _renderer.setInstancePicking(false);
}

TEST_F(SceneViewportStorm, AHiddenInstanceIsNotPicked)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(instanceGridScene({ 4 }), 1., 24., &error)) << error;
    const QImage frame = render();
    EXPECT_TRUE(isBackground(pixel(frame, 128, 128))) << "the hidden instance is not drawn: " << pixel(frame, 128, 128);
    _renderer.setInstancePicking(true);
    EXPECT_EQ(std::string(), _renderer.pick(128, 128, kSize, kSize));
    EXPECT_EQ(std::string("/inst<3>"), _renderer.pick(51, 128, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/inst<3>", "/inst<5>" }), _renderer.pickRect(0, 100, kSize - 1, 156, kSize, kSize));
    _renderer.setInstancePicking(false);
}

TEST_F(SceneViewportStorm, AnInactiveInstanceIsNotPicked)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(instanceGridScene({}, { 4 }), 1., 24., &error)) << error;
    const QImage frame = render();
    EXPECT_TRUE(isBackground(pixel(frame, 128, 128))) << "the inactive instance is not drawn: " << pixel(frame, 128, 128);
    _renderer.setInstancePicking(true);
    EXPECT_EQ(std::string(), _renderer.pick(128, 128, kSize, kSize));
    EXPECT_EQ(std::string("/inst<5>"), _renderer.pick(205, 128, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/inst<3>", "/inst<5>" }), _renderer.pickRect(0, 100, kSize - 1, 156, kSize, kSize));
    _renderer.setInstancePicking(false);
}

TEST_F(SceneViewportStorm, InstanceIndicesCountAtTheIndexFrameWhicheverFrameIsShown)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(reorderedInstanceGridScene(), 10., 24., &error)) << error;
    _renderer.setInstanceIndexFrame(1.);
    const QImage unselected = render();
    EXPECT_FALSE(isBackground(pixel(unselected, 51, 51))) << "the top left instance is drawn";

    // Hydra numbers the top left instance 8 at frame 10; the selection names it as at frame 1.
    _renderer.setInstancePicking(true);
    EXPECT_EQ(std::string("/inst<0>"), _renderer.pick(51, 51, kSize, kSize));
    EXPECT_EQ(std::string("/inst<5>"), _renderer.pick(205, 128, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/inst<0>", "/inst<1>", "/inst<2>" }), _renderer.pickRect(0, 20, kSize - 1, 80, kSize, kSize));

    _renderer.setSelectedPrims({ "/inst<0>" });
    const QImage selected = render();
    EXPECT_GT(difference(pixel(selected, 51, 51), pixel(unselected, 51, 51)), 30) << "the selected instance";
    EXPECT_LE(difference(pixel(selected, 205, 205), pixel(unselected, 205, 205)), 6) << "instance 8 at frame 1, 0 at frame 10";

    // At frame 1 the two numberings agree.
    ASSERT_TRUE(_renderer.setScene(reorderedInstanceGridScene(), 1., 24., &error)) << error;
    _renderer.setSelectedPrims({});
    EXPECT_EQ(std::string("/inst<0>"), _renderer.pick(51, 51, kSize, kSize));
    EXPECT_EQ(std::string("/inst<8>"), _renderer.pick(205, 205, kSize, kSize));
    _renderer.setInstancePicking(false);
    _renderer.setInstanceIndexFrame(0.);
}

TEST_F(SceneViewportStorm, ANestedInstanceIsPickedAsTheInnermostInstanceAndHighlightedInEveryCopy)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(nestedInstancerScene(), 1., 24., &error)) << error;
    const QImage unselected = render();
    EXPECT_FALSE(isBackground(pixel(unselected, 51, 51))) << "the top left instance is drawn";
    EXPECT_FALSE(isBackground(pixel(unselected, 205, 205))) << "the bottom right instance is drawn";

    // At the prim level a hit is the outermost instancer.
    EXPECT_EQ(std::string("/outer"), _renderer.pick(128, 128, kSize, kSize));

    _renderer.setInstancePicking(true);
    EXPECT_EQ(std::string("/outer/Protos/row/inner<0>"), _renderer.pick(51, 51, kSize, kSize));
    EXPECT_EQ(std::string("/outer/Protos/row/inner<2>"), _renderer.pick(205, 128, kSize, kSize));
    EXPECT_EQ(std::vector<std::string>({ "/outer/Protos/row/inner<0>", "/outer/Protos/row/inner<1>", "/outer/Protos/row/inner<2>" }),
              _renderer.pickRect(0, 0, kSize - 1, kSize - 1, kSize, kSize));

    _renderer.setSelectedPrims({ "/outer/Protos/row/inner<1>" });
    const QImage selected = render();
    for (const int y : { 51, 128, 205 }) {
        EXPECT_GT(difference(pixel(selected, 128, y), pixel(unselected, 128, y)), 30)
            << "inner instance 1 in the outer copy at row " << y << ": " << pixel(unselected, 128, y) << " -> " << pixel(selected, 128, y);
        for (const int x : { 51, 205 }) {
            EXPECT_LE(difference(pixel(selected, x, y), pixel(unselected, x, y)), 6)
                << "an unselected instance at (" << x << ", " << y << ")";
        }
    }
    _renderer.setSelectedPrims({});
    _renderer.setInstancePicking(false);
}

TEST_F(SceneViewportStorm, ANativeInstanceIsPickedAsThePrimHitAtEitherLevel)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(nativeInstanceScene(), 1., 24., &error)) << error;
    const QImage frame = render();
    EXPECT_FALSE(isBackground(pixel(frame, 51, 128))) << "/World/A is drawn";
    EXPECT_FALSE(isBackground(pixel(frame, 205, 128))) << "/World/B is drawn";

    const std::string left = _renderer.pick(51, 128, kSize, kSize);
    const std::string right = _renderer.pick(205, 128, kSize, kSize);
    EXPECT_EQ(0u, left.rfind("/World/A", 0)) << left;
    EXPECT_EQ(0u, right.rfind("/World/B", 0)) << right;
    _renderer.setInstancePicking(true);
    EXPECT_EQ(left, _renderer.pick(51, 128, kSize, kSize));
    EXPECT_EQ(right, _renderer.pick(205, 128, kSize, kSize));
    EXPECT_EQ(std::string::npos, left.find('<')) << left;
    _renderer.setInstancePicking(false);
}

TEST_F(SceneViewportStorm, FramesTheSelection)
{
    if (_skip) {
        return;
    }
    (void)render();

    // The ball, off to the right, ends up at the centre of the view.
    _renderer.setSelectedPrims({ "/World/Ball" });
    _renderer.frameSelection();
    (void)render();
    EXPECT_EQ(std::string("/World/Ball"), _renderer.pick(kSize / 2, kSize / 2, kSize, kSize));
    EXPECT_GT(_renderer.getFreeCamera().pivot[0], 1.);

    // A camera has no extent: its position is framed with a radius of one unit.
    _renderer.setSelectedPrims({ "/World/Cam" });
    _renderer.frameSelection();
    const SceneViewportRenderer::FreeCamera onCamera = _renderer.getFreeCamera();
    EXPECT_NEAR(1., onCamera.pivot[0], 1e-9);
    EXPECT_NEAR(1., onCamera.pivot[1], 1e-9);
    EXPECT_NEAR(10., onCamera.pivot[2], 1e-9);
    EXPECT_NEAR(1. / std::sin(onCamera.fovY * M_PI / 360.) * 1.05, onCamera.distance, 1e-9);

    // With nothing selected it frames everything.
    _renderer.frameScene();
    const SceneViewportRenderer::FreeCamera all = _renderer.getFreeCamera();
    _renderer.setSelectedPrims({ "/World/Ball" });
    _renderer.frameSelection();
    _renderer.setSelectedPrims({});
    _renderer.frameSelection();
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(all.pivot[i], _renderer.getFreeCamera().pivot[i]);
    }
    EXPECT_DOUBLE_EQ(all.distance, _renderer.getFreeCamera().distance);
}

// /World/Cam sits at (1, 1, 10) with the fallback aperture (vertical 15.2908 mm) and a 35 mm lens:
// the box, one unit down and to the left of its axis, is centred near (69, 187).
TEST_F(SceneViewportStorm, LooksThroughAStageCamera)
{
    if (_skip) {
        return;
    }
    const std::vector<std::string> cameras = _renderer.getStageCameraPaths();
    ASSERT_EQ(1u, cameras.size());
    EXPECT_EQ(std::string("/World/Cam"), cameras.front());

    const QImage free = render();
    EXPECT_TRUE(isBackground(pixel(free, 69, 187))) << pixel(free, 69, 187);

    _renderer.setLookThroughCamera("/World/Cam");
    const QImage through = render();
    EXPECT_TRUE(isReddish(pixel(through, 69, 187))) << "box through /World/Cam: " << pixel(through, 69, 187);
    EXPECT_TRUE(isBackground(pixel(through, 200, 40))) << pixel(through, 200, 40);
    EXPECT_EQ(std::string("/World/Box"), _renderer.pick(69, 187, kSize, kSize));

    // Moving the camera hands its pose to the free one, which draws what the camera drew.
    _renderer.tumble(0., 0.);
    EXPECT_EQ(std::string(), _renderer.getLookThroughCamera());
    const QImage handedOff = render();
    EXPECT_TRUE(isReddish(pixel(handedOff, 69, 187))) << "box through the free camera: " << pixel(handedOff, 69, 187);
    EXPECT_TRUE(isBackground(pixel(handedOff, 200, 40))) << pixel(handedOff, 200, 40);
    _renderer.setLookThroughCamera("/World/NoSuchCamera");
    const QImage fallback = render();
    EXPECT_TRUE(isReddish(pixel(fallback, 69, 187))) << "an unknown camera looks through the free one";
}

// A locked camera's move is drawn from a transform the renderer is handed, with the stage
// untouched. Moved to (3, 0, 10), unturned, /World/Cam has the ball (at (3, 0, 0) at timecode 1)
// at the centre of the frame, and the box leaves (69, 187), where it is from (1, 1, 10).
TEST_F(SceneViewportStorm, DrawsALookedThroughCameraFromAGivenTransform)
{
    if (_skip) {
        return;
    }
    _renderer.setLookThroughCamera("/World/Cam");
    EXPECT_FALSE(_renderer.hasLookThroughTransform());
    const QImage atPrim = render();
    EXPECT_TRUE(isReddish(pixel(atPrim, 69, 187))) << "the box through /World/Cam: " << pixel(atPrim, 69, 187);
    SceneViewportRenderer::CameraPose primPose;
    ASSERT_TRUE(_renderer.getViewPose(kSize, kSize, &primPose));
    EXPECT_DOUBLE_EQ(1., primPose.cameraToWorld[12]);
    EXPECT_DOUBLE_EQ(1., primPose.cameraToWorld[13]);
    EXPECT_DOUBLE_EQ(10., primPose.cameraToWorld[14]);

    const PXR_NS::GfMatrix4d moved = PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(3., 0., 10.));
    _renderer.setLookThroughTransform(moved.data());
    EXPECT_TRUE(_renderer.hasLookThroughTransform());
    EXPECT_EQ(std::string("/World/Cam"), _renderer.getLookThroughCamera());
    const QImage atMove = render();
    EXPECT_TRUE(isBluish(pixel(atMove, 128, 128))) << "the ball through the moved camera: " << pixel(atMove, 128, 128);
    EXPECT_TRUE(isBackground(pixel(atMove, 69, 187))) << "the box left the frame: " << pixel(atMove, 69, 187);
    EXPECT_EQ(std::string("/World/Ball"), _renderer.pick(128, 128, kSize, kSize));
    SceneViewportRenderer::CameraPose movedPose;
    ASSERT_TRUE(_renderer.getViewPose(kSize, kSize, &movedPose));
    EXPECT_DOUBLE_EQ(3., movedPose.cameraToWorld[12]);
    EXPECT_DOUBLE_EQ(0., movedPose.cameraToWorld[13]);
    EXPECT_DOUBLE_EQ(10., movedPose.cameraToWorld[14]);
    EXPECT_DOUBLE_EQ(primPose.viewHeight, movedPose.viewHeight) << "the lens is the prim's";
    // Without an authored focus distance, markers are sized at the free camera's distance,
    // never at a depth taken from the scene's bounds.
    EXPECT_DOUBLE_EQ(_renderer.getFreeCamera().distance, primPose.markerDepth);
    EXPECT_DOUBLE_EQ(primPose.markerDepth, movedPose.markerDepth);

    _renderer.clearLookThroughTransform();
    EXPECT_FALSE(_renderer.hasLookThroughTransform());
    EXPECT_TRUE(isReddish(pixel(render(), 69, 187))) << "back at the prim's transform";

    // Looking through again, or through another camera, forgets the transform.
    _renderer.setLookThroughTransform(moved.data());
    _renderer.setLookThroughCamera("/World/Cam");
    EXPECT_FALSE(_renderer.hasLookThroughTransform());
    _renderer.setLookThroughTransform(moved.data());
    _renderer.tumble(0., 0.);
    _renderer.setLookThroughCamera("/World/Cam");
    EXPECT_FALSE(_renderer.hasLookThroughTransform());
}

TEST_F(SceneViewportStorm, DrawModesAndGridChangeTheImage)
{
    if (_skip) {
        return;
    }
    const QImage unshaded = render();
    const int unshadedCount = countNonBackground(unshaded);
    EXPECT_GT(unshadedCount, 2000);

    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeScene);
    const QImage shaded = render();
    // The fixture has no light, and Scene Lights adds none: the shaded box is black against the grey.
    const Rgb unlit = pixel(shaded, 128, 128);
    EXPECT_TRUE((unlit.r < 40) && (unlit.g < 40) && (unlit.b < 40)) << "shaded box with no light: " << unlit;
    EXPECT_FALSE(isBackground(unlit)) << "shaded box with no light: " << unlit;

    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeWireframe);
    const QImage wireframe = render();
    const int wireCount = countNonBackground(wireframe);
    EXPECT_GT(wireCount, 50) << "wireframe drew nothing";
    EXPECT_LT(wireCount, unshadedCount / 2) << "wireframe filled the faces";

    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeUnshaded);
    SceneViewportRenderer::FreeCamera above = _renderer.getFreeCamera();
    above.elevation = 30.;
    _renderer.setFreeCamera(above);
    const int withoutGrid = countNonBackground(render());
    _renderer.setShowGrid(true);
    const int withGrid = countNonBackground(render());
    EXPECT_GT(withGrid, withoutGrid + 100) << "the grid drew nothing";
}

// The fixture has no light: the shaded box is lit under Auto, the default, and under Headlight,
// and black under Scene Lights, all with the same engine.
TEST_F(SceneViewportStorm, AutoLightsALightlessShadedSceneAndSceneLightsDoesNot)
{
    if (_skip) {
        return;
    }
    EXPECT_EQ(SceneViewportRenderer::eLightingModeAuto, _renderer.getLightingMode()) << "a new view lights with Auto";
    EXPECT_TRUE(_renderer.getShowProxy() && _renderer.getShowRender() && _renderer.getShowGuidePurpose()) << "a new view draws every purpose";
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);

    const Rgb byDefault = pixel(render(), 128, 128);
    EXPECT_TRUE(isReddish(byDefault)) << "shaded box with no scene light, default lighting: " << byDefault;
    EXPECT_FALSE(_renderer.isSceneLit());

    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeScene);
    const Rgb off = pixel(render(), 128, 128);
    EXPECT_TRUE((off.r < 40) && (off.g < 40) && (off.b < 40)) << "shaded box, scene lights: " << off;
    EXPECT_TRUE(_renderer.isSceneLit());

    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeHeadlight);
    const Rgb on = pixel(render(), 128, 128);
    EXPECT_TRUE(isReddish(on)) << "shaded box, headlight: " << on;
    EXPECT_FALSE(_renderer.isSceneLit());

    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeAuto);
    const Rgb automatic = pixel(render(), 128, 128);
    EXPECT_TRUE(isReddish(automatic)) << "shaded box, auto with no scene light: " << automatic;

    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeScene);
    const Rgb offAgain = pixel(render(), 128, 128);
    EXPECT_TRUE((offAgain.r < 40) && (offAgain.g < 40) && (offAgain.b < 40)) << "shaded box, scene lights again: " << offAgain;
    EXPECT_EQ(U64(1), _renderer.getEngineCount()) << "changing the lighting keeps the engine";
}

TEST_F(SceneViewportStorm, HandsTheEngineBackForItsHolderToDestroy)
{
    if (_skip) {
        return;
    }
    EXPECT_EQ(nullptr, _renderer.releaseGLKeepingEngine()) << "no engine is held before the first render";
    ASSERT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());

    std::shared_ptr<void> kept = _renderer.releaseGLKeepingEngine();
    ASSERT_NE(nullptr, kept) << "the engine is handed back, not destroyed";
    EXPECT_EQ(1, kept.use_count());
    EXPECT_FALSE(_renderer.hasEngine());

    EXPECT_GT(countNonBackground(render()), 0) << "the next render makes an engine of its own";
    EXPECT_EQ(U64(2), _renderer.getEngineCount());

    const std::uint64_t sections = StormGLSection::getSectionCount();
    kept.reset();
    EXPECT_GT(StormGLSection::getSectionCount(), sections) << "the kept engine is destroyed inside a Storm section";
}

// The 3D views' lighting is the Viewer 3D Lighting preference: Auto by default, and saved and
// restored like any other.
TEST(SceneViewportLighting, ThePreferenceIsAutoByDefaultAndSavesAndLoads)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    ASSERT_TRUE(bool(settings));
    KnobChoicePtr knob = settings->getKnobByNameAndType<KnobChoice>("viewer3DLighting");
    ASSERT_TRUE(bool(knob));
    EXPECT_EQ((int)Settings::eViewer3DLightingAuto, knob->getDefaultValue(0));
    EXPECT_EQ(std::string("Viewer 3D Lighting"), knob->getLabel());

    const bool wasSaving = settings->getSaveSettings();
    const Settings::Viewer3DLightingEnum was = settings->getViewer3DLighting();
    settings->setSaveSettings(true);
    settings->setViewer3DLighting(Settings::eViewer3DLightingHeadlight);
    {
        QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
        EXPECT_TRUE(saved.contains(QString::fromUtf8("viewer3DLighting")));
    }
    knob->setValue((int)Settings::eViewer3DLightingScene);
    ASSERT_EQ(Settings::eViewer3DLightingScene, settings->getViewer3DLighting());
    settings->restoreKnobsFromSettings(std::vector<KnobI*>(1, knob.get()));
    EXPECT_EQ(Settings::eViewer3DLightingHeadlight, settings->getViewer3DLighting()) << "the saved lighting is restored";

    {
        QSettings saved(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
        saved.remove(QString::fromUtf8("viewer3DLighting"));
    }
    knob->setValue((int)was);
    settings->setSaveSettings(wasSaving);
}

// The viewer's own drawing relies on the GL state it set before the scene view drew, the selection's
// tint included.
TEST_F(SceneViewportStorm, RestoresTheGLStateItChanges)
{
    if (_skip) {
        return;
    }
    const QImage unselected = render();
    _renderer.setSelectedPrims({ "/World/Box" });
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(0);
    glViewport(3, 5, 70, 90);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ZERO);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_GREATER);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 2, 30, 40);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0., 10., 0., 20., -1., 1.);

    while (glGetError() != GL_NO_ERROR) {
    }
    (void)renderFrame();
    _renderer.setShowGrid(true);
    (void)renderFrame();
    (void)_renderer.pick(128, 128, kSize, kSize);

    GLint value = -1;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &value);
    EXPECT_EQ(0, value);
    glGetIntegerv(GL_CURRENT_PROGRAM, &value);
    EXPECT_EQ(0, value);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &value);
    EXPECT_EQ(GL_TEXTURE0, value);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &value);
    EXPECT_EQ((GLint)texture, value);
    GLint viewport[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_VIEWPORT, viewport);
    EXPECT_EQ(3, viewport[0]);
    EXPECT_EQ(5, viewport[1]);
    EXPECT_EQ(70, viewport[2]);
    EXPECT_EQ(90, viewport[3]);
    EXPECT_TRUE(glIsEnabled(GL_BLEND));
    EXPECT_FALSE(glIsEnabled(GL_DEPTH_TEST));
    EXPECT_TRUE(glIsEnabled(GL_SCISSOR_TEST));
    EXPECT_FALSE(glIsEnabled(GL_FRAMEBUFFER_SRGB));
    glGetIntegerv(GL_BLEND_SRC_RGB, &value);
    EXPECT_EQ(GL_ONE, value);
    glGetIntegerv(GL_BLEND_DST_RGB, &value);
    EXPECT_EQ(GL_ONE_MINUS_SRC_ALPHA, value);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &value);
    EXPECT_EQ(GL_DST_ALPHA, value);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &value);
    EXPECT_EQ(GL_ZERO, value);
    GLboolean depthMask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    EXPECT_EQ(GLboolean(GL_FALSE), depthMask);
    glGetIntegerv(GL_DEPTH_FUNC, &value);
    EXPECT_EQ(GL_GREATER, value);
    GLint scissor[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    EXPECT_EQ(30, scissor[2]);
    glGetIntegerv(GL_MATRIX_MODE, &value);
    EXPECT_EQ(GL_PROJECTION, value);
    GLdouble projection[16];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    EXPECT_NEAR(2. / 10., projection[0], 1e-6);
    EXPECT_NEAR(2. / 20., projection[5], 1e-6);
    EXPECT_EQ(GLenum(GL_NO_ERROR), glGetError());

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glDeleteTextures(1, &texture);
    const QImage selected = _fbo->toImage();
    EXPECT_GT(towardTint(pixel(unselected, 110, 110), pixel(selected, 110, 110)), 0.8) << "the selected box was tinted, away from the grid's line along row 128";
}

namespace {
bool
isYellowish(const Rgb& c)
{
    return (c.r > 150) && (c.g > 120) && (c.b < c.g - 60);
}

// Whether any pixel of the 3x3 block centred on (x, y) passes test: lines are a few pixels wide
// and smoothed, so the exact pixel a line covers depends on rasterisation.
bool
anyNear(const QImage& image,
        int x,
        int y,
        bool (*test)(const Rgb&))
{
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const QColor c = image.pixelColor(x + dx, y + dy);
            if (test(Rgb { c.red(), c.green(), c.blue() })) {
                return true;
            }
        }
    }

    return false;
}

// The reference scene with an identity transform op named Gizmo appended to /World/Box.
ScenePayload
sceneWithOp()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportGizmoTest");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    PXR_NS::UsdGeomXformable box(stage->OverridePrim(PXR_NS::SdfPath("/World/Box")));

    box.AddTransformOp(PXR_NS::UsdGeomXformOp::PrecisionDouble, PXR_NS::TfToken("Gizmo")).Set(PXR_NS::GfMatrix4d(1.));

    return SceneOps::appendLayer(referenceScene(), layer, 0x91220ULL);
}
} // namespace

// From the free camera the handles of an op at the origin are 90 pixels long: the X arrow runs
// right from the centre along row 128, the Y arrow up along column 128, and the ring about Z, of
// radius 63 pixels, faces the camera. The rings about X and Y are seen edge-on, as lines along
// column 128 and row 128 under the arrows.
TEST_F(SceneViewportStorm, DrawsTransformHandlesOverTheScene)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(_renderer.setScene(sceneWithOp(), 1., 24., &error)) << error;
    SceneViewportRenderer::TransformHandles handles;
    handles.primPath = "/World/Box";
    handles.opName = "xformOp:transform:Gizmo";
    _renderer.setTransformHandles(handles);
    EXPECT_FALSE(_renderer.hasTransformHandles()) << "the select tool draws no node's handles";
    _renderer.setTransformTool(SceneTransform::eToolNodeHandle);
    ASSERT_TRUE(_renderer.hasTransformHandles());

    QImage image = render();
    EXPECT_TRUE(anyNear(image, 185, 128, isReddish)) << "X arrow: " << pixel(image, 185, 128);
    EXPECT_TRUE(anyNear(image, 128, 50, isGreenish)) << "Y arrow: " << pixel(image, 128, 50);
    EXPECT_TRUE(anyNear(image, 172, 83, isBluish)) << "Z ring: " << pixel(image, 172, 83);
    EXPECT_TRUE(isBackground(pixel(image, 40, 200))) << "away from the handles: " << pixel(image, 40, 200);
    // The box is still drawn under them.
    EXPECT_TRUE(isReddish(pixel(image, 110, 145))) << "box: " << pixel(image, 110, 145);

    // Picking agrees with the drawing.
    EXPECT_EQ(SceneGizmo::makeHandle(SceneGizmo::eHandleKindTranslate, 0), _renderer.hitTestTransformHandles(185.5, 128., kSize, kSize));
    EXPECT_EQ(SceneGizmo::makeHandle(SceneGizmo::eHandleKindTranslate, 1), _renderer.hitTestTransformHandles(128., 50.5, kSize, kSize));
    EXPECT_EQ(SceneGizmo::kNoHandle, _renderer.hitTestTransformHandles(40., 200., kSize, kSize));

    // A highlighted handle is drawn yellow.
    _renderer.setHighlightedTransformHandle(SceneGizmo::makeHandle(SceneGizmo::eHandleKindTranslate, 1));
    image = render();
    EXPECT_TRUE(anyNear(image, 128, 50, isYellowish)) << "highlighted Y arrow: " << pixel(image, 128, 50);
    EXPECT_FALSE(anyNear(image, 128, 50, isGreenish)) << "highlighted Y arrow: " << pixel(image, 128, 50);
    EXPECT_TRUE(anyNear(image, 185, 128, isReddish)) << "X arrow: " << pixel(image, 185, 128);
    _renderer.setHighlightedTransformHandle(SceneGizmo::kNoHandle);

    // No handles for an op the stage does not have.
    handles.opName = "xformOp:transform:Missing";
    _renderer.setTransformHandles(handles);
    EXPECT_FALSE(_renderer.hasTransformHandles());
    image = render();
    EXPECT_TRUE(isBackground(pixel(image, 128, 50))) << "no Y arrow: " << pixel(image, 128, 50);
    EXPECT_EQ(SceneGizmo::kNoHandle, _renderer.hitTestTransformHandles(185.5, 128., kSize, kSize));

    _renderer.clearTransformHandles();
    EXPECT_FALSE(_renderer.hasTransformHandles());
}

namespace {

// The reference scene with an edit layer on top: a small green cube at (x, -3, 0), or nothing when
// x is NaN, so the stage gains, moves and loses a prim from edit to edit.
ScenePayload
editedScene(const ScenePayload& reference,
            double x,
            int edit)
{
    if (std::isnan(x)) {
        return reference;
    }
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportEdit");
    const std::string text = "#usda 1.0\n"
                             "over \"World\"\n{\n"
                             "    def Cube \"Edit\"\n    {\n"
                             "        double size = 1\n"
                             "        color3f[] primvars:displayColor = [(0.1, 0.8, 0.2)]\n"
                             "        double3 xformOp:translate = ("
        + std::to_string(x) + ", -3, 0)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "    }\n}\n";
    if (!layer->ImportFromString(text)) {
        ADD_FAILURE() << "cannot author edit " << edit;
    }

    return SceneOps::appendLayer(reference, layer, 0xed170000ULL + U64(edit));
}

// Pixels whose channels differ by more than a few levels.
int
countDifferentPixels(const QImage& a,
                     const QImage& b)
{
    if (a.size() != b.size()) {
        return a.width() * a.height();
    }
    int n = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QColor ca = a.pixelColor(x, y);
            const QColor cb = b.pixelColor(x, y);
            if ((std::abs(ca.red() - cb.red()) > 8) || (std::abs(ca.green() - cb.green()) > 8) || (std::abs(ca.blue() - cb.blue()) > 8)) {
                ++n;
            }
        }
    }

    return n;
}

} // namespace

// The viewer keeps one stage and one engine through every edit: 50 edits that add, move and
// remove a prim reuse the engine made by the first render, the free camera and the selection
// survive them, and every picture matches what a renderer seeing the scene for the first time
// draws.
TEST_F(SceneViewportStorm, FiftyEditsReuseOneEngineAndMatchFreshRenders)
{
    if (_skip) {
        return;
    }
    const ScenePayload reference = referenceScene();
    _renderer.setSelectedPrims({ "/World/Box" });
    (void)render();
    ASSERT_EQ(U64(1), _renderer.getEngineCount());
    const SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();

    for (int edit = 0; edit < 50; ++edit) {
        // Every seventh edit drops the edit layer.
        const double x = ((edit % 7) == 6) ? std::nan("") : (-4. + 0.16 * edit);
        const ScenePayload scene = editedScene(reference, x, edit);
        std::string error;
        ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
        const QImage edited = render();

        SceneViewportRenderer fresh;
        ASSERT_TRUE(fresh.setScene(scene, 1., 24., &error)) << error;
        fresh.setFreeCamera(camera);
        fresh.setDrawMode(SceneViewportRenderer::eDrawModeUnshaded);
        fresh.setShowGrid(false);
        fresh.setShowGuides(false);
        fresh.setSelectedPrims({ "/World/Box" });
        bool converged = false;
        for (int i = 0; i < 4 && !converged; ++i) {
            converged = fresh.render(_fbo->handle(), kSize, kSize);
        }
        const QImage expected = _fbo->toImage();
        fresh.releaseGL();

        // A few edge pixels may round differently; a moved or stale prim covers hundreds.
        EXPECT_LE(countDifferentPixels(edited, expected), 40) << "edit " << edit;
        if (!std::isnan(x) && (x > -3.) && (x < 3.)) {
            // The cube's centre: x = 128 + 128 X / (10 tan 22.5), y = 128 + 128 * 3 / (10 tan 22.5).
            const int px = int(std::lround(128. + 128. * x / (10. * 0.41421356237 /* tan 22.5 degrees */)));
            EXPECT_GT(pixel(edited, px, 221).g, pixel(edited, px, 221).r + 40) << "the edit cube at edit " << edit << ": " << pixel(edited, px, 221);
        }
    }

    EXPECT_EQ(U64(1), _renderer.getEngineCount());
    EXPECT_EQ(std::vector<std::string>({ "/World/Box" }), _renderer.getSelectedPrims());
    EXPECT_DOUBLE_EQ(camera.distance, _renderer.getFreeCamera().distance);
    EXPECT_DOUBLE_EQ(camera.azimuth, _renderer.getFreeCamera().azimuth);

    // Showing nothing and then a scene again keeps the engine too.
    _renderer.clearScene();
    EXPECT_FALSE(_renderer.hasScene());
    std::string error;
    ASSERT_TRUE(_renderer.setScene(reference, 1., 24., &error)) << error;
    (void)render();
    EXPECT_EQ(U64(1), _renderer.getEngineCount());
}

// A paint does not wait for a sync or a layer reload: while a reload holds the viewer lock through
// SceneWriteBarrier, renderIfIdle() draws nothing, and draws again once it is done.
TEST_F(SceneViewportStorm, PaintSkipsWhileTheViewerLockIsHeld)
{
    if (_skip) {
        return;
    }
    (void)render();
    std::mutex mutex;
    std::condition_variable changed;
    bool writing = false;
    bool painted = false;
    std::string error;
    std::thread writer([&]() {
        SceneWriteBarrier::runExclusive([&]() {
            std::unique_lock<std::mutex> lock(mutex);
            writing = true;
            changed.notify_all();
            changed.wait(lock, [&]() { return painted; });
        },
                                        &error);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]() { return writing; });
    }
    EXPECT_EQ(SceneViewportRenderer::eRenderStatusBusy, _renderer.renderIfIdle(_fbo->handle(), kSize, kSize));
    {
        std::lock_guard<std::mutex> lock(mutex);
        painted = true;
    }
    changed.notify_all();
    writer.join();
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_NE(SceneViewportRenderer::eRenderStatusBusy, _renderer.renderIfIdle(_fbo->handle(), kSize, kSize));
}

// Another thread inside an engine lifecycle section, ending a delegate's session say, holds up
// neither the release of the Storm engine, nor a switch of delegates, nor a paint, frame or pick
// that owes a new engine: each returns within a frame's budget, the paint leaving the last frame,
// and the engine is built once the section ends.
TEST_F(SceneViewportStorm, AHeldEngineLifecycleHoldsUpNoPaint)
{
    if (_skip) {
        return;
    }
    const std::string stub = "NatronTestStubRendererPlugin";
    const double budgetMs = 100.;
    const auto elapsedMs = [](const std::function<void()>& step) {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        step();

        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    ASSERT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());
    const U64 engines = _renderer.getEngineCount();
    {
        // Ends by itself well past the budget, so that a step waiting for it fails the test
        // instead of hanging it.
        const EngineLifecycle::HoldForTesting hold(3000);
        _watchdog.setPhase("lifecycle held");

        EXPECT_LT(elapsedMs([this]() { _renderer.releaseStormEngine(); }), budgetMs) << "releasing the engine waited for the section";
        EXPECT_FALSE(_renderer.hasEngine());
        EXPECT_TRUE(_renderer.hasRetiredEngines()) << "the engine waits for the section to be destroyed";
        bool destroyed = true;
        EXPECT_LT(elapsedMs([this, &destroyed]() { destroyed = _renderer.tryDestroyRetiredEngines(); }), budgetMs) << "destroying the engine waited for the section";
        EXPECT_FALSE(destroyed);
        EXPECT_EQ(0u, _renderer.getEngineDeferrals());
        const auto switchAwayAndBack = [this, &stub]() {
            setRenderer(stub);
            setRenderer(kRenderDelegateStormId);
        };
        EXPECT_LT(elapsedMs(switchAwayAndBack), budgetMs) << "switching delegates waited for the section";
        for (int i = 0; i < 5; ++i) {
            SceneViewportRenderer::RenderStatusEnum status = SceneViewportRenderer::eRenderStatusDone;
            EXPECT_LT(elapsedMs([this, &status]() { status = _renderer.renderIfIdle(_fbo->handle(), kSize, kSize); }), budgetMs) << "paint " << i << " waited for the section";
            EXPECT_EQ(SceneViewportRenderer::eRenderStatusBusy, status) << "paint " << i;
            EXPECT_TRUE(_renderer.isEngineDeferred()) << "paint " << i;
            EXPECT_FALSE(_renderer.hasEngine()) << "paint " << i;
            EXPECT_GE(_renderer.getEngineDeferrals(), U64(i + 1)) << "paint " << i;
        }
        EXPECT_GE(EngineLifecycle::getTryWaiterCount(), 1) << "the view waits for the section";
        EXPECT_GT(countNonBackground(_fbo->toImage()), 0) << "the last frame stays";
        bool busy = false;
        std::string hit = "none";
        EXPECT_LT(elapsedMs([this, &busy, &hit]() { hit = _renderer.pick(kSize / 2, kSize / 2, kSize, kSize, &busy); }), budgetMs) << "a pick waited for the section";
        EXPECT_TRUE(hit.empty()) << hit;
        EXPECT_TRUE(busy) << "the pick is to be tried again";
        EXPECT_TRUE(_renderer.needsBackgroundFrame());
        ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
        bool rendered = true;
        EXPECT_LT(elapsedMs([this, &rendered]() { rendered = _renderer.renderBackgroundFrame(_fbo->handle()); }), budgetMs) << "a background frame waited for the section";
        EXPECT_FALSE(rendered);
    }
    _watchdog.setPhase("lifecycle free");
    EXPECT_TRUE(_renderer.tryDestroyRetiredEngines());
    EXPECT_FALSE(_renderer.hasRetiredEngines());
    EXPECT_GT(countNonBackground(render()), 0) << "the engine is built once the section ends";
    EXPECT_TRUE(_renderer.hasEngine());
    EXPECT_FALSE(_renderer.isEngineDeferred());
    EXPECT_EQ(0u, _renderer.getEngineDeferrals());
    EXPECT_EQ(0, EngineLifecycle::getTryWaiterCount());
    EXPECT_EQ(engines + 1, _renderer.getEngineCount());
}

// A thread inside the process's StormGLSection, drawing a frame of its own say, holds up neither
// a paint nor a pick nor a release, which the main thread may wait for: each returns at once,
// busy, and goes through once the section ends.
TEST_F(SceneViewportStorm, AHeldStormSectionHoldsUpNoPaintOrPick)
{
    if (_skip) {
        return;
    }
    const double budgetMs = 100.;
    const auto elapsedMs = [](const std::function<void()>& step) {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        step();

        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    _renderer.setSelectedPrims({ "/World/Ball" });
    _renderer.frameSelection();
    _renderer.setSelectedPrims({});
    ASSERT_GT(countNonBackground(render()), 0);
    std::mutex mutex;
    std::condition_variable changed;
    bool inside = false;
    bool done = false;
    // Lets go by itself well past the budget, so that a step waiting for it fails the test instead
    // of hanging it.
    std::thread holder([&]() {
        const StormGLSection section;
        std::unique_lock<std::mutex> lock(mutex);
        inside = true;
        changed.notify_all();
        (void)changed.wait_for(lock, std::chrono::seconds(3), [&done]() { return done; });
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&inside]() { return inside; });
    }
    _watchdog.setPhase("Storm section held");
    SceneViewportRenderer::RenderStatusEnum status = SceneViewportRenderer::eRenderStatusDone;
    EXPECT_LT(elapsedMs([this, &status]() { status = _renderer.renderIfIdle(_fbo->handle(), kSize, kSize); }), budgetMs) << "a paint waited for the section";
    EXPECT_EQ(SceneViewportRenderer::eRenderStatusBusy, status);
    EXPECT_TRUE(_renderer.isStormSectionBusy());
    EXPECT_GT(countNonBackground(_fbo->toImage()), 0) << "the last frame stays";
    bool busy = false;
    std::string hit = "none";
    EXPECT_LT(elapsedMs([this, &busy, &hit]() { hit = _renderer.pick(kSize / 2, kSize / 2, kSize, kSize, &busy); }), budgetMs) << "a pick waited for the section";
    EXPECT_TRUE(hit.empty()) << hit;
    EXPECT_TRUE(busy) << "the pick is to be tried again";
    bool released = true;
    EXPECT_LT(elapsedMs([this, &released]() { released = _renderer.tryReleaseStormEngine(); }), budgetMs) << "a release waited for the section";
    EXPECT_FALSE(released);
    EXPECT_TRUE(_renderer.hasEngine());
    {
        std::lock_guard<std::mutex> lock(mutex);
        done = true;
    }
    changed.notify_all();
    holder.join();
    _watchdog.setPhase("Storm section free");
    EXPECT_NE(SceneViewportRenderer::eRenderStatusBusy, _renderer.renderIfIdle(_fbo->handle(), kSize, kSize));
    EXPECT_FALSE(_renderer.isStormSectionBusy());
    busy = false;
    EXPECT_EQ(std::string("/World/Ball"), _renderer.pick(kSize / 2, kSize / 2, kSize, kSize, &busy));
    EXPECT_FALSE(busy);
}

// A setting that changes Storm's shaders costs a render like a stage change, so the viewer takes it
// in with a background frame, which leaves nothing for the paint after it to compile.
TEST_F(SceneViewportStorm, AShaderSettingIsTakenInByABackgroundFrame)
{
    if (_skip) {
        return;
    }
    (void)render();
    EXPECT_FALSE(_renderer.needsBackgroundFrame());

    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    EXPECT_TRUE(_renderer.needsBackgroundFrame());
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    _renderer.renderBackgroundFrame(_fbo->handle());
    EXPECT_FALSE(_renderer.needsBackgroundFrame()) << "the frame took the draw mode in";

    // The fixture has no light, so Auto already lights it as Headlight would: Scene Lights changes it.
    _renderer.setLightingMode(SceneViewportRenderer::eLightingModeScene);
    EXPECT_TRUE(_renderer.needsBackgroundFrame());
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    _renderer.renderBackgroundFrame(_fbo->handle());
    EXPECT_FALSE(_renderer.needsBackgroundFrame()) << "the frame took the lighting in";

    // A camera move only draws.
    SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();
    camera.azimuth += 30.;
    _renderer.setFreeCamera(camera);
    EXPECT_FALSE(_renderer.needsBackgroundFrame());

    // A render, as a paint does without the render thread, takes a setting in too.
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeWireframe);
    EXPECT_TRUE(_renderer.needsBackgroundFrame());
    (void)render();
    EXPECT_FALSE(_renderer.needsBackgroundFrame());
}

// Switching the viewer to a delegate that cannot load shows the loader's error instead of a
// frame and keeps the Storm engine; switching back draws with that engine.
TEST_F(SceneViewportStorm, SwitchesToAnUnavailableRendererAndBackToStorm)
{
    if (_skip) {
        return;
    }
    const std::string stub = "NatronTestStubRendererPlugin";
    EXPECT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getEngineRendererId());
    const U64 engines = _renderer.getEngineCount();

    setRenderer(stub);
    EXPECT_TRUE(_renderer.hasEngine());
    EXPECT_TRUE(renderFrame());
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getEngineRendererId());
    EXPECT_EQ(engines, _renderer.getEngineCount());
    EXPECT_NE(std::string::npos, _renderer.getRendererError().find(stub)) << _renderer.getRendererError();
    EXPECT_EQ(0, countNonBackground(_fbo->toImage()));

    setRenderer(kRenderDelegateStormId);
    EXPECT_TRUE(_renderer.getRendererError().empty());
    EXPECT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getEngineRendererId());
    EXPECT_EQ(engines, _renderer.getEngineCount());
}

// The Storm engine kept while another delegate renders still hears the stage: edits made away
// from Storm show on the first frame back, drawn by the same engine, as a renderer seeing the
// edited scene for the first time draws it. Releasing the Storm engine alone leaves the other
// delegate chosen, and the next Storm frame makes a new engine.
TEST_F(SceneViewportStorm, TheStormEngineKeptBehindAnotherRendererFollowsItsEdits)
{
    if (_skip) {
        return;
    }
    const std::string stub = "NatronTestStubRendererPlugin";
    const ScenePayload reference = referenceScene();
    (void)render();
    ASSERT_TRUE(_renderer.hasEngine());
    const U64 engines = _renderer.getEngineCount();

    setRenderer(stub);
    (void)renderFrame();
    const ScenePayload scene = editedScene(reference, 1., 0);
    std::string error;
    ASSERT_TRUE(_renderer.setScene(scene, 1., 24., &error)) << error;
    (void)renderFrame();

    setRenderer(kRenderDelegateStormId);
    const QImage back = render();
    EXPECT_EQ(engines, _renderer.getEngineCount());

    SceneViewportRenderer fresh;
    ASSERT_TRUE(fresh.setScene(scene, 1., 24., &error)) << error;
    fresh.setFreeCamera(_renderer.getFreeCamera());
    fresh.setDrawMode(SceneViewportRenderer::eDrawModeUnshaded);
    fresh.setShowGrid(false);
    fresh.setShowGuides(false);
    bool converged = false;
    for (int i = 0; i < 4 && !converged; ++i) {
        converged = fresh.render(_fbo->handle(), kSize, kSize);
    }
    const QImage expected = _fbo->toImage();
    fresh.releaseGL();
    // A few edge pixels may round differently; a stale prim covers hundreds.
    EXPECT_LE(countDifferentPixels(back, expected), 40);
    // The edit cube's centre: x = 128 + 128 / (10 tan 22.5), y = 128 + 128 * 3 / (10 tan 22.5).
    const int px = int(std::lround(128. + 128. / (10. * 0.41421356237)));
    EXPECT_GT(pixel(back, px, 221).g, pixel(back, px, 221).r + 40) << pixel(back, px, 221);

    setRenderer(stub);
    _renderer.releaseStormEngine();
    EXPECT_FALSE(_renderer.hasEngine());
    EXPECT_EQ(stub, _renderer.getActiveRendererId());
    setRenderer(kRenderDelegateStormId);
    EXPECT_GT(countNonBackground(render()), 0);
    EXPECT_EQ(engines + 1, _renderer.getEngineCount());
}

// Scene Default renders with the renderer the stage's active render settings prim names
// (natron:renderer), Storm without one, and follows the prim as the scene changes.
TEST_F(SceneViewportStorm, SceneDefaultFollowsThePrimsRenderer)
{
    if (_skip) {
        return;
    }
    const std::string stub = "NatronTestStubRendererPlugin";
    const ScenePayload base = referenceScene();
    std::string error;
    ASSERT_TRUE(syncScene(base, &error)) << error;

    setRenderer(kRenderDelegateSceneDefaultId);
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), _renderer.getRendererId());
    EXPECT_GT(countNonBackground(render()), 0);
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getActiveRendererId());

    // A prim without natron:renderer: still Storm.
    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 4, 4, 0x5e771ULL), &error)) << error;
    EXPECT_GT(countNonBackground(render()), 0);
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getActiveRendererId());

    // A prim naming a renderer that is not installed: the view says so instead of drawing.
    ASSERT_TRUE(syncScene(withSettingsPrim(base, stub, 4, 4, 0x5e772ULL), &error)) << error;
    EXPECT_TRUE(renderFrame());
    EXPECT_EQ(stub, _renderer.getActiveRendererId());
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), _renderer.getRendererId());
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getEngineRendererId());
    EXPECT_NE(std::string::npos, _renderer.getRendererError().find(stub)) << _renderer.getRendererError();

    // The prim gone, Storm again.
    ASSERT_TRUE(syncScene(base, &error)) << error;
    EXPECT_GT(countNonBackground(render()), 0);
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getActiveRendererId());
    EXPECT_TRUE(_renderer.getRendererError().empty()) << _renderer.getRendererError();

    // A renderer chosen beats the prim's.
    ASSERT_TRUE(syncScene(withSettingsPrim(base, stub, 4, 4, 0x5e773ULL), &error)) << error;
    setRenderer(kRenderDelegateStormId);
    EXPECT_GT(countNonBackground(render()), 0);
    EXPECT_EQ(std::string(kRenderDelegateStormId), _renderer.getActiveRendererId());
}

// The active prim's settings for the viewer's renderer reach its refinement: Cycles refines to
// the prim's cycles:samples, Max Samples applies over them, an edit of MoonRay's settings alone
// does not restart the refinement, and one of Cycles' makes it take the new samples.
TEST_F(SceneViewportStorm, ThePrimsSettingsReachTheRefinement)
{
    if (_skip || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const ScenePayload base = referenceScene();
    std::string error;
    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 6, 64, 0x5e781ULL), &error)) << error;
    setRenderer(kRenderDelegateCyclesId);
    ASSERT_TRUE(refineTo(6));

    _renderer.setMaxSamples(3);
    ASSERT_TRUE(refineTo(3));
    const U64 restarts = _renderer.getRefineStatus().restarts;
    const U64 frames = _renderer.getRefineStatus().frames;

    // The MoonRay tab's edit: only /Render changes, in a namespace Cycles does not read.
    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 6, 128, 0x5e782ULL), &error)) << error;
    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < end) {
        (void)renderFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(restarts, _renderer.getRefineStatus().restarts);
    EXPECT_EQ(frames, _renderer.getRefineStatus().frames);
    EXPECT_TRUE(_renderer.getRefineStatus().converged);

    // The Cycles tab's edit, without the cap: the prim's new samples.
    _renderer.setMaxSamples(0);
    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 9, 128, 0x5e783ULL), &error)) << error;
    ASSERT_TRUE(refineTo(9));
    EXPECT_GT(_renderer.getRefineStatus().restarts, restarts);
}

// The frame count starts over with each delegate, so a frame after a switch can have the serial of
// the one in the texture: it must be drawn all the same.
TEST_F(SceneViewportStorm, TheRefinementDrawsItsNewFrameAfterASwitchOfRenderer)
{
    if (_skip || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    _renderer.setMaxSamples(1);
    setRenderer(kRenderDelegateCyclesId);
    ASSERT_TRUE(refineTo(1));
    const QImage first = _fbo->toImage();

    setRenderer(kRenderDelegateStormId);
    (void)render();
    SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();
    camera.azimuth = 60.;
    _renderer.setFreeCamera(camera);
    setRenderer(kRenderDelegateCyclesId);
    ASSERT_TRUE(refineTo(1));
    EXPECT_NE(first, _fbo->toImage());
}

// A throw on the refinement's worker shows as the renderer's error only until the next edit.
TEST_F(SceneViewportStorm, ARefinementFailureClearsAtTheNextSceneEdit)
{
    if (_skip || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const ScenePayload base = referenceScene();
    std::string error;
    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 6, 64, 0x5e791ULL), &error)) << error;
    std::atomic<bool> armed(true);
    RenderDelegates::setRenderFaultHook([&armed]() {
        if (armed.exchange(false)) {
            throw std::runtime_error("texture commit failed");
        }
    });
    setRenderer(kRenderDelegateCyclesId);
    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (_renderer.getRendererError().empty() && (std::chrono::steady_clock::now() < end)) {
        (void)renderFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    RenderDelegates::setRenderFaultHook(nullptr);
    EXPECT_NE(std::string::npos, _renderer.getRendererError().find("texture commit failed")) << _renderer.getRendererError();

    ASSERT_TRUE(syncScene(withSettingsPrim(base, std::string(), 9, 64, 0x5e792ULL), &error)) << error;
    while (!_renderer.getRendererError().empty() && (std::chrono::steady_clock::now() < end)) {
        (void)renderFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(refineTo(9));
}

// A guide Storm picks at a pixel is picked there on a delegate's frame too.
TEST_F(SceneViewportStorm, ARefinementPicksAGuide)
{
    if (_skip || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // The fixture's camera sits in the plane of the default view's eye, so its guide would project
    // behind or outside the frame; pulled back, it is on screen and in front of the box.
    SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();
    camera.distance = 30.;
    _renderer.setFreeCamera(camera);
    _renderer.setGuideSize(4.);
    _renderer.setShowGuides(true);
    _renderer.setRecordDrawnGuides(true);
    (void)render();
    SceneViewportRenderer::DrawnGuide aimed;
    for (const SceneViewportRenderer::DrawnGuide& guide : _renderer.getDrawnGuides()) {
        if (_renderer.pick((int)guide.x, (int)guide.y, kSize, kSize) == guide.path) {
            aimed = guide;
            break;
        }
    }
    ASSERT_FALSE(aimed.path.empty()) << "no guide Storm can pick";

    _renderer.setMaxSamples(1);
    setRenderer(kRenderDelegateCyclesId);
    ASSERT_TRUE(refineTo(1));
    EXPECT_EQ(aimed.path, _renderer.pick((int)aimed.x, (int)aimed.y, kSize, kSize));
}

TEST_F(SceneViewportStorm, AnExceptionFromHydraDiscardsTheEngineAndTheNextRenderMakesAnother)
{
    if (_skip) {
        return;
    }
    EXPECT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());
    const U64 engines = _renderer.getEngineCount();

    // An unchanged view is a tint-only frame, which never calls into the engine's Render.
    SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();
    camera.azimuth += 30.;
    _renderer.setFreeCamera(camera);
    RenderDelegates::setRenderFaultHook([]() { throw std::runtime_error("texture commit failed"); });
    EXPECT_TRUE(renderFrame());
    RenderDelegates::setRenderFaultHook(nullptr);

    EXPECT_FALSE(_renderer.hasEngine());
    const std::string error = _renderer.takeRenderError();
    EXPECT_NE(std::string::npos, error.find("texture commit failed")) << error;
    EXPECT_TRUE(_renderer.takeRenderError().empty());

    EXPECT_GT(countNonBackground(render()), 0);
    ASSERT_TRUE(_renderer.hasEngine());
    EXPECT_EQ(engines + 1, _renderer.getEngineCount());
}

// applyStormPtexBudget reaches the engine's resource registry through a delegate of its own given
// the engine's Hgi, which only works while Storm shares one registry per Hgi. Neither the engine's
// delegate nor the registry's per-type memory request can be read back, so the sharing is all that
// can be checked.
TEST_F(SceneViewportStorm, DelegatesOnOneHgiShareAResourceRegistry)
{
    if (_skip) {
        return;
    }
    PXR_NS::UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = PXR_NS::TfToken(kRenderDelegateStormId);
    std::unique_ptr<PXR_NS::UsdImagingGLEngine, EngineLifecycle::Deleter<PXR_NS::UsdImagingGLEngine>> engine;
    {
        const EngineLifecycle::Section section;

        engine.reset(new PXR_NS::UsdImagingGLEngine(parameters));
    }
    PXR_NS::Hgi* hgi = engine->GetHgi();
    ASSERT_TRUE(hgi != nullptr);

    {
        // The delegates release their registry in their destructors, which needs the Hgi the
        // engine owns, so they must be gone before the engine is.
        PXR_NS::HdDriver driver { PXR_NS::HgiTokens->renderDriver, PXR_NS::VtValue(hgi) };
        PXR_NS::HdStRenderDelegate first;
        PXR_NS::HdStRenderDelegate second;
        first.SetDrivers({ &driver });
        second.SetDrivers({ &driver });

        ASSERT_TRUE(first.GetResourceRegistry() != nullptr);
        EXPECT_EQ(first.GetResourceRegistry().get(), second.GetResourceRegistry().get());
    }

    engine.reset();
}

TEST_F(SceneViewportStorm, ACancelledBackgroundFrameRendersNoPassAndStaysDue)
{
    if (_skip) {
        return;
    }
    (void)render();
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    _renderer.cancelBackgroundFrame();

    int passes = 0;
    RenderDelegates::setRenderFaultHook([&passes]() { ++passes; });
    _renderer.renderBackgroundFrame(_fbo->handle());
    RenderDelegates::setRenderFaultHook(nullptr);

    EXPECT_EQ(0, passes);
    EXPECT_TRUE(_renderer.needsBackgroundFrame()) << "the cancelled frame took nothing in";

    // A cancel ends only the frame it found.
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    _renderer.renderBackgroundFrame(_fbo->handle());
    EXPECT_FALSE(_renderer.needsBackgroundFrame());
}

TEST_F(SceneViewportStorm, AStoppedBackgroundFrameRendersOnePassAndTakesItIn)
{
    if (_skip) {
        return;
    }
    (void)render();
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));

    int passes = 0;
    RenderDelegates::setRenderFaultHook([this, &passes]() {
        ++passes;
        _renderer.stopBackgroundFrame();
    });
    _renderer.renderBackgroundFrame(_fbo->handle());
    RenderDelegates::setRenderFaultHook(nullptr);

    EXPECT_EQ(1, passes);
    EXPECT_FALSE(_renderer.needsBackgroundFrame());
    EXPECT_GT(countNonBackground(render()), 0);
}

// A selection change alone grades the AOVs the last render left and tints them, rendering no
// pass, on the render thread's frame and on the main thread's alike, a pick in between included.
// A camera move still renders.
TEST_F(SceneViewportStorm, ASelectionChangeAloneTintsWithoutARenderPass)
{
    if (_skip) {
        return;
    }
    const QImage unselected = render();
    const Rgb box = pixel(unselected, 128, 128);
    const Rgb ball = pixel(unselected, 221, 128);

    int passes = 0;
    RenderDelegates::setRenderFaultHook([&passes]() { ++passes; });
    _renderer.setSelectedPrims({ "/World/Box" });
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    EXPECT_FALSE(_renderer.needsStageFrame());
    EXPECT_TRUE(_renderer.isBackgroundFrameTintOnly());
    bool finished = false;
    EXPECT_TRUE(_renderer.renderBackgroundFrame(_fbo->handle(), &finished));
    const QImage framed = _fbo->toImage();
    EXPECT_EQ(0, passes);
    EXPECT_EQ(0, _renderer.getLastFramePasses());
    EXPECT_TRUE(finished);
    EXPECT_FALSE(_renderer.needsBackgroundFrame()) << "the tint-only frame took the selection in";
    EXPECT_GT(difference(pixel(framed, 128, 128), box), 30) << "the box is tinted: " << box << " -> " << pixel(framed, 128, 128);
    EXPECT_LE(difference(pixel(framed, 221, 128), ball), 6) << "the ball is not selected";

    EXPECT_EQ(std::string("/World/Ball"), _renderer.pick(221, 128, kSize, kSize));
    _renderer.setSelectedPrims({});
    const QImage cleared = render();
    EXPECT_EQ(0, passes);
    EXPECT_LE(difference(pixel(cleared, 128, 128), box), 6) << "clearing the selection left the box tinted: " << box << " -> " << pixel(cleared, 128, 128);

    SceneViewportRenderer::FreeCamera camera = _renderer.getFreeCamera();
    camera.azimuth += 30.;
    _renderer.setFreeCamera(camera);
    _renderer.setSelectedPrims({ "/World/Box" });
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));
    EXPECT_FALSE(_renderer.isBackgroundFrameTintOnly()) << "the AOVs are of another view";
    _renderer.renderBackgroundFrame(_fbo->handle());
    RenderDelegates::setRenderFaultHook(nullptr);
    EXPECT_GT(passes, 0);
}

// A sync blocked on the viewer lock ends the background frame holding it at its next pass, rather
// than waiting out every pass of it.
TEST_F(SceneViewportStorm, ASyncDuringABackgroundFrameEndsTheFrameAtItsNextPass)
{
    if (_skip) {
        return;
    }
    (void)render();
    const U64 edits = _renderer.getStageEditCount();
    _renderer.setDrawMode(SceneViewportRenderer::eDrawModeShaded);
    ASSERT_TRUE(_renderer.prepareBackgroundFrame(kSize, kSize));

    int passes = 0;
    bool synced = false;
    std::string error;
    std::thread writer;
    RenderDelegates::setRenderFaultHook([&]() {
        if (passes++ > 0) {
            return;
        }
        writer = std::thread([&]() { synced = _renderer.syncScene(sceneWithOp(), &error); });
        // Long enough for the writer to be waiting on the lock this frame holds.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    _renderer.renderBackgroundFrame(_fbo->handle());
    RenderDelegates::setRenderFaultHook(nullptr);
    ASSERT_TRUE(writer.joinable());
    writer.join();

    EXPECT_EQ(1, passes);
    EXPECT_TRUE(synced) << error;
    EXPECT_GT(_renderer.getStageEditCount(), edits);
    EXPECT_TRUE(_renderer.needsBackgroundFrame()) << "the edit came after what the frame took in";
}

namespace {

// Collects what a queue posts, from any thread, for the test to run on its own.
class PostedRuns {
public:
    SceneDrawStateQueue::Post post()
    {
        return [this](const std::function<void()>& run) {
            std::lock_guard<std::mutex> lock(_mutex);
            _runs.push_back(run);
            _changed.notify_all();
        };
    }

    // Waits up to ten seconds for count runs to be posted.
    bool waitFor(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(_mutex);

        return _changed.wait_for(lock, std::chrono::seconds(10), [this, count]() { return _runs.size() >= count; });
    }

    void runAll()
    {
        std::vector<std::function<void()>> runs;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            runs.swap(_runs);
        }
        for (const std::function<void()>& run : runs) {
            run();
        }
    }

    std::size_t count()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _runs.size();
    }

private:
    std::mutex _mutex;
    std::condition_variable _changed;
    std::vector<std::function<void()>> _runs;
};

bool
contains(const std::vector<std::string>& paths,
         const std::string& path)
{
    return std::find(paths.begin(), paths.end(), path) != paths.end();
}

const SceneDrawLoadRequest*
findLoad(const SceneDrawChange& change,
         const std::string& path)
{
    for (const SceneDrawLoadRequest& load : change.delta.loads) {
        if (load.path == path) {
            return &load;
        }
    }

    return nullptr;
}

// /World/Block_<b>/B_<n> on disk, each building a payload of its own file.
class DrawCity {
public:
    DrawCity(int blocks,
             int buildingsPerBlock)
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_viewport_city_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir / "buildings");
        // Compared with what SdfLayer::GetRealPath() gives.
        _dir = std::filesystem::canonical(_dir);
        std::ofstream root((_dir / "root.usda").string());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n)\ndef Xform \"World\"\n{\n";
        for (int b = 0; b < blocks; ++b) {
            root << "    def Xform \"Block_" << b << "\"\n    {\n";
            for (int n = 0; n < buildingsPerBlock; ++n) {
                const std::string name = "b" + std::to_string(b) + "_" + std::to_string(n) + ".usda";
                std::ofstream building((_dir / "buildings" / name).string());
                building << "#usda 1.0\n(\n    defaultPrim = \"Building\"\n)\ndef Xform \"Building\"\n{\n    def Cube \"Geo\"\n    {\n    }\n}\n";
                root << "        def Xform \"B_" << n << "\" (\n            prepend payload = @./buildings/" << name << "@\n        )\n        {\n"
                     << "            double3 xformOp:translate = (" << (3 * n) << ", 0, " << (-3 * b) << ")\n"
                     << "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n        }\n";
            }
            root << "    }\n";
        }
        root << "}\n";
    }

    ~DrawCity()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    ScenePayload payload() const
    {
        PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneViewportDrawCity");
        layer->InsertSubLayerPath((_dir / "root.usda").string());

        return SceneOps::appendLayer(ScenePayload(), layer, 0xc17e5ULL);
    }

    // The buildings' files open anywhere in the process, by file name.
    std::vector<std::string> loadedBuildings() const
    {
        const std::string prefix = (_dir / "buildings").string();
        std::vector<std::string> names;

        for (const PXR_NS::SdfLayerHandle& layer : PXR_NS::SdfLayer::GetLoadedLayers()) {
            const std::string path = layer->GetRealPath();
            if (path.compare(0, prefix.size(), prefix) == 0) {
                names.push_back(std::filesystem::path(path).filename().string());
            }
        }
        std::sort(names.begin(), names.end());

        return names;
    }

private:
    std::filesystem::path _dir;
};

} // namespace

TEST(SceneDrawStateQueue, AnEditOfFewRowsIsDeliveredAtOnce)
{
    PostedRuns posted;
    std::vector<SceneDrawChange> delivered;
    SceneDrawStateQueue queue(posted.post(), [&delivered](const SceneDrawChange& change) { delivered.push_back(change); });

    queue.edit([](SceneDrawStates* states) { return states->setState("/World/A", eSceneDrawStateBBox); });

    ASSERT_EQ(delivered.size(), std::size_t(1));
    EXPECT_TRUE(contains(delivered[0].delta.boxed, "/World/A"));
    EXPECT_EQ(posted.count(), std::size_t(0));
    EXPECT_EQ(queue.getOutstandingCount(), 0);
    bool read = false;
    EXPECT_TRUE(queue.tryRead([&read](const SceneDrawStates& states) { read = (states.resolve("/World/A").state == eSceneDrawStateBBox); }));
    EXPECT_TRUE(read);
}

TEST(SceneDrawStateQueue, AnEditOfManyRowsRunsOffTheCallerAndArrivesInOrder)
{
    PostedRuns posted;
    std::vector<SceneDrawChange> delivered;
    SceneDrawStateQueue queue(posted.post(), [&delivered](const SceneDrawChange& change) { delivered.push_back(change); }, 2);
    for (const char* path : { "/World/A", "/World/B", "/World/C" }) {
        const std::string row(path);
        queue.edit([row](SceneDrawStates* states) { return states->setState(row, eSceneDrawStateBBox); });
    }
    ASSERT_EQ(delivered.size(), std::size_t(3));

    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::promise<void> started;
    queue.edit([released, &started](SceneDrawStates* states) {
        started.set_value();
        released.wait();

        return states->clearAllStates();
    });
    // Waiting for a later edit keeps it after the one under way.
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/D", eSceneDrawStateHidden); });
    started.get_future().wait();

    EXPECT_EQ(delivered.size(), std::size_t(3));
    EXPECT_EQ(queue.getOutstandingCount(), 2);
    EXPECT_FALSE(queue.tryRead([](const SceneDrawStates&) { }));
    release.set_value();
    ASSERT_TRUE(posted.waitFor(2));
    EXPECT_EQ(delivered.size(), std::size_t(3)) << "a change arrives only through what the queue posts";
    posted.runAll();

    ASSERT_EQ(delivered.size(), std::size_t(5));
    EXPECT_TRUE(contains(delivered[3].delta.cleared, "/World/A"));
    EXPECT_TRUE(contains(delivered[4].delta.hidden, "/World/D"));
    EXPECT_EQ(queue.getOutstandingCount(), 0);
    bool hidden = false;
    EXPECT_TRUE(queue.tryRead([&hidden](const SceneDrawStates& states) {
        hidden = (states.storedCount() == 1) && (states.resolve("/World/D").state == eSceneDrawStateHidden);
    }));
    EXPECT_TRUE(hidden);
}

TEST(SceneDrawStateQueue, AStateChangeCancelsTheQueuedLoadsNoRowAsksForAnyMore)
{
    PostedRuns posted;
    std::vector<SceneDrawChange> delivered;
    SceneDrawStateQueue queue(posted.post(), [&delivered](const SceneDrawChange& change) { delivered.push_back(change); });

    queue.edit([](SceneDrawStates* states) { return states->setState("/World/A", eSceneDrawStateLoadAll); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/B", eSceneDrawStateLoadAll); });
    ASSERT_EQ(delivered.size(), std::size_t(2));
    ASSERT_NE(findLoad(delivered[0], "/World/A"), nullptr);

    queue.edit([](SceneDrawStates* states) { return states->setState("/World/A", eSceneDrawStateBBox); });
    ASSERT_EQ(delivered.size(), std::size_t(3));
    EXPECT_EQ(delivered[2].cancelledLoads, std::vector<std::string>({ "/World/A" }));

    // A box below a queued load with descendants asks for that load again, leaving the box out.
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/B/Shed", eSceneDrawStateBBox); });
    ASSERT_EQ(delivered.size(), std::size_t(4));
    EXPECT_TRUE(delivered[3].cancelledLoads.empty());
    const SceneDrawLoadRequest* again = findLoad(delivered[3], "/World/B");
    ASSERT_NE(again, nullptr);
    EXPECT_TRUE(again->withDescendants);
    EXPECT_EQ(again->excluded, std::vector<std::string>({ "/World/B/Shed" }));

    // Once the stage has taken them, there is nothing left to cancel.
    queue.forgetIssuedLoads();
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/B", eSceneDrawStateHidden); });
    ASSERT_EQ(delivered.size(), std::size_t(5));
    EXPECT_TRUE(delivered[4].cancelledLoads.empty());
}

TEST(SceneDrawStateQueue, AnEditSaidToTouchManyRowsRunsOffTheCaller)
{
    PostedRuns posted;
    std::vector<SceneDrawChange> delivered;
    SceneDrawStateQueue queue(posted.post(), [&delivered](const SceneDrawChange& change) { delivered.push_back(change); }, 2);

    queue.edit([](SceneDrawStates* states) { return states->setState("/World/A", eSceneDrawStateBBox); }, std::chrono::steady_clock::time_point(), 3);

    ASSERT_TRUE(posted.waitFor(1));
    EXPECT_TRUE(delivered.empty());
    posted.runAll();
    ASSERT_EQ(delivered.size(), std::size_t(1));
    EXPECT_TRUE(contains(delivered[0].delta.boxed, "/World/A"));
}

TEST(SceneDrawStateQueue, OnlyTheQueuedLoadsUnderADeltasRootsAreChecked)
{
    PostedRuns posted;
    std::vector<SceneDrawChange> delivered;
    SceneDrawStateQueue queue(posted.post(), [&delivered](const SceneDrawChange& change) { delivered.push_back(change); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/A", eSceneDrawStateLoadAll); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/C", eSceneDrawStateLoadAll); });

    queue.edit([](SceneDrawStates* states) {
        SceneDrawDelta delta = states->setState("/World/A", eSceneDrawStateBBox);
        delta.roots = { "/World/C" };

        return delta;
    });
    ASSERT_EQ(delivered.size(), std::size_t(3));
    EXPECT_TRUE(delivered[2].cancelledLoads.empty());

    queue.edit([](SceneDrawStates* states) { return states->setState("/World/C", eSceneDrawStateBBox); });
    ASSERT_EQ(delivered.size(), std::size_t(4));
    EXPECT_EQ(delivered[3].cancelledLoads, std::vector<std::string>({ "/World/C" }));
}

TEST_F(SceneViewportStorm, ADrawStateChangeReachesTheFilterAndLoadsOnlyWhatItAsksFor)
{
    if (_skip) {
        return;
    }
    DrawCity city(3, 2);
    std::string error;
    ASSERT_TRUE(_renderer.setScene(city.payload(), 1., 24., &error)) << error;
    (void)render();
    ASSERT_TRUE(city.loadedBuildings().empty());
    const U64 edits = _renderer.getStageEditCount();
    const U64 loadEdits = _renderer.getStageLoadEditCount();

    PostedRuns posted;
    SceneDrawStateQueue queue(posted.post(), [this](const SceneDrawChange& change) { _renderer.postDrawChange(change, 0); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World", eSceneDrawStateLoadAll); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/Block_1", eSceneDrawStateBBox); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/Block_2/B_0", eSceneDrawStateHidden); });
    // Pass Through on the first block's buildings, then BBox: the first load is cancelled before it runs.
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/Block_0/B_0", eSceneDrawStatePassThrough); });
    queue.edit([](SceneDrawStates* states) { return states->setState("/World/Block_0/B_0", eSceneDrawStateBBox); });
    EXPECT_EQ(posted.count(), std::size_t(0));
    EXPECT_TRUE(_renderer.hasPendingStageLoads());
    EXPECT_TRUE(city.loadedBuildings().empty()) << "asking for a load opens nothing";

    (void)render();
    const SceneViewportRenderer::DrawFilterStats stats = _renderer.getDrawFilterStats();
    EXPECT_TRUE(stats.filterBound);
    EXPECT_GT(stats.posted, 0ULL);
    EXPECT_EQ(stats.absorbed, stats.posted) << "the frame took in every change";
    EXPECT_GT(stats.ruleCount, std::size_t(0));

    while (_renderer.hasPendingStageLoads()) {
        ASSERT_TRUE(_renderer.serviceStageLoads());
    }
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_1.usda", "b2_1.usda" }));
    EXPECT_EQ(_renderer.getStageEditCount(), edits) << "a draw state never edits the stage";
    EXPECT_GT(_renderer.getStageLoadEditCount(), loadEdits);
}

namespace {
// Texels of a kSize square texture, row 0 at the bottom, read through a framebuffer of its own.
std::vector<float>
readTexture(const PXR_NS::HgiTextureHandle& texture,
            bool isDepth)
{
    const int channels = isDepth ? 1 : 4;
    std::vector<float> texels((std::size_t)(kSize * kSize * channels), -1.f);
    GLint previous = 0;
    GLuint framebuffer = 0;

    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, isDepth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, (GLuint)texture->GetRawResource(), 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, kSize, kSize, isDepth ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, texels.data());
    } else {
        ADD_FAILURE() << "the " << (isDepth ? "depth" : "colour") << " texture cannot be read through a framebuffer";
    }
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)previous);
    glDeleteFramebuffers(1, &framebuffer);

    return texels;
}

// At pixel (x, y) from the top left, as the fixture's renders and picks count them.
float
texelAt(const std::vector<float>& texels,
        int channels,
        int channel,
        int x,
        int y)
{
    return texels[(std::size_t)((((kSize - 1 - y) * kSize) + x) * channels + channel)];
}

using EngineCheck = std::function<void(SelectionEngine& engine, const PXR_NS::UsdImagingGLRenderParams& params)>;

// Renders scene through a Storm SelectionEngine from the fixture's free camera, shaded and lit,
// then hands the engine to check while its GL work can still run.
void
withRenderedEngine(TestWatchdog& watchdog,
                   const ScenePayload& scene,
                   const EngineCheck& check)
{
    SceneStage stage;
    ASSERT_TRUE(stage.isValid());
    ASSERT_TRUE(stage.sync(scene));

    PXR_NS::UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = PXR_NS::TfToken(kRenderDelegateStormId);
    std::unique_ptr<SelectionEngine, EngineLifecycle::Deleter<SelectionEngine>> engine;
    {
        const EngineLifecycle::Section section;

        engine.reset(new SelectionEngine(parameters));
    }
    ASSERT_TRUE(engine->GetHgi() != nullptr);
    ASSERT_TRUE(engine->hasSelectionPass());
    {
        StormGLSection section;
        section.collectWith(engine->GetHgi());
        engine->SetRendererAov(PXR_NS::HdAovTokens->color);
        engine->SetEnablePresentation(false);
        engine->SetRenderBufferSize(PXR_NS::GfVec2i(kSize, kSize));
        engine->SetFraming(PXR_NS::CameraUtilFraming(PXR_NS::GfRect2i(PXR_NS::GfVec2i(0, 0), kSize, kSize)));
        PXR_NS::GfFrustum frustum;
        frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 10.));
        frustum.SetPerspective(45., 1., 0.1, 100.);
        engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());

        PXR_NS::UsdImagingGLRenderParams params;
        params.clearColor = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.drawMode = PXR_NS::UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.enableLighting = true;
        watchdog.setPhase("render");
        engine->Render(stage.getStage()->GetPseudoRoot(), params);
        check(*engine, params);

        section.collectWith(nullptr);
        engine.reset();
    }
}

// The largest difference between the pass's depth and the beauty's where the pass covers a pixel
// whole, and how many such pixels there are.
float
largestDepthDifference(SelectionEngine& engine,
                       int* covered)
{
    const std::vector<float> color = readTexture(engine.colorTexture(), false);
    const std::vector<float> pass = readTexture(engine.depthTexture(), true);
    const std::vector<float> beauty = readTexture(engine.GetAovTexture(PXR_NS::HdAovTokens->depth), true);
    float largest = 0.f;

    *covered = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            if (texelAt(color, 4, 3, x, y) < 1.f) {
                continue;
            }
            ++*covered;
            largest = std::max(largest, std::abs(texelAt(pass, 1, 0, x, y) - texelAt(beauty, 1, 0, x, y)));
        }
    }

    return largest;
}

// Well under the viewport's depth bias: the pass rasterises and resolves as the beauty does.
const float kDepthParity = 1e-6f;

} // namespace

// The selection pass draws the card alone, with its own material: the projected half covers its
// pixels by the plate's alpha, and neither the card's transparent half nor the backdrop behind it
// is drawn. A selection with nothing to draw runs no pass.
TEST_F(SceneViewportStorm, TheSelectionPassDrawsATranslucentCardByItsOwnAlpha)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;

    withRenderedEngine(_watchdog, scene, [](SelectionEngine& engine, const PXR_NS::UsdImagingGLRenderParams& params) {
        EXPECT_FALSE(engine.renderSelection(params)) << "nothing selected";
        engine.setSelection({ PXR_NS::SdfPath("/World/Projection") });
        EXPECT_FALSE(engine.renderSelection(params)) << "a material, which draws nothing";
        engine.setSelection({ PXR_NS::SdfPath("/World/Card") });
        ASSERT_TRUE(engine.renderSelection(params));
        const PXR_NS::HgiTextureHandle colorTexture = engine.colorTexture();
        const PXR_NS::HgiTextureHandle depthTexture = engine.depthTexture();
        ASSERT_TRUE(colorTexture && depthTexture);
        EXPECT_NE(colorTexture.Get(), engine.GetAovTexture(PXR_NS::HdAovTokens->color).Get());

        const std::vector<float> color = readTexture(colorTexture, false);
        const std::vector<float> depth = readTexture(depthTexture, true);
        EXPECT_NEAR(0.5f, texelAt(color, 4, 3, 97, 128), 0.02f) << "the projected half covers by the plate's alpha";
        EXPECT_LT(texelAt(depth, 1, 0, 97, 128), 1.f) << "the projected half writes its depth";
        EXPECT_EQ(0.f, texelAt(color, 4, 3, 159, 128)) << "the card's transparent half";
        EXPECT_EQ(0.f, texelAt(color, 4, 3, 97, 200)) << "the backdrop, not selected";
        EXPECT_EQ(1.f, texelAt(depth, 1, 0, 97, 200)) << "the backdrop, not selected";
        EXPECT_EQ(0.f, texelAt(color, 4, 3, 20, 128)) << "nothing drawn";
        EXPECT_EQ(1.f, texelAt(depth, 1, 0, 20, 128)) << "nothing drawn";
    });
}

// For an opaque prim facing the camera, the pass's depth is the beauty's. The translucent card in
// front of it writes no depth in the beauty, so the backdrop's shows through it there too.
TEST_F(SceneViewportStorm, TheSelectionPassDepthIsTheBeautysForAnOpaquePrim)
{
    if (_skip) {
        return;
    }
    std::string error;
    const ScenePayload scene = projectedCardScene(&error);
    ASSERT_TRUE(error.empty()) << error;

    withRenderedEngine(_watchdog, scene, [](SelectionEngine& engine, const PXR_NS::UsdImagingGLRenderParams& params) {
        engine.setSelection({ PXR_NS::SdfPath("/World/Backdrop") });
        ASSERT_TRUE(engine.renderSelection(params));
        int covered = 0;
        EXPECT_LE(largestDepthDifference(engine, &covered), kDepthParity);
        EXPECT_GT(covered, 20000) << "the backdrop covers pixels 44..212 on both axes";
    });
}

// Across a plane at 60 degrees, where a surface's depth differs between a pixel's centre and its
// samples by far more than the viewport's depth bias, the pass's depth is still the beauty's.
TEST_F(SceneViewportStorm, TheSelectionPassDepthIsTheBeautysForATiltedPrim)
{
    if (_skip) {
        return;
    }
    withRenderedEngine(_watchdog, tiltedPlaneScene(), [](SelectionEngine& engine, const PXR_NS::UsdImagingGLRenderParams& params) {
        engine.setSelection({ PXR_NS::SdfPath("/World/Plane") });
        ASSERT_TRUE(engine.renderSelection(params));
        int covered = 0;
        EXPECT_LE(largestDepthDifference(engine, &covered), kDepthParity);
        EXPECT_GT(covered, 5000) << "the plane covers about 8000 pixels";
    });
}

namespace {
// A card whose UsdPreviewSurface reads its diffuse colour from file through a UsdUVTexture, in the
// raw colour space and with no fallback authored, as the texture paint display material is made.
const char* const kLiveTextureCard = R"(#usda 1.0
def Mesh "Card" (
    prepend apiSchemas = ["MaterialBindingAPI"]
)
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
        interpolation = "vertex"
    )
    rel material:binding = </Looks/Paint>
}

def Scope "Looks"
{
    def Material "Paint"
    {
        token outputs:surface.connect = </Looks/Paint/Surface.outputs:surface>

        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </Looks/Paint/Texture.outputs:rgb>
            token outputs:surface
        }

        def Shader "Texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file
            token inputs:sourceColorSpace = "raw"
            float2 inputs:st.connect = </Looks/Paint/Reader.outputs:result>
            float3 outputs:rgb
        }

        def Shader "Reader"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
}
)";

const int kLiveTextureSide = 64;
} // namespace

// Live paint writes into the texture Storm samples by rebuilding its texture identifier from what
// the material network recorded; once a render has loaded a material's live texture, the lookup
// must find that very texture, during a stroke (stormLiveTextures) and for a rewrite of every
// held one (stormHeldLiveTextures).
TEST_F(SceneViewportStorm, LivePaintFindsTheTextureAStormMaterialHolds)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;
    const std::string uri = LiveTextureSource::makeUri("SceneViewportLivePaint", "rgba", 0x845ULL);
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(kLiveTextureSide, kLiveTextureSide);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < kLiveTextureSide; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < kLiveTextureSide; ++x) {
            row[4 * x + 0] = 1.f;
            row[4 * x + 1] = 0.f;
            row[4 * x + 2] = 0.f;
            row[4 * x + 3] = 1.f;
        }
    }
    LiveTextureStore::instance().insert(uri, buffer);

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(bool(layer));
    ASSERT_TRUE(layer->ImportFromString(kLiveTextureCard));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute file = stage->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/Paint/Texture.inputs:file"));
    ASSERT_TRUE(bool(file));
    ASSERT_TRUE(file.Set(PXR_NS::SdfAssetPath(uri)));

    EngineLifecycle::registerAllSceneIndices();
    PXR_NS::UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = PXR_NS::TfToken(kRenderDelegateStormId);
    std::unique_ptr<PXR_NS::UsdImagingGLEngine, EngineLifecycle::Deleter<PXR_NS::UsdImagingGLEngine>> engine;
    std::string instanceId;
    {
        const SceneDrawFilter::EngineScope scope;
        {
            const EngineLifecycle::Section section;

            engine.reset(new PXR_NS::UsdImagingGLEngine(parameters));
        }
        instanceId = scope.getInstanceId();
    }
    ASSERT_TRUE(engine != nullptr);
    ASSERT_TRUE(engine->GetHgi() != nullptr);
    ASSERT_FALSE(instanceId.empty());

    StormGLSection section;
    section.collectWith(engine->GetHgi());
    engine->SetRendererAov(PXR_NS::HdAovTokens->color);
    engine->SetEnablePresentation(false);
    engine->SetRenderBufferSize(PXR_NS::GfVec2i(kSize, kSize));
    engine->SetFraming(PXR_NS::CameraUtilFraming(PXR_NS::GfRect2i(PXR_NS::GfVec2i(0, 0), kSize, kSize)));
    PXR_NS::GfFrustum frustum;
    frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 5.));
    frustum.SetPerspective(45., 1., 0.1, 100.);
    engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
    PXR_NS::UsdImagingGLRenderParams params;
    params.clearColor = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 0.f);
    params.drawMode = PXR_NS::UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
    params.enableLighting = false;
    _watchdog.setPhase("render");
    engine->Render(stage->GetPseudoRoot(), params);

    EXPECT_FALSE(StormTextureBudget::getLiveTextureIdentifiers(instanceId, uri).empty()) << "no material recorded " << uri;

    const StormLiveTextureLookups before = getStormLiveTextureLookups();
    const std::vector<LiveGlTexture> stroke = stormLiveTextures(engine->GetHgi(), instanceId)(uri, -1, kLiveTextureSide, kLiveTextureSide);
    const StormLiveTextureLookups after = getStormLiveTextureLookups();
    EXPECT_EQ(1u, stroke.size());
    EXPECT_EQ(before.found + 1, after.found);
    EXPECT_EQ(before.unheld, after.unheld) << "a material recorded the texture but Storm holds none under its identifier";
    EXPECT_EQ(before.mismatched, after.mismatched);
    for (const LiveGlTexture& texture : stroke) {
        EXPECT_NE(0u, texture.id);
        EXPECT_EQ(kLiveTextureSide, texture.width);
        EXPECT_EQ(kLiveTextureSide, texture.height);
    }

    const std::vector<LiveGlTexture> held = stormHeldLiveTextures(engine->GetHgi(), instanceId);
    EXPECT_EQ(1u, held.size());
    if (!stroke.empty() && !held.empty()) {
        EXPECT_EQ(stroke.front().id, held.front().id);
    }

    section.collectWith(nullptr);
    engine.reset();
    LiveTextureStore::instance().clear();
}

namespace {
const char* const kBoundCube = R"(#usda 1.0
def Mesh "Cube" (
    prepend apiSchemas = ["MaterialBindingAPI"]
)
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    rel material:binding = </Looks/Plain>
}

def Scope "Looks"
{
    def Material "Plain"
    {
        token outputs:surface.connect = </Looks/Plain/Surface.outputs:surface>

        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            token outputs:surface
        }
    }
}
)";
} // namespace

// The texture streaming reads the bindings of the rows' prims before the frame's Render(). Read
// between a stage edit that removed a prim and Render(), the scene still holds the prim as the last
// composition made it, and its bindings read an expired UsdPrim; once applyStageEdits() has sent
// the edit, the prim is gone from the scene and reading the row throws nothing.
TEST_F(SceneViewportStorm, TheStageEditsReachHydraBeforeTheTextureStreamingReadsTheRows)
{
    if (_skip) {
        return;
    }
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(bool(layer));
    ASSERT_TRUE(layer->ImportFromString(kBoundCube));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(stage));

    EngineLifecycle::registerAllSceneIndices();
    PXR_NS::UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = PXR_NS::TfToken(kRenderDelegateStormId);
    std::unique_ptr<SelectionEngine, EngineLifecycle::Deleter<SelectionEngine>> engine;
    std::string instanceId;
    {
        const SceneDrawFilter::EngineScope scope;
        {
            const EngineLifecycle::Section section;

            engine.reset(new SelectionEngine(parameters));
        }
        instanceId = scope.getInstanceId();
    }
    ASSERT_TRUE(engine != nullptr);
    ASSERT_TRUE(engine->GetHgi() != nullptr);
    ASSERT_FALSE(instanceId.empty());

    StormGLSection section;
    section.collectWith(engine->GetHgi());
    engine->SetRendererAov(PXR_NS::HdAovTokens->color);
    engine->SetEnablePresentation(false);
    engine->SetRenderBufferSize(PXR_NS::GfVec2i(kSize, kSize));
    engine->SetFraming(PXR_NS::CameraUtilFraming(PXR_NS::GfRect2i(PXR_NS::GfVec2i(0, 0), kSize, kSize)));
    PXR_NS::GfFrustum frustum;
    frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 5.));
    frustum.SetPerspective(45., 1., 0.1, 100.);
    engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
    PXR_NS::UsdImagingGLRenderParams params;
    params.clearColor = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 0.f);
    params.drawMode = PXR_NS::UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
    params.enableLighting = false;
    _watchdog.setPhase("render");
    engine->Render(stage->GetPseudoRoot(), params);

    ASSERT_TRUE(stage->RemovePrim(PXR_NS::SdfPath("/Cube")));
    StormTextureBudget::StreamPace pace;
    pace.rows = std::make_shared<const std::vector<std::string>>(1, std::string("/Cube"));
    pace.reached = 1;
    EXPECT_THROW(StormTextureBudget::streamTextures(instanceId, pace), std::exception);

    engine->applyStageEdits(params);
    EXPECT_NO_THROW(StormTextureBudget::streamTextures(instanceId, pace));
    _watchdog.setPhase("render after the edit");
    EXPECT_NO_THROW(engine->Render(stage->GetPseudoRoot(), params));

    section.collectWith(nullptr);
    engine.reset();
}

namespace {

// An editor that forwards to a GeoDisplay and logs, in order, the scene index's phases and where
// its own sync steps begin and end. It takes over the index's timing callback, so the renderer's
// draw-timing spans miss the index phases while it is the editor.
class LoggingGeoDisplay
    : public SceneStageEditor {
public:
    ScenePayload stagedPayload(const ScenePayload& payload,
                               std::string* error) override
    {
        return _display.stagedPayload(payload, error);
    }

    void prepareEdits() override
    {
        note("prepareEdits begin");
        _preparing = true;
        _display.prepareEdits();
        _preparing = false;
        note("prepareEdits end");
    }

    bool editStage(SceneStage& stage,
                   bool* renderChanged) override
    {
        note("editStage begin");
        const bool edited = _display.editStage(stage, renderChanged);
        note("editStage end");

        return edited;
    }

    void prepareSharedEdits(const SceneStage& stage) override
    {
        _display.prepareSharedEdits(stage);
    }

    bool hasPendingEdits() const override
    {
        return _display.hasPendingEdits();
    }

    bool showsGuidePurpose() const override
    {
        return _display.showsGuidePurpose();
    }

    void setGeometrySceneIndex(GeoSceneIndex* sceneIndex) override
    {
        if (_index) {
            _index->setTimingCallback({});
        }
        _index = sceneIndex;
        if (_index) {
            _index->setTimingCallback([this](const char* phase, double /*ms*/) {
                note(phase);
                if (_preparing && (std::strcmp(phase, "geoSnapshot") == 0)) {
                    holdAtGate();
                }
            });
        }
        _display.setGeometrySceneIndex(sceneIndex);
    }

    std::shared_ptr<const SceneOverlayLines> overlayLines() const override
    {
        return _display.overlayLines();
    }

    std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> servedVolumes() const override
    {
        return _display.servedVolumes();
    }

    std::vector<std::string> take()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        std::vector<std::string> taken;
        taken.swap(_log);

        return taken;
    }

    GeoSceneIndex* index() const
    {
        return _index;
    }

    // The next preparation stops once the index has built its snapshot, inside prepare(), until
    // openGate(); bounded, so that a preparation holding the stage lock fails the test, not hangs it.
    void armGate()
    {
        std::lock_guard<std::mutex> lock(_gateMutex);
        _gateArmed = true;
        _gateReached = false;
        _gateOpen = false;
    }

    bool waitForGate(std::chrono::seconds limit)
    {
        std::unique_lock<std::mutex> lock(_gateMutex);

        return _gateChanged.wait_for(lock, limit, [this] { return _gateReached; });
    }

    void openGate()
    {
        {
            std::lock_guard<std::mutex> lock(_gateMutex);
            _gateOpen = true;
        }
        _gateChanged.notify_all();
    }

private:
    void note(const std::string& entry)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _log.push_back(entry);
    }

    void holdAtGate()
    {
        std::unique_lock<std::mutex> lock(_gateMutex);
        if (!_gateArmed) {
            return;
        }
        _gateArmed = false;
        _gateReached = true;
        _gateChanged.notify_all();
        _gateChanged.wait_for(lock, std::chrono::seconds(30), [this] { return _gateOpen; });
    }

    GeoDisplay _display;
    GeoSceneIndex* _index = nullptr;
    std::atomic<bool> _preparing { false };
    std::mutex _mutex;
    std::vector<std::string> _log;
    std::mutex _gateMutex;
    std::condition_variable _gateChanged;
    bool _gateArmed = false;
    bool _gateReached = false;
    bool _gateOpen = false;
};

} // namespace

// A sync of moved geometry works out the new snapshot and its diff before it takes the stage lock:
// the edit made under the lock only commits, and the main thread paints while the index prepares,
// both when it would skip a busy viewer and when it would wait for the lock.
TEST_F(SceneViewportStorm, AGeometrySyncPreparesOutsideTheStageLock)
{
    if (_skip) {
        return;
    }
    std::string error;
    ASSERT_TRUE(GeoLayers::registerPlugin(&error)) << error;
    const std::shared_ptr<LoggingGeoDisplay> editor = std::make_shared<LoggingGeoDisplay>();
    _renderer.setStageEditor(editor);
    ASSERT_TRUE(editor->index() != nullptr) << "Storm serves geometry from its scene index";
    const std::shared_ptr<GeoViewerLayer> layer = std::make_shared<GeoViewerLayer>("scene-viewport-sync-test");
    layer->serve(GeoSceneIndexFixtures::makeQuadGrid(448, 0.));
    ASSERT_TRUE(syncScene(ScenePayload().withGeometry(layer), &error)) << error;
    (void)render();
    const GeoDetailConstPtr moved = GeoSceneIndexFixtures::makeQuadGrid(448, 1.);
    layer->serve(moved);
    (void)editor->take();

    editor->armGate();
    bool syncedOk = false;
    std::string syncError;
    _watchdog.setPhase("threaded geometry sync");
    std::thread syncing([&]() {
        syncedOk = _renderer.syncScene(ScenePayload().withGeometry(layer), &syncError);
    });
    const bool reached = editor->waitForGate(std::chrono::seconds(60));
    SceneViewportRenderer::RenderStatusEnum paint = SceneViewportRenderer::eRenderStatusBusy;
    double waitedBeforeMs = 0., waitedAfterMs = 0.;
    if (reached) {
        paint = _renderer.renderIfIdle(_fbo->handle(), kSize, kSize);
        waitedBeforeMs = _renderer.getMainThreadWaitMs();
        // Takes the stage lock as the main thread does, recording any wait for it.
        (void)_renderer.render(_fbo->handle(), kSize, kSize);
        waitedAfterMs = _renderer.getMainThreadWaitMs();
    }
    editor->openGate();
    syncing.join();
    EXPECT_TRUE(syncedOk) << syncError;
    EXPECT_TRUE(reached) << "the sync never reached the index's snapshot build while preparing";
    EXPECT_NE(paint, SceneViewportRenderer::eRenderStatusBusy) << "a paint while the index prepared found the viewer busy";
    EXPECT_EQ(waitedAfterMs, waitedBeforeMs) << "the main thread waited for the stage lock while the index prepared";

    const std::vector<std::string> log = editor->take();
    const auto at = [&log](const std::string& entry) {
        return std::find(log.begin(), log.end(), entry) - log.begin();
    };
    const std::ptrdiff_t prepareBegin = at("prepareEdits begin"), prepareEnd = at("prepareEdits end");
    const std::ptrdiff_t editBegin = at("editStage begin"), editEnd = at("editStage end");
    ASSERT_LT(editEnd, std::ptrdiff_t(log.size()));
    ASSERT_LT(prepareEnd, editBegin);
    for (const char* phase : { "geoSnapshot", "geoCompare" }) {
        EXPECT_GT(at(phase), prepareBegin) << phase;
        EXPECT_LT(at(phase), prepareEnd) << phase << " was not worked out before the stage lock";
    }
    for (const char* phase : { "geoSend", "geoCommit" }) {
        EXPECT_GT(at(phase), editBegin) << phase;
        EXPECT_LT(at(phase), editEnd) << phase;
    }
    for (std::ptrdiff_t i = editBegin + 1; i < editEnd; ++i) {
        const std::string& entry = log[std::size_t(i)];
        EXPECT_TRUE((entry == "geoSend") || (entry == "geoCommit")) << entry << " ran under the stage lock";
    }
    EXPECT_EQ(editor->index()->staleCommitCount(), 0u);
    const std::shared_ptr<const GeoUsdConvert> served = editor->index()->convert();
    EXPECT_TRUE(served && (served->detail() == moved));

    _renderer.setStageEditor(nullptr);
}

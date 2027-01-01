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
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QDir>
#include <QString>
#include <QTemporaryDir>

#ifdef emit
#define NATRON_USDRENDERMOONRAYMTLX_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#ifdef NATRON_USDRENDERMOONRAYMTLX_TEST_RESTORE_EMIT
#undef NATRON_USDRENDERMOONRAYMTLX_TEST_RESTORE_EMIT
#define emit
#endif

#include "BaseTest.h"
#include "CyclesTestUtils.h"

#include "Engine/AppManager.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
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

namespace {
const int kSize = 64;
const int kCentre = kSize / 2;
const char* const kCamera = "/World/Cam";
const char* const kGoldenNoiseSurface = "MoonRayMtlxNoiseIntoStandardSurface";

// A sphere under a white dome, its material read from material.mtlx next to the stage.
const char* const kStage = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
                           "def Xform \"World\"\n{\n"
                           "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 36\n"
                           "        float verticalAperture = 36\n        float2 clippingRange = (0.1, 100)\n"
                           "        double3 xformOp:translate = (0, 0, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def DomeLight \"Fill\"\n    {\n        float inputs:intensity = 1\n    }\n"
                           "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                           "        double radius = 1.5\n        rel material:binding = </MaterialX/Materials/Mat>\n    }\n}\n\n"
                           "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";

// Object-space position into a 3D noise of 0.5 +/- 0.5, tinted by (1, 0.5, 0.25), as a diffuse
// standard_surface's base colour. The noise is a float so that every channel carries the same noise
// and the tint's ratios hold per pixel: a color3 noise draws each channel from its own noise.
const char* const kNoiseSurface = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
                                  "  <noise3d name=\"Noise\" type=\"float\">\n"
                                  "    <input name=\"amplitude\" type=\"float\" value=\"0.5\" />\n"
                                  "    <input name=\"pivot\" type=\"float\" value=\"0.5\" />\n"
                                  "  </noise3d>\n"
                                  "  <multiply name=\"Tint\" type=\"color3\">\n"
                                  "    <input name=\"in1\" type=\"color3\" value=\"1, 0.5, 0.25\" />\n"
                                  "    <input name=\"in2\" type=\"float\" nodename=\"Noise\" />\n"
                                  "  </multiply>\n"
                                  "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n"
                                  "    <input name=\"base\" type=\"float\" value=\"1\" />\n"
                                  "    <input name=\"base_color\" type=\"color3\" nodename=\"Tint\" />\n"
                                  "    <input name=\"specular\" type=\"float\" value=\"0\" />\n"
                                  "    <input name=\"specular_roughness\" type=\"float\" value=\"1\" />\n"
                                  "  </standard_surface>\n"
                                  "  <surfacematerial name=\"Mat\" type=\"material\">\n"
                                  "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
                                  "  </surfacematerial>\n</materialx>\n";

// A pbrlib closure wired by hand into a surface constructor.
const char* const kClosureSurface = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
                                    "  <dielectric_bsdf name=\"Glass\" type=\"BSDF\">\n"
                                    "    <input name=\"tint\" type=\"color3\" value=\"0.2, 0.6, 0.9\" />\n"
                                    "    <input name=\"roughness\" type=\"vector2\" value=\"0.1, 0.1\" />\n"
                                    "  </dielectric_bsdf>\n"
                                    "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
                                    "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Glass\" />\n"
                                    "  </surface>\n"
                                    "  <surfacematerial name=\"Mat\" type=\"material\">\n"
                                    "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
                                    "  </surfacematerial>\n</materialx>\n";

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

// Whether the node holds a warning or error; an info message only notes an approximated input.
bool
hasWarning(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return node->hasPersistentMessage() && type != eMessageTypeInfo;
}

bool
touch(const QString& path)
{
    std::ofstream out(path.toStdString().c_str());

    return bool(out);
}

const MtlxNode*
onlyNode(const MtlxNetwork& network)
{
    return network.nodes.size() == 1u ? &network.nodes.begin()->second : nullptr;
}
} // anon namespace

class USDRenderMoonRayMtlxTest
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

    static bool write(const QString& path,
                      const std::string& text)
    {
        std::ofstream out(path.toStdString().c_str());
        out << text;

        return bool(out);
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

    // Renders the sphere of a stage whose material is document with MoonRay, on a fresh engine; the
    // render node is kept in *render for its messages. False after a gtest failure.
    bool renderMaterial(const std::string& document,
                        RenderedPlane* rgba,
                        NodePtr* render)
    {
        HydraRender::releaseAllCpuEngines();
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        // A path of its own per render: the layer registry hands back a layer still open under the
        // same path with its old contents.
        const QString materialName = QString::fromUtf8("material") + QString::number(_files) + QString::fromUtf8(".mtlx");
        const QString stage = QDir(_dir.path()).filePath(QString::fromUtf8("stage") + QString::number(_files) + QString::fromUtf8(".usda"));
        const QString mtlx = QDir(_dir.path()).filePath(materialName);
        ++_files;
        std::string stageText = _stageText;
        const std::string placeholder = "material.mtlx";
        stageText.replace(stageText.find(placeholder), placeholder.size(), materialName.toStdString());
        if (!write(stage, stageText) || !write(mtlx, document)) {
            ADD_FAILURE() << "cannot write the stage under " << _dir.path().toStdString();

            return false;
        }

        return renderStageFile(stage, kSize, rgba, render);
    }

    // Renders the stage file through kCamera at size x size pixels with the renderer, MoonRay
    // unless given; *seconds, when given, gets the wall time of the render call alone. False after
    // a gtest failure.
    bool renderStageFile(const QString& stage,
                         int size,
                         RenderedPlane* rgba,
                         NodePtr* render,
                         double* seconds = nullptr,
                         const char* rendererId = kMoonRayRendererId)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        *render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !*render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>((*render)->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !renderer) {
            ADD_FAILURE() << "USDRead or USDRender lacks a knob";

            return false;
        }
        file->setValue(stage.toStdString());
        if (!selectRenderer(renderer, rendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << rendererId;

            return false;
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, *render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, size, size)) {
            return false;
        }

        std::vector<RenderedPlane> planes;
        std::string error;
        TestWatchdog::setPhase("render");
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const bool ok = renderNodePlanesDirect(*render, 1., ViewIdx(0), 0, RectI(0, 0, size, size),
                                               std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error);
        if (seconds) {
            *seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }
        TestWatchdog::setPhase("test body");
        if (!ok) {
            ADD_FAILURE() << error;

            return false;
        }
        if ((planes.size() != 1u) || (planes[0].pixels.size() != (std::size_t)size * size * 4)) {
            ADD_FAILURE() << "no RGBA plane of the format's size";

            return false;
        }
        *rgba = planes[0];

        return true;
    }

    TestWatchdog _watchdog;
    QTemporaryDir _dir;
    int _files = 0;
    std::string _stageText = kStage;
};

TEST_F(USDRenderMoonRayMtlxTest, BackendIsRegisteredForMoonRay)
{
    const std::vector<std::string> renderers = MtlxSceneIndex::registeredRenderers();
    EXPECT_TRUE(std::find(renderers.begin(), renderers.end(), std::string(kMtlxMoonRayRenderer)) != renderers.end());
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxMoonRayRenderer);
    ASSERT_TRUE(backend != nullptr);
    EXPECT_EQ(std::string("moonray"), backend->context());
    EXPECT_EQ(std::string("surface"), backend->terminal(MtlxTerminal::Surface));
    EXPECT_TRUE(backend->mapsDirectly("ND_standard_surface_surfaceshader"));
    EXPECT_TRUE(backend->rejectsCategory("blur"));

    // The shaders whose inputs, values or outputs differ from MaterialX's go through an expansion that
    // keeps the shader and adapts around it: whole categories, single classes, and every class with a
    // matrix44 input. inside and outside each run the other's shader.
    const std::set<std::string> adaptedCategories = { "atan2", "switch", "worleynoise2d", "worleynoise3d", "unifiednoise2d", "unifiednoise3d", "rotate2d", "rotate3d", "place2d", "cloverleaf", "ramptb", "splittb", "ramp4", "normalmap" };
    const std::set<std::string> adaptedClasses = { "ND_texcoord_vector2", "ND_hsvadjust_color4", "ND_mix_vector2_vector2", "ND_adobergb_to_lin_rec709_color3",
                                                   "ND_lin_adobergb_to_lin_rec709_color3", "ND_lin_displayp3_to_lin_rec709_color3", "ND_srgb_displayp3_to_lin_rec709_color3", "ND_transformmatrix_vector2M3",
                                                   "ND_artistic_ior" };
    // The closure shaders that bind their normal maps and note the inputs MoonRay approximates. They
    // keep their own shader, so their inputs are flagged approximate, never dropped or bound as files.
    const std::set<std::string> closureClasses = { "ND_oren_nayar_diffuse_bsdf", "ND_burley_diffuse_bsdf", "ND_translucent_bsdf", "ND_dielectric_bsdf", "ND_conductor_bsdf",
                                                   "ND_generalized_schlick_bsdf", "ND_sheen_bsdf", "ND_subsurface_bsdf", "ND_layer_bsdf" };
    for (const std::string& shaderClass : mtlxMoonRayInstalledShaderClasses()) {
        const MtlxNodeMapping* mapping = backend->mapping(shaderClass);
        ASSERT_TRUE(mapping != nullptr) << shaderClass;
        if (shaderClass == "ND_surface") {
            // The root is built from the surface constructor's table, not passed through.
            EXPECT_TRUE(backend->mapsDirectly(shaderClass));
            EXPECT_TRUE(bool(mapping->expand));
            continue;
        }
        EXPECT_TRUE(backend->isAtomic(shaderClass)) << shaderClass;
        const bool closure = closureClasses.count(shaderClass) != 0;
        const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(shaderClass);
        const std::string category = nodeDef ? nodeDef->getNodeString() : std::string();
        bool adapted = closure || adaptedCategories.count(category) != 0 || adaptedClasses.count(shaderClass) != 0;
        for (const MaterialX::InputPtr& input : nodeDef ? nodeDef->getActiveInputs() : std::vector<MaterialX::InputPtr>()) {
            adapted = adapted || input->getType() == "matrix44";
        }
        std::string target = shaderClass;
        if (shaderClass == "ND_heighttonormal_vector3") {
            // No MoonRay shader exists for it: the expansion builds it from shifted UV copies of the height.
            adapted = true;
            target.clear();
        } else if (category == "normalmap") {
            target = "ND_normalmap_vector2";
        } else if (category == "inside" || category == "outside") {
            target = "ND_" + std::string(category == "inside" ? "outside" : "inside") + shaderClass.substr(3 + category.size());
        }
        EXPECT_EQ(target, mapping->target);
        for (const auto& input : mapping->inputs) {
            if (closure) {
                EXPECT_TRUE(input.second.approximate && !input.second.assetAsString && !input.second.drop) << shaderClass << " input " << input.first;
                continue;
            }
            const MaterialX::InputPtr declared = nodeDef ? nodeDef->getActiveInput(input.first) : MaterialX::InputPtr();
            EXPECT_TRUE(declared != nullptr && declared->getType() == "filename" && input.second.assetAsString) << shaderClass << " input " << input.first;
        }
        EXPECT_EQ(adapted, bool(mapping->expand)) << shaderClass;
    }
    if (!moonRayOrSkip()) {
        return;
    }
    for (const char* shaderClass : { "ND_noise3d_color3", "ND_multiply_color3", "ND_position_vector3", "ND_image_color3" }) {
        EXPECT_TRUE(backend->isAtomic(shaderClass)) << shaderClass << " is not in the installed rdl2dso";
    }
}

// Only ND_*.so files count, a missing directory is skipped, and a rejected category or an unusable
// class stays out of the atomic set even when MoonRay ships a DSO for it.
TEST_F(USDRenderMoonRayMtlxTest, ShaderClassesComeFromTheDsoDirectories)
{
    QTemporaryDir first;
    QTemporaryDir second;
    ASSERT_TRUE(first.isValid() && second.isValid());
    for (const char* name : { "ND_add_float.so", "ND_add_float.so.proxy", "DwaBaseMaterial.so", "ND_blur_float.so", "ND_remap_color4.so", "ND_mix_bsdf.so", "ND_surface.so", "ND_mix_surfaceshader.so", "ND_artistic_ior.so", "readme.txt" }) {
        ASSERT_TRUE(touch(QDir(first.path()).filePath(QString::fromUtf8(name))));
    }
    ASSERT_TRUE(touch(QDir(second.path()).filePath(QString::fromUtf8("ND_noise3d_color3.so"))));
    ASSERT_TRUE(touch(QDir(second.path()).filePath(QString::fromUtf8("ND_add_float.so"))));
    const std::string path = first.path().toStdString() + ":" + first.path().toStdString() + "/missing::" + second.path().toStdString();

    const std::set<std::string> classes = mtlxMoonRayShaderClasses(path);
    EXPECT_EQ((std::set<std::string> { "ND_add_float", "ND_artistic_ior", "ND_mix_bsdf", "ND_mix_surfaceshader", "ND_noise3d_color3", "ND_surface" }), classes);
    EXPECT_TRUE(mtlxMoonRayShaderClasses(std::string()).empty());

    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(classes);
    EXPECT_TRUE(backend->isAtomic("ND_add_float"));
    EXPECT_TRUE(backend->isAtomic("ND_noise3d_color3"));
    EXPECT_FALSE(backend->isAtomic("ND_multiply_color3"));
    EXPECT_FALSE(backend->isAtomic("ND_blur_float"));
    EXPECT_FALSE(backend->isAtomic("ND_remap_color4"));
    EXPECT_TRUE(backend->isAtomic("ND_mix_bsdf"));
    EXPECT_TRUE(backend->isAtomic("ND_artistic_ior"));
}

TEST_F(USDRenderMoonRayMtlxTest, FallbackIsAFlatMagentaDwaBaseMaterial)
{
    const MtlxNetwork fallback = mtlxMoonRayBackend(std::set<std::string>())->fallbackFor(std::set<MtlxTerminal>());
    const MtlxNode* node = onlyNode(fallback);
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string(kMtlxMoonRayMaterial), node->nodeDef);
    ASSERT_EQ(1u, fallback.terminals.count("surface"));
    EXPECT_EQ(fallback.nodes.begin()->first, fallback.terminals.at("surface").node);

    const auto emission = node->parameters.find("emission");
    ASSERT_TRUE(emission != node->parameters.end());
    ASSERT_TRUE(emission->second.value.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_EQ(MtlxBackend::fallbackColour(), emission->second.value.UncheckedGet<PXR_NS::GfVec3f>());
    for (const char* lobe : { "show_diffuse", "show_specular" }) {
        const auto shown = node->parameters.find(lobe);
        ASSERT_TRUE(shown != node->parameters.end()) << lobe;
        EXPECT_EQ(PXR_NS::VtValue(false), shown->second.value) << lobe;
    }
}

// hdMoonray hands mcrt a volume prim's volume shader, so a volume material that fails must keep one.
TEST_F(USDRenderMoonRayMtlxTest, FallbackForAVolumeMaterialKeepsAVolumeShader)
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(std::set<std::string>());
    const MtlxNetwork fallback = backend->fallbackFor(std::set<MtlxTerminal> { MtlxTerminal::Volume });
    ASSERT_EQ(2u, fallback.nodes.size());
    ASSERT_EQ(1u, fallback.terminals.count("surface"));
    ASSERT_EQ(1u, fallback.terminals.count("volume"));
    const auto volume = fallback.nodes.find(fallback.terminals.at("volume").node);
    ASSERT_TRUE(volume != fallback.nodes.end());
    EXPECT_EQ(std::string("BaseVolume"), volume->second.nodeDef);
    const auto emission = volume->second.parameters.find("emission_color");
    ASSERT_TRUE(emission != volume->second.parameters.end());
    EXPECT_EQ(PXR_NS::VtValue(MtlxBackend::fallbackColour()), emission->second.value);

    const MtlxNetwork displaced = backend->fallbackFor(std::set<MtlxTerminal> { MtlxTerminal::Surface, MtlxTerminal::Displacement });
    EXPECT_EQ(0u, displaced.terminals.count("volume"));
    EXPECT_EQ(1u, displaced.nodes.size());
}

// A noise is neither black, which an unbound multiply gives, nor flat, which a default base colour
// gives, and keeps the multiply's tint whatever its value.
TEST_F(USDRenderMoonRayMtlxTest, GoldenNoiseIntoMultiplyIntoStandardSurface)
{
    if (!moonRayOrSkip()) {
        return;
    }
    RenderedPlane rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(kNoiseSurface, &rgba, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render);

    const int inside = 10;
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

    ProjectionTestUtils::matchGoldenCrop(rgba, RectI(0, 0, kSize, kSize), kGoldenNoiseSurface);
}

// The closure translates onto MoonRay's closure shaders: the sphere is not the flat magenta
// fallback and the render raises no warning. Its dielectric tint reaches transmitted light alone,
// which is only noted.
TEST_F(USDRenderMoonRayMtlxTest, ClosureNetworkRendersWithoutTheMagentaFallback)
{
    if (!moonRayOrSkip()) {
        return;
    }
    RenderedPlane rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(kClosureSurface, &rgba, &render));

    const std::size_t centre = pixel(kCentre, kCentre) * 4;
    const float red = rgba.pixels[centre];
    const float green = rgba.pixels[centre + 1];
    const float blue = rgba.pixels[centre + 2];
    const bool magenta = red > 0.5f && std::abs(red - blue) < 0.1f * red && green < 0.1f * red;
    EXPECT_FALSE(magenta);

    EXPECT_FALSE(hasWarning(render)) << messageOf(render);
    const std::string message = messageOf(render);
    EXPECT_EQ(std::string::npos, message.find("cannot translate")) << message;
}

namespace {
std::string
materialDocument(const std::string& category,
                 const std::string& inputs)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n  <" + category
        + " name=\"Surface\" type=\"surfaceshader\">\n" + inputs + "  </" + category + ">\n"
        + "  <surfacematerial name=\"Mat\" type=\"material\">\n"
        + "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
        + "  </surfacematerial>\n</materialx>\n";
}

// A lama lobe, of closureType BSDF or EDF, under a surface constructor.
std::string
lamaDocument(const std::string& category,
             const std::string& closureType,
             const std::string& inputs)
{
    const std::string input = closureType == "EDF" ? "edf" : "bsdf";
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n  <" + category
        + " name=\"Lobe\" type=\"" + closureType + "\">\n" + inputs + "  </" + category + ">\n"
        + "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
        + "    <input name=\"" + input + "\" type=\"" + closureType + "\" nodename=\"Lobe\" />\n"
        + "  </surface>\n"
        + "  <surfacematerial name=\"Mat\" type=\"material\">\n"
        + "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
        + "  </surfacematerial>\n</materialx>\n";
}

std::string
input(const char* name,
      const char* type,
      const char* value)
{
    return std::string("    <input name=\"") + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

std::string
number(const char* name,
       const char* value)
{
    return input(name, "float", value);
}

std::string
rgb(const char* name,
    const char* value)
{
    return input(name, "color3", value);
}

std::string
integer(const char* name,
        const char* value)
{
    return input(name, "integer", value);
}

struct SurfaceCase {
    const char* golden;
    std::string document;
};

// Each surface at its defaults, then one setting per lobe it maps.
std::vector<SurfaceCase>
surfaceCases()
{
    const std::string red = "1, 0.05, 0.05";
    return {
        { "MoonRayMtlxStandardDefaults", materialDocument("standard_surface", std::string()) },
        { "MoonRayMtlxStandardRedBase", materialDocument("standard_surface", rgb("base_color", red.c_str())) },
        { "MoonRayMtlxStandardMetal", materialDocument("standard_surface", number("metalness", "1") + rgb("base_color", "0.9, 0.6, 0.2") + number("specular_roughness", "0.3")) },
        { "MoonRayMtlxStandardGlass", materialDocument("standard_surface", number("transmission", "1") + rgb("transmission_color", red.c_str()) + number("specular_roughness", "0.05")) },
        { "MoonRayMtlxStandardSubsurface", materialDocument("standard_surface", number("subsurface", "1") + rgb("subsurface_color", red.c_str()) + number("subsurface_scale", "0.2")) },
        { "MoonRayMtlxStandardSheen", materialDocument("standard_surface", number("sheen", "1") + rgb("sheen_color", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxStandardCoat", materialDocument("standard_surface", number("coat", "1") + rgb("coat_color", red.c_str()) + number("coat_roughness", "0.05")) },
        { "MoonRayMtlxStandardEmission", materialDocument("standard_surface", number("emission", "1") + rgb("emission_color", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxStandardOpacity", materialDocument("standard_surface", rgb("opacity", "0.3, 0.3, 0.3")) },

        { "MoonRayMtlxOpenPbrDefaults", materialDocument("open_pbr_surface", std::string()) },
        { "MoonRayMtlxOpenPbrRedBase", materialDocument("open_pbr_surface", rgb("base_color", red.c_str())) },
        { "MoonRayMtlxOpenPbrMetal", materialDocument("open_pbr_surface", number("base_metalness", "1") + rgb("base_color", "0.9, 0.6, 0.2") + number("specular_roughness", "0.3")) },
        { "MoonRayMtlxOpenPbrGlass", materialDocument("open_pbr_surface", number("transmission_weight", "1") + rgb("transmission_color", red.c_str()) + number("specular_roughness", "0.05")) },
        { "MoonRayMtlxOpenPbrSubsurface", materialDocument("open_pbr_surface", number("subsurface_weight", "1") + rgb("subsurface_color", red.c_str()) + number("subsurface_radius", "0.2")) },
        { "MoonRayMtlxOpenPbrFuzz", materialDocument("open_pbr_surface", number("fuzz_weight", "1") + rgb("fuzz_color", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxOpenPbrCoat", materialDocument("open_pbr_surface", number("coat_weight", "1") + rgb("coat_color", red.c_str()) + number("coat_roughness", "0.05")) },
        { "MoonRayMtlxOpenPbrEmission", materialDocument("open_pbr_surface", number("emission_luminance", "1") + rgb("emission_color", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxOpenPbrOpacity", materialDocument("open_pbr_surface", number("geometry_opacity", "0.3")) },

        { "MoonRayMtlxPreviewDefaults", materialDocument("UsdPreviewSurface", std::string()) },
        { "MoonRayMtlxPreviewRedDiffuse", materialDocument("UsdPreviewSurface", rgb("diffuseColor", red.c_str())) },
        { "MoonRayMtlxPreviewMetal", materialDocument("UsdPreviewSurface", number("metallic", "1") + rgb("diffuseColor", "0.9, 0.6, 0.2") + number("roughness", "0.3")) },
        { "MoonRayMtlxPreviewSpecularWorkflow", materialDocument("UsdPreviewSurface", integer("useSpecularWorkflow", "1") + rgb("specularColor", "0.2, 0.2, 0.2") + number("roughness", "0.2")) },
        { "MoonRayMtlxPreviewClearcoat", materialDocument("UsdPreviewSurface", number("clearcoat", "1") + number("clearcoatRoughness", "0.05")) },
        { "MoonRayMtlxPreviewEmission", materialDocument("UsdPreviewSurface", rgb("emissiveColor", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxPreviewOpacity", materialDocument("UsdPreviewSurface", number("opacity", "0.3")) },

        { "MoonRayMtlxGltfDefaults", materialDocument("gltf_pbr", std::string()) },
        { "MoonRayMtlxGltfRedBase", materialDocument("gltf_pbr", rgb("base_color", red.c_str()) + number("metallic", "0")) },
        { "MoonRayMtlxGltfMetal", materialDocument("gltf_pbr", rgb("base_color", "0.9, 0.6, 0.2") + number("roughness", "0.3")) },
        { "MoonRayMtlxGltfGlass", materialDocument("gltf_pbr", number("transmission", "1") + rgb("base_color", red.c_str()) + number("metallic", "0") + number("roughness", "0.05")) },
        { "MoonRayMtlxGltfSheen", materialDocument("gltf_pbr", rgb("sheen_color", "0.1, 0.9, 0.1") + number("metallic", "0")) },
        { "MoonRayMtlxGltfClearcoat", materialDocument("gltf_pbr", number("clearcoat", "1") + number("metallic", "0")) },
        { "MoonRayMtlxGltfEmission", materialDocument("gltf_pbr", rgb("emissive", "0.1, 0.9, 0.1") + number("metallic", "0")) },
        { "MoonRayMtlxGltfBlend", materialDocument("gltf_pbr", number("alpha", "0.3") + integer("alpha_mode", "2")) },

        { "MoonRayMtlxDisneyDefaults", materialDocument("disney_principled", std::string()) },
        { "MoonRayMtlxDisneyRedBase", materialDocument("disney_principled", rgb("baseColor", red.c_str())) },
        { "MoonRayMtlxDisneyMetal", materialDocument("disney_principled", number("metallic", "1") + rgb("baseColor", "0.9, 0.6, 0.2") + number("roughness", "0.3")) },
        { "MoonRayMtlxDisneyGlass", materialDocument("disney_principled", number("specTrans", "1") + rgb("baseColor", red.c_str()) + number("roughness", "0.05")) },
        { "MoonRayMtlxDisneySheen", materialDocument("disney_principled", number("sheen", "1") + number("sheenTint", "1") + rgb("baseColor", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxDisneyClearcoat", materialDocument("disney_principled", number("clearcoat", "1") + number("clearcoatGloss", "0.95")) },
        { "MoonRayMtlxDisneySubsurface", materialDocument("disney_principled", number("subsurface", "0.2") + rgb("baseColor", red.c_str())) },

        { "MoonRayMtlxLamaDiffuse", lamaDocument("LamaDiffuse", "BSDF", rgb("color", red.c_str())) },
        { "MoonRayMtlxLamaConductor", lamaDocument("LamaConductor", "BSDF", rgb("reflectivity", "0.9, 0.6, 0.2") + number("roughness", "0.3")) },
        { "MoonRayMtlxLamaConductorScientific", lamaDocument("LamaConductor", "BSDF", integer("fresnelMode", "1") + number("roughness", "0.3")) },
        { "MoonRayMtlxLamaDielectric", lamaDocument("LamaDielectric", "BSDF", rgb("transmissionTint", red.c_str()) + number("roughness", "0.05")) },
        { "MoonRayMtlxLamaSss", lamaDocument("LamaSSS", "BSDF", rgb("color", red.c_str()) + rgb("sssRadius", "1, 0.5, 0.25") + number("sssScale", "50")) },
        { "MoonRayMtlxLamaTranslucent", lamaDocument("LamaTranslucent", "BSDF", rgb("color", red.c_str())) },
        { "MoonRayMtlxLamaSheen", lamaDocument("LamaSheen", "BSDF", rgb("color", "0.1, 0.9, 0.1")) },
        { "MoonRayMtlxLamaEmission", lamaDocument("LamaEmission", "EDF", rgb("color", "0.1, 0.9, 0.1")) },
    };
}

PXR_NS::HdMaterialNode2
hydraNode(const char* nodeDef)
{
    PXR_NS::HdMaterialNode2 node;
    node.nodeTypeId = PXR_NS::TfToken(nodeDef);
    return node;
}

void
connect(PXR_NS::HdMaterialNetwork2* network,
        const char* node,
        const char* input,
        const char* upstream)
{
    network->nodes[PXR_NS::SdfPath(node)].inputConnections[PXR_NS::TfToken(input)]
        = { PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath(upstream), PXR_NS::TfToken("out") } };
}

// A network whose surface terminal is the node at /Mat/Surface.
PXR_NS::HdMaterialNetwork2
surfaceNetwork(const char* nodeDef)
{
    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[PXR_NS::SdfPath("/Mat/Surface")] = hydraNode(nodeDef);
    network.terminals[PXR_NS::TfToken("surface")] = PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath("/Mat/Surface"), PXR_NS::TfToken("out") };
    return network;
}

// The geometric properties a surface's normal and tangent default to read through these, and the
// texcoord's flip needs the multiply.
MtlxTranslation
translate(PXR_NS::HdMaterialNetwork2& network,
          const std::set<std::string>& shaderClasses)
{
    std::set<std::string> classes = shaderClasses;
    classes.insert({ "ND_normal_vector3", "ND_tangent_vector3", "ND_texcoord_vector2", "ND_multiply_vector2" });
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(classes);
    PXR_NS::HdMaterialNetwork2Interface networkInterface(PXR_NS::SdfPath("/Mat"), &network);
    return MtlxTranslator(*backend).translate(&networkInterface);
}

std::string
describe(const MtlxTranslation& translation)
{
    std::string out;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        out += u.node + ' ' + u.nodeDef + ' ' + u.detail + '\n';
    }
    return out;
}

const MtlxNode*
terminalNode(const MtlxTranslation& translation)
{
    const auto terminal = translation.network.terminals.find("surface");
    if (terminal == translation.network.terminals.end()) {
        return nullptr;
    }
    const auto node = translation.network.nodes.find(terminal->second.node);
    return node == translation.network.nodes.end() ? nullptr : &node->second;
}

template <class T>
bool
parameterIs(const MtlxNode& node,
            const char* name,
            const T& expected)
{
    const auto it = node.parameters.find(name);
    return it != node.parameters.end() && it->second.value.IsHolding<T>() && it->second.value.UncheckedGet<T>() == expected;
}

bool
approximated(const MtlxTranslation& translation,
             const char* input)
{
    for (const MtlxApproximation& a : translation.approximations) {
        if (a.input == input) {
            return true;
        }
    }
    return false;
}
} // anon namespace

class USDRenderMoonRayMtlxSurfacesTest
    : public USDRenderMoonRayMtlxTest {
protected:
    // Renders every surface case whose golden name starts with prefix and matches it to its golden.
    void renderGoldens(const std::string& prefix)
    {
        if (!moonRayOrSkip()) {
            return;
        }
        std::size_t rendered = 0;
        for (const SurfaceCase& surface : surfaceCases()) {
            if (std::string(surface.golden).compare(0, prefix.size(), prefix) != 0) {
                continue;
            }
            ++rendered;
            SCOPED_TRACE(surface.golden);
            RenderedPlane rgba;
            NodePtr render;
            ASSERT_TRUE(renderMaterial(surface.document, &rgba, &render));
            EXPECT_FALSE(hasWarning(render)) << messageOf(render);

            const std::size_t centre = pixel(kCentre, kCentre) * 4;
            float sum = 0.f;
            for (int c = 0; c < 3; ++c) {
                EXPECT_TRUE(std::isfinite(rgba.pixels[centre + c]));
                sum += rgba.pixels[centre + c];
            }
            EXPECT_GT(sum, 0.01f) << "the sphere renders black";
            ProjectionTestUtils::matchGoldenCrop(rgba, RectI(0, 0, kSize, kSize), surface.golden);
        }
        EXPECT_GT(rendered, 0u) << prefix;
    }
};

TEST_F(USDRenderMoonRayMtlxSurfacesTest, EveryInputOfEachSurfaceIsInItsTable)
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(std::set<std::string>());
    // The DwaBaseMaterial attributes the tables may write, from its class JSON.
    const std::set<std::string> attributes = { "albedo", "diffuse_roughness", "metallic", "metallic_color", "metallic_edge_color", "specular", "roughness", "refractive_index", "anisotropy", "shading_tangent", "transmission", "transmission_color", "dispersion_abbe_number", "use_dispersion", "independent_transmission_roughness", "independent_transmission_refractive_index", "scattering_radius", "scattering_color", "bssrdf", "fuzz", "fuzz_albedo", "fuzz_roughness", "clearcoat", "clearcoat_attenuation_color", "clearcoat_roughness", "clearcoat_refractive_index", "emission", "presence", "thin_geometry", "diffuse_transmission_color" };
    const std::vector<MtlxMoonRaySurfaceTable>& tables = mtlxMoonRaySurfaceTables();
    std::set<std::string> mapped;
    for (const MtlxMoonRaySurfaceTable& table : tables) {
        mapped.insert(table.nodeDef);
    }
    for (const char* surface : { "ND_open_pbr_surface_surfaceshader", "ND_standard_surface_surfaceshader", "ND_UsdPreviewSurface_surfaceshader", "ND_gltf_pbr_surfaceshader", "ND_disney_principled", "ND_surface" }) {
        EXPECT_EQ(1u, mapped.count(surface)) << surface;
    }
    for (const MtlxMoonRaySurfaceTable& table : tables) {
        SCOPED_TRACE(table.nodeDef);
        const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(table.nodeDef);
        ASSERT_TRUE(nodeDef != nullptr);
        std::set<std::string> declared;
        for (const MaterialX::InputPtr& declaredInput : nodeDef->getActiveInputs()) {
            declared.insert(declaredInput->getName());
        }
        std::set<std::string> tabled;
        for (const MtlxMoonRaySurfaceInput& row : table.inputs) {
            SCOPED_TRACE(row.input);
            EXPECT_TRUE(tabled.insert(row.input).second) << "listed twice";
            EXPECT_EQ(1u, declared.count(row.input)) << "not an input of the nodedef";
            if (row.conversion == MtlxMoonRayConversion::Dropped) {
                EXPECT_EQ(std::string(), std::string(row.attribute));
                EXPECT_NE(std::string(), std::string(row.note)) << "a dropped input says why";
            } else if (std::string(row.input) != "bsdf") {
                EXPECT_EQ(1u, attributes.count(row.attribute)) << "not a DwaBaseMaterial attribute: " << row.attribute;
            }
            if (row.conversion == MtlxMoonRayConversion::Computed) {
                EXPECT_NE(std::string(), std::string(row.note)) << "a computed input says how";
            }
        }
        for (const std::string& name : declared) {
            EXPECT_EQ(1u, tabled.count(name)) << "input '" << name << "' is not in the table";
        }

        EXPECT_TRUE(backend->mapsDirectly(table.nodeDef));
        const MtlxNodeMapping* mapping = backend->mapping(table.nodeDef);
        ASSERT_TRUE(mapping != nullptr);
        EXPECT_TRUE(bool(mapping->expand));
        for (const MtlxMoonRaySurfaceInput& row : table.inputs) {
            const auto it = mapping->inputs.find(row.input);
            ASSERT_TRUE(it != mapping->inputs.end()) << row.input;
            EXPECT_EQ(row.approximate, it->second.approximate) << row.input;
            EXPECT_EQ(row.conversion == MtlxMoonRayConversion::Dropped, it->second.drop) << row.input;
        }
    }
    EXPECT_TRUE(backend->mapsDirectly("ND_standard_surface_surfaceshader_100"));
    for (const MtlxMoonRayUnsupportedSurface& surface : mtlxMoonRayUnsupportedSurfaces()) {
        SCOPED_TRACE(surface.nodeDef);
        EXPECT_TRUE(MtlxLibrary::standard().nodeDef(surface.nodeDef) != nullptr);
        EXPECT_EQ(0u, mapped.count(surface.nodeDef));
        EXPECT_NE(std::string(), std::string(surface.reason));
        EXPECT_TRUE(backend->mapsDirectly(surface.nodeDef));
    }
}

// Constant weights fold into the material's values, so no map shader is needed.
TEST_F(USDRenderMoonRayMtlxSurfacesTest, ConstantWeightsFoldIntoOneMaterial)
{
    PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_standard_surface_surfaceshader");
    PXR_NS::HdMaterialNode2& surface = network.nodes[PXR_NS::SdfPath("/Mat/Surface")];
    surface.parameters[PXR_NS::TfToken("base")] = PXR_NS::VtValue(0.5f);
    surface.parameters[PXR_NS::TfToken("base_color")] = PXR_NS::VtValue(PXR_NS::GfVec3f(1.f, 0.5f, 0.f));
    surface.parameters[PXR_NS::TfToken("coat")] = PXR_NS::VtValue(0.7f);
    surface.parameters[PXR_NS::TfToken("emission")] = PXR_NS::VtValue(2.f);
    surface.parameters[PXR_NS::TfToken("emission_color")] = PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 1.f, 0.f));
    surface.parameters[PXR_NS::TfToken("specular_rotation")] = PXR_NS::VtValue(0.25f);

    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* node = terminalNode(translation);
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string(kMtlxMoonRayMaterial), node->nodeDef);
    EXPECT_TRUE(parameterIs(*node, "albedo", PXR_NS::GfVec3f(0.5f, 0.25f, 0.f)));
    EXPECT_TRUE(parameterIs(*node, "metallic_color", PXR_NS::GfVec3f(0.5f, 0.25f, 0.f)));
    EXPECT_TRUE(parameterIs(*node, "clearcoat", 0.7f));
    EXPECT_TRUE(parameterIs(*node, "show_clearcoat", true));
    EXPECT_TRUE(parameterIs(*node, "show_fuzz", false));
    EXPECT_TRUE(parameterIs(*node, "emission", PXR_NS::GfVec3f(0.f, 2.f, 0.f)));
    EXPECT_TRUE(parameterIs(*node, "show_emission", true));
    const auto tangent = node->parameters.find("shading_tangent");
    ASSERT_TRUE(tangent != node->parameters.end());
    ASSERT_TRUE(tangent->second.value.IsHolding<PXR_NS::GfVec2f>());
    EXPECT_NEAR(0.f, tangent->second.value.UncheckedGet<PXR_NS::GfVec2f>()[0], 1e-6f);
    EXPECT_NEAR(1.f, tangent->second.value.UncheckedGet<PXR_NS::GfVec2f>()[1], 1e-6f);
    EXPECT_TRUE(translation.approximations.empty());
}

// Below its threshold a preview surface's opacity cuts the surface out; above it the surface is whole.
TEST_F(USDRenderMoonRayMtlxSurfacesTest, OpacityThresholdCutsOut)
{
    for (const float opacity : { 0.3f, 0.7f }) {
        SCOPED_TRACE(opacity);
        PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_UsdPreviewSurface_surfaceshader");
        PXR_NS::HdMaterialNode2& surface = network.nodes[PXR_NS::SdfPath("/Mat/Surface")];
        surface.parameters[PXR_NS::TfToken("opacity")] = PXR_NS::VtValue(opacity);
        surface.parameters[PXR_NS::TfToken("opacityThreshold")] = PXR_NS::VtValue(0.5f);

        const MtlxTranslation translation = translate(network, std::set<std::string>());
        ASSERT_TRUE(translation.translated()) << describe(translation);
        const MtlxNode* node = terminalNode(translation);
        ASSERT_TRUE(node != nullptr);
        EXPECT_TRUE(parameterIs(*node, "presence", opacity > 0.5f ? 1.f : 0.f));
    }
}

// A connected weight is multiplied by a map shader, which must be installed.
TEST_F(USDRenderMoonRayMtlxSurfacesTest, ConnectedWeightNeedsItsMapShader)
{
    PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_standard_surface_surfaceshader");
    network.nodes[PXR_NS::SdfPath("/Mat/Weight")] = hydraNode("ND_add_float");
    connect(&network, "/Mat/Surface", "base", "/Mat/Weight");

    const MtlxTranslation missing = translate(network, { "ND_add_float" });
    EXPECT_FALSE(missing.translated());
    EXPECT_NE(std::string::npos, describe(missing).find("ND_multiply_color3FA")) << describe(missing);

    const MtlxTranslation translation = translate(network, { "ND_add_float", "ND_multiply_color3FA" });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = terminalNode(translation);
    ASSERT_TRUE(material != nullptr);
    ASSERT_EQ(1u, material->connections.count("albedo"));
    const MtlxNode& product = translation.network.nodes.at(material->connections.at("albedo").node);
    EXPECT_EQ(std::string("ND_multiply_color3FA"), product.nodeDef);
}

// A parameter DwaBaseMaterial cannot express renders the approximation and only notes it.
TEST_F(USDRenderMoonRayMtlxSurfacesTest, InexpressibleParameterIsAnApproximationNote)
{
    PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_standard_surface_surfaceshader");
    PXR_NS::HdMaterialNode2& surface = network.nodes[PXR_NS::SdfPath("/Mat/Surface")];
    surface.parameters[PXR_NS::TfToken("thin_film_thickness")] = PXR_NS::VtValue(500.f);
    surface.parameters[PXR_NS::TfToken("transmission_dispersion")] = PXR_NS::VtValue(30.f);

    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_TRUE(approximated(translation, "thin_film_thickness"));
    EXPECT_TRUE(approximated(translation, "transmission_dispersion"));
    EXPECT_FALSE(approximated(translation, "thin_film_IOR"));
    const MtlxNode* node = terminalNode(translation);
    ASSERT_TRUE(node != nullptr);
    EXPECT_TRUE(parameterIs(*node, "use_dispersion", true));
    EXPECT_TRUE(parameterIs(*node, "dispersion_abbe_number", 30.f));

    PXR_NS::HdMaterialNetwork2 untouched = surfaceNetwork("ND_standard_surface_surfaceshader");
    const MtlxTranslation defaults = translate(untouched, std::set<std::string>());
    ASSERT_TRUE(defaults.translated()) << describe(defaults);
    EXPECT_TRUE(defaults.approximations.empty());
}

// A lama lobe under a surface constructor is that lobe's material, with the emission merged in.
TEST_F(USDRenderMoonRayMtlxSurfacesTest, LamaLobesThroughASurfaceBecomeOneMaterial)
{
    PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
    network.nodes[PXR_NS::SdfPath("/Mat/Metal")] = hydraNode("ND_lama_conductor");
    network.nodes[PXR_NS::SdfPath("/Mat/Metal")].parameters[PXR_NS::TfToken("reflectivity")] = PXR_NS::VtValue(PXR_NS::GfVec3f(0.9f, 0.6f, 0.2f));
    network.nodes[PXR_NS::SdfPath("/Mat/Light")] = hydraNode("ND_lama_emission");
    network.nodes[PXR_NS::SdfPath("/Mat/Light")].parameters[PXR_NS::TfToken("color")] = PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 1.f, 0.f));
    connect(&network, "/Mat/Surface", "bsdf", "/Mat/Metal");
    connect(&network, "/Mat/Surface", "edf", "/Mat/Light");

    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* material = terminalNode(translation);
    ASSERT_TRUE(material != nullptr);
    EXPECT_EQ(std::string(kMtlxMoonRayMaterial), material->nodeDef);
    EXPECT_TRUE(parameterIs(*material, "metallic", 1.f));
    EXPECT_TRUE(parameterIs(*material, "metallic_color", PXR_NS::GfVec3f(0.9f, 0.6f, 0.2f)));
    EXPECT_TRUE(parameterIs(*material, "emission", PXR_NS::GfVec3f(0.f, 1.f, 0.f)));
    EXPECT_TRUE(parameterIs(*material, "show_emission", true));
}

TEST_F(USDRenderMoonRayMtlxSurfacesTest, UnsupportedLamaNodesFailWithTheirReason)
{
    for (const MtlxMoonRayUnsupportedSurface& unsupported : mtlxMoonRayUnsupportedSurfaces()) {
        SCOPED_TRACE(unsupported.nodeDef);
        const std::string name(unsupported.nodeDef);
        const bool emissive = name.size() > 4 && name.compare(name.size() - 4, 4, "_edf") == 0;
        PXR_NS::HdMaterialNetwork2 network = surfaceNetwork("ND_surface");
        network.nodes[PXR_NS::SdfPath("/Mat/Lobe")] = hydraNode(unsupported.nodeDef);
        connect(&network, "/Mat/Surface", emissive ? "edf" : "bsdf", "/Mat/Lobe");

        const MtlxTranslation translation = translate(network, std::set<std::string>());
        EXPECT_FALSE(translation.translated());
        EXPECT_NE(std::string::npos, describe(translation).find(unsupported.reason)) << describe(translation);
    }
}

// One case per surface family: the watchdog's limit is per case, and the renders of all families
// together take longer than that on a runner loaded by the other suites.
#define MOONRAY_MTLX_SURFACE_GOLDENS(family)                                              \
    TEST_F(USDRenderMoonRayMtlxSurfacesTest, Golden##family##RendersAtDefaultsAndPerLobe) \
    {                                                                                     \
        renderGoldens("MoonRayMtlx" #family);                                             \
    }

MOONRAY_MTLX_SURFACE_GOLDENS(Standard)
MOONRAY_MTLX_SURFACE_GOLDENS(OpenPbr)
MOONRAY_MTLX_SURFACE_GOLDENS(Preview)
MOONRAY_MTLX_SURFACE_GOLDENS(Gltf)
MOONRAY_MTLX_SURFACE_GOLDENS(Disney)
MOONRAY_MTLX_SURFACE_GOLDENS(Lama)

TEST_F(USDRenderMoonRayMtlxSurfacesTest, EverySurfaceCaseBelongsToAFamily)
{
    for (const SurfaceCase& surface : surfaceCases()) {
        const std::string golden = surface.golden;
        bool found = false;
        for (const char* family : { "Standard", "OpenPbr", "Preview", "Gltf", "Disney", "Lama" }) {
            const std::string prefix = std::string("MoonRayMtlx") + family;
            found = found || (golden.compare(0, prefix.size(), prefix) == 0);
        }
        EXPECT_TRUE(found) << golden;
    }
}

namespace {
const char* const kGoldenDisplacement = "MoonRayMtlxDisplacementFloat";
const char* const kGoldenVolume = "MoonRayMtlxVolumeAbsorption";
const char* const kGoldenVolumeEmission = "MoonRayMtlxVolumeEmission";

// The fixture's World with prim bound to the MaterialX document's material; primBody is added to
// the prim.
std::string
fixtureStage(const char* fixture,
             const char* prim,
             const std::string& primBody = std::string())
{
    return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\" (\n    references = @"
        + std::string(NATRON_TESTS_FIXTURES_DIR) + "/" + fixture + "@</World>\n)\n{\n"
        + "    over \"" + prim + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                 "        rel material:binding = </MaterialX/Materials/Mat>\n"
        + primBody + "    }\n}\n\n"
                     "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";
}

std::string
materialWith(const std::string& nodes,
             const std::string& terminals)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + nodes
        + "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n"
          "    <input name=\"base\" type=\"float\" value=\"0.8\" />\n    <input name=\"specular\" type=\"float\" value=\"0\" />\n"
          "  </standard_surface>\n"
          "  <surfacematerial name=\"Mat\" type=\"material\">\n"
          "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
        + terminals + "  </surfacematerial>\n</materialx>\n";
}

// A displacement node of the given input type raising the surface by value, scaled by scale.
std::string
displacementDocument(bool vector,
                     const char* value,
                     const char* scale)
{
    const std::string type = vector ? "vector3" : "float";
    const std::string nodes = "  <displacement name=\"Disp\" type=\"displacementshader\">\n"
                              "    <input name=\"displacement\" type=\""
        + type + "\" value=\"" + value + "\" />\n"
                                         "    <input name=\"scale\" type=\"float\" value=\""
        + scale + "\" />\n  </displacement>\n";
    return materialWith(nodes, "    <input name=\"displacementshader\" type=\"displacementshader\" nodename=\"Disp\" />\n");
}

// A volume-only material of the given closure nodes, or a surface-only one when volumeInputs is
// empty. hdMoonray hands a volume prim its material's surface too, and MoonRay shades the VDB's
// bounding box with it, so a surface beside the volume would draw an opaque box over the smoke.
std::string
volumeDocument(const std::string& closures,
               const std::string& volumeInputs)
{
    if (volumeInputs.empty()) {
        return materialWith(std::string(), std::string());
    }
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + closures
        + "  <volume name=\"Vol\" type=\"volumeshader\">\n" + volumeInputs + "  </volume>\n"
        + "  <volumematerial name=\"Mat\" type=\"material\">\n"
          "    <input name=\"volumeshader\" type=\"volumeshader\" nodename=\"Vol\" />\n"
          "  </volumematerial>\n</materialx>\n";
}

const char* const kAbsorption = "  <absorption_vdf name=\"Vdf\" type=\"VDF\">\n    <input name=\"absorption\" type=\"vector3\" value=\"50, 50, 50\" />\n  </absorption_vdf>\n";
const char* const kVdfInput = "    <input name=\"vdf\" type=\"VDF\" nodename=\"Vdf\" />\n";
const char* const kClear = "  <absorption_vdf name=\"Vdf\" type=\"VDF\">\n    <input name=\"absorption\" type=\"vector3\" value=\"0, 0, 0\" />\n  </absorption_vdf>\n";

const MtlxNode*
nodeAtTerminal(const MtlxTranslation& translation,
               const char* terminal)
{
    const auto found = translation.network.terminals.find(terminal);
    if (found == translation.network.terminals.end()) {
        return nullptr;
    }
    const auto node = translation.network.nodes.find(found->second.node);
    return node == translation.network.nodes.end() ? nullptr : &node->second;
}

double
meanDifference(const RenderedPlane& a,
               const RenderedPlane& b)
{
    double sum = 0.;
    for (std::size_t i = 0; i < a.pixels.size(); ++i) {
        sum += std::fabs(a.pixels[i] - b.pixels[i]);
    }
    return a.pixels.empty() ? 0. : sum / (double)a.pixels.size();
}

double
channelMean(const RenderedPlane& plane,
            int channel)
{
    double sum = 0.;
    for (std::size_t i = (std::size_t)channel; i < plane.pixels.size(); i += 4) {
        sum += plane.pixels[i];
    }
    return sum / (double)(plane.pixels.size() / 4);
}

// The mean of a channel over the square of the given half-width about (column, row).
double
squareChannelMean(const RenderedPlane& plane,
                  int channel,
                  int column,
                  int row,
                  int halfWidth)
{
    double sum = 0.;
    int count = 0;
    for (int y = row - halfWidth; y < row + halfWidth; ++y) {
        for (int x = column - halfWidth; x < column + halfWidth; ++x) {
            sum += plane.pixels[pixel(y, x) * 4 + (std::size_t)channel];
            ++count;
        }
    }
    return count ? sum / count : 0.;
}

// A render that differs from another by at least this mean per channel changed; one within
// kSameMean of it did not.
const double kChangedMean = 0.005;
const double kSameMean = 1e-3;
} // anon namespace

class USDRenderMoonRayMtlxTerminalsTest
    : public USDRenderMoonRayMtlxTest {
protected:
    // A network whose displacement terminal is a node of nodeDef carrying the given inputs.
    static PXR_NS::HdMaterialNetwork2 displacementNetwork(const char* nodeDef,
                                                          const PXR_NS::VtValue& displacement,
                                                          float scale)
    {
        PXR_NS::HdMaterialNetwork2 network;
        PXR_NS::HdMaterialNode2& node = network.nodes[PXR_NS::SdfPath("/Mat/Disp")];
        node.nodeTypeId = PXR_NS::TfToken(nodeDef);
        node.parameters[PXR_NS::TfToken("displacement")] = displacement;
        node.parameters[PXR_NS::TfToken("scale")] = PXR_NS::VtValue(scale);
        network.terminals[PXR_NS::TfToken("displacement")] = PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath("/Mat/Disp"), PXR_NS::TfToken("out") };
        return network;
    }
};

TEST_F(USDRenderMoonRayMtlxTerminalsTest, DisplacementFloatBecomesANormalDisplacement)
{
    PXR_NS::HdMaterialNetwork2 network = displacementNetwork("ND_displacement_float", PXR_NS::VtValue(0.25f), 2.f);
    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* node = nodeAtTerminal(translation, "displacement");
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string("NormalDisplacement"), node->nodeDef);
    EXPECT_TRUE(parameterIs(*node, "height", 0.25f));
    EXPECT_TRUE(parameterIs(*node, "height_multiplier", 2.f));
    EXPECT_EQ(2u, node->parameters.size());
}

TEST_F(USDRenderMoonRayMtlxTerminalsTest, DisplacementVector3BecomesAVectorDisplacementInTbnSpace)
{
    PXR_NS::HdMaterialNetwork2 network = displacementNetwork("ND_displacement_vector3", PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 0.f, 0.5f)), 3.f);
    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* node = nodeAtTerminal(translation, "displacement");
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string("VectorDisplacement"), node->nodeDef);
    EXPECT_TRUE(parameterIs(*node, "vector", PXR_NS::GfVec3f(0.f, 0.f, 0.5f)));
    EXPECT_TRUE(parameterIs(*node, "factor", 3.f));
    EXPECT_TRUE(parameterIs(*node, "tangent_space_style", 1));
}

// Every volume closure lands on BaseVolume's attenuation, scattering, anisotropy and emission, and
// only those attributes are written.
TEST_F(USDRenderMoonRayMtlxTerminalsTest, VolumeClosuresBecomeOneBaseVolume)
{
    PXR_NS::HdMaterialNetwork2 network;
    const auto add = [&network](const char* path, const char* nodeDef) -> PXR_NS::HdMaterialNode2& {
        PXR_NS::HdMaterialNode2& node = network.nodes[PXR_NS::SdfPath(path)];
        node.nodeTypeId = PXR_NS::TfToken(nodeDef);
        return node;
    };
    PXR_NS::HdMaterialNode2& medium = add("/Mat/Medium", "ND_anisotropic_vdf");
    medium.parameters[PXR_NS::TfToken("absorption")] = PXR_NS::VtValue(PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    medium.parameters[PXR_NS::TfToken("scattering")] = PXR_NS::VtValue(PXR_NS::GfVec3f(1.f, 2.f, 0.f));
    medium.parameters[PXR_NS::TfToken("anisotropy")] = PXR_NS::VtValue(0.3f);
    add("/Mat/Weighted", "ND_multiply_vdfF").parameters[PXR_NS::TfToken("in2")] = PXR_NS::VtValue(4.f);
    add("/Mat/Light", "ND_uniform_edf").parameters[PXR_NS::TfToken("color")] = PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 1.f, 0.f));
    add("/Mat/Volume", "ND_volume");
    connect(&network, "/Mat/Weighted", "in1", "/Mat/Medium");
    connect(&network, "/Mat/Volume", "vdf", "/Mat/Weighted");
    connect(&network, "/Mat/Volume", "edf", "/Mat/Light");
    network.terminals[PXR_NS::TfToken("volume")] = PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath("/Mat/Volume"), PXR_NS::TfToken("out") };

    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* volume = nodeAtTerminal(translation, "volume");
    ASSERT_TRUE(volume != nullptr);
    EXPECT_EQ(std::string("BaseVolume"), volume->nodeDef);
    EXPECT_TRUE(parameterIs(*volume, "attenuation_color", PXR_NS::GfVec3f(2.f, 2.f, 0.f)));
    EXPECT_TRUE(parameterIs(*volume, "diffuse_color", PXR_NS::GfVec3f(0.5f, 1.f, 0.f)));
    EXPECT_TRUE(parameterIs(*volume, "anisotropy", 0.3f));
    EXPECT_TRUE(parameterIs(*volume, "attenuation_intensity", 4.f));
    EXPECT_TRUE(parameterIs(*volume, "emission_color", PXR_NS::GfVec3f(0.f, 1.f, 0.f)));
    const std::set<std::string> attributes = { "attenuation_color", "attenuation_intensity", "diffuse_color", "anisotropy", "emission_color", "emission_intensity" };
    for (const auto& written : volume->parameters) {
        EXPECT_EQ(1u, attributes.count(written.first)) << "not a BaseVolume attribute this mapping writes: " << written.first;
    }
    EXPECT_TRUE(volume->connections.empty());
}

// An absorbing medium attenuates by its absorption and scatters nothing back.
TEST_F(USDRenderMoonRayMtlxTerminalsTest, AbsorptionVdfAttenuatesWithoutScattering)
{
    PXR_NS::HdMaterialNetwork2 network;
    PXR_NS::HdMaterialNode2& medium = network.nodes[PXR_NS::SdfPath("/Mat/Medium")];
    medium.nodeTypeId = PXR_NS::TfToken("ND_absorption_vdf");
    medium.parameters[PXR_NS::TfToken("absorption")] = PXR_NS::VtValue(PXR_NS::GfVec3f(3.f, 2.f, 1.f));
    network.nodes[PXR_NS::SdfPath("/Mat/Volume")].nodeTypeId = PXR_NS::TfToken("ND_volume");
    connect(&network, "/Mat/Volume", "vdf", "/Mat/Medium");
    network.terminals[PXR_NS::TfToken("volume")] = PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath("/Mat/Volume"), PXR_NS::TfToken("out") };

    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* volume = nodeAtTerminal(translation, "volume");
    ASSERT_TRUE(volume != nullptr);
    EXPECT_EQ(std::string("BaseVolume"), volume->nodeDef);
    EXPECT_TRUE(parameterIs(*volume, "attenuation_color", PXR_NS::GfVec3f(3.f, 2.f, 1.f)));
    EXPECT_TRUE(parameterIs(*volume, "diffuse_color", PXR_NS::GfVec3f(0.f)));
}

TEST_F(USDRenderMoonRayMtlxTerminalsTest, VolumeWithoutAVdfAttenuatesNothing)
{
    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[PXR_NS::SdfPath("/Mat/Volume")].nodeTypeId = PXR_NS::TfToken("ND_volume");
    network.terminals[PXR_NS::TfToken("volume")] = PXR_NS::HdMaterialConnection2 { PXR_NS::SdfPath("/Mat/Volume"), PXR_NS::TfToken("out") };
    const MtlxTranslation translation = translate(network, std::set<std::string>());
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const MtlxNode* volume = nodeAtTerminal(translation, "volume");
    ASSERT_TRUE(volume != nullptr);
    EXPECT_TRUE(parameterIs(*volume, "attenuation_intensity", 0.f));
}

// A tilted, dense plane raised along its normal moves in the image; a scale of zero leaves it where
// it was, and a material without the terminal is the flat plane again.
TEST_F(USDRenderMoonRayMtlxTerminalsTest, GoldenDisplacementMovesThePlaneAndRemovingTheTerminalRestoresIt)
{
    if (!moonRayOrSkip()) {
        return;
    }
    _stageText = fixtureStage("scene-moonray-shaders.usda", "Plane");
    RenderedPlane flat;
    RenderedPlane raised;
    RenderedPlane scaledAway;
    RenderedPlane restored;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(materialWith(std::string(), std::string()), &flat, &render));
    ASSERT_TRUE(renderMaterial(displacementDocument(false, "0.4", "1"), &raised, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render);
    ASSERT_TRUE(renderMaterial(displacementDocument(false, "0.4", "0"), &scaledAway, &render));
    ASSERT_TRUE(renderMaterial(materialWith(std::string(), std::string()), &restored, &render));

    EXPECT_GT(meanDifference(flat, raised), kChangedMean);
    EXPECT_LT(meanDifference(flat, scaledAway), kSameMean);
    EXPECT_LT(meanDifference(flat, restored), kSameMean);
    ProjectionTestUtils::matchGoldenCrop(raised, RectI(0, 0, kSize, kSize), kGoldenDisplacement);
}

// The vector (0, 0, h) of MaterialX's tangent space is a rise along the normal, as a float
// displacement of h is.
TEST_F(USDRenderMoonRayMtlxTerminalsTest, DisplacementVector3AlongTheNormalMatchesTheFloat)
{
    if (!moonRayOrSkip()) {
        return;
    }
    _stageText = fixtureStage("scene-moonray-shaders.usda", "Plane");
    RenderedPlane flat;
    RenderedPlane scalar;
    RenderedPlane vector;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(materialWith(std::string(), std::string()), &flat, &render));
    ASSERT_TRUE(renderMaterial(displacementDocument(false, "0.4", "1"), &scalar, &render));
    ASSERT_TRUE(renderMaterial(displacementDocument(true, "0, 0, 0.4", "1"), &vector, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render);
    EXPECT_GT(meanDifference(flat, vector), kChangedMean);
    EXPECT_LT(meanDifference(scalar, vector), meanDifference(flat, scalar));
}

// The smoke in front of the emissive backdrop: an absorbing medium darkens it, and with the volume
// terminal gone the render changes back to the default volume's.
TEST_F(USDRenderMoonRayMtlxTerminalsTest, GoldenVolumeAbsorbsAndRemovingTheTerminalRemovesIt)
{
    if (!moonRayOrSkip()) {
        return;
    }
    _stageText = fixtureStage("scene-volume.usda", "Smoke");
    RenderedPlane clear;
    RenderedPlane absorbed;
    RenderedPlane removed;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(volumeDocument(kClear, kVdfInput), &clear, &render));
    ASSERT_TRUE(renderMaterial(volumeDocument(kAbsorption, kVdfInput), &absorbed, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render);
    ASSERT_TRUE(renderMaterial(volumeDocument(std::string(), std::string()), &removed, &render));

    // The smoke covers a few percent of the frame, so even an opaque one barely moves the frame's
    // mean; the square sits inside its dense core, the sphere of radius 0.4 at x = -0.625 on frame 1,
    // where an absorption of 50 over a density of 4 leaves next to nothing of the backdrop.
    const int smokeColumn = kCentre - 10;
    const int smokeHalfWidth = 4;
    const double clearSmoke = squareChannelMean(clear, 1, smokeColumn, kCentre, smokeHalfWidth);
    const double absorbedSmoke = squareChannelMean(absorbed, 1, smokeColumn, kCentre, smokeHalfWidth);
    EXPECT_GT(clearSmoke, 0.9) << "the clear medium hides the backdrop";
    EXPECT_LT(absorbedSmoke, 0.25 * clearSmoke) << "absorbed " << absorbedSmoke << ", clear " << clearSmoke;
    EXPECT_GT(meanDifference(absorbed, removed), kChangedMean);
    ProjectionTestUtils::matchGoldenCrop(absorbed, RectI(0, 0, kSize, kSize), kGoldenVolume);
}

TEST_F(USDRenderMoonRayMtlxTerminalsTest, GoldenVolumeEdfEmitsIntoTheVolume)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // MoonRay's emission is the BaseVolume's times an RGB emission grid, which the fixture's smoke
    // lacks: its velocity grid, (30, 0, 0) inside the sphere, serves as one. The colour keeps the
    // smoke's radiance to a few units, where the half-float golden still resolves the channel
    // tolerance; at hundreds, its rounding alone would fail the comparison.
    const std::string emissionField = "        rel field:emission = </World/Smoke/emission>\n"
                                      "        def OpenVDBAsset \"emission\" (\n            prepend references = @"
        + std::string(NATRON_TESTS_FIXTURES_DIR) + "/scene-volume.usda@</World/Smoke/velocity>\n        )\n        {\n        }\n";
    _stageText = fixtureStage("scene-volume.usda", "Smoke", emissionField);
    const std::string emitter = "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" value=\"0.2, 0, 0\" />\n  </uniform_edf>\n";
    const std::string edfInput = "    <input name=\"edf\" type=\"EDF\" nodename=\"Edf\" />\n";
    RenderedPlane clear;
    RenderedPlane emitting;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(volumeDocument(kClear, kVdfInput), &clear, &render));
    ASSERT_TRUE(renderMaterial(volumeDocument(kClear + emitter, std::string(kVdfInput) + edfInput), &emitting, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render);
    EXPECT_GT(channelMean(emitting, 0), channelMean(clear, 0) + kChangedMean);
    ProjectionTestUtils::matchGoldenCrop(emitting, RectI(0, 0, kSize, kSize), kGoldenVolumeEmission);
}

namespace {
const char* const kHeightFixture = NATRON_TESTS_FIXTURES_DIR "/mtlx/height-to-normal.usda";
const double kPi = 3.14159265358979323846;
// Texels along the bump of the fixture image and of the one written for v: the translator's step.
const int kHeightTexels = 256;
// The sun's angle off the plane's normal, toward +u in the fixture and toward +v when turned.
const double kSunTiltDegrees = 45.;
// MaterialX's SOBEL_SCALE_FACTOR, by which heighttonormal divides the slope.
const double kSlopeDivisor = 16.;
// Big enough for the shading of the timed renders to outweigh the engine's start-up.
const int kTimingSize = 512;

// The fixture's World with body added to it.
std::string
heightStage(const std::string& body)
{
    return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 0.01\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\" (\n    references = @"
        + std::string(kHeightFixture) + "@</World>\n)\n{\n" + body + "}\n";
}

// The fixture's Bumped material with its Bump's scale and its Tiling of the UVs set, reading file
// for its height when file is not empty.
std::string
bumpedOverrides(double scale,
                double tiling,
                const std::string& file = std::string())
{
    std::string body = "    over \"Looks\"\n    {\n        over \"Bumped\"\n        {\n"
                       "            over \"Bump\"\n            {\n                float inputs:scale = "
        + std::to_string(scale) + "\n            }\n"
                                  "            over \"Tiling\"\n            {\n                float2 inputs:in2 = ("
        + std::to_string(tiling) + ", " + std::to_string(tiling) + ")\n            }\n";
    if (!file.empty()) {
        body += "            over \"Height\"\n            {\n                asset inputs:file = @" + file + "@\n            }\n";
    }
    return body + "        }\n    }\n";
}

// Turns the sun from +u to +v, so that it lights the bump of a height that varies along v.
const char* const kSunTowardV = "    over \"Sun\"\n    {\n        float3 xformOp:rotateXYZ = (-45, 0, 0)\n    }\n";

// A float image of height(u, v), with v up as MaterialX reads it: row 0 of the file is v = 1.
bool
writeHeightImage(const std::string& path,
                 int width,
                 int height,
                 const std::function<double(double, double)>& value)
{
    std::vector<float> pixels((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            pixels[(std::size_t)y * width + x] = (float)value((x + 0.5) / width, 1. - (y + 0.5) / height);
        }
    }
    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
    if (!out) {
        ADD_FAILURE() << OIIO::geterror();
        return false;
    }
    OIIO::ImageSpec spec(width, height, 1, OIIO::TypeDesc::FLOAT);
    spec.attribute("compression", "zip");
    if (!out->open(path, spec) || !out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) || !out->close()) {
        ADD_FAILURE() << out->geterror();
        return false;
    }
    return true;
}

// The green channel's mean over each line across the bump: per column when axis is 0, per row from
// the bottom when it is 1. The frame spans the UVs [0, 1], so line i covers [i, i + 1] / size.
std::vector<double>
lineMeans(const RenderedPlane& plane,
          int size,
          int axis)
{
    std::vector<double> means((std::size_t)size, 0.);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            means[(std::size_t)(axis == 0 ? x : y)] += plane.pixels[((std::size_t)y * size + x) * 4 + 1];
        }
    }
    for (double& mean : means) {
        mean /= size;
    }
    return means;
}

std::vector<double>
ratios(const std::vector<double>& bumped,
       const std::vector<double>& flat)
{
    std::vector<double> out(bumped.size(), 0.);
    for (std::size_t i = 0; i < bumped.size(); ++i) {
        out[i] = flat[i] > 0. ? bumped[i] / flat[i] : 0.;
    }
    return out;
}

// The bumped plane's diffuse shading over the flat plane's, line by line, from MaterialX's
// heighttonormal: the forward difference D of h = 0.5 + 0.5 sin(2 pi tiling u) over one texel of the
// image, the tangent-space normal normalize(-k D, 0, 1) with k = scale / 16, and Lambert's cosine to
// the tilted sun over its cosine to the flat normal, averaged over the UVs of each line.
std::vector<double>
expectedRatios(double scale,
               double tiling,
               int size)
{
    const double step = 1. / kHeightTexels;
    const double tilt = kSunTiltDegrees * kPi / 180.;
    const int perLine = 32;
    std::vector<double> out((std::size_t)size, 0.);
    for (int i = 0; i < size; ++i) {
        double sum = 0.;
        for (int j = 0; j < perLine; ++j) {
            const double u = (i + (j + 0.5) / perLine) / size;
            const double slope = 0.5 * (std::sin(2. * kPi * tiling * (u + step)) - std::sin(2. * kPi * tiling * u)) / step;
            const double lean = -scale / kSlopeDivisor * slope;
            sum += (lean * std::sin(tilt) + std::cos(tilt)) / (std::sqrt(1. + lean * lean) * std::cos(tilt));
        }
        out[(std::size_t)i] = sum / perLine;
    }
    return out;
}

double
meanOf(const std::vector<double>& values)
{
    double sum = 0.;
    for (double v : values) {
        sum += v;
    }
    return values.empty() ? 0. : sum / (double)values.size();
}

std::size_t
peakLine(const std::vector<double>& values)
{
    return (std::size_t)(std::max_element(values.begin(), values.end()) - values.begin());
}

// How far shading along the lines follows cos(2 pi tiling u): negative where it is darkest as the
// height rises toward the sun.
double
risingFactor(const std::vector<double>& values,
             double tiling)
{
    const double mean = meanOf(values);
    double sum = 0.;
    for (std::size_t i = 0; i < values.size(); ++i) {
        sum += (values[i] - mean) * std::cos(2. * kPi * tiling * (i + 0.5) / (double)values.size());
    }
    return 2. * sum / (double)values.size();
}

// The ratios are deterministic up to the pixel filter's blur, which lowers a peak at tiling 4 by
// about 0.002, and the texture filter's mip level, which can take the slope from a coarser level
// whose chords lose under 1% of it; the tolerances leave room for both several times over, and
// stay well under the bump's own effect (a mean of 0.88 and a peak of 1.40 at tiling 4).
const double kMeanTolerance = 0.02;
const double kPeakTolerance = 0.04;
// A render and its mirror differ by the same filters, applied at different phases.
const double kMirrorTolerance = 0.04;
} // anon namespace

class USDRenderMoonRayMtlxBumpTest
    : public USDRenderMoonRayMtlxTest {
protected:
    bool renderHeight(const std::string& body,
                      int size,
                      RenderedPlane* rgba,
                      NodePtr* render,
                      double* seconds = nullptr)
    {
        HydraRender::releaseAllCpuEngines();
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        const QString stage = QDir(_dir.path()).filePath(QString::fromUtf8("height") + QString::number(_files) + QString::fromUtf8(".usda"));
        ++_files;
        if (!write(stage, heightStage(body))) {
            ADD_FAILURE() << "cannot write the stage under " << _dir.path().toStdString();

            return false;
        }
        return renderStageFile(stage, size, rgba, render, seconds);
    }

    // The shading of the plane bumped by scale at tiling, line by line along axis, over the flat
    // plane's; empty after a gtest failure.
    std::vector<double> bumpRatios(double scale,
                                   double tiling,
                                   int axis,
                                   const std::string& extra,
                                   const std::string& file,
                                   const std::vector<double>& flat)
    {
        RenderedPlane rgba;
        NodePtr render;
        if (!renderHeight(bumpedOverrides(scale, tiling, file) + extra, kSize, &rgba, &render)) {
            return std::vector<double>();
        }
        EXPECT_FALSE(hasWarning(render)) << messageOf(render);
        return ratios(lineMeans(rgba, kSize, axis), flat);
    }

    // The flat plane's shading along axis: the same network at a scale of zero.
    std::vector<double> flatLines(int axis,
                                  const std::string& extra,
                                  const std::string& file)
    {
        RenderedPlane rgba;
        NodePtr render;
        if (!renderHeight(bumpedOverrides(0., 1., file) + extra, kSize, &rgba, &render)) {
            return std::vector<double>();
        }
        EXPECT_FALSE(hasWarning(render)) << messageOf(render);
        const std::vector<double> lines = lineMeans(rgba, kSize, axis);
        const double mean = meanOf(lines);
        EXPECT_GT(mean, 0.02) << "the flat plane renders black";
        for (double line : lines) {
            EXPECT_NEAR(mean, line, 0.02 * mean) << "the flat plane is not evenly lit";
        }
        return lines;
    }

    // The mean and the peak against MaterialX's, and the sign of the lean: the normal tilts toward
    // -grad h, as Cycles' bump does, so with the sun toward +u a positive scale darkens where the
    // height rises toward +u, and the brightest line is where it falls fastest.
    static void expectAnalytic(const std::vector<double>& measured,
                               double scale,
                               double tiling,
                               const std::string& label)
    {
        ASSERT_EQ((std::size_t)kSize, measured.size()) << label;
        const std::vector<double> expected = expectedRatios(scale, tiling, kSize);
        EXPECT_NEAR(meanOf(expected), meanOf(measured), kMeanTolerance) << label;
        EXPECT_NEAR(*std::max_element(expected.begin(), expected.end()), *std::max_element(measured.begin(), measured.end()), kPeakTolerance) << label;

        const double rising = risingFactor(measured, tiling);
        if (scale > 0.) {
            EXPECT_LT(rising, 0.) << label << ": the bump leans toward +grad h";
        } else {
            EXPECT_GT(rising, 0.) << label << ": a negative scale does not lean toward +grad h";
        }
        EXPECT_NEAR(risingFactor(expected, tiling), rising, 0.25 * std::fabs(risingFactor(expected, tiling))) << label;

        // Every period holds an equal peak, so noise alone picks which one is the brightest.
        const int period = (int)(kSize / tiling);
        const int distance = std::abs((int)peakLine(expected) - (int)peakLine(measured)) % period;
        const int wrapped = std::min(distance, period - distance);
        EXPECT_LE(wrapped, (int)(kSize / (8. * tiling))) << label << ": the brightest line is " << peakLine(measured) << ", expected " << peakLine(expected);
    }

    // A negative scale is the positive one's bump half a period along.
    static void expectMirrored(const std::vector<double>& positive,
                               const std::vector<double>& negative,
                               double tiling,
                               const std::string& label)
    {
        ASSERT_EQ(positive.size(), negative.size()) << label;
        const std::size_t half = (std::size_t)(positive.size() / (2. * tiling));
        double worst = 0.;
        for (std::size_t i = 0; i < positive.size(); ++i) {
            worst = std::max(worst, std::fabs(negative[i] - positive[(i + half) % positive.size()]));
        }
        EXPECT_LT(worst, kMirrorTolerance) << label;
    }
};

TEST_F(USDRenderMoonRayMtlxBumpTest, HeightAlongUShadesAsMaterialXAtUvScales1And4AndMirrorsWhenNegative)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::vector<double> flat = flatLines(0, std::string(), std::string());
    ASSERT_EQ((std::size_t)kSize, flat.size());
    for (double tiling : { 1., 4. }) {
        const std::string label = "tiling " + std::to_string(tiling);
        const std::vector<double> positive = bumpRatios(1., tiling, 0, std::string(), std::string(), flat);
        expectAnalytic(positive, 1., tiling, label + ", scale 1");
        const std::vector<double> negative = bumpRatios(-1., tiling, 0, std::string(), std::string(), flat);
        expectAnalytic(negative, -1., tiling, label + ", scale -1");
        expectMirrored(positive, negative, tiling, label);
    }
}

// MoonRay's texcoord is (u, -v), which the translation corrects, so v gets its own check.
TEST_F(USDRenderMoonRayMtlxBumpTest, HeightAlongVShadesAsMaterialXAndMirrorsWhenNegative)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string file = QDir(_dir.path()).filePath(QString::fromUtf8("height-along-v.exr")).toStdString();
    ASSERT_TRUE(writeHeightImage(file, 4, kHeightTexels, [](double, double v) {
        return 0.5 + 0.5 * std::sin(2. * kPi * v);
    }));
    const std::vector<double> flat = flatLines(1, kSunTowardV, file);
    ASSERT_EQ((std::size_t)kSize, flat.size());
    const double tiling = 4.;
    const std::vector<double> positive = bumpRatios(1., tiling, 1, kSunTowardV, file, flat);
    expectAnalytic(positive, 1., tiling, "along v, scale 1");
    const std::vector<double> negative = bumpRatios(-1., tiling, 1, kSunTowardV, file, flat);
    expectAnalytic(negative, -1., tiling, "along v, scale -1");
    expectMirrored(positive, negative, tiling, "along v");
}

// Prints the render time of the bump on a 2K height against the same surface with no normal input,
// and against one that reads the image once into its base weight. Not a bound: the times depend on
// the host and on what else runs.
TEST_F(USDRenderMoonRayMtlxBumpTest, HeightOnA2KImageCostIsPrinted)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string file = QDir(_dir.path()).filePath(QString::fromUtf8("height-2k.exr")).toStdString();
    ASSERT_TRUE(writeHeightImage(file, 2048, 2048, [](double u, double v) {
        return 0.5 + 0.25 * (std::sin(2. * kPi * 4. * u) + std::sin(2. * kPi * 4. * v));
    }));
    const std::string surface = "                uniform token info:id = \"ND_standard_surface_surfaceshader\"\n"
                                "                color3f inputs:base_color = (0.8, 0.8, 0.8)\n"
                                "                float inputs:specular = 0\n";
    const std::string plain = "    over \"Plane\"\n    {\n        rel material:binding = </World/Looks/Plain>\n    }\n"
                              "    over \"Looks\"\n    {\n        def Material \"Plain\"\n        {\n"
                              "            token outputs:mtlx:surface.connect = </World/Looks/Plain/Surface.outputs:out>\n"
                              "            def Shader \"Surface\"\n            {\n"
        + surface + "                float inputs:base = 1\n                token outputs:out\n            }\n        }\n    }\n";
    const std::string oneRead = "    over \"Plane\"\n    {\n        rel material:binding = </World/Looks/OneRead>\n    }\n"
                                "    over \"Looks\"\n    {\n        def Material \"OneRead\"\n        {\n"
                                "            token outputs:mtlx:surface.connect = </World/Looks/OneRead/Surface.outputs:out>\n"
                                "            def Shader \"Surface\"\n            {\n"
        + surface + "                float inputs:base.connect = </World/Looks/OneRead/Height.outputs:out>\n                token outputs:out\n            }\n"
                    "            def Shader \"Height\"\n            {\n"
                    "                uniform token info:id = \"ND_image_float\"\n"
                    "                asset inputs:file = @"
        + file + "@\n                float2 inputs:texcoord.connect = </World/Looks/OneRead/UV.outputs:out>\n"
                 "                float outputs:out\n            }\n"
                 "            def Shader \"UV\"\n            {\n"
                 "                uniform token info:id = \"ND_texcoord_vector2\"\n                float2 outputs:out\n            }\n"
                 "        }\n    }\n";
    const std::string bumped = bumpedOverrides(1., 1., file);

    // The best of two, so that the first render's read of the file into the texture cache counts
    // for none of them.
    const std::string* const cases[] = { &bumped, &oneRead, &plain };
    double best[3] = { 1e30, 1e30, 1e30 };
    for (int pass = 0; pass < 2; ++pass) {
        for (int c = 0; c < 3; ++c) {
            RenderedPlane rgba;
            NodePtr render;
            double seconds = 0.;
            ASSERT_TRUE(renderHeight(*cases[c], kTimingSize, &rgba, &render, &seconds));
            EXPECT_FALSE(hasWarning(render)) << messageOf(render);
            best[c] = std::min(best[c], seconds);
        }
    }
    ASSERT_GT(best[2], 0.);
    ASSERT_GT(best[1], 0.);
    std::printf("[ timing ] heighttonormal on a 2048 x 2048 height, %d x %d px: bumped %.3f s, no normal input %.3f s "
                "(ratio %.2f), the image read once %.3f s (ratio %.2f)\n",
                kTimingSize, kTimingSize, best[0], best[2], best[0] / best[2], best[1], best[0] / best[1]);
}

namespace {
const char* const kBlenderFixture = NATRON_TESTS_FIXTURES_DIR "/mtlx/blender-shaped.usda";
// The camera frames four units across, so each material's quadrant, its crop, is 64 pixels.
const int kBlenderSize = 128;
const int kQuadrant = kBlenderSize / 2;

struct BlenderMaterial {
    const char* name;
    const char* golden;
    // The quadrant's lower left corner, rows counted from the bottom.
    int x;
    int y;
    // Half the side of the square measured for the mean, inside the object's silhouette.
    int halfWidth;
};

const BlenderMaterial kBlenderMaterials[] = {
    { "Mixed", "MoonRayMtlxBlenderMixedStacks", 0, kQuadrant, 20 },
    { "Metal", "MoonRayMtlxBlenderMetal", kQuadrant, kQuadrant, 14 },
    { "Plastic", "MoonRayMtlxBlenderFlatBump", 0, 0, 14 },
    { "Glow", "MoonRayMtlxBlenderEmission", kQuadrant, 0, 14 },
};

// The emission-only material's EDF colour in the fixture: with no BSDF, the dome adds nothing.
const double kGlowColour[3] = { 1., 0.45, 0.15 };
const double kGlowTolerance = 0.03;

// The delegates differ in their diffuse and microfacet models, in the energy compensation of rough
// lobes and in the inputs MoonRay only approximates, which moves a material's mean by a few percent;
// a lost or doubled lobe moves it by a quarter or more. Colour is each channel's share of the sum.
const double kCyclesLuminanceTolerance = 0.15;
const double kCyclesShareTolerance = 0.05;

RectI
quadrant(const BlenderMaterial& material)
{
    return RectI(material.x, material.y, material.x + kQuadrant, material.y + kQuadrant);
}

std::vector<double>
materialMean(const RenderedPlane& plane,
             const BlenderMaterial& material)
{
    const int cx = material.x + kQuadrant / 2;
    const int cy = material.y + kQuadrant / 2;
    return ProjectionTestUtils::meanIn(plane, RectI(cx - material.halfWidth, cy - material.halfWidth, cx + material.halfWidth, cy + material.halfWidth));
}

double
luminance(const std::vector<double>& rgba)
{
    return 0.2126 * rgba[0] + 0.7152 * rgba[1] + 0.0722 * rgba[2];
}

std::string
describeMean(const std::vector<double>& rgba)
{
    return "(" + std::to_string(rgba[0]) + ", " + std::to_string(rgba[1]) + ", " + std::to_string(rgba[2]) + ")";
}

bool
isFallbackMagenta(const std::vector<double>& rgba)
{
    return rgba[0] > 0.5 && std::fabs(rgba[0] - rgba[2]) < 0.1 * rgba[0] && rgba[1] < 0.1 * rgba[0];
}
} // anon namespace

class USDRenderMoonRayMtlxBlenderTest
    : public USDRenderMoonRayMtlxTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderMoonRayMtlxTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        USDRenderMoonRayMtlxTest::TearDown();
    }

    bool renderFixture(const char* rendererId,
                       RenderedPlane* rgba)
    {
        HydraRender::releaseAllCpuEngines();
        NodePtr render;
        if (!renderStageFile(QString::fromUtf8(kBlenderFixture), kBlenderSize, rgba, &render, nullptr, rendererId)) {
            return false;
        }
        EXPECT_FALSE(hasWarning(render)) << rendererId << ": " << messageOf(render);
        for (const BlenderMaterial& material : kBlenderMaterials) {
            const std::vector<double> mean = materialMean(*rgba, material);
            EXPECT_FALSE(isFallbackMagenta(mean)) << rendererId << ", " << material.name << " " << describeMean(mean);
            EXPECT_GT(luminance(mean), 0.05) << rendererId << ", " << material.name << " renders black: " << describeMean(mean);
        }
        return true;
    }
};

// Principled stacks of about nine closures each, most of them switched off by constant weights,
// two of them mixed by a texture, a metal fed by artistic_ior, a flat bump and an emission-only
// surface all translate, and each renders as its recorded crop.
TEST_F(USDRenderMoonRayMtlxBlenderTest, GoldenBlenderShapedMaterialsRenderWithoutFallback)
{
    if (!moonRayOrSkip()) {
        return;
    }
    RenderedPlane rgba;
    ASSERT_TRUE(renderFixture(kMoonRayRendererId, &rgba));

    const std::vector<double> glow = materialMean(rgba, kBlenderMaterials[3]);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kGlowColour[c], glow[c], kGlowTolerance) << "Glow, channel " << c << ": " << describeMean(glow);
    }
    for (const BlenderMaterial& material : kBlenderMaterials) {
        ProjectionTestUtils::matchGoldenCrop(rgba, quadrant(material), material.golden);
    }
}

TEST_F(USDRenderMoonRayMtlxBlenderTest, BlenderShapedMaterialsMatchCyclesInMeanBrightnessAndColour)
{
    if (!moonRayOrSkip() || !CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    RenderedPlane moonRay;
    RenderedPlane cycles;
    ASSERT_TRUE(renderFixture(kMoonRayRendererId, &moonRay));
    ASSERT_TRUE(renderFixture(kRenderDelegateCyclesId, &cycles));
    for (const BlenderMaterial& material : kBlenderMaterials) {
        const std::vector<double> ours = materialMean(moonRay, material);
        const std::vector<double> theirs = materialMean(cycles, material);
        const std::string where = std::string(material.name) + ": MoonRay " + describeMean(ours) + ", Cycles " + describeMean(theirs);
        EXPECT_NEAR(luminance(theirs), luminance(ours), kCyclesLuminanceTolerance * luminance(theirs)) << where;
        const double ourSum = ours[0] + ours[1] + ours[2];
        const double theirSum = theirs[0] + theirs[1] + theirs[2];
        ASSERT_GT(ourSum, 0.) << where;
        ASSERT_GT(theirSum, 0.) << where;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(theirs[c] / theirSum, ours[c] / ourSum, kCyclesShareTolerance) << where << ", channel " << c;
        }
    }
}

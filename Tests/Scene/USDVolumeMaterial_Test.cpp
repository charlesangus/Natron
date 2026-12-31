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

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/base/plug/registry.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

// scene-volume.usda: an unbound volume /World/Smoke, a sphere left of centre on frame 1, in front
// of a white emissive card, seen through /World/Cam at kSize x kSize (VolumeRender_Test.cpp).
namespace {
const char* const kScene = NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda";
const char* const kCamera = "/World/Cam";
const char* const kVolume = "/World/Smoke";
const int kSize = 64;
// The frame 1 sphere's centre falls on column 22 of the middle rows.
const int kLeftX = 22;
const int kMiddleY = 32;
const int kHalfWindow = 2;

const PXR_NS::TfToken kCyclesContext("cycles");
const PXR_NS::TfToken kMoonRayContext("moonray");
const PXR_NS::TfToken kStormContext("glslfx");

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1. The dev image's /usr/local glvnd lists only NVIDIA, so EGL is pointed
// at the system's Mesa before its first use.
bool
skipWithoutGL()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::printf("[  SKIPPED ] Storm: %s\n", error.c_str());

    return true;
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

// The shader the material's volume output for context connects to, and the output's name.
PXR_NS::UsdShadeShader
volumeShaderOf(const PXR_NS::UsdShadeMaterial& material,
               const PXR_NS::TfToken& context,
               PXR_NS::TfToken* outputName = nullptr)
{
    const PXR_NS::UsdShadeOutput output = material.GetVolumeOutput(context);
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;

    if (!output || !output.GetConnectedSource(&source, &sourceName, &sourceType)) {
        return PXR_NS::UsdShadeShader();
    }
    if (outputName) {
        *outputName = sourceName;
    }

    return PXR_NS::UsdShadeShader(source.GetPrim());
}

// The shader shader's input name connects to, and its output's name.
PXR_NS::UsdShadeShader
sourceOf(const PXR_NS::UsdShadeShader& shader,
         const char* name,
         PXR_NS::TfToken* outputName = nullptr)
{
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;
    const PXR_NS::UsdShadeInput input = shader ? shader.GetInput(PXR_NS::TfToken(name)) : PXR_NS::UsdShadeInput();

    if (!input || !input.GetConnectedSource(&source, &sourceName, &sourceType)) {
        return PXR_NS::UsdShadeShader();
    }
    if (outputName) {
        *outputName = sourceName;
    }

    return PXR_NS::UsdShadeShader(source.GetPrim());
}

PXR_NS::TfToken
idOf(const PXR_NS::UsdShadeShader& shader)
{
    PXR_NS::TfToken id;

    if (shader) {
        shader.GetShaderId(&id);
    }

    return id;
}

template <typename T>
T
inputOf(const PXR_NS::UsdShadeShader& shader,
        const char* name,
        PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
{
    T value = T();
    const PXR_NS::UsdShadeInput input = shader ? shader.GetInput(PXR_NS::TfToken(name)) : PXR_NS::UsdShadeInput();

    EXPECT_TRUE(input && input.Get(&value, time)) << name;

    return value;
}

void
expectNear(const PXR_NS::GfVec3f& expected,
           const PXR_NS::GfVec3f& actual,
           const char* what)
{
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(expected[c], actual[c], 1e-5f) << what << " channel " << c;
    }
}

struct Render {
    std::vector<float> rgba;
};

// The mean of channel (3 for the red, green and blue together) over the window around the frame 1
// sphere's centre.
float
volumeMean(const Render& render,
           int channel = 3)
{
    double sum = 0.;
    int count = 0;
    for (int y = kMiddleY - kHalfWindow; y <= kMiddleY + kHalfWindow; ++y) {
        for (int x = kLeftX - kHalfWindow; x <= kLeftX + kHalfWindow; ++x) {
            const std::size_t i = ((std::size_t)y * (std::size_t)kSize + (std::size_t)x) * 4;
            for (int c = 0; c < 3; ++c) {
                if ((channel == 3) || (channel == c)) {
                    sum += render.rgba[i + c];
                    ++count;
                }
            }
        }
    }

    return (float)(sum / count);
}

// How much redder than blue the volume shows.
float
redOverBlue(const Render& render)
{
    return volumeMean(render, 0) - volumeMean(render, 2);
}
} // anonymous namespace

class USDVolumeMaterialTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::forget(this);
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr node(const char* pluginID,
                 const char* name)
    {
        NodePtr result = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(result)) << pluginID;
        if (result) {
            result->setScriptName(name);
        }

        return result;
    }

    template <typename KNOB>
    static KNOB* knob(const NodePtr& node,
                      const char* name)
    {
        KNOB* k = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_NE(k, nullptr) << node->getPluginID() << " has no knob " << name;

        return k;
    }

    static void setColor(const NodePtr& node,
                         const char* name,
                         double r,
                         double g,
                         double b)
    {
        KnobColor* color = knob<KnobColor>(node, name);
        if (color) {
            color->setValue(r, ViewSpec::all(), 0);
            color->setValue(g, ViewSpec::all(), 1);
            color->setValue(b, ViewSpec::all(), 2);
        }
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* k = knob<KnobDouble>(node, name);
        if (k) {
            k->setValue(value);
        }
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobString* k = knob<KnobString>(node, name);
        if (k) {
            k->setValue(value);
        }
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(ok) << error;

        return ok;
    }

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node)
    {
        ScenePayload payload;

        return evaluate(node, &payload) ? SceneOps::compose(payload) : PXR_NS::UsdStageRefPtr();
    }

    // The material node at its own path, composed alone.
    static PXR_NS::UsdShadeMaterial materialOf(const NodePtr& material,
                                               PXR_NS::UsdStageRefPtr* stage)
    {
        *stage = compose(material);
        KnobString* path = knob<KnobString>(material, kSceneParamPrimPath);
        if (!*stage || !path) {
            return PXR_NS::UsdShadeMaterial();
        }

        return PXR_NS::UsdShadeMaterial((*stage)->GetPrimAtPath(PXR_NS::SdfPath(path->getValue())));
    }

    /**
     * The fixture read by a USDRead into a USDAssignMaterial binding a USDVolumeMaterial to the
     * volume. Returns the assign node; *material gets the material node.
     **/
    NodePtr createGraph(NodePtr* material)
    {
        NodePtr read = node(PLUGINID_NATRON_USDREAD, "Read1");
        NodePtr volumeMaterial = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
        NodePtr assign = node(PLUGINID_NATRON_USDASSIGNMATERIAL, "Assign1");
        if (!read || !volumeMaterial || !assign) {
            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(read, kUSDReadParamFile);
        if (!file) {
            return NodePtr();
        }
        file->setValue(std::string(kScene));
        setString(assign, kUSDAssignMaterialParamPrimPattern, kVolume);
        EXPECT_TRUE(assign->connectInput(read, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(assign->connectInput(volumeMaterial, kUSDAssignMaterialInputMaterial));
        *material = volumeMaterial;

        return assign;
    }

    // The volume material bound to the fixture's volume in assign's scene.
    static PXR_NS::UsdShadeMaterial boundMaterial(const NodePtr& assign,
                                                  PXR_NS::UsdStageRefPtr* stage)
    {
        *stage = compose(assign);
        const PXR_NS::UsdPrim volume = *stage ? (*stage)->GetPrimAtPath(PXR_NS::SdfPath(kVolume)) : PXR_NS::UsdPrim();
        if (!volume) {
            ADD_FAILURE() << "no volume at " << kVolume;

            return PXR_NS::UsdShadeMaterial();
        }
        // USDAssignMaterial binds through a collection on an ancestor, so the volume itself carries
        // no binding API; the renderers resolve the material the way ComputeBoundMaterial does.
        return PXR_NS::UsdShadeMaterialBindingAPI(volume).ComputeBoundMaterial();
    }

    /**
     * assign's scene at frame 1 through the fixture's camera, rendered by renderer at kSize x kSize
     * with an engine of this test's own, kept from one render to the next as USDRender keeps its
     * own, so that a knob edit reaches the renderer as an edit of the scene it already has. False
     * after a gtest failure.
     **/
    bool render(const NodePtr& assign,
                const std::string& renderer,
                Render* out)
    {
        HydraRender::Request request;
        if (!evaluate(assign, &request.scene)) {
            return false;
        }
        std::string error;
        {
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(request.scene, SceneLoadSet::everything(), &error);
            if (!lease.getStage()) {
                ADD_FAILURE() << error;

                return false;
            }
            request.time = PXR_NS::UsdTimeCode(1.);
            if (!HydraRender::cameraFrustum(lease.getStage(), PXR_NS::SdfPath(kCamera), request.time, 1., HydraRender::eFitModeExpand, &request.frustum, &error)) {
                ADD_FAILURE() << error;

                return false;
            }
        }
        request.owner = this;
        request.width = kSize;
        request.height = kSize;
        request.renderer = renderer;
        request.camera = PXR_NS::SdfPath(kCamera);
        request.fit = HydraRender::eFitModeExpand;
        request.pixelAspect = 1.;
        HydraRender::Result result;
        const bool rendered = HydraRender::render(request, &result, &error);
        if (!rendered) {
            ADD_FAILURE() << renderer << ": " << error;

            return false;
        }
        if (result.rgba.size() != (std::size_t)kSize * (std::size_t)kSize * 4) {
            ADD_FAILURE() << renderer << " rendered " << result.rgba.size() << " values";

            return false;
        }
        out->rgba = result.rgba;

        return true;
    }

    /**
     * The volume grows thicker with Density, and its colour follows Color. With Absorption Color
     * black whatever Color does not scatter is absorbed, so Color is the medium's albedo and a red
     * Color shows red in the path tracers; a white one absorbs nothing, and every channel would
     * scatter all its light. Storm, which extinguishes alike in every channel, shows the colour
     * through its fill glow.
     **/
    void expectTheLookFollowsTheKnobs(const std::string& renderer)
    {
        NodePtr material;
        NodePtr assign = createGraph(&material);
        ASSERT_NE(assign, nullptr);

        Render thin;
        Render thick;
        setDouble(material, kUSDVolumeMaterialParamDensity, 0.25);
        ASSERT_TRUE(render(assign, renderer, &thin));
        setDouble(material, kUSDVolumeMaterialParamDensity, 4.);
        ASSERT_TRUE(render(assign, renderer, &thick));
        EXPECT_LT(volumeMean(thick), 0.8f * volumeMean(thin)) << renderer << ": density 4 " << volumeMean(thick) << ", density 0.25 " << volumeMean(thin);

        Render red;
        Render blue;
        setDouble(material, kUSDVolumeMaterialParamDensity, 4.);
        setColor(material, kUSDVolumeMaterialParamAbsorptionColor, 0., 0., 0.);
        setColor(material, kUSDVolumeMaterialParamColor, 1., 0.1, 0.1);
        ASSERT_TRUE(render(assign, renderer, &red));
        setColor(material, kUSDVolumeMaterialParamColor, 0.1, 0.1, 1.);
        ASSERT_TRUE(render(assign, renderer, &blue));
        EXPECT_GT(std::fabs(redOverBlue(red) - redOverBlue(blue)), 0.05f) << renderer << ": red minus blue with a red Color " << redOverBlue(red) << ", with a blue one " << redOverBlue(blue);
        const float redOfRed = volumeMean(red, 0);
        const float greenOfRed = volumeMean(red, 1);
        const float blueOfRed = volumeMean(red, 2);
        EXPECT_GT(redOfRed, greenOfRed) << renderer << ": the red look's red " << redOfRed << ", green " << greenOfRed;
        EXPECT_GT(redOfRed, blueOfRed) << renderer << ": the red look's red " << redOfRed << ", blue " << blueOfRed;
    }
};

// Fixed sampling for the path tracers while a test runs.
class RendererSettings {
public:
    explicit RendererSettings(const std::string& renderer)
        : _renderer(renderer)
    {
        if (renderer == kRenderDelegateCyclesId) {
            HydraRender::setRendererSettings(renderer, CyclesTestUtils::fixedSampling(16));
        } else if (renderer == kMoonRayRendererId) {
            std::map<std::string, PXR_NS::VtValue> settings;
            settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
            HydraRender::setRendererSettings(renderer, settings);
        }
    }

    ~RendererSettings()
    {
        HydraRender::setRendererSettings(_renderer, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
    }

private:
    std::string _renderer;
};

TEST_F(USDVolumeMaterialTest, AuthorsAVolumeShaderPerRenderer)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    EXPECT_EQ(0, material->getNInputs());
    setDouble(material, kUSDVolumeMaterialParamDensity, 2.5);
    setColor(material, kUSDVolumeMaterialParamColor, 0.2, 0.5, 0.8);
    setColor(material, kUSDVolumeMaterialParamAbsorptionColor, 0.25, 0., 1.);
    setDouble(material, kUSDVolumeMaterialParamAnisotropy, 0.3);
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 4.);
    setColor(material, kUSDVolumeMaterialParamEmissionColor, 1., 0.5, 0.25);
    setString(material, kUSDVolumeMaterialParamDensityGrid, "smoke");

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_EQ(std::string("/VolumeMaterial1"), shadeMaterial.GetPath().GetString());
    // The Material schema always defines outputs:surface, so the surface outputs are never empty;
    // what keeps a volume look off the surface terminal is that none of them is connected.
    for (const PXR_NS::UsdShadeOutput& surface : shadeMaterial.GetSurfaceOutputs()) {
        EXPECT_FALSE(surface.HasConnectedSource()) << surface.GetAttr().GetPath().GetString();
    }
    EXPECT_FALSE(bool(shadeMaterial.ComputeSurfaceSource({ kCyclesContext, kMoonRayContext, kStormContext, PXR_NS::UsdShadeTokens->universalRenderContext })));
    EXPECT_FALSE(bool(volumeShaderOf(shadeMaterial, PXR_NS::UsdShadeTokens->universalRenderContext)));

    // Cycles: hdCycles finds the volume terminal by the shader output named Volume.
    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext, &outputName);
    ASSERT_TRUE(bool(cycles));
    EXPECT_EQ(PXR_NS::TfToken("cycles_principled_volume"), idOf(cycles));
    EXPECT_EQ(PXR_NS::TfToken("Volume"), outputName);
    EXPECT_FLOAT_EQ(2.5f, inputOf<float>(cycles, "density"));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.5f, 0.8f), inputOf<PXR_NS::GfVec3f>(cycles, "color"), "color");
    expectNear(PXR_NS::GfVec3f(0.25f, 0.f, 1.f), inputOf<PXR_NS::GfVec3f>(cycles, "absorption_color"), "absorption_color");
    EXPECT_FLOAT_EQ(0.3f, inputOf<float>(cycles, "anisotropy"));
    expectNear(PXR_NS::GfVec3f(1.f, 0.5f, 0.25f), inputOf<PXR_NS::GfVec3f>(cycles, "emission_color"), "emission_color");
    EXPECT_EQ(std::string("smoke"), inputOf<std::string>(cycles, "density_attribute"));
    // The emission strength is Emission Strength times the emission grid, here the density grid.
    const PXR_NS::UsdShadeShader multiply = sourceOf(cycles, "emission_strength", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_math"), idOf(multiply));
    EXPECT_EQ(PXR_NS::TfToken("Value"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("multiply"), inputOf<PXR_NS::TfToken>(multiply, "math_type"));
    EXPECT_FLOAT_EQ(4.f, inputOf<float>(multiply, "value2"));
    const PXR_NS::UsdShadeShader grid = sourceOf(multiply, "value1", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_attribute"), idOf(grid));
    EXPECT_EQ(PXR_NS::TfToken("Fac"), outputName);
    EXPECT_EQ(std::string("smoke"), inputOf<std::string>(grid, "attribute"));

    // MoonRay: the extinction colour is Color + (1 - Color)(1 - sqrt(Absorption Color)), and the
    // diffuse colour Color over it.
    const PXR_NS::UsdShadeShader moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(moonRay));
    EXPECT_EQ(PXR_NS::TfToken("BaseVolume"), idOf(moonRay));
    EXPECT_FLOAT_EQ(2.5f, inputOf<float>(moonRay, "attenuation_intensity"));
    expectNear(PXR_NS::GfVec3f(0.6f, 1.f, 0.8f), inputOf<PXR_NS::GfVec3f>(moonRay, "attenuation_color"), "attenuation_color");
    expectNear(PXR_NS::GfVec3f(0.2f / 0.6f, 0.5f, 1.f), inputOf<PXR_NS::GfVec3f>(moonRay, "diffuse_color"), "diffuse_color");
    EXPECT_FLOAT_EQ(0.3f, inputOf<float>(moonRay, "anisotropy"));
    EXPECT_FLOAT_EQ(4.f, inputOf<float>(moonRay, "emission_intensity"));
    expectNear(PXR_NS::GfVec3f(1.f, 0.5f, 0.25f), inputOf<PXR_NS::GfVec3f>(moonRay, "emission_color"), "emission_color");

    // Storm: the installed glslfx, its grids read through field readers.
    const PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    PXR_NS::SdfAssetPath source;
    ASSERT_TRUE(storm.GetSourceAsset(&source, PXR_NS::TfToken("glslfx")));
    EXPECT_EQ(USDVolumeMaterial::getShaderPath(), source.GetAssetPath());
    EXPECT_FALSE(USDVolumeMaterial::getShaderPath().empty());
    EXPECT_FLOAT_EQ(2.5f, inputOf<float>(storm, "density"));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.5f, 0.8f), inputOf<PXR_NS::GfVec3f>(storm, "color"), "color");
    expectNear(PXR_NS::GfVec3f(0.25f, 0.f, 1.f), inputOf<PXR_NS::GfVec3f>(storm, "absorptionColor"), "absorptionColor");
    EXPECT_FLOAT_EQ(0.3f, inputOf<float>(storm, "anisotropy"));
    EXPECT_FLOAT_EQ(4.f, inputOf<float>(storm, "emissionStrength"));
    expectNear(PXR_NS::GfVec3f(1.f, 0.5f, 0.25f), inputOf<PXR_NS::GfVec3f>(storm, "emissionColor"), "emissionColor");
    for (const char* field : { "densityField", "emissionField" }) {
        const PXR_NS::UsdShadeShader reader = sourceOf(storm, field, &outputName);
        EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float"), idOf(reader)) << field;
        EXPECT_EQ(PXR_NS::TfToken("result"), outputName) << field;
        EXPECT_EQ(PXR_NS::TfToken("smoke"), inputOf<PXR_NS::TfToken>(reader, "fieldname")) << field;
    }
    EXPECT_FALSE(material->hasPersistentMessage());
}

TEST_F(USDVolumeMaterialTest, AnEmissionGridIsReadForTheEmission)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    setString(material, kUSDVolumeMaterialParamEmissionGrid, "heat");

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    EXPECT_EQ(std::string("density"), inputOf<std::string>(cycles, "density_attribute"));
    EXPECT_EQ(std::string("heat"), inputOf<std::string>(sourceOf(sourceOf(cycles, "emission_strength"), "value1"), "attribute"));
    const PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    EXPECT_EQ(PXR_NS::TfToken("density"), inputOf<PXR_NS::TfToken>(sourceOf(storm, "densityField"), "fieldname"));
    EXPECT_EQ(PXR_NS::TfToken("heat"), inputOf<PXR_NS::TfToken>(sourceOf(storm, "emissionField"), "fieldname"));
}

TEST_F(USDVolumeMaterialTest, AnEmissionColorFieldIsTheEmissionColour)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobString* colorField = knob<KnobString>(material, kUSDVolumeMaterialParamEmissionColorField);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    ASSERT_NE(colorField, nullptr);
    ASSERT_NE(mode, nullptr);
    EXPECT_EQ(std::string(), colorField->getValue());
    setString(material, kUSDVolumeMaterialParamEmissionGrid, "heat");
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    std::string blank;
    EXPECT_TRUE(stage->ExportToString(&blank, false));
    const auto hasChild = [&stage, &shadeMaterial](const char* name) {
        return stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name))).IsValid();
    };
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionColorField));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialStormEmissionColorField));
    PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionColorField))));
    EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float"), idOf(sourceOf(storm, "emissionField")));
    EXPECT_EQ(PXR_NS::TfToken("heat"), inputOf<PXR_NS::TfToken>(sourceOf(storm, "emissionField"), "fieldname"));

    colorField->setValue(std::string("emission"));
    mode->setValue((int)eUSDVolumeMaterialEmissionModeRamp);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));

    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    const PXR_NS::UsdShadeShader attribute = sourceOf(cycles, "emission_color", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_attribute"), idOf(attribute));
    EXPECT_EQ(PXR_NS::TfToken("Color"), outputName);
    EXPECT_EQ(std::string("emission"), inputOf<std::string>(attribute, "attribute"));
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesEmissionColorField)), attribute.GetPath());
    EXPECT_FALSE(bool(sourceOf(cycles, "emission_strength")));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(cycles, "emission_strength"));
    EXPECT_EQ(std::string("density"), inputOf<std::string>(cycles, "density_attribute"));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionGrid));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmission));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionRange));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionRamp));

    storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    const PXR_NS::UsdShadeShader reader = sourceOf(storm, "emissionField", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float3"), idOf(reader));
    EXPECT_EQ(PXR_NS::TfToken("result"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("emission"), inputOf<PXR_NS::TfToken>(reader, "fieldname"));
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialStormEmissionColorField)), reader.GetPath());
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(storm, kUSDVolumeMaterialStormUseEmissionColorField));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(storm, "emissionStrength"));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionRamp))));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialStormEmissionField));
    const PXR_NS::UsdShadeShader densityReader = sourceOf(storm, "densityField");
    EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float"), idOf(densityReader));
    EXPECT_EQ(PXR_NS::TfToken("density"), inputOf<PXR_NS::TfToken>(densityReader, "fieldname"));

    const PXR_NS::UsdShadeShader moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(moonRay));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(moonRay, "emission_intensity"));
    expectNear(PXR_NS::GfVec3f(1.f, 1.f, 1.f), inputOf<PXR_NS::GfVec3f>(moonRay, "emission_color"), "MoonRay emission_color");
    EXPECT_FALSE(material->hasPersistentMessage());

    colorField->setValue(std::string());
    mode->setValue((int)eUSDVolumeMaterialEmissionModeGrid);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    std::string blankAgain;
    EXPECT_TRUE(stage->ExportToString(&blankAgain, false));
    EXPECT_EQ(blank, blankAgain);
}

// In the Ramp mode every renderer colours the emission by the emission grid through the ramp and
// the range; all three keep the flat colour in the Grid mode.
TEST_F(USDVolumeMaterialTest, TheEmissionRampColoursEveryRendererByTheEmissionGrid)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    KnobParametric* ramp = knob<KnobParametric>(material, kUSDVolumeMaterialParamEmissionColorRamp);
    KnobDouble* range = knob<KnobDouble>(material, kUSDVolumeMaterialParamEmissionRange);
    ASSERT_NE(mode, nullptr);
    ASSERT_NE(ramp, nullptr);
    ASSERT_NE(range, nullptr);
    EXPECT_EQ((int)eUSDVolumeMaterialEmissionModeGrid, mode->getValue());
    EXPECT_DOUBLE_EQ(0., range->getValue(0));
    EXPECT_DOUBLE_EQ(1., range->getValue(1));
    setString(material, kUSDVolumeMaterialParamEmissionGrid, "flames");
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 3.);
    setColor(material, kUSDVolumeMaterialParamEmissionColor, 0.2, 0.4, 0.6);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeRamp);
    range->setValue(0.5, ViewSpec::all(), 0);
    range->setValue(2., ViewSpec::all(), 1);
    // A third of the way along the ramp is Storm stop 5 and Cycles colour 85; its red goes to 0.
    const int kStormStop = 5;
    const int kCyclesStop = 85;
    const double kEdited = 1. / 3.;
    const StatusEnum added = ramp->addControlPoint(eValueChangedReasonUserEdited, 0, kEdited, 0., eKeyframeTypeLinear);
    EXPECT_EQ(eStatusOK, added);
    const auto expectedAt = [kEdited](double position) {
        const USDVolumeMaterial::RampColor fire = USDVolumeMaterial::getFireRampColor(position);

        return PXR_NS::GfVec3f((position == kEdited) ? 0.f : fire[0], fire[1], fire[2]);
    };

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));

    PXR_NS::TfToken outputName;
    PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    const PXR_NS::UsdShadeShader rgbRamp = sourceOf(cycles, "emission_color", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_rgb_ramp"), idOf(rgbRamp));
    EXPECT_EQ(PXR_NS::TfToken("Color"), outputName);
    const PXR_NS::VtVec3fArray colors = inputOf<PXR_NS::VtVec3fArray>(rgbRamp, "ramp");
    const PXR_NS::VtFloatArray alphas = inputOf<PXR_NS::VtFloatArray>(rgbRamp, "ramp_alpha");
    ASSERT_EQ((std::size_t)USDVolumeMaterial::kCyclesRampStops, colors.size());
    ASSERT_EQ(colors.size(), alphas.size());
    expectNear(expectedAt(0.), colors[0], "ramp first");
    expectNear(expectedAt(kEdited), colors[kCyclesStop], "ramp edited");
    expectNear(expectedAt(1.), colors[colors.size() - 1], "ramp last");
    EXPECT_FLOAT_EQ(1.f, alphas[0]);
    const PXR_NS::UsdShadeShader mapRange = sourceOf(rgbRamp, "fac", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_map_range"), idOf(mapRange));
    EXPECT_EQ(PXR_NS::TfToken("Result"), outputName);
    EXPECT_FLOAT_EQ(0.5f, inputOf<float>(mapRange, "from_min"));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(mapRange, "from_max"));
    const PXR_NS::UsdShadeShader rangeGrid = sourceOf(mapRange, "value", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_attribute"), idOf(rangeGrid));
    EXPECT_EQ(PXR_NS::TfToken("Fac"), outputName);
    EXPECT_EQ(std::string("flames"), inputOf<std::string>(rangeGrid, "attribute"));
    // The ramp's colour carries the brightness, so Emission Strength is the strength unscaled by the grid.
    EXPECT_FALSE(bool(sourceOf(cycles, "emission_strength")));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(cycles, "emission_strength"));
    EXPECT_FALSE(stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesEmission))).IsValid());

    PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(storm, kUSDVolumeMaterialStormUseEmissionRamp));
    EXPECT_FLOAT_EQ(0.5f, inputOf<float>(storm, kUSDVolumeMaterialStormEmissionRangeMin));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(storm, kUSDVolumeMaterialStormEmissionRangeMax));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(storm, "emissionStrength"));
    expectNear(expectedAt(0.), inputOf<PXR_NS::GfVec3f>(storm, USDVolumeMaterial::getStormRampStopName(0).c_str()), "stop first");
    expectNear(expectedAt(kEdited), inputOf<PXR_NS::GfVec3f>(storm, USDVolumeMaterial::getStormRampStopName(kStormStop).c_str()), "stop edited");
    expectNear(expectedAt(1.), inputOf<PXR_NS::GfVec3f>(storm, USDVolumeMaterial::getStormRampStopName(USDVolumeMaterial::kStormRampStops - 1).c_str()), "stop last");
    EXPECT_EQ(PXR_NS::TfToken("flames"), inputOf<PXR_NS::TfToken>(sourceOf(storm, "emissionField"), "fieldname"));

    // MoonRay takes the same map chain as alongside a second or scatter emission, with black added.
    const auto pathOf = [&shadeMaterial](const char* name) { return shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name)); };
    PXR_NS::UsdShadeShader moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(moonRay));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(moonRay, "emission_intensity"));
    const PXR_NS::UsdShadeShader moonRayEmission = sourceOf(moonRay, "emission_color", &outputName);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmission), moonRayEmission.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("OpMap"), idOf(moonRayEmission));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("add"), inputOf<PXR_NS::TfToken>(moonRayEmission, "operation"));
    EXPECT_FALSE(bool(sourceOf(moonRayEmission, "op2")));
    expectNear(PXR_NS::GfVec3f(0.f, 0.f, 0.f), inputOf<PXR_NS::GfVec3f>(moonRayEmission, "op2"), "MoonRay black added");
    const PXR_NS::UsdShadeShader moonRayPrimary = sourceOf(moonRayEmission, "op1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayPrimaryEmission), moonRayPrimary.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("multiply"), inputOf<PXR_NS::TfToken>(moonRayPrimary, "operation"));
    expectNear(PXR_NS::GfVec3f(3.f, 3.f, 3.f), inputOf<PXR_NS::GfVec3f>(moonRayPrimary, "op2"), "MoonRay strength");
    const PXR_NS::UsdShadeShader rampMap = sourceOf(moonRayPrimary, "op1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmissionRamp), rampMap.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("RampMap"), idOf(rampMap));
    EXPECT_EQ(PXR_NS::TfToken("input"), inputOf<PXR_NS::TfToken>(rampMap, "ramp_type"));
    const PXR_NS::VtFloatArray rampPositions = inputOf<PXR_NS::VtFloatArray>(rampMap, "positions");
    const PXR_NS::VtVec3fArray rampColors = inputOf<PXR_NS::VtVec3fArray>(rampMap, "colors");
    ASSERT_EQ((std::size_t)USDVolumeMaterial::kMoonRayRampStops, rampPositions.size());
    ASSERT_EQ(rampPositions.size(), rampColors.size());
    EXPECT_FLOAT_EQ(0.5f, rampPositions[0]);
    EXPECT_FLOAT_EQ(2.f, rampPositions[rampPositions.size() - 1]);
    expectNear(expectedAt(0.), rampColors[0], "MoonRay ramp first");
    expectNear(expectedAt(1.), rampColors[rampColors.size() - 1], "MoonRay ramp last");
    const PXR_NS::UsdShadeShader rampChannel = sourceOf(rampMap, "input");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmissionChannel), rampChannel.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("RgbToFloatMap"), idOf(rampChannel));
    EXPECT_EQ(PXR_NS::TfToken("r"), inputOf<PXR_NS::TfToken>(rampChannel, "mode"));
    const PXR_NS::UsdShadeShader rampGrid = sourceOf(rampChannel, "input");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmissionGrid), rampGrid.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("OpenVdbMap"), idOf(rampGrid));
    EXPECT_EQ(PXR_NS::TfToken("from OpenVdbGeometry"), inputOf<PXR_NS::TfToken>(rampGrid, "vdb_source"));
    EXPECT_EQ(std::string("flames"), inputOf<std::string>(rampGrid, "grid_name"));

    mode->setValue((int)eUSDVolumeMaterialEmissionModeGrid);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    EXPECT_FALSE(bool(sourceOf(cycles, "emission_color")));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f), inputOf<PXR_NS::GfVec3f>(cycles, "emission_color"), "Cycles flat emission_color");
    EXPECT_FALSE(stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesEmissionRamp))).IsValid());
    const PXR_NS::UsdShadeShader flatMultiply = sourceOf(cycles, "emission_strength");
    EXPECT_EQ(PXR_NS::TfToken("cycles_math"), idOf(flatMultiply));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(flatMultiply, "value2"));
    EXPECT_EQ(std::string("flames"), inputOf<std::string>(sourceOf(flatMultiply, "value1"), "attribute"));
    storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionRamp))));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f), inputOf<PXR_NS::GfVec3f>(storm, "emissionColor"), "Storm flat emissionColor");
    moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(moonRay));
    EXPECT_FALSE(bool(sourceOf(moonRay, "emission_color")));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(moonRay, "emission_intensity"));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f), inputOf<PXR_NS::GfVec3f>(moonRay, "emission_color"), "MoonRay flat emission_color");
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialMoonRayEmission)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialMoonRayEmissionRamp)).IsValid());
    EXPECT_FALSE(material->hasPersistentMessage());
}

TEST_F(USDVolumeMaterialTest, AnimatedKnobsAreSampled)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobColor* color = knob<KnobColor>(material, kUSDVolumeMaterialParamColor);
    KnobDouble* density = knob<KnobDouble>(material, kUSDVolumeMaterialParamDensity);
    ASSERT_NE(color, nullptr);
    ASSERT_NE(density, nullptr);
    for (int c = 0; c < 3; ++c) {
        color->setValueAtTime(1., 0.25, ViewSpec::all(), c);
        color->setValueAtTime(11., 1., ViewSpec::all(), c);
    }
    density->setValueAtTime(1., 1., ViewSpec::all(), 0);
    density->setValueAtTime(11., 3., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(cycles, "density", PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(cycles, "density", PXR_NS::UsdTimeCode(11.)));
    // With no absorption the extinction colour is white whatever Color is, and the diffuse colour
    // Color itself.
    const PXR_NS::UsdShadeShader moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    expectNear(PXR_NS::GfVec3f(0.25f), inputOf<PXR_NS::GfVec3f>(moonRay, "diffuse_color", PXR_NS::UsdTimeCode(1.)), "frame 1");
    expectNear(PXR_NS::GfVec3f(1.f), inputOf<PXR_NS::GfVec3f>(moonRay, "diffuse_color", PXR_NS::UsdTimeCode(11.)), "frame 11");
    expectNear(PXR_NS::GfVec3f(1.f), inputOf<PXR_NS::GfVec3f>(moonRay, "attenuation_color", PXR_NS::UsdTimeCode(1.)), "frame 1");
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(volumeShaderOf(shadeMaterial, kStormContext), "density", PXR_NS::UsdTimeCode(11.)));
}

TEST_F(USDVolumeMaterialTest, TheAssignedMaterialReachesTheVolume)
{
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdShadeMaterial bound = boundMaterial(assign, &stage);
    ASSERT_TRUE(bool(bound));
    for (const PXR_NS::TfToken& context : { kCyclesContext, kMoonRayContext, kStormContext }) {
        EXPECT_TRUE(bool(bound.ComputeVolumeSource({ context }))) << context.GetString();
    }
    EXPECT_FALSE(assign->hasPersistentMessage());
}

TEST_F(USDVolumeMaterialTest, AGridTheVolumeLacksWarnsOnTheAssignWhenReadAndClearsWhenFixed)
{
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);

    setString(material, kUSDVolumeMaterialParamEmissionGrid, "temperature");
    PXR_NS::UsdStageRefPtr stage;
    (void)boundMaterial(assign, &stage);
    EXPECT_FALSE(assign->hasPersistentMessage()) << "an emission grid is not needed while Emission Strength is 0";

    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);
    (void)boundMaterial(assign, &stage);
    QString message;
    int type = 0;
    assign->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QLatin1String("temperature"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QLatin1String(kVolume))) << message.toStdString();
    EXPECT_FALSE(message.contains(QLatin1String("grid density"))) << message.toStdString();

    setString(material, kUSDVolumeMaterialParamEmissionGrid, "density");
    (void)boundMaterial(assign, &stage);
    EXPECT_FALSE(assign->hasPersistentMessage());

    setString(material, kUSDVolumeMaterialParamEmissionGrid, std::string());
    (void)boundMaterial(assign, &stage);
    EXPECT_FALSE(assign->hasPersistentMessage());
}

// The shader named name under the material.
static PXR_NS::UsdShadeShader
childShader(const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::UsdShadeMaterial& material,
            const char* name)
{
    return PXR_NS::UsdShadeShader(stage->GetPrimAtPath(material.GetPath().AppendChild(PXR_NS::TfToken(name))));
}

// The Blackbody mode reads the temperature into Cycles' blackbody node for the colour and into the
// luminance fit for the brightness, and into Storm's Planck function.
TEST_F(USDVolumeMaterialTest, TheBlackbodyIsAuthoredForCyclesAndStorm)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    KnobBool* normalize = knob<KnobBool>(material, kUSDVolumeMaterialParamNormalize);
    ASSERT_NE(mode, nullptr);
    ASSERT_NE(normalize, nullptr);
    EXPECT_TRUE(normalize->getValue());
    EXPECT_EQ(std::string("temperature"), knob<KnobString>(material, kUSDVolumeMaterialParamTemperatureField)->getValue());
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "heat");
    setDouble(material, kUSDVolumeMaterialParamKelvinMin, 500.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMax, 4000.);
    setDouble(material, kUSDVolumeMaterialParamIntensity, 3.);
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);
    setString(material, kUSDVolumeMaterialParamEmissionColorField, "emission");

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
    const auto hasChild = [&stage, &shadeMaterial](const char* name) {
        return stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name))).IsValid();
    };
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionGrid));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionColorField));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionRamp));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialStormEmissionColorField));

    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    const PXR_NS::UsdShadeShader blackbody = sourceOf(cycles, "emission_color", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_blackbody"), idOf(blackbody));
    EXPECT_EQ(PXR_NS::TfToken("Color"), outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesBlackbody)), blackbody.GetPath());
    // Temperatures past Kelvin Min and Kelvin Max clamp to them, as in MoonRay's Planck table.
    const PXR_NS::UsdShadeShader kelvinClamp = sourceOf(blackbody, "temperature", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_clamp"), idOf(kelvinClamp));
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesKelvinClamp)), kelvinClamp.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("Result"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("range"), inputOf<PXR_NS::TfToken>(kelvinClamp, "clamp_type"));
    EXPECT_FLOAT_EQ(500.f, inputOf<float>(kelvinClamp, "min"));
    EXPECT_FLOAT_EQ(4000.f, inputOf<float>(kelvinClamp, "max"));
    const PXR_NS::UsdShadeShader kelvin = sourceOf(kelvinClamp, "value", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_map_range"), idOf(kelvin));
    EXPECT_EQ(PXR_NS::TfToken("Result"), outputName);
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(kelvin, "from_min"));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(kelvin, "from_max"));
    EXPECT_FLOAT_EQ(500.f, inputOf<float>(kelvin, "to_min"));
    EXPECT_FLOAT_EQ(4000.f, inputOf<float>(kelvin, "to_max"));
    const PXR_NS::UsdShadeShader temperature = sourceOf(kelvin, "value", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("cycles_attribute"), idOf(temperature));
    EXPECT_EQ(PXR_NS::TfToken("Fac"), outputName);
    EXPECT_EQ(std::string("heat"), inputOf<std::string>(temperature, "attribute"));

    const PXR_NS::UsdShadeShader emission = sourceOf(cycles, "emission_strength", &outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesEmission)), emission.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("multiply"), inputOf<PXR_NS::TfToken>(emission, "math_type"));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(emission, "value2"));
    const PXR_NS::UsdShadeShader floor = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesKelvinFloor);
    const PXR_NS::UsdShadeShader inverse = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesInverseKelvin);
    const PXR_NS::UsdShadeShader slope = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesLuminanceSlope);
    const PXR_NS::UsdShadeShader inverseTerms = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesLuminanceInverseTerms);
    const PXR_NS::UsdShadeShader logKelvin = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesLogKelvin);
    const PXR_NS::UsdShadeShader exponent = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesLuminanceExponent);
    const PXR_NS::UsdShadeShader luminance = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesLuminance);
    EXPECT_EQ(luminance.GetPath(), sourceOf(emission, "value1").GetPath());
    EXPECT_EQ(exponent.GetPath(), sourceOf(luminance, "value1").GetPath());
    EXPECT_EQ(logKelvin.GetPath(), sourceOf(exponent, "value1").GetPath());
    EXPECT_EQ(inverseTerms.GetPath(), sourceOf(exponent, "value3").GetPath());
    EXPECT_EQ(floor.GetPath(), sourceOf(logKelvin, "value1").GetPath());
    EXPECT_EQ(slope.GetPath(), sourceOf(inverseTerms, "value1").GetPath());
    EXPECT_EQ(inverse.GetPath(), sourceOf(inverseTerms, "value2").GetPath());
    EXPECT_EQ(inverse.GetPath(), sourceOf(slope, "value1").GetPath());
    EXPECT_EQ(floor.GetPath(), sourceOf(inverse, "value2").GetPath());
    EXPECT_EQ(kelvinClamp.GetPath(), sourceOf(floor, "value1").GetPath());
    EXPECT_EQ(PXR_NS::TfToken("maximum"), inputOf<PXR_NS::TfToken>(floor, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("divide"), inputOf<PXR_NS::TfToken>(inverse, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("multiply_add"), inputOf<PXR_NS::TfToken>(slope, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("multiply_add"), inputOf<PXR_NS::TfToken>(inverseTerms, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("logarithm"), inputOf<PXR_NS::TfToken>(logKelvin, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("multiply_add"), inputOf<PXR_NS::TfToken>(exponent, "math_type"));
    EXPECT_EQ(PXR_NS::TfToken("exponent"), inputOf<PXR_NS::TfToken>(luminance, "math_type"));

    // The chain, run as Cycles runs its math nodes, gives the blackbody's luminance.
    for (double t = 500.; t <= 12000.; t += 500.) {
        const double floorValue = (std::max)(t, (double)inputOf<float>(floor, "value2"));
        const double inverseValue = inputOf<float>(inverse, "value1") / floorValue;
        const double slopeValue = inverseValue * inputOf<float>(slope, "value2") + inputOf<float>(slope, "value3");
        const double termsValue = slopeValue * inverseValue + inputOf<float>(inverseTerms, "value3");
        const double logValue = std::log(floorValue) / std::log((double)inputOf<float>(logKelvin, "value2"));
        const double value = std::exp(logValue * inputOf<float>(exponent, "value2") + termsValue);
        const double spectral = USDVolumeMaterial::getBlackbodyLuminance(t);
        EXPECT_NEAR(1., value / USDVolumeMaterial::getBlackbodyLuminanceFit(t), 1e-3) << t << " K";
        EXPECT_NEAR(1., value / spectral, 0.03) << t << " K: the chain " << value << ", the spectrum " << spectral;
    }

    PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    const PXR_NS::UsdShadeShader reader = sourceOf(storm, "emissionField");
    EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float"), idOf(reader));
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialStormEmissionField)), reader.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("heat"), inputOf<PXR_NS::TfToken>(reader, "fieldname"));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(storm, kUSDVolumeMaterialStormUseBlackbody));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(storm, kUSDVolumeMaterialStormBlackbodyNormalize));
    EXPECT_FLOAT_EQ(500.f, inputOf<float>(storm, kUSDVolumeMaterialParamKelvinMin));
    EXPECT_FLOAT_EQ(4000.f, inputOf<float>(storm, kUSDVolumeMaterialParamKelvinMax));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(storm, "emissionStrength"));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionColorField))));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionRamp))));

    // Off, the temperature is in kelvin, clamped to Kelvin Min and Kelvin Max, given either way round.
    normalize->setValue(false);
    setDouble(material, kUSDVolumeMaterialParamKelvinMin, 6500.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMax, 1000.);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesKelvin));
    const PXR_NS::UsdShadeShader rawBlackbody = sourceOf(volumeShaderOf(shadeMaterial, kCyclesContext), "emission_color");
    const PXR_NS::UsdShadeShader rawClamp = sourceOf(rawBlackbody, "temperature", &outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesKelvinClamp)), rawClamp.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("Result"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("range"), inputOf<PXR_NS::TfToken>(rawClamp, "clamp_type"));
    EXPECT_FLOAT_EQ(6500.f, inputOf<float>(rawClamp, "min"));
    EXPECT_FLOAT_EQ(1000.f, inputOf<float>(rawClamp, "max"));
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialCyclesTemperature)), sourceOf(rawClamp, "value", &outputName).GetPath());
    EXPECT_EQ(PXR_NS::TfToken("Fac"), outputName);
    EXPECT_EQ(rawClamp.GetPath(), sourceOf(childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesKelvinFloor), "value1").GetPath());
    storm = volumeShaderOf(shadeMaterial, kStormContext);
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(storm, kUSDVolumeMaterialStormBlackbodyNormalize));
    EXPECT_FLOAT_EQ(6500.f, inputOf<float>(storm, kUSDVolumeMaterialParamKelvinMin));
    EXPECT_FLOAT_EQ(1000.f, inputOf<float>(storm, kUSDVolumeMaterialParamKelvinMax));
}

// MoonRay's BaseVolume takes its emission colour from the volume's own temperature grid, read by an
// OpenVdbMap through RgbToFloatMap into a RampMap that holds the Planck colour from Kelvin Min to
// Kelvin Max, brightness included, so it runs from a dim red to a bright white.
TEST_F(USDVolumeMaterialTest, TheBlackbodyIsAuthoredForMoonRay)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    KnobBool* normalize = knob<KnobBool>(material, kUSDVolumeMaterialParamNormalize);
    ASSERT_NE(mode, nullptr);
    ASSERT_NE(normalize, nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "heat");
    setDouble(material, kUSDVolumeMaterialParamKelvinMin, 1000.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMax, 6500.);
    setDouble(material, kUSDVolumeMaterialParamIntensity, 3.);
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);
    setColor(material, kUSDVolumeMaterialParamEmissionColor, 0.1, 0.2, 0.3);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());

    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader volume = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ(PXR_NS::TfToken("BaseVolume"), idOf(volume));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(volume, "emission_intensity"));
    const PXR_NS::UsdShadeShader ramp = sourceOf(volume, "emission_color", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("RampMap"), idOf(ramp));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayBlackbody)), ramp.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("input"), inputOf<PXR_NS::TfToken>(ramp, "ramp_type"));
    const PXR_NS::UsdShadeShader channel = sourceOf(ramp, "input", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("RgbToFloatMap"), idOf(channel));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayTemperatureChannel)), channel.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("r"), inputOf<PXR_NS::TfToken>(channel, "mode"));
    const PXR_NS::UsdShadeShader temperature = sourceOf(channel, "input", &outputName);
    EXPECT_EQ(PXR_NS::TfToken("OpenVdbMap"), idOf(temperature));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayTemperature)), temperature.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("from OpenVdbGeometry"), inputOf<PXR_NS::TfToken>(temperature, "vdb_source"));
    EXPECT_EQ(std::string("heat"), inputOf<std::string>(temperature, "grid_name"));
    // Left unset, the map is pointed at whichever volume the material is bound to.
    EXPECT_FALSE(bool(temperature.GetInput(PXR_NS::TfToken("openvdb_geometry"))));
    EXPECT_FALSE(bool(temperature.GetInput(PXR_NS::TfToken("texture"))));

    const int stops = USDVolumeMaterial::kMoonRayBlackbodyStops;
    EXPECT_LE(stops, 20);
    double xyzToWorking[9];
    ASSERT_TRUE(USDVolumeMaterial::getXyzToWorking(material->getEffectInstance().get(), xyzToWorking));
    const auto expectTheTable = [&](double low,
                                    double high,
                                    double firstPosition,
                                    double lastPosition) {
        // Each materialOf() composes a new stage, so the shader is looked up again on it.
        const PXR_NS::UsdShadeShader table = childShader(stage, shadeMaterial, kUSDVolumeMaterialMoonRayBlackbody);
        const PXR_NS::VtFloatArray positions = inputOf<PXR_NS::VtFloatArray>(table, "positions");
        const PXR_NS::VtVec3fArray colors = inputOf<PXR_NS::VtVec3fArray>(table, "colors");
        const PXR_NS::VtIntArray interpolations = inputOf<PXR_NS::VtIntArray>(table, "interpolations");
        ASSERT_EQ((std::size_t)stops, positions.size());
        ASSERT_EQ((std::size_t)stops, colors.size());
        ASSERT_EQ((std::size_t)stops, interpolations.size());
        double previousLuminance = -1.;
        double previousBlue = -1.;
        for (int i = 0; i < stops; ++i) {
            const double fraction = double(i) / (stops - 1);
            const double kelvin = low + (high - low) * fraction;
            EXPECT_NEAR(firstPosition + (lastPosition - firstPosition) * fraction, positions[i], 1e-3 * (std::max)(1., std::fabs(lastPosition))) << i;
            const USDVolumeMaterial::RampColor expected = USDVolumeMaterial::getBlackbodyEmission(kelvin, xyzToWorking);
            expectNear(PXR_NS::GfVec3f(expected[0], expected[1], expected[2]), colors[i], "stop colour");
            EXPECT_EQ(1, interpolations[i]) << i;
            const double luminance = 0.2126 * colors[i][0] + 0.7152 * colors[i][1] + 0.0722 * colors[i][2];
            EXPECT_GT(luminance, previousLuminance) << kelvin << " K";
            ASSERT_GT(colors[i][0], 0.f) << kelvin << " K";
            // In a narrow working space the blue of the coolest stops is clamped to nothing.
            const double blue = (double)colors[i][2] / colors[i][0];
            EXPECT_GE(blue, previousBlue) << kelvin << " K";
            previousLuminance = luminance;
            previousBlue = blue;
        }
        const PXR_NS::GfVec3f cool = colors[0];
        const PXR_NS::GfVec3f hot = colors[stops - 1];
        EXPECT_GT(cool[0], 5.f * cool[1]) << "the cool end is not red";
        EXPECT_GT(hot[2] / hot[0], cool[2] / cool[0]) << "the table does not whiten";
        EXPECT_NEAR(1., hot[1] / hot[0], 0.1) << "the hot end is not white";
        EXPECT_NEAR(1., hot[2] / hot[0], 0.1) << "the hot end is not white";
    };

    // Normalized, the grid's 0 to 1 is the table's.
    expectTheTable(1000., 6500., 0., 1.);

    // Off, the grid is read in kelvin, so the table is laid out in kelvin, cool end first whichever
    // way round Kelvin Min and Kelvin Max are.
    normalize->setValue(false);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    expectTheTable(1000., 6500., 1000., 6500.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMin, 6500.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMax, 1000.);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    expectTheTable(1000., 6500., 1000., 6500.);

    // One temperature throughout still gives RampMap positions in order.
    setDouble(material, kUSDVolumeMaterialParamKelvinMin, 3000.);
    setDouble(material, kUSDVolumeMaterialParamKelvinMax, 3000.);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    const PXR_NS::VtFloatArray positions = inputOf<PXR_NS::VtFloatArray>(childShader(stage, shadeMaterial, kUSDVolumeMaterialMoonRayBlackbody), "positions");
    ASSERT_EQ((std::size_t)stops, positions.size());
    EXPECT_FLOAT_EQ(3000.f, positions[0]);
    for (int i = 1; i < stops; ++i) {
        EXPECT_GT(positions[i], positions[i - 1]) << i;
        EXPECT_NEAR(3000.f, positions[i], 0.01f) << i;
    }

    // Another mode drops the network and gives MoonRay back Emission Strength and Emission Color.
    mode->setValue((int)eUSDVolumeMaterialEmissionModeGrid);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayBlackbody))).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayTemperature))).IsValid());
    const PXR_NS::UsdShadeShader gridVolume = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(gridVolume));
    EXPECT_FALSE(bool(sourceOf(gridVolume, "emission_color")));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(gridVolume, "emission_intensity"));
    expectNear(PXR_NS::GfVec3f(0.1f, 0.2f, 0.3f), inputOf<PXR_NS::GfVec3f>(gridVolume, "emission_color"), "emission colour");
}

namespace {

typedef std::array<double, 9> Matrix3;

Matrix3
invert(const Matrix3& m)
{
    const double c0 = m[4] * m[8] - m[5] * m[7];
    const double c1 = m[5] * m[6] - m[3] * m[8];
    const double c2 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    const Matrix3 result = { { c0 / det, (m[2] * m[7] - m[1] * m[8]) / det, (m[1] * m[5] - m[2] * m[4]) / det,
                               c1 / det, (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
                               c2 / det, (m[1] * m[6] - m[0] * m[7]) / det, (m[0] * m[4] - m[1] * m[3]) / det } };

    return result;
}

// The project's XYZ to working-space matrix, with the working space switched to workingSpace
// first when it is not null.
Matrix3
xyzToWorking(const char* workingSpace)
{
    const ProjectPtr project = appPTR->getTopLevelInstance()->getProject();
    if (workingSpace) {
        KnobChoicePtr knobChoice = project->getKnobByNameAndType<KnobChoice>("workingSpace");
        EXPECT_TRUE(bool(knobChoice));
        if (knobChoice) {
            knobChoice->setValueFromID(workingSpace, 0);
        }
        EXPECT_EQ(std::string(workingSpace), project->getWorkingColorSpace());
    }
    double m[9];
    EXPECT_TRUE(project->getColorManagement()->getWorkingToXYZ(m));
    const Matrix3 workingToXYZ = { { m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8] } };

    return invert(workingToXYZ);
}

// The Planck colour converted from CIE XYZ, clamped in the working space: a clamp in Rec.709 first
// would lose the blue a wider space keeps below about 2000 K. A blackbody's XYZ is never
// negative, so the identity matrix's clamp leaves it whole.
PXR_NS::GfVec3f
blackbodyInWorking(const Matrix3& xyzToWorkingMatrix,
                   double kelvin)
{
    const double identity[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    const USDVolumeMaterial::RampColor xyz = USDVolumeMaterial::getBlackbodyEmission(kelvin, identity);
    float out[3];
    for (int r = 0; r < 3; ++r) {
        const double value = xyzToWorkingMatrix[3 * r] * xyz[0] + xyzToWorkingMatrix[3 * r + 1] * xyz[1] + xyzToWorkingMatrix[3 * r + 2] * xyz[2];
        out[r] = (float)(std::max)(value, 0.);
    }

    return PXR_NS::GfVec3f(out[0], out[1], out[2]);
}

} // namespace

class USDVolumeMaterialBlackbodySpaceTest
    : public USDVolumeMaterialTest {
protected:
    NodePtr blackbodyMaterial()
    {
        NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
        EXPECT_NE(material, nullptr);
        knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode)->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
        setString(material, kUSDVolumeMaterialParamTemperatureField, "heat");
        setDouble(material, kUSDVolumeMaterialParamKelvinMin, 1000.);
        setDouble(material, kUSDVolumeMaterialParamKelvinMax, 6500.);

        return material;
    }

    PXR_NS::VtVec3fArray moonRayColors(const NodePtr& material)
    {
        PXR_NS::UsdStageRefPtr stage;
        PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
        EXPECT_TRUE(bool(shadeMaterial));
        if (!shadeMaterial) {
            return PXR_NS::VtVec3fArray();
        }
        const PXR_NS::UsdShadeShader table = childShader(stage, shadeMaterial, kUSDVolumeMaterialMoonRayBlackbody);

        return inputOf<PXR_NS::VtVec3fArray>(table, "colors");
    }

    void expectTheRampIn(const Matrix3& toWorking,
                         const PXR_NS::VtVec3fArray& colors)
    {
        const int stops = USDVolumeMaterial::kMoonRayBlackbodyStops;
        ASSERT_EQ((std::size_t)stops, colors.size());
        for (int i = 0; i < stops; ++i) {
            const double kelvin = 1000. + (6500. - 1000.) * double(i) / (stops - 1);
            const PXR_NS::GfVec3f expected = blackbodyInWorking(toWorking, kelvin);
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(expected[c], colors[i][c], 1e-4 * (std::max)(1.f, std::fabs(expected[c]))) << kelvin << " K channel " << c;
            }
        }
    }

    void expectMoonRayRamp(const char* workingSpace)
    {
        const Matrix3 toWorking = xyzToWorking(workingSpace);
        NodePtr material = blackbodyMaterial();
        expectTheRampIn(toWorking, moonRayColors(material));
    }

    void expectStormRows(const char* workingSpace)
    {
        const Matrix3 toWorking = xyzToWorking(workingSpace);
        NodePtr material = blackbodyMaterial();
        PXR_NS::UsdStageRefPtr stage;
        PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
        ASSERT_TRUE(bool(shadeMaterial));
        const PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
        ASSERT_TRUE(bool(storm));
        const char* const names[3] = { "blackbodyXyzToWorkingR", "blackbodyXyzToWorkingG", "blackbodyXyzToWorkingB" };
        for (int r = 0; r < 3; ++r) {
            ASSERT_TRUE(bool(storm.GetInput(PXR_NS::TfToken(names[r])))) << names[r];
            const PXR_NS::GfVec3f row = inputOf<PXR_NS::GfVec3f>(storm, names[r]);
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(toWorking[3 * r + c], row[c], 1e-4 * (std::max)(1., std::fabs(toWorking[3 * r + c]))) << names[r] << " component " << c;
            }
        }
    }
};

TEST_F(USDVolumeMaterialBlackbodySpaceTest, TheMoonRayRampIsInTheDefaultWorkingSpace)
{
    expectMoonRayRamp(nullptr);
}

TEST_F(USDVolumeMaterialBlackbodySpaceTest, TheMoonRayRampIsInLinearRec709WhenTheProjectIsSwitched)
{
    expectMoonRayRamp("Linear Rec.709 (sRGB)");
}

// The project pushes a working space switch into the node, which re-authors its memoized layer.
TEST_F(USDVolumeMaterialBlackbodySpaceTest, TheMoonRayRampFollowsAWorkingSpaceSwitchAfterAuthoring)
{
    const Matrix3 toDefault = xyzToWorking(nullptr);
    NodePtr material = blackbodyMaterial();
    const PXR_NS::VtVec3fArray before = moonRayColors(material);
    expectTheRampIn(toDefault, before);

    const Matrix3 toRec709 = xyzToWorking("Linear Rec.709 (sRGB)");
    KnobString* pushed = knob<KnobString>(material, "ocioWorkingSpace");
    ASSERT_NE(pushed, nullptr);
    EXPECT_EQ(std::string("Linear Rec.709 (sRGB)"), pushed->getValue());
    const PXR_NS::VtVec3fArray after = moonRayColors(material);
    expectTheRampIn(toRec709, after);
    ASSERT_EQ(before.size(), after.size());
    ASSERT_FALSE(after.empty());
    double largestChange = 0.;
    for (std::size_t i = 0; i < after.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            if (before[i][c] > 1e-3f) {
                largestChange = (std::max)(largestChange, std::fabs((double)after[i][c] / before[i][c] - 1.));
            }
        }
    }
    EXPECT_GT(largestChange, 0.05) << "the ramp kept the colours of the first working space";
}

TEST_F(USDVolumeMaterialBlackbodySpaceTest, TheStormInputsAreTheXyzToWorkingRowsInTheDefaultWorkingSpace)
{
    expectStormRows(nullptr);
}

TEST_F(USDVolumeMaterialBlackbodySpaceTest, TheStormInputsAreTheXyzToWorkingRowsInLinearRec709WhenTheProjectIsSwitched)
{
    expectStormRows("Linear Rec.709 (sRGB)");
}

// A second and a scatter emission join the primary one in a sum of colours that Cycles takes as
// its emission colour at a strength of 1: each grid's value scales its colour times its strength.
TEST_F(USDVolumeMaterialTest, TheSecondAndScatterEmissionsAreSummedForCycles)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobChoice* secondMode = knob<KnobChoice>(material, kUSDVolumeMaterialParamSecondEmissionMode);
    KnobDouble* secondRange = knob<KnobDouble>(material, kUSDVolumeMaterialParamSecondEmissionRange);
    ASSERT_NE(secondMode, nullptr);
    ASSERT_NE(secondRange, nullptr);
    EXPECT_EQ(std::string(), knob<KnobString>(material, kUSDVolumeMaterialParamSecondEmissionField)->getValue());
    EXPECT_EQ(std::string(), knob<KnobString>(material, kUSDVolumeMaterialParamScatterEmissionField)->getValue());
    setString(material, kUSDVolumeMaterialParamEmissionGrid, "flames");
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);
    setColor(material, kUSDVolumeMaterialParamEmissionColor, 0.5, 0.5, 0.5);
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "heat");
    setColor(material, kUSDVolumeMaterialParamSecondEmissionColor, 0.2, 0.4, 0.6);
    setDouble(material, kUSDVolumeMaterialParamSecondEmissionStrength, 2.);
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "glow");
    setColor(material, kUSDVolumeMaterialParamScatterEmissionColor, 1., 0.5, 0.25);
    setDouble(material, kUSDVolumeMaterialParamScatterEmissionStrength, 4.);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
    const auto pathOf = [&shadeMaterial](const char* name) { return shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name)); };

    PXR_NS::TfToken outputName;
    PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    EXPECT_FALSE(bool(sourceOf(cycles, "emission_strength")));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(cycles, "emission_strength"));
    const PXR_NS::UsdShadeShader total = sourceOf(cycles, "emission_color", &outputName);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesEmissionTotal), total.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("cycles_vector_math"), idOf(total));
    EXPECT_EQ(PXR_NS::TfToken("Vector"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("add"), inputOf<PXR_NS::TfToken>(total, "math_type"));
    const PXR_NS::UsdShadeShader sum = sourceOf(total, "vector1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesEmissionSum), sum.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("add"), inputOf<PXR_NS::TfToken>(sum, "math_type"));

    const PXR_NS::UsdShadeShader primary = sourceOf(sum, "vector1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesPrimaryEmission), primary.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("scale"), inputOf<PXR_NS::TfToken>(primary, "math_type"));
    expectNear(PXR_NS::GfVec3f(0.5f, 0.5f, 0.5f), inputOf<PXR_NS::GfVec3f>(primary, "vector1"), "primary colour");
    const PXR_NS::UsdShadeShader primaryStrength = sourceOf(primary, "scale");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesEmission), primaryStrength.GetPath());
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(primaryStrength, "value2"));
    EXPECT_EQ(std::string("flames"), inputOf<std::string>(sourceOf(primaryStrength, "value1"), "attribute"));

    const PXR_NS::UsdShadeShader second = sourceOf(sum, "vector2");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesSecondEmission), second.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("scale"), inputOf<PXR_NS::TfToken>(second, "math_type"));
    expectNear(PXR_NS::GfVec3f(0.4f, 0.8f, 1.2f), inputOf<PXR_NS::GfVec3f>(second, "vector1"), "second colour");
    const PXR_NS::UsdShadeShader secondGrid = sourceOf(second, "scale", &outputName);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesSecondEmissionGrid), secondGrid.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("Fac"), outputName);
    EXPECT_EQ(std::string("heat"), inputOf<std::string>(secondGrid, "attribute"));

    const PXR_NS::UsdShadeShader scatter = sourceOf(total, "vector2");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesScatterEmission), scatter.GetPath());
    expectNear(PXR_NS::GfVec3f(4.f, 2.f, 1.f), inputOf<PXR_NS::GfVec3f>(scatter, "vector1"), "scatter colour");
    const PXR_NS::UsdShadeShader scatterGrid = sourceOf(scatter, "scale");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesScatterEmissionGrid), scatterGrid.GetPath());
    EXPECT_EQ(std::string("glow"), inputOf<std::string>(scatterGrid, "attribute"));

    // In Ramp mode the second emission's colour is its ramp over Second Emission Range, at its strength.
    secondMode->setValue((int)eUSDVolumeMaterialSecondEmissionModeRamp);
    secondRange->setValue(0.25, ViewSpec::all(), 0);
    secondRange->setValue(3., ViewSpec::all(), 1);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    const PXR_NS::UsdShadeShader rampTerm = childShader(stage, shadeMaterial, kUSDVolumeMaterialCyclesSecondEmission);
    ASSERT_TRUE(bool(rampTerm));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(rampTerm, "scale"));
    const PXR_NS::UsdShadeShader secondRamp = sourceOf(rampTerm, "vector1", &outputName);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesSecondEmissionRamp), secondRamp.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("cycles_rgb_ramp"), idOf(secondRamp));
    EXPECT_EQ(PXR_NS::TfToken("Color"), outputName);
    const PXR_NS::VtVec3fArray colors = inputOf<PXR_NS::VtVec3fArray>(secondRamp, "ramp");
    ASSERT_EQ((std::size_t)USDVolumeMaterial::kCyclesRampStops, colors.size());
    const USDVolumeMaterial::RampColor cool = USDVolumeMaterial::getFireRampColor(0.);
    const USDVolumeMaterial::RampColor hot = USDVolumeMaterial::getFireRampColor(1.);
    expectNear(PXR_NS::GfVec3f(cool[0], cool[1], cool[2]), colors[0], "second ramp first");
    expectNear(PXR_NS::GfVec3f(hot[0], hot[1], hot[2]), colors[colors.size() - 1], "second ramp last");
    const PXR_NS::UsdShadeShader secondMapRange = sourceOf(secondRamp, "fac");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesSecondEmissionRange), secondMapRange.GetPath());
    EXPECT_FLOAT_EQ(0.25f, inputOf<float>(secondMapRange, "from_min"));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(secondMapRange, "from_max"));
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesSecondEmissionGrid), sourceOf(secondMapRange, "value").GetPath());

    // A blackbody without a temperature field leaves the scatter emission alone in the sum.
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "");
    knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode)->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "");
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesScatterEmission), sourceOf(cycles, "emission_color").GetPath());
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(cycles, "emission_strength"));
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialCyclesEmissionSum)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialCyclesSecondEmission)).IsValid());

    // Empty fields give back the volume's own emission colour and strength.
    knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode)->setValue((int)eUSDVolumeMaterialEmissionModeGrid);
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "");
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
    cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialCyclesEmission), sourceOf(cycles, "emission_strength").GetPath());
    expectNear(PXR_NS::GfVec3f(0.5f, 0.5f, 0.5f), inputOf<PXR_NS::GfVec3f>(cycles, "emission_color"), "emission colour");
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialCyclesEmissionTotal)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialCyclesPrimaryEmission)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialCyclesScatterEmission)).IsValid());
}

// Storm reads the second and scatter grids through readers of their own and adds their colours to
// the primary emission in the shader; empty fields read the density grid at a strength of 0.
TEST_F(USDVolumeMaterialTest, TheSecondAndScatterEmissionsAreAuthoredForStorm)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobDouble* secondRange = knob<KnobDouble>(material, kUSDVolumeMaterialParamSecondEmissionRange);
    ASSERT_NE(secondRange, nullptr);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    const PXR_NS::UsdShadeShader offSecond = sourceOf(storm, kUSDVolumeMaterialStormSecondEmissionField);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialStormSecondEmissionGrid)), offSecond.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("HwFieldReader_float"), idOf(offSecond));
    EXPECT_EQ(PXR_NS::TfToken("density"), inputOf<PXR_NS::TfToken>(offSecond, "fieldname"));
    const PXR_NS::UsdShadeShader offScatter = sourceOf(storm, kUSDVolumeMaterialStormScatterEmissionField);
    EXPECT_EQ(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialStormScatterEmissionGrid)), offScatter.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("density"), inputOf<PXR_NS::TfToken>(offScatter, "fieldname"));
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(storm, kUSDVolumeMaterialParamSecondEmissionStrength));
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(storm, kUSDVolumeMaterialParamScatterEmissionStrength));

    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "heat");
    setColor(material, kUSDVolumeMaterialParamSecondEmissionColor, 0.2, 0.4, 0.6);
    setDouble(material, kUSDVolumeMaterialParamSecondEmissionStrength, 2.);
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "glow");
    setColor(material, kUSDVolumeMaterialParamScatterEmissionColor, 1., 0.5, 0.25);
    setDouble(material, kUSDVolumeMaterialParamScatterEmissionStrength, 4.);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
    storm = volumeShaderOf(shadeMaterial, kStormContext);
    EXPECT_EQ(PXR_NS::TfToken("heat"), inputOf<PXR_NS::TfToken>(sourceOf(storm, kUSDVolumeMaterialStormSecondEmissionField), "fieldname"));
    EXPECT_EQ(PXR_NS::TfToken("glow"), inputOf<PXR_NS::TfToken>(sourceOf(storm, kUSDVolumeMaterialStormScatterEmissionField), "fieldname"));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(storm, kUSDVolumeMaterialParamSecondEmissionStrength));
    expectNear(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f), inputOf<PXR_NS::GfVec3f>(storm, kUSDVolumeMaterialParamSecondEmissionColor), "second colour");
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseSecondEmissionRamp))));
    EXPECT_FLOAT_EQ(4.f, inputOf<float>(storm, kUSDVolumeMaterialParamScatterEmissionStrength));
    expectNear(PXR_NS::GfVec3f(1.f, 0.5f, 0.25f), inputOf<PXR_NS::GfVec3f>(storm, kUSDVolumeMaterialParamScatterEmissionColor), "scatter colour");

    knob<KnobChoice>(material, kUSDVolumeMaterialParamSecondEmissionMode)->setValue((int)eUSDVolumeMaterialSecondEmissionModeRamp);
    secondRange->setValue(0.25, ViewSpec::all(), 0);
    secondRange->setValue(3., ViewSpec::all(), 1);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    storm = volumeShaderOf(shadeMaterial, kStormContext);
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(storm, kUSDVolumeMaterialStormUseSecondEmissionRamp));
    EXPECT_FLOAT_EQ(0.25f, inputOf<float>(storm, kUSDVolumeMaterialStormSecondEmissionRangeMin));
    EXPECT_FLOAT_EQ(3.f, inputOf<float>(storm, kUSDVolumeMaterialStormSecondEmissionRangeMax));
    const USDVolumeMaterial::RampColor cool = USDVolumeMaterial::getFireRampColor(0.);
    const USDVolumeMaterial::RampColor hot = USDVolumeMaterial::getFireRampColor(1.);
    expectNear(PXR_NS::GfVec3f(cool[0], cool[1], cool[2]), inputOf<PXR_NS::GfVec3f>(storm, USDVolumeMaterial::getStormSecondRampStopName(0).c_str()), "second stop first");
    expectNear(PXR_NS::GfVec3f(hot[0], hot[1], hot[2]),
               inputOf<PXR_NS::GfVec3f>(storm, USDVolumeMaterial::getStormSecondRampStopName(USDVolumeMaterial::kStormRampStops - 1).c_str()), "second stop last");
    // The primary emission's own ramp is left as its mode has it.
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionRamp))));
}

// MoonRay's BaseVolume has one emission colour, so the emissions are summed by OpMaps into it,
// each grid read by an OpenVdbMap and scaled by its colour times its strength. The last sum is the
// MoonRayEmission OpMap that MoonRayVolumeFields looks for to bind a grid of ones as the emission
// field, with emission_intensity at 1.
TEST_F(USDVolumeMaterialTest, TheSecondAndScatterEmissionsAreSummedForMoonRay)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    setString(material, kUSDVolumeMaterialParamEmissionGrid, "flames");
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);
    setColor(material, kUSDVolumeMaterialParamEmissionColor, 0.5, 0.5, 0.5);
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "glow");
    setColor(material, kUSDVolumeMaterialParamScatterEmissionColor, 1., 0.5, 0.25);
    setDouble(material, kUSDVolumeMaterialParamScatterEmissionStrength, 4.);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
    const auto pathOf = [&shadeMaterial](const char* name) { return shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name)); };
    const auto expectAGridRead = [&](const PXR_NS::UsdShadeShader& channel,
                                     const char* channelName,
                                     const char* mapName,
                                     const char* grid) {
        EXPECT_EQ(pathOf(channelName), channel.GetPath());
        EXPECT_EQ(PXR_NS::TfToken("RgbToFloatMap"), idOf(channel));
        EXPECT_EQ(PXR_NS::TfToken("r"), inputOf<PXR_NS::TfToken>(channel, "mode"));
        const PXR_NS::UsdShadeShader map = sourceOf(channel, "input");
        EXPECT_EQ(pathOf(mapName), map.GetPath());
        EXPECT_EQ(PXR_NS::TfToken("OpenVdbMap"), idOf(map));
        EXPECT_EQ(PXR_NS::TfToken("from OpenVdbGeometry"), inputOf<PXR_NS::TfToken>(map, "vdb_source"));
        EXPECT_EQ(std::string(grid), inputOf<std::string>(map, "grid_name"));
    };

    PXR_NS::TfToken outputName;
    PXR_NS::UsdShadeShader volume = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(volume));
    EXPECT_FLOAT_EQ(1.f, inputOf<float>(volume, "emission_intensity"));
    PXR_NS::UsdShadeShader emission = sourceOf(volume, "emission_color", &outputName);
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmission), emission.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("OpMap"), idOf(emission));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(PXR_NS::TfToken("add"), inputOf<PXR_NS::TfToken>(emission, "operation"));
    const PXR_NS::UsdShadeShader primary = sourceOf(emission, "op1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayPrimaryEmission), primary.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("multiply"), inputOf<PXR_NS::TfToken>(primary, "operation"));
    expectNear(PXR_NS::GfVec3f(1.f, 1.f, 1.f), inputOf<PXR_NS::GfVec3f>(primary, "op2"), "primary colour");
    expectAGridRead(sourceOf(primary, "op1"), kUSDVolumeMaterialMoonRayEmissionChannel, kUSDVolumeMaterialMoonRayEmissionGrid, "flames");
    const PXR_NS::UsdShadeShader scatter = sourceOf(emission, "op2");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayScatterEmission), scatter.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("multiply"), inputOf<PXR_NS::TfToken>(scatter, "operation"));
    expectNear(PXR_NS::GfVec3f(4.f, 2.f, 1.f), inputOf<PXR_NS::GfVec3f>(scatter, "op2"), "scatter colour");
    expectAGridRead(sourceOf(scatter, "op1"), kUSDVolumeMaterialMoonRayScatterEmissionChannel, kUSDVolumeMaterialMoonRayScatterEmissionGrid, "glow");
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialMoonRayEmissionSum)).IsValid());

    // Three emissions take a second OpMap, the second emission's ramp a RampMap over its range.
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "heat");
    knob<KnobChoice>(material, kUSDVolumeMaterialParamSecondEmissionMode)->setValue((int)eUSDVolumeMaterialSecondEmissionModeRamp);
    setDouble(material, kUSDVolumeMaterialParamSecondEmissionStrength, 3.);
    KnobDouble* secondRange = knob<KnobDouble>(material, kUSDVolumeMaterialParamSecondEmissionRange);
    ASSERT_NE(secondRange, nullptr);
    secondRange->setValue(0.5, ViewSpec::all(), 0);
    secondRange->setValue(2., ViewSpec::all(), 1);
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    volume = volumeShaderOf(shadeMaterial, kMoonRayContext);
    emission = sourceOf(volume, "emission_color");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmission), emission.GetPath());
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayScatterEmission), sourceOf(emission, "op2").GetPath());
    const PXR_NS::UsdShadeShader sum = sourceOf(emission, "op1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayEmissionSum), sum.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("add"), inputOf<PXR_NS::TfToken>(sum, "operation"));
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRayPrimaryEmission), sourceOf(sum, "op1").GetPath());
    const PXR_NS::UsdShadeShader second = sourceOf(sum, "op2");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRaySecondEmission), second.GetPath());
    expectNear(PXR_NS::GfVec3f(3.f, 3.f, 3.f), inputOf<PXR_NS::GfVec3f>(second, "op2"), "second strength");
    const PXR_NS::UsdShadeShader ramp = sourceOf(second, "op1");
    EXPECT_EQ(pathOf(kUSDVolumeMaterialMoonRaySecondEmissionRamp), ramp.GetPath());
    EXPECT_EQ(PXR_NS::TfToken("RampMap"), idOf(ramp));
    const PXR_NS::VtFloatArray positions = inputOf<PXR_NS::VtFloatArray>(ramp, "positions");
    const PXR_NS::VtVec3fArray colors = inputOf<PXR_NS::VtVec3fArray>(ramp, "colors");
    ASSERT_EQ((std::size_t)USDVolumeMaterial::kMoonRayRampStops, positions.size());
    ASSERT_EQ(positions.size(), colors.size());
    EXPECT_LE(USDVolumeMaterial::kMoonRayRampStops, 20);
    EXPECT_FLOAT_EQ(0.5f, positions[0]);
    EXPECT_FLOAT_EQ(2.f, positions[positions.size() - 1]);
    const USDVolumeMaterial::RampColor cool = USDVolumeMaterial::getFireRampColor(0.);
    expectNear(PXR_NS::GfVec3f(cool[0], cool[1], cool[2]), colors[0], "second ramp first");
    expectAGridRead(sourceOf(ramp, "input"), kUSDVolumeMaterialMoonRaySecondEmissionChannel, kUSDVolumeMaterialMoonRaySecondEmissionGrid, "heat");

    // Empty fields give back the volume's own emission colour and strength.
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "");
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "");
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    volume = volumeShaderOf(shadeMaterial, kMoonRayContext);
    EXPECT_FALSE(bool(sourceOf(volume, "emission_color")));
    EXPECT_FLOAT_EQ(2.f, inputOf<float>(volume, "emission_intensity"));
    expectNear(PXR_NS::GfVec3f(0.5f, 0.5f, 0.5f), inputOf<PXR_NS::GfVec3f>(volume, "emission_color"), "emission colour");
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialMoonRayEmission)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kUSDVolumeMaterialMoonRayEmissionGrid)).IsValid());
}

// A blackbody with no temperature field gives off no light anywhere, and the material warns.
TEST_F(USDVolumeMaterialTest, ABlackbodyWithoutATemperatureFieldGivesOffNoLightAndWarns)
{
    NodePtr material = node(PLUGINID_NATRON_USDVOLUMEMATERIAL, "VolumeMaterial1");
    ASSERT_NE(material, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    ASSERT_NE(mode, nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, std::string());
    setDouble(material, kUSDVolumeMaterialParamEmissionStrength, 2.);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdShadeMaterial shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    QString message;
    int type = 0;
    material->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QLatin1String("Temperature Field"))) << message.toStdString();
    const auto hasChild = [&stage, &shadeMaterial](const char* name) {
        return stage->GetPrimAtPath(shadeMaterial.GetPath().AppendChild(PXR_NS::TfToken(name))).IsValid();
    };
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesBlackbody));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesTemperature));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmission));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialCyclesEmissionGrid));

    const PXR_NS::UsdShadeShader cycles = volumeShaderOf(shadeMaterial, kCyclesContext);
    ASSERT_TRUE(bool(cycles));
    EXPECT_FALSE(bool(sourceOf(cycles, "emission_strength")));
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(cycles, "emission_strength"));
    const PXR_NS::UsdShadeShader storm = volumeShaderOf(shadeMaterial, kStormContext);
    ASSERT_TRUE(bool(storm));
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(storm, "emissionStrength"));
    EXPECT_FALSE(bool(storm.GetInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseBlackbody))));
    EXPECT_EQ(PXR_NS::TfToken("density"), inputOf<PXR_NS::TfToken>(sourceOf(storm, "emissionField"), "fieldname"));
    const PXR_NS::UsdShadeShader moonRay = volumeShaderOf(shadeMaterial, kMoonRayContext);
    ASSERT_TRUE(bool(moonRay));
    EXPECT_FLOAT_EQ(0.f, inputOf<float>(moonRay, "emission_intensity"));
    EXPECT_FALSE(bool(sourceOf(moonRay, "emission_color")));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialMoonRayTemperature));
    EXPECT_FALSE(hasChild(kUSDVolumeMaterialMoonRayBlackbody));

    setString(material, kUSDVolumeMaterialParamTemperatureField, "temperature");
    shadeMaterial = materialOf(material, &stage);
    ASSERT_TRUE(bool(shadeMaterial));
    EXPECT_FALSE(material->hasPersistentMessage());
}

// The temperature field is read as the emission grid is, so the assign warns when the volume lacks it.
TEST_F(USDVolumeMaterialTest, ATemperatureFieldTheVolumeLacksWarnsOnTheAssign)
{
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    ASSERT_NE(mode, nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "temperature");

    PXR_NS::UsdStageRefPtr stage;
    (void)boundMaterial(assign, &stage);
    QString message;
    int type = 0;
    assign->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QLatin1String("temperature"))) << message.toStdString();

    setString(material, kUSDVolumeMaterialParamTemperatureField, "density");
    (void)boundMaterial(assign, &stage);
    EXPECT_FALSE(assign->hasPersistentMessage());
}

// Storm's glslfx carries the same Planck weights as the C++ the Cycles fit and these tests use.
TEST_F(USDVolumeMaterialTest, TheStormShaderCarriesTheBlackbodyWeights)
{
    const std::string path = USDVolumeMaterial::getShaderPath();
    ASSERT_FALSE(path.empty());
    std::FILE* file = std::fopen(path.c_str(), "rb");
    ASSERT_TRUE(file != nullptr) << path;
    std::string text;
    char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, count);
    }
    std::fclose(file);

    const std::string start = "natronVolumeBlackbodyWeights[41] = vec3[41](";
    std::size_t position = text.find(start);
    ASSERT_NE(std::string::npos, position);
    position += start.size();
    EXPECT_EQ(41, USDVolumeMaterial::kBlackbodyWavelengths);
    for (int i = 0; i < USDVolumeMaterial::kBlackbodyWavelengths; ++i) {
        position = text.find("vec3(", position);
        ASSERT_NE(std::string::npos, position) << i;
        position += 5;
        double x = 0.;
        double y = 0.;
        double z = 0.;
        ASSERT_EQ(3, std::sscanf(text.c_str() + position, "%lf , %lf , %lf", &x, &y, &z)) << i;
        const std::array<double, 3> expected = USDVolumeMaterial::getBlackbodyWeights(i);
        EXPECT_NEAR(1., x / expected[0], 1e-6) << i;
        EXPECT_NEAR(1., y / expected[1], 1e-6) << i;
        EXPECT_NEAR(1., z / expected[2], 1e-6) << i;
    }
    EXPECT_NE(std::string::npos, text.find("380.0 + 10.0 * float(i)"));
    EXPECT_NE(std::string::npos, text.find("natronVolumePlanckC2 = 14387.769"));
}

// Across a temperature ramp the blackbody grows brighter and goes from red to white to blue.
TEST_F(USDVolumeMaterialTest, ThePlanckColourBrightensAndWhitensWithTemperature)
{
    EXPECT_NEAR(1., USDVolumeMaterial::getBlackbodyLuminance(USDVolumeMaterial::kBlackbodyReferenceKelvin), 1e-9);
    EXPECT_EQ(0., USDVolumeMaterial::getBlackbodyLuminance(0.));
    double previousLuminance = 0.;
    double previousBlue = -1.;
    for (double t = 1000.; t <= 12000.; t += 250.) {
        const double luminance = USDVolumeMaterial::getBlackbodyLuminance(t);
        EXPECT_GT(luminance, previousLuminance) << t << " K";
        previousLuminance = luminance;
        const USDVolumeMaterial::RampColor rgb = USDVolumeMaterial::getBlackbodyEmission(t);
        if (t >= 2000.) {
            ASSERT_GT(rgb[0], 0.f) << t << " K";
            const double blue = (double)rgb[2] / rgb[0];
            EXPECT_GT(blue, previousBlue) << t << " K";
            previousBlue = blue;
        }
        EXPECT_NEAR(1., USDVolumeMaterial::getBlackbodyLuminanceFit(t) / luminance, 0.03) << t << " K";
    }
    const USDVolumeMaterial::RampColor red = USDVolumeMaterial::getBlackbodyEmission(1500.);
    EXPECT_GT(red[0], 5.f * red[1]);
    EXPECT_GE(red[1], red[2]);
    const USDVolumeMaterial::RampColor white = USDVolumeMaterial::getBlackbodyEmission(6500.);
    EXPECT_NEAR(1., white[1] / white[0], 0.1);
    EXPECT_NEAR(1., white[2] / white[0], 0.1);
    const double rec709 = 0.2126 * white[0] + 0.7152 * white[1] + 0.0722 * white[2];
    EXPECT_NEAR(1., rec709 / USDVolumeMaterial::getBlackbodyLuminance(6500.), 1e-3);
}

// Each renderer has a suite of its own, so each runs in its own process: Storm's OpenVDB reader
// initialises the library, which would hide a Cycles delegate that does not.
class USDVolumeMaterialStorm
    : public USDVolumeMaterialTest {
protected:
    void expectTheBlackbodyIn(const char* workingSpace);
};

class USDVolumeMaterialCycles
    : public USDVolumeMaterialTest {
};

class USDVolumeMaterialMoonRay
    : public USDVolumeMaterialTest {
};

TEST_F(USDVolumeMaterialStorm, TheLookFollowsTheKnobs)
{
    if (skipWithoutGL()) {
        return;
    }
    expectTheLookFollowsTheKnobs(kRenderDelegateStormId);
}

// Storm's Planck function, at one temperature throughout the volume, glows brighter and whiter as
// the temperature climbs, in step with the spectrum the C++ integrates, and in the Planck colour of
// the project working space.
TEST_F(USDVolumeMaterialStorm, TheBlackbodyBrightensAndWhitensWithTemperature)
{
    expectTheBlackbodyIn(nullptr);
}

TEST_F(USDVolumeMaterialStorm, TheBlackbodyBrightensAndWhitensWithTemperatureInLinearRec709)
{
    expectTheBlackbodyIn("Linear Rec.709 (sRGB)");
}

void
USDVolumeMaterialStorm::expectTheBlackbodyIn(const char* workingSpace)
{
    if (skipWithoutGL()) {
        return;
    }
    const Matrix3 toWorking = xyzToWorking(workingSpace);
    double luma[3];
    appPTR->getTopLevelInstance()->getProject()->getColorManagement()->getWorkingLuma(luma);
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    ASSERT_NE(mode, nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "density");

    Render baseline;
    setDouble(material, kUSDVolumeMaterialParamIntensity, 0.);
    ASSERT_TRUE(render(assign, kRenderDelegateStormId, &baseline));
    const double temperatures[] = { 2500., 3000., 3500., 4500. };

    double firstLuminance = 0.;
    double previousLuminance = 0.;
    double previousBlue = -1.;
    for (std::size_t i = 0; i < sizeof(temperatures) / sizeof(temperatures[0]); ++i) {
        const double t = temperatures[i];
        // Scaled to each temperature's Planck luminance so that every render glows as brightly as
        // the hottest: one scale for all leaves the coldest glow at about 1% of the hottest, where
        // the blue of a narrow working space, a small difference of large XYZ terms, falls to the
        // precision of Storm's half-float colour buffer. None saturates, which would break the
        // proportions as well.
        const double intensity = 1. / USDVolumeMaterial::getBlackbodyLuminance(t);
        setDouble(material, kUSDVolumeMaterialParamIntensity, intensity);
        setDouble(material, kUSDVolumeMaterialParamKelvinMin, t);
        setDouble(material, kUSDVolumeMaterialParamKelvinMax, t);
        Render glow;
        ASSERT_TRUE(render(assign, kRenderDelegateStormId, &glow));
        const double r = volumeMean(glow, 0) - volumeMean(baseline, 0);
        const double g = volumeMean(glow, 1) - volumeMean(baseline, 1);
        const double b = volumeMean(glow, 2) - volumeMean(baseline, 2);
        const double luminance = (luma[0] * r + luma[1] * g + luma[2] * b) / intensity;
        ASSERT_GT(r, 0.) << t << " K";
        const PXR_NS::GfVec3f planck = blackbodyInWorking(toWorking, t);
        ASSERT_GT(planck[0], 0.f) << t << " K";
        EXPECT_NEAR(1., (g / r) / ((double)planck[1] / planck[0]), 0.05) << t << " K g/r";
        EXPECT_NEAR(1., (b / r) / ((double)planck[2] / planck[0]), 0.05) << t << " K b/r";
        EXPECT_GT(luminance, previousLuminance) << t << " K";
        EXPECT_GT(b / r, previousBlue) << t << " K";
        if (i == 0) {
            firstLuminance = luminance;
        } else {
            const double expected = USDVolumeMaterial::getBlackbodyLuminance(t) / USDVolumeMaterial::getBlackbodyLuminance(temperatures[0]);
            EXPECT_NEAR(1., (luminance / firstLuminance) / expected, 0.1) << t << " K";
        }
        previousLuminance = luminance;
        previousBlue = b / r;
    }
}

// Storm adds the scatter and second emissions to the volume's glow, each in its own colour.
TEST_F(USDVolumeMaterialStorm, TheSecondAndScatterEmissionsAddTheirColours)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);

    Render baseline;
    ASSERT_TRUE(render(assign, kRenderDelegateStormId, &baseline));
    const auto gain = [&baseline](const Render& lit,
                                  int channel) {
        return volumeMean(lit, channel) - volumeMean(baseline, channel);
    };

    Render scattered;
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "density");
    setColor(material, kUSDVolumeMaterialParamScatterEmissionColor, 1., 0., 0.);
    setDouble(material, kUSDVolumeMaterialParamScatterEmissionStrength, 0.5);
    ASSERT_TRUE(render(assign, kRenderDelegateStormId, &scattered));
    EXPECT_GT(gain(scattered, 0), 0.02) << "the scatter emission adds no red";
    EXPECT_GT(gain(scattered, 0), 4. * std::fabs(gain(scattered, 2))) << "the scatter emission is not red";

    Render both;
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "density");
    setColor(material, kUSDVolumeMaterialParamSecondEmissionColor, 0., 0., 1.);
    setDouble(material, kUSDVolumeMaterialParamSecondEmissionStrength, 0.5);
    ASSERT_TRUE(render(assign, kRenderDelegateStormId, &both));
    EXPECT_GT(gain(both, 2), gain(scattered, 2) + 0.02) << "the second emission adds no blue";
    EXPECT_NEAR(gain(both, 0), gain(scattered, 0), 0.25 * gain(scattered, 0)) << "the second emission changes the scatter emission";

    Render cleared;
    setString(material, kUSDVolumeMaterialParamScatterEmissionField, "");
    setString(material, kUSDVolumeMaterialParamSecondEmissionField, "");
    ASSERT_TRUE(render(assign, kRenderDelegateStormId, &cleared));
    for (int channel = 0; channel < 3; ++channel) {
        EXPECT_NEAR(0., gain(cleared, channel), 1e-3) << "channel " << channel;
    }
}

TEST_F(USDVolumeMaterialCycles, TheLookFollowsTheKnobs)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const RendererSettings settings(kRenderDelegateCyclesId);
    expectTheLookFollowsTheKnobs(kRenderDelegateCyclesId);
}

// Cycles' blackbody node and its brightness math, at one temperature throughout the volume, glow
// brighter and whiter as the temperature climbs, in step with the Planck luminance, and in the
// hue getBlackbodyEmission() gives Storm and MoonRay.
TEST_F(USDVolumeMaterialCycles, TheBlackbodyBrightensAndWhitensWithTemperature)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const RendererSettings settings(kRenderDelegateCyclesId);
    NodePtr material;
    NodePtr assign = createGraph(&material);
    ASSERT_NE(assign, nullptr);
    KnobChoice* mode = knob<KnobChoice>(material, kUSDVolumeMaterialParamEmissionMode);
    ASSERT_NE(mode, nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
    setString(material, kUSDVolumeMaterialParamTemperatureField, "density");

    Render baseline;
    setDouble(material, kUSDVolumeMaterialParamIntensity, 0.);
    ASSERT_TRUE(render(assign, kRenderDelegateCyclesId, &baseline));
    const double temperatures[] = { 2500., 3000., 3500., 4500. };
    // Scaled to the hottest temperature so that no render's glow saturates.
    const double intensity = 1. / USDVolumeMaterial::getBlackbodyLuminance(temperatures[3]);
    setDouble(material, kUSDVolumeMaterialParamIntensity, intensity);

    double firstLuminance = 0.;
    double previousLuminance = 0.;
    double previousBlue = -1.;
    for (std::size_t i = 0; i < sizeof(temperatures) / sizeof(temperatures[0]); ++i) {
        const double t = temperatures[i];
        setDouble(material, kUSDVolumeMaterialParamKelvinMin, t);
        setDouble(material, kUSDVolumeMaterialParamKelvinMax, t);
        Render glow;
        ASSERT_TRUE(render(assign, kRenderDelegateCyclesId, &glow));
        const double r = volumeMean(glow, 0) - volumeMean(baseline, 0);
        const double g = volumeMean(glow, 1) - volumeMean(baseline, 1);
        const double b = volumeMean(glow, 2) - volumeMean(baseline, 2);
        const double luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        ASSERT_GT(r, 0.) << t << " K";
        EXPECT_GT(luminance, previousLuminance) << t << " K";
        EXPECT_GT(b / r, previousBlue) << t << " K";
        if (i == 0) {
            firstLuminance = luminance;
        } else {
            const double expected = USDVolumeMaterial::getBlackbodyLuminance(t) / USDVolumeMaterial::getBlackbodyLuminance(temperatures[0]);
            EXPECT_NEAR(1., (luminance / firstLuminance) / expected, 0.15) << t << " K";
        }
        previousLuminance = luminance;
        previousBlue = b / r;
    }
    const USDVolumeMaterial::RampColor hottest = USDVolumeMaterial::getBlackbodyEmission(temperatures[3]);
    ASSERT_GT(hottest[0], 0.f);
    EXPECT_NEAR(1., previousBlue / (hottest[2] / hottest[0]), 0.25) << "the hue is not the Planck colour getBlackbodyEmission() gives";
}

TEST_F(USDVolumeMaterialMoonRay, TheLookFollowsTheKnobs)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const RendererSettings settings(kMoonRayRendererId);
    expectTheLookFollowsTheKnobs(kMoonRayRendererId);
}

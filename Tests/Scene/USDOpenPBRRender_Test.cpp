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
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include <unistd.h>

#ifdef emit
#define NATRON_USDOPENPBRRENDER_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#ifdef NATRON_USDOPENPBRRENDER_TEST_RESTORE_EMIT
#undef NATRON_USDOPENPBRRENDER_TEST_RESTORE_EMIT
#define emit
#endif

#include <gtest/gtest.h>

#include <QString>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDOpenPBR.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "RenderSettingsTestUtils.h"

NATRON_NAMESPACE_USING

/*
 * A sphere whose material is a USDOpenPBR node, in each of a few typical looks, rendered by Cycles and
 * by MoonRay through their MaterialX backends against references the user approved, and handed to
 * Storm, which compiles the mtlx network itself.
 */

namespace {
const char* const kSphere = "/World/Sphere";
const int kLookSize = 64;
const int kCyclesSamples = 16;
const int kMoonRaySamples = 4;
const int kStormSize = 64;
// Storm draws without a backend of Natron's, under the display name its scene indices register for.
const char* const kStormDisplayName = "GL";

enum Preset {
    ePresetPlastic,
    ePresetMetal,
    ePresetGlass,
    ePresetCoated,
    ePresetSubsurface,
};

const char*
presetName(Preset preset)
{
    switch (preset) {
    case ePresetPlastic:
        return "plastic";
    case ePresetMetal:
        return "metal";
    case ePresetGlass:
        return "glass";
    case ePresetCoated:
        return "coated";
    case ePresetSubsurface:
        return "subsurface";
    }

    return "";
}

void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// False when no 4.5 context could be made, which fails the test only under NATRON_TEST_REQUIRE_GL=1.
bool
glOrSkip()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return true;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";
    } else {
        std::printf("[  SKIPPED ] %s\n", error.c_str());
    }

    return false;
}

std::string
lowercase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return (char)std::tolower(c); });

    return text;
}

// The node's warning or error; an info message only notes an approximated input.
std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = (int)eMessageTypeInfo;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeInfo) ? std::string() : message.toStdString();
}

// The mean of the 5 by 5 pixels at the centre of a size by size plane, which the sphere covers.
std::array<double, 4>
centreOf(const RenderedPlane& plane,
         int size)
{
    std::array<double, 4> mean = { 0., 0., 0., 0. };

    for (int y = size / 2 - 2; y <= size / 2 + 2; ++y) {
        for (int x = size / 2 - 2; x <= size / 2 + 2; ++x) {
            const std::size_t i = std::size_t(y) * std::size_t(size) + std::size_t(x);
            for (int k = 0; k < 4; ++k) {
                mean[k] += plane.pixels[i * 4 + k] / 25.;
            }
        }
    }

    return mean;
}

class StormShaderTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    StormShaderTest()
        : ShaderRenderTest(kRenderDelegateStormId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return std::map<std::string, PXR_NS::VtValue>();
    }
};

/*
 * Renders kSphere of a stage file with a USDOpenPBR node's material through Base's renderer:
 * USDRead -> USDAssignMaterial (material from the USDOpenPBR node) -> USDRenderSettings -> USDRender.
 */
template <class Base>
class OpenPBRRenderTest
    : public Base {
protected:
    OpenPBRRenderTest(const char* sphereFixture,
                      const char* glassFixture,
                      const char* goldenPrefix)
        : _sphereFixture(sphereFixture)
        , _glassFixture(glassFixture)
        , _goldenPrefix(goldenPrefix)
    {
    }

    virtual void TearDown() OVERRIDE
    {
        _material.reset();
        _assign.reset();
        Base::TearDown();
    }

    // False after a gtest failure.
    bool buildGraph(const char* fixture)
    {
        this->_read = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        _assign = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        NodePtr settings = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        this->_render = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        _material = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDOPENPBR));
        EXPECT_TRUE(this->_read && _assign && settings && this->_render && _material);
        if (!this->_read || !_assign || !settings || !this->_render || !_material) {
            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(this->_read->getKnobByName(kUSDReadParamFile).get());
        KnobStringBase* pattern = dynamic_cast<KnobStringBase*>(_assign->getKnobByName(kUSDAssignMaterialParamPrimPattern).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(this->_render->getKnobByName(kUSDRenderParamRenderer).get());
        EXPECT_TRUE(file && pattern && renderer);
        if (!file || !pattern || !renderer) {
            return false;
        }
        file->setValue(std::string(fixture));
        pattern->setValue(std::string(kSphere));
        if (!this->selectEntry(renderer, this->_rendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << this->_rendererId;

            return false;
        }
        EXPECT_TRUE(_assign->connectInput(this->_read, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(_assign->connectInput(_material, kUSDAssignMaterialInputMaterial));
        this->connectNodes(_assign, settings, 0, true);
        this->connectNodes(settings, this->_render, 0, true);

        return RenderSettingsTestUtils::configure(settings, ShaderRenderTestUtils::kCamera, this->_size, this->_size);
    }

    // Sets the first values.size() dimensions of the material's knob name.
    bool set(const char* name,
             std::initializer_list<double> values)
    {
        KnobDoubleBase* knob = dynamic_cast<KnobDoubleBase*>(_material->getKnobByName(name).get());
        EXPECT_TRUE(knob != nullptr && (std::size_t)knob->getDimension() >= values.size()) << name;
        if (!knob || ((std::size_t)knob->getDimension() < values.size())) {
            return false;
        }
        int dimension = 0;
        for (double value : values) {
            knob->setValue(value, ViewSpec::all(), dimension++);
        }

        return true;
    }

    bool applyPreset(Preset preset)
    {
        switch (preset) {
        case ePresetPlastic:
            return set("base_color", { 0.8, 0.12, 0.05 }) && set("specular_roughness", { 0.25 });
        case ePresetMetal:
            return set("base_metalness", { 1. }) && set("base_color", { 0.95, 0.64, 0.54 }) && set("specular_roughness", { 0.2 });
        case ePresetGlass:
            return set("transmission_weight", { 1. }) && set("specular_roughness", { 0. }) && set("specular_ior", { 1.5 });
        case ePresetCoated:
            return set("base_color", { 0.08, 0.2, 0.6 }) && set("specular_roughness", { 0.6 }) && set("coat_weight", { 1. })
                && set("coat_roughness", { 0.05 });
        case ePresetSubsurface:
            return set("subsurface_weight", { 1. }) && set("subsurface_color", { 0.9, 0.5, 0.35 }) && set("subsurface_radius", { 0.5 })
                && set("specular_roughness", { 0.35 });
        }

        return false;
    }

    // Renders the preset and compares it with its reference; it must render without the backend's
    // fallback or any other warning.
    void expectPreset(Preset preset)
    {
        ASSERT_TRUE(buildGraph((preset == ePresetGlass) ? _glassFixture : _sphereFixture));
        ASSERT_TRUE(applyPreset(preset));
        ShaderRenderTestUtils::ShaderRender rendered;
        ASSERT_TRUE(this->render(&rendered));
        EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
        EXPECT_TRUE(warningOf(_material).empty()) << warningOf(_material);
        ProjectionTestUtils::matchGoldenCrop(rendered.rgba, RectI(0, 0, this->_size, this->_size), (std::string(_goldenPrefix) + "-openpbr-" + presetName(preset)).c_str());
    }

    // A Constant on the base colour input reaches the renderer as a natron:// texture, and the next
    // render shows the Constant's new colour.
    void expectLiveBaseColorFollowsItsSource()
    {
        ProjectPtr project = this->getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 16, 16, "liveTexture", 1.));
        ASSERT_TRUE(buildGraph(_sphereFixture));
        // Without a specular lobe the centre shows the base colour alone, not the dome's grey.
        ASSERT_TRUE(set("specular_weight", { 0. }));
        NodePtr constant = this->createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(constant != nullptr);
        KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
        ASSERT_TRUE(color != nullptr);
        const std::array<double, 4> red = { 1., 0., 0., 1. };
        for (int k = 0; k < 4; ++k) {
            color->setValue(red[k], ViewSpec::all(), k);
        }
        ASSERT_TRUE(_material->connectInput(constant, kUSDOpenPBRInputBaseColor));

        ShaderRenderTestUtils::ShaderRender first;
        ASSERT_TRUE(this->render(&first));
        EXPECT_TRUE(first.warning.empty()) << first.warning;
        const std::array<double, 4> before = centreOf(first.rgba, this->_size);
        // Lit, so the hue is checked, not the value.
        EXPECT_GT(before[0], 0.02) << before[0] << ", " << before[1] << ", " << before[2];
        EXPECT_GT(before[0], 5. * before[1]) << before[0] << ", " << before[1] << ", " << before[2];
        EXPECT_GT(before[0], 5. * before[2]) << before[0] << ", " << before[1] << ", " << before[2];

        color->setValue(0., ViewSpec::all(), 0);
        color->setValue(1., ViewSpec::all(), 1);
        ShaderRenderTestUtils::ShaderRender second;
        ASSERT_TRUE(this->render(&second));
        EXPECT_TRUE(second.warning.empty()) << second.warning;
        const std::array<double, 4> after = centreOf(second.rgba, this->_size);
        EXPECT_GT(after[1], 0.02) << after[0] << ", " << after[1] << ", " << after[2];
        EXPECT_GT(after[1], 5. * after[0]) << after[0] << ", " << after[1] << ", " << after[2];
        EXPECT_GT(after[1], 5. * after[2]) << after[0] << ", " << after[1] << ", " << after[2];
    }

    const char* const _sphereFixture;
    const char* const _glassFixture;
    const char* const _goldenPrefix;
    NodePtr _assign;
    NodePtr _material;
};
} // anon namespace

class USDOpenPBRRenderCyclesTest
    : public OpenPBRRenderTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    USDOpenPBRRenderCyclesTest()
        : OpenPBRRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda",
                            NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-glass.usda",
                            "cycles")
    {
    }

    virtual void SetUp() OVERRIDE
    {
        OpenPBRRenderTest::SetUp();
        _size = kLookSize;
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(kCyclesSamples);
        // Caustics through the glass sphere from the small sun disc are fireflies at this sample count.
        settings["cycles:integrator:caustics_reflective"] = PXR_NS::VtValue(false);
        settings["cycles:integrator:caustics_refractive"] = PXR_NS::VtValue(false);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }
};

class USDOpenPBRRenderMoonRayTest
    : public OpenPBRRenderTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    USDOpenPBRRenderMoonRayTest()
        : OpenPBRRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-sphere.usda",
                            NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-glass.usda",
                            "moonray")
    {
    }

    virtual void SetUp() OVERRIDE
    {
        OpenPBRRenderTest::SetUp();
        _size = kLookSize;
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTestUtils::pixelSamples(kMoonRaySamples);
        // Each pixel sample fans out into light x bsdf samples, which dominates the render time.
        settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bssrdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }
};

class USDOpenPBRRenderStormTest
    : public OpenPBRRenderTest<StormShaderTest> {
protected:
    USDOpenPBRRenderStormTest()
        : OpenPBRRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda",
                            NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-glass.usda",
                            "storm")
    {
    }

    virtual void SetUp() OVERRIDE
    {
        OpenPBRRenderTest::SetUp();
        _size = kStormSize;
    }

    // The network UsdImaging hands every renderer for the material bound to kSphere, in the mtlx
    // context Storm reads, has the OpenPBR surface on its surface terminal.
    void expectMtlxSurfaceReachesHydra()
    {
        ScenePayload payload;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _assign->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdPrim sphere = stage->GetPrimAtPath(PXR_NS::SdfPath(kSphere));
        ASSERT_TRUE(sphere.IsValid()) << kSphere;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(sphere).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << kSphere << " has no bound material";
        const PXR_NS::SdfPath materialPath = material.GetPath();

        const PXR_NS::UsdImagingSceneIndices indices = PXR_NS::UsdImagingCreateSceneIndices(PXR_NS::UsdImagingCreateSceneIndicesInfo());
        indices.stageSceneIndex->SetStage(stage);
        indices.stageSceneIndex->ApplyPendingUpdates();
        const PXR_NS::HdSceneIndexPrim prim = indices.finalSceneIndex->GetPrim(materialPath);
        const PXR_NS::HdContainerDataSourceHandle container = prim.dataSource ? PXR_NS::HdContainerDataSource::Cast(prim.dataSource->Get(PXR_NS::HdMaterialSchemaTokens->material)) : PXR_NS::HdContainerDataSourceHandle();
        const PXR_NS::HdContainerDataSourceHandle network = container ? PXR_NS::HdContainerDataSource::Cast(container->Get(PXR_NS::TfToken("mtlx"))) : PXR_NS::HdContainerDataSourceHandle();
        ASSERT_TRUE(network != nullptr) << materialPath.GetString() << " has no mtlx network in Hydra";
        PXR_NS::HdDataSourceMaterialNetworkInterface read(materialPath, network, PXR_NS::HdContainerDataSourceHandle());
        const std::pair<bool, PXR_NS::HdMaterialNetworkInterface::InputConnection> surface = read.GetTerminalConnection(PXR_NS::HdMaterialTerminalTokens->surface);
        ASSERT_TRUE(surface.first) << materialPath.GetString() << " has no mtlx surface terminal";
        EXPECT_EQ(PXR_NS::TfToken(kUSDOpenPBRNodeDef), read.GetNodeType(surface.second.upstreamNodeName));
        indices.stageSceneIndex->SetStage(PXR_NS::UsdStageRefPtr());
    }
};

TEST_F(USDOpenPBRRenderCyclesTest, GoldenPlastic)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectPreset(ePresetPlastic);
}

TEST_F(USDOpenPBRRenderCyclesTest, GoldenMetal)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectPreset(ePresetMetal);
}

TEST_F(USDOpenPBRRenderCyclesTest, GoldenGlass)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectPreset(ePresetGlass);
}

TEST_F(USDOpenPBRRenderCyclesTest, GoldenCoated)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectPreset(ePresetCoated);
}

TEST_F(USDOpenPBRRenderCyclesTest, GoldenSubsurface)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectPreset(ePresetSubsurface);
}

TEST_F(USDOpenPBRRenderCyclesTest, ALiveBaseColorFollowsItsSource)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectLiveBaseColorFollowsItsSource();
}

TEST_F(USDOpenPBRRenderMoonRayTest, GoldenPlastic)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectPreset(ePresetPlastic);
}

TEST_F(USDOpenPBRRenderMoonRayTest, GoldenMetal)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectPreset(ePresetMetal);
}

TEST_F(USDOpenPBRRenderMoonRayTest, GoldenGlass)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectPreset(ePresetGlass);
}

TEST_F(USDOpenPBRRenderMoonRayTest, GoldenCoated)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectPreset(ePresetCoated);
}

TEST_F(USDOpenPBRRenderMoonRayTest, GoldenSubsurface)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectPreset(ePresetSubsurface);
}

TEST_F(USDOpenPBRRenderMoonRayTest, ALiveBaseColorFollowsItsSource)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectLiveBaseColorFollowsItsSource();
}

// Storm compiles the mtlx network itself, so no backend of Natron's may stand between it and the
// material, and a red plastic sphere shows red rather than Storm's grey fallback.
TEST_F(USDOpenPBRRenderStormTest, TheMtlxNetworkReachesStormWithoutAFallback)
{
    EXPECT_TRUE(MtlxSceneIndex::makeBackend(kStormDisplayName) == nullptr);
    ASSERT_TRUE(buildGraph(_sphereFixture));
    ASSERT_TRUE(applyPreset(ePresetPlastic));
    expectMtlxSurfaceReachesHydra();
    if (!glOrSkip()) {
        return;
    }
    ShaderRenderTestUtils::ShaderRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    EXPECT_TRUE(warningOf(_material).empty()) << warningOf(_material);
    for (const std::string& warning : rendered.delegateWarnings) {
        const std::string text = lowercase(warning);
        EXPECT_TRUE(text.find("materialx") == std::string::npos && text.find("mtlx") == std::string::npos && text.find("glslfx") == std::string::npos) << warning;
    }
    const std::array<double, 4> centre = centreOf(rendered.rgba, _size);
    EXPECT_GT(centre[0], 0.02) << centre[0] << ", " << centre[1] << ", " << centre[2];
    EXPECT_GT(centre[0], 3. * centre[1]) << centre[0] << ", " << centre[1] << ", " << centre[2];
    EXPECT_GT(centre[0], 3. * centre[2]) << centre[0] << ", " << centre[1] << ", " << centre[2];
}

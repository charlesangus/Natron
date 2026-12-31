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

#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/NoMaterialFallback.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/StormDomeLightFilter.h"
#include "Engine/ScenePayload.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
// The level of an untextured dome may differ from the white image's by this fraction.
const double kMatchTolerance = 0.01;

const char kMissingFile[] = "/nonexistent/natron_storm_dome_light_missing.exr";

// A constant latlong of value, for a texture whose level differs from white.
class ConstantEnvironment {
public:
    explicit ConstantEnvironment(float value)
    {
        static int counter = 0;
        _dir = std::filesystem::temp_directory_path() / ("storm_dome_light_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _path = (_dir / "constant.exr").string();

        const int width = 64;
        const int height = 32;
        const std::vector<float> pixels(width * height * 3, value);
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(_path);
        if (!out) {
            ADD_FAILURE() << OIIO::geterror();

            return;
        }
        const OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::FLOAT);
        EXPECT_TRUE(out->open(_path, spec)) << out->geterror();
        EXPECT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
        EXPECT_TRUE(out->close()) << out->geterror();
    }

    ~ConstantEnvironment()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    const std::string& path() const
    {
        return _path;
    }

private:
    std::filesystem::path _dir;
    std::string _path;
};

// A dome named name. An empty file authors no texture; the other inputs are authored when not empty.
std::string
dome(const std::string& name,
     const std::string& file,
     const std::string& intensity,
     const std::string& exposure = std::string(),
     const std::string& color = std::string())
{
    std::string text = "    def DomeLight \"" + name + "\" {\n";
    if (!file.empty()) {
        text += "        asset inputs:texture:file = @" + file + "@\n";
        text += "        token inputs:texture:format = \"latlong\"\n";
    }
    text += "        float inputs:intensity = " + intensity + "\n";
    if (!exposure.empty()) {
        text += "        float inputs:exposure = " + exposure + "\n";
    }
    if (!color.empty()) {
        text += "        color3f inputs:color = " + color + "\n";
    }

    return text + "    }\n";
}

// The card under light rendered by Storm under owner, as meanLevel() does, keeping the engine for
// the next call; *freshEngine says whether it was made for this one. False after a gtest failure.
bool
renderOnEngine(const void* owner,
               const PXR_NS::SdfLayerRefPtr& layer,
               double* mean,
               bool* freshEngine)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the lit card did not open";

        return false;
    }
    HydraRender::Request request;
    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = kSize;
    request.height = kSize;
    request.renderer = kRenderDelegateStormId;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    if (!HydraRender::render(request, &result, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kSize * kSize * 4)) {
        ADD_FAILURE() << "Storm gave " << result.rgba.size() << " values for " << kSize << " x " << kSize << " pixels";

        return false;
    }
    double sum = 0.;
    for (std::size_t i = 0; i < result.rgba.size(); i += 4) {
        sum += double(result.rgba[i]) + double(result.rgba[i + 1]) + double(result.rgba[i + 2]);
    }
    *mean = sum / (3. * kSize * kSize);
    *freshEngine = result.trace.freshEngine;

    return true;
}

std::string
textureFileOf(const PXR_NS::HdSceneIndexBaseRefPtr& sceneIndex,
              const char* path,
              bool* present)
{
    const PXR_NS::HdContainerDataSourceHandle light = PXR_NS::HdLightSchema::GetFromParent(sceneIndex->GetPrim(PXR_NS::SdfPath(path)).dataSource).GetContainer();
    *present = false;
    if (!light) {
        return std::string();
    }
    const PXR_NS::HdSampledDataSourceHandle file = PXR_NS::HdSampledDataSource::Cast(light->Get(PXR_NS::HdLightTokens->textureFile));
    if (!file) {
        return std::string();
    }
    const PXR_NS::VtValue value = file->GetValue(0.f);
    if (!value.IsHolding<PXR_NS::SdfAssetPath>()) {
        return std::string();
    }
    *present = true;

    return value.UncheckedGet<PXR_NS::SdfAssetPath>().GetResolvedPath();
}
} // anon namespace

TEST(StormDomeLight, TheWhiteImageIsFoundBesideTheExecutable)
{
    const std::string& path = StormDomeLightFilter::whiteEnvironmentPath();
    ASSERT_FALSE(path.empty()) << "Resources/storm/whiteDome.hdr is missing beside this executable";

    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path);
    ASSERT_TRUE(bool(in)) << OIIO::geterror();
    const OIIO::ImageSpec& spec = in->spec();
    ASSERT_GE(spec.nchannels, 3);
    std::vector<float> pixels(std::size_t(spec.width) * spec.height * spec.nchannels);
    ASSERT_TRUE(in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data())) << in->geterror();
    for (const float p : pixels) {
        EXPECT_FLOAT_EQ(1.f, p);
    }
}

TEST(StormDomeLight, TheFilterServesTheWhiteImageOnlyToDomesWithoutAResolvedFile)
{
    const WhiteEnvironment white;
    const std::string& environment = StormDomeLightFilter::whiteEnvironmentPath();
    ASSERT_FALSE(environment.empty());

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Xform \"World\" {\n"
                                        + dome("Untextured", std::string(), "1") + dome("Missing", kMissingFile, "1") + dome("Textured", white.path(), "1")
                                        + "    def SphereLight \"Bulb\" {\n"
                                          "    }\n"
                                          "}\n"));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdImagingStageSceneIndexRefPtr input = PXR_NS::UsdImagingStageSceneIndex::New();
    input->SetStage(stage);
    const PXR_NS::HdSceneIndexBaseRefPtr filter = StormDomeLightFilter::New(input, environment);

    bool present = false;
    EXPECT_EQ(environment, textureFileOf(filter, "/World/Untextured", &present));
    EXPECT_TRUE(present);
    EXPECT_EQ(environment, textureFileOf(filter, "/World/Missing", &present));
    EXPECT_TRUE(present);
    const std::string textured = textureFileOf(filter, "/World/Textured", &present);
    EXPECT_TRUE(present);
    EXPECT_FALSE(textured.empty());
    EXPECT_NE(environment, textured);
    EXPECT_EQ(textureFileOf(input, "/World/Textured", &present), textured);
    textureFileOf(filter, "/World/Bulb", &present);
    EXPECT_FALSE(present);

    EXPECT_EQ(get_pointer(input), get_pointer(StormDomeLightFilter::New(input, std::string())));
}

TEST(StormDomeLight, AnUntexturedDomeLightsAWhiteCardAsAWhiteImageDoes)
{
    if (!stormOrSkip()) {
        return;
    }
    const WhiteEnvironment white;
    struct Case {
        const char* name;
        std::string untextured;
        std::string textured;
        double expected;
    };
    const std::vector<Case> cases = {
        { "intensity 1", dome("Dome", std::string(), "1"), dome("Dome", white.path(), "1"), kAlbedo },
        { "intensity 2", dome("Dome", std::string(), "2"), dome("Dome", white.path(), "2"), 2. * kAlbedo },
        { "exposure 1", dome("Dome", std::string(), "1", "1"), dome("Dome", white.path(), "1", "1"), 2. * kAlbedo },
        { "a missing file", dome("Dome", kMissingFile, "1"), dome("Dome", white.path(), "1"), kAlbedo },
        { "two domes", dome("Dome", std::string(), "1") + dome("Other", std::string(), "1"), dome("Dome", white.path(), "1") + dome("Other", white.path(), "1"), kAlbedo },
    };
    const std::map<std::string, PXR_NS::VtValue> settings;
    for (const Case& c : cases) {
        double untextured = 0.;
        double textured = 0.;
        if (!meanLevel(kRenderDelegateStormId, c.untextured, 1., settings, &untextured) || !meanLevel(kRenderDelegateStormId, c.textured, 1., settings, &textured)) {
            continue;
        }
        std::printf("[          ] %s: untextured %.4f, white image %.4f, expected %.4f\n", c.name, untextured, textured, c.expected);
        EXPECT_GT(textured, 0.) << c.name;
        EXPECT_NEAR(textured, untextured, kMatchTolerance * textured) << c.name;
        EXPECT_NEAR(c.expected, untextured, kTolerance * c.expected) << c.name;
    }
    HydraRender::releaseAllCpuEngines();
}

TEST(StormDomeLight, AColouredUntexturedDomeLightsAPreviewSurfaceInItsHue)
{
    if (!stormOrSkip()) {
        return;
    }
    const WhiteEnvironment white;
    const std::string color("(1, 0.5, 0.25)");
    const std::map<std::string, PXR_NS::VtValue> settings;
    double untextured = 0.;
    double textured = 0.;
    double channels[3] = { 0., 0., 0. };
    double reference[3] = { 0., 0., 0. };
    const bool rendered = meanLevel(kRenderDelegateStormId, dome("Dome", std::string(), "1", std::string(), color), 1., settings, &untextured, eCardMaterialPreviewSurface, std::string(), channels)
        && meanLevel(kRenderDelegateStormId, dome("Dome", white.path(), "1", std::string(), color), 1., settings, &textured, eCardMaterialPreviewSurface, std::string(), reference);
    HydraRender::releaseAllCpuEngines();
    ASSERT_TRUE(rendered);

    const char* names[3] = { "red", "green", "blue" };
    std::printf("[          ] untextured %.4f %.4f %.4f, white image %.4f %.4f %.4f\n", channels[0], channels[1], channels[2], reference[0], reference[1], reference[2]);
    EXPECT_GT(channels[0], 0.25 * NoMaterialFallback::kDiffuseGrey);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(reference[c], channels[c], kMatchTolerance * reference[c]) << names[c];
    }
    ASSERT_GT(channels[0], 0.);
    EXPECT_NEAR(0.5, channels[1] / channels[0], kTolerance * 0.5);
    EXPECT_NEAR(0.25, channels[2] / channels[0], kTolerance * 0.25);
}

TEST(StormDomeLight, SettingAndClearingTheTextureLiveSwitchesTheLevelOnTheSameEngine)
{
    if (!stormOrSkip()) {
        return;
    }
    const float grey = 0.25f;
    const ConstantEnvironment environment(grey);
    const std::string light = "    def DomeLight \"Dome\" {\n"
                              "        asset inputs:texture:file\n"
                              "        token inputs:texture:format = \"latlong\"\n"
                              "        float inputs:intensity = 1\n"
                              "    }\n";
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString(litCard(light, 1.)));
    const PXR_NS::SdfPath file("/World/Dome.inputs:texture:file");

    static const int owner = 0;
    double untextured = 0.;
    double textured = 0.;
    double cleared = 0.;
    bool firstFresh = false;
    bool texturedFresh = true;
    bool clearedFresh = true;
    std::string error;
    ASSERT_TRUE(renderOnEngine(&owner, layer, &untextured, &firstFresh));
    ASSERT_TRUE(SceneWriteBarrier::runExclusive([&]() {
        layer->SetField(file, PXR_NS::SdfFieldKeys->Default, PXR_NS::VtValue(PXR_NS::SdfAssetPath(environment.path())));
    },
                                                &error))
        << error;
    ASSERT_TRUE(renderOnEngine(&owner, layer, &textured, &texturedFresh));
    ASSERT_TRUE(SceneWriteBarrier::runExclusive([&]() {
        layer->EraseField(file, PXR_NS::SdfFieldKeys->Default);
    },
                                                &error))
        << error;
    ASSERT_TRUE(renderOnEngine(&owner, layer, &cleared, &clearedFresh));
    HydraRender::release(&owner);
    HydraRender::releaseAllCpuEngines();

    std::printf("[          ] untextured %.4f, textured %.4f, cleared %.4f\n", untextured, textured, cleared);
    EXPECT_TRUE(firstFresh);
    EXPECT_FALSE(texturedFresh);
    EXPECT_FALSE(clearedFresh);
    EXPECT_NEAR(kAlbedo, untextured, kTolerance * kAlbedo);
    EXPECT_NEAR(grey * kAlbedo, textured, kTolerance * grey * kAlbedo);
    EXPECT_NEAR(untextured, cleared, kMatchTolerance * untextured);
}

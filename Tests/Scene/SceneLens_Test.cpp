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

#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <pxr/base/gf/vec2i.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Transform/LensModelParams.h"

NATRON_NAMESPACE_USING

namespace {
class SceneLensTest : public BaseTest {
};

const char* const kLensTypeName = "NatronLens";

const PXR_NS::UsdPrimDefinition*
lensDefinition()
{
    return PXR_NS::UsdSchemaRegistry::GetInstance().FindConcretePrimDefinition(PXR_NS::TfToken(kLensTypeName));
}
} // namespace

TEST_F(SceneLensTest, TheSchemaIsRegisteredAtStartUp)
{
    std::string error;
    EXPECT_TRUE(SceneSchemas::registerLensSchema(&error)) << error;
    EXPECT_TRUE(PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("natronLens") != nullptr);
    EXPECT_TRUE(lensDefinition() != nullptr);
}

TEST_F(SceneLensTest, EveryModelParameterIsAnAttributeWithTheTableDefault)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdPrimDefinition* definition = lensDefinition();
    ASSERT_TRUE(definition != nullptr);

    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        const PXR_NS::TfToken name(std::string("parameters:") + def.name);
        if (def.dimensions == 2) {
            PXR_NS::GfVec2f value;
            ASSERT_TRUE(definition->GetAttributeFallbackValue(name, &value)) << name.GetString();
            EXPECT_FLOAT_EQ((float)def.defaultValue[0], value[0]) << name.GetString();
            EXPECT_FLOAT_EQ((float)def.defaultValue[1], value[1]) << name.GetString();
        } else {
            float value = 0.f;
            ASSERT_TRUE(definition->GetAttributeFallbackValue(name, &value)) << name.GetString();
            EXPECT_FLOAT_EQ((float)def.defaultValue[0], value) << name.GetString();
        }
    }
}

TEST_F(SceneLensTest, TheOtherAttributesCarryTheirFallbacks)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdPrimDefinition* definition = lensDefinition();
    ASSERT_TRUE(definition != nullptr);

    PXR_NS::TfToken model;
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken("model"), &model));
    EXPECT_EQ(std::string("none"), model.GetString());
    bool useCameraIntrinsics = true;
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken("useCameraIntrinsics"), &useCameraIntrinsics));
    EXPECT_FALSE(useCameraIntrinsics);
    PXR_NS::GfVec2i referenceSize(1, 1);
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken("referenceSize"), &referenceSize));
    EXPECT_EQ(0, referenceSize[0]);
    EXPECT_EQ(0, referenceSize[1]);
    float pixelAspectRatio = 0.f;
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken("pixelAspectRatio"), &pixelAspectRatio));
    EXPECT_FLOAT_EQ(1.f, pixelAspectRatio);
}

TEST_F(SceneLensTest, TheModelTokensAreTheLensDistortionOptionIds)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdPrimDefinition* definition = lensDefinition();
    ASSERT_TRUE(definition != nullptr);

    PXR_NS::VtTokenArray tokens;
    ASSERT_TRUE(definition->GetPropertyMetadata(PXR_NS::TfToken("model"), PXR_NS::SdfFieldKeys->AllowedTokens, &tokens));
    for (int type = 0; type < LensModelParams::kModelCount; ++type) {
        const char* token = LensModelParams::modelToken((LensModels::ModelType)type);
        ASSERT_TRUE(token != nullptr);
        bool found = false;
        for (const PXR_NS::TfToken& candidate : tokens) {
            found = found || candidate.GetString() == token;
        }
        EXPECT_TRUE(found) << token;
    }
}

TEST_F(SceneLensTest, ADefinedPrimIsAnInstanceOfTheType)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->DefinePrim(PXR_NS::SdfPath("/shot/plate"), PXR_NS::TfToken(kLensTypeName));
    ASSERT_TRUE(prim.IsValid());

    const PXR_NS::TfType type = PXR_NS::UsdSchemaRegistry::GetTypeFromSchemaTypeName(PXR_NS::TfToken(kLensTypeName));
    ASSERT_FALSE(type.IsUnknown());
    EXPECT_TRUE(prim.IsA(type));
    EXPECT_TRUE(prim.IsA<PXR_NS::UsdTyped>());
    EXPECT_FALSE(prim.IsA(PXR_NS::TfType::Find<PXR_NS::UsdGeomCamera>()));
    EXPECT_EQ(std::string(kLensTypeName), prim.GetTypeName().GetString());

    float k1 = 1.f;
    const PXR_NS::UsdAttribute attribute = prim.GetAttribute(PXR_NS::TfToken("parameters:k1"));
    ASSERT_TRUE(attribute.IsValid());
    ASSERT_TRUE(attribute.Get(&k1));
    EXPECT_FLOAT_EQ(0.f, k1);
}

TEST_F(SceneLensTest, AMissingPlugInfoIsReported)
{
    std::error_code ec;
    const std::filesystem::path empty = std::filesystem::temp_directory_path(ec) / "natronLensMissingPlugInfo";
    std::string error;

    EXPECT_FALSE(SceneSchemas::registerSchemaPlugin(empty.string(), "natronLensMissing", &error));
    EXPECT_NE(std::string::npos, error.find("Lens distortion is unavailable"));
    EXPECT_NE(std::string::npos, error.find("plugInfo.json is missing from this installation"));
    EXPECT_FALSE(SceneSchemas::registerSchemaPlugin(std::string(), "natronLensMissing", nullptr));
}

TEST_F(SceneLensTest, ThePluginIsStagedBesideTheExecutable)
{
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    ASSERT_FALSE(ec);
    const std::filesystem::path dir = (exe.parent_path() / ".." / "Resources" / "usd" / "natronLens").lexically_normal();
    EXPECT_TRUE(std::filesystem::is_regular_file(dir / "plugInfo.json", ec)) << dir.string();
    EXPECT_TRUE(std::filesystem::is_regular_file(dir / "generatedSchema.usda", ec)) << dir.string();
}

namespace {
// The camera's apertures give a 16:9 aspect, matching a 1920x1080 reference with square pixels.
const char* const kWideApertures = "        float horizontalAperture = 36\n"
                                   "        float verticalAperture = 20.25\n";

PXR_NS::UsdStageRefPtr
openStage(const std::string& body,
          double metersPerUnit = 0.01)
{
    if (!SceneSchemas::registerLensSchema(nullptr)) {
        return PXR_NS::UsdStageRefPtr();
    }
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    const std::string text = "#usda 1.0\n(\n    metersPerUnit = " + std::to_string(metersPerUnit) + "\n)\n" + body;
    if (!layer->ImportFromString(text)) {
        return PXR_NS::UsdStageRefPtr();
    }

    return PXR_NS::UsdStage::Open(layer);
}

std::vector<std::string>
candidateNames(const PXR_NS::UsdStageRefPtr& stage,
               const char* camera)
{
    std::vector<std::string> names;
    for (const PXR_NS::UsdPrim& lens : SceneLens::candidates(stage->GetPrimAtPath(PXR_NS::SdfPath(camera)))) {
        names.push_back(lens.GetPath().GetString());
    }

    return names;
}

SceneLens::LensChoice
named(const std::string& name)
{
    SceneLens::LensChoice choice;
    choice.kind = SceneLens::LensChoice::eKindNamed;
    choice.name = name;

    return choice;
}

SceneLens::LensChoice
kindOf(SceneLens::LensChoice::Kind kind)
{
    SceneLens::LensChoice choice;
    choice.kind = kind;

    return choice;
}

const PXR_NS::SdfPath kCamera("/World/cam");

LensModels::Frame
hdFrame()
{
    LensModels::Frame frame = { 0., 0., 1920., 1080., 1. };

    return frame;
}

// A fisheye lens on a camera whose focal length zooms from 35 to 70 between times 1 and 2.
std::string
zoomStage(bool useCameraIntrinsics)
{
    std::string text = std::string("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n") + kWideApertures;
    text += "        float focalLength.timeSamples = { 1: 35, 2: 70 }\n"
            "        def NatronLens \"lens\"\n"
            "        {\n"
            "            uniform token model = \"3defisheye8\"\n"
            "            float parameters:tde4_Distortion_Degree_2 = 0.02\n";
    text += std::string("            uniform bool useCameraIntrinsics = ") + (useCameraIntrinsics ? "1" : "0") + "\n";
    text += "            uniform int2 referenceSize = (1920, 1080)\n"
            "        }\n"
            "    }\n}\n";

    return text;
}

double
halfDiagonal(double width,
             double height)
{
    return std::sqrt(width * width + height * height) / 2.;
}
} // namespace

TEST_F(SceneLensTest, ChildrenAreTheCandidatesInNamespaceOrder)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"shot\" {}\n"
                                                   "        def Xform \"notALens\" {}\n"
                                                   "        def NatronLens \"plate\" {}\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);

    const std::vector<std::string> names = candidateNames(stage, "/World/cam");
    ASSERT_EQ(size_t(2), names.size());
    EXPECT_EQ(std::string("/World/cam/shot"), names[0]);
    EXPECT_EQ(std::string("/World/cam/plate"), names[1]);

    const std::vector<SceneLens::MenuEntry> entries = SceneLens::menuEntries(stage, kCamera);
    ASSERT_EQ(size_t(4), entries.size());
    EXPECT_EQ(std::string("Default"), entries[0].label);
    EXPECT_EQ(SceneLens::LensChoice::eKindDefault, entries[0].choice.kind);
    EXPECT_EQ(std::string("None"), entries[1].label);
    EXPECT_EQ(SceneLens::LensChoice::eKindNone, entries[1].choice.kind);
    EXPECT_EQ(std::string("shot"), entries[2].id);
    EXPECT_EQ(std::string("plate"), entries[3].id);
    EXPECT_EQ(SceneLens::LensChoice::eKindNamed, entries[3].choice.kind);
    EXPECT_EQ(std::string("plate"), entries[3].choice.name);
}

TEST_F(SceneLensTest, TheRelationshipOrdersTheCandidates)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n"
                                                   "    def Camera \"cam\"\n    {\n"
                                                   "        rel natron:lenses = [</World/shared/witness>, </World/cam/plate>]\n"
                                                   "        def NatronLens \"shot\" {}\n"
                                                   "        def NatronLens \"plate\" {}\n"
                                                   "    }\n"
                                                   "    def Scope \"shared\"\n    {\n"
                                                   "        def NatronLens \"witness\" {}\n"
                                                   "    }\n"
                                                   "    def Camera \"empty\"\n    {\n"
                                                   "        rel natron:lenses = []\n"
                                                   "        def NatronLens \"unlisted\" {}\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);

    const std::vector<std::string> names = candidateNames(stage, "/World/cam");
    ASSERT_EQ(size_t(2), names.size());
    EXPECT_EQ(std::string("/World/shared/witness"), names[0]);
    EXPECT_EQ(std::string("/World/cam/plate"), names[1]);

    EXPECT_TRUE(candidateNames(stage, "/World/empty").empty());
    EXPECT_EQ(size_t(2), SceneLens::menuEntries(stage, PXR_NS::SdfPath("/World/empty")).size());
}

TEST_F(SceneLensTest, DefaultNoneAndANameSelectTheLens)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"shot\"\n        {\n"
                                                   "            uniform token model = \"nuke\"\n"
                                                   "        }\n"
                                                   "        def NatronLens \"plate\"\n        {\n"
                                                   "            uniform token model = \"panotools\"\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_EQ(std::string("/World/cam/shot"), sample.lens.GetString());
    EXPECT_EQ(LensModels::eModelNuke, sample.model);
    EXPECT_TRUE(warning.empty()) << warning;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindNone), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_TRUE(warning.empty()) << warning;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("plate"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_EQ(std::string("/World/cam/plate"), sample.lens.GetString());
    EXPECT_EQ(LensModels::eModelPanoTools, sample.model);

    for (const char* id : { kSceneLensChoiceDefault, kSceneLensChoiceNone, "plate" }) {
        EXPECT_EQ(std::string(id), SceneLens::choiceId(SceneLens::choiceFromId(id)));
    }
    EXPECT_EQ(SceneLens::LensChoice::eKindNamed, SceneLens::choiceFromId("default").kind);
}

TEST_F(SceneLensTest, ADanglingTargetOrAGoneLensWarnsAndDistortsNothing)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        rel natron:lenses = [</World/cam/removed>, </World/cam/plate>]\n"
                                                   "        def NatronLens \"plate\"\n        {\n"
                                                   "            uniform token model = \"nuke\"\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_NE(std::string::npos, warning.find("/World/cam/removed")) << warning;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("removed"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_NE(std::string::npos, warning.find("removed")) << warning;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("plate"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_TRUE(warning.empty()) << warning;
}

TEST_F(SceneLensTest, AnUnknownModelTokenOrAnInvalidModelIsAnError)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"bad\"\n        {\n"
                                                   "            uniform token model = \"nonsense\"\n"
                                                   "        }\n"
                                                   "        def NatronLens \"flat\"\n        {\n"
                                                   "            uniform token model = \"3deradial4\"\n"
                                                   "            float parameters:tde4_filmback_width_cm = 0\n"
                                                   "            float parameters:tde4_filmback_height_cm = 0\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    EXPECT_FALSE(SceneLens::resolve(stage, kCamera, named("bad"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error));
    EXPECT_NE(std::string::npos, error.find("nonsense")) << error;
    EXPECT_FALSE(sample.active);

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("flat"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    ASSERT_TRUE(sample.active);
    LensModels::Model model;
    EXPECT_FALSE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(kCamera)), PXR_NS::UsdTimeCode(1.), hdFrame(), &model, &error));
    EXPECT_FALSE(error.empty());
}

// A projection resolved downstream through a lens that cannot be used names the lens's error
// among the unresolved projections, rather than projecting as though there were no lens.
TEST_F(SceneLensTest, ADownstreamProjectionThroughABadLensIsUnresolvedWithTheError)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(std::string("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n")
                                                   + kWideApertures
                                                   + "        def NatronLens \"bad\"\n        {\n"
                                                     "            uniform token model = \"nonsense\"\n"
                                                     "        }\n"
                                                     "    }\n"
                                                     "    def Shader \"projection\"\n    {\n"
                                                     "        string " kUSDProject3DAttrCamera " = \"/World/cam\"\n"
                                                     "        token " kUSDProject3DAttrLens " = \"bad\"\n"
                                                     "        int4 " kUSDProject3DAttrLensFormat " = (0, 0, 1920, 1080)\n"
                                                     "        double " kUSDProject3DAttrLensPixelAspect " = 1\n"
                                                     "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("projections");
    ASSERT_TRUE(layer != nullptr);
    std::vector<SceneProjectionCameras::Unresolved> unresolved;
    LiveTextureSourceList lensMaps;

    SceneProjectionCameras::resolve(stage, layer, &unresolved, &lensMaps);
    ASSERT_EQ((std::size_t)1, unresolved.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/projection"), unresolved[0].shader);
    EXPECT_EQ(std::string("/World/cam"), unresolved[0].camera);
    EXPECT_NE(std::string::npos, unresolved[0].lensError.find("nonsense")) << unresolved[0].lensError;
    EXPECT_TRUE(lensMaps.empty());
}

namespace {
std::string
mappedProjectionScene(const std::string& mapPath)
{
    return std::string("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n")
        + kWideApertures
        + "        def NatronLens \"mapped\"\n        {\n"
          "            asset "
        + kSceneLensAttrUndistortMap + " = @" + mapPath + "@\n"
                                                          "        }\n"
                                                          "    }\n"
                                                          "    def Shader \"projection\"\n    {\n"
                                                          "        string " kUSDProject3DAttrCamera " = \"/World/cam\"\n"
                                                          "        token " kUSDProject3DAttrLens " = \"mapped\"\n"
                                                          "        int4 " kUSDProject3DAttrLensFormat " = (0, 0, 1920, 1080)\n"
                                                          "        double " kUSDProject3DAttrLensPixelAspect " = 1\n"
                                                          "    }\n}\n";
}

bool
loadMapsOnWorker(const std::vector<SceneLensMaps::Request>& maps)
{
    bool loaded = false;
    std::thread worker([&]() { loaded = SceneLensMapBake::loadMaps(maps, std::function<bool()>()); });
    worker.join();

    return loaded;
}
} // namespace

// Resolving never loads a map: the projection stays unresolved, its map pending, until a thread
// that may wait has loaded it.
TEST_F(SceneLensTest, ADownstreamProjectionThroughAMappedLensResolvesOnceItsMapIsLoaded)
{
    const int width = 192;
    const int height = 108;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("undistort.exr")).toStdString();
    std::vector<float> pixels;
    for (int row = 0; row < height; ++row) {
        for (int x = 0; x < width; ++x) {
            pixels.push_back((float)((x + 0.5) / width));
            pixels.push_back((float)((height - row - 0.5) / height));
            pixels.push_back(0.f);
            pixels.push_back(1.f);
        }
    }
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    ASSERT_TRUE(bool(out)) << path;
    ASSERT_TRUE(out->open(path, OIIO::ImageSpec(width, height, 4, OIIO::TypeDesc::FLOAT))) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();

    const PXR_NS::UsdStageRefPtr stage = openStage(mappedProjectionScene(path));
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("projections");
    ASSERT_TRUE(layer != nullptr);
    std::vector<SceneProjectionCameras::Unresolved> unresolved;
    LiveTextureSourceList lensMaps;
    std::vector<SceneLensMaps::Request> pending;
    SceneProjectionCameras::resolve(stage, layer, &unresolved, &lensMaps, 0, LiveTextureSourceList(), &pending);
    ASSERT_EQ((std::size_t)1, unresolved.size());
    EXPECT_FALSE(unresolved[0].lensError.empty());
    EXPECT_TRUE(lensMaps.empty());
    ASSERT_EQ((std::size_t)1, pending.size());
    EXPECT_EQ(path, pending[0].undistortMap);

    ASSERT_TRUE(loadMapsOnWorker(pending));
    unresolved.clear();
    pending.clear();
    EXPECT_NE((U64)0, SceneProjectionCameras::resolve(stage, layer, &unresolved, &lensMaps, 0, LiveTextureSourceList(), &pending));
    EXPECT_TRUE(unresolved.empty());
    EXPECT_TRUE(pending.empty());
    ASSERT_EQ((std::size_t)1, lensMaps.size());
    EXPECT_EQ(LiveTextureSource::eKindLensMap, lensMaps[0].kind);

    // The store serves the map under the URI the projection reads.
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = lensMaps[0].getUri(1.);
    int numFailed = -1;
    std::thread worker([&]() { numFailed = store.prepare(lensMaps, 1.); });
    worker.join();
    EXPECT_EQ(0, numFailed) << store.getFailure(uri);
    const LiveTextureBufferConstPtr served = store.find(uri);
    ASSERT_TRUE(bool(served));
    EXPECT_EQ(width, served->getWidth());
    EXPECT_EQ(height, served->getHeight());
    store.clear();
}

// A map that cannot be loaded is no longer pending once tried: the projection has its error.
TEST_F(SceneLensTest, ADownstreamProjectionThroughAMissingMapIsUnresolvedWithTheError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("missing.exr")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = openStage(mappedProjectionScene(path));
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("projections");
    ASSERT_TRUE(layer != nullptr);
    std::vector<SceneProjectionCameras::Unresolved> unresolved;
    LiveTextureSourceList lensMaps;
    std::vector<SceneLensMaps::Request> pending;
    SceneProjectionCameras::resolve(stage, layer, &unresolved, &lensMaps, 0, LiveTextureSourceList(), &pending);
    ASSERT_EQ((std::size_t)1, pending.size());
    ASSERT_TRUE(loadMapsOnWorker(pending));

    unresolved.clear();
    pending.clear();
    SceneProjectionCameras::resolve(stage, layer, &unresolved, &lensMaps, 0, LiveTextureSourceList(), &pending);
    EXPECT_TRUE(pending.empty());
    EXPECT_TRUE(lensMaps.empty());
    ASSERT_EQ((std::size_t)1, unresolved.size());
    EXPECT_NE(std::string::npos, unresolved[0].lensError.find("missing.exr")) << unresolved[0].lensError;
}

TEST_F(SceneLensTest, ATimeSampledCoefficientInterpolatesAndUnauthoredOnesTakeTheDefaults)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(std::string("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n")
                                                   + kWideApertures
                                                   + "        def NatronLens \"lens\"\n        {\n"
                                                     "            uniform token model = \"nuke\"\n"
                                                     "            float parameters:k1.timeSamples = { 1: 0.1, 2: 0.3 }\n"
                                                     "            float2 parameters:center = (0.25, -0.5)\n"
                                                     "            uniform int2 referenceSize = (1920, 1080)\n"
                                                     "        }\n"
                                                     "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.5), &sample, &warning, &error)) << error;
    ASSERT_TRUE(sample.active);
    EXPECT_TRUE(warning.empty()) << warning;
    EXPECT_NEAR(0.2, sample.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_NEAR(0.25, sample.params[LensModelParams::eParamCenter][0], 1e-6);
    EXPECT_NEAR(-0.5, sample.params[LensModelParams::eParamCenter][1], 1e-6);
    EXPECT_EQ(1920, sample.referenceWidth);
    EXPECT_EQ(1080, sample.referenceHeight);
    EXPECT_DOUBLE_EQ(1., sample.pixelAspectRatio);
    EXPECT_FALSE(sample.useCameraIntrinsics);
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        if (def.param == LensModelParams::eParamK1 || def.param == LensModelParams::eParamCenter) {
            continue;
        }
        EXPECT_NEAR(def.defaultValue[0], sample.params[def.param][0], 1e-6) << def.name;
        if (def.dimensions == 2) {
            EXPECT_NEAR(def.defaultValue[1], sample.params[def.param][1], 1e-6) << def.name;
        }
    }

    LensModels::Model model;
    ASSERT_TRUE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(kCamera)), PXR_NS::UsdTimeCode(1.5), hdFrame(), &model, &error)) << error;
    EXPECT_TRUE(model.valid);
    EXPECT_EQ(LensModels::eModelNuke, model.type);
}

TEST_F(SceneLensTest, ACameraZoomDrivesA3DEModelOnlyWithTheFlagOn)
{
    const LensModels::Frame frame = hdFrame();
    for (bool flag : { true, false }) {
        const PXR_NS::UsdStageRefPtr stage = openStage(zoomStage(flag));
        ASSERT_TRUE(stage != nullptr);
        const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(kCamera));
        double focal[2] = { 0., 0. };
        double undistorted[2][2] = { { 0., 0. }, { 0., 0. } };
        for (int i = 0; i < 2; ++i) {
            const PXR_NS::UsdTimeCode time(1. + i);
            SceneLens::LensSample sample;
            std::string warning;
            std::string error;
            ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), time, &sample, &warning, &error)) << error;
            ASSERT_TRUE(sample.active);
            EXPECT_TRUE(warning.empty()) << warning;
            EXPECT_EQ(flag, sample.useCameraIntrinsics);
            LensModels::Model model;
            ASSERT_TRUE(SceneLens::buildModel(sample, camera, time, frame, &model, &error)) << error;
            focal[i] = model.c[0];
            ASSERT_TRUE(model.undistort(1700., 950., &undistorted[i][0], &undistorted[i][1]));
        }
        if (flag) {
            // 35 and 70 mm over a 36 x 20.25 mm filmback, in centimetres.
            const double radius = halfDiagonal(3.6, 2.025);
            EXPECT_NEAR(3.5 / radius, focal[0], 1e-6);
            EXPECT_NEAR(7.0 / radius, focal[1], 1e-6);
            EXPECT_GT(std::abs(undistorted[0][0] - undistorted[1][0]) + std::abs(undistorted[0][1] - undistorted[1][1]), 1e-3);
        } else {
            // The table's 1 cm focal length over its 0.8 x 0.6 cm filmback.
            EXPECT_NEAR(1. / halfDiagonal(0.8, 0.6), focal[0], 1e-6);
            EXPECT_DOUBLE_EQ(focal[0], focal[1]);
            EXPECT_DOUBLE_EQ(undistorted[0][0], undistorted[1][0]);
            EXPECT_DOUBLE_EQ(undistorted[0][1], undistorted[1][1]);
        }
    }
}

TEST_F(SceneLensTest, CameraIntrinsicsFollowTheStageUnits)
{
    // In decimetres, a tenth of a scene unit is a centimetre: 3.5 is the same 35 mm lens.
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        float horizontalAperture = 3.6\n"
                                                   "        float verticalAperture = 2.025\n"
                                                   "        float focalLength = 3.5\n"
                                                   "        def NatronLens \"lens\"\n        {\n"
                                                   "            uniform token model = \"3defisheye8\"\n"
                                                   "            uniform bool useCameraIntrinsics = 1\n"
                                                   "            uniform int2 referenceSize = (1920, 1080)\n"
                                                   "        }\n"
                                                   "    }\n}\n",
                                                   0.1);
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;
    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    LensModels::Model model;
    ASSERT_TRUE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(kCamera)), PXR_NS::UsdTimeCode(1.), hdFrame(), &model, &error)) << error;
    EXPECT_NEAR(3.5 / halfDiagonal(3.6, 2.025), model.c[0], 1e-6);
}

TEST_F(SceneLensTest, AnAspectMismatchWarnsAndFitsHorizontally)
{
    const auto lensOn = [](const char* apertures, const char* referenceSize, const char* pixelAspectRatio) {
        std::string text = std::string("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n") + apertures;
        text += "        float focalLength = 35\n"
                "        def NatronLens \"lens\"\n        {\n"
                "            uniform token model = \"3defisheye8\"\n"
                "            uniform bool useCameraIntrinsics = 1\n";
        text += std::string("            uniform int2 referenceSize = ") + referenceSize + "\n";
        text += std::string("            uniform float pixelAspectRatio = ") + pixelAspectRatio + "\n";
        text += "        }\n"
                "    }\n}\n";

        return text;
    };
    const char* const academy = "        float horizontalAperture = 20.955\n"
                                "        float verticalAperture = 15.2908\n";
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    const PXR_NS::UsdStageRefPtr mismatched = openStage(lensOn(academy, "(1920, 1080)", "1"));
    ASSERT_TRUE(mismatched != nullptr);
    ASSERT_TRUE(SceneLens::resolve(mismatched, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_NE(std::string::npos, warning.find("horizontally")) << warning;
    LensModels::Model model;
    ASSERT_TRUE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(mismatched->GetPrimAtPath(kCamera)), PXR_NS::UsdTimeCode(1.), hdFrame(), &model, &error)) << error;
    const double width = 2.0955;
    EXPECT_NEAR(3.5 / halfDiagonal(width, width * 1080. / 1920.), model.c[0], 1e-5);

    const PXR_NS::UsdStageRefPtr squeezed = openStage(lensOn(kWideApertures, "(960, 1080)", "2"));
    ASSERT_TRUE(squeezed != nullptr);
    ASSERT_TRUE(SceneLens::resolve(squeezed, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_TRUE(warning.empty()) << warning;
    EXPECT_DOUBLE_EQ(2., sample.pixelAspectRatio);

    const PXR_NS::UsdStageRefPtr withinTolerance = openStage(lensOn(kWideApertures, "(1921, 1080)", "1"));
    ASSERT_TRUE(withinTolerance != nullptr);
    ASSERT_TRUE(SceneLens::resolve(withinTolerance, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(warning.empty()) << warning;
}

namespace {
bool
boundsOfRadial(double k1, SceneLens::Bounds* bounds, std::string* error)
{
    const LensModels::Frame format = { 0., 0., 1920., 1080., 1. };
    const LensModels::NukeParams params = { k1, 0., 0., 0., 1., 0., 0. };

    return SceneLens::undistortedBounds(LensModels::makeNuke(format, params), format, bounds, error);
}

double
area(const SceneLens::Bounds& b)
{
    return (b.x2 - b.x1) * (b.y2 - b.y1);
}
} // namespace

TEST_F(SceneLensTest, AnIdentityModelKeepsTheFormat)
{
    SceneLens::Bounds b;
    std::string error;
    ASSERT_TRUE(boundsOfRadial(0., &b, &error)) << error;
    EXPECT_NEAR(b.x1, 0., 1e-6);
    EXPECT_NEAR(b.y1, 0., 1e-6);
    EXPECT_NEAR(b.x2, 1920., 1e-6);
    EXPECT_NEAR(b.y2, 1080., 1e-6);
}

TEST_F(SceneLensTest, OppositeDistortionSignsGrowAndShrinkTheBounds)
{
    SceneLens::Bounds positive, negative;
    std::string error;
    ASSERT_TRUE(boundsOfRadial(0.05, &positive, &error)) << error;
    ASSERT_TRUE(boundsOfRadial(-0.05, &negative, &error)) << error;
    const double format = 1920. * 1080.;
    EXPECT_NE(area(positive) > format, area(negative) > format);
    EXPECT_NE(area(positive) < format, area(negative) < format);
}

TEST_F(SceneLensTest, ABoundaryThatDivergesIsAnError)
{
    int errors = 0;
    for (double k1 : { 0.9, -0.9 }) {
        SceneLens::Bounds b;
        std::string error;
        if (!boundsOfRadial(k1, &b, &error)) {
            EXPECT_FALSE(error.empty());
            ++errors;
        }
    }
    EXPECT_GT(errors, 0);
}

namespace {
const char* const kCameraOnly = "def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n        float horizontalAperture = 36\n        float verticalAperture = 20.25\n    }\n}\n";

SceneLens::LensValues
keyedRadialValues()
{
    SceneLens::LensValues values;
    values.model = LensModels::eModelNuke;
    values.params[LensModelParams::eParamK1].times = { 1., 2. };
    values.params[LensModelParams::eParamK1].values = { { 0.1, 0. }, { 0.3, 0. } };
    values.params[LensModelParams::eParamCenter].values = { { 0.25, -0.5 } };
    values.referenceWidth = 1920;
    values.referenceHeight = 1080;
    values.pixelAspectRatio = 2.;

    return values;
}
} // namespace

TEST_F(SceneLensTest, AnAuthoredLensResolvesAtKeyedAndInBetweenTimes)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(kCameraOnly);
    ASSERT_TRUE(stage != nullptr);
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "lens", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;

    for (double time : { 1., 1.5, 2. }) {
        SceneLens::LensSample sample;
        std::string warning;
        ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(time), &sample, &warning, &error)) << error;
        ASSERT_TRUE(sample.active);
        EXPECT_EQ(LensModels::eModelNuke, sample.model);
        EXPECT_NEAR(0.1 + 0.2 * (time - 1.), sample.params[LensModelParams::eParamK1][0], 1e-6) << time;
        EXPECT_NEAR(0.25, sample.params[LensModelParams::eParamCenter][0], 1e-6);
        EXPECT_NEAR(-0.5, sample.params[LensModelParams::eParamCenter][1], 1e-6);
        EXPECT_EQ(1920, sample.referenceWidth);
        EXPECT_EQ(1080, sample.referenceHeight);
        EXPECT_DOUBLE_EQ(2., sample.pixelAspectRatio);
        EXPECT_FALSE(sample.useCameraIntrinsics);
    }
}

TEST_F(SceneLensTest, AppendKeepsOneEntryAndReplaceDropsTheOthers)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(kCameraOnly);
    ASSERT_TRUE(stage != nullptr);
    std::string error;
    const PXR_NS::UsdRelationship lenses = stage->GetPrimAtPath(kCamera).GetRelationship(PXR_NS::TfToken(kSceneLensRelationship));
    PXR_NS::SdfPathVector targets;

    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "a", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "a", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;
    ASSERT_TRUE(lenses.GetTargets(&targets));
    ASSERT_EQ(1u, targets.size());
    EXPECT_TRUE(lenses.IsCustom());

    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "b", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;
    ASSERT_TRUE(lenses.GetTargets(&targets));
    ASSERT_EQ(2u, targets.size());
    EXPECT_EQ(kCamera.AppendChild(PXR_NS::TfToken("a")), targets[0]);
    EXPECT_EQ(kCamera.AppendChild(PXR_NS::TfToken("b")), targets[1]);

    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "c", keyedRadialValues(), SceneLens::eAddModeReplace, &error)) << error;
    ASSERT_TRUE(lenses.GetTargets(&targets));
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ(kCamera.AppendChild(PXR_NS::TfToken("c")), targets[0]);
}

TEST_F(SceneLensTest, AppendKeepsChildLensesFirstWhenNoRelationIsAuthored)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"plate\" {}\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "lens", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;

    const std::vector<std::string> expected = { "/World/cam/plate", "/World/cam/lens" };
    EXPECT_EQ(expected, candidateNames(stage, "/World/cam"));
}

TEST_F(SceneLensTest, OnlyTheParametersTheModelUsesAreAuthored)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(kCameraOnly);
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensValues values;
    values.model = LensModels::eModelPanoTools;
    values.params[LensModelParams::eParamPanoToolsA].values = { { 0.05, 0. } };
    values.params[LensModelParams::eParamK1].values = { { 0.7, 0. } };
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "lens", values, SceneLens::eAddModeAppend, &error)) << error;

    const PXR_NS::UsdPrim lens = stage->GetPrimAtPath(kCamera.AppendChild(PXR_NS::TfToken("lens")));
    ASSERT_TRUE(lens.IsValid());
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        const PXR_NS::UsdAttribute attribute = lens.GetAttribute(PXR_NS::TfToken(std::string(kSceneLensAttrParametersPrefix) + def.name));
        const bool expected = def.param == LensModelParams::eParamPanoToolsA;
        EXPECT_EQ(expected, attribute.HasAuthoredValue()) << def.name;
    }
}

TEST_F(SceneLensTest, AuthoringRejectsABadCameraNameOrKeys)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(kCameraOnly);
    ASSERT_TRUE(stage != nullptr);
    std::string error;
    EXPECT_FALSE(SceneLens::authorLens(stage, PXR_NS::SdfPath("/World"), "lens", keyedRadialValues(), SceneLens::eAddModeAppend, &error));
    EXPECT_FALSE(SceneLens::authorLens(stage, kCamera, "bad:name", keyedRadialValues(), SceneLens::eAddModeAppend, &error));
    SceneLens::LensValues values = keyedRadialValues();
    values.params[LensModelParams::eParamK1].times.push_back(3.);
    EXPECT_FALSE(SceneLens::authorLens(stage, kCamera, "lens", values, SceneLens::eAddModeAppend, &error));
}

TEST_F(SceneLensTest, AuthoringOverAnInputKeepsItsLensesFirstAndLeavesTheCameraAnOver)
{
    const PXR_NS::UsdStageRefPtr input = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        rel natron:lenses = </World/cam/plate>\n"
                                                   "        def NatronLens \"plate\" {}\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(input != nullptr);
    PXR_NS::SdfPathVector existing;
    ASSERT_TRUE(input->GetPrimAtPath(kCamera).GetRelationship(PXR_NS::TfToken(kSceneLensRelationship)).GetTargets(&existing));
    ASSERT_EQ(1u, existing.size());

    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    const PXR_NS::UsdStageRefPtr layerStage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(layerStage != nullptr);
    std::string error;
    ASSERT_TRUE(SceneLens::authorLensOver(layerStage, kCamera, "lens", keyedRadialValues(), SceneLens::eAddModeAppend, existing, &error)) << error;

    const PXR_NS::SdfPrimSpecHandle cameraSpec = layer->GetPrimAtPath(kCamera);
    ASSERT_TRUE(bool(cameraSpec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, cameraSpec->GetSpecifier());
    EXPECT_TRUE(cameraSpec->GetTypeName().IsEmpty());
    const PXR_NS::SdfPrimSpecHandle worldSpec = layer->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(bool(worldSpec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, worldSpec->GetSpecifier());
    const PXR_NS::SdfPrimSpecHandle lensSpec = layer->GetPrimAtPath(kCamera.AppendChild(PXR_NS::TfToken("lens")));
    ASSERT_TRUE(bool(lensSpec));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, lensSpec->GetSpecifier());
    EXPECT_EQ(std::string(kLensTypeName), lensSpec->GetTypeName().GetString());

    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    root->SetSubLayerPaths({ layer->GetIdentifier(), input->GetRootLayer()->GetIdentifier() });
    const PXR_NS::UsdStageRefPtr composed = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(composed != nullptr);
    EXPECT_TRUE(static_cast<bool>(PXR_NS::UsdGeomCamera(composed->GetPrimAtPath(kCamera))));
    const std::vector<std::string> expected = { "/World/cam/plate", "/World/cam/lens" };
    EXPECT_EQ(expected, candidateNames(composed, "/World/cam"));

    SceneLens::LensSample sample;
    std::string warning;
    ASSERT_TRUE(SceneLens::resolve(composed, kCamera, named("lens"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    ASSERT_TRUE(sample.active);
    EXPECT_NEAR(0.1, sample.params[LensModelParams::eParamK1][0], 1e-6);

    ASSERT_TRUE(SceneLens::authorLensOver(layerStage, kCamera, "lens", keyedRadialValues(), SceneLens::eAddModeReplace, existing, &error)) << error;
    const std::vector<std::string> replaced = { "/World/cam/lens" };
    EXPECT_EQ(replaced, candidateNames(composed, "/World/cam"));
}

TEST_F(SceneLensTest, TheMapAttributesCarryTheirFallbacks)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdPrimDefinition* definition = lensDefinition();
    ASSERT_TRUE(definition != nullptr);

    PXR_NS::TfToken mapType;
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken(kSceneLensAttrMapType), &mapType));
    EXPECT_EQ(std::string(kSceneLensMapTypeSTMap), mapType.GetString());
    PXR_NS::VtTokenArray tokens;
    ASSERT_TRUE(definition->GetPropertyMetadata(PXR_NS::TfToken(kSceneLensAttrMapType), PXR_NS::SdfFieldKeys->AllowedTokens, &tokens));
    ASSERT_EQ(2u, tokens.size());
    EXPECT_EQ(std::string(kSceneLensMapTypeSTMap), tokens[0].GetString());
    EXPECT_EQ(std::string(kSceneLensMapTypeIDistort), tokens[1].GetString());
    float idistortScale = 0.f;
    ASSERT_TRUE(definition->GetAttributeFallbackValue(PXR_NS::TfToken(kSceneLensAttrIDistortScale), &idistortScale));
    EXPECT_FLOAT_EQ(1.f, idistortScale);

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->DefinePrim(PXR_NS::SdfPath("/shot/plate"), PXR_NS::TfToken(kLensTypeName));
    for (const char* name : { kSceneLensAttrUndistortMap, kSceneLensAttrRedistortMap }) {
        const PXR_NS::UsdAttribute attribute = prim.GetAttribute(PXR_NS::TfToken(name));
        ASSERT_TRUE(attribute.IsValid()) << name;
        EXPECT_TRUE(PXR_NS::SdfValueTypeNames->Asset == attribute.GetTypeName()) << name;
        EXPECT_FALSE(attribute.HasAuthoredValue()) << name;
    }
}

TEST_F(SceneLensTest, ATimeSampledMapIsHeldBetweenItsFrames)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"plate\"\n        {\n"
                                                   "            asset undistortMap.timeSamples = { 1001: @natron://Lens1/rgba?v=0000000000000001@, 1002: @natron://Lens1/rgba?v=0000000000000002@ }\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    const std::string first = "natron://Lens1/rgba?v=0000000000000001";
    const std::string second = "natron://Lens1/rgba?v=0000000000000002";
    const std::vector<std::pair<double, std::string>> expected = { { 1000., first }, { 1001., first }, { 1001.5, first }, { 1001.99, first }, { 1002., second }, { 1003., second } };
    for (const std::pair<double, std::string>& at : expected) {
        ASSERT_TRUE(SceneLens::resolve(stage, kCamera, kindOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(at.first), &sample, &warning, &error)) << error;
        EXPECT_EQ(at.second, sample.undistortMap) << at.first;
        EXPECT_TRUE(sample.redistortMap.empty()) << at.first;
        EXPECT_TRUE(sample.hasMap());
        EXPECT_FALSE(sample.active);
        EXPECT_EQ(std::string("/World/cam/plate"), sample.lens.GetString());
        EXPECT_EQ(SceneLens::eMapTypeSTMap, sample.mapType);
        EXPECT_DOUBLE_EQ(1., sample.idistortScale);
    }
}

TEST_F(SceneLensTest, AMapOnlyLensIsValidAndAModelBesideMapsIsActive)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"maps\"\n        {\n"
                                                   "            uniform token model = \"none\"\n"
                                                   "            uniform token mapType = \"idistort\"\n"
                                                   "            uniform float idistortScale = 2\n"
                                                   "            uniform int2 referenceSize = (1920, 1080)\n"
                                                   "            asset redistortMap = @/no/such/dir/redistort.exr@\n"
                                                   "        }\n"
                                                   "        def NatronLens \"both\"\n        {\n"
                                                   "            uniform token model = \"nuke\"\n"
                                                   "            float parameters:k1 = 0.1\n"
                                                   "            asset undistortMap = @natron://Lens1/rgba?v=0000000000000003@\n"
                                                   "        }\n"
                                                   "        def NatronLens \"bare\"\n        {\n"
                                                   "            uniform token model = \"none\"\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("maps"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_TRUE(sample.hasMap());
    EXPECT_EQ(std::string("/World/cam/maps"), sample.lens.GetString());
    EXPECT_TRUE(sample.undistortMap.empty());
    // A file the resolver cannot find keeps its authored path, so loading it names the file.
    EXPECT_EQ(std::string("/no/such/dir/redistort.exr"), sample.redistortMap);
    EXPECT_EQ(SceneLens::eMapTypeIDistort, sample.mapType);
    EXPECT_DOUBLE_EQ(2., sample.idistortScale);
    EXPECT_EQ(1920, sample.referenceWidth);
    EXPECT_EQ(1080, sample.referenceHeight);

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("both"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_EQ(LensModels::eModelNuke, sample.model);
    EXPECT_NEAR(0.1, sample.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_TRUE(sample.hasMap());
    EXPECT_EQ(std::string("natron://Lens1/rgba?v=0000000000000003"), sample.undistortMap);

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("bare"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_FALSE(sample.hasMap());
    EXPECT_EQ(std::string("/World/cam/bare"), sample.lens.GetString());
}

TEST_F(SceneLensTest, AnUnknownMapTypeIsAnErrorOnlyWithAMap)
{
    const PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"World\"\n{\n    def Camera \"cam\"\n    {\n"
                                                   "        def NatronLens \"mapped\"\n        {\n"
                                                   "            uniform token mapType = \"uvmap\"\n"
                                                   "            asset undistortMap = @natron://Lens1/rgba?v=0000000000000004@\n"
                                                   "        }\n"
                                                   "        def NatronLens \"unmapped\"\n        {\n"
                                                   "            uniform token model = \"nuke\"\n"
                                                   "            uniform token mapType = \"uvmap\"\n"
                                                   "        }\n"
                                                   "    }\n}\n");
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;

    EXPECT_FALSE(SceneLens::resolve(stage, kCamera, named("mapped"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error));
    EXPECT_NE(std::string::npos, error.find("uvmap")) << error;
    EXPECT_FALSE(sample.hasMap());
    EXPECT_TRUE(sample.lens.IsEmpty());

    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("unmapped"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
}

TEST_F(SceneLensTest, AuthoredMapsRoundTripAndARewriteClearsThem)
{
    const PXR_NS::UsdStageRefPtr stage = openStage(kCameraOnly);
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensValues values;
    values.hasModel = false;
    values.mapType = SceneLens::eMapTypeIDistort;
    values.idistortScale = 0.5;
    values.referenceWidth = 1920;
    values.referenceHeight = 1080;
    values.undistortMap.times = { 1001., 1002. };
    values.undistortMap.paths = { "natron://Lens1/rgba?v=0000000000000005", "natron://Lens1/rgba?v=0000000000000006" };
    values.redistortMap.paths = { "natron://Lens1/rgba?v=0000000000000007" };
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "lens", values, SceneLens::eAddModeAppend, &error)) << error;

    const PXR_NS::UsdPrim lens = stage->GetPrimAtPath(kCamera.AppendChild(PXR_NS::TfToken("lens")));
    ASSERT_TRUE(lens.IsValid());
    PXR_NS::TfToken model;
    ASSERT_TRUE(lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrModel)).Get(&model));
    EXPECT_EQ(std::string(kSceneLensModelNone), model.GetString());
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        EXPECT_FALSE(lens.GetAttribute(PXR_NS::TfToken(std::string(kSceneLensAttrParametersPrefix) + def.name)).HasAuthoredValue()) << def.name;
    }

    SceneLens::LensSample sample;
    std::string warning;
    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("lens"), PXR_NS::UsdTimeCode(1001.5), &sample, &warning, &error)) << error;
    EXPECT_FALSE(sample.active);
    EXPECT_EQ(values.undistortMap.paths[0], sample.undistortMap);
    EXPECT_EQ(values.redistortMap.paths[0], sample.redistortMap);
    EXPECT_EQ(SceneLens::eMapTypeIDistort, sample.mapType);
    EXPECT_DOUBLE_EQ(0.5, sample.idistortScale);
    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("lens"), PXR_NS::UsdTimeCode(1002.), &sample, &warning, &error)) << error;
    EXPECT_EQ(values.undistortMap.paths[1], sample.undistortMap);

    ASSERT_TRUE(SceneLens::authorLens(stage, kCamera, "lens", keyedRadialValues(), SceneLens::eAddModeAppend, &error)) << error;
    for (const char* name : { kSceneLensAttrMapType, kSceneLensAttrIDistortScale, kSceneLensAttrUndistortMap, kSceneLensAttrRedistortMap }) {
        EXPECT_FALSE(lens.GetAttribute(PXR_NS::TfToken(name)).HasAuthoredValue()) << name;
    }
    ASSERT_TRUE(SceneLens::resolve(stage, kCamera, named("lens"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_TRUE(sample.active);
    EXPECT_FALSE(sample.hasMap());

    SceneLens::LensValues bad = values;
    bad.undistortMap.times.push_back(1003.);
    EXPECT_FALSE(SceneLens::authorLens(stage, kCamera, "lens", bad, SceneLens::eAddModeAppend, &error));
    bad = values;
    bad.redistortMap.paths = { std::string() };
    EXPECT_FALSE(SceneLens::authorLens(stage, kCamera, "lens", bad, SceneLens::eAddModeAppend, &error));
}

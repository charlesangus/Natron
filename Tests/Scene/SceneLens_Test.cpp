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

#include <filesystem>
#include <string>
#include <system_error>

#include <pxr/base/gf/vec2i.h>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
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

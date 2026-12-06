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

#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDApplyLook.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDBakeLook.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kAssetFile = NATRON_TESTS_FIXTURES_DIR "/look-layers-asset.usda";
const char* const kShotFile = NATRON_TESTS_FIXTURES_DIR "/look-layers-shot.usda";

// chair_01 is a plain reference, chair_02 an instanceable one and chair_03 has a variant set.
const char* const kChairs[] = { "/set/chairs/chair_01", "/set/chairs/chair_02", "/set/chairs/chair_03" };
const char* const kInstanceable = "/set/chairs/chair_02";

const char* const kParts[] = { "seat", "legs", "back" };

typedef std::map<std::string, std::string> BindingMap;

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setChoice(const NodePtr& node,
          const char* name,
          int value)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

const std::vector<PXR_NS::TfToken>&
purposes()
{
    static const std::vector<PXR_NS::TfToken> all = { PXR_NS::UsdShadeTokens->allPurpose,
                                                      PXR_NS::UsdShadeTokens->full,
                                                      PXR_NS::UsdShadeTokens->preview };

    return all;
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& path,
              const PXR_NS::TfToken& purpose)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose);

    return material ? material.GetPath().GetString() : std::string();
}

// Every part of the chair at root, for every purpose, keyed "part:purpose".
BindingMap
bindingsOf(const PXR_NS::UsdStageRefPtr& stage,
           const std::string& root)
{
    BindingMap bindings;

    for (const char* part : kParts) {
        for (const PXR_NS::TfToken& purpose : purposes()) {
            bindings[std::string(part) + ":" + purpose.GetString()] = boundMaterial(stage, root + "/" + part, purpose);
        }
    }

    return bindings;
}

std::string
movedTo(const std::string& path,
        const std::string& target)
{
    if (path.empty()) {
        return path;
    }

    return PXR_NS::SdfPath(path).ReplacePrefix(PXR_NS::SdfPath("/chair"), PXR_NS::SdfPath(target)).GetString();
}

// The chair at target binds what the lookdev chair does, moved along with it, or nothing when the
// look cannot reach it.
void
expectChair(const PXR_NS::UsdStageRefPtr& stage,
            const std::string& target,
            const BindingMap& lookdev,
            bool reached)
{
    for (const char* part : kParts) {
        for (const PXR_NS::TfToken& purpose : purposes()) {
            const std::string key = std::string(part) + ":" + purpose.GetString();
            const std::string expected = reached ? movedTo(lookdev.at(key), target) : std::string();

            EXPECT_EQ(expected, boundMaterial(stage, target + "/" + part, purpose)) << target << " " << key;
        }
    }
}

// True when every spec is a material, a shading prim, a scope or a typeless over: no geometry,
// transform, reference, payload or variant.
bool
holdsOnlyLookSpecs(const PXR_NS::SdfLayerHandle& layer)
{
    static const std::set<std::string> allowed = { "", "Scope", "Material", "Shader", "NodeGraph" };
    bool only = true;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(path);

        if (!spec) {
            return;
        }
        if (allowed.count(spec->GetTypeName().GetString()) == 0 || spec->HasReferences() || spec->HasPayloads() || !spec->GetVariantSets().empty()) {
            only = false;
        }
    });

    return only && layer->GetSubLayerPaths().empty();
}

bool
hasBindingSpecs(const PXR_NS::SdfLayerHandle& layer)
{
    bool found = false;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(path);

        if (!spec) {
            return;
        }
        for (const PXR_NS::SdfRelationshipSpecHandle& rel : spec->GetRelationships()) {
            found |= (rel->GetName().rfind("material:binding", 0) == 0);
        }
    });

    return found;
}
} // anonymous namespace

class LookLayersTest
    : public BaseTest,
      public ::testing::WithParamInterface<int> {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    NodePtr after(const char* pluginID,
                  const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    NodePtr read(const char* file)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));

        EXPECT_TRUE(bool(reader));
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(file);
        }

        return reader;
    }

    NodePtr assign(const NodePtr& input,
                   const char* pattern,
                   const char* materialPath,
                   USDAssignMaterial::PurposeEnum purpose)
    {
        NodePtr node = after(PLUGINID_NATRON_USDASSIGNMATERIAL, input);

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDAssignMaterialParamPrimPattern, pattern);
            setString(node, kUSDAssignMaterialParamMaterialPath, materialPath);
            setChoice(node, kUSDAssignMaterialParamPurpose, (int)purpose);
        }

        return node;
    }

    // Asset -> seat and back get the MaterialX cloth, the legs the preview-surface wood for the
    // preview purpose only -> LayerBreak -> USDBakeLook of /chair.
    NodePtr lookdev()
    {
        NodePtr seat = assign(read(kAssetFile), "/chair/seat", "/materials/Cloth", USDAssignMaterial::ePurposeAll);
        NodePtr back = assign(seat, "/chair/back", "/materials/Cloth", USDAssignMaterial::ePurposeAll);
        NodePtr legs = assign(back, "/chair/legs", "/materials/Wood", USDAssignMaterial::ePurposePreview);
        NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, legs));

        EXPECT_TRUE(bool(bake));
        if (bake) {
            setString(bake, kUSDBakeLookParamRootPrim, "/chair");
        }

        return bake;
    }

    NodePtr writeTo(const NodePtr& input,
                    const QString& path)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        EXPECT_TRUE(bool(writer));
        if (!writer) {
            return writer;
        }
        EXPECT_TRUE(writer->connectInput(input, 0));
        KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(writer->getKnobByName(kUSDWriteParamFile).get());
        KnobChoice* exportMode = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamExportMode).get());
        KnobChoice* frameRange = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamFrameRange).get());
        KnobInt* first = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamFirstFrame).get());
        KnobInt* last = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamLastFrame).get());
        EXPECT_TRUE(file && exportMode && frameRange && first && last);
        if (!(file && exportMode && frameRange && first && last)) {
            return writer;
        }
        file->setValue(path.toStdString());
        exportMode->setValue((int)USDWrite::eExportModeLayered);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);
        USDWrite* effect = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
        EXPECT_TRUE(effect != NULL);
        if (effect) {
            StatusEnum status = eStatusFailed;
            std::thread renderThread([&]() { status = effect->writeFrameRange(1, 1, ViewIdx(0)); });
            renderThread.join();
            EXPECT_EQ(eStatusOK, status);
        }
        EXPECT_TRUE(QFile::exists(path)) << path.toStdString();

        return writer;
    }

    // The lighting graph: scene -> USDApplyLook (File = the written look) -> USDWrite, reopened
    // fresh from disk.
    PXR_NS::UsdStageRefPtr applyAndReopen(const char* sceneFile,
                                          const QString& lookPath,
                                          USDApplyLook::ModeEnum mode,
                                          const char* pattern,
                                          const char* outName)
    {
        NodePtr apply = after(PLUGINID_NATRON_USDAPPLYLOOK, read(sceneFile));

        EXPECT_TRUE(bool(apply));
        if (!apply) {
            return PXR_NS::UsdStageRefPtr();
        }
        KnobFile* file = dynamic_cast<KnobFile*>(apply->getKnobByName(kUSDApplyLookParamFile).get());
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(lookPath.toStdString());
        }
        setChoice(apply, kUSDApplyLookParamMode, (int)mode);
        setString(apply, kUSDApplyLookParamSourceRoot, "/chair");
        setString(apply, kUSDApplyLookParamPrimPattern, pattern);

        const QString out = _dir.filePath(QString::fromUtf8(outName));
        writeTo(apply, out);

        return PXR_NS::UsdStage::Open(out.toStdString());
    }

    QTemporaryDir _dir;
};

TEST_P(LookLayersTest, LookFileRoundTripEveryBindingResolves)
{
    const USDApplyLook::ModeEnum mode = (USDApplyLook::ModeEnum)GetParam();
    ASSERT_TRUE(_dir.isValid());

    NodePtr bake = lookdev();
    ASSERT_TRUE(bool(bake));
    PXR_NS::UsdStageRefPtr lookdevStage = SceneOps::compose(evaluate(bake));
    ASSERT_TRUE(bool(lookdevStage));
    const BindingMap lookdevBindings = bindingsOf(lookdevStage, "/chair");
    const std::string allPurpose = PXR_NS::UsdShadeTokens->allPurpose.GetString();
    const std::string preview = PXR_NS::UsdShadeTokens->preview.GetString();
    const std::string full = PXR_NS::UsdShadeTokens->full.GetString();
    ASSERT_FALSE(lookdevBindings.at("seat:" + allPurpose).empty());
    ASSERT_FALSE(lookdevBindings.at("back:" + allPurpose).empty());
    ASSERT_FALSE(lookdevBindings.at("legs:" + preview).empty());
    EXPECT_NE(lookdevBindings.at("seat:" + allPurpose), lookdevBindings.at("legs:" + preview));
    EXPECT_TRUE(lookdevBindings.at("legs:" + allPurpose).empty());
    EXPECT_EQ(lookdevBindings.at("legs:" + allPurpose), lookdevBindings.at("legs:" + full));

    const QString lookPath = _dir.filePath(QString::fromUtf8("out/look.usda"));
    ASSERT_TRUE(bool(writeTo(bake, lookPath)));
    {
        PXR_NS::SdfLayerRefPtr look = PXR_NS::SdfLayer::FindOrOpen(lookPath.toStdString());
        ASSERT_TRUE(bool(look));
        EXPECT_TRUE(holdsOnlyLookSpecs(look));
        EXPECT_TRUE(hasBindingSpecs(look));
    }

    PXR_NS::UsdStageRefPtr shot = applyAndReopen(kShotFile, lookPath, mode, "/set/chairs/*", "out/shot.usda");
    ASSERT_TRUE(bool(shot));
    for (const char* chair : kChairs) {
        EXPECT_TRUE(bool(shot->GetPrimAtPath(PXR_NS::SdfPath(chair)))) << chair;
    }
    EXPECT_TRUE(shot->GetPrimAtPath(PXR_NS::SdfPath(kInstanceable)).IsInstance());

    switch (mode) {
    case USDApplyLook::eModeLayer:
        // An instanceable chair ignores bindings authored below its root.
        for (const char* chair : kChairs) {
            expectChair(shot, chair, lookdevBindings, std::string(chair) != kInstanceable);
        }
        break;
    case USDApplyLook::eModeSublayer:
        // The look keeps its /chair paths, which the shot does not have.
        for (const char* chair : kChairs) {
            expectChair(shot, chair, lookdevBindings, false);
        }
        break;
    case USDApplyLook::eModeReference:
        for (const char* chair : kChairs) {
            expectChair(shot, chair, lookdevBindings, true);
        }
        break;
    }

    if (mode == USDApplyLook::eModeSublayer) {
        // Where the scene does hold the look's own paths, the stacked look binds all of it.
        PXR_NS::UsdStageRefPtr asset = applyAndReopen(kAssetFile, lookPath, mode, "", "out/asset_shot.usda");
        ASSERT_TRUE(bool(asset));
        expectChair(asset, "/chair", lookdevBindings, true);
    }
}

TEST_P(LookLayersTest, LookFileTexturesResolveBesideTheLook)
{
    const USDApplyLook::ModeEnum mode = (USDApplyLook::ModeEnum)GetParam();
    ASSERT_TRUE(_dir.isValid());
    ASSERT_TRUE(QDir(_dir.path()).mkpath(QString::fromUtf8("look/textures")));
    ASSERT_TRUE(QDir(_dir.path()).mkpath(QString::fromUtf8("shot")));
    {
        QFile texture(_dir.filePath(QString::fromUtf8("look/textures/wood.png")));
        ASSERT_TRUE(texture.open(QIODevice::WriteOnly));
    }
    const QString lookPath = _dir.filePath(QString::fromUtf8("look/look.usda"));
    {
        QFile look(lookPath);
        ASSERT_TRUE(look.open(QIODevice::WriteOnly));
        look.write(R"usda(#usda 1.0
(
    defaultPrim = "chair"
)

over "chair"
{
    def Scope "mtl"
    {
        def Material "wood"
        {
            def Shader "tex"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @./textures/wood.png@
            }
        }
    }
}
)usda");
    }

    PXR_NS::UsdStageRefPtr shot = applyAndReopen(kShotFile, lookPath, mode, "/set/chairs/chair_01", "shot/shot.usda");
    ASSERT_TRUE(bool(shot));
    const std::string shader = (mode == USDApplyLook::eModeSublayer) ? "/chair/mtl/wood/tex" : "/set/chairs/chair_01/mtl/wood/tex";
    const PXR_NS::UsdAttribute file = shot->GetAttributeAtPath(PXR_NS::SdfPath(shader + ".inputs:file"));
    ASSERT_TRUE(bool(file)) << shader;
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset));
    EXPECT_FALSE(asset.GetResolvedPath().empty()) << asset.GetAssetPath();
}

INSTANTIATE_TEST_CASE_P(Modes,
                        LookLayersTest,
                        ::testing::Values((int)USDApplyLook::eModeLayer,
                                          (int)USDApplyLook::eModeSublayer,
                                          (int)USDApplyLook::eModeReference));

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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentMaterial.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kLookFixture = NATRON_TESTS_FIXTURES_DIR "/look-layers-asset.usda";

// The geometry the baked looks bind: /ASSET/seat and its neighbours.
const char* const kShot = "#usda 1.0\n"
                          "def Xform \"ASSET\"\n{\n"
                          "    def Mesh \"seat\"\n    {\n    }\n"
                          "    def Mesh \"legs\"\n    {\n    }\n"
                          "    def Mesh \"back\"\n    {\n    }\n"
                          "}\n";
const char* const kShotWithoutSeat = "#usda 1.0\n"
                                     "def Xform \"ASSET\"\n{\n"
                                     "    def Mesh \"legs\"\n    {\n    }\n"
                                     "}\n";
const char* const kChairWithMaterial = "#usda 1.0\n"
                                       "def Xform \"chair\"\n{\n"
                                       "    def Mesh \"seat\"\n    {\n    }\n"
                                       "}\n"
                                       "def Scope \"mats\"\n{\n"
                                       "    def Material \"Cloth\"\n    {\n    }\n"
                                       "}\n";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();

    return material ? material.GetPath().GetString() : std::string();
}
} // anonymous namespace

class USDComponentMaterialTest
    : public BaseTest {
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

    static QString message(const NodePtr& node,
                           int* type)
    {
        QString text;

        *type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, type, false);
        }

        return text;
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));

        return node;
    }

    NodePtr reading(const char* name,
                    const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();

        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // The fixture's /chair look with /chair/seat bound to material, baked at /chair and written to a file.
    std::string bakedLookFile(const char* name,
                              const char* material)
    {
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(std::string(kLookFixture));
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return std::string();
        }
        const PXR_NS::UsdPrim seat = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair/seat"));
        const PXR_NS::UsdShadeMaterial bound(stage->GetPrimAtPath(PXR_NS::SdfPath(std::string("/materials/") + material)));
        EXPECT_TRUE(bool(seat) && static_cast<bool>(bound));
        if (!seat || !bound) {
            return std::string();
        }
        // The fixture's layer is shared with every other reader, so the binding goes in the session layer.
        stage->SetEditTarget(PXR_NS::UsdEditTarget(stage->GetSessionLayer()));
        EXPECT_TRUE(PXR_NS::UsdShadeMaterialBindingAPI::Apply(seat).Bind(bound));

        LookBakeOptions options;
        options.root = PXR_NS::SdfPath("/chair");
        LookReport report;
        std::string error;
        const PXR_NS::SdfLayerRefPtr look = SceneLook::bakeLook(stage, options, &report, &error);
        EXPECT_TRUE(bool(look)) << error;
        if (!look) {
            return std::string();
        }
        const std::string path = _dir.filePath(QString::fromUtf8(name)).toStdString();
        EXPECT_TRUE(look->Export(path));

        return path;
    }

    // A USDComponentMaterial on scene applying the look file, as the variant variantName.
    NodePtr materialFromFile(const NodePtr& scene,
                             const std::string& path,
                             const char* variantName)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(scene, kUSDComponentMaterialInputScene));
        KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kUSDComponentMaterialParamFile).get());
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(path);
        }
        setString(node, kUSDComponentMaterialParamVariantName, variantName);

        return node;
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentMaterialTest, AssignChainBecomesMaterialVariant)
{
    NodePtr render = reading("render.usda", kChairWithMaterial);
    NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
    NodePtr assign = make(PLUGINID_NATRON_USDASSIGNMATERIAL);
    NodePtr material = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);
    ASSERT_TRUE(render && geometry && assign && material);
    EXPECT_TRUE(geometry->connectInput(render, kUSDComponentGeometryInputRender));
    EXPECT_TRUE(assign->connectInput(geometry, kUSDAssignMaterialInputScene));
    setString(assign, kUSDAssignMaterialParamPrimPattern, "/ASSET/geo/chair/seat");
    setString(assign, kUSDAssignMaterialParamMaterialPath, "/ASSET/geo/mats/Cloth");
    EXPECT_TRUE(material->connectInput(geometry, kUSDComponentMaterialInputScene));
    EXPECT_TRUE(material->connectInput(assign, kUSDComponentMaterialInputLook));
    setString(material, kUSDComponentMaterialParamVariantName, "cloth");

    const ScenePayload payload = evaluate(material);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ((std::size_t)3, layers.size());

    EXPECT_EQ((int)SceneComponentPart::eComponentPartGeometry, (int)layers[0].componentPart.part);
    EXPECT_FALSE(layers[1].context);
    EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)layers[1].componentPart.part);
    EXPECT_EQ("mtl", layers[1].componentPart.variantSet);
    EXPECT_EQ("cloth", layers[1].componentPart.variantName);
    EXPECT_TRUE(layers[2].context);
    ASSERT_TRUE(bool(layers[1].layer));
    // USDAssignMaterial binds through a collection on the root prim, so the variant holds that
    // binding and the bound material rather than a spec on the seat.
    const PXR_NS::SdfPrimSpecHandle variant = layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{mtl=cloth}"));
    ASSERT_TRUE(bool(variant));
    bool variantBinds = false;
    for (const PXR_NS::SdfRelationshipSpecHandle& relationship : variant->GetRelationships()) {
        variantBinds = variantBinds || (relationship->GetName().rfind(PXR_NS::UsdShadeTokens->materialBinding.GetString(), 0) == 0);
    }
    EXPECT_TRUE(variantBinds);
    EXPECT_TRUE(bool(layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{mtl=cloth}geo/mats/Cloth"))));
    EXPECT_FALSE(bool(layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/mats/Cloth"))));

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/chair/seat")).IsValid());
    EXPECT_EQ("/ASSET/geo/mats/Cloth", boundMaterial(stage, "/ASSET/geo/chair/seat"));
}

TEST_F(USDComponentMaterialTest, LookFileFromBakeLookApplies)
{
    const std::string lookPath = bakedLookFile("cloth.usda", "Cloth");
    ASSERT_FALSE(lookPath.empty());
    NodePtr shot = reading("shot.usda", kShot);
    ASSERT_TRUE(bool(shot));
    NodePtr material = materialFromFile(shot, lookPath, "cloth");
    ASSERT_TRUE(bool(material));

    {
        const ScenePayload payload = evaluate(material);
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage)) << error;

        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/mtl/Cloth")).IsValid());
        EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/seat"));
        EXPECT_EQ("", boundMaterial(stage, "/ASSET/legs"));
    }

    // Without a variant name the look is authored plainly.
    setString(material, kUSDComponentMaterialParamVariantName, "");
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(evaluate(material));
    ASSERT_GE(layers.size(), (std::size_t)2);
    const SceneLayerEntry& plain = layers.back();
    EXPECT_FALSE(plain.context);
    EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)plain.componentPart.part);
    EXPECT_TRUE(plain.componentPart.variantName.empty());
    ASSERT_TRUE(bool(plain.layer));
    EXPECT_TRUE(bool(plain.layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/mtl/Cloth"))));
}

TEST_F(USDComponentMaterialTest, TwoNodesTwoVariants)
{
    const std::string clothPath = bakedLookFile("cloth.usda", "Cloth");
    const std::string woodPath = bakedLookFile("wood.usda", "Wood");
    ASSERT_FALSE(clothPath.empty());
    ASSERT_FALSE(woodPath.empty());
    NodePtr shot = reading("shot.usda", kShot);
    ASSERT_TRUE(bool(shot));
    NodePtr cloth = materialFromFile(shot, clothPath, "cloth");
    ASSERT_TRUE(bool(cloth));
    NodePtr wood = materialFromFile(cloth, woodPath, "wood");
    ASSERT_TRUE(bool(wood));

    const ScenePayload payload = evaluate(wood);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(SceneOps::stripContext(payload));
    ASSERT_GE(layers.size(), (std::size_t)3);
    EXPECT_EQ("cloth", layers[layers.size() - 2].componentPart.variantName);
    EXPECT_EQ("wood", layers[layers.size() - 1].componentPart.variantName);

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdVariantSet variantSet = stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")).GetVariantSets().GetVariantSet("mtl");
    const std::vector<std::string> names = variantSet.GetVariantNames();
    EXPECT_EQ((std::size_t)2, names.size());
    // The later node's selection is the stronger one.
    EXPECT_EQ("wood", variantSet.GetVariantSelection());
    EXPECT_EQ("/ASSET/mtl/Wood", boundMaterial(stage, "/ASSET/seat"));
}

TEST_F(USDComponentMaterialTest, MissingPrimsWarn)
{
    const std::string lookPath = bakedLookFile("cloth.usda", "Cloth");
    ASSERT_FALSE(lookPath.empty());
    NodePtr shot = reading("shot.usda", kShotWithoutSeat);
    ASSERT_TRUE(bool(shot));
    NodePtr material = materialFromFile(shot, lookPath, "cloth");
    ASSERT_TRUE(bool(material));

    evaluate(material);
    int type = 0;
    const QString text = message(material, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/seat"))) << text.toStdString();
}

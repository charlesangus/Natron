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

#include <memory>
#include <string>
#include <thread>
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
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDBakeLook.h"
#include "Engine/Nodes/Scene/USDConfigureLayer.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// /Asset/geo/{a,b}, and the materials M and N.
const char* const kAsset = "#usda 1.0\n"
                           "def Xform \"Asset\"\n{\n"
                           "    def Xform \"geo\"\n    {\n"
                           "        def Mesh \"a\"\n        {\n        }\n"
                           "        def Mesh \"b\"\n        {\n        }\n"
                           "    }\n}\n"
                           "def Scope \"materials\"\n{\n"
                           "    def Material \"M\"\n    {\n    }\n"
                           "    def Material \"N\"\n    {\n    }\n}\n";

// /chair/hero holds kPayloadSource through a payload; /chair/base binds outside it.
const char* const kPayloadShot = "#usda 1.0\n"
                                 "def Xform \"chair\"\n{\n"
                                 "    def Xform \"hero\" (\n        prepend payload = @./source.usda@</src>\n    )\n    {\n    }\n"
                                 "    def Mesh \"base\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                 "        rel material:binding = </chair/mtl/stone>\n    }\n"
                                 "    def Scope \"mtl\"\n    {\n        def Material \"stone\"\n        {\n        }\n    }\n}\n";
const char* const kPayloadSource = "#usda 1.0\n"
                                   "def Xform \"src\"\n{\n"
                                   "    def Mesh \"seat\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                   "        rel material:binding = </src/mtl/wood>\n    }\n"
                                   "    def Scope \"mtl\"\n    {\n        def Material \"wood\"\n        {\n        }\n    }\n}\n";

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

void
collectSpecs(const PXR_NS::SdfPrimSpecHandle& spec,
             std::vector<PXR_NS::SdfPrimSpecHandle>* specs)
{
    for (const PXR_NS::SdfPrimSpecHandle& child : spec->GetNameChildren()) {
        specs->push_back(child);
        collectSpecs(child, specs);
    }
}

bool
hasBinding(const PXR_NS::SdfLayerHandle& layer,
           const char* relationshipPath)
{
    return layer && bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath(relationshipPath)));
}

std::vector<PXR_NS::SdfPrimSpecHandle>
getPrimSpecs(const PXR_NS::SdfLayerHandle& layer)
{
    std::vector<PXR_NS::SdfPrimSpecHandle> specs;

    if (layer) {
        collectSpecs(layer->GetPseudoRoot(), &specs);
    }

    return specs;
}

// True when layer holds no geometry or transform spec, only materials, scopes and overs.
bool
holdsOnlyLookSpecs(const PXR_NS::SdfLayerHandle& layer)
{
    for (const PXR_NS::SdfPrimSpecHandle& spec : getPrimSpecs(layer)) {
        const std::string type = spec->GetTypeName().GetString();
        if (type == "Mesh" || type == "Xform") {
            return false;
        }
    }

    return true;
}
} // anonymous namespace

class USDBakeLookTest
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

    // The layer the node emitted for an evaluation in context.
    static PXR_NS::SdfLayerRefPtr evaluateLayer(const NodePtr& node,
                                                const SceneEvaluationContext& context)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error))
            << error;
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);

        return layers.empty() ? PXR_NS::SdfLayerRefPtr() : layers.back().layer;
    }

    static QString message(const NodePtr& node)
    {
        QString text;
        int type = 0;

        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, &type, false);
        }

        return text;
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

    QString writeFile(const char* name,
                      const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();

        return path;
    }

    NodePtr reading(const QString& path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    NodePtr asset()
    {
        return reading(writeFile("asset.usda", kAsset));
    }

    NodePtr payloadAsset()
    {
        writeFile("source.usda", kPayloadSource);

        return reading(writeFile("shot.usda", kPayloadShot));
    }

    NodePtr assign(const NodePtr& input,
                   const char* pattern,
                   const char* materialPath)
    {
        NodePtr node = after(PLUGINID_NATRON_USDASSIGNMATERIAL, input);

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDAssignMaterialParamPrimPattern, pattern);
            setString(node, kUSDAssignMaterialParamMaterialPath, materialPath);
        }

        return node;
    }

    // Read -> two assigns, each a collection binding.
    NodePtr assignedAsset()
    {
        NodePtr wide = assign(asset(), "/Asset/geo/*", "/materials/M");

        return assign(wide, "/Asset/geo/a", "/materials/N");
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
            EXPECT_EQ(eStatusOK, status) << message(writer).toStdString();
        }
        EXPECT_TRUE(QFile::exists(path)) << path.toStdString();

        return writer;
    }

    QTemporaryDir _dir;
};

// Read -> assigns -> LayerBreak -> Bake -> Write: the file holds the materials and bindings and
// neither the read file nor the geometry.
TEST_F(USDBakeLookTest, BakeThenWriteHoldsOnlyLook)
{
    NodePtr brk = after(PLUGINID_NATRON_USDLAYERBREAK, assignedAsset());
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, brk);
    ASSERT_TRUE(brk && bake);

    const QString path = _dir.filePath(QString::fromUtf8("out/look.usda"));
    ASSERT_TRUE(bool(writeTo(bake, path)));
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(bool(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    EXPECT_TRUE(holdsOnlyLookSpecs(layer));
    EXPECT_TRUE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/materials/M"))));
    EXPECT_TRUE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/materials/N"))));

    bool bindsCollection = false;
    // USDAssignMaterial authors its collection binding on the pattern's root prim, not on the match.
    const PXR_NS::SdfPrimSpecHandle root = layer->GetPrimAtPath(PXR_NS::SdfPath("/Asset"));
    ASSERT_TRUE(bool(root));
    for (const PXR_NS::SdfRelationshipSpecHandle& rel : root->GetRelationships()) {
        bindsCollection |= (rel->GetName().rfind("material:binding:collection:", 0) == 0);
    }
    EXPECT_TRUE(bindsCollection);
    EXPECT_TRUE(message(bake).isEmpty()) << message(bake).toStdString();
}

// Without a break above it the node warns, and the file holds the upstream stage as well.
TEST_F(USDBakeLookTest, BakeWithoutLayerBreakWarns)
{
    NodePtr assigned = assignedAsset();
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, assigned);
    ASSERT_TRUE(assigned && bake);
    (void)evaluate(bake);
    EXPECT_TRUE(message(bake).contains(QString::fromUtf8("USDLayerBreak"))) << message(bake).toStdString();

    const QString path = _dir.filePath(QString::fromUtf8("out/all.usda"));
    ASSERT_TRUE(bool(writeTo(bake, path)));
    PXR_NS::UsdStageRefPtr written = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(written));
    EXPECT_TRUE(bool(written->GetPrimAtPath(PXR_NS::SdfPath("/Asset/geo/a"))));

    NodePtr brk = after(PLUGINID_NATRON_USDLAYERBREAK, assigned);
    NodePtr broken = after(PLUGINID_NATRON_USDBAKELOOK, brk);
    ASSERT_TRUE(brk && broken);
    (void)evaluate(broken);
    EXPECT_TRUE(message(broken).isEmpty()) << message(broken).toStdString();
}

// The look layer only repeats what the scene resolves, so the composed stage binds what the input did.
TEST_F(USDBakeLookTest, BakeLeavesViewerStageEquivalent)
{
    NodePtr assigned = assignedAsset();
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, assigned);
    ASSERT_TRUE(assigned && bake);

    PXR_NS::UsdStageRefPtr before = SceneOps::compose(evaluate(assigned));
    PXR_NS::UsdStageRefPtr baked = SceneOps::compose(evaluate(bake));
    ASSERT_TRUE(before && baked);
    EXPECT_EQ("/materials/N", boundMaterial(baked, "/Asset/geo/a"));
    EXPECT_EQ("/materials/M", boundMaterial(baked, "/Asset/geo/b"));
    EXPECT_EQ(boundMaterial(before, "/Asset/geo/a"), boundMaterial(baked, "/Asset/geo/a"));
    EXPECT_EQ(boundMaterial(before, "/Asset/geo/b"), boundMaterial(baked, "/Asset/geo/b"));
}

// A USDConfigureLayer opening a region above the bake sends the look to its save path.
TEST_F(USDBakeLookTest, BakeInsideConfigureLayerRegion)
{
    NodePtr brk = after(PLUGINID_NATRON_USDLAYERBREAK, assignedAsset());
    NodePtr region = after(PLUGINID_NATRON_USDCONFIGURELAYER, brk);
    ASSERT_TRUE(brk && region);
    KnobChoice* appliesTo = dynamic_cast<KnobChoice*>(region->getKnobByName(kUSDConfigureLayerParamAppliesTo).get());
    ASSERT_TRUE(appliesTo != NULL);
    appliesTo->setValueFromID("following", 0);
    setString(region, kUSDConfigureLayerParamSavePath, "look.usda");
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, region);
    ASSERT_TRUE(bool(bake));

    const QString path = _dir.filePath(QString::fromUtf8("out/shot.usda"));
    ASSERT_TRUE(bool(writeTo(bake, path)));
    const QString lookPath = _dir.filePath(QString::fromUtf8("out/look.usda"));
    ASSERT_TRUE(QFile::exists(lookPath));
    PXR_NS::SdfLayerRefPtr look = PXR_NS::SdfLayer::FindOrOpen(lookPath.toStdString());
    ASSERT_TRUE(bool(look));
    EXPECT_TRUE(holdsOnlyLookSpecs(look));
    EXPECT_TRUE(bool(look->GetPrimAtPath(PXR_NS::SdfPath("/materials/M"))));
    EXPECT_TRUE(bool(look->GetPrimAtPath(PXR_NS::SdfPath("/Asset"))));
}

TEST_F(USDBakeLookTest, MaterialsScopeOnlyEnabledUnderRoot)
{
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, NodePtr());
    ASSERT_TRUE(bool(bake));
    KnobChoice* location = dynamic_cast<KnobChoice*>(bake->getKnobByName(kUSDBakeLookParamMaterialsLocation).get());
    KnobString* scope = dynamic_cast<KnobString*>(bake->getKnobByName(kUSDBakeLookParamMaterialsScope).get());
    ASSERT_TRUE(location != NULL);
    ASSERT_TRUE(scope != NULL);

    EXPECT_TRUE(scope->isEnabled(0));
    location->setValue((int)USDBakeLook::eMaterialsLocationKeepPaths);
    EXPECT_FALSE(scope->isEnabled(0));
    location->setValue((int)USDBakeLook::eMaterialsLocationUnderRoot);
    EXPECT_TRUE(scope->isEnabled(0));
}

// A viewer that leaves a payload unloaded bakes a partial look and names the payload; a write of
// the same graph loads everything and bakes the whole look. Neither reuses the other's layer, and
// the write leaves the viewer's warning in place.
TEST_F(USDBakeLookTest, BakeKeysItsLayerOnTheLoadSet)
{
    NodePtr brk = after(PLUGINID_NATRON_USDLAYERBREAK, payloadAsset());
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, brk);
    ASSERT_TRUE(brk && bake);
    const SceneEvaluationContext viewer(SceneEvaluationContext::makeId(), std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));

    const PXR_NS::SdfLayerRefPtr partial = evaluateLayer(bake, viewer);
    ASSERT_TRUE(bool(partial));
    EXPECT_TRUE(hasBinding(partial, "/chair/base.material:binding"));
    EXPECT_FALSE(hasBinding(partial, "/chair/hero/seat.material:binding"));
    EXPECT_TRUE(message(bake).contains(QString::fromUtf8("/chair/hero"))) << message(bake).toStdString();

    const QString path = _dir.filePath(QString::fromUtf8("out/look.usda"));
    ASSERT_TRUE(bool(writeTo(bake, path)));
    PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(bool(written));
    EXPECT_TRUE(hasBinding(written, "/chair/base.material:binding"));
    EXPECT_TRUE(hasBinding(written, "/chair/hero/seat.material:binding"));
    EXPECT_TRUE(message(bake).contains(QString::fromUtf8("/chair/hero"))) << message(bake).toStdString();

    const PXR_NS::SdfLayerRefPtr complete = evaluateLayer(bake, SceneEvaluationContext());
    ASSERT_TRUE(bool(complete));
    EXPECT_NE(get_pointer(partial), get_pointer(complete));
    EXPECT_TRUE(hasBinding(complete, "/chair/hero/seat.material:binding"));

    const PXR_NS::SdfLayerRefPtr again = evaluateLayer(bake, viewer);
    ASSERT_TRUE(bool(again));
    EXPECT_NE(get_pointer(complete), get_pointer(again));
    EXPECT_FALSE(hasBinding(again, "/chair/hero/seat.material:binding"));
    EXPECT_TRUE(message(bake).contains(QString::fromUtf8("/chair/hero"))) << message(bake).toStdString();

    const SceneEvaluationContext loaded(SceneEvaluationContext::makeId(), SceneLoadSet::everything());
    const PXR_NS::SdfLayerRefPtr full = evaluateLayer(bake, loaded);
    ASSERT_TRUE(bool(full));
    EXPECT_TRUE(hasBinding(full, "/chair/hero/seat.material:binding"));
    EXPECT_FALSE(message(bake).contains(QString::fromUtf8("/chair/hero"))) << message(bake).toStdString();
}

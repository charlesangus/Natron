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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentGeometryVariants.h"
#include "Engine/Nodes/Scene/USDComponentMaterial.h"
#include "Engine/Nodes/Scene/USDComponentOutput.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kChairWithMaterial = "#usda 1.0\n"
                                       "def Xform \"chair\"\n{\n"
                                       "    def Mesh \"seat\"\n    {\n    }\n"
                                       "}\n"
                                       "def Scope \"mats\"\n{\n"
                                       "    def Material \"Cloth\"\n    {\n    }\n"
                                       "}\n";
const char* const kSet = "#usda 1.0\n"
                         "def Xform \"set\"\n{\n"
                         "}\n";
const char* const kChairA = "#usda 1.0\n"
                            "def Xform \"a\"\n{\n"
                            "    def Mesh \"cushionA\"\n    {\n    }\n"
                            "}\n";
const char* const kChairB = "#usda 1.0\n"
                            "def Xform \"b\"\n{\n"
                            "    def Mesh \"cushionB\"\n    {\n    }\n"
                            "}\n";

template <typename KNOB>
KNOB*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = getKnob<KnobString>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();

    return material ? material.GetPath().GetString() : std::string();
}

// The layers the top entry of payload keeps alive, none when it has no dependencies.
std::vector<PXR_NS::SdfLayerRefPtr>
dependencyLayers(const ScenePayload& payload)
{
    if (!payload.getImpl() || !payload.getImpl()->top.dependencies) {
        return std::vector<PXR_NS::SdfLayerRefPtr>();
    }

    return payload.getImpl()->top.dependencies->layers;
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = getKnob<KnobBool>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
writeText(const QString& path,
          const char* text)
{
    QFile file(path);

    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
    file.write(text);
    file.close();
}

QByteArray
readText(const QString& path)
{
    QFile file(path);

    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

std::vector<std::string>
referencedAssets(const PXR_NS::SdfLayerRefPtr& layer,
                 const char* primPath)
{
    std::vector<std::string> assets;
    const PXR_NS::SdfPrimSpecHandle prim = layer ? layer->GetPrimAtPath(PXR_NS::SdfPath(primPath)) : PXR_NS::SdfPrimSpecHandle();

    if (prim) {
        const std::vector<PXR_NS::SdfReference> references = prim->GetReferenceList().GetPrependedItems();
        for (const PXR_NS::SdfReference& reference : references) {
            assets.push_back(reference.GetAssetPath());
        }
    }

    return assets;
}

bool
containsLayer(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
              const PXR_NS::SdfLayerRefPtr& layer)
{
    for (const PXR_NS::SdfLayerRefPtr& candidate : layers) {
        if (get_pointer(candidate) == get_pointer(layer)) {
            return true;
        }
    }

    return false;
}
} // anonymous namespace

class USDComponentOutputTest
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
        KnobFile* knob = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // render captured as the geometry, then /ASSET/geo/chair/seat bound to Cloth as the material
    // variant "cloth"; the Material node is returned.
    NodePtr chairComponent(const NodePtr& render)
    {
        NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
        NodePtr assign = make(PLUGINID_NATRON_USDASSIGNMATERIAL);
        NodePtr material = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);

        if (!render || !geometry || !assign || !material) {
            return NodePtr();
        }
        EXPECT_TRUE(geometry->connectInput(render, kUSDComponentGeometryInputRender));
        EXPECT_TRUE(assign->connectInput(geometry, kUSDAssignMaterialInputScene));
        setString(assign, kUSDAssignMaterialParamPrimPattern, "/ASSET/geo/chair/seat");
        setString(assign, kUSDAssignMaterialParamMaterialPath, "/ASSET/geo/mats/Cloth");
        EXPECT_TRUE(material->connectInput(geometry, kUSDComponentMaterialInputScene));
        EXPECT_TRUE(material->connectInput(assign, kUSDComponentMaterialInputLook));
        setString(material, kUSDComponentMaterialParamVariantName, "cloth");

        return material;
    }

    NodePtr geometry(const char* file,
                     const char* text,
                     const char* variantName)
    {
        NodePtr reader = reading(file, text);
        NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);

        if (!(reader && component)) {
            return NodePtr();
        }
        EXPECT_TRUE(component->connectInput(reader, kUSDComponentGeometryInputRender));
        setString(component, kUSDComponentGeometryParamVariantName, variantName);

        return component;
    }

    // A USDSetAttribute after input, authoring an edit the component puts in its extra part.
    NodePtr extraEdit(const NodePtr& input)
    {
        NodePtr setAttribute = make(PLUGINID_NATRON_USDSETATTRIBUTE);

        if (!input || !setAttribute) {
            return NodePtr();
        }
        EXPECT_TRUE(setAttribute->connectInput(input, 0));
        setString(setAttribute, kUSDSetAttributeParamPrimPattern, "/ASSET/geo/chair/seat");
        setString(setAttribute, kUSDSetAttributeParamAttributeName, "userProperties:weight");
        KnobChoice* valueType = getKnob<KnobChoice>(setAttribute, kUSDSetAttributeParamValueType);
        EXPECT_TRUE(valueType != NULL);
        if (valueType) {
            valueType->setValueFromID("float", 0);
        }
        KnobDouble* value = getKnob<KnobDouble>(setAttribute, kUSDSetAttributeParamValue);
        EXPECT_TRUE(value != NULL);
        if (value) {
            value->setValue(2.5);
        }

        return setAttribute;
    }

    // Points node's Location at <folder>/<file>, folder relative to the test directory, and
    // returns the folder's path.
    QString locate(const NodePtr& node,
                   const char* folder,
                   const char* file)
    {
        const QString dir = _dir.filePath(QString::fromUtf8(folder));
        KnobOutputFile* location = getKnob<KnobOutputFile>(node, kUSDComponentOutputParamLocation);

        EXPECT_TRUE(location != NULL);
        if (location) {
            location->setValue(QDir(dir).filePath(QString::fromUtf8(file)).toStdString());
        }

        return dir;
    }

    static StatusEnum write(const NodePtr& node)
    {
        USDComponentOutput* writer = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());

        EXPECT_TRUE(writer != NULL);

        return writer ? writer->writeFrameRange(1, 1, ViewIdx(0)) : eStatusFailed;
    }

    NodePtr output(const NodePtr& scene,
                   const char* rootPrim)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTOUTPUT);

        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(scene, kUSDComponentOutputInputScene));
        setString(node, kUSDComponentOutputParamRootPrim, rootPrim);
        KnobChoice* mode = getKnob<KnobChoice>(node, kUSDComponentOutputParamThumbnailMode);
        EXPECT_TRUE(mode != NULL);
        if (mode) {
            mode->setValue((int)USDComponentOutput::eThumbnailModeNone);
        }

        return node;
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentOutputTest, OutputComposesComponentUnderRoot)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    ASSERT_TRUE(bool(material));
    NodePtr node = output(material, "chair");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ((std::size_t)1, layers.size());
    ASSERT_TRUE(bool(layers[0].layer));
    EXPECT_EQ("chair", layers[0].layer->GetDefaultPrim().GetString());
    const PXR_NS::SdfPrimSpecHandle root = layers[0].layer->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(root));
    const PXR_NS::SdfPathVector inherits = root->GetInheritPathList().GetPrependedItems();
    ASSERT_EQ((std::size_t)1, inherits.size());
    EXPECT_EQ("/__class__/chair", inherits.front().GetString());
    // The payload and the part layers are anonymous: only the entry keeps them alive.
    EXPECT_EQ((std::size_t)3, dependencyLayers(payload).size());

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::UsdModelAPI model(prim);
    PXR_NS::TfToken kind;
    EXPECT_TRUE(model.GetKind(&kind));
    EXPECT_EQ(PXR_NS::KindTokens->component, kind);
    std::string assetName;
    EXPECT_TRUE(model.GetAssetName(&assetName));
    EXPECT_EQ("chair", assetName);
    EXPECT_EQ("/chair/mtl/Cloth", boundMaterial(stage, "/chair/geo/chair/seat"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentOutputTest, UsdReferenceSourceInputReferencesIt)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    ASSERT_TRUE(bool(material));
    NodePtr component = output(material, "chair");
    NodePtr set = reading("set.usda", kSet);
    NodePtr reference = make(PLUGINID_NATRON_USDREFERENCE);
    ASSERT_TRUE(component && set && reference);
    setString(reference, kSceneParamPrimPath, "/set/chair_01");
    KnobChoice* source = getKnob<KnobChoice>(reference, kUSDReferenceParamSource);
    ASSERT_TRUE(source != NULL);
    source->setValueFromID("input", 0);
    ASSERT_TRUE(reference->connectInput(set, 0));
    ASSERT_TRUE(reference->connectInput(component, 1));

    const ScenePayload payload = evaluate(reference);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/set/chair_01"));
    ASSERT_TRUE(bool(prim));
    PXR_NS::TfToken kind;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(prim).GetKind(&kind));
    EXPECT_EQ(PXR_NS::KindTokens->component, kind);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set/chair_01/geo/chair/seat")).IsValid());
    EXPECT_EQ("/set/chair_01/mtl/Cloth", boundMaterial(stage, "/set/chair_01/geo/chair/seat"));
}

TEST_F(USDComponentOutputTest, NoGeometryIsError)
{
    NodePtr reader = reading("render.usda", kChairWithMaterial);
    ASSERT_TRUE(bool(reader));
    NodePtr node = output(reader, "chair");
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_FALSE(error.empty());
    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_FALSE(text.isEmpty());
}

TEST_F(USDComponentOutputTest, ExtraEditsGoToExtraPart)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    NodePtr setAttribute = make(PLUGINID_NATRON_USDSETATTRIBUTE);
    ASSERT_TRUE(material && setAttribute);
    ASSERT_TRUE(setAttribute->connectInput(material, 0));
    setString(setAttribute, kUSDSetAttributeParamPrimPattern, "/ASSET/geo/chair/seat");
    setString(setAttribute, kUSDSetAttributeParamAttributeName, "userProperties:weight");
    KnobChoice* valueType = getKnob<KnobChoice>(setAttribute, kUSDSetAttributeParamValueType);
    ASSERT_TRUE(valueType != NULL);
    valueType->setValueFromID("float", 0);
    KnobDouble* value = getKnob<KnobDouble>(setAttribute, kUSDSetAttributeParamValue);
    ASSERT_TRUE(value != NULL);
    value->setValue(2.5);
    NodePtr node = output(setAttribute, "chair");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    const std::vector<PXR_NS::SdfLayerRefPtr> dependencies = dependencyLayers(payload);
    ASSERT_EQ((std::size_t)4, dependencies.size());
    bool extraHasEdit = false;
    for (const PXR_NS::SdfLayerRefPtr& layer : dependencies) {
        if (layer && layer->GetAttributeAtPath(PXR_NS::SdfPath("/ASSET/geo/chair/seat.userProperties:weight"))) {
            extraHasEdit = true;
        }
    }
    EXPECT_TRUE(extraHasEdit);

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdPrim seat = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair/geo/chair/seat"));
    ASSERT_TRUE(bool(seat));
    const PXR_NS::UsdAttribute weight = seat.GetAttribute(PXR_NS::TfToken("userProperties:weight"));
    ASSERT_TRUE(bool(weight));
    float composed = 0.f;
    EXPECT_TRUE(weight.Get(&composed));
    EXPECT_FLOAT_EQ(2.5f, composed);
}

TEST_F(USDComponentOutputTest, ContextLayersExcluded)
{
    NodePtr render = reading("render.usda", kChairWithMaterial);
    NodePtr setAttribute = make(PLUGINID_NATRON_USDSETATTRIBUTE);
    NodePtr layerBreak = make(PLUGINID_NATRON_USDLAYERBREAK);
    ASSERT_TRUE(render && setAttribute && layerBreak);
    ASSERT_TRUE(setAttribute->connectInput(render, 0));
    setString(setAttribute, kUSDSetAttributeParamPrimPattern, "/chair/seat");
    setString(setAttribute, kUSDSetAttributeParamAttributeName, "userProperties:weight");
    ASSERT_TRUE(layerBreak->connectInput(setAttribute, 0));
    NodePtr material = chairComponent(layerBreak);
    ASSERT_TRUE(bool(material));
    NodePtr node = output(material, "chair");
    ASSERT_TRUE(bool(node));

    const ScenePayload input = evaluate(material);
    const ScenePayload payload = evaluate(node);
    const std::vector<PXR_NS::SdfLayerRefPtr> dependencies = dependencyLayers(payload);
    // Payload, geometry and material: the material's context layer, its variant selection, made
    // no extra part.
    EXPECT_EQ((std::size_t)3, dependencies.size());
    bool hasContext = false;
    for (const SceneLayerEntry& entry : SceneOps::getLayers(input)) {
        if (entry.context) {
            hasContext = true;
            EXPECT_FALSE(containsLayer(dependencies, entry.layer));
        }
    }
    EXPECT_TRUE(hasContext);
    for (const SceneLayerEntry& entry : SceneOps::getLayers(evaluate(layerBreak))) {
        EXPECT_TRUE(entry.context);
        EXPECT_FALSE(containsLayer(dependencies, entry.layer));
    }

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/chair/geo/chair/seat")).IsValid());
}

TEST_F(USDComponentOutputTest, WritesStandardFolder)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    ASSERT_TRUE(bool(material));
    NodePtr node = output(material, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");

    int writeType = 0;
    ASSERT_EQ(eStatusOK, write(node)) << message(node, &writeType).toStdString();
    const QDir dir(folder);
    for (const char* name : { "chair.usd", "payload.usdc", "geo.usdc", "mtl.usdc" }) {
        EXPECT_TRUE(QFileInfo(dir.filePath(QString::fromUtf8(name))).isFile()) << name;
    }
    // No extra edits, no extra part.
    EXPECT_FALSE(QFileInfo::exists(dir.filePath(QString::fromUtf8("extra.usdc"))));

    const PXR_NS::SdfLayerRefPtr top = PXR_NS::SdfLayer::OpenAsAnonymous(dir.filePath(QString::fromUtf8("chair.usd")).toStdString());
    ASSERT_TRUE(bool(top));
    EXPECT_EQ("chair", top->GetDefaultPrim().GetString());
    const PXR_NS::SdfPrimSpecHandle root = top->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(root));
    const std::vector<PXR_NS::SdfPayload> payloads = root->GetPayloadList().GetPrependedItems();
    ASSERT_EQ((std::size_t)1, payloads.size());
    EXPECT_EQ("./payload.usdc", payloads.front().GetAssetPath());
    const PXR_NS::SdfPathVector inherits = root->GetInheritPathList().GetPrependedItems();
    ASSERT_EQ((std::size_t)1, inherits.size());
    EXPECT_EQ("/__class__/chair", inherits.front().GetString());

    const PXR_NS::SdfLayerRefPtr payload = PXR_NS::SdfLayer::OpenAsAnonymous(dir.filePath(QString::fromUtf8("payload.usdc")).toStdString());
    ASSERT_TRUE(bool(payload));
    EXPECT_EQ("ASSET", payload->GetDefaultPrim().GetString());
    const std::vector<std::string> parts = referencedAssets(payload, "/ASSET");
    ASSERT_EQ((std::size_t)2, parts.size());
    EXPECT_EQ("./mtl.usdc", parts[0]);
    EXPECT_EQ("./geo.usdc", parts[1]);
    for (const char* name : { "geo.usdc", "mtl.usdc" }) {
        const PXR_NS::SdfLayerRefPtr part = PXR_NS::SdfLayer::OpenAsAnonymous(dir.filePath(QString::fromUtf8(name)).toStdString());
        ASSERT_TRUE(bool(part)) << name;
        EXPECT_EQ("ASSET", part->GetDefaultPrim().GetString()) << name;
    }

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(dir.filePath(QString::fromUtf8("chair.usd")).toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::UsdModelAPI model(prim);
    PXR_NS::TfToken kind;
    EXPECT_TRUE(model.GetKind(&kind));
    EXPECT_EQ(PXR_NS::KindTokens->component, kind);
    std::string assetName;
    EXPECT_TRUE(model.GetAssetName(&assetName));
    EXPECT_EQ("chair", assetName);
    PXR_NS::SdfAssetPath identifier;
    EXPECT_TRUE(model.GetAssetIdentifier(&identifier));
    EXPECT_EQ("./chair.usd", identifier.GetAssetPath());
    PXR_NS::VtArray<PXR_NS::SdfAssetPath> dependencies;
    EXPECT_TRUE(model.GetPayloadAssetDependencies(&dependencies));
    std::vector<std::string> recorded;
    for (const PXR_NS::SdfAssetPath& dependency : dependencies) {
        recorded.push_back(dependency.GetAssetPath());
    }
    EXPECT_TRUE(std::find(recorded.begin(), recorded.end(), "./geo.usdc") != recorded.end());
    EXPECT_TRUE(std::find(recorded.begin(), recorded.end(), "./mtl.usdc") != recorded.end());
    EXPECT_TRUE(std::find(recorded.begin(), recorded.end(), "./payload.usdc") == recorded.end());
    EXPECT_EQ("/chair/mtl/Cloth", boundMaterial(stage, "/chair/geo/chair/seat"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentOutputTest, FolderIsRelocatable)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    ASSERT_TRUE(bool(material));
    NodePtr node = output(material, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");
    ASSERT_EQ(eStatusOK, write(node));

    const QString moved = _dir.filePath(QString::fromUtf8("elsewhere"));
    ASSERT_TRUE(QDir().rename(folder, moved));
    ASSERT_FALSE(QFileInfo::exists(folder));

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(QDir(moved).filePath(QString::fromUtf8("chair.usd")).toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(prim.IsLoaded());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/chair/geo/chair/seat")).IsValid());
    EXPECT_EQ("/chair/mtl/Cloth", boundMaterial(stage, "/chair/geo/chair/seat"));
    for (const PXR_NS::SdfLayerHandle& layer : stage->GetUsedLayers()) {
        if (!layer->IsAnonymous()) {
            EXPECT_TRUE(layer->GetRealPath().find("/elsewhere/") != std::string::npos) << layer->GetRealPath();
        }
    }

    PXR_NS::VtArray<PXR_NS::SdfAssetPath> dependencies;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(prim).GetPayloadAssetDependencies(&dependencies));
    EXPECT_FALSE(dependencies.empty());
    for (const PXR_NS::SdfAssetPath& dependency : dependencies) {
        const QString path = QString::fromStdString(dependency.GetAssetPath());
        if (path.startsWith(QString::fromUtf8("./"))) {
            EXPECT_TRUE(QFileInfo::exists(QDir(moved).filePath(path))) << path.toStdString();
        }
    }
}

TEST_F(USDComponentOutputTest, RepublishRemovesOnlyOwnStaleFiles)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    NodePtr edit = extraEdit(material);
    ASSERT_TRUE(material && edit);
    NodePtr node = output(edit, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");
    setBool(node, kUSDComponentOutputParamVariantLayers, true);
    setString(node, kUSDComponentOutputParamVariantLayersSet, "mtl");
    ASSERT_EQ(eStatusOK, write(node));

    const QDir dir(folder);
    const QString extra = dir.filePath(QString::fromUtf8("extra.usdc"));
    const QString cloth = dir.filePath(QString::fromUtf8("variants/chair_cloth.usd"));
    ASSERT_TRUE(QFileInfo(extra).isFile());
    ASSERT_TRUE(QFileInfo(cloth).isFile());

    const QString notes = dir.filePath(QString::fromUtf8("notes.txt"));
    const QString foreignLayer = dir.filePath(QString::fromUtf8("variants/other.usd"));
    const QString foreignText = dir.filePath(QString::fromUtf8("variants/chair_notes.txt"));
    const QString staleVariant = dir.filePath(QString::fromUtf8("variants/chair_old.usd"));
    writeText(notes, "notes");
    writeText(foreignLayer, "#usda 1.0\n");
    writeText(foreignText, "notes");
    writeText(staleVariant, "#usda 1.0\n");

    // No extra edits any more.
    ASSERT_TRUE(node->replaceInput(material, kUSDComponentOutputInputScene));
    ASSERT_EQ(eStatusOK, write(node));
    EXPECT_FALSE(QFileInfo::exists(extra));
    EXPECT_FALSE(QFileInfo::exists(staleVariant));
    EXPECT_TRUE(QFileInfo(cloth).isFile());
    EXPECT_TRUE(QFileInfo(notes).isFile());
    EXPECT_TRUE(QFileInfo(foreignLayer).isFile());
    EXPECT_TRUE(QFileInfo(foreignText).isFile());
    const PXR_NS::SdfLayerRefPtr payload = PXR_NS::SdfLayer::OpenAsAnonymous(dir.filePath(QString::fromUtf8("payload.usdc")).toStdString());
    ASSERT_TRUE(bool(payload));
    EXPECT_EQ((std::size_t)2, referencedAssets(payload, "/ASSET").size());

    // Variant layers off: the one written before is stale too.
    setBool(node, kUSDComponentOutputParamVariantLayers, false);
    ASSERT_EQ(eStatusOK, write(node));
    EXPECT_FALSE(QFileInfo::exists(cloth));
    EXPECT_TRUE(QFileInfo(foreignLayer).isFile());
    EXPECT_TRUE(QFileInfo(foreignText).isFile());
    EXPECT_TRUE(QFileInfo(notes).isFile());
    EXPECT_TRUE(QFileInfo(dir.filePath(QString::fromUtf8("geo.usdc"))).isFile());
}

TEST_F(USDComponentOutputTest, RepublishReloadsOpenLayers)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    ASSERT_TRUE(bool(material));
    NodePtr node = output(material, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");
    setString(node, kUSDComponentOutputParamAssetVersion, "1");
    ASSERT_EQ(eStatusOK, write(node));

    const std::string topPath = QDir(folder).filePath(QString::fromUtf8("chair.usd")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(topPath);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfLayerRefPtr open = PXR_NS::SdfLayer::Find(topPath);
    ASSERT_TRUE(bool(open));
    std::string version;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"))).GetAssetVersion(&version));
    EXPECT_EQ("1", version);

    setString(node, kUSDComponentOutputParamAssetVersion, "2");
    ASSERT_EQ(eStatusOK, write(node));
    const PXR_NS::SdfLayerRefPtr again = PXR_NS::SdfLayer::Find(topPath);
    ASSERT_TRUE(bool(again));
    EXPECT_EQ(get_pointer(open), get_pointer(again));
    version.clear();
    EXPECT_TRUE(PXR_NS::UsdModelAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"))).GetAssetVersion(&version));
    EXPECT_EQ("2", version);
    PXR_NS::SdfAssetPath identifier;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"))).GetAssetIdentifier(&identifier));
    EXPECT_EQ("./chair.usd", identifier.GetAssetPath());
}

TEST_F(USDComponentOutputTest, LocationReadBySceneIsError)
{
    NodePtr material = chairComponent(reading("render.usda", kChairWithMaterial));
    NodePtr reference = make(PLUGINID_NATRON_USDREFERENCE);
    ASSERT_TRUE(material && reference);
    NodePtr node = output(reference, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");
    ASSERT_TRUE(QDir().mkpath(folder));
    const QString topPath = QDir(folder).filePath(QString::fromUtf8("chair.usd"));
    writeText(topPath, "#usda 1.0\n(\n    defaultPrim = \"chair\"\n)\ndef Xform \"chair\"\n{\n}\n");
    const QByteArray before = readText(topPath);

    // An extra edit referencing the component's own top file, as a scene building on an earlier
    // version of it would.
    ASSERT_TRUE(reference->connectInput(material, 0));
    setString(reference, kSceneParamPrimPath, "/ASSET/geo/earlier");
    KnobFile* file = getKnob<KnobFile>(reference, kUSDReferenceParamFile);
    ASSERT_TRUE(file != NULL);
    file->setValue(topPath.toStdString());

    EXPECT_EQ(eStatusFailed, write(node));
    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("chair.usd"))) << text.toStdString();
    EXPECT_EQ(before, readText(topPath));
    for (const char* name : { "payload.usdc", "geo.usdc", "mtl.usdc", "extra.usdc" }) {
        EXPECT_FALSE(QFileInfo::exists(QDir(folder).filePath(QString::fromUtf8(name)))) << name;
    }
}

TEST_F(USDComponentOutputTest, VariantLayersSelectEachVariant)
{
    NodePtr chairA = geometry("a.usda", kChairA, "chairA");
    NodePtr chairB = geometry("b.usda", kChairB, "chairB");
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(chairA && chairB && variants);
    ASSERT_TRUE(variants->connectInput(chairA, 0));
    ASSERT_TRUE(variants->connectInput(chairB, 1));
    setString(variants, kUSDComponentGeometryVariantsParamPrefix, "v_");
    NodePtr node = output(variants, "chair");
    ASSERT_TRUE(bool(node));
    const QString folder = locate(node, "assets/chair", "chair.usd");
    setBool(node, kUSDComponentOutputParamVariantLayers, true);
    int writeType = 0;
    ASSERT_EQ(eStatusOK, write(node)) << message(node, &writeType).toStdString();

    const struct {
        const char* variant;
        const char* shown;
        const char* hidden;
    } cases[] = {
        { "v_chairA", "/chair/geo/a/cushionA", "/chair/geo/b" },
        { "v_chairB", "/chair/geo/b/cushionB", "/chair/geo/a" },
    };
    for (const auto& c : cases) {
        const QString path = QDir(folder).filePath(QString::fromUtf8("variants/chair_") + QString::fromUtf8(c.variant) + QString::fromUtf8(".usd"));
        ASSERT_TRUE(QFileInfo(path).isFile()) << path.toStdString();
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::OpenAsAnonymous(path.toStdString());
        ASSERT_TRUE(bool(layer));
        EXPECT_EQ("chair", layer->GetDefaultPrim().GetString());
        const std::vector<std::string> sublayers = layer->GetSubLayerPaths();
        ASSERT_EQ((std::size_t)1, sublayers.size());
        EXPECT_EQ("../chair.usd", sublayers.front());

        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
        ASSERT_TRUE(bool(prim));
        EXPECT_EQ(c.variant, prim.GetVariantSets().GetVariantSet("geo").GetVariantSelection());
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(c.shown)).IsValid()) << c.variant;
        EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(c.hidden)).IsValid()) << c.variant;
    }
}

// A scene that arrives after the node exists fills the default variant menus, which pick their
// first entries: the node is evaluated with no further edit.
TEST_F(USDComponentOutputTest, MenuPickedDefaultVariantReevaluatesTheNode)
{
    NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTOUTPUT);
    ASSERT_TRUE(bool(node));
    NodePtr chairA = geometry("a.usda", kChairA, "chairA");
    NodePtr chairB = geometry("b.usda", kChairB, "chairB");
    NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
    ASSERT_TRUE(chairA && chairB && variants);
    ASSERT_TRUE(variants->connectInput(chairA, 0));
    ASSERT_TRUE(variants->connectInput(chairB, 1));
    setString(variants, kUSDComponentGeometryVariantsParamPrefix, "v_");
    ASSERT_TRUE(node->connectInput(variants, kUSDComponentOutputInputScene));

    USDComponentOutput* effect = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const std::shared_ptr<SceneMenuJob> job = effect->refreshVariantMenus();
    job->wait();
    int evaluations = 0;
    const QMetaObject::Connection counter = QObject::connect(getApp().get(), &AppInstance::nodeEvaluated, [&evaluations]() {
        ++evaluations;
    });
    const bool applied = effect->applyVariantMenus(job);
    QObject::disconnect(counter);
    ASSERT_TRUE(applied);

    KnobChoice* geometryMenu = getKnob<KnobChoice>(node, kUSDComponentOutputParamDefaultGeometryVariant);
    ASSERT_TRUE(geometryMenu != NULL);
    EXPECT_EQ("v_chairA", geometryMenu->getActiveEntry().id);
    EXPECT_GT(evaluations, 0) << "the menus' picks evaluated nothing";
}

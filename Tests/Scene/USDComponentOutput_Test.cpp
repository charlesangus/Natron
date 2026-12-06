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
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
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

    NodePtr output(const NodePtr& scene,
                   const char* rootPrim)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTOUTPUT);

        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(scene, kUSDComponentOutputInputScene));
        setString(node, kUSDComponentOutputParamRootPrim, rootPrim);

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
    EXPECT_EQ("/chair/geo/mats/Cloth", boundMaterial(stage, "/chair/geo/chair/seat"));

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
    EXPECT_EQ("/set/chair_01/geo/mats/Cloth", boundMaterial(stage, "/set/chair_01/geo/chair/seat"));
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

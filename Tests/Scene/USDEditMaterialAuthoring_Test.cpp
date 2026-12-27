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
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kBlenderScene = NATRON_TESTS_FIXTURES_DIR "/material-edit/blender-shape.usda";
const char* const kMaterial = "/Looks/Body";
const char* const kMix = "/Looks/Body/NodeGraphs/Mix";
const char* const kHeight = "/Looks/Body/NodeGraphs/Height";
const char* const kGlossy = "/Looks/Body/NodeGraphs/Glossy";

// A scene referencing the fixture's material at the same path; extra goes inside the material.
std::string
sceneText(const std::string& extra)
{
    return std::string("#usda 1.0\n"
                       "def Scope \"Looks\"\n"
                       "{\n"
                       "    def Material \"Body\" (\n"
                       "        references = @")
        + kBlenderScene + "@</Looks/Body>\n"
                          "    )\n"
                          "    {\n"
        + extra + "    }\n"
                  "}\n";
}

PXR_NS::SdfLayerRefPtr
getTopLayer(const ScenePayload& payload)
{
    return payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
}

std::string
layerText(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::string text;
    if (layer) {
        (void)layer->ExportToString(&text);
    }

    return text;
}

// The attribute specs layer holds.
std::vector<PXR_NS::SdfPath>
attributeSpecs(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfPath> ret;
    if (!layer) {
        return ret;
    }
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&layer, &ret](const PXR_NS::SdfPath& path) {
        if (path.IsPropertyPath() && layer->GetAttributeAtPath(path)) {
            ret.push_back(path);
        }
    });

    return ret;
}

class USDEditMaterialAuthoringTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        _edit.reset();
        _reader.reset();
        _loaded = MaterialNetworkLoader::LoadResult();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    QString writeScene(const char* fileName,
                       const std::string& extra)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(fileName));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(sceneText(extra).c_str());
        file.close();

        return path;
    }

    void setReaderFile(const QString& path)
    {
        KnobFile* knob = dynamic_cast<KnobFile*>(_reader->getKnobByName(kUSDReadParamFile).get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(path.toStdString());
    }

    // A USDEditMaterial reading the scene, its network loaded from the same scene.
    void loadEdit()
    {
        const QString scene = writeScene("scene.usda", std::string());
        _reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        ASSERT_TRUE(_reader != nullptr);
        setReaderFile(scene);
        _edit = createShaderNode(getApp(), PLUGINID_NATRON_USDEDITMATERIAL, getApp()->getProject());
        ASSERT_TRUE(_edit != nullptr);
        ASSERT_TRUE(_edit->connectInput(_reader, 0));
        const KnobStringPtr path = std::dynamic_pointer_cast<KnobString>(_edit->getKnobByName(kUSDEditMaterialParamMaterialPath));
        ASSERT_TRUE(path != nullptr);
        path->setValue(kMaterial);

        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(scene.toStdString(), PXR_NS::UsdStage::LoadAll);
        ASSERT_TRUE((bool)stage);
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, kMaterial);
        ASSERT_TRUE(description.read);
        _loaded = MaterialNetworkLoader::loadMaterialNetwork(description, _edit);
        ASSERT_TRUE(_loaded.loaded);
    }

    KnobDoubleBasePtr shaderKnob(const char* prim,
                                 const char* attribute) const
    {
        const std::map<std::string, NodePtr>::const_iterator found = _loaded.nodes.find(prim);
        const NodePtr node = (found == _loaded.nodes.end()) ? NodePtr() : found->second;
        const NetworkNode* network = node ? dynamic_cast<const NetworkNode*>(node->getEffectInstance().get()) : nullptr;

        return network ? std::dynamic_pointer_cast<KnobDoubleBase>(network->getAttributeKnob(attribute)) : KnobDoubleBasePtr();
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;

        EXPECT_TRUE(ok) << error;

        return ok;
    }

    // The value of input of prim at time on the stage payload composes.
    static float composedFloat(const ScenePayload& payload,
                               const char* prim,
                               const char* input,
                               PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
    {
        std::string error;
        const SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSetPtr(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        EXPECT_TRUE((bool)stage) << error;
        const PXR_NS::UsdPrim usdPrim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(prim)) : PXR_NS::UsdPrim();
        const PXR_NS::UsdAttribute attribute = usdPrim ? usdPrim.GetAttribute(PXR_NS::TfToken(std::string("inputs:") + input)) : PXR_NS::UsdAttribute();
        float value = -1.f;
        EXPECT_TRUE(attribute && attribute.Get(&value, time)) << prim << "." << input;

        return value;
    }

    QTemporaryDir _dir;
    NodePtr _reader;
    NodePtr _edit;
    MaterialNetworkLoader::LoadResult _loaded;
};

TEST_F(USDEditMaterialAuthoringTest, AFreshLoadAuthorsAnEmptyLayer)
{
    loadEdit();
    ScenePayload read;
    ScenePayload edited;
    ASSERT_TRUE(evaluate(_reader, &read));
    ASSERT_TRUE(evaluate(_edit, &edited));
    EXPECT_EQ(read.getNumLayers() + 1, edited.getNumLayers());
    const PXR_NS::SdfLayerRefPtr layer = getTopLayer(edited);
    ASSERT_TRUE((bool)layer);
    EXPECT_TRUE(layer->GetPseudoRoot()->GetNameChildren().empty()) << layerText(layer);
}

TEST_F(USDEditMaterialAuthoringTest, OneEditedValueAuthorsOneAttribute)
{
    loadEdit();
    const KnobDoubleBasePtr mix = shaderKnob(kMix, "mix");
    ASSERT_TRUE(mix != nullptr);
    (void)mix->setValue(0.6);

    ScenePayload edited;
    ASSERT_TRUE(evaluate(_edit, &edited));
    const std::vector<PXR_NS::SdfPath> specs = attributeSpecs(getTopLayer(edited));
    ASSERT_EQ(1u, specs.size()) << layerText(getTopLayer(edited));
    EXPECT_EQ(std::string(kMix) + ".inputs:mix", specs.front().GetString());
    EXPECT_NEAR(0.6, composedFloat(edited, kMix, "mix"), 1e-6);
}

TEST_F(USDEditMaterialAuthoringTest, ADefaultUnlikeTheLoadedValueIsAuthored)
{
    loadEdit();
    const KnobDoubleBasePtr mix = shaderKnob(kMix, "mix");
    ASSERT_TRUE(mix != nullptr);
    const double fallback = mix->getDefaultValue(0);
    ASSERT_GT(std::fabs(fallback - 0.3), 1e-3);
    (void)mix->setValue(fallback);
    EXPECT_FALSE(mix->differsFromDefault());

    ScenePayload edited;
    ASSERT_TRUE(evaluate(_edit, &edited));
    const std::vector<PXR_NS::SdfPath> specs = attributeSpecs(getTopLayer(edited));
    ASSERT_EQ(1u, specs.size()) << layerText(getTopLayer(edited));
    EXPECT_NEAR(fallback, composedFloat(edited, kMix, "mix"), 1e-6);
}

TEST_F(USDEditMaterialAuthoringTest, SettingAValueBackEmptiesTheLayer)
{
    loadEdit();
    const KnobDoubleBasePtr mix = shaderKnob(kMix, "mix");
    ASSERT_TRUE(mix != nullptr);
    const double loaded = mix->getValue();
    (void)mix->setValue(0.6);
    ScenePayload edited;
    ASSERT_TRUE(evaluate(_edit, &edited));
    ASSERT_EQ(1u, attributeSpecs(getTopLayer(edited)).size());

    (void)mix->setValue(loaded);
    ScenePayload restored;
    ASSERT_TRUE(evaluate(_edit, &restored));
    const PXR_NS::SdfLayerRefPtr layer = getTopLayer(restored);
    ASSERT_TRUE((bool)layer);
    EXPECT_TRUE(layer->GetPseudoRoot()->GetNameChildren().empty()) << layerText(layer);
}

TEST_F(USDEditMaterialAuthoringTest, AnUpstreamChangeToAnotherInputComposesWithTheEdit)
{
    loadEdit();
    const KnobDoubleBasePtr mix = shaderKnob(kMix, "mix");
    ASSERT_TRUE(mix != nullptr);
    (void)mix->setValue(0.6);
    ScenePayload edited;
    ASSERT_TRUE(evaluate(_edit, &edited));

    setReaderFile(writeScene("changed.usda",
                             "        over \"NodeGraphs\"\n"
                             "        {\n"
                             "            over \"Height\"\n"
                             "            {\n"
                             "                float inputs:in = 0.9\n"
                             "            }\n"
                             "        }\n"));
    ScenePayload changed;
    ASSERT_TRUE(evaluate(_edit, &changed));
    EXPECT_EQ(1u, attributeSpecs(getTopLayer(changed)).size()) << layerText(getTopLayer(changed));
    EXPECT_NEAR(0.6, composedFloat(changed, kMix, "mix"), 1e-6);
    EXPECT_NEAR(0.9, composedFloat(changed, kHeight, "in"), 1e-6);
}

TEST_F(USDEditMaterialAuthoringTest, AnimatedEditsAuthorTimeSamples)
{
    loadEdit();
    double first = 0.;
    double last = 0.;
    getApp()->getProject()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 10.);

    const KnobDoubleBasePtr weight = shaderKnob(kGlossy, "weight");
    const KnobDoubleBasePtr mix = shaderKnob(kMix, "mix");
    ASSERT_TRUE(weight != nullptr);
    ASSERT_TRUE(mix != nullptr);
    weight->setValueAtTime(5., 0.5, ViewSpec::all(), 0);
    mix->setValueAtTime(1., 0.1, ViewSpec::all(), 0);
    mix->setValueAtTime(10., 0.9, ViewSpec::all(), 0);

    ScenePayload edited;
    ASSERT_TRUE(evaluate(_edit, &edited));
    const PXR_NS::SdfLayerRefPtr layer = getTopLayer(edited);
    ASSERT_TRUE((bool)layer);
    EXPECT_EQ(2u, attributeSpecs(layer).size()) << layerText(layer);
    for (const char* property : { "/Looks/Body/NodeGraphs/Glossy.inputs:weight", "/Looks/Body/NodeGraphs/Mix.inputs:mix" }) {
        const PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(PXR_NS::SdfPath(property));
        ASSERT_TRUE((bool)spec) << property;
        EXPECT_GE(layer->GetNumTimeSamplesForPath(spec->GetPath()), 10u) << property;
        EXPECT_FALSE(spec->HasDefaultValue()) << property;
    }
    EXPECT_NEAR(0.25, composedFloat(edited, kGlossy, "weight", PXR_NS::UsdTimeCode(1.)), 1e-6);
    EXPECT_NEAR(0.5, composedFloat(edited, kGlossy, "weight", PXR_NS::UsdTimeCode(5.)), 1e-6);
    EXPECT_NEAR(0.75, composedFloat(edited, kGlossy, "weight", PXR_NS::UsdTimeCode(10.)), 1e-6);
    EXPECT_NEAR(0.1, composedFloat(edited, kMix, "mix", PXR_NS::UsdTimeCode(1.)), 1e-6);
    EXPECT_NEAR(0.9, composedFloat(edited, kMix, "mix", PXR_NS::UsdTimeCode(10.)), 1e-6);

    std::static_pointer_cast<KnobI>(weight)->deleteValueAtTime(eCurveChangeReasonInternal, 5., ViewSpec::all(), 0, false);
    mix->removeAnimation(ViewSpec::all(), 0);
    (void)mix->setValue(0.3);
    ScenePayload restored;
    ASSERT_TRUE(evaluate(_edit, &restored));
    EXPECT_TRUE(attributeSpecs(getTopLayer(restored)).empty()) << layerText(getTopLayer(restored));
}

} // anonymous namespace

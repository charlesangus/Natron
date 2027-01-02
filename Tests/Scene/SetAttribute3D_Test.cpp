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

#include <pxr/usd/usd/payloads.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/sphere.h>

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDSetAttributeLookup.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";

PXR_NS::SdfLayerRefPtr
getTopLayer(const ScenePayload& payload)
{
    return payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}
} // anonymous namespace

class SetAttribute3DTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    // A USDSetAttribute over the fixture setting name, of type, on the prims pattern matches.
    NodePtr createSetAttribute(const std::string& pattern,
                               const std::string& name,
                               const std::string& type,
                               bool primvar)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
        EXPECT_TRUE(bool(node));
        if (!reader || !node) {
            return NodePtr();
        }
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(std::string(kFixture));
        EXPECT_TRUE(node->connectInput(reader, 0));
        getKnob<KnobString>(node, kUSDSetAttributeParamPrimPattern)->setValue(pattern);
        getKnob<KnobString>(node, kUSDSetAttributeParamAttributeName)->setValue(name);
        getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType)->setValueFromID(type, 0);
        getKnob<KnobBool>(node, kUSDSetAttributeParamPrimvar)->setValue(primvar);

        return node;
    }

    // A USDSetAttribute in mode over the stage saved at layerPath.
    NodePtr createTweak(const QString& layerPath,
                        const std::string& pattern,
                        const std::string& name,
                        const std::string& type,
                        USDSetAttribute::ModeEnum mode,
                        bool primvar = false)
    {
        NodePtr node = createSetAttribute(pattern, name, type, primvar);
        NodePtr reader = node ? node->getInput(0) : NodePtr();
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return NodePtr();
        }
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(layerPath.toStdString());
        getKnob<KnobChoice>(node, kUSDSetAttributeParamMode)->setValue((int)mode);

        return node;
    }

    // Saves at path /World/Small, a sphere of radius 1 with a custom userProperties:gain of 2, and
    // /World/Large, a sphere of radius 3 without one.
    static bool writeSpheres(const QString& path)
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(path.toStdString());
        PXR_NS::UsdStageRefPtr stage = layer ? PXR_NS::UsdStage::Open(layer) : PXR_NS::UsdStageRefPtr();
        if (!stage) {
            return false;
        }
        PXR_NS::UsdGeomSphere smallSphere = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Small"));
        PXR_NS::UsdGeomSphere largeSphere = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Large"));

        return smallSphere.CreateRadiusAttr().Set(1.) && largeSphere.CreateRadiusAttr().Set(3.)
            && smallSphere.GetPrim().CreateAttribute(PXR_NS::TfToken("userProperties:gain"), PXR_NS::SdfValueTypeNames->Float, true).Set(2.f)
            && layer->Save();
    }

    // Saves at path /World/Small with a four-element vertex float[] primvar "weights" of 1, 2, 3
    // and 4, indexed by weights:indices, and a displayColor of two colours; /World/Large has
    // neither weights nor an authored displayColor.
    static bool writePrimvars(const QString& path)
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(path.toStdString());
        PXR_NS::UsdStageRefPtr stage = layer ? PXR_NS::UsdStage::Open(layer) : PXR_NS::UsdStageRefPtr();
        if (!stage) {
            return false;
        }
        PXR_NS::UsdPrim small = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Small")).GetPrim();
        PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Large"));
        PXR_NS::UsdGeomPrimvarsAPI api(small);
        PXR_NS::UsdGeomPrimvar weights = api.CreatePrimvar(PXR_NS::TfToken("weights"), PXR_NS::SdfValueTypeNames->FloatArray, PXR_NS::UsdGeomTokens->vertex);
        PXR_NS::VtFloatArray weightValues;
        for (int i = 1; i <= 4; ++i) {
            weightValues.push_back((float)i);
        }
        PXR_NS::VtIntArray indices;
        for (int i = 0; i < 4; ++i) {
            indices.push_back(3 - i);
        }
        PXR_NS::VtVec3fArray colors;
        colors.push_back(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f));
        colors.push_back(PXR_NS::GfVec3f(1.f, 0.5f, 0.f));

        return weights.Set(weightValues) && weights.SetIndices(indices)
            && api.CreatePrimvar(PXR_NS::TfToken("displayColor"), PXR_NS::SdfValueTypeNames->Color3fArray, PXR_NS::UsdGeomTokens->uniform).Set(colors)
            && layer->Save();
    }

    static double getRadius(const PXR_NS::UsdStageRefPtr& stage,
                            const char* path)
    {
        double radius = -1.;

        (void)PXR_NS::UsdGeomSphere(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetRadiusAttr().Get(&radius);

        return radius;
    }

    static std::string getMessage(const NodePtr& node)
    {
        QString message;
        int type = 0;

        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    static std::string getBuiltType(const NodePtr& node)
    {
        USDSetAttribute* effect = dynamic_cast<USDSetAttribute*>(node->getEffectInstance().get());

        return effect ? effect->getBuiltType() : std::string("<not a USDSetAttribute>");
    }
};

TEST_F(SetAttribute3DTest, TheValueKnobFollowsTheType)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(std::string("float"), getBuiltType(node));
    KnobDoublePtr scalar = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(scalar));
    EXPECT_EQ(1, scalar->getDimension());
    EXPECT_EQ(std::string("Value"), scalar->getLabel());

    KnobChoicePtr type = getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType);
    ASSERT_TRUE(bool(type));
    type->setValueFromID("color3f", 0);
    EXPECT_EQ(std::string("color3f"), getBuiltType(node));
    KnobColorPtr color = getKnob<KnobColor>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(color));
    EXPECT_EQ(3, color->getDimension());

    type->setValueFromID("token", 0);
    EXPECT_TRUE(bool(getKnob<KnobString>(node, kUSDSetAttributeParamValue)));
    type->setValueFromID("asset", 0);
    EXPECT_TRUE(bool(getKnob<KnobFile>(node, kUSDSetAttributeParamValue)));
    type->setValueFromID("int", 0);
    EXPECT_TRUE(bool(getKnob<KnobInt>(node, kUSDSetAttributeParamValue)));
}

TEST_F(SetAttribute3DTest, ASchemaArrayPrimvarLikeDisplayColorIsAConstantOneElementArray)
{
    NodePtr node = createSetAttribute("/World/Box", "displayColor", "color3f", true);
    ASSERT_TRUE(bool(node));
    KnobColorPtr color = getKnob<KnobColor>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(color));
    color->setValue(0.25, ViewSpec::all(), 0);
    color->setValue(0.5, ViewSpec::all(), 1);
    color->setValue(0.75, ViewSpec::all(), 2);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"))).GetPrimvar(PXR_NS::TfToken("displayColor"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, primvar.GetInterpolation());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Color3fArray, primvar.GetTypeName());
    PXR_NS::VtVec3fArray values;
    ASSERT_TRUE(primvar.Get(&values));
    ASSERT_EQ(1u, values.size());
    EXPECT_FLOAT_EQ(0.25f, values[0][0]);
    EXPECT_FLOAT_EQ(0.5f, values[0][1]);
    EXPECT_FLOAT_EQ(0.75f, values[0][2]);

    // Only the primvar is authored.
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier());
    EXPECT_EQ(1u, spec->GetProperties().size());
}

TEST_F(SetAttribute3DTest, ANewPrimvarIsAConstantScalar)
{
    NodePtr node = createSetAttribute("/World/Box", "moonray:visible_in_camera", "bool", true);
    ASSERT_TRUE(bool(node));
    getKnob<KnobBool>(node, kUSDSetAttributeParamValue)->setValue(false);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"))).GetPrimvar(PXR_NS::TfToken("moonray:visible_in_camera"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, primvar.GetInterpolation());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Bool, primvar.GetTypeName());
    bool visible = true;
    ASSERT_TRUE(primvar.Get(&visible));
    EXPECT_FALSE(visible);
}

TEST_F(SetAttribute3DTest, AnExistingPrimvarKeepsItsArrayness)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/primvars.usda");
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(layerPath.toStdString());
    ASSERT_TRUE(bool(layer));
    PXR_NS::UsdStageRefPtr source = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(source));
    PXR_NS::UsdPrim box = PXR_NS::UsdGeomCube::Define(source, PXR_NS::SdfPath("/World/Box")).GetPrim();
    PXR_NS::UsdGeomPrimvarsAPI api(box);
    ASSERT_TRUE(api.CreatePrimvar(PXR_NS::TfToken("gain"), PXR_NS::SdfValueTypeNames->Float, PXR_NS::UsdGeomTokens->constant).Set(1.f));
    ASSERT_TRUE(api.CreatePrimvar(PXR_NS::TfToken("amounts"), PXR_NS::SdfValueTypeNames->FloatArray, PXR_NS::UsdGeomTokens->constant).Set(PXR_NS::VtFloatArray(1, 1.f)));
    ASSERT_TRUE(layer->Save());

    const char* const names[] = { "gain", "amounts" };
    for (const char* const primvarName : names) {
        NodePtr node = createSetAttribute("/World/Box", primvarName, "float", true);
        ASSERT_TRUE(bool(node));
        NodePtr reader = node->getInput(0);
        ASSERT_TRUE(bool(reader));
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(layerPath.toStdString());
        getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(2.);

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"))).GetPrimvar(PXR_NS::TfToken(primvarName));
        ASSERT_TRUE(bool(primvar));
        if (std::string(primvarName) == "gain") {
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, primvar.GetTypeName());
            float scalar = 0.f;
            ASSERT_TRUE(primvar.Get(&scalar));
            EXPECT_FLOAT_EQ(2.f, scalar);
        } else {
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->FloatArray, primvar.GetTypeName());
            PXR_NS::VtFloatArray values;
            ASSERT_TRUE(primvar.Get(&values));
            ASSERT_EQ(1u, values.size());
            EXPECT_FLOAT_EQ(2.f, values[0]);
        }
    }
}

TEST_F(SetAttribute3DTest, ASchemaAttributeKeepsItsType)
{
    // Cube's size is a double.
    NodePtr node = createSetAttribute("/World/Box", "size", "float", false);
    ASSERT_TRUE(bool(node));
    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());

    getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType)->setValueFromID("double", 0);
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(4.);
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage());
    PXR_NS::SdfAttributeSpecHandle spec = getTopLayer(payload)->GetAttributeAtPath(PXR_NS::SdfPath("/World/Box.size"));
    ASSERT_TRUE(bool(spec));
    EXPECT_FALSE(spec->IsCustom());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    double size = 0.;
    ASSERT_TRUE(PXR_NS::UsdGeomCube(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"))).GetSizeAttr().Get(&size));
    EXPECT_DOUBLE_EQ(4., size);
}

TEST_F(SetAttribute3DTest, AnAnimatedValueIsTimeSampled)
{
    NodePtr node = createSetAttribute("/World/Ball", "userProperties:weight", "float", false);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    value->setValueAtTime(1., 1., ViewSpec::all(), 0);
    value->setValueAtTime(11., 3., ViewSpec::all(), 0);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute attribute = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Ball.userProperties:weight"));
    ASSERT_TRUE(bool(attribute));
    EXPECT_TRUE(attribute.IsCustom());
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), attribute.GetNumTimeSamples());
    float weight = 0.f;
    ASSERT_TRUE(attribute.Get(&weight, PXR_NS::UsdTimeCode(11.)));
    EXPECT_FLOAT_EQ(3.f, weight);
}

TEST_F(SetAttribute3DTest, ACustomAttributeRoundTripsThroughUSDWrite)
{
    NodePtr node = createSetAttribute("/World/Box", "userProperties:weight", "float", false);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(2.5);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QString::fromUtf8("/set-attribute.usda")).toStdString();
    NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
    ASSERT_TRUE(bool(writer));
    ASSERT_TRUE(writer->connectInput(node, 0));
    KnobOutputFilePtr file = getKnob<KnobOutputFile>(writer, kUSDWriteParamFile);
    KnobChoicePtr exportMode = getKnob<KnobChoice>(writer, kUSDWriteParamExportMode);
    KnobChoicePtr frameRange = getKnob<KnobChoice>(writer, kUSDWriteParamFrameRange);
    KnobIntPtr firstFrame = getKnob<KnobInt>(writer, kUSDWriteParamFirstFrame);
    KnobIntPtr lastFrame = getKnob<KnobInt>(writer, kUSDWriteParamLastFrame);
    ASSERT_TRUE(file && exportMode && frameRange && firstFrame && lastFrame);
    file->setValue(path);
    exportMode->setValue((int)USDWrite::eExportModeFlattened);
    frameRange->setValue((int)USDWrite::eFrameRangeManual);
    firstFrame->setValue(1);
    lastFrame->setValue(1);
    USDWrite* write = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
    ASSERT_TRUE(write != nullptr);
    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(write, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(),
                                            std::numeric_limits<int>::min(), false));
    getApp()->startWritersRendering(eRenderModeBlocking, works);
    ASSERT_EQ((U64)1, write->getWriteCount());

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute attribute = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Box.userProperties:weight"));
    ASSERT_TRUE(bool(attribute));
    EXPECT_TRUE(attribute.IsCustom());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, attribute.GetTypeName());
    float weight = 0.f;
    ASSERT_TRUE(attribute.Get(&weight));
    EXPECT_FLOAT_EQ(2.5f, weight);
}

TEST_F(SetAttribute3DTest, TheTypeAndValueSurviveSaveAndLoad)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType)->setValueFromID("double3", 0);
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    ASSERT_EQ(3, value->getDimension());
    value->setValue(7., ViewSpec::all(), 2);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("set-attribute.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    node.reset();
    value.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(std::string("double3"), getBuiltType(loaded));
    KnobDoublePtr loadedValue = getKnob<KnobDouble>(loaded, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(loadedValue));
    ASSERT_EQ(3, loadedValue->getDimension());
    EXPECT_DOUBLE_EQ(7., loadedValue->getValue(2));
}

TEST_F(SetAttribute3DTest, AddAndMultiplyCombineEachPrimsOwnValue)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "radius", "double", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(1.);

    ScenePayload added;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &added));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(added);
    ASSERT_TRUE(bool(stage));
    EXPECT_DOUBLE_EQ(2., getRadius(stage, "/World/Small"));
    EXPECT_DOUBLE_EQ(4., getRadius(stage, "/World/Large"));

    getKnob<KnobChoice>(node, kUSDSetAttributeParamMode)->setValue((int)USDSetAttribute::eModeMultiply);
    value->setValue(2.);
    ScenePayload multiplied;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &multiplied));
    stage = SceneOps::compose(multiplied);
    ASSERT_TRUE(bool(stage));
    EXPECT_DOUBLE_EQ(2., getRadius(stage, "/World/Small"));
    EXPECT_DOUBLE_EQ(6., getRadius(stage, "/World/Large"));
}

TEST_F(SetAttribute3DTest, AddOnAMissingAttributeFollowsIgnoreMissing)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "userProperties:gain", "float", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(1.);

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("/World/Large")) << message;
    EXPECT_NE(std::string::npos, message.find("userProperties:gain")) << message;

    getKnob<KnobBool>(node, kUSDSetAttributeParamIgnoreMissing)->setValue(true);
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute gain = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:gain"));
    ASSERT_TRUE(bool(gain));
    float tweaked = 0.f;
    ASSERT_TRUE(gain.Get(&tweaked));
    EXPECT_FLOAT_EQ(3.f, tweaked);
    EXPECT_FALSE(bool(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Large.userProperties:gain"))));
}

TEST_F(SetAttribute3DTest, RemoveBlocksTheAttribute)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Large", "radius", "double", USDSetAttribute::eModeRemove);
    ASSERT_TRUE(bool(node));
    KnobIPtr value = node->getKnobByName(kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    EXPECT_TRUE(value->getIsSecret());

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute radius = PXR_NS::UsdGeomSphere(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Large"))).GetRadiusAttr();
    ASSERT_TRUE(bool(radius));
    EXPECT_FALSE(radius.HasAuthoredValue());
    EXPECT_TRUE(radius.HasValue());
    // USD resolves a Get at the default time code from the strongest default opinion, the block
    // itself, so only a Get at a frame, as renders and expressions do, falls back to the schema.
    double fallback = -1.;
    EXPECT_TRUE(radius.Get(&fallback, PXR_NS::UsdTimeCode(1.)));
    EXPECT_DOUBLE_EQ(1., fallback);
}

TEST_F(SetAttribute3DTest, RemoveOnAMissingAttributeFollowsIgnoreMissing)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "userProperties:gain", "float", USDSetAttribute::eModeRemove);
    ASSERT_TRUE(bool(node));

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("/World/Large")) << getMessage(node);

    getKnob<KnobBool>(node, kUSDSetAttributeParamIgnoreMissing)->setValue(true);
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute gain = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:gain"));
    ASSERT_TRUE(bool(gain));
    EXPECT_FALSE(gain.HasAuthoredValue());
    float blocked = 0.f;
    EXPECT_FALSE(gain.Get(&blocked));
    EXPECT_FALSE(bool(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Large.userProperties:gain"))));
}

TEST_F(SetAttribute3DTest, ATimeSampledValueIsTweakedAtEachSample)
{
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/animated.usda");
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(layerPath.toStdString());
        ASSERT_TRUE(bool(layer));
        PXR_NS::UsdStageRefPtr source = PXR_NS::UsdStage::Open(layer);
        ASSERT_TRUE(bool(source));
        const PXR_NS::UsdAttribute radius = PXR_NS::UsdGeomSphere::Define(source, PXR_NS::SdfPath("/World/Ball")).CreateRadiusAttr();
        ASSERT_TRUE(radius.Set(1., PXR_NS::UsdTimeCode(1.)));
        ASSERT_TRUE(radius.Set(11., PXR_NS::UsdTimeCode(11.)));
        ASSERT_TRUE(layer->Save());
    }
    NodePtr node = createTweak(layerPath, "/World/Ball", "radius", "double", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(1.);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/Ball.radius")).size());
    const PXR_NS::UsdAttribute radius = PXR_NS::UsdGeomSphere(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Ball"))).GetRadiusAttr();
    double tweaked = 0.;
    ASSERT_TRUE(radius.Get(&tweaked, PXR_NS::UsdTimeCode(1.)));
    EXPECT_DOUBLE_EQ(2., tweaked);
    ASSERT_TRUE(radius.Get(&tweaked, PXR_NS::UsdTimeCode(6.)));
    EXPECT_DOUBLE_EQ(7., tweaked);
    ASSERT_TRUE(radius.Get(&tweaked, PXR_NS::UsdTimeCode(11.)));
    EXPECT_DOUBLE_EQ(12., tweaked);
}

TEST_F(SetAttribute3DTest, ReplaceCreatesAMissingAttributeUnlessIgnoreMissing)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "userProperties:gain", "float", USDSetAttribute::eModeReplace);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(5.);

    ScenePayload created;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &created));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(created);
    ASSERT_TRUE(bool(stage));
    float gain = 0.f;
    const PXR_NS::UsdAttribute largeGain = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Large.userProperties:gain"));
    ASSERT_TRUE(bool(largeGain));
    ASSERT_TRUE(largeGain.Get(&gain));
    EXPECT_FLOAT_EQ(5.f, gain);

    getKnob<KnobBool>(node, kUSDSetAttributeParamIgnoreMissing)->setValue(true);
    ScenePayload skipped;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &skipped));
    stage = SceneOps::compose(skipped);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(bool(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Large.userProperties:gain"))));
    EXPECT_FALSE(bool(getTopLayer(skipped)->GetPrimAtPath(PXR_NS::SdfPath("/World/Large"))));
    const PXR_NS::UsdAttribute smallGain = stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:gain"));
    ASSERT_TRUE(bool(smallGain));
    ASSERT_TRUE(smallGain.Get(&gain));
    EXPECT_FLOAT_EQ(5.f, gain);
}

TEST_F(SetAttribute3DTest, AddToAnArrayPrimvarKeepsItsLengthAndInterpolation)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/primvars.usda");
    ASSERT_TRUE(writePrimvars(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Small", "weights", "float", USDSetAttribute::eModeAdd, true);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(0.5);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Small"))).GetPrimvar(PXR_NS::TfToken("weights"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->FloatArray, primvar.GetTypeName());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->vertex, primvar.GetInterpolation());
    PXR_NS::VtFloatArray values;
    ASSERT_TRUE(primvar.Get(&values));
    ASSERT_EQ(4u, values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        EXPECT_FLOAT_EQ((float)(i + 1) + 0.5f, values[i]);
    }
    PXR_NS::VtIntArray indices;
    ASSERT_TRUE(primvar.GetIndices(&indices));
    EXPECT_EQ(4u, indices.size());
}

TEST_F(SetAttribute3DTest, MultiplyScalesEachElementOfDisplayColor)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/primvars.usda");
    ASSERT_TRUE(writePrimvars(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Small", "displayColor", "color3f", USDSetAttribute::eModeMultiply, true);
    ASSERT_TRUE(bool(node));
    KnobColorPtr value = getKnob<KnobColor>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(2., ViewSpec::all(), 0);
    value->setValue(2., ViewSpec::all(), 1);
    value->setValue(2., ViewSpec::all(), 2);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Small"))).GetPrimvar(PXR_NS::TfToken("displayColor"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->uniform, primvar.GetInterpolation());
    PXR_NS::VtVec3fArray colors;
    ASSERT_TRUE(primvar.Get(&colors));
    ASSERT_EQ(2u, colors.size());
    EXPECT_FLOAT_EQ(0.4f, colors[0][0]);
    EXPECT_FLOAT_EQ(0.8f, colors[0][1]);
    EXPECT_FLOAT_EQ(1.2f, colors[0][2]);
    EXPECT_FLOAT_EQ(2.f, colors[1][0]);
    EXPECT_FLOAT_EQ(1.f, colors[1][1]);
    EXPECT_FLOAT_EQ(0.f, colors[1][2]);
}

TEST_F(SetAttribute3DTest, RemoveBlocksAPrimvarAndLeavesItsIndices)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/primvars.usda");
    ASSERT_TRUE(writePrimvars(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Small", "weights", "float", USDSetAttribute::eModeRemove, true);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Small"));
    const PXR_NS::UsdAttribute values = prim.GetAttribute(PXR_NS::TfToken("primvars:weights"));
    ASSERT_TRUE(bool(values));
    EXPECT_FALSE(values.HasAuthoredValue());
    const PXR_NS::UsdAttribute indices = prim.GetAttribute(PXR_NS::TfToken("primvars:weights:indices"));
    ASSERT_TRUE(bool(indices));
    EXPECT_TRUE(indices.HasAuthoredValue());
}

TEST_F(SetAttribute3DTest, ATweakOfAMissingPrimvarFollowsIgnoreMissing)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/primvars.usda");
    ASSERT_TRUE(writePrimvars(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "weights", "float", USDSetAttribute::eModeAdd, true);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(1.);

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("/World/Large")) << getMessage(node);

    getKnob<KnobBool>(node, kUSDSetAttributeParamIgnoreMissing)->setValue(true);
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    PXR_NS::VtFloatArray values;
    ASSERT_TRUE(PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Small"))).GetPrimvar(PXR_NS::TfToken("weights")).Get(&values));
    ASSERT_EQ(4u, values.size());
    EXPECT_FLOAT_EQ(2.f, values[0]);
    EXPECT_FALSE(bool(PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Large"))).GetPrimvar(PXR_NS::TfToken("weights"))));
}

TEST_F(SetAttribute3DTest, ReplaceWithAMismatchedTypeWarnsAndAuthors)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Small", "userProperties:gain", "double", USDSetAttribute::eModeReplace);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(5.);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("float")) << getMessage(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    double gain = 0.;
    ASSERT_TRUE(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:gain")).Get(&gain));
    EXPECT_DOUBLE_EQ(5., gain);
}

TEST_F(SetAttribute3DTest, AddWithAMismatchedTypeNamesBothTypes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Small", "radius", "float", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("double")) << getMessage(node);
    EXPECT_NE(std::string::npos, getMessage(node).find("float")) << getMessage(node);
}

TEST_F(SetAttribute3DTest, AddOnAStringAttributeIsAnError)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/strings.usda");
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(layerPath.toStdString());
        PXR_NS::UsdStageRefPtr stage = layer ? PXR_NS::UsdStage::Open(layer) : PXR_NS::UsdStageRefPtr();
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdPrim prim = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Small")).GetPrim();
        ASSERT_TRUE(prim.CreateAttribute(PXR_NS::TfToken("userProperties:label"), PXR_NS::SdfValueTypeNames->String, true).Set(std::string("a")));
        ASSERT_TRUE(layer->Save());
    }
    NodePtr node = createTweak(layerPath, "/World/Small", "userProperties:label", "string", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(std::string("string"), getBuiltType(node));

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("is a string attribute, which cannot be added to")) << message;
    EXPECT_EQ(std::string::npos, message.find("std::")) << message;
}

TEST_F(SetAttribute3DTest, AddOfANegativeAmountToAUintClampsAtZeroWithAWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/counts.usda");
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(layerPath.toStdString());
        PXR_NS::UsdStageRefPtr stage = layer ? PXR_NS::UsdStage::Open(layer) : PXR_NS::UsdStageRefPtr();
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdPrim prim = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Small")).GetPrim();
        ASSERT_TRUE(prim.CreateAttribute(PXR_NS::TfToken("userProperties:count"), PXR_NS::SdfValueTypeNames->UInt, true).Set(2u));
        ASSERT_TRUE(layer->Save());
    }
    NodePtr node = createTweak(layerPath, "/World/Small", "userProperties:count", "uint", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    KnobIntPtr value = getKnob<KnobInt>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(-1);
    EXPECT_EQ(-1, value->getValue());

    ScenePayload subtracted;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &subtracted));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(subtracted);
    ASSERT_TRUE(bool(stage));
    unsigned int count = 99u;
    ASSERT_TRUE(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:count")).Get(&count));
    EXPECT_EQ(1u, count);

    value->setValue(-5);
    ScenePayload clamped;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &clamped));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("clamped")) << getMessage(node);
    stage = SceneOps::compose(clamped);
    ASSERT_TRUE(bool(stage));
    count = 99u;
    ASSERT_TRUE(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Small.userProperties:count")).Get(&count));
    EXPECT_EQ(0u, count);

    // Replace authors no negative uint.
    getKnob<KnobChoice>(node, kUSDSetAttributeParamMode)->setValue((int)USDSetAttribute::eModeReplace);
    EXPECT_EQ(0, value->getValue());
}

TEST_F(SetAttribute3DTest, EveryPrimThatCannotBeTweakedIsReported)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/*", "userProperties:absent", "float", USDSetAttribute::eModeMultiply);
    ASSERT_TRUE(bool(node));

    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));
    ASSERT_TRUE(node->hasPersistentMessage());
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("/World/Small")) << message;
    EXPECT_NE(std::string::npos, message.find("/World/Large")) << message;
}

TEST_F(SetAttribute3DTest, ATweakFollowsAChangeOfTheInputValueAlone)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr upstream = createTweak(layerPath, "/World/Large", "radius", "double", USDSetAttribute::eModeReplace);
    ASSERT_TRUE(bool(upstream));
    KnobDoublePtr upstreamValue = getKnob<KnobDouble>(upstream, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(upstreamValue));
    upstreamValue->setValue(5.);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(node->connectInput(upstream, 0));
    getKnob<KnobString>(node, kUSDSetAttributeParamPrimPattern)->setValue(std::string("/World/Large"));
    getKnob<KnobString>(node, kUSDSetAttributeParamAttributeName)->setValue(std::string("radius"));
    getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType)->setValueFromID("double", 0);
    getKnob<KnobChoice>(node, kUSDSetAttributeParamMode)->setValue((int)USDSetAttribute::eModeAdd);
    KnobDoublePtr value = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(1.);

    ScenePayload before;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &before));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(before);
    ASSERT_TRUE(bool(stage));
    EXPECT_DOUBLE_EQ(6., getRadius(stage, "/World/Large"));

    upstreamValue->setValue(7.);
    ScenePayload after;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &after));
    stage = SceneOps::compose(after);
    ASSERT_TRUE(bool(stage));
    EXPECT_DOUBLE_EQ(8., getRadius(stage, "/World/Large"));
}

TEST_F(SetAttribute3DTest, AMissingAttributeUnderAnUnloadedPayloadSaysSo)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string payloadPath = (tmp.path() + QLatin1String("/payload.usda")).toStdString();
    const QString rootPath = tmp.path() + QLatin1String("/root.usda");
    {
        const PXR_NS::UsdStageRefPtr payload = PXR_NS::UsdStage::CreateNew(payloadPath);
        ASSERT_TRUE(bool(payload));
        PXR_NS::UsdPrim box = payload->DefinePrim(PXR_NS::SdfPath("/Box"));
        ASSERT_TRUE(box.CreateAttribute(PXR_NS::TfToken("userProperties:gain"), PXR_NS::SdfValueTypeNames->Float, true).Set(2.f));
        ASSERT_TRUE(payload->GetRootLayer()->Save());
    }
    {
        const PXR_NS::UsdStageRefPtr root = PXR_NS::UsdStage::CreateNew(rootPath.toStdString());
        ASSERT_TRUE(bool(root));
        root->DefinePrim(PXR_NS::SdfPath("/World"));
        PXR_NS::UsdPrim heavy = root->DefinePrim(PXR_NS::SdfPath("/World/Heavy"));
        ASSERT_TRUE(heavy.GetPayloads().AddPayload(payloadPath, PXR_NS::SdfPath("/Box")));
        ASSERT_TRUE(root->GetRootLayer()->Save());
    }
    NodePtr node = createTweak(rootPath, "/World/Heavy", "userProperties:gain", "float", USDSetAttribute::eModeAdd);
    ASSERT_TRUE(bool(node));
    getKnob<KnobDouble>(node, kUSDSetAttributeParamValue)->setValue(1.);

    ScenePayload loaded;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &loaded));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(loaded);
    ASSERT_TRUE(bool(stage));
    float gain = 0.f;
    ASSERT_TRUE(stage->GetAttributeAtPath(PXR_NS::SdfPath("/World/Heavy.userProperties:gain")).Get(&gain));
    EXPECT_FLOAT_EQ(3.f, gain);

    const SceneEvaluationContext unloadedContext(SceneEvaluationContext::makeId(), std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    ScenePayload failed;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), unloadedContext), &failed, &error));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getMessage(node).find("unloaded payload of /World/Heavy")) << getMessage(node);
}

TEST_F(SetAttribute3DTest, RemoveIgnoresTheValueType)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString layerPath = tmp.path() + QLatin1String("/spheres.usda");
    ASSERT_TRUE(writeSpheres(layerPath));
    NodePtr node = createTweak(layerPath, "/World/Large", "radius", "float", USDSetAttribute::eModeRemove);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute radius = PXR_NS::UsdGeomSphere(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Large"))).GetRadiusAttr();
    ASSERT_TRUE(bool(radius));
    EXPECT_FALSE(radius.HasAuthoredValue());
}

TEST_F(SetAttribute3DTest, TheKnownAttributesAreAuthoredSchemaAndPrimvarOnesWithTheirTypes)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim ball = PXR_NS::UsdGeomSphere::Define(stage, PXR_NS::SdfPath("/World/Ball")).GetPrim();
    ASSERT_TRUE(bool(ball));
    ASSERT_TRUE(ball.CreateAttribute(PXR_NS::TfToken("userProperties:gain"), PXR_NS::SdfValueTypeNames->Float, true).Set(2.f));
    PXR_NS::UsdGeomPrimvar weights = PXR_NS::UsdGeomPrimvarsAPI(ball).CreatePrimvar(PXR_NS::TfToken("weights"), PXR_NS::SdfValueTypeNames->FloatArray, PXR_NS::UsdGeomTokens->vertex);
    ASSERT_TRUE(weights.Set(PXR_NS::VtFloatArray(std::size_t(4), 1.f)));
    ASSERT_TRUE(weights.SetIndices(PXR_NS::VtIntArray(std::size_t(4), 0)));
    PXR_NS::UsdLuxLightAPI::Apply(ball);
    const PXR_NS::UsdPrim other = stage->DefinePrim(PXR_NS::SdfPath("/World/Other"));
    ASSERT_TRUE(bool(other));
    ASSERT_TRUE(other.CreateAttribute(PXR_NS::TfToken("userProperties:gain"), PXR_NS::SdfValueTypeNames->Double, true).Set(1.));
    ASSERT_TRUE(other.CreateAttribute(PXR_NS::TfToken("userProperties:note"), PXR_NS::SdfValueTypeNames->String, true).Set(std::string("note")));
    const std::vector<PXR_NS::SdfPath> prims = { PXR_NS::SdfPath("/World/Ball"), PXR_NS::SdfPath("/World/Other") };

    const std::vector<USDSetAttributeLookup::KnownAttribute> attributes = USDSetAttributeLookup::listKnownAttributes(stage, prims, false);
    std::vector<std::string> names;
    std::map<std::string, std::string> types;
    for (const USDSetAttributeLookup::KnownAttribute& attribute : attributes) {
        names.push_back(attribute.name);
        types[attribute.name] = attribute.typeName;
    }
    EXPECT_TRUE(std::is_sorted(names.begin(), names.end()));
    EXPECT_EQ(names.size(), types.size());
    // Defined by the Sphere schema and its bases, none authored.
    EXPECT_EQ("double", types["radius"]);
    EXPECT_EQ("float3[]", types["extent"]);
    EXPECT_EQ("color3f[]", types["primvars:displayColor"]);
    // Defined by the applied light API schema.
    EXPECT_EQ("float", types["inputs:intensity"]);
    // Authored; gain keeps the type of the first prim holding it.
    EXPECT_EQ("float", types["userProperties:gain"]);
    EXPECT_EQ("string", types["userProperties:note"]);
    EXPECT_EQ("float[]", types["primvars:weights"]);
    EXPECT_EQ("int[]", types["primvars:weights:indices"]);

    const std::vector<USDSetAttributeLookup::KnownAttribute> primvars = USDSetAttributeLookup::listKnownAttributes(stage, prims, true);
    std::map<std::string, std::string> primvarTypes;
    for (const USDSetAttributeLookup::KnownAttribute& attribute : primvars) {
        primvarTypes[attribute.name] = attribute.typeName;
    }
    EXPECT_EQ(primvars.size(), primvarTypes.size());
    EXPECT_EQ("color3f[]", primvarTypes["displayColor"]);
    EXPECT_EQ("float[]", primvarTypes["weights"]);
    EXPECT_EQ(0u, primvarTypes.count("weights:indices"));
    EXPECT_EQ(0u, primvarTypes.count("primvars:weights"));
    EXPECT_EQ(0u, primvarTypes.count("radius"));

    std::vector<USDSetAttributeLookup::KnownAttribute> matched;
    std::string error;
    ASSERT_TRUE(USDSetAttributeLookup::listKnownAttributesForPattern(stage, "/World/Ball", false, &matched, &error)) << error;
    bool hasRadius = false;
    bool hasNote = false;
    for (const USDSetAttributeLookup::KnownAttribute& attribute : matched) {
        hasRadius = hasRadius || (attribute.name == "radius");
        hasNote = hasNote || (attribute.name == "userProperties:note");
    }
    EXPECT_TRUE(hasRadius);
    EXPECT_FALSE(hasNote);
}

TEST_F(SetAttribute3DTest, TheKnownAttributesLeaveAnUnloadedPayloadUnloaded)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string payloadPath = (tmp.path() + QLatin1String("/payload.usda")).toStdString();
    const std::string rootPath = (tmp.path() + QLatin1String("/root.usda")).toStdString();
    {
        const PXR_NS::UsdStageRefPtr payload = PXR_NS::UsdStage::CreateNew(payloadPath);
        ASSERT_TRUE(bool(payload));
        PXR_NS::UsdPrim box = payload->DefinePrim(PXR_NS::SdfPath("/Box"));
        ASSERT_TRUE(box.CreateAttribute(PXR_NS::TfToken("userProperties:gain"), PXR_NS::SdfValueTypeNames->Float, true).Set(2.f));
        ASSERT_TRUE(payload->GetRootLayer()->Save());
    }
    {
        const PXR_NS::UsdStageRefPtr root = PXR_NS::UsdStage::CreateNew(rootPath);
        ASSERT_TRUE(bool(root));
        PXR_NS::UsdPrim heavy = root->DefinePrim(PXR_NS::SdfPath("/World/Heavy"));
        ASSERT_TRUE(heavy.GetPayloads().AddPayload(payloadPath, PXR_NS::SdfPath("/Box")));
        ASSERT_TRUE(root->GetRootLayer()->Save());
    }
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(rootPath, PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(stage));

    std::vector<USDSetAttributeLookup::KnownAttribute> attributes;
    std::string error;
    ASSERT_TRUE(USDSetAttributeLookup::listKnownAttributesForPattern(stage, "/World/Heavy", false, &attributes, &error)) << error;
    for (const USDSetAttributeLookup::KnownAttribute& attribute : attributes) {
        EXPECT_NE("userProperties:gain", attribute.name);
    }
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Heavy")).IsLoaded());
}

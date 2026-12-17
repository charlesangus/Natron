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

#include <QFile>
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
#include "Engine/Nodes/Scene/SchemaKnobMapper.h"
#include "Engine/Nodes/Scene/USDEditPrim.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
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

bool
companionOn(const NodePtr& node,
            const std::string& name)
{
    KnobBoolPtr companion = getKnob<KnobBool>(node, name + "Authored");

    return companion && companion->getValue();
}

// Lights with links authored upstream, and the geometry they can link to.
const char* const kLinkScene = "#usda 1.0\n"
                               "def Xform \"World\"\n{\n"
                               "    def SphereLight \"lightA\"\n    {\n"
                               "        rel collection:lightLink:includes = </World/geoA>\n"
                               "    }\n"
                               "    def SphereLight \"lightB\"\n    {\n"
                               "        rel collection:lightLink:includes = [</World/geoA>, </World/geoB>]\n"
                               "    }\n"
                               "    def Cube \"geoA\"\n    {\n    }\n"
                               "    def Cube \"geoB\"\n    {\n    }\n"
                               "}\n";

std::vector<std::string>
toStrings(const PXR_NS::SdfPathVector& paths)
{
    std::vector<std::string> result;

    for (const PXR_NS::SdfPath& path : paths) {
        result.push_back(path.GetString());
    }

    return result;
}

// The composed targets of relationship on the prim at primPath in payload's stage.
std::vector<std::string>
composedTargets(const ScenePayload& payload,
                const std::string& primPath,
                const std::string& relationship)
{
    PXR_NS::SdfPathVector targets;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(primPath)) : PXR_NS::UsdPrim();

    if (prim) {
        const PXR_NS::UsdRelationship rel = prim.GetRelationship(PXR_NS::TfToken(relationship));
        if (rel) {
            rel.GetTargets(&targets);
        }
    }

    return toStrings(targets);
}

std::vector<std::string>
paths(const std::string& a,
      const std::string& b = std::string())
{
    std::vector<std::string> result(1, a);

    if (!b.empty()) {
        result.push_back(b);
    }

    return result;
}

std::string
getMessage(const NodePtr& node)
{
    QString message;
    int type = -1;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

// The names the node's Unsupported Attributes label lists.
std::vector<std::string>
listedUnsupported(const NodePtr& node)
{
    std::vector<std::string> names;
    KnobStringPtr label = getKnob<KnobString>(node, kUSDEditPrimParamUnsupported);
    std::string text = label ? label->getValue() : std::string();
    const std::size_t colon = text.find(": ");

    if (colon == std::string::npos) {
        return names;
    }
    text = text.substr(colon + 2);
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find(", ", begin);
        names.push_back(text.substr(begin, (end == std::string::npos) ? std::string::npos : end - begin));
        if (end == std::string::npos) {
            break;
        }
        begin = end + 2;
    }

    return names;
}

bool
contains(const std::vector<std::string>& names,
         const std::string& name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}
} // anonymous namespace

class EditPrim3DTest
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

    NodePtr createReader()
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (reader) {
            KnobFilePtr file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(std::string(kFixture));
            }
        }

        return reader;
    }

    // A USDEditPrim in mode (edit or define) showing schema's knobs, fed by input when there is one.
    NodePtr createEditPrim(const NodePtr& input,
                           const std::string& mode,
                           const std::string& schema)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITPRIM));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        KnobChoicePtr modeKnob = getKnob<KnobChoice>(node, kUSDEditPrimParamMode);
        KnobChoicePtr schemaKnob = getKnob<KnobChoice>(node, kUSDEditPrimParamSchema);
        EXPECT_TRUE(bool(modeKnob));
        EXPECT_TRUE(bool(schemaKnob));
        if (modeKnob) {
            modeKnob->setValueFromID(mode, 0);
        }
        if (schemaKnob) {
            schemaKnob->setValueFromID(schema, 0);
        }
        if (input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    static std::string getBuiltSchema(const NodePtr& node)
    {
        USDEditPrim* effect = dynamic_cast<USDEditPrim*>(node->getEffectInstance().get());

        return effect ? effect->getBuiltSchema() : std::string("<not a USDEditPrim>");
    }

    // A USDRead of a scene file named fileName in dir, holding text.
    NodePtr createSceneReader(const QTemporaryDir& dir,
                              const char* fileName,
                              const char* text)
    {
        const QString path = dir.filePath(QString::fromUtf8(fileName));
        {
            QFile f(path);
            EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(text);
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (reader) {
            KnobFilePtr file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDEditPrim applying CollectionAPI with instanceName to the prims pattern selects.
    NodePtr createCollectionEdit(const NodePtr& input,
                                 const std::string& pattern,
                                 const std::string& instanceName)
    {
        NodePtr node = createEditPrim(input, "edit", "CollectionAPI");
        if (!node) {
            return node;
        }
        getKnob<KnobString>(node, kUSDEditPrimParamPrimPattern)->setValue(pattern);
        getKnob<KnobString>(node, kUSDEditPrimParamInstanceName)->setValue(instanceName);

        return node;
    }

    // Sets the relationship knob scriptName to pattern and mode (a mode option id), toggle on.
    static void setRelationship(const NodePtr& node,
                                const std::string& scriptName,
                                const std::string& pattern,
                                const std::string& mode)
    {
        KnobStringPtr knob = getKnob<KnobString>(node, scriptName);
        KnobChoicePtr modeKnob = getKnob<KnobChoice>(node, scriptName + kUSDEditPrimRelationshipModeSuffix);
        KnobBoolPtr companion = getKnob<KnobBool>(node, scriptName + "Authored");
        ASSERT_TRUE(bool(knob));
        ASSERT_TRUE(bool(modeKnob));
        ASSERT_TRUE(bool(companion));
        knob->setValue(pattern, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        modeKnob->setValueFromID(mode, 0);
        companion->setValue(true);
    }

    // Sets the bool attribute knob scriptName to value, toggle on.
    static void setBool(const NodePtr& node,
                        const std::string& scriptName,
                        bool value)
    {
        KnobBoolPtr knob = getKnob<KnobBool>(node, scriptName);
        KnobBoolPtr companion = getKnob<KnobBool>(node, scriptName + "Authored");
        ASSERT_TRUE(bool(knob));
        ASSERT_TRUE(bool(companion));
        knob->setValue(value);
        companion->setValue(true);
    }
};

TEST_F(EditPrim3DTest, PickingASchemaBuildsItsKnobs)
{
    NodePtr node = createEditPrim(NodePtr(), "edit", "Camera");
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(std::string("Camera"), getBuiltSchema(node));

    KnobDoublePtr focalLength = getKnob<KnobDouble>(node, "focalLength");
    ASSERT_TRUE(bool(focalLength));
    EXPECT_EQ(std::string("Focal Length"), focalLength->getLabel());
    EXPECT_DOUBLE_EQ(50., focalLength->getValue());
    EXPECT_FALSE(companionOn(node, "focalLength"));
    EXPECT_TRUE(bool(getKnob<KnobChoice>(node, "projection")));
    KnobDoublePtr clippingRange = getKnob<KnobDouble>(node, "clippingRange");
    ASSERT_TRUE(bool(clippingRange));
    EXPECT_EQ(2, clippingRange->getDimension());

    // Another schema replaces the knobs.
    KnobChoicePtr schema = getKnob<KnobChoice>(node, kUSDEditPrimParamSchema);
    ASSERT_TRUE(bool(schema));
    schema->setValueFromID("SphereLight", 0);
    EXPECT_EQ(std::string("SphereLight"), getBuiltSchema(node));
    EXPECT_FALSE(bool(node->getKnobByName("focalLength")));
    EXPECT_FALSE(bool(node->getKnobByName("focalLengthAuthored")));
    EXPECT_TRUE(bool(getKnob<KnobColor>(node, "inputs_color")));

    schema->setValueFromID(kUSDEditPrimSchemaNone, 0);
    EXPECT_EQ(std::string(), getBuiltSchema(node));
    EXPECT_FALSE(bool(node->getKnobByName("inputs_color")));
}

TEST_F(EditPrim3DTest, EditAuthorsOnlyTheTouchedAttribute)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createEditPrim(reader, "edit", "Camera");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kUSDEditPrimParamPrimPattern)->setValue(std::string("/World/Cam"));
    KnobDoublePtr focalLength = getKnob<KnobDouble>(node, "focalLength");
    ASSERT_TRUE(bool(focalLength));
    focalLength->setValue(80., ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    EXPECT_TRUE(companionOn(node, "focalLength"));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier());
    EXPECT_TRUE(spec->GetTypeName().IsEmpty());
    EXPECT_EQ(1u, spec->GetProperties().size());
    EXPECT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/Cam.focalLength"))));
    EXPECT_FALSE(spec->HasInfo(PXR_NS::UsdTokens->apiSchemas));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam")));
    ASSERT_TRUE(bool(camera));
    float value = 0.f;
    ASSERT_TRUE(camera.GetFocalLengthAttr().Get(&value));
    EXPECT_FLOAT_EQ(80.f, value);
}

TEST_F(EditPrim3DTest, AnInstancedApiSchemaIsAppliedWithItsInstanceName)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createEditPrim(reader, "edit", "CollectionAPI");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kUSDEditPrimParamPrimPattern)->setValue(std::string("/World"));
    KnobBoolPtr includeRoot = getKnob<KnobBool>(node, "collection_includeRoot");
    ASSERT_TRUE(bool(includeRoot));
    includeRoot->setValue(true, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

    // A multiple-apply schema needs an instance name.
    ScenePayload failed;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &failed));

    getKnob<KnobString>(node, kUSDEditPrimParamInstanceName)->setValue(std::string("lights"));
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(bool(spec));
    EXPECT_TRUE(spec->HasInfo(PXR_NS::UsdTokens->apiSchemas));
    EXPECT_EQ(1u, spec->GetProperties().size());
    EXPECT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/World.collection:lights:includeRoot"))));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdPrim world = stage->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(bool(world));
    EXPECT_TRUE(world.HasAPI(PXR_NS::TfToken("CollectionAPI"), PXR_NS::TfToken("lights")));
    bool value = false;
    ASSERT_TRUE(world.GetAttribute(PXR_NS::TfToken("collection:lights:includeRoot")).Get(&value));
    EXPECT_TRUE(value);
}

TEST_F(EditPrim3DTest, DefineCreatesTheTypedPrimAndItsMissingAncestors)
{
    NodePtr node = createEditPrim(NodePtr(), "define", "SphereLight");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kSceneParamPrimPath)->setValue(std::string("/rig/key"));
    KnobDoublePtr intensity = getKnob<KnobDouble>(node, "inputs_intensity");
    ASSERT_TRUE(bool(intensity));
    intensity->setValue(5., ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle rig = layer->GetPrimAtPath(PXR_NS::SdfPath("/rig"));
    ASSERT_TRUE(bool(rig));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, rig->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), rig->GetTypeName());
    PXR_NS::SdfPrimSpecHandle key = layer->GetPrimAtPath(PXR_NS::SdfPath("/rig/key"));
    ASSERT_TRUE(bool(key));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, key->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("SphereLight"), key->GetTypeName());
    EXPECT_EQ(1u, key->GetProperties().size());
    EXPECT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/rig/key.inputs:intensity"))));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdLuxSphereLight light(stage->GetPrimAtPath(PXR_NS::SdfPath("/rig/key")));
    ASSERT_TRUE(bool(light));
    float value = 0.f;
    ASSERT_TRUE(light.GetIntensityAttr().Get(&value));
    EXPECT_FLOAT_EQ(5.f, value);
}

TEST_F(EditPrim3DTest, DefineLeavesExistingAncestorsAsTheyAre)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createEditPrim(reader, "define", "SphereLight");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kSceneParamPrimPath)->setValue(std::string("/World/Fill"));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle world = layer->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(bool(world));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, world->GetSpecifier());
    EXPECT_TRUE(world->GetTypeName().IsEmpty());
    PXR_NS::SdfPrimSpecHandle fill = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Fill"));
    ASSERT_TRUE(bool(fill));
    EXPECT_EQ(0u, fill->GetProperties().size());

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("Xform"), stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).GetTypeName());
    EXPECT_EQ(PXR_NS::TfToken("SphereLight"), stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Fill")).GetTypeName());
}

TEST_F(EditPrim3DTest, DefineDefinesAncestorsTheInputOnlyOvers)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QString::fromUtf8("overs.usda"));
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("#usda 1.0\n"
                "over \"rig\"\n{\n}\n"
                "over Scope \"group\"\n{\n}\n");
    }
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(path.toStdString());

    NodePtr light = createEditPrim(reader, "define", "SphereLight");
    ASSERT_TRUE(bool(light));
    getKnob<KnobString>(light, kSceneParamPrimPath)->setValue(std::string("/rig/key"));
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(light, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle rig = layer->GetPrimAtPath(PXR_NS::SdfPath("/rig"));
    ASSERT_TRUE(bool(rig));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, rig->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), rig->GetTypeName());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/rig")).IsDefined());
    const PXR_NS::UsdPrim key = stage->GetPrimAtPath(PXR_NS::SdfPath("/rig/key"));
    EXPECT_TRUE(key.IsDefined());
    EXPECT_EQ(PXR_NS::TfToken("SphereLight"), key.GetTypeName());

    // An over that already carries a type is defined with that type.
    NodePtr grouped = createEditPrim(reader, "define", "SphereLight");
    ASSERT_TRUE(bool(grouped));
    getKnob<KnobString>(grouped, kSceneParamPrimPath)->setValue(std::string("/group/key"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(grouped, &payload));
    layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfPrimSpecHandle group = layer->GetPrimAtPath(PXR_NS::SdfPath("/group"));
    ASSERT_TRUE(bool(group));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, group->GetSpecifier());
    EXPECT_TRUE(group->GetTypeName().IsEmpty());
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/group")).IsDefined());
    EXPECT_EQ(PXR_NS::TfToken("Scope"), stage->GetPrimAtPath(PXR_NS::SdfPath("/group")).GetTypeName());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/group/key")).IsDefined());
}

TEST_F(EditPrim3DTest, DefiningAnAbstractSchemaFails)
{
    NodePtr node = createEditPrim(NodePtr(), "define", "Imageable");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kSceneParamPrimPath)->setValue(std::string("/thing"));

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
}

TEST_F(EditPrim3DTest, SchemaKnobsSurviveSaveAndLoad)
{
    NodePtr node = createEditPrim(NodePtr(), "edit", "Camera");
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    KnobDoublePtr focalLength = getKnob<KnobDouble>(node, "focalLength");
    KnobChoicePtr projection = getKnob<KnobChoice>(node, "projection");
    ASSERT_TRUE(bool(focalLength));
    ASSERT_TRUE(bool(projection));
    focalLength->setValue(80., ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    // A changed value with its toggle turned off stays off: loading a choice knob goes through
    // knobChanged().
    projection->setValueFromID("orthographic", 0);
    projection->setValue(projection->getValue(), ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    ASSERT_TRUE(companionOn(node, "projection"));
    getKnob<KnobBool>(node, "projectionAuthored")->setValue(false);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("edit-prim.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    node.reset();
    focalLength.reset();
    projection.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(std::string("Camera"), getBuiltSchema(loaded));
    KnobDoublePtr loadedFocalLength = getKnob<KnobDouble>(loaded, "focalLength");
    ASSERT_TRUE(bool(loadedFocalLength));
    EXPECT_DOUBLE_EQ(80., loadedFocalLength->getValue());
    EXPECT_TRUE(companionOn(loaded, "focalLength"));
    KnobChoicePtr loadedProjection = getKnob<KnobChoice>(loaded, "projection");
    ASSERT_TRUE(bool(loadedProjection));
    EXPECT_EQ(std::string("orthographic"), loadedProjection->getActiveEntry().id);
    EXPECT_FALSE(companionOn(loaded, "projection"));
}

TEST_F(EditPrim3DTest, CollectionRelationshipsGetPatternAndModeKnobs)
{
    NodePtr node = createEditPrim(NodePtr(), "edit", "CollectionAPI");
    ASSERT_TRUE(bool(node));

    const char* const names[] = { "collection_includes", "collection_excludes" };
    for (const char* name : names) {
        KnobStringPtr pattern = getKnob<KnobString>(node, name);
        ASSERT_TRUE(bool(pattern)) << name;
        EXPECT_EQ(SchemaKnobMapper::getKnobLabel(name), pattern->getLabel());
        EXPECT_EQ(std::string(), pattern->getValue());
        EXPECT_FALSE(companionOn(node, name));
        KnobChoicePtr mode = getKnob<KnobChoice>(node, std::string(name) + kUSDEditPrimRelationshipModeSuffix);
        ASSERT_TRUE(bool(mode)) << name;
        EXPECT_EQ(std::string("set"), mode->getActiveEntry().id);
        EXPECT_EQ(5, mode->getNumEntries());
    }
    EXPECT_EQ(std::string("Collection Includes"), getKnob<KnobString>(node, "collection_includes")->getLabel());
    EXPECT_EQ(std::string("Collection Includes Mode"), getKnob<KnobChoice>(node, "collection_includesMode")->getLabel());

    const std::vector<std::string> unsupported = listedUnsupported(node);
    for (const std::string& name : unsupported) {
        EXPECT_EQ(std::string::npos, name.find("includes")) << name;
        EXPECT_EQ(std::string::npos, name.find("excludes")) << name;
    }

    // Changing the mode records the relationship.
    KnobChoicePtr mode = getKnob<KnobChoice>(node, "collection_includesMode");
    mode->setValue((int)2, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    EXPECT_TRUE(companionOn(node, "collection_includes"));

    // Another schema drops them, mode knobs included.
    getKnob<KnobChoice>(node, kUSDEditPrimParamSchema)->setValueFromID("Camera", 0);
    EXPECT_FALSE(bool(node->getKnobByName("collection_includes")));
    EXPECT_FALSE(bool(node->getKnobByName("collection_includesAuthored")));
    EXPECT_FALSE(bool(node->getKnobByName("collection_includesMode")));
    EXPECT_FALSE(bool(node->getKnobByName("collection_excludesMode")));
    EXPECT_TRUE(bool(getKnob<KnobString>(node, "proxyPrim")));
    EXPECT_TRUE(bool(getKnob<KnobChoice>(node, "proxyPrimMode")));

    getKnob<KnobChoice>(node, kUSDEditPrimParamSchema)->setValueFromID(kUSDEditPrimSchemaNone, 0);
    EXPECT_FALSE(bool(node->getKnobByName("proxyPrim")));
    EXPECT_FALSE(bool(node->getKnobByName("proxyPrimMode")));
}

TEST_F(EditPrim3DTest, RelationshipModesComposeOverTheInput)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    const std::string includes("collection:lightLink:includes");

    struct Case {
        const char* light;
        const char* mode;
        const char* pattern;
        std::vector<std::string> expected;
    };
    const Case cases[] = {
        { "/World/lightA", "set", "/World/geoB", paths("/World/geoB") },
        { "/World/lightA", "append", "/World/geoB", paths("/World/geoA", "/World/geoB") },
        { "/World/lightA", "prepend", "/World/geoB", paths("/World/geoB", "/World/geoA") },
        { "/World/lightB", "remove", "/World/geoA", paths("/World/geoB") },
        { "/World/lightB", "block", "/World/geoA", std::vector<std::string>() },
        { "/World/lightA", "set", "", std::vector<std::string>() },
        { "/World/lightA", "set", "/World/geo*", paths("/World/geoA", "/World/geoB") },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(std::string(c.mode) + " " + c.pattern + " on " + c.light);
        NodePtr node = createCollectionEdit(reader, c.light, "lightLink");
        ASSERT_TRUE(bool(node));
        setRelationship(node, "collection_includes", c.pattern, c.mode);

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        EXPECT_EQ(c.expected, composedTargets(payload, c.light, includes));
        PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
        ASSERT_TRUE(bool(layer));
        EXPECT_TRUE(bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath(std::string(c.light) + "." + includes))));
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(bool(stage));
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(c.light)).GetRelationship(PXR_NS::TfToken(includes)).HasAuthoredTargets());
    }
}

TEST_F(EditPrim3DTest, SeveralTargetsKeepThePatternOrder)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const char* const scene = "#usda 1.0\n"
                              "def Xform \"World\"\n{\n"
                              "    def SphereLight \"light\"\n    {\n"
                              "        rel collection:lightLink:includes = </World/geoA>\n"
                              "    }\n"
                              "    def Cube \"geoA\"\n    {\n    }\n"
                              "    def Cube \"otherB\"\n    {\n    }\n"
                              "    def Cube \"otherC\"\n    {\n    }\n"
                              "}\n";
    NodePtr reader = createSceneReader(dir, "order.usda", scene);
    ASSERT_TRUE(bool(reader));
    std::vector<std::string> prepended;
    prepended.push_back("/World/otherB");
    prepended.push_back("/World/otherC");
    prepended.push_back("/World/geoA");
    std::vector<std::string> appended;
    appended.push_back("/World/geoA");
    appended.push_back("/World/otherB");
    appended.push_back("/World/otherC");

    struct Case {
        const char* mode;
        const char* pattern;
        std::vector<std::string> expected;
    };
    const Case cases[] = {
        { "prepend", "/World/otherB /World/otherC", prepended },
        { "prepend", "/World/other*", prepended },
        { "append", "/World/otherB /World/otherC", appended },
        { "append", "/World/other*", appended },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(std::string(c.mode) + " " + c.pattern);
        NodePtr node = createCollectionEdit(reader, "/World/light", "lightLink");
        ASSERT_TRUE(bool(node));
        setRelationship(node, "collection_includes", c.pattern, c.mode);

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        EXPECT_EQ(c.expected, composedTargets(payload, "/World/light", "collection:lightLink:includes"));
    }
}

TEST_F(EditPrim3DTest, RestoringThePatternKeepsTheToggleUnderAnotherMode)
{
    NodePtr node = createEditPrim(NodePtr(), "edit", "CollectionAPI");
    ASSERT_TRUE(bool(node));
    KnobStringPtr pattern = getKnob<KnobString>(node, "collection_includes");
    KnobChoicePtr mode = getKnob<KnobChoice>(node, "collection_includesMode");
    ASSERT_TRUE(bool(pattern));
    ASSERT_TRUE(bool(mode));

    pattern->setValue(std::string("/World/geoA"), ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    mode->setValue((int)4, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    ASSERT_TRUE(companionOn(node, "collection_includes"));

    pattern->resetToDefaultValue(0);
    EXPECT_TRUE(companionOn(node, "collection_includes"));

    mode->resetToDefaultValue(0);
    EXPECT_FALSE(companionOn(node, "collection_includes"));

    // An expression on the mode records the relationship too. The schema's knobs become Python
    // attributes, which an expression needs, only when a settings panel rebuilds; there is none here.
    node->declarePythonFields();
    ASSERT_NO_THROW(mode->setExpression(0, "2", false, true));
    EXPECT_TRUE(companionOn(node, "collection_includes"));
}

TEST_F(EditPrim3DTest, RemovingAMissingPlainPathDoesNotWarn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createCollectionEdit(reader, "/World/lightB", "lightLink");
    ASSERT_TRUE(bool(node));
    setRelationship(node, "collection_includes", "/World/geoA /World/notYet", "remove");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(paths("/World/geoB"), composedTargets(payload, "/World/lightB", "collection:lightLink:includes"));
    EXPECT_EQ(std::string(), getMessage(node));
}

TEST_F(EditPrim3DTest, RelationshipsWithNothingToAuthorPassTheInputThrough)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    ScenePayload input;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(reader, &input));
    NodePtr node = createEditPrim(reader, "edit", "Imageable");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kUSDEditPrimParamPrimPattern)->setValue(std::string("/World/geoA"));
    setRelationship(node, "proxyPrim", "/World/nothing*", "append");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_TRUE(payload.isSameStack(input));
}

TEST_F(EditPrim3DTest, ARelationshipWithItsToggleOffAuthorsNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createCollectionEdit(reader, "/World/lightA", "lightLink");
    ASSERT_TRUE(bool(node));
    setRelationship(node, "collection_includes", "/World/geoB", "set");
    getKnob<KnobBool>(node, "collection_includesAuthored")->setValue(false);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_FALSE(bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath("/World/lightA.collection:lightLink:includes"))));
    EXPECT_EQ(paths("/World/geoA"), composedTargets(payload, "/World/lightA", "collection:lightLink:includes"));

    // A blank pattern with a mode that adds or removes authors nothing either.
    NodePtr append = createCollectionEdit(reader, "/World/lightA", "lightLink");
    ASSERT_TRUE(bool(append));
    setRelationship(append, "collection_includes", "", "append");
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(append, &payload));
    layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_FALSE(bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath("/World/lightA.collection:lightLink:includes"))));
}

TEST_F(EditPrim3DTest, ARelationshipAloneIsAnEdit)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createEditPrim(reader, "edit", "Imageable");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kUSDEditPrimParamPrimPattern)->setValue(std::string("/World/geoA"));
    setRelationship(node, "proxyPrim", "/World/geoB", "set");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(paths("/World/geoB"), composedTargets(payload, "/World/geoA", "proxyPrim"));
}

TEST_F(EditPrim3DTest, AMissingPlainPathIsTargetedWithAWarning)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createCollectionEdit(reader, "/World/lightA", "lightLink");
    ASSERT_TRUE(bool(node));
    setRelationship(node, "collection_includes", "/World/geoB /World/notYet", "set");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(paths("/World/geoB", "/World/notYet"), composedTargets(payload, "/World/lightA", "collection:lightLink:includes"));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("/World/notYet")) << message;
    EXPECT_EQ(std::string::npos, message.find("/World/geoB")) << message;
}

TEST_F(EditPrim3DTest, AWildcardMatchingNothingSetsNoTargetsAndWarns)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createCollectionEdit(reader, "/World/lightA", "lightLink");
    ASSERT_TRUE(bool(node));
    setRelationship(node, "collection_includes", "/World/nothing*", "set");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(std::vector<std::string>(), composedTargets(payload, "/World/lightA", "collection:lightLink:includes"));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_TRUE(bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath("/World/lightA.collection:lightLink:includes"))));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("matches no prim")) << message;

    // Append adds nothing and leaves the input's targets.
    NodePtr append = createCollectionEdit(reader, "/World/lightA", "lightLink");
    ASSERT_TRUE(bool(append));
    setRelationship(append, "collection_includes", "/World/nothing*", "append");
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(append, &payload));
    EXPECT_EQ(paths("/World/geoA"), composedTargets(payload, "/World/lightA", "collection:lightLink:includes"));
    layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_FALSE(bool(layer->GetRelationshipAtPath(PXR_NS::SdfPath("/World/lightA.collection:lightLink:includes"))));
}

TEST_F(EditPrim3DTest, LightLinkingThroughCollectionInstances)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const char* const scene = "#usda 1.0\n"
                              "def Xform \"World\"\n{\n"
                              "    def SphereLight \"key\"\n    {\n    }\n"
                              "    def SphereLight \"fill\"\n    {\n    }\n"
                              "    def Cube \"geoA\"\n    {\n    }\n"
                              "    def Cube \"geoB\"\n    {\n    }\n"
                              "}\n";
    NodePtr reader = createSceneReader(dir, "lights.usda", scene);
    ASSERT_TRUE(bool(reader));

    NodePtr lightLink = createCollectionEdit(reader, "/World/key /World/fill", "lightLink");
    ASSERT_TRUE(bool(lightLink));
    setBool(lightLink, "collection_includeRoot", false);
    setRelationship(lightLink, "collection_includes", "/World/geoA", "set");

    NodePtr shadowLink = createCollectionEdit(lightLink, "/World/key /World/fill", "shadowLink");
    ASSERT_TRUE(bool(shadowLink));
    setBool(shadowLink, "collection_includeRoot", true);
    setRelationship(shadowLink, "collection_excludes", "/World/geoB", "set");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(shadowLink, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath geoA("/World/geoA");
    const PXR_NS::SdfPath geoB("/World/geoB");
    const char* const lights[] = { "/World/key", "/World/fill" };
    for (const char* light : lights) {
        SCOPED_TRACE(light);
        const PXR_NS::UsdCollectionAPI lit = PXR_NS::UsdCollectionAPI::GetCollection(stage, PXR_NS::SdfPath(std::string(light) + ".collection:lightLink"));
        ASSERT_TRUE(bool(lit));
        const PXR_NS::UsdCollectionMembershipQuery litQuery = lit.ComputeMembershipQuery();
        EXPECT_TRUE(litQuery.IsPathIncluded(geoA));
        EXPECT_FALSE(litQuery.IsPathIncluded(geoB));
        EXPECT_FALSE(litQuery.IsPathIncluded(PXR_NS::SdfPath(light)));

        const PXR_NS::UsdCollectionAPI shadowed = PXR_NS::UsdCollectionAPI::GetCollection(stage, PXR_NS::SdfPath(std::string(light) + ".collection:shadowLink"));
        ASSERT_TRUE(bool(shadowed));
        const PXR_NS::UsdCollectionMembershipQuery shadowQuery = shadowed.ComputeMembershipQuery();
        EXPECT_TRUE(shadowQuery.IsPathIncluded(geoA));
        EXPECT_FALSE(shadowQuery.IsPathIncluded(geoB));
    }
}

TEST_F(EditPrim3DTest, DefineAuthorsRelationshipsOnTheDefinedPrim)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "links.usda", kLinkScene);
    ASSERT_TRUE(bool(reader));
    NodePtr node = createEditPrim(reader, "define", "CollectionAPI");
    ASSERT_TRUE(bool(node));
    getKnob<KnobString>(node, kSceneParamPrimPath)->setValue(std::string("/World/rim"));
    getKnob<KnobString>(node, kUSDEditPrimParamInstanceName)->setValue(std::string("lightLink"));
    setBool(node, "collection_includeRoot", false);
    setRelationship(node, "collection_includes", "/World/geo*", "set");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(paths("/World/geoA", "/World/geoB"), composedTargets(payload, "/World/rim", "collection:lightLink:includes"));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdCollectionAPI collection = PXR_NS::UsdCollectionAPI::GetCollection(stage, PXR_NS::SdfPath("/World/rim.collection:lightLink"));
    ASSERT_TRUE(bool(collection));
    const PXR_NS::UsdCollectionMembershipQuery query = collection.ComputeMembershipQuery();
    EXPECT_TRUE(query.IsPathIncluded(PXR_NS::SdfPath("/World/geoA")));
    EXPECT_TRUE(query.IsPathIncluded(PXR_NS::SdfPath("/World/geoB")));
    EXPECT_FALSE(query.IsPathIncluded(PXR_NS::SdfPath("/World/lightA")));
}

TEST_F(EditPrim3DTest, RelationshipKnobsSurviveSaveAndLoad)
{
    NodePtr node = createCollectionEdit(NodePtr(), "/World/key", "lightLink");
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    setRelationship(node, "collection_includes", "/World/geo*", "prepend");

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("edit-prim-relationships.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(std::string("CollectionAPI"), getBuiltSchema(loaded));
    KnobStringPtr pattern = getKnob<KnobString>(loaded, "collection_includes");
    ASSERT_TRUE(bool(pattern));
    EXPECT_EQ(std::string("/World/geo*"), pattern->getValue());
    EXPECT_TRUE(companionOn(loaded, "collection_includes"));
    KnobChoicePtr mode = getKnob<KnobChoice>(loaded, "collection_includesMode");
    ASSERT_TRUE(bool(mode));
    EXPECT_EQ(std::string("prepend"), mode->getActiveEntry().id);
    EXPECT_FALSE(companionOn(loaded, "collection_excludes"));
}

namespace {
const int kAuditShardCount = 4;

const PXR_NS::UsdPrimDefinition*
findDefinition(const SchemaKnobMapper::SchemaEntry& entry)
{
    const PXR_NS::UsdSchemaRegistry& registry = PXR_NS::UsdSchemaRegistry::GetInstance();
    const PXR_NS::TfToken identifier(entry.identifier);

    switch (entry.kind) {
    case SchemaKnobMapper::eSchemaKindConcreteTyped:
        return registry.FindConcretePrimDefinition(identifier);
    case SchemaKnobMapper::eSchemaKindAbstractTyped:
        return registry.FindAbstractPrimDefinition(identifier);
    case SchemaKnobMapper::eSchemaKindSingleApplyAPI:
    case SchemaKnobMapper::eSchemaKindMultipleApplyAPI:
        return registry.FindAppliedAPIPrimDefinition(identifier);
    }

    return nullptr;
}

// The knob named scriptName, or the usd_-prefixed one the node falls back to on a clash.
KnobIPtr
findSchemaKnob(const NodePtr& node,
               const std::string& scriptName)
{
    KnobIPtr knob = node->getKnobByName(scriptName);

    return knob ? knob : node->getKnobByName("usd_" + scriptName);
}
} // anonymous namespace

// The schema list is only known once USD's plug-ins are registered, after InitGoogleTest()
// expanded the parameterised suites, so schemas are dealt round-robin into fixed shards.
class EditPrim3DAuditTest
    : public EditPrim3DTest,
      public ::testing::WithParamInterface<int> {
};

TEST_P(EditPrim3DAuditTest, EveryAttributeAndRelationshipHasAKnob)
{
    const std::vector<SchemaKnobMapper::SchemaEntry>& schemas = SchemaKnobMapper::listSchemas();
    ASSERT_FALSE(schemas.empty());
    NodePtr node = createEditPrim(NodePtr(), "edit", kUSDEditPrimSchemaNone);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr schemaKnob = getKnob<KnobChoice>(node, kUSDEditPrimParamSchema);
    ASSERT_TRUE(bool(schemaKnob));

    for (std::size_t i = GetParam(); i < schemas.size(); i += kAuditShardCount) {
        const SchemaKnobMapper::SchemaEntry& entry = schemas[i];
        SCOPED_TRACE(entry.identifier);
        SchemaKnobMapper::SchemaDescription description;
        std::string error;
        ASSERT_TRUE(SchemaKnobMapper::describeSchema(entry.identifier, &description, &error)) << error;
        const PXR_NS::UsdPrimDefinition* definition = findDefinition(entry);
        ASSERT_TRUE(definition != nullptr);

        for (const std::string& name : description.unsupported) {
            EXPECT_FALSE(bool(definition->GetRelationshipDefinition(PXR_NS::TfToken(name))))
                << entry.identifier << ": relationship " << name << " has no knob";
            EXPECT_TRUE(bool(definition->GetAttributeDefinition(PXR_NS::TfToken(name))))
                << entry.identifier << ": " << name << " is neither an attribute nor a relationship";
        }
        for (const SchemaKnobMapper::RelationshipKnob& relationship : description.relationships) {
            EXPECT_TRUE(bool(definition->GetRelationshipDefinition(PXR_NS::TfToken(relationship.name))))
                << entry.identifier << ": " << relationship.name << " is not a relationship";
        }

        schemaKnob->setValueFromID(entry.identifier, 0);
        ASSERT_EQ(entry.identifier, getBuiltSchema(node));
        const std::vector<std::string> listed = listedUnsupported(node);
        for (const SchemaKnobMapper::RelationshipKnob& relationship : description.relationships) {
            const std::string scriptName = SchemaKnobMapper::getRelationshipScriptName(relationship);
            KnobIPtr pattern = findSchemaKnob(node, scriptName);
            EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobString>(pattern)))
                << entry.identifier << ": relationship " << relationship.name << " has no knob";
            if (pattern) {
                EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(pattern->getName() + kUSDEditPrimRelationshipModeSuffix))))
                    << entry.identifier << ": relationship " << relationship.name << " has no mode knob";
            }
            EXPECT_FALSE(contains(listed, relationship.name))
                << entry.identifier << ": relationship " << relationship.name << " is listed as unsupported";
        }
        for (const SchemaKnobMapper::AttributeKnob& attribute : description.knobs) {
            const bool hasKnob = bool(findSchemaKnob(node, SchemaKnobMapper::getKnobScriptName(attribute)));
            EXPECT_TRUE(hasKnob || contains(listed, attribute.name))
                << entry.identifier << ": attribute " << attribute.name << " neither has a knob nor is listed as unsupported";
        }
        for (const std::string& name : description.unsupported) {
            EXPECT_TRUE(contains(listed, name)) << entry.identifier << ": " << name << " is not listed as unsupported";
        }
    }
}

INSTANTIATE_TEST_CASE_P(Shards, EditPrim3DAuditTest, ::testing::Range(0, kAuditShardCount));

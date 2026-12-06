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
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/ReadTimeDomain.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDVolume.h"
#include "Engine/Nodes/Scene/VolumeFields.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kSphere1 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const char* const kSphereSequence = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.####.vdb";
const char* const kGrids = NATRON_TESTS_FIXTURES_DIR "/volume-grids.vdb";
const char* const kMixedSequence = NATRON_TESTS_FIXTURES_DIR "/volume-mixed.####.vdb";

std::string
anchored(const std::string& path)
{
    return QDir::cleanPath(QDir::current().absoluteFilePath(QString::fromStdString(path))).toStdString();
}

std::string
sequenceFile(int frame,
             const char* stem = "volume-sphere")
{
    char name[64];
    std::snprintf(name, sizeof(name), "/%s.%04d.vdb", stem, frame);

    return anchored(std::string(NATRON_TESTS_FIXTURES_DIR) + name);
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

template <typename T>
T
attributeValue(const PXR_NS::UsdPrim& prim,
               const char* name,
               PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
{
    T value = T();
    const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));
    EXPECT_TRUE(attr && attr.Get(&value, time)) << prim.GetPath().GetString() << "." << name;

    return value;
}

std::vector<PXR_NS::SdfPath>
fieldTargets(const PXR_NS::UsdPrim& volume,
             const std::string& field)
{
    std::vector<PXR_NS::SdfPath> targets;
    const PXR_NS::UsdRelationship rel = volume.GetRelationship(PXR_NS::TfToken("field:" + field));
    if (rel) {
        rel.GetTargets(&targets);
    }

    return targets;
}

std::vector<std::string>
fieldNames(const PXR_NS::UsdPrim& volume)
{
    std::vector<std::string> names;
    for (const PXR_NS::UsdRelationship& rel : volume.GetRelationships()) {
        const std::string name = rel.GetName().GetString();
        if (name.compare(0, 6, "field:") == 0) {
            names.push_back(name.substr(6));
        }
    }
    std::sort(names.begin(), names.end());

    return names;
}
} // anonymous namespace

class USDVolumeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr createVolume(const std::string& file)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDVOLUME));
        EXPECT_TRUE(bool(node));
        if (node) {
            setFile(node, file);
        }

        return node;
    }

    static void setFile(const NodePtr& node,
                        const std::string& file)
    {
        KnobFilePtr knob = getKnob<KnobFile>(node, kUSDVolumeParamFile);
        ASSERT_TRUE(bool(knob));
        knob->setValue(file, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        waitForListing(node);
    }

    // The files are listed on a worker whose result is applied through the event loop.
    static void waitForListing(const NodePtr& node)
    {
        USDVolume* volume = dynamic_cast<USDVolume*>(node->getEffectInstance().get());
        ASSERT_TRUE(volume != NULL);
        QElapsedTimer timer;
        timer.start();
        while (volume->isListingFiles() && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }
        EXPECT_FALSE(volume->isListingFiles());
    }

    static std::string persistentMessage(const NodePtr& node,
                                         int* type)
    {
        QString message;
        *type = -1;
        node->getPersistentMessage(&message, type, false);

        return message.toStdString();
    }

    static std::string gridListOf(const NodePtr& node)
    {
        KnobStringPtr gridList = getKnob<KnobString>(node, kUSDVolumeParamGridList);
        EXPECT_TRUE(bool(gridList));

        return gridList ? gridList->getValue() : std::string();
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        ASSERT_TRUE(bool(range));
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    static bool evaluate(const NodePtr& node,
                         double time,
                         ScenePayload* payload,
                         std::string* error)
    {
        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), payload, error) == EffectInstance::eRenderRoIRetCodeOk;
    }

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node,
                                          double time = 1.)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_TRUE(evaluate(node, time, &payload, &error)) << error;

        return SceneOps::compose(payload);
    }

    static PXR_NS::UsdPrim volumeOf(const PXR_NS::UsdStageRefPtr& stage,
                                    const NodePtr& node)
    {
        if (!stage) {
            return PXR_NS::UsdPrim();
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName()));
        EXPECT_TRUE(bool(prim));
        EXPECT_EQ(std::string("Volume"), prim.GetTypeName().GetString());

        return prim;
    }

    static void setRow(const NodePtr& node,
                       const std::string& row,
                       bool enabled)
    {
        KnobBoolPtr toggle = getKnob<KnobBool>(node, row + kUSDVolumeGridToggleSuffix);
        ASSERT_TRUE(bool(toggle)) << row;
        toggle->setValue(enabled, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    }

    static void setFieldName(const NodePtr& node,
                             const std::string& row,
                             const std::string& name)
    {
        KnobStringPtr fieldName = getKnob<KnobString>(node, row + kUSDVolumeGridFieldNameSuffix);
        ASSERT_TRUE(bool(fieldName)) << row;
        fieldName->setValue(name, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    }
};

TEST_F(USDVolumeTest, AuthorsOneFieldPerGrid)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));

    const std::vector<std::string> expectedFields = { "density", "temperature", "velocity" };
    EXPECT_EQ(expectedFields, fieldNames(volume));
    for (const std::string& field : expectedFields) {
        const std::vector<PXR_NS::SdfPath> targets = fieldTargets(volume, field);
        ASSERT_EQ(1u, targets.size()) << field;
        EXPECT_EQ(volume.GetPath().AppendChild(PXR_NS::TfToken(field)), targets[0]);
        const PXR_NS::UsdPrim asset = stage->GetPrimAtPath(targets[0]);
        ASSERT_TRUE(bool(asset)) << field;
        EXPECT_EQ(std::string("OpenVDBAsset"), asset.GetTypeName().GetString());
        EXPECT_EQ(field, attributeValue<PXR_NS::TfToken>(asset, "fieldName").GetString());
        EXPECT_EQ(anchored(kSphere1), attributeValue<PXR_NS::SdfAssetPath>(asset, "filePath").GetAssetPath());
        EXPECT_FALSE(asset.GetAttribute(PXR_NS::TfToken("fieldIndex")).HasAuthoredValue()) << field;
    }
    const PXR_NS::UsdPrim density = stage->GetPrimAtPath(volume.GetPath().AppendChild(PXR_NS::TfToken("density")));
    const PXR_NS::UsdPrim velocity = stage->GetPrimAtPath(volume.GetPath().AppendChild(PXR_NS::TfToken("velocity")));
    EXPECT_EQ(std::string("float"), attributeValue<PXR_NS::TfToken>(density, "fieldDataType").GetString());
    EXPECT_EQ(std::string("fogVolume"), attributeValue<PXR_NS::TfToken>(density, "fieldClass").GetString());
    EXPECT_FALSE(density.GetAttribute(PXR_NS::TfToken("vectorDataRoleHint")).HasAuthoredValue());
    EXPECT_EQ(std::string("float3"), attributeValue<PXR_NS::TfToken>(velocity, "fieldDataType").GetString());
    EXPECT_EQ(std::string("Vector"), attributeValue<PXR_NS::TfToken>(velocity, "vectorDataRoleHint").GetString());

    std::vector<VolumeFields::Grid> grids;
    std::string error;
    ASSERT_TRUE(VolumeFields::readGrids(kSphere1, &grids, &error)) << error;
    PXR_NS::GfRange3d expected;
    for (const VolumeFields::Grid& grid : grids) {
        ASSERT_TRUE(grid.hasBounds) << grid.name;
        expected.UnionWith(PXR_NS::GfRange3d(PXR_NS::GfVec3d(grid.boundsMin[0], grid.boundsMin[1], grid.boundsMin[2]),
                                             PXR_NS::GfVec3d(grid.boundsMax[0], grid.boundsMax[1], grid.boundsMax[2])));
    }
    const PXR_NS::VtVec3fArray extent = attributeValue<PXR_NS::VtVec3fArray>(volume, "extent");
    ASSERT_EQ(2u, extent.size());
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected.GetMin()[i], extent[0][i], 1e-5);
        EXPECT_NEAR(expected.GetMax()[i], extent[1][i], 1e-5);
    }
    // The sphere of radius 0.5 centred at x = -0.625.
    EXPECT_LT(extent[0][0], -1.1f);
    EXPECT_GT(extent[1][0], -0.15f);
    EXPECT_FALSE(volume.GetAttribute(PXR_NS::TfToken("visibility")).HasAuthoredValue());
}

TEST_F(USDVolumeTest, TransformIsAuthored)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = getKnob<KnobDouble>(node, "translate");
    ASSERT_TRUE(bool(translate));
    translate->setValue(2., ViewSpec::all(), 1);
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdGeomXformable xformable(volumeOf(stage, node));
    ASSERT_TRUE(bool(xformable));
    PXR_NS::GfMatrix4d matrix;
    bool resetsStack = false;
    ASSERT_TRUE(xformable.GetLocalTransformation(&matrix, &resetsStack, PXR_NS::UsdTimeCode::Default()));
    EXPECT_NEAR(2., matrix.ExtractTranslation()[1], 1e-9);
}

TEST_F(USDVolumeTest, RowsFollowTheGrids)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    for (const char* row : { "density", "temperature", "velocity" }) {
        KnobBoolPtr toggle = getKnob<KnobBool>(node, std::string(row) + kUSDVolumeGridToggleSuffix);
        KnobStringPtr fieldName = getKnob<KnobString>(node, std::string(row) + kUSDVolumeGridFieldNameSuffix);
        ASSERT_TRUE(bool(toggle)) << row;
        ASSERT_TRUE(bool(fieldName)) << row;
        EXPECT_TRUE(toggle->getValue());
        EXPECT_EQ(std::string(row), fieldName->getValue());
    }
    EXPECT_EQ(std::string("Density Grid"), getKnob<KnobBool>(node, "densityGrid")->getLabel());
    EXPECT_EQ(std::string("Density Field Name"), getKnob<KnobString>(node, "densityFieldName")->getLabel());
}

TEST_F(USDVolumeTest, ToggledOffGridIsNotBound)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    setRow(node, "velocity", false);
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ((std::vector<std::string> { "density", "temperature" }), fieldNames(volume));
    EXPECT_FALSE(bool(stage->GetPrimAtPath(volume.GetPath().AppendChild(PXR_NS::TfToken("velocity")))));
}

TEST_F(USDVolumeTest, AllGridsOffAuthorsAVolumeWithoutFields)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    for (const char* row : { "density", "temperature", "velocity" }) {
        setRow(node, row, false);
    }
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_TRUE(fieldNames(volume).empty());
    EXPECT_FALSE(volume.GetAttribute(PXR_NS::TfToken("extent")).HasAuthoredValue());
}

TEST_F(USDVolumeTest, RenamedFieldKeepsTheGridName)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    setFieldName(node, "temperature", "heat");
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ((std::vector<std::string> { "density", "heat", "velocity" }), fieldNames(volume));
    const std::vector<PXR_NS::SdfPath> targets = fieldTargets(volume, "heat");
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ(std::string("temperature"), attributeValue<PXR_NS::TfToken>(stage->GetPrimAtPath(targets[0]), "fieldName").GetString());
}

TEST_F(USDVolumeTest, DuplicateAndInvalidGridNames)
{
    NodePtr node = createVolume(kGrids);
    ASSERT_TRUE(bool(node));
    for (const char* row : { "density", "density2", "temperature", "heatMap", "cd" }) {
        EXPECT_TRUE(bool(getKnob<KnobBool>(node, std::string(row) + kUSDVolumeGridToggleSuffix))) << row;
    }
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ((std::vector<std::string> { "Cd", "density", "density2", "heat_map", "temperature" }), fieldNames(volume));

    const auto asset = [&](const char* field) {
        const std::vector<PXR_NS::SdfPath> targets = fieldTargets(volume, field);
        EXPECT_EQ(1u, targets.size()) << field;

        return targets.empty() ? PXR_NS::UsdPrim() : stage->GetPrimAtPath(targets[0]);
    };
    const PXR_NS::UsdPrim first = asset("density");
    const PXR_NS::UsdPrim second = asset("density2");
    EXPECT_EQ(std::string("density"), attributeValue<PXR_NS::TfToken>(first, "fieldName").GetString());
    EXPECT_EQ(0, attributeValue<int>(first, "fieldIndex"));
    EXPECT_EQ(std::string("density"), attributeValue<PXR_NS::TfToken>(second, "fieldName").GetString());
    EXPECT_EQ(1, attributeValue<int>(second, "fieldIndex"));
    EXPECT_FALSE(asset("temperature").GetAttribute(PXR_NS::TfToken("fieldIndex")).HasAuthoredValue());

    const PXR_NS::UsdPrim heatMap = asset("heat_map");
    EXPECT_EQ(std::string("heat_map"), heatMap.GetName().GetString());
    EXPECT_EQ(std::string("heat map"), attributeValue<PXR_NS::TfToken>(heatMap, "fieldName").GetString());
    EXPECT_EQ(std::string("levelSet"), attributeValue<PXR_NS::TfToken>(heatMap, "fieldClass").GetString());

    const PXR_NS::UsdPrim cd = asset("Cd");
    EXPECT_EQ(std::string("float3"), attributeValue<PXR_NS::TfToken>(cd, "fieldDataType").GetString());
    EXPECT_EQ(std::string("None"), attributeValue<PXR_NS::TfToken>(cd, "vectorDataRoleHint").GetString());
}

TEST_F(USDVolumeTest, CollidingFieldNamesAreMadeDistinct)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    setFieldName(node, "temperature", "density");
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ((std::vector<std::string> { "density", "density_2", "velocity" }), fieldNames(volume));
}

TEST_F(USDVolumeTest, FileChangeKeepsTheRowsOfGridsStillThere)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    setRow(node, "density", false);
    setFieldName(node, "temperature", "heat");
    setFieldName(node, "velocity", "vel");
    KnobBoolPtr velocityGrid = getKnob<KnobBool>(node, "velocityGrid");
    KnobStringPtr velocityFieldName = getKnob<KnobString>(node, "velocityFieldName");
    ASSERT_TRUE(bool(velocityGrid));
    ASSERT_TRUE(bool(velocityFieldName));

    setFile(node, kGrids);
    KnobBoolPtr density = getKnob<KnobBool>(node, "densityGrid");
    KnobStringPtr temperature = getKnob<KnobString>(node, "temperatureFieldName");
    ASSERT_TRUE(bool(density));
    ASSERT_TRUE(bool(temperature));
    EXPECT_FALSE(density->getValue());
    EXPECT_FALSE(density->getIsSecret());
    EXPECT_EQ(std::string("heat"), temperature->getValue());
    // The file has no velocity grid: its row is hidden, the same knobs keeping their values.
    EXPECT_TRUE(velocityGrid == getKnob<KnobBool>(node, "velocityGrid"));
    EXPECT_TRUE(velocityFieldName == getKnob<KnobString>(node, "velocityFieldName"));
    EXPECT_TRUE(velocityGrid->getIsSecret());
    EXPECT_TRUE(velocityFieldName->getIsSecret());
    EXPECT_EQ(std::string("vel"), velocityFieldName->getValue());
    KnobStringPtr cd = getKnob<KnobString>(node, "cdFieldName");
    ASSERT_TRUE(bool(cd));
    EXPECT_EQ(std::string("Cd"), cd->getValue());
    EXPECT_TRUE(getKnob<KnobBool>(node, "density2Grid")->getValue());
    {
        const PXR_NS::UsdStageRefPtr stage = compose(node);
        const PXR_NS::UsdPrim volume = volumeOf(stage, node);
        ASSERT_TRUE(bool(volume));
        EXPECT_EQ((std::vector<std::string> { "Cd", "density2", "heat", "heat_map" }), fieldNames(volume));
    }

    setFile(node, kSphere1);
    EXPECT_TRUE(velocityFieldName == getKnob<KnobString>(node, "velocityFieldName"));
    EXPECT_FALSE(velocityGrid->getIsSecret());
    EXPECT_FALSE(velocityFieldName->getIsSecret());
    EXPECT_EQ(std::string("vel"), velocityFieldName->getValue());
    ASSERT_TRUE(bool(getKnob<KnobBool>(node, "cdGrid")));
    EXPECT_TRUE(getKnob<KnobBool>(node, "cdGrid")->getIsSecret());
    const PXR_NS::UsdStageRefPtr stage = compose(node);
    const PXR_NS::UsdPrim volume = volumeOf(stage, node);
    ASSERT_TRUE(bool(volume));
    EXPECT_EQ((std::vector<std::string> { "heat", "vel" }), fieldNames(volume));
}

TEST_F(USDVolumeTest, FailedReadKeepsTheRowsAndReportsTheFile)
{
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    setFieldName(node, "temperature", "heat");
    const std::string savedList = gridListOf(node);
    ASSERT_FALSE(savedList.empty());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString garbage = tmp.path() + QString::fromUtf8("/garbage.vdb");
    {
        QFile file(garbage);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("not an OpenVDB file");
    }
    const std::string missing = tmp.path().toStdString() + "/missing.vdb";
    const std::string emptySequence = tmp.path().toStdString() + "/none.####.vdb";

    for (const std::string& path : { missing, garbage.toStdString(), emptySequence }) {
        setFile(node, path);
        for (const char* row : { "density", "temperature", "velocity" }) {
            KnobBoolPtr toggle = getKnob<KnobBool>(node, std::string(row) + kUSDVolumeGridToggleSuffix);
            ASSERT_TRUE(bool(toggle)) << path << " " << row;
            EXPECT_FALSE(toggle->getIsSecret()) << path << " " << row;
        }
        EXPECT_EQ(std::string("heat"), getKnob<KnobString>(node, "temperatureFieldName")->getValue()) << path;
        EXPECT_EQ(savedList, gridListOf(node)) << path;
        int type = -1;
        const std::string message = persistentMessage(node, &type);
        EXPECT_EQ((int)eMessageTypeError, type) << path;
        const std::string name = QFileInfo(QString::fromStdString(path)).fileName().toStdString();
        EXPECT_NE(std::string::npos, message.find(name)) << path << ": " << message;
    }

    setFile(node, kSphere1);
    int type = -1;
    EXPECT_TRUE(persistentMessage(node, &type).empty());
    EXPECT_EQ(savedList, gridListOf(node));
}

TEST_F(USDVolumeTest, HiddenRowsSurviveSaveAndLoad)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createVolume(kSphere1);
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    setRow(node, "velocity", false);
    setFieldName(node, "velocity", "vel");
    setFile(node, kGrids);
    ASSERT_TRUE(getKnob<KnobBool>(node, "velocityGrid")->getIsSecret());

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("hidden.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    node.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    waitForListing(loaded);
    KnobBoolPtr velocity = getKnob<KnobBool>(loaded, "velocityGrid");
    ASSERT_TRUE(bool(velocity));
    EXPECT_TRUE(velocity->getIsSecret());
    EXPECT_FALSE(getKnob<KnobBool>(loaded, "cdGrid")->getIsSecret());

    setFile(loaded, kSphere1);
    EXPECT_FALSE(velocity->getIsSecret());
    EXPECT_FALSE(velocity->getValue());
    EXPECT_EQ(std::string("vel"), getKnob<KnobString>(loaded, "velocityFieldName")->getValue());
    EXPECT_TRUE(getKnob<KnobBool>(loaded, "cdGrid")->getIsSecret());
}

TEST_F(USDVolumeTest, RowsSurviveSaveAndLoadWithoutTheFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString copy = tmp.path() + QString::fromUtf8("/volume.vdb");
    ASSERT_TRUE(QFile::copy(QString::fromUtf8(kSphere1), copy));

    NodePtr node = createVolume(copy.toStdString());
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    setRow(node, "temperature", false);
    setFieldName(node, "velocity", "vel");

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("volume.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    node.reset();
    project->reset(false, true);
    // Loading builds the rows from the project alone.
    ASSERT_TRUE(QFile::remove(copy));
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    waitForListing(loaded);
    KnobBoolPtr density = getKnob<KnobBool>(loaded, "densityGrid");
    KnobBoolPtr temperature = getKnob<KnobBool>(loaded, "temperatureGrid");
    KnobStringPtr velocity = getKnob<KnobString>(loaded, "velocityFieldName");
    ASSERT_TRUE(bool(density));
    ASSERT_TRUE(bool(temperature));
    ASSERT_TRUE(bool(velocity));
    EXPECT_TRUE(density->getValue());
    EXPECT_FALSE(temperature->getValue());
    EXPECT_EQ(std::string("vel"), velocity->getValue());
}

TEST_F(USDVolumeTest, SequenceAuthorsTimeSamplesForEachMode)
{
    setProjectRange(0, 4);
    NodePtr node = createVolume(kSphereSequence);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr before = getKnob<KnobChoice>(node, "beforeFirstFrame");
    KnobChoicePtr after = getKnob<KnobChoice>(node, "afterLastFrame");
    ASSERT_TRUE(bool(before));
    ASSERT_TRUE(bool(after));
    EXPECT_EQ(1, getKnob<KnobInt>(node, "firstFrame")->getValue());
    EXPECT_EQ(2, getKnob<KnobInt>(node, "lastFrame")->getValue());

    const ReadTimeDomain::BeforeAfter modes[] = { ReadTimeDomain::eBeforeAfterHold, ReadTimeDomain::eBeforeAfterLoop, ReadTimeDomain::eBeforeAfterBounce, ReadTimeDomain::eBeforeAfterBlack };
    for (ReadTimeDomain::BeforeAfter mode : modes) {
        before->setValue((int)mode, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        after->setValue((int)mode, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        const PXR_NS::UsdStageRefPtr stage = compose(node);
        const PXR_NS::UsdPrim volume = volumeOf(stage, node);
        ASSERT_TRUE(bool(volume)) << (int)mode;
        const PXR_NS::UsdPrim density = stage->GetPrimAtPath(volume.GetPath().AppendChild(PXR_NS::TfToken("density")));
        ASSERT_TRUE(bool(density)) << (int)mode;
        const PXR_NS::UsdAttribute visibility = volume.GetAttribute(PXR_NS::TfToken("visibility"));

        for (int frame = 0; frame <= 4; ++frame) {
            const PXR_NS::UsdTimeCode time(frame);
            const ReadTimeDomain::RangeTime mapped = ReadTimeDomain::mapIntoRange(frame, 1, 2, mode, mode);
            PXR_NS::TfToken visible = PXR_NS::UsdGeomTokens->inherited;
            if (visibility) {
                visibility.Get(&visible, time);
            }
            if (mapped.kind != ReadTimeDomain::RangeTime::eWithin) {
                EXPECT_EQ(ReadTimeDomain::eBeforeAfterBlack, mode);
                EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visible) << "frame " << frame;
                continue;
            }
            const int fileFrame = (int)std::floor(mapped.time + 0.5);
            EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visible) << "mode " << (int)mode << " frame " << frame;
            EXPECT_EQ(sequenceFile(fileFrame), attributeValue<PXR_NS::SdfAssetPath>(density, "filePath", time).GetAssetPath())
                << "mode " << (int)mode << " frame " << frame;
            // The sphere is left of the origin on frame 1 and right of it on frame 2.
            const PXR_NS::VtVec3fArray extent = attributeValue<PXR_NS::VtVec3fArray>(volume, "extent", time);
            ASSERT_EQ(2u, extent.size());
            EXPECT_EQ(fileFrame == 1, extent[0][0] + extent[1][0] < 0.f) << "mode " << (int)mode << " frame " << frame;
        }
        if (mode == ReadTimeDomain::eBeforeAfterHold) {
            EXPECT_EQ(sequenceFile(1), attributeValue<PXR_NS::SdfAssetPath>(density, "filePath", PXR_NS::UsdTimeCode(0.)).GetAssetPath());
            EXPECT_EQ(sequenceFile(2), attributeValue<PXR_NS::SdfAssetPath>(density, "filePath", PXR_NS::UsdTimeCode(4.)).GetAssetPath());
            EXPECT_FALSE(visibility && visibility.HasAuthoredValue());
        }
        if (mode == ReadTimeDomain::eBeforeAfterLoop) {
            EXPECT_EQ(sequenceFile(1), attributeValue<PXR_NS::SdfAssetPath>(density, "filePath", PXR_NS::UsdTimeCode(3.)).GetAssetPath());
        }
    }
}

TEST_F(USDVolumeTest, SequenceGridsDifferBetweenFrames)
{
    setProjectRange(1, 2);
    NodePtr node = createVolume(kMixedSequence);
    ASSERT_TRUE(bool(node));
    for (const char* row : { "density", "temperature", "velocity" }) {
        KnobBoolPtr toggle = getKnob<KnobBool>(node, std::string(row) + kUSDVolumeGridToggleSuffix);
        ASSERT_TRUE(bool(toggle)) << row;
        EXPECT_FALSE(toggle->getIsSecret()) << row;
    }

    const struct {
        double frame;
        const char* missingGrid;
    } frames[] = { { 1., "velocity" }, { 2., "temperature" } };
    for (const auto& expected : frames) {
        const PXR_NS::UsdStageRefPtr stage = compose(node, expected.frame);
        const PXR_NS::UsdPrim volume = volumeOf(stage, node);
        ASSERT_TRUE(bool(volume)) << expected.frame;
        EXPECT_EQ((std::vector<std::string> { "density", "temperature", "velocity" }), fieldNames(volume));
        const PXR_NS::UsdPrim missing = stage->GetPrimAtPath(volume.GetPath().AppendChild(PXR_NS::TfToken(expected.missingGrid)));
        ASSERT_TRUE(bool(missing)) << expected.missingGrid;
        const PXR_NS::UsdTimeCode time(expected.frame);
        EXPECT_EQ(sequenceFile((int)expected.frame, "volume-mixed"), attributeValue<PXR_NS::SdfAssetPath>(missing, "filePath", time).GetAssetPath())
            << expected.missingGrid;

        int type = -1;
        const std::string message = persistentMessage(node, &type);
        EXPECT_EQ((int)eMessageTypeWarning, type) << expected.frame << ": " << message;
        EXPECT_NE(std::string::npos, message.find(std::string("\"") + expected.missingGrid + "\"")) << message;
    }
}

TEST_F(USDVolumeTest, MissingFrameIsAnError)
{
    setProjectRange(1, 3);
    NodePtr node = createVolume(kSphereSequence);
    ASSERT_TRUE(bool(node));
    KnobIntPtr lastFrame = getKnob<KnobInt>(node, "lastFrame");
    ASSERT_TRUE(bool(lastFrame));
    lastFrame->setValue(3, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

    ScenePayload payload;
    std::string error;
    EXPECT_TRUE(evaluate(node, 2., &payload, &error)) << error;
    error.clear();
    EXPECT_FALSE(evaluate(node, 3., &payload, &error));
    EXPECT_NE(std::string::npos, error.find("volume-sphere.0003.vdb")) << error;
}

TEST_F(USDVolumeTest, AfterLastFrameErrorFailsPastTheSequence)
{
    setProjectRange(1, 3);
    NodePtr node = createVolume(kSphereSequence);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr after = getKnob<KnobChoice>(node, "afterLastFrame");
    ASSERT_TRUE(bool(after));
    after->setValue((int)ReadTimeDomain::eBeforeAfterError, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

    ScenePayload payload;
    std::string error;
    EXPECT_TRUE(evaluate(node, 2., &payload, &error)) << error;
    EXPECT_FALSE(evaluate(node, 3., &payload, &error));
}

TEST_F(USDVolumeTest, GridListRoundTrips)
{
    std::vector<USDVolume::GridEntry> grids(3);
    grids[0].grid.name = "density";
    grids[0].grid.valueType = "float";
    grids[0].grid.gridClass = "fog volume";
    grids[1].grid.name = "density";
    grids[1].occurrence = 1;
    grids[1].present = false;
    grids[2].grid.name = "odd\tname\\with\nbreaks";
    grids[2].grid.valueType = "vec3s";
    grids[2].grid.vectorType = "contravariant relative";
    const std::vector<USDVolume::GridEntry> decoded = USDVolume::decodeGridList(USDVolume::encodeGridList(grids));
    ASSERT_EQ(grids.size(), decoded.size());
    for (std::size_t i = 0; i < grids.size(); ++i) {
        EXPECT_EQ(grids[i].grid.name, decoded[i].grid.name);
        EXPECT_EQ(grids[i].grid.valueType, decoded[i].grid.valueType);
        EXPECT_EQ(grids[i].grid.gridClass, decoded[i].grid.gridClass);
        EXPECT_EQ(grids[i].grid.vectorType, decoded[i].grid.vectorType);
        EXPECT_EQ(grids[i].occurrence, decoded[i].occurrence);
        EXPECT_EQ(grids[i].present, decoded[i].present);
    }
    EXPECT_EQ((std::vector<std::string> { "density", "density2", "oddNameWithBreaks" }), USDVolume::getRowNames(decoded));
    EXPECT_TRUE(USDVolume::decodeGridList(std::string()).empty());
}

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

#include <Python.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <list>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>
#include <QThread>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDModifyPointInstances.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
template <typename KnobType>
std::shared_ptr<KnobType>
knobOf(const NodePtr& node,
       const char* name)
{
    std::shared_ptr<KnobType> knob = std::dynamic_pointer_cast<KnobType>(node->getKnobByName(name));
    EXPECT_TRUE(knob != nullptr) << name;

    return knob;
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    if (KnobStringBasePtr knob = knobOf<KnobStringBase>(node, name)) {
        knob->setValue(value);
    }
}

void
setChoice(const NodePtr& node,
          const char* name,
          const char* id)
{
    if (std::shared_ptr<KnobChoice> knob = knobOf<KnobChoice>(node, name)) {
        knob->setValueFromID(id, 0);
    }
}

void
setVector(const NodePtr& node,
          const char* name,
          double x,
          double y,
          double z)
{
    if (std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, name)) {
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
        knob->setValue(z, ViewSpec::all(), 2);
    }
}

bool
isEnabled(const NodePtr& node,
          const char* name)
{
    const KnobIPtr knob = node->getKnobByName(name);
    EXPECT_TRUE(knob != nullptr) << name;

    return knob && knob->isEnabled(0);
}

// inst has authored ids, many has none.
const char* const kScene = "def Xform \"World\"\n{\n"
                           "    def PointInstancer \"inst\"\n    {\n"
                           "        rel prototypes = </World/Ball>\n"
                           "        int[] protoIndices = [0, 0, 0, 0, 0]\n"
                           "        int64[] ids = [5, 6, 7, 8, 9]\n"
                           "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0)]\n"
                           "        vector3f[] velocities = [(1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0)]\n"
                           "    }\n"
                           "    def PointInstancer \"many\"\n    {\n"
                           "        rel prototypes = </World/Ball>\n"
                           "        int[] protoIndices = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]\n"
                           "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0), "
                           "(5, 0, 0), (6, 0, 0), (7, 0, 0), (8, 0, 0), (9, 0, 0)]\n"
                           "    }\n"
                           "    def Sphere \"Ball\"\n    {\n    }\n"
                           "}\n";

std::pair<int, std::string>
messageOf(const NodePtr& node)
{
    if (!node->hasPersistentMessage()) {
        return std::make_pair(-1, std::string());
    }
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return std::make_pair(type, message.toStdString());
}

PXR_NS::UsdGeomPointInstancer
instancerOf(const PXR_NS::UsdStageRefPtr& stage,
            const char* path)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(instancer)) << path;

    return instancer;
}

PXR_NS::VtVec3fArray
positionsOf(const PXR_NS::UsdStageRefPtr& stage,
            const char* path)
{
    PXR_NS::VtVec3fArray positions;
    if (const PXR_NS::UsdGeomPointInstancer instancer = instancerOf(stage, path)) {
        instancer.GetPositionsAttr().Get(&positions, PXR_NS::UsdTimeCode(1.));
    }

    return positions;
}
} // anonymous namespace

class USDModifyPointInstancesTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        std::error_code ignored;
        for (const std::filesystem::path& file : _files) {
            std::filesystem::remove(file, ignored);
        }

        BaseTest::TearDown();
    }

    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_modify_point_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(node != nullptr);
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(file != nullptr);
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    NodePtr modify(const NodePtr& input)
    {
        setProjectRange(1, 1);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMODIFYPOINTINSTANCES));

        EXPECT_TRUE(node != nullptr);
        if (node) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    void setProjectRange(int first,
                         int last)
    {
        const std::shared_ptr<KnobInt> range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        EXPECT_TRUE(range != nullptr);
        if (range) {
            range->setValues(first, last, ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
        }
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        EXPECT_TRUE(bool(stage));

        return stage;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDModifyPointInstancesTest, KnobsHaveTheirDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMODIFYPOINTINSTANCES));
    ASSERT_TRUE(node != nullptr);

    const struct {
        const char* name;
        const char* label;
        const char* defaultId;
    } choices[] = {
        { kUSDModifyPointInstancesParamModifyUsing, "Modify Using", "recordedEdits" },
        { kUSDModifyPointInstancesParamTransformModifyUsing, "Transform Modify Using", "global" },
        { kUSDModifyPointInstancesParamTransformOrder, "Transform Order", "srt" },
        { kUSDModifyPointInstancesParamRotateOrder, "Rotate Order", "XYZ" },
        { kUSDModifyPointInstancesParamPruneMethod, "Prune Method", "doNothing" },
        { kUSDModifyPointInstancesParamDeleteKeyPrune, "Delete Key Prune", "hide" },
    };
    for (const auto& choice : choices) {
        const std::shared_ptr<KnobChoice> knob = knobOf<KnobChoice>(node, choice.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(choice.label, knob->getLabel());
        EXPECT_EQ(choice.defaultId, knob->getActiveEntry().id);
    }
    const struct {
        const char* name;
        const char* label;
        bool value;
    } bools[] = {
        { kUSDModifyPointInstancesParamUseImportFrame, "Use Import Frame", false },
        { kUSDModifyPointInstancesParamAddDuplicates, "Add Duplicates", false },
        { kUSDModifyPointInstancesParamSkipValidation, "Skip Validation", false },
        { kUSDModifyPointInstancesParamEnableTransform, "Enable Transform", true },
        { kUSDModifyPointInstancesParamMatchByID, "Match By ID", false },
    };
    for (const auto& entry : bools) {
        const std::shared_ptr<KnobBool> knob = knobOf<KnobBool>(node, entry.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(entry.label, knob->getLabel());
        EXPECT_EQ(entry.value, knob->getValue());
    }
    const struct {
        const char* name;
        const char* label;
        int dimensions;
        double value;
    } doubles[] = {
        { kUSDModifyPointInstancesParamImportFrame, "Import Frame", 1, 1. },
        { kUSDModifyPointInstancesParamTranslate, "Translate", 3, 0. },
        { kUSDModifyPointInstancesParamRotate, "Rotate", 3, 0. },
        { kUSDModifyPointInstancesParamScale, "Scale", 3, 1. },
        { kUSDModifyPointInstancesParamShear, "Shear", 3, 0. },
        { kUSDModifyPointInstancesParamUniformScale, "Uniform Scale", 1, 1. },
        { kUSDModifyPointInstancesParamPivotTranslate, "Pivot Translate", 3, 0. },
        { kUSDModifyPointInstancesParamPivotRotate, "Pivot Rotate", 3, 0. },
    };
    for (const auto& entry : doubles) {
        const std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, entry.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(entry.label, knob->getLabel());
        ASSERT_EQ(entry.dimensions, knob->getDimension());
        for (int d = 0; d < entry.dimensions; ++d) {
            EXPECT_EQ(entry.value, knob->getValue(d)) << entry.name;
        }
    }
    const struct {
        const char* name;
        const char* label;
    } strings[] = {
        { kUSDModifyPointInstancesParamInstances, "Instances" },
        { kUSDModifyPointInstancesParamInstancer, "Instancer" },
        { kUSDModifyPointInstancesParamGroup, "Group" },
        { kUSDModifyPointInstancesParamSnippet, "Snippet" },
        { kUSDModifyPointInstancesParamTransformGroup, "Transform Group" },
    };
    for (const auto& entry : strings) {
        const std::shared_ptr<KnobString> knob = knobOf<KnobString>(node, entry.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(entry.label, knob->getLabel());
        EXPECT_EQ(std::string(), knob->getValue());
    }
    const struct {
        const char* name;
        const char* label;
    } buttons[] = {
        { kUSDModifyPointInstancesParamMoveCentroidToOrigin, "Move Centroid To Origin" },
        { kUSDModifyPointInstancesParamMovePivotToCentroid, "Move Pivot To Centroid" },
        { kUSDModifyPointInstancesParamMatchPivotToInstance, "Match Pivot To Instance" },
        { kUSDModifyPointInstancesParamGetProperties, "Get Properties" },
        { kUSDModifyPointInstancesParamGetPropertiesFromGeometry, "Get Properties From Geometry" },
    };
    for (const auto& entry : buttons) {
        const std::shared_ptr<KnobButton> knob = knobOf<KnobButton>(node, entry.name);
        ASSERT_TRUE(knob != nullptr);
        EXPECT_EQ(entry.label, knob->getLabel());
    }
    const std::shared_ptr<KnobInt> prune = knobOf<KnobInt>(node, kUSDModifyPointInstancesParamPrune);
    ASSERT_TRUE(prune != nullptr);
    EXPECT_EQ("Prune", prune->getLabel());
    EXPECT_EQ(1, prune->getValue());
    const std::shared_ptr<KnobRowTable> properties = knobOf<KnobRowTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);
    EXPECT_EQ("Properties", properties->getLabel());
    const std::vector<std::string> tags = { "enable", "name", "type", "modifyUsing", "useSnippet", "snippet", "value" };
    ASSERT_EQ((int)tags.size(), properties->getColumnsCount());
    for (int col = 0; col < (int)tags.size(); ++col) {
        EXPECT_EQ(tags[col], properties->getColumnTag(col)) << col;
    }
    std::vector<std::string> types;
    for (const ChoiceOption& option : properties->getColumnChoices(2)) {
        types.push_back(option.id);
    }
    for (const char* type : { "half", "uint", "uint64", "uchar", "matrix2d", "matrix3d", "matrix4d", "quatd", "asset" }) {
        EXPECT_TRUE(std::find(types.begin(), types.end(), type) != types.end()) << type;
    }

    // Recorded Edits uses none of the uniform transform controls; Prune waits for Hide or Delete.
    EXPECT_FALSE(isEnabled(node, kUSDModifyPointInstancesParamTranslate));
    EXPECT_FALSE(isEnabled(node, kUSDModifyPointInstancesParamPrune));
    EXPECT_FALSE(isEnabled(node, kUSDModifyPointInstancesParamImportFrame));
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    setChoice(node, kUSDModifyPointInstancesParamPruneMethod, "hide");
    EXPECT_TRUE(isEnabled(node, kUSDModifyPointInstancesParamTranslate));
    EXPECT_TRUE(isEnabled(node, kUSDModifyPointInstancesParamPrune));
}

TEST_F(USDModifyPointInstancesTest, UniformTranslateMovesOnlyTheSelectedInstances)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/many<0-4>");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    setVector(node, kUSDModifyPointInstancesParamTranslate, 1., 0., 0.);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/many");
    ASSERT_EQ(10u, positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const float expected = (float)i + ((i < 5) ? 1.f : 0.f);
        EXPECT_FLOAT_EQ(expected, positions[i][0]) << i;
        EXPECT_FLOAT_EQ(0.f, positions[i][1]) << i;
    }
    PXR_NS::VtIntArray protoIndices;
    instancerOf(stage, "/World/many").GetProtoIndicesAttr().Get(&protoIndices, PXR_NS::UsdTimeCode(1.));
    EXPECT_EQ(10u, protoIndices.size());
}

TEST_F(USDModifyPointInstancesTest, UniformRotateTurnsVelocitiesWithTheInstances)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst<1>");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    setVector(node, kUSDModifyPointInstancesParamRotate, 0., 0., 90.);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, positions.size());
    EXPECT_NEAR(0., positions[1][0], 1e-5);
    EXPECT_NEAR(1., positions[1][1], 1e-5);
    PXR_NS::VtVec3fArray velocities;
    instancerOf(stage, "/World/inst").GetVelocitiesAttr().Get(&velocities, PXR_NS::UsdTimeCode(1.));
    ASSERT_EQ(5u, velocities.size());
    EXPECT_NEAR(0., velocities[1][0], 1e-5);
    EXPECT_NEAR(1., velocities[1][1], 1e-5);
    EXPECT_NEAR(1., velocities[0][0], 1e-5);
}

TEST_F(USDModifyPointInstancesTest, ExternalGeometryPlacesInstancesMatchedByID)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    NodePtr wrangle = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOWRANGLE));
    ASSERT_TRUE(card != nullptr);
    ASSERT_TRUE(wrangle != nullptr);
    ASSERT_TRUE(wrangle->connectInput(card, 0));
    // The card's four points carry the ids of instances 1 to 4.
    setString(wrangle, kGeoWrangleParamSnippet, "i@id = @ptnum + 6;\n@P = {10, 2, 0};\n@P.x += @ptnum;\n");
    ASSERT_TRUE(node->connectInput(wrangle, 1));
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst<*>");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "externalGeometry");
    if (std::shared_ptr<KnobBool> matchByID = knobOf<KnobBool>(node, kUSDModifyPointInstancesParamMatchByID)) {
        matchByID->setValue(true);
    }

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, positions.size());
    EXPECT_FLOAT_EQ(0.f, positions[0][0]);
    EXPECT_FLOAT_EQ(0.f, positions[0][1]);
    for (std::size_t i = 1; i < 5; ++i) {
        EXPECT_FLOAT_EQ(10.f + (float)(i - 1), positions[i][0]) << i;
        EXPECT_FLOAT_EQ(2.f, positions[i][1]) << i;
    }
}

TEST_F(USDModifyPointInstancesTest, PropertyRowSetsAPrimvarOnTheSelection)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/many<2 7>");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    const std::shared_ptr<KnobRowTable> properties = knobOf<KnobRowTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);
    std::list<std::vector<std::string>> table;
    table.push_back({ "on", "Cd", "color3f", "global", "off", "", "1 0 0" });
    properties->setTable(table);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/many"))).GetPrimvar(PXR_NS::TfToken("Cd"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->vertex, primvar.GetInterpolation());
    PXR_NS::VtVec3fArray colours;
    ASSERT_TRUE(primvar.Get(&colours, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(10u, colours.size());
    for (std::size_t i = 0; i < colours.size(); ++i) {
        const float expected = ((i == 2) || (i == 7)) ? 1.f : 0.f;
        EXPECT_FLOAT_EQ(expected, colours[i][0]) << i;
        EXPECT_FLOAT_EQ(0.f, colours[i][1]) << i;
    }
}

TEST_F(USDModifyPointInstancesTest, HalfAndMatrixPropertyRowsAuthorTheirTypes)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/many<2 7>");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    const std::shared_ptr<KnobRowTable> properties = knobOf<KnobRowTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);
    std::list<std::vector<std::string>> table;
    table.push_back({ "on", "weight", "half", "global", "off", "", "0.5" });
    table.push_back({ "on", "frame", "matrix4d", "global", "off", "", "1 0 0 0 0 1 0 0 0 0 1 0 3 4 5 1" });
    properties->setTable(table);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NE((int)eMessageTypeError, messageOf(node).first) << messageOf(node).second;
    const PXR_NS::UsdGeomPrimvarsAPI primvars(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/many")));

    const PXR_NS::UsdGeomPrimvar weight = primvars.GetPrimvar(PXR_NS::TfToken("weight"));
    ASSERT_TRUE(bool(weight));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->HalfArray, weight.GetTypeName());
    PXR_NS::VtHalfArray weights;
    ASSERT_TRUE(weight.Get(&weights, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(10u, weights.size());
    for (std::size_t i = 0; i < weights.size(); ++i) {
        const float expected = ((i == 2) || (i == 7)) ? 0.5f : 0.f;
        EXPECT_FLOAT_EQ(expected, static_cast<float>(weights[i])) << i;
    }

    const PXR_NS::UsdGeomPrimvar frame = primvars.GetPrimvar(PXR_NS::TfToken("frame"));
    ASSERT_TRUE(bool(frame));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Matrix4dArray, frame.GetTypeName());
    PXR_NS::VtMatrix4dArray frames;
    ASSERT_TRUE(frame.Get(&frames, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(10u, frames.size());
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const bool selected = (i == 2) || (i == 7);
        EXPECT_DOUBLE_EQ(selected ? 3. : 0., frames[i][3][0]) << i;
        EXPECT_DOUBLE_EQ(selected ? 4. : 0., frames[i][3][1]) << i;
        EXPECT_DOUBLE_EQ(selected ? 5. : 0., frames[i][3][2]) << i;
        EXPECT_DOUBLE_EQ(1., frames[i][0][0]) << i;
        EXPECT_DOUBLE_EQ(1., frames[i][3][3]) << i;
    }
}

TEST_F(USDModifyPointInstancesTest, EachPropertyRowRunsItsOwnSnippet)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "uniformValues");
    const std::shared_ptr<KnobRowTable> properties = knobOf<KnobRowTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);
    std::list<std::vector<std::string>> table;
    table.push_back({ "on", "doubled", "float", "global", "on", "@value = @id * 2;", "0" });
    table.push_back({ "on", "fixed", "float", "global", "off", "@value = 99;", "3" });
    properties->setTable(table);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NE((int)eMessageTypeError, messageOf(node).first) << messageOf(node).second;
    const PXR_NS::UsdGeomPrimvarsAPI primvars(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    PXR_NS::VtFloatArray doubled;
    PXR_NS::VtFloatArray fixed;
    const PXR_NS::UsdGeomPrimvar doubledPrimvar = primvars.GetPrimvar(PXR_NS::TfToken("doubled"));
    const PXR_NS::UsdGeomPrimvar fixedPrimvar = primvars.GetPrimvar(PXR_NS::TfToken("fixed"));
    ASSERT_TRUE(bool(doubledPrimvar));
    ASSERT_TRUE(bool(fixedPrimvar));
    ASSERT_TRUE(doubledPrimvar.Get(&doubled, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(fixedPrimvar.Get(&fixed, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(5u, doubled.size());
    ASSERT_EQ(5u, fixed.size());
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_FLOAT_EQ(2.f * (float)(5 + i), doubled[i]) << i;
        EXPECT_FLOAT_EQ(3.f, fixed[i]) << i;
    }
}

TEST_F(USDModifyPointInstancesTest, PruneHideAuthorsInvisibleIds)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst<1 3>");
    setChoice(node, kUSDModifyPointInstancesParamPruneMethod, "hide");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    PXR_NS::VtInt64Array invisible;
    instancerOf(stage, "/World/inst").GetInvisibleIdsAttr().Get(&invisible, PXR_NS::UsdTimeCode(1.));
    std::vector<std::int64_t> ids(invisible.cbegin(), invisible.cend());
    std::sort(ids.begin(), ids.end());
    EXPECT_EQ((std::vector<std::int64_t> { 6, 8 }), ids);
    EXPECT_EQ(5u, positionsOf(stage, "/World/inst").size());
}

TEST_F(USDModifyPointInstancesTest, PruneDeleteKeepsEveryArrayInStep)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst<0 2>");
    setChoice(node, kUSDModifyPointInstancesParamPruneMethod, "delete");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer = instancerOf(stage, "/World/inst");
    PXR_NS::VtIntArray protoIndices;
    PXR_NS::VtInt64Array ids;
    PXR_NS::VtVec3fArray velocities;
    instancer.GetProtoIndicesAttr().Get(&protoIndices, PXR_NS::UsdTimeCode(1.));
    instancer.GetIdsAttr().Get(&ids, PXR_NS::UsdTimeCode(1.));
    instancer.GetVelocitiesAttr().Get(&velocities, PXR_NS::UsdTimeCode(1.));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/inst");
    EXPECT_EQ(3u, protoIndices.size());
    EXPECT_EQ(3u, velocities.size());
    ASSERT_EQ(3u, ids.size());
    ASSERT_EQ(3u, positions.size());
    EXPECT_EQ(6, ids[0]);
    EXPECT_EQ(8, ids[1]);
    EXPECT_EQ(9, ids[2]);
    EXPECT_FLOAT_EQ(1.f, positions[0][0]);
    EXPECT_FLOAT_EQ(3.f, positions[1][0]);
    EXPECT_FLOAT_EQ(4.f, positions[2][0]);
}

TEST_F(USDModifyPointInstancesTest, SnippetRaisesEachInstanceByItsID)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "snippet");
    setString(node, kUSDModifyPointInstancesParamSnippet, "@P.y += @id * 0.1;");
    EXPECT_TRUE(isEnabled(node, kUSDModifyPointInstancesParamSnippet));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NE((int)eMessageTypeError, messageOf(node).first) << messageOf(node).second;
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        EXPECT_NEAR((double)i, positions[i][0], 1e-5) << i;
        EXPECT_NEAR(0.1 * (double)(5 + i), positions[i][1], 1e-5) << i;
    }
}

namespace {
USDModifyPointInstances*
editorOf(const NodePtr& node)
{
    USDModifyPointInstances* editor = node ? dynamic_cast<USDModifyPointInstances*>(node->getEffectInstance().get()) : nullptr;
    EXPECT_TRUE(editor != nullptr);

    return editor;
}

std::array<double, 16>
translation(double x,
            double y,
            double z)
{
    return { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., x, y, z, 1. };
}
} // anonymous namespace

TEST_F(USDModifyPointInstancesTest, RecordedEditsRoundTripThroughTheirText)
{
    std::vector<USDModifyPointInstances::RecordedEdit> edits(3);
    edits[0].instancer = "/World/inst";
    edits[0].key = 7;
    edits[0].delta = translation(0.1, -2.5, 1e-9);
    edits[0].prune = USDModifyPointInstances::eRecordedPruneHide;
    edits[1].instancer = "/World/inst";
    edits[1].key = 7;
    edits[1].duplicate = true;
    edits[1].delta = { 0., 1., 0., 0., -1. / 3., 0., 0., 0., 0., 0., 2., 0., 4., 5., 6., 1. };
    edits[2].instancer = "/World/many";
    edits[2].key = 123456789012345;
    edits[2].prune = USDModifyPointInstances::eRecordedPruneDelete;

    const std::string text = USDModifyPointInstances::encodeRecordedEdits(edits);
    std::size_t unreadable = 99;
    const std::vector<USDModifyPointInstances::RecordedEdit> decoded = USDModifyPointInstances::decodeRecordedEdits(text, &unreadable);
    EXPECT_EQ(0u, unreadable);
    ASSERT_EQ(edits.size(), decoded.size());
    for (std::size_t i = 0; i < edits.size(); ++i) {
        EXPECT_EQ(edits[i].instancer, decoded[i].instancer) << i;
        EXPECT_EQ(edits[i].key, decoded[i].key) << i;
        EXPECT_EQ(edits[i].duplicate, decoded[i].duplicate) << i;
        EXPECT_EQ(edits[i].prune, decoded[i].prune) << i;
        for (int k = 0; k < 16; ++k) {
            EXPECT_EQ(edits[i].delta[k], decoded[i].delta[k]) << i << " " << k;
        }
    }
    EXPECT_EQ(text, USDModifyPointInstances::encodeRecordedEdits(decoded));

    USDModifyPointInstances::decodeRecordedEdits("not a row;" + text + ";/World/inst x m - 1", &unreadable);
    EXPECT_EQ(2u, unreadable);

    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamRecordedEdits, text);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    EXPECT_EQ(3u, editor->getRecordedEdits().size());
}

TEST_F(USDModifyPointInstancesTest, ApplyInstanceDeltasMovesOnlyTheGivenInstances)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/many", { 2, 5, 7 }, { translation(2., 0., 0.), translation(2., 0., 0.), translation(2., 0., 0.) }));
    // A second move of the same instance composes with the first, in the same row.
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/many", { 7 }, { translation(0., 1., 0.) }));
    EXPECT_EQ(3u, editor->getRecordedEdits().size());

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NE((int)eMessageTypeError, messageOf(node).first) << messageOf(node).second;
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/many");
    ASSERT_EQ(10u, positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const bool moved = (i == 2) || (i == 5) || (i == 7);
        EXPECT_NEAR((double)i + (moved ? 2. : 0.), positions[i][0], 1e-5) << i;
        EXPECT_NEAR((i == 7) ? 1. : 0., positions[i][1], 1e-5) << i;
    }
    const PXR_NS::VtVec3fArray untouched = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, untouched.size());
    EXPECT_FLOAT_EQ(1.f, untouched[1][0]);
}

TEST_F(USDModifyPointInstancesTest, ApplyInstanceDeltasRecordsCopiesAndPrunes)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    USDModifyPointInstances::InstanceDelta copy;
    copy.key = 3;
    copy.kind = USDModifyPointInstances::eInstanceDeltaDuplicate;
    copy.delta = translation(0., 0., 5.);
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/many", std::vector<USDModifyPointInstances::InstanceDelta> { copy }));
    USDModifyPointInstances::InstanceDelta prune;
    prune.key = 6;
    prune.kind = USDModifyPointInstances::eInstanceDeltaPrune;
    prune.prune = USDModifyPointInstances::eRecordedPruneHide;
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/inst", std::vector<USDModifyPointInstances::InstanceDelta> { prune }));
    const KnobBoolPtr addDuplicates = knobOf<KnobBool>(node, kUSDModifyPointInstancesParamAddDuplicates);
    ASSERT_TRUE(addDuplicates != nullptr);
    EXPECT_TRUE(addDuplicates->getValue());
    EXPECT_EQ((int)USDModifyPointInstances::ePruneMethodRecordedEdits, (int)editor->getPruneMethod());

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/many");
    ASSERT_EQ(11u, positions.size());
    EXPECT_NEAR(3., positions[10][0], 1e-5);
    EXPECT_NEAR(5., positions[10][2], 1e-5);
    EXPECT_NEAR(0., positions[3][2], 1e-5);
    std::int64_t key = 0;
    int copyOf = -1;
    ASSERT_TRUE(editor->resolveOutputInstance("/World/many", 10, &key, &copyOf));
    EXPECT_EQ(3, key);
    EXPECT_EQ(0, copyOf);
    PXR_NS::VtInt64Array invisible;
    instancerOf(stage, "/World/inst").GetInvisibleIdsAttr().Get(&invisible, PXR_NS::UsdTimeCode(1.));
    EXPECT_EQ((std::vector<std::int64_t> { 6 }), std::vector<std::int64_t>(invisible.cbegin(), invisible.cend()));

    // Pruning the copy removes it.
    USDModifyPointInstances::InstanceDelta pruneCopy;
    pruneCopy.key = 3;
    pruneCopy.copy = 0;
    pruneCopy.kind = USDModifyPointInstances::eInstanceDeltaPrune;
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/many", std::vector<USDModifyPointInstances::InstanceDelta> { pruneCopy }));
    EXPECT_EQ(10u, positionsOf(composed(node), "/World/many").size());
}

TEST_F(USDModifyPointInstancesTest, RecordedEditsKeyedByIdFollowTheirInstanceThroughAReorder)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/inst", { 7 }, { translation(0., 10., 0.) }));

    std::string reordered = kScene;
    const std::string ids = "int64[] ids = [5, 6, 7, 8, 9]";
    const std::string positions = "point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0)]";
    reordered.replace(reordered.find(ids), ids.size(), "int64[] ids = [7, 9, 5, 8, 6]");
    reordered.replace(reordered.find(positions), positions.size(), "point3f[] positions = [(2, 0, 0), (4, 0, 0), (0, 0, 0), (3, 0, 0), (1, 0, 0)]");
    NodePtr other = readUsda(reordered);
    ASSERT_TRUE(other != nullptr);
    ASSERT_TRUE(node->replaceInput(other, 0));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    PXR_NS::VtInt64Array outIds;
    instancerOf(stage, "/World/inst").GetIdsAttr().Get(&outIds, PXR_NS::UsdTimeCode(1.));
    const PXR_NS::VtVec3fArray moved = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, outIds.size());
    ASSERT_EQ(5u, moved.size());
    for (std::size_t i = 0; i < moved.size(); ++i) {
        EXPECT_NEAR((outIds[i] == 7) ? 10. : 0., moved[i][1], 1e-5) << outIds[i];
        EXPECT_NEAR((double)(outIds[i] - 5), moved[i][0], 1e-5) << outIds[i];
    }
}

TEST_F(USDModifyPointInstancesTest, RecordedEditsOnMissingIndicesWarnAndAreKept)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/many", { 1, 42 }, { translation(1., 0., 0.), translation(1., 0., 0.) }));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::pair<int, std::string> message = messageOf(node);
    EXPECT_EQ((int)eMessageTypeWarning, message.first) << message.second;
    EXPECT_NE(std::string::npos, message.second.find("they are kept")) << message.second;
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/many");
    ASSERT_EQ(10u, positions.size());
    EXPECT_NEAR(2., positions[1][0], 1e-5);
    const KnobStringPtr knob = editor->getRecordedEditsKnob();
    ASSERT_TRUE(knob != nullptr);
    EXPECT_NE(std::string::npos, knob->getValue().find("/World/many 42 m")) << knob->getValue();
}

TEST_F(USDModifyPointInstancesTest, SnippetWritesThatAreNotWrittenBackWarn)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");
    setChoice(node, kUSDModifyPointInstancesParamModifyUsing, "snippet");
    setString(node, kUSDModifyPointInstancesParamSnippet, "i@id = 99;\n@P.y += 1;\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::pair<int, std::string> message = messageOf(node);
    EXPECT_EQ((int)eMessageTypeWarning, message.first) << message.second;
    EXPECT_NE(std::string::npos, message.second.find("@id")) << message.second;
    EXPECT_EQ(std::string::npos, message.second.find("@P")) << message.second;
    PXR_NS::VtInt64Array ids;
    instancerOf(stage, "/World/inst").GetIdsAttr().Get(&ids, PXR_NS::UsdTimeCode(1.));
    EXPECT_EQ((std::vector<std::int64_t> { 5, 6, 7, 8, 9 }), std::vector<std::int64_t>(ids.cbegin(), ids.cend()));
    const PXR_NS::VtVec3fArray positions = positionsOf(stage, "/World/inst");
    ASSERT_EQ(5u, positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        EXPECT_NEAR(1., positions[i][1], 1e-5) << i;
    }
}

TEST_F(USDModifyPointInstancesTest, DeleteKeyPrunesKeepDeletingOnceTheMethodIsRecordedEdits)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    setChoice(node, kUSDModifyPointInstancesParamPruneMethod, "delete");
    EXPECT_EQ((int)USDModifyPointInstances::eRecordedPruneDelete, (int)editor->getDeleteKeyPrune());

    for (std::int64_t key : { 5, 6 }) {
        USDModifyPointInstances::InstanceDelta prune;
        prune.key = key;
        prune.kind = USDModifyPointInstances::eInstanceDeltaPrune;
        prune.prune = editor->getDeleteKeyPrune();
        EXPECT_TRUE(editor->applyInstanceDeltas("/World/inst", std::vector<USDModifyPointInstances::InstanceDelta> { prune })) << key;
        EXPECT_EQ((int)USDModifyPointInstances::ePruneMethodRecordedEdits, (int)editor->getPruneMethod()) << key;
        EXPECT_EQ((int)USDModifyPointInstances::eRecordedPruneDelete, (int)editor->getDeleteKeyPrune()) << key;
    }
    const KnobStringPtr knob = editor->getRecordedEditsKnob();
    ASSERT_TRUE(knob != nullptr);
    const std::vector<USDModifyPointInstances::RecordedEdit> edits = USDModifyPointInstances::decodeRecordedEdits(knob->getValue());
    ASSERT_EQ(2u, edits.size()) << knob->getValue();
    for (const USDModifyPointInstances::RecordedEdit& edit : edits) {
        EXPECT_EQ((int)USDModifyPointInstances::eRecordedPruneDelete, (int)edit.prune) << edit.key;
    }
    EXPECT_EQ(3u, positionsOf(composed(node), "/World/inst").size());
}

TEST_F(USDModifyPointInstancesTest, DeleteKeyPrunesKeepHidingOnceTheMethodIsRecordedEdits)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    EXPECT_EQ((int)USDModifyPointInstances::eRecordedPruneHide, (int)editor->getDeleteKeyPrune());
    USDModifyPointInstances::InstanceDelta prune;
    prune.key = 5;
    prune.kind = USDModifyPointInstances::eInstanceDeltaPrune;
    prune.prune = editor->getDeleteKeyPrune();
    EXPECT_TRUE(editor->applyInstanceDeltas("/World/inst", std::vector<USDModifyPointInstances::InstanceDelta> { prune }));
    EXPECT_EQ((int)USDModifyPointInstances::ePruneMethodRecordedEdits, (int)editor->getPruneMethod());
    EXPECT_EQ((int)USDModifyPointInstances::eRecordedPruneHide, (int)editor->getDeleteKeyPrune());
}

TEST_F(USDModifyPointInstancesTest, CentroidButtonsSetThePivotFromABackgroundRead)
{
    NodePtr node = modify(readUsda(kScene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");

    const std::shared_ptr<SceneMenuJob> job = editor->startSelectionAction(USDModifyPointInstances::eSelectionActionMoveCentroidToOrigin);
    ASSERT_TRUE(job != nullptr);
    job->wait();
    EXPECT_TRUE(editor->applySelectionAction(USDModifyPointInstances::eSelectionActionMoveCentroidToOrigin, job));
    EXPECT_FALSE(editor->applySelectionAction(USDModifyPointInstances::eSelectionActionMoveCentroidToOrigin, job));
    const KnobDoublePtr pivot = knobOf<KnobDouble>(node, kUSDModifyPointInstancesParamPivotTranslate);
    const KnobDoublePtr translate = knobOf<KnobDouble>(node, kUSDModifyPointInstancesParamTranslate);
    ASSERT_TRUE(pivot != nullptr);
    ASSERT_TRUE(translate != nullptr);
    EXPECT_NEAR(2., pivot->getValue(0), 1e-9);
    EXPECT_NEAR(0., pivot->getValue(1), 1e-9);
    EXPECT_NEAR(-2., translate->getValue(0), 1e-9);
    EXPECT_NEAR(0., translate->getValue(1), 1e-9);

    setString(node, kUSDModifyPointInstancesParamInstances, "/World/nothing");
    const std::shared_ptr<SceneMenuJob> empty = editor->startSelectionAction(USDModifyPointInstances::eSelectionActionMovePivotToCentroid);
    ASSERT_TRUE(empty != nullptr);
    empty->wait();
    EXPECT_TRUE(editor->applySelectionAction(USDModifyPointInstances::eSelectionActionMovePivotToCentroid, empty));
    EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first) << messageOf(node).second;
    EXPECT_NEAR(2., pivot->getValue(0), 1e-9);
}

TEST_F(USDModifyPointInstancesTest, GetPropertiesTakesTheFirstSelectedInstancesValues)
{
    std::string scene = kScene;
    const std::string velocities = "vector3f[] velocities = [(1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0)]\n";
    scene.insert(scene.find(velocities) + velocities.size(),
                 "        float[] primvars:weight = [7, 8, 9, 10, 11] (\n            interpolation = \"vertex\"\n        )\n");
    NodePtr node = modify(readUsda(scene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");

    const std::shared_ptr<SceneMenuJob> job = editor->startSelectionAction(USDModifyPointInstances::eSelectionActionGetProperties);
    ASSERT_TRUE(job != nullptr);
    job->wait();
    EXPECT_TRUE(editor->applySelectionAction(USDModifyPointInstances::eSelectionActionGetProperties, job));
    const std::shared_ptr<KnobTable> properties = knobOf<KnobTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);
    std::list<std::vector<std::string>> table;
    properties->getTable(&table);
    bool found = false;
    for (const std::vector<std::string>& row : table) {
        if ((row.size() > 6) && (row[1] == "weight")) {
            found = true;
            EXPECT_EQ("float", row[2]);
            EXPECT_EQ("7", row[6]);
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(USDModifyPointInstancesTest, OnlyARenamedRowTakesTheTypeOfItsName)
{
    std::string scene = kScene;
    const std::string velocities = "vector3f[] velocities = [(1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0), (1, 0, 0)]\n";
    scene.insert(scene.find(velocities) + velocities.size(),
                 "        float[] primvars:weight = [7, 8, 9, 10, 11] (\n            interpolation = \"vertex\"\n        )\n");
    NodePtr node = modify(readUsda(scene));
    ASSERT_TRUE(node != nullptr);
    USDModifyPointInstances* editor = editorOf(node);
    ASSERT_TRUE(editor != nullptr);
    setString(node, kUSDModifyPointInstancesParamInstances, "/World/inst");
    const std::shared_ptr<KnobTable> properties = knobOf<KnobTable>(node, kUSDModifyPointInstancesParamProperties);
    ASSERT_TRUE(properties != nullptr);

    const std::shared_ptr<SceneMenuJob> job = editor->refreshPropertyMenu();
    ASSERT_TRUE(job != nullptr);
    job->wait();
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (properties->getColumnSuggestions(1).empty() && (std::chrono::steady_clock::now() < deadline)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    ASSERT_FALSE(properties->getColumnSuggestions(1).empty());

    const auto typeOf = [&properties](std::size_t at) {
        std::list<std::vector<std::string>> table;
        properties->getTable(&table);
        std::list<std::vector<std::string>>::const_iterator row = table.begin();
        for (std::size_t i = 0; (i < at) && (row != table.end()); ++i) {
            ++row;
        }

        return ((row != table.end()) && (row->size() > 2)) ? (*row)[2] : std::string();
    };
    properties->setTable({ { "on", "weight", "int", "global", "off", "", "1" } });
    EXPECT_EQ("int", typeOf(0));
    properties->setTable({ { "on", "other", "int", "global", "off", "", "1" } });
    properties->setTable({ { "on", "weight", "int", "global", "off", "", "1" } });
    EXPECT_EQ("float", typeOf(0));
    properties->setTable({ { "on", "weight", "float", "global", "off", "", "1" }, { "on", "weight", "int", "global", "off", "", "1" } });
    EXPECT_EQ("float", typeOf(0));
    EXPECT_EQ("int", typeOf(1));
}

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
#include <atomic>
#include <filesystem>
#include <fstream>
#include <list>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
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
    table.push_back({ "on", "Cd", "color3f", "global", "off", "1 0 0" });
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

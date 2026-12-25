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

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoFile.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRetimeInstances.h"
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
    EXPECT_TRUE(bool(knob)) << name;

    return knob;
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    if (std::shared_ptr<KnobString> knob = knobOf<KnobString>(node, name)) {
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
setDouble(const NodePtr& node,
          const char* name,
          double value)
{
    if (std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, name)) {
        knob->setValue(value);
    }
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    if (std::shared_ptr<KnobBool> knob = knobOf<KnobBool>(node, name)) {
        knob->setValue(value);
    }
}

void
setInt(const NodePtr& node,
       const char* name,
       int value)
{
    if (std::shared_ptr<KnobInt> knob = knobOf<KnobInt>(node, name)) {
        knob->setValue(value);
    }
}

// An instancer of count instances of /World/Proto, which is animated when animated is set.
std::string
sceneOf(int count,
        bool animated)
{
    std::ostringstream text;
    text << "def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n        rel prototypes = </World/Proto>\n        int[] protoIndices = [";
    for (int i = 0; i < count; ++i) {
        text << (i ? ", 0" : "0");
    }
    text << "]\n        point3f[] positions = [";
    for (int i = 0; i < count; ++i) {
        text << (i ? ", " : "") << "(" << i << ", 0, 0)";
    }
    text << "]\n    }\n";
    if (animated) {
        text << "    def Xform \"Proto\"\n    {\n"
             << "        double3 xformOp:translate.timeSamples = {\n            -20: (-20, 0, 0),\n            20: (20, 0, 0),\n        }\n"
             << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
             << "        def Sphere \"Ball\"\n        {\n        }\n    }\n";
    } else {
        text << "    def Sphere \"Proto\"\n    {\n    }\n";
    }
    text << "}\n";

    return text.str();
}

PXR_NS::VtIntArray
protoIndicesOf(const PXR_NS::UsdStageRefPtr& stage,
               double time)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    EXPECT_TRUE(bool(instancer));
    PXR_NS::VtIntArray indices;
    if (instancer) {
        instancer.GetProtoIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(time));
    }

    return indices;
}

PXR_NS::SdfPathVector
prototypesOf(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    PXR_NS::SdfPathVector targets;
    if (instancer) {
        instancer.GetPrototypesRel().GetTargets(&targets);
    }

    return targets;
}

// The x translation the prototype of instance index of /World/inst shows at time.
double
prototypeXOf(const PXR_NS::UsdStageRefPtr& stage,
             std::size_t index,
             double time)
{
    const PXR_NS::VtIntArray indices = protoIndicesOf(stage, time);
    const PXR_NS::SdfPathVector prototypes = prototypesOf(stage);
    EXPECT_LT(index, indices.size());
    if (index >= indices.size()) {
        return std::nan("");
    }
    const int prototype = indices[index];
    EXPECT_TRUE((prototype >= 0) && ((std::size_t)prototype < prototypes.size()));
    if ((prototype < 0) || ((std::size_t)prototype >= prototypes.size())) {
        return std::nan("");
    }
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(prototypes[(std::size_t)prototype]));
    EXPECT_TRUE(bool(xformable));
    PXR_NS::GfMatrix4d transform(1.);
    bool resets = false;
    if (!xformable || !xformable.GetLocalTransformation(&transform, &resets, PXR_NS::UsdTimeCode(time))) {
        return std::nan("");
    }

    return transform.ExtractTranslation()[0];
}

// The x of element index of the vector array attribute name of /World/inst at time.
template <typename Vec>
double
elementXOf(const PXR_NS::UsdStageRefPtr& stage,
           const char* name,
           std::size_t index,
           double time)
{
    const PXR_NS::UsdAttribute attribute = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).GetAttribute(PXR_NS::TfToken(name));
    PXR_NS::VtArray<Vec> values;
    EXPECT_TRUE(attribute && attribute.Get(&values, PXR_NS::UsdTimeCode(time))) << name;
    EXPECT_LT(index, values.size()) << name;
    if (index >= values.size()) {
        return std::nan("");
    }

    return values[index][0];
}

std::vector<double>
timeSamplesOf(const PXR_NS::UsdStageRefPtr& stage,
              const char* path,
              const char* name)
{
    std::vector<double> times;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    EXPECT_TRUE(bool(prim)) << path;
    if (prim) {
        prim.GetAttribute(PXR_NS::TfToken(name)).GetTimeSamples(&times);
    }

    return times;
}

// Points with a frameoffset attribute, and an id attribute when ids is not empty.
GeoDetail
pointsOf(const std::vector<float>& offsets,
         const std::vector<float>& ids)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)offsets.size());
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, double(i), 0., 0.);
    }
    GeoAttributeDesc offsetDesc;
    offsetDesc.name = "frameoffset";
    GeoAttribute& offsetAttribute = b.addAttribute(eGeoAttribClassPoint, offsetDesc);
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        offsetAttribute.set<float>((std::size_t)(first + (GeoOffset)i), offsets[i]);
    }
    if (!ids.empty()) {
        GeoAttributeDesc idDesc;
        idDesc.name = "id";
        GeoAttribute& idAttribute = b.addAttribute(eGeoAttribClassPoint, idDesc);
        for (std::size_t i = 0; i < ids.size(); ++i) {
            idAttribute.set<float>((std::size_t)(first + (GeoOffset)i), ids[i]);
        }
    }

    return b.finish();
}

// An instancer of two instances of the animated /World/Proto, with ids when ids is set.
std::string
twoInstancesOf(const char* ids)
{
    std::ostringstream text;
    text << "def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n        rel prototypes = </World/Proto>\n"
         << "        int[] protoIndices = [0, 0]\n        point3f[] positions = [(0, 0, 0), (1, 0, 0)]\n";
    if (ids) {
        text << "        int64[] ids = " << ids << "\n";
    }
    text << "    }\n    def Xform \"Proto\"\n    {\n"
         << "        double3 xformOp:translate.timeSamples = {\n            -20: (-20, 0, 0),\n            20: (20, 0, 0),\n        }\n"
         << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text.str();
}
} // anonymous namespace

class USDRetimeInstancesTest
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

    // A new temporary file path ending in extension, removed after the test.
    std::string newFile(const std::string& extension)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_retime_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + extension);
        _files.push_back(path);

        return path.string();
    }

    // A USDRead of a file holding body.
    NodePtr readUsda(const std::string& body)
    {
        const std::string path = newFile(".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path);
            }
        }

        return node;
    }

    // A GeoFile reading detail, connected to the External Geometry input of node.
    NodePtr connectGeometry(const NodePtr& node,
                            const GeoDetail& detail)
    {
        const std::string path = newFile(".ngeo");
        geoFileWrite(detail, path);
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOFILE));
        EXPECT_TRUE(bool(reader));
        if (reader) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(reader->getKnobByName(kGeoFileParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path);
            }
            EXPECT_TRUE(node->connectInput(reader, 1));
        }

        return reader;
    }

    NodePtr retime(const NodePtr& input,
                   const std::string& instances)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRETIMEINSTANCES));

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDRetimeInstancesParamInstances, instances);
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    void setProjectRange(int first,
                         int last)
    {
        const std::shared_ptr<KnobInt> range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        EXPECT_TRUE(bool(range));
        if (range) {
            range->setValues(first, last, ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
        }
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), SceneEvaluationContext()), &payload, &error))
            << error;
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        EXPECT_TRUE(bool(stage));

        return stage;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDRetimeInstancesTest, KnobsHaveTheirDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRETIMEINSTANCES));
    ASSERT_TRUE(bool(node));

    const struct {
        const char* name;
        const char* label;
        const char* defaultId;
    } choices[] = {
        { kUSDRetimeInstancesParamType, "Type", "pointInstancer" },
        { kUSDRetimeInstancesParamRetimeUsing, "Retime Using", "internal" },
        { kUSDRetimeInstancesParamRetimeMethod, "Retime Method", "frameOffsetAndTimeScale" },
        { kUSDRetimeInstancesParamFrameOffsetDistribution, "Frame Offset Distribution", "uniform" },
        { kUSDRetimeInstancesParamTimeScaleDistribution, "Time Scale Distribution", "uniform" },
    };
    for (const auto& choice : choices) {
        const std::shared_ptr<KnobChoice> knob = knobOf<KnobChoice>(node, choice.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(choice.label, knob->getLabel());
        EXPECT_EQ(choice.defaultId, knob->getActiveEntry().id);
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
        const char* defaultValue;
    } strings[] = {
        { kUSDRetimeInstancesParamInstances, "Instances", "" },
        { kUSDRetimeInstancesParamInstanceValues, "Instance Values", "" },
        { kUSDRetimeInstancesParamGroup, "Group", "" },
        { kUSDRetimeInstancesParamFrameOffsetAttribute, "Frame Offset Attribute", "frameoffset" },
        { kUSDRetimeInstancesParamFrameOffsetPrimvar, "Frame Offset Primvar", "frameoffset" },
        { kUSDRetimeInstancesParamTimeScaleAttribute, "Time Scale Attribute", "timescale" },
        { kUSDRetimeInstancesParamTimeScalePrimvar, "Time Scale Primvar", "timescale" },
        { kUSDRetimeInstancesParamExplicitFrameAttribute, "Explicit Frame Attribute", "frame" },
        { kUSDRetimeInstancesParamExplicitFramePrimvar, "Explicit Frame Primvar", "frame" },
    };
    for (const auto& string : strings) {
        const std::shared_ptr<KnobString> knob = knobOf<KnobString>(node, string.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(string.label, knob->getLabel());
        EXPECT_EQ(string.defaultValue, knob->getValue());
    }
    const struct {
        const char* name;
        const char* label;
        bool defaultValue;
    } bools[] = {
        { kUSDRetimeInstancesParamMatchById, "Match By ID", false },
        { kUSDRetimeInstancesParamRetimePrototypes, "Retime Prototypes", true },
        { kUSDRetimeInstancesParamRetimeTransforms, "Retime Transforms", false },
        { kUSDRetimeInstancesParamRetimePrimvars, "Retime Primvars", false },
        { kUSDRetimeInstancesParamOnlyAffectRetimed, "Only Affect Retimed", true },
        { kUSDRetimeInstancesParamUseFrameOffset, "Use Frame Offset", true },
        { kUSDRetimeInstancesParamUseTimeScale, "Use Time Scale", false },
    };
    for (const auto& entry : bools) {
        const std::shared_ptr<KnobBool> knob = knobOf<KnobBool>(node, entry.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(entry.label, knob->getLabel());
        EXPECT_EQ(entry.defaultValue, knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
        double defaultValue;
    } doubles[] = {
        { kUSDRetimeInstancesParamEvaluationFrame, "Evaluation Frame", 1. },
        { kUSDRetimeInstancesParamQuantize, "Quantize", 1. },
        { kUSDRetimeInstancesParamGlobalFrameOffset, "Global Frame Offset", 0. },
        { kUSDRetimeInstancesParamFrameOffsetMin, "Frame Offset Min", 0. },
        { kUSDRetimeInstancesParamFrameOffsetMax, "Frame Offset Max", 24. },
        { kUSDRetimeInstancesParamTimeScaleMin, "Time Scale Min", 0.5 },
        { kUSDRetimeInstancesParamTimeScaleMax, "Time Scale Max", 1.5 },
        { kUSDRetimeInstancesParamGlobalTimeScale, "Global Time Scale", 1. },
    };
    for (const auto& entry : doubles) {
        const std::shared_ptr<KnobDouble> knob = knobOf<KnobDouble>(node, entry.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(entry.label, knob->getLabel());
        EXPECT_DOUBLE_EQ(entry.defaultValue, knob->getValue());
    }
    const struct {
        const char* name;
        const char* label;
        int defaultValue;
    } ints[] = {
        { kUSDRetimeInstancesParamFrameOffsetVariations, "Frame Offset Variations", 10 },
        { kUSDRetimeInstancesParamFrameOffsetSeed, "Frame Offset Seed", 0 },
        { kUSDRetimeInstancesParamTimeScaleVariations, "Time Scale Variations", 5 },
        { kUSDRetimeInstancesParamTimeScaleSeed, "Time Scale Seed", 0 },
    };
    for (const auto& entry : ints) {
        const std::shared_ptr<KnobInt> knob = knobOf<KnobInt>(node, entry.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(entry.label, knob->getLabel());
        EXPECT_EQ(entry.defaultValue, knob->getValue());
    }
}

TEST_F(USDRetimeInstancesTest, FrameOffsetShowsAnEarlierFrameOfThePrototype)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(2, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=10\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtIntArray indices = protoIndicesOf(stage, 1.);
    ASSERT_EQ(2u, indices.size());
    EXPECT_EQ(0, indices[1]);
    const PXR_NS::SdfPathVector prototypes = prototypesOf(stage);
    ASSERT_EQ(2u, prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Proto"), prototypes[0]);
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst/RetimedPrototypes/Proto_0"), prototypes[1]);
    ASSERT_EQ(1, indices[0]);

    const PXR_NS::UsdGeomXformable retimed(stage->GetPrimAtPath(prototypes[(std::size_t)indices[0]]));
    ASSERT_TRUE(bool(retimed));
    PXR_NS::GfMatrix4d transform(1.);
    bool resets = false;
    ASSERT_TRUE(retimed.GetLocalTransformation(&transform, &resets, PXR_NS::UsdTimeCode(1.)));
    EXPECT_NEAR(-9., transform.ExtractTranslation()[0], 1e-9);
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst/RetimedPrototypes/Proto_0/Ball"))));
}

TEST_F(USDRetimeInstancesTest, RandomOffsetsShareQuantizedPrototypes)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(1000, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "randomValues");
    setInt(node, kUSDRetimeInstancesParamFrameOffsetVariations, 1000);
    setDouble(node, kUSDRetimeInstancesParamFrameOffsetMin, 0.);
    setDouble(node, kUSDRetimeInstancesParamFrameOffsetMax, 23.);
    setDouble(node, kUSDRetimeInstancesParamQuantize, 1.);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim container = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst/RetimedPrototypes"));
    ASSERT_TRUE(bool(container));
    std::size_t count = 0;
    for (const PXR_NS::UsdPrim& child : container.GetChildren()) {
        (void)child;
        ++count;
    }
    EXPECT_LE(count, 24u);
    EXPECT_GT(count, 1u);
    EXPECT_EQ(prototypesOf(stage).size(), count + 1);

    const PXR_NS::VtIntArray indices = protoIndicesOf(stage, 1.);
    ASSERT_EQ(1000u, indices.size());
    std::set<int> used(indices.begin(), indices.end());
    EXPECT_LE(used.size(), 24u);
}

TEST_F(USDRetimeInstancesTest, StaticPrototypesAreNotRetimed)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(3, false));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "randomValues");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst/RetimedPrototypes"))));
    EXPECT_EQ(1u, prototypesOf(stage).size());
    const PXR_NS::VtIntArray indices = protoIndicesOf(stage, 1.);
    ASSERT_EQ(3u, indices.size());
    for (int index : indices) {
        EXPECT_EQ(0, index);
    }
}

TEST_F(USDRetimeInstancesTest, StaticProtoIndicesAreWrittenOnce)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(2, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=10\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(timeSamplesOf(stage, "/World/inst", "protoIndices").empty());
    const PXR_NS::VtIntArray indices = protoIndicesOf(stage, 12.);
    ASSERT_EQ(2u, indices.size());
    EXPECT_EQ(1, indices[0]);
    EXPECT_EQ(0, indices[1]);
}

TEST_F(USDRetimeInstancesTest, ProtoIndicesAreSampledWhereTheInputChanges)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda("def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n"
                            "        rel prototypes = [</World/Proto>, </World/Still>]\n"
                            "        int[] protoIndices.timeSamples = {\n            1: [0, 1],\n            12: [1, 0],\n        }\n"
                            "        point3f[] positions = [(0, 0, 0), (1, 0, 0)]\n    }\n"
                            "    def Xform \"Proto\"\n    {\n"
                            "        double3 xformOp:translate.timeSamples = {\n            -20: (-20, 0, 0),\n            20: (20, 0, 0),\n        }\n"
                            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                            "    def Sphere \"Still\"\n    {\n    }\n}\n");
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=10\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::vector<double> times = timeSamplesOf(stage, "/World/inst", "protoIndices");
    ASSERT_EQ(2u, times.size());
    EXPECT_DOUBLE_EQ(1., times[0]);
    EXPECT_DOUBLE_EQ(12., times[1]);
    const PXR_NS::VtIntArray first = protoIndicesOf(stage, 1.);
    ASSERT_EQ(2u, first.size());
    EXPECT_EQ(2, first[0]);
    EXPECT_EQ(1, first[1]);
    const PXR_NS::VtIntArray later = protoIndicesOf(stage, 12.);
    ASSERT_EQ(2u, later.size());
    EXPECT_EQ(1, later[0]);
    EXPECT_EQ(0, later[1]);
    EXPECT_NEAR(-9., prototypeXOf(stage, 0, 1.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, PositionsAreSampledOnlyWhereTheyCanChange)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda("def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n"
                            "        rel prototypes = </World/Proto>\n        int[] protoIndices = [0, 0]\n"
                            "        point3f[] positions.timeSamples = {\n            0: [(0, 0, 0), (100, 0, 0)],\n"
                            "            10: [(10, 0, 0), (110, 0, 0)],\n        }\n    }\n"
                            "    def Sphere \"Proto\"\n    {\n    }\n}\n");
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDRetimeInstancesParamRetimeTransforms, true);
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=5\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::vector<double> times = timeSamplesOf(stage, "/World/inst", "positions");
    const std::vector<double> expected = { 1., 5., 10., 15. };
    EXPECT_EQ(expected, times);
    EXPECT_NEAR(2., elementXOf<PXR_NS::GfVec3f>(stage, "positions", 0, 7.), 1e-5);
    EXPECT_NEAR(107., elementXOf<PXR_NS::GfVec3f>(stage, "positions", 1, 7.), 1e-5);
    EXPECT_NEAR(0., elementXOf<PXR_NS::GfVec3f>(stage, "positions", 0, 3.), 1e-5);
    EXPECT_NEAR(10., elementXOf<PXR_NS::GfVec3f>(stage, "positions", 0, 20.), 1e-5);
}

TEST_F(USDRetimeInstancesTest, TimeScaleScalesVelocitiesAndAccelerations)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda("def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n"
                            "        rel prototypes = </World/Proto>\n        int[] protoIndices = [0]\n"
                            "        point3f[] positions.timeSamples = {\n            0: [(0, 0, 0)],\n            10: [(10, 0, 0)],\n        }\n"
                            "        vector3f[] velocities.timeSamples = {\n            0: [(1, 0, 0)],\n            10: [(3, 0, 0)],\n        }\n"
                            "        vector3f[] accelerations = [(4, 0, 0)]\n    }\n"
                            "    def Sphere \"Proto\"\n    {\n    }\n}\n");
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDRetimeInstancesParamRetimeTransforms, true);
    setBool(node, kUSDRetimeInstancesParamUseTimeScale, true);
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> timescale=2\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(5., elementXOf<PXR_NS::GfVec3f>(stage, "positions", 0, 10.), 1e-5);
    EXPECT_NEAR(1., elementXOf<PXR_NS::GfVec3f>(stage, "velocities", 0, 10.), 1e-5);
    EXPECT_NEAR(0.75, elementXOf<PXR_NS::GfVec3f>(stage, "velocities", 0, 5.), 1e-5);
    EXPECT_NEAR(1., elementXOf<PXR_NS::GfVec3f>(stage, "accelerations", 0, 10.), 1e-5);
    EXPECT_TRUE(timeSamplesOf(stage, "/World/inst", "accelerations").empty());
}

TEST_F(USDRetimeInstancesTest, ExplicitFrameHoldsTheFrameItNames)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(2, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeMethod, "explicitFrame");
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frame=5\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(5., prototypeXOf(stage, 0, 1.), 1e-9);
    EXPECT_NEAR(5., prototypeXOf(stage, 0, 10.), 1e-9);
    EXPECT_NEAR(5., prototypeXOf(stage, 0, 24.), 1e-9);
    EXPECT_NEAR(10., prototypeXOf(stage, 1, 10.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, NativeReferenceKeepsTheAssetTimeCodesPerSecond)
{
    setProjectRange(1, 48);
    const std::string asset = newFile(".usda");
    {
        std::ofstream file(asset);
        file << "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n    timeCodesPerSecond = 48\n)\n"
             << "def Xform \"Asset\"\n{\n"
             << "    double3 xformOp:translate.timeSamples = {\n        0: (0, 0, 0),\n        96: (96, 0, 0),\n    }\n"
             << "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n";
    }
    NodePtr read = readUsda("def Xform \"World\"\n{\n    def Xform \"a\" (\n        prepend references = @" + asset + "@\n    )\n    {\n    }\n}\n");
    NodePtr node = retime(read, "/World/a");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamType, "nativeInstances");
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/a frameoffset=10\n");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/a")));
    ASSERT_TRUE(bool(xformable));
    PXR_NS::GfMatrix4d transform(1.);
    bool resets = false;
    ASSERT_TRUE(xformable.GetLocalTransformation(&transform, &resets, PXR_NS::UsdTimeCode(34.)));
    EXPECT_NEAR(48., transform.ExtractTranslation()[0], 1e-9);
}

TEST_F(USDRetimeInstancesTest, ExternalGeometryMatchesByIndex)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(twoInstancesOf("[7, 3]"));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "externalGeometry");
    connectGeometry(node, pointsOf({ 10.f, 0.f }, { 3.f, 7.f }));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(-9., prototypeXOf(stage, 0, 1.), 1e-9);
    EXPECT_NEAR(1., prototypeXOf(stage, 1, 1.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, ExternalGeometryMatchesByTheInstanceIds)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(twoInstancesOf("[7, 3]"));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "externalGeometry");
    setBool(node, kUSDRetimeInstancesParamMatchById, true);
    connectGeometry(node, pointsOf({ 10.f, 0.f }, { 3.f, 7.f }));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(1., prototypeXOf(stage, 0, 1.), 1e-9);
    EXPECT_NEAR(-9., prototypeXOf(stage, 1, 1.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, MatchByIdFallsBackToTheIndexWithoutIds)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(twoInstancesOf(nullptr));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "externalGeometry");
    setBool(node, kUSDRetimeInstancesParamMatchById, true);
    connectGeometry(node, pointsOf({ 10.f, 0.f }, { 0.f, 1.f }));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(-9., prototypeXOf(stage, 0, 1.), 1e-9);
    EXPECT_NEAR(1., prototypeXOf(stage, 1, 1.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, AnUnreadableInstanceValuesLineIsAnError)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(2, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDRetimeInstancesParamInstanceValues, "# offsets\n/World/inst<0> frameoffset=ten\n");

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), SceneEvaluationContext()), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("Line 2 of Instance Values")) << error;
}

TEST_F(USDRetimeInstancesTest, RandomOffsetsFollowTheInstanceIds)
{
    setProjectRange(1, 24);
    const auto offsetOfLast = [this](const char* ids,
                                     int count) {
        std::ostringstream text;
        text << "def Xform \"World\"\n{\n    def PointInstancer \"inst\"\n    {\n        rel prototypes = </World/Proto>\n"
             << "        int[] protoIndices = [" << (count == 3 ? "0, 0, 0" : "0, 0") << "]\n"
             << "        point3f[] positions = [" << (count == 3 ? "(0, 0, 0), (1, 0, 0), (2, 0, 0)" : "(0, 0, 0), (2, 0, 0)") << "]\n"
             << "        int64[] ids = " << ids << "\n    }\n    def Xform \"Proto\"\n    {\n"
             << "        double3 xformOp:translate.timeSamples = {\n            -40: (-40, 0, 0),\n            40: (40, 0, 0),\n        }\n"
             << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
        NodePtr read = readUsda(text.str());
        NodePtr node = retime(read, "/World/inst");
        EXPECT_TRUE(bool(node));
        if (!node) {
            return std::nan("");
        }
        setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "randomValues");
        setInt(node, kUSDRetimeInstancesParamFrameOffsetVariations, 24);
        setDouble(node, kUSDRetimeInstancesParamFrameOffsetMin, 1.);
        setDouble(node, kUSDRetimeInstancesParamFrameOffsetMax, 24.);
        const PXR_NS::UsdStageRefPtr stage = composed(node);
        EXPECT_TRUE(bool(stage));

        return stage ? 1. - prototypeXOf(stage, (std::size_t)count - 1, 1.) : std::nan("");
    };
    const double withAll = offsetOfLast("[10, 11, 12]", 3);
    const double withoutOne = offsetOfLast("[10, 12]", 2);
    EXPECT_GE(withAll, 1.);
    EXPECT_DOUBLE_EQ(withAll, withoutOne);
}

TEST_F(USDRetimeInstancesTest, UnchangedInputsAreNotReadAgain)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(2, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    const std::shared_ptr<USDRetimeInstances> effect = std::dynamic_pointer_cast<USDRetimeInstances>(node->getEffectInstance());
    ASSERT_TRUE(bool(effect));
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=10\n");

    ASSERT_TRUE(bool(composed(node)));
    const U64 first = effect->getReadCount();
    EXPECT_GE(first, 1u);
    ASSERT_TRUE(bool(composed(node)));
    EXPECT_EQ(first, effect->getReadCount());
    setString(node, kUSDRetimeInstancesParamInstanceValues, "/World/inst<0> frameoffset=4\n");
    const PXR_NS::UsdStageRefPtr changed = composed(node);
    ASSERT_TRUE(bool(changed));
    EXPECT_EQ(first + 1, effect->getReadCount());
    EXPECT_NEAR(-3., prototypeXOf(changed, 0, 1.), 1e-9);
}

TEST_F(USDRetimeInstancesTest, AnOutputStaysAsItWasAfterACookAtAnotherFrame)
{
    setProjectRange(1, 24);
    NodePtr read = readUsda(sceneOf(6, true));
    NodePtr node = retime(read, "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDRetimeInstancesParamRetimeUsing, "randomValues");
    setInt(node, kUSDRetimeInstancesParamFrameOffsetVariations, 24);
    setDouble(node, kUSDRetimeInstancesParamFrameOffsetMin, 0.);
    setDouble(node, kUSDRetimeInstancesParamFrameOffsetMax, 23.);

    const auto cook = [&node](double frame,
                              ScenePayload* payload) {
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0), SceneEvaluationContext()), payload, &error))
            << error;
    };
    ScenePayload first;
    cook(1., &first);
    ASSERT_TRUE(first.getImpl() != nullptr);
    const PXR_NS::SdfLayerRefPtr firstLayer = first.getImpl()->top.layer;
    ASSERT_TRUE(bool(firstLayer));
    std::string firstText;
    ASSERT_TRUE(firstLayer->ExportToString(&firstText));
    const PXR_NS::UsdStageRefPtr firstStage = SceneOps::compose(first);
    ASSERT_TRUE(bool(firstStage));
    const PXR_NS::VtIntArray firstIndices = protoIndicesOf(firstStage, 1.);
    ASSERT_EQ(6u, firstIndices.size());
    const std::vector<PXR_NS::SdfPath> firstPrototypes = prototypesOf(firstStage);
    ASSERT_GT(firstPrototypes.size(), 1u);
    std::vector<double> firstX;
    for (std::size_t i = 0; i < firstIndices.size(); ++i) {
        firstX.push_back(prototypeXOf(firstStage, i, 13.));
    }

    ScenePayload second;
    cook(13., &second);
    ASSERT_TRUE(second.getImpl() != nullptr);
    // The output does not depend on the frame, so the second cook hands back the same layer.
    EXPECT_EQ(get_pointer(firstLayer), get_pointer(second.getImpl()->top.layer));
    EXPECT_TRUE(first.isSameStack(second));

    std::string afterText;
    ASSERT_TRUE(firstLayer->ExportToString(&afterText));
    EXPECT_EQ(firstText, afterText);
    EXPECT_FALSE(firstLayer->PermissionToEdit());
    const PXR_NS::UsdPrim container = firstStage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst/RetimedPrototypes"));
    ASSERT_TRUE(container.IsValid());
    EXPECT_EQ(firstIndices, protoIndicesOf(firstStage, 1.));
    EXPECT_EQ(firstPrototypes, prototypesOf(firstStage));
    for (std::size_t i = 0; i < firstIndices.size(); ++i) {
        EXPECT_DOUBLE_EQ(firstX[i], prototypeXOf(firstStage, i, 13.));
    }
}

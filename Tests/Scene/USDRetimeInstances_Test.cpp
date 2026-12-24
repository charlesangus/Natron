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
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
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

    // A USDRead of a file holding body.
    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_retime_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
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

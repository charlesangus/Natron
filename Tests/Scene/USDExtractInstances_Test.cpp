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
#include <atomic>
#include <filesystem>
#include <fstream>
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
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDExtractInstances.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<bool> Mask;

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
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    if (std::shared_ptr<KnobBool> knob = knobOf<KnobBool>(node, name)) {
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

bool
isEnabled(const NodePtr& node,
          const char* name)
{
    const KnobIPtr knob = node->getKnobByName(name);
    EXPECT_TRUE(bool(knob)) << name;

    return knob && knob->isEnabled(0);
}

// Three instances of a sphere, and a second instancer of two.
const char* const kScene = "def Xform \"World\"\n{\n"
                           "    double3 xformOp:translate = (0, 0, 7)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "    def PointInstancer \"inst\"\n    {\n"
                           "        rel prototypes = </World/Ball>\n        int[] protoIndices = [0, 0, 0]\n"
                           "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n    }\n"
                           "    def PointInstancer \"more\"\n    {\n"
                           "        rel prototypes = </World/Ball>\n        int[] protoIndices = [0, 0]\n"
                           "        point3f[] positions = [(0, 5, 0), (1, 5, 0)]\n    }\n"
                           "    def Sphere \"Ball\"\n    {\n    }\n}\n";

// The message on node: its type, or -1 for none, and its text.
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

const std::pair<int, std::string> kNoMessage(-1, std::string());

bool
contains(const std::string& text,
         const char* part)
{
    return text.find(part) != std::string::npos;
}

Mask
maskOf(const PXR_NS::UsdStageRefPtr& stage,
       const char* path)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(instancer)) << path;

    return instancer ? instancer.ComputeMaskAtTime(PXR_NS::UsdTimeCode(1.)) : Mask();
}

bool
hasPrim(const PXR_NS::UsdStageRefPtr& stage,
        const char* path)
{
    return bool(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
}

PXR_NS::GfVec3d
worldTranslation(const PXR_NS::UsdStageRefPtr& stage,
                 const char* path,
                 double time = 1.)
{
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(xformable)) << path;

    return xformable ? xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(time)).ExtractTranslation() : PXR_NS::GfVec3d(0.);
}
} // anonymous namespace

class USDExtractInstancesTest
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
            / ("usd_extract_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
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

    NodePtr extract(const NodePtr& input,
                    const std::string& instances)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEXTRACTINSTANCES));

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDExtractInstancesParamInstances, instances);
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

    static U64 readCountOf(const NodePtr& node)
    {
        const USDExtractInstances* effect = dynamic_cast<const USDExtractInstances*>(node->getEffectInstance().get());
        EXPECT_TRUE(effect != NULL);

        return effect ? effect->getReadCount() : 0;
    }

    static ScenePayload evaluate(const NodePtr& node,
                                 const SceneEvaluationContext& context = SceneEvaluationContext())
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error))
            << error;

        return payload;
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));

        EXPECT_TRUE(bool(stage));

        return stage;
    }

    // The error evaluating node gives, which its message has to repeat.
    static std::string errorOf(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
        EXPECT_EQ((int)eMessageTypeError, messageOf(node).first);

        return messageOf(node).second;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDExtractInstancesTest, KnobsHaveTheirDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEXTRACTINSTANCES));
    ASSERT_TRUE(bool(node));

    const struct {
        const char* name;
        const char* label;
        const char* defaultId;
    } choices[] = {
        { kUSDExtractInstancesParamType, "Type", "pointInstancer" },
        { kUSDExtractInstancesParamPrototype, "Prototype", "fromInstances" },
        { kUSDExtractInstancesParamModifySource, "Modify Source Primitive", "doNotModify" },
        { kUSDExtractInstancesParamSourceMode, "Source Mode", "hide" },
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
        { kUSDExtractInstancesParamInstances, "Instances", "" },
        { kUSDExtractInstancesParamPrimPath, "Primitive Path", "/extracted" },
        { kUSDExtractInstancesParamPrimName, "Primitive Name", "" },
        { kUSDExtractInstancesParamPrototypePrim, "Prototype Primitive", "" },
    };
    for (const auto& string : strings) {
        const std::shared_ptr<KnobString> knob = knobOf<KnobString>(node, string.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(string.label, knob->getLabel());
        EXPECT_EQ(string.defaultValue, knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const struct {
        const char* name;
        const char* label;
        bool defaultValue;
    } bools[] = {
        { kUSDExtractInstancesParamFlattenHierarchy, "Flatten Hierarchy", false },
        { kUSDExtractInstancesParamMakeInstanceable, "Make Instanceable", false },
        { kUSDExtractInstancesParamBindMaterials, "Bind Materials", false },
        { kUSDExtractInstancesParamDeactivateExtractedInstancers, "Deactivate Entirely Extracted Instancers", false },
        { kUSDExtractInstancesParamScalarPrimvars, "Scalar Primvars With Unauthored Element Size", true },
        { kUSDExtractInstancesParamFreezeExtraction, "Freeze Extraction", false },
    };
    for (const auto& toggle : bools) {
        const std::shared_ptr<KnobBool> knob = knobOf<KnobBool>(node, toggle.name);
        ASSERT_TRUE(bool(knob));
        EXPECT_EQ(toggle.label, knob->getLabel());
        EXPECT_EQ(toggle.defaultValue, knob->getValue());
        EXPECT_FALSE(knob->isAnimationEnabled());
    }
    const std::shared_ptr<KnobDouble> frame = knobOf<KnobDouble>(node, kUSDExtractInstancesParamFrame);
    ASSERT_TRUE(bool(frame));
    EXPECT_EQ("Frame", frame->getLabel());
    EXPECT_EQ(1., frame->getValue());
    EXPECT_TRUE(frame->isAnimationEnabled());
}

TEST_F(USDExtractInstancesTest, EnabledKnobsFollowTypePrototypeAndFreezeExtraction)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEXTRACTINSTANCES));
    ASSERT_TRUE(bool(node));

    const char* const always[] = {
        kUSDExtractInstancesParamInstances,
        kUSDExtractInstancesParamPrimPath,
        kUSDExtractInstancesParamPrimName,
        kUSDExtractInstancesParamPrototype,
        kUSDExtractInstancesParamMakeInstanceable,
        kUSDExtractInstancesParamBindMaterials,
        kUSDExtractInstancesParamSourceMode,
        kUSDExtractInstancesParamFreezeExtraction,
    };
    for (const bool native : { false, true }) {
        setChoice(node, kUSDExtractInstancesParamType, native ? "nativeInstances" : "pointInstancer");
        for (const bool existing : { false, true }) {
            setChoice(node, kUSDExtractInstancesParamPrototype, existing ? "fromExistingPrimitives" : "fromInstances");
            EXPECT_EQ(existing, isEnabled(node, kUSDExtractInstancesParamPrototypePrim));
            EXPECT_EQ(existing, isEnabled(node, kUSDExtractInstancesParamModifySource));
            EXPECT_EQ(!native, isEnabled(node, kUSDExtractInstancesParamFlattenHierarchy));
            EXPECT_EQ(!native, isEnabled(node, kUSDExtractInstancesParamDeactivateExtractedInstancers));
            EXPECT_EQ(!native, isEnabled(node, kUSDExtractInstancesParamScalarPrimvars));
            for (const char* name : always) {
                EXPECT_TRUE(isEnabled(node, name)) << name;
            }
        }
    }
    EXPECT_FALSE(isEnabled(node, kUSDExtractInstancesParamFrame));
    setBool(node, kUSDExtractInstancesParamFreezeExtraction, true);
    EXPECT_TRUE(isEnabled(node, kUSDExtractInstancesParamFrame));
}

TEST_F(USDExtractInstancesTest, TheNamedInstancesBecomePrims)
{
    NodePtr node = extract(readUsda(kScene), "/World/inst[0 2]");
    ASSERT_TRUE(bool(node));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(kNoMessage, messageOf(node));
    EXPECT_EQ(Mask({ false, true, false }), maskOf(stage, "/World/inst"));
    EXPECT_FALSE(hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 7.), worldTranslation(stage, "/extracted/inst/instance_0"));
    EXPECT_EQ(PXR_NS::GfVec3d(2., 0., 7.), worldTranslation(stage, "/extracted/inst/instance_2"));
}

TEST_F(USDExtractInstancesTest, SourceModeChoosesHowTheSourceIsRemoved)
{
    NodePtr node = extract(readUsda(kScene), "/World/inst[1]");
    ASSERT_TRUE(bool(node));
    const PXR_NS::SdfPath path("/World/inst");

    const PXR_NS::UsdStageRefPtr hidden = composed(node);
    ASSERT_TRUE(bool(hidden));
    EXPECT_EQ(Mask({ true, false, true }), maskOf(hidden, "/World/inst"));
    EXPECT_FALSE(hidden->GetPrimAtPath(path).HasAuthoredMetadata(PXR_NS::UsdGeomTokens->inactiveIds));

    setChoice(node, kUSDExtractInstancesParamSourceMode, "deactivate");
    const PXR_NS::UsdStageRefPtr deactivated = composed(node);
    ASSERT_TRUE(bool(deactivated));
    EXPECT_EQ(Mask({ true, false, true }), maskOf(deactivated, "/World/inst"));
    EXPECT_TRUE(deactivated->GetPrimAtPath(path).HasAuthoredMetadata(PXR_NS::UsdGeomTokens->inactiveIds));
    EXPECT_FALSE(PXR_NS::UsdGeomPointInstancer(deactivated->GetPrimAtPath(path)).GetInvisibleIdsAttr().HasAuthoredValue());
}

TEST_F(USDExtractInstancesTest, APlainPathOrPatternExtractsWholeInstancers)
{
    NodePtr input = readUsda(kScene);
    NodePtr plain = extract(input, "/World/more");
    NodePtr pattern = extract(input, "/World//");
    ASSERT_TRUE(plain && pattern);

    const PXR_NS::UsdStageRefPtr one = composed(plain);
    ASSERT_TRUE(bool(one));
    EXPECT_EQ(Mask({ false, false }), maskOf(one, "/World/more"));
    EXPECT_TRUE(hasPrim(one, "/extracted/more/instance_1"));
    EXPECT_FALSE(hasPrim(one, "/extracted/inst"));

    const PXR_NS::UsdStageRefPtr both = composed(pattern);
    ASSERT_TRUE(bool(both));
    EXPECT_EQ(Mask({ false, false, false }), maskOf(both, "/World/inst"));
    EXPECT_TRUE(hasPrim(both, "/extracted/more/instance_1"));
    EXPECT_TRUE(hasPrim(both, "/extracted/inst/instance_2"));
}

TEST_F(USDExtractInstancesTest, ExtractedPrimsGoWhereTheKnobsSay)
{
    NodePtr node = extract(readUsda(kScene), "/World/inst[2]");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDExtractInstancesParamPrimPath, "/World/Heroes");
    setString(node, kUSDExtractInstancesParamPrimName, "ball");

    const PXR_NS::UsdStageRefPtr nested = composed(node);
    ASSERT_TRUE(bool(nested));
    EXPECT_EQ(PXR_NS::GfVec3d(2., 0., 7.), worldTranslation(nested, "/World/Heroes/inst/ball_2"));

    setBool(node, kUSDExtractInstancesParamFlattenHierarchy, true);
    const PXR_NS::UsdStageRefPtr flat = composed(node);
    ASSERT_TRUE(bool(flat));
    EXPECT_EQ(PXR_NS::GfVec3d(2., 0., 7.), worldTranslation(flat, "/World/Heroes/ball_2"));
    EXPECT_FALSE(hasPrim(flat, "/World/Heroes/inst"));
}

TEST_F(USDExtractInstancesTest, BadInputIsAnError)
{
    NodePtr node = extract(readUsda(kScene), "/World[0]");
    ASSERT_TRUE(bool(node));
    EXPECT_TRUE(contains(errorOf(node), "/World is not a point instancer"));

    setString(node, kUSDExtractInstancesParamInstances, "/World");
    EXPECT_TRUE(contains(errorOf(node), "/World is not a point instancer"));

    setString(node, kUSDExtractInstancesParamInstances, "/World/inst /World/more");
    setBool(node, kUSDExtractInstancesParamFlattenHierarchy, true);
    EXPECT_TRUE(contains(errorOf(node), "/extracted/instance_0"));

    setBool(node, kUSDExtractInstancesParamFlattenHierarchy, false);
    setString(node, kUSDExtractInstancesParamPrimPath, "/World/inst/new");
    EXPECT_TRUE(contains(errorOf(node), "inside the point instancer /World/inst"));

    setString(node, kUSDExtractInstancesParamPrimPath, "/extracted");
    EXPECT_TRUE(bool(composed(node)));
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDExtractInstancesTest, ExtractingNothingPassesTheInputThrough)
{
    NodePtr input = readUsda(kScene);
    NodePtr node = extract(input, "");
    ASSERT_TRUE(bool(node));
    const ScenePayload upstream = evaluate(input);

    EXPECT_TRUE(evaluate(node).isSameStack(upstream));
    EXPECT_EQ(kNoMessage, messageOf(node));
    for (const char* instances : { "/World/inst[7]", "/Nowhere", "/World/B*" }) {
        setString(node, kUSDExtractInstancesParamInstances, instances);
        EXPECT_TRUE(evaluate(node).isSameStack(upstream)) << instances;
        EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first) << instances;
        EXPECT_TRUE(contains(messageOf(node).second, "passed through unchanged")) << instances;
    }
}

TEST_F(USDExtractInstancesTest, AMissingInstanceIsAWarningBesideTheExtractedOnes)
{
    NodePtr node = extract(readUsda(kScene), "/World/inst[1 7]");
    ASSERT_TRUE(bool(node));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));

    EXPECT_TRUE(hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first);
    EXPECT_TRUE(contains(messageOf(node).second, "7")) << messageOf(node).second;
}

TEST_F(USDExtractInstancesTest, AnUnloadedInstancerIsNotSeenUntilItsPayloadLoads)
{
    NodePtr node = extract(readUsda("def Xform \"World\"\n{\n    def \"Lazy\" (\n        prepend payload = </Lib>\n    )\n    {\n    }\n}\n"
                                    "def Xform \"Lib\"\n{\n    def PointInstancer \"inst\"\n    {\n        rel prototypes = </Lib/Ball>\n"
                                    "        int[] protoIndices = [0, 0]\n        point3f[] positions = [(0, 0, 0), (1, 0, 0)]\n    }\n"
                                    "    def Sphere \"Ball\"\n    {\n    }\n}\n"),
                           "/World/Lazy/inst[1]");
    ASSERT_TRUE(bool(node));
    const SceneLoadSetPtr unloaded = std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>({ { "/World/Lazy", SceneLoadSet::eRuleNone } }));
    const SceneLoadReachPtr reach = std::make_shared<SceneLoadReach>();
    evaluate(node, SceneEvaluationContext(SceneEvaluationContext::makeId(), unloaded, reach));
    EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first);
    const std::vector<std::string> prefixes = reach->getPrefixes();
    EXPECT_EQ(1, std::count(prefixes.begin(), prefixes.end(), "/World/Lazy"));

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslation(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDExtractInstancesTest, AnUnchangedInputIsReadOnce)
{
    NodePtr node = extract(readUsda(kScene), "/World/inst[1]");
    ASSERT_TRUE(bool(node));

    const U64 first = evaluate(node).getContentHash();
    EXPECT_EQ(first, evaluate(node).getContentHash());
    EXPECT_EQ(1u, readCountOf(node));

    setString(node, kUSDExtractInstancesParamInstances, "/World/inst[2]");
    EXPECT_NE(first, evaluate(node).getContentHash());
    EXPECT_EQ(2u, readCountOf(node));
}

namespace {
// Two instances, the second moving up by its frame. The first is gone from frame 3 on.
const char* const kMovingScene = "def PointInstancer \"inst\"\n{\n    rel prototypes = </inst/Ball>\n"
                                 "    int[] protoIndices.timeSamples = {\n        1: [0, 0],\n        3: [0]\n    }\n"
                                 "    int64[] ids.timeSamples = {\n        1: [5, 6],\n        3: [6]\n    }\n"
                                 "    point3f[] positions.timeSamples = {\n        1: [(0, 0, 0), (1, 1, 0)],\n        2: [(0, 0, 0), (1, 2, 0)],\n"
                                 "        3: [(1, 3, 0)],\n        4: [(1, 4, 0)]\n    }\n"
                                 "    def Sphere \"Ball\"\n    {\n    }\n}\n";

bool
isVisible(const PXR_NS::UsdStageRefPtr& stage,
          const char* path,
          double time)
{
    return PXR_NS::UsdGeomImageable(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeVisibility(PXR_NS::UsdTimeCode(time)) != PXR_NS::UsdGeomTokens->invisible;
}
} // anonymous namespace

TEST_F(USDExtractInstancesTest, ExtractedPrimsFollowTheInputOverTheProjectRange)
{
    setProjectRange(1, 3);
    NodePtr node = extract(readUsda(kMovingScene), "/inst");
    ASSERT_TRUE(bool(node));
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));

    for (int frame = 1; frame <= 3; ++frame) {
        EXPECT_EQ(PXR_NS::GfVec3d(1., frame, 0.), worldTranslation(stage, "/extracted/inst/instance_1", frame));
        EXPECT_TRUE(isVisible(stage, "/extracted/inst/instance_1", frame));
        EXPECT_EQ(frame < 3, isVisible(stage, "/extracted/inst/instance_0", frame));
    }

    // The last frame of the project is part of what was read.
    setProjectRange(1, 4);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 4., 0.), worldTranslation(stage, "/extracted/inst/instance_1", 4.));
    EXPECT_EQ(2u, readCountOf(node));
}

TEST_F(USDExtractInstancesTest, FreezingExtractsTheInstancesAsTheyAreAtFrame)
{
    setProjectRange(1, 4);
    NodePtr node = extract(readUsda(kMovingScene), "/inst");
    ASSERT_TRUE(bool(node));
    const std::shared_ptr<KnobDouble> frame = knobOf<KnobDouble>(node, kUSDExtractInstancesParamFrame);
    ASSERT_TRUE(bool(frame));
    setBool(node, kUSDExtractInstancesParamFreezeExtraction, true);
    frame->setValue(2.);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    for (double time : { 1., 3., 4. }) {
        EXPECT_EQ(PXR_NS::GfVec3d(1., 2., 0.), worldTranslation(stage, "/extracted/inst/instance_1", time));
        EXPECT_TRUE(isVisible(stage, "/extracted/inst/instance_0", time));
    }
    EXPECT_FALSE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/extracted/inst/instance_1"))).TransformMightBeTimeVarying());

    frame->setValue(3.);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 3., 0.), worldTranslation(stage, "/extracted/inst/instance_0"));
    EXPECT_FALSE(hasPrim(stage, "/extracted/inst/instance_1"));
}

TEST_F(USDExtractInstancesTest, TogglesReachTheExtractedPrims)
{
    NodePtr node = extract(readUsda("def Material \"Red\"\n{\n}\ndef PointInstancer \"inst\"\n{\n    rel material:binding = </Red>\n    rel prototypes = </inst/Ball>\n"
                                    "    int[] protoIndices = [0, 0]\n    point3f[] positions = [(0, 0, 0), (1, 0, 0)]\n"
                                    "    color3f[] primvars:tint = [(1, 0, 0), (0, 1, 0)] (\n        interpolation = \"vertex\"\n    )\n"
                                    "    def Sphere \"Ball\"\n    {\n    }\n}\n"),
                           "/inst");
    ASSERT_TRUE(bool(node));
    const PXR_NS::SdfPath path("/extracted/inst/instance_1");
    const auto readColor = [&path](const PXR_NS::UsdStageRefPtr& stage) {
        PXR_NS::VtValue value;
        stage->GetPrimAtPath(path).GetAttribute(PXR_NS::TfToken("primvars:tint")).Get(&value);

        return value;
    };
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 1.f, 0.f)), readColor(stage));
    EXPECT_FALSE(bool(PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(path)).ComputeBoundMaterial()));
    EXPECT_FALSE(stage->GetPrimAtPath(path).IsInstanceable());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/inst")).IsActive());

    setBool(node, kUSDExtractInstancesParamScalarPrimvars, false);
    setBool(node, kUSDExtractInstancesParamBindMaterials, true);
    setBool(node, kUSDExtractInstancesParamMakeInstanceable, true);
    setBool(node, kUSDExtractInstancesParamDeactivateExtractedInstancers, true);
    stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f(0.f, 1.f, 0.f))), readColor(stage));
    EXPECT_EQ("/Red", PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(path)).ComputeBoundMaterial().GetPath().GetString());
    EXPECT_TRUE(stage->GetPrimAtPath(path).IsInstanceable());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/inst")).IsActive());
}

TEST_F(USDExtractInstancesTest, AnExistingPrimitiveReplacesTheInstances)
{
    NodePtr node = extract(readUsda(std::string(kScene) + "def Sphere \"Hero\"\n{\n    double radius = 3\n}\n"), "/World/inst[1]");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDExtractInstancesParamPrototype, "fromExistingPrimitives");
    EXPECT_TRUE(contains(errorOf(node), "Prototype Primitive is empty"));
    setString(node, kUSDExtractInstancesParamPrototypePrim, "/Missing");
    EXPECT_TRUE(contains(errorOf(node), "no loaded prim at the Prototype Primitive /Missing"));

    setString(node, kUSDExtractInstancesParamPrototypePrim, "/Hero");
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_EQ(kNoMessage, messageOf(node));
    double radius = 0.;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/extracted/inst/instance_1")).GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(3., radius);
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 7.), worldTranslation(stage, "/extracted/inst/instance_1"));
    EXPECT_TRUE(isVisible(stage, "/Hero", 1.));

    setChoice(node, kUSDExtractInstancesParamModifySource, "hideSourcePrimitive");
    stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/inst/instance_1"));
    EXPECT_FALSE(isVisible(stage, "/Hero", 1.));
    EXPECT_TRUE(isVisible(stage, "/extracted/inst/instance_1", 1.));

    setString(node, kUSDExtractInstancesParamPrimPath, "/Hero/copies");
    EXPECT_TRUE(contains(errorOf(node), "would then hold itself"));
}

namespace {
const char* const kNativeScene = "def Xform \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
                                 "def Xform \"World\"\n{\n    double3 xformOp:translate = (0, 0, 7)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                 "    def Xform \"a\" (\n        instanceable = true\n        references = </Asset>\n    )\n    {\n    }\n"
                                 "    def Xform \"b\" (\n        instanceable = true\n        references = </Asset>\n    )\n    {\n    }\n"
                                 "    def Sphere \"plain\"\n    {\n    }\n}\n";
} // anonymous namespace

TEST_F(USDExtractInstancesTest, NativeInstancesBecomeEditableCopies)
{
    NodePtr input = readUsda(kNativeScene);
    NodePtr node = extract(input, "/World/a /World/plain");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDExtractInstancesParamType, "nativeInstances");
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/a/Geo"));
    EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first);
    EXPECT_TRUE(contains(messageOf(node).second, "not being native instances: /World/plain.")) << messageOf(node).second;
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/extracted/a/Geo")).IsInstanceProxy());
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 7.), worldTranslation(stage, "/extracted/a"));
    EXPECT_TRUE(isVisible(stage, "/extracted/a/Geo", 1.));
    EXPECT_FALSE(isVisible(stage, "/World/a", 1.));
    EXPECT_FALSE(hasPrim(stage, "/extracted/b"));

    // A pattern reaching inside the instances selects no prim there.
    setString(node, kUSDExtractInstancesParamInstances, "/World//");
    setChoice(node, kUSDExtractInstancesParamSourceMode, "deactivate");
    setString(node, kUSDExtractInstancesParamPrimName, "tree");
    stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/tree_1/Geo"));
    EXPECT_FALSE(contains(messageOf(node).second, "Geo")) << messageOf(node).second;
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/a")).IsActive());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/b")).IsActive());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/extracted/tree_0")).IsActive());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/extracted/tree_1")).IsActive());

    const ScenePayload upstream = evaluate(input);
    for (const char* instances : { "/World/plain", "/World/z*", "/Nowhere" }) {
        setString(node, kUSDExtractInstancesParamInstances, instances);
        EXPECT_TRUE(evaluate(node).isSameStack(upstream)) << instances;
        EXPECT_EQ((int)eMessageTypeWarning, messageOf(node).first) << instances;
        EXPECT_TRUE(contains(messageOf(node).second, "passed through unchanged")) << instances;
    }
    setString(node, kUSDExtractInstancesParamInstances, "/World/a/Geo");
    EXPECT_TRUE(contains(errorOf(node), "/World/a/Geo is inside the instance /World/a"));
}

TEST_F(USDExtractInstancesTest, MovingNativeInstancesAreFollowedOverTheProjectRange)
{
    setProjectRange(1, 3);
    NodePtr node = extract(readUsda("def Xform \"Asset\"\n{\n    def Sphere \"Geo\"\n    {\n    }\n}\n"
                                    "def Xform \"World\"\n{\n    double3 xformOp:translate.timeSamples = {\n        1: (1, 0, 0),\n        4: (4, 0, 0)\n    }\n"
                                    "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                    "    def Xform \"a\" (\n        instanceable = true\n        references = </Asset>\n    )\n    {\n    }\n}\n"),
                           "/World/a");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDExtractInstancesParamType, "nativeInstances");
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/a"));
    for (int frame = 1; frame <= 3; ++frame) {
        EXPECT_NEAR(frame, worldTranslation(stage, "/extracted/a", frame)[0], 1e-9);
    }
    setProjectRange(1, 4);
    stage = composed(node);
    ASSERT_TRUE(bool(stage) && hasPrim(stage, "/extracted/a"));
    EXPECT_NEAR(4., worldTranslation(stage, "/extracted/a", 4.)[0], 1e-9);
}

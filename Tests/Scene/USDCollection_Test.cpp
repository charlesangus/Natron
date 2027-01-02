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
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/usd/usd/collectionAPI.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCollection.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// /World/{geoA,geoB}, a sphere and a cube.
const char* const kWorld = "def Xform \"World\"\n{\n"
                           "    def Sphere \"geoA\"\n    {\n    }\n"
                           "    def Cube \"geoB\"\n    {\n    }\n"
                           "}\n";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());
    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());
    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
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

std::vector<std::string>
targetsOf(const PXR_NS::UsdRelationship& rel)
{
    PXR_NS::SdfPathVector targets;
    std::vector<std::string> result;

    if (rel) {
        rel.GetTargets(&targets);
    }
    for (const PXR_NS::SdfPath& path : targets) {
        result.push_back(path.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}

typedef std::vector<std::string> Paths;

// The prims collection holds, by its membership query.
Paths
membersOf(const PXR_NS::UsdCollectionAPI& collection,
          const PXR_NS::UsdStageRefPtr& stage)
{
    Paths result;

    for (const PXR_NS::SdfPath& path : PXR_NS::UsdComputeIncludedPathsFromCollection(collection.ComputeMembershipQuery(), stage)) {
        result.push_back(path.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}

// kWorld with a collection geo on /World, whose attributes body gives.
std::string
worldWithGeo(const std::string& body)
{
    return "def Xform \"World\" (\n    prepend apiSchemas = [\"CollectionAPI:geo\"]\n)\n{\n" + body
        + "    def Sphere \"geoA\"\n    {\n    }\n"
          "    def Cube \"geoB\"\n    {\n    }\n"
          "}\n";
}
} // anonymous namespace

class USDCollectionTest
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

    // A file holding body below a usda header, removed after the test.
    std::string writeUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_collection_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);

        return path.string();
    }

    NodePtr readUsda(const std::string& body)
    {
        const std::string path = writeUsda(body);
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

    // A USDCollection named name on primPath including includes, fed by input when there is one.
    NodePtr collection(const NodePtr& input,
                       const std::string& name,
                       const std::string& primPath,
                       const std::string& includes)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCOLLECTION));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDCollectionParamCollectionName, name);
        setString(node, kSceneParamPrimPath, primPath);
        setString(node, kUSDCollectionParamIncludes, includes);
        if (input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload,
                         const SceneLoadSetPtr& loadSet = SceneLoadSetPtr())
    {
        std::string error;
        const SceneEvaluationContext context = loadSet ? SceneEvaluationContext(SceneEvaluationContext::makeId(), loadSet) : SceneEvaluationContext();

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
    }

    // The collection name on primPath of node's composed output.
    static PXR_NS::UsdCollectionAPI composed(const NodePtr& node,
                                             const std::string& primPath,
                                             const std::string& name,
                                             PXR_NS::UsdStageRefPtr* stage)
    {
        ScenePayload payload;

        EXPECT_TRUE(evaluate(node, &payload)) << getMessage(node);
        *stage = SceneOps::compose(payload);
        if (!*stage) {
            return PXR_NS::UsdCollectionAPI();
        }

        return PXR_NS::UsdCollectionAPI((*stage)->GetPrimAtPath(PXR_NS::SdfPath(primPath)), PXR_NS::TfToken(name));
    }

    std::vector<std::filesystem::path> _files;
};

TEST_F(USDCollectionTest, TheMatchesBecomeTheIncludesWithTheRuleAndRootFlag)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/World", "/World/*");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoA", "/World/geoB" }), targetsOf(geo.GetIncludesRel()));
    PXR_NS::TfToken rule;
    EXPECT_TRUE(geo.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->expandPrims, rule);
    bool includeRoot = true;
    EXPECT_TRUE(geo.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_FALSE(includeRoot);
    EXPECT_TRUE(getMessage(node).empty()) << getMessage(node);

    KnobChoice* ruleKnob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDCollectionParamExpansionRule).get());
    ASSERT_TRUE(ruleKnob != nullptr);
    ruleKnob->setValueFromID("explicitOnly", 0);
    setBool(node, kUSDCollectionParamIncludeRoot, true);
    const PXR_NS::UsdCollectionAPI edited = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(edited));
    EXPECT_TRUE(edited.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->explicitOnly, rule);
    EXPECT_TRUE(edited.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_TRUE(includeRoot);
}

TEST_F(USDCollectionTest, APatternMatchingNothingAuthorsAnEmptyCollectionAndWarns)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/World", "/World/missing*");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(targetsOf(geo.GetIncludesRel()).empty());
    EXPECT_NE(std::string::npos, getMessage(node).find("/World/missing*")) << getMessage(node);
}

TEST_F(USDCollectionTest, AMissingPrimIsDefinedWithItsAncestorsWhenCreateIsOn)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/sets/lighting", "/World/geoA");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/sets/lighting", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoA" }), targetsOf(geo.GetIncludesRel()));
    for (const char* path : { "/sets", "/sets/lighting" }) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(bool(prim)) << path;
        EXPECT_TRUE(prim.IsDefined()) << path;
        EXPECT_TRUE(prim.GetTypeName().IsEmpty()) << path;
    }
}

TEST_F(USDCollectionTest, TheDefaultPrimIsCreatedWithNoInput)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCOLLECTION));
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/collections", "collection", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(targetsOf(geo.GetIncludesRel()).empty());
}

TEST_F(USDCollectionTest, AMissingPrimIsAnErrorWhenCreateIsOff)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/sets/lighting", "/World/geoA");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDCollectionParamCreatePrimIfMissing, false);

    ScenePayload payload;
    EXPECT_FALSE(evaluate(node, &payload));
    EXPECT_NE(std::string::npos, getMessage(node).find("/sets/lighting")) << getMessage(node);
}

TEST_F(USDCollectionTest, AnInvalidNameIsAnErrorAndABlankOnePassesThrough)
{
    NodePtr node = collection(readUsda(kWorld), "1bad", "/World", "/World/geoA");
    ASSERT_TRUE(node != nullptr);

    ScenePayload payload;
    EXPECT_FALSE(evaluate(node, &payload));
    EXPECT_NE(std::string::npos, getMessage(node).find("1bad")) << getMessage(node);

    setString(node, kUSDCollectionParamCollectionName, "  ");
    PXR_NS::UsdStageRefPtr stage;
    composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(PXR_NS::UsdCollectionAPI::GetAllCollections(stage->GetPrimAtPath(PXR_NS::SdfPath("/World"))).empty());
    EXPECT_NE(std::string::npos, getMessage(node).find("Collection Name")) << getMessage(node);
}

TEST_F(USDCollectionTest, ExpressionModeAuthorsTheTextAndDisablesExcludes)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/World", "/World/geo*");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDCollectionParamAddExclusions, true);
    EXPECT_TRUE(node->getKnobByName(kUSDCollectionParamExcludes)->isEnabled(0));
    setBool(node, kUSDCollectionParamPatternIsPathExpression, true);
    EXPECT_FALSE(node->getKnobByName(kUSDCollectionParamExcludes)->isEnabled(0));
    EXPECT_FALSE(node->getKnobByName(kUSDCollectionParamIncludeRoot)->isEnabled(0));

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    PXR_NS::SdfPathExpression expression;
    EXPECT_TRUE(geo.GetMembershipExpressionAttr().Get(&expression));
    EXPECT_EQ("/World/geo*", expression.GetText());
    EXPECT_TRUE(targetsOf(geo.GetIncludesRel()).empty());
    EXPECT_TRUE(geo.IsInExpressionMode());

    setString(node, kUSDCollectionParamIncludes, "/World/(geo");
    ScenePayload payload;
    EXPECT_FALSE(evaluate(node, &payload));
    EXPECT_NE(std::string::npos, getMessage(node).find("/World/(geo")) << getMessage(node);
}

TEST_F(USDCollectionTest, AnUpstreamCollectionOfTheSameNameIsReplaced)
{
    const std::string upstream = "def Xform \"World\" (\n"
                                 "    prepend apiSchemas = [\"CollectionAPI:geo\"]\n"
                                 ")\n{\n"
                                 "    uniform token collection:geo:expansionRule = \"explicitOnly\"\n"
                                 "    uniform bool collection:geo:includeRoot = 1\n"
                                 "    rel collection:geo:includes = </World/geoA>\n"
                                 "    rel collection:geo:excludes = </World/geoB>\n"
                                 "    pathExpression collection:geo:membershipExpression = \"/World/*\"\n"
                                 "    def Sphere \"geoA\"\n    {\n    }\n"
                                 "    def Cube \"geoB\"\n    {\n    }\n"
                                 "}\n";
    NodePtr node = collection(readUsda(upstream), "geo", "/World", "/World/geoB");
    ASSERT_TRUE(node != nullptr);

    // Without Add Exclusions the upstream excludes stay.
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoB" }), targetsOf(geo.GetIncludesRel()));
    EXPECT_EQ(Paths({ "/World/geoB" }), targetsOf(geo.GetExcludesRel()));
    PXR_NS::TfToken rule;
    EXPECT_TRUE(geo.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->expandPrims, rule);
    bool includeRoot = true;
    EXPECT_TRUE(geo.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_FALSE(includeRoot);
    PXR_NS::SdfPathExpression expression;
    EXPECT_FALSE(geo.GetMembershipExpressionAttr().Get(&expression));

    setBool(node, kUSDCollectionParamAddExclusions, true);
    geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(targetsOf(geo.GetExcludesRel()).empty());
    const std::set<PXR_NS::SdfPath> members = PXR_NS::UsdComputeIncludedPathsFromCollection(geo.ComputeMembershipQuery(), stage);
    EXPECT_EQ(std::set<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/World/geoB") }), members);
}

TEST_F(USDCollectionTest, IncludesReplaceACollectionInExpressionMode)
{
    NodePtr node = collection(readUsda(worldWithGeo("    uniform token collection:geo:mode = \"expression\"\n"
                                                    "    uniform pathExpression collection:geo:membershipExpression = \"/World/geoA\"\n")),
                              "geo", "/World", "/World/geoB");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoB" }), membersOf(geo, stage));
    EXPECT_FALSE(geo.IsInExpressionMode());

    setBool(node, kUSDCollectionParamPatternIsPathExpression, true);
    geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoB" }), membersOf(geo, stage));
    EXPECT_TRUE(geo.IsInExpressionMode());
}

TEST_F(USDCollectionTest, AnExpressionReplacesACollectionInRelationshipMode)
{
    NodePtr node = collection(readUsda(worldWithGeo("    uniform token collection:geo:mode = \"relationship\"\n"
                                                    "    rel collection:geo:includes = </World/geoA>\n")),
                              "geo", "/World", "/World/geoB");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDCollectionParamPatternIsPathExpression, true);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoB" }), membersOf(geo, stage));
}

TEST_F(USDCollectionTest, NoModeIsWrittenWhereTheInputHasNone)
{
    for (const char* body : { "", "    uniform pathExpression collection:geo:membershipExpression = \"/World/geoA\"\n" }) {
        SCOPED_TRACE(body);
        NodePtr node = collection(readUsda(worldWithGeo(body)), "geo", "/World", "/World/geoB");
        ASSERT_TRUE(node != nullptr);
        for (const bool expression : { false, true }) {
            SCOPED_TRACE(expression);
            setBool(node, kUSDCollectionParamPatternIsPathExpression, expression);
            PXR_NS::UsdStageRefPtr stage;
            const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
            ASSERT_TRUE(bool(geo));
            EXPECT_EQ(Paths({ "/World/geoB" }), membersOf(geo, stage));
            EXPECT_FALSE(geo.GetModeAttr().HasAuthoredValue());
        }
    }
}

TEST_F(USDCollectionTest, ExcludesBecomeTheExcludesTargets)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/World", "/World");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDCollectionParamAddExclusions, true);
    setString(node, kUSDCollectionParamExcludes, "/World/geoB");

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World" }), targetsOf(geo.GetIncludesRel()));
    EXPECT_EQ(Paths({ "/World/geoB" }), targetsOf(geo.GetExcludesRel()));
}

TEST_F(USDCollectionTest, TheExcludesKnobShowsOnlyWithAddExclusions)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCOLLECTION));
    ASSERT_TRUE(node != nullptr);
    KnobIPtr excludes = node->getKnobByName(kUSDCollectionParamExcludes);
    ASSERT_TRUE(excludes != nullptr);

    EXPECT_TRUE(excludes->getIsSecret());
    setBool(node, kUSDCollectionParamAddExclusions, true);
    EXPECT_FALSE(excludes->getIsSecret());
}

TEST_F(USDCollectionTest, InstanceProxiesMatchOnlyWhenIncluded)
{
    const std::string scene = "def Xform \"proto\"\n{\n"
                              "    def Mesh \"leaf\"\n    {\n    }\n"
                              "}\n"
                              "def Xform \"inst\" (\n    instanceable = true\n    prepend references = </proto>\n)\n{\n}\n";
    NodePtr node = collection(readUsda(scene), "leaves", "/proto", "//leaf");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdCollectionAPI leaves = composed(node, "/proto", "leaves", &stage);
    ASSERT_TRUE(bool(leaves));
    EXPECT_EQ(Paths({ "/proto/leaf" }), targetsOf(leaves.GetIncludesRel()));

    setBool(node, kUSDCollectionParamIncludeInstanceProxies, true);
    leaves = composed(node, "/proto", "leaves", &stage);
    ASSERT_TRUE(bool(leaves));
    EXPECT_EQ(Paths({ "/inst/leaf", "/proto/leaf" }), targetsOf(leaves.GetIncludesRel()));
}

TEST_F(USDCollectionTest, PrimsInAnUnloadedPayloadAreNotMatched)
{
    const std::string payloadFile = writeUsda("def Xform \"Inner\"\n{\n    def Mesh \"leaf\"\n    {\n    }\n}\n");
    const std::string scene = "def Xform \"World\"\n{\n"
                              "    def Mesh \"leaf\"\n    {\n    }\n"
                              "    def Xform \"Heavy\" (\n        prepend payload = @"
        + payloadFile + "@</Inner>\n    )\n    {\n    }\n"
                        "}\n";
    NodePtr node = collection(readUsda(scene), "leaves", "/World", "//leaf");
    ASSERT_TRUE(node != nullptr);

    ScenePayload payload;
    ASSERT_TRUE(evaluate(node, &payload, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()))) << getMessage(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdCollectionAPI unloaded(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")), PXR_NS::TfToken("leaves"));
    ASSERT_TRUE(bool(unloaded));
    EXPECT_EQ(Paths({ "/World/leaf" }), targetsOf(unloaded.GetIncludesRel()));

    const PXR_NS::UsdCollectionAPI loaded = composed(node, "/World", "leaves", &stage);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(Paths({ "/World/Heavy/leaf", "/World/leaf" }), targetsOf(loaded.GetIncludesRel()));
}

TEST_F(USDCollectionTest, APruneNamingTheCollectionFollowsItsEdits)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/collections", "/World/geoA");
    ASSERT_TRUE(node != nullptr);
    NodePtr prune = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));
    ASSERT_TRUE(prune != nullptr);
    setString(prune, kUSDPruneParamPrimPattern, "%geo");
    ASSERT_TRUE(prune->connectInput(node, 0));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(prune, &payload)) << getMessage(prune);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoA")).IsActive());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoB")).IsActive());

    setString(node, kUSDCollectionParamIncludes, "/World/geoB");
    ASSERT_TRUE(evaluate(prune, &payload)) << getMessage(prune);
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoA")).IsActive());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoB")).IsActive());

    setString(prune, kUSDPruneParamPrimPattern, "/collections.collection:geo");
    ASSERT_TRUE(evaluate(prune, &payload)) << getMessage(prune);
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoB")).IsActive());
}

TEST_F(USDCollectionTest, AMissingReferenceWarnsWhenTheRestOfThePatternMatches)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/World", "/World/geoA + %missing");
    ASSERT_TRUE(node != nullptr);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/World", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    EXPECT_EQ(Paths({ "/World/geoA" }), targetsOf(geo.GetIncludesRel()));
    EXPECT_NE(std::string::npos, getMessage(node).find("%missing")) << getMessage(node);

    NodePtr prune = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));
    ASSERT_TRUE(prune != nullptr);
    setString(prune, kUSDPruneParamPrimPattern, "/World/geoA + %missing");
    ASSERT_TRUE(prune->connectInput(node, 0));
    ScenePayload payload;
    ASSERT_TRUE(evaluate(prune, &payload)) << getMessage(prune);
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/geoA")).IsActive());
    EXPECT_NE(std::string::npos, getMessage(prune).find("%missing")) << getMessage(prune);

    setString(prune, kUSDPruneParamPrimPattern, "/World/geoA + %geo");
    ASSERT_TRUE(evaluate(prune, &payload)) << getMessage(prune);
    EXPECT_TRUE(getMessage(prune).empty()) << getMessage(prune);
}

TEST_F(USDCollectionTest, AnExpressionModeCollectionOnAPrimWithChildrenMatchesAsUsdDoes)
{
    NodePtr node = collection(readUsda(kWorld), "geo", "/collections", "/World");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDCollectionParamPatternIsPathExpression, true);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdCollectionAPI geo = composed(node, "/collections", "geo", &stage);
    ASSERT_TRUE(bool(geo));
    PXR_NS::TfToken rule;
    EXPECT_TRUE(geo.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->expandPrims, rule);
    std::vector<std::string> included;
    for (const PXR_NS::SdfPath& path : PXR_NS::UsdComputeIncludedPathsFromCollection(geo.ComputeMembershipQuery(), stage)) {
        included.push_back(path.GetString());
    }
    std::sort(included.begin(), included.end());

    std::vector<PXR_NS::SdfPath> selected;
    std::string error;
    ASSERT_TRUE(SceneOps::selectPrims(stage, "%geo", &selected, &error)) << error;
    std::vector<std::string> paths;
    for (const PXR_NS::SdfPath& path : selected) {
        paths.push_back(path.GetString());
    }
    std::sort(paths.begin(), paths.end());
    EXPECT_EQ(included, paths);
    EXPECT_NE(paths.end(), std::find(paths.begin(), paths.end(), std::string("/World")));
}

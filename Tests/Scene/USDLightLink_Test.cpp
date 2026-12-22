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
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>

#include <pxr/usd/usd/collectionAPI.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLightLink.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Three lights over two groups of geometry.
const char* const kWorld = "def Xform \"World\"\n{\n"
                           "    def Xform \"hero\"\n    {\n"
                           "        def Sphere \"head\"\n        {\n        }\n"
                           "        def Sphere \"body\"\n        {\n        }\n"
                           "    }\n"
                           "    def Cube \"floor\"\n    {\n    }\n"
                           "}\n"
                           "def Xform \"Lights\"\n{\n"
                           "    def SphereLight \"key\"\n    {\n    }\n"
                           "    def SphereLight \"fill\"\n    {\n    }\n"
                           "    def DistantLight \"rim\"\n    {\n    }\n"
                           "}\n";

const char* const kKey = "/Lights/key";
const char* const kFill = "/Lights/fill";
const char* const kRim = "/Lights/rim";
const char* const kHero = "/World/hero";
const char* const kHead = "/World/hero/head";
const char* const kBody = "/World/hero/body";
const char* const kFloor = "/World/floor";
const char* const kLight = "lightLink";
const char* const kShadow = "shadowLink";

typedef std::vector<std::string> Paths;

std::string
rowKnob(const char* stem,
        int row)
{
    return stem + std::to_string(row);
}

void
setString(const NodePtr& node,
          const std::string& name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());
    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
}

void
setBool(const NodePtr& node,
        const std::string& name,
        bool value)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());
    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
}

void
setCount(const NodePtr& node,
         const char* name,
         int value)
{
    KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName(name).get());
    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
}

void
press(const NodePtr& node,
      const std::string& name)
{
    KnobButton* button = dynamic_cast<KnobButton*>(node->getKnobByName(name).get());
    ASSERT_TRUE(button != nullptr) << name;
    button->trigger();
}

// The rule of row, whose rows the node must already have.
void
setRule(const NodePtr& node,
        int row,
        const std::string& light,
        const std::string& includes,
        const std::string& excludes)
{
    setString(node, rowKnob(kUSDLightLinkRuleLight, row), light);
    setString(node, rowKnob(kUSDLightLinkRuleIncludes, row), includes);
    setString(node, rowKnob(kUSDLightLinkRuleExcludes, row), excludes);
}

void
setPrimRule(const NodePtr& node,
            int row,
            const std::string& prims,
            const std::string& includes,
            const std::string& excludes)
{
    setRule(node, row, prims, includes, excludes);
    setBool(node, rowKnob(kUSDLightLinkRuleReversed, row), true);
}

void
setShadow(const NodePtr& node,
          int row)
{
    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(rowKnob(kUSDLightLinkRuleType, row)).get());
    ASSERT_TRUE(type != nullptr);
    type->setValueFromID(kUSDLightLinkTypeShadow, 0);
}

void
setCollection(const NodePtr& node,
              int row,
              const std::string& prim,
              const std::string& name,
              const std::string& includes,
              const std::string& excludes)
{
    setString(node, rowKnob(kUSDLightLinkCollectionPrim, row), prim);
    setString(node, rowKnob(kUSDLightLinkCollectionName, row), name);
    setString(node, rowKnob(kUSDLightLinkCollectionIncludes, row), includes);
    setString(node, rowKnob(kUSDLightLinkCollectionExcludes, row), excludes);
}

std::string
getMessage(const NodePtr& node,
           int* type = nullptr)
{
    QString message;
    int found = -1;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &found, false);
    if (type) {
        *type = found;
    }

    return message.toStdString();
}

bool
contains(const std::string& text,
         const std::string& part)
{
    return text.find(part) != std::string::npos;
}

Paths
targetsOf(const PXR_NS::UsdRelationship& rel)
{
    PXR_NS::SdfPathVector targets;
    Paths result;

    if (rel) {
        rel.GetTargets(&targets);
    }
    for (const PXR_NS::SdfPath& path : targets) {
        result.push_back(path.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}

PXR_NS::UsdCollectionAPI
linkOf(const PXR_NS::UsdStageRefPtr& stage,
       const char* light,
       const char* link)
{
    return PXR_NS::UsdCollectionAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(light)), PXR_NS::TfToken(link));
}

Paths
includesOf(const PXR_NS::UsdStageRefPtr& stage,
           const char* light,
           const char* link = kLight)
{
    return targetsOf(linkOf(stage, light, link).GetIncludesRel());
}

Paths
excludesOf(const PXR_NS::UsdStageRefPtr& stage,
           const char* light,
           const char* link = kLight)
{
    return targetsOf(linkOf(stage, light, link).GetExcludesRel());
}

bool
includesRoot(const PXR_NS::UsdStageRefPtr& stage,
             const char* light,
             const char* link = kLight)
{
    bool value = false;
    linkOf(stage, light, link).GetIncludeRootAttr().Get(&value);

    return value;
}

// Whether any layer of the stage authors link on light.
bool
isAuthored(const PXR_NS::UsdStageRefPtr& stage,
           const char* light,
           const char* link = kLight)
{
    return linkOf(stage, light, link).GetIncludesRel().IsAuthored();
}

// Whether link of light reaches prim, as a renderer resolves it.
bool
reaches(const PXR_NS::UsdStageRefPtr& stage,
        const char* light,
        const char* prim,
        const char* link = kLight)
{
    const PXR_NS::UsdCollectionMembershipQuery query = linkOf(stage, light, link).ComputeMembershipQuery();
    if (query.GetAsPathExpansionRuleMap().empty()) {
        return PXR_NS::UsdComputeIncludedPathsFromCollection(query, stage).count(PXR_NS::SdfPath(prim)) > 0;
    }

    return query.IsPathIncluded(PXR_NS::SdfPath(prim));
}

// The prims of /World that link of light reaches, by the collection's membership query.
Paths
reachedOf(const PXR_NS::UsdStageRefPtr& stage,
          const char* light,
          const char* link = kLight)
{
    Paths result;
    for (const char* prim : { "/World", kFloor, kHero, kBody, kHead }) {
        if (reaches(stage, light, prim, link)) {
            result.push_back(prim);
        }
    }

    return result;
}

// kWorld and a prim holding a collection named set, whose properties body gives.
std::string
worldWithSet(const std::string& body)
{
    return std::string(kWorld) + "def Scope \"Sets\" (\n    prepend apiSchemas = [\"CollectionAPI:set\"]\n)\n{\n" + body + "}\n";
}

const char* const kActorsBody = "    rel collection:set:includes = </World>\n"
                                "    rel collection:set:excludes = </World/floor>\n";
const Paths kActorPaths = { "/World", kHero, kBody, kHead };
const Paths kWorldPaths = { "/World", kFloor, kHero, kBody, kHead };

// The attributes of a collection whose mode is expression and whose expression names the floor.
std::string
expressionModeBody(const std::string& name)
{
    return "    uniform token collection:" + name + ":mode = \"expression\"\n"
        + "    uniform pathExpression collection:" + name + ":membershipExpression = \"/World/floor//\"\n";
}

bool
hasAuthoredMode(const PXR_NS::UsdStageRefPtr& stage,
                const char* prim,
                const char* name)
{
    return linkOf(stage, prim, name).GetModeAttr().HasAuthoredValue();
}
} // anonymous namespace

class USDLightLinkTest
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
            / ("usd_light_link_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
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

    NodePtr linker(const NodePtr& input,
                   int rules,
                   int collections = 0)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTLINK));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setCount(node, kUSDLightLinkParamRuleCount, rules);
        setCount(node, kUSDLightLinkParamCollectionCount, collections);
        if (input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload,
                         const SceneLoadSetPtr& loadSet = SceneLoadSetPtr(),
                         double time = 1.)
    {
        std::string error;
        const SceneEvaluationContext context = loadSet ? SceneEvaluationContext(SceneEvaluationContext::makeId(), loadSet) : SceneEvaluationContext();

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), context), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node,
                                           double time = 1.)
    {
        ScenePayload payload;

        EXPECT_TRUE(evaluate(node, &payload, SceneLoadSetPtr(), time)) << getMessage(node);

        return SceneOps::compose(payload);
    }

    std::vector<std::filesystem::path> _files;
};

TEST_F(USDLightLinkTest, TwoRowsLinkTwoLights)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    setRule(node, 2, kFill, "", kFloor);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, kKey));
    EXPECT_FALSE(includesRoot(stage, kKey));
    EXPECT_TRUE(reaches(stage, kKey, kHead));
    EXPECT_FALSE(reaches(stage, kKey, kFloor));

    EXPECT_TRUE(includesOf(stage, kFill).empty());
    EXPECT_EQ(Paths({ kFloor }), excludesOf(stage, kFill));
    EXPECT_TRUE(includesRoot(stage, kFill));
    EXPECT_TRUE(reaches(stage, kFill, kHead));
    EXPECT_FALSE(reaches(stage, kFill, kFloor));

    EXPECT_FALSE(isAuthored(stage, kRim));
    EXPECT_FALSE(isAuthored(stage, kKey, kShadow));
}

TEST_F(USDLightLinkTest, RowsOnOneLightAddUpAndAnExcludeWins)
{
    NodePtr node = linker(readUsda(kWorld), 3);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, "", kBody);
    setRule(node, 2, kKey, kHero, "");
    setRule(node, 3, "/Lights/k*", std::string(kFloor) + " " + kBody, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor, kHero }), includesOf(stage, kKey));
    EXPECT_EQ(Paths({ kBody }), excludesOf(stage, kKey));
    EXPECT_FALSE(includesRoot(stage, kKey));
}

TEST_F(USDLightLinkTest, TheShadowTypeWritesTheShadowLinkAlone)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, "", kFloor);
    setShadow(node, 1);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor }), excludesOf(stage, kKey, kShadow));
    EXPECT_FALSE(reaches(stage, kKey, kFloor, kShadow));
    EXPECT_FALSE(isAuthored(stage, kKey, kLight));
    EXPECT_TRUE(contains(getMessage(node), "ignore shadow links: Storm")) << getMessage(node);
}

TEST_F(USDLightLinkTest, ADisabledOrRemovedRowHasNoEffect)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    setRule(node, 2, kFill, kHero, "");
    setBool(node, rowKnob(kUSDLightLinkRuleEnable, 1), false);

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isAuthored(stage, kKey));
    EXPECT_TRUE(isAuthored(stage, kFill));

    setBool(node, rowKnob(kUSDLightLinkRuleEnable, 1), true);
    press(node, "remove2");
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(isAuthored(stage, kKey));
    EXPECT_FALSE(isAuthored(stage, kFill));

    setCount(node, kUSDLightLinkParamRuleCount, 0);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isAuthored(stage, kKey));
    EXPECT_TRUE(getMessage(node).empty()) << getMessage(node);
}

TEST_F(USDLightLinkTest, AMatchThatIsNoLightIsSkippedWithAWarning)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, std::string(kKey) + " " + kFloor, kHero, "");

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(isAuthored(stage, kKey));
    EXPECT_FALSE(isAuthored(stage, kFloor));
    EXPECT_TRUE(contains(getMessage(node), "Rule 1: /World/floor is not a light")) << getMessage(node);

    setString(node, rowKnob(kUSDLightLinkRuleLight, 1), "/World/hero/*");
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    int type = -1;
    const std::string message = getMessage(node, &type);
    EXPECT_TRUE(contains(message, "/World/hero/head and 1 more prims are not lights")) << message;
    EXPECT_TRUE(contains(message, "no lights matched")) << message;
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(USDLightLinkTest, PatternsMatchingNothingWarnAndIncludesStillDropTheRoot)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, "/Lights/missing*", kHero, "");
    setRule(node, 2, kKey, "/World/missing*", "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(includesRoot(stage, kKey));
    EXPECT_FALSE(reaches(stage, kKey, kHero));
    const std::string message = getMessage(node);
    EXPECT_TRUE(contains(message, "Rule 1: The prim pattern \"/Lights/missing*\" matches no prim; no lights matched")) << message;
    EXPECT_TRUE(contains(message, "Rule 2: The prim pattern \"/World/missing*\"")) << message;
}

TEST_F(USDLightLinkTest, ABlankLightIsSilentUntilTheRowSaysSomething)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);

    ASSERT_TRUE(bool(composed(node)));
    EXPECT_TRUE(getMessage(node).empty()) << getMessage(node);

    setString(node, rowKnob(kUSDLightLinkRuleIncludes, 1), kHero);
    ASSERT_TRUE(bool(composed(node)));
    EXPECT_TRUE(contains(getMessage(node), "Rule 1: Light is blank")) << getMessage(node);
}

TEST_F(USDLightLinkTest, APatternThatDoesNotParseIsAnErrorNamingItsRow)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 2, "/Lights/((", kHero, "");

    ScenePayload payload;
    EXPECT_FALSE(evaluate(node, &payload));
    EXPECT_TRUE(contains(getMessage(node), "Rule 2: ")) << getMessage(node);
}

TEST_F(USDLightLinkTest, ALightAppliedToAMeshIsALight)
{
    NodePtr node = linker(readUsda(std::string(kWorld)
                                   + "def Mesh \"glow\" (\n    prepend apiSchemas = [\"LightAPI\"]\n)\n{\n}\n"),
                          1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, "/glow", kHero, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, "/glow"));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/glow")).HasAPI<PXR_NS::UsdLuxLightAPI>());
}

TEST_F(USDLightLinkTest, APrimCentricIncludeLeavesThePrimToTheNamedLight)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHero, kKey, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    for (const char* prim : { kHero, kHead, kBody }) {
        EXPECT_TRUE(reaches(stage, kKey, prim)) << prim;
        EXPECT_FALSE(reaches(stage, kFill, prim)) << prim;
        EXPECT_FALSE(reaches(stage, kRim, prim)) << prim;
    }
    for (const char* light : { kKey, kFill, kRim }) {
        EXPECT_TRUE(reaches(stage, light, kFloor)) << light;
    }
    EXPECT_FALSE(isAuthored(stage, kKey));
    EXPECT_FALSE(isAuthored(stage, kFill, kShadow));
}

TEST_F(USDLightLinkTest, APrimCentricExcludeRemovesOnlyTheNamedLight)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHead, "", kFill);

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(reaches(stage, kFill, kHead));
    EXPECT_TRUE(reaches(stage, kFill, kBody));
    EXPECT_TRUE(reaches(stage, kFill, kFloor));
    EXPECT_FALSE(isAuthored(stage, kKey));
    EXPECT_FALSE(isAuthored(stage, kRim));

    setString(node, rowKnob(kUSDLightLinkRuleIncludes, 1), std::string(kKey) + " " + kFill);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(reaches(stage, kKey, kHead));
    EXPECT_FALSE(reaches(stage, kFill, kHead));
    EXPECT_FALSE(reaches(stage, kRim, kHead));
}

TEST_F(USDLightLinkTest, APrimCentricIncludeReachesThePrimThroughALinkThatLeftItOut)
{
    NodePtr first = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(first != nullptr);
    setRule(first, 1, kKey, kFloor, "");
    setRule(first, 2, kFill, "", std::string(kHead) + " " + kFloor);
    NodePtr second = linker(first, 1);
    ASSERT_TRUE(second != nullptr);
    setPrimRule(second, 1, kHero, "/Lights/key /Lights/fill", "");

    const PXR_NS::UsdStageRefPtr stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor, kHero }), includesOf(stage, kKey));
    EXPECT_FALSE(includesRoot(stage, kKey));
    EXPECT_TRUE(reaches(stage, kKey, kHead));
    EXPECT_TRUE(reaches(stage, kKey, kFloor));
    EXPECT_FALSE(reaches(stage, kKey, "/Lights"));

    EXPECT_EQ(Paths({ kFloor }), excludesOf(stage, kFill));
    EXPECT_TRUE(includesRoot(stage, kFill));
    EXPECT_TRUE(reaches(stage, kFill, kHead));
    EXPECT_FALSE(reaches(stage, kRim, kHead));
}

TEST_F(USDLightLinkTest, TwoPrimCentricRowsMergeOnOneLight)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHead, "", kFill);
    setPrimRule(node, 2, kFloor, "", kFill);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor, kHead }), excludesOf(stage, kFill));
    EXPECT_TRUE(includesRoot(stage, kFill));
    EXPECT_TRUE(reaches(stage, kFill, kBody));
}

TEST_F(USDLightLinkTest, APrimCentricRowMatchingNoLightLeavesThePrimUnlitAndWarns)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHero, "/Lights/missing*", "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    for (const char* light : { kKey, kFill, kRim }) {
        EXPECT_FALSE(reaches(stage, light, kHero)) << light;
        EXPECT_TRUE(reaches(stage, light, kFloor)) << light;
    }
    EXPECT_TRUE(contains(getMessage(node), "no light lights the rule's prims")) << getMessage(node);
}

TEST_F(USDLightLinkTest, ALightCentricRowInASecondNodeReplacesTheFirstNodesLink)
{
    NodePtr first = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(first != nullptr);
    setRule(first, 1, kKey, kHero, kHead);
    setRule(first, 2, kFill, kHero, "");
    NodePtr second = linker(first, 1);
    ASSERT_TRUE(second != nullptr);
    setRule(second, 1, kKey, "", kFloor);

    const PXR_NS::UsdStageRefPtr stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(includesOf(stage, kKey).empty());
    EXPECT_EQ(Paths({ kFloor }), excludesOf(stage, kKey));
    EXPECT_TRUE(includesRoot(stage, kKey));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, kFill));
}

TEST_F(USDLightLinkTest, BothKindsOnOneLightApplyInRowOrder)
{
    NodePtr first = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(first != nullptr);
    setRule(first, 1, kKey, "", "/Lights");
    NodePtr node = linker(first, 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    setPrimRule(node, 2, kHead, "", kKey);

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, kKey));
    EXPECT_EQ(Paths({ kHead }), excludesOf(stage, kKey));

    // The light-centric row empties the upstream link wherever it stands, and only adds to what is above it.
    setBool(node, rowKnob(kUSDLightLinkRuleReversed, 1), true);
    setRule(node, 1, kHead, "", kKey);
    setBool(node, rowKnob(kUSDLightLinkRuleReversed, 2), false);
    setRule(node, 2, kKey, kHead, "");
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(includesOf(stage, kKey).empty());
    EXPECT_EQ(Paths({ kHead }), excludesOf(stage, kKey));
    EXPECT_FALSE(includesRoot(stage, kKey));
}

TEST_F(USDLightLinkTest, APrimCentricRowEditsAnExpressionLink)
{
    NodePtr node = linker(readUsda(std::string(kWorld)
                                   + "def SphereLight \"spot\"\n{\n"
                                     "    uniform bool collection:lightLink:includeRoot = 0\n"
                                     "    uniform pathExpression collection:lightLink:membershipExpression = \"/World/hero//\"\n"
                                     "}\n"),
                          2);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHead, "", "/spot");
    setPrimRule(node, 2, kFloor, "/spot", "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(reaches(stage, "/spot", kHead));
    EXPECT_TRUE(reaches(stage, "/spot", kBody));
    EXPECT_TRUE(reaches(stage, "/spot", kFloor));
    EXPECT_FALSE(reaches(stage, "/spot", kKey));
}

TEST_F(USDLightLinkTest, ACollectionRowFeedsTheRules)
{
    NodePtr node = linker(readUsda(kWorld), 2, 2);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "keys", "/Lights/key /Lights/fill", "");
    setCollection(node, 2, "/collections", "actors", "/World", kFloor);
    setRule(node, 1, "%keys", "%/collections:actors", "");
    setRule(node, 2, kRim, "", "%actors");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim holder = stage->GetPrimAtPath(PXR_NS::SdfPath("/collections"));
    ASSERT_TRUE(bool(holder));
    EXPECT_TRUE(holder.IsDefined());
    EXPECT_EQ(Paths({ "/World" }), includesOf(stage, "/collections", "actors"));
    EXPECT_EQ(Paths({ kFloor }), excludesOf(stage, "/collections", "actors"));
    for (const char* light : { kKey, kFill }) {
        EXPECT_TRUE(reaches(stage, light, kHead)) << light;
        EXPECT_FALSE(includesRoot(stage, light)) << light;
    }
    EXPECT_FALSE(reaches(stage, kRim, kHead));
}

TEST_F(USDLightLinkTest, ACollectionRowReplacesTheCollectionOfItsName)
{
    NodePtr first = linker(readUsda(kWorld), 0, 1);
    ASSERT_TRUE(first != nullptr);
    setCollection(first, 1, "/World", "set", kHero, kHead);
    NodePtr second = linker(first, 0, 1);
    ASSERT_TRUE(second != nullptr);
    setCollection(second, 1, "/World", "set", kFloor, "");

    const PXR_NS::UsdStageRefPtr stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor }), includesOf(stage, "/World", "set"));
    EXPECT_TRUE(excludesOf(stage, "/World", "set").empty());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).GetTypeName());
}

TEST_F(USDLightLinkTest, ABlankCollectionNameOrPrimWarnsAndAuthorsNothing)
{
    NodePtr node = linker(readUsda(kWorld), 0, 2);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/World", "  ", kHero, "");
    setCollection(node, 2, "", "set", kHero, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(PXR_NS::UsdCollectionAPI::GetAllCollections(stage->GetPrimAtPath(PXR_NS::SdfPath("/World"))).empty());
    EXPECT_FALSE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/collections"))));
    const std::string message = getMessage(node);
    EXPECT_TRUE(contains(message, "Collection 1: Collection Name is blank")) << message;
    EXPECT_TRUE(contains(message, "Collection 2: Collection Prim is blank")) << message;
}

TEST_F(USDLightLinkTest, ANamespacedCollectionNameIsAuthoredAndAnInvalidOneIsAnError)
{
    NodePtr node = linker(readUsda(kWorld), 0, 1);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/World", "render:heroes", kHero, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, "/World", "render:heroes"));

    setString(node, rowKnob(kUSDLightLinkCollectionName, 1), "1bad");
    ScenePayload payload;
    EXPECT_FALSE(evaluate(node, &payload));
    EXPECT_TRUE(contains(getMessage(node), "1bad")) << getMessage(node);
}

TEST_F(USDLightLinkTest, TheNodeWarnsOnceOfRenderersIgnoringTheLinks)
{
    NodePtr node = linker(readUsda(kWorld), 3);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    setRule(node, 2, kFill, kHero, "");
    setRule(node, 3, kFill, kHero, "");
    setShadow(node, 3);

    ASSERT_TRUE(bool(composed(node)));
    int type = -1;
    const std::string message = getMessage(node, &type);
    EXPECT_EQ("Renderers that ignore light links and shadow links: Storm. The links are authored all the same.", message);
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(USDLightLinkTest, ALightInsideANativeInstanceIsNotLinked)
{
    NodePtr node = linker(readUsda(std::string(kWorld)
                                   + "class Xform \"_Lamp\"\n{\n    def SphereLight \"bulb\"\n    {\n    }\n}\n"
                                     "def \"Lamp\" (\n    instanceable = true\n    inherits = </_Lamp>\n)\n{\n}\n"),
                          2);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kHero, kKey, "");
    setRule(node, 2, "/Lamp/bulb", kHero, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isAuthored(stage, "/Lamp/bulb"));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Lamp")).IsInstance());
    EXPECT_FALSE(reaches(stage, kFill, kHero));
    const std::string message = getMessage(node);
    EXPECT_TRUE(contains(message, "Lights inside native instances cannot be linked")) << message;
    EXPECT_TRUE(contains(message, "Rule 2: /Lamp/bulb is inside a native instance")) << message;
}

TEST_F(USDLightLinkTest, ALightInAnUnloadedPayloadIsNotSeen)
{
    const std::string lamp = writeUsda("def Xform \"Lamp\"\n{\n    def SphereLight \"bulb\"\n    {\n    }\n}\n");
    NodePtr node = linker(readUsda(std::string(kWorld) + "def \"Set\" (\n    payload = @" + lamp + "@</Lamp>\n)\n{\n}\n"), 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, "/Set/bulb", kHero, "");

    ScenePayload payload;
    ASSERT_TRUE(evaluate(node, &payload, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()))) << getMessage(node);
    EXPECT_TRUE(contains(getMessage(node), "no lights matched")) << getMessage(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isAuthored(stage, "/Set/bulb"));

    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, "/Set/bulb"));
}

TEST_F(USDLightLinkTest, AnimatedRowsFollowTheFrame)
{
    NodePtr node = linker(readUsda(kWorld), 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    KnobBool* enable = dynamic_cast<KnobBool*>(node->getKnobByName(rowKnob(kUSDLightLinkRuleEnable, 1)).get());
    ASSERT_TRUE(enable != nullptr);
    enable->setValueAtTime(1., false, ViewSpec::all(), 0);
    enable->setValueAtTime(10., true, ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composed(node, 1.);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isAuthored(stage, kKey));
    stage = composed(node, 10.);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(isAuthored(stage, kKey));
}

TEST_F(USDLightLinkTest, RowButtonsOfTheTwoListsDoNotMix)
{
    NodePtr node = linker(readUsda(kWorld), 1, 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, kHero, "");
    setCollection(node, 1, "/World", "set", kHero, "");

    press(node, "collectionAddAfter1");
    EXPECT_TRUE(bool(node->getKnobByName(rowKnob(kUSDLightLinkCollectionName, 2))));
    EXPECT_FALSE(bool(node->getKnobByName(rowKnob(kUSDLightLinkRuleLight, 2))));
    press(node, "addAfter1");
    EXPECT_TRUE(bool(node->getKnobByName(rowKnob(kUSDLightLinkRuleLight, 2))));
    press(node, "collectionRemove1");
    KnobString* name = dynamic_cast<KnobString*>(node->getKnobByName(rowKnob(kUSDLightLinkCollectionName, 1)).get());
    ASSERT_TRUE(name != nullptr);
    EXPECT_EQ(std::string(), name->getValue());
}

// In the GUI a viewer render usually holds the node when a row is added and filled in, so its edits
// are queued and reach the render threads only once that render ends.
TEST_F(USDLightLinkTest, ARowAddedAfterAnotherAndThenEditedReachesTheStage)
{
    struct QueueWritesScope {
        QueueWritesScope() { EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(true); }
        ~QueueWritesScope() { EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(false); }
    };

    for (const bool whileRendering : { false, true }) {
        SCOPED_TRACE(whileRendering ? "edited while a render holds the node" : "edited with no render");
        NodePtr node = linker(readUsda(kWorld), 1);
        ASSERT_TRUE(node != nullptr);
        setRule(node, 1, kKey, kHero, "");
        PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Paths({ kHero }), includesOf(stage, kKey));

        {
            const QueueWritesScope queueWrites;
            std::unique_ptr<RenderingFlagSetter> rendering(whileRendering ? new RenderingFlagSetter(node) : nullptr);
            press(node, "addAfter1");
            ASSERT_TRUE(bool(node->getKnobByName(rowKnob(kUSDLightLinkRuleLight, 2))));
            setRule(node, 2, kKey, kFloor, "");
            rendering.reset();
        }
        QCoreApplication::processEvents();
        stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Paths({ kFloor, kHero }), includesOf(stage, kKey));
        EXPECT_TRUE(reaches(stage, kKey, kHead));
        EXPECT_TRUE(reaches(stage, kKey, kFloor));

        {
            const QueueWritesScope queueWrites;
            std::unique_ptr<RenderingFlagSetter> rendering(whileRendering ? new RenderingFlagSetter(node) : nullptr);
            setString(node, rowKnob(kUSDLightLinkRuleExcludes, 2), kHero);
            rendering.reset();
        }
        QCoreApplication::processEvents();
        stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Paths({ kHero }), excludesOf(stage, kKey));
        EXPECT_FALSE(reaches(stage, kKey, kHead));
        EXPECT_TRUE(reaches(stage, kKey, kFloor));
    }
}

TEST_F(USDLightLinkTest, WithNoInputTheRulesWarnAndTheSceneStaysEmpty)
{
    NodePtr node = linker(NodePtr(), 1);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, "/Lights/*", kHero, "");

    ScenePayload payload;
    EXPECT_TRUE(evaluate(node, &payload)) << getMessage(node);
    EXPECT_TRUE(payload.isEmpty());
    EXPECT_TRUE(contains(getMessage(node), "no lights matched")) << getMessage(node);
}

struct CollectionCase {
    const char* label;
    const char* body;
    const char* pattern;
    // Of /World, floor, hero, body and head, those the pattern stands for.
    Paths members;
};

class USDLightLinkCollectionTest
    : public USDLightLinkTest,
      public ::testing::WithParamInterface<CollectionCase> {
};

TEST_P(USDLightLinkCollectionTest, IncludesAndExcludesLinkTheMembersAlone)
{
    const CollectionCase& tested = GetParam();
    SCOPED_TRACE(tested.label);
    NodePtr node = linker(readUsda(worldWithSet(tested.body)), 3);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, tested.pattern, "");
    setRule(node, 2, kFill, "", tested.pattern);
    setPrimRule(node, 3, tested.pattern, "", kRim);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    Paths others;
    for (const std::string& path : kWorldPaths) {
        if (std::find(tested.members.begin(), tested.members.end(), path) == tested.members.end()) {
            others.push_back(path);
        }
    }
    EXPECT_EQ(tested.members, reachedOf(stage, kKey));
    EXPECT_EQ(others, reachedOf(stage, kFill));
    EXPECT_EQ(others, reachedOf(stage, kRim));
}

INSTANTIATE_TEST_CASE_P(Patterns,
                        USDLightLinkCollectionTest,
                        ::testing::Values(
                            CollectionCase { "relationships", kActorsBody, "%set", { "/World", kHero, kBody, kHead } },
                            CollectionCase { "the path form", kActorsBody, "/Sets.collection:set", { "/World", kHero, kBody, kHead } },
                            CollectionCase { "an expression", "    uniform pathExpression collection:set:membershipExpression = \"/World// - /World/floor\"\n", "%set", { "/World", kHero, kBody, kHead } },
                            CollectionCase { "an expression without what is below its match", "    uniform pathExpression collection:set:membershipExpression = \"/World/hero\"\n", "%set", { kHero } },
                            CollectionCase { "an expression with a predicate", "    uniform pathExpression collection:set:membershipExpression = \"/World//{isa:Sphere}\"\n", "%set", { kBody, kHead } },
                            CollectionCase { "the expression mode over includes",
                                             "    uniform token collection:set:mode = \"expression\"\n"
                                             "    rel collection:set:includes = </World>\n"
                                             "    uniform pathExpression collection:set:membershipExpression = \"/World/floor\"\n",
                                             "%set",
                                             { kFloor } },
                            CollectionCase { "explicitOnly", "    uniform token collection:set:expansionRule = \"explicitOnly\"\n    rel collection:set:includes = [</World>, </World/hero/head>]\n", "%set", { "/World", kHead } },
                            CollectionCase { "includeRoot", "    uniform bool collection:set:includeRoot = 1\n    rel collection:set:excludes = </World/hero>\n", "%set", { "/World", kFloor } },
                            CollectionCase { "a union", kActorsBody, "%set /World/floor", { "/World", kFloor, kHero, kBody, kHead } },
                            CollectionCase { "a difference with a plain path", kActorsBody, "%set - /World/hero", { "/World" } },
                            CollectionCase { "an intersection with a plain path", kActorsBody, "%set & /World/hero", { kHero, kBody, kHead } },
                            CollectionCase { "an intersection with a predicate", kActorsBody, "%set & //{isa:Sphere}", { kBody, kHead } },
                            CollectionCase { "a plain path without a collection", kActorsBody, "/World - %set", { kFloor } },
                            CollectionCase { "a complement", kActorsBody, "~%set", { kFloor } },
                            CollectionCase { "paths: a difference", "", "/World - /World/floor", { "/World", kHero, kBody, kHead } },
                            CollectionCase { "paths: a difference from any depth", "", "/World// - /World/floor", { "/World", kHero, kBody, kHead } },
                            CollectionCase { "paths: a difference from everything", "", "// - /World/hero", { "/World", kFloor } },
                            CollectionCase { "paths: a difference of a wildcard", "", "/World/* - /World/floor", { kHero, kBody, kHead } },
                            CollectionCase { "paths: a difference with a wildcard", "", "/World - /World/hero/b*", { "/World", kFloor, kHero, kHead } },
                            CollectionCase { "paths: a difference with a predicate", "", "/World - //{isa:Sphere}", { "/World", kFloor, kHero } },
                            CollectionCase { "paths: a difference of a difference", "", "/World - (/World/hero - /World/hero/head)", { "/World", kFloor, kHead } },
                            CollectionCase { "paths: a space binds tighter", "", "/World - /World/floor /World/hero", { "/World" } },
                            CollectionCase { "paths: an intersection", "", "/World & //hero", { kHero, kBody, kHead } },
                            CollectionCase { "paths: an intersection with a predicate", "", "/World/hero & //{isa:Sphere}", { kBody, kHead } },
                            CollectionCase { "paths: a complement", "", "~/World/hero", { "/World", kFloor } },
                            CollectionCase { "paths: a complement of a predicate", "", "~//{isa:Sphere}", { "/World", kFloor, kHero } },
                            CollectionCase { "no operator: a wildcard", "", "/World/h*", { kHero, kBody, kHead } },
                            CollectionCase { "no operator: a predicate", "", "/World//{isa:Sphere}", { kBody, kHead } },
                            CollectionCase { "no operator: a union", "", "/World/floor + /World/hero", { kFloor, kHero, kBody, kHead } }));

TEST_P(USDLightLinkCollectionTest, ACollectionRowHoldsTheMembersAlone)
{
    const CollectionCase& tested = GetParam();
    SCOPED_TRACE(tested.label);
    NodePtr node = linker(readUsda(worldWithSet(tested.body)), 1, 2);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "made", tested.pattern, "");
    setCollection(node, 2, "/collections", "rest", "/World", tested.pattern);
    setRule(node, 1, kKey, "%made", "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    Paths others;
    for (const std::string& path : kWorldPaths) {
        if (std::find(tested.members.begin(), tested.members.end(), path) == tested.members.end()) {
            others.push_back(path);
        }
    }
    EXPECT_EQ(tested.members, reachedOf(stage, "/collections", "made"));
    EXPECT_EQ(others, reachedOf(stage, "/collections", "rest"));
    EXPECT_EQ(tested.members, reachedOf(stage, kKey));
}

TEST_F(USDLightLinkTest, PatternsWithoutOperatorsKeepTheirMatchesAsTargets)
{
    NodePtr node = linker(readUsda(kWorld), 1, 1);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "made", "/World/hero /World/floor /World/hero/head", kBody);
    setRule(node, 1, kKey, "/World/hero + /World/hero/head", kBody);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor, kHero }), includesOf(stage, "/collections", "made"));
    EXPECT_EQ(Paths({ kBody }), excludesOf(stage, "/collections", "made"));
    EXPECT_FALSE(includesRoot(stage, "/collections", "made"));
    EXPECT_EQ(Paths({ kHero }), includesOf(stage, kKey));
    EXPECT_EQ(Paths({ kBody }), excludesOf(stage, kKey));
}

TEST_F(USDLightLinkTest, WhatADifferenceLeavesOutCanComeFromAnotherRowAndAnExcludeWins)
{
    for (const bool differenceFirst : { true, false }) {
        SCOPED_TRACE(differenceFirst);
        NodePtr node = linker(readUsda(kWorld), 4);
        ASSERT_TRUE(node != nullptr);
        setRule(node, differenceFirst ? 1 : 2, kKey, "/World - /World/floor", "");
        setRule(node, differenceFirst ? 2 : 1, kKey, kFloor, "");
        setRule(node, differenceFirst ? 3 : 4, kFill, "/World/hero - /World/hero/body", "");
        setRule(node, differenceFirst ? 4 : 3, kFill, kFloor, kHero);

        const PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(kWorldPaths, reachedOf(stage, kKey));
        EXPECT_FALSE(reaches(stage, kKey, "/Lights"));
        EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, kFill));
    }
}

TEST_F(USDLightLinkTest, AComplementHoldsPrimsAddedLaterAndADifferenceOfAPathDoesNot)
{
    NodePtr node = linker(readUsda(kWorld), 2, 1);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "made", "~/World/floor", "");
    setRule(node, 1, kKey, "~/World/floor", "");
    setRule(node, 2, kFill, "/World - /World/floor", "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(reaches(stage, kKey, "/AddedLater"));
    EXPECT_TRUE(reaches(stage, "/collections", "/AddedLater", "made"));
    EXPECT_FALSE(reaches(stage, kFill, "/AddedLater"));
    EXPECT_FALSE(reaches(stage, kKey, "/World/floor/AddedLater"));
}

TEST_F(USDLightLinkTest, ACollectionRowsExcludeWinsOverTheMembersOfACollection)
{
    const std::string deep = "    uniform token collection:set:expansionRule = \"explicitOnly\"\n"
                             "    rel collection:set:includes = [</World/hero/head>, </World/floor>]\n";
    NodePtr node = linker(readUsda(worldWithSet(deep)), 0, 1);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "made", "%set", kHero);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, "/collections", "made"));
}

TEST_F(USDLightLinkTest, ALinkInExpressionModeIsReplacedByALightCentricRow)
{
    NodePtr node = linker(readUsda(std::string(kWorld) + "def SphereLight \"spot\"\n{\n" + expressionModeBody(kLight) + expressionModeBody(kShadow) + "}\n"), 3);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, "/spot", kHero, kHead);
    setRule(node, 2, "/spot", "", "/World");
    setShadow(node, 2);
    setRule(node, 3, kKey, kHero, "");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kHero, kBody }), reachedOf(stage, "/spot"));
    EXPECT_TRUE(reachedOf(stage, "/spot", kShadow).empty());
    EXPECT_TRUE(reaches(stage, "/spot", "/Lights", kShadow));
    EXPECT_FALSE(linkOf(stage, "/spot", kLight).IsInExpressionMode());
    EXPECT_FALSE(hasAuthoredMode(stage, kKey, kLight));
}

TEST_F(USDLightLinkTest, APrimCentricRowEditsALinkWithAnAuthoredMode)
{
    NodePtr node = linker(readUsda(std::string(kWorld)
                                   + "def SphereLight \"spot\"\n{\n" + expressionModeBody(kLight) + "}\n"
                                   + "def SphereLight \"rule\"\n{\n"
                                     "    uniform token collection:lightLink:mode = \"relationship\"\n"
                                     "    uniform token collection:lightLink:expansionRule = \"explicitOnly\"\n"
                                     "    uniform bool collection:lightLink:includeRoot = 0\n"
                                     "    rel collection:lightLink:includes = [</World>, </World/hero/head>]\n"
                                     "}\n"
                                     "def SphereLight \"none\"\n{\n"
                                     "    uniform token collection:lightLink:mode = \"relationship\"\n"
                                     "    uniform bool collection:lightLink:includeRoot = 0\n"
                                     "    uniform pathExpression collection:lightLink:membershipExpression = \"/World//\"\n"
                                     "}\n"),
                          2);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, kBody, "/spot /rule /none", "");
    setPrimRule(node, 2, kHead, "", "/rule");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor, kBody }), reachedOf(stage, "/spot"));
    EXPECT_EQ(Paths({ "/World", kBody }), reachedOf(stage, "/rule"));
    EXPECT_EQ(Paths({ kBody }), reachedOf(stage, "/none"));
}

TEST_F(USDLightLinkTest, ACollectionRowReplacesACollectionInExpressionMode)
{
    // An authored expression without a mode needs none written over it.
    const std::string inferred = "    uniform pathExpression collection:set:membershipExpression = \"/World/floor//\"\n";
    for (const bool authoredMode : { true, false }) {
        SCOPED_TRACE(authoredMode);
        NodePtr node = linker(readUsda(worldWithSet(authoredMode ? expressionModeBody("set") : inferred)), 1, 1);
        ASSERT_TRUE(node != nullptr);
        setCollection(node, 1, "/Sets", "set", kHero, kHead);
        setRule(node, 1, kKey, "%set", "");

        PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Paths({ kHero, kBody }), reachedOf(stage, "/Sets", "set"));
        EXPECT_EQ(Paths({ kHero, kBody }), reachedOf(stage, kKey));
        EXPECT_EQ(authoredMode, hasAuthoredMode(stage, "/Sets", "set"));

        // With nothing included, the expression does not come back.
        setCollection(node, 1, "/Sets", "set", "", "");
        stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_TRUE(reachedOf(stage, "/Sets", "set").empty());
    }
}

TEST_F(USDLightLinkTest, APlainPathStillBringsItsSubtree)
{
    NodePtr node = linker(readUsda(kWorld), 2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, "/World", "");
    setRule(node, 2, kFill, "", kHero);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(kWorldPaths, reachedOf(stage, kKey));
    EXPECT_EQ(Paths({ "/World", kFloor }), reachedOf(stage, kFill));
}

TEST_F(USDLightLinkTest, ACollectionRowsExcludesStayOutOfTheRulesNamingIt)
{
    NodePtr node = linker(readUsda(kWorld), 3, 1);
    ASSERT_TRUE(node != nullptr);
    setCollection(node, 1, "/collections", "actors", "/World", kFloor);
    setRule(node, 1, kKey, "%actors", "");
    setRule(node, 2, kRim, "", "%actors");
    setRule(node, 3, kKey, "%actors", "");
    setShadow(node, 3);

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(kActorPaths, reachedOf(stage, kKey));
    EXPECT_EQ(kActorPaths, reachedOf(stage, kKey, kShadow));
    EXPECT_FALSE(reaches(stage, kKey, "/Lights"));
    EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, kRim));
    EXPECT_TRUE(reaches(stage, kRim, "/Lights"));
}

TEST_F(USDLightLinkTest, WhatACollectionLacksCanComeFromAnotherRowInAnyOrder)
{
    for (const bool collectionFirst : { true, false }) {
        SCOPED_TRACE(collectionFirst);
        NodePtr node = linker(readUsda(worldWithSet(kActorsBody)), 2);
        ASSERT_TRUE(node != nullptr);
        setRule(node, collectionFirst ? 1 : 2, kKey, "%set", "");
        setRule(node, collectionFirst ? 2 : 1, kKey, kFloor, "");

        const PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(kWorldPaths, reachedOf(stage, kKey));
        EXPECT_FALSE(reaches(stage, kKey, "/Lights"));
    }
}

TEST_F(USDLightLinkTest, AnExcludeWinsOverTheMembersOfACollectionInAnyOrder)
{
    const std::string deep = "    uniform token collection:set:expansionRule = \"explicitOnly\"\n"
                             "    rel collection:set:includes = [</World/hero/head>, </World/floor>]\n";
    for (const bool collectionFirst : { true, false }) {
        SCOPED_TRACE(collectionFirst);
        NodePtr node = linker(readUsda(worldWithSet(deep)), 4);
        ASSERT_TRUE(node != nullptr);
        setRule(node, collectionFirst ? 1 : 2, kKey, "%set", "");
        setRule(node, collectionFirst ? 2 : 1, kKey, "", kHero);
        setRule(node, collectionFirst ? 3 : 4, kFill, "", "%set");
        setRule(node, collectionFirst ? 4 : 3, kFill, std::string(kHead) + " " + kBody, "");

        const PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, kKey));
        EXPECT_EQ(Paths({ kBody }), reachedOf(stage, kFill));
    }
}

TEST_F(USDLightLinkTest, PrimCentricRowsEditALinkMadeFromACollection)
{
    NodePtr node = linker(readUsda(worldWithSet(kActorsBody)), 4);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, "%set", "");
    setPrimRule(node, 2, kHead, "", kKey);
    setRule(node, 3, kFill, "", "%set");
    setPrimRule(node, 4, kBody, "/Lights/*", "");

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ "/World", kHero, kBody }), reachedOf(stage, kKey));
    EXPECT_EQ(Paths({ kFloor, kBody }), reachedOf(stage, kFill));
    EXPECT_FALSE(isAuthored(stage, kRim));

    // Below an exclude too, the members and nothing else become lit.
    setRule(node, 1, kKey, "", "/World");
    setPrimRule(node, 2, "%set - /World/hero/body", kKey, "");
    setBool(node, rowKnob(kUSDLightLinkRuleEnable, 3), false);
    setBool(node, rowKnob(kUSDLightLinkRuleEnable, 4), false);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ "/World", kHero, kHead }), reachedOf(stage, kKey));
    EXPECT_EQ(Paths({ kFloor, kBody }), reachedOf(stage, kFill));
}

TEST_F(USDLightLinkTest, APrimCentricCollectionEditsAnExpressionLink)
{
    NodePtr node = linker(readUsda(worldWithSet(kActorsBody)
                                   + "def SphereLight \"spot\"\n{\n"
                                     "    uniform bool collection:lightLink:includeRoot = 0\n"
                                     "    uniform pathExpression collection:lightLink:membershipExpression = \"/World//\"\n"
                                     "}\n"),
                          1);
    ASSERT_TRUE(node != nullptr);
    setPrimRule(node, 1, "%set", "", "/spot");

    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, "/spot"));
}

TEST_F(USDLightLinkTest, AnIncludeRootCollectionKeepsTheRootOfTheLink)
{
    NodePtr node = linker(readUsda(worldWithSet("    uniform bool collection:set:includeRoot = 1\n"
                                                "    rel collection:set:excludes = </World/floor>\n")),
                          2);
    ASSERT_TRUE(node != nullptr);
    setRule(node, 1, kKey, "%set", "");
    setRule(node, 2, kFill, "", "%set");

    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(includesRoot(stage, kKey));
    EXPECT_TRUE(reaches(stage, kKey, "/AddedLater"));
    EXPECT_EQ(kActorPaths, reachedOf(stage, kKey));
    EXPECT_FALSE(includesRoot(stage, kFill));
    EXPECT_FALSE(reaches(stage, kFill, "/AddedLater"));
    EXPECT_EQ(Paths({ kFloor }), reachedOf(stage, kFill));
}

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
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/sdf/payload.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/collectionMembershipQuery.h>

#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
// /Asset/geo/{a,b} and /Asset/other, with relationships-mode collections on /Asset: geo (all of
// /Asset/geo), sel (/Asset/other alone) and onlyB (/Asset/geo/b alone); /Later, after /Asset in
// stage order, has a sel of its own holding /Asset/geo/a.
const char* const kScene = "def Xform \"Asset\" (\n"
                           "    prepend apiSchemas = [\"CollectionAPI:geo\", \"CollectionAPI:sel\", \"CollectionAPI:onlyB\"]\n"
                           ")\n{\n"
                           "    uniform token collection:geo:expansionRule = \"expandPrims\"\n"
                           "    rel collection:geo:includes = </Asset/geo>\n"
                           "    uniform token collection:sel:expansionRule = \"explicitOnly\"\n"
                           "    rel collection:sel:includes = </Asset/other>\n"
                           "    uniform token collection:onlyB:expansionRule = \"explicitOnly\"\n"
                           "    rel collection:onlyB:includes = </Asset/geo/b>\n"
                           "    def Xform \"geo\"\n    {\n"
                           "        def Mesh \"a\"\n        {\n        }\n"
                           "        def Mesh \"b\"\n        {\n        }\n"
                           "    }\n"
                           "    def Mesh \"other\"\n    {\n    }\n"
                           "}\n"
                           "def Xform \"Later\" (\n"
                           "    prepend apiSchemas = [\"CollectionAPI:sel\"]\n"
                           ")\n{\n"
                           "    uniform token collection:sel:expansionRule = \"explicitOnly\"\n"
                           "    rel collection:sel:includes = </Asset/geo/a>\n"
                           "}\n";

PXR_NS::SdfLayerRefPtr
makeLayer(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("SceneOpsCollectionRefTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return layer;
}

// kScene with, over it, expression-mode collections authorCollection() writes on /Asset: name to
// expression for each pair, each with expansionRule (expandPrims when empty).
PXR_NS::UsdStageRefPtr
makeStage(const std::vector<std::pair<std::string, std::string>>& expressions = std::vector<std::pair<std::string, std::string>>(),
          const PXR_NS::TfToken& expansionRule = PXR_NS::TfToken())
{
    PXR_NS::SdfLayerRefPtr nodeLayer = PXR_NS::SdfLayer::CreateAnonymous("SceneOpsCollectionRefTest-node");
    {
        const PXR_NS::UsdStageRefPtr nodeStage = PXR_NS::UsdStage::Open(nodeLayer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
        for (const std::pair<std::string, std::string>& expression : expressions) {
            SceneNodeAuthoring::SceneCollectionSpec spec;
            spec.name = expression.first;
            spec.expansionRule = expansionRule;
            spec.expressionMode = true;
            spec.membershipExpression = expression.second;
            std::string error;
            EXPECT_TRUE(SceneNodeAuthoring::authorCollection(nodeStage->OverridePrim(PXR_NS::SdfPath("/Asset")), spec, &error)) << error;
        }
    }
    // The anonymous sublayers must outlive the open, after which the stage holds them.
    const PXR_NS::SdfLayerRefPtr scene = makeLayer(kScene);
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("SceneOpsCollectionRefTest-root");
    root->SetSubLayerPaths({ nodeLayer->GetIdentifier(), scene->GetIdentifier() });

    return PXR_NS::UsdStage::Open(root, PXR_NS::UsdStage::LoadAll);
}

std::vector<std::string>
select(const PXR_NS::UsdStageRefPtr& stage,
       const std::string& expression,
       std::vector<std::string>* warnings = nullptr)
{
    std::vector<PXR_NS::SdfPath> paths;
    std::vector<std::string> result;
    std::string error;

    EXPECT_TRUE(SceneOps::selectPrims(stage, expression, &paths, &error, false, warnings)) << expression << ": " << error;
    for (const PXR_NS::SdfPath& path : paths) {
        result.push_back(path.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}

bool
anyContains(const std::vector<std::string>& texts,
            const std::string& part)
{
    for (const std::string& text : texts) {
        if (text.find(part) != std::string::npos) {
            return true;
        }
    }

    return false;
}

typedef std::vector<std::string> Paths;
} // anonymous namespace

TEST(SceneOpsCollectionRef, ThePathFormSelectsTheCollectionsMembers)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(Paths({ "/Asset/geo", "/Asset/geo/a", "/Asset/geo/b" }), select(stage, "/Asset.collection:geo"));
    EXPECT_EQ(Paths({ "/Asset/geo/a" }), select(stage, "/Later.collection:sel"));
}

TEST(SceneOpsCollectionRef, TheNameFormTakesTheFirstCollectionOfThatNameInStageOrder)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(Paths({ "/Asset/other" }), select(stage, "%sel"));
    EXPECT_EQ(Paths({ "/Asset/geo/b" }), select(stage, "%onlyB"));
}

TEST(SceneOpsCollectionRef, AnExpressionModeCollectionIsResolved)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage({ { "expr", "/Asset/geo/*" } });
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(Paths({ "/Asset/geo/a", "/Asset/geo/b" }), select(stage, "%expr"));
    EXPECT_EQ(Paths({ "/Asset/geo/a", "/Asset/geo/b" }), select(stage, "/Asset.collection:expr"));
}

TEST(SceneOpsCollectionRef, NestedReferencesResolve)
{
    // %:onlyB inside a collection on /Asset names /Asset's own onlyB.
    const PXR_NS::UsdStageRefPtr stage = makeStage({ { "outer", "%:onlyB + %/Asset:sel" } });
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(Paths({ "/Asset/geo/b", "/Asset/other" }), select(stage, "%outer"));
}

TEST(SceneOpsCollectionRef, AMissingCollectionMatchesNothingWithAWarningNamingIt)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> warnings;
    EXPECT_TRUE(select(stage, "/Asset.collection:nope", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "/Asset.collection:nope"));

    warnings.clear();
    EXPECT_TRUE(select(stage, "%nope", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "%nope"));

    warnings.clear();
    EXPECT_TRUE(select(stage, "/Missing.collection:geo", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "/Missing.collection:geo"));
}

TEST(SceneOpsCollectionRef, ASelfReferencingPairMatchesNothingWithUsdsErrorText)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage({ { "ping", "%/Asset:pong" }, { "pong", "%/Asset:ping" } });
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> warnings;
    EXPECT_TRUE(select(stage, "%ping", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "circular dependency")) << (warnings.empty() ? std::string() : warnings.front());
}

TEST(SceneOpsCollectionRef, ARelationshipsModeCycleMatchesNothingWithAWarning)
{
    const char* const cycle = "over \"Asset\" (\n"
                              "    prepend apiSchemas = [\"CollectionAPI:left\", \"CollectionAPI:right\"]\n"
                              ")\n{\n"
                              "    rel collection:left:includes = </Asset.collection:right>\n"
                              "    rel collection:right:includes = </Asset.collection:left>\n"
                              "}\n";
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("SceneOpsCollectionRefTest-cycle");
    const PXR_NS::SdfLayerRefPtr over = makeLayer(cycle);
    const PXR_NS::SdfLayerRefPtr scene = makeLayer(kScene);
    root->SetSubLayerPaths({ over->GetIdentifier(), scene->GetIdentifier() });
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root, PXR_NS::UsdStage::LoadAll);
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> warnings;
    EXPECT_TRUE(select(stage, "%left", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "circular dependency"));
}

TEST(SceneOpsCollectionRef, SetOperatorsMixReferencesWithPlainPaths)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    EXPECT_EQ(Paths({ "/Asset/geo/a" }), select(stage, "/Asset/geo/* - %onlyB"));
    EXPECT_EQ(Paths({ "/Asset/geo/b", "/Asset/other" }), select(stage, "%sel + /Asset.collection:onlyB"));
    EXPECT_EQ(Paths({ "/Asset/geo/b" }), select(stage, "/Asset.collection:geo & (%onlyB /Asset/other)"));
}

TEST(SceneOpsCollectionRef, ParsingAcceptsReferencesThatOnlyAStageResolves)
{
    PXR_NS::SdfPathExpression parsed;
    std::string error;

    EXPECT_TRUE(SceneOps::parsePrimExpression("%sel", &parsed, &error)) << error;
    EXPECT_TRUE(parsed.ContainsExpressionReferences());
    EXPECT_TRUE(SceneOps::parsePrimExpression("/World/a.collection:sel /World/b", &parsed, &error)) << error;
    EXPECT_TRUE(parsed.ContainsExpressionReferences());

    // A reference names one identifier.
    error.clear();
    EXPECT_FALSE(SceneOps::parsePrimExpression("%lights:key", &parsed, &error));
    EXPECT_NE(std::string::npos, error.find("lights:key")) << error;

    // Without a stage a reference selects nothing.
    std::vector<PXR_NS::SdfPath> paths(1, PXR_NS::SdfPath("/stale"));
    error.clear();
    EXPECT_TRUE(SceneOps::selectPrims(PXR_NS::UsdStageRefPtr(), "%sel", &paths, &error)) << error;
    EXPECT_TRUE(paths.empty());
}

TEST(SceneOpsCollectionRef, AReferenceReachesEverywhereAndNeedsAStage)
{
    PrimSelector::Reach reach;
    std::string error;

    ASSERT_TRUE(PrimSelector::getReach("%sel", &reach, &error)) << error;
    EXPECT_TRUE(reach.references);
    EXPECT_FALSE(reach.literalOnly);
    EXPECT_EQ(Paths(1, "/"), reach.prefixes);

    ASSERT_TRUE(PrimSelector::getReach("/World/a /World/b", &reach, &error)) << error;
    EXPECT_FALSE(reach.references);

    SceneDrawRule rule;
    rule.pattern = "/Asset.collection:geo";
    EXPECT_TRUE(SceneOps::drawRulesNeedStage(SceneDrawRules(1, rule)));
}

TEST(SceneOpsCollectionRef, AnExpressionModeCollectionSelectsWhatUsdIncludesForAPrimWithChildren)
{
    // /Asset/geo has children; USD tests prims against an expression-mode collection's
    // expression under every expansion rule, adding no descendants of a match.
    const PXR_NS::TfToken rules[] = { PXR_NS::TfToken(), PXR_NS::UsdTokens->expandPrims, PXR_NS::UsdTokens->explicitOnly, PXR_NS::UsdTokens->expandPrimsAndProperties };
    for (const PXR_NS::TfToken& rule : rules) {
        const PXR_NS::UsdStageRefPtr stage = makeStage({ { "geoExpr", "/Asset/geo" } }, rule);
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("geoExpr"));
        ASSERT_TRUE(bool(collection));
        Paths included;
        for (const PXR_NS::SdfPath& path : PXR_NS::UsdComputeIncludedPathsFromCollection(collection.ComputeMembershipQuery(), stage)) {
            if (path.IsPrimPath()) {
                included.push_back(path.GetString());
            }
        }
        std::sort(included.begin(), included.end());

        EXPECT_EQ(included, select(stage, "%geoExpr")) << rule.GetString();
        EXPECT_EQ(included, select(stage, "/Asset.collection:geoExpr")) << rule.GetString();
        EXPECT_NE(included.end(), std::find(included.begin(), included.end(), std::string("/Asset/geo"))) << rule.GetString();
    }
}

TEST(SceneOpsCollectionRef, AMissingReferenceWarnsWhenTheRestOfThePatternMatches)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> warnings;
    EXPECT_EQ(Paths({ "/Asset/other" }), select(stage, "/Asset/other + %missing", &warnings));
    EXPECT_TRUE(anyContains(warnings, "%missing"));

    SceneNodeAuthoring::PatternMatches matches;
    matches.paths.push_back(PXR_NS::SdfPath("/Asset/other"));
    matches.warnings = warnings;
    EXPECT_NE(std::string::npos, SceneNodeAuthoring::describeReferenceWarnings(matches).find("%missing"));
    matches.warnings.clear();
    EXPECT_TRUE(SceneNodeAuthoring::describeReferenceWarnings(matches).empty());
}

TEST(SceneOpsCollectionRef, TheNameFormFindsACollectionAppliedAfterAnEarlierLookup)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage();
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> warnings;
    EXPECT_TRUE(select(stage, "%late", &warnings).empty());
    EXPECT_TRUE(anyContains(warnings, "%late"));

    const PXR_NS::UsdCollectionAPI late = PXR_NS::UsdCollectionAPI::Apply(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset/other")), PXR_NS::TfToken("late"));
    ASSERT_TRUE(bool(late));
    late.CreateExpansionRuleAttr(PXR_NS::VtValue(PXR_NS::UsdTokens->explicitOnly));
    late.CreateIncludesRel().AddTarget(PXR_NS::SdfPath("/Asset/geo/a"));
    warnings.clear();
    EXPECT_EQ(Paths({ "/Asset/geo/a" }), select(stage, "%late", &warnings));
    EXPECT_TRUE(warnings.empty());

    // A collection of the same name earlier in stage order takes over.
    const PXR_NS::UsdCollectionAPI earlier = PXR_NS::UsdCollectionAPI::Apply(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset/geo")), PXR_NS::TfToken("late"));
    ASSERT_TRUE(bool(earlier));
    earlier.CreateExpansionRuleAttr(PXR_NS::VtValue(PXR_NS::UsdTokens->explicitOnly));
    earlier.CreateIncludesRel().AddTarget(PXR_NS::SdfPath("/Asset/geo/b"));
    EXPECT_EQ(Paths({ "/Asset/geo/b" }), select(stage, "%late"));
}

TEST(SceneOpsCollectionRef, ADrawRuleWithAReferenceIsRematchedOverTheWholeStageAfterALoad)
{
    // Unloaded, /World/b holds nothing, so %sel is /World/c's collection, holding /World/a.
    // Loading /World/b brings a sel earlier in stage order, holding /World/b/geo.
    const char* const asset = "def Xform \"Asset\" (\n"
                              "    prepend apiSchemas = [\"CollectionAPI:sel\"]\n"
                              ")\n{\n"
                              "    uniform token collection:sel:expansionRule = \"explicitOnly\"\n"
                              "    rel collection:sel:includes = </Asset/geo>\n"
                              "    def Xform \"geo\"\n    {\n    }\n"
                              "}\n";
    const char* const world = "def Xform \"World\"\n{\n"
                              "    def Xform \"a\"\n    {\n    }\n"
                              "    def Xform \"b\"\n    {\n    }\n"
                              "    def Xform \"c\" (\n"
                              "        prepend apiSchemas = [\"CollectionAPI:sel\"]\n"
                              "    )\n    {\n"
                              "        uniform token collection:sel:expansionRule = \"explicitOnly\"\n"
                              "        rel collection:sel:includes = </World/a>\n"
                              "    }\n"
                              "}\n";
    const PXR_NS::SdfLayerRefPtr assetLayer = makeLayer(asset);
    const PXR_NS::SdfLayerRefPtr worldLayer = makeLayer(world);
    const PXR_NS::SdfPrimSpecHandle b = worldLayer->GetPrimAtPath(PXR_NS::SdfPath("/World/b"));
    ASSERT_TRUE(bool(b));
    b->GetPayloadList().Prepend(PXR_NS::SdfPayload(assetLayer->GetIdentifier(), PXR_NS::SdfPath("/Asset")));
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(worldLayer, PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(stage));

    SceneDrawRule rule;
    rule.pattern = "%sel";
    rule.state = eSceneDrawStateHidden;
    rule.origin = "Expand1";
    const SceneDrawRules rules(1, rule);
    const auto pathsOf = [](const SceneOps::SceneDrawRuleMatches& matches) {
        Paths paths;
        for (const SceneOps::SceneDrawRuleMatch& match : matches.at(0)) {
            paths.push_back(match.path);
        }

        return paths;
    };
    SceneOps::SceneDrawRuleMatches matches;
    ASSERT_TRUE(SceneOps::matchDrawRules(stage, rules, &matches, std::function<bool()>()));
    EXPECT_EQ(Paths({ "/World/a" }), pathsOf(matches));

    stage->Load(PXR_NS::SdfPath("/World/b"));
    ASSERT_TRUE(SceneOps::rematchDrawRulesUnder(stage, rules, Paths(1, "/World/b"), &matches, std::function<bool()>()));
    SceneOps::SceneDrawRuleMatches whole;
    ASSERT_TRUE(SceneOps::matchDrawRules(stage, rules, &whole, std::function<bool()>()));

    EXPECT_EQ(Paths({ "/World/b/geo" }), pathsOf(whole));
    EXPECT_EQ(pathsOf(whole), pathsOf(matches));
}

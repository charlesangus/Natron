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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/usd/collectionAPI.h>

#include "BaseTest.h"

#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
// /Asset/geo/{a,b} and /Asset/other.
const char* const kAsset = "def Xform \"Asset\"\n{\n"
                           "    def Xform \"geo\"\n    {\n"
                           "        def Mesh \"a\"\n        {\n        }\n"
                           "        def Mesh \"b\"\n        {\n        }\n"
                           "    }\n"
                           "    def Mesh \"other\"\n    {\n    }\n"
                           "}\n";

// A prototype /proto with /proto/leaf, and /inst, a native instance of it.
const char* const kInstanced = "def Xform \"proto\"\n{\n"
                               "    def Mesh \"leaf\"\n    {\n    }\n"
                               "}\n"
                               "def Xform \"inst\" (\n    instanceable = true\n    prepend references = </proto>\n)\n{\n}\n";

PXR_NS::SdfLayerRefPtr
makeLayer(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("SceneNodeAuthoringCollectionTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return layer;
}

// A stage sublayering layers, strongest first.
PXR_NS::UsdStageRefPtr
compose(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("SceneNodeAuthoringCollectionTest-root");
    std::vector<std::string> paths;

    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        paths.push_back(layer->GetIdentifier());
    }
    root->SetSubLayerPaths(paths);

    return PXR_NS::UsdStage::Open(root, PXR_NS::UsdStage::LoadAll);
}

// Authors spec on primPath into a layer of its own, as a node's layer is authored.
PXR_NS::SdfLayerRefPtr
authorInLayer(const std::string& primPath,
              const SceneNodeAuthoring::SceneCollectionSpec& spec,
              bool* authored,
              std::string* error)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("SceneNodeAuthoringCollectionTest-node");
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);

    *authored = SceneNodeAuthoring::authorCollection(stage->OverridePrim(PXR_NS::SdfPath(primPath)), spec, error);

    return layer;
}

PXR_NS::SdfLayerRefPtr
author(const std::string& primPath,
       const SceneNodeAuthoring::SceneCollectionSpec& spec)
{
    bool authored = false;
    std::string error;
    PXR_NS::SdfLayerRefPtr layer = authorInLayer(primPath, spec, &authored, &error);

    EXPECT_TRUE(authored) << error;

    return layer;
}

SceneNodeAuthoring::SceneCollectionSpec
makeSpec(const std::string& name,
         const std::vector<std::string>& includes,
         const std::vector<std::string>& excludes = std::vector<std::string>())
{
    SceneNodeAuthoring::SceneCollectionSpec spec;

    spec.name = name;
    for (const std::string& path : includes) {
        spec.includes.push_back(PXR_NS::SdfPath(path));
    }
    for (const std::string& path : excludes) {
        spec.excludes.push_back(PXR_NS::SdfPath(path));
    }

    return spec;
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

    return result;
}

// The prims the collection name on primPath of stage holds.
std::set<std::string>
membersOf(const PXR_NS::UsdStageRefPtr& stage,
          const std::string& primPath,
          const std::string& name)
{
    std::set<std::string> result;
    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath(primPath)), PXR_NS::TfToken(name));

    if (!collection) {
        return result;
    }
    for (const PXR_NS::SdfPath& path : PXR_NS::UsdComputeIncludedPathsFromCollection(collection.ComputeMembershipQuery(), stage)) {
        result.insert(path.GetString());
    }

    return result;
}

std::vector<std::string>
toStrings(const std::vector<PXR_NS::SdfPath>& paths)
{
    std::vector<std::string> result;

    for (const PXR_NS::SdfPath& path : paths) {
        result.push_back(path.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}
} // anonymous namespace

TEST(SceneNodeAuthoringCollection, ANamespacedNameIsAuthoredWithItsExpansionRule)
{
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("render:shadowCasters", { "/Asset/geo" });
    spec.expansionRule = PXR_NS::UsdTokens->explicitOnly;
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", spec), makeLayer(kAsset) });

    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("render:shadowCasters"));
    ASSERT_TRUE(bool(collection));
    EXPECT_EQ("/Asset.collection:render:shadowCasters", collection.GetCollectionPath().GetString());
    PXR_NS::TfToken rule;
    EXPECT_TRUE(collection.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->explicitOnly, rule);
    EXPECT_EQ(std::vector<std::string>(1, "/Asset/geo"), targetsOf(collection.GetIncludesRel()));
    EXPECT_EQ(std::set<std::string>({ "/Asset/geo" }), membersOf(stage, "/Asset", "render:shadowCasters"));
}

TEST(SceneNodeAuthoringCollection, ExpandPrimsIsTheDefaultRuleAndTakesDescendants)
{
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", makeSpec("geo", { "/Asset/geo" })), makeLayer(kAsset) });

    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("geo"));
    ASSERT_TRUE(bool(collection));
    PXR_NS::TfToken rule;
    EXPECT_TRUE(collection.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->expandPrims, rule);
    EXPECT_EQ(std::set<std::string>({ "/Asset/geo", "/Asset/geo/a", "/Asset/geo/b" }), membersOf(stage, "/Asset", "geo"));
}

TEST(SceneNodeAuthoringCollection, IncludeRootWithExcludesOnlyHoldsEverythingElse)
{
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("allButB", {}, { "/Asset/geo/b" });
    spec.includeRoot = true;
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", spec), makeLayer(kAsset) });

    const std::set<std::string> members = membersOf(stage, "/Asset", "allButB");
    EXPECT_EQ(1u, members.count("/Asset/geo/a"));
    EXPECT_EQ(1u, members.count("/Asset/other"));
    EXPECT_EQ(0u, members.count("/Asset/geo/b"));
}

TEST(SceneNodeAuthoringCollection, ExpressionModeAuthorsTheExpressionAndClearsTheRelationships)
{
    // The weaker layer holds a relationships-mode collection of the same name.
    const PXR_NS::SdfLayerRefPtr weaker = author("/Asset", makeSpec("sel", { "/Asset/other" }, { "/Asset/geo/b" }));
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("sel", {});
    spec.expressionMode = true;
    spec.membershipExpression = "/Asset/geo/a";
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", spec), weaker, makeLayer(kAsset) });

    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("sel"));
    ASSERT_TRUE(bool(collection));
    EXPECT_TRUE(targetsOf(collection.GetIncludesRel()).empty());
    EXPECT_TRUE(targetsOf(collection.GetExcludesRel()).empty());
    bool includeRoot = true;
    EXPECT_TRUE(collection.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_FALSE(includeRoot);
    PXR_NS::SdfPathExpression expression;
    EXPECT_TRUE(collection.GetMembershipExpressionAttr().Get(&expression));
    EXPECT_EQ("/Asset/geo/a", expression.GetText());
    EXPECT_TRUE(collection.IsInExpressionMode());
    EXPECT_EQ(std::set<std::string>({ "/Asset/geo/a" }), membersOf(stage, "/Asset", "sel"));
}

TEST(SceneNodeAuthoringCollection, ABadExpressionFailsWithUsdsMessage)
{
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("sel", {});
    spec.expressionMode = true;
    spec.membershipExpression = "/Asset/(geo";
    bool authored = true;
    std::string error;
    const PXR_NS::SdfLayerRefPtr layer = authorInLayer("/Asset", spec, &authored, &error);

    EXPECT_FALSE(authored);
    EXPECT_NE(std::string::npos, error.find("/Asset/(geo")) << error;
    const PXR_NS::UsdStageRefPtr stage = compose({ layer, makeLayer(kAsset) });
    EXPECT_TRUE(PXR_NS::UsdCollectionAPI::GetAllCollections(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset"))).empty());
}

TEST(SceneNodeAuthoringCollection, AuthoringReplacesAnExistingCollection)
{
    SceneNodeAuthoring::SceneCollectionSpec old = makeSpec("sel", { "/Asset/geo/a" }, { "/Asset/geo/b" });
    old.expansionRule = PXR_NS::UsdTokens->explicitOnly;
    old.includeRoot = true;
    SceneNodeAuthoring::SceneCollectionSpec replacement = makeSpec("sel", { "/Asset/other" });
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", replacement), author("/Asset", old), makeLayer(kAsset) });

    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("sel"));
    ASSERT_TRUE(bool(collection));
    EXPECT_EQ(std::vector<std::string>(1, "/Asset/other"), targetsOf(collection.GetIncludesRel()));
    EXPECT_TRUE(targetsOf(collection.GetExcludesRel()).empty());
    PXR_NS::TfToken rule;
    EXPECT_TRUE(collection.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->expandPrims, rule);
    bool includeRoot = true;
    EXPECT_TRUE(collection.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_FALSE(includeRoot);
    EXPECT_EQ(std::set<std::string>({ "/Asset/other" }), membersOf(stage, "/Asset", "sel"));
}

TEST(SceneNodeAuthoringCollection, WithoutWriteExcludesTheExcludesUpstreamStay)
{
    const PXR_NS::SdfLayerRefPtr weaker = author("/Asset", makeSpec("sel", { "/Asset/geo" }, { "/Asset/geo/b" }));
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("sel", { "/Asset" });
    spec.writeExcludes = false;
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", spec), weaker, makeLayer(kAsset) });

    const PXR_NS::UsdCollectionAPI collection(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")), PXR_NS::TfToken("sel"));
    ASSERT_TRUE(bool(collection));
    EXPECT_EQ(std::vector<std::string>(1, "/Asset"), targetsOf(collection.GetIncludesRel()));
    EXPECT_EQ(std::vector<std::string>(1, "/Asset/geo/b"), targetsOf(collection.GetExcludesRel()));
}

TEST(SceneNodeAuthoringCollection, BlockingTheExpressionKeepsAnEmptyCollectionEmpty)
{
    SceneNodeAuthoring::SceneCollectionSpec upstream = makeSpec("sel", {});
    upstream.expressionMode = true;
    upstream.membershipExpression = "/Asset//*";
    SceneNodeAuthoring::SceneCollectionSpec spec = makeSpec("sel", {});
    spec.blockExpression = true;
    const PXR_NS::UsdStageRefPtr stage = compose({ author("/Asset", spec), author("/Asset", upstream), makeLayer(kAsset) });

    EXPECT_TRUE(membersOf(stage, "/Asset", "sel").empty());
}

TEST(SceneNodeAuthoringCollection, AnInvalidNameFailsAndAuthorsNothing)
{
    for (const char* name : { "1bad", "two words", "", "geo:", "includes" }) {
        bool authored = true;
        std::string error;
        const PXR_NS::SdfLayerRefPtr layer = authorInLayer("/Asset", makeSpec(name, { "/Asset/geo" }), &authored, &error);
        EXPECT_FALSE(authored) << name;
        EXPECT_NE(std::string::npos, error.find(std::string("\"") + name + "\"")) << name << ": " << error;
        const PXR_NS::UsdStageRefPtr stage = compose({ layer, makeLayer(kAsset) });
        EXPECT_TRUE(PXR_NS::UsdCollectionAPI::GetAllCollections(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset"))).empty()) << name;
    }
}

class SceneNodeAuthoringCollectionMatch
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static bool match(const std::string& body,
                      const std::string& pattern,
                      bool traverseInstanceProxies,
                      SceneNodeAuthoring::PatternMatches* matches,
                      std::string* error)
    {
        PrimPatternCache cache;
        SceneQueryPool::Lease lease;
        const ScenePayload upstream = SceneOps::appendLayer(ScenePayload(), makeLayer(body), 1);

        return SceneNodeAuthoring::matchPattern(&cache, upstream, pattern, SceneEvaluationContext(), 0, SceneNodeAuthoring::PatternFilter(), &lease, matches, error, traverseInstanceProxies);
    }
};

TEST_F(SceneNodeAuthoringCollectionMatch, APatternMatchingTwoPrimsGivesBoth)
{
    SceneNodeAuthoring::PatternMatches matches;
    std::string error;

    ASSERT_TRUE(match(kAsset, "/Asset/geo/*", false, &matches, &error)) << error;
    EXPECT_EQ(std::vector<std::string>({ "/Asset/geo/a", "/Asset/geo/b" }), toStrings(matches.paths));
}

TEST_F(SceneNodeAuthoringCollectionMatch, APatternMatchingNothingGivesNoTargetsAndAWarning)
{
    SceneNodeAuthoring::PatternMatches matches;
    std::string error;

    ASSERT_TRUE(match(kAsset, "/Asset/missing/*", false, &matches, &error)) << error;
    EXPECT_TRUE(matches.paths.empty());
    const std::string warning = SceneNodeAuthoring::describeNoMatch("/Asset/missing/*", matches, "the collection is empty");
    EXPECT_NE(std::string::npos, warning.find("/Asset/missing/*")) << warning;
    EXPECT_NE(std::string::npos, warning.find("matches no prim")) << warning;
}

TEST_F(SceneNodeAuthoringCollectionMatch, InstanceProxiesMatchOnlyWhenAsked)
{
    SceneNodeAuthoring::PatternMatches matches;
    std::string error;

    ASSERT_TRUE(match(kInstanced, "//leaf", false, &matches, &error)) << error;
    EXPECT_EQ(std::vector<std::string>(1, "/proto/leaf"), toStrings(matches.paths));

    ASSERT_TRUE(match(kInstanced, "//leaf", true, &matches, &error)) << error;
    EXPECT_EQ(std::vector<std::string>({ "/inst/leaf", "/proto/leaf" }), toStrings(matches.paths));
}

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
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> MoveList;

// An input scene, the layer the moves are authored into, and the stage composing the one over the
// other.
struct MoveScene {
    PXR_NS::SdfLayerRefPtr input;
    PXR_NS::UsdStageRefPtr inputStage;
    PXR_NS::SdfLayerRefPtr edits;
    PXR_NS::SdfLayerRefPtr root;
    PXR_NS::UsdStageRefPtr stage;
    std::vector<SceneMoveRetarget> retargets;
};

PXR_NS::SdfLayerRefPtr
importLayer(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return layer;
}

// Gathers the retargets of moves on input, authors them through authorMoves(), and composes the
// result. editsBody is authored into the edit layer first, for the prims a caller defines itself.
bool
moveScene(const std::string& inputBody,
          const MoveList& moves,
          MoveScene* scene,
          bool reactivateTargets = true,
          const std::string& editsBody = std::string())
{
    scene->input = importLayer(inputBody);
    scene->inputStage = PXR_NS::UsdStage::Open(scene->input);
    if (!scene->inputStage) {
        return false;
    }
    SceneOps::gatherMoveRetargets(scene->inputStage, moves, &scene->retargets);
    scene->edits = importLayer(editsBody);
    std::string error;
    if (!SceneOps::authorMoves(scene->edits, moves, scene->retargets, reactivateTargets, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    scene->root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    scene->root->SetSubLayerPaths({ scene->edits->GetIdentifier(), scene->input->GetIdentifier() });
    scene->stage = PXR_NS::UsdStage::Open(scene->root);

    return bool(scene->stage);
}

const SceneMoveRetarget*
findRetarget(const std::vector<SceneMoveRetarget>& retargets,
             const std::string& property)
{
    for (const SceneMoveRetarget& retarget : retargets) {
        if (retarget.property == PXR_NS::SdfPath(property)) {
            return &retarget;
        }
    }

    return nullptr;
}

std::vector<PXR_NS::SdfPath>
relationshipTargets(const PXR_NS::UsdStageRefPtr& stage,
                    const std::string& property)
{
    std::vector<PXR_NS::SdfPath> targets;
    const PXR_NS::UsdRelationship relationship = stage->GetRelationshipAtPath(PXR_NS::SdfPath(property));

    EXPECT_TRUE(relationship.IsValid()) << property;
    if (relationship) {
        relationship.GetTargets(&targets);
    }

    return targets;
}

bool
isActivePrim(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim && prim.IsActive() && prim.IsDefined();
}

bool
isInactivePrim(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim && !prim.IsActive();
}
} // anonymous namespace

TEST(SceneMoveTest, MappedPathTakesTheMovesInOrder)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };

    EXPECT_EQ(PXR_NS::SdfPath("/x/a"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/a")));
    EXPECT_EQ(PXR_NS::SdfPath("/y/b/c"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/a/b/c")));
    EXPECT_EQ(PXR_NS::SdfPath("/y/b.size"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/a/b.size")));
    EXPECT_EQ(PXR_NS::SdfPath("/x/a/d"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/a/d")));
    EXPECT_EQ(PXR_NS::SdfPath("/ab"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/ab")));
    EXPECT_EQ(PXR_NS::SdfPath("/z"), SceneOps::mapMovedPath(moves, PXR_NS::SdfPath("/z")));
}

TEST(SceneMoveTest, SiblingMovesCarryARelationshipBetweenThem)
{
    const std::string input = "def Xform \"a\"\n{\n"
                              "    rel link = </b/target>\n"
                              "    rel own = </a/kid>\n"
                              "    def Xform \"kid\"\n    {\n    }\n}\n"
                              "def Xform \"b\"\n{\n"
                              "    def Xform \"target\"\n    {\n    }\n}\n";
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/c") },
        { PXR_NS::SdfPath("/b"), PXR_NS::SdfPath("/d") },
    };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene));

    ASSERT_EQ(1u, scene.retargets.size());
    const SceneMoveRetarget* link = findRetarget(scene.retargets, "/c.link");
    ASSERT_NE(nullptr, link);
    EXPECT_FALSE(link->isConnection);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/d/target") }, link->targets);

    EXPECT_TRUE(isActivePrim(scene.stage, "/c"));
    EXPECT_TRUE(isActivePrim(scene.stage, "/c/kid"));
    EXPECT_TRUE(isActivePrim(scene.stage, "/d/target"));
    EXPECT_TRUE(isInactivePrim(scene.stage, "/a"));
    EXPECT_TRUE(isInactivePrim(scene.stage, "/b"));
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/d/target") }, relationshipTargets(scene.stage, "/c.link"));
    // A target inside the moved prim is carried by the reference alone.
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/c/kid") }, relationshipTargets(scene.stage, "/c.own"));
}

TEST(SceneMoveTest, NestedMoveFollowsItsOuterMove)
{
    const std::string input = "def Xform \"a\"\n{\n"
                              "    rel toC = </a/b/c>\n"
                              "    def Xform \"b\"\n    {\n"
                              "        rel toA = </a>\n"
                              "        def Xform \"c\"\n        {\n        }\n"
                              "    }\n"
                              "    def Xform \"d\"\n    {\n    }\n}\n"
                              "def Xform \"x\"\n{\n}\n"
                              "def Xform \"y\"\n{\n}\n";
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene));

    ASSERT_EQ(2u, scene.retargets.size());
    const SceneMoveRetarget* toC = findRetarget(scene.retargets, "/x/a.toC");
    ASSERT_NE(nullptr, toC);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/y/b/c") }, toC->targets);
    const SceneMoveRetarget* toA = findRetarget(scene.retargets, "/y/b.toA");
    ASSERT_NE(nullptr, toA);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/x/a") }, toA->targets);

    EXPECT_TRUE(isActivePrim(scene.stage, "/x/a"));
    EXPECT_TRUE(isActivePrim(scene.stage, "/x/a/d"));
    EXPECT_TRUE(isActivePrim(scene.stage, "/y/b"));
    EXPECT_TRUE(isActivePrim(scene.stage, "/y/b/c"));
    EXPECT_TRUE(isInactivePrim(scene.stage, "/a"));
    EXPECT_TRUE(isInactivePrim(scene.stage, "/x/a/b"));
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/y/b/c") }, relationshipTargets(scene.stage, "/x/a.toC"));
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/x/a") }, relationshipTargets(scene.stage, "/y/b.toA"));
}

TEST(SceneMoveTest, ConnectionFromOutsideIntoAMovedPrimIsRetargeted)
{
    const std::string input = "def Material \"mat\"\n{\n"
                              "    token outputs:surface.connect = </shaders/surface.outputs:surface>\n}\n"
                              "def Scope \"shaders\"\n{\n"
                              "    def Shader \"surface\"\n    {\n"
                              "        uniform token info:id = \"UsdPreviewSurface\"\n"
                              "        token outputs:surface\n"
                              "    }\n}\n";
    const MoveList moves = { { PXR_NS::SdfPath("/shaders"), PXR_NS::SdfPath("/library") } };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene));

    ASSERT_EQ(1u, scene.retargets.size());
    const SceneMoveRetarget* connection = findRetarget(scene.retargets, "/mat.outputs:surface");
    ASSERT_NE(nullptr, connection);
    EXPECT_TRUE(connection->isConnection);
    EXPECT_TRUE(connection->typeName == PXR_NS::SdfValueTypeNames->Token);

    const PXR_NS::UsdAttribute attribute = scene.stage->GetAttributeAtPath(PXR_NS::SdfPath("/mat.outputs:surface"));
    ASSERT_TRUE(attribute.IsValid());
    std::vector<PXR_NS::SdfPath> connections;
    attribute.GetConnections(&connections);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/library/surface.outputs:surface") }, connections);
    EXPECT_TRUE(isActivePrim(scene.stage, "/library/surface"));
}

TEST(SceneMoveTest, BindingFromAMovedPrimToAnUnmovedMaterialIsKept)
{
    const std::string input = "def Scope \"mtl\"\n{\n"
                              "    def Material \"red\"\n    {\n    }\n}\n"
                              "def Xform \"geo\"\n{\n"
                              "    def Mesh \"box\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                              "        rel material:binding = </mtl/red>\n"
                              "    }\n}\n";
    const MoveList moves = { { PXR_NS::SdfPath("/geo"), PXR_NS::SdfPath("/set/geo") } };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene, true, "def Xform \"set\"\n{\n}\n"));

    ASSERT_EQ(1u, scene.retargets.size());
    const SceneMoveRetarget* binding = findRetarget(scene.retargets, "/set/geo/box.material:binding");
    ASSERT_NE(nullptr, binding);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/mtl/red") }, binding->targets);

    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/mtl/red") }, relationshipTargets(scene.stage, "/set/geo/box.material:binding"));
    const PXR_NS::UsdPrim box = scene.stage->GetPrimAtPath(PXR_NS::SdfPath("/set/geo/box"));
    ASSERT_TRUE(box.IsValid());
    const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(box).ComputeBoundMaterial();
    EXPECT_EQ(PXR_NS::SdfPath("/mtl/red"), bound.GetPath());
}

TEST(SceneMoveTest, UnreactivatedTargetKeepsTheSourcesDeactivation)
{
    const std::string input = "def Xform \"a\"\n{\n}\n";
    const MoveList moves = { { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/b") } };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene, false));

    EXPECT_TRUE(scene.retargets.empty());
    EXPECT_TRUE(isInactivePrim(scene.stage, "/a"));
    EXPECT_TRUE(isInactivePrim(scene.stage, "/b"));
}

TEST(SceneMoveTest, UnmovedLinksNeedNoRetarget)
{
    const std::string input = "def Xform \"a\"\n{\n}\n"
                              "def Xform \"p\"\n{\n"
                              "    rel link = </q>\n}\n"
                              "def Xform \"q\"\n{\n}\n";
    const MoveList moves = { { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/b") } };
    MoveScene scene;

    ASSERT_TRUE(moveScene(input, moves, &scene));

    EXPECT_TRUE(scene.retargets.empty());
    EXPECT_TRUE(isActivePrim(scene.stage, "/b"));
    EXPECT_EQ(std::vector<PXR_NS::SdfPath> { PXR_NS::SdfPath("/q") }, relationshipTargets(scene.stage, "/p.link"));
}

namespace {
SceneLoadSetPtr
loadSetOf(const std::vector<SceneLoadSet::Entry>& entries)
{
    return SceneLoadSet::minimal(entries);
}

std::vector<std::string>
sortedReach(const std::vector<std::string>& in)
{
    std::vector<std::string> sorted = in;
    std::sort(sorted.begin(), sorted.end());

    return sorted;
}
} // anonymous namespace

TEST(SceneMoveTest, LoadSetOfTwoMovesReadsEachSourceInPlaceOfItsTarget)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/b"), PXR_NS::SdfPath("/y/b") },
    };
    const SceneLoadSetPtr output = loadSetOf({ { "/", SceneLoadSet::eRuleNone }, { "/x/a", SceneLoadSet::eRuleAll }, { "/y/b/k", SceneLoadSet::eRuleAll } });

    const SceneLoadSetPtr input = SceneOps::mapMovesLoadSet(output, moves);

    ASSERT_TRUE(input.get() != NULL);
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/a"));
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/a/z"));
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/b/k"));
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/x/a"));
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/y/b/k"));
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/c"));
}

TEST(SceneMoveTest, LoadSetOfNestedMovesFollowsTheChain)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };
    const SceneLoadSetPtr output = loadSetOf({ { "/", SceneLoadSet::eRuleNone }, { "/y/b", SceneLoadSet::eRuleAll } });

    const SceneLoadSetPtr input = SceneOps::mapMovesLoadSet(output, moves);

    ASSERT_TRUE(input.get() != NULL);
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/a/b"));
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/a/b/c"));
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/a/d"));
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/y/b"));
}

TEST(SceneMoveTest, NullLoadSetStaysNull)
{
    const MoveList moves = { { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") } };

    EXPECT_TRUE(SceneOps::mapMovesLoadSet(SceneLoadSetPtr(), moves).get() == NULL);
}

TEST(SceneMoveTest, VacatedSourceLoadsNothingOfItsOwn)
{
    const MoveList moves = { { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") } };
    const SceneLoadSetPtr output = loadSetOf({ { "/", SceneLoadSet::eRuleNone }, { "/a", SceneLoadSet::eRuleAll }, { "/c", SceneLoadSet::eRuleAll } });

    const SceneLoadSetPtr input = SceneOps::mapMovesLoadSet(output, moves);

    ASSERT_TRUE(input.get() != NULL);
    EXPECT_EQ(SceneLoadSet::eRuleNone, input->getRuleAt("/a"));
    EXPECT_EQ(SceneLoadSet::eRuleAll, input->getRuleAt("/c"));
}

TEST(SceneMoveTest, ReachOfTwoMovesMovesSourcesAndKeepsAncestors)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/p/b"), PXR_NS::SdfPath("/y/b") },
    };
    std::vector<std::string> out;

    SceneOps::mapMovesReach(moves, { "/a/k", "/p", "/q" }, &out);

    const std::vector<std::string> expected = { "/p", "/q", "/x/a/k", "/y/b" };
    EXPECT_EQ(expected, sortedReach(out));
}

TEST(SceneMoveTest, ReachOfNestedMovesFollowsTheChain)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };
    std::vector<std::string> out;

    SceneOps::mapMovesReach(moves, { "/a/b/c" }, &out);

    EXPECT_EQ(std::vector<std::string> { "/y/b/c" }, out);
}

TEST(SceneMoveTest, MovedPathToInputUndoesTheMovesInReverse)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };

    EXPECT_EQ(PXR_NS::SdfPath("/a/b/c"), SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/y/b/c")));
    EXPECT_EQ(PXR_NS::SdfPath("/a/d"), SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/x/a/d")));
    EXPECT_EQ(PXR_NS::SdfPath("/a/b.size"), SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/y/b.size")));
    EXPECT_EQ(PXR_NS::SdfPath("/z"), SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/z")));
}

TEST(SceneMoveTest, MovedPathToInputIsEmptyForAVacatedSource)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
    };

    EXPECT_TRUE(SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/a")).IsEmpty());
    EXPECT_TRUE(SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/a/k")).IsEmpty());
    EXPECT_TRUE(SceneOps::mapMovedPathToInput(moves, PXR_NS::SdfPath("/x/a/b")).IsEmpty());
}

TEST(SceneMoveTest, MovedPathToInputRoundTripsMappedPath)
{
    const MoveList moves = {
        { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/x/a") },
        { PXR_NS::SdfPath("/x/a/b"), PXR_NS::SdfPath("/y/b") },
        { PXR_NS::SdfPath("/m"), PXR_NS::SdfPath("/n") },
    };
    const char* const paths[] = { "/a", "/a/b", "/a/b/c", "/a/b.size", "/a/d/e", "/m/k", "/ab", "/z" };

    for (const char* path : paths) {
        const PXR_NS::SdfPath input(path);
        EXPECT_EQ(input, SceneOps::mapMovedPathToInput(moves, SceneOps::mapMovedPath(moves, input))) << path;
    }
}

namespace {
// An asset whose /Asset/Look points into /Asset/Geo, so a relationship authored across the
// reference arc follows a relocate of Geo.
const char* const kRelocAsset = "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n)\n"
                                "def Xform \"Asset\"\n{\n"
                                "    def Xform \"Geo\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n"
                                "    def Scope \"Look\"\n    {\n        rel target = </Asset/Geo/m>\n    }\n}\n";

bool
writeFile(const std::string& path,
          const std::string& text)
{
    std::ofstream out(path.c_str());

    out << text;

    return bool(out);
}

PXR_NS::SdfLayerRefPtr
nodeLayer(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneMoveTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return layer;
}

// The scene /World/Asset references assetPath into, and that scene with /World/Asset/Geo
// relocated to /World/Moved by a layer on top.
struct RelocScene {
    ScenePayload input;
    PXR_NS::SdfLayerRefPtr relocates;
    ScenePayload relocated;
};

bool
relocScene(const std::string& assetPath,
           RelocScene* scene)
{
    scene->input = SceneOps::appendLayer(ScenePayload(), nodeLayer("def Xform \"World\"\n{\n    def \"Asset\" (\n        references = @" + assetPath + "@\n    )\n    {\n    }\n}\n"), 1);
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene->input);
    if (!stage) {
        return false;
    }
    std::string reason;
    EXPECT_TRUE(SceneOps::canRelocate(scene->input, stage, PXR_NS::SdfPath("/World/Asset/Geo"), PXR_NS::SdfPath("/World/Moved"), &reason)) << reason;
    scene->relocates = SceneOps::createNodeLayer("SceneMoveTest");
    SceneOps::authorRelocates(scene->relocates, { { PXR_NS::SdfPath("/World/Asset/Geo"), PXR_NS::SdfPath("/World/Moved") } });
    scene->relocated = SceneOps::appendLayer(scene->input, scene->relocates, 2);

    return true;
}
} // anonymous namespace

TEST(SceneMoveTest, RelocatedPrimUnderAReferenceTakesItsDescendantsAndLinks)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string assetPath = tmp.filePath(QString::fromUtf8("asset.usda")).toStdString();
    ASSERT_TRUE(writeFile(assetPath, kRelocAsset));
    RelocScene scene;
    ASSERT_TRUE(relocScene(assetPath, &scene));

    const PXR_NS::SdfRelocates authored = scene.relocates->GetRelocates();
    ASSERT_EQ(1u, authored.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Asset/Geo"), authored[0].first);
    EXPECT_EQ(PXR_NS::SdfPath("/World/Moved"), authored[0].second);

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene.relocated);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Moved")).IsDefined());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Moved/m")).IsDefined());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo")).IsValid());
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/World/Moved/m") }), relationshipTargets(stage, "/World/Asset/Look.target"));

    SceneOps::authorRelocates(scene.relocates, {});
    EXPECT_TRUE(scene.relocates->GetRelocates().empty());
}

TEST(SceneMoveTest, PrimsTheScenesOwnLayersHoldCannotBeRelocated)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string assetPath = tmp.filePath(QString::fromUtf8("asset.usda")).toStdString();
    ASSERT_TRUE(writeFile(assetPath, kRelocAsset));
    RelocScene scene;
    ASSERT_TRUE(relocScene(assetPath, &scene));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene.input);
    ASSERT_TRUE(static_cast<bool>(stage));

    std::string reason;
    EXPECT_FALSE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath("/World/Asset"), PXR_NS::SdfPath("/World/Moved"), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_FALSE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath("/World"), PXR_NS::SdfPath("/Other"), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_FALSE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::SdfPath("/Other"), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_FALSE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath("/World/Asset/Geo"), PXR_NS::SdfPath("/World/Asset/Geo/Deeper"), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_FALSE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath("/World/Missing/Geo"), PXR_NS::SdfPath("/World/Moved"), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_TRUE(SceneOps::canRelocate(scene.input, stage, PXR_NS::SdfPath("/World/Asset/Look"), PXR_NS::SdfPath("/Look"), &reason)) << reason;

    // A file a node's entry layer sublayers, as a reader's does, is the scene's own layer stack.
    const std::string scenePath = tmp.filePath(QString::fromUtf8("scene.usda")).toStdString();
    ASSERT_TRUE(writeFile(scenePath, "#usda 1.0\ndef Xform \"World\"\n{\n    def Xform \"Geo\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n}\n"));
    const PXR_NS::SdfLayerRefPtr fileLayer = PXR_NS::SdfLayer::FindOrOpen(scenePath);
    ASSERT_TRUE(static_cast<bool>(fileLayer));
    const PXR_NS::SdfLayerRefPtr entry = SceneOps::createNodeLayer("SceneMoveTest");
    entry->InsertSubLayerPath(fileLayer->GetIdentifier());
    const ScenePayload read = SceneOps::appendLayer(ScenePayload(), entry, 3);
    const PXR_NS::UsdStageRefPtr readStage = SceneOps::compose(read);
    ASSERT_TRUE(static_cast<bool>(readStage));
    ASSERT_TRUE(readStage->GetPrimAtPath(PXR_NS::SdfPath("/World/Geo")).IsDefined());
    reason.clear();
    EXPECT_FALSE(SceneOps::canRelocate(read, readStage, PXR_NS::SdfPath("/World/Geo"), PXR_NS::SdfPath("/World/Moved"), &reason));
    EXPECT_NE(std::string::npos, reason.find("scene.usda")) << reason;
}

TEST(SceneMoveTest, ALocalOpinionBelowTheSourceRefusesTheRelocate)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string assetPath = tmp.filePath(QString::fromUtf8("asset.usda")).toStdString();
    ASSERT_TRUE(writeFile(assetPath, kRelocAsset));
    RelocScene scene;
    ASSERT_TRUE(relocScene(assetPath, &scene));

    const char* const overs[] = {
        "over \"World\"\n{\n    over \"Asset\"\n    {\n        over \"Geo\"\n        {\n            over \"m\"\n            {\n                custom double size = 2\n            }\n        }\n    }\n}\n",
        "over \"World\"\n{\n    over \"Asset\" (\n        variants = {\n            string look = \"a\"\n        }\n        prepend variantSets = \"look\"\n    )\n    {\n        variantSet \"look\" = {\n            \"a\" {\n                over \"Geo\"\n                {\n                    over \"m\"\n                    {\n                    }\n                }\n            }\n        }\n    }\n}\n",
    };
    for (const char* over : overs) {
        const ScenePayload edited = SceneOps::appendLayer(scene.input, nodeLayer(over), 4);
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(edited);
        ASSERT_TRUE(static_cast<bool>(stage));
        std::string reason;
        EXPECT_FALSE(SceneOps::canRelocate(edited, stage, PXR_NS::SdfPath("/World/Asset/Geo"), PXR_NS::SdfPath("/World/Moved"), &reason)) << over;
        EXPECT_FALSE(reason.empty()) << over;
    }
}

TEST(SceneMoveTest, RelocateComposesAfterItsRootIsGrafted)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string assetPath = tmp.filePath(QString::fromUtf8("asset.usda")).toStdString();
    ASSERT_TRUE(writeFile(assetPath, kRelocAsset));
    RelocScene scene;
    ASSERT_TRUE(relocScene(assetPath, &scene));

    SceneReparentArgs args;
    args.inputs = { scene.relocated };
    args.destinationPath = "/T1";
    args.destinationType = "Xform";
    args.ancestorType = "Xform";
    args.layerTag = "SceneMoveTest";
    SceneGraftMemo memo;
    ScenePayload output;
    std::string error;
    ASSERT_TRUE(SceneOps::reparentRoots(args, &memo, &output, NULL, NULL, &error)) << error;

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/World/Moved/m")).IsDefined());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/World/Asset/Geo")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).IsValid());
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/T1/World/Moved/m") }), relationshipTargets(stage, "/T1/World/Asset/Look.target"));
}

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

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/inherits.h>

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDRestructure.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kLocalScene = "#usda 1.0\n"
                                "def Xform \"World\"\n{\n"
                                "    def Xform \"a\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n"
                                "    def Xform \"b\"\n    {\n    }\n"
                                "}\n"
                                "def Scope \"existing\"\n{\n}\n"
                                "def Xform \"other\"\n{\n    def Xform \"a\"\n    {\n    }\n}\n";

const char* const kTransformScene = "#usda 1.0\n"
                                    "def Xform \"World\"\n{\n"
                                    "    def Xform \"s\"\n    {\n"
                                    "        double3 xformOp:scale = (2, 2, 2)\n"
                                    "        uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                                    "    }\n"
                                    "    def Scope \"scope\"\n    {\n    }\n"
                                    "}\n";

const char* const kRenameScene = "#usda 1.0\n"
                                 "def Xform \"World\"\n{\n"
                                 "    def Camera \"cam\"\n    {\n    }\n"
                                 "    def Mesh \"body\"\n    {\n"
                                 "        rel material:binding = </Looks/mat>\n"
                                 "    }\n"
                                 "    def Xform \"piece\"\n    {\n"
                                 "        def Xform \"piece\"\n        {\n        }\n"
                                 "    }\n"
                                 "}\n"
                                 "def Scope \"Looks\"\n{\n    def Material \"mat\"\n    {\n    }\n}\n"
                                 "def Xform \"char_bob_left\"\n{\n}\n"
                                 "def Xform \"char_bob_right\"\n{\n}\n";

const char* const kDuplicateScene = "#usda 1.0\n"
                                    "def Xform \"World\"\n{\n"
                                    "    def Xform \"a\" (\n        kind = \"component\"\n    )\n    {\n"
                                    "        def Mesh \"m\"\n        {\n"
                                    "            rel material:binding = </Looks/mat>\n"
                                    "            rel inner = </World/a/n>\n"
                                    "        }\n"
                                    "        def Xform \"n\"\n        {\n        }\n"
                                    "    }\n"
                                    "    def Xform \"b\"\n    {\n    }\n"
                                    "    def Xform \"off\" (\n        active = false\n    )\n    {\n"
                                    "        def Mesh \"m\"\n        {\n        }\n"
                                    "    }\n"
                                    "    def Xform \"hidden\"\n    {\n"
                                    "        token visibility = \"invisible\"\n"
                                    "        def Mesh \"m\"\n        {\n        }\n"
                                    "    }\n"
                                    "}\n"
                                    "def Scope \"Looks\"\n{\n    def Material \"mat\"\n    {\n    }\n}\n";

const char* const kCollectionScene = "#usda 1.0\n"
                                     "def Xform \"Geometry\"\n{\n"
                                     "    def Xform \"orig\"\n    {\n"
                                     "        def Xform \"lamp\" (\n            prepend apiSchemas = [\"CollectionAPI:lights\"]\n        )\n        {\n"
                                     "            uniform token collection:lights:expansionRule = \"expandPrims\"\n"
                                     "            rel collection:lights:includes = </Geometry/orig/lamp/bulb>\n"
                                     "            def Xform \"bulb\"\n            {\n            }\n"
                                     "            def Xform \"shade\"\n            {\n            }\n"
                                     "        }\n"
                                     "    }\n"
                                     "}\n";

const char* const kAsset = "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n)\n"
                           "def Xform \"Asset\"\n{\n"
                           "    def Xform \"Geo\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n"
                           "    def Scope \"Look\"\n    {\n        rel target = </Asset/Geo/m>\n    }\n}\n";

// kAsset with a link from inside Geo to outside it.
const char* const kLinkedAsset = "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n)\n"
                                 "def Xform \"Asset\"\n{\n"
                                 "    def Xform \"Geo\"\n    {\n        def Mesh \"m\"\n        {\n            rel look = </Asset/Look>\n        }\n    }\n"
                                 "    def Scope \"Look\"\n    {\n        rel target = </Asset/Geo/m>\n    }\n}\n";

const char* const kVariantArcScene = "#usda 1.0\n"
                                     "def Xform \"World\"\n{\n"
                                     "    def Xform \"vr\" (\n        variants = {\n            string look = \"withRef\"\n        }\n        prepend variantSets = \"look\"\n    )\n    {\n"
                                     "        variantSet \"look\" = {\n            \"withRef\" (\n                references = @./asset.usda@</Asset>\n            ) {\n            }\n        }\n    }\n"
                                     "}\n";

const char* const kNestedAsset = "#usda 1.0\n(\n    defaultPrim = \"Outer\"\n)\n"
                                 "def Xform \"Outer\"\n{\n"
                                 "    def Xform \"Inner\" (\n        references = @./asset.usda@</Asset>\n    )\n    {\n    }\n}\n";

const char* const kArcScene = "#usda 1.0\n"
                              "class Scope \"Cls\"\n{\n    def Scope \"fromClass\"\n    {\n    }\n}\n"
                              "def Xform \"World\"\n{\n"
                              "    def Xform \"r\" (\n        inherits = </Cls>\n        references = @./asset.usda@</Asset>\n    )\n    {\n    }\n"
                              "    def Xform \"p\" (\n        payload = @./asset.usda@</Asset>\n    )\n    {\n    }\n"
                              "    def Xform \"n\" (\n        references = @./nested.usda@\n    )\n    {\n    }\n"
                              "}\n";

template <typename KNOB>
KNOB*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
}

bool
writeFile(const QString& path,
          const char* text)
{
    QFile file(path);

    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }

    return file.write(text) >= 0;
}

PXR_NS::UsdPrim
primAt(const PXR_NS::UsdStageRefPtr& stage,
       const char* path)
{
    return stage->GetPrimAtPath(PXR_NS::SdfPath(path));
}

PXR_NS::GfVec3d
worldTranslationAt(const PXR_NS::UsdStageRefPtr& stage,
                   const char* path)
{
    PXR_NS::UsdGeomXformCache cache;

    return cache.GetLocalToWorldTransform(primAt(stage, path)).ExtractTranslation();
}

PXR_NS::TfToken
visibilityAt(const PXR_NS::UsdStageRefPtr& stage,
             const char* path)
{
    return PXR_NS::UsdGeomImageable(primAt(stage, path)).ComputeVisibility();
}

PXR_NS::TfToken
kindAt(const PXR_NS::UsdStageRefPtr& stage,
       const char* path)
{
    PXR_NS::TfToken kind;

    PXR_NS::UsdModelAPI(primAt(stage, path)).GetKind(&kind);

    return kind;
}

PXR_NS::SdfPathVector
targetsOf(const PXR_NS::UsdStageRefPtr& stage,
          const char* path,
          const char* relationship)
{
    PXR_NS::SdfPathVector targets;

    primAt(stage, path).GetRelationship(PXR_NS::TfToken(relationship)).GetTargets(&targets);

    return targets;
}
} // anonymous namespace

class USDRestructureTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload,
                                                     std::string* error)
    {
        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, error);
    }

    // The node's composed stage, or null after a failed evaluation.
    static PXR_NS::UsdStageRefPtr composeNode(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload, &error)) << error;

        return SceneOps::compose(payload);
    }

    // A node of pluginID named name, its inputs connected in order.
    NodePtr node(const char* pluginID,
                 const char* name,
                 const std::vector<NodePtr>& inputs = std::vector<NodePtr>())
    {
        NodePtr result = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(result)) << pluginID;
        if (!result) {
            return result;
        }
        result->setScriptName(name);
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            EXPECT_TRUE(result->connectInput(inputs[i], (int)i)) << name << " input " << i;
        }

        return result;
    }

    // A USDRead of kLocalScene, written into _tmp.
    NodePtr localScene()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/local.usda");
        EXPECT_TRUE(writeFile(path, kLocalScene));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRead of kRenameScene, written into _tmp.
    NodePtr renameScene()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/rename.usda");
        EXPECT_TRUE(writeFile(path, kRenameScene));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRestructure on input renaming pattern's matches from oldName to newName.
    NodePtr renamer(const NodePtr& input,
                    const std::string& pattern,
                    const std::string& oldName,
                    const std::string& newName)
    {
        NodePtr result = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure1", { input });
        if (result) {
            setChoice(result, kUSDRestructureParamOperation, (int)USDRestructure::eOperationRename);
            KnobString* patternKnob = getKnob<KnobString>(result, kUSDRestructureParamPrimPattern);
            KnobString* oldKnob = getKnob<KnobString>(result, kUSDRestructureParamOldName);
            KnobString* newKnob = getKnob<KnobString>(result, kUSDRestructureParamNewName);
            EXPECT_TRUE(patternKnob != NULL);
            EXPECT_TRUE(oldKnob != NULL);
            EXPECT_TRUE(newKnob != NULL);
            if (patternKnob && oldKnob && newKnob) {
                patternKnob->setValue(pattern);
                oldKnob->setValue(oldName);
                newKnob->setValue(newName);
            }
        }

        return result;
    }

    // A USDRead of kTransformScene, written into _tmp.
    NodePtr transformScene()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/transform.usda");
        EXPECT_TRUE(writeFile(path, kTransformScene));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRead of kDuplicateScene, written into _tmp.
    NodePtr duplicateScene()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/duplicate.usda");
        EXPECT_TRUE(writeFile(path, kDuplicateScene));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRead of kCollectionScene, written into _tmp.
    NodePtr collectionScene()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/collections.usda");
        EXPECT_TRUE(writeFile(path, kCollectionScene));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRestructure on input making total copies of pattern's matches in sourceMode.
    NodePtr duplicator(const NodePtr& input,
                       const std::string& pattern,
                       int sourceMode,
                       int total)
    {
        NodePtr result = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure1", { input });
        if (result) {
            setChoice(result, kUSDRestructureParamOperation, (int)USDRestructure::eOperationDuplicate);
            setChoice(result, kUSDRestructureParamSourceMode, sourceMode);
            KnobString* patternKnob = getKnob<KnobString>(result, kUSDRestructureParamPrimPattern);
            KnobInt* totalKnob = getKnob<KnobInt>(result, kUSDRestructureParamTotalNumber);
            EXPECT_TRUE(patternKnob != NULL);
            EXPECT_TRUE(totalKnob != NULL);
            if (patternKnob && totalKnob) {
                patternKnob->setValue(pattern);
                totalKnob->setValue(total);
            }
        }

        return result;
    }

    // A USDRead of kArcScene, with the files it composes, written into _tmp.
    NodePtr arcScene(const char* text = kArcScene)
    {
        EXPECT_TRUE(_tmp.isValid());
        EXPECT_TRUE(writeFile(_tmp.path() + QString::fromUtf8("/asset.usda"), kAsset));
        EXPECT_TRUE(writeFile(_tmp.path() + QString::fromUtf8("/nested.usda"), kNestedAsset));
        const QString path = _tmp.path() + QString::fromUtf8("/arcs.usda");
        EXPECT_TRUE(writeFile(path, text));
        NodePtr reader = node(PLUGINID_NATRON_USDREAD, "Read1");
        if (reader) {
            KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    // A USDRestructure on input removing the arcs of pattern's matches, References only.
    NodePtr removeArcs(const NodePtr& input,
                       const std::string& pattern)
    {
        NodePtr result = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure1", { input });
        if (result) {
            setChoice(result, kUSDRestructureParamOperation, (int)USDRestructure::eOperationRemoveArcs);
            KnobString* patternKnob = getKnob<KnobString>(result, kUSDRestructureParamPrimPattern);
            EXPECT_TRUE(patternKnob != NULL);
            if (patternKnob) {
                patternKnob->setValue(pattern);
            }
        }

        return result;
    }

    // The arcs of type introduced at path itself: an ancestor's arc composes at path too, but
    // belongs to the ancestor.
    static int countArcs(const PXR_NS::UsdStageRefPtr& stage,
                         const char* path,
                         SceneOps::ScenePrimArc::Type type)
    {
        int count = 0;

        for (const SceneOps::ScenePrimArc& arc : SceneOps::getPrimComposition(primAt(stage, path)).arcs) {
            count += ((arc.type == type) && !arc.ancestral) ? 1 : 0;
        }

        return count;
    }

    // A USDReference of text, kAsset by default, at /World/Asset, written into _tmp.
    NodePtr referencedAsset(const char* text = kAsset)
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/asset.usda");
        EXPECT_TRUE(writeFile(path, text));
        NodePtr reference = node(PLUGINID_NATRON_USDREFERENCE, "Reference1");
        if (reference) {
            KnobString* primPath = getKnob<KnobString>(reference, kSceneParamPrimPath);
            KnobFile* file = getKnob<KnobFile>(reference, kUSDReferenceParamFile);
            EXPECT_TRUE(primPath != NULL);
            EXPECT_TRUE(file != NULL);
            if (primPath && file) {
                primPath->setValue(std::string("/World/Asset"));
                file->setValue(path.toStdString());
            }
        }

        return reference;
    }

    // A USDRestructure on input reparenting pattern's matches under newParent.
    NodePtr restructure(const NodePtr& input,
                        const std::string& pattern,
                        const std::string& newParent)
    {
        NodePtr result = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure1", { input });
        if (result) {
            KnobString* patternKnob = getKnob<KnobString>(result, kUSDRestructureParamPrimPattern);
            KnobString* parentKnob = getKnob<KnobString>(result, kUSDRestructureParamNewParent);
            EXPECT_TRUE(patternKnob != NULL);
            EXPECT_TRUE(parentKnob != NULL);
            if (patternKnob && parentKnob) {
                patternKnob->setValue(pattern);
                parentKnob->setValue(newParent);
            }
        }

        return result;
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = getKnob<KnobChoice>(node, name);

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    // The node's failed evaluation's error message, which the node also shows.
    static void expectError(const NodePtr& node,
                            const char* contains)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload, &error));
        ASSERT_TRUE(node->hasPersistentMessage());
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeError, type);
        EXPECT_TRUE(message.contains(QString::fromUtf8(contains))) << message.toStdString();
    }

    QTemporaryDir _tmp;
};

// /World/a/m is under /World/a, so it moves with it and is not moved again.
TEST_F(USDRestructureTest, ReparentingDefinesTheNewParentAsAnXform)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a /World/a/m /World/b", "/grp");
    ASSERT_TRUE(bool(restructured));

    PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim group = primAt(stage, "/grp");
    ASSERT_TRUE(group.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), group.GetTypeName());
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, group.GetSpecifier());
    EXPECT_TRUE(primAt(stage, "/grp/a").IsActive());
    EXPECT_TRUE(primAt(stage, "/grp/a/m").IsDefined());
    EXPECT_TRUE(primAt(stage, "/grp/b").IsActive());
    EXPECT_FALSE(primAt(stage, "/grp/m").IsValid());
    // USDRead content is sublayered, so it is referenced: the old prims stay, deactivated.
    EXPECT_FALSE(primAt(stage, "/World/a").IsActive());
    EXPECT_FALSE(primAt(stage, "/World/b").IsActive());
    EXPECT_FALSE(restructured->hasPersistentMessage());
}

TEST_F(USDRestructureTest, OnlyDefineMissingAuthorsAnOverOnAnExistingParent)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/b", "/existing/sub");
    ASSERT_TRUE(bool(restructured));

    PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim existing = primAt(stage, "/existing");
    ASSERT_TRUE(existing.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Scope"), existing.GetTypeName());
    const PXR_NS::SdfPrimSpecHandleVector specs = existing.GetPrimStack();
    ASSERT_FALSE(specs.empty());
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, specs.front()->GetSpecifier());
    EXPECT_TRUE(specs.front()->GetTypeName().IsEmpty());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), primAt(stage, "/existing/sub").GetTypeName());
    EXPECT_TRUE(primAt(stage, "/existing/sub/b").IsActive());

    // Off, the existing parent takes Parent Type too.
    KnobBool* onlyDefineMissing = getKnob<KnobBool>(restructured, kUSDRestructureParamOnlyDefineMissing);
    ASSERT_TRUE(onlyDefineMissing != NULL);
    onlyDefineMissing->setValue(false);
    stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("Xform"), primAt(stage, "/existing").GetTypeName());
}

TEST_F(USDRestructureTest, TwoMatchesWithOneTargetCollide)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a /other/a", "/grp");
    ASSERT_TRUE(bool(restructured));
    expectError(restructured, "/grp/a");

    // A target that already holds a prim collides too.
    getKnob<KnobString>(restructured, kUSDRestructureParamPrimPattern)->setValue(std::string("/other/a"));
    getKnob<KnobString>(restructured, kUSDRestructureParamNewParent)->setValue(std::string("/World"));
    expectError(restructured, "/World/a");
}

TEST_F(USDRestructureTest, AMatchCannotMoveIntoItself)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a", "/World/a/inner");
    ASSERT_TRUE(bool(restructured));
    expectError(restructured, "/World/a");
}

TEST_F(USDRestructureTest, AMissingParentWithCreateParentsOffIsAnError)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a", "/missing");
    ASSERT_TRUE(bool(restructured));
    getKnob<KnobBool>(restructured, kUSDRestructureParamCreateParents)->setValue(false);
    expectError(restructured, "/missing");
}

// Auto relocates a prim that comes only through a reference, and references a local one.
TEST_F(USDRestructureTest, AutoRelocatesAReferencedChildAndReferencesALocalPrim)
{
    NodePtr reference = referencedAsset();
    ASSERT_TRUE(bool(reference));
    NodePtr relocated = restructure(reference, "/World/Asset/Geo", "/World/grp");
    ASSERT_TRUE(bool(relocated));

    PXR_NS::UsdStageRefPtr stage = composeNode(relocated);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/grp/Geo").IsDefined());
    EXPECT_TRUE(primAt(stage, "/World/grp/Geo/m").IsDefined());
    // A relocated prim leaves nothing at its old path, and links to it follow it.
    EXPECT_FALSE(primAt(stage, "/World/Asset/Geo").IsValid());
    PXR_NS::SdfPathVector targets;
    const PXR_NS::UsdRelationship target = primAt(stage, "/World/Asset/Look").GetRelationship(PXR_NS::TfToken("target"));
    ASSERT_TRUE(bool(target));
    ASSERT_TRUE(target.GetTargets(&targets));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/grp/Geo/m") }), targets);
    EXPECT_FALSE(relocated->hasPersistentMessage());

    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr referenced = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure2", { reader });
    ASSERT_TRUE(bool(referenced));
    getKnob<KnobString>(referenced, kUSDRestructureParamPrimPattern)->setValue(std::string("/World/a"));
    getKnob<KnobString>(referenced, kUSDRestructureParamNewParent)->setValue(std::string("/grp"));
    stage = composeNode(referenced);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/grp/a/m").IsDefined());
    const PXR_NS::UsdPrim old = primAt(stage, "/World/a");
    ASSERT_TRUE(old.IsValid());
    EXPECT_FALSE(old.IsActive());
    EXPECT_FALSE(referenced->hasPersistentMessage());
}

TEST_F(USDRestructureTest, ARelocateAuthorsNoLinksUnderItsTarget)
{
    NodePtr reference = referencedAsset(kLinkedAsset);
    ASSERT_TRUE(bool(reference));
    NodePtr relocated = restructure(reference, "/World/Asset/Geo", "/World/grp");
    ASSERT_TRUE(bool(relocated));

    PXR_NS::UsdStageRefPtr stage = composeNode(relocated);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/World/grp/Geo/m").IsDefined());
    for (const char* path : { "/World/grp/Geo", "/World/grp/Geo/m", "/World/Asset/Look" }) {
        for (const PXR_NS::SdfPrimSpecHandle& spec : primAt(stage, path).GetPrimStack()) {
            EXPECT_NE(std::string::npos, spec->GetLayer()->GetIdentifier().find("asset.usda")) << path << " " << spec->GetLayer()->GetIdentifier();
        }
    }
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/Asset/Look") }), targetsOf(stage, "/World/grp/Geo/m", "look"));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/grp/Geo/m") }), targetsOf(stage, "/World/Asset/Look", "target"));

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(relocated, &payload, &error)) << error;
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    std::string reason;
    EXPECT_TRUE(SceneOps::canRelocate(payload, stage, PXR_NS::SdfPath("/World/grp/Geo"), PXR_NS::SdfPath("/World/elsewhere"), &reason)) << reason;
    EXPECT_FALSE(relocated->hasPersistentMessage());
}

TEST_F(USDRestructureTest, TheMappingFollowsOnlyTheAuthoredMoves)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a /World/nope", "/grp");
    ASSERT_TRUE(bool(restructured));
    ASSERT_TRUE(bool(composeNode(restructured)));
    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(restructured->getEffectInstance().get());
    ASSERT_TRUE(mapping != NULL);
    EXPECT_EQ(std::string("/World/a/m"), mapping->mapToInputPath(0, "/grp/a/m"));
    EXPECT_EQ(std::string("/grp/nope"), mapping->mapToInputPath(0, "/grp/nope"));
    EXPECT_EQ(std::string("/World/nope"), mapping->mapToInputPath(0, "/World/nope"));

    // A failed evaluation of the same knobs moves nothing, so the mapping forgets the move.
    getKnob<KnobString>(restructured, kUSDRestructureParamPrimPattern)->setValue(std::string("/World/a"));
    ASSERT_TRUE(bool(composeNode(restructured)));
    EXPECT_EQ(std::string("/World/a"), mapping->mapToInputPath(0, "/grp/a"));
    setChoice(restructured, kUSDRestructureParamMethod, (int)USDRestructure::eMethodRelocate);
    setChoice(restructured, kUSDRestructureParamInvalidRelocate, (int)USDRestructure::eInvalidRelocateError);
    expectError(restructured, "relocated");
    EXPECT_EQ(std::string("/grp/a"), mapping->mapToInputPath(0, "/grp/a"));
    EXPECT_EQ(std::string("/World/a"), mapping->mapToInputPath(0, "/World/a"));

    // So does a refused relocate that only warns, leaving the prim where it is.
    setChoice(restructured, kUSDRestructureParamInvalidRelocate, (int)USDRestructure::eInvalidRelocateWarning);
    ASSERT_TRUE(bool(composeNode(restructured)));
    EXPECT_EQ(std::string("/World/a"), mapping->mapToInputPath(0, "/World/a"));
}

TEST_F(USDRestructureTest, PivotIsLabelledByItsScriptName)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a", "/grp");
    ASSERT_TRUE(bool(restructured));
    KnobDouble* pivot = getKnob<KnobDouble>(restructured, kUSDRestructureParamPivot);
    ASSERT_TRUE(pivot != NULL);
    EXPECT_EQ(std::string("Pivot"), pivot->getLabel());
}

TEST_F(USDRestructureTest, MethodRelocateWithErrorFailsOnALocalPrim)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a", "/grp");
    ASSERT_TRUE(bool(restructured));
    setChoice(restructured, kUSDRestructureParamMethod, (int)USDRestructure::eMethodRelocate);
    setChoice(restructured, kUSDRestructureParamInvalidRelocate, (int)USDRestructure::eInvalidRelocateError);
    expectError(restructured, "relocated");

    // With Warning, the prim stays where it is and the node warns.
    setChoice(restructured, kUSDRestructureParamInvalidRelocate, (int)USDRestructure::eInvalidRelocateWarning);
    PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/a").IsActive());
    EXPECT_FALSE(primAt(stage, "/grp/a").IsValid());
    ASSERT_TRUE(restructured->hasPersistentMessage());
    QString message;
    int type = 0;
    restructured->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(USDRestructureTest, RemoveArcsClearsALocalReferenceAndAnInherit)
{
    NodePtr reader = arcScene();
    ASSERT_TRUE(bool(reader));
    PXR_NS::UsdStageRefPtr before = composeNode(reader);
    ASSERT_TRUE(bool(before));
    ASSERT_TRUE(primAt(before, "/World/r/Geo/m").IsDefined());
    ASSERT_TRUE(primAt(before, "/World/r/fromClass").IsDefined());

    NodePtr removed = removeArcs(reader, "/World/r");
    ASSERT_TRUE(bool(removed));
    PXR_NS::UsdStageRefPtr stage = composeNode(removed);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/r").IsDefined());
    EXPECT_FALSE(primAt(stage, "/World/r/Geo").IsValid());
    // Inherits are off by default.
    EXPECT_TRUE(primAt(stage, "/World/r/fromClass").IsDefined());
    EXPECT_EQ(0, countArcs(stage, "/World/r", SceneOps::ScenePrimArc::eReference));
    EXPECT_FALSE(removed->hasPersistentMessage());

    getKnob<KnobBool>(removed, kUSDRestructureParamRemoveInherits)->setValue(true);
    stage = composeNode(removed);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/World/r/fromClass").IsValid());
    EXPECT_EQ(0, countArcs(stage, "/World/r", SceneOps::ScenePrimArc::eInherit));
    EXPECT_FALSE(removed->hasPersistentMessage());
}

TEST_F(USDRestructureTest, RemoveArcsClearsAReferenceInsideASelectedVariant)
{
    NodePtr reader = arcScene(kVariantArcScene);
    ASSERT_TRUE(bool(reader));
    PXR_NS::UsdStageRefPtr before = composeNode(reader);
    ASSERT_TRUE(bool(before));
    ASSERT_TRUE(primAt(before, "/World/vr/Geo/m").IsDefined());

    NodePtr removed = removeArcs(reader, "/World/vr");
    ASSERT_TRUE(bool(removed));
    PXR_NS::UsdStageRefPtr stage = composeNode(removed);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/vr").IsDefined());
    EXPECT_FALSE(primAt(stage, "/World/vr/Geo").IsValid());
    EXPECT_EQ(0, countArcs(stage, "/World/vr", SceneOps::ScenePrimArc::eReference));
    EXPECT_FALSE(removed->hasPersistentMessage());
}

TEST_F(USDRestructureTest, RemoveArcsClearsAPayloadWithoutLoadingIt)
{
    NodePtr reader = arcScene();
    ASSERT_TRUE(bool(reader));
    NodePtr removed = removeArcs(reader, "/World/p");
    ASSERT_TRUE(bool(removed));
    getKnob<KnobBool>(removed, kUSDRestructureParamRemovePayloads)->setValue(true);

    ScenePayload input;
    ScenePayload output;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(reader, &input, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(removed, &output, &error)) << error;
    const SceneLoadSetPtr none = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(input, none, &error);
        ASSERT_TRUE(bool(lease.getStage())) << error;
        const PXR_NS::UsdPrim prim = primAt(lease.getStage(), "/World/p");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.IsLoaded());
        EXPECT_EQ(1, countArcs(lease.getStage(), "/World/p", SceneOps::ScenePrimArc::ePayload));
    }
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(output, none, &error);
        ASSERT_TRUE(bool(lease.getStage())) << error;
        const PXR_NS::UsdPrim prim = primAt(lease.getStage(), "/World/p");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAuthoredPayloads());
        EXPECT_EQ(0, countArcs(lease.getStage(), "/World/p", SceneOps::ScenePrimArc::ePayload));
    }
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(output, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(bool(lease.getStage())) << error;
        EXPECT_FALSE(primAt(lease.getStage(), "/World/p/Geo").IsValid());
        EXPECT_TRUE(primAt(lease.getStage(), "/World/r/Geo").IsDefined());
    }
    EXPECT_FALSE(removed->hasPersistentMessage());
}

TEST_F(USDRestructureTest, RemoveArcsKeepsAnArcFromAReferencedAssetAndWarns)
{
    NodePtr reader = arcScene();
    ASSERT_TRUE(bool(reader));
    NodePtr removed = removeArcs(reader, "/World/n/Inner");
    ASSERT_TRUE(bool(removed));

    PXR_NS::UsdStageRefPtr stage = composeNode(removed);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/n/Inner/Geo/m").IsDefined());
    EXPECT_EQ(1, countArcs(stage, "/World/n/Inner", SceneOps::ScenePrimArc::eReference));
    ASSERT_TRUE(removed->hasPersistentMessage());
    QString message;
    int type = 0;
    removed->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/n/Inner"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("reference"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("asset.usda"))) << message.toStdString();
}

TEST(USDRestructureRenameName, NewNameWithIndex)
{
    EXPECT_EQ("piece_3", computeRenamedName("*", "piece_@index", "a", 3));
}

TEST(USDRestructureRenameName, AddsAPrefix)
{
    EXPECT_EQ("pre_cam", computeRenamedName("*", "pre_@name", "cam", 0));
}

TEST(USDRestructureRenameName, AddsASuffix)
{
    EXPECT_EQ("cam_suf", computeRenamedName("*", "@name_suf", "cam", 0));
}

TEST(USDRestructureRenameName, ReplacesAPrefix)
{
    EXPECT_EQ("right_arm", computeRenamedName("left_*", "right_*", "left_arm", 0));
}

TEST(USDRestructureRenameName, CapturesBetweenLiteralText)
{
    EXPECT_EQ("char_bob_right", computeRenamedName("char_*_left", "char_*_right", "char_bob_left", 0));
}

TEST(USDRestructureRenameName, SeveralStarsTakeTheirCapturesInOrder)
{
    EXPECT_EQ("a-b", computeRenamedName("*_*", "*-*", "a_b", 0));
    EXPECT_EQ("x_b_a", computeRenamedName("*_*", "x_*_*", "b_a", 0));
    EXPECT_EQ("a", computeRenamedName("*_*", "*", "a_b", 0));
}

TEST(USDRestructureRenameName, ANameThatDoesNotFitReturnsEmpty)
{
    EXPECT_TRUE(computeRenamedName("left_*", "right_*", "arm_left", 0).empty());
    EXPECT_TRUE(computeRenamedName("char_*_left", "char_*_right", "char_bob_right", 0).empty());
    EXPECT_TRUE(computeRenamedName("cam", "@name", "camera", 0).empty());
    EXPECT_FALSE(matchesOldName("char_*_left", "char_bob_right"));
    EXPECT_TRUE(matchesOldName("char_*_left", "char__left"));
}

TEST_F(USDRestructureTest, RenamingACameraAndABoundMeshKeepsTheBinding)
{
    NodePtr reader = renameScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = renamer(reader, "/World/cam /World/body /Looks/mat", "*", "@name_v2");
    ASSERT_TRUE(bool(restructured));

    const PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim camera = primAt(stage, "/World/cam_v2");
    ASSERT_TRUE(camera.IsValid());
    EXPECT_TRUE(camera.IsActive());
    EXPECT_TRUE(camera.IsA<PXR_NS::UsdGeomCamera>());
    EXPECT_FALSE(primAt(stage, "/World/cam").IsActive());

    const PXR_NS::UsdPrim mesh = primAt(stage, "/World/body_v2");
    ASSERT_TRUE(mesh.IsValid());
    EXPECT_TRUE(mesh.IsActive());
    EXPECT_FALSE(primAt(stage, "/World/body").IsActive());
    EXPECT_FALSE(primAt(stage, "/Looks/mat").IsActive());
    ASSERT_TRUE(primAt(stage, "/Looks/mat_v2").IsActive());

    PXR_NS::SdfPathVector targets;
    mesh.GetRelationship(PXR_NS::TfToken("material:binding")).GetTargets(&targets);
    ASSERT_EQ((std::size_t)1, targets.size());
    EXPECT_EQ(PXR_NS::SdfPath("/Looks/mat_v2"), targets.front());
    EXPECT_TRUE(primAt(stage, targets.front().GetString().c_str()).IsDefined());
    EXPECT_FALSE(restructured->hasPersistentMessage());
}

TEST_F(USDRestructureTest, ANestedRenameFollowsTheOuterOne)
{
    NodePtr reader = renameScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = renamer(reader, "/World/piece /World/piece/piece", "piece", "part_@index");

    const PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/part_0").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/part_0/part_1").IsActive());
    EXPECT_FALSE(primAt(stage, "/World/piece").IsActive());
}

TEST_F(USDRestructureTest, ARenameCapturesBetweenLiteralText)
{
    NodePtr reader = renameScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = renamer(reader, "/char_bob_left /Looks", "char_*_left", "char_*_new");

    const PXR_NS::UsdStageRefPtr stage = composeNode(restructured);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/char_bob_new").IsActive());
    EXPECT_FALSE(primAt(stage, "/char_bob_left").IsActive());
    EXPECT_TRUE(primAt(stage, "/Looks").IsActive());
}

TEST_F(USDRestructureTest, TwoRenamesToOneNameCollide)
{
    NodePtr reader = renameScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = renamer(reader, "/World/cam /World/body", "*", "same");
    ASSERT_TRUE(bool(restructured));
    expectError(restructured, "/World/same");

    getKnob<KnobString>(restructured, kUSDRestructureParamPrimPattern)->setValue(std::string("/char_bob_left"));
    getKnob<KnobString>(restructured, kUSDRestructureParamNewName)->setValue(std::string("char_bob_right"));
    expectError(restructured, "/char_bob_right");
}

TEST_F(USDRestructureTest, AnInvalidRenamedNameIsAnError)
{
    NodePtr reader = renameScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = renamer(reader, "/World/cam", "*", "@name-bad");
    ASSERT_TRUE(bool(restructured));
    expectError(restructured, "cam-bad");
}

TEST(USDRestructureDuplicateName, TheDefaultCountsCopiesFromZero)
{
    EXPECT_EQ("a_0", computeDuplicateName("@srcname_@copy", 0, 2, 0, 1, "a", "/World/a"));
    EXPECT_EQ("a_1", computeDuplicateName("@srcname_@copy", 1, 2, 0, 1, "a", "/World/a"));
}

TEST(USDRestructureDuplicateName, EveryTokenIsReplaced)
{
    EXPECT_EQ("c3of5_s1of2_b", computeDuplicateName("c@copyof@numcopy_s@srcof@numsrc_@srcname", 3, 5, 1, 2, "b", "/World/b"));
    EXPECT_EQ("/World/b", computeDuplicateName("@srcpath", 0, 1, 0, 1, "b", "/World/b"));
    EXPECT_EQ("x*", computeDuplicateName("x*", 0, 1, 0, 1, "b", "/World/b"));
}

TEST_F(USDRestructureTest, DeactivateDeactivatesTheSourceAndKeepsTheCopiesActive)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeDeactivate, 2);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/World/a").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/a_0").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/a_1").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/a_0/m").IsDefined());
    EXPECT_EQ(PXR_NS::TfToken("Mesh"), primAt(stage, "/World/a_1/m").GetTypeName());
    EXPECT_FALSE(primAt(stage, "/World/a_2").IsValid());
    // Automatic: every copy under /World is a component, so /World becomes an assembly.
    EXPECT_EQ(PXR_NS::KindTokens->assembly, kindAt(stage, "/World"));
    EXPECT_FALSE(duplicated->hasPersistentMessage());
}

TEST_F(USDRestructureTest, HideHidesTheSourceAndShowsTheCopies)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeHide, 2);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/a").IsActive());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityAt(stage, "/World/a"));
    for (const char* copy : { "/World/a_0", "/World/a_1" }) {
        EXPECT_TRUE(primAt(stage, copy).IsActive()) << copy;
        EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityAt(stage, copy)) << copy;
    }
    EXPECT_FALSE(primAt(stage, "/World/a_2").IsValid());
}

TEST_F(USDRestructureTest, FirstDuplicateCountsTheSourceAsCopyZero)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeFirstDuplicate, 3);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/a").IsActive());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityAt(stage, "/World/a"));
    EXPECT_FALSE(primAt(stage, "/World/a_0").IsValid());
    EXPECT_TRUE(primAt(stage, "/World/a_1").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/a_2").IsActive());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityAt(stage, "/World/a_2"));
    EXPECT_FALSE(primAt(stage, "/World/a_3").IsValid());
}

TEST_F(USDRestructureTest, ClassesMakesTheSourceAClass)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeClasses, 2);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim source = primAt(stage, "/World/a");
    ASSERT_TRUE(source.IsValid());
    EXPECT_EQ(PXR_NS::SdfSpecifierClass, source.GetSpecifier());
    EXPECT_TRUE(source.IsAbstract());
    for (const char* copy : { "/World/a_0", "/World/a_1" }) {
        const PXR_NS::UsdPrim prim = primAt(stage, copy);
        EXPECT_TRUE(prim.IsActive()) << copy;
        EXPECT_FALSE(prim.IsAbstract()) << copy;
        EXPECT_EQ(PXR_NS::SdfSpecifierDef, prim.GetSpecifier()) << copy;
    }
    EXPECT_TRUE(primAt(stage, "/World/a_0/m").IsDefined());
    EXPECT_FALSE(primAt(stage, "/World/a_2").IsValid());

    // A source that is a class already is matched too.
    NodePtr again = node(PLUGINID_NATRON_USDRESTRUCTURE, "Restructure2", { duplicated });
    ASSERT_TRUE(bool(again));
    setChoice(again, kUSDRestructureParamOperation, (int)USDRestructure::eOperationDuplicate);
    setChoice(again, kUSDRestructureParamSourceMode, (int)USDRestructure::eSourceModeClasses);
    getKnob<KnobString>(again, kUSDRestructureParamPrimPattern)->setValue(std::string("/World/a"));
    getKnob<KnobString>(again, kUSDRestructureParamDuplicateName)->setValue(std::string("@srcname_more"));
    const PXR_NS::UsdStageRefPtr more = composeNode(again);
    ASSERT_TRUE(bool(more));
    EXPECT_TRUE(primAt(more, "/World/a_more").IsActive());
    EXPECT_FALSE(primAt(more, "/World/a_more").IsAbstract());
}

TEST_F(USDRestructureTest, DeactivatedCopiesAnInactiveSourceAsActive)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/off", (int)USDRestructure::eSourceModeDeactivated, 2);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/World/off").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/off_0").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/off_1").IsActive());
    EXPECT_TRUE(primAt(stage, "/World/off_1/m").IsDefined());
    EXPECT_FALSE(primAt(stage, "/World/off_2").IsValid());
    EXPECT_FALSE(duplicated->hasPersistentMessage());
}

TEST_F(USDRestructureTest, HiddenCopiesAnInvisibleSourceAsVisible)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/hidden", (int)USDRestructure::eSourceModeHidden, 2);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/World/hidden").IsActive());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityAt(stage, "/World/hidden"));
    for (const char* copy : { "/World/hidden_0", "/World/hidden_1" }) {
        EXPECT_TRUE(primAt(stage, copy).IsActive()) << copy;
        EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityAt(stage, copy)) << copy;
    }
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityAt(stage, "/World/hidden_0/m"));
    EXPECT_FALSE(primAt(stage, "/World/hidden_2").IsValid());
}

TEST_F(USDRestructureTest, LinksInsideFollowTheCopyAndLinksOutsideKeepTheirTargets)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeDeactivate, 1);
    ASSERT_TRUE(bool(duplicated));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/a_0/n") }), targetsOf(stage, "/World/a_0/m", "inner"));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/Looks/mat") }), targetsOf(stage, "/World/a_0/m", "material:binding"));
}

TEST_F(USDRestructureTest, SeparateDestinationCreatesAMissingParent)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a /World/b", (int)USDRestructure::eSourceModeDeactivate, 2);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobBool>(duplicated, kUSDRestructureParamSeparateDestination)->setValue(true);
    getKnob<KnobString>(duplicated, kUSDRestructureParamDestination)->setValue(std::string("/dup/grp"));

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    for (const char* parent : { "/dup", "/dup/grp" }) {
        const PXR_NS::UsdPrim prim = primAt(stage, parent);
        ASSERT_TRUE(prim.IsValid()) << parent;
        EXPECT_EQ(PXR_NS::TfToken("Xform"), prim.GetTypeName()) << parent;
        EXPECT_EQ(PXR_NS::SdfSpecifierDef, prim.GetSpecifier()) << parent;
    }
    for (const char* copy : { "/dup/grp/a_0", "/dup/grp/a_1", "/dup/grp/b_0", "/dup/grp/b_1" }) {
        EXPECT_TRUE(primAt(stage, copy).IsActive()) << copy;
    }
    EXPECT_TRUE(primAt(stage, "/dup/grp/a_1/m").IsDefined());
    EXPECT_FALSE(primAt(stage, "/World/a_0").IsValid());
    EXPECT_FALSE(primAt(stage, "/World/a").IsActive());
    EXPECT_FALSE(primAt(stage, "/World/b").IsActive());
    // Automatic: /World/b is not a model, so the destination becomes a group.
    EXPECT_EQ(PXR_NS::KindTokens->group, kindAt(stage, "/dup/grp"));

    // Off, a missing Destination is an error.
    getKnob<KnobBool>(duplicated, kUSDRestructureParamCreateParents)->setValue(false);
    expectError(duplicated, "/dup/grp");
}

TEST_F(USDRestructureTest, InheritsArcsLinkTheCopiesToTheSource)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeClasses, 2);
    ASSERT_TRUE(bool(duplicated));
    setChoice(duplicated, kUSDRestructureParamReferenceType, (int)USDRestructure::eReferenceTypeInherits);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    for (const char* copy : { "/World/a_0", "/World/a_1" }) {
        const PXR_NS::UsdPrim prim = primAt(stage, copy);
        ASSERT_TRUE(prim.IsValid()) << copy;
        EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/a") }), prim.GetInherits().GetAllDirectInherits()) << copy;
        EXPECT_FALSE(prim.HasAuthoredReferences()) << copy;
        EXPECT_FALSE(prim.IsAbstract()) << copy;
    }
    EXPECT_TRUE(primAt(stage, "/World/a_1/m").IsDefined());
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/a_1/n") }), targetsOf(stage, "/World/a_1/m", "inner"));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/Looks/mat") }), targetsOf(stage, "/World/a_1/m", "material:binding"));
}

TEST_F(USDRestructureTest, InstanceableCopiesShareOnePrototype)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeDeactivate, 3);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobBool>(duplicated, kUSDRestructureParamInstanceable)->setValue(true);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim first = primAt(stage, "/World/a_0");
    ASSERT_TRUE(first.IsValid());
    EXPECT_TRUE(first.IsInstance());
    const PXR_NS::UsdPrim prototype = first.GetPrototype();
    ASSERT_TRUE(prototype.IsValid());
    for (const char* copy : { "/World/a_1", "/World/a_2" }) {
        const PXR_NS::UsdPrim prim = primAt(stage, copy);
        EXPECT_TRUE(prim.IsInstance()) << copy;
        EXPECT_EQ(prototype, prim.GetPrototype()) << copy;
    }
    EXPECT_EQ((std::size_t)1, stage->GetPrototypes().size());
    EXPECT_TRUE(primAt(stage, "/World/a_2/m").IsInstanceProxy());
}

TEST_F(USDRestructureTest, ADuplicateNameCollisionIsAnError)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeDeactivate, 1);
    ASSERT_TRUE(bool(duplicated));
    KnobString* name = getKnob<KnobString>(duplicated, kUSDRestructureParamDuplicateName);
    ASSERT_TRUE(name != NULL);
    // A sibling holds the name.
    name->setValue(std::string("b"));
    expectError(duplicated, "/World/b");

    // Two copies take one name.
    name->setValue(std::string("@srcname_x"));
    getKnob<KnobInt>(duplicated, kUSDRestructureParamTotalNumber)->setValue(2);
    expectError(duplicated, "/World/a_x");

    // Copies of two sources take one name.
    getKnob<KnobString>(duplicated, kUSDRestructureParamPrimPattern)->setValue(std::string("/World/a /World/b"));
    getKnob<KnobInt>(duplicated, kUSDRestructureParamTotalNumber)->setValue(1);
    name->setValue(std::string("same"));
    expectError(duplicated, "/World/same");

    // A name that is not a prim name.
    name->setValue(std::string("@srcname-@copy"));
    expectError(duplicated, "a-0");
}

TEST_F(USDRestructureTest, ADestinationInsideASourceIsAnError)
{
    NodePtr reader = duplicateScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/a", (int)USDRestructure::eSourceModeDeactivate, 1);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobBool>(duplicated, kUSDRestructureParamSeparateDestination)->setValue(true);
    getKnob<KnobString>(duplicated, kUSDRestructureParamDestination)->setValue(std::string("/World/a/inner"));
    expectError(duplicated, "/World/a/inner");
}

TEST_F(USDRestructureTest, CumulativeCopiesStepAlongTheTransform)
{
    NodePtr reader = transformScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/s", (int)USDRestructure::eSourceModeDeactivate, 3);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobDouble>(duplicated, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    for (int k = 0; k < 3; ++k) {
        const std::string path = "/World/s_" + std::to_string(k);
        EXPECT_EQ(PXR_NS::GfVec3d(k + 1., 0., 0.), worldTranslationAt(stage, path.c_str())) << path;
    }

    getKnob<KnobBool>(duplicated, kUSDRestructureParamCumulative)->setValue(false);
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    for (int k = 0; k < 3; ++k) {
        const std::string path = "/World/s_" + std::to_string(k);
        EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslationAt(stage, path.c_str())) << path;
    }
}

TEST_F(USDRestructureTest, FirstDuplicateLeavesTheSourceUntransformed)
{
    NodePtr reader = transformScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/s", (int)USDRestructure::eSourceModeFirstDuplicate, 3);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobDouble>(duplicated, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 0.), worldTranslationAt(stage, "/World/s"));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslationAt(stage, "/World/s_1"));
    EXPECT_EQ(PXR_NS::GfVec3d(2., 0., 0.), worldTranslationAt(stage, "/World/s_2"));
}

TEST_F(USDRestructureTest, TheSourcesOwnOpsApplyBeforeTheDuplicateOp)
{
    NodePtr reader = transformScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/s", (int)USDRestructure::eSourceModeDeactivate, 1);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobDouble>(duplicated, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim copy = primAt(stage, "/World/s_0");
    ASSERT_TRUE(copy.IsValid());
    PXR_NS::VtTokenArray order;
    copy.GetAttribute(PXR_NS::UsdGeomTokens->xformOpOrder).Get(&order);
    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform:duplicate"), order[0]);
    EXPECT_EQ(PXR_NS::TfToken("xformOp:scale"), order[1]);

    // The source's scale is still applied to the copy's points, and the translation is not scaled.
    PXR_NS::UsdGeomXformCache cache;
    const PXR_NS::GfMatrix4d world = cache.GetLocalToWorldTransform(copy);
    EXPECT_EQ(PXR_NS::GfVec3d(2., 0., 0.), world.TransformDir(PXR_NS::GfVec3d(1., 0., 0.)));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), world.ExtractTranslation());
}

TEST_F(USDRestructureTest, AnAnimatedRotateAuthorsTimeSamples)
{
    NodePtr reader = transformScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/s", (int)USDRestructure::eSourceModeDeactivate, 2);
    ASSERT_TRUE(bool(duplicated));
    KnobDouble* rotate = getKnob<KnobDouble>(duplicated, kSceneParamRotate);
    rotate->setValueAtTime(1., 0., ViewSpec::all(), 2);
    rotate->setValueAtTime(10., 90., ViewSpec::all(), 2);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    for (const char* path : { "/World/s_0", "/World/s_1" }) {
        const PXR_NS::UsdAttribute op = primAt(stage, path).GetAttribute(PXR_NS::TfToken("xformOp:transform:duplicate"));
        ASSERT_TRUE(op.IsValid()) << path;
        std::vector<double> times;
        op.GetTimeSamples(&times);
        EXPECT_GT(times.size(), 1u) << path;
    }
}

TEST_F(USDRestructureTest, ACopyOfAPrimThatCannotHoldATransformIsLeftAlone)
{
    NodePtr reader = transformScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/World/scope", (int)USDRestructure::eSourceModeDeactivate, 1);
    ASSERT_TRUE(bool(duplicated));
    getKnob<KnobDouble>(duplicated, kSceneParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim copy = primAt(stage, "/World/scope_0");
    ASSERT_TRUE(copy.IsValid());
    EXPECT_FALSE(copy.GetAttribute(PXR_NS::TfToken("xformOp:transform:duplicate")).IsValid());
}

namespace {
PXR_NS::SdfPathVector
paths(std::initializer_list<const char*> texts)
{
    PXR_NS::SdfPathVector result;

    for (const char* text : texts) {
        result.push_back(PXR_NS::SdfPath(text));
    }

    return result;
}
} // anonymous namespace

TEST_F(USDRestructureTest, TheCopiesAreRecordedInCustomDataAndACollection)
{
    NodePtr reader = collectionScene();
    ASSERT_TRUE(bool(reader));
    NodePtr duplicated = duplicator(reader, "/Geometry/orig/lamp", (int)USDRestructure::eSourceModeHide, 2);
    ASSERT_TRUE(bool(duplicated));

    PXR_NS::UsdStageRefPtr stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/Geometry/orig/lamp").GetCustomDataByKey(PXR_NS::TfToken("duplicates")).IsEmpty());
    EXPECT_FALSE(primAt(stage, "/Geometry/col").IsValid());

    getKnob<KnobBool>(duplicated, kUSDRestructureParamRecordCustomData)->setValue(true);
    getKnob<KnobString>(duplicated, kUSDRestructureParamCustomDataName)->setValue(std::string("copies"));
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtValue recorded = primAt(stage, "/Geometry/orig/lamp").GetCustomDataByKey(PXR_NS::TfToken("copies"));
    ASSERT_TRUE(recorded.IsHolding<PXR_NS::VtStringArray>());
    const PXR_NS::VtStringArray& recordedPaths = recorded.UncheckedGet<PXR_NS::VtStringArray>();
    ASSERT_EQ(2u, recordedPaths.size());
    EXPECT_EQ("/Geometry/orig/lamp_0", recordedPaths[0]);
    EXPECT_EQ("/Geometry/orig/lamp_1", recordedPaths[1]);

    getKnob<KnobString>(duplicated, kUSDRestructureParamCollectionPrim)->setValue(std::string("/Geometry/col"));
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdPrim holder = primAt(stage, "/Geometry/col");
    ASSERT_TRUE(holder.IsValid());
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, holder.GetSpecifier());
    std::vector<PXR_NS::UsdCollectionAPI> collections = PXR_NS::UsdCollectionAPI::GetAllCollections(holder);
    ASSERT_EQ(1u, collections.size());
    EXPECT_EQ(PXR_NS::TfToken("duplicates"), collections[0].GetName());
    EXPECT_EQ(paths({ "/Geometry/orig/lamp_0", "/Geometry/orig/lamp_1" }), targetsOf(stage, "/Geometry/col", "collection:duplicates:includes"));

    // Promote Collections names a collection, but Promote Source Collections is off.
    getKnob<KnobString>(duplicated, kUSDRestructureParamPromoteCollections)->setValue(std::string("lights"));
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    holder = primAt(stage, "/Geometry/col");
    EXPECT_EQ(2u, PXR_NS::UsdCollectionAPI::GetAllCollections(holder).size());
    EXPECT_EQ(paths({ "/Geometry/orig/lamp_0", "/Geometry/orig/lamp_1" }), targetsOf(stage, "/Geometry/col", "collection:duplicates:includes"));
    EXPECT_EQ(paths({ "/Geometry/orig/lamp_0/bulb", "/Geometry/orig/lamp_1/bulb" }), targetsOf(stage, "/Geometry/col", "collection:lights:includes"));

    getKnob<KnobBool>(duplicated, kUSDRestructureParamPromoteSourceCollections)->setValue(true);
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(paths({ "/Geometry/orig/lamp_0/bulb", "/Geometry/orig/lamp_1/bulb", "/Geometry/orig/lamp/bulb" }), targetsOf(stage, "/Geometry/col", "collection:lights:includes"));

    // A pattern that does not fit promotes nothing.
    getKnob<KnobString>(duplicated, kUSDRestructureParamPromoteCollections)->setValue(std::string("heavy*"));
    stage = composeNode(duplicated);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(1u, PXR_NS::UsdCollectionAPI::GetAllCollections(primAt(stage, "/Geometry/col")).size());
}

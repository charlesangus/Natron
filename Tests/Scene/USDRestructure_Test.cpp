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
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDRestructure.h"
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

const char* const kAsset = "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n)\n"
                           "def Xform \"Asset\"\n{\n"
                           "    def Xform \"Geo\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n"
                           "    def Scope \"Look\"\n    {\n        rel target = </Asset/Geo/m>\n    }\n}\n";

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

    // A USDReference of kAsset at /World/Asset, written into _tmp.
    NodePtr referencedAsset()
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/asset.usda");
        EXPECT_TRUE(writeFile(path, kAsset));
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

TEST_F(USDRestructureTest, AnOperationNotYetImplementedIsAnError)
{
    NodePtr reader = localScene();
    ASSERT_TRUE(bool(reader));
    NodePtr restructured = restructure(reader, "/World/a", "/grp");
    ASSERT_TRUE(bool(restructured));
    setChoice(restructured, kUSDRestructureParamOperation, (int)USDRestructure::eOperationRename);
    expectError(restructured, "not implemented yet");
}
